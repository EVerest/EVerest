// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// SECC (-20) SIL harness: builds a TbdController and runs its loop. It stands in for the charger
// hardware and the authorization backend: EIM is authorized right away, contactors report closed or
// opened as soon as they are asked to, the cable check passes and the DC output follows the EV's target
// voltage. The optional first argument sets the interface (default "lo" for a loopback SIL run against
// the evcc harness). The optional second argument stops charging after that many charge loop requests
// (default 0: never).

#include <cstdio>
#include <cstdlib>
#include <string>
#include <variant>

#include <iso15118/d20/control_event.hpp>
#include <iso15118/detail/helper.hpp>
#include <iso15118/io/logging.hpp>
#include <iso15118/message/common_types.hpp>
#include <iso15118/message/type.hpp>
#include <iso15118/session/config.hpp>
#include <iso15118/session/feedback.hpp>
#include <iso15118/tbd_controller.hpp>

namespace {

namespace dt = iso15118::message_20::datatypes;
using iso15118::session::feedback::Signal;

iso15118::session::EvseSetupConfig make_setup_config() {
    iso15118::session::EvseSetupConfig setup{};
    setup.evse_id = "DE*EVR*E00000*1";
    setup.supported_energy_services = {dt::ServiceCategory::AC, dt::ServiceCategory::DC};
    setup.authorization_services = {dt::Authorization::EIM};
    setup.control_mobility_modes = {{dt::ControlMode::Scheduled, dt::MobilityNeedsMode::ProvidedByEvcc}};

    iso15118::d20::DcTransferLimits dc_limits{};
    dc_limits.charge_limits.power = {dt::from_float(50000), dt::from_float(0)};
    dc_limits.charge_limits.current = {dt::from_float(125), dt::from_float(0)};
    dc_limits.voltage = {dt::from_float(500), dt::from_float(200)};
    setup.dc_limits = dc_limits;
    setup.powersupply_limits = dc_limits;

    setup.ac_limits.charge_power = {dt::from_float(11000), dt::from_float(1400)};
    setup.ac_limits.nominal_frequency = dt::from_float(50);
    setup.ac_setup_config = iso15118::d20::AcSetupConfig{230, {dt::AcConnector::ThreePhase}};

    return setup;
}

// The DC output follows the requested target voltage and current immediately.
struct SimulatedPowerSupply {
    float voltage{0.0F};
    float current{0.0F};
    bool welding_detection{false};
};

} // namespace

int main(int argc, char* argv[]) {
    iso15118::TbdConfig config{};
    config.interface_name = (argc > 1) ? argv[1] : "lo";
    config.tls_negotiation_strategy = iso15118::config::TlsNegotiationStrategy::ENFORCE_NO_TLS;
    const auto stop_after_charge_loops = (argc > 2) ? std::strtoul(argv[2], nullptr, 10) : 0UL;

    iso15118::io::set_logging_callback([](iso15118::LogLevel, std::string msg) { printf("%s\n", msg.c_str()); });

    // Callbacks run on the loop thread outside the session lock, so they may call back into the controller;
    // control events they send are applied in the next poll cycle.
    iso15118::TbdController* controller{nullptr};
    SimulatedPowerSupply supply{};
    unsigned long charge_loops{0};

    const auto send = [&controller](const iso15118::d20::ControlEvent& event) {
        controller->send_control_event(event);
    };
    const auto report_output = [&supply, &send]() {
        send(iso15118::d20::PresentVoltageCurrent{supply.voltage, supply.current, supply.welding_detection});
    };

    iso15118::session::feedback::Callbacks callbacks{};
    callbacks.signal = [&](Signal signal) {
        switch (signal) {
        case Signal::REQUIRE_AUTH_EIM:
            iso15118::logf_info("SECC: authorizing EIM");
            send(iso15118::d20::AuthorizationResponse{true});
            break;
        case Signal::START_CABLE_CHECK:
            iso15118::logf_info("SECC: cable check passed");
            send(iso15118::d20::CableCheckFinished{true});
            break;
        case Signal::AC_CLOSE_CONTACTOR:
            send(iso15118::d20::ClosedContactor{true});
            break;
        case Signal::AC_OPEN_CONTACTOR:
        case Signal::DC_OPEN_CONTACTOR:
            supply.current = 0.0F;
            send(iso15118::d20::ClosedContactor{false});
            break;
        case Signal::WELDING_DETECTION_STARTED:
            supply.voltage = 0.0F;
            supply.welding_detection = true;
            break;
        case Signal::WELDING_DETECTION_FINISHED:
            supply.welding_detection = false;
            break;
        case Signal::DLINK_TERMINATE:
        case Signal::DLINK_ERROR:
        case Signal::DLINK_PAUSE:
            // Stands in for SLAC matching the next EV, so the harness keeps serving sessions.
            supply = {};
            charge_loops = 0;
            controller->set_dlink_ready(true);
            break;
        default:
            break;
        }
    };
    callbacks.dc_pre_charge_target_voltage = [&](float voltage) {
        supply.voltage = voltage;
        report_output();
    };
    callbacks.dc_charge_loop_req = [&](const iso15118::session::feedback::DcChargeLoopReq& req) {
        const auto* control_mode = std::get_if<iso15118::session::feedback::DcReqControlMode>(&req);
        if (control_mode == nullptr) {
            return;
        }
        if (const auto* scheduled = std::get_if<dt::Scheduled_DC_CLReqControlMode>(control_mode)) {
            supply.voltage = dt::from_RationalNumber(scheduled->target_voltage);
            supply.current = dt::from_RationalNumber(scheduled->target_current);
        }
        report_output();
    };
    callbacks.v2g_message = [&](const iso15118::V2gMessageType& type, const iso15118::io::StreamInputView&) {
        const auto* d20_type = std::get_if<iso15118::message_20::Type>(&type);
        if (d20_type == nullptr) {
            return;
        }
        switch (*d20_type) {
        case iso15118::message_20::Type::AC_ChargeLoopReq:
        case iso15118::message_20::Type::DC_ChargeLoopReq:
            if (++charge_loops == stop_after_charge_loops) {
                iso15118::logf_info("SECC: stopping after %lu charge loop requests", charge_loops);
                send(iso15118::d20::StopCharging{true});
            }
            break;
        case iso15118::message_20::Type::DC_WeldingDetectionReq:
            // Each WeldingDetectionRes waits for two measurements taken after its request.
            if (supply.welding_detection) {
                report_output();
                report_output();
            }
            break;
        default:
            break;
        }
    };
    callbacks.evccid = [](const std::string& evccid) { iso15118::logf_info("SECC: EVCCID %s", evccid.c_str()); };
    callbacks.selected_protocol = [](const std::string& protocol) {
        iso15118::logf_info("SECC: selected protocol %s", protocol.c_str());
    };

    iso15118::TbdController tbd_controller{config, callbacks, make_setup_config()};
    controller = &tbd_controller;

    tbd_controller.set_interface_present(true);
    tbd_controller.set_dlink_ready(true);
    tbd_controller.loop();

    return 0;
}
