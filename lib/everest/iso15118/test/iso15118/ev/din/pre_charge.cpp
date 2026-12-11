// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include "helper.hpp"

#include <iso15118/ev/din/state/cable_check.hpp>
#include <iso15118/ev/din/state/pre_charge.hpp>
#include <iso15118/message_din/cable_check.hpp>
#include <iso15118/message_din/power_delivery.hpp>
#include <iso15118/message_din/pre_charge.hpp>
#include <iso15118/message_din/session_stop.hpp>

using namespace iso15118;

namespace {
namespace dt = message_din::datatypes;
using ev::din::StateID;
using State = ev::din::state::PreCharge;

const auto seed_params = [](DinStateHelper& helper) {
    ev::params::DcChargeParams params;
    params.target_voltage = 400.0f;
    params.present_soc = 50.0;
    helper.set_dc_params(params);
};

message_din::PreChargeResponse make_response(const message_din::Header& hdr, dt::ResponseCode code,
                                             double present_voltage) {
    message_din::PreChargeResponse res;
    res.header = hdr;
    res.response_code = code;
    res.dc_evse_status.evse_status_code = dt::DcEvseStatusCode::EVSE_Ready;
    res.evse_present_voltage = present_voltage;
    return res;
}

message_din::PreChargeResponse ok_response(const message_din::Header& hdr) {
    return make_response(hdr, dt::ResponseCode::OK, 395.0);
}
using ev::din::state::CableCheck;

const auto by_cable_check = entered_by([](DinStateHelper& helper) {
    message_din::CableCheckResponse res{};
    res.header = header();
    res.response_code = dt::ResponseCode::OK;
    res.evse_processing = dt::EvseProcessing::Finished;
    res.dc_evse_status.evse_status_code = dt::DcEvseStatusCode::EVSE_Ready;
    auto cable_check = CableCheck::begin(helper.get_context()).new_state;
    // Draining the first request, the response answers it.
    helper.handle_response(res);
    auto result = cable_check->feed(ev::din::Event::V2GTP_MESSAGE);
    REQUIRE(result.output == ev::din::Disposition::Transitioning);
    return std::move(result.new_state);
});

void finish_session_stop(PrimedState<State>& primed) {
    message_din::SessionStopResponse session_stop{};
    session_stop.header = header();
    session_stop.response_code = dt::ResponseCode::OK;
    primed.handle_response(session_stop);
    primed.feed(ev::din::Event::V2GTP_MESSAGE);
}

} // namespace

SCENARIO("DIN 70121 EV PreCharge's target voltage at zero current goes out on the CableCheck transition") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params, by_cable_check};

    const auto request = primed.take_requests().get<message_din::PreChargeRequest>();
    REQUIRE(request.has_value());
    REQUIRE(request->dc_ev_status.ev_ready == true);
    REQUIRE(request->ev_target_voltage == 400.0);
    REQUIRE(request->ev_target_current == 0.0);
}

SCENARIO("DIN 70121 EV PreCharge advances to PowerDelivery once the voltage converged") {
    bool power_on = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_power_on = [&power_on]() { power_on = true; };

    SECTION("inside the +/- 10 % band") {
        PrimedState<State> primed{callbacks, seed_params};
        primed.handle_response(make_response(header(), dt::ResponseCode::OK, 395.0));
        const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(result.transitioned() == true);
        REQUIRE(primed.fsm.get_current_state_id() == StateID::PowerDelivery);
        REQUIRE(power_on == true);
        const auto request = primed.take_requests().get<message_din::PowerDeliveryRequest>();
        REQUIRE(request.has_value());
        REQUIRE(request->ready_to_charge_state == true);
    }
    SECTION("exactly at the 20 V absolute cap") {
        PrimedState<State> primed{callbacks, seed_params};
        primed.handle_response(make_response(header(), dt::ResponseCode::OK, 420.0));
        primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(primed.fsm.get_current_state_id() == StateID::PowerDelivery);
        REQUIRE(power_on == true);
    }
}

SCENARIO("DIN 70121 EV PreCharge keeps ramping while the voltage has not converged") {
    bool power_on = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_power_on = [&power_on]() { power_on = true; };

    SECTION("inside the 10 % band but beyond the 20 V absolute cap") {
        PrimedState<State> primed{callbacks, seed_params};
        primed.handle_response(make_response(header(), dt::ResponseCode::OK, 425.0));
        const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(result.output == ev::din::Disposition::Awaiting);
        REQUIRE(primed.fsm.get_current_state_id() == StateID::PreCharge);
        REQUIRE(power_on == false);
        REQUIRE(primed.take_requests().get<message_din::PreChargeRequest>().has_value());
    }
    SECTION("outside the 10 % band") {
        PrimedState<State> primed{callbacks, seed_params};
        primed.handle_response(make_response(header(), dt::ResponseCode::OK, 300.0));
        const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(result.output == ev::din::Disposition::Awaiting);
        REQUIRE(power_on == false);
    }
    SECTION("a non-positive target voltage never converges") {
        const auto seed_zero_target = [](DinStateHelper& helper) {
            ev::params::DcChargeParams params;
            params.target_voltage = 0.0f;
            params.present_soc = 50.0;
            helper.set_dc_params(params);
        };
        PrimedState<State> primed{callbacks, seed_zero_target};
        primed.handle_response(make_response(header(), dt::ResponseCode::OK, 0.0));
        const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(result.output == ev::din::Disposition::Awaiting);
        REQUIRE(power_on == false);
        REQUIRE(primed.take_requests().get<message_din::PreChargeRequest>().has_value());
    }
}

SCENARIO("DIN 70121 EV PreCharge diverts to SessionStop without publishing dc_power_on") {
    bool power_on = false;
    int stops_from_charger = 0;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_power_on = [&power_on]() { power_on = true; };
    callbacks.stop_from_charger = [&stops_from_charger]() { ++stops_from_charger; };
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_stop_charging_requested(true);
    primed.handle_response(ok_response(header()));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
    REQUIRE(power_on == false);
    REQUIRE(stops_from_charger == 0);
    REQUIRE(primed.take_requests().get<message_din::SessionStopRequest>().has_value());
}

SCENARIO("DIN 70121 EV PreCharge diverts to SessionStop on an EVSE stop") {
    bool power_on = false;
    int stops_from_charger = 0;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_power_on = [&power_on]() { power_on = true; };
    callbacks.stop_from_charger = [&stops_from_charger]() { ++stops_from_charger; };
    PrimedState<State> primed{callbacks, seed_params};

    auto res = ok_response(header());
    SECTION("StopCharging notification") {
        res.dc_evse_status.evse_notification = dt::EvseNotification::StopCharging;
    }
    SECTION("EVSE_Shutdown") {
        res.dc_evse_status.evse_status_code = dt::DcEvseStatusCode::EVSE_Shutdown;
    }
    SECTION("EVSE_EmergencyShutdown") {
        res.dc_evse_status.evse_status_code = dt::DcEvseStatusCode::EVSE_EmergencyShutdown;
    }
    primed.handle_response(res);
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
    REQUIRE(power_on == false);
    REQUIRE(stops_from_charger == 1);
    const auto requests = primed.take_requests();
    REQUIRE(requests.get<message_din::SessionStopRequest>().has_value());
    REQUIRE(requests.get<message_din::PreChargeRequest>().has_value() == false);
    REQUIRE(requests.get<message_din::PowerDeliveryRequest>().has_value() == false);
}

SCENARIO("DIN 70121 EV PreCharge terminates on an EVSE stop over a latched EV pause") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_pause_charging_requested(true);
    auto res = ok_response(header());
    res.dc_evse_status.evse_notification = dt::EvseNotification::StopCharging;
    primed.handle_response(res);
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
    REQUIRE(primed.take_requests().get<message_din::SessionStopRequest>().has_value());

    finish_session_stop(primed);

    REQUIRE(primed.ctx.is_session_stopped() == true);
    REQUIRE(primed.ctx.is_session_paused() == false);
}

SCENARIO("DIN 70121 EV PreCharge pauses on a latched pause request") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_pause_charging_requested(true);
    primed.handle_response(ok_response(header()));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
    REQUIRE(primed.take_requests().get<message_din::SessionStopRequest>().has_value());

    finish_session_stop(primed);

    REQUIRE(primed.ctx.is_session_paused() == true);
}

SCENARIO("DIN 70121 EV PreCharge rejects malformed responses") {
    const ev::feedback::Callbacks callbacks{};
    const auto make_fsm = [](DinStateHelper& helper) {
        auto& ctx = helper.get_context();
        ctx.set_session_id(SESSION_ID);
        return fsm::v2::FSM<ev::din::StateBase>{ctx.create_state<State>()};
    };
    message_din::PowerDeliveryResponse wrong;
    wrong.header = header();
    wrong.response_code = dt::ResponseCode::OK;
    check_rejection_paths(callbacks, StateID::PreCharge, make_fsm, ok_response, wrong);
}
