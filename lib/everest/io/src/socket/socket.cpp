// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <algorithm>
#include <arpa/inet.h>
#include <asm-generic/socket.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <exception>
#include <fcntl.h>
#include <functional>
#include <ifaddrs.h>
#include <iostream>
#include <linux/if_packet.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

// Nothing includes this translation unit, so the complete poll_events is available here where
// socket/socket.hpp can only declare it opaquely.
#include <everest/io/event/fd_event_handler.hpp>
#include <everest/io/event/unique_fd.hpp>
#include <everest/io/mdns/mdns.hpp>
#include <everest/io/socket/socket.hpp>
#include <everest/io/udp/endpoint.hpp>

namespace {
// a simple raii wrapper, which will call the given c-like deleter
// function on its supplied pointer at the end of its lifetime
template <typename T, void (*deleter)(T*)> class handle_disposer {
public:
    handle_disposer(T* pointer) : m_pointer(pointer){};

    handle_disposer(const handle_disposer&) = delete;
    handle_disposer(handle_disposer&&) = delete;
    handle_disposer& operator=(const handle_disposer&) = delete;
    handle_disposer& operator=(handle_disposer&&) = delete;
    ~handle_disposer() {
        deleter(m_pointer);
    }

private:
    T* m_pointer;
};

long get_remaining_time_ms(std::chrono::steady_clock::time_point const& init_time, uint32_t timeout_ms) {
    auto time_delta = std::chrono::steady_clock::now() - init_time;
    auto time_delta_ms = std::chrono::duration_cast<std::chrono::milliseconds>(time_delta).count();
    auto remaining_ms = timeout_ms - time_delta_ms;
    return remaining_ms;
}

void set_ifr_name(struct ifreq& ifr, std::string const& dev_name) {
    memset(&ifr, 0, sizeof(ifr));
    strncpy(ifr.ifr_name, dev_name.c_str(),
            std::min(dev_name.size(), static_cast<std::string::size_type>(IFNAMSIZ - 1)));
    ifr.ifr_name[IFNAMSIZ - 1] = '\0';
}

std::string build_errno_string(std::string const& msg) {
    std::stringstream str;
    str << msg << ": " << strerror(errno) << " (" << errno << ")";
    return str.str();
}

} // namespace

namespace everest::lib::io {
namespace socket {

//
// socket.hpp implementations
//

namespace {
[[noreturn]] void throw_error(std::string const& msg, int error) {
    std::stringstream str;
    str << msg << ": " << strerror(error) << " (" << error << ")";
    throw socket_error(str.str(), error);
}

// Capture errno before the unwind, where cleanup may overwrite it.
[[noreturn]] void throw_errno(std::string const& msg) {
    const int error = errno;
    throw_error(msg, error);
}

// getaddrinfo reports through its return value and leaves errno meaningful only
// for EAI_SYSTEM, so the result is mapped instead of read off errno. The resolver
// verdicts reachable here (EAI_NONAME, EAI_AGAIN, EAI_FAIL, EAI_SERVICE and the
// like) name no errno of their own and become EHOSTUNREACH: an unresolvable
// endpoint is an unreachable one. A zero errno on the EAI_SYSTEM leg says nothing
// a caller can act on and would fail the descriptor guard in tcp_socket::open, so
// it takes the same fallback.
// Untested: EAI_SYSTEM is the only leg that yields a value other than
// EHOSTUNREACH and cannot be forced without fault injection. The
// open_udp_server_socket resolver leg has no forceable failure mode either.
[[noreturn]] void throw_resolver_error(int result) {
    const int sys_errno = errno;
    const int error = (result == EAI_SYSTEM and sys_errno != 0) ? sys_errno : EHOSTUNREACH;
    throw socket_error("Failed to resolve endpoint (getaddrinfo): " + std::string(gai_strerror(result)), error);
}

// Returns true when SO_BINDTODEVICE succeeded. Returns false on EPERM/EACCES
// (caller decides on a fallback). Throws on any other failure.
bool apply_so_bindtodevice(int fd, std::string const& device) {
    if (setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, device.c_str(), device.length()) == 0) {
        return true;
    }
    if (errno == EPERM || errno == EACCES) {
        return false;
    }
    throw_errno("Failed to bind socket to device " + device);
}

// True when the string is an IPv6 link-local (fe80::/10) literal without %scope suffix.
bool is_link_local_v6_literal(std::string const& addr) {
    in6_addr parsed{};
    return inet_pton(AF_INET6, addr.c_str(), &parsed) == 1 && IN6_IS_ADDR_LINKLOCAL(&parsed);
}

// Returns the socket's address family via getsockname(). Returns AF_UNSPEC if unknown.
sa_family_t get_socket_family(int fd) {
    sockaddr_storage ss{};
    socklen_t len = sizeof(ss);
    if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&ss), &len) < 0) {
        return AF_UNSPEC;
    }
    return ss.ss_family;
}

// Restrict the outgoing interface for unicast packets without requiring CAP_NET_RAW.
// IPv4: IP_UNICAST_IF takes uint32_t (ifindex in network byte order via in_addr layout).
// IPv6: IPV6_UNICAST_IF takes int (ifindex in host byte order).
// Returns true on success; false if the socket family is neither AF_INET nor AF_INET6.
// Throws if the interface lookup fails or if setsockopt fails with a non-permission error.
bool apply_unicast_if(int fd, std::string const& device) {
    unsigned int ifindex = if_nametoindex(device.c_str());
    if (ifindex == 0) {
        throw_errno("if_nametoindex(\"" + device + "\") failed");
    }
    sa_family_t family = get_socket_family(fd);
    if (family == AF_INET) {
        std::uint32_t opt = htonl(ifindex);
        if (setsockopt(fd, IPPROTO_IP, IP_UNICAST_IF, &opt, sizeof(opt)) == 0) {
            return true;
        }
        throw_errno("setsockopt(IP_UNICAST_IF, " + device + ") failed");
    }
    if (family == AF_INET6) {
        int opt = static_cast<int>(ifindex);
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_UNICAST_IF, &opt, sizeof(opt)) == 0) {
            return true;
        }
        throw_errno("setsockopt(IPV6_UNICAST_IF, " + device + ") failed");
    }
    return false;
}

// Steer multicast egress to @p device. SO_BINDTODEVICE and IP[V6]_UNICAST_IF do not
// affect the multicast TX path; the kernel needs IP_MULTICAST_IF / IPV6_MULTICAST_IF
// independently. For IPv6 we additionally populate sin6_scope_id on the destination
// sockaddr so connect()/sendto() can resolve scope bound groups (ff02::/16). For IPv4
// we use ip_mreqn so the interface is selected by index, avoiding the need for the
// iface IPv4 address up front (works even before DHCP has assigned one). Returns
// without action when not a multicast destination or device is empty.
void set_multicast_if(int fd, std::string const& device, struct sockaddr* ai_addr) {
    if (device.empty() || ai_addr == nullptr) {
        return;
    }
    if (ai_addr->sa_family == AF_INET6) {
        auto* sin6 = reinterpret_cast<sockaddr_in6*>(ai_addr);
        if (!IN6_IS_ADDR_MULTICAST(&sin6->sin6_addr)) {
            return;
        }
        unsigned int ifindex = if_nametoindex(device.c_str());
        if (ifindex == 0) {
            throw_errno("if_nametoindex(\"" + device + "\") failed");
        }
        if (setsockopt(fd, IPPROTO_IPV6, IPV6_MULTICAST_IF, &ifindex, sizeof(ifindex)) != 0) {
            throw_errno("setsockopt(IPV6_MULTICAST_IF, " + device + ") failed");
        }
        sin6->sin6_scope_id = ifindex;
        return;
    }
    if (ai_addr->sa_family == AF_INET) {
        auto* sin = reinterpret_cast<sockaddr_in*>(ai_addr);
        if (!IN_MULTICAST(ntohl(sin->sin_addr.s_addr))) {
            return;
        }
        unsigned int ifindex = if_nametoindex(device.c_str());
        if (ifindex == 0) {
            throw_errno("if_nametoindex(\"" + device + "\") failed");
        }
        struct ip_mreqn mreq {};
        mreq.imr_ifindex = static_cast<int>(ifindex);
        if (setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &mreq, sizeof(mreq)) != 0) {
            throw_errno("setsockopt(IP_MULTICAST_IF, " + device + ") failed");
        }
    }
}

// IPv4 source-IP bind to the address belonging to @p device. Used as a fallback
// when SO_BINDTODEVICE is not permitted. @p port == 0 picks an ephemeral port.
void bind_socket_to_interface_address(int fd, std::string const& device, std::uint16_t port) {
    std::string ip = get_interface_address(device);
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_port = htons(port);
    if (inet_pton(AF_INET, ip.c_str(), &local.sin_addr) != 1) {
        throw socket_error("Failed to parse interface address " + ip, EINVAL);
    }
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&local), sizeof(local)) < 0) {
        throw_errno("Fallback bind to interface " + device + " (" + ip + ":" + std::to_string(port) + ") failed");
    }
}
// Device binding without the source-IP fallback. Returns false when only that fallback is left,
// so a caller that still has to bind a port can do both in a single bind().
bool apply_device_binding(int fd, std::string const& device) {
    if (device.empty()) {
        return true;
    }
    if (apply_so_bindtodevice(fd, device)) {
        return true;
    }
    // Try IP[_V6]_UNICAST_IF for outgoing unicast routing without privilege. Works for both
    // IPv4 and IPv6 client sockets.
    return apply_unicast_if(fd, device);
}

// The ports of a range, each once, from a random start and wrapping around.
class source_port_walk {
public:
    explicit source_port_walk(SourcePortRange const& range) : m_range(range) {
        if (range.min == 0 or range.max < range.min) {
            throw socket_error("Invalid source port range", EINVAL);
        }
        static thread_local std::mt19937 generator{std::random_device{}()};
        m_size = range.max - range.min + 1u;
        m_start = std::uniform_int_distribution<std::uint32_t>(0, m_size - 1)(generator);
    }

    // The next untried port, nullopt once every port was tried.
    std::optional<std::uint16_t> next() {
        if (exhausted()) {
            return std::nullopt;
        }
        return static_cast<std::uint16_t>(m_range.min + (m_start + m_tried++) % m_size);
    }

    bool exhausted() const {
        return m_tried == m_size;
    }

    std::string describe() const {
        return std::to_string(m_range.min) + "-" + std::to_string(m_range.max);
    }

private:
    SourcePortRange m_range;
    std::uint32_t m_size{0};
    std::uint32_t m_start{0};
    std::uint32_t m_tried{0};
};

// Bind the next free port of @p walk. @p source_ip empty binds the family wildcard address,
// otherwise that IPv4 address (the source-IP fallback of apply_device_binding).
void bind_source_port(int fd, int family, source_port_walk& walk, std::string const& source_ip) {
    sockaddr_in local4{};
    local4.sin_family = AF_INET;
    local4.sin_addr.s_addr = htonl(INADDR_ANY);
    if (not source_ip.empty() and inet_pton(AF_INET, source_ip.c_str(), &local4.sin_addr) != 1) {
        throw socket_error("Failed to parse interface address " + source_ip, EINVAL);
    }
    sockaddr_in6 local6{};
    local6.sin6_family = AF_INET6;
    local6.sin6_addr = in6addr_any;
    const bool v6 = family == AF_INET6 and source_ip.empty();

    // Every port taken is reported as such.
    int error = EADDRINUSE;
    while (auto const port = walk.next()) {
        local4.sin_port = htons(*port);
        local6.sin6_port = htons(*port);
        const int status = v6 ? ::bind(fd, reinterpret_cast<sockaddr*>(&local6), sizeof(local6))
                              : ::bind(fd, reinterpret_cast<sockaddr*>(&local4), sizeof(local4));
        if (status == 0) {
            return;
        }
        error = errno;
        // Only a taken port is worth the next one, any other cause repeats identically.
        if (error != EADDRINUSE) {
            break;
        }
    }
    throw_error("Failed to bind a source port in " + walk.describe(), error);
}
} // namespace

event::unique_fd open_first_address(addrinfo const* addresses,
                                    std::function<event::unique_fd(addrinfo const&)> const& try_address) {
    std::optional<socket_error> last_socket_error;
    std::optional<std::string> last_failure;
    for (auto* p = addresses; p != nullptr; p = p->ai_next) {
        try {
            return try_address(*p);
        } catch (socket_error const& e) {
            last_socket_error = e;
        } catch (std::exception const& e) {
            last_failure = e.what();
        } catch (...) {
            last_failure = "Unknown failure";
        }
    }
    // A failure without an errno must not hide the cause an earlier address gave.
    if (last_socket_error) {
        throw *last_socket_error;
    }
    if (last_failure) {
        throw socket_error(*last_failure, EIO);
    }
    throw socket_error("No address to open a socket for", EHOSTUNREACH);
}

void bind_socket_to_device(int fd, std::string const& device) {
    if (not apply_device_binding(fd, device)) {
        // Last resort for IPv4 sockets with an unusable family: bind a source IP belonging to the
        // interface (IPv4 only).
        bind_socket_to_interface_address(fd, device, 0);
    }
}

event::unique_fd open_udp_server_socket(std::uint16_t port, std::string const& device) {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    hints.ai_flags = AI_PASSIVE;

    addrinfo* servinfo;

    const auto err = getaddrinfo(nullptr, std::to_string(port).c_str(), &hints, &servinfo);
    if (err) {
        throw_resolver_error(err);
    }

    handle_disposer<addrinfo, freeaddrinfo> addrinfo_disposer(servinfo);

    // open the first possible socket
    for (auto* p = servinfo; p != NULL; p = p->ai_next) {
        auto socket_fd = event::unique_fd(::socket(p->ai_family, p->ai_socktype, p->ai_protocol));
        if (socket_fd == -1) {
            continue;
        }
        set_reuse_address(socket_fd);

        if (!device.empty()) {
            if (!apply_so_bindtodevice(socket_fd, device)) {
                // SO_BINDTODEVICE not permitted: bind to (interface_ip:port) instead of wildcard,
                // so the server only receives traffic addressed to that interface's IPv4.
                bind_socket_to_interface_address(socket_fd, device, port);
                return socket_fd;
            }
        }

        if (bind(socket_fd, p->ai_addr, p->ai_addrlen) == -1) {
            continue;
        }

        return socket_fd;
    }
    throw std::runtime_error(std::string("Could not open a socket for localhost:") + std::to_string(port));
}

event::unique_fd open_udp_client_socket(std::string const& host, std::uint16_t port, std::string const& device) {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;

    addrinfo* servinfo;

    const auto err = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &servinfo);
    if (err) {
        throw_resolver_error(err);
    }

    handle_disposer<addrinfo, freeaddrinfo> addrinfo_disposer(servinfo);

    // open the first possible socket
    int last_error = 0;
    for (auto* p = servinfo; p != NULL; p = p->ai_next) {
        const auto socket_fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);

        if (socket_fd == -1) {
            last_error = errno;
            continue;
        }

        try {
            bind_socket_to_device(socket_fd, device);
            set_multicast_if(socket_fd, device, p->ai_addr);
        } catch (...) {
            close(socket_fd);
            throw;
        }

        if (-1 == ::connect(socket_fd, p->ai_addr, p->ai_addrlen)) {
            // Read before close(), which may overwrite errno.
            last_error = errno;
            close(socket_fd);
            continue;
        }

        return event::unique_fd{socket_fd};
    }

    throw_error(std::string("Could not open a socket for ") + host + ":" + std::to_string(port), last_error);
}

event::unique_fd open_tcp_socket_with_timeout(const std::string& host, std::uint16_t port, unsigned int timeout_ms,
                                              const std::string& device,
                                              std::optional<SourcePortRange> const& source_ports) {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* servinfo;

    const auto err = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &servinfo);
    if (err) {
        throw_resolver_error(err);
    }

    handle_disposer<addrinfo, freeaddrinfo> addrinfo_disposer(servinfo);

    auto const what = std::string("Could not open a socket for ") + host + ":" + std::to_string(port);
    return open_first_address(servinfo, [&](addrinfo const& address) {
        std::optional<source_port_walk> walk;
        if (source_ports.has_value()) {
            walk.emplace(*source_ports);
        }
        // Each round takes at least one port of the walk, so the range size bounds the rounds.
        int connect_refusals{0};
        while (true) {
            event::unique_fd socket_fd(::socket(address.ai_family, address.ai_socktype, address.ai_protocol));
            if (socket_fd == -1) {
                throw_errno(what);
            }
            // A binding failure may be specific to this address (its family, a port taken there), so
            // the next address is still worth a try.
            // A device that fell back to a source-IP bind() cannot be bound a second time:
            // address and port go into one bind().
            const bool device_bound = apply_device_binding(socket_fd, device);
            if (walk.has_value()) {
                // A port of an earlier connection to the same peer may still sit in TIME_WAIT.
                int const enable{1};
                if (::setsockopt(socket_fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable)) != 0) {
                    throw_errno("setsockopt(SO_REUSEADDR) failed");
                }
                bind_source_port(socket_fd, address.ai_family, *walk,
                                 device_bound ? std::string{} : get_interface_address(device));
            } else if (not device_bound) {
                bind_socket_to_interface_address(socket_fd, device, 0);
            }
            // connect_with_timeout forwards the genuine errno.
            if (-1 != connect_with_timeout(socket_fd, address.ai_addr, address.ai_addrlen, timeout_ms)) {
                return socket_fd;
            }
            const int error = errno;
            // EADDRNOTAVAIL: the bound port's connection to this peer still exists (TIME_WAIT
            // towards a peer without TCP timestamps), or the route has no usable source address.
            // The first is worth the next port on a fresh socket, the failed one cannot connect
            // again. The second fails on every port, so a few refusals in a row end the walk.
            constexpr int max_connect_refusals{8};
            if (error != EADDRNOTAVAIL or not walk.has_value() or walk->exhausted() or
                ++connect_refusals > max_connect_refusals) {
                throw_error(what, error);
            }
        }
    });
}

event::unique_fd open_tcp_socket(const std::string& host, std::uint16_t port, const std::string& device) {
    struct addrinfo hints {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    addrinfo* servinfo;

    const auto err = getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &servinfo);
    if (err) {
        throw_resolver_error(err);
    }

    handle_disposer<addrinfo, freeaddrinfo> addrinfo_disposer(servinfo);

    // open the first possible socket
    for (auto* p = servinfo; p != NULL; p = p->ai_next) {
        const auto socket_fd = ::socket(p->ai_family, p->ai_socktype, p->ai_protocol);

        if (socket_fd == -1)
            continue;

        try {
            bind_socket_to_device(socket_fd, device);
        } catch (...) {
            close(socket_fd);
            throw;
        }

        if (-1 == connect(socket_fd, p->ai_addr, p->ai_addrlen)) {
            close(socket_fd);
            continue;
        }

        return event::unique_fd{socket_fd};
    }

    throw std::runtime_error(std::string("Could not open a socket for ") + host + ":" + std::to_string(port));
}

event::unique_fd open_tcp_server_socket(std::string const& bind_addr, std::uint16_t port, bool ipv6_only) {
    const bool is_ipv6 = ipv6_only || (bind_addr.find(':') != std::string::npos);
    const int family = is_ipv6 ? AF_INET6 : AF_INET;

    const int raw_fd = ::socket(family, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (raw_fd < 0) {
        throw std::runtime_error(std::string("open_tcp_server_socket socket(): ") + std::strerror(errno));
    }
    // Own the fd immediately so any throw below auto-closes it.
    event::unique_fd fd(raw_fd);

    const int opt = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) != 0) {
        throw std::runtime_error(std::string("open_tcp_server_socket setsockopt(SO_REUSEADDR): ") +
                                 std::strerror(errno));
    }
    if (::setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt)) != 0) {
        throw std::runtime_error(std::string("open_tcp_server_socket setsockopt(SO_REUSEPORT): ") +
                                 std::strerror(errno));
    }

    if (is_ipv6) {
        const int v6only = ipv6_only ? 1 : 0;
        if (::setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) != 0) {
            throw std::runtime_error(std::string("open_tcp_server_socket setsockopt(IPV6_V6ONLY): ") +
                                     std::strerror(errno));
        }
    }

    sockaddr_storage sa{};
    socklen_t sa_len = 0;
    if (is_ipv6) {
        auto* sa6 = reinterpret_cast<sockaddr_in6*>(&sa);
        sa6->sin6_family = AF_INET6;
        sa6->sin6_port = htons(port);
        if (::inet_pton(AF_INET6, bind_addr.c_str(), &sa6->sin6_addr) != 1) {
            throw std::runtime_error(std::string("open_tcp_server_socket inet_pton IPv6: ") + bind_addr);
        }
        sa_len = sizeof(sockaddr_in6);
    } else {
        auto* sa4 = reinterpret_cast<sockaddr_in*>(&sa);
        sa4->sin_family = AF_INET;
        sa4->sin_port = htons(port);
        if (::inet_pton(AF_INET, bind_addr.c_str(), &sa4->sin_addr) != 1) {
            throw std::runtime_error(std::string("open_tcp_server_socket inet_pton IPv4: ") + bind_addr);
        }
        sa_len = sizeof(sockaddr_in);
    }

    if (::bind(fd, reinterpret_cast<sockaddr*>(&sa), sa_len) != 0) {
        throw std::runtime_error(std::string("open_tcp_server_socket bind(): ") + std::strerror(errno));
    }

    if (::listen(fd, SOMAXCONN) != 0) {
        throw std::runtime_error(std::string("open_tcp_server_socket listen(): ") + std::strerror(errno));
    }

    return fd;
}

#ifndef EVEREST_NO_PACKET_IGNORE_OUTGOING
event::unique_fd open_raw_promiscuous_socket(std::string const& if_name) {
    auto const socket_fd = ::socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (socket_fd == -1) {
        auto msg = build_errno_string("Could not open raw socket");
        throw std::runtime_error(msg);
    }

    int const if_index = if_nametoindex(if_name.c_str());
    if (if_index == 0) {
        close(socket_fd);
        throw std::runtime_error("Invalid interface name: " + if_name);
    }

    int ignore_out = 1;
    if (setsockopt(socket_fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &ignore_out, sizeof(ignore_out)) == -1) {
        auto msg = build_errno_string("Could not set PACKET_IGNORE_OUTGOING for " + if_name);
        close(socket_fd);
        throw std::runtime_error(msg);
    }

    struct sockaddr_ll sll;
    std::memset(&sll, 0, sizeof(sll));
    sll.sll_family = AF_PACKET;
    sll.sll_ifindex = if_index;
    sll.sll_protocol = htons(ETH_P_ALL);

    if (::bind(socket_fd, (struct sockaddr*)&sll, sizeof(sll)) == -1) {
        auto msg = build_errno_string("Could not bind socket to " + if_name);
        close(socket_fd);
        throw std::runtime_error(msg);
    }

    struct packet_mreq mreq;
    std::memset(&mreq, 0, sizeof(mreq));
    mreq.mr_ifindex = if_nametoindex(if_name.c_str());
    mreq.mr_type = PACKET_MR_PROMISC;
    auto error = setsockopt(socket_fd, SOL_PACKET, PACKET_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
    if (error) {
        auto msg = build_errno_string("Cannot set 'PROMISCUOUS MODE' for '" + if_name + "'");
        close(socket_fd);
        throw std::runtime_error(msg);
    }
    return event::unique_fd(socket_fd);
}
#endif

void enable_tcp_no_delay(int fd) {
    socklen_t enable = 1;
    auto err = setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enable, sizeof(enable));

    if (err) {
        throw std::runtime_error("Failed to setsockopt(TCP_NODELAY)");
    }
}

void set_non_blocking(int fd) {
    const auto err = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);

    if (err) {
        throw std::runtime_error("Failed to fcntl(O_NONBLOCK)");
    }
}

void set_keepalive(int fd, bool enable) {
    socklen_t value = static_cast<int>(enable);
    auto err = setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &value, sizeof(value));

    if (err) {
        throw std::runtime_error("Failed to setsockopt(SO_KEEPALIVE)");
    }
}

void set_tcp_keepalive(int fd, uint32_t count, uint32_t idle_s, uint32_t intval_s) {
    set_keepalive(fd, true);
    auto err = setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
    if (err) {
        throw std::runtime_error("Failed to setsockopt(TCP_KEEPCNT)");
    }
    err = setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle_s, sizeof(idle_s));
    if (err) {
        throw std::runtime_error("Failed to setsockopt(TCP_KEEPIDLE)");
    }
    err = setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &intval_s, sizeof(intval_s));
    if (err) {
        throw std::runtime_error("Failed to setsockopt(TCP_INTVL)");
    }
}

void set_tcp_user_timeout(int fd, uint32_t to_ms) {
    auto err = setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &to_ms, sizeof(to_ms));

    if (err) {
        throw std::runtime_error("Failed to setsockopt(TCP_USER_TIMEOUT)");
    }
}

void set_socket_send_buffer_to_min(int fd) {
    int sndbuf = 0;
    auto err = setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));

    if (err) {
        throw std::runtime_error("Failed to setsockopt(SO_SNDBUF)");
    }
}

bool grow_socket_receive_buffer(int fd, int bytes) {
    auto const large_enough = [&]() {
        int current = 0;
        socklen_t len = sizeof(current);
        // The kernel doubles the requested size to cover its own overhead and reports the doubled one.
        return ::getsockopt(fd, SOL_SOCKET, SO_RCVBUF, &current, &len) == 0 and current / 2 >= bytes;
    };
    if (large_enough()) {
        return true;
    }
    if (::setsockopt(fd, SOL_SOCKET, SO_RCVBUFFORCE, &bytes, sizeof(bytes)) != 0) {
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes));
    }
    return large_enough();
}

bool is_send_backpressure(int error) {
    return error == EAGAIN or error == EWOULDBLOCK or error == EINTR or error == ENOBUFS;
}

int send_failure_code(int error) {
    return is_send_backpressure(error) ? 0 : error;
}

int get_pending_error(int fd) {
    int error = 0;
    socklen_t errlen = sizeof(error);
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (void*)&error, &errlen)) {
        return errno;
    }
    return error;
}

int consume_poll_error(int fd, event::poll_events kind, int fallback) {
    int so_error = 0;
    socklen_t len = sizeof(so_error);
    // Consumes the pending socket error. Non sockets fail here and fall through.
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len) == 0 and so_error != 0) {
        return so_error;
    }
    if (fallback != 0) {
        return fallback;
    }
    return kind == event::poll_events::hungup ? ENOTCONN : EIO;
}

bool is_tcp_socket_alive(int sock_fd) {
    char buffer[1];
    ssize_t bytes_peeked = recv(sock_fd, buffer, sizeof(buffer), MSG_PEEK | MSG_DONTWAIT);

    if (bytes_peeked == -1) {
        return errno == EAGAIN || errno == EWOULDBLOCK;
    }
    return bytes_peeked not_eq 0;
}

void bring_device_up(int sock_fd, std::string const& dev_name) {
    struct ifreq ifr;
    set_ifr_name(ifr, dev_name);

    if (ioctl(sock_fd, SIOCGIFFLAGS, &ifr) == -1) {
        throw std::runtime_error(std::string("Failed to get device flags for ") + dev_name + ": " + strerror(errno));
    }

    ifr.ifr_flags |= IFF_UP;

    if (ioctl(sock_fd, SIOCSIFFLAGS, &ifr) == -1) {
        throw std::runtime_error(std::string("Failed to bring device UP: ") + dev_name + ": " + strerror(errno));
    }
}

void set_ip_address(int sock_fd, std::string const& dev_name, std::string const& ip_address_str) {
    struct ifreq ifr;
    set_ifr_name(ifr, dev_name);

    struct sockaddr_in* sin = reinterpret_cast<struct sockaddr_in*>(&ifr.ifr_addr);
    sin->sin_family = AF_INET;

    if (inet_pton(AF_INET, ip_address_str.c_str(), &sin->sin_addr) <= 0) {
        throw std::runtime_error(std::string("Invalid IP address format: ") + ip_address_str +
                                 " (Error: " + strerror(errno) + ")");
    }

    if (ioctl(sock_fd, SIOCSIFADDR, &ifr) == -1) {
        throw std::runtime_error(std::string("Failed to set IP address ") + ip_address_str + " on " + dev_name + ": " +
                                 strerror(errno));
    }
}

void set_netmask(int sock_fd, std::string const& dev_name, std::string const& netmask_str) {
    struct ifreq ifr;
    set_ifr_name(ifr, dev_name);

    struct sockaddr_in* sin = reinterpret_cast<struct sockaddr_in*>(&ifr.ifr_netmask);
    sin->sin_family = AF_INET;

    if (inet_pton(AF_INET, netmask_str.c_str(), &sin->sin_addr) <= 0) {
        throw std::runtime_error(std::string("Invalid netmask format: ") + netmask_str + " (Error: " + strerror(errno) +
                                 ")");
    }

    if (ioctl(sock_fd, SIOCSIFNETMASK, &ifr) == -1) {
        throw std::runtime_error(std::string("Failed to set netmask ") + netmask_str + " on " + dev_name + ": " +
                                 strerror(errno));
    }
}

void set_mtu(int sock_fd, std::string const& dev_name, int mtu) {
    struct ifreq ifr;
    set_ifr_name(ifr, dev_name);
    ifr.ifr_mtu = mtu;

    if (ioctl(sock_fd, SIOCSIFMTU, &ifr) == -1) {
        throw std::runtime_error(std::string("Failed to set MTU to ") + std::to_string(mtu) + " on " + dev_name + ": " +
                                 strerror(errno));
    }
}

event::unique_fd create_tap_device(std::string const& desired_device_name) {
    event::unique_fd tap_fd(::open("/dev/net/tun", O_RDWR));
    if (!tap_fd.is_fd()) {
        throw std::runtime_error(std::string("Unable to open /dev/net/tun: ") + strerror(errno));
    }
    if (desired_device_name.empty()) {
        throw std::runtime_error("create_tap_device: No device name provided. ");
    }

    struct ifreq ifr;
    set_ifr_name(ifr, desired_device_name);
    ifr.ifr_flags = IFF_TAP | IFF_NO_PI;

    if (ioctl(tap_fd, TUNSETIFF, &ifr) == -1) {
        if (errno == EEXIST) {
            throw std::runtime_error(std::string("TAP device name is not available: '") + desired_device_name +
                                     "': " + strerror(errno));

        } else {
            throw std::runtime_error(std::string("Unable to create TAP device '") + desired_device_name +
                                     "': " + strerror(errno));
        }
    }

    return tap_fd;
}

event::unique_fd open_control_socket() {
    event::unique_fd sock_fd(::socket(AF_INET, SOCK_DGRAM, 0));
    if (!sock_fd.is_fd()) {
        throw std::runtime_error(std::string("Unable to open control socket: ") + strerror(errno));
    }
    return sock_fd;
}

bool configure_tap_device_properties(int tap_fd, std::string const& dev_name, std::string const& ip_addr_str,
                                     std::string const& netmask_str, int mtu) {
    event::unique_fd control_sock_fd = open_control_socket();

    try {
        bring_device_up(control_sock_fd, dev_name);
        set_ip_address(control_sock_fd, dev_name, ip_addr_str);
        set_netmask(control_sock_fd, dev_name, netmask_str);
        set_mtu(control_sock_fd, dev_name, mtu);
        set_non_blocking(tap_fd);
    } catch (...) {
        return false;
    }
    return true;
}

int get_socket_flags(int fd) {
    int result = fcntl(fd, F_GETFL, 0);
    if (result < 0) {
        throw std::runtime_error(std::string("Get flags for socket Error: ") + strerror(errno) + ")");
    }
    return result;
}

void set_socket_flags(int fd, int flags) {
    int result = fcntl(fd, F_SETFL, flags);
    if (result < 0) {
        throw std::runtime_error(std::string("Set flags for socket Error: ") + strerror(errno) + ")");
    }
}

int poll_for_timeout_once(int fd, uint32_t timeout_ms) {
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLOUT;
    struct pollfd pfds[] = {pfd};
    return poll(pfds, 1, timeout_ms);
}

int poll_until_timeout(int fd, uint32_t timeout_ms) {
    int result = 0;
    auto init_time = std::chrono::steady_clock::now();
    do {
        auto remaining_ms = get_remaining_time_ms(init_time, timeout_ms);
        if (remaining_ms < 0) {
            result = 0;
            break;
        }
        result = poll_for_timeout_once(fd, remaining_ms);
        if (result > 0) {
            errno = get_pending_error(fd);
            if (errno != 0) {
                result = -1;
            }
        }
    } while (result == -1 && errno == EINTR);
    if (result == 0) {
        errno = ETIMEDOUT;
        result = -1;
    }
    return result;
}

int connect_with_timeout_impl(int sockfd, const struct sockaddr* addr, socklen_t addrlen, unsigned int timeout_ms) {
    int result = 0;
    int original_flags = get_socket_flags(sockfd);
    set_non_blocking(sockfd);
    if (connect(sockfd, addr, addrlen) < 0) {
        if ((errno != EWOULDBLOCK) && (errno != EINPROGRESS)) {
            result = -1;
        } else {
            result = poll_until_timeout(sockfd, timeout_ms);
        }
    }
    set_socket_flags(sockfd, original_flags);
    return result;
}

int connect_with_timeout(int fd, const struct sockaddr* addr, uint32_t addrlen, unsigned int timeout_ms) {
    auto result = 0;
    try {
        result = connect_with_timeout_impl(fd, addr, addrlen, timeout_ms);
    } catch (...) {
        result = -1;
    }
    return result;
}

std::string get_interface_address(std::string const& name) {
    if (name.empty()) {
        return "";
    }

    struct ifaddrs* ifaddr{nullptr};
    struct ifaddrs* ifa{nullptr};
    if (getifaddrs(&ifaddr) == -1) {
        throw_errno("Cannot get interfaces");
    }

    handle_disposer<ifaddrs, freeifaddrs> ifaddr_disposer(ifaddr);

    for (ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == nullptr || ifa->ifa_addr->sa_family != AF_INET) {
            continue;
        }
        if (name == ifa->ifa_name) {
            char host[NI_MAXHOST];
            getnameinfo(ifa->ifa_addr, sizeof(struct sockaddr_in), host, NI_MAXHOST, NULL, 0, NI_NUMERICHOST);
            return host;
            break;
        }
    }

    throw socket_error("Interface: " + name + " not found or has no IPv4", EADDRNOTAVAIL);
}

std::vector<if_info> get_all_interfaces() {
    struct ifaddrs* ifaddr{nullptr};
    if (getifaddrs(&ifaddr) == -1) {
        throw std::runtime_error("Cannot get interfaces: " + std::string(strerror(errno)));
    }

    handle_disposer<ifaddrs, freeifaddrs> ifaddr_disposer(ifaddr);

    std::vector<if_info> interfaces;
    auto entry_for = [&](char const* name) -> if_info& {
        auto it = std::find_if(interfaces.begin(), interfaces.end(), [&](auto const& e) { return e.name == name; });
        if (it != interfaces.end()) {
            return *it;
        }
        interfaces.push_back({name, "", ""});
        return interfaces.back();
    };

    for (auto* ifa = ifaddr; ifa != nullptr; ifa = ifa->ifa_next) {
        if (ifa->ifa_addr == nullptr) {
            continue;
        }
        auto const family = ifa->ifa_addr->sa_family;
        if (family == AF_INET) {
            auto& entry = entry_for(ifa->ifa_name);
            if (not entry.ipv4.empty()) {
                continue;
            }
            char host[INET_ADDRSTRLEN]{};
            auto const* sin = reinterpret_cast<sockaddr_in const*>(ifa->ifa_addr);
            if (inet_ntop(AF_INET, &sin->sin_addr, host, sizeof(host))) {
                entry.ipv4 = host;
            }
        } else if (family == AF_INET6) {
            auto& entry = entry_for(ifa->ifa_name);
            auto const* sin6 = reinterpret_cast<sockaddr_in6 const*>(ifa->ifa_addr);
            // prefer a global address; keep a link-local one only until a global shows up
            if (not entry.ipv6.empty() &&
                (not is_link_local_v6_literal(entry.ipv6) || IN6_IS_ADDR_LINKLOCAL(&sin6->sin6_addr))) {
                continue;
            }
            char host[INET6_ADDRSTRLEN]{};
            if (inet_ntop(AF_INET6, &sin6->sin6_addr, host, sizeof(host))) {
                entry.ipv6 = host;
            }
        }
    }
    return interfaces;
}

event::unique_fd open_udp_unconnected_socket(udp::endpoint const& target, std::string const& iface,
                                             std::optional<SourcePortRange> const& source_ports) {
    const auto family = target.family();
    if (family != AF_INET && family != AF_INET6) {
        throw std::runtime_error("open_udp_unconnected_socket: target has no usable address family");
    }

    event::unique_fd sock(::socket(family, SOCK_DGRAM, 0));
    if (not sock.is_fd()) {
        throw std::runtime_error(build_errno_string("socket(SOCK_DGRAM) failed"));
    }
    set_non_blocking(sock);

    // Wildcard bind on the target's family, ephemeral port unless a range is given. RX is by
    // destination address and port; interface confinement (if any) comes from the options below.
    if (source_ports.has_value()) {
        source_port_walk walk(*source_ports);
        bind_source_port(sock, family, walk, {});
    } else if (family == AF_INET6) {
        sockaddr_in6 local{};
        local.sin6_family = AF_INET6;
        local.sin6_addr = in6addr_any;
        if (::bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
            throw std::runtime_error(build_errno_string("bind([::]:0) failed"));
        }
    } else {
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        if (::bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
            throw std::runtime_error(build_errno_string("bind(0.0.0.0:0) failed"));
        }
    }

    const std::string& device = iface.empty() ? target.iface() : iface;

    // Best-effort link confinement. Not required for the unicast-reply RX path
    // (delivery is by destination address and port on the wildcard bind).
    // Defense-in-depth only on multi-NIC hosts; unprivileged failure is tolerated.
    if (not device.empty()) {
        try {
            bind_socket_to_device(sock, device);
        } catch (const std::exception&) {
            // ignore: multicast TX interface is pinned by set_multicast_if below
        }
    }

    // Pin multicast egress to the chosen interface (no-op for unicast targets).
    // A mutable copy is required: set_multicast_if writes sin6_scope_id, which
    // is irrelevant here since the socket option is what matters.
    sockaddr_storage ss{};
    std::memcpy(&ss, target.sa(), target.sa_len());
    set_multicast_if(sock, device, reinterpret_cast<sockaddr*>(&ss));

    // No ::connect(), no group join: a connected datagram socket would drop a
    // unicast reply whose source differs from the configured target; a group
    // join is a receiver-side concern and is not needed to send to the group.
    return sock;
}

event::unique_fd open_udp_dualstack_server_socket(std::uint16_t port, std::string const& device) {
    event::unique_fd sock(::socket(AF_INET6, SOCK_DGRAM, 0));
    if (not sock.is_fd() && errno == EAFNOSUPPORT) {
        // IPv6 unavailable on this host: v4-only fallback.
        event::unique_fd v4(::socket(AF_INET, SOCK_DGRAM, 0));
        if (not v4.is_fd()) {
            throw std::runtime_error(build_errno_string("socket(AF_INET, SOCK_DGRAM) failed"));
        }
        set_reuse_address(v4);
        set_non_blocking(v4);
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        local.sin_port = htons(port);
        if (::bind(v4, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
            throw std::runtime_error(build_errno_string("bind(0.0.0.0:" + std::to_string(port) + ") failed"));
        }
        if (not device.empty()) {
            try {
                bind_socket_to_device(v4, device);
            } catch (const std::exception&) {
                // best-effort; wildcard bind retained
            }
        }
        return v4;
    }

    if (not sock.is_fd()) {
        throw std::runtime_error(build_errno_string("socket(AF_INET6, SOCK_DGRAM) failed"));
    }
    int v6only = 0;
    if (setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) < 0) {
        throw std::runtime_error(build_errno_string("setsockopt(IPV6_V6ONLY=0) failed"));
    }
    set_reuse_address(sock);
    set_non_blocking(sock);
    sockaddr_in6 local{};
    local.sin6_family = AF_INET6;
    local.sin6_addr = in6addr_any;
    local.sin6_port = htons(port);
    if (::bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
        throw std::runtime_error(build_errno_string("bind([::]:" + std::to_string(port) + ") failed"));
    }
    if (not device.empty()) {
        try {
            bind_socket_to_device(sock, device);
        } catch (const std::exception&) {
            // best-effort; wildcard bind retained
        }
    }
    return sock;
}

event::unique_fd open_udp_multicast_socket(std::string const& multicast_group, std::uint16_t port,
                                           std::string interface_address, std::string listen_address,
                                           bool reuse_address, bool reuse_port) {
    auto sock = event::unique_fd(::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP));
    set_non_blocking(sock);
    if (reuse_address) {
        set_reuse_address(sock);
    }
    if (reuse_port) {
        set_reuse_port(sock);
    }

    bind_socket_ip4(sock, listen_address, port);
    set_udp_multicast(sock, multicast_group, interface_address);
    return sock;
}

event::unique_fd open_mdns_socket(std::string const& interface_name) {
    auto ip = get_interface_address(interface_name);
    auto sock = open_udp_multicast_socket(mdns::mdns_multicast_ipv4, mdns::mdns_port, ip, "0.0.0.0", true, true);
    if (setsockopt(sock, SOL_SOCKET, SO_BINDTODEVICE, interface_name.c_str(), interface_name.length()) < 0) {
        throw std::runtime_error("Failed to bind socket to device " + interface_name + " -> " + strerror(errno));
    }
    return sock;
}

event::unique_fd open_mdns_socket6(std::string const& interface_name) {
    event::unique_fd sock(::socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP));
    if (not sock.is_fd()) {
        throw std::runtime_error(build_errno_string("socket(AF_INET6, SOCK_DGRAM) failed"));
    }
    // v6-transport only; the IPv4 mDNS traffic is handled by a separate open_mdns_socket
    int v6only = 1;
    if (setsockopt(sock, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only)) < 0) {
        throw std::runtime_error(build_errno_string("setsockopt(IPV6_V6ONLY=1) failed"));
    }
    set_non_blocking(sock);
    // reuse flags must be set before bind: other mDNS stacks (avahi, resolved) share the mDNS port
    set_reuse_address(sock);
    set_reuse_port(sock);

    sockaddr_in6 local{};
    local.sin6_family = AF_INET6;
    local.sin6_addr = in6addr_any;
    local.sin6_port = htons(mdns::mdns_port);
    if (::bind(sock, reinterpret_cast<sockaddr*>(&local), sizeof(local)) < 0) {
        throw std::runtime_error(build_errno_string("bind([::]:" + std::to_string(mdns::mdns_port) + ") failed"));
    }

    unsigned int const ifindex = if_nametoindex(interface_name.c_str());
    if (ifindex == 0) {
        throw std::runtime_error(build_errno_string("if_nametoindex(\"" + interface_name + "\") failed"));
    }
    ipv6_mreq mreq{};
    if (inet_pton(AF_INET6, mdns::mdns_multicast_ipv6, &mreq.ipv6mr_multiaddr) != 1) {
        throw std::runtime_error(std::string("inet_pton(") + mdns::mdns_multicast_ipv6 + ") failed");
    }
    mreq.ipv6mr_interface = ifindex;
    if (setsockopt(sock, IPPROTO_IPV6, IPV6_JOIN_GROUP, &mreq, sizeof(mreq)) < 0) {
        throw std::runtime_error(build_errno_string(std::string("setsockopt(IPV6_JOIN_GROUP, ") +
                                                    mdns::mdns_multicast_ipv6 + "%" + interface_name + ") failed"));
    }
    if (setsockopt(sock, IPPROTO_IPV6, IPV6_MULTICAST_IF, &ifindex, sizeof(ifindex)) < 0) {
        throw std::runtime_error(build_errno_string("setsockopt(IPV6_MULTICAST_IF, " + interface_name + ") failed"));
    }
    // RFC 6762 section 11: mDNS senders SHOULD use a hop limit of 255
    int hops = 255;
    if (setsockopt(sock, IPPROTO_IPV6, IPV6_MULTICAST_HOPS, &hops, sizeof(hops)) < 0) {
        throw std::runtime_error(build_errno_string("setsockopt(IPV6_MULTICAST_HOPS) failed"));
    }
    if (setsockopt(sock, SOL_SOCKET, SO_BINDTODEVICE, interface_name.c_str(), interface_name.length()) < 0) {
        throw std::runtime_error("Failed to bind socket to device " + interface_name + " -> " + strerror(errno));
    }
    return sock;
}

void set_reuse_address(int fd) {
    socklen_t enable = 1;
    auto err = setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof(enable));
    if (err) {
        throw std::runtime_error("Failed to setsockopt(SO_REUSEADDRE)");
    }
}

void set_reuse_port(int fd) {
#ifdef SO_REUSEPORT
    socklen_t enable = 1;
    auto err = setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &enable, sizeof(enable));
    if (err) {
        throw std::runtime_error("Failed to setsockopt(SO_REUSEADDRE)");
    }
#endif
}

void bind_socket_ip4(int fd, std::string const& ip, std::uint16_t port) {
    sockaddr_in local_bind_addr{};
    int result = inet_pton(AF_INET, ip.c_str(), &local_bind_addr.sin_addr.s_addr);
    if (result not_eq 1) {
        throw std::runtime_error("Invalid IP address: " + ip);
    }

    local_bind_addr.sin_family = AF_INET;
    local_bind_addr.sin_port = htons(port);
    local_bind_addr.sin_addr.s_addr = ip_to_s_addr(ip);
    if (bind(fd, (struct sockaddr*)&local_bind_addr, sizeof(local_bind_addr)) < 0) {
        throw std::runtime_error("Cannot bind socket to " + ip + ":" + std::to_string(port) + " -> " + strerror(errno));
    }
}

void set_udp_multicast(int fd, std::string const& multicast_ip, std::string const& interface_ip) {
    struct in_addr out_addr;
    out_addr.s_addr = inet_addr(interface_ip.c_str());

    auto err = setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, (char*)&out_addr, sizeof(out_addr));
    if (err) {
        throw std::runtime_error("Failed to setsockopt(IP_MULTICAST_IF)");
    }

    ip_mreq mreq;
    mreq.imr_multiaddr.s_addr = ip_to_s_addr(multicast_ip);
    mreq.imr_interface.s_addr = ip_to_s_addr(interface_ip);
    err = setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq));
    if (err) {
        throw std::runtime_error("Failed to setsockopt(IP_ADD_MEMBERSHIP)");
    }
}

std::uint32_t ip_to_s_addr(std::string const& ip) {
    std::uint32_t s_addr;
    int result = inet_pton(AF_INET, ip.c_str(), &s_addr);
    if (result not_eq 1) {
        throw std::runtime_error("Invalid IP address: " + ip);
    }
    return s_addr;
}

MacAddress get_mac_address(int fd, std::string const& if_name) {
    struct ifreq ifr;
    std::memset(&ifr, 0, sizeof(ifr));
    std::strncpy(ifr.ifr_name, if_name.c_str(), IFNAMSIZ - 1);

    if (ioctl(fd, SIOCGIFHWADDR, &ifr) == -1) {
        throw std::runtime_error("Cannot get MAC address for interface: " + if_name + " with given socket");
    }

    MacAddress addr;
    std::memcpy(addr.data(), ifr.ifr_hwaddr.sa_data, 6);
    return addr;
}

MacAddress get_mac_address(std::string const& if_name) {
    // dummy socket for ioctl
    auto temp_fd = event::unique_fd(::socket(AF_INET, SOCK_DGRAM, 0));
    if (not temp_fd.is_fd()) {
        throw std::runtime_error("Cannot get MAC address for interface: " + if_name + ". Failed to open dummy socket");
    }

    try {
        auto addr = get_mac_address(temp_fd, if_name);
        return addr;

    } catch (std::exception const& e) {
        throw std::runtime_error("Cannot get MAC address for interface: " + if_name + ": " + e.what());
    }
}

} // namespace socket

} // namespace everest::lib::io
