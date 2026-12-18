// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "BehaviorRegistry.hpp"
#include "CarSelection.hpp"
#include "CurvePlayer.hpp"
#include "EvController.hpp"
#include "Events.hpp"
#include "InletLock.hpp"
#include "PowerFlow.hpp"
#include <iso15118/ev/params/dc.hpp>

#include "StateBase.hpp"

#include <everest_api_types/ev_controller/API.hpp>
#include <everest_api_types/utilities/Topics.hpp>
#include <generated/types/board_support_common.hpp>
#include <generated/types/ev_board_support.hpp>
#include <generated/types/evse_manager.hpp>
#include <generated/types/iso15118.hpp>
#include <generated/types/slac.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace module {

namespace API_types = everest::lib::API::V1_0::types;
namespace ev_API = everest::lib::API;

// Peer calls are injectable for FSM tests. A present peer has every required callback wired.
struct BspPeer {
    std::function<void(::types::ev_board_support::EvCpState)> set_cp;
    std::function<void(bool)> allow_power_on;
    std::function<void(float)> set_ac_max_current;
    std::function<void(bool)> set_three_phases;
    // EvController must enable the simulated BSP peer (e.g. YetiSimulator)
    // before its simulation loop runs; without this call the peer's
    // simulation_step is gated off, so set_cp updates never propagate to
    // CP-voltage / state-machine event publication on the EVSE side.
    std::function<void(bool)> enable;
    // The ev_board_support requirement is mandatory (min_connections=1) so the
    // real runtime always sets this. The flag is kept for uniformity with the
    // optional peers and so test fixtures can model an unwired BSP.
    bool present{false};
};

struct IsoPeer {
    std::function<bool(const CarProfile&, IsoStartBehaviors)> start_charging;
    std::function<void()> permit_ac_start;
    std::function<void(std::string, std::string)> set_connector_lock_fault;
    std::function<void()> stop_charging;
    // IEC 61851-23 CC.3.4.3: the car changed C/D to B to shut down at once.
    std::function<void()> emergency_shutdown;
    std::function<void()> pause_charging;
    std::function<void(float, float, float)> update_dc_current_limits;
    std::function<void(float /*soc_pct*/)> update_soc;
    std::function<void(const ::types::iso15118::DcEvParameters&)> set_dc_params;
    // Terminate the V2G session immediately, with no SessionStop exchange.
    std::function<void()> abort_charging;
    // The control pilot state the vehicle applies. The HLC stack has no board
    // support connection of its own, so this is the only way it learns the CP
    // state its own message-sequence checks are gated on.
    std::function<void(::types::iso15118::CpState)> cp_state_changed;
    // The present values the EV measures. Absent fields keep their last value
    // at the consumer, so a partial update is additive rather than a reset.
    std::function<void(const ::types::iso15118::EvPresentValues&)> update_present_values;
    // Called on the loop thread before an event tagged with a session (Event::iso_session)
    // reaches the FSM. False drops it: the session ended or was replaced. Called again with
    // `ended` once the FSM has handled the session's own IsoV2GFinished, which releases it.
    std::function<bool(std::uint32_t /*session*/, bool /*ended*/)> admit;
};

struct SlacPeer {
    std::function<void()> reset;
    std::function<bool()> trigger_matching;
    bool present{false};
};

// Internal-side publishers: the vars of the provided ev_manager interface.
// Type-erased so FsmContext does not need ev_managerImplBase& injection.
struct InternalPublisher {
    std::function<void(const ::types::board_support_common::BspEvent&)> bsp_event;
    std::function<void(const ::types::evse_manager::EVInfo&)> ev_info;
    bool present{false};
};

// The loop thread raises and clears framework errors in order with FSM events.
struct ErrorSink {
    std::function<void(const std::string& /*type*/, const std::string& /*sub_type*/, const std::string& /*message*/,
                       Everest::error::Severity)>
        raise;
    std::function<void(const std::string& /*type*/, const std::optional<std::string>& /*sub_type*/)> clear;
    // True when an error with the given type (+ optional sub_type) is currently
    // active in the framework. Used to surface a Rejected ack for a clear that
    // would otherwise be a silent no-op.
    std::function<bool(const std::string& /*type*/, const std::string& /*sub_type*/)> is_active;
    bool present{false};
};

struct PeerActions {
    BspPeer bsp;
    IsoPeer iso;
    SlacPeer slac;
    InternalPublisher publisher;
    ErrorSink error;
};

// The tick handler interpolates between these endpoints until end_at.
struct ActiveRamp {
    float start_a;
    float target_a;
    bool three_phases;
    std::chrono::steady_clock::time_point start_at;
    std::chrono::steady_clock::time_point end_at;
};

struct PlugDcSessions {
    std::map<std::uint32_t, InletLock::DcSession> sessions;

    bool established() const {
        return !sessions.empty();
    }
    // Only a started session ends, and only once.
    bool end(std::uint32_t id, InletLock::DcSession how) {
        const auto it = sessions.find(id);
        if (it == sessions.end() || it->second != InletLock::DcSession::Started)
            return false;
        it->second = how;
        return true;
    }
    InletLock::DcSession state() const {
        if (sessions.empty())
            return InletLock::DcSession::NotStarted;
        const bool open = std::any_of(sessions.begin(), sessions.end(),
                                      [](const auto& s) { return s.second == InletLock::DcSession::Started; });
        return open ? InletLock::DcSession::Started : sessions.rbegin()->second;
    }
};

struct Session {
    std::optional<int> ac_phases;
    std::optional<float> dc_curve_current_a;
    bool ac_voltage_rejected{false};
    std::optional<CarProfile> hlc_offer;
    std::optional<API_types::ev_controller::Selected> selected;
    // Charging consumes the pending curve when transfer starts.
    std::optional<API_types::ev_controller::ChargingCurve> pending_curve;
};

// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding): fields grouped by meaning; padding irrelevant here
struct SimVars {
    float battery_capacity_wh{60000};
    double battery_charge_wh{18000};
    float soc_pct{30.0f};
    float pwm_duty_cycle{0};
    std::optional<Session> session;
    const car_api::Selected* selected() const {
        return session && session->selected ? &*session->selected : nullptr;
    }
    bool basic_ac() const {
        return selected() && selected()->protocol == API_types::ev_controller::CarProtocol::IEC61851;
    }
    bool ac_transfer() const {
        using S = API_types::ev_controller::CarService;
        return selected() && (selected()->service == S::AC || selected()->service == S::AC_BPT ||
                              selected()->service == S::AC_DER_IEC || selected()->service == S::AC_DER_SAE);
    }
    bool bpt_transfer() const {
        using S = API_types::ev_controller::CarService;
        return selected() && (selected()->service == S::AC_BPT || selected()->service == S::DC_BPT ||
                              selected()->service == S::MCS_BPT || selected()->service == S::AC_DER_IEC ||
                              selected()->service == S::AC_DER_SAE);
    }
    bool iso20() const {
        return selected() && selected()->protocol == API_types::ev_controller::CarProtocol::ISO15118_20;
    }
    bool mcs_transfer() const {
        using S = API_types::ev_controller::CarService;
        return selected() && (selected()->service == S::MCS || selected()->service == S::MCS_BPT);
    }
    std::string slac_state{"UNMATCHED"};
    // An AC pause can tear down SLAC. Rematch on resume only if the link went down.
    bool slac_unmatched{false};
    int32_t bcb_remaining{0};
    // Wait for running PWM after a BCB wake-up before restarting HLC.
    bool resume_awaiting_pwm{false};
    // Defer resume until IsoV2GFinished so the old SessionStop cannot tear down the resumed link.
    bool iso_session_active{false};
    std::optional<API_types::ev_controller::FaultReport> last_fault;
    float charging_current_a{16.0f};
    bool three_phases{true};
    // AC current ceiling from the EVSE for this session, including limits derived from target power.
    std::optional<float> evse_ac_max_current_a;
    // The AC current and phase count the board last accepted, so an unchanged
    // value is not sent again. Cleared per session, so each session sends once.
    std::optional<float> applied_ac_current_a;
    std::optional<float> applied_dc_current;
    float applied_charge_limit{0};
    float applied_discharge_current{0};
    std::optional<bool> applied_three_phases;
    std::optional<ActiveRamp> active_ramp;
    // Charging with power permitted: the span e2m/ev_info reports targets for.
    bool transferring{false};
    // Use measured DC current when available, including negative current during discharge.
    // Until then, use the configured target. Live voltage replaces the initial target voltage.
    std::optional<float> evse_dc_present_current_a;
    iso15118::ev::params::DcEvseLimits evse_dc_limits;
    float dc_present_voltage_v{0.0f};
    PlugDcSessions dc_sessions_on_plug;
    std::optional<double> inlet_voltage;
    date::utc_clock::time_point inlet_voltage_acquired_at{};
    BoardEventTime power_withdrawn_at;
    date::utc_clock::time_point inlet_acquisition_cutoff{};
    bool awaiting_ac_power_off{false};
    bool power_allowed{false};
    bool board_power_on{false};
    bool dc_power_delivery{false};
    PowerFlow published_power_flow{PowerFlow::NoPath};
    // Per-field overrides of the present values reported over ISO 15118 (the
    // set_present_values command). Unset means echo what the EVSE delivered,
    // so overriding one value never zeroes the other.
    std::optional<float> present_voltage_override;
    std::optional<float> present_active_power_override;
    // An abort skips SessionStop for this session.
    bool abort_on_stop{false};
    // Set when the charger ended the session. The stop then waits in Plugged
    // for the charger's PWM wake-up instead of holding.
    bool charger_stopped{false};
    // The CP the board last accepted. Faulted releases only a held C or D.
    ::types::ev_board_support::EvCpState commanded_cp{::types::ev_board_support::EvCpState::A};
    // Bumped on every Plugged::enter. A queued BeginSession carries the value
    // of the plug that queued it, so one left over from an earlier plug is
    // ignored rather than starting a session nobody plugged for.
    std::uint32_t plug_generation{0};
    bool target_stop_queued{false};

    std::optional<API_types::ev_controller::ChargingCurve> pending_curve() const {
        return session ? session->pending_curve : std::nullopt;
    }
};

class FsmContext {
public:
    using Publisher = std::function<void(const std::string&, const std::string&)>;
    using TimerArm = std::function<void(std::chrono::milliseconds)>;
    using TimerCancel = std::function<void()>;
    using TickArm = std::function<void(int)>;
    using TickDisarm = std::function<void()>;
    using CurveEnqueue = std::function<void(Event)>;
    using CurveTimerArm = std::function<void(std::chrono::milliseconds)>;

    FsmContext(PeerActions actions, Publisher pub, TimerArm timer_arm, TimerCancel timer_cancel, TickArm tick_arm,
               TickDisarm tick_disarm, CurveEnqueue enqueue_event, CurveTimerArm curve_timer_arm, const Conf& cfg,
               const ev_API::Topics& topics);

    InletLock inlet_lock;
    void publish_inlet_lock();
    bool verify_inlet_lock(InletLock::Hook hook);
    void update_inlet_lock(const InletLockUpdate& update);
    SimVars vars;
    PeerActions peer_actions;
    CurvePlayer curve;
    const Conf& cfg;
    const bool external_soc;
    void report_external_battery(std::optional<float> soc, std::optional<float> capacity);
    bool pilot_present{false};
    const API_types::ev_controller::CarProfile base_car;
    API_types::ev_controller::CarProfile pending_car;
    std::optional<API_types::ev_controller::CarProfile> active_car;
    API_types::ev_controller::BehaviorSet active_behaviors;
    const API_types::ev_controller::BehaviorSet& behaviors() const {
        return active_car ? active_behaviors : pending_car.behaviors;
    }
    const API_types::ev_controller::CarProfile& car() const {
        return active_car ? *active_car : pending_car;
    }
    void activate_car();
    void unplug_car();
    void publish_behaviors();
    void patch_car(const API_types::ev_controller::CarProfilePatch& patch);
    void set_behaviors(const API_types::ev_controller::BehaviorsPatch& patch);
    void reset_car();
    void force_unlock(StateId state);

    void set_cp(::types::ev_board_support::EvCpState);
    void allow_power_on(bool, BoardEventTime now = {});
    void mark_power_withdrawn(BoardEventTime now = {});

    // Enable the BSP simulation loop before the FSM waits for pilot events.
    void enable_bsp(bool);

    // Apply the battery's taper: the AC draw to the board, or the DC limits to the ISO session.
    void apply_battery_current();
    float desired_dc_current() const;
    void set_transfer_current(float desired_a, bool three_phases);
    void set_desired_ac_params(float desired_a, bool three_phases);

    // Apply the phase count, then the power flow's AC draw. vars.charging_current_a keeps the desired value.
    void bsp_apply_ac_params_clamped(bool three_phases);

    PowerFlow power_flow() const;
    float flowing_current_a() const;

    void update_power_flow();

    // Record the EVSE-communicated AC current limit (from
    // ac_evse_max_current) into vars.evse_ac_max_current_a.
    void note_evse_ac_max_current(float max_current_a);

    // Derive a current ceiling from an ac_evse_target_power payload and record
    // it as the EVSE limit. target_active_power is the aggregate over the
    // configured phases, or the L1 target when separate L2/L3 targets are
    // present, so each present L2/L3 target removes one phase from the divisor.
    // A payload without a target_active_power leaves the limit unchanged.
    void note_evse_ac_target_power(const ::types::iso15118::AcTargetPower& target_power);

    bool iso_start_charging();
    void iso_abort_charging();
    void iso_stop_charging();
    void iso_pause_charging();
    void iso_update_soc(float pct);

    // Session teardown: aborts when vars.abort_on_stop is latched, otherwise a
    // clean stop. The single place the teardown choice is read, so every path
    // into Stopping honors the scenario's selection without threading a flag
    // through each transition.
    void iso_end_session();

    // Report measured power and DC voltage, substituting any per-field overrides.
    void iso_report_present_values(float power_w);

    // SLAC shortcut (guard peer_actions.slac.present)
    void slac_reset();
    bool slac_trigger_matching();

    // Clear session state and stop its charging curve, including when the EV stays plugged.
    void reset_session_vars();

    // State timer (per-state deadline; default StateBase::leave() cancels)
    void arm_timer(std::chrono::milliseconds ms) {
        m_timer_arm(ms);
    }
    void cancel_timer() {
        m_timer_cancel();
    }

    // SoC tick (Charging.enter arms; Charging.leave disarms)
    void arm_tick(int interval_ms) {
        m_tick_arm(interval_ms);
    }
    void disarm_tick() {
        m_tick_disarm();
    }

    // Curve playback reaches the runtime queue and curve timer
    // through injected callbacks so they never depend on EvCtlRuntime.
    void enqueue(Event ev) {
        m_enqueue_event(std::move(ev));
    }
    void arm_curve_timer(std::chrono::milliseconds ms) {
        m_curve_timer_arm(ms);
    }

    // Out-of-band error raise/clear, invoked from the loop thread when a
    // RaiseErrorCmd / ClearErrorCmd is flushed. clear_error mirrors the prior
    // command-router behavior: when no matching error is active the clear is a
    // no-op, so a Rejected command_ack is published so the caller learns the
    // request did nothing.
    void raise_error(const RaiseErrorCmd& cmd);
    void clear_error(const ClearErrorCmd& cmd);

    bool selection_lock_failed();
    void observe_inlet_voltage(double voltage, BoardEventTime received,
                               std::optional<date::utc_clock::time_point> acquired_at = std::nullopt);
    bool release_as_ac() const;
    void release_inlet(bool ac, bool retry = false);
    enum class UnlockRefusal {
        SessionActive,
        PowerOn,
        LiveReading,
        NoActuator
    };
    // Why the inlet stays locked whatever its readings say; none when only the readings decide.
    std::optional<UnlockRefusal> release_blocker() const;
    void select(API_types::ev_controller::Selected selection, std::optional<int> ac_phases = {});
    void publish_no_common_mode(API_types::ev_controller::MismatchReason reason);
    void publish_e2m_state(API_types::ev_controller::StateReport);
    void publish_e2m_fault(const API_types::ev_controller::FaultReport&);
    void publish_e2m_iso_session_event(API_types::ev_controller::IsoSessionEvent);
    void publish_e2m_der_negotiated_functions(const ::types::iso15118::DerNegotiatedFunctions&);
    void publish_e2m_der_control(const ::types::iso15118::DerControlReceived&);
    void publish_e2m_ev_info();
    void publish_e2m_slac_state();
    void publish_e2m_bsp_event(const ::types::board_support_common::BspEvent&);
    void publish_e2m_bsp_measurement(const BspMeasurementPayload&);
    void publish_e2m_command_ack(const std::string& command, const std::string& reason, // Rejected
                                 const std::optional<std::string>& request_id = std::nullopt);
    void publish_e2m_command_ack_accepted(const std::string& command, const std::string& note, // Accepted
                                          const std::optional<std::string>& request_id = std::nullopt);

    void publish_internal_bsp_event(const ::types::board_support_common::BspEvent&);
    void publish_internal_ev_info();

private:
    void apply_dc_current();
    float requested_dc_current() const;
    float limited_dc_current(float desired) const;
    float available_discharge_current() const;
    iso15118::ev::params::DcChargeParams dc_charge_params() const;
    float battery_current(float desired) const;
    float ac_current(float desired, bool three_phases) const;
    PowerFlowInputs power_flow_inputs() const;
    void seed_car();
    std::optional<float> m_reported_soc;
    std::optional<float> m_reported_capacity;
    std::optional<decltype(inlet_lock.status())> m_published_inlet;
    Publisher m_publisher;
    TimerArm m_timer_arm;
    TimerCancel m_timer_cancel;
    TickArm m_tick_arm;
    TickDisarm m_tick_disarm;
    CurveEnqueue m_enqueue_event;
    CurveTimerArm m_curve_timer_arm;
    const ev_API::Topics& m_topics;
};

// Running PWM, as EvManager's iso_wait_pwm_is_running (car_simulation.cpp:362-366).
bool pwm_running(float duty_pct);
// Nominal charging PWM, as EvManager's iec_wait_pwr_ready (car_simulation.cpp:357-360).
bool pwm_nominal(float duty_pct);
bool pwm_five_percent(float duty_pct);

// EvManager's "sleep 2" after a charger pause or stop ends the session, before it
// waits for running PWM (car_simulation.cpp:700, 720).
inline constexpr std::chrono::seconds kChargerWakeSettle{2};

// Free transitions shared by states. Their definitions depend on the destination state types.
StateBase::Result transition_to_fault(FsmContext& ctx, const InternalFault& fault);
StateBase::Result handle_query_state(FsmContext& ctx, API_types::ev_controller::StateReport s);
StateBase::Result transition_to_disabled(FsmContext& ctx);
StateBase::Result transition_to_disabled(FsmContext& ctx, bool release_as_ac);
// An EV stop enters Done. A charger stop waits in Plugged for the next wake.
StateBase::Result finish_stopping(FsmContext& ctx);
// A stop_session before the charge loop, while paused, or while a restart waits:
// a live session ends through Stopping, otherwise the peer is stopped and the
// stop completes at once.
StateBase::Result stop_session(FsmContext& ctx);

} // namespace module
