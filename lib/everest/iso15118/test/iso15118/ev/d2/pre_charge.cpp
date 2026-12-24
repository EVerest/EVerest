// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "helper.hpp"

#include <iso15118/ev/d2/state/cable_check.hpp>
#include <iso15118/message_2/cable_check.hpp>

#include <iso15118/ev/d2/state/pre_charge.hpp>
#include <iso15118/message_2/authorization.hpp>
#include <iso15118/message_2/pre_charge.hpp>
#include <iso15118/message_2/session_stop.hpp>

using namespace iso15118;
namespace dt = message_2::datatypes;

namespace {

message_2::PreChargeResponse make_response(const message_2::Header& header, dt::ResponseCode code,
                                           double present_voltage) {
    message_2::PreChargeResponse res;
    res.header = header;
    res.response_code = code;
    res.evse_present_voltage = dt::to_physical_value(present_voltage, dt::Unit::V);
    return res;
}

const auto by_cable_check = d2_entered_by([](D2StateHelper& helper) {
    auto res = d2_ok<message_2::CableCheckResponse>();
    res.evse_processing = dt::EVSEProcessing::Finished;
    res.dc_evse_status.isolation_status = dt::IsolationLevel::Valid;
    auto cable_check = ev::d2::state::CableCheck::begin(helper.get_context()).new_state;
    // Draining the first request, the response answers it.
    helper.handle_response(res);
    auto result = cable_check->feed(ev::d2::Event::V2GTP_MESSAGE);
    REQUIRE(result.output == ev::d2::Disposition::Transitioning);
    return std::move(result.new_state);
});

} // namespace

SCENARIO("ISO15118-2 EV PreCharge's request carries the target voltage at zero current") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed, by_cable_check};

    const auto request = primed.take_requests().get<message_2::PreChargeRequest>();
    REQUIRE(request.has_value());
    REQUIRE(request->header.session_id == D2_SESSION_ID);
    REQUIRE(dt::from_physical_value(request->ev_target_voltage) == 400.0);
    REQUIRE(dt::from_physical_value(request->ev_target_current) == 0.0);
    REQUIRE(request->dc_ev_status.ev_ready == true);
}

SCENARIO("ISO15118-2 EV PreCharge resends until the voltage converges") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed, by_cable_check};

    REQUIRE(primed.helper.get_message_exchange().take_request().has_value());
    primed.handle_response(make_response(d2_header(), dt::ResponseCode::OK, 100.0));
    const auto result = primed.feed(ev::d2::Event::V2GTP_MESSAGE);

    REQUIRE(result.output == ev::d2::Disposition::Awaiting);
    REQUIRE(primed.take_requests().get<message_2::PreChargeRequest>().has_value());
}

SCENARIO("ISO15118-2 EV PreCharge publishes dc_power_on and starts power delivery on convergence") {
    bool power_on = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_power_on = [&power_on]() { power_on = true; };
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed};

    primed.handle_response(make_response(d2_header(), dt::ResponseCode::OK, 395.0));
    REQUIRE(primed.feed(ev::d2::Event::V2GTP_MESSAGE).transitioned() == true);

    REQUIRE(power_on);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d2::StateID::PowerDelivery);
}

// [V2G2-587]: after PreChargeRes the SECC takes only PreChargeReq or PowerDeliveryReq.
SCENARIO("ISO15118-2 EV PreCharge stops a latched EV stop, pause or EmergencyShutdown through PowerDelivery(Stop)") {
    enum class Latched {
        Stop,
        Pause,
        EmergencyShutdown
    };
    const auto latched = GENERATE(Latched::Stop, Latched::Pause, Latched::EmergencyShutdown);
    const auto voltage = GENERATE(100.0, 395.0);
    const bool pause = latched == Latched::Pause;
    bool power_on = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_power_on = [&power_on]() { power_on = true; };
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed};

    if (latched == Latched::EmergencyShutdown) {
        primed.helper.latch(ev::d20::EmergencyShutdown{});
    } else {
        primed.ctx.set_stop_charging_requested(not pause);
        primed.ctx.set_pause_charging_requested(pause);
    }
    primed.handle_response(make_response(d2_header(), dt::ResponseCode::OK, voltage));
    REQUIRE(primed.feed(ev::d2::Event::V2GTP_MESSAGE).transitioned() == true);

    REQUIRE_FALSE(power_on);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d2::StateID::PowerDelivery);
    const auto stop = primed.take_requests().get<message_2::PowerDeliveryRequest>();
    REQUIRE(stop.has_value());
    CHECK(stop->charge_progress == dt::ChargeProgress::Stop);
    REQUIRE(stop->dc_ev_power_delivery_parameter.has_value());
    CHECK_FALSE(stop->dc_ev_power_delivery_parameter->dc_ev_status.ev_ready);

    primed.handle_response(d2_ok<message_2::PowerDeliveryResponse>());
    primed.feed(ev::d2::Event::V2GTP_MESSAGE);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d2::StateID::SessionStop);
    const auto end = primed.take_requests().get<message_2::SessionStopRequest>();
    REQUIRE(end.has_value());
    CHECK(end->charging_session == (pause ? dt::ChargingSession::Pause : dt::ChargingSession::Terminate));
}

SCENARIO("ISO15118-2 EV PreCharge never converges on a non-positive target voltage") {
    bool power_on = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_power_on = [&power_on]() { power_on = true; };
    const auto seed_zero_target = [](D2StateHelper& helper) {
        auto params = default_dc_params();
        params.target_voltage = 0.0f;
        helper.set_dc_params(params);
    };
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, ev::params::EvSessionParams{}, false, seed_zero_target,
                                                 by_cable_check};

    REQUIRE(primed.helper.get_message_exchange().take_request().has_value());
    primed.handle_response(make_response(d2_header(), dt::ResponseCode::OK, 0.0));
    const auto result = primed.feed(ev::d2::Event::V2GTP_MESSAGE);

    REQUIRE(result.output == ev::d2::Disposition::Awaiting);
    REQUIRE_FALSE(power_on);
    REQUIRE(primed.take_requests().get<message_2::PreChargeRequest>().has_value());
}

SCENARIO("ISO15118-2 EV PreCharge rejects malformed responses") {
    const ev::feedback::Callbacks callbacks{};
    const auto make_fsm = [](D2StateHelper& helper) {
        auto& ctx = helper.get_context();
        ctx.set_session_id(D2_SESSION_ID);
        return fsm::v2::FSM<ev::d2::StateBase>{ctx.create_state<ev::d2::state::PreCharge>()};
    };
    const auto make_ok = [](const message_2::Header& header) {
        return make_response(header, dt::ResponseCode::OK, 400.0);
    };
    message_2::AuthorizationResponse wrong;
    wrong.header = d2_header();
    wrong.response_code = dt::ResponseCode::OK;
    wrong.evse_processing = dt::EVSEProcessing::Finished;
    check_rejection_paths(callbacks, ev::d2::StateID::PreCharge, make_fsm, make_ok, wrong);
}

// [V2G2-587]: after PreChargeRes the SECC takes only PreChargeReq or PowerDeliveryReq.
SCENARIO("ISO15118-2 EV PreCharge answers charger StopCharging with PowerDelivery(Stop)") {
    const auto voltage = GENERATE(100.0, 395.0);
    const auto ev_stop = GENERATE(false, true);
    const auto ev_pause = GENERATE(false, true);
    int stops = 0;
    bool power_on = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.stop_from_charger = [&stops]() { ++stops; };
    callbacks.dc_power_on = [&power_on]() { power_on = true; };
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed, by_cable_check};
    primed.ctx.set_stop_charging_requested(ev_stop);
    primed.ctx.set_pause_charging_requested(ev_pause);
    auto res = make_response(d2_header(), dt::ResponseCode::OK, voltage);
    res.dc_evse_status.notification = dt::EVSENotification::StopCharging;

    primed.handle_response(res);
    const auto result = primed.feed(ev::d2::Event::V2GTP_MESSAGE);

    CHECK(result.output == ev::d2::Disposition::Transitioning);
    CHECK(primed.fsm.get_current_state_id() == ev::d2::StateID::PowerDelivery);
    CHECK(stops == 1);
    CHECK_FALSE(power_on);
    const auto request = primed.take_requests().get<message_2::PowerDeliveryRequest>();
    REQUIRE(request.has_value());
    CHECK(request->charge_progress == dt::ChargeProgress::Stop);
    REQUIRE(request->dc_ev_power_delivery_parameter.has_value());
    CHECK_FALSE(request->dc_ev_power_delivery_parameter->dc_ev_status.ev_ready);
}

// A shutdown status code stops the EV even when the notification is None.
SCENARIO("ISO15118-2 EV PreCharge answers an EVSE shutdown status code with PowerDelivery(Stop)") {
    const auto code = GENERATE(dt::DC_EVSEStatusCode::EVSE_Shutdown, dt::DC_EVSEStatusCode::EVSE_EmergencyShutdown);
    const auto voltage = GENERATE(100.0, 395.0);
    int stops = 0;
    bool power_on = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.stop_from_charger = [&stops]() { ++stops; };
    callbacks.dc_power_on = [&power_on]() { power_on = true; };
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed, by_cable_check};
    auto res = make_response(d2_header(), dt::ResponseCode::OK, voltage);
    res.dc_evse_status.notification = dt::EVSENotification::None;
    res.dc_evse_status.status_code = code;

    primed.handle_response(res);
    const auto result = primed.feed(ev::d2::Event::V2GTP_MESSAGE);

    CHECK(result.output == ev::d2::Disposition::Transitioning);
    CHECK(primed.fsm.get_current_state_id() == ev::d2::StateID::PowerDelivery);
    CHECK(stops == 1);
    CHECK_FALSE(power_on);
    const auto request = primed.take_requests().get<message_2::PowerDeliveryRequest>();
    REQUIRE(request.has_value());
    CHECK(request->charge_progress == dt::ChargeProgress::Stop);
    REQUIRE(request->dc_ev_power_delivery_parameter.has_value());
    CHECK_FALSE(request->dc_ev_power_delivery_parameter->dc_ev_status.ev_ready);
}

// In PreCharge no power flowed and dc_power_on is not out, so the stop skips welding detection.
SCENARIO("ISO15118-2 EV PreCharge's charger stop ends with SessionStop after PowerDeliveryRes") {
    const bool ev_pause = GENERATE(false, true);
    bool power_delivery_stopped = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.power_delivery_stopped = [&power_delivery_stopped]() { power_delivery_stopped = true; };
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed, by_cable_check};
    primed.ctx.set_pause_charging_requested(ev_pause);
    auto res = make_response(d2_header(), dt::ResponseCode::OK, 100.0);
    res.dc_evse_status.notification = dt::EVSENotification::StopCharging;
    primed.handle_response(res);
    REQUIRE(primed.feed(ev::d2::Event::V2GTP_MESSAGE).output == ev::d2::Disposition::Transitioning);

    primed.handle_response(d2_ok<message_2::PowerDeliveryResponse>());
    const auto result = primed.feed(ev::d2::Event::V2GTP_MESSAGE);

    CHECK(result.output == ev::d2::Disposition::Transitioning);
    CHECK(power_delivery_stopped);
    CHECK(primed.fsm.get_current_state_id() == ev::d2::StateID::SessionStop);
    const auto request = primed.take_requests().get<message_2::SessionStopRequest>();
    REQUIRE(request.has_value());
    CHECK(request->charging_session == dt::ChargingSession::Terminate);
}

// The SECC still waits in PreCharge until the PowerDeliveryReq(Start) goes out [V2G2-587].
SCENARIO("ISO15118-2 EV PowerDelivery(Start) not yet sent becomes PowerDelivery(Stop) on a latched stop") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d2::state::PreCharge> primed{callbacks, d2_no_seed};
    primed.handle_response(make_response(d2_header(), dt::ResponseCode::OK, 395.0));
    REQUIRE(primed.feed(ev::d2::Event::V2GTP_MESSAGE).transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d2::StateID::PowerDelivery);

    primed.helper.latch(ev::d20::StopCharging{true});
    primed.feed(ev::d2::Event::CONTROL_MESSAGE);

    CHECK(primed.fsm.get_current_state_id() == ev::d2::StateID::PowerDelivery);
    const auto requests = primed.take_requests();
    CHECK(requests.types() == std::vector<message_2::Type>{message_2::Type::PowerDeliveryReq});
    const auto stop = requests.get<message_2::PowerDeliveryRequest>();
    REQUIRE(stop.has_value());
    CHECK(stop->charge_progress == dt::ChargeProgress::Stop);
    REQUIRE(stop->dc_ev_power_delivery_parameter.has_value());
    CHECK_FALSE(stop->dc_ev_power_delivery_parameter->dc_ev_status.ev_ready);

    // dc_power_on is out and the contactor may be closed, so the stop runs welding detection.
    primed.handle_response(d2_ok<message_2::PowerDeliveryResponse>());
    primed.feed(ev::d2::Event::V2GTP_MESSAGE);
    CHECK(primed.fsm.get_current_state_id() == ev::d2::StateID::WeldingDetection);
    CHECK(primed.take_requests().get<message_2::WeldingDetectionRequest>().has_value());
}
