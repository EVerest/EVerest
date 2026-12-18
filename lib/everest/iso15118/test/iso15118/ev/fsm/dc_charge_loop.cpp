// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "helper.hpp"

#include <iso15118/ev/d20/control_event.hpp>
#include <iso15118/ev/d20/state/dc_charge_loop.hpp>
#include <iso15118/ev/d20/state/power_delivery.hpp>
#include <iso15118/message/authorization.hpp>
#include <iso15118/message/common_types.hpp>
#include <iso15118/message/dc_charge_loop.hpp>
#include <iso15118/message/power_delivery.hpp>
#include <iso15118/message/type.hpp>

using namespace iso15118;

namespace {
using message_20::datatypes::ResponseCode;

message_20::DC_ChargeLoopResponse make_res(const message_20::Header& header, ResponseCode code,
                                           std::optional<message_20::datatypes::EvseStatus> status = std::nullopt) {
    message_20::DC_ChargeLoopResponse res;
    res.header = header;
    res.response_code = code;
    res.status = status;
    res.present_voltage = message_20::datatypes::from_float(400.0f);
    res.present_current = message_20::datatypes::from_float(10.0f);
    res.control_mode = message_20::datatypes::Dynamic_DC_CLResControlMode{};
    return res;
}

message_20::DC_ChargeLoopResponse make_bpt_res(const message_20::Header& header, ResponseCode code,
                                               std::optional<message_20::datatypes::EvseStatus> status = std::nullopt) {
    message_20::DC_ChargeLoopResponse res;
    res.header = header;
    res.response_code = code;
    res.status = status;
    res.present_voltage = message_20::datatypes::from_float(400.0f);
    res.present_current = message_20::datatypes::from_float(10.0f);
    res.control_mode = message_20::datatypes::BPT_Dynamic_DC_CLResControlMode{};
    return res;
}

// DC_ChargeLoop reads present_voltage from the DC params for each loop request.
const auto seed_present_400 = [](FsmStateHelper& helper) {
    ev::params::DcChargeParams params{};
    params.present_voltage = 400.0f;
    helper.set_dc_params(params);
};

// A BPT session seeded with discharge limits alongside the charge params.
const auto seed_bpt_present_400 = [](FsmStateHelper& helper) {
    ev::params::DcChargeParams params{};
    params.max_charge_power = 11000.0f;
    params.max_charge_current = 200.0f;
    params.max_voltage = 500.0f;
    params.min_voltage = 200.0f;
    params.max_discharge_power = 9000.0f;
    params.min_discharge_power = 500.0f;
    params.max_discharge_current = 180.0f;
    params.present_voltage = 400.0f;
    helper.set_dc_params(params);
};

// A stop_from_charger observer wired into the callbacks.
struct StopObserver {
    bool fired = false;
    ev::feedback::Callbacks callbacks{};
    StopObserver() {
        callbacks.stop_from_charger = [this]() { fired = true; };
    }
};

// The loop as PowerDelivery(Start) leaves it: entered, with its first request pending.
const auto by_power_delivery = entered_by([](FsmStateHelper& helper) {
    return successor_of<ev::d20::state::PowerDelivery>(
        helper, message_20::PowerDeliveryResponse{SESSION_HEADER, ResponseCode::OK, std::nullopt},
        ev::d20::state::PowerDelivery::Start{});
});
} // namespace

SCENARIO("ISO15118-20 EV DC_ChargeLoop is entered with a Dynamic DC_ChargeLoopRequest") {
    const ev::feedback::Callbacks callbacks{};
    const auto seed_full = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.max_charge_power = 11000.0f;
        params.max_charge_current = 32.0f;
        params.max_voltage = 500.0f;
        params.min_voltage = 200.0f;
        params.present_voltage = 400.0f;
        helper.set_dc_params(params);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, seed_full, by_power_delivery};

    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE(request_message->header.session_id == SESSION_HEADER.session_id);
    REQUIRE(request_message->meter_info_requested == false);
    REQUIRE_FALSE(request_message->display_parameters.has_value());
    REQUIRE(message_20::datatypes::from_RationalNumber(request_message->present_voltage) == Catch::Approx(400.0f));
    REQUIRE(std::holds_alternative<message_20::datatypes::Dynamic_DC_CLReqControlMode>(request_message->control_mode));
    const auto& mode = std::get<message_20::datatypes::Dynamic_DC_CLReqControlMode>(request_message->control_mode);
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_charge_power) == Catch::Approx(11000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_charge_current) == Catch::Approx(32.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_voltage) == Catch::Approx(500.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.min_voltage) == Catch::Approx(200.0f));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop does not substitute the target voltage for a measurement") {
    // present_voltage carries one thing only, what the module measured. Reporting the
    // voltage the EV asked for would be indistinguishable on the wire from a measurement
    // and could never diverge from it, which is the disagreement worth detecting.
    const ev::feedback::Callbacks callbacks{};
    const auto seed_target_only = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.max_charge_power = 11000.0f;
        params.max_voltage = 500.0f;
        params.min_voltage = 200.0f;
        params.target_voltage = 420.0f;
        helper.set_dc_params(params);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, seed_target_only, by_power_delivery};

    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE(message_20::datatypes::from_RationalNumber(request_message->present_voltage) == Catch::Approx(0.0f));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop does not substitute the SECC reading for a measurement") {
    // Echoing the SECC back at itself cannot reveal a divergence between what the EVSE
    // delivers and what the EV receives.
    StopObserver obs;
    const auto seed_target_only = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.max_charge_power = 11000.0f;
        params.max_voltage = 500.0f;
        params.min_voltage = 200.0f;
        params.target_voltage = 420.0f;
        helper.set_dc_params(params);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_target_only, by_power_delivery};
    primed.take_requests();

    auto res = make_res(SESSION_HEADER, ResponseCode::OK);
    res.present_voltage = message_20::datatypes::from_float(390.0f);
    primed.handle_response(res);
    REQUIRE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned() == false);

    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE(message_20::datatypes::from_RationalNumber(request_message->present_voltage) == Catch::Approx(0.0f));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop reports the module-fed present voltage") {
    StopObserver obs;
    const auto seed_measured = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.max_voltage = 500.0f;
        params.min_voltage = 200.0f;
        params.target_voltage = 420.0f;
        params.present_voltage = 380.0f;
        helper.set_dc_params(params);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_measured, by_power_delivery};

    // The fed measurement is what goes on the wire.
    const auto seeded = primed.take_requests();
    const auto seeded_request = seeded.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(seeded_request.has_value());
    REQUIRE(message_20::datatypes::from_RationalNumber(seeded_request->present_voltage) == Catch::Approx(380.0f));

    // and it is not displaced by what the SECC reports.
    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    REQUIRE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned() == false);

    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE(message_20::datatypes::from_RationalNumber(request_message->present_voltage) == Catch::Approx(380.0f));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop stays and re-emits a request on a non-Terminate response") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == false);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(primed.ctx.is_session_stopped() == false);
    REQUIRE(obs.fired == false);

    // A fresh loop request is queued so the session never consumes without producing.
    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE_FALSE(requests.get<message_20::PowerDeliveryRequest>().has_value());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop continues on OK response with no EvseStatus") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    // Take the entry request so the post-feed request proves a fresh loop iteration.
    REQUIRE(primed.helper.get_message_exchange().take_request().has_value());
    REQUIRE_FALSE(primed.helper.get_message_exchange().has_request());

    auto res = make_res(SESSION_HEADER, ResponseCode::OK);
    res.status = std::nullopt;
    primed.handle_response(res);
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.fired == false);
    REQUIRE(result.transitioned() == false);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(primed.ctx.is_session_stopped() == false);

    // A fresh loop request was emitted by feed().
    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE_FALSE(requests.get<message_20::PowerDeliveryRequest>().has_value());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop continues on OK response with a non-Terminate notification") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    // Take the entry request so the post-feed request proves a fresh loop iteration.
    REQUIRE(primed.helper.get_message_exchange().take_request().has_value());
    REQUIRE_FALSE(primed.helper.get_message_exchange().has_request());

    // A present status whose notification is neither Terminate nor Pause must keep the loop running.
    primed.handle_response(
        make_res(SESSION_HEADER, ResponseCode::OK,
                 message_20::datatypes::EvseStatus{0, message_20::datatypes::EvseNotification::MeteringConfirmation}));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.fired == false);
    REQUIRE(result.transitioned() == false);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(primed.ctx.is_session_stopped() == false);

    // A fresh loop request was emitted by feed(); no PowerDelivery transition.
    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE_FALSE(requests.get<message_20::PowerDeliveryRequest>().has_value());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop fires stop_from_charger and drives PowerDelivery(Stop) on Terminate") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    primed.handle_response(
        make_res(SESSION_HEADER, ResponseCode::OK,
                 message_20::datatypes::EvseStatus{0, message_20::datatypes::EvseNotification::Terminate}));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.fired == true);
    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::PowerDelivery);
    REQUIRE(primed.ctx.is_session_stopped() == false);

    // The transition into PowerDelivery queued a PowerDeliveryRequest(Stop); no new loop request.
    const auto requests = primed.take_requests();
    const auto pd_request = requests.get<message_20::PowerDeliveryRequest>();
    REQUIRE(pd_request.has_value());
    REQUIRE(pd_request->charge_progress == message_20::datatypes::Progress::Stop);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop terminates when an EVSE Terminate follows an EV pause") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};
    primed.ctx.set_pause_charging_requested(true);

    primed.handle_response(
        make_res(SESSION_HEADER, ResponseCode::OK,
                 message_20::datatypes::EvseStatus{0, message_20::datatypes::EvseNotification::Terminate}));
    REQUIRE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned());
    REQUIRE(obs.fired);

    const auto walk = walk_stop(primed);
    REQUIRE(walk.charging_session == message_20::datatypes::ChargingSession::Terminate);
    REQUIRE_FALSE(walk.paused);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop defers an EV-initiated stop to the next response boundary") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    // CONTROL_MESSAGE is a no-op inside the state; the stop only takes effect at the
    // next response boundary.
    primed.ctx.set_stop_charging_requested(true);
    const auto control_result = primed.feed(ev::d20::Event::CONTROL_MESSAGE);

    REQUIRE(control_result.transitioned() == false);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::DC_ChargeLoop);
    const auto pre_stop_requests = primed.take_requests();
    REQUIRE_FALSE(pre_stop_requests.get<message_20::PowerDeliveryRequest>().has_value());

    // The next response boundary drives PowerDelivery(Stop) without a Terminate notification.
    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::PowerDelivery);
    REQUIRE(obs.fired == false);

    const auto requests = primed.take_requests();
    const auto pd_request = requests.get<message_20::PowerDeliveryRequest>();
    REQUIRE(pd_request.has_value());
    REQUIRE(pd_request->charge_progress == message_20::datatypes::Progress::Stop);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop honors a stop request set before the state was entered") {
    // The stop can be set while the FSM is in an earlier state; DC_ChargeLoop must
    // honor it even though it never saw the CONTROL_MESSAGE itself.
    StopObserver obs;
    const auto seed_stop_request = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.present_voltage = 400.0f;
        helper.set_dc_params(params);
        // Record the stop BEFORE DC_ChargeLoop is entered.
        helper.get_context().set_stop_charging_requested(true);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_stop_request, by_power_delivery};

    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::PowerDelivery);
    REQUIRE(obs.fired == false);

    const auto requests = primed.take_requests();
    const auto pd_request = requests.get<message_20::PowerDeliveryRequest>();
    REQUIRE(pd_request.has_value());
    REQUIRE(pd_request->charge_progress == message_20::datatypes::Progress::Stop);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop emits a BPT_Dynamic request with discharge limits for a BPT session") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, message_20::datatypes::ServiceCategory::DC_BPT,
                                                      seed_bpt_present_400, by_power_delivery};

    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE(
        std::holds_alternative<message_20::datatypes::BPT_Dynamic_DC_CLReqControlMode>(request_message->control_mode));
    const auto& mode = std::get<message_20::datatypes::BPT_Dynamic_DC_CLReqControlMode>(request_message->control_mode);
    // Charge-side fields carried over unchanged.
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_charge_power) == Catch::Approx(11000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_charge_current) == Catch::Approx(200.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_voltage) == Catch::Approx(500.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.min_voltage) == Catch::Approx(200.0f));
    // Discharge fields from the DC params.
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_discharge_power) == Catch::Approx(-9000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.min_discharge_power) == Catch::Approx(-500.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_discharge_current) == Catch::Approx(-180.0f));
    // v2x energy request fields are deliberately omitted.
    REQUIRE_FALSE(mode.max_v2x_energy_request.has_value());
    REQUIRE_FALSE(mode.min_v2x_energy_request.has_value());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop continues on a BPT_Dynamic response for a BPT session") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, message_20::datatypes::ServiceCategory::DC_BPT,
                                                      seed_bpt_present_400, by_power_delivery};

    primed.handle_response(make_bpt_res(SESSION_HEADER, ResponseCode::OK));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == false);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(primed.ctx.is_session_stopped() == false);
    REQUIRE(obs.fired == false);

    const auto requests = primed.take_requests();
    REQUIRE(requests.get<message_20::DC_ChargeLoopRequest>().has_value());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop stops a BPT session on a plain Dynamic reply it never requested") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, message_20::datatypes::ServiceCategory::DC_BPT,
                                                      seed_bpt_present_400, by_power_delivery};

    expect_stops_session(primed, make_res(SESSION_HEADER, ResponseCode::OK), ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(obs.fired == false);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop stops a plain DC session on a BPT_Dynamic reply it never requested") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    expect_stops_session(primed, make_bpt_res(SESSION_HEADER, ResponseCode::OK), ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(obs.fired == false);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop fires stop_from_charger and drives PowerDelivery(Stop) on Terminate for BPT") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, message_20::datatypes::ServiceCategory::DC_BPT,
                                                      seed_bpt_present_400, by_power_delivery};

    primed.handle_response(
        make_bpt_res(SESSION_HEADER, ResponseCode::OK,
                     message_20::datatypes::EvseStatus{0, message_20::datatypes::EvseNotification::Terminate}));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.fired == true);
    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::PowerDelivery);
    REQUIRE(primed.ctx.is_session_stopped() == false);

    const auto requests = primed.take_requests();
    const auto pd_request = requests.get<message_20::PowerDeliveryRequest>();
    REQUIRE(pd_request.has_value());
    REQUIRE(pd_request->charge_progress == message_20::datatypes::Progress::Stop);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop honors a stop request for a BPT session") {
    StopObserver obs;
    const auto seed_bpt_latched = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.present_voltage = 400.0f;
        params.max_discharge_power = 9000.0f;
        helper.set_dc_params(params);
        helper.get_context().set_stop_charging_requested(true);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, message_20::datatypes::ServiceCategory::DC_BPT,
                                                      seed_bpt_latched, by_power_delivery};

    primed.handle_response(make_bpt_res(SESSION_HEADER, ResponseCode::OK));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::PowerDelivery);
    REQUIRE(obs.fired == false);

    const auto requests = primed.take_requests();
    const auto pd_request = requests.get<message_20::PowerDeliveryRequest>();
    REQUIRE(pd_request.has_value());
    REQUIRE(pd_request->charge_progress == message_20::datatypes::Progress::Stop);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop stops the session on a FAILED response mid-loop") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    // One accepted iteration first, so the rejection below happens mid-loop and not on entry.
    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    REQUIRE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned() == false);
    REQUIRE(primed.ctx.is_session_stopped() == false);
    REQUIRE(primed.take_requests().get<message_20::DC_ChargeLoopRequest>().has_value());

    expect_stops_session(primed, make_res(SESSION_HEADER, ResponseCode::FAILED_SequenceError),
                         ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(obs.fired == false);
    REQUIRE(primed.take_requests().empty());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop stops the session on a mismatched session_id mid-loop") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    // One accepted iteration first: the session id is re-checked on every response, not
    // just on the first one the state sees.
    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    REQUIRE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned() == false);
    REQUIRE(primed.ctx.is_session_stopped() == false);
    REQUIRE(primed.take_requests().get<message_20::DC_ChargeLoopRequest>().has_value());

    expect_stops_session(primed, make_res(WRONG_HEADER, ResponseCode::OK), ev::d20::StateID::DC_ChargeLoop);
    REQUIRE(obs.fired == false);
    REQUIRE(primed.take_requests().empty());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop rejects malformed responses") {
    const ev::feedback::Callbacks callbacks{};
    const auto make_fsm = [](FsmStateHelper& helper) {
        auto& ctx = helper.get_context();
        ctx.get_session().set_id(SESSION_HEADER.session_id);
        return fsm::v2::FSM<ev::d20::StateBase>{ctx.create_state<ev::d20::state::DC_ChargeLoop>()};
    };
    const auto make_ok = [](const message_20::Header& header) { return make_res(header, ResponseCode::OK); };
    const auto wrong = message_20::AuthorizationResponse{SESSION_HEADER, ResponseCode::OK,
                                                         message_20::datatypes::Processing::Finished};
    check_rejection_paths(callbacks, ev::d20::StateID::DC_ChargeLoop, make_fsm, make_ok, wrong);
}

namespace {
using message_20::datatypes::ControlMode;

// Scheduled mode dictates a set point, so target_voltage/target_current carry the request.
const auto seed_scheduled = [](FsmStateHelper& helper) {
    ev::params::DcChargeParams params{};
    params.max_charge_power = 11000.0f;
    params.max_charge_current = 200.0f;
    params.max_voltage = 500.0f;
    params.min_voltage = 200.0f;
    params.target_voltage = 420.0f;
    params.target_current = 32.0f;
    params.present_voltage = 400.0f;
    helper.set_dc_params(params);
    helper.get_context().set_selected_control_mode(ControlMode::Scheduled);
};

message_20::DC_ChargeLoopResponse
make_scheduled_res(const message_20::Header& header, ResponseCode code,
                   std::optional<message_20::datatypes::EvseStatus> status = std::nullopt) {
    message_20::DC_ChargeLoopResponse res;
    res.header = header;
    res.response_code = code;
    res.status = status;
    res.present_voltage = message_20::datatypes::from_float(400.0f);
    res.present_current = message_20::datatypes::from_float(10.0f);
    message_20::datatypes::Scheduled_DC_CLResControlMode mode{};
    mode.max_charge_power = message_20::datatypes::from_float(9000.0f);
    res.control_mode = mode;
    return res;
}

// Observes the SECC limits the loop publishes.
struct LimitsObserver {
    std::optional<ev::feedback::DcMaximumLimits> limits;
    ev::feedback::Callbacks callbacks{};
    LimitsObserver() {
        callbacks.dc_evse_present_limits = [this](const ev::feedback::DcMaximumLimits& l) { limits = l; };
    }
};

struct PauseObserver {
    bool fired = false;
    ev::feedback::Callbacks callbacks{};
    PauseObserver() {
        callbacks.pause_from_charger = [this]() { fired = true; };
    }
};
} // namespace

SCENARIO("ISO15118-20 EV DC_ChargeLoop emits a Scheduled DC_ChargeLoopRequest with the set point") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, seed_scheduled, by_power_delivery};

    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE(
        std::holds_alternative<message_20::datatypes::Scheduled_DC_CLReqControlMode>(request_message->control_mode));
    const auto& mode = std::get<message_20::datatypes::Scheduled_DC_CLReqControlMode>(request_message->control_mode);
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.target_voltage) == Catch::Approx(420.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.target_current) == Catch::Approx(32.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_charge_power.value()) == Catch::Approx(11000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_charge_current.value()) == Catch::Approx(200.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_voltage.value()) == Catch::Approx(500.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.min_voltage.value()) == Catch::Approx(200.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(request_message->present_voltage) == Catch::Approx(400.0f));
}

SCENARIO("Each ISO 15118-20 scheduled DC request follows the latest EVSE limits") {
    namespace dt = message_20::datatypes;
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, seed_scheduled, by_power_delivery};
    REQUIRE(primed.take_requests().get<message_20::DC_ChargeLoopRequest>());
    for (const float amps : {10, 20}) {
        auto res = make_scheduled_res(SESSION_HEADER, ResponseCode::OK);
        auto& limits = std::get<dt::Scheduled_DC_CLResControlMode>(res.control_mode);
        limits.max_charge_current = dt::from_float(amps);
        primed.handle_response(res);
        primed.feed(ev::d20::Event::V2GTP_MESSAGE);
        const auto request = primed.take_requests().get<message_20::DC_ChargeLoopRequest>();
        REQUIRE(request);
        const auto& mode = std::get<dt::Scheduled_DC_CLReqControlMode>(request->control_mode);
        CHECK(dt::from_RationalNumber(mode.target_current) == amps);
    }
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop emits a BPT_Scheduled request with discharge limits for a BPT session") {
    const ev::feedback::Callbacks callbacks{};
    const auto seed_bpt_scheduled = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.max_charge_power = 11000.0f;
        params.target_voltage = 420.0f;
        params.target_current = 32.0f;
        params.max_discharge_power = 9000.0f;
        params.min_discharge_power = 500.0f;
        params.max_discharge_current = 180.0f;
        helper.set_dc_params(params);
        helper.get_context().set_selected_control_mode(ControlMode::Scheduled);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, message_20::datatypes::ServiceCategory::DC_BPT,
                                                      seed_bpt_scheduled, by_power_delivery};

    const auto requests = primed.take_requests();
    const auto request_message = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request_message.has_value());
    REQUIRE(std::holds_alternative<message_20::datatypes::BPT_Scheduled_DC_CLReqControlMode>(
        request_message->control_mode));
    const auto& mode =
        std::get<message_20::datatypes::BPT_Scheduled_DC_CLReqControlMode>(request_message->control_mode);
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.target_voltage) == Catch::Approx(420.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_discharge_power.value()) == Catch::Approx(-9000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.min_discharge_power.value()) == Catch::Approx(-500.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_discharge_current.value()) == Catch::Approx(-180.0f));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop continues on a Scheduled reply in Scheduled mode") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, seed_scheduled, by_power_delivery};

    REQUIRE(primed.helper.get_message_exchange().take_request().has_value());

    primed.handle_response(make_scheduled_res(SESSION_HEADER, ResponseCode::OK));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == false);
    REQUIRE(primed.ctx.is_session_stopped() == false);
    REQUIRE(primed.take_requests().get<message_20::DC_ChargeLoopRequest>().has_value());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop stops the session on a Dynamic reply in Scheduled mode") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{callbacks, seed_scheduled, by_power_delivery};

    expect_stops_session(primed, make_res(SESSION_HEADER, ResponseCode::OK), ev::d20::StateID::DC_ChargeLoop);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop publishes the EVSE present limits from a Dynamic response") {
    LimitsObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    auto res = make_res(SESSION_HEADER, ResponseCode::OK);
    message_20::datatypes::Dynamic_DC_CLResControlMode mode{};
    mode.max_charge_power = message_20::datatypes::from_float(9000.0f);
    mode.max_charge_current = message_20::datatypes::from_float(150.0f);
    mode.max_voltage = message_20::datatypes::from_float(480.0f);
    res.control_mode = mode;
    primed.handle_response(res);
    primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.limits.has_value());
    REQUIRE(obs.limits->power == Catch::Approx(9000.0f));
    REQUIRE(obs.limits->current == Catch::Approx(150.0f));
    REQUIRE(obs.limits->voltage == Catch::Approx(480.0f));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop publishes only the limits a Scheduled response carries") {
    LimitsObserver obs;
    const auto seed = [](FsmStateHelper& helper) {
        helper.get_context().set_selected_control_mode(ControlMode::Scheduled);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed, by_power_delivery};

    primed.handle_response(make_scheduled_res(SESSION_HEADER, ResponseCode::OK));
    primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.limits.has_value());
    REQUIRE(obs.limits->power == Catch::Approx(9000.0f));
    REQUIRE(std::isnan(obs.limits->current));
    REQUIRE(std::isnan(obs.limits->voltage));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop leaves the power limit unset when a Scheduled response omits it") {
    LimitsObserver obs;
    const auto seed = [](FsmStateHelper& helper) {
        helper.get_context().set_selected_control_mode(ControlMode::Scheduled);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed, by_power_delivery};

    auto res = make_scheduled_res(SESSION_HEADER, ResponseCode::OK);
    message_20::datatypes::Scheduled_DC_CLResControlMode mode{};
    mode.max_charge_current = message_20::datatypes::from_float(150.0f);
    res.control_mode = mode;
    primed.handle_response(res);
    primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.limits.has_value());
    REQUIRE(not obs.limits->power.has_value());
    REQUIRE(obs.limits->current == Catch::Approx(150.0f));
    REQUIRE(std::isnan(obs.limits->voltage));
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop fires pause_from_charger and drives PowerDelivery(Stop) on an EVSE Pause") {
    PauseObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_present_400, by_power_delivery};

    primed.handle_response(
        make_res(SESSION_HEADER, ResponseCode::OK,
                 message_20::datatypes::EvseStatus{0, message_20::datatypes::EvseNotification::Pause}));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.fired == true);
    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::PowerDelivery);

    const auto requests = primed.take_requests();
    const auto pd_request = requests.get<message_20::PowerDeliveryRequest>();
    REQUIRE(pd_request.has_value());
    REQUIRE(pd_request->charge_progress == message_20::datatypes::Progress::Stop);
    REQUIRE(walk_stop(primed).charging_session == message_20::datatypes::ChargingSession::Pause);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop diverts to PowerDelivery(Stop) on an EV pause request") {
    PauseObserver obs;
    const auto seed_pause = [](FsmStateHelper& helper) {
        ev::params::DcChargeParams params{};
        params.present_voltage = 400.0f;
        helper.set_dc_params(params);
        helper.get_context().set_pause_charging_requested(true);
    };
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_pause, by_power_delivery};

    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    const auto result = primed.feed(ev::d20::Event::V2GTP_MESSAGE);

    REQUIRE(obs.fired == false);
    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == ev::d20::StateID::PowerDelivery);

    const auto requests = primed.take_requests();
    const auto pd_request = requests.get<message_20::PowerDeliveryRequest>();
    REQUIRE(pd_request.has_value());
    REQUIRE(pd_request->charge_progress == message_20::datatypes::Progress::Stop);
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop terminates on an EV stop latched during the stop walk after an EV pause") {
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{ev::feedback::Callbacks{}, seed_present_400, by_power_delivery};
    primed.ctx.set_pause_charging_requested(true);
    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    REQUIRE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned());

    // The driver ends the session while PowerDelivery(Stop) is outstanding.
    primed.ctx.set_stop_charging_requested(true);

    const auto walk = walk_stop(primed);
    REQUIRE(walk.charging_session == message_20::datatypes::ChargingSession::Terminate);
    REQUIRE_FALSE(walk.paused);
}

namespace {
using namespace std::chrono_literals;

const auto seed_capacity_on_hand_clock = [](FsmStateHelper& helper) {
    use_hand_steady_clock(helper);
    ev::params::DcChargeParams params{};
    params.energy_capacity = 80000.0f;
    params.present_voltage = 400.0f;
    helper.set_dc_params(params);
};

message_20::datatypes::Dynamic_DC_CLReqControlMode dynamic_mode(const DecodedRequests& requests) {
    const auto request = requests.get<message_20::DC_ChargeLoopRequest>();
    REQUIRE(request.has_value());
    REQUIRE(std::holds_alternative<message_20::datatypes::Dynamic_DC_CLReqControlMode>(request->control_mode));
    return std::get<message_20::datatypes::Dynamic_DC_CLReqControlMode>(request->control_mode);
}
} // namespace

SCENARIO("ISO15118-20 EV DC_ChargeLoop states start_charging's energy and a departure time that counts down") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, message_20::datatypes::ServiceCategory::DC,
                                                      with_energy_request(20000.0f, 3600s), seed_capacity_on_hand_clock,
                                                      by_power_delivery};

    auto mode = dynamic_mode(primed.take_requests());
    REQUIRE(mode.departure_time == 3600U);
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.target_energy_request) == Catch::Approx(20000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_energy_request) == Catch::Approx(20000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.min_energy_request) == Catch::Approx(0.0f));

    hand_steady_time += 90s;
    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    REQUIRE_FALSE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned());
    mode = dynamic_mode(primed.take_requests());
    REQUIRE(mode.departure_time == 3510U);
    // Static: the energy delivered meanwhile is not subtracted.
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.target_energy_request) == Catch::Approx(20000.0f));

    // [V2G20-2103]: an expired departure is left out.
    hand_steady_time += 2h;
    primed.handle_response(make_res(SESSION_HEADER, ResponseCode::OK));
    REQUIRE_FALSE(primed.feed(ev::d20::Event::V2GTP_MESSAGE).transitioned());
    REQUIRE_FALSE(dynamic_mode(primed.take_requests()).departure_time.has_value());
}

SCENARIO("ISO15118-20 EV DC_ChargeLoop requests the battery capacity and no departure time when neither is stated") {
    StopObserver obs;
    PrimedState<ev::d20::state::DC_ChargeLoop> primed{obs.callbacks, seed_capacity_on_hand_clock, by_power_delivery};

    const auto mode = dynamic_mode(primed.take_requests());
    REQUIRE_FALSE(mode.departure_time.has_value());
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.target_energy_request) == Catch::Approx(80000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.max_energy_request) == Catch::Approx(80000.0f));
    REQUIRE(message_20::datatypes::from_RationalNumber(mode.min_energy_request) == Catch::Approx(0.0f));
}
