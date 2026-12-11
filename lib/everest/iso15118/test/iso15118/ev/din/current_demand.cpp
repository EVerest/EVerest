// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include <utility>
#include <vector>

#include "helper.hpp"

#include <iso15118/ev/din/state/current_demand.hpp>
#include <iso15118/ev/din/state/power_delivery.hpp>
#include <iso15118/message_din/current_demand.hpp>
#include <iso15118/message_din/power_delivery.hpp>

using namespace iso15118;

namespace {
namespace dt = message_din::datatypes;
using ev::din::StateID;
using State = ev::din::state::CurrentDemand;

const auto seed_params = [](DinStateHelper& helper) {
    ev::params::DcChargeParams params;
    params.target_voltage = 400.0f;
    params.target_current = 125.0f;
    params.max_voltage = 900.0f;
    params.max_charge_current = 300.0f;
    params.max_charge_power = 150000.0f;
    params.present_soc = 50.0;
    helper.set_dc_params(params);
};

message_din::CurrentDemandResponse make_response(const message_din::Header& hdr, dt::ResponseCode code,
                                                 dt::DcEvseStatusCode status_code,
                                                 dt::EvseNotification notification = dt::EvseNotification::None) {
    message_din::CurrentDemandResponse res;
    res.header = hdr;
    res.response_code = code;
    res.dc_evse_status.evse_status_code = status_code;
    res.dc_evse_status.evse_notification = notification;
    res.evse_present_voltage = 400.0;
    res.evse_present_current = 125.0;
    return res;
}

message_din::CurrentDemandResponse ok_response(const message_din::Header& hdr) {
    return make_response(hdr, dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_Ready);
}

// Feed one response and assert the loop keeps running.
void expect_continues(PrimedState<State>& primed, const message_din::CurrentDemandResponse& res) {
    primed.handle_response(res);
    const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);
    REQUIRE(result.output == ev::din::Disposition::Awaiting);
    REQUIRE(primed.fsm.get_current_state_id() == StateID::CurrentDemand);
    REQUIRE(primed.take_requests().get<message_din::CurrentDemandRequest>().has_value());
}
const auto by_power_delivery_start = entered_by([](DinStateHelper& helper) {
    message_din::PowerDeliveryResponse res{};
    res.header = header();
    res.response_code = dt::ResponseCode::OK;
    using ev::din::state::PowerDelivery;
    return successor_of<PowerDelivery>(helper, res, PowerDelivery::Start{});
});

} // namespace

SCENARIO("DIN 70121 EV CurrentDemand's targets and limits go out on the PowerDelivery(Start) transition") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params, by_power_delivery_start};

    const auto request = primed.take_requests().get<message_din::CurrentDemandRequest>();
    REQUIRE(request.has_value());
    REQUIRE(request->dc_ev_status.ev_ready == true);
    REQUIRE(request->ev_target_voltage == 400.0);
    REQUIRE(request->ev_target_current == 125.0);
    REQUIRE(request->ev_maximum_voltage_limit.value() == 900.0);
    REQUIRE(request->ev_maximum_current_limit.value() == 300.0);
    REQUIRE(request->ev_maximum_power_limit.value() == 150000.0);
    REQUIRE(request->charging_complete == false);
}

SCENARIO("Each DIN current demand follows the latest EVSE limits") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};
    for (const double amps : {10, 80}) {
        auto res = ok_response(header());
        res.evse_maximum_current_limit = amps;
        primed.handle_response(res);
        primed.feed(ev::din::Event::V2GTP_MESSAGE);
        const auto request = primed.take_requests().get<message_din::CurrentDemandRequest>();
        REQUIRE(request);
        CHECK(request->ev_target_current == amps);
    }
}

SCENARIO("DIN 70121 EV CurrentDemand keeps charging while the EVSE is ready") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};

    expect_continues(primed, ok_response(header()));
    REQUIRE(primed.ctx.is_session_stopped() == false);
}

SCENARIO("DIN 70121 EV CurrentDemand treats informational status codes as no reason to stop [V2G-DC-637]") {
    const ev::feedback::Callbacks callbacks{};

    SECTION("EVSE_Malfunction") {
        PrimedState<State> primed{callbacks, seed_params};
        expect_continues(primed, make_response(header(), dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_Malfunction));
    }
    SECTION("EVSE_IsolationMonitoringActive") {
        PrimedState<State> primed{callbacks, seed_params};
        expect_continues(primed, make_response(header(), dt::ResponseCode::OK,
                                               dt::DcEvseStatusCode::EVSE_IsolationMonitoringActive));
    }
    SECTION("EVSE_NotReady") {
        PrimedState<State> primed{callbacks, seed_params};
        expect_continues(primed, make_response(header(), dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_NotReady));
    }
}

SCENARIO("DIN 70121 EV CurrentDemand publishes the SECC limits carried by the response") {
    std::optional<ev::feedback::DcMaximumLimits> limits;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_evse_present_limits = [&limits](const ev::feedback::DcMaximumLimits& l) { limits = l; };
    PrimedState<State> primed{callbacks, seed_params};

    auto res = ok_response(header());
    res.evse_maximum_voltage_limit = 500.0;
    res.evse_maximum_current_limit = 250.0;
    res.evse_maximum_power_limit = 125000.0;
    expect_continues(primed, res);

    REQUIRE(limits.has_value());
    REQUIRE(limits->voltage == 500.0f);
    REQUIRE(limits->current == 250.0f);
    REQUIRE(limits->power == 125000.0f);
}

SCENARIO("DIN 70121 EV CurrentDemand leaves the loop when the charger requests a stop") {
    bool stopped_from_charger = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.stop_from_charger = [&stopped_from_charger]() { stopped_from_charger = true; };

    const auto run = [&](const message_din::CurrentDemandResponse& res) {
        PrimedState<State> primed{callbacks, seed_params};
        primed.ctx.set_pause_charging_requested(true);
        primed.handle_response(res);
        const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(result.transitioned() == true);
        REQUIRE(primed.fsm.get_current_state_id() == StateID::PowerDelivery);
        REQUIRE(stopped_from_charger == true);
        const auto request = primed.take_requests().get<message_din::PowerDeliveryRequest>();
        REQUIRE(request.has_value());
        REQUIRE(request->ready_to_charge_state == false);
        // A charger stop terminates the session rather than pausing it, even over an EV pause.
        REQUIRE_FALSE(walk_stop_paused(primed));
    };

    SECTION("EVSENotification StopCharging") {
        run(make_response(header(), dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_Ready,
                          dt::EvseNotification::StopCharging));
    }
    SECTION("EVSE_Shutdown") {
        run(make_response(header(), dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_Shutdown));
    }
    SECTION("EVSE_EmergencyShutdown") {
        run(make_response(header(), dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_EmergencyShutdown));
    }
}

SCENARIO("DIN 70121 EV CurrentDemand leaves the loop on an EV stop request") {
    bool stopped_from_charger = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.stop_from_charger = [&stopped_from_charger]() { stopped_from_charger = true; };
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_stop_charging_requested(true);
    primed.handle_response(ok_response(header()));
    const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == StateID::PowerDelivery);
    REQUIRE(stopped_from_charger == false);
    REQUIRE(primed.take_requests().get<message_din::PowerDeliveryRequest>().has_value());
}

// IEC 61851-23 Table CC.13 t401-t405: a request after an EV emergency shutdown carries EVReady false.
// [V2G-DC-428]: an EV that skips welding detection sends SessionStopReq after PowerDeliveryRes.
SCENARIO("DIN 70121 EV CurrentDemand ends the session at once on an emergency shutdown") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params, by_power_delivery_start};

    primed.helper.latch(ev::d20::EmergencyShutdown{});
    primed.feed(ev::din::Event::CONTROL_MESSAGE);

    const auto requests = primed.take_requests();
    REQUIRE(requests.types() == std::vector<message_din::Type>{message_din::Type::PowerDeliveryReq});
    const auto stop = requests.get<message_din::PowerDeliveryRequest>();
    REQUIRE(stop->ready_to_charge_state == false);
    REQUIRE(stop->dc_ev_power_delivery_parameter->dc_ev_status.ev_ready == false);

    message_din::PowerDeliveryResponse accepted{};
    accepted.header = header();
    accepted.response_code = dt::ResponseCode::OK;
    primed.handle_response(accepted);
    primed.feed(ev::din::Event::V2GTP_MESSAGE);
    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
    REQUIRE(primed.take_requests().types() == std::vector<message_din::Type>{message_din::Type::SessionStopReq});
}

SCENARIO("DIN 70121 EV CurrentDemand leaves the loop on an EV pause request") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_pause_charging_requested(true);
    primed.handle_response(ok_response(header()));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    // DIN has no pause on the wire: SessionStop pauses, so its session id can be re-joined.
    REQUIRE(walk_stop_paused(primed));
}

SCENARIO("DIN 70121 EV CurrentDemand terminates on an EV stop latched during the stop walk after an EV pause") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_pause_charging_requested(true);
    primed.handle_response(ok_response(header()));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    // The driver ends the session while PowerDelivery(Stop) is outstanding.
    primed.ctx.set_stop_charging_requested(true);

    REQUIRE_FALSE(walk_stop_paused(primed));
}

SCENARIO("DIN 70121 EV CurrentDemand rejects malformed responses") {
    const ev::feedback::Callbacks callbacks{};
    const auto make_fsm = [](DinStateHelper& helper) {
        auto& ctx = helper.get_context();
        ctx.set_session_id(SESSION_ID);
        return fsm::v2::FSM<ev::din::StateBase>{ctx.create_state<State>()};
    };
    message_din::PowerDeliveryResponse wrong;
    wrong.header = header();
    wrong.response_code = dt::ResponseCode::OK;
    check_rejection_paths(callbacks, StateID::CurrentDemand, make_fsm, ok_response, wrong);
}

SCENARIO("DIN 70121 EV CurrentDemand keeps charging through a renegotiation notification") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};
    primed.take_requests();

    // DIN 70121 has no renegotiation state. The EV logs the SECC's request and carries on rather
    // than ending the session the way the ISO 15118-2 sibling does.
    expect_continues(primed, make_response(header(), dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_Ready,
                                           dt::EvseNotification::ReNegotiation));
    expect_continues(primed, make_response(header(), dt::ResponseCode::OK, dt::DcEvseStatusCode::EVSE_Ready,
                                           dt::EvseNotification::ReNegotiation));
    REQUIRE(primed.ctx.is_session_stopped() == false);
}

SCENARIO("DIN 70121 EV CurrentDemand reports the SECC's present voltage and current every loop") {
    std::vector<std::pair<float, float>> reported;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_evse_present_values = [&reported](float v, float c) { reported.emplace_back(v, c); };
    PrimedState<State> primed{callbacks, seed_params};

    auto first = ok_response(header());
    first.evse_present_voltage = 398.0;
    first.evse_present_current = 120.0;
    expect_continues(primed, first);

    auto second = ok_response(header());
    second.evse_present_voltage = 401.0;
    second.evse_present_current = 124.0;
    expect_continues(primed, second);

    // Live values, not a one-shot: the module's SoC integrator closes its loop on them.
    REQUIRE(reported.size() == 2);
    REQUIRE(reported.at(0) == std::pair<float, float>{398.0f, 120.0f});
    REQUIRE(reported.at(1) == std::pair<float, float>{401.0f, 124.0f});
}
