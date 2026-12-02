// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <everest/tls/tls.hpp>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>

#include <iso15118/config.hpp>
#include <iso15118/io/connection_ssl.hpp>
#include <iso15118/io/logging.hpp>
#include <iso15118/io/poll_manager.hpp>
#include <iso15118/io/sha_hash.hpp>

namespace iso15118::io {
struct ConnectionSSLTestAccess {
    static tls::Connection& get(ConnectionSSL& connection) {
        return connection.tls_connection();
    }
};
} // namespace iso15118::io

using namespace std::chrono_literals;

namespace {

constexpr auto LOOPBACK_IFACE = "lo";
constexpr auto SERVER_PORT = 50000;
constexpr auto DEFAULT_PW = "123456";
constexpr auto SECC_CHAIN = "pki/certs/client/cso/CPO_CERT_CHAIN.pem";
constexpr auto SECC_KEY = "pki/certs/client/cso/SECC_LEAF.key";
// secp521r1 SECC leaf as ISO 15118-20 mandates for the TLS 1.3 server certificate, same CPO sub-CAs
constexpr auto SECC_CHAIN_20 = "pki/certs/client/cso/CPO_CERT_CHAIN_20.pem";
constexpr auto SECC_KEY_20 = "pki/certs/client/cso/SECC_LEAF_20.key";
constexpr auto V2G_ROOT = "pki/certs/ca/v2g/V2G_ROOT_CA.pem";
constexpr auto OEM_ROOT = "pki/certs/ca/oem/OEM_ROOT_CA.pem";
constexpr auto VEHICLE_LEAF_PEM = "pki/certs/client/vehicle/VEHICLE_LEAF.pem";
constexpr auto VEHICLE_LEAF_KEY = "pki/certs/client/vehicle/VEHICLE_LEAF.key";
constexpr auto VEHICLE_CHAIN = "pki/certs/ca/vehicle/VEHICLE_CERT_CHAIN.pem";
// OEM provisioning chain: trusts up to OEM_ROOT only, NOT the V2G root. Used to
// exercise the MO root acting as an additional TLS verify anchor on the server.
constexpr auto OEM_CHAIN = "pki/certs/ca/oem/OEM_CERT_CHAIN.pem";
constexpr auto OEM_LEAF_KEY = "pki/certs/client/oem/OEM_LEAF.key";

// Without this the server thread can be killed by SIGPIPE when the synthetic client
// closes first and the server still has a NewSessionTicket queued.
struct IgnoreSigpipe {
    IgnoreSigpipe() {
        ::signal(SIGPIPE, SIG_IGN);
    }
};
const IgnoreSigpipe g_ignore_sigpipe{};

iso15118::config::SSLConfig make_ssl_config(bool enable_keylog, const std::filesystem::path& keylog_dir,
                                            bool enforce_tls_1_3) {
    std::vector<iso15118::config::ChainConfig> chains;
    chains.push_back(iso15118::config::ChainConfig{
        SECC_CHAIN,
        SECC_KEY,
        DEFAULT_PW,
        {},
    });
    return iso15118::config::SSLConfig{
        iso15118::config::CertificateBackend::EVEREST_LAYOUT,
        {},
        std::move(chains),
        V2G_ROOT,
        OEM_ROOT,
        false,
        enable_keylog,
        enforce_tls_1_3,
        keylog_dir,
    };
}

// Compute SHA-512 over the DER encoding of the leaf cert in a PEM file. Matches what
// X509_digest(peer, EVP_sha512(), ...) produces on the server side.
iso15118::io::sha512_hash_t sha512_of_pem_leaf(const std::string& pem_path) {
    auto bio = BIO_new_file(pem_path.c_str(), "r");
    REQUIRE(bio != nullptr);
    auto* x509 = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    REQUIRE(x509 != nullptr);

    iso15118::io::sha512_hash_t out{};
    unsigned int len = 0;
    const auto ok = X509_digest(x509, EVP_sha512(), out.data(), &len);
    X509_free(x509);
    REQUIRE(ok == 1);
    REQUIRE(len == out.size());
    return out;
}

struct ClientResult {
    bool handshake_ok{false};
    std::string error;
    bool tls_1_3{false};
    std::string read_payload;
    std::string server_key_group; //!< EC curve of the server leaf presented in the handshake
    // Filled in when the client waits for the server to close first.
    int read_after_server_close{-1};
    int ssl_error_after_server_close{SSL_ERROR_NONE};
    ssize_t recv_after_server_close{-1};
};

struct FdGuard {
    explicit FdGuard(int fd_in) : fd(fd_in) {
    }
    FdGuard(const FdGuard&) = delete;
    FdGuard& operator=(const FdGuard&) = delete;
    ~FdGuard() {
        if (fd >= 0) {
            ::close(fd);
        }
    }
    const int fd;
};

using SslCtxPtr = std::unique_ptr<SSL_CTX, decltype(&SSL_CTX_free)>;
using SslPtr = std::unique_ptr<SSL, decltype(&SSL_free)>;

// Drive a synthetic OpenSSL client over TCP/IPv6 loopback. Optionally present a client cert.
ClientResult run_tls_client(const std::string& send_payload, std::size_t expect_recv, bool present_client_cert,
                            bool enforce_tls_1_3, bool force_tls_1_2 = false, const char* client_chain = VEHICLE_CHAIN,
                            const char* client_key = VEHICLE_LEAF_KEY, bool await_server_close = false,
                            std::function<void(SSL*, int)> before_server_close = {}) {
    ClientResult result;

    // Resolve [::1] manually
    sockaddr_in6 addr{};
    addr.sin6_family = AF_INET6;
    addr.sin6_port = htons(SERVER_PORT);
    if (inet_pton(AF_INET6, "::1", &addr.sin6_addr) != 1) {
        result.error = "inet_pton failed";
        return result;
    }

    const FdGuard fd_guard{::socket(AF_INET6, SOCK_STREAM, 0)};
    const int fd = fd_guard.fd;
    if (fd < 0) {
        result.error = "socket() failed";
        return result;
    }

    // Retry connect a few times to allow the server to start listening
    int connected = -1;
    for (int i = 0; i < 50; ++i) {
        connected = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        if (connected == 0) {
            break;
        }
        std::this_thread::sleep_for(20ms);
    }
    if (connected != 0) {
        result.error = "connect() failed";
        return result;
    }

    const SslCtxPtr ctx{SSL_CTX_new(TLS_client_method()), &SSL_CTX_free};
    if (ctx == nullptr) {
        result.error = "SSL_CTX_new failed";
        return result;
    }
    if (enforce_tls_1_3) {
        SSL_CTX_set_min_proto_version(ctx.get(), TLS1_3_VERSION);
    } else if (force_tls_1_2) {
        SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION);
        SSL_CTX_set_max_proto_version(ctx.get(), TLS1_2_VERSION);
    } else {
        SSL_CTX_set_min_proto_version(ctx.get(), TLS1_2_VERSION);
    }
    SSL_CTX_set_ciphersuites(ctx.get(), "TLS_AES_256_GCM_SHA384:TLS_CHACHA20_POLY1305_SHA256");
    SSL_CTX_set_cipher_list(ctx.get(), "ECDHE-ECDSA-AES128-SHA256");
    SSL_CTX_set_verify(ctx.get(), SSL_VERIFY_NONE, nullptr);

    if (present_client_cert) {
        if (SSL_CTX_use_certificate_chain_file(ctx.get(), client_chain) != 1) {
            result.error = "client use_certificate_chain_file failed";
            return result;
        }
        // client keys in the test pki are encrypted with DEFAULT_PW
        SSL_CTX_set_default_passwd_cb_userdata(ctx.get(), const_cast<char*>(DEFAULT_PW));
        SSL_CTX_set_default_passwd_cb(ctx.get(), [](char* buf, int size, int, void* ud) -> int {
            const auto* pw = static_cast<const char*>(ud);
            const auto len = static_cast<int>(strlen(pw));
            const auto cp = (len < size) ? len : size;
            memcpy(buf, pw, cp);
            return cp;
        });
        if (SSL_CTX_use_PrivateKey_file(ctx.get(), client_key, SSL_FILETYPE_PEM) != 1) {
            result.error = "client use_PrivateKey_file failed";
            return result;
        }
    }

    const SslPtr ssl{SSL_new(ctx.get()), &SSL_free};
    if (ssl == nullptr) {
        result.error = "SSL_new failed";
        return result;
    }
    SSL_set_fd(ssl.get(), fd);

    const auto handshake = SSL_connect(ssl.get());
    if (handshake != 1) {
        const auto err = SSL_get_error(ssl.get(), handshake);
        result.error = "SSL_connect failed: " + std::to_string(err);
        return result;
    }

    result.handshake_ok = true;
    result.tls_1_3 = (SSL_version(ssl.get()) == TLS1_3_VERSION);
    if (auto* peer = SSL_get0_peer_certificate(ssl.get()); peer != nullptr) {
        if (auto* pkey = X509_get0_pubkey(peer); pkey != nullptr) {
            std::array<char, 64> group{};
            std::size_t group_len = 0;
            if (EVP_PKEY_get_group_name(pkey, group.data(), group.size(), &group_len) == 1) {
                result.server_key_group.assign(group.data(), group_len);
            }
        }
    }

    // Send a payload
    if (not send_payload.empty()) {
        const auto written = SSL_write(ssl.get(), send_payload.data(), static_cast<int>(send_payload.size()));
        if (written <= 0) {
            result.error = "SSL_write failed";
        }
    }

    // Read the echoed payload, if any expected
    if (expect_recv > 0) {
        std::vector<char> buf(expect_recv);
        std::size_t total = 0;
        while (total < expect_recv) {
            const auto n = SSL_read(ssl.get(), buf.data() + total, static_cast<int>(expect_recv - total));
            if (n <= 0) {
                break;
            }
            total += static_cast<std::size_t>(n);
        }
        result.read_payload.assign(buf.data(), total);
    }

    if (before_server_close) {
        before_server_close(ssl.get(), fd);
    }
    if (await_server_close) {
        // Bounded, so a server that never closes fails the test instead of hanging it.
        timeval receive_timeout{5, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &receive_timeout, sizeof(receive_timeout));
        std::array<char, 16> buf{};
        result.read_after_server_close = SSL_read(ssl.get(), buf.data(), static_cast<int>(buf.size()));
        result.ssl_error_after_server_close = SSL_get_error(ssl.get(), result.read_after_server_close);
        result.recv_after_server_close = ::recv(fd, buf.data(), buf.size(), 0);
    }

    SSL_shutdown(ssl.get());
    return result;
}

// Drive poll_manager until predicate returns true or deadline expires. Used by the
// main test thread while a client thread runs concurrently.
template <typename Predicate>
bool poll_until(iso15118::io::PollManager& pm, Predicate done, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        pm.poll(50);
        if (done()) {
            return true;
        }
    }
    return false;
}

} // namespace

SCENARIO("ConnectionSSL reports TLS 1.3 only after a successful handshake on an open connection") {
    for (const bool tls_1_3 : {false, true}) {
        INFO((tls_1_3 ? "TLS 1.3" : "TLS 1.2"));
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(false, "/tmp", false);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        REQUIRE_FALSE(connection.is_tls_1_3());

        bool handshake_open{false};
        bool tls_1_3_before_handshake{true};
        bool tls_1_3_on_open{false};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::ACCEPTED) {
                tls_1_3_before_handshake = connection.is_tls_1_3();
            } else if (event == iso15118::io::ConnectionEvent::OPEN) {
                tls_1_3_on_open = connection.is_tls_1_3();
                handshake_open = true;
            }
        });

        auto client_future =
            std::async(std::launch::async, [&]() { return run_tls_client({}, 0, tls_1_3, tls_1_3, not tls_1_3); });

        const bool got_open = poll_until(
            poll_manager, [&]() { return handshake_open; }, 5s);
        const auto client_result = client_future.get();

        REQUIRE(client_result.error.empty());
        REQUIRE(client_result.handshake_ok);
        REQUIRE(client_result.tls_1_3 == tls_1_3);
        REQUIRE(got_open);
        REQUIRE_FALSE(tls_1_3_before_handshake);
        REQUIRE(tls_1_3_on_open == tls_1_3);
        REQUIRE(connection.is_tls_1_3() == tls_1_3);

        connection.close();
        REQUIRE_FALSE(connection.is_tls_1_3());
    }
}

SCENARIO("ConnectionSSL completes a TLS handshake against a real client") {

    GIVEN("A ConnectionSSL configured with a single SECC chain") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(false, "/tmp", false);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        std::atomic<bool> got_new_data{false};
        std::string server_received;
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            } else if (event == iso15118::io::ConnectionEvent::NEW_DATA) {
                std::array<uint8_t, 64> buf{};
                const auto r = connection.read(buf.data(), buf.size());
                if (r.bytes_read > 0) {
                    server_received.append(reinterpret_cast<const char*>(buf.data()), r.bytes_read);
                    got_new_data.store(true);
                }
            }
        });

        WHEN("A synthetic TLS client connects and exchanges bytes") {
            const std::string payload = "ping";
            auto client_future =
                std::async(std::launch::async, [&]() { return run_tls_client(payload, 0, false, false, true); });

            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);

            // Drain server-side socket reads that arrive after handshake
            const bool got_data = poll_until(
                poll_manager, [&]() { return got_new_data.load(); }, 2s);

            const auto client_result = client_future.get();

            THEN("The handshake completes on both sides and a round-trip read works") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(got_open);
                REQUIRE(got_data);
                REQUIRE(server_received == payload);
            }
        }

        connection.close();
    }
}

SCENARIO("ConnectionSSL surfaces a peer close through read()") {

    GIVEN("A ConnectionSSL configured with a single SECC chain") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(false, "/tmp", false);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        std::atomic<bool> peer_closed{false};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            } else if (event == iso15118::io::ConnectionEvent::NEW_DATA) {
                std::array<uint8_t, 64> buf{};
                const auto r = connection.read(buf.data(), buf.size());
                if (r.connection_closed) {
                    peer_closed.store(true);
                }
            }
        });

        WHEN("A synthetic TLS client completes the handshake then shuts down without sending data") {
            auto client_future =
                std::async(std::launch::async, [&]() { return run_tls_client({}, 0, false, false, true); });

            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);

            const bool got_close = poll_until(
                poll_manager, [&]() { return peer_closed.load(); }, 2s);

            const auto client_result = client_future.get();

            THEN("read() reports connection_closed on the server side") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(got_open);
                REQUIRE(got_close);
            }
        }

        connection.close();
    }
}

SCENARIO("ConnectionSSL::half_close sends close_notify and a FIN, then reads until the peer closes") {
    for (const bool enforce_tls_1_3 : {false, true}) {
        INFO((enforce_tls_1_3 ? "TLS 1.3" : "TLS 1.2"));
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(false, "/tmp", enforce_tls_1_3);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        std::atomic<bool> peer_closed{false};
        std::atomic<int> closed_count{0};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            } else if (event == iso15118::io::ConnectionEvent::NEW_DATA) {
                std::array<uint8_t, 64> buf{};
                if (connection.read(buf.data(), buf.size()).connection_closed) {
                    peer_closed.store(true);
                }
            } else if (event == iso15118::io::ConnectionEvent::CLOSED) {
                closed_count.fetch_add(1);
            }
        });

        auto client_future = std::async(std::launch::async, [&]() {
            return run_tls_client({}, 0, enforce_tls_1_3, enforce_tls_1_3, not enforce_tls_1_3, VEHICLE_CHAIN,
                                  VEHICLE_LEAF_KEY, true);
        });

        const bool got_open = poll_until(
            poll_manager, [&]() { return handshake_open.load(); }, 5s);

        connection.half_close();

        const bool got_close = poll_until(
            poll_manager, [&]() { return peer_closed.load(); }, 5s);

        const auto client_result = client_future.get();

        REQUIRE(client_result.error.empty());
        REQUIRE(client_result.handshake_ok);
        REQUIRE(client_result.tls_1_3 == enforce_tls_1_3);
        REQUIRE(got_open);
        REQUIRE(client_result.read_after_server_close == 0);
        REQUIRE(client_result.ssl_error_after_server_close == SSL_ERROR_ZERO_RETURN);
        REQUIRE(client_result.recv_after_server_close == 0);
        REQUIRE(got_close);
        REQUIRE(closed_count.load() == 0);

        connection.close();
        REQUIRE(closed_count.load() == 1);

        connection.close();
    }
}

SCENARIO("ConnectionSSL exposes the peer certificate SHA-512 to callers") {

    GIVEN("A ConnectionSSL configured with a single SECC chain and TLS 1.3 enforced") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(false, "/tmp", true);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            }
        });

        WHEN("A TLS 1.3 client presents the vehicle leaf certificate") {
            auto client_future = std::async(std::launch::async, [&]() { return run_tls_client({}, 0, true, true); });

            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);

            poll_manager.poll(100);

            const auto client_result = client_future.get();

            THEN("get_vehicle_cert_hash() returns SHA-512 of the vehicle leaf") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(got_open);

                const auto expected = sha512_of_pem_leaf(VEHICLE_LEAF_PEM);
                const auto observed = connection.get_vehicle_cert_hash();
                REQUIRE(observed.has_value());
                REQUIRE(*observed == expected);

                AND_WHEN("the connection is closed") {
                    connection.close();
                    THEN("get_vehicle_cert_hash() still returns the cached SHA-512") {
                        const auto after_close = connection.get_vehicle_cert_hash();
                        REQUIRE(after_close.has_value());
                        REQUIRE(*after_close == expected);
                    }
                }
            }
        }
    }
}

SCENARIO("ConnectionSSL accepts a TLS 1.3 client chained to the MO root") {

    GIVEN("A ConnectionSSL with TLS 1.3 enforced and an MO root configured") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        // make_ssl_config passes OEM_ROOT as path_certificate_mo_root; the client below
        // presents the OEM provisioning chain, which does NOT verify against the V2G root.
        const auto ssl_cfg = make_ssl_config(false, "/tmp", true);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            }
        });

        WHEN("A TLS 1.3 client presents a certificate chained to the MO/OEM PKI") {
            auto client_future = std::async(std::launch::async, [&]() {
                return run_tls_client({}, 0, true, true, false, OEM_CHAIN, OEM_LEAF_KEY);
            });

            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);

            poll_manager.poll(100);

            const auto client_result = client_future.get();

            THEN("The handshake completes on both sides") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(client_result.tls_1_3);
                REQUIRE(got_open);
            }
        }

        connection.close();
    }
}

SCENARIO("ConnectionSSL tears down when the peer closes during the handshake") {

    GIVEN("A ConnectionSSL configured with a single SECC chain") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(false, "/tmp", false);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<int> closed_count{0};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::CLOSED) {
                closed_count.fetch_add(1);
            }
        });

        WHEN("A client opens a TCP connection and closes it without starting the TLS handshake") {
            auto client_future = std::async(std::launch::async, []() {
                sockaddr_in6 addr{};
                addr.sin6_family = AF_INET6;
                addr.sin6_port = htons(SERVER_PORT);
                if (inet_pton(AF_INET6, "::1", &addr.sin6_addr) != 1) {
                    return false;
                }
                const int fd = ::socket(AF_INET6, SOCK_STREAM, 0);
                if (fd < 0) {
                    return false;
                }
                int connected = -1;
                for (int i = 0; i < 50; ++i) {
                    connected = ::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
                    if (connected == 0) {
                        break;
                    }
                    std::this_thread::sleep_for(20ms);
                }
                ::close(fd);
                return connected == 0;
            });

            const bool got_closed = poll_until(
                poll_manager, [&]() { return closed_count.load() >= 1; }, 5s);

            // A torn-down connection must not re-emit CLOSED on subsequent poll iterations.
            for (int i = 0; i < 10; ++i) {
                poll_manager.poll(50);
            }

            const auto client_connected = client_future.get();

            THEN("Exactly one CLOSED event fires across all poll iterations") {
                REQUIRE(client_connected);
                REQUIRE(got_closed);
                REQUIRE(closed_count.load() == 1);

                AND_WHEN("close() is called again on the already-closed connection") {
                    connection.close();
                    THEN("No additional CLOSED event is emitted") {
                        REQUIRE(closed_count.load() == 1);
                    }
                }
            }
        }
    }
}

SCENARIO("ConnectionSSL close before connect releases the listener") {

    GIVEN("A ConnectionSSL configured with a single SECC chain and no client") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(false, "/tmp", false);

        std::atomic<int> closed_count{0};

        WHEN("close() is called before any client connects, then the connection is destroyed") {
            {
                iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);
                connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
                    if (event == iso15118::io::ConnectionEvent::CLOSED) {
                        closed_count.fetch_add(1);
                    }
                });

                connection.close();
                connection.close(); // repeated close after listener release must be a no-op
            }

            // Pre-fix, close() early-returned without releasing the listener or
            // firing CLOSED, leaving a this-capturing handle_connect callback
            // registered on listen_fd (a latent UAF once the fd became readable).
            // Polling after destruction confirms no dangling registration remains.
            poll_manager.poll(0);

            THEN("close() emits exactly one CLOSED and releases the listener") {
                REQUIRE(closed_count.load() == 1);
            }
        }
    }
}

SCENARIO("ConnectionSSL writes an SSLKEYLOGFILE-format keylog when enabled") {

    GIVEN("A ConnectionSSL configured with key logging enabled and a writable keylog dir") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        const auto keylog_dir = std::filesystem::temp_directory_path() /
                                ("iso15118_keylog_" + std::to_string(::getpid()) + "_" +
                                 std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(keylog_dir);
        const auto keylog_file = keylog_dir / "tls_session_keys.log";
        if (std::filesystem::exists(keylog_file)) {
            std::filesystem::remove(keylog_file);
        }

        iso15118::io::PollManager poll_manager;
        const auto ssl_cfg = make_ssl_config(true, keylog_dir, false);
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            }
        });

        WHEN("A TLS 1.2 client completes the handshake") {
            auto client_future =
                std::async(std::launch::async, [&]() { return run_tls_client({}, 0, false, false, true); });

            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);

            poll_manager.poll(100);

            const auto client_result = client_future.get();

            THEN("The keylog file is created and contains an SSLKEYLOGFILE-format line") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(got_open);

                REQUIRE(std::filesystem::exists(keylog_file));
                std::ifstream ifs(keylog_file);
                std::string contents((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
                const auto has_client_random = contents.find("CLIENT_RANDOM ") != std::string::npos;
                const auto has_handshake_secret =
                    contents.find("CLIENT_HANDSHAKE_TRAFFIC_SECRET ") != std::string::npos;
                REQUIRE((has_client_random or has_handshake_secret));
            }
        }

        connection.close();
        std::error_code ec;
        std::filesystem::remove_all(keylog_dir, ec);
    }
}

SCENARIO("ConnectionSSL presents the SECC leaf matching the negotiated TLS version") {

    GIVEN("A ConnectionSSL with a prime256v1 chain for TLS 1.2 and a secp521r1 chain for TLS 1.3") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        // ISO 15118-2 and ISO 15118-20 prescribe different SECC leaf curves, so both leaves are
        // installed side by side and tagged with the TLS version they are meant for.
        std::vector<iso15118::config::ChainConfig> chains;
        {
            iso15118::config::ChainConfig chain{};
            chain.path_certificate_chain = SECC_CHAIN;
            chain.path_certificate_key = SECC_KEY;
            chain.private_key_password = DEFAULT_PW;
            chain.tls_version = iso15118::config::ChainTlsVersion::TLS_1_2;
            chains.push_back(std::move(chain));
        }
        {
            iso15118::config::ChainConfig chain{};
            chain.path_certificate_chain = SECC_CHAIN_20;
            chain.path_certificate_key = SECC_KEY_20;
            chain.private_key_password = DEFAULT_PW;
            chain.tls_version = iso15118::config::ChainTlsVersion::TLS_1_3;
            chains.push_back(std::move(chain));
        }
        const iso15118::config::SSLConfig ssl_cfg{
            iso15118::config::CertificateBackend::EVEREST_LAYOUT,
            {},
            std::move(chains),
            V2G_ROOT,
            OEM_ROOT,
            false,
            false,
            false,
            "/tmp",
        };

        iso15118::io::PollManager poll_manager;
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            }
        });

        WHEN("A TLS 1.2-only client (ISO 15118-2) connects") {
            auto client_future =
                std::async(std::launch::async, [&]() { return run_tls_client({}, 0, false, false, true); });
            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);
            const auto client_result = client_future.get();

            THEN("It is presented the prime256v1 leaf") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(got_open);
                REQUIRE_FALSE(client_result.tls_1_3);
                REQUIRE(client_result.server_key_group == "prime256v1");
            }
        }

        WHEN("A TLS 1.3 client (ISO 15118-20) connects with its vehicle certificate") {
            auto client_future =
                std::async(std::launch::async, [&]() { return run_tls_client({}, 0, true, true, false); });
            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);
            const auto client_result = client_future.get();

            THEN("It is presented the secp521r1 leaf") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(got_open);
                REQUIRE(client_result.tls_1_3);
                REQUIRE(client_result.server_key_group == "secp521r1");
            }
        }

        connection.close();
    }

    GIVEN("A ConnectionSSL with only a prime256v1 chain tagged for TLS 1.2") {
        iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});

        std::vector<iso15118::config::ChainConfig> chains;
        {
            iso15118::config::ChainConfig chain{};
            chain.path_certificate_chain = SECC_CHAIN;
            chain.path_certificate_key = SECC_KEY;
            chain.private_key_password = DEFAULT_PW;
            chain.tls_version = iso15118::config::ChainTlsVersion::TLS_1_2;
            chains.push_back(std::move(chain));
        }
        const iso15118::config::SSLConfig ssl_cfg{
            iso15118::config::CertificateBackend::EVEREST_LAYOUT,
            {},
            std::move(chains),
            V2G_ROOT,
            OEM_ROOT,
            false,
            false,
            false,
            "/tmp",
        };

        iso15118::io::PollManager poll_manager;
        iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);

        std::atomic<bool> handshake_open{false};
        connection.set_event_callback([&](iso15118::io::ConnectionEvent event) {
            if (event == iso15118::io::ConnectionEvent::OPEN) {
                handshake_open.store(true);
            }
        });

        WHEN("A TLS 1.3 client connects") {
            auto client_future =
                std::async(std::launch::async, [&]() { return run_tls_client({}, 0, true, true, false); });
            const bool got_open = poll_until(
                poll_manager, [&]() { return handshake_open.load(); }, 5s);
            const auto client_result = client_future.get();

            THEN("The handshake still completes with the only leaf available (no matching tag, first chain wins)") {
                REQUIRE(client_result.error.empty());
                REQUIRE(client_result.handshake_ok);
                REQUIRE(got_open);
                REQUIRE(client_result.tls_1_3);
                REQUIRE(client_result.server_key_group == "prime256v1");
            }
        }

        connection.close();
    }
}

TEST_CASE("ConnectionSSL retries a blocked close_notify before TCP FIN") {
    iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});
    iso15118::io::PollManager poll_manager;
    const auto ssl_cfg = make_ssl_config(false, "/tmp", false);
    iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);
    bool opened = false;
    int closed_count = 0;
    connection.set_event_callback([&](auto event) {
        if (event == iso15118::io::ConnectionEvent::OPEN) {
            opened = true;
        } else if (event == iso15118::io::ConnectionEvent::CLOSED) {
            ++closed_count;
        }
    });
    auto client = std::async(std::launch::async, [&] {
        return run_tls_client({}, 0, false, false, true, VEHICLE_CHAIN, VEHICLE_LEAF_KEY, true);
    });
    REQUIRE(poll_until(
        poll_manager, [&] { return opened; }, 5s));
    auto& tls_connection = iso15118::io::ConnectionSSLTestAccess::get(connection);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    auto* ssl = tls_connection.ssl_context();
#pragma GCC diagnostic pop
    auto* bio = SSL_get_wbio(ssl);
    int blocked_writes = 0;
    BIO_set_callback_arg(bio, reinterpret_cast<char*>(&blocked_writes));
    BIO_set_callback_ex(bio, [](BIO* bio, int operation, const char*, size_t, int, long, int result, size_t*) -> long {
        if (operation == BIO_CB_WRITE) {
            ++*reinterpret_cast<int*>(BIO_get_callback_arg(bio));
            BIO_set_retry_write(bio);
            return -1;
        }
        return result;
    });

    connection.half_close();
    CHECK(blocked_writes == 1);
    CHECK(tls_connection.state() == tls::Connection::state_t::connected);
    // A zero-length send fails with EPIPE if SHUT_WR already sent FIN.
    CHECK(::send(tls_connection.socket(), "", 0, MSG_NOSIGNAL) == 0);
    CHECK(closed_count == 0);

    BIO_set_callback_ex(bio, nullptr);
    BIO_clear_retry_flags(bio);
    connection.half_close();
    connection.half_close();
    const auto result = client.get();
    CHECK(result.error.empty());
    CHECK(result.handshake_ok);
    CHECK(result.read_after_server_close == 0);
    CHECK(result.ssl_error_after_server_close == SSL_ERROR_ZERO_RETURN);
    CHECK(result.recv_after_server_close == 0);
    connection.close();
    connection.half_close();
    connection.close();
    CHECK(closed_count == 1);
}

TEST_CASE("ConnectionSSL bounds a pending TLS shutdown without draining ciphertext") {
    std::vector<std::string> errors;
    iso15118::io::set_logging_callback(
        [&](iso15118::LogLevel, const std::string& message) { errors.push_back(message); });
    iso15118::io::PollManager poll_manager;
    const auto ssl_cfg = make_ssl_config(false, "/tmp", false);
    iso15118::io::ConnectionSSL connection(poll_manager, LOOPBACK_IFACE, ssl_cfg, SERVER_PORT);
    bool opened = false;
    int closed_count = 0;
    connection.set_event_callback([&](auto event) {
        if (event == iso15118::io::ConnectionEvent::OPEN) {
            opened = true;
        } else if (event == iso15118::io::ConnectionEvent::CLOSED) {
            ++closed_count;
        }
    });
    std::promise<void> release_client;
    auto released = release_client.get_future();
    std::promise<void> client_sent;
    auto sent = client_sent.get_future();
    int client_socket = -1;
    ssize_t initial_recv = 0;
    int initial_errno = 0;
    auto client = std::async(std::launch::async, [&] {
        return run_tls_client({}, 0, false, false, true, VEHICLE_CHAIN, VEHICLE_LEAF_KEY, true, [&](SSL* ssl, int fd) {
            if (released.wait_for(5s) != std::future_status::ready) {
                return;
            }
            client_socket = fd;
            char byte;
            initial_recv = ::recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
            initial_errno = errno;
            SSL_write(ssl, "late", 4);
            client_sent.set_value();
        });
    });
    REQUIRE(poll_until(
        poll_manager, [&] { return opened; }, 5s));
    auto& tls_connection = iso15118::io::ConnectionSSLTestAccess::get(connection);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
    auto* bio = SSL_get_wbio(tls_connection.ssl_context());
#pragma GCC diagnostic pop
    int blocked_writes = 0;
    BIO_set_callback_arg(bio, reinterpret_cast<char*>(&blocked_writes));
    BIO_set_callback_ex(bio, [](BIO* bio, int operation, const char*, size_t, int, long, int result, size_t*) -> long {
        if (operation == BIO_CB_WRITE) {
            ++*reinterpret_cast<int*>(BIO_get_callback_arg(bio));
            BIO_set_retry_read(bio);
            return -1;
        }
        return result;
    });
    connection.half_close();
    CHECK(blocked_writes == 1);
    CHECK(tls_connection.state() == tls::Connection::state_t::connected);
    for (int tick = 0; tick < 10; ++tick) {
        connection.half_close();
    }
    CHECK(blocked_writes == 1); // want_read must not retry merely because the socket is writable
    release_client.set_value();
    REQUIRE(sent.wait_for(5s) == std::future_status::ready);
    CHECK(initial_recv == -1);
    CHECK((initial_errno == EAGAIN or initial_errno == EWOULDBLOCK));
    REQUIRE(tls_connection.wait_for(tls::Connection::result_t::want_read, 1000) == tls::Connection::result_t::success);
    std::array<uint8_t, 64> buffer{};
    const auto queued = ::recv(tls_connection.socket(), buffer.data(), buffer.size(), MSG_PEEK | MSG_DONTWAIT);
    REQUIRE(queued > 0);
    const auto read = connection.read(buffer.data(), buffer.size());
    CHECK(read.would_block);
    CHECK(read.bytes_read == 0);
    CHECK_FALSE(read.connection_closed);
    CHECK(::recv(tls_connection.socket(), buffer.data(), buffer.size(), MSG_PEEK | MSG_DONTWAIT) == queued);

    SECTION("a ready retry delivers close_notify before FIN") {
        BIO_set_callback_ex(bio, nullptr);
        BIO_clear_retry_flags(bio);
        connection.half_close();
        const auto result = client.get();
        CHECK(result.ssl_error_after_server_close == SSL_ERROR_ZERO_RETURN);
        CHECK(result.recv_after_server_close == 0);
    }
    SECTION("the final close cancels the pending shutdown") {
        connection.close();
        connection.half_close();
        CHECK(blocked_writes == 1);
        CHECK(closed_count == 1);
        const auto result = client.get();
        CHECK(result.ssl_error_after_server_close != SSL_ERROR_ZERO_RETURN);
    }
    SECTION("the peer closes before the pending shutdown completes") {
        REQUIRE(::shutdown(client_socket, SHUT_RDWR) == 0);
        client.get();
        BIO_set_callback_ex(bio, nullptr);
        BIO_clear_retry_flags(bio);
        connection.half_close();
        CHECK(poll_until(
            poll_manager, [&] { return connection.read(buffer.data(), buffer.size()).connection_closed; }, 500ms));
        CHECK(closed_count == 0);
    }
    SECTION("a terminal TLS error uses the bounded close path") {
        BIO_set_callback_ex(bio,
                            [](BIO* bio, int operation, const char*, size_t, int, long, int result, size_t*) -> long {
                                if (operation == BIO_CB_WRITE) {
                                    BIO_clear_retry_flags(bio);
                                    ERR_raise(ERR_LIB_SSL, ERR_R_INTERNAL_ERROR);
                                    return -1;
                                }
                                return result;
                            });
        connection.half_close();
        CHECK(tls_connection.state() == tls::Connection::state_t::fault);
        const auto last_error = tls_connection.last_error();
        REQUIRE_FALSE(last_error.empty());
        CHECK(std::any_of(errors.begin(), errors.end(), [&](const auto& message) {
            return message.find("TLS shutdown ended with closed: " + last_error) != std::string::npos;
        }));
        connection.half_close();
        const auto result = client.get();
        CHECK(result.ssl_error_after_server_close != SSL_ERROR_ZERO_RETURN);
        CHECK(result.recv_after_server_close == 0);
    }
    CHECK(closed_count <= 1);
    connection.close();
    connection.half_close();
    connection.close();
    CHECK(closed_count == 1);
    poll_manager.poll(0);
    iso15118::io::set_logging_callback([](iso15118::LogLevel, const std::string&) {});
}
