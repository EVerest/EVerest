// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// Controller-level transport integration: a real ev::Controller is driven over a
// loopback TCP link with the SECC side played by this test.
//
// `lo` carries no IPv6 link-local multicast, so real SDP discovery (ff02::1) fails
// with ENETUNREACH. These tests instead find the EV's SDP rx port among the
// process's own descriptors and unicast the SDP response directly.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cbv2g/exi_v2gtp.h>

#include <iso15118/message/ac_der_sae_charge_loop.hpp>
#include <iso15118/message/ac_der_sae_charge_parameter_discovery.hpp>
#include <iso15118/message/authorization.hpp>
#include <iso15118/message/authorization_setup.hpp>
#include <iso15118/message/dc_cable_check.hpp>
#include <iso15118/message/dc_charge_loop.hpp>
#include <iso15118/message/dc_charge_parameter_discovery.hpp>
#include <iso15118/message/dc_pre_charge.hpp>
#include <iso15118/message/dc_welding_detection.hpp>
#include <iso15118/message/power_delivery.hpp>
#include <iso15118/message/schedule_exchange.hpp>
#include <iso15118/message/service_detail.hpp>
#include <iso15118/message/service_discovery.hpp>
#include <iso15118/message/service_selection.hpp>
#include <iso15118/message/session_setup.hpp>
#include <iso15118/message/session_stop.hpp>
#include <iso15118/message/supported_app_protocol.hpp>

#include <iso15118/ev/config/config.hpp>
#include <iso15118/ev/controller.hpp>
#include <iso15118/io/logging.hpp>
#include <iso15118/sae_modes.hpp>
#include <iso15118/session/protocol.hpp>

#include "test_support.hpp"

using namespace iso15118;
using namespace std::chrono_literals;
using namespace iso15118::ev::test;

namespace {

using PT = v2gtp::PayloadType;
using message_20::datatypes::ControlMode;
using message_20::datatypes::Processing;
using message_20::datatypes::ResponseCode;

constexpr message_20::datatypes::SessionId LINK_SESSION_ID{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};

// Matches the precharge target seeded into the Controller, so DC_PreCharge completes.
constexpr float PRECHARGE_VOLTAGE = 400.0f;

constexpr size_t SDP_RESPONSE_SIZE = 28;
constexpr size_t SDP_RESPONSE_PAYLOAD_LEN = 20;

// Every bound UDP/IPv6 socket this process holds, as (descriptor, local port).
std::vector<std::pair<int, uint16_t>> bound_udp6_sockets() {
    std::vector<std::pair<int, uint16_t>> found;

    auto* dir = ::opendir("/proc/self/fd");
    if (dir == nullptr) {
        return found;
    }

    while (const auto* entry = ::readdir(dir)) {
        char* end = nullptr;
        const auto fd = std::strtol(entry->d_name, &end, 10);
        if (end == entry->d_name or *end != '\0') {
            continue;
        }

        int type = 0;
        socklen_t len = sizeof(type);
        if (::getsockopt(static_cast<int>(fd), SOL_SOCKET, SO_TYPE, &type, &len) != 0 or type != SOCK_DGRAM) {
            continue;
        }

        int domain = 0;
        len = sizeof(domain);
        if (::getsockopt(static_cast<int>(fd), SOL_SOCKET, SO_DOMAIN, &domain, &len) != 0 or domain != AF_INET6) {
            continue;
        }

        sockaddr_in6 local{};
        socklen_t local_len = sizeof(local);
        if (::getsockname(static_cast<int>(fd), reinterpret_cast<sockaddr*>(&local), &local_len) != 0) {
            continue;
        }

        const auto port = ntohs(local.sin6_port);
        if (port == 0) {
            continue;
        }
        found.emplace_back(static_cast<int>(fd), port);
    }

    ::closedir(dir);
    return found;
}

// The EV SDP client's rx port: the one bound UDP/IPv6 socket the test doesn't own.
// Empty rather than wrong if more than one candidate turns up.
std::optional<uint16_t> sdp_rx_port(const std::set<int>& own) {
    std::optional<uint16_t> port;
    for (const auto& [fd, candidate] : bound_udp6_sockets()) {
        if (own.count(fd) != 0) {
            continue;
        }
        if (port.has_value()) {
            return std::nullopt;
        }
        port = candidate;
    }
    return port;
}

// Sends the unicast SDP response the SECC would have replied with.
class SdpResponder {
public:
    SdpResponder() {
        fd = ::socket(AF_INET6, SOCK_DGRAM, 0);
        REQUIRE(fd >= 0);
    }

    ~SdpResponder() {
        if (fd >= 0) {
            ::close(fd);
        }
    }

    SdpResponder(const SdpResponder&) = delete;
    SdpResponder& operator=(const SdpResponder&) = delete;

    int descriptor() const {
        return fd;
    }

    // Advertise [::1]:tcp_port over plain TCP to the EV's SDP rx port.
    bool respond(uint16_t ev_port, uint16_t tcp_port) const {
        std::vector<uint8_t> buffer(SDP_RESPONSE_SIZE, 0);
        V2GTP20_WriteHeader(buffer.data(), SDP_RESPONSE_PAYLOAD_LEN, V2GTP20_SDP_RESPONSE_PAYLOAD_ID);
        std::memcpy(buffer.data() + 8, &in6addr_loopback, sizeof(in6addr_loopback));
        const auto port_net = htons(tcp_port);
        std::memcpy(buffer.data() + 24, &port_net, sizeof(port_net));
        buffer[26] = static_cast<uint8_t>(v2gtp::Security::NO_TRANSPORT_SECURITY);
        buffer[27] = static_cast<uint8_t>(v2gtp::TransportProtocol::TCP);

        sockaddr_in6 to{};
        to.sin6_family = AF_INET6;
        to.sin6_addr = in6addr_loopback;
        to.sin6_port = htons(ev_port);

        const auto sent = ::sendto(fd, buffer.data(), buffer.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
        return sent == static_cast<ssize_t>(buffer.size());
    }

private:
    int fd{-1};
};

// A ServiceDetail parameter set carrying a named ControlMode; the ServiceDetail
// state needs a Dynamic set to advance.
message_20::datatypes::ParameterSet make_param_set(uint16_t id, ControlMode control_mode) {
    message_20::datatypes::ParameterSet set{};
    set.id = id;
    set.parameter.push_back({"Connector", static_cast<int32_t>(1)});
    set.parameter.push_back({"ControlMode", static_cast<int32_t>(control_mode)});
    set.parameter.push_back({"EVSENominalVoltage", static_cast<int32_t>(230)});
    return set;
}

// The SECC end of the data path: a loopback listener answering each request frame
// with its canned response, walking the DC entry sequence to a running charge loop.
class SeccLink {
public:
    SeccLink() {
        // Non-blocking: service() polls for the EV's connect and must not park in
        // accept when the EV never gets that far.
        listen_fd = ::socket(AF_INET6, SOCK_STREAM | SOCK_NONBLOCK, 0);
        REQUIRE(listen_fd >= 0);

        int reuse = 1;
        ::setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

        sockaddr_in6 addr{};
        addr.sin6_family = AF_INET6;
        addr.sin6_addr = in6addr_loopback;
        addr.sin6_port = 0; // let the OS choose

        REQUIRE(::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        REQUIRE(::listen(listen_fd, 1) == 0);

        sockaddr_in6 bound{};
        socklen_t bound_len = sizeof(bound);
        REQUIRE(::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&bound), &bound_len) == 0);
        bound_port = ntohs(bound.sin6_port);
    }

    ~SeccLink() {
        drop();
    }

    SeccLink(const SeccLink&) = delete;
    SeccLink& operator=(const SeccLink&) = delete;

    using Response = std::pair<PT, std::vector<uint8_t>>;

    // Consulted before the DC canned table; nullopt falls through to it.
    std::function<std::optional<Response>(const message_20::RequestVariant&)> responder_override;

    uint16_t port() const {
        return bound_port;
    }

    bool accepted() const {
        return peer_fd >= 0;
    }

    // Requests the EV put on the wire that this SECC has no canned answer for, i.e.
    // the walk left the expected entry sequence.
    int unanswered() const {
        return unanswered_count;
    }

    int charge_loop_requests() const {
        return loop_request_count;
    }

    // One SECC pass: accept if the EV has connected, then answer every complete
    // request frame that has arrived. Non-blocking throughout.
    void service() {
        if (dropped) {
            return;
        }
        if (peer_fd < 0) {
            try_accept();
            return;
        }
        read_available();
        while (auto frame = take_frame()) {
            auto variant = decode_frame(*frame);
            if (variant.get_if<message_20::DC_ChargeLoopRequest>() != nullptr) {
                ++loop_request_count;
            }
            auto response = responder_override ? responder_override(variant) : std::nullopt;
            if (not response.has_value()) {
                response = canned_response(variant);
            }
            if (not response.has_value()) {
                ++unanswered_count;
                continue;
            }
            const auto bytes = frame_payload(response->first, response->second);
            REQUIRE(::send(peer_fd, bytes.data(), bytes.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(bytes.size()));
        }
    }

    // Vanish: close the accepted socket AND stop listening, so libio's reconnect
    // attempt is refused rather than silently completed by the kernel backlog.
    void drop() {
        dropped = true;
        if (peer_fd >= 0) {
            ::close(peer_fd);
            peer_fd = -1;
        }
        if (listen_fd >= 0) {
            ::close(listen_fd);
            listen_fd = -1;
        }
    }

private:
    void try_accept() {
        const int fd = ::accept4(listen_fd, nullptr, nullptr, SOCK_NONBLOCK);
        if (fd >= 0) {
            peer_fd = fd;
        }
    }

    void read_available() {
        uint8_t buffer[2048];
        for (;;) {
            const auto n = ::recv(peer_fd, buffer, sizeof(buffer), MSG_DONTWAIT);
            if (n <= 0) {
                return;
            }
            inbound.insert(inbound.end(), buffer, buffer + n);
        }
    }

    std::optional<std::vector<uint8_t>> take_frame() {
        constexpr auto header = io::SdpPacket::V2GTP_HEADER_SIZE;
        if (inbound.size() < header) {
            return std::nullopt;
        }
        uint32_t len_be = 0;
        std::memcpy(&len_be, inbound.data() + 4, sizeof(len_be));
        const auto total = header + ntohl(len_be);
        if (inbound.size() < total) {
            return std::nullopt;
        }
        std::vector<uint8_t> frame(inbound.begin(), inbound.begin() + total);
        inbound.erase(inbound.begin(), inbound.begin() + total);
        return frame;
    }

    // The SECC's canned answer for one DC entry-sequence request.
    static std::optional<Response> canned_response(const message_20::RequestVariant& request) {
        const auto sid = LINK_SESSION_ID;

        if (request.get_if<message_20::SupportedAppProtocolRequest>() != nullptr) {
            return Response{PT::SAP,
                            serialize_msg(message_20::SupportedAppProtocolResponse{
                                message_20::SupportedAppProtocolResponse::ResponseCode::OK_SuccessfulNegotiation, 1})};
        }

        if (request.get_if<message_20::SessionSetupRequest>() != nullptr) {
            // A valid establishment carries both a non-zero session id and an evseid.
            message_20::SessionSetupResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK_NewSessionEstablished;
            res.evseid = "DE*PNX*E12345";
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::AuthorizationSetupRequest>() != nullptr) {
            message_20::AuthorizationSetupResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.authorization_services = {message_20::datatypes::Authorization::EIM};
            res.certificate_installation_service = false;
            res.authorization_mode = message_20::datatypes::EIM_ASResAuthorizationMode{};
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::AuthorizationRequest>() != nullptr) {
            message_20::AuthorizationResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.evse_processing = Processing::Finished;
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::ServiceDiscoveryRequest>() != nullptr) {
            message_20::ServiceDiscoveryResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.energy_transfer_service_list = {{message_20::datatypes::ServiceCategory::DC, false}};
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::ServiceDetailRequest>() != nullptr) {
            message_20::ServiceDetailResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.service = message_20::to_underlying_value(message_20::datatypes::ServiceCategory::DC);
            res.service_parameter_list = {make_param_set(1, ControlMode::Dynamic)};
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::ServiceSelectionRequest>() != nullptr) {
            message_20::ServiceSelectionResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::DC_ChargeParameterDiscoveryRequest>() != nullptr) {
            message_20::DC_ChargeParameterDiscoveryResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.transfer_mode = message_20::datatypes::DC_CPDResEnergyTransferMode{};
            return Response{PT::Part20DC, serialize_msg(res)};
        }

        if (request.get_if<message_20::ScheduleExchangeRequest>() != nullptr) {
            message_20::ScheduleExchangeResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.processing = Processing::Finished;
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::DC_CableCheckRequest>() != nullptr) {
            message_20::DC_CableCheckResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.processing = Processing::Finished;
            return Response{PT::Part20DC, serialize_msg(res)};
        }

        if (request.get_if<message_20::DC_PreChargeRequest>() != nullptr) {
            message_20::DC_PreChargeResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.present_voltage = message_20::datatypes::from_float(PRECHARGE_VOLTAGE);
            return Response{PT::Part20DC, serialize_msg(res)};
        }

        if (request.get_if<message_20::PowerDeliveryRequest>() != nullptr) {
            message_20::PowerDeliveryResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            return Response{PT::Part20Main, serialize_msg(res)};
        }

        if (request.get_if<message_20::DC_ChargeLoopRequest>() != nullptr) {
            // Plain OK, no Terminate notification: the loop keeps running.
            message_20::DC_ChargeLoopResponse res{};
            res.header.session_id = sid;
            res.response_code = ResponseCode::OK;
            res.control_mode = message_20::datatypes::Dynamic_DC_CLResControlMode{};
            return Response{PT::Part20DC, serialize_msg(res)};
        }

        return std::nullopt;
    }

    int listen_fd{-1};
    int peer_fd{-1};
    uint16_t bound_port{0};
    bool dropped{false};
    int unanswered_count{0};
    int loop_request_count{0};
    std::vector<uint8_t> inbound;
};

ev::config::EvConfig link_config() {
    ev::config::EvConfig config{};
    config.interface_name = "lo";
    config.evcc_id = "02:00:00:00:00:01";
    config.send_delay = 5ms;
    // Far enough out that the response watchdog cannot be what ends any run below.
    config.response_timeout = 5s;
    return config;
}

// The SECC listener as a direct endpoint, in the raw wire byte order the SDP response carries.
io::Ipv6EndPoint loopback_endpoint(uint16_t port) {
    io::Ipv6EndPoint endpoint{};
    endpoint.port = port;
    std::memcpy(endpoint.address, &in6addr_loopback, sizeof(endpoint.address));
    return endpoint;
}

ev::params::DcChargeParams link_dc_params() {
    ev::params::DcChargeParams params{};
    params.target_voltage = PRECHARGE_VOLTAGE;
    return params;
}

} // namespace

SCENARIO("ISO15118-20 EV Controller ends the run when the SECC drops the data path") {
    // Watchdog is 5s, assertion budget is 1s, so ending in time proves the
    // transport (not the watchdog) ended the run.
    GIVEN("a Controller walked over a loopback link to a running DC charge loop") {
        SdpResponder responder;
        SeccLink secc;
        const std::set<int> own_sockets{responder.descriptor()};

        ev::feedback::Callbacks callbacks{};
        std::atomic_int connected_count{0};
        std::atomic_int stopped_count{0};
        callbacks.connected = [&connected_count](const io::Ipv6EndPoint&) { ++connected_count; };
        callbacks.stopped = [&stopped_count]() { ++stopped_count; };

        ev::Controller controller{link_config(), callbacks, link_dc_params()};
        ControllerRun run{controller};

        // The SDP socket exists only once loop() has registered the SDP client.
        std::optional<uint16_t> ev_port;
        REQUIRE(poll_until(
            [&]() {
                ev_port = sdp_rx_port(own_sockets);
                return ev_port.has_value();
            },
            5s));
        REQUIRE(responder.respond(*ev_port, secc.port()));

        // Serve the SECC side until the charge loop has turned over twice, proving the
        // link carried a full entry sequence and is live in both directions.
        const auto walked = poll_until(
            [&]() {
                secc.service();
                return secc.charge_loop_requests() >= 2;
            },
            10s);

        REQUIRE(walked);
        REQUIRE(connected_count == 1);
        REQUIRE(secc.accepted());
        // Every request came from the expected entry sequence.
        REQUIRE(secc.unanswered() == 0);
        REQUIRE(stopped_count == 0);

        WHEN("the SECC drops the connection") {
            secc.drop();

            THEN("the run ends promptly and fires stopped exactly once") {
                REQUIRE(poll_until([&]() { return stopped_count > 0; }, 1s));
                REQUIRE(stopped_count == 1);
            }
        }
    }
}

SCENARIO("ISO15118-20 EV Controller fires stopped once when the connected callback throws") {
    // establish_data_path runs from the SDP rx callback inside a reactor poll with
    // no try/catch of its own; the catch there must not itself fire stopped, or
    // loop()'s own fire on exit would double it.
    GIVEN("a Controller whose connected callback throws") {
        SdpResponder responder;
        SeccLink secc;
        const std::set<int> own_sockets{responder.descriptor()};

        ev::feedback::Callbacks callbacks{};
        std::atomic_int connected_count{0};
        std::atomic_int stopped_count{0};
        callbacks.connected = [&connected_count](const io::Ipv6EndPoint&) {
            ++connected_count;
            throw std::runtime_error("consumer connected callback failure");
        };
        callbacks.stopped = [&stopped_count]() { ++stopped_count; };

        ev::Controller controller{link_config(), callbacks, link_dc_params()};
        ControllerRun run{controller};

        std::optional<uint16_t> ev_port;
        REQUIRE(poll_until(
            [&]() {
                ev_port = sdp_rx_port(own_sockets);
                return ev_port.has_value();
            },
            5s));

        WHEN("the SDP response arrives and the callback throws") {
            REQUIRE(responder.respond(*ev_port, secc.port()));

            THEN("the throw is caught, the run ends and stopped fires exactly once") {
                // Well under the 18 s setup timeout, the only other way this run could end.
                REQUIRE(poll_until(
                    [&]() {
                        secc.service();
                        return stopped_count > 0;
                    },
                    2s));
                REQUIRE(connected_count == 1);
                REQUIRE(stopped_count == 1);
                // The throw pre-empted the connection, so the EV never connected.
                REQUIRE_FALSE(secc.accepted());
            }
        }
    }
}

SCENARIO("ISO15118-20 EV Controller connects to a direct endpoint with SDP disabled") {
    // enable_sdp=false skips discovery entirely: loop() must establish the data path
    // against direct_secc_endpoint and start the session there.
    GIVEN("a Controller pointed straight at a loopback SECC listener") {
        SeccLink secc;

        auto config = link_config();
        config.enable_sdp = false;
        config.direct_secc_endpoint = loopback_endpoint(secc.port());
        config.direct_security = v2gtp::Security::NO_TRANSPORT_SECURITY;

        ev::feedback::Callbacks callbacks{};
        std::atomic_int connected_count{0};
        std::atomic_int stopped_count{0};
        callbacks.connected = [&connected_count](const io::Ipv6EndPoint&) { ++connected_count; };
        callbacks.stopped = [&stopped_count]() { ++stopped_count; };

        ev::Controller controller{config, callbacks, link_dc_params()};

        WHEN("the loop runs and the SECC answers the entry sequence") {
            ControllerRun run{controller};

            THEN("the EV connects without any SDP exchange and walks to the charge loop") {
                const auto walked = poll_until(
                    [&]() {
                        secc.service();
                        return secc.charge_loop_requests() >= 1;
                    },
                    5s);

                REQUIRE(walked);
                REQUIRE(secc.accepted());
                REQUIRE(connected_count == 1);
                REQUIRE(secc.unanswered() == 0);
                REQUIRE(stopped_count == 0);
            }
        }
    }
}

SCENARIO("ISO15118-20 EV Controller ignores a plaintext SDP response when tls is require") {
    // The downgrade guard drops the response instead of connecting; the run then only
    // ends on the 18 s setup timeout, so this asserts the non-connect inside a short window.
    GIVEN("a Controller with tls require and a SECC advertising NO_TRANSPORT_SECURITY") {
        SdpResponder responder;
        SeccLink secc;
        const std::set<int> own_sockets{responder.descriptor()};

        auto config = link_config();
        config.tls.mode = ev::config::TlsMode::Require;

        ev::feedback::Callbacks callbacks{};
        std::atomic_int connected_count{0};
        callbacks.connected = [&connected_count](const io::Ipv6EndPoint&) { ++connected_count; };

        ev::Controller controller{config, callbacks, link_dc_params()};
        ControllerRun run{controller};

        std::optional<uint16_t> ev_port;
        REQUIRE(poll_until(
            [&]() {
                ev_port = sdp_rx_port(own_sockets);
                return ev_port.has_value();
            },
            5s));

        WHEN("the plaintext SDP response arrives") {
            REQUIRE(responder.respond(*ev_port, secc.port()));

            THEN("no data path is established") {
                const auto connected = poll_until(
                    [&]() {
                        secc.service();
                        return connected_count > 0 or secc.accepted();
                    },
                    500ms);
                REQUIRE_FALSE(connected);
                REQUIRE(connected_count == 0);
                REQUIRE_FALSE(secc.accepted());
            }
        }
    }
}

SCENARIO("ISO15118-20 EV Controller carries its AC_DER_SAE config and live inputs into the SAE requests") {
    GIVEN("a Controller walked over a loopback link to a running AC_DER_SAE charge loop") {
        // Filled on the test thread inside secc.service(), and declared first so they outlive secc.
        std::vector<std::string> sap_namespaces;
        std::vector<message_20::datatypes::sae::DER_SAE_AC_CPDReqEnergyTransferMode> cpd_requests;
        std::vector<message_20::datatypes::sae::DER_Dynamic_AC_CLReqControlMode> loop_modes;
        bool send_invalid = false;
        int invalid_answers = 0;
        int stop_requests = 0;

        SdpResponder responder;
        SeccLink secc;
        const std::set<int> own_sockets{responder.descriptor()};

        secc.responder_override = [&](const message_20::RequestVariant& request) -> std::optional<SeccLink::Response> {
            const auto sid = LINK_SESSION_ID;
            const auto sae = message_20::datatypes::ServiceCategory::AC_DER_SAE;
            if (const auto* req = request.get_if<message_20::SupportedAppProtocolRequest>()) {
                for (const auto& protocol : req->app_protocol) {
                    sap_namespaces.push_back(protocol.protocol_namespace);
                }
                return std::nullopt;
            }
            const auto* power_delivery = request.get_if<message_20::PowerDeliveryRequest>();
            if ((power_delivery != nullptr and
                 power_delivery->charge_progress == message_20::datatypes::Progress::Stop) or
                request.get_if<message_20::SessionStopRequest>() != nullptr) {
                ++stop_requests;
                return std::nullopt;
            }
            if (request.get_if<message_20::ServiceDiscoveryRequest>() != nullptr) {
                auto res = ok_res<message_20::ServiceDiscoveryResponse>(sid);
                res.energy_transfer_service_list = {{sae, false}};
                return SeccLink::Response{PT::Part20Main, serialize_msg(res)};
            }
            if (request.get_if<message_20::ServiceDetailRequest>() != nullptr) {
                auto res = ok_res<message_20::ServiceDetailResponse>(sid);
                res.service = message_20::to_underlying_value(sae);
                res.service_parameter_list = {make_param_set(1, ControlMode::Dynamic)};
                return SeccLink::Response{PT::Part20Main, serialize_msg(res)};
            }
            if (const auto* req = request.get_if<message_20::DER_SAE_AC_ChargeParameterDiscoveryRequest>()) {
                cpd_requests.push_back(req->transfer_mode);
                auto res = ok_res<message_20::DER_SAE_AC_ChargeParameterDiscoveryResponse>(sid);
                // [V2G20-3352]: Ongoing answers Ongoing.
                res.transfer_mode.processing = req->transfer_mode.processing;
                res.transfer_mode.nominal_frequency = message_20::datatypes::from_float(50.0f);
                res.transfer_mode.der_control_cpd_res = make_sae_cpd_control();
                return SeccLink::Response{PT::Part20DerSae, serialize_msg(res)};
            }
            if (const auto* req = request.get_if<message_20::DER_SAE_AC_ChargeLoopRequest>()) {
                loop_modes.push_back(
                    std::get<message_20::datatypes::sae::DER_Dynamic_AC_CLReqControlMode>(req->control_mode));
                auto res = make_sae_loop_res(sid, 5000.0f);
                if (send_invalid) {
                    ++invalid_answers;
                    // Decreasing x is invalid but still encodes.
                    std::get<message_20::datatypes::sae::DER_Dynamic_AC_CLResControlMode>(res.control_mode)
                        .der_control_cl_res.reactive_power_support_cl_res->volt_var->curve_data_points =
                        make_sae_points({108.0f, 92.0f});
                }
                return SeccLink::Response{PT::Part20DerSae, serialize_msg(res)};
            }
            return std::nullopt;
        };

        ev::feedback::Callbacks callbacks{};
        std::atomic_int stopped_count{0};
        std::atomic_int timed_out_count{0};
        std::atomic_int problem_reports{0};
        callbacks.stopped = [&stopped_count]() { ++stopped_count; };
        callbacks.timed_out = [&timed_out_count]() { ++timed_out_count; };
        callbacks.sae_der_control = [&problem_reports](const auto&, const ev::d20::der::DerControlProblems& problems) {
            if (not problems.empty()) {
                ++problem_reports;
            }
        };
        auto config = link_config();
        config.preferences.services = {message_20::datatypes::ServiceCategory::AC_DER_SAE};
        config.d20.sae_profile.inverter_serial_number = "SAE-LINK-01";
        // Supports what the SECC enables, so only the invalid control is a problem.
        config.d20.sae_profile.supported_modes |= sae::sae_function_bit(sae::DerBitMapFunctions::VoltVarFunction) |
                                                  sae::sae_function_bit(sae::DerBitMapFunctions::VoltWattFunction);
        config.d20.cpd_rounds = 2;
        config.d20.der_stop_on_invalid_control = true;
        ev::Controller controller{config, callbacks, ev::params::DcChargeParams{}, ev::params::AcChargeParams{}};
        ControllerRun run{controller};

        std::optional<uint16_t> ev_port;
        REQUIRE(poll_until(
            [&]() {
                ev_port = sdp_rx_port(own_sockets);
                return ev_port.has_value();
            },
            5s));
        REQUIRE(responder.respond(*ev_port, secc.port()));
        REQUIRE(poll_until(
            [&]() {
                secc.service();
                return not loop_modes.empty();
            },
            10s));
        REQUIRE(secc.unanswered() == 0);

        // [V2G20-3216], and the SECC side accepted it.
        REQUIRE(sap_namespaces == std::vector<std::string>{ISO20_AC_DER_SAE_PROTOCOL_NAMESPACE});

        // sae_profile and cpd_rounds reached the running session.
        REQUIRE(cpd_requests.size() == 2);
        REQUIRE(cpd_requests[0].processing == Processing::Ongoing);
        REQUIRE(cpd_requests[1].processing == Processing::Finished);
        REQUIRE(cpd_requests[0].inverter_details.inverter_serial_number == "SAE-LINK-01");

        // Nothing measured yet: the profile nominals.
        REQUIRE(message_20::datatypes::from_RationalNumber(loop_modes.front().present_voltage) ==
                Catch::Approx(230.0f));
        REQUIRE(message_20::datatypes::from_RationalNumber(loop_modes.front().present_frequency) ==
                Catch::Approx(50.0f));
        REQUIRE(loop_modes.front().der_alarm_status == 0);

        WHEN("present voltage, frequency and DER alarm status are updated mid-loop") {
            controller.update_present_voltage(240.0f);
            controller.update_present_frequency(49.5f);
            controller.update_der_alarm_status(0x3);

            THEN("a later SAE charge-loop request carries them") {
                REQUIRE(poll_until(
                    [&]() {
                        secc.service();
                        const auto& mode = loop_modes.back();
                        return message_20::datatypes::from_RationalNumber(mode.present_voltage) ==
                                   Catch::Approx(240.0f) and
                               message_20::datatypes::from_RationalNumber(mode.present_frequency) ==
                                   Catch::Approx(49.5f) and
                               mode.der_alarm_status == 0x3;
                    },
                    10s));
                REQUIRE(secc.unanswered() == 0);
                REQUIRE(stopped_count == 0);

                // der_stop_on_invalid_control reached the running session too.
                send_invalid = true;
                REQUIRE(poll_until(
                    [&]() {
                        secc.service();
                        return stopped_count > 0;
                    },
                    2s));
                secc.service();

                // The first invalid control ended the session, without warning and continuing, without
                // PowerDelivery(Stop) or SessionStop, and before any response timeout. Its block still
                // reached the owner, once, with its problems.
                REQUIRE(invalid_answers == 1);
                REQUIRE(problem_reports == 1);
                REQUIRE(stop_requests == 0);
                REQUIRE(timed_out_count == 0);
                REQUIRE(secc.unanswered() == 0);
            }
        }
    }
}

SCENARIO("ISO15118-20 EV Controller re-joins its paused session at ChargeParameterDiscovery") {
    GIVEN("a Controller paused from a running DC charge loop over a loopback link") {
        SeccLink first_secc;
        first_secc.responder_override =
            [](const message_20::RequestVariant& request) -> std::optional<SeccLink::Response> {
            if (request.get_if<message_20::DC_WeldingDetectionRequest>() != nullptr) {
                auto res = ok_res<message_20::DC_WeldingDetectionResponse>(LINK_SESSION_ID);
                res.present_voltage = message_20::datatypes::from_float(0.0f);
                return SeccLink::Response{PT::Part20DC, serialize_msg(res)};
            }
            if (request.get_if<message_20::SessionStopRequest>() != nullptr) {
                return SeccLink::Response{PT::Part20Main,
                                          serialize_msg(ok_res<message_20::SessionStopResponse>(LINK_SESSION_ID))};
            }
            return std::nullopt;
        };

        auto config = link_config();
        config.enable_sdp = false;
        config.direct_secc_endpoint = loopback_endpoint(first_secc.port());
        config.direct_security = v2gtp::Security::NO_TRANSPORT_SECURITY;

        std::optional<ev::config::PausedSession> paused;
        {
            ev::feedback::Callbacks callbacks{};
            std::atomic_int stopped_count{0};
            callbacks.stopped = [&stopped_count]() { ++stopped_count; };
            ev::Controller controller{config, callbacks, link_dc_params()};
            ControllerRun run{controller};

            REQUIRE(poll_until(
                [&]() {
                    first_secc.service();
                    return first_secc.charge_loop_requests() >= 1;
                },
                5s));
            controller.request_pause();
            REQUIRE(poll_until(
                [&]() {
                    first_secc.service();
                    return stopped_count > 0;
                },
                5s));
            REQUIRE(first_secc.unanswered() == 0);
            paused = controller.paused_session();
        }
        REQUIRE(paused.has_value());
        REQUIRE(paused->protocol_namespace == ISO20_DC_PROTOCOL_NAMESPACE);
        REQUIRE(paused->selection);
        REQUIRE(paused->selection->service == ev::config::Service::DC);
        REQUIRE(paused->selection->payment == ev::config::Payment::ExternalPayment);
        REQUIRE(paused->selected_service->parameter_set_id);

        WHEN("the next Controller starts from paused_session() and the SECC joins the old session") {
            SeccLink resumed_secc;
            int authorization_setup_requests = 0;
            int cpd_requests = 0;
            resumed_secc.responder_override =
                [&](const message_20::RequestVariant& request) -> std::optional<SeccLink::Response> {
                if (request.get_if<message_20::SessionSetupRequest>() != nullptr) {
                    auto res = ok_res<message_20::SessionSetupResponse>(LINK_SESSION_ID);
                    res.response_code = ResponseCode::OK_OldSessionJoined;
                    res.evseid = "DE*PNX*E12345";
                    return SeccLink::Response{PT::Part20Main, serialize_msg(res)};
                }
                authorization_setup_requests += request.get_if<message_20::AuthorizationSetupRequest>() != nullptr;
                cpd_requests += request.get_if<message_20::DC_ChargeParameterDiscoveryRequest>() != nullptr;
                return std::nullopt;
            };

            config.direct_secc_endpoint = loopback_endpoint(resumed_secc.port());
            config.resume = paused;
            ev::Controller controller{config, ev::feedback::Callbacks{}, link_dc_params()};
            ControllerRun run{controller};

            THEN("the resumed session's first request after SessionSetup is DC ChargeParameterDiscovery") {
                REQUIRE(poll_until(
                    [&]() {
                        resumed_secc.service();
                        return cpd_requests > 0;
                    },
                    5s));
                REQUIRE(authorization_setup_requests == 0);
                REQUIRE(resumed_secc.unanswered() == 0);
            }
        }
    }
}

SCENARIO("ISO15118-20 EV Controller names the connection in connect failure logs") {
    struct Capture {
        int fd{::socket(AF_INET6, SOCK_STREAM, 0)};
        std::atomic_bool connection_failure{false};
        std::atomic_bool old_name{false};

        ~Capture() {
            io::set_logging_callback([](LogLevel, const std::string&) {});
            if (fd >= 0) {
                ::close(fd);
            }
        }
    } capture;
    REQUIRE(capture.fd >= 0);
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_addr = in6addr_loopback;
    REQUIRE(::bind(capture.fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
    socklen_t length = sizeof(address);
    REQUIRE(::getsockname(capture.fd, reinterpret_cast<sockaddr*>(&address), &length) == 0);

    io::set_logging_callback([&](LogLevel, const std::string& message) {
        if (message.find("EV Controller: connect failed; stopping") != std::string::npos) {
            capture.connection_failure = true;
        }
        if (message.find("data client") != std::string::npos) {
            capture.old_name = true;
        }
    });

    auto config = link_config();
    config.enable_sdp = false;
    config.direct_secc_endpoint = loopback_endpoint(ntohs(address.sin6_port));
    config.direct_security = v2gtp::Security::NO_TRANSPORT_SECURITY;
    std::atomic_bool stopped{false};
    ev::feedback::Callbacks callbacks{};
    callbacks.stopped = [&]() { stopped = true; };
    {
        ev::Controller controller{config, callbacks, link_dc_params()};
        ControllerRun run{controller};
        REQUIRE(poll_until([&]() { return stopped.load(); }, 2s));
    }
    CHECK(capture.connection_failure);
    CHECK_FALSE(capture.old_name);
}
