// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>

#include "helper.hpp"

#include <iso15118/ev/din/state/charge_parameter_discovery.hpp>
#include <iso15118/ev/din/state/contract_authentication.hpp>
#include <iso15118/io/logging.hpp>
#include <iso15118/message_din/cable_check.hpp>
#include <iso15118/message_din/charge_parameter_discovery.hpp>
#include <iso15118/message_din/contract_authentication.hpp>
#include <iso15118/message_din/session_stop.hpp>

using namespace iso15118;

namespace {
namespace dt = message_din::datatypes;
using ev::din::StateID;
using State = ev::din::state::ChargeParameterDiscovery;

ev::params::DcChargeParams charge_params() {
    ev::params::DcChargeParams params;
    params.max_charge_current = 200.0f;
    params.max_charge_power = 150000.0f;
    params.max_voltage = 900.0f;
    params.energy_capacity = 60000.0f;
    params.present_soc = 50.0;
    return params;
}

const auto seed_params = [](DinStateHelper& helper) { helper.set_dc_params(charge_params()); };

dt::DcEvseChargeParameter evse_parameter(dt::DcEvseStatusCode status_code, dt::EvseNotification notification,
                                         std::optional<double> power_limit) {
    dt::DcEvseChargeParameter param;
    param.dc_evse_status.evse_status_code = status_code;
    param.dc_evse_status.evse_notification = notification;
    param.evse_maximum_current_limit = 300.0;
    param.evse_maximum_voltage_limit = 500.0;
    param.evse_maximum_power_limit = power_limit;
    return param;
}

message_din::ChargeParameterDiscoveryResponse make_response(const message_din::Header& hdr, dt::ResponseCode code,
                                                            dt::EvseProcessing processing,
                                                            std::optional<dt::DcEvseChargeParameter> param) {
    message_din::ChargeParameterDiscoveryResponse res;
    res.header = hdr;
    res.response_code = code;
    res.evse_processing = processing;
    res.dc_evse_charge_parameter = param;
    return res;
}

message_din::ChargeParameterDiscoveryResponse ok_response(const message_din::Header& hdr) {
    return make_response(hdr, dt::ResponseCode::OK, dt::EvseProcessing::Finished,
                         evse_parameter(dt::DcEvseStatusCode::EVSE_Ready, dt::EvseNotification::None, 120000.0));
}
const auto by_contract_authentication = entered_by([](DinStateHelper& helper) {
    message_din::ContractAuthenticationResponse res{};
    res.header = header();
    res.response_code = dt::ResponseCode::OK;
    res.evse_processing = dt::EvseProcessing::Finished;
    return successor_of<ev::din::state::ContractAuthentication>(helper, res);
});

} // namespace

SCENARIO("DIN 70121 EV ChargeParameterDiscovery's EV charge parameters go out on the transition into it") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params, by_contract_authentication};

    const auto request = primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>();
    REQUIRE(request.has_value());
    REQUIRE(request->ev_requested_energy_transfer_type == dt::EnergyTransferMode::DC_extended);
    REQUIRE(request->dc_ev_charge_parameter.has_value());
    const auto& param = request->dc_ev_charge_parameter.value();
    REQUIRE(param.dc_ev_status.ev_ready == false);
    REQUIRE(param.dc_ev_status.ev_ress_soc == 50);
    REQUIRE(param.ev_maximum_current_limit == 200.0);
    REQUIRE(param.ev_maximum_voltage_limit == 900.0);
    REQUIRE(param.ev_maximum_power_limit.has_value());
    REQUIRE(param.ev_maximum_power_limit.value() == 150000.0);
    REQUIRE(param.ev_energy_capacity.has_value());
    REQUIRE_FALSE(param.ev_energy_request.has_value());
    REQUIRE_FALSE(param.full_soc.has_value());
    REQUIRE_FALSE(param.bulk_soc.has_value());
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery omits an unset EV maximum power limit") {
    const ev::feedback::Callbacks callbacks{};
    const auto seed_no_power = [](DinStateHelper& helper) {
        auto params = charge_params();
        params.max_charge_power = 0.0f;
        helper.set_dc_params(params);
    };
    PrimedState<State> primed{callbacks, seed_no_power, by_contract_authentication};

    const auto request = primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>();
    REQUIRE(request.has_value());
    REQUIRE_FALSE(request->dc_ev_charge_parameter->ev_maximum_power_limit.has_value());
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery clamps the requested energy transfer mode [V2G-DC-625]") {
    const ev::feedback::Callbacks callbacks{};

    SECTION("an AC request becomes DC_extended") {
        ev::params::EvSessionParams params;
        params.energy_transfer_mode = dt::EnergyTransferMode::AC_three_phase_core;
        PrimedState<State> primed{callbacks, params, false, seed_params, by_contract_authentication};
        const auto request = primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>();
        REQUIRE(request->ev_requested_energy_transfer_type == dt::EnergyTransferMode::DC_extended);
    }
    SECTION("DC_core is kept") {
        ev::params::EvSessionParams params;
        params.energy_transfer_mode = dt::EnergyTransferMode::DC_core;
        PrimedState<State> primed{callbacks, params, false, seed_params, by_contract_authentication};
        const auto request = primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>();
        REQUIRE(request->ev_requested_energy_transfer_type == dt::EnergyTransferMode::DC_core);
    }
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery stays and re-polls on Ongoing") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};

    primed.handle_response(make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Ongoing, std::nullopt));
    const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(result.output == ev::din::Disposition::Awaiting);
    REQUIRE(primed.fsm.get_current_state_id() == StateID::ChargeParameterDiscovery);
    REQUIRE(primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>().has_value());
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery publishes the EVSE limits and advances to CableCheck") {
    bool power_ready = false;
    std::optional<ev::feedback::DcMaximumLimits> limits;
    ev::feedback::Callbacks callbacks{};
    callbacks.ev_power_ready = [&power_ready]() { power_ready = true; };
    callbacks.dc_evse_present_limits = [&limits](const ev::feedback::DcMaximumLimits& l) { limits = l; };
    PrimedState<State> primed{callbacks, seed_params};

    primed.handle_response(ok_response(header()));
    const auto result = primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(result.transitioned() == true);
    REQUIRE(primed.fsm.get_current_state_id() == StateID::CableCheck);
    REQUIRE(power_ready == true);
    REQUIRE(limits.has_value());
    REQUIRE(limits->current == 300.0f);
    REQUIRE(limits->voltage == 500.0f);
    REQUIRE(limits->power == 120000.0f);
    REQUIRE(primed.ctx.evse_info.dc_present_limits.has_value());
    REQUIRE(primed.take_requests().get<message_din::CableCheckRequest>().has_value());
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery derives the power limit when the SECC omits it") {
    std::optional<ev::feedback::DcMaximumLimits> limits;
    ev::feedback::Callbacks callbacks{};
    callbacks.dc_evse_present_limits = [&limits](const ev::feedback::DcMaximumLimits& l) { limits = l; };
    PrimedState<State> primed{callbacks, seed_params};

    primed.handle_response(
        make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Finished,
                      evse_parameter(dt::DcEvseStatusCode::EVSE_Ready, dt::EvseNotification::None, std::nullopt)));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(limits.has_value());
    REQUIRE(limits->power == 150000.0f);
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery diverts to SessionStop when the SECC signals no energy") {
    bool power_ready = false;
    ev::feedback::Callbacks callbacks{};
    int stops_from_charger = 0;
    callbacks.ev_power_ready = [&power_ready]() { power_ready = true; };
    callbacks.stop_from_charger = [&stops_from_charger]() { ++stops_from_charger; };

    SECTION("EVSENotification StopCharging") {
        PrimedState<State> primed{callbacks, seed_params};
        primed.handle_response(make_response(
            header(), dt::ResponseCode::OK, dt::EvseProcessing::Finished,
            evse_parameter(dt::DcEvseStatusCode::EVSE_Ready, dt::EvseNotification::StopCharging, 120000.0)));
        primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
        REQUIRE(power_ready == false);
        REQUIRE(stops_from_charger == 1);
        REQUIRE(primed.take_requests().get<message_din::SessionStopRequest>().has_value());
    }
    SECTION("a shutdown status code") {
        PrimedState<State> primed{callbacks, seed_params};
        primed.handle_response(
            make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Finished,
                          evse_parameter(dt::DcEvseStatusCode::EVSE_Shutdown, dt::EvseNotification::None, 120000.0)));
        primed.feed(ev::din::Event::V2GTP_MESSAGE);

        REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
        REQUIRE(power_ready == false);
        REQUIRE(stops_from_charger == 1);
    }
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery stops on an EVSE stop in an Ongoing answer [V2G-DC-650]") {
    bool power_ready = false;
    int stops_from_charger = 0;
    ev::feedback::Callbacks callbacks{};
    callbacks.ev_power_ready = [&power_ready]() { power_ready = true; };
    callbacks.stop_from_charger = [&stops_from_charger]() { ++stops_from_charger; };
    const auto status_code =
        GENERATE(dt::DcEvseStatusCode::EVSE_IsolationMonitoringActive, dt::DcEvseStatusCode::EVSE_Shutdown,
                 dt::DcEvseStatusCode::EVSE_EmergencyShutdown);
    const auto notification = status_code == dt::DcEvseStatusCode::EVSE_IsolationMonitoringActive
                                  ? dt::EvseNotification::StopCharging
                                  : dt::EvseNotification::None;
    PrimedState<State> primed{callbacks, seed_params};

    primed.handle_response(make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Ongoing,
                                         evse_parameter(status_code, notification, 120000.0)));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
    REQUIRE(power_ready == false);
    REQUIRE(stops_from_charger == 1);
    const auto requests = primed.take_requests();
    REQUIRE(requests.get<message_din::SessionStopRequest>().has_value());
    REQUIRE_FALSE(requests.get<message_din::ChargeParameterDiscoveryRequest>().has_value());
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery terminates on a SECC stop over a latched EV pause") {
    const ev::feedback::Callbacks callbacks{};
    const auto status_code = GENERATE(dt::DcEvseStatusCode::EVSE_Ready, dt::DcEvseStatusCode::EVSE_Shutdown);
    const auto notification = status_code == dt::DcEvseStatusCode::EVSE_Ready ? dt::EvseNotification::StopCharging
                                                                              : dt::EvseNotification::None;
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_pause_charging_requested(true);
    primed.handle_response(make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Finished,
                                         evse_parameter(status_code, notification, 120000.0)));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);
    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);

    message_din::SessionStopResponse session_stop{};
    session_stop.header = header();
    session_stop.response_code = dt::ResponseCode::OK;
    primed.handle_response(session_stop);
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.ctx.is_session_stopped() == true);
    REQUIRE(primed.ctx.is_session_paused() == false);
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery stops the session when a finished response omits the charge "
         "parameter") {
    bool power_ready = false;
    std::optional<ev::feedback::DcMaximumLimits> limits;
    ev::feedback::Callbacks callbacks{};
    callbacks.ev_power_ready = [&power_ready]() { power_ready = true; };
    callbacks.dc_evse_present_limits = [&limits](const ev::feedback::DcMaximumLimits& l) { limits = l; };
    PrimedState<State> primed{callbacks, seed_params};

    // Without DC_EVSEChargeParameter there are no limits and no way to see an EVSE_Shutdown or a
    // StopCharging notification, so the charge cannot start.
    expect_stops_session(primed,
                         make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Finished, std::nullopt),
                         StateID::ChargeParameterDiscovery);
    REQUIRE(power_ready == false);
    REQUIRE_FALSE(limits.has_value());
    REQUIRE(primed.take_requests().empty());
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery keeps charging on EVSE_Malfunction [V2G-DC-637]") {
    bool power_ready = false;
    ev::feedback::Callbacks callbacks{};
    callbacks.ev_power_ready = [&power_ready]() { power_ready = true; };
    PrimedState<State> primed{callbacks, seed_params};

    primed.handle_response(
        make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Finished,
                      evse_parameter(dt::DcEvseStatusCode::EVSE_Malfunction, dt::EvseNotification::None, 120000.0)));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.fsm.get_current_state_id() == StateID::CableCheck);
    REQUIRE(power_ready == true);
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery diverts to SessionStop on a latched stop request") {
    const ev::feedback::Callbacks callbacks{};
    PrimedState<State> primed{callbacks, seed_params};

    primed.ctx.set_stop_charging_requested(true);
    primed.handle_response(ok_response(header()));
    primed.feed(ev::din::Event::V2GTP_MESSAGE);

    REQUIRE(primed.fsm.get_current_state_id() == StateID::SessionStop);
    REQUIRE(primed.take_requests().get<message_din::SessionStopRequest>().has_value());
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery rejects malformed responses") {
    const ev::feedback::Callbacks callbacks{};
    const auto make_fsm = [](DinStateHelper& helper) {
        auto& ctx = helper.get_context();
        ctx.set_session_id(SESSION_ID);
        return fsm::v2::FSM<ev::din::StateBase>{ctx.create_state<State>()};
    };
    message_din::CableCheckResponse wrong;
    wrong.header = header();
    wrong.response_code = dt::ResponseCode::OK;
    check_rejection_paths(callbacks, StateID::ChargeParameterDiscovery, make_fsm, ok_response, wrong);
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery states start_charging's energy as EVEnergyRequest") {
    const ev::feedback::Callbacks callbacks{};
    ev::params::EvSessionParams params{};
    params.energy_request.energy_wh = 20000.0f;
    PrimedState<State> primed{callbacks, params, false, seed_params, by_contract_authentication};

    const auto request = primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>();
    REQUIRE(request.has_value());
    const auto& param = request->dc_ev_charge_parameter.value();
    REQUIRE(param.ev_energy_request.has_value());
    REQUIRE(param.ev_energy_request.value() == 20000.0);
}

namespace {

// Counts the energy-cap warnings libiso15118 logs while alive; the logging callback is process global.
class CapWarnings {
public:
    CapWarnings() {
        io::set_logging_callback([this](LogLevel level, const std::string& message) {
            if (level == LogLevel::Warning and message.find("capped") != std::string::npos) {
                ++count;
            }
        });
    }
    CapWarnings(const CapWarnings&) = delete;
    CapWarnings& operator=(const CapWarnings&) = delete;
    ~CapWarnings() {
        io::set_logging_callback([](LogLevel, const std::string&) {});
    }

    int count{0};
};

double sent_ev_energy_request(float energy_wh) {
    const ev::feedback::Callbacks callbacks{};
    ev::params::EvSessionParams params{};
    params.energy_request.energy_wh = energy_wh;
    PrimedState<State> primed{callbacks, params, false, seed_params, by_contract_authentication};
    const auto request = primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>();
    REQUIRE(request.has_value());
    REQUIRE(request->dc_ev_charge_parameter->ev_energy_request.has_value());
    return request->dc_ev_charge_parameter->ev_energy_request.value();
}

} // namespace

// DIN SPEC 70121 Table 55: a PhysicalValueType carries at most 32767 * 10^3.
SCENARIO("DIN 70121 EV ChargeParameterDiscovery caps EVEnergyRequest at the PhysicalValueType maximum") {
    REQUIRE(sent_ev_energy_request(40000000.0f) == 32767000.0);
    REQUIRE(sent_ev_energy_request(250000.0f) == 250000.0);
}

SCENARIO("DIN 70121 EV ChargeParameterDiscovery warns once per session when it caps the energy") {
    const CapWarnings warnings;
    const ev::feedback::Callbacks callbacks{};
    ev::params::EvSessionParams params{};
    params.energy_request.energy_wh = 40000000.0f;
    PrimedState<State> primed{callbacks, params, false, seed_params, by_contract_authentication};
    primed.handle_response(make_response(header(), dt::ResponseCode::OK, dt::EvseProcessing::Ongoing, std::nullopt));
    REQUIRE(primed.feed(ev::din::Event::V2GTP_MESSAGE).output == ev::din::Disposition::Awaiting);
    REQUIRE(primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>().has_value());
    REQUIRE(warnings.count == 1);
}

SCENARIO("DIN sends a reported lock failure in DC_EVStatus") {
    const auto fault = [](DinStateHelper& helper) {
        seed_params(helper);
        helper.latch(ev::d20::ConnectorLockFault{"FAILED_ChargerConnectorLockFault", {}});
    };
    PrimedState<State> primed{{}, fault, by_contract_authentication};
    const auto req = primed.take_requests().get<message_din::ChargeParameterDiscoveryRequest>();
    REQUIRE(req);
    REQUIRE(req->dc_ev_charge_parameter);
    CHECK(req->dc_ev_charge_parameter->dc_ev_status.ev_error_code ==
          shared_datatypes::DcEvErrorCode::FAILED_ChargerConnectorLockFault);
}
