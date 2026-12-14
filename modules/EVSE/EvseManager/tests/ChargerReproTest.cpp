// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Repros of open Charger defects. Each test drives the scenario through the Charger API and fails at the assertion
// that states the expected behavior. D* replay bug paths of the TLA+ model of the Charger state machine; N* were found
// by reading Charger.cpp. Like ChargerTest.cpp, the tests write private fields for what the stubs cannot deliver:
// shutdown_type (written by the error thread), contactor_open (written by PowerOn/PowerOff), current_state_started
// (backdated to let every timer of the current state expire) and the power limits.

#include "generated/types/evse_manager.hpp"
#include <gtest/gtest.h>

#include <Charger.hpp>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

namespace module {
extern std::vector<std::string> observed_cp_state_commands;
extern std::vector<bool> observed_allow_power_on;
} // namespace module

namespace {
using namespace module;
using namespace types::evse_manager;

struct ChargerUnderTest : public Charger {
    using Charger::Charger;
    using Charger::get_config_context;
    using Charger::get_internal_context;
    using Charger::get_shared_context;
    using Charger::process_event;
    using Charger::run_state_machine;

    EvseState current_state() {
        return get_shared_context().current_state;
    }
};

constexpr EnableDisableSource disable{Enable_source::CSMS, Enable_state::Disable, 100};
constexpr EnableDisableSource enable{Enable_source::CSMS, Enable_state::Enable, 100};

struct ChargerReproTest : public testing::Test {
    // never dereferenced: the IECStateMachine is the stub in ChargerTest.cpp
    std::unique_ptr<evse_board_supportIntf> bsp_if;
    std::unique_ptr<IECStateMachine> charger_bsp;
    std::unique_ptr<ErrorHandling> charger_error_handling;
    std::vector<std::unique_ptr<powermeterIntf>> charger_powermeter_billing;
    std::vector<std::unique_ptr<kvsIntf>> kvs;
    std::unique_ptr<PersistentStore> charger_store;

    std::unique_ptr<evse_board_supportIntf> error_handler_bsp;
    std::vector<std::unique_ptr<ISO15118_chargerIntf>> error_handler_hlc;
    std::vector<std::unique_ptr<connector_lockIntf>> error_handler_connector_lock;
    std::vector<std::unique_ptr<ac_rcdIntf>> error_handler_ac_rcd;
    std::unique_ptr<evse_managerImplBase> error_handler_evse;
    std::vector<std::unique_ptr<isolation_monitorIntf>> error_handler_imd;
    std::vector<std::unique_ptr<power_supply_DCIntf>> error_handler_powersupply;
    std::vector<std::unique_ptr<powermeterIntf>> error_handler_powermeter;
    std::vector<std::unique_ptr<slacIntf>> error_handler_slac;
    std::vector<std::unique_ptr<over_voltage_monitorIntf>> error_handler_over_voltage_monitor;

    std::unique_ptr<ChargerUnderTest> charger;
    std::vector<SessionEventEnum> events;

    void SetUp() override {
        observed_cp_state_commands.clear();
        observed_allow_power_on.clear();
        charger_bsp = std::make_unique<IECStateMachine>(bsp_if, true, false, false, 0);
        charger_store = std::make_unique<PersistentStore>(kvs, "EVSETEST");
        charger_error_handling = std::make_unique<ErrorHandling>(
            error_handler_bsp, error_handler_hlc, error_handler_connector_lock, error_handler_ac_rcd,
            error_handler_evse, error_handler_imd, error_handler_powersupply, error_handler_powermeter,
            error_handler_slac, error_handler_over_voltage_monitor, false);
        charger = std::make_unique<ChargerUnderTest>(charger_bsp, charger_error_handling, charger_powermeter_billing,
                                                     charger_store,
                                                     types::evse_board_support::Connector_type::IEC62196Type2Socket,
                                                     "EVSETEST");
        charger->signal_simple_event.connect([this](SessionEventEnum e) { events.push_back(e); });
        charger->get_config_context().sleep_before_enabling_pwm_hlc_mode_ms = 0;
        // The PP reading the BSP stub cannot provide.
        charger->get_shared_context().max_current_cable = 32.0f;
    }

    void TearDown() override {
        charger.reset();
    }

    void time_passes() {
        charger->get_internal_context().current_state_started -= std::chrono::hours(1);
        charger->run_state_machine();
    }

    bool authorize_eim() {
        types::authorization::ProvidedIdToken token;
        token.id_token.value = "TOKEN";
        token.id_token.type = types::authorization::IdTokenType::ISO14443;
        token.authorization_type = types::authorization::AuthorizationType::RFID;
        types::authorization::ValidationResult result;
        result.authorization_status = types::authorization::AuthorizationStatus::Accepted;
        return charger->authorize(true, token, result);
    }

    // Basic AC: plug-in, EIM, B->C.
    void reach_ac_charging() {
        charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));
        charger->process_event(CPEvent::CarPluggedIn);
        ASSERT_TRUE(authorize_eim());
        charger->run_state_machine();
        ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
        charger->process_event(CPEvent::CarRequestedPower);
        ASSERT_EQ(charger->current_state(), Charger::EvseState::Charging);
    }

    void dc_with_power() {
        auto& ctx = charger->get_shared_context();
        charger->get_config_context().charge_mode = Charger::ChargeMode::DC;
        // As setup() does for DC.
        ctx.hlc_charging_active = true;
        ctx.max_current_valid_until = std::chrono::steady_clock::now() + std::chrono::hours(1);
        ctx.current_evse_max_limits.evse_maximum_current_limit = 100.;
        ctx.current_evse_max_limits.evse_maximum_power_limit = 50000.;
    }

    long count(SessionEventEnum e) const {
        return std::count(events.begin(), events.end(), e);
    }

    std::string cp_commands() const {
        std::string s;
        for (const auto& c : observed_cp_state_commands) {
            s += c + " ";
        }
        return s;
    }
};

// D1. Charging, disable, then enable again before the relays open. Expected (OCPP 1.6 ChangeAvailability, 2.0.1
// G03.FR.07): the connector becomes available. enable_disable clears flag_disable_requested only while the state is
// already Disabled (Charger.cpp:2215-2220), so StoppingCharging goes to Finished and Disabled (:1297-1299, :1343) and
// Disabled waits for the stale flag (:243-245).
TEST_F(ChargerReproTest, D1_EnableWhileStoppingEndsDisabled) {
    auto& ctx = charger->get_shared_context();
    reach_ac_charging();
    // The relays report closed until the EV has stopped drawing current.
    ctx.contactor_open = false;

    charger->enable_disable(1, disable);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::StoppingCharging);

    ASSERT_TRUE(charger->enable_disable(1, enable));
    ASSERT_TRUE(ctx.connector_enabled);

    ctx.contactor_open = true;
    for (int i = 0; i < 5; ++i) {
        time_passes();
    }

    EXPECT_NE(charger->current_state(), Charger::EvseState::Disabled)
        << "connector enabled but parked in Disabled, flag_disable_requested=" << ctx.flag_disable_requested;
}

// D2. DC: SessionStop(Terminate) during setup, then a D-LINK_ERROR restarts the setup. Expected ([V2G-DC-968],
// [V2G3-M07-20]): PWM stays off after a SessionStop unless the session restarts, and a retried session reaches
// PrepareCharging. dlink_error does not clear the Terminate marker (Charger.cpp:2751, :2776-2873), so
// WaitingForAuthentication re-enables 5 % with the marker set (:355) and PrepareCharging parks on it (:818-825).
TEST_F(ChargerReproTest, D2_DcTerminateMarkerSurvivesLinkError) {
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    charger->get_config_context().charge_mode = Charger::ChargeMode::DC;
    ctx.hlc_charging_active = true;

    charger->process_event(CPEvent::CarPluggedIn);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    ASSERT_TRUE(ctx.pwm_running) << "5% PWM";

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);
    ASSERT_EQ(ctx.hlc_charging_terminate_pause, Charger::HlcTerminatePause::Terminate);
    ASSERT_TRUE(ictx.session_stop_pwm_off_deadline.has_value());

    charger->dlink_error();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);

    time_passes();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::T_step_EF);
    time_passes();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);

    const bool session_stopped = ctx.hlc_charging_terminate_pause != Charger::HlcTerminatePause::Unknown and
                                 not ictx.session_stop_pwm_off_deadline.has_value();
    EXPECT_FALSE(session_stopped and ctx.pwm_running)
        << "PWM is on in WaitingForAuthentication with the SessionStop marker still set";

    dc_with_power();
    ASSERT_TRUE(authorize_eim());
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
}

// D3. DC: the ISO session ends with a FAILED response during setup, then a fault. Expected ([V2G-DC-942]): once the
// session failed, the oscillator stays off. The WaitingForAuthentication entry re-enables 5 % (Charger.cpp:355)
// before its fatal-error check (:362-366), and the Finished entry does not switch PWM off (:1321-1327).
TEST_F(ChargerReproTest, D3_DcFaultAfterFailedSetupRestoresPwm) {
    auto& ctx = charger->get_shared_context();
    charger->get_config_context().charge_mode = Charger::ChargeMode::DC;
    ctx.hlc_charging_active = true;

    charger->process_event(CPEvent::CarPluggedIn);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    ASSERT_TRUE(ctx.pwm_running) << "5% PWM";

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::FailedTermination);
    ASSERT_FALSE(ctx.pwm_running) << "[V2G-DC-942] oscillator off without delay";
    charger->dlink_error();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);

    ctx.shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Finished);

    EXPECT_FALSE(ctx.pwm_running) << "5% PWM back on in Finished after the failed session";
}

// D4. A car left plugged in across disable and enable. Expected: the plugged-in car can start a session without a
// replug. enable_disable goes to Idle with flag_ev_plugged_in still true (Charger.cpp:2215-2220), and Idle waits for a
// CarPluggedIn (:1401-1407) that the IEC layer does not emit again (IECStateMachine.cpp:101-107, IECStateMachineTest).
TEST_F(ChargerReproTest, D4_ReplugNeededAfterDisableEnable) {
    auto& ctx = charger->get_shared_context();

    charger->process_event(CPEvent::CarPluggedIn);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);

    charger->enable_disable(1, disable);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Disabled);
    ASSERT_TRUE(ctx.flag_ev_plugged_in);

    charger->enable_disable(1, enable);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Idle);
    ctx.max_current_cable = 32.0f;

    ASSERT_TRUE(authorize_eim());
    charger->run_state_machine();
    EXPECT_NE(charger->current_state(), Charger::EvseState::Idle);
    EXPECT_TRUE(ctx.flag_transaction_active);
}

// D5. Authorize before plug-in, then disable. Expected: disabling ends the session (SessionFinished, so OCPP 1.6
// leaves Preparing). authorize starts a session in Idle (Charger.cpp:2128-2130); Idle goes to Disabled (:287-289),
// whose entry does not call stop_session (:237-242).
TEST_F(ChargerReproTest, D5_AuthorizeThenDisableKeepsSession) {
    auto& ctx = charger->get_shared_context();

    ASSERT_TRUE(authorize_eim());
    ASSERT_TRUE(ctx.session_active);

    events.clear();
    charger->enable_disable(1, disable);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    EXPECT_FALSE(ctx.session_active);
    EXPECT_EQ(count(SessionEventEnum::SessionFinished), 1);
}

// D9. Remote stop during a 1ph/3ph switch. Expected: power is allowed only while authorized or while stopping.
// cancel_transaction clears flag_authorized (Charger.cpp:1742-1743); SwitchPhases checks only fatal error, unplug and
// disable (:651-652) and does not withdraw power until the return state stops it (:796-801).
TEST_F(ChargerReproTest, D9_RemoteStopDuringPhaseSwitchKeepsPower) {
    auto& ctx = charger->get_shared_context();
    reach_ac_charging();
    ASSERT_EQ(observed_allow_power_on.back(), true);

    ASSERT_TRUE(charger->switch_three_phases_while_charging(false));
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::SwitchPhases);

    types::evse_manager::StopTransactionRequest stop;
    stop.reason = types::evse_manager::StopTransactionReason::Remote;
    ASSERT_TRUE(charger->cancel_transaction(stop));
    charger->run_state_machine();

    const bool power_allowed = observed_allow_power_on.back();
    EXPECT_FALSE(power_allowed and not ctx.flag_authorized and
                 charger->current_state() != Charger::EvseState::StoppingCharging)
        << "power allowed in " << charger->evse_state_to_string(charger->current_state()) << " without authorization";
}

// N1. A fault while charging. Expected: ChargingStarted marks the entry into Charging (OCPP 1.6 StartCharging,
// charge_point_impl.cpp:4897); a fault must not report charging as started again. initialize_state is also true on a
// shutdown_type change (Charger.cpp:175-176), so Charging's entry block re-runs and emits ChargingStarted (:912-913)
// before the stop guard leaves the state in the same pass (:952-963).
TEST_F(ChargerReproTest, N1_FaultInChargingReemitsChargingStarted) {
    auto& ctx = charger->get_shared_context();
    reach_ac_charging();
    ASSERT_EQ(count(SessionEventEnum::ChargingStarted), 1);

    events.clear();
    // As the error thread does on ForceErrorShutdown (Charger.cpp:135-136).
    ctx.shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();
    ASSERT_NE(charger->current_state(), Charger::EvseState::Charging);

    EXPECT_EQ(count(SessionEventEnum::ChargingStarted), 0) << "ChargingStarted emitted again by the fault";
}

// N2. Basic AC charging, a fault, state_F_after_fault_ms = 300. Expected (manifest.yaml:471-480): "Set state F after
// any fault that stops charging for the specified time in ms while in Charging mode (CX->F(300ms)->C1/B1)".
// ChargingPausedEVSE pulses F only if entered_fatal_error_state() (Charger.cpp:1156), which compares shutdown_type with
// the shared last_shutdown_type (:3015-3018); Charging (:932) and StoppingCharging (:1306) already copied the new
// shutdown_type there (:3047), so the pulse never fires for a fault raised while charging.
TEST_F(ChargerReproTest, N2_FPulseAfterFaultNeverFires) {
    auto& ctx = charger->get_shared_context();
    charger->get_config_context().state_F_after_fault_ms = 300;
    reach_ac_charging();

    observed_cp_state_commands.clear();
    ctx.shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    charger->run_state_machine();

    EXPECT_NE(std::find(observed_cp_state_commands.begin(), observed_cp_state_commands.end(), "F"),
              observed_cp_state_commands.end())
        << "CP commands after the fault: " << cp_commands();

    // Control: a fault that starts while already paused does pulse F (:1156 runs before :1171).
    ctx.shutdown_type = ShutdownType::None;
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEVSE);
    observed_cp_state_commands.clear();
    ctx.shutdown_type = ShutdownType::ErrorShutdown;
    charger->run_state_machine();
    EXPECT_NE(std::find(observed_cp_state_commands.begin(), observed_cp_state_commands.end(), "F"),
              observed_cp_state_commands.end())
        << "control: CP commands after a fault raised while paused: " << cp_commands();
}

// N3, suspected: an EV-ended HLC session parks in ChargingPausedEV with the transaction open until unplug
// (Charger.cpp:1297-1313). Holds as described, and is the design stated at :1109-1110: the EV may start a new
// session after SessionStop(Terminate) ([V2G3-M07-19/20] wake-up, or a direct reconnect), which resumes the same
// transaction (:1077-1100, :2760-2767). This test pins that path; it is not a defect repro.
TEST_F(ChargerReproTest, N3_EvEndedHlcSessionCanRestartInSameTransaction) {
    auto& ctx = charger->get_shared_context();
    dc_with_power();

    charger->process_event(CPEvent::CarPluggedIn);
    ASSERT_TRUE(authorize_eim());
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    charger->process_event(CPEvent::CarRequestedPower);
    charger->notify_currentdemand_started();
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Charging);

    charger->notify_session_stop_res_sent(types::iso15118::SessionStopAction::Terminate);
    charger->process_event(CPEvent::CarRequestedStopPower);
    EXPECT_EQ(charger->current_state(), Charger::EvseState::ChargingPausedEV);
    EXPECT_TRUE(ctx.flag_transaction_active);

    charger->notify_hlc_session_started_by_ev();
    charger->run_state_machine();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    EXPECT_TRUE(ctx.flag_transaction_active);
}

// N4, suspected: T_step_X1 shares a return slot with T_step_EF (Charger.cpp:722-724, :745). Does not reproduce: the only
// plain T_step_X1 entry (:531-536, the 10 s fallback from 5 % to nominal) writes t_step_X1_return_pwm = 0, so :745 is
// never reached, and every until-unmatched entry (:2555, :2571, :2832, :2857) writes t_step_EF_return_state first.
// This test runs the plain path to its end: PrepareCharging at the nominal current.
TEST_F(ChargerReproTest, N4_TStepX1FallbackReturnsToNominalPwm) {
    auto& ctx = charger->get_shared_context();
    auto& ictx = charger->get_internal_context();
    auto& cfg = charger->get_config_context();
    cfg.ac_hlc_enabled = true;
    cfg.ac_hlc_use_5percent = true;
    cfg.ac_enforce_hlc = false;
    charger->set_max_current(16.0f, std::chrono::steady_clock::now() + std::chrono::hours(1));

    charger->process_event(CPEvent::CarPluggedIn);
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);
    ASSERT_TRUE(ctx.pwm_running) << "5% PWM";
    charger->set_matching_started(true);
    ASSERT_TRUE(authorize_eim());
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::WaitingForAuthentication);

    ictx.ac_x1_fallback_nominal_timeout_started -= std::chrono::seconds(11);
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::T_step_X1);

    time_passes();
    EXPECT_EQ(charger->current_state(), Charger::EvseState::PrepareCharging);
    // The 3 s minimum X1 before PWM (IEC 61851-1 Table A.6 seq. 9.2) runs from the T_step_X1 exit.
    ictx.pwm_switched_off_at = std::chrono::steady_clock::now() - std::chrono::seconds(4);
    charger->run_state_machine();
    EXPECT_TRUE(ctx.pwm_running);
    EXPECT_FLOAT_EQ(ictx.pwm_set_last_ampere, 16.0f);
}

// N6. D1's end state, then a second Enable. Expected: every return from Disabled to service is reported, so OCPP
// leaves Unavailable. The table is already Enable, so the change check (Charger.cpp:2241-2243) skips the Enabled event
// and the pass, while :2215-2220 clears the flag and writes Idle: the Charger is in service, OCPP still shows the
// Disabled event of the first round.
TEST_F(ChargerReproTest, N6_RepeatedEnableEmitsNoEnabledEvent) {
    auto& ctx = charger->get_shared_context();
    reach_ac_charging();
    ctx.contactor_open = false;
    charger->enable_disable(1, disable);
    ASSERT_TRUE(charger->enable_disable(1, enable));
    ctx.contactor_open = true;
    charger->run_state_machine();
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Disabled);

    events.clear();
    ASSERT_TRUE(charger->enable_disable(1, enable));
    ASSERT_EQ(charger->current_state(), Charger::EvseState::Idle);

    EXPECT_EQ(count(SessionEventEnum::Enabled), 1) << "back in Idle without an Enabled event";
}

} // namespace
