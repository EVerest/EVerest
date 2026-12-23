// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
/*
 * Charger.cpp
 *
 *  Created on: 08.03.2021
 *      Author: cornelius
 *
 */

#include "Charger.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <generated/types/powermeter.hpp>
#include <math.h>
#include <optional>
#include <string.h>
#include <thread>
#include <type_traits>
#include <utility>

#include <fmt/format.h>

#include "everest/logging.hpp"
#include "scoped_lock_timeout.hpp"
#include "utils.hpp"
#include <utils/date.hpp>

namespace module {

namespace {
// bounds the wait under the state machine lock for a slow kvs
constexpr std::chrono::milliseconds RECORD_CLEAR_TIMEOUT{2000};
} // namespace

Charger::Charger(const std::unique_ptr<IECStateMachine>& bsp, const std::unique_ptr<ErrorHandling>& error_handling,
                 const std::vector<std::unique_ptr<powermeterIntf>>& r_powermeter_billing,
                 const std::unique_ptr<PersistentStore>& _store,
                 const types::evse_board_support::Connector_type& connector_type, const std::string& evse_id) :
    bsp(bsp),
    error_handling(error_handling),
    r_powermeter_billing(r_powermeter_billing),
    store(_store),
    connector_type(connector_type),
    evse_id(evse_id) {

#ifdef EVEREST_USE_BACKTRACES
    Everest::install_backtrace_handler();
#endif

    shared_context.connector_enabled = true;
    shared_context.max_current = 6.0;
    if (connector_type == types::evse_board_support::Connector_type::IEC62196Type2Socket) {
        shared_context.max_current_cable = bsp->read_pp_ampacity();
    }
    shared_context.flag_authorized.set_signal([&bsp](bool value) { bsp->set_authorized(value); });
    shared_context.flag_authorized = false;

    internal_context.update_pwm_last_duty_cycle = 0.;

    shared_context.current_state = EvseState::Idle;
    internal_context.last_state = EvseState::Disabled;

    shared_context.current_drawn_by_vehicle[0] = 0.;
    shared_context.current_drawn_by_vehicle[1] = 0.;
    shared_context.current_drawn_by_vehicle[2] = 0.;

    internal_context.t_step_EF_return_state = EvseState::Idle;
    internal_context.t_step_X1_return_state = EvseState::Idle;

    shared_context.matching_started = false;

    shared_context.flag_transaction_active = false;
    shared_context.session_active = false;

    internal_context.last_state_detect_state_change = EvseState::Idle;

    hlc_use_5percent_current_session = false;
    hlc_failed = false;

    // create thread for processing errors/error clearings
    error_thread_handle = std::thread(&Charger::error_thread, this);

    // Register callbacks for errors/error clearings
    error_handling->signal_error.connect(
        [this](const ErrorHandlingEvents event) { error_handling_event_queue.push(event); });

    error_handling->signal_all_errors_cleared.connect([this]() {
        EVLOG_info << "All errors cleared";
        error_handling_event_queue.push(ErrorHandlingEvents::AllErrorCleared);
    });
}

Charger::~Charger() {
    cp_state_F();
    // need to send an event to wake up processing
    error_handling_event_queue.push(ErrorHandlingEvents::ForceEmergencyShutdown);
    // The event above may already be consumed when stop() sets the exit signal below, leaving
    // the error thread blocked in wait() forever with stop() never joining it.
    error_handling_event_queue.stop();
    error_thread_handle.stop();
}

void Charger::main_thread() {

    // Enable CP output
    bsp->enable(true);

    // publish initial values
    signal_max_current(get_max_current_internal());
    signal_state(shared_context.current_state);

    {
        Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_mainloop);
        arm_resume_deadline(std::chrono::steady_clock::now());
    }

    while (!main_thread_handle.shouldExit()) {

        const auto events = bsp_event_queue.wait_for(MAINLOOP_UPDATE_RATE);

        for (const auto& event : events) {
            process_event(event);
        }

        bool last_alive_due{false};
        std::optional<UnresumedTransaction> unresumed;
        {
            Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_mainloop);
            const auto now = std::chrono::steady_clock::now();
            unresumed = check_resume_deadline(now);
            last_alive_due = update_last_alive(now);
            // update power limits
            power_available();
            // Run our own state machine update (i.e. run everything that needs
            // to be done on regular intervals independent from events)
            run_state_machine();
            if (not unresumed.has_value()) {
                unresumed = take_unresumed_transaction();
            }
        }
        // Blocking storage and power meter commands must not hold up the state machine
        if (last_alive_due) {
            store->touch_last_alive();
        }
        if (unresumed.has_value()) {
            finish_unresumed_transaction(unresumed.value());
        }
    }
}

void Charger::error_thread() {
    for (;;) {
        // blocks until an event is pushed or the queue is stopped
        auto events = error_handling_event_queue.wait();
        if (!events.empty()) {
            Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_signal_loop);
            for (auto& event : events) {
                switch (event) {
                case ErrorHandlingEvents::ForceErrorShutdown:
                    shared_context.shutdown_type = ShutdownType::ErrorShutdown;
                    break;
                case ErrorHandlingEvents::ForceEmergencyShutdown:
                    shared_context.shutdown_type = ShutdownType::EmergencyShutdown;
                    break;
                case ErrorHandlingEvents::AllErrorsPreventingChargingCleared:
                    shared_context.shutdown_type = ShutdownType::None;
                    break;
                case ErrorHandlingEvents::AllErrorCleared:
                    shared_context.shutdown_type = ShutdownType::None;
                    break;
                default:
                    EVLOG_error << "ErrorHandlingEvents invalid value: "
                                << static_cast<std::underlying_type_t<ErrorHandlingEvents>>(event);
                    break;
                }
            }
        }

        // checked after processing so events queued before the shutdown are still handled, and
        // via is_stopped() too because shouldExit() may still be false when wait() is re-entered
        if (error_thread_handle.shouldExit() or error_handling_event_queue.is_stopped()) {
            break;
        }
    }
}

void Charger::run_state_machine() {

    constexpr int max_mainloop_runs = 10;
    int mainloop_runs = 0;

    handle_connector_lock_confirmation();

    // run over state machine loop until current_state does not change anymore
    do {
        mainloop_runs++;
        process_pending_reinit_request();
        // If a state change happened or an error recovered during a state we reinitialize the state
        bool initialize_state = (internal_context.last_state_detect_state_change not_eq shared_context.current_state) or
                                (internal_context.last_shutdown_type not_eq shared_context.shutdown_type);

        if (initialize_state) {
            session_log.evse(false, fmt::format("Charger state: {}->{}",
                                                evse_state_to_string(internal_context.last_state_detect_state_change),
                                                evse_state_to_string(shared_context.current_state)));
        }

        internal_context.last_state = internal_context.last_state_detect_state_change;
        internal_context.last_state_detect_state_change = shared_context.current_state;
        internal_context.last_shutdown_type = shared_context.shutdown_type;

        auto now = std::chrono::system_clock::now();

        if (shared_context.ac_with_soc_timeout and (shared_context.ac_with_soc_timer -= 50) < 0) {
            shared_context.ac_with_soc_timeout = false;
            shared_context.ac_with_soc_timer = 3600000;
            signal_ac_with_soc_timeout();
            return;
        }

        if (initialize_state) {
            internal_context.current_state_started = now;
            signal_state(shared_context.current_state);
        }

        auto time_in_current_state =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - internal_context.current_state_started).count();

        // Clean up ongoing 1ph 3ph switching operation?
        if (internal_context.last_state == EvseState::SwitchPhases and
            shared_context.current_state not_eq EvseState::SwitchPhases and
            shared_context.switch_3ph1ph_threephase_ongoing) {
            bsp->switch_three_phases_while_charging(shared_context.switch_3ph1ph_threephase);
            shared_context.switch_3ph1ph_threephase_ongoing = false;
        }

        // [V2G3-M07-27] bounds the wait for the link after one wake-up. The wait goes on through ChargingPausedEVSE,
        // which a C->B edge of the EV in PrepareCharging passes through. Every other state ends it, also basic
        // charging at nominal PWM, which is not interrupted for the E/F step (as in [V2G3-M07-12]): a deadline left
        // armed would fire on a later entry into PrepareCharging.
        if (shared_context.current_state not_eq EvseState::PrepareCharging and
            shared_context.current_state not_eq EvseState::ChargingPausedEVSE) {
            internal_context.wakeup_link_deadline.reset();
        }

        // The X1 timer armed by notify_session_stop_res_sent() expired: switch the oscillator off now,
        // whatever state we are in. The timer is anchored at the SessionStopRes send, not at the
        // EV's TCP close. One-shot: always disarm, even if the PWM is already off (e.g. dlink_*
        // arrived first on the ISO-2 TLS path).
        if (internal_context.session_stop_pwm_off_deadline.has_value() and
            std::chrono::steady_clock::now() >= internal_context.session_stop_pwm_off_deadline.value()) {
            internal_context.session_stop_pwm_off_deadline.reset();
            if (shared_context.pwm_running) {
                session_log.evse(false, fmt::format("SessionStopRes X1 timer expired -> X1 [{}]",
                                                    internal_context.session_stop_pwm_off_requirement));
                cp_state_X1();
            }
        }

        switch (shared_context.current_state) {
        case EvseState::Disabled:
            if (initialize_state) {
                cp_state_F();
                bsp->enable(false);
                signal_simple_event(types::evse_manager::SessionEventEnum::Disabled);
            }
            if (not shared_context.flag_disable_requested) {
                set_state(EvseState::Idle);
            }
            break;

        case EvseState::Idle:
            // make sure we signal availability to potential new cars
            if (initialize_state) {
                bcb_toggle_reset();
                shared_context.iec_allow_close_contactor = false;
                if (config_context.charge_mode == ChargeMode::AC) {
                    // For AC, a session may start in BASIC charging mode and switch to HLC mode later on.
                    // This variable will be set to true once the iso stack calls v2g_setup_finished.
                    shared_context.hlc_charging_active = false;
                } else {
                    // For DC, it is always HLC mode.
                    shared_context.hlc_charging_active = true;
                }
                shared_context.hlc_allow_close_contactor = false;
                shared_context.max_current_cable.reset();
                shared_context.hlc_charging_terminate_pause = HlcTerminatePause::Unknown;
                shared_context.hlc_dc_renegotiation = false;
                internal_context.session_stop_pwm_off_deadline.reset();
                shared_context.hlc_session_paused_by_evse = false;
                internal_context.hlc_session_restarted_by_ev = false;
                shared_context.legacy_wakeup_done = false;
                shared_context.hlc_d20_active = false;
                shared_context.hlc_d20_dynamic_mode = false;
                internal_context.d20_pause_requested = false;
                internal_context.d20_pause_confirmed = false;
                internal_context.hlc_paused_before_charging = false;
                internal_context.start_session_after_unresumed = false;
                internal_context.session_evcc_id.reset();
                internal_context.identifying_ev_to_resume = false;
                internal_context.resume_identification_deadline.reset();
                internal_context.resumed_session_pause_ends.reset();
                cp_state_X1();
                // The next PWM enable follows a plug-in (IEC 61851-1 Table A.6 seq. 1/2), not seq. 9.2: the EV has been
                // in state A and no minimum time in X1 applies.
                internal_context.pwm_switched_off_at.reset();
                deauthorize_internal();
                shared_context.flag_transaction_active = false;
                clear_errors_on_unplug();
                internal_context.dc_statistics_printed = false;
                internal_context.slac_retries = 0;
                internal_context.slac_retries_exhausted = false;
                internal_context.over_current = false;
                internal_context.over_current_retry_pending = false;
                internal_context.over_current_retry_uncounted = false;
                internal_context.over_current_retries = 0;
                internal_context.over_current_retries_exhausted_logged = false;
                internal_context.over_current_retry_deadline.reset();
                internal_context.wakeup_link_deadline.reset();
                hlc_failed = false;
            }

            if (shared_context.flag_disable_requested) {
                set_state(EvseState::Disabled);
                break;
            }

            if (shared_context.shutdown_type != ShutdownType::None) {
                if (not internal_context.cp_state_F_active) {
                    cp_state_F();
                }
            } else {
                if (internal_context.cp_state_F_active) {
                    cp_state_X1();
                }
            }

            break;

        case EvseState::WaitingForAuthentication:

            // Explicitly do not allow to be powered on. This is important
            // to make sure control_pilot does not switch on relais even if
            // we start PWM here
            if (initialize_state) {
                internal_context.pp_warning_printed = false;
                internal_context.no_energy_warning_printed = false;
                internal_context.ac_x1_fallback_nominal_timeout_running = false;
                internal_context.auth_received_printed = false;

                bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);

                // First user interaction was plug in of car? Start session here, or continue the transaction of
                // the previous run.
                bool resumed{false};
                bool identifying_ev{false};
                if (not shared_context.session_active) {
                    if (internal_context.pending_resume.has_value()) {
                        const bool hlc_possible =
                            config_context.charge_mode == ChargeMode::DC or
                            (config_context.charge_mode == ChargeMode::AC and config_context.ac_hlc_enabled);
                        if (hlc_possible and config_context.resume_identify_ev and
                            resume_requires_ev_identification(internal_context.pending_resume.value())) {
                            // No energy before the EV is identified by its EVCCID
                            internal_context.identifying_ev_to_resume = true;
                            identifying_ev = true;
                            if (config_context.charge_mode == ChargeMode::DC) {
                                // DC needs an ISO 15118 session, and that starts with the EVCCID
                                EVLOG_info << "Waiting for the EVCCID of the EV to resume transaction with UUID "
                                           << internal_context.pending_resume->session_uuid;
                            } else {
                                internal_context.resume_identification_deadline =
                                    std::chrono::steady_clock::now() + config_context.resume_ev_identification_timeout;
                                EVLOG_info << "Waiting up to "
                                           << config_context.resume_ev_identification_timeout.count()
                                           << " ms for the EVCCID of the EV to resume transaction with UUID "
                                           << internal_context.pending_resume->session_uuid;
                            }
                        } else {
                            resume_session(false);
                            resumed = true;
                        }
                    } else {
                        start_session(false);
                    }
                }
                if (not resumed and not identifying_ev) {
                    // External signal on MQTT
                    signal_simple_event(types::evse_manager::SessionEventEnum::AuthRequired);
                }

                hlc_use_5percent_current_session = false;

                // switch on HLC if configured. May be switched off later on after retries for this session only.
                if (config_context.charge_mode == ChargeMode::AC) {
                    ac_hlc_enabled_current_session = config_context.ac_hlc_enabled and not hlc_failed;
                    if (ac_hlc_enabled_current_session) {
                        // After the last matching retry ([V2G3-M06-07]) the EVSE stays in X1
                        hlc_use_5percent_current_session =
                            config_context.ac_hlc_use_5percent and not internal_context.slac_retries_exhausted;
                    }
                } else if (config_context.charge_mode == ChargeMode::DC) {
                    hlc_use_5percent_current_session = true;
                } else {
                    // unsupported charging mode, give up here.
                    error_handling->raise_internal_error("Unsupported charging mode.");
                }

                // Skip the SLAC readiness sleep and do not enable 5 percent PWM if the EV is
                // already unplugged: the checks directly below this initialization will bail
                // out to Finished in the same state machine pass.
                if (hlc_use_5percent_current_session and shared_context.flag_ev_plugged_in) {
                    // FIXME: wait for SLAC to be ready. Teslas are really fast with sending the first slac packet after
                    // enabling PWM.
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(config_context.sleep_before_enabling_pwm_hlc_mode_ms));

                    // If already authorized before plugin, do not use 5% PWM on AC HLC
                    if (shared_context.flag_authorized and not resumed and
                        config_context.charge_mode == ChargeMode::AC and ac_hlc_enabled_current_session and
                        not config_context.ac_enforce_hlc) {
                        hlc_use_5percent_current_session = false;
                    } else {
                        update_pwm_now(PWM_5_PERCENT);
                        stopwatch.mark("HLC_PWM_5%_ON");
                    }
                }
            }

            // Errors prevent charging? -> wait here, we cannot go to paused etc because we are not authorized yet
            if (stop_charging_on_fatal_error_internal()) {
                signal_slac_reset();
                set_state(EvseState::Finished);
                break;
            }

            if (not shared_context.flag_ev_plugged_in) {
                // We did not start to charge yet, so go directly to finished.
                set_state(EvseState::Finished);
                break;
            }

            if (identify_ev_to_resume(std::chrono::steady_clock::now())) {
                break;
            }
            if (internal_context.start_session_after_unresumed) {
                // the session of the plugged-in EV starts once the transaction that was not resumed is finished
                if (internal_context.awaiting_unresumed_finish) {
                    break;
                }
                internal_context.start_session_after_unresumed = false;
                start_session(false);
                signal_simple_event(types::evse_manager::SessionEventEnum::AuthRequired);
            }

            if (shared_context.flag_disable_requested) {
                // Disable requested before transaction started
                // go straight to Finished which will detect flag_disable_requested
                // and transition to Disabled.
                set_state(EvseState::Finished);
                break;
            }

            if (shared_context.flag_externally_cancelled) {
                // Stop requested (e.g. board support stop button or OCPP remote stop) before
                // authorization/transaction started: go straight to Finished, same as above.
                set_state(EvseState::Finished);
                break;
            }

            // Read PP value in case of AC socket
            if (connector_type == types::evse_board_support::Connector_type::IEC62196Type2Socket and
                not shared_context.max_current_cable.has_value()) {
                // retry if the value is not yet available. Some BSPs may take some time to measure the PP.
                shared_context.max_current_cable = bsp->read_pp_ampacity();
                if (not shared_context.max_current_cable.has_value()) {
                    if (not internal_context.pp_warning_printed) {
                        EVLOG_warning << "PP ampacity is zero, still waiting for BSP to report it...";
                        internal_context.pp_warning_printed = true;
                    }
                    break;
                }
            }

            // Wait for Energy Manager to supply some power, otherwise wait here.
            // If we have zero power, some cars will not like the ChargingParameter message.
            if (config_context.charge_mode == ChargeMode::DC) {
                // Create a copy of the atomic struct
                types::iso15118::DcEvseMaximumLimits evse_limit = shared_context.current_evse_max_limits;
                if (not power_available()) {

                    // Wait some time here in this state to see if we get energy from the EnergyManager...
                    if (time_in_current_state < WAIT_FOR_ENERGY_IN_AUTHLOOP_TIMEOUT_MS) {
                        break;
                    }

                    // If still no energy is available after the timeout, assume we will not get any for this session.
                    if (not internal_context.no_energy_warning_printed) {
                        EVLOG_warning << "No energy available, still retrying... Some EVs dont like 0W and/or 0A in "
                                         "ChargingParameterDiscoveryRes message";
                        internal_context.no_energy_warning_printed = true;
                        signal_hlc_no_energy_available();
                    }
                }
            }

            // EIM

            // FIXME: In case V2G is not successfull after all, it needs
            // to send a dlink_error request, which then needs to:
            // AC mode: fall back to nominal PWM charging etc (not
            // implemented yet!), it can do so because it is already authorized.
            // DC mode: go to error_hlc and give up

            // FIXME: if slac reports a dlink_ready=false while we are still waiting for auth we should:
            // in AC mode: go back to non HLC nominal PWM mode
            // in DC mode: go to error_slac for this session
            if (shared_context.flag_authorized and not shared_context.authorized_pnc) {
                if (not internal_context.auth_received_printed) {
                    internal_context.auth_received_printed = true;
                    session_log.evse(false, "EIM Authorization received");
                }

                if (not connector_lock_confirmation.confirmed_or_start_wait()) {
                    break;
                }

                // If we are restarting, the transaction may already be active
                if (not shared_context.flag_transaction_active) {
                    if (!start_transaction()) {
                        break;
                    }
                }

                const EvseState target_state(EvseState::PrepareCharging);

                // EIM done and matching process not started -> we need to go through t_step_EF and fall back to nominal
                // PWM. This is a complete waste of 4 precious seconds.
                if (config_context.charge_mode == ChargeMode::AC) {
                    if (ac_hlc_enabled_current_session) {
                        if (config_context.ac_enforce_hlc and not internal_context.slac_retries_exhausted) {
                            // non standard compliant mode: we just keep 5 percent running all the time like in DC.
                            // Exhausted matching retries end in nominal PWM here as well ([V2G3-M06-07]).
                            session_log.evse(
                                false, "AC mode, HLC enabled(ac_enforce_hlc), keeping 5 percent on until a dlink error "
                                       "is signalled.");
                            hlc_use_5percent_current_session = true;
                            shared_context.current_state = target_state;
                        } else {
                            if (not shared_context.matching_started) {
                                // SLAC matching was not started when EIM arrived

                                session_log.evse(
                                    false,
                                    fmt::format(
                                        "AC mode, HLC enabled, matching not started yet. Go through t_step_EF and "
                                        "disable 5 percent if it was enabled before: {}",
                                        (bool)hlc_use_5percent_current_session));

                                if (hlc_use_5percent_current_session) {
                                    // Figure 3 of ISO15118-3: 5 percent start, PnC and EIM
                                    internal_context.t_step_EF_return_state = target_state;
                                    internal_context.t_step_EF_return_pwm = 0.;
                                    internal_context.t_step_EF_return_ampere = 0.;
                                    shared_context.current_state = EvseState::T_step_EF;

                                    // fall back to nominal PWM after the t_step_EF break. Note that
                                    // ac_hlc_enabled_current_session remains untouched as HLC can still start later in
                                    // nominal PWM mode
                                    hlc_use_5percent_current_session = false;
                                } else {
                                    // Figure 4 of ISO15118-3: X1 start, PnC and EIM
                                    // This figure requires a T_step_F for X1->Nominal. This does not really make sense.
                                    // Also this is basically the same case as auth before plugin (which here in Everest
                                    // technically is auth very shortly after plugin as the auth module assigns auth
                                    // only on plug events) For auth before plugin -3 requires no T_step_EF. Also normal
                                    // BC does X1>nomainal without F. We deviate from the standard here and perform no
                                    // T_step_EF.

                                    shared_context.current_state = target_state;
                                }

                            } else {
                                // SLAC matching was started already when EIM arrived
                                if (hlc_use_5percent_current_session) {
                                    // Figure 5 of ISO15118-3: 5 percent start, PnC and EIM, matching already started
                                    // when EIM was done
                                    // This has the following real world issue: The X1 will kill the ISO-2 session and
                                    // the EV will send a session stop. On EVs that actually support AC charge loop
                                    // (such as VW), this would mean the end of it and they require a replug. To fix
                                    // this, we should not go straight to X1 after EIM, but give the ISO stack some time
                                    // to actually go into chargeloop. If that happens, we should keep 5% to not kill
                                    // the ISO session, and if it does not within a timeout, we can still perform
                                    // X1->nominal for EVs that performed the ISO auth loop but do not support ISO
                                    // chargeloop (or non-HLC cars)

                                    // If EV already sent a PowerDeliver.req
                                    if (shared_context.hlc_charging_active) {
                                        session_log.evse(
                                            false,
                                            "AC mode, HLC enabled(5percent), v2g_session_setup_finished shortly after "
                                            "EIM. Keep 5% enabled to not accidentially kill the ISO session.");
                                        shared_context.current_state = target_state;
                                    } else {
                                        if (internal_context.ac_x1_fallback_nominal_timeout_running) {
                                            if (std::chrono::duration_cast<std::chrono::milliseconds>(
                                                    std::chrono::steady_clock::now() -
                                                    internal_context.ac_x1_fallback_nominal_timeout_started)
                                                    .count() > AC_X1_FALLBACK_TO_NOMINAL_TIMEOUT_MS) {
                                                session_log.evse(false, "AC mode, HLC enabled(5percent), matching "
                                                                        "already started. Go through "
                                                                        "t_step_X1 and disable 5 percent.");
                                                internal_context.t_step_X1_return_state = target_state;
                                                internal_context.t_step_X1_return_pwm = 0.;
                                                internal_context.t_step_EF_return_ampere = 0.;
                                                internal_context.t_step_X1_until_unmatched = false;
                                                hlc_use_5percent_current_session = false;
                                                shared_context.current_state = EvseState::T_step_X1;
                                            }
                                        } else {
                                            internal_context.ac_x1_fallback_nominal_timeout_running = true;
                                            internal_context.ac_x1_fallback_nominal_timeout_started =
                                                std::chrono::steady_clock::now();
                                        }
                                    }
                                } else {
                                    // Figure 6 of ISO15118-3: X1 start, PnC and EIM, matching already started when EIM
                                    // was done. We can go directly to PrepareCharging, as we do not need to switch from
                                    // 5 percent to nominal first
                                    session_log.evse(
                                        false,
                                        "AC mode, HLC enabled(X1), matching already started. We are in X1 so we can "
                                        "go directly to nominal PWM.");
                                    shared_context.current_state = target_state;
                                }
                            }
                        }

                    } else {
                        // HLC is disabled for this session.
                        // simply proceed to PrepareCharging, as we are fully authorized to start charging whenever car
                        // wants to.
                        session_log.evse(false, "AC mode, HLC disabled. We are in X1 so we can "
                                                "go directly to nominal PWM.");
                        shared_context.current_state = target_state;
                    }
                } else if (config_context.charge_mode == ChargeMode::DC) {
                    // Figure 8 of ISO15118-3: DC with EIM before or after plugin or PnC
                    // simple here as we always stay within 5 percent mode anyway.
                    session_log.evse(false,
                                     "DC mode. We are in 5percent mode so we can continue without further action.");
                    shared_context.current_state = target_state;
                } else {
                    // unsupported charging mode, give up here.
                    error_handling->raise_internal_error("Unsupported charging mode.");
                }
                // Contract / Plug and Charge
            } else if (shared_context.flag_authorized and shared_context.authorized_pnc) {

                if (not connector_lock_confirmation.confirmed_or_start_wait()) {
                    break;
                }

                if (not shared_context.flag_transaction_active) {
                    if (!start_transaction()) {
                        break;
                    }
                }

                const EvseState target_state(EvseState::PrepareCharging);

                // We got authorization by Plug and Charge
                if (not internal_context.auth_received_printed) {
                    internal_context.auth_received_printed = true;
                    session_log.evse(false, "PnC Authorization received");
                }

                if (config_context.charge_mode == ChargeMode::AC) {
                    // Figures 3,4,5,6 of ISO15118-3: Independent on how we started we can continue with 5 percent or
                    // switch to nominal signalling once we got PnC authorization without going through t_step_EF or
                    // t_step_X1. Some EVs implement a non-standard way for PnC with AC: They perform ISO until Auth
                    // loop, and once authorization is provided, they close TCP (or send SessionStop). The intention is
                    // to use only the PnC part of ISO (which is the same as DC to that point) and then do normal BC
                    // instead of ISO charging loop. To support this we keep 5 percent or X1 until the data link ends
                    // and switch to nominal then, see pnc_without_charging_loop() in dlink_error() / dlink_terminate().
                    if (shared_context.hlc_charging_active) {
                        // AC HLC charging loop started
                        session_log.evse(false, "AC mode, HLC, PnC auth received. We will continue with 5percent as "
                                                "HLC charing loop was started.");
                        hlc_use_5percent_current_session = true;
                        shared_context.current_state = target_state;

                    } else if (not hlc_use_5percent_current_session and not shared_context.dlink_established) {
                        // X1 without a data link (matching retries exhausted, HLC given up after a lost link): no
                        // data link end follows to switch to nominal PWM.
                        session_log.evse(false, "AC mode, PnC auth received, X1 without data link. Go directly to "
                                                "nominal PWM.");
                        shared_context.current_state = target_state;
                    } else {
                        // AC HLC charging loop not yet started: keep 5 percent or X1 and the session alive until V2G
                        // setup finished (Figures 3-6 of ISO15118-3, branch a). The HLC stack bounds the wait with
                        // V2G_SECC_Sequence_Timeout; the end of the data link (dlink_error(), dlink_terminate())
                        // switches to nominal PWM for basic charging with the PnC authorization.
                    }

                } else if (config_context.charge_mode == ChargeMode::DC) {
                    // Figure 8 of ISO15118-3: DC with EIM before or after plugin or PnC
                    // simple here as we always stay within 5 percent mode anyway.
                    session_log.evse(false,
                                     "DC mode. We are in 5percent mode so we can continue without further action.");
                    shared_context.current_state = target_state;
                } else {
                    // unsupported charging mode, give up here.
                    error_handling->raise_internal_error("Unsupported charging mode.");
                }
            }

            break;

        case EvseState::SwitchPhases:
            if (initialize_state) {
                session_log.evse(false, "Start switching phases");
                signal_simple_event(types::evse_manager::SessionEventEnum::SwitchingPhases);
                if (config_context.switch_3ph1ph_cp_state == "E") {
                    cp_state_E();
                } else if (config_context.switch_3ph1ph_cp_state == "F") {
                    cp_state_F();
                } else {
                    cp_state_X1();
                }
            }
            {
                const bool fatal_error = stop_charging_on_fatal_error_internal();
                if (fatal_error or not shared_context.flag_ev_plugged_in or shared_context.flag_disable_requested) {
                    // Unplug, disable or a fatal error during the switching break. Go back to
                    // the return state, its checks will tear down the session. The pending
                    // relay switch is still executed by the generic SwitchPhases cleanup above.
                    session_log.evse(false, fmt::format("Exit switching phases: {}", stop_reason_flags(fatal_error)));
                    shared_context.current_state = internal_context.switching_phases_return_state;
                } else if (time_in_current_state >= config_context.switch_3ph1ph_delay_s * 1000) {
                    session_log.evse(false, "Exit switching phases");
                    bsp->switch_three_phases_while_charging(shared_context.switch_3ph1ph_threephase);
                    shared_context.switch_3ph1ph_threephase_ongoing = false;
                    shared_context.current_state = internal_context.switching_phases_return_state;
                }
            }
            break;

        case EvseState::T_step_EF:
            if (initialize_state) {
                session_log.evse(false, "Enter T_step_EF");
                internal_context.t_step_ef_x1_pause = false;
                cp_state_F();
            }
            {
                const bool fatal_error = stop_charging_on_fatal_error_internal();
                if (fatal_error or not shared_context.flag_ev_plugged_in or shared_context.flag_disable_requested) {
                    // Unplug, disable or a fatal error during the sequence. Leave state F, but
                    // do not restore PWM: go back to the return state, its checks will tear
                    // down the session.
                    session_log.evse(false, fmt::format("Exit T_step_EF: {}", stop_reason_flags(fatal_error)));
                    cp_state_X1();
                    shared_context.current_state = internal_context.t_step_EF_return_state;
                    break;
                }
            }
            if (time_in_current_state >= T_STEP_EF + T_STEP_EF_MARGIN_MS + STAY_IN_X1_AFTER_TSTEP_EF_MS) {
                session_log.evse(false, "Exit T_step_EF");
                if (internal_context.t_step_EF_return_pwm == 0.) {
                    cp_state_X1();
                } else if (hlc_use_5percent_current_session) {
                    update_pwm_now(PWM_5_PERCENT);
                    internal_context.pwm_set_last_ampere = internal_context.t_step_EF_return_ampere;
                } else {
                    update_pwm_now(internal_context.t_step_EF_return_pwm);
                    internal_context.pwm_set_last_ampere = internal_context.t_step_EF_return_ampere;
                }
                shared_context.current_state = internal_context.t_step_EF_return_state;
            } else if (time_in_current_state >= T_STEP_EF + T_STEP_EF_MARGIN_MS and
                       not internal_context.t_step_ef_x1_pause) {
                internal_context.t_step_ef_x1_pause = true;
                // stay in X1 for a little while as required by EV READY regulations
                session_log.evse(false, "Pause in X1 for EV READY regulations");
                cp_state_X1();
            }
            break;

        case EvseState::T_step_X1:
            if (initialize_state) {
                session_log.evse(false, "Enter T_step_X1");
                cp_state_X1();
                if (internal_context.t_step_X1_until_unmatched) {
                    // [V2G3-M07-06]: the node leaves the logical network within X1.
                    signal_slac_reset();
                }
            }
            {
                const bool fatal_error = stop_charging_on_fatal_error_internal();
                if (fatal_error or not shared_context.flag_ev_plugged_in or shared_context.flag_disable_requested) {
                    // Unplug, disable or a fatal error during the sequence. CP is already in
                    // X1, do not restore PWM: go back to the return state, its checks will
                    // tear down the session.
                    session_log.evse(false, fmt::format("Exit T_step_X1: {}", stop_reason_flags(fatal_error)));
                    shared_context.current_state = internal_context.t_step_X1_until_unmatched
                                                       ? internal_context.t_step_EF_return_state
                                                       : internal_context.t_step_X1_return_state;
                    internal_context.t_step_X1_until_unmatched = false;
                    break;
                }
            }
            if (internal_context.t_step_X1_until_unmatched) {
                // [V2G3-M07-07]: E/F once the matching state is "Unmatched". X1 is held at least TP_match_leave,
                // the time the node has to leave the network; T_STEP_X1 bounds the wait.
                const bool unmatched = not shared_context.matching_started and not shared_context.slac_matched;
                if ((unmatched and time_in_current_state >= TP_MATCH_LEAVE_MS) or time_in_current_state >= T_STEP_X1) {
                    session_log.evse(false, unmatched ? "Exit T_step_X1: unmatched, go to E/F"
                                                      : "Exit T_step_X1: still not unmatched, go to E/F");
                    internal_context.t_step_X1_until_unmatched = false;
                    shared_context.current_state = EvseState::T_step_EF;
                }
            } else if (time_in_current_state >= T_STEP_X1) {
                session_log.evse(false, "Exit T_step_X1");
                if (internal_context.t_step_X1_return_pwm == 0.) {
                    cp_state_X1();
                } else {
                    update_pwm_now(internal_context.t_step_X1_return_pwm);
                    internal_context.pwm_set_last_ampere = internal_context.t_step_EF_return_ampere;
                }
                shared_context.current_state = internal_context.t_step_X1_return_state;
            }
            break;

        case EvseState::Reinit:
            if (initialize_state) {
                session_log.evse(false, fmt::format("Reinit sequence started (method: {}, duration: {} ms)",
                                                    shared_context.reinit_config.state_transition,
                                                    shared_context.reinit_config.duration));
                shared_context.reinit_running = true;
                shared_context.iec_allow_close_contactor = false;
                shared_context.hlc_allow_close_contactor = false;
                apply_configured_reinit_method();
                if (shared_context.reinit_config.duration > 0) {
                    internal_context.reinit_timer_active = true;
                    internal_context.reinit_deadline = std::chrono::steady_clock::now() +
                                                       std::chrono::milliseconds(shared_context.reinit_config.duration);
                } else {
                    internal_context.reinit_timer_active = false;
                }
            }

            if (!internal_context.reinit_timer_active or
                std::chrono::steady_clock::now() >= internal_context.reinit_deadline) {
                session_log.evse(false, "Exit reinit");
                shared_context.reinit_running = false;
                internal_context.reinit_timer_active = false;
                cp_state_X1();
                shared_context.current_state = EvseState::WaitingForAuthentication;
            }
            break;

        case EvseState::PrepareCharging:
            if (initialize_state) {
                signal_simple_event(types::evse_manager::SessionEventEnum::PrepareCharging);
                if (std::exchange(internal_context.hlc_paused_before_charging, false) and
                    shared_context.hlc_d20_active) {
                    signal_hlc_resume_charging();
                }
                bcb_toggle_reset();
                internal_context.hlc_charge_loop_no_energy_timeout_running = false;

                if (config_context.charge_mode == ChargeMode::DC) {
                    // Create a copy of the atomic struct
                    types::iso15118::DcEvseMaximumLimits evse_limit = shared_context.current_evse_max_limits;
                    if (not power_available() and not shared_context.hlc_dc_renegotiation) {
                        signal_hlc_no_energy_available();
                    }
                }
            }

            {
                const bool fatal_error = stop_charging_on_fatal_error_internal();
                if (fatal_error or not shared_context.flag_authorized or not shared_context.flag_transaction_active or
                    not shared_context.flag_ev_plugged_in or shared_context.flag_disable_requested) {
                    // We started to initialize charging already, so we need to stop via StoppingCharging
                    session_log.evse(false, fmt::format("Stop in PrepareCharging: {}", stop_reason_flags(fatal_error)));
                    set_state(EvseState::StoppingCharging);
                    break;
                }
            }

            // No energy at all for a session paused by the EVSE before it started charging (e.g. OCPP 2.1 B13.FR.25)
            if (shared_context.flag_paused_by_evse) {
                if (shared_context.dlink_established or shared_context.hlc_charging_active) {
                    // The ISO 15118 session in progress is told before any contactor closes and ends in order
                    session_log.evse(false, "Paused by EVSE before charging started: stopping the ISO 15118 session");
                    if (shared_context.hlc_d20_active) {
                        signal_hlc_pause_charging();
                    } else {
                        signal_hlc_stop_charging();
                    }
                    internal_context.hlc_paused_before_charging = true;
                    shared_context.hlc_session_paused_by_evse = true;
                } else {
                    session_log.evse(false, "Paused by EVSE before charging started");
                }
                set_state(EvseState::ChargingPausedEVSE);
                break;
            }

            if (config_context.charge_mode == ChargeMode::DC) {
                if (shared_context.hlc_allow_close_contactor and shared_context.iec_allow_close_contactor) {
                    bsp->allow_power_on(true, types::evse_board_support::Reason::DCCableCheck);
                }
            }

            // The HLC session was already ended by a SessionStop (terminate or pause): never
            // (re-)enable PWM here. Wait in ChargingPausedEV for the retain-timer X1, a BCB
            // restart or unplug instead. Without this guard an EV stopping from PrepareCharging
            // would bounce via ChargingPausedEVSE back here and get 5% re-enabled after the
            // session ended.
            // Exception: a pause that the EVSE itself initiated and has now lifted. The SessionStop /
            // dlink_* may also arrive only after the resume, so clear the marker here as well.
            if (shared_context.hlc_charging_active and
                shared_context.hlc_charging_terminate_pause != HlcTerminatePause::Unknown) {
                if (evse_pause_resumable()) {
                    resume_evse_pause_marker();
                } else {
                    shared_context.current_state = EvseState::ChargingPausedEV;
                    break;
                }
            }

            // [V2G3-M07-27]: the wake-up link watchdog. The link lost during the sleep (the matched-state link
            // polling reported it, which clears dlink_established) or a link that never came back after the
            // wake-up both end here: state E/F for T_step_EF, then 5 percent again for a new matching process.
            if (internal_context.wakeup_link_deadline.has_value()) {
                if (shared_context.dlink_established) {
                    internal_context.wakeup_link_deadline.reset();
                } else if (std::chrono::steady_clock::now() >= internal_context.wakeup_link_deadline.value()) {
                    internal_context.wakeup_link_deadline.reset();
                    session_log.evse(false, "No PLC link within T_conn_max_comm after the wake-up: E/F for "
                                            "T_step_EF, then a new matching process [V2G3-M07-27]");
                    request_error_sequence_internal(ErrorSequenceCause::NoLinkAfterWakeup);
                    break;
                }
            }

            // make sure we are enabling PWM
            if (config_context.charge_mode == ChargeMode::AC and (not hlc_use_5percent_current_session or hlc_failed)) {
                const auto max_current = get_max_current_internal();
                // Below 6 A the duty cycle maps to 100 % (X1). Enabling PWM again afterwards has to respect the
                // minimum time in X1 (IEC 61851-1 Table A.6 seq. 9.2).
                if (ampere_to_duty_cycle(max_current) < 1. and must_wait_in_x1_before_pwm()) {
                    break;
                }
                update_pwm_now_if_changed_ampere(max_current);
            } else {
                if (must_wait_in_x1_before_pwm()) {
                    break;
                }
                update_pwm_now_if_changed(PWM_5_PERCENT);
            }

            if (config_context.charge_mode == ChargeMode::AC) {
                // In AC mode BASIC, iec_allow is sufficient.  The same is true for HLC mode when nominal PWM is
                // used as the car can do BASIC and HLC charging any time. In AC HLC with 5 percent mode, we need to
                // wait for both iec_allow and hlc_allow.
                if (not power_available() and not hlc_use_5percent_current_session) {
                    // For AC BC: it is ok to wait here.
                    //  For AC and DC ISO, continue in case we are in 5% mode. This allows us to go into
                    //  Charge loop and report 0A/0W to the EV
                    break;
                }

                // Power is available or we are in HLC, PWM is already enabled. Check if we can go to charging
                if ((shared_context.iec_allow_close_contactor and not hlc_use_5percent_current_session and
                     not state_c_may_be_validation_toggle()) or
                    (shared_context.iec_allow_close_contactor and shared_context.hlc_allow_close_contactor and
                     hlc_use_5percent_current_session)) {
                    set_state(EvseState::Charging);
                } else {
                    // We have power and PWM is on, but EV did not proceed to state C yet (and/or HLC is not
                    // ready)
                    // An EV with an established data link is no legacy EV. State E/F would make SLAC leave the
                    // logical network under its running V2G session, whose own timeouts end it in order.
                    if (not shared_context.hlc_charging_active and not shared_context.legacy_wakeup_done and
                        not shared_context.dlink_established and time_in_current_state > LEGACY_WAKEUP_TIMEOUT) {
                        session_log.evse(false, "EV did not transition to state C, trying one legacy wakeup "
                                                "according to IEC61851-1 A.5.3");
                        shared_context.legacy_wakeup_done = true;
                        internal_context.t_step_EF_return_state = EvseState::PrepareCharging;
                        internal_context.t_step_EF_return_pwm = ampere_to_duty_cycle(get_max_current_internal());
                        internal_context.t_step_EF_return_ampere = get_max_current_internal();
                        shared_context.current_state = EvseState::T_step_EF;
                    } else if (not shared_context.hlc_charging_active and shared_context.legacy_wakeup_done and
                               time_in_current_state > PREPARING_TIMEOUT_PAUSED_BY_EV) {
                        // We are still here after the wakeup plus some extra delay, so probably the EV really does
                        // not want to charge. Switch to ChargingPausedEV state.
                        shared_context.current_state = EvseState::ChargingPausedEV;
                    }
                }
            }

            // For DC we go into charging when CurrentDemand started (notify_currentdemand_started)

            // if (charge_mode == ChargeMode::DC) {
            //  DC: wait until car requests power on CP (B->C/D).
            //  Then we close contactor and wait for instructions from HLC.
            //  HLC will perform CableCheck, PreCharge, and PowerDelivery.
            //  These are all controlled from the handlers directly, so there is nothing we need to do here.
            //  Once HLC informs us about CurrentDemand has started, we will go to Charging in the handler.
            //}

            break;

        case EvseState::Charging:
            if (initialize_state) {
                signal_simple_event(types::evse_manager::SessionEventEnum::ChargingStarted);
                shared_context.hlc_charging_terminate_pause = HlcTerminatePause::Unknown;
                internal_context.session_stop_pwm_off_deadline.reset();
                shared_context.hlc_session_paused_by_evse = false;
                stopwatch.mark("Charging started");
                stopwatch.report_phase();
                auto report = stopwatch.report_all_phases();
                if (config_context.charge_mode == ChargeMode::DC and not internal_context.dc_statistics_printed) {
                    internal_context.dc_statistics_printed = true;
                    EVLOG_info << "Timing statistics (Plugin to CurrentDemand)";
                    EVLOG_info << "-------------------------------------------";
                    for (const auto& r : report) {
                        EVLOG_info << r;
                    }
                }
            }

            // Stop charging on errors, user stops, pause requests, or disable
            {
                const bool fatal_error = stop_charging_on_fatal_error_internal();
                // [V2G20-1198]: in ISO 15118-20 scheduled control mode the pause may only be notified while the
                // applied EVPowerProfileEntry is 0 kW. The HLC stack holds it back and retries with every charge loop
                // response; charging continues until it has gone out (notify_hlc_pause_notified()).
                bool pause_stops = shared_context.flag_paused_by_evse;
                if (shared_context.hlc_charging_active and shared_context.hlc_d20_active and
                    not shared_context.hlc_d20_dynamic_mode) {
                    if (shared_context.flag_paused_by_evse and not internal_context.d20_pause_requested) {
                        session_log.evse(false, "ISO 15118-20 pause in scheduled control mode: requested, charging "
                                                "continues until it can be notified at 0 kW");
                        signal_hlc_pause_charging();
                        internal_context.d20_pause_requested = true;
                    } else if (not shared_context.flag_paused_by_evse and internal_context.d20_pause_requested and
                               not internal_context.d20_pause_confirmed) {
                        session_log.evse(false, "Pause withdrawn before it was notified to the EV");
                        signal_hlc_resume_charging();
                        internal_context.d20_pause_requested = false;
                    }
                    pause_stops = internal_context.d20_pause_confirmed;
                }
                if (fatal_error or not shared_context.flag_authorized or not shared_context.flag_transaction_active or
                    not shared_context.flag_ev_plugged_in or pause_stops or
                    not shared_context.iec_allow_close_contactor or shared_context.flag_disable_requested) {
                    auto reasons = stop_reason_flags(fatal_error);
                    if (shared_context.flag_paused_by_evse) {
                        reasons += "[paused by EVSE]";
                    }
                    if (not shared_context.iec_allow_close_contactor) {
                        reasons += "[IEC stop]";
                    }
                    session_log.evse(false, fmt::format("Stop in Charging: {}", reasons));
                    set_state(EvseState::StoppingCharging);
                    break;
                }
            }

            if (not power_available()) {
                const bool hlc_session_active = shared_context.hlc_charging_active or hlc_use_5percent_current_session;
                if (hlc_session_active) {
                    if (config_context.hlc_charge_loop_without_energy_timeout_s > 0) {
                        if (not internal_context.hlc_charge_loop_no_energy_timeout_running) {
                            internal_context.hlc_charge_loop_no_energy_timeout_running = true;
                            internal_context.iso_charge_loop_no_energy_timeout_started =
                                std::chrono::steady_clock::now();
                            session_log.evse(
                                false,
                                fmt::format("No energy available, starting ISO charge loop timeout of {} seconds",
                                            config_context.hlc_charge_loop_without_energy_timeout_s));
                        } else {
                            const auto no_energy_duration_ms =
                                std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::steady_clock::now() -
                                    internal_context.iso_charge_loop_no_energy_timeout_started)
                                    .count();
                            if (no_energy_duration_ms >=
                                config_context.hlc_charge_loop_without_energy_timeout_s * 1000) {
                                session_log.evse(false, "No energy available, ISO charge loop timeout reached");
                                internal_context.hlc_charge_loop_no_energy_timeout_running = false;
                                set_state(EvseState::StoppingCharging);
                                break;
                            }
                        }
                    } else {
                        session_log.evse(
                            false, "No energy available, but no timeout configured, stopping charging immediately");
                        set_state(EvseState::StoppingCharging);
                        break;
                    }
                } else if (config_context.charge_mode == ChargeMode::AC) {
                    EVLOG_info << "HLC charging not active";
                    // Stop immediately in basic AC mode
                    set_state(EvseState::StoppingCharging); // Proxy state to ChargingPausedEVSE
                    break;
                }
            } else {
                internal_context.hlc_charge_loop_no_energy_timeout_running = false;
            }

            if (config_context.charge_mode == ChargeMode::DC) {
                if (initialize_state) {
                    bsp->allow_power_on(true, types::evse_board_support::Reason::FullPowerCharging);
                }
                // Enforce EVSE target limits so that energy management
                // changes are applied even when the EV does not send new targets
                const auto now = std::chrono::steady_clock::now();
                if (now - last_dc_enforce_target_limits.load() >=
                    std::chrono::milliseconds(DC_ENFORCE_TARGET_LIMITS_INTERVAL_MS)) {
                    last_dc_enforce_target_limits = now;
                    signal_dc_enforce_target_limits(shared_context.current_evse_max_limits);
                }
            } else {
                check_soft_over_current();

                if (initialize_state) {
                    // Allow another wake-up sequence
                    shared_context.legacy_wakeup_done = false;

                    bsp->allow_power_on(true, types::evse_board_support::Reason::FullPowerCharging);
                    // make sure we are enabling PWM
                    if (hlc_use_5percent_current_session) {
                        update_pwm_now_if_changed(PWM_5_PERCENT);
                    } else {
                        update_pwm_now_if_changed_ampere(get_max_current_internal());
                    }
                } else {
                    // update PWM if it has changed and 5 seconds have passed since last update
                    if (not hlc_use_5percent_current_session) {
                        update_pwm_max_every_5seconds_ampere(get_max_current_internal());
                    }
                }
            }
            break;

        case EvseState::ChargingPausedEV:

            if (initialize_state) {
                signal_simple_event(types::evse_manager::SessionEventEnum::ChargingPausedEV);
            }

            if (not shared_context.flag_transaction_active or not shared_context.flag_authorized or
                not shared_context.flag_ev_plugged_in or shared_context.flag_disable_requested) {
                session_log.evse(false, fmt::format("Stop in ChargingPausedEV: {}", stop_reason_flags()));
                set_state(EvseState::StoppingCharging);
                break;
            }

            if (config_context.charge_mode == ChargeMode::AC) {
                check_soft_over_current();
            }

            // A pause issued by the EV needs to be handled differently for the different charging modes

            // 1) BASIC AC charging: Nominal PWM needs be running, so the EV can actually resume charging when it wants
            // to

            // 2) HLC charging: [V2G3-M07-19] requires the EV to switch to state B, so we will end up here in this state
            //    [V2G3-M07-20] forces us to switch off PWM.
            //    This is also true for nominal PWM AC HLC charging, so an EV that does HLC AC and pauses can only
            //    resume in HLC mode and not in BASIC charging.

            if (shared_context.hlc_charging_active) {
                // This is for HLC charging (both AC and DC)

                // Some EVs resume a paused -20 session by reconnecting directly, without the B->C->B toggle
                // (bench-found with an MCS truck: SDP ~3 s after SessionStop(Pause)). Take it as the same request.
                const bool restarted_by_ev = std::exchange(internal_context.hlc_session_restarted_by_ev, false);
                if (bcb_toggle_detected() or restarted_by_ev) {
                    if (restarted_by_ev) {
                        session_log.evse(false, "EV reconnected after SessionStop: resuming the session");
                    }
                    // The EV restarts the session: clear the ended-session marker and a pending
                    // oscillator retain timer so PrepareCharging re-applies PWM again.
                    shared_context.hlc_charging_terminate_pause = HlcTerminatePause::Unknown;
                    internal_context.session_stop_pwm_off_deadline.reset();
                    // If the previous session ended with dlink_terminate the slac provider was reset
                    // and sits in Idle, where only enter_bcd starts matching again (the EV's own SLAC
                    // request is ignored there), and a B->C->B toggle raises none of the CP events that
                    // issue it. After a dlink_pause the provider is still Matched and ignores enter_bcd,
                    // so the call is harmless there - same as the ChargingPausedEVSE resume path below.
                    signal_slac_start();
                    // [V2G3-M07-27]: without a PLC link within T_conn_max_comm after the wake-up, E/F and a
                    // new matching (checked in PrepareCharging). Anchored at the first toggle pulse: the
                    // toggle only counts as complete up to TT_EVSE_VALD_TOGGLE after it, and that wait is
                    // part of the wake-up, not extra link budget.
                    internal_context.wakeup_link_deadline =
                        (restarted_by_ev ? std::chrono::steady_clock::now()
                                         : internal_context.hlc_ev_pause_start_of_bcb_sequence) +
                        T_CONN_MAX_COMM;
                    shared_context.current_state = EvseState::PrepareCharging;
                }

                // We come here by a state C->B transition but the ISO message may not have arrived yet,
                // so we wait here until we know wether it is Terminate or Pause. Until we leave PWM on (should not
                // be shut down before SessionStop.req)

                if (shared_context.hlc_charging_terminate_pause == HlcTerminatePause::Terminate or
                    shared_context.hlc_charging_terminate_pause == HlcTerminatePause::Pause) {
                    // By staying in ChargingPausedEV we allow the EV to restart a session no matter if Terminate
                    // or Pause was used.
                    // While the [V2G-DC-968] retain timer is armed the oscillator must stay on; the
                    // global retain check switches to X1 when it expires. Without an armed timer
                    // (stop signalled only via dlink_*) switch off immediately as before.
                    if (shared_context.pwm_running and not internal_context.session_stop_pwm_off_deadline.has_value()) {
                        cp_state_X1();
                    }
                }

            } else {
                // This is for BASIC charging only
                if (not power_available()) {
                    shared_context.current_state = EvseState::ChargingPausedEVSE;
                    break;
                }

                // The EV pause switched PWM off in StoppingCharging: stay in X1 for at least 3 s before PWM is
                // enabled again (IEC 61851-1 Table A.6 seq. 9.2 followed by 3.1).
                if (must_wait_in_x1_before_pwm()) {
                    break;
                }

                // update PWM if it has changed and 5 seconds have passed since last update
                update_pwm_max_every_5seconds_ampere(get_max_current_internal());
            }
            break;

        case EvseState::ChargingPausedEVSE:
            if (initialize_state) {
                // Basic Charging: just turn off PWM. An ISO 15118 session paused before charging ends on its own.
                if ((not shared_context.hlc_charging_active and not internal_context.hlc_paused_before_charging) or
                    not shared_context.flag_transaction_active) {
                    cp_state_X1();
                }
                internal_context.last_charging_paused_evse_reasons = {};
            }

            if (not shared_context.flag_transaction_active or not shared_context.flag_authorized or
                not shared_context.flag_ev_plugged_in or shared_context.flag_disable_requested) {
                session_log.evse(false, fmt::format("Stop in ChargingPausedEVSE: {}", stop_reason_flags()));
                set_state(EvseState::StoppingCharging);
                break;
            }

            if (config_context.state_F_after_fault_ms > 0 and not shared_context.hlc_charging_active) {
                // First time we see that a fatal error became active, signal F for a short time.
                // Only use in basic charging mode.
                if (entered_fatal_error_state()) {
                    cp_state_F();
                }

                if (internal_context.cp_state_F_active and
                    time_in_fatal_error_state_ms() > config_context.state_F_after_fault_ms) {
                    cp_state_X1();
                }
            }

            // This allows us to retry a session after a fault in cable check
            error_handling->clear_cable_check_fault();

            // A resumed transaction waits for its random delay before energy transfer starts again (e.g. OCPP 2.1
            // E17.FR.18)
            if (internal_context.resumed_session_pause_ends.has_value() and
                std::chrono::steady_clock::now() >= internal_context.resumed_session_pause_ends.value()) {
                internal_context.resumed_session_pause_ends.reset();
                // other pauses, e.g. one requested during the delay, stay
                set_evse_pause_reason(EvsePauseReason::RandomDelay, false);
                session_log.evse(false, "Random delay of the resumed session is over");
            }

            retry_after_over_current();

            {
                types::evse_manager::ChargingPausedEVSEReasons r;
                if (stop_charging_on_fatal_error_internal()) {
                    r.reasons.push_back(types::evse_manager::PauseChargingEVSEReasonEnum::Error);
                }

                if (not power_available()) {
                    r.reasons.push_back(types::evse_manager::PauseChargingEVSEReasonEnum::NoEnergy);
                }

                if (shared_context.flag_paused_by_evse) {
                    r.reasons.push_back(types::evse_manager::PauseChargingEVSEReasonEnum::UserPause);
                }

                if (r.reasons.size() == 0) {
                    if (shared_context.hlc_charging_active and
                        shared_context.hlc_charging_terminate_pause != HlcTerminatePause::Unknown) {
                        if (evse_pause_resumable()) {
                            // Pause initiated by us (user pause, no energy, error) and lifted again: resume in
                            // PrepareCharging, which re-enables the 5% PWM so the EV starts a new session.
                            session_log.evse(false, "Resume EVSE-initiated HLC pause");
                            resume_evse_pause_marker();
                            shared_context.current_state = EvseState::PrepareCharging;
                            break;
                        }
                        // The HLC session already ended with a SessionStop: this is not an EVSE
                        // pause to resume from. Park in ChargingPausedEV (no SLAC restart, no PWM
                        // re-enable); the EV comes back via BCB toggle or unplug.
                        shared_context.current_state = EvseState::ChargingPausedEV;
                        break;
                    }
                    // Basic charging switched PWM off when the pause started: stay in X1 for at least 3 s before
                    // PWM is enabled again (IEC 61851-1 Table A.6 seq. 9.2 followed by 3.1).
                    if (must_wait_in_x1_before_pwm()) {
                        break;
                    }
                    // resume charging
                    if (std::exchange(internal_context.over_current_retry_uncounted, false)) {
                        internal_context.over_current_retries++;
                    }
                    if (shared_context.hlc_charging_terminate_pause != HlcTerminatePause::Pause) {
                        signal_slac_start(); // wake up SLAC as well
                    }
                    shared_context.current_state = EvseState::PrepareCharging;
                } else {
                    if (internal_context.last_charging_paused_evse_reasons not_eq r) {
                        signal_charging_paused_evse_event(r);
                        internal_context.last_charging_paused_evse_reasons = r;
                    }
                }
            }
            break;

            /*
            Stopping Charging:
            - stops an ongoing charging session actively from EVSE side if it is still ongoing
            - switch to this state to stop charging gracefully
            - DC/AC ISO: Sends a stop request via ISO first.
            - DC/AC ISO: Sends a pause request via ISO first if the user paused the session.
            - BC: Disables PWM, except when the EV paused (state B) and the session continues in ChargingPausedEV
            - After that trigger to stop the charging, it waits for the EV to go to state B (it tracks if the relays
            open up).
            - If they don't after a timeout, it performs a hard stop (open relays, stop DC power supplies)
            - after charging is stopped, it switches to PausedEVSE/PausedEV or Finished depending on whether it may
            restart or not (only a short transitional state)
            */
        case EvseState::StoppingCharging:
            if (initialize_state) {
                shared_context.hlc_dc_renegotiation = false;
                bcb_toggle_reset();
                shared_context.legacy_wakeup_done = false;

                signal_simple_event(types::evse_manager::SessionEventEnum::StoppingCharging);
                // A scheduled -20 pause that has gone out to the EV is an EVSE pause even if the user resumed since.
                const bool evse_pause = shared_context.flag_paused_by_evse or internal_context.d20_pause_confirmed;
                const bool d20_pause_already_notified = internal_context.d20_pause_confirmed;
                internal_context.d20_pause_requested = false;
                internal_context.d20_pause_confirmed = false;
                internal_context.stopping_for_evse_pause = evse_pause;
                internal_context.stopping_charging_timeout_ms = STOPPING_CHARGING_TIMEOUT_MS;
                internal_context.d20_pause_ramp_start.reset();
                internal_context.d20_pause_notified = false;

                if (shared_context.hlc_charging_active) {
                    if (shared_context.hlc_d20_active and evse_pause and shared_context.hlc_d20_dynamic_mode) {
                        // [V2G20-2115]: in dynamic control mode the SECC sets the power and may only ask for a pause
                        // at 0 kW. Ramp the output down first; the pause is requested below once no current flows.
                        internal_context.d20_pause_ramp_start = std::chrono::steady_clock::now();
                        internal_context.stopping_charging_timeout_ms = D20_PAUSE_RAMP_TIMEOUT_MS;
                        session_log.evse(false, "ISO 15118-20 pause in dynamic control mode: ramping to 0 A first");
                    } else if (shared_context.hlc_d20_active and evse_pause) {
                        // Request pause via ISO protocol, EV is expected to stop the charging process. From Charging in
                        // scheduled control mode it was requested there and has already been notified.
                        if (not d20_pause_already_notified) {
                            signal_hlc_pause_charging();
                        }
                        internal_context.d20_pause_notified = true;
                        internal_context.stopping_charging_timeout_ms = STOPPING_CHARGING_D20_PAUSE_TIMEOUT_MS;
                    } else {
                        // Request stop via ISO protocol, EV is expected to shut down session
                        signal_hlc_stop_charging();
                    }
                }
            }

            // Basic charging: a pause by the EV keeps the nominal PWM so the EV can resume from ChargingPausedEV.
            // Switching to X1 and back would wake up an EV that went to state B because it is full.
            if (not shared_context.hlc_charging_active and (initialize_state or shared_context.pwm_running) and
                (stop_ends_session() or stop_is_evse_pause())) {
                cp_state_X1();
            }

            if (internal_context.d20_pause_ramp_start.has_value() and not internal_context.d20_pause_notified and
                std::fabs(dc_present_current_A.load()) < D20_PAUSE_ZERO_CURRENT_A) {
                session_log.evse(false, "Output at 0 A: requesting the ISO 15118-20 pause");
                signal_hlc_pause_charging();
                internal_context.d20_pause_notified = true;
                // The EV gets the full NotificationMaxDelay from now on.
                internal_context.stopping_charging_timeout_ms =
                    static_cast<int>(time_in_current_state) + STOPPING_CHARGING_D20_PAUSE_TIMEOUT_MS;
            }

            // Now the EV is informed and we need to wait until the relays open or a timeout occurs.
            if (time_in_current_state > internal_context.stopping_charging_timeout_ms) {
                EVLOG_warning << "StoppingCharging: EV did not stop within timeout, forcing hard stop.";
                // Perform hard stop
                signal_dc_supply_off();
                bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);
            }

            // Relays still closed? Wait here.
            if (not shared_context.contactor_open) {
                break;
            }

            // Those are fatal, so we can not recover without replugging.
            if (stop_ends_session()) {
                set_state(EvseState::Finished);
                break;
            }

            // Charging is stopped now, move on to paused state.
            if (stop_is_evse_pause()) {
                // Paused was initiated by EVSE, continue to PausedEVSE
                shared_context.hlc_session_paused_by_evse = shared_context.hlc_charging_active;
                set_state(EvseState::ChargingPausedEVSE);
                break;
            } else {
                // If the reason was not the EVSE, go to paused by EV
                set_state(EvseState::ChargingPausedEV);
            }
            break;

        // Final state that may only wait for unplug, but does not allow session restart.
        // Cleans the session up.
        case EvseState::Finished:

            if (initialize_state) {
                // Everything should already be off, just do it here again as a backup.
                if (config_context.charge_mode == ChargeMode::DC) {
                    signal_dc_supply_off();
                }
                bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);
            }

            // Transaction may already be stopped when it was cancelled earlier. In that case, do not send a
            // second transactionFinished event. The stop waits while welding detection holds the powermeter
            // (see set_transaction_stop_hold), except when the session ends anyway.
            if (shared_context.flag_transaction_active and
                (not transaction_stop_held() or not shared_context.flag_ev_plugged_in or
                 shared_context.flag_disable_requested)) {
                stop_transaction();
            }

            // If unplugged or a disable is pending, end the session.
            // When disabled, do not wait for unplug. cp_state_F (set in the Disabled
            // state handler) is signaled to the EV.
            if (not shared_context.flag_ev_plugged_in or shared_context.flag_disable_requested) {
                stop_session();
                set_state(shared_context.flag_disable_requested ? EvseState::Disabled : EvseState::Idle);
            }
            break;
        }

        if (mainloop_runs > max_mainloop_runs) {
            EVLOG_warning << "Charger main loop exceeded maximum number of runs, last_state "
                          << evse_state_to_string(internal_context.last_state_detect_state_change)
                          << " current_state: " << evse_state_to_string(shared_context.current_state);
        }
    } while (internal_context.last_state_detect_state_change not_eq shared_context.current_state);

    // Kept after the pause was requested: the output has to stay at 0 A until the EV has paused.
    const bool dc_pause_ramp_active = shared_context.current_state == EvseState::StoppingCharging and
                                      internal_context.d20_pause_ramp_start.has_value();
    dc_pause_ramp_start = dc_pause_ramp_active ? internal_context.d20_pause_ramp_start.value() : NO_DC_PAUSE_RAMP;
}

void Charger::process_event(CPEvent cp_event) {
    switch (cp_event) {
    case CPEvent::CarPluggedIn:
    case CPEvent::CarRequestedPower:
    case CPEvent::CarRequestedStopPower:
    case CPEvent::CarUnplugged:
    case CPEvent::BCDtoEF:
    case CPEvent::BCDtoE:
    case CPEvent::EFtoBCD:
        session_log.car(false, fmt::format("Event {}", cpevent_to_string(cp_event)));
        break;
    default:
        session_log.evse(false, fmt::format("Event {}", cpevent_to_string(cp_event)));
        break;
    }

    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_process_event);

    // The event's plain facts (EV unplugged, contactor open or closed, EV stopped requesting power) go in
    // before the state machine runs, so no pass acts on a world that is already gone. Bench-found on an MCS
    // unplug out of ChargingPausedEVSE: a pass on the stale flags saw the EV still plugged in and the pause
    // reasons just cleared, resumed into PrepareCharging and restarted the data link for a car that had
    // left, spending the whole C_conn_retry budget on an empty wire.
    process_cp_events_independent(cp_event);

    run_state_machine();

    // Process all events that depend on the current state
    process_cp_events_state(cp_event);

    run_state_machine();
}

void Charger::process_cp_events_state(CPEvent cp_event) {
    if (cp_event == CPEvent::CarRequestedPower) {
        internal_context.car_requested_power_at = std::chrono::steady_clock::now();
    }

    switch (shared_context.current_state) {

    case EvseState::Idle:
        if (cp_event == CPEvent::CarPluggedIn) {
            stopwatch.reset();
            stopwatch.mark_phase("ConnSetup");
            shared_context.current_state = EvseState::WaitingForAuthentication;
            shared_context.flag_ev_plugged_in = true;
        }
        break;

    case EvseState::WaitingForAuthentication:
        if (cp_event == CPEvent::CarRequestedPower) {
            shared_context.iec_allow_close_contactor = true;
        } else if (cp_event == CPEvent::CarRequestedStopPower) {
            shared_context.iec_allow_close_contactor = false;
        }
        break;

    case EvseState::PrepareCharging:
        if (cp_event == CPEvent::CarRequestedPower) {
            shared_context.iec_allow_close_contactor = true;
        } else if (cp_event == CPEvent::CarRequestedStopPower) {
            shared_context.iec_allow_close_contactor = false;
            shared_context.hlc_session_paused_by_evse = false;
            signal_dc_supply_off();
            // CC.3.6 t806: the EV signals its open disconnection device with C->B and continues with
            // ChargeParameterDiscovery, so the session stays in PrepareCharging.
            if (not shared_context.hlc_dc_renegotiation and not slac_matching_in_progress()) {
                shared_context.current_state = EvseState::ChargingPausedEVSE;
            }
        }
        break;

    case EvseState::Charging:
        if (cp_event == CPEvent::CarRequestedStopPower) {
            shared_context.iec_allow_close_contactor = false;
        } else if (cp_event == CPEvent::BCDtoE) {
            shared_context.iec_allow_close_contactor = false;
        }
        break;

    case EvseState::ChargingPausedEV:
        if (cp_event == CPEvent::CarRequestedPower) {
            shared_context.iec_allow_close_contactor = true;
            // For BASIC charging we can simply switch back to Charging
            if (config_context.charge_mode == ChargeMode::AC and not shared_context.hlc_charging_active) {
                shared_context.current_state = EvseState::PrepareCharging;
            } else if (not shared_context.pwm_running) {
                bcb_toggle_detect_start_pulse();
            }
        }

        if (cp_event == CPEvent::CarRequestedStopPower and not shared_context.pwm_running and
            shared_context.hlc_charging_active) {
            bcb_toggle_detect_stop_pulse();
        }
        break;

    case EvseState::StoppingCharging:
        // Allow session restart from EV after SessionStop.terminate with BCB toggle
        if (shared_context.hlc_charging_active and not shared_context.pwm_running) {
            if (cp_event == CPEvent::CarRequestedPower) {
                bcb_toggle_detect_start_pulse();
            } else if (cp_event == CPEvent::CarRequestedStopPower) {
                bcb_toggle_detect_stop_pulse();
            }
        }
        break;

    default:
        break;
    }
}

void Charger::process_cp_events_independent(CPEvent cp_event) {
    switch (cp_event) {
    case CPEvent::CarRequestedStopPower:
        shared_context.iec_allow_close_contactor = false;
        break;
    case CPEvent::CarUnplugged:
        shared_context.flag_ev_plugged_in = false;
        // Not in clear_errors_on_unplug(): that also runs when raising this error re-initializes Idle, e.g. for a
        // captive cable locked without an EV plugged in.
        error_handling->clear_connector_lock_confirmation_timeout_error();
        break;
    case CPEvent::PowerOff:
        shared_context.contactor_open = true;
        break;
    case CPEvent::PowerOn:
        shared_context.contactor_open = false;
        break;
    default:
        break;
    }
}

void Charger::update_pwm_max_every_5seconds_ampere(float ampere) {
    float duty_cycle = ampere_to_duty_cycle(ampere);
    if (duty_cycle not_eq internal_context.update_pwm_last_duty_cycle) {
        auto now = std::chrono::steady_clock::now();
        auto time_since_last_update =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - internal_context.last_pwm_update).count();
        if (time_since_last_update >= IEC_PWM_MAX_UPDATE_INTERVAL) {
            update_pwm_now(duty_cycle);
            internal_context.pwm_set_last_ampere = ampere;
        }
    }
}

void Charger::update_pwm_now(float duty_cycle) {
    if (duty_cycle >= 1.) {
        cp_state_X1();
        return;
    }
    if (duty_cycle <= 0.) {
        cp_state_F();
        return;
    }
    auto start = std::chrono::steady_clock::now();
    internal_context.update_pwm_last_duty_cycle = duty_cycle;
    shared_context.pwm_running = true;

    session_log.evse(
        false,
        fmt::format(
            "Set PWM On ({:.1f}%) took {} ms", duty_cycle * 100.,
            (std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)).count()));
    internal_context.last_pwm_update = std::chrono::steady_clock::now();
    internal_context.cp_state_F_active = false;
    bsp->set_pwm(duty_cycle);
}

void Charger::update_pwm_now_if_changed(float duty_cycle) {
    if (internal_context.update_pwm_last_duty_cycle not_eq duty_cycle) {
        update_pwm_now(duty_cycle);
    }
}

void Charger::update_pwm_now_if_changed_ampere(float ampere) {
    float duty_cycle = ampere_to_duty_cycle(ampere);
    if (internal_context.update_pwm_last_duty_cycle not_eq duty_cycle) {
        update_pwm_now(duty_cycle);
        internal_context.pwm_set_last_ampere = ampere;
    }
}

bool Charger::pwm_signal_off() const {
    return not shared_context.pwm_running or internal_context.update_pwm_last_duty_cycle >= 1.;
}

// Remember when a running PWM is switched off. Repeated X1 while already off keeps the original time.
void Charger::note_pwm_switched_off() {
    if (not pwm_signal_off()) {
        internal_context.pwm_switched_off_at = std::chrono::steady_clock::now();
        internal_context.min_x1_wait_logged = false;
    }
}

// IEC 61851-1:2017 Table A.6 sequence 9.2: the EVSE may switch PWM off at any time, but when it enables PWM again
// (sequence 3.1) it shall have stayed in X1 for at least 3 s. Returns true while PWM must stay off.
bool Charger::must_wait_in_x1_before_pwm() {
    if (not pwm_signal_off() or not internal_context.pwm_switched_off_at.has_value()) {
        return false;
    }
    const auto in_x1_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - internal_context.pwm_switched_off_at.value())
                              .count();
    if (in_x1_ms >= IEC_MIN_X1_BEFORE_PWM_MS) {
        return false;
    }
    if (not internal_context.min_x1_wait_logged) {
        internal_context.min_x1_wait_logged = true;
        session_log.evse(false, fmt::format("Stay in X1 for another {} ms before enabling PWM again (IEC 61851-1 "
                                            "Table A.6 seq. 9.2)",
                                            IEC_MIN_X1_BEFORE_PWM_MS - in_x1_ms));
    }
    return true;
}

bool Charger::stop_ends_session() const {
    return not shared_context.flag_transaction_active or not shared_context.flag_ev_plugged_in or
           not shared_context.flag_authorized or shared_context.flag_disable_requested;
}

// A pause the user lifted while it was still being stopped is still an EVSE pause: ChargingPausedEVSE resumes it,
// ChargingPausedEV would wait for the EV.
bool Charger::stop_is_evse_pause() {
    return not power_available() or shared_context.flag_paused_by_evse or internal_context.stopping_for_evse_pause or
           stop_charging_on_fatal_error_internal();
}

void Charger::cp_state_X1() {
    note_pwm_switched_off();
    session_log.evse(false, "Set PWM Off");
    shared_context.pwm_running = false;
    internal_context.update_pwm_last_duty_cycle = 1.;
    internal_context.pwm_set_last_ampere = 0.;
    internal_context.cp_state_F_active = false;
    bsp->set_cp_state_X1();
}

void Charger::cp_state_F() {
    // PWM is off in state F as well: time spent here counts towards the minimum time in X1
    note_pwm_switched_off();
    session_log.evse(false, "Set PWM F");
    shared_context.pwm_running = false;
    internal_context.update_pwm_last_duty_cycle = 0.;
    internal_context.pwm_set_last_ampere = 0.;
    internal_context.cp_state_F_active = true;
    bsp->set_cp_state_F();
}

void Charger::cp_state_E() {
    // PWM is off in state E as well: time spent here counts towards the minimum time in X1
    note_pwm_switched_off();
    if (!supports_cp_state_E) {
        EVLOG_warning << "CP state E requested but not supported by hardware. Falling back to CP state X1.";
        cp_state_X1();
        return;
    }

    session_log.evse(false, "Set CP state E");
    shared_context.pwm_running = false;
    internal_context.update_pwm_last_duty_cycle = 0.;
    internal_context.pwm_set_last_ampere = 0.;
    internal_context.cp_state_F_active = false;
    bsp->set_cp_state_E();
}

void Charger::apply_configured_reinit_method() {
    if (shared_context.reinit_config.state_transition == "CPStateE") {
        cp_state_E();
    } else if (shared_context.reinit_config.state_transition == "CPStateX1") {
        cp_state_X1();
    } else {
        cp_state_F();
    }
}

void Charger::set_supports_cp_state_E(bool value) {
    supports_cp_state_E = value;
    if (!value and config_context.switch_3ph1ph_cp_state == "E") {
        EVLOG_warning << "Phase switch CP state E configured but BSP does not support CP state E.";
    }
    if (!value and config_context.reinit_method == "CPStateE") {
        EVLOG_warning << "Reinit method CPStateE configured but BSP does not support CP state E.";
    }
}

void Charger::run() {
    // spawn new thread and return
    main_thread_handle = std::thread(&Charger::main_thread, this);
}

float Charger::ampere_to_duty_cycle(float ampere) {
    float duty_cycle = 0;

    // calculate max current
    if (ampere < 5.9) {
        // Invalid argument, switch to error
        duty_cycle = 1.0;
    } else if (ampere <= 6.1) {
        duty_cycle = 0.1;
    } else if (ampere < 52.5) {
        if (ampere > 51.)
            ampere = 51; // Weird gap in norm: 51A .. 52.5A has no defined PWM.
        duty_cycle = ampere / 0.6 / 100.;
    } else if (ampere <= 80) {
        duty_cycle = ((ampere / 2.5) + 64) / 100.;
    } else if (ampere <= 80.1) {
        duty_cycle = 0.97;
    } else {
        // Invalid argument, switch to error
        duty_cycle = 1.0;
    }

    return duty_cycle;
}

bool Charger::set_max_current(float c, std::chrono::time_point<std::chrono::steady_clock> validUntil) {
    float c_abs{std::fabs(c)};

    // is it still valid?
    if (validUntil > std::chrono::steady_clock::now()) {
        {
            Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_set_max_current);
            shared_context.max_current = c_abs;
            shared_context.max_current_valid_until = validUntil;
        }
        // now after max_current is updated with c_abs we can update c_abs with the internal max current which
        // considers the cable limit as well
        c_abs = get_max_current_internal();
        bsp->set_overcurrent_limit(c_abs);
        // the max_current is internally an absolute value. The sign of c is now used to signal
        // if it is charging (c>0) or discharging (c<0)
        signal_max_current(c < 0.0f ? -c_abs : c_abs);
        return true;
    }

    return false;
}

// set pausing flag, it will be picked up by the state machine.
bool Charger::pause_charging() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_pause_charging);
    if (shared_context.flag_transaction_active) {
        set_evse_pause_reason(EvsePauseReason::External, true);
        store->set_paused_externally(true);
        return true;
    }
    return false;
}

bool Charger::prepare_resume_after_reset(bool allow_energy_transfer) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_prepare_resume_after_reset);
    if (not shared_context.flag_transaction_active) {
        if (not internal_context.pending_resume.has_value()) {
            return true;
        }
        // still waiting for its EV, but open for the CSMS
        if (not store->mark_resume_after_reset(not allow_energy_transfer)) {
            EVLOG_warning << "Transaction with UUID " << internal_context.pending_resume->session_uuid
                          << " cannot be kept for resumption after the reset: it is not stored";
            return false;
        }
        // pending_resume keeps describing the restart it waits for; the mark is for the coming one
        internal_context.reset_prepared = true;
        EVLOG_info << "Keeping transaction with UUID " << internal_context.pending_resume->session_uuid
                   << " for resumption after the reset";
        return true;
    }
    // e.g. stopped by OCPP for the same reset; the caller waits for it to end instead
    if (shared_context.flag_externally_cancelled) {
        EVLOG_info << "Transaction with UUID " << shared_context.session_uuid
                   << " is being stopped and is not kept for resumption after the reset";
        return false;
    }
    if (not store->mark_resume_after_reset(not allow_energy_transfer)) {
        EVLOG_warning << "Transaction with UUID " << shared_context.session_uuid
                      << " cannot be kept for resumption after the reset: it is not stored";
        return false;
    }
    internal_context.reset_prepared = true;
    set_evse_pause_reason(EvsePauseReason::Reset, true);
    EVLOG_info << "Keeping transaction with UUID " << shared_context.session_uuid << " for resumption after the reset";
    return true;
}

void Charger::cancel_resume_after_reset() {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_cancel_resume_after_reset);
    if (not internal_context.reset_prepared) {
        return;
    }
    internal_context.reset_prepared = false;
    store->clear_resume_after_reset();
    // pauses for other reasons stay
    set_evse_pause_reason(EvsePauseReason::Reset, false);
    // a transaction still waiting for its EV after an earlier reset keeps that reset's mark
    if (internal_context.pending_resume.has_value() and internal_context.pending_resume->resume_after_reset) {
        store->mark_resume_after_reset(internal_context.pending_resume->energy_transfer_paused);
    }
    const auto& session_uuid = shared_context.flag_transaction_active or not internal_context.pending_resume.has_value()
                                   ? shared_context.session_uuid
                                   : internal_context.pending_resume->session_uuid;
    EVLOG_info << "The reset did not take place, transaction with UUID " << session_uuid << " continues";
}

bool Charger::resume_charging() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_resume_charging);
    if (shared_context.flag_transaction_active) {
        // A random delay runs out on its own (e.g. OCPP 2.1 E17.FR.18 spreads the restart of many stations), and energy
        // transfer stays paused until a coming reset is called off
        set_evse_pause_reason(EvsePauseReason::External, false);
        store->set_paused_externally(false);
        set_evse_pause_reason(EvsePauseReason::EnergyTransferNotAllowed, false);
        set_evse_pause_reason(EvsePauseReason::EvNotIdentified, false);
        return true;
    }
    return false;
}

bool Charger::has_evse_pause_reason(EvsePauseReason reason) const {
    return shared_context.evse_pause_reasons.test(static_cast<std::size_t>(reason));
}

void Charger::set_evse_pause_reason(EvsePauseReason reason, bool active) {
    shared_context.evse_pause_reasons.set(static_cast<std::size_t>(reason), active);
    shared_context.flag_paused_by_evse = shared_context.evse_pause_reasons.any();
}

void Charger::clear_evse_pause_reasons() {
    shared_context.evse_pause_reasons.reset();
    shared_context.flag_paused_by_evse = false;
}

void Charger::set_transaction_resumption_policy(const ResumptionPolicy& policy) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_set_transaction_resumption_policy);
    store->set_resumption_policy(policy);
    if (internal_context.pending_resume.has_value()) {
        apply_resumption_policy(internal_context.pending_resume.value(), policy);
    }
}

// The HLC session was ended by the EV because the EVSE paused it, and the user pause has been lifted.
bool Charger::evse_pause_resumable() const {
    return shared_context.hlc_session_paused_by_evse and not shared_context.flag_paused_by_evse;
}

void Charger::resume_evse_pause_marker() {
    // After dlink_terminate (-2/DIN) the slac provider was reset and needs enter_bcd to match again. After a
    // dlink_pause (-20) it is still Matched and SLAC is not restarted.
    if (shared_context.hlc_charging_terminate_pause != HlcTerminatePause::Pause) {
        signal_slac_start();
    }
    shared_context.hlc_charging_terminate_pause = HlcTerminatePause::Unknown;
    // A pending [V2G-DC-968] retain timer from the pause SessionStopRes would switch the new 5% PWM off again.
    internal_context.session_stop_pwm_off_deadline.reset();
}

// Cancel transaction/charging from external EvseManager interface (e.g. via OCPP)
bool Charger::cancel_transaction(const types::evse_manager::StopTransactionRequest& request) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_cancel_transaction);

    EVLOG_info << "Received external request to stop transaction with reason "
               << types::evse_manager::stop_transaction_reason_to_string(request.reason);

    if (shared_context.flag_transaction_active) {

        if (shared_context.hlc_charging_active) {

            if (request.reason == types::evse_manager::StopTransactionReason::EmergencyStop) {
                signal_hlc_error(types::iso15118::EvseError::Error_EmergencyShutdown);
            } else if (request.reason == types::evse_manager::StopTransactionReason::PowerLoss) {
                signal_hlc_error(types::iso15118::EvseError::Error_UtilityInterruptEvent);
            }
        }

        shared_context.flag_externally_cancelled = true;
        shared_context.flag_authorized = false;
        shared_context.authorized_pnc = false;
        shared_context.last_stop_transaction_reason = request.reason;
        shared_context.stop_transaction_id_token = request.id_tag;
        store->set_stop_requested(request.reason);
        return true;
    }

    if (shared_context.session_active and shared_context.current_state == EvseState::WaitingForAuthentication) {
        // No transaction has started yet, we are still stuck in the auth loop. Escape it the same
        // way deauthorize_internal() does on a plug-in timeout, so the HLC stack (if any) gives up
        // instead of retrying the authorization loop forever.
        shared_context.flag_externally_cancelled = true;
        shared_context.last_stop_transaction_reason = request.reason;
        shared_context.stop_transaction_id_token = request.id_tag;
        signal_hlc_plug_in_timeout();
        return true;
    }

    EVLOG_info << "Ignored request to stop transaction, no transaction active";
    return false;
}

void Charger::start_session(bool authfirst) {
    shared_context.session_active = true;
    shared_context.dlink_established = false;
    shared_context.flag_authorized = false;
    shared_context.authorized_pnc = false;
    shared_context.flag_externally_cancelled = false;
    shared_context.session_uuid = utils::generate_session_id(config_context.session_id_type);
    std::optional<types::authorization::ProvidedIdToken> provided_id_token;
    if (authfirst) {
        shared_context.last_start_session_reason = types::evse_manager::StartSessionReason::Authorized;
        provided_id_token = shared_context.id_token;
    } else {
        shared_context.last_start_session_reason = types::evse_manager::StartSessionReason::EVConnected;
    }
    signal_session_started_event(shared_context.last_start_session_reason, provided_id_token);
}

void Charger::stop_session() {
    shared_context.session_active = false;
    shared_context.flag_authorized = false;
    shared_context.authorized_pnc = false;
    shared_context.flag_externally_cancelled = false;
    clear_evse_pause_reasons();
    internal_context.reset_prepared = false;
    internal_context.resumed_session_pause_ends.reset();
    signal_simple_event(types::evse_manager::SessionEventEnum::SessionFinished);
    shared_context.session_uuid.clear();
}

types::powermeter::TransactionReq Charger::meter_transaction_request() const {
    types::powermeter::TransactionReq req;
    req.evse_id = evse_id;
    req.transaction_id = shared_context.session_uuid;
    req.identification_status =
        types::powermeter::OCMFUserIdentificationStatus::ASSIGNED; // currently user is always assigned
    req.identification_flags = {};                                 // TODO: Collect IF. Not all known in EVerest
    req.identification_type = utils::convert_to_ocmf_identification_type(shared_context.id_token.id_token.type);
    req.identification_level = std::nullopt; // TODO: Not yet known to EVerest
    req.identification_data = shared_context.id_token.id_token.value;
    if (!shared_context.validation_result.tariff_messages.empty()) {
        // TODO: Use proper langauge and format if multiple messages part of personal_messages
        req.tariff_text = shared_context.validation_result.tariff_messages.at(0).content;
    }
    return req;
}

types::powermeter::TransactionReq Charger::resumed_meter_transaction_request() const {
    types::powermeter::TransactionReq req;
    req.evse_id = evse_id;
    req.transaction_id = shared_context.session_uuid;
    // Only a hash of the token is stored, so the record can't name the user. OCMF: IS false with IL and IT NONE.
    req.identification_status = types::powermeter::OCMFUserIdentificationStatus::NOT_ASSIGNED;
    req.identification_flags = {};
    req.identification_type = types::powermeter::OCMFIdentificationType::NONE;
    req.identification_level = types::powermeter::OCMFIdentificationLevel::NONE;
    return req;
}

bool Charger::start_transaction() {
    shared_context.stop_transaction_id_token.reset();
    shared_context.last_stop_transaction_reason.reset();
    shared_context.start_signed_meter_value.reset();
    shared_context.stop_signed_meter_value.reset();

    const auto req = meter_transaction_request();
    for (const auto& meter : r_powermeter_billing) {
        const auto response = meter->call_start_transaction(req);
        // If we want to start the session but the meter fail, we stop the charging since
        // we can't bill the customer.
        if (response.status == types::powermeter::TransactionRequestStatus::UNEXPECTED_ERROR) {
            EVLOG_error << "Failed to start a transaction on the power meter " << response.error.value_or("");
            if (true == config_context.fail_on_powermeter_errors) {
                error_handling->raise_powermeter_transaction_start_failed_error(
                    "Failed to start transaction on the power meter");
                return false;
            }
        } else if (response.status == types::powermeter::TransactionRequestStatus::OK) {
            shared_context.start_signed_meter_value = response.signed_meter_value;
            break;
        }
    }

    StoredTransaction stored;
    stored.session_uuid = shared_context.session_uuid;
    stored.id_token = to_stored_id_token(shared_context.id_token);
    stored.transaction_started_at = Everest::Date::to_rfc3339(date::utc_clock::now());
    if (internal_context.session_evcc_id.has_value()) {
        stored.evcc_id_hash = evcc_id_match_hash(internal_context.session_evcc_id.value());
    }
    store->store_transaction(stored);
    signal_transaction_started_event(shared_context.id_token);
    shared_context.flag_transaction_active = true;
    return true;
}

void Charger::stop_transaction() {
    shared_context.flag_transaction_active = false;

    if (!shared_context.last_stop_transaction_reason.has_value()) {
        // if the stop transaction reason was already set (e.g. by cancel_transaction), we keep it, else we know it is
        // EVDisconnected
        shared_context.last_stop_transaction_reason = types::evse_manager::StopTransactionReason::EVDisconnected;
    }

    for (const auto& meter : r_powermeter_billing) {
        const auto response = meter->call_stop_transaction(shared_context.session_uuid);
        // If we fail to stop the transaction, we ignore since there is no
        // path to recovery. Its also not clear what to do
        if (response.status == types::powermeter::TransactionRequestStatus::UNEXPECTED_ERROR) {
            EVLOG_error << "Failed to stop a transaction on the power meter " << response.error.value_or("");
            break;
        } else if (response.status == types::powermeter::TransactionRequestStatus::OK) {
            // Only update the start_signed_meter_value if we did not already store one on transaction start
            if (!shared_context.start_signed_meter_value.has_value()) {
                shared_context.start_signed_meter_value = response.start_signed_meter_value;
            }
            shared_context.stop_signed_meter_value = response.signed_meter_value;
            break;
        }
    }

    store->clear_session();
    wait_for_record_cleared();

    signal_simple_event(types::evse_manager::SessionEventEnum::ChargingFinished);
    signal_transaction_finished_event(shared_context.last_stop_transaction_reason.value(),
                                      shared_context.stop_transaction_id_token);
}

void Charger::cleanup_transactions_on_startup(types::evse_manager::StopTransactionReason reason) {
    // See if we have an open transaction in persistent storage
    const auto stored = store->get_transaction();
    if (stored.has_value() and not stored->session_uuid.empty()) {
        EVLOG_info << "Cleaning up transaction with UUID " << stored->session_uuid << " on start up";
        store->clear_session();
        finish_unresumed_transaction({stored.value(), stored->stop_requested.value_or(reason)});
        return;
    }
    stop_other_meter_transactions();
}

void Charger::wait_for_record_cleared() {
    // Consumers end the transaction on TransactionFinished. A record still in storage would resume it after a power
    // cut.
    if (not store->flush(RECORD_CLEAR_TIMEOUT)) {
        EVLOG_warning << "The record of the finished transaction is not removed from storage yet; after a power cut "
                         "it may be resumed";
    }
}

void Charger::finish_unresumed_transaction(const UnresumedTransaction& unresumed) {
    const auto& session_uuid = unresumed.transaction.session_uuid;
    wait_for_record_cleared();
    std::optional<types::units_signed::SignedMeterValue> start_signed_meter_value;
    std::optional<types::units_signed::SignedMeterValue> stop_signed_meter_value;
    if (unresumed.closed_meter_transaction.has_value()) {
        start_signed_meter_value = unresumed.closed_meter_transaction->start_signed_meter_value;
        stop_signed_meter_value = unresumed.closed_meter_transaction->signed_meter_value;
    } else {
        // Try to close nicely with the ID we remember and trigger a transaction finished event on success
        for (const auto& meter : r_powermeter_billing) {
            const auto response = meter->call_stop_transaction(session_uuid);
            // If we fail to stop the transaction, it was probably just not active anymore
            if (response.status == types::powermeter::TransactionRequestStatus::UNEXPECTED_ERROR) {
                EVLOG_warning << "Failed to stop a transaction on the power meter " << response.error.value_or("");
                break;
            } else if (response.status == types::powermeter::TransactionRequestStatus::OK) {
                // Fill in OCMF from the recovered transaction
                start_signed_meter_value = response.start_signed_meter_value;
                stop_signed_meter_value = response.signed_meter_value;
                break;
            }
        }
    }

    {
        Everest::scoped_lock_timeout lock(state_machine_mutex,
                                          Everest::MutexDescription::Charger_finish_unresumed_transaction);
        // Consumers read the session ID and the signed meter values of the finished transaction from the charger.
        // A session started meanwhile gets its own back afterwards.
        const auto own_session_uuid = std::exchange(shared_context.session_uuid, session_uuid);
        const auto own_start_signed_meter_value =
            std::exchange(shared_context.start_signed_meter_value, start_signed_meter_value);
        const auto own_stop_signed_meter_value =
            std::exchange(shared_context.stop_signed_meter_value, stop_signed_meter_value);
        internal_context.finishing_unresumed_transaction = true;
        // No energy flowed after the last-alive time, so the transaction ended then
        internal_context.unresumed_transaction_end_time = unresumed.transaction.last_alive;
        signal_transaction_finished_event(unresumed.reason, std::nullopt);
        internal_context.finishing_unresumed_transaction = false;
        internal_context.unresumed_transaction_end_time.reset();
        internal_context.awaiting_unresumed_finish = false;
        shared_context.session_uuid = own_session_uuid;
        shared_context.start_signed_meter_value = own_start_signed_meter_value;
        shared_context.stop_signed_meter_value = own_stop_signed_meter_value;
    }

    stop_other_meter_transactions();
}

void Charger::stop_other_meter_transactions() {
    // Now we did what we could to clean up, so if there are still transactions going on in the power meter close them
    // anyway. In this case we cannot generate a transaction finished event for OCPP et al since we cannot match it to
    // our transaction anymore.
    EVLOG_info << "Cleaning up any other transaction on start up";
    for (const auto& meter : r_powermeter_billing) {
        meter->call_stop_transaction("");
    }
}

void Charger::prepare_resume(const StoredTransaction& transaction, std::chrono::milliseconds ev_detect_timeout,
                             types::evse_manager::StopTransactionReason unresumed_reason) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_prepare_resume);
    internal_context.pending_resume_stop_reason = unresumed_reason;
    // Re-stamp the record so that a further restart before the EV is detected is judged by this run.
    store->store_transaction(transaction);
    if (transaction.resume_after_reset) {
        // OCPP 2.1 B13.FR.23 also applies after a further restart
        store->mark_resume_after_reset(transaction.energy_transfer_paused);
    }
    internal_context.pending_resume = transaction;
    // a policy set before this call applies as well
    if (const auto policy = store->get_resumption_policy(); policy.has_value()) {
        apply_resumption_policy(internal_context.pending_resume.value(), policy.value());
    }
    internal_context.pending_resume_timeout = ev_detect_timeout;
    internal_context.pending_resume_deadline.reset();
    EVLOG_info << "Waiting up to " << ev_detect_timeout.count() << " ms for the EV to resume transaction with UUID "
               << transaction.session_uuid;
}

void Charger::end_pending_resume(types::evse_manager::StopTransactionReason reason,
                                 std::optional<InterruptedMeterTransaction> closed_meter_transaction) {
    internal_context.unresumed_to_finish =
        UnresumedTransaction{internal_context.pending_resume.value(), reason, std::move(closed_meter_transaction)};
    internal_context.pending_resume.reset();
    internal_context.pending_resume_deadline.reset();
    internal_context.reset_prepared = false;
    internal_context.awaiting_unresumed_finish = true;
    internal_context.start_session_after_unresumed = true;
    // before the new session can start a transaction that stores its own record
    store->clear_session();
}

std::optional<Charger::UnresumedTransaction> Charger::take_unresumed_transaction() {
    return std::exchange(internal_context.unresumed_to_finish, std::nullopt);
}

bool Charger::restart_meter_transaction(const std::string& session_uuid, InterruptedMeterTransaction& interrupted) {
    // A calibrated meter record can't span a power loss, and some meters close it themselves then (OCMF reading reason
    // P). The record of the interrupted part is closed if it is still open, and a new one starts under the same ID
    // before energy can flow.
    for (const auto& meter : r_powermeter_billing) {
        const auto response = meter->call_stop_transaction(session_uuid);
        if (response.status == types::powermeter::TransactionRequestStatus::OK) {
            interrupted.start_signed_meter_value = response.start_signed_meter_value;
            interrupted.signed_meter_value = response.signed_meter_value;
            break;
        }
        if (response.status == types::powermeter::TransactionRequestStatus::UNEXPECTED_ERROR) {
            EVLOG_warning << "Failed to stop the meter transaction of the interrupted part of transaction "
                          << session_uuid << ": " << response.error.value_or("");
            break;
        }
    }
    const auto req = resumed_meter_transaction_request();
    for (const auto& meter : r_powermeter_billing) {
        const auto response = meter->call_start_transaction(req);
        if (response.status == types::powermeter::TransactionRequestStatus::UNEXPECTED_ERROR) {
            EVLOG_error << "Failed to start a meter transaction for the resumed transaction " << session_uuid << ": "
                        << response.error.value_or("");
            if (config_context.fail_on_powermeter_errors) {
                error_handling->raise_powermeter_transaction_start_failed_error(
                    "Failed to start transaction on the power meter");
                return false;
            }
        } else if (response.status == types::powermeter::TransactionRequestStatus::OK) {
            break;
        }
    }
    return true;
}

void Charger::set_evcc_id(const std::string& evcc_id) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_set_evcc_id);
    internal_context.session_evcc_id = evcc_id;
    if (shared_context.flag_transaction_active) {
        // e.g. authorized before the ISO 15118 session started
        store->set_evcc_id_hash(evcc_id_match_hash(evcc_id));
    }
}

bool Charger::identify_ev_to_resume(std::chrono::time_point<std::chrono::steady_clock> now) {
    if (not internal_context.pending_resume.has_value() or not internal_context.identifying_ev_to_resume) {
        return false;
    }
    const auto& transaction = internal_context.pending_resume.value();
    if (internal_context.session_evcc_id.has_value()) {
        internal_context.identifying_ev_to_resume = false;
        internal_context.resume_identification_deadline.reset();
        if (evcc_id_match_hash(internal_context.session_evcc_id.value()) == transaction.evcc_id_hash) {
            EVLOG_info << "The EV is identified by its EVCCID as the EV of transaction " << transaction.session_uuid;
            resume_session(true);
            return false;
        }
        // A different EV: the transaction ends, the EV gets a session with its own authorization
        EVLOG_info << "A different EV is plugged in, ending transaction " << transaction.session_uuid
                   << " instead of resuming it";
        session_log.evse(false, "Different EV plugged in, not resuming transaction " + transaction.session_uuid);
        end_pending_resume(types::evse_manager::StopTransactionReason::Other);
        return true;
    }
    if (not internal_context.resume_identification_deadline.has_value() or
        now < internal_context.resume_identification_deadline.value()) {
        return true;
    }
    internal_context.identifying_ev_to_resume = false;
    internal_context.resume_identification_deadline.reset();
    EVLOG_info << "The EV did not report its EVCCID in time, it can't be identified as the EV of transaction "
               << transaction.session_uuid;
    resume_session(false);
    return false;
}

void Charger::resume_session(bool ev_identified) {
    const auto transaction = internal_context.pending_resume.value();

    shared_context.session_uuid = transaction.session_uuid;
    shared_context.id_token = to_resumed_id_token(transaction.id_token.value_or(StoredIdToken{}));
    shared_context.validation_result = {};
    InterruptedMeterTransaction interrupted;
    if (not restart_meter_transaction(transaction.session_uuid, interrupted)) {
        // no energy that can't be billed
        EVLOG_info << "Ending transaction with UUID " << transaction.session_uuid
                   << " instead of resuming it: the power meter can't start a meter transaction";
        session_log.evse(false, "Power meter failed, not resuming transaction " + transaction.session_uuid);
        shared_context.session_uuid.clear();
        shared_context.id_token = {};
        end_pending_resume(types::evse_manager::StopTransactionReason::Other, interrupted);
        return;
    }
    internal_context.pending_resume.reset();
    internal_context.pending_resume_deadline.reset();

    shared_context.session_active = true;
    shared_context.dlink_established = false;
    shared_context.flag_externally_cancelled = false;
    shared_context.last_start_session_reason = types::evse_manager::StartSessionReason::EVConnected;
    shared_context.validation_result.authorization_status = types::authorization::AuthorizationStatus::Accepted;
    // The new ISO 15118 session offers external payment only, so a Plug and Charge transaction continues as EIM.
    shared_context.authorized_pnc = false;
    shared_context.stop_transaction_id_token.reset();
    shared_context.last_stop_transaction_reason.reset();
    // the power meter reports the start OCMF of the resumed part with the stop
    shared_context.start_signed_meter_value.reset();
    shared_context.stop_signed_meter_value.reset();
    shared_context.flag_transaction_active = true;

    const auto resume_unidentified_ev = config_context.resume_unidentified_ev;
    clear_evse_pause_reasons();
    std::string pause_info;
    if (transaction.paused_externally) {
        // e.g. OCPP 2.1 E17.FR.11: the transaction continues in the state it was interrupted in
        set_evse_pause_reason(EvsePauseReason::External, true);
        pause_info = ", paused by the EVSE as before the interruption";
    }
    if (resumes_paused(transaction)) {
        set_evse_pause_reason(EvsePauseReason::EnergyTransferNotAllowed, true);
        pause_info = ", paused by the EVSE";
    } else if (resumes_paused(transaction, ev_identified, resume_unidentified_ev)) {
        set_evse_pause_reason(EvsePauseReason::EvNotIdentified, true);
        pause_info = ", paused by the EVSE because the EV can't be identified";
    }
    const auto random_delay_range = resume_random_delay_range(transaction, ev_identified, resume_unidentified_ev);
    if (random_delay_range.count() > 0) {
        const auto delay = draw_random_delay(random_delay_range);
        if (delay.count() > 0) {
            set_evse_pause_reason(EvsePauseReason::RandomDelay, true);
            internal_context.resumed_session_pause_ends = std::chrono::steady_clock::now() + delay;
            pause_info = fmt::format(", energy transfer after a random delay of {} s", delay.count());
        }
    }
    if (internal_context.reset_prepared) {
        // a reset is coming: energy transfer stays paused, the pause of this resumption applies if it is called off
        set_evse_pause_reason(EvsePauseReason::Reset, true);
        pause_info = ", paused by the EVSE for a coming reset";
    } else {
        // the mark of a reset applies to the restart after it only
        store->clear_resume_after_reset();
    }

    EVLOG_info << "Resuming transaction with UUID " << transaction.session_uuid << pause_info;
    session_log.evse(false, "Resuming transaction " + transaction.session_uuid + pause_info);
    signal_transaction_resumed_event(transaction, shared_context.flag_paused_by_evse, interrupted);
    signal_simple_event(types::evse_manager::SessionEventEnum::Authorized);
    shared_context.flag_authorized = true;
}

void Charger::arm_resume_deadline(std::chrono::time_point<std::chrono::steady_clock> now) {
    if (internal_context.pending_resume.has_value() and not internal_context.pending_resume_deadline.has_value()) {
        internal_context.pending_resume_deadline = now + internal_context.pending_resume_timeout;
    }
}

std::optional<Charger::UnresumedTransaction>
Charger::check_resume_deadline(std::chrono::time_point<std::chrono::steady_clock> now) {
    if (not internal_context.pending_resume.has_value() or not internal_context.pending_resume_deadline.has_value() or
        now < internal_context.pending_resume_deadline.value()) {
        return std::nullopt;
    }
    // A plug-in already reported is turned into the resumed session by the next state machine run.
    const bool resume_imminent =
        shared_context.flag_ev_plugged_in and (shared_context.current_state == EvseState::Idle or
                                               shared_context.current_state == EvseState::WaitingForAuthentication);
    if (resume_imminent) {
        return std::nullopt;
    }
    EVLOG_info << "No EV detected to resume transaction with UUID " << internal_context.pending_resume->session_uuid;
    // After a reset with resumption the transaction ends as if the EV left during the reset (OCPP 2.1 E17.FR.17)
    const auto reason = internal_context.pending_resume->resume_after_reset
                            ? types::evse_manager::StopTransactionReason::EVDisconnected
                            : internal_context.pending_resume_stop_reason;
    UnresumedTransaction unresumed{std::move(internal_context.pending_resume.value()), reason};
    internal_context.pending_resume.reset();
    internal_context.pending_resume_deadline.reset();
    internal_context.reset_prepared = false;
    // before a plug-in can start a new transaction that stores its own record
    store->clear_session();
    return unresumed;
}

bool Charger::update_last_alive(std::chrono::time_point<std::chrono::steady_clock> now) {
    const auto interval = config_context.resume_transaction_alive_interval;
    if (interval.count() <= 0 or not shared_context.flag_transaction_active) {
        internal_context.last_alive_written.reset();
        return false;
    }
    if (not internal_context.last_alive_written.has_value()) {
        internal_context.last_alive_written = now;
        return false;
    }
    if (now - internal_context.last_alive_written.value() >= interval) {
        internal_context.last_alive_written = now;
        return true;
    }
    return false;
}

std::optional<types::units_signed::SignedMeterValue> Charger::get_stop_signed_meter_value() {
    // This is used only inside of the state machine, so we do not need to lock here.
    return shared_context.stop_signed_meter_value;
}

std::optional<types::units_signed::SignedMeterValue> Charger::get_start_signed_meter_value() {
    // This is used only inside of the state machine, so we do not need to lock here.
    return shared_context.start_signed_meter_value;
}

bool Charger::switch_three_phases_while_charging(bool n) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_switch_three_phases_while_charging);

    if (shared_context.hlc_charging_active) {
        return false;
    }

    if (shared_context.current_state == EvseState::Charging) {
        // In charging state, we need to go via a helper state for the delay
        shared_context.switch_3ph1ph_threephase = n;
        shared_context.switch_3ph1ph_threephase_ongoing = true;
        internal_context.switching_phases_return_state = EvseState::PrepareCharging;
        shared_context.current_state = EvseState::SwitchPhases;
    } else if (shared_context.current_state == EvseState::SwitchPhases) {
        shared_context.switch_3ph1ph_threephase = n;
    } else {
        // In all other states we can tell the bsp directly.
        bsp->switch_three_phases_while_charging(n);
    }
    return true;
}

bool Charger::start_reinit() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_start_reinit);

    if (shared_context.current_state == EvseState::Disabled or shared_context.current_state == EvseState::Idle) {
        EVLOG_warning << "Rejecting reinit request: no EV plugged in or connector disabled";
        return false;
    }

    if (config_context.reinit_method == "CPStateE" and !supports_cp_state_E) {
        EVLOG_warning << "Reinit requested with CP state E but BSP does not support CP state E.";
        return false;
    }

    if (shared_context.reinit_running) {
        EVLOG_warning << "Skip reinit request. Reinit process already running";
        return false;
    }

    shared_context.reinit_config = ReinitConfiguration{config_context.reinit_method, config_context.reinit_duration_ms};
    shared_context.reinit_requested = true;
    EVLOG_info << fmt::format("Reinit requested (method: {}, duration: {} ms)",
                              shared_context.reinit_config.state_transition, shared_context.reinit_config.duration);
    return true;
}

void Charger::process_pending_reinit_request() {
    if (!shared_context.reinit_requested) {
        return;
    }

    if (shared_context.current_state == EvseState::Charging) {
        shared_context.current_state = EvseState::StoppingCharging;
    }

    if (shared_context.slac_matched) {
        if (!shared_context.reinit_running) {
            shared_context.reinit_running = true;
            signal_hlc_stop_charging();
        }
        return;
    }

    shared_context.reinit_requested = false;
    shared_context.reinit_running = true;
    // Replaces T_step_X1 without running its exit.
    internal_context.t_step_X1_until_unmatched = false;
    shared_context.current_state = EvseState::Reinit;
}

void Charger::setup(const SetupConfig& config) {
    // set up board support package
    bsp->setup(config.has_ventilation);

    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_setup);
    // cache our config variables
    config_context.charge_mode = config.charge_mode;
    ac_hlc_enabled_current_session = config_context.ac_hlc_enabled = config.ac_hlc_enabled;
    config_context.ac_hlc_use_5percent = config.ac_hlc_use_5percent;
    config_context.ac_enforce_hlc = config.ac_enforce_hlc;
    config_context.ac_limit_slac_init_retries = config.ac_limit_slac_init_retries;
    config_context.soft_over_current_timeout_ms = config.soft_over_current_timeout_ms;
    config_context.soft_over_current_stale_data_warning_ms = config.soft_over_current_stale_data_warning_ms;
    config_context.soft_over_current_max_retries = config.soft_over_current_max_retries;
    config_context.soft_over_current_retry_timeout_s = config.soft_over_current_retry_timeout_s;
    shared_context.ac_with_soc_timeout = config.ac_with_soc_timeout;
    shared_context.ac_with_soc_timer = 3600000;
    soft_over_current_tolerance_percent = config.soft_over_current_tolerance_percent;
    soft_over_current_measurement_noise_A = config.soft_over_current_measurement_noise_A;

    config_context.switch_3ph1ph_delay_s = config.switch_3ph1ph_delay_s;
    config_context.switch_3ph1ph_cp_state = config.switch_3ph1ph_cp_state;

    config_context.state_F_after_fault_ms = config.state_F_after_fault_ms;
    config_context.reinit_duration_ms = config.reinit_duration_ms;
    config_context.reinit_method = config.reinit_method;
    config_context.fail_on_powermeter_errors = config.fail_on_powermeter_errors;
    config_context.raise_mrec9 = config.raise_mrec9;
    config_context.sleep_before_enabling_pwm_hlc_mode_ms = config.sleep_before_enabling_pwm_hlc_mode_ms;
    config_context.session_id_type = config.session_id_type;
    config_context.hlc_charge_loop_without_energy_timeout_s = config.hlc_charge_loop_without_energy_timeout_s;
    connector_lock_confirmation.set_timeout(std::chrono::milliseconds(
        config.charge_mode == ChargeMode::AC ? config.connector_lock_confirmation_timeout_ms : 0));
    config_context.resume_transaction_alive_interval = std::chrono::seconds(config.resume_transaction_alive_interval_s);
    config_context.resume_identify_ev = config.resume_transaction_identify_ev;
    config_context.resume_ev_identification_timeout =
        std::chrono::milliseconds(config.resume_transaction_ev_identification_timeout_ms);
    config_context.resume_unidentified_ev = config.resume_transaction_unidentified_ev;

    if (config_context.charge_mode == ChargeMode::DC) {
        shared_context.hlc_charging_active = true;
    } else if (not config_context.ac_hlc_enabled) {
        shared_context.hlc_charging_active = false;
    }

    if (config_context.charge_mode == ChargeMode::AC and config_context.ac_hlc_enabled)
        EVLOG_info << "AC HLC mode enabled.";
}

Charger::EvseState Charger::get_current_state() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_get_current_state);
    return shared_context.current_state;
}

bool Charger::get_authorized_pnc() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_get_authorized_pnc);
    return (shared_context.flag_authorized and shared_context.authorized_pnc);
}

bool Charger::get_authorized_eim() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_get_authorized_eim);
    return (shared_context.flag_authorized and not shared_context.authorized_pnc);
}

void Charger::handle_connector_lock_confirmation() {
    switch (connector_lock_confirmation.poll()) {
    case ConnectorLockConfirmation::Event::None:
        return;
    case ConnectorLockConfirmation::Event::ConfirmedAfterTimeout:
        // Within a session the error clears on unplug; outside one, e.g. a captive cable locked without an EV
        // plugged in, nothing else would clear it.
        if (not shared_context.session_active) {
            error_handling->clear_connector_lock_confirmation_timeout_error();
        }
        return;
    case ConnectorLockConfirmation::Event::TimedOut:
        break;
    }

    session_log.evse(false, "Connector lock not confirmed within timeout");
    error_handling->raise_connector_lock_confirmation_timeout_error(
        fmt::format("Connector lock not confirmed within {} ms", connector_lock_confirmation.timeout().count()));

    // Not tied to WaitingForAuthentication: a data link error moves a waiting session through T_step_X1 and
    // T_step_EF before it returns there.
    const bool authorization_held_for_lock = shared_context.flag_ev_plugged_in and shared_context.flag_authorized and
                                             not shared_context.flag_transaction_active;
    if (not authorization_held_for_lock) {
        return;
    }
    // Dropping the authorization lets the lock open again (if it only locks when authorized). The session itself
    // ends through the raised error, which also terminates the data link of an ISO 15118 session, so stop_session()
    // is not called here.
    signal_simple_event(types::evse_manager::SessionEventEnum::Deauthorized);
    shared_context.flag_authorized = false;
    shared_context.authorized_pnc = false;
}

bool Charger::get_authorized_pnc_ready_for_hlc() {
    bool auth = false, ready = false;
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_get_authorized_pnc_ready_for_hlc);
    auth = (shared_context.flag_authorized and shared_context.authorized_pnc);
    ready = (shared_context.current_state == EvseState::ChargingPausedEV) or
            (shared_context.current_state == EvseState::ChargingPausedEVSE) or
            (shared_context.current_state == EvseState::Charging);
    return (auth and ready);
}

bool Charger::get_authorized_eim_ready_for_hlc() {
    bool auth = false, ready = false;
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_get_authorized_eim_ready_for_hlc);
    auth = (shared_context.flag_authorized and not shared_context.authorized_pnc);
    ready = (shared_context.current_state == EvseState::ChargingPausedEV) or
            (shared_context.current_state == EvseState::ChargingPausedEVSE) or
            (shared_context.current_state == EvseState::Charging);
    return (auth and ready);
}

std::string Charger::get_session_id() const {
    return shared_context.session_uuid;
}

bool Charger::is_finishing_unresumed_transaction() const {
    return internal_context.finishing_unresumed_transaction;
}

std::optional<std::string> Charger::get_unresumed_transaction_end_time() const {
    return internal_context.unresumed_transaction_end_time;
}

bool Charger::authorize(bool a, const types::authorization::ProvidedIdToken& token,
                        const types::authorization::ValidationResult& result) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_authorize);
    if (a) {
        if (shared_context.flag_externally_cancelled || shared_context.flag_disable_requested) {
            EVLOG_warning
                << "Received an authorization after the session was externally cancelled. Ignoring this authorization.";
            // Ignore (delayed) authorization responses after an external cancellation or while EVSE is disabled.
            // Without this guard, a delayed auth could restore flag_authorized and prevent the state machine
            // from routing to EvseState::Finished
            return false;
        }
        if ((internal_context.pending_resume.has_value() or internal_context.start_session_after_unresumed) and
            not shared_context.session_active) {
            EVLOG_warning << "Received an authorization while waiting for the EV of the transaction to resume. "
                             "Ignoring this authorization.";
            return false;
        }
        // First user interaction was auth? Then start session already here and not at plug in.
        // This is only plausible while the charger is idle: with no active session and the state
        // machine still winding down the previous one (Finished/StoppingCharging/T_step_*), the
        // authorization is a stale response belonging to that previous session. Accepting it would
        // arm flag_authorized into the next plug-in (skipping the 5% PWM phase on AC HLC).
        if (not shared_context.session_active and shared_context.current_state != EvseState::Idle) {
            EVLOG_warning << "Received an authorization with no active session while not in Idle "
                             "(state: "
                          << evse_state_to_string(shared_context.current_state)
                          << "). Ignoring this stale authorization.";
            return false;
        }
        shared_context.id_token = token;
        shared_context.validation_result = result;
        if (not shared_context.session_active) {
            start_session(true);
        }
        signal_simple_event(types::evse_manager::SessionEventEnum::Authorized);
        shared_context.flag_authorized = true;
        shared_context.authorized_pnc =
            token.authorization_type == types::authorization::AuthorizationType::PlugAndCharge;
    } else {
        if (shared_context.session_active) {
            stop_session();
        }
        shared_context.flag_authorized = false;
    }
    return true;
}

bool Charger::deauthorize() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_deauthorize);
    return deauthorize_internal();
}

bool Charger::deauthorize_internal() {
    if (shared_context.session_active) {
        signal_simple_event(types::evse_manager::SessionEventEnum::Deauthorized);
        auto s = shared_context.current_state;

        if (s == EvseState::Disabled or s == EvseState::Idle or s == EvseState::WaitingForAuthentication) {

            // We can safely remove auth as it is not in use right now
            if (not shared_context.flag_authorized) {
                signal_simple_event(types::evse_manager::SessionEventEnum::PluginTimeout);
                if (config_context.raise_mrec9) {
                    error_handling->raise_authorization_timeout_error("No authorization was provided within timeout.");
                }
                // this will inform HLC about the timeout to escape the Authorize loop and stop the session
                signal_hlc_plug_in_timeout();
                return false;
            }
            shared_context.flag_authorized = false;
            stop_session();
            return true;
        }
    }
    return false;
}

void Charger::enable_disable_initial_state_publish() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_disable);
    types::evse_manager::EnableDisableSource source{types::evse_manager::Enable_source::Unspecified,
                                                    types::evse_manager::Enable_state::Unassigned, 10000};

    // check the startup state and publish it
    if (shared_context.current_state == EvseState::Disabled) {
        signal_simple_event(types::evse_manager::SessionEventEnum::Disabled);
        source.enable_state = types::evse_manager::Enable_state::Disable;
    } else {
        signal_simple_event(types::evse_manager::SessionEventEnum::Enabled);
        source.enable_state = types::evse_manager::Enable_state::Enable;
    }

    // ensure the state is in the table
    enable_disable_source_table_update(source);
    active_enable_disable_source = source;
}

bool Charger::enable_disable(int connector_id, const types::evse_manager::EnableDisableSource& source) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_disable);

    EVLOG_info << "Received enable/disable request for connector " << connector_id << " with source "
               << enable_source_to_string(source.enable_source) << " and state "
               << enable_state_to_string(source.enable_state);

    const auto last = active_enable_disable_source;

    // add/update enable_disable_source_table with new source information
    enable_disable_source_table_update(source);

    // process the table to calculate the current state
    // updates/recalculates active_enable_disable_source
    const bool is_enabled = parse_enable_disable_source_table();

    // update state to Idle only when applied to non-zero connector ID
    // note Disable changes the state regardless of the connnector ID
    if (connector_id != 0) {
        shared_context.connector_enabled = is_enabled;
    }

    if (shared_context.current_state == EvseState::Disabled && shared_context.connector_enabled) {
        // When re-enabling, clear the disable flag and re-enable the BSP before
        // the state machine sees Idle for the first time.
        shared_context.flag_disable_requested = false;
        bsp->enable(true);
        shared_context.current_state = EvseState::Idle;
    }

    // check for state change
    // for this check Unassigned and Enabled are equivalent
    // previous   current    result
    // ========   =======    ======
    // Unassigned Unassigned false
    // Unassigned Enable     false
    // Unassigned Disable    true
    // Enable     Unassigned false
    // Enable     Enable     false
    // Enable     Disable    true
    // Disable    Unassigned true
    // Disable    Enable     true
    // Disable    Disable    false
    //
    // simplifies to:
    // (previous == Disable or current == Disable) and (previous != current)

    using namespace types::evse_manager;
    if ((active_enable_disable_source.enable_state == Enable_state::Disable ||
         last.enable_state == Enable_state::Disable) &&
        active_enable_disable_source.enable_state != last.enable_state) {
        // the state has changed so process events
        if (is_enabled) {
            signal_simple_event(types::evse_manager::SessionEventEnum::Enabled);
        } else {
            // Arm the state machine to tear down any active session and transition
            // to Disabled. Each active charging state (Charging, ChargingPausedEV/EVSE,
            // PrepareCharging) checks flag_disable_requested and routes to StoppingCharging
            // or Finished. The Idle state transitions directly to Disabled.
            // cp_state_F() and bsp->enable(false) are called from the Disabled state
            // handler to guarantee correct ordering.
            shared_context.flag_disable_requested = true;
            shared_context.last_stop_transaction_reason = StopTransactionReason::EVSEDisabled;
        }
        // Drive the state machine synchronously so callers see the resulting
        // state (Disabled / Idle) before enable_disable() returns.
        run_state_machine();
    }

    return is_enabled;
}

bool Charger::parse_enable_disable_source_table() {
    /* Decide if we are enabled or disabled from the current table.
     The logic is as follows:

     The source is an enum of the following source types :

        - Unspecified
        - LocalAPI
        - LocalKeyLock
        - ServiceTechnician
        - RemoteKeyLock
        - MobileApp
        - FirmwareUpdate
        - CSMS

    The state can be either "enable", "disable", or "unassigned".

    "enable" and "disable" enforce the state to be enable/disable, while unassigned means that the source does not care
    about the state and other sources may decide.

    Each call to this command will update an internal table that looks like this:
    void enable_disable_source_table_update(const types::evse_manager::EnableDisableSource& update);

    Evaluation will be done based on priorities. 0 is the highest priority, 10000 the lowest, so in this example the
    connector will be enabled regardless of what other sources say. Imagine LocalKeyLock sends a "unassigned, prio 0",
    the table will then look like this:

    | Source       | State         | Priority |
    | ------------ | ------------- | -------- |
    | Unspecified  | unassigned    |   10000  |
    | LocalAPI     | disable       |      42  |
    | LocalKeyLock | unassigned    |       0  |

    So now the connector will be disabled, because the second highest priority (42) sets it to disabled.

    If all sources are unassigned, the connector is enabled.
    If two sources have the same priority, "disabled" has priority over "enabled".
    */

    bool is_enabled = true; // By default, it is enabled.
    types::evse_manager::EnableDisableSource winning_source{types::evse_manager::Enable_source::Unspecified,
                                                            types::evse_manager::Enable_state::Unassigned, 10000};

    // Walk through table
    for (const auto& entry : enable_disable_source_table) {
        // Ignore unassigned entries
        if (entry.enable_state == types::evse_manager::Enable_state::Unassigned) {
            continue;
        }

        if (winning_source.enable_state == types::evse_manager::Enable_state::Unassigned) {
            // Use the first entry that is not Unassigned
            winning_source = entry;
            if (entry.enable_state == types::evse_manager::Enable_state::Disable) {
                is_enabled = false;
            } else {
                is_enabled = true;
            }
        } else if (entry.enable_priority == winning_source.enable_priority) {
            // At the same priority, disable has higher priority then enable
            if (entry.enable_state == types::evse_manager::Enable_state::Disable) {
                is_enabled = false;
                winning_source = entry;
            }

        } else if (entry.enable_priority < winning_source.enable_priority) {
            winning_source = entry;
            if (entry.enable_state == types::evse_manager::Enable_state::Disable) {
                is_enabled = false;
            } else {
                is_enabled = true;
            }
        }
    }

    active_enable_disable_source = winning_source;
    return is_enabled;
}

void Charger::enable_disable_source_table_update(const types::evse_manager::EnableDisableSource& source) {
    // already locked

    // add/update enable_disable_source_table with new source information
    const auto enable_source = source.enable_source;
    const auto fn = [enable_source](const auto& entry) { return entry.enable_source == enable_source; };
    if (auto it = std::find_if(enable_disable_source_table.begin(), enable_disable_source_table.end(), fn);
        it == enable_disable_source_table.end()) {
        // add to table
        enable_disable_source_table.push_back(source);
    } else {
        // update in table
        *it = source;
    }
}

std::string Charger::evse_state_to_string(EvseState s) {
    switch (s) {
    case EvseState::Disabled:
        return ("Disabled");
        break;
    case EvseState::Idle:
        return ("Idle");
        break;
    case EvseState::WaitingForAuthentication:
        return ("Wait for Auth");
        break;
    case EvseState::Charging:
        return ("Charging");
        break;
    case EvseState::ChargingPausedEV:
        return ("Car Paused");
        break;
    case EvseState::ChargingPausedEVSE:
        return ("EVSE Paused");
        break;
    case EvseState::Finished:
        return ("Finished");
        break;
    case EvseState::T_step_EF:
        return ("T_step_EF");
        break;
    case EvseState::T_step_X1:
        return ("T_step_X1");
        break;
    case EvseState::Reinit:
        return ("Reinit");
        break;
    case EvseState::PrepareCharging:
        return ("PrepareCharging");
        break;
    case EvseState::StoppingCharging:
        return ("StoppingCharging");
        break;
    case EvseState::SwitchPhases:
        return ("SwitchPhases");
        break;
    }
    return "Invalid";
}

float Charger::get_max_current_internal() {
    auto maxc = shared_context.max_current;
    const auto max_current_cable = shared_context.max_current_cable.value_or(0.0);

    if (connector_type == types::evse_board_support::Connector_type::IEC62196Type2Socket and
        max_current_cable < maxc and shared_context.current_state not_eq EvseState::Idle) {
        maxc = max_current_cable;
    }

    return maxc;
}

float Charger::get_max_current_signalled_to_ev_internal() {
    // For basic charging, the max current signalled to the EV may be different from the actual current limit
    // for up to 5 seconds as the PWM may only be updated every 5 seconds according to IEC61851-1.
    if (not shared_context.hlc_charging_active) {
        return internal_context.pwm_set_last_ampere;
    }
    return get_max_current_internal();
}

void Charger::set_current_drawn_by_vehicle(float l1, float l2, float l3) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_set_current_drawn_by_vehicle);
    shared_context.current_drawn_by_vehicle[0] = l1;
    shared_context.current_drawn_by_vehicle[1] = l2;
    shared_context.current_drawn_by_vehicle[2] = l3;
    shared_context.current_drawn_by_vehicle_last_update = std::chrono::steady_clock::now();
}

void Charger::check_soft_over_current() {

    // Allow some tolerance
    float limit = (get_max_current_signalled_to_ev_internal() + soft_over_current_measurement_noise_A) *
                  (1. + soft_over_current_tolerance_percent / 100.);

    const auto now = std::chrono::steady_clock::now();

    // Diagnose stale power meter data: values that have not been updated for a while indicate a
    // frozen meter or a broken communication link.
    // This is for debugging purposes only, the values are still used as-is.
    constexpr int64_t stale_data_warning_interval_ms = 5000;

    std::string stale_info;
    if (config_context.soft_over_current_stale_data_warning_ms > 0 and
        shared_context.current_drawn_by_vehicle_last_update.time_since_epoch().count() != 0) {
        const auto data_age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     now - shared_context.current_drawn_by_vehicle_last_update)
                                     .count();
        if (data_age_ms > config_context.soft_over_current_stale_data_warning_ms) {
            stale_info = fmt::format(" [power meter data may be stale: last update {}ms ago]", data_age_ms);
            if (std::chrono::duration_cast<std::chrono::milliseconds>(now -
                                                                      internal_context.last_stale_powermeter_warning)
                    .count() >= stale_data_warning_interval_ms) {
                internal_context.last_stale_powermeter_warning = now;
                EVLOG_warning << "Soft over current check:" << stale_info;
            }
        }
    }

    if (std::fabs(shared_context.current_drawn_by_vehicle[0]) > limit or
        std::fabs(shared_context.current_drawn_by_vehicle[1]) > limit or
        std::fabs(shared_context.current_drawn_by_vehicle[2]) > limit) {
        if (not internal_context.over_current) {
            internal_context.over_current = true;
            // timestamp when over current happend first
            internal_context.last_over_current_event = now;
            session_log.evse(false,
                             fmt::format("Soft overcurrent event (L1:{}, L2:{}, L3:{}, limit {}), starting timer.{}",
                                         shared_context.current_drawn_by_vehicle[0],
                                         shared_context.current_drawn_by_vehicle[1],
                                         shared_context.current_drawn_by_vehicle[2], limit, stale_info));
        }
    } else {
        internal_context.over_current = false;
    }
    auto time_since_over_current_started =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - internal_context.last_over_current_event).count();
    if (internal_context.over_current and
        time_since_over_current_started >= config_context.soft_over_current_timeout_ms) {
        auto errstr =
            fmt::format("Soft overcurrent event (L1:{}, L2:{}, L3:{}, limit {}) triggered{}",
                        shared_context.current_drawn_by_vehicle[0], shared_context.current_drawn_by_vehicle[1],
                        shared_context.current_drawn_by_vehicle[2], limit, stale_info);
        session_log.evse(false, errstr);
        // raise the OC error
        error_handling->raise_overcurrent_error(errstr);
        // In an HLC session the error is not retried and stays active until unplug
        if (not shared_context.hlc_charging_active) {
            internal_context.over_current_retry_pending = true;
        }
    }
}

void Charger::retry_after_over_current() {
    if (not internal_context.over_current_retry_pending) {
        return;
    }

    if (internal_context.over_current_retries >= config_context.soft_over_current_max_retries) {
        if (config_context.soft_over_current_max_retries > 0 and
            not internal_context.over_current_retries_exhausted_logged) {
            internal_context.over_current_retries_exhausted_logged = true;
            session_log.evse(false, fmt::format("Soft overcurrent: {} retries used up, charging stays suspended "
                                                "until the EV is unplugged",
                                                config_context.soft_over_current_max_retries));
        }
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (not internal_context.over_current_retry_deadline.has_value()) {
        internal_context.over_current_retry_deadline =
            now + std::chrono::seconds(config_context.soft_over_current_retry_timeout_s);
        session_log.evse(
            false, fmt::format("Soft overcurrent: retrying in {} s", config_context.soft_over_current_retry_timeout_s));
        return;
    }

    if (now < internal_context.over_current_retry_deadline.value()) {
        return;
    }

    // The error is cleared once per raise: the next clear needs a new error and gets its own timeout. The retry
    // counts once ChargingPausedEVSE resumes charging.
    internal_context.over_current_retry_deadline.reset();
    internal_context.over_current_retry_pending = false;
    internal_context.over_current_retry_uncounted = true;
    // A stale detection would raise the error again without the tolerated soft_over_current_timeout_ms
    internal_context.over_current = false;
    session_log.evse(false, fmt::format("Soft overcurrent: clearing the error for retry {} of {}",
                                        internal_context.over_current_retries + 1,
                                        config_context.soft_over_current_max_retries));
    error_handling->clear_overcurrent_error();
}

// returns whether power is actually available from EnergyManager
// i.e. max_current is in valid range
bool Charger::power_available() {
    const auto overrun = duration_cast<seconds>(steady_clock::now() - shared_context.max_current_valid_until).count();
    if (overrun > 0) {
        EVLOG_warning << "Power budget expired, falling back to 0. Last update: " << overrun << " seconds ago";
        if (shared_context.max_current > 0.) {
            shared_context.max_current = 0.;
            signal_max_current(shared_context.max_current);
        }
    }

    if (config_context.charge_mode == ChargeMode::AC) {
        return get_max_current_internal() > 5.9;
    } else {
        const auto evse_limit = shared_context.current_evse_max_limits;
        return evse_limit.evse_maximum_current_limit > 0 and evse_limit.evse_maximum_power_limit > 0;
    }
}

void Charger::request_error_sequence() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_request_error_sequence);
    request_error_sequence_internal();
}

void Charger::request_error_sequence_internal(ErrorSequenceCause cause) {
    if (shared_context.current_state == EvseState::WaitingForAuthentication or
        shared_context.current_state == EvseState::PrepareCharging) {
        const bool limit_retries =
            config_context.ac_limit_slac_init_retries and config_context.charge_mode == ChargeMode::AC;
        if (cause == ErrorSequenceCause::SlacErrorRoutine and limit_retries and not hlc_use_5percent_current_session and
            not shared_context.dlink_established) {
            // [V2G3-A09-13]: without 5 percent (nominal PWM or X1), no SLAC will be performed. Keep the PWM as it is.
            // This also holds after the last 5 percent retry ended in X1. A wake-up without a PLC link still gets
            // its E/F step whatever the duty cycle ([V2G3-M07-27]).
            session_log.evse(false, "No SLAC retry without 5 percent PWM");
            shared_context.dlink_established = false;
            return;
        }
        internal_context.t_step_EF_return_state = shared_context.current_state;
        internal_context.t_step_EF_return_ampere = 0.;
        if (limit_retries and internal_context.slac_retries >= C_SEQU_RETRY) {
            // [V2G3-M06-07], Figure 9 of ISO15118-3: after C_sequ_retry retries, the next timeout ends 5 percent for
            // the session: X1 while waiting for authorization, nominal PWM once authorized
            session_log.evse(false, fmt::format("Matching retried {} times, 5 percent stays off after T_step_EF",
                                                internal_context.slac_retries));
            internal_context.slac_retries_exhausted = true;
            hlc_use_5percent_current_session = false;
            internal_context.t_step_EF_return_pwm = 0.;
        } else if (hlc_use_5percent_current_session) {
            if (limit_retries) {
                internal_context.slac_retries++;
            }
            internal_context.t_step_EF_return_pwm = PWM_5_PERCENT;
        } else {
            internal_context.t_step_EF_return_pwm = 0.;
        }
        if (shared_context.dlink_established) {
            // A lost data link ([V2G3-M07-03]): X2 -> X1 -> E/F -> X1/X2 ([V2G3-M07-05], option A for a nominal
            // duty cycle [V2G3-M07-11]). T_step_X1 resets SLAC once X1 is applied.
            internal_context.t_step_X1_until_unmatched = true;
            shared_context.current_state = EvseState::T_step_X1;
        } else {
            // No data link was established, e.g. TT_EVSE_SLAC_init expired: E/F directly ([V2G3-M06-07]).
            shared_context.current_state = EvseState::T_step_EF;
            signal_slac_reset();
        }
    } else if (shared_context.dlink_established and config_context.charge_mode == ChargeMode::AC and
               not shared_context.hlc_charging_active and not hlc_use_5percent_current_session and
               (shared_context.current_state == EvseState::ChargingPausedEV or
                shared_context.current_state == EvseState::ChargingPausedEVSE)) {
        // A data link lost while basic charging at nominal PWM is paused: the same X1 -> E/F sequence
        // ([V2G3-M07-05]), then the pause goes on. With 5 percent the wake-up link watchdog covers the pause.
        internal_context.t_step_EF_return_state = shared_context.current_state;
        internal_context.t_step_EF_return_pwm = 0.;
        internal_context.t_step_EF_return_ampere = 0.;
        internal_context.t_step_X1_until_unmatched = true;
        shared_context.current_state = EvseState::T_step_X1;
    }
    // SLAC has given the link up whichever state the error routine met; the next one is a new matching failure.
    shared_context.dlink_established = false;
}

void Charger::set_dlink_ready(bool ready) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_set_dlink_ready);
    // Only the establishment is latched: D-LINK_READY(no link) arrives right before the error routine it triggers.
    if (ready) {
        shared_context.dlink_established = true;
    }
}

void Charger::set_matching_started(bool m) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_set_matching_started);
    shared_context.matching_started = m;
}

bool Charger::slac_matching_in_progress() const {
    return shared_context.matching_started and not shared_context.slac_matched;
}

bool Charger::state_c_may_be_validation_toggle() const {
    return slac_matching_in_progress() and
           std::chrono::steady_clock::now() - internal_context.car_requested_power_at < VALIDATION_TOGGLE_HOLD;
}

void Charger::set_slac_matched(bool matched) {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_set_matching_started);
    shared_context.slac_matched = matched;
    if (matched) {
        internal_context.slac_retries = 0;
    }
    shared_context.matching_started = matched or shared_context.matching_started;
}

void Charger::reset_dc_enforce_target_limits_timer() {
    last_dc_enforce_target_limits = std::chrono::steady_clock::now();
}

void Charger::request_dc_enforce_target_limits() {
    last_dc_enforce_target_limits = std::chrono::steady_clock::time_point{};
}

void Charger::notify_currentdemand_started() {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_notify_currentdemand_started);
    if (shared_context.current_state == EvseState::PrepareCharging) {
        shared_context.hlc_dc_renegotiation = false;
        shared_context.current_state = EvseState::Charging;
    }
}

void Charger::inform_new_evse_max_hlc_limits(const types::iso15118::DcEvseMaximumLimits& _currentEvseMaxLimits) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_inform_new_evse_max_hlc_limits);
    shared_context.current_evse_max_limits = _currentEvseMaxLimits;
}

types::iso15118::DcEvseMaximumLimits Charger::get_evse_max_hlc_limits() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_get_evse_max_hlc_limits);
    return shared_context.current_evse_max_limits;
}

void Charger::inform_new_evse_min_hlc_limits(const types::iso15118::DcEvseMinimumLimits& limits) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_inform_new_evse_min_hlc_limits);
    shared_context.current_evse_min_limits = limits;
}

types::iso15118::DcEvseMinimumLimits Charger::get_evse_min_hlc_limits() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_get_evse_min_hlc_limits);
    return shared_context.current_evse_min_limits;
}

// HLC stack signalled a pause request for the lower layers.
void Charger::dlink_pause() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_dlink_pause);
    if (shared_context.current_state == EvseState::Idle) {
        // Late teardown signal of an already-unplugged session (the D-LINK events trail the TCP
        // close): Idle has reset all session state -- do not re-arm hlc_charging_terminate_pause
        // into the next plug-in (it would park the fresh session in ChargingPausedEV without PWM).
        return;
    }
    shared_context.hlc_allow_close_contactor = false;
    if (not internal_context.session_stop_pwm_off_deadline.has_value()) {
        // [V2G-DC-968]: while the CP oscillator retain timer is armed the PWM must stay on -- the
        // -2/-20 TCP teardown can deliver this signal milliseconds after SessionStopRes, long
        // before the EV has left state C. Applying X1 here anyway opened S S3 under the EV's
        // still-closed S V3 on MCS (CE state EC, an EVSE-initiated emergency per Table CC.103)
        // and latched the EV's CC.114 C-exit fault on every clean session end. The global retain
        // check applies X1 when the timer expires.
        cp_state_X1();
    }
    shared_context.hlc_charging_terminate_pause = HlcTerminatePause::Pause;
}

// HLC requested end of charging session, so we can stop the 5% PWM
bool Charger::dlink_terminate() {
    {
        Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_dlink_terminate);
        shared_context.dlink_established = false;
        if (shared_context.current_state == EvseState::Idle) {
            // Late teardown signal of an already-unplugged session: see dlink_pause().
            return false;
        }

        // The HLC stack answers every data link loss with a terminate, taking it for a plug-out. On MCS the link
        // is also lost with the EV still mated (carrier drop, neighbour liveness), and terminating parks the
        // session in ChargingPausedEV until a replug. A session that ends for real always sends a SessionStopRes
        // first, so a terminate during setup without one, with the EV still plugged in, is a link loss: run the
        // restart routine as for a D-LINK_ERROR.
        const bool link_lost_during_setup =
            shared_context.current_state == EvseState::PrepareCharging and shared_context.flag_ev_plugged_in and
            shared_context.hlc_charging_terminate_pause == HlcTerminatePause::Unknown and
            not internal_context.session_stop_pwm_off_deadline.has_value();
        if (pnc_without_charging_loop()) {
            // The EV used PnC for the authorization only and ended the session with a SessionStop(Terminate): basic
            // charging with the authorization kept. Before the charging loop the EV may charge in basic charging mode
            // on a nominal duty cycle (ISO 15118-3 6.4).
            session_log.evse(false, "AC mode, HLC enabled, PnC authorized, SessionStop(Terminate) before the charging "
                                    "loop. Go through t_step_EF and disable 5 percent.");
            internal_context.session_stop_pwm_off_deadline.reset();
            shared_context.hlc_allow_close_contactor = false;
            hlc_use_5percent_current_session = false;
            internal_context.t_step_EF_return_state = EvseState::PrepareCharging;
            internal_context.t_step_EF_return_pwm = 0.;
            internal_context.t_step_EF_return_ampere = 0.;
            shared_context.current_state = EvseState::T_step_EF;
            return false;
        }
        if (not link_lost_during_setup) {
            shared_context.hlc_allow_close_contactor = false;
            if (not internal_context.session_stop_pwm_off_deadline.has_value()) {
                // Same retain-timer guard as dlink_pause() above.
                cp_state_X1();
            }
            shared_context.hlc_charging_terminate_pause = HlcTerminatePause::Terminate;
            return false;
        }
        session_log.evse(false, "D-LINK_TERMINATE during session setup without SessionStop: data link lost, "
                                "restarting as for D-LINK_ERROR");
    }
    dlink_error();
    return true;
}

// A positive SessionStopRes was sent: arm the X1 timer. The PWM stays on for V2G_SECC_CP_OSCILLATOR_RETAIN
// ([V2G-DC-968]), or MCS_TERMINATE_SS3_HOLD after a terminate on MCS (IEC 61851-23-3 Table CC.111 t109), and
// is then switched off by the state machine, independent of the EV's TCP close. dlink_terminate()/dlink_pause() follow
// later (after the TCP connection is gone) and apply a harmless second X1.
void Charger::notify_session_stop_res_sent(types::iso15118::SessionStopAction action) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_notify_session_stop_res_sent);
    if (shared_context.current_state == EvseState::Idle) {
        // Late signal of an already-unplugged session: see dlink_pause().
        return;
    }
    if (not shared_context.hlc_charging_active) {
        const bool session_setup = shared_context.current_state == EvseState::WaitingForAuthentication or
                                   shared_context.current_state == EvseState::PrepareCharging;
        if (action == types::iso15118::SessionStopAction::FailedTermination and hlc_use_5percent_current_session and
            session_setup) {
            // The communication setup failed before a V2G session was established. The D-LINK_ERROR that runs
            // the [V2G3-M07-05] sequence follows once the TCP close crossed the data link; its X1 starts here.
            cp_state_X1();
        }
        return;
    }
    shared_context.hlc_allow_close_contactor = false;
    if (action == types::iso15118::SessionStopAction::FailedTermination) {
        // [V2G-DC-942] The session ended with a FAILED_* response: switch the oscillator off
        // without any delay -- no retain time in the error case.
        shared_context.hlc_charging_terminate_pause = HlcTerminatePause::Terminate;
        cp_state_X1();
        return;
    }
    const bool pause = action == types::iso15118::SessionStopAction::Pause;
    shared_context.hlc_charging_terminate_pause = pause ? HlcTerminatePause::Pause : HlcTerminatePause::Terminate;
    const bool mcs_terminate = mcs_connector and not pause;
    const std::chrono::milliseconds hold = mcs_terminate ? MCS_TERMINATE_SS3_HOLD : V2G_SECC_CP_OSCILLATOR_RETAIN;
    internal_context.session_stop_pwm_off_requirement = mcs_terminate ? "IEC 61851-23-3 CC.111 t109" : "V2G-DC-968";
    internal_context.session_stop_pwm_off_deadline = std::chrono::steady_clock::now() + hold;
    session_log.evse(false,
                     fmt::format("X1 in {} ms [{}]", hold.count(), internal_context.session_stop_pwm_off_requirement));
}

void Charger::notify_hlc_session_started_by_ev() {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_notify_hlc_session_started_by_ev);
    // Only a session the EV ended itself is resumed this way; an EVSE pause resumes when its reason is gone.
    if (shared_context.current_state == EvseState::ChargingPausedEV and shared_context.hlc_charging_active and
        shared_context.hlc_charging_terminate_pause != HlcTerminatePause::Unknown) {
        internal_context.hlc_session_restarted_by_ev = true;
    }
}

bool Charger::pnc_without_charging_loop() const {
    return config_context.charge_mode == ChargeMode::AC and
           shared_context.current_state == EvseState::WaitingForAuthentication and shared_context.flag_authorized and
           shared_context.authorized_pnc and not shared_context.hlc_charging_active;
}

void Charger::dlink_error() {
    {
        Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_dlink_error);
        // HLC handled the lost link; a later SLAC error routine is a new matching failure ([V2G3-M06-07]).
        shared_context.dlink_established = false;

        if (shared_context.reinit_requested or shared_context.reinit_running) {
            EVLOG_debug << "Ignoring D-LINK_ERROR.req because reinit is active";
            return;
        }

        if (shared_context.current_state == EvseState::Idle) {
            // Late teardown signal of an already-unplugged session: see dlink_pause(). Running the
            // [V2G3-M07] X1/EF error sequence here would drive the CP against the next plug-in.
            return;
        }

        // The error path owns the CP sequence from here (t_step_X1/t_step_EF); a pending oscillator
        // retain X1 must not interleave with it.
        internal_context.session_stop_pwm_off_deadline.reset();

        shared_context.hlc_allow_close_contactor = false;
        hlc_failed = true;

        // If the session is being stopped for good (e.g. the transaction was stopped on request
        // during cable check) or is already over, the D-LINK_ERROR is a consequence of the HLC
        // session shutting down, not a communication error to recover from. Do not restart matching
        // in this case as the session can not continue anyway; stop PWM and power instead so the
        // StoppingCharging state can proceed to Finished once the contactors are open.
        const bool stopping_for_good = shared_context.current_state == EvseState::StoppingCharging and
                                       (not shared_context.flag_transaction_active or
                                        not shared_context.flag_authorized or shared_context.flag_disable_requested);
        if (stopping_for_good or shared_context.current_state == EvseState::Finished) {
            session_log.evse(false, "D-LINK_ERROR while the session is stopping or finished: not restarting matching");
            if (shared_context.pwm_running) {
                cp_state_X1();
            }

            if (config_context.charge_mode == ChargeMode::DC) {
                signal_dc_supply_off();
            }

            bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);
            return;
        }

        if (pnc_without_charging_loop()) {
            // The EV used PnC for the authorization only and the data link ended without a charging loop (TCP
            // closed, V2G_SECC_Sequence_Timeout): basic charging with the authorization kept. [V2G3-M07-05]:
            // X2 -> X1 -> E/F -> X2, [V2G3-M07-04]: X1 -> E/F -> X2, with nominal PWM afterwards.
            session_log.evse(false, "AC mode, HLC enabled, PnC authorized, but the data link ended before the "
                                    "charging loop. Go through t_step_X1 and t_step_EF and disable 5 percent.");
            hlc_use_5percent_current_session = false;
            internal_context.t_step_EF_return_state = EvseState::PrepareCharging;
            internal_context.t_step_EF_return_pwm = 0.;
            internal_context.t_step_EF_return_ampere = 0.;
            internal_context.t_step_X1_until_unmatched = true;
            shared_context.current_state = EvseState::T_step_X1;
            return;
        }

        if (config_context.charge_mode == ChargeMode::AC) {
            shared_context.hlc_charging_active = false;
        }

        if (hlc_use_5percent_current_session) {
            // 5 percent PWM: [V2G3-M07-05] X2 -> X1 -> E/F -> X1/X2. The oscillator goes off right away.
            cp_state_X1();

            const bool session_setup = shared_context.current_state == EvseState::WaitingForAuthentication or
                                       shared_context.current_state == EvseState::PrepareCharging;
            if (session_setup) {
                // Before the charging loop (the HLC session ended with a FAILED response, a sequence timeout or a
                // TCP close): the -3 sequence with its timers. T_step_X1 resets SLAC and holds X1 until the node
                // left the logical network ([V2G3-M07-06], TP_match_leave), T_step_EF applies E/F for at least
                // T_step_EF ([V2G3-M07-07], [V2G3-M07-08]) and returns to WaitingForAuthentication, which
                // re-decides the duty cycle with HLC failed for this session (nominal PWM once authorized).
                session_log.evse(false, "D-LINK_ERROR with 5 percent PWM: X1, E/F for T_step_EF, then X1/nominal");
                internal_context.t_step_EF_return_state = EvseState::WaitingForAuthentication;
                internal_context.t_step_EF_return_pwm = 0.;
                internal_context.t_step_EF_return_ampere = 0.;
                internal_context.t_step_X1_until_unmatched = true;
                shared_context.current_state = EvseState::T_step_X1;
                return;
            }
        }
    }

    // [V2G3-M07-10] Gives us two options for nominal PWM mode and HLC in case of error: We choose [V2G3-M07-12]
    // [V2G3-M07-12] (Don't interrupt basic AC charging just because an error in HLC happend) So we
    // don't do anything here, SLAC will be notified anyway to reset
    // [V2G3-M07-04]: With receiving a D-LINK_ERROR.request from HLE in X1 state, the EVSE's
    // communication node shall perform a state X1 to state E/F to state X1 or X2 transition.
    if (hlc_use_5percent_current_session) {
        // In the charging loop or while stopping: the reinit sequence stops the energy transfer first.
        start_reinit();
    }
}

void Charger::set_hlc_charging_active() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_set_hlc_charging_active);
    shared_context.hlc_charging_active = true;
}

void Charger::set_hlc_allow_close_contactor(bool on) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_set_hlc_allow_close_contactor);
    shared_context.hlc_allow_close_contactor = on;
}

void Charger::set_transaction_stop_hold(std::function<bool()> hold) {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_set_transaction_stop_hold);
    transaction_stop_hold = std::move(hold);
}

bool Charger::transaction_stop_held() const {
    return transaction_stop_hold and transaction_stop_hold();
}

void Charger::dc_open_contactor_request() {
    // PowerDelivery(stop): the EV asked for the contactors to open, and welding detection
    // (which follows immediately in DIN/-2/-20) measures against open contactors. The
    // permissive must be withdrawn BEFORE the EV opens its readiness switch (IEC 61851-23-3
    // Table CC.111: t103 before t105): an MCS board support treats a CE C-exit under a
    // standing permissive as an unintended loss of power-transfer readiness (CC.4.3) and
    // latches an emergency that only an unplug clears. The later C->B CP event still runs
    // the regular session-stop path in the IEC state machine; cable check re-enables the
    // hlc contactor permission on resume from pause.
    session_log.car(true, "DC HLC Open contactor");
    set_hlc_allow_close_contactor(false);
    bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);
}

void Charger::dc_renegotiation_started() {
    // PowerDelivery(Renegotiate), IEC 61851-23:2023 CC.3.6: side B is disabled (t803) and the session
    // restarts from ChargeParameterDiscovery with a new cable check (t809), which needs PrepareCharging.
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_dc_renegotiation_started);
    if (shared_context.current_state != EvseState::Charging) {
        return;
    }
    session_log.car(true, "DC HLC renegotiation");
    shared_context.hlc_dc_renegotiation = true;
    shared_context.hlc_allow_close_contactor = false;
    bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);
    shared_context.current_state = EvseState::PrepareCharging;
}

std::optional<types::evse_manager::StopTransactionReason> Charger::get_last_stop_transaction_reason() {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_get_last_stop_transaction);
    return shared_context.last_stop_transaction_reason;
}

void Charger::set_hlc_d20_active(bool dynamic_control_mode) {
    shared_context.hlc_d20_active = true;
    shared_context.hlc_d20_dynamic_mode = dynamic_control_mode;
}

void Charger::notify_hlc_pause_notified() {
    Everest::scoped_lock_timeout lock(state_machine_mutex,
                                      Everest::MutexDescription::Charger_notify_hlc_pause_notified);
    if (internal_context.d20_pause_requested) {
        internal_context.d20_pause_confirmed = true;
    }
}

void Charger::update_dc_present_current(float current_A) {
    dc_present_current_A = current_A;
}

std::optional<std::chrono::steady_clock::time_point> Charger::get_dc_pause_ramp_start() {
    // Lock-free: called from signal_dc_enforce_target_limits, which the state machine emits with its mutex held.
    const auto ramp_start = dc_pause_ramp_start.load();
    if (ramp_start == NO_DC_PAUSE_RAMP) {
        return std::nullopt;
    }
    return ramp_start;
}

// this resets the BCB sequence (which may contain 1-3 toggle pulses)
void Charger::bcb_toggle_reset() {
    internal_context.hlc_ev_pause_bcb_count = 0;
    internal_context.hlc_bcb_sequence_started = false;
}

// call this B->C transitions
void Charger::bcb_toggle_detect_start_pulse() {
    // For HLC charging, PWM already off: This is probably a BCB Toggle to wake us up from sleep mode.
    // Remember start of BCB toggle.
    internal_context.hlc_ev_pause_start_of_bcb = std::chrono::steady_clock::now();
    if (internal_context.hlc_ev_pause_bcb_count == 0) {
        // remember sequence start
        internal_context.hlc_ev_pause_start_of_bcb_sequence = std::chrono::steady_clock::now();
        internal_context.hlc_bcb_sequence_started = true;
    }
}

// call this on C->B transitions
void Charger::bcb_toggle_detect_stop_pulse() {
    if (not internal_context.hlc_bcb_sequence_started) {
        return;
    }

    // This is probably and end of BCB toggle, verify it was not too long or too short
    auto pulse_length = std::chrono::steady_clock::now() - internal_context.hlc_ev_pause_start_of_bcb;

    if (pulse_length > TP_EV_VALD_STATE_DURATION_MIN and pulse_length < TP_EV_VALD_STATE_DURATION_MAX) {
        internal_context.hlc_ev_pause_bcb_count++;

        session_log.car(false, fmt::format("BCB toggle ({} ms), #{} in sequence",
                                           std::chrono::duration_cast<std::chrono::milliseconds>(pulse_length).count(),
                                           internal_context.hlc_ev_pause_bcb_count));

    } else {
        internal_context.hlc_ev_pause_bcb_count = 0;
        EVLOG_warning << "BCB toggle with invalid duration detected: "
                      << std::chrono::duration_cast<std::chrono::milliseconds>(pulse_length).count();
    }
}

// Query if a BCB sequence (of 1-3 pulses) was detected and is finished. If that is true, PWM can be enabled again
// etc
bool Charger::bcb_toggle_detected() {
    auto sequence_length = std::chrono::steady_clock::now() - internal_context.hlc_ev_pause_start_of_bcb_sequence;
    if (internal_context.hlc_bcb_sequence_started and
        (sequence_length > TT_EVSE_VALD_TOGGLE or internal_context.hlc_ev_pause_bcb_count >= 3)) {
        // no need to wait for further BCB toggles
        internal_context.hlc_ev_pause_bcb_count = 0;
        return true;
    }
    return false;
}

bool Charger::stop_charging_on_fatal_error() {
    Everest::scoped_lock_timeout lock(state_machine_mutex, Everest::MutexDescription::Charger_errors_prevent_charging);
    return stop_charging_on_fatal_error_internal();
}

bool Charger::entered_fatal_error_state() {
    return shared_context.shutdown_type != ShutdownType::None and
           shared_context.last_shutdown_type == ShutdownType::None;
}

int Charger::time_in_fatal_error_state_ms() {
    if (not internal_context.fatal_error_timer_running) {
        return 0;
    } else {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                     internal_context.fatal_error_became_active)
            .count();
    }
}

bool Charger::stop_charging_on_fatal_error_internal() {
    bool err = false;
    if (shared_context.shutdown_type == ShutdownType::EmergencyShutdown) {
        if (shared_context.last_shutdown_type != ShutdownType::EmergencyShutdown) {
            internal_context.fatal_error_became_active = std::chrono::steady_clock::now();
            emergency_shutdown();
        }
        err = true;
    } else if (shared_context.shutdown_type == ShutdownType::ErrorShutdown) {
        if (shared_context.last_shutdown_type != ShutdownType::ErrorShutdown) {
            internal_context.fatal_error_became_active = std::chrono::steady_clock::now();
            error_shutdown();
        }
        err = true;
    }

    internal_context.fatal_error_timer_running = err;
    shared_context.last_shutdown_type = shared_context.shutdown_type;
    return err;
}

std::string Charger::stop_reason_flags(bool fatal_error) {
    std::string reasons;
    if (fatal_error) {
        reasons += "[fatal error]";
    }
    if (not shared_context.flag_authorized) {
        reasons += "[deauthorized]";
    }
    if (not shared_context.flag_transaction_active) {
        reasons += "[transaction stopped]";
    }
    if (not shared_context.flag_ev_plugged_in) {
        reasons += "[EV unplugged]";
    }
    if (shared_context.flag_disable_requested) {
        reasons += "[disable requested]";
    }
    return reasons;
}

void Charger::emergency_shutdown() {
    // state F is handled in the state machine
    EVLOG_info << "Initiating emergency shutdown";
    if (shared_context.pwm_running) {
        cp_state_X1();
    }

    // Shutdown DC power supplies
    if (config_context.charge_mode == ChargeMode::DC) {
        signal_dc_supply_off();
    }

    // open contactors
    bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);
    this->signal_hlc_error(types::iso15118::EvseError::Error_EmergencyShutdown);
}

void Charger::error_shutdown() {
    // state F is handled in the state machine
    EVLOG_info << "Initiating error shutdown";
    // we keep the PWM on. This allows us to keep the HLC session active and send the error to the EV

    // Shutdown DC power supplies
    if (config_context.charge_mode == ChargeMode::DC) {
        signal_dc_supply_off();
    }

    // open contactors
    bsp->allow_power_on(false, types::evse_board_support::Reason::PowerOff);
    this->signal_hlc_error(types::iso15118::EvseError::Error_ErrorShutdown);
}

void Charger::clear_errors_on_unplug() {
    error_handling->clear_overcurrent_error();
    error_handling->clear_internal_error();
    error_handling->clear_powermeter_transaction_start_failed_error();
    error_handling->clear_authorization_timeout_error();
    error_handling->clear_isolation_resistance_fault("Resistance");
    error_handling->clear_isolation_resistance_fault("VoltageToEarth");
    error_handling->clear_cable_check_fault();
    error_handling->clear_over_voltage_error();
    error_handling->clear_voltage_plausibility_fault();
    shared_context.last_shutdown_type = ShutdownType::None;
}

types::evse_manager::EnableDisableSource Charger::get_last_enable_disable_source() {
    return active_enable_disable_source;
}

void Charger::set_state(EvseState s) {
    shared_context.current_state = s;
}

} // namespace module
