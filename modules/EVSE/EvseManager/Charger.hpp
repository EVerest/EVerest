// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
/*
 * Charger.h
 *
 *  Created on: 08.03.2021
 *  Author: cornelius
 *
 *  IEC 61851-1 compliant AC/DC high level charging logic
 *
 * This class provides:
 *  1) Hi level state machine that is controlled by a) events from evse_board_support interface
 *     and b) by external commands from higher levels
 *
 * The state machine runs in its own (big) thread. After plugin,
 * The charger waits in state WaitingForAuthentication forever. Send
 * Authenticate()
 * from hi level to start charging. After car is unplugged, it waits in
 * ChargingFinished forever (or in an error state if an error happens during
 * charging).
 */

#ifndef SRC_EVDRIVERS_CHARGER_H_
#define SRC_EVDRIVERS_CHARGER_H_

#include "SessionLog.hpp"
#include "ld-ev.hpp"
#include "utils/thread.hpp"
#include <bitset>
#include <chrono>
#include <date/date.h>
#include <date/tz.h>
#include <functional>
#include <generated/interfaces/ISO15118_charger/Interface.hpp>
#include <generated/interfaces/powermeter/Interface.hpp>
#include <generated/types/authorization.hpp>
#include <generated/types/evse_manager.hpp>
#include <generated/types/units_signed.hpp>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <random>
#include <sigslot/signal.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "ErrorHandling.hpp"
#include "EventQueue.hpp"
#include "IECStateMachine.hpp"
#include "PersistentStore.hpp"
#include "connector_lock_confirmation.hpp"
#include "scoped_lock_timeout.hpp"
#include "utils.hpp"

namespace module {

const std::string IEC62196Type2Cable = "IEC62196Type2Cable";
const std::string IEC62196Type2Socket = "IEC62196Type2Socket";

class Charger {
public:
    Charger(const std::unique_ptr<IECStateMachine>& bsp, const std::unique_ptr<ErrorHandling>& error_handling,
            const std::vector<std::unique_ptr<powermeterIntf>>& r_powermeter_billing,
            const std::unique_ptr<PersistentStore>& store,
            const types::evse_board_support::Connector_type& connector_type, const std::string& evse_id);
    ~Charger();

    enum class ChargeMode {
        AC,
        DC
    };

    struct ReinitConfiguration {
        std::string state_transition;
        int duration;
    };

    struct SetupConfig {
        bool has_ventilation{false};
        ChargeMode charge_mode{ChargeMode::AC};
        bool ac_hlc_enabled{false};
        bool ac_hlc_use_5percent{false};
        bool ac_enforce_hlc{false};
        bool ac_limit_slac_init_retries{true};
        bool ac_with_soc_timeout{false};
        float soft_over_current_tolerance_percent{0};
        float soft_over_current_measurement_noise_A{0};
        int switch_3ph1ph_delay_s{0};
        std::string switch_3ph1ph_cp_state{};
        int soft_over_current_timeout_ms{0};
        int soft_over_current_stale_data_warning_ms{0};
        int soft_over_current_max_retries{0};
        int soft_over_current_retry_timeout_s{0};
        int state_F_after_fault_ms{0};
        int reinit_duration_ms{0};
        std::string reinit_method{};
        bool fail_on_powermeter_errors{false};
        bool raise_mrec9{false};
        int sleep_before_enabling_pwm_hlc_mode_ms{0};
        utils::SessionIdType session_id_type{utils::SessionIdType::UUID};
        int hlc_charge_loop_without_energy_timeout_s{0};
        int connector_lock_confirmation_timeout_ms{0};
        int resume_transaction_alive_interval_s{30};
        bool resume_transaction_identify_ev{true};
        int resume_transaction_ev_identification_timeout_ms{20000};
        bool resume_transaction_unidentified_ev{true};
    };

    enum class EvseState {
        Disabled,
        Idle,
        WaitingForAuthentication,
        PrepareCharging,
        Charging,
        ChargingPausedEV,
        ChargingPausedEVSE,
        StoppingCharging,
        Finished,
        T_step_EF,
        T_step_X1,
        Reinit,
        SwitchPhases
    };

    enum class HlcTerminatePause {
        Unknown,
        Terminate,
        Pause
    };

    // Public interface to configure Charger
    //
    // Call anytime also during charging, but call setters in this block at
    // least initially once.
    //

    // external input to charger: update max_current and new validUntil
    bool set_max_current(float ampere, std::chrono::time_point<std::chrono::steady_clock> validUntil);
    float get_max_current();

    sigslot::signal<float> signal_max_current;

    void setup(const SetupConfig& config);

    void enable_disable_initial_state_publish();
    bool enable_disable(int connector_id, const types::evse_manager::EnableDisableSource& source);

    // Public interface during charging
    //
    // Call anytime, but mostly used during charging session
    //

    // Returns active session_uuid. Returns empty string if not session is active
    std::string get_session_id() const;
    // True while TransactionFinished is signalled for a transaction of the previous run that was not resumed. It is
    // not the active session, which may have started meanwhile. For the handlers of that signal only.
    bool is_finishing_unresumed_transaction() const;
    // While is_finishing_unresumed_transaction(): the last time the transaction was known to be alive before the
    // restart (RFC 3339), the end time to report. std::nullopt if unknown.
    std::optional<std::string> get_unresumed_transaction_end_time() const;

    // Call before run(): keeps the stored transaction open and continues it if an EV is plugged in before the timeout,
    // which starts with run(). Otherwise it ends with unresumed_reason (see stop_reason_after_restart()), or with
    // EVDisconnected after a reset with resumption.
    void prepare_resume(const StoredTransaction& transaction, std::chrono::milliseconds ev_detect_timeout,
                        types::evse_manager::StopTransactionReason unresumed_reason =
                            types::evse_manager::StopTransactionReason::PowerLoss);
    void set_supports_cp_state_E(bool value);
    // The EVCCID the EV reported (ISO 15118). Stored with the transaction, and identifies the EV of a transaction to
    // resume.
    void set_evcc_id(const std::string& evcc_id);

    // call when in state WaitingForAuthentication
    // Returns false if the authorization was ignored because the session was externally cancelled or a disable is
    // pending.
    bool authorize(bool a, const types::authorization::ProvidedIdToken& token,
                   const types::authorization::ValidationResult& result);
    bool deauthorize();

    bool get_authorized_pnc();
    bool get_authorized_eim();

    ConnectorLockConfirmation& get_connector_lock_confirmation() {
        return connector_lock_confirmation;
    }

    // this indicates the charger is done with all of its t_step_XX routines and HLC can now also start charging
    bool get_authorized_eim_ready_for_hlc();
    bool get_authorized_pnc_ready_for_hlc();

    // trigger replug sequence while charging to switch number of phases
    bool switch_three_phases_while_charging(bool n);
    bool start_reinit();

    bool pause_charging();
    // Stops energy transfer and keeps the active transaction for resumption after the coming OCPP reset.
    // Returns false if the transaction cannot be kept.
    bool prepare_resume_after_reset(bool allow_energy_transfer);
    void cancel_resume_after_reset();
    bool resume_charging();
    // Applies to the stored transaction, to one waiting for its EV and to all transactions started later
    void set_transaction_resumption_policy(const ResumptionPolicy& policy);

    // Why the EVSE pauses energy transfer of the active transaction. flag_paused_by_evse is set while any reason
    // applies, so that one reason ending does not lift a pause for another.
    enum class EvsePauseReason : std::uint8_t {
        External,                 // pause_charging(), e.g. a pause policy or OCPP
        EnergyTransferNotAllowed, // resumed without energy transfer (e.g. OCPP 2.1 AllowEnergyTransferResumption)
        EvNotIdentified,          // resumed for an EV that can't be identified (resume_transaction_unidentified_ev)
        RandomDelay,              // resumed, waits for a random delay (e.g. OCPP 2.1 E17.FR.18)
        Reset,                    // kept for a reset with resumption (e.g. OCPP 2.1 B13)
        Count
    };
    bool has_evse_pause_reason(EvsePauseReason reason) const;

    bool cancel_transaction(const types::evse_manager::StopTransactionRequest&
                                request); // cancel transaction ahead of time when car is still plugged

    void set_current_drawn_by_vehicle(float l1, float l2, float l3);

    // Signal for EvseEvents
    sigslot::signal<types::evse_manager::SessionEventEnum> signal_simple_event;
    sigslot::signal<std::string> signal_session_resumed_event;
    sigslot::signal<types::evse_manager::StartSessionReason, std::optional<types::authorization::ProvidedIdToken>>
        signal_session_started_event;
    sigslot::signal<types::authorization::ProvidedIdToken> signal_transaction_started_event;
    // Arguments: the stored transaction, whether it starts paused by the EVSE, and the closed meter transaction of the
    // interrupted part
    sigslot::signal<const StoredTransaction&, bool, const InterruptedMeterTransaction&>
        signal_transaction_resumed_event;
    sigslot::signal<types::evse_manager::StopTransactionReason, std::optional<types::authorization::ProvidedIdToken>>
        signal_transaction_finished_event;
    sigslot::signal<types::evse_manager::ChargingPausedEVSEReasons> signal_charging_paused_evse_event;

    sigslot::signal<> signal_ac_with_soc_timeout;

    sigslot::signal<> signal_dc_supply_off;
    sigslot::signal<types::iso15118::DcEvseMaximumLimits> signal_dc_enforce_target_limits;
    sigslot::signal<> signal_slac_reset;
    sigslot::signal<> signal_slac_start;

    sigslot::signal<> signal_hlc_stop_charging;
    sigslot::signal<> signal_hlc_pause_charging;
    sigslot::signal<> signal_hlc_resume_charging;
    sigslot::signal<types::iso15118::EvseError> signal_hlc_error;
    sigslot::signal<> signal_hlc_plug_in_timeout;

    sigslot::signal<> signal_hlc_no_energy_available;

    void run();

    void request_error_sequence();

    enum class ErrorSequenceCause {
        SlacErrorRoutine,  // requested by the SLAC module: matching failed or the link was lost
        NoLinkAfterWakeup, // [V2G3-M07-27]: no PLC link within T_conn_max_comm after a wake-up
    };
    // request_error_sequence() without taking the state machine mutex: for the main loop itself.
    void request_error_sequence_internal(ErrorSequenceCause cause = ErrorSequenceCause::SlacErrorRoutine);

    void set_matching_started(bool m);
    void set_slac_matched(bool matched);
    void set_dlink_ready(bool ready);

    void notify_currentdemand_started();
    void reset_dc_enforce_target_limits_timer();
    // Emits signal_dc_enforce_target_limits on the next main loop iteration while charging in DC mode
    void request_dc_enforce_target_limits();

    std::string evse_state_to_string(EvseState s);

    EvseState get_current_state();
    sigslot::signal<EvseState> signal_state;

    void inform_new_evse_max_hlc_limits(const types::iso15118::DcEvseMaximumLimits& l);
    types::iso15118::DcEvseMaximumLimits get_evse_max_hlc_limits();

    void inform_new_evse_min_hlc_limits(const types::iso15118::DcEvseMinimumLimits& limits);
    types::iso15118::DcEvseMinimumLimits get_evse_min_hlc_limits();

    void dlink_pause();
    // AC HLC session authorized by PnC whose EV never started the charging loop: the data link ending is
    // the EV asking for basic charging.
    bool pnc_without_charging_loop() const;
    void dlink_error();
    // Returns true if the terminate was a data link loss during session setup and was handled as a D-LINK_ERROR;
    // the caller then forwards a D-LINK_ERROR rather than a D-LINK_TERMINATE to the data link layer.
    bool dlink_terminate();

    // A positive SessionStopRes was sent to the EV: remember terminate/pause and arm the timer that
    // switches to X1 after the Res, independent of the EV's TCP close: [V2G-DC-968]
    // V2G_SECC_CP_OSCILLATOR_RETAIN, or MCS_TERMINATE_SS3_HOLD after a terminate on an MCS connector.
    // The later dlink_terminate()/dlink_pause() applies a harmless second X1.
    void notify_session_stop_res_sent(types::iso15118::SessionStopAction action);

    // The EV opened a new V2G session (application protocol negotiated).
    void notify_hlc_session_started_by_ev();

    void set_hlc_charging_active();
    void set_hlc_allow_close_contactor(bool on);
    void dc_open_contactor_request();
    // While this returns true, Finished waits with the powermeter stop_transaction: welding detection
    // needs the meter's voltage, and a LEM DCBM blocks for seconds while it signs the OCMF record.
    void set_transaction_stop_hold(std::function<bool()> hold);
    void dc_renegotiation_started();

    void set_hlc_d20_active(bool dynamic_control_mode);

    // The HLC stack notified the requested ISO 15118-20 pause to the EV.
    void notify_hlc_pause_notified();

    // Measured DC output current, for the zero-current check before an ISO 15118-20 pause.
    void update_dc_present_current(float current_A);
    // While StoppingCharging handles an ISO 15118-20 pause in dynamic control mode: when the ramp of the DC output
    // to 0 A started. The caller caps the current setpoint accordingly, down to 0 A for the rest of the state.
    std::optional<std::chrono::steady_clock::time_point> get_dc_pause_ramp_start();
    // Rate of that ramp: the normal shutdown rate (IEC 61851-23 CC.3.3, at most 100 A/s).
    static constexpr double D20_PAUSE_RAMP_AMPERE_PER_SECOND = 100.;

    bool stop_charging_on_fatal_error();
    bool entered_fatal_error_state();
    int time_in_fatal_error_state_ms();

    /// @brief Returns the OCMF start data.
    ///
    /// The data is generated when starting the transaction. The call resets the
    /// internal variable and is thus not idempotent.
    std::optional<types::units_signed::SignedMeterValue> get_start_signed_meter_value();

    /// @brief Returns the OCMF stop data.
    ///
    /// The data is generated when stopping the transaction. The call resets the
    /// internal variable and is thus not idempotent.
    std::optional<types::units_signed::SignedMeterValue> get_stop_signed_meter_value();

    types::evse_manager::EnableDisableSource get_last_enable_disable_source();

    utils::Stopwatch& get_stopwatch() {
        return stopwatch;
    }

    void set_connector_type(types::evse_board_support::Connector_type t) {
        connector_type = t;
    }

    // The EVSE is configured with an MCS connector (IEC 61851-23-3 timing applies).
    void set_mcs_connector(bool mcs) {
        mcs_connector = mcs;
    }

    std::optional<types::evse_manager::StopTransactionReason> get_last_stop_transaction_reason();

    void cleanup_transactions_on_startup(
        types::evse_manager::StopTransactionReason reason = types::evse_manager::StopTransactionReason::PowerLoss);

    // A stored transaction that is not resumed
    struct UnresumedTransaction {
        StoredTransaction transaction;
        types::evse_manager::StopTransactionReason reason;
        // set if its meter transaction is already closed
        std::optional<InterruptedMeterTransaction> closed_meter_transaction;
    };
    EventQueue<CPEvent> bsp_event_queue;

private:
    utils::Stopwatch stopwatch;

    std::optional<types::units_signed::SignedMeterValue>
    take_signed_meter_data(std::optional<types::units_signed::SignedMeterValue>& data);

    bool stop_charging_on_fatal_error_internal();
    void handle_connector_lock_confirmation();
    std::string stop_reason_flags(bool fatal_error = false);
    float get_max_current_internal();
    float get_max_current_signalled_to_ev_internal();
    bool deauthorize_internal();
    bool pause_charging_wait_for_power_internal();
    void stop_other_meter_transactions();

    void bcb_toggle_reset();
    void bcb_toggle_detect_start_pulse();
    void bcb_toggle_detect_stop_pulse();
    bool bcb_toggle_detected();
    bool evse_pause_resumable() const;
    void resume_evse_pause_marker();

    void clear_errors_on_unplug();

    void update_pwm_now(float duty_cycle);
    bool pwm_signal_off() const;
    void note_pwm_switched_off();
    bool must_wait_in_x1_before_pwm();
    bool stop_ends_session() const;
    bool stop_is_evse_pause();
    bool slac_matching_in_progress() const;
    // The EV toggles B-C-B to validate the matching (CM_VALIDATE); such a state C is no charge request.
    bool state_c_may_be_validation_toggle() const;
    void update_pwm_now_if_changed(float duty_cycle);
    void update_pwm_now_if_changed_ampere(float duty_cycle);
    void update_pwm_max_every_5seconds_ampere(float duty_cycle);
    void cp_state_X1();
    void cp_state_E();
    void cp_state_F();
    void apply_configured_reinit_method();
    void process_pending_reinit_request();

    void process_cp_events_independent(CPEvent cp_event);
    void process_cp_events_state(CPEvent cp_event);

    void main_thread();
    void error_thread();

    void emergency_shutdown();
    void error_shutdown();

    float ampere_to_duty_cycle(float ampere);

    void check_soft_over_current();
    void retry_after_over_current();

    bool power_available();

    void start_session(bool authfirst);
    // ev_identified: the EV reported the EVCCID stored with the transaction. Ends the transaction instead (reason
    // Other) if the power meter can't start a meter transaction for the resumed part and fail_on_powermeter_errors is
    // set.
    void resume_session(bool ev_identified);
    // While the EV of a transaction to resume has to be identified by its EVCCID: resumes the transaction once it
    // matches or the time is up (AC only), ends it for a different EV. True while the state machine has to wait.
    bool identify_ev_to_resume(std::chrono::time_point<std::chrono::steady_clock> now);
    // Ends the transaction to resume; a session for the plugged-in EV starts once it is finished
    void end_pending_resume(types::evse_manager::StopTransactionReason reason,
                            std::optional<InterruptedMeterTransaction> closed_meter_transaction = std::nullopt);
    // Closes the meter transaction of the interrupted part and starts one for the resumed part. False if the new one
    // can't be started and fail_on_powermeter_errors is set.
    bool restart_meter_transaction(const std::string& session_uuid, InterruptedMeterTransaction& interrupted);
    types::powermeter::TransactionReq meter_transaction_request() const;
    // For the part of a transaction after its resumption: no user is assigned
    types::powermeter::TransactionReq resumed_meter_transaction_request() const;
    // Called with the state machine lock held: updates evse_pause_reasons and flag_paused_by_evse
    void set_evse_pause_reason(EvsePauseReason reason, bool active);
    void clear_evse_pause_reasons();
    void stop_session();

    // Waits a bounded time until the record of the finished transaction is removed from storage
    void wait_for_record_cleared();

    void set_state(EvseState s);

    // This mutex locks all variables related to the state machine
    Everest::timed_mutex_traceable state_machine_mutex;

    /// Extension of the std::atomic_bool to allow to connect it to a signal and
    /// fire on change.
    struct SignalingBool : private std::atomic_bool {
        using std::atomic_bool::atomic_bool;
        using std::atomic_bool::operator bool;

        /// @brief Signaling assign operator.
        /// std::atomic_bool returns `bool` and not itself. See
        /// https://en.cppreference.com/cpp/atomic/atomic/operator%3D
        bool operator=(bool value) {
            signal(value);
            return std::atomic_bool::operator=(value);
        }

        /// @brief Register a new signal.
        /// We just forward everything to signal's connect and let the compiler
        /// complain if someone misuses.
        template <typename... U> void set_signal(U&&... args) {
            signal.connect(std::forward<U>(args)...);
        }

    private:
        sigslot::signal<bool> signal;
    };

    // used by different threads, complete main loop must be locked for write access
    struct SharedContext {
        // As per IEC61851-1 A.5.3
        bool legacy_wakeup_done{false};
        bool hlc_allow_close_contactor{false};
        bool iec_allow_close_contactor{false};
        bool contactor_open{true};
        bool hlc_charging_active{false};
        HlcTerminatePause hlc_charging_terminate_pause;
        // The HLC session was stopped by the EVSE for a pause (StoppingCharging -> ChargingPausedEVSE: user
        // pause, no energy or error). The EV ends the session with SessionStop(Pause) on -20 or SessionStop
        // (Terminate) on -2/DIN, which sets hlc_charging_terminate_pause. Unlike an EV-initiated stop, the EVSE
        // resumes such a session itself via PrepareCharging once the pause reasons are gone.
        bool hlc_session_paused_by_evse{false};
        // ISO 15118-2 DC renegotiation (IEC 61851-23:2023 CC.3.6): the EV's C->B is not a stop.
        bool hlc_dc_renegotiation{false};
        types::iso15118::DcEvseMaximumLimits current_evse_max_limits{0, 0, 0, std::nullopt, std::nullopt};
        types::iso15118::DcEvseMinimumLimits current_evse_min_limits{0, 0, 0, std::nullopt, std::nullopt};
        bool pwm_running{false};
        std::optional<types::authorization::ProvidedIdToken>
            stop_transaction_id_token; // only set in case transaction was stopped locally
        types::authorization::ProvidedIdToken id_token;
        types::authorization::ValidationResult validation_result;
        SignalingBool flag_authorized{false};
        std::atomic_bool flag_externally_cancelled{false};
        // set while evse_pause_reasons is not empty
        std::atomic_bool flag_paused_by_evse{false};
        std::bitset<static_cast<std::size_t>(EvsePauseReason::Count)> evse_pause_reasons;
        std::atomic_bool flag_ev_plugged_in{false};
        // set to true if auth is from PnC, otherwise to false (EIM)
        bool authorized_pnc;
        bool matching_started;
        std::atomic_bool slac_matched{false};
        // D-LINK_READY(link established) was indicated since the session or the last error sequence started, and HLC
        // has not reported the link lost since.
        bool dlink_established{false};
        float max_current;
        std::chrono::time_point<std::chrono::steady_clock> max_current_valid_until;
        std::optional<double> max_current_cable;
        std::atomic_bool flag_transaction_active;
        bool session_active;
        std::string session_uuid;
        bool connector_enabled;
        // Set when disable is requested while a session/transaction is active.
        // Tells the state machine to transition to Disabled once the session is
        // properly terminated instead of returning to Idle.
        bool flag_disable_requested{false};
        EvseState current_state;
        std::optional<types::evse_manager::StopTransactionReason> last_stop_transaction_reason;
        types::evse_manager::StartSessionReason last_start_session_reason;
        float current_drawn_by_vehicle[3];
        // Diagnostics for stale power meter data: when current_drawn_by_vehicle was last updated
        // (default-constructed until the first powermeter publication). Only used for warnings,
        // the values are still used as-is.
        std::chrono::time_point<std::chrono::steady_clock> current_drawn_by_vehicle_last_update{};
        ShutdownType shutdown_type{ShutdownType::None};
        ShutdownType last_shutdown_type{ShutdownType::None};
        int ac_with_soc_timer{3600000};
        // non standard compliant option: time out after a while and switch back to DC to get SoC update
        bool ac_with_soc_timeout{false};
        bool contactor_welded{false};
        bool switch_3ph1ph_threephase{false};
        bool switch_3ph1ph_threephase_ongoing{false};
        bool reinit_requested{false};
        bool reinit_running{false};
        ReinitConfiguration reinit_config{"CPStateF", 3000};

        std::optional<types::units_signed::SignedMeterValue> stop_signed_meter_value;
        std::optional<types::units_signed::SignedMeterValue> start_signed_meter_value;

        std::atomic_bool hlc_d20_active{false};
        // ISO 15118-20 dynamic control mode: the EVSE sets the power, not the EV.
        std::atomic_bool hlc_d20_dynamic_mode{false};
    } shared_context;

    struct ConfigContext {
        // non standard compliant option to enforce HLC in AC mode
        bool ac_enforce_hlc{false};
        // ISO15118-3 SLAC retries: at most C_SEQU_RETRY with 5 percent, then X1 ([V2G3-M06-07]); none without 5
        // percent ([V2G3-A09-13])
        bool ac_limit_slac_init_retries{true};
        // Config option to use 5 percent PWM in HLC AC mode
        bool ac_hlc_use_5percent{false};
        // Config option to enable HLC in AC mode
        bool ac_hlc_enabled{false};
        // AC or DC
        ChargeMode charge_mode{0};
        // Delay when switching from 1ph to 3ph or 3ph to 1ph
        int switch_3ph1ph_delay_s{10};
        // CP state to use while switching phases
        std::string switch_3ph1ph_cp_state{"X1"};
        // Tolerate soft over current for given time
        int soft_over_current_timeout_ms{7000};
        // Warn if power meter data used for soft over current checking is older than given time (0 = disabled)
        int soft_over_current_stale_data_warning_ms{5000};
        // Retries per plug-in after a soft over current error (0 = disabled)
        int soft_over_current_max_retries{0};
        // Time charging stays suspended before a retry
        int soft_over_current_retry_timeout_s{30};
        // Switch to F for configured ms after a fatal error
        int state_F_after_fault_ms{300};
        // Duration in milliseconds of the reinit state before returning to normal operation
        int reinit_duration_ms{3000};
        // CP state to use during reinitialization
        std::string reinit_method{"CPStateF"};
        // Fail on powermeter errors
        bool fail_on_powermeter_errors{false};
        // Raise MREC9 authorization timeout error
        bool raise_mrec9{false};
        // sleep before enabling pwm in hlc mode
        int sleep_before_enabling_pwm_hlc_mode_ms{1000};
        // type used to generate session ids
        utils::SessionIdType session_id_type{utils::SessionIdType::UUID};
        // Timeout in seconds that defines for how long the EVSE allows the ISO charge loop (AC: ChargingStatus, DC:
        // CurrentDemand)
        int hlc_charge_loop_without_energy_timeout_s{300};
        // Interval for refreshing the last-alive time of the stored transaction (0 = disabled)
        std::chrono::seconds resume_transaction_alive_interval{30};
        bool resume_identify_ev{true};
        std::chrono::milliseconds resume_ev_identification_timeout{20000};
        bool resume_unidentified_ev{true};
    } config_context;

    ConnectorLockConfirmation connector_lock_confirmation;

    // Used by different threads, but requires no complete state machine locking
    std::atomic<float> soft_over_current_tolerance_percent{10.};
    std::atomic<float> soft_over_current_measurement_noise_A{0.5};
    std::atomic<float> dc_present_current_A{0.};
    std::atomic_bool supports_cp_state_E{false};
    // HLC uses 5 percent signalling. Used both for AC and DC modes.
    std::atomic_bool hlc_use_5percent_current_session;
    // HLC enabled in current AC session. This can change during the session if e.g. HLC fails.
    std::atomic_bool ac_hlc_enabled_current_session;
    // HLC failed for the current plug-in session. AC falls back to nominal PWM after this.
    std::atomic_bool hlc_failed{false};

    // This struct is only used from main loop thread
    struct InternalContext {
        std::optional<StoredTransaction> pending_resume;
        std::chrono::milliseconds pending_resume_timeout{0};
        std::optional<std::chrono::time_point<std::chrono::steady_clock>> pending_resume_deadline;
        std::optional<std::chrono::time_point<std::chrono::steady_clock>> last_alive_written;
        // set while the transaction is kept for a reset
        bool reset_prepared{false};
        // set for a resumed transaction with a random delay: the EVSE pause ends at this time (e.g. OCPP 2.1
        // E17.FR.18)
        std::optional<std::chrono::steady_clock::time_point> resumed_session_pause_ends;
        // reason a transaction to resume ends with if its EV is not detected in time
        types::evse_manager::StopTransactionReason pending_resume_stop_reason{
            types::evse_manager::StopTransactionReason::PowerLoss};
        bool finishing_unresumed_transaction{false};
        // last_alive of the unresumed transaction while it is finished
        std::optional<std::string> unresumed_transaction_end_time;
        // a transaction to resume that the state machine ended, for the main loop to finish
        std::optional<UnresumedTransaction> unresumed_to_finish;
        // set until unresumed_to_finish is finished; the session of the plugged-in EV starts after it
        bool awaiting_unresumed_finish{false};
        bool start_session_after_unresumed{false};
        // waiting for the EVCCID of the EV to resume the transaction for
        bool identifying_ev_to_resume{false};
        // the wait ends at this time; not set in DC, where no energy flows before the EV reported its EVCCID
        std::optional<std::chrono::time_point<std::chrono::steady_clock>> resume_identification_deadline;
        // EVCCID the EV of the current plug-in reported
        std::optional<std::string> session_evcc_id;
        // an ISO 15118 session was told to stop as the EVSE paused before charging started
        bool hlc_paused_before_charging{false};
        bool hlc_bcb_sequence_started{false};
        int hlc_ev_pause_bcb_count{0};
        std::chrono::time_point<std::chrono::steady_clock> hlc_ev_pause_start_of_bcb;
        std::chrono::time_point<std::chrono::steady_clock> hlc_ev_pause_start_of_bcb_sequence;
        // [V2G3-M07-27]: armed on a wake-up from an EV pause; the PLC link has to be (re-)detected
        // before it expires, else the error sequence (E/F for T_step_EF, new matching) runs.
        std::optional<std::chrono::time_point<std::chrono::steady_clock>> wakeup_link_deadline;
        float update_pwm_last_duty_cycle;
        std::chrono::time_point<std::chrono::steady_clock> last_pwm_update;

        EvseState t_step_EF_return_state;
        float t_step_EF_return_pwm;
        float t_step_EF_return_ampere;

        EvseState switching_phases_return_state;

        EvseState t_step_X1_return_state;
        float t_step_X1_return_pwm;
        // T_step_X1 after a lost data link: X1 lasts until the SLAC module is unmatched ([V2G3-M07-05..07]).
        bool t_step_X1_until_unmatched{false};
        std::chrono::time_point<std::chrono::steady_clock> last_over_current_event;
        bool over_current{false};
        // The soft over current error was raised in basic charging and may be cleared for a retry
        bool over_current_retry_pending{false};
        // The error was cleared for a retry, which counts once charging resumes
        bool over_current_retry_uncounted{false};
        // Retries since plug-in
        int over_current_retries{0};
        bool over_current_retries_exhausted_logged{false};
        std::optional<std::chrono::time_point<std::chrono::steady_clock>> over_current_retry_deadline{};
        // Rate limit for the stale powermeter data warning in check_soft_over_current
        std::chrono::time_point<std::chrono::steady_clock> last_stale_powermeter_warning{};

        ShutdownType last_shutdown_type{ShutdownType::None};
        std::chrono::system_clock::time_point current_state_started;
        EvseState last_state_detect_state_change;
        EvseState last_state;

        bool pp_warning_printed{false};
        bool no_energy_warning_printed{false};
        float pwm_set_last_ampere{0};
        bool t_step_ef_x1_pause{false};
        bool cp_state_F_active{false};

        // Time at which a running PWM was switched off (X1 or 100 % duty cycle). IEC 61851-1:2017 Table A.6
        // sequence 9.2 requires at least IEC_MIN_X1_BEFORE_PWM_MS in X1 before PWM is enabled again.
        std::optional<std::chrono::time_point<std::chrono::steady_clock>> pwm_switched_off_at{};
        std::chrono::steady_clock::time_point car_requested_power_at{};
        bool min_x1_wait_logged{false};

        // E/F matching retries in 5 percent mode since plug-in or the last match ([V2G3-M06-07])
        int slac_retries{0};
        // C_SEQU_RETRY retries done: 5 percent stays off until unplug, also with ac_enforce_hlc
        bool slac_retries_exhausted{false};

        bool ac_x1_fallback_nominal_timeout_running{false};
        std::chrono::time_point<std::chrono::steady_clock> ac_x1_fallback_nominal_timeout_started;
        bool auth_received_printed{false};

        bool hlc_charge_loop_no_energy_timeout_running{false};
        std::chrono::time_point<std::chrono::steady_clock> iso_charge_loop_no_energy_timeout_started;

        std::chrono::time_point<std::chrono::steady_clock> fatal_error_became_active;
        bool fatal_error_timer_running{false};
        bool dc_statistics_printed{false};
        bool reinit_timer_active{false};
        std::chrono::time_point<std::chrono::steady_clock> reinit_deadline;

        types::evse_manager::ChargingPausedEVSEReasons last_charging_paused_evse_reasons;

        // Armed by notify_session_stop_res_sent(); when it expires, the state machine switches the
        // CP oscillator off (X1), whatever state it is in.
        std::optional<std::chrono::time_point<std::chrono::steady_clock>> session_stop_pwm_off_deadline{};
        // Requirement that armed session_stop_pwm_off_deadline, for the session log.
        std::string_view session_stop_pwm_off_requirement{};

        // StoppingCharging was entered for a user pause (flag_paused_by_evse), even if resume_charging() has
        // cleared that flag since.
        bool stopping_for_evse_pause{false};
        // How long StoppingCharging waits for the EV before the hard stop; chosen when the state is entered.
        int stopping_charging_timeout_ms{STOPPING_CHARGING_TIMEOUT_MS};

        // The EV reconnected to resume a session it had ended with a SessionStop; consumed by ChargingPausedEV.
        bool hlc_session_restarted_by_ev{false};

        // [V2G20-2115]: an ISO 15118-20 pause in dynamic control mode is only notified at 0 kW. Set while
        // StoppingCharging ramps the output down; pause_notified once EVSENotification=Pause was requested.
        std::optional<std::chrono::steady_clock::time_point> d20_pause_ramp_start;
        bool d20_pause_notified{false};
        // Scheduled control mode: the pause was requested from Charging and is held back by the HLC stack until the
        // EV's power profile is at 0 kW [V2G20-1198]; confirmed once it has gone out.
        bool d20_pause_requested{false};
        bool d20_pause_confirmed{false};

    } internal_context;

    // main Charger thread
    Everest::Thread main_thread_handle;
    Everest::Thread error_thread_handle;

    std::atomic<std::chrono::steady_clock::time_point> last_dc_enforce_target_limits{};
    // Snapshot of the -20 pause ramp start, updated by the state machine and read by get_dc_pause_ramp_start().
    static constexpr auto NO_DC_PAUSE_RAMP = std::chrono::steady_clock::time_point::min();
    std::atomic<std::chrono::steady_clock::time_point> dc_pause_ramp_start{NO_DC_PAUSE_RAMP};

    const std::unique_ptr<IECStateMachine>& bsp;
    const std::unique_ptr<ErrorHandling>& error_handling;
    const std::vector<std::unique_ptr<powermeterIntf>>& r_powermeter_billing;
    std::function<bool()> transaction_stop_hold;
    bool transaction_stop_held() const;
    const std::unique_ptr<PersistentStore>& store;
    std::atomic<types::evse_board_support::Connector_type> connector_type{
        types::evse_board_support::Connector_type::IEC62196Type2Cable};
    std::atomic<bool> mcs_connector{false};
    const std::string evse_id;

    EventQueue<ErrorHandlingEvents> error_handling_event_queue;

    // constants
    constexpr static int LEGACY_WAKEUP_TIMEOUT{30000};
    constexpr static int PREPARING_TIMEOUT_PAUSED_BY_EV{10000};
    // valid Length of BCB toggles
    static constexpr auto TP_EV_VALD_STATE_DURATION_MIN =
        std::chrono::milliseconds(200 - 50); // We give 50 msecs tolerance to the norm values (table 3 ISO15118-3)
    static constexpr auto TP_EV_VALD_STATE_DURATION_MAX =
        std::chrono::milliseconds(400 + 50); // We give 50 msecs tolerance to the norm values (table 3 ISO15118-3)
    // Maximum duration of a BCB toggle sequence of 1-3 BCB toggles
    static constexpr auto TT_EVSE_VALD_TOGGLE =
        std::chrono::milliseconds(3500 + 200); // We give 200 msecs tolerance to the norm values (table 3 ISO15118-3)
    // A state C during the matching counts as a charge request once it outlasts a validation toggle
    // (TP_EV_vald_state_duration, table 3 ISO15118-3); IEC 61851-1 Table A.6 sequence 4 allows 3 s to energize.
    static constexpr auto VALIDATION_TOGGLE_HOLD = std::chrono::milliseconds(1000);
    static constexpr auto MAINLOOP_UPDATE_RATE = std::chrono::milliseconds(100);
    static constexpr float PWM_5_PERCENT = 0.05;
    // [V2G-DC-968] V2G_SECC_CPOscillator_Retain_Time: keep the 5% oscillator on for 1.5 s after
    // sending SessionStopRes(OK), then switch it off. The DIN 70122 ATS accepts the off-transition
    // in [1.5 s, 1.7 s] after the Res; with the 100 ms main-loop tick the X1 lands in
    // [deadline, deadline + 100 ms], so 1550 ms centers it with >= 50 ms margin on both sides.
    static constexpr auto V2G_SECC_CP_OSCILLATOR_RETAIN = std::chrono::milliseconds(1550);
    // IEC 61851-23-3 Table CC.111 t109: after SessionStopRes(Terminate) the EVSE may open S S3 (X1) 5 s after
    // sending the Res. A pause opens S S3 right after the Res (t717) and keeps V2G_SECC_CP_OSCILLATOR_RETAIN.
    // The conformance tests of the same standard (CC.7.5.20.7 6), CC.7.5.21.7) instead expect S S3 open 2 s after
    // the Res; if a test lab goes by those, 2000 ms is the value to use.
    static constexpr auto MCS_TERMINATE_SS3_HOLD = std::chrono::milliseconds(5000);
    static constexpr int T_REPLUG_MS = 4000;
    // 3 seconds according to IEC61851-1
    static constexpr int T_STEP_X1 = 3000;
    // 1 second according to table 3 of ISO15118-3: the time the node has to leave the logical network. An X1 for a lost
    // data link is held at least this long so that the leave happens within X1 ([V2G3-M07-06]).
    static constexpr int TP_MATCH_LEAVE_MS = 1000;
    // 4 seconds according to table 3 of ISO15118-3
    static constexpr int T_STEP_EF = 4000;
    // Held on top of T_step_EF in state T_step_EF: the CP line shows state F only once the BSP has applied it, and
    // that takes longer than the switch back to X1, so F held for exactly T_step_EF is shorter than T_step_EF at the
    // EV ([V2G3-M07-08]: at least T_step_EF).
    static constexpr int T_STEP_EF_MARGIN_MS = 200;
    // T_conn_max_comm, 8 s according to table 3 of ISO15118-3: after a wake-up the PLC link has to be detected
    // within it, else [V2G3-M07-27] requires state E for at least T_step_EF and a new matching process.
    static constexpr auto T_CONN_MAX_COMM = std::chrono::milliseconds(8000);
    // C_sequ_retry according to table 3 of ISO15118-3
    static constexpr int C_SEQU_RETRY = 2;
    static constexpr int IEC_PWM_MAX_UPDATE_INTERVAL = 5000;
    // IEC 61851-1:2017 Table A.6 sequence 9.2: after switching PWM off at state B (B2->B1) the EVSE shall wait at
    // least 3 s before it enables PWM again (sequence 3.1, B1->B2).
    static constexpr int IEC_MIN_X1_BEFORE_PWM_MS = 3000;
    // EV READY certification requires a small pause of 500-1000 ms in X1 after a t_step_EF sequence before going to X2-
    // This is not required by IEC61851-1, but it is allowed by the IEC. It helps some older EVs to start charging
    // after the wake-up sequence.
    static constexpr int STAY_IN_X1_AFTER_TSTEP_EF_MS = 750;
    static constexpr int WAIT_FOR_ENERGY_IN_AUTHLOOP_TIMEOUT_MS = 5000;
    // EIM after plug-in with matching already started: time given to the HLC session to reach the charging loop
    // before the switch to nominal PWM. A PnC authorization waits for the end of the data link instead.
    static constexpr int AC_X1_FALLBACK_TO_NOMINAL_TIMEOUT_MS = 10000;
    static constexpr int STOPPING_CHARGING_TIMEOUT_MS = 20000;
    // An ISO 15118-20 pause grants the EV NotificationMaxDelay, fixed at 60 s [V2G20-3308], to react before the
    // EVSE may act on its own. Plus a margin for the EV's last charge loop round trip.
    static constexpr int STOPPING_CHARGING_D20_PAUSE_TIMEOUT_MS = 65000;
    // "No current drawn" [V2G20-2115] is taken as below 1 A. The timeout covers a ramp from 3000 A at
    // D20_PAUSE_RAMP_AMPERE_PER_SECOND with a margin; a ramp that does not get there ends in the hard stop.
    static constexpr float D20_PAUSE_ZERO_CURRENT_A = 1.0f;
    static constexpr int D20_PAUSE_RAMP_TIMEOUT_MS = 35000;
    // Ensures apply_new_target_voltage_current() is called at least every DC_ENFORCE_TARGET_LIMITS_INTERVAL_MS
    // during DC charging. This re-applies EVSE limits to the power supply even when the EV does not send
    // new target values or ignores updated limits from energy management.
    // The timer is reset whenever apply_new_target_voltage_current() is called from any source
    // (subscribe callback, energy manager, or this periodic signal), and expired early by
    // request_dc_enforce_target_limits() when the power supply limits change.
    static constexpr int DC_ENFORCE_TARGET_LIMITS_INTERVAL_MS = 5000;

    types::evse_manager::EnableDisableSource active_enable_disable_source{
        types::evse_manager::Enable_source::Unspecified, types::evse_manager::Enable_state::Unassigned, 10000};
    std::vector<types::evse_manager::EnableDisableSource> enable_disable_source_table;
    bool parse_enable_disable_source_table();
    void enable_disable_source_table_update(const types::evse_manager::EnableDisableSource& source);

protected:
    // provide access for unit tests
    void run_state_machine();
    void process_event(CPEvent event);
    bool start_transaction();
    void stop_transaction();
    void arm_resume_deadline(std::chrono::time_point<std::chrono::steady_clock> now);
    // Called with the state machine lock held. The caller finishes the returned transaction outside the lock.
    std::optional<UnresumedTransaction> check_resume_deadline(std::chrono::time_point<std::chrono::steady_clock> now);
    // Called with the state machine lock held: a transaction to resume that the state machine ended. The caller
    // finishes it outside the lock.
    std::optional<UnresumedTransaction> take_unresumed_transaction();
    // Called without the state machine lock: stops the meter transactions and reports the transaction finished
    void finish_unresumed_transaction(const UnresumedTransaction& unresumed);
    // True when the last-alive time of the stored transaction is due; the caller writes it outside the lock
    bool update_last_alive(std::chrono::time_point<std::chrono::steady_clock> now);
    // Draws the random delay before energy transfer continues in a resumed transaction, uniformly from 0 to range
    std::function<std::chrono::seconds(std::chrono::seconds)> draw_random_delay = [](std::chrono::seconds range) {
        std::random_device random_device;
        std::uniform_int_distribution<std::chrono::seconds::rep> distribution(0, range.count());
        return std::chrono::seconds(distribution(random_device));
    };
    constexpr auto& get_shared_context() {
        return shared_context;
    }
    constexpr auto& get_internal_context() {
        return internal_context;
    }
    auto& get_hlc_use_5percent_current_session() {
        return hlc_use_5percent_current_session;
    }
    constexpr auto& get_config_context() {
        return config_context;
    }
    constexpr const auto& get_enable_disable_source_table() const {
        return enable_disable_source_table;
    }
};

} // namespace module

#endif // SRC_EVDRIVERS_CHARGER_H_
