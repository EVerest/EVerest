// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

// Shared helpers for the reactor-driven EV session integration tests: drive an
// ev::session::Session by framing/injecting V2GTP bytes over a real fd_event_handler
// reactor. Separate from the FSM-unit fixture (fsm/helper.hpp).

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>

#include <catch2/catch_test_macros.hpp>

#include <cbv2g/exi_v2gtp.h>

#include <everest/io/event/fd_event_handler.hpp>
#include <everest/util/async/monitor.hpp>

#include <iso15118/d20/ac_powers.hpp>
#include <iso15118/io/sdp_packet.hpp>
#include <iso15118/io/stream_view.hpp>
#include <iso15118/message/ac_der_sae_charge_loop.hpp>
#include <iso15118/message/ac_der_sae_charge_parameter_discovery.hpp>
#include <iso15118/message/common_types.hpp>
#include <iso15118/message/supported_app_protocol.hpp>
#include <iso15118/message/type.hpp>
#include <iso15118/message/v2g_message_type.hpp>
#include <iso15118/message/variant.hpp>
#include <iso15118/session/protocol.hpp>
#include <iso15118/v2gtp/sdp.hpp>

#include <iso15118/ev/controller.hpp>
#include <iso15118/ev/d20/der/sae_validation.hpp>
#include <iso15118/ev/detail/session/session.hpp>
#include <iso15118/ev/feedback.hpp>
#include <iso15118/ev/params/ac.hpp>
#include <iso15118/ev/params/dc.hpp>
#include <iso15118/ev/params/iso2_ac.hpp>

namespace iso15118::ev::test {

using d20::der::DerControlFunctions;
using d20::der::DerControlProblems;
using params::AcChargeParams;
using params::DcChargeParams;
using params::EvSessionParams;
using session::Session;
using session::SessionTiming;

// The DER configuration reaches the FSM through SessionOptions; tests still name the two
// values separately, so fold them in here.
inline d20::SessionOptions with_der(d20::SessionOptions options, DerControlFunctions functions,
                                    bool stop_on_unsupported) {
    options.d20.der_control_functions = functions;
    options.d20.der_stop_on_unsupported_functions = stop_on_unsupported;
    return options;
}

using namespace std::chrono_literals;

// The single -20 DC entry an ev::session::Session advertises. Passed at each ctor site.
inline std::vector<message_20::SupportedAppProtocol> default_advertised_app_protocols() {
    return {{"urn:iso:std:iso:15118:-20:DC", 1, 0, 1, 1}};
}

// The single -20 AC entry an AC-configured ev::session::Session advertises.
inline std::vector<message_20::SupportedAppProtocol> default_advertised_ac_app_protocols() {
    return {{"urn:iso:std:iso:15118:-20:AC", 1, 0, 1, 1}};
}

// DER control functions the fixture supports by default, mirroring the module
// manifest defaults.
inline DerControlFunctions default_der_control_functions() {
    DerControlFunctions functions{};
    functions.dso_q_setpoint_provision = true;
    functions.dso_cos_phi_setpoint_provision = true;
    return functions;
}

// Points with the given x values, y fixed at 1.
inline message_20::datatypes::sae::CurveDataPointsList make_sae_points(std::initializer_list<float> x_values) {
    message_20::datatypes::sae::CurveDataPointsList points;
    for (const auto x : x_values) {
        points.push_back({message_20::datatypes::from_float(x), message_20::datatypes::from_float(1.0f)});
    }
    return points;
}

// AMD1 M.2.2.1.10 and M.2.2.1.11: x in s, y in V or Hz.
inline message_20::datatypes::sae::DERCurve make_sae_trip_curve(message_20::datatypes::sae::DERUnit y_unit) {
    message_20::datatypes::sae::DERCurve curve;
    curve.x_unit = message_20::datatypes::sae::DERUnit::s;
    curve.y_unit = y_unit;
    curve.curve_data_points = make_sae_points({0.16f, 2.0f});
    return curve;
}

// A DERControlCPDRes that encodes to EXI: every mandatory curve carries points. Permits service
// and enables volt var and volt watt.
inline message_20::datatypes::sae::DERControlCPDRes make_sae_cpd_control() {
    using DERUnit = message_20::datatypes::sae::DERUnit;
    message_20::datatypes::sae::DERControlCPDRes control;
    control.voltage_trip.over_voltage_must_trip_curve = make_sae_trip_curve(DERUnit::V);
    control.voltage_trip.under_voltage_must_trip_curve = make_sae_trip_curve(DERUnit::V);
    control.frequency_trip.over_frequency_must_trip_curve = make_sae_trip_curve(DERUnit::Hz);
    control.frequency_trip.under_frequency_must_trip_curve = make_sae_trip_curve(DERUnit::Hz);
    control.enter_service_cpd_res.permit_service = true;

    auto& reactive = control.reactive_power_support_cpd_res;
    reactive.volt_var.enable = true;
    reactive.volt_var.curve_data_points = make_sae_points({92.0f, 108.0f});
    reactive.watt_var.curve_data_points = make_sae_points({-100.0f, 100.0f});

    auto& active = control.active_power_support_cpd_res;
    active.volt_watt.enable = true;
    active.volt_watt.curve_data_points = make_sae_points({106.0f, 110.0f});
    return control;
}

// A Dynamic SAE ChargeLoopResponse: service permitted, volt var enabled, the given active power target.
inline message_20::DER_SAE_AC_ChargeLoopResponse make_sae_loop_res(const message_20::datatypes::SessionId& sid,
                                                                   float target_active_power) {
    message_20::DER_SAE_AC_ChargeLoopResponse res{};
    res.header.session_id = sid;
    res.response_code = message_20::datatypes::ResponseCode::OK;
    message_20::datatypes::sae::DER_Dynamic_AC_CLResControlMode mode{};
    mode.target_active_power = message_20::datatypes::from_float(target_active_power);
    mode.der_control_cl_res.enter_service_cl_res.permit_service = true;
    message_20::datatypes::sae::VoltVar volt_var{};
    volt_var.enable = true;
    volt_var.curve_data_points = make_sae_points({92.0f, 108.0f});
    mode.der_control_cl_res.reactive_power_support_cl_res =
        message_20::datatypes::sae::ReactivePowerSupportCLRes{std::nullopt, volt_var, std::nullopt, std::nullopt};
    res.control_mode = mode;
    return res;
}

// Frame a payload with the 8-byte V2GTP header, mirroring Session's own framing.
inline std::vector<uint8_t> frame_payload(v2gtp::PayloadType payload_type, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> frame(io::SdpPacket::V2GTP_HEADER_SIZE + payload.size());
    V2GTP20_WriteHeader(frame.data(), static_cast<uint32_t>(payload.size()), static_cast<uint16_t>(payload_type));
    std::copy(payload.begin(), payload.end(), frame.begin() + io::SdpPacket::V2GTP_HEADER_SIZE);
    return frame;
}

// Valid header is {0x01, 0xFE, ...}; a corrupt version makes parse_header reject it.
inline std::vector<uint8_t> bad_version_header() {
    std::vector<uint8_t> frame(io::SdpPacket::V2GTP_HEADER_SIZE, 0x00);
    frame[0] = 0xFF;
    frame[1] = 0xFF;
    return frame;
}

// A well-formed header declaring a payload longer than the accumulator holds.
inline std::vector<uint8_t> oversized_header() {
    auto frame = frame_payload(v2gtp::PayloadType::SAP, {0x00});
    const uint32_t length = htonl(static_cast<uint32_t>(io::MAX_V2G_PACKET_SIZE));
    std::memcpy(frame.data() + 4, &length, sizeof(length));
    frame.resize(io::SdpPacket::V2GTP_HEADER_SIZE);
    return frame;
}

// Framed for a real payload type, but not an EXI document for it.
inline std::vector<uint8_t> garbage_exi() {
    return {0xde, 0xad, 0xbe, 0xef};
}

template <typename Msg> std::vector<uint8_t> serialize_msg(const Msg& msg) {
    uint8_t buffer[1024];
    io::StreamOutputView out({buffer, sizeof(buffer)});
    const auto size = message_20::serialize(msg, out);
    return std::vector<uint8_t>(buffer, buffer + size);
}

inline v2gtp::PayloadType header_payload_type(const std::vector<uint8_t>& frame) {
    uint16_t tmp;
    std::memcpy(&tmp, frame.data() + 2, sizeof(tmp));
    return static_cast<v2gtp::PayloadType>(ntohs(tmp));
}

inline message_20::RequestVariant decode_frame(const std::vector<uint8_t>& frame) {
    const auto payload_type = header_payload_type(frame);
    uint32_t len_be;
    std::memcpy(&len_be, frame.data() + 4, sizeof(len_be));
    const auto payload_len = ntohl(len_be);
    return message_20::RequestVariant{
        payload_type, io::StreamInputView{frame.data() + io::SdpPacket::V2GTP_HEADER_SIZE, payload_len}};
}

// Run the reactor (driving the Session's timers) until a predicate holds or a
// budget elapses. Returns the final predicate value.
template <typename Predicate>
bool run_reactor_until(everest::lib::io::event::fd_event_handler& reactor, Predicate predicate,
                       std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (not predicate() and std::chrono::steady_clock::now() < deadline) {
        reactor.poll(std::chrono::milliseconds{1});
        reactor.run_actions();
    }
    return predicate();
}

// Poll @p work on a cadence until done or @p budget elapses; for tests observing
// a Controller's own reactor on a worker thread, which the test thread must not touch.
template <typename Work> bool poll_until(Work work, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        if (work()) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return work();
}

// Runs Controller::loop() on a worker thread and always stops and joins it.
// Catch2 abandons a section by throwing and re-entering enclosing blocks, so a
// bare thread joined inside a section would be left joinable on the abandoned
// path, terminating the process instead of reporting the failure.
class ControllerRun {
public:
    explicit ControllerRun(Controller& controller_) :
        controller(controller_), worker([&controller_]() { controller_.loop(); }) {
    }

    ~ControllerRun() {
        controller.shutdown();
        if (worker.joinable()) {
            worker.join();
        }
    }

    ControllerRun(const ControllerRun&) = delete;
    ControllerRun& operator=(const ControllerRun&) = delete;

private:
    Controller& controller;
    std::thread worker;
};

// Owns everything a reactor session test needs, replacing the ~20-line construction
// block otherwise copy-pasted per test. Wired callbacks/seam capture `this` and read
// the mutable config members live, so tests may flip `refuse_send` /
// `timed_out_throws` after construction and have it take effect at the next seam hit.
class SessionFixture {
public:
    explicit SessionFixture(
        message_20::datatypes::Identifier evcc_id = "EVTESTID01", SessionTiming timing = SessionTiming{5ms, 100ms},
        DcChargeParams params = default_params(),
        std::vector<message_20::SupportedAppProtocol> protocols = default_advertised_app_protocols(),
        message_20::datatypes::ServiceCategory energy_service = message_20::datatypes::ServiceCategory::DC,
        AcChargeParams ac_seed = AcChargeParams{},
        DerControlFunctions der_control_functions = default_der_control_functions(),
        bool der_stop_on_unsupported_functions = true, d20::SessionOptions options = {},
        EvSessionParams session_params = {}) :
        dc_params(std::move(params)),
        ac_params(std::move(ac_seed)),
        session(make_callbacks(), make_send(), reactor, timing, std::move(evcc_id), std::move(protocols), &dc_params,
                &ac_params, energy_service,
                with_der(std::move(options), der_control_functions, der_stop_on_unsupported_functions),
                std::move(session_params)) {
    }

    everest::lib::io::event::fd_event_handler reactor;
    std::vector<std::vector<uint8_t>> captured;

    // Feedback flags, set by the wired callbacks.
    std::vector<std::pair<float, int>> welding_failures;
    bool explicit_end = false;
    bool timed_out = false;
    int timed_out_count = 0;
    int power_delivery_start_count = 0;
    bool ev_power_ready = false;
    bool dc_power_on = false;
    bool stop_from_charger = false;
    bool ac_limits = false;
    bool ac_bpt_limits = false;
    bool ac_der_limits = false;
    bool dc_bpt_limits = false;
    bool ac_target_power = false;
    bool der_control = false;

    // AC_DER_SAE feedback, every firing in order.
    std::vector<iso15118::d20::AcTargetPower> ac_targets;
    std::vector<DerControlProblems> sae_cpd_problems;
    std::vector<message_20::datatypes::sae::DER_Dynamic_AC_CLResControlMode> sae_der_controls;
    std::vector<DerControlProblems> sae_der_control_problems;
    std::vector<std::uint32_t> sae_enabled_modes;

    // Session-level feedback observation.
    std::vector<feedback::Signal> signals;
    // Called after a signal is recorded, so a test can act as an owner that re-enters the Session.
    std::function<void(feedback::Signal)> on_signal;
    std::vector<float> outside_voltages;
    std::vector<config::Selection> selections;
    std::vector<config::SelectionMismatch> mismatches;
    std::optional<ProtocolId> selected_protocol{std::nullopt};
    std::string evse_id;
    std::optional<feedback::DcMaximumLimits> dc_present_limits{std::nullopt};
    int pause_from_charger_count = 0;
    std::vector<V2gMessageType> v2g_messages;

    // Outbound seam observation / control.
    int send_attempts = 0;
    bool refuse_send = false;
    bool defer_send_completion = false;

    // When set, the timed_out callback throws after bumping its count (pins one-shot delivery).
    bool timed_out_throws = false;

private:
    static DcChargeParams default_params() {
        // Realistic precharge target so DC_PreCharge completes on an in-tolerance
        // voltage rather than a degenerate 0 V match.
        DcChargeParams p{};
        p.target_voltage = 400.0f;
        return p;
    }

    feedback::Callbacks make_callbacks() {
        feedback::Callbacks cb{};
        cb.welding_detection_failed = [this](float voltage, int cycles) {
            welding_failures.emplace_back(voltage, cycles);
        };
        cb.session_stop_acknowledged = [this] { explicit_end = true; };
        cb.timed_out = [this]() {
            ++timed_out_count;
            timed_out = true;
            if (timed_out_throws) {
                throw std::runtime_error("consumer timed_out callback failure");
            }
        };
        cb.power_delivery_start_sent = [this] { ++power_delivery_start_count; };
        cb.ev_power_ready = [this]() { ev_power_ready = true; };
        cb.dc_power_on = [this]() { dc_power_on = true; };
        cb.stop_from_charger = [this]() { stop_from_charger = true; };
        cb.ac_limits = [this](const message_20::datatypes::AC_CPDResEnergyTransferMode&) { ac_limits = true; };
        cb.ac_bpt_limits = [this](const message_20::datatypes::BPT_AC_CPDResEnergyTransferMode&) {
            ac_bpt_limits = true;
        };
        cb.ac_der_limits = [this](const message_20::datatypes::DER_AC_CPDResEnergyTransferMode&) {
            ac_der_limits = true;
        };
        cb.dc_bpt_limits = [this](const message_20::datatypes::BPT_DC_CPDResEnergyTransferMode&) {
            dc_bpt_limits = true;
        };
        cb.ac_target_power = [this](const iso15118::d20::AcTargetPower& target) {
            ac_target_power = true;
            ac_targets.push_back(target);
        };
        cb.sae_cpd_limits = [this](const message_20::datatypes::sae::DER_SAE_AC_CPDResEnergyTransferMode&,
                                   const DerControlProblems& problems) { sae_cpd_problems.push_back(problems); };
        cb.sae_der_control = [this](const message_20::datatypes::sae::DER_Dynamic_AC_CLResControlMode& mode,
                                    const DerControlProblems& problems) {
            sae_der_controls.push_back(mode);
            sae_der_control_problems.push_back(problems);
        };
        cb.sae_enabled_modes = [this](std::uint32_t modes) { sae_enabled_modes.push_back(modes); };
        cb.der_control = [this](const message_20::datatypes::DER_Dynamic_AC_CLResControlMode&) { der_control = true; };
        cb.signal = [this](feedback::Signal s) {
            signals.push_back(s);
            if (on_signal) {
                on_signal(s);
            }
        };
        cb.ac_voltage_out_of_range = [this](float voltage) { outside_voltages.push_back(voltage); };
        cb.selected = [this](const auto& selection) { selections.push_back(selection); };
        cb.no_match = [this](const auto& mismatch) { mismatches.push_back(mismatch); };
        cb.selected_protocol = [this](ProtocolId p) { selected_protocol = p; };
        cb.evse_id = [this](const std::string& id) { evse_id = id; };
        cb.dc_evse_present_limits = [this](const feedback::DcMaximumLimits& limits) { dc_present_limits = limits; };
        cb.pause_from_charger = [this]() { ++pause_from_charger_count; };
        cb.v2g_message = [this](const V2gMessageType& type) { v2g_messages.push_back(type); };
        return cb;
    }

    Session::OutboundSend make_send() {
        return [this](std::vector<uint8_t> frame) {
            ++send_attempts;
            if (refuse_send) {
                return false;
            }
            captured.push_back(std::move(frame));
            if (not defer_send_completion) {
                session.on_request_sent();
            }
            return true;
        };
    }

    everest::lib::util::monitor<DcChargeParams> dc_params;
    everest::lib::util::monitor<AcChargeParams> ac_params;

public:
    Session session;
};

// One walk step: inject a response frame, run until the Session emits the next
// request, and assert it decodes as ExpectedReq. `step` labels failures for
// localization.
template <typename ExpectedReq, typename ResponseMsg>
ExpectedReq inject_then_expect(SessionFixture& fx, const char* step, const ResponseMsg& response,
                               v2gtp::PayloadType response_type) {
    INFO("walk step: " << step);
    const auto before = fx.captured.size();
    fx.session.on_bytes_received(frame_payload(response_type, serialize_msg(response)));
    REQUIRE(run_reactor_until(
        fx.reactor, [&]() { return fx.captured.size() > before; }, 1s));
    auto variant = decode_frame(fx.captured.back());
    const auto* request = variant.get_if<ExpectedReq>();
    REQUIRE(request != nullptr);
    return *request;
}

// A response of type Res bound to the session and carrying \p code, with every message-specific
// field left default. Walk steps differ in those fields, not in this preamble.
template <typename Res>
Res ok_res(const message_20::datatypes::SessionId& sid,
           message_20::datatypes::ResponseCode code = message_20::datatypes::ResponseCode::OK) {
    Res res{};
    res.header.session_id = sid;
    res.response_code = code;
    return res;
}

std::unique_ptr<SessionFixture> welding_fixture_d20();
std::unique_ptr<SessionFixture> welding_fixture_d2();

} // namespace iso15118::ev::test
