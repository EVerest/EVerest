// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "FsmContext.hpp"
#include "BehaviorRegistry.hpp"

#include "states/Disabled.hpp"
#include "states/Done.hpp"
#include "states/Faulted.hpp"
#include "states/Plugged.hpp"
#include "states/Stopping.hpp"

#include <everest/logging.hpp>
#include <everest_api_types/ev_controller/codec.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace module {

namespace {

API_types::ev_controller::DerFlavor to_api(::types::iso15118::DerFlavor flavor) {
    switch (flavor) {
    case ::types::iso15118::DerFlavor::AC_DER_IEC:
        return API_types::ev_controller::DerFlavor::IEC;
    case ::types::iso15118::DerFlavor::AC_DER_SAE:
        return API_types::ev_controller::DerFlavor::SAE;
    }
    throw std::out_of_range("iso15118::DerFlavor unknown enum value");
}

API_types::ev_controller::DerControlSource to_api(::types::iso15118::DerControlSource source) {
    switch (source) {
    case ::types::iso15118::DerControlSource::ChargeParameterDiscovery:
        return API_types::ev_controller::DerControlSource::ChargeParameterDiscovery;
    case ::types::iso15118::DerControlSource::ChargeLoop:
        return API_types::ev_controller::DerControlSource::ChargeLoop;
    }
    throw std::out_of_range("iso15118::DerControlSource unknown enum value");
}

template <typename Function, typename ToString>
std::vector<std::string> function_names(const std::optional<std::vector<Function>>& functions, ToString to_string) {
    std::vector<std::string> names;
    if (functions) {
        std::transform(functions->begin(), functions->end(), std::back_inserter(names), to_string);
    }
    return names;
}

} // namespace

bool pwm_running(float duty_pct) {
    return duty_pct > 4.0f && duty_pct < 97.0f;
}

bool pwm_five_percent(float duty_pct) {
    return pwm_running(duty_pct) && duty_pct < 7.0f;
}

bool pwm_nominal(float duty_pct) {
    return duty_pct > 7.0f && duty_pct < 97.0f;
}

FsmContext::FsmContext(PeerActions actions, Publisher pub, TimerArm timer_arm, TimerCancel timer_cancel,
                       TickArm tick_arm, TickDisarm tick_disarm, CurveEnqueue enqueue_event,
                       CurveTimerArm curve_timer_arm, const Conf& cfg_, const ev_API::Topics& topics) :
    peer_actions(std::move(actions)),
    cfg(cfg_),
    external_soc(cfg.soc_source == "external"),
    base_car(API_types::ev_controller::deserialize<API_types::ev_controller::CarProfile>(cfg.car)),
    pending_car(base_car),
    m_publisher(std::move(pub)),
    m_timer_arm(std::move(timer_arm)),
    m_timer_cancel(std::move(timer_cancel)),
    m_tick_arm(std::move(tick_arm)),
    m_tick_disarm(std::move(tick_disarm)),
    m_enqueue_event(std::move(enqueue_event)),
    m_curve_timer_arm(std::move(curve_timer_arm)),
    m_topics(topics) {
    if (!external_soc && cfg.soc_source != "internal")
        throw std::invalid_argument("Invalid soc_source: " + cfg.soc_source);
    seed_car();
}

void FsmContext::seed_car() {
    const auto& profile = car();
    vars.dc_sessions_on_plug = {};
    mark_power_withdrawn();
    vars.awaiting_ac_power_off = vars.awaiting_ac_power_off || vars.board_power_on;
    vars.evse_dc_present_current_a.reset();
    vars.battery_capacity_wh = m_reported_capacity.value_or(profile.battery.capacity_wh);
    vars.soc_pct = m_reported_soc.value_or(profile.battery.initial_soc_pct);
    vars.battery_charge_wh = static_cast<double>(vars.battery_capacity_wh) * vars.soc_pct / 100;
    vars.charging_current_a = profile.ac.charging_current_a.value_or(profile.ac.max_current_a);
    vars.three_phases = profile.ac.phases == 3;
    vars.dc_present_voltage_v = profile.dc.target_voltage_v;
}

void FsmContext::report_external_battery(std::optional<float> soc, std::optional<float> capacity) {
    if (capacity && std::isfinite(*capacity) && *capacity > 0)
        vars.battery_capacity_wh = m_reported_capacity.emplace(*capacity);
    if (soc && std::isfinite(*soc)) {
        vars.soc_pct = m_reported_soc.emplace(std::clamp(*soc, 0.0F, 100.0F));
        iso_update_soc(vars.soc_pct);
        if (vars.iso_session_active && !vars.ac_transfer() && offers_dc(car()))
            apply_dc_current();
    }
    vars.battery_charge_wh = static_cast<double>(vars.battery_capacity_wh) * vars.soc_pct / 100;
}

void FsmContext::activate_car() {
    if (active_car)
        return;
    active_car = std::exchange(pending_car, base_car);
    active_behaviors = active_car->behaviors;
    seed_car();
    publish_behaviors();
}

void FsmContext::unplug_car() {
    if (!active_car)
        return;

    vars.inlet_voltage.reset();
    vars.dc_sessions_on_plug = {};
    active_car.reset();
    publish_behaviors();
}

namespace {
// EvCpState carries no F, so this is total over the five states the BSP side
// can apply and needs no default arm (-Werror=switch catches a future member).
::types::iso15118::CpState to_iso_cp_state(::types::ev_board_support::EvCpState s) {
    using Ev = ::types::ev_board_support::EvCpState;
    using Iso = ::types::iso15118::CpState;
    switch (s) {
    case Ev::A:
        return Iso::A;
    case Ev::B:
        return Iso::B;
    case Ev::C:
        return Iso::C;
    case Ev::D:
        return Iso::D;
    case Ev::E:
        return Iso::E;
    }
    return Iso::A;
}
} // namespace

void FsmContext::set_cp(::types::ev_board_support::EvCpState s) {
    if (peer_actions.bsp.present) {
        peer_actions.bsp.set_cp(s);
    }
    vars.commanded_cp = s;
    if (s != ::types::ev_board_support::EvCpState::C && s != ::types::ev_board_support::EvCpState::D)
        vars.dc_power_delivery = false;
    // The HLC stack has no board support connection, so it only learns the CP
    // state the vehicle applied by being told. Reporting it at all is what
    // enables the peer's CP-dependent checks, e.g. C/D before CableCheckReq.
    // Reported whether or not a BSP peer is wired: the CP state is the same
    // fact for both.
    peer_actions.iso.cp_state_changed(to_iso_cp_state(s));
}

void FsmContext::allow_power_on(bool on, BoardEventTime now) {
    if (on || vars.power_allowed) {
        vars.awaiting_ac_power_off = true;
        mark_power_withdrawn(now);
    }
    if (peer_actions.bsp.present) {
        peer_actions.bsp.allow_power_on(on);
    }
    vars.power_allowed = on;
}

void FsmContext::enable_bsp(bool on) {
    if (peer_actions.bsp.present) {
        peer_actions.bsp.enable(on);
    }
}

float FsmContext::battery_current(float desired) const {
    const auto& battery = car().battery;
    if (desired <= 0)
        return vars.soc_pct <= battery.discharge_min_soc_pct ? 0 : desired;
    if (vars.soc_pct >= battery.target_soc_pct)
        return 0;
    if (!battery.soc_curve)
        return desired;
    const auto& points = *battery.soc_curve;
    const auto upper = std::lower_bound(points.begin(), points.end(), vars.soc_pct,
                                        [](const auto& point, float soc) { return point.soc_pct < soc; });
    if (upper == points.end())
        return desired * points.back().current_fraction;
    if (upper == points.begin())
        return desired * upper->current_fraction;
    const auto& lower = *std::prev(upper);
    const float t = (vars.soc_pct - lower.soc_pct) / (upper->soc_pct - lower.soc_pct);
    return desired * (lower.current_fraction + t * (upper->current_fraction - lower.current_fraction));
}

float FsmContext::ac_current(float desired, bool three_phases) const {
    float limit = std::min(car().ac.max_current_a, car().ac.max_charge_power_w / (3 * car().ac.nominal_voltage));
    const auto duty = vars.pwm_duty_cycle;
    if (pwm_nominal(duty)) {
        // IEC 61851-1 Annex A, Table A.8
        const float pilot_limit = duty < 10 ? 6 : duty <= 85 ? duty * 0.6F : std::min(80.0F, (duty - 64) * 2.5F);
        limit = std::min(limit, pilot_limit);
    }
    const float current = std::min({battery_current(desired), limit, vars.evse_ac_max_current_a.value_or(limit)});
    if (current < 0 && vars.bpt_transfer()) {
        const float discharge_limit =
            car().ac.max_discharge_power_w / (car().ac.nominal_voltage * (three_phases ? 3 : 1));
        return battery_current(std::max(current, -discharge_limit));
    }
    return current;
}

void FsmContext::apply_battery_current() {
    if (!vars.selected())
        return;
    if (vars.ac_transfer()) {
        bsp_apply_ac_params_clamped(vars.three_phases);
    } else {
        apply_dc_current();
    }
}

iso15118::ev::params::DcChargeParams FsmContext::dc_charge_params() const {
    const auto& dc = car().dc;
    const bool legacy_dc = vars.selected() && !vars.iso20();
    iso15118::ev::params::DcChargeParams params;
    params.max_charge_current = static_cast<float>(dc.max_current_a);
    params.max_discharge_current = static_cast<float>(dc.max_discharge_current_a);
    params.target_voltage = static_cast<float>(dc.target_voltage_v);
    params.target_current = requested_dc_current();
    params.transfer_charge_current = legacy_dc ? limited_dc_current(dc.max_current_a) : params.target_current;
    params.transfer_discharge_current = !vars.selected() || vars.bpt_transfer() ? available_discharge_current() : 0;
    return params;
}

void FsmContext::apply_dc_current() {
    const auto params = dc_charge_params();
    const float requested = params.target_current;
    const float charge_limit = *params.transfer_charge_current;
    const float discharge = *params.transfer_discharge_current;
    if (requested != vars.applied_dc_current || charge_limit != vars.applied_charge_limit ||
        discharge != vars.applied_discharge_current) {
        peer_actions.iso.update_dc_current_limits(requested, charge_limit, discharge);
        vars.applied_charge_limit = charge_limit;
        vars.applied_dc_current = requested;
        vars.applied_discharge_current = discharge;
    }
}

float FsmContext::available_discharge_current() const {
    const auto& dc = car().dc;
    if (vars.soc_pct <= car().battery.discharge_min_soc_pct)
        return 0;
    return std::min(
        {dc.discharge_target_current_a, dc.max_discharge_current_a, dc.max_discharge_power_w / dc.target_voltage_v});
}

float FsmContext::desired_dc_current() const {
    if (vars.session && vars.session->dc_curve_current_a)
        return std::min(*vars.session->dc_curve_current_a, car().dc.max_current_a);
    return car().dc.target_current_a;
}

void FsmContext::set_transfer_current(float desired_a, bool three_phases) {
    if (vars.selected() && !vars.ac_transfer()) {
        vars.session->dc_curve_current_a = desired_a;
        apply_dc_current();
    } else {
        set_desired_ac_params(desired_a, three_phases);
    }
}

float FsmContext::requested_dc_current() const {
    return limited_dc_current(desired_dc_current());
}

float FsmContext::limited_dc_current(float desired) const {
    const auto& dc = car().dc;
    return std::min({battery_current(desired), dc.max_current_a, dc.max_power_w / dc.target_voltage_v});
}

void FsmContext::set_desired_ac_params(float desired_a, bool three_phases_) {
    vars.charging_current_a = desired_a;
    bsp_apply_ac_params_clamped(three_phases_);
}

void FsmContext::bsp_apply_ac_params_clamped(bool three_phases_) {
    three_phases_ = three_phases_ && car().ac.phases == 3 && (!vars.session || vars.session->ac_phases != 1);
    vars.three_phases = three_phases_;
    update_power_flow();
    // Each call is a blocking round trip, so a value the board already has is not sent again.
    if (peer_actions.bsp.present && vars.applied_three_phases != three_phases_) {
        peer_actions.bsp.set_three_phases(three_phases_);
        vars.applied_three_phases = three_phases_;
    }
}

PowerFlowInputs FsmContext::power_flow_inputs() const {
    using Cp = ::types::ev_board_support::EvCpState;
    PowerFlowInputs in;
    const bool cp_closed = vars.commanded_cp == Cp::C || vars.commanded_cp == Cp::D;
    in.path = vars.selected() && cp_closed &&
              (vars.ac_transfer() ? pwm_running(vars.pwm_duty_cycle) : vars.dc_power_delivery);
    in.contactor_closed = vars.board_power_on;
    in.drawing = vars.transferring && vars.power_allowed;
    in.bpt = vars.bpt_transfer();
    if (vars.ac_transfer()) {
        in.current_a = ac_current(vars.charging_current_a, vars.three_phases);
    } else if (vars.evse_dc_present_current_a) {
        in.current_a = *vars.evse_dc_present_current_a;
    } else {
        in.current_a = vars.evse_dc_limits.limit_current(requested_dc_current(), vars.dc_present_voltage_v);
    }
    return in;
}

PowerFlow FsmContext::power_flow() const {
    return next_power_flow(power_flow_inputs());
}

float FsmContext::flowing_current_a() const {
    const auto in = power_flow_inputs();
    return module::flowing_current_a(next_power_flow(in), in);
}

void FsmContext::update_power_flow() {
    const float draw = vars.ac_transfer() ? flowing_current_a() : 0;
    if (peer_actions.bsp.present && vars.applied_ac_current_a != draw &&
        (vars.applied_ac_current_a || vars.ac_transfer())) {
        peer_actions.bsp.set_ac_max_current(draw);
        vars.applied_ac_current_a = draw;
    }
    const auto state = power_flow();
    if (state != vars.published_power_flow) {
        vars.published_power_flow = state;
        publish_e2m_ev_info();
    }
}

void FsmContext::note_evse_ac_max_current(float max_current_a) {
    vars.evse_ac_max_current_a = max_current_a;
}

void FsmContext::note_evse_ac_target_power(const ::types::iso15118::AcTargetPower& target_power) {
    if (!target_power.target_active_power.has_value()) {
        return;
    }
    // Separate L2/L3 targets remove those phases from the aggregate target.
    // With both present, target_active_power is the L1 target.
    int phase_count = vars.three_phases ? 3 : 1;
    if (target_power.target_active_power_L2.has_value() && vars.three_phases) {
        phase_count--;
    }
    if (target_power.target_active_power_L3.has_value() && vars.three_phases) {
        phase_count--;
    }
    const double voltage = car().ac.nominal_voltage;
    if (voltage <= 0.0 || phase_count <= 0) {
        return;
    }
    const double current = *target_power.target_active_power / (voltage * phase_count);
    vars.evse_ac_max_current_a = static_cast<float>(current);
}

bool FsmContext::iso_start_charging() {
    const auto& session = vars.session;
    const auto& profile = session && session->hlc_offer ? *session->hlc_offer : car();
    if (!std::any_of(profile.protocols.begin(), profile.protocols.end(),
                     [&](auto p) { return p != car_api::CarProtocol::IEC61851 && offers(profile, p); }))
        return false;
    if (offers_dc(profile)) {
        ::types::iso15118::DcEvParameters dc_params{};
        dc_params.target_current = requested_dc_current();
        dc_params.target_voltage = static_cast<float>(profile.dc.target_voltage_v);
        dc_params.max_current_limit = static_cast<float>(profile.dc.max_current_a);
        dc_params.max_power_limit = static_cast<float>(profile.dc.max_power_w);
        dc_params.max_voltage_limit = static_cast<float>(profile.dc.voltage_max);
        dc_params.min_voltage_limit = static_cast<float>(profile.dc.voltage_min);
        dc_params.energy_capacity = vars.battery_capacity_wh;
        peer_actions.iso.set_dc_params(dc_params);
        peer_actions.iso.update_dc_current_limits(*dc_params.target_current, *dc_params.target_current,
                                                  available_discharge_current());
    }

    iso_update_soc(vars.soc_pct);
    vars.evse_dc_limits = {};
    const bool started =
        peer_actions.iso.start_charging(profile, {sample_behavior<BehaviorHook::IsoStart>(behaviors()),
                                                  sample_behavior<BehaviorHook::IsoLockFaultReport>(behaviors())});
    if (started) {
        vars.iso_session_active = true;
        vars.applied_dc_current.reset();
    }
    return started;
}

void FsmContext::iso_abort_charging() {
    peer_actions.iso.abort_charging();
}

void FsmContext::iso_stop_charging() {
    peer_actions.iso.stop_charging();
}

void FsmContext::iso_end_session() {
    if (vars.abort_on_stop) {
        peer_actions.iso.abort_charging();
        return;
    }
    peer_actions.iso.stop_charging();
}

void FsmContext::iso_report_present_values(float power_w) {
    if (!vars.selected())
        return;
    ::types::iso15118::EvPresentValues values;
    values.present_active_power = vars.present_active_power_override.value_or(power_w);
    if (!vars.ac_transfer())
        values.present_voltage = vars.present_voltage_override.value_or(vars.dc_present_voltage_v);
    peer_actions.iso.update_present_values(values);
}

void FsmContext::iso_pause_charging() {
    peer_actions.iso.pause_charging();
}

void FsmContext::iso_update_soc(float pct) {
    peer_actions.iso.update_soc(pct);
}

void FsmContext::slac_reset() {
    if (peer_actions.slac.present) {
        peer_actions.slac.reset();
    }
}

bool FsmContext::slac_trigger_matching() {
    if (!peer_actions.slac.present) {
        return false;
    }
    return peer_actions.slac.trigger_matching();
}

void FsmContext::reset_session_vars() {
    vars.session.reset();
    vars.last_fault.reset();
    vars.target_stop_queued = false;
    // Resume state belongs to the plug that initiated it.
    vars.resume_awaiting_pwm = false;
    // A SLAC teardown from this session must not force the next session to rematch.
    vars.slac_unmatched = false;
    // Stop and measurement overrides apply to one session.
    vars.abort_on_stop = false;
    vars.charger_stopped = false;
    vars.evse_ac_max_current_a.reset();
    vars.evse_dc_limits = {};
    vars.applied_dc_current.reset();
    vars.applied_three_phases.reset();
    vars.present_voltage_override.reset();
    vars.present_active_power_override.reset();
    curve.reset();
}

void FsmContext::raise_error(const RaiseErrorCmd& cmd) {
    if (!peer_actions.error.present) {
        return;
    }
    peer_actions.error.raise(cmd.type, cmd.sub_type, cmd.message, cmd.severity);
}

void FsmContext::clear_error(const ClearErrorCmd& cmd) {
    if (!peer_actions.error.present) {
        return;
    }
    // Surface a Rejected CommandAck when the framework has no matching active
    // error: clear_error otherwise returns an empty list silently, so the user
    // never learns the request was a no-op.
    //
    // Only a clear that names a sub-type can be pre-checked. Without one the request is the
    // wildcard that clears every sub-type of the error, and is_error_active matches the exact
    // (type, sub_type) pair, so checking it against "" would reject every error that was raised
    // with a sub-type and tell the operator, wrongly, that nothing was active.
    if (cmd.sub_type.has_value() and peer_actions.error.is_active and
        not peer_actions.error.is_active(cmd.type, *cmd.sub_type)) {
        publish_e2m_command_ack("clear_error", "no such error active");
        return;
    }
    peer_actions.error.clear(cmd.type, cmd.sub_type);
}

void FsmContext::patch_car(const API_types::ev_controller::CarProfilePatch& patch) {
    try {
        pending_car = merge_patch(pending_car, patch);
    } catch (const std::exception& e) {
        publish_e2m_command_ack("patch_car", e.what(), patch.request_id);
        return;
    }
    publish_e2m_command_ack_accepted("patch_car", "applies at the next plug", patch.request_id);
    if (!active_car)
        publish_behaviors();
}

void FsmContext::set_behaviors(const API_types::ev_controller::BehaviorsPatch& patch) {
    auto& set = active_car ? active_behaviors : pending_car.behaviors;
    try {
        auto next = car();
        next.behaviors = merge_patch(set, patch);
        set = API_types::ev_controller::deserialize<API_types::ev_controller::CarProfile>(
                  API_types::ev_controller::serialize(next))
                  .behaviors;
    } catch (const std::exception& e) {
        publish_e2m_command_ack("set_behaviors", e.what());
        return;
    }
    publish_e2m_command_ack_accepted("set_behaviors", "applies at the next hook visit");
    publish_behaviors();
}

void FsmContext::reset_car() {
    pending_car = base_car;
    publish_e2m_command_ack_accepted("reset_car", "pending car reset");
    if (!active_car)
        publish_behaviors();
}

namespace {
bool session_over(StateId state) {
    switch (state) {
    case StateId::Disabled:
    case StateId::Unplugged:
    case StateId::Done:
    case StateId::Faulted:
    case StateId::ChargerFault:
    case StateId::NoCommonMode:
        return true;
    case StateId::Plugged:
    case StateId::SlacMatching:
    case StateId::V2GNegotiating:
    case StateId::BcbToggling:
    case StateId::Charging:
    case StateId::ChargingPwmPaused:
    case StateId::Paused:
    case StateId::Stopping:
    case StateId::AcBasic:
        return false;
    }
    return false;
}

std::string_view describe(FsmContext::UnlockRefusal refusal) {
    using R = FsmContext::UnlockRefusal;
    switch (refusal) {
    case R::SessionActive:
        return "session still active";
    case R::PowerOn:
        return "power is on";
    case R::LiveReading:
        return "inlet reads 60 V or more";
    case R::NoActuator:
        return "no inlet actuator";
    }
    return {};
}
} // namespace

void FsmContext::force_unlock(StateId state) {
    // Plugged before any DC session on this plug: a lock-on-plug latch with SLAC or HLC setup stalled.
    const bool idle_plug =
        state == StateId::Plugged && vars.dc_sessions_on_plug.state() == InletLock::DcSession::NotStarted;
    auto refusal = session_over(state) || idle_plug ? release_blocker() : UnlockRefusal::SessionActive;
    if (!inlet_lock.actuated())
        refusal = UnlockRefusal::NoActuator;
    else if (!refusal && vars.inlet_voltage && !InletLock::below_touch_voltage(*vars.inlet_voltage))
        refusal = UnlockRefusal::LiveReading;
    if (refusal) {
        publish_e2m_command_ack("force_unlock", std::string{describe(*refusal)});
        return;
    }
    inlet_lock.force_unlock();
    publish_e2m_command_ack_accepted("force_unlock", "inlet unlock requested");
    publish_inlet_lock();
}

void FsmContext::publish_behaviors() {
    m_publisher(m_topics.everest_to_extern("behaviors"), serialize(behaviors()));
}

bool FsmContext::selection_lock_failed() {
    if (inlet_lock.state() != InletLock::State::LockFailed)
        return false;
    inlet_lock.retry_early_dc(!offers_ac(car()) && active_car &&
                              vars.commanded_cp == ::types::ev_board_support::EvCpState::B);
    publish_inlet_lock();
    return inlet_lock.state() == InletLock::State::LockFailed;
}

void FsmContext::mark_power_withdrawn(BoardEventTime now) {
    vars.inlet_voltage.reset();
    auto& cutoff = vars.power_withdrawn_at;
    if (now.since_boot >= cutoff.since_boot) {
        const auto elapsed = now.since_boot - cutoff.since_boot;
        vars.inlet_acquisition_cutoff = std::max({vars.inlet_acquisition_cutoff, now.utc, cutoff.utc + elapsed});
        cutoff = now;
    }
}

void FsmContext::observe_inlet_voltage(double voltage, BoardEventTime received,
                                       std::optional<date::utc_clock::time_point> acquired_at) {
    const auto& cutoff = vars.power_withdrawn_at;
    if (vars.power_allowed || vars.board_power_on || received.since_boot <= cutoff.since_boot)
        return;
    if (acquired_at && (*acquired_at <= vars.inlet_acquisition_cutoff || *acquired_at > received.utc ||
                        (vars.inlet_voltage && *acquired_at < vars.inlet_voltage_acquired_at)))
        return;
    vars.inlet_voltage = voltage;
    vars.inlet_voltage_acquired_at = acquired_at.value_or(std::max(
        {received.utc, vars.inlet_acquisition_cutoff, cutoff.utc + (received.since_boot - cutoff.since_boot)}));
}

bool FsmContext::release_as_ac() const {
    if (vars.selected())
        return vars.ac_transfer();
    if (vars.session && vars.session->hlc_offer && offers_ac(*vars.session->hlc_offer) &&
        !offers_dc(*vars.session->hlc_offer))
        return true;
    return (vars.session && vars.session->ac_voltage_rejected) || !offers_dc(car());
}

std::optional<FsmContext::UnlockRefusal> FsmContext::release_blocker() const {
    if (vars.dc_sessions_on_plug.state() == InletLock::DcSession::Started)
        return UnlockRefusal::SessionActive;
    if (vars.power_allowed || vars.board_power_on)
        return UnlockRefusal::PowerOn;
    return std::nullopt;
}

void FsmContext::release_inlet(bool ac, bool retry) {
    if (inlet_lock.state() == InletLock::State::UnlockFailed && !retry)
        return;
    const bool unblocked = !release_blocker();
    const InletLock::DcRelease dc{vars.dc_sessions_on_plug.state(), vars.inlet_voltage, unblocked};
    if (!ac) {
        inlet_lock.release(dc);
    } else if (dc.session == InletLock::DcSession::NotStarted || dc.safe_to_unlock()) {
        inlet_lock.release(InletLock::AcRelease{!vars.awaiting_ac_power_off,
                                                vars.commanded_cp == types::ev_board_support::EvCpState::B, unblocked});
    }
    publish_inlet_lock();
}

void FsmContext::select(API_types::ev_controller::Selected selection, std::optional<int> ac_phases) {
    if (!vars.session)
        vars.session.emplace();
    vars.session->selected = selection;
    vars.session->ac_phases = ac_phases;
    if (vars.iso_session_active && !vars.ac_transfer() && !vars.iso20())
        apply_dc_current();
    if (ac_phases)
        bsp_apply_ac_params_clamped(*ac_phases == 3);
    m_publisher(m_topics.everest_to_extern("selected"), serialize(selection));
}

void FsmContext::publish_no_common_mode(API_types::ev_controller::MismatchReason reason) {
    m_publisher(m_topics.everest_to_extern("no_common_mode"),
                serialize(API_types::ev_controller::NoCommonMode{reason}));
}

void FsmContext::publish_e2m_state(API_types::ev_controller::StateReport s) {
    using namespace API_types::ev_controller;
    m_publisher(m_topics.everest_to_extern("state"), serialize(s));
}

void FsmContext::publish_e2m_fault(const API_types::ev_controller::FaultReport& f) {
    using namespace API_types::ev_controller;
    m_publisher(m_topics.everest_to_extern("fault"), serialize(f));
}

void FsmContext::publish_e2m_iso_session_event(API_types::ev_controller::IsoSessionEvent e) {
    using namespace API_types::ev_controller;
    m_publisher(m_topics.everest_to_extern("iso_session_event"), serialize(e));
}

void FsmContext::publish_e2m_der_negotiated_functions(const ::types::iso15118::DerNegotiatedFunctions& value) {
    namespace api = API_types::ev_controller;
    const auto flavor = to_api(value.flavor);
    const api::DerNegotiatedFunctions out{
        flavor, flavor == api::DerFlavor::IEC
                    ? function_names(value.iec_functions, ::types::iso15118::der_iec_function_to_string)
                    : function_names(value.sae_functions, ::types::iso15118::der_sae_function_to_string)};
    m_publisher(m_topics.everest_to_extern("der_negotiated_functions"), api::serialize(out));
}

void FsmContext::publish_e2m_der_control(const ::types::iso15118::DerControlReceived& value) {
    namespace api = API_types::ev_controller;
    std::optional<std::vector<std::string>> enabled_functions;
    if (value.enabled_functions) {
        enabled_functions = function_names(value.enabled_functions, ::types::iso15118::der_sae_function_to_string);
    }
    const api::DerControl out{to_api(value.flavor), to_api(value.source), value.permit_service,      enabled_functions,
                              value.problems,       value.dso_q_setpoint, value.dso_cos_phi_setpoint};
    m_publisher(m_topics.everest_to_extern("der_control"), api::serialize(out));
}

void FsmContext::publish_e2m_ev_info() {
    using namespace API_types::ev_controller;
    const auto in = power_flow_inputs();
    const auto state = next_power_flow(in);
    EvInfo info{vars.soc_pct, vars.battery_capacity_wh, static_cast<float>(vars.battery_charge_wh), 0, 0, state};
    if (vars.ac_transfer()) {
        info.target_current_a = module::flowing_current_a(state, in);
    } else if (state == PowerFlow::Charging || state == PowerFlow::Discharging) {
        const auto loop = dc_charge_params().for_charge_loop(vars.evse_dc_limits);
        info.target_current_a =
            state == PowerFlow::Discharging ? 0.0F - loop.max_discharge_current : loop.target_current;
        info.target_voltage_v = info.target_current_a != 0 ? loop.target_voltage : 0;
    }
    m_publisher(m_topics.everest_to_extern("ev_info"), serialize(info));
}

void FsmContext::publish_e2m_slac_state() {
    using namespace API_types::ev_controller;
    // vars.slac_state mirrors the internal ::types::slac enum names
    // ("UNMATCHED"/"MATCHING"/"MATCHED"); translate to the external enum.
    SlacStateKind k = SlacStateKind::Unmatched;
    if (vars.slac_state == "MATCHING") {
        k = SlacStateKind::Matching;
    } else if (vars.slac_state == "MATCHED") {
        k = SlacStateKind::Matched;
    }
    SlacState s{k};
    m_publisher(m_topics.everest_to_extern("slac_state"), serialize(s));
}

void FsmContext::publish_e2m_bsp_event(const ::types::board_support_common::BspEvent& e) {
    using namespace API_types::ev_controller;
    BspEventKind kind = BspEventKind::Disconnected;
    switch (e.event) {
    case ::types::board_support_common::Event::A:
        kind = BspEventKind::A;
        break;
    case ::types::board_support_common::Event::B:
        kind = BspEventKind::B;
        break;
    case ::types::board_support_common::Event::C:
        kind = BspEventKind::C;
        break;
    case ::types::board_support_common::Event::D:
        kind = BspEventKind::D;
        break;
    case ::types::board_support_common::Event::E:
        kind = BspEventKind::E;
        break;
    case ::types::board_support_common::Event::F:
        kind = BspEventKind::F;
        break;
    case ::types::board_support_common::Event::PowerOn:
        kind = BspEventKind::PowerOn;
        break;
    case ::types::board_support_common::Event::PowerOff:
        kind = BspEventKind::PowerOff;
        break;
    case ::types::board_support_common::Event::Disconnected:
        kind = BspEventKind::Disconnected;
        break;
    }
    BspEvent ext{kind};
    m_publisher(m_topics.everest_to_extern("bsp_event"), serialize(ext));
}

void FsmContext::publish_e2m_bsp_measurement(const BspMeasurementPayload& m) {
    // BspMeasurement isn't part of the typed ev_controller API surface yet;
    // pass through as raw nlohmann::json.
    nlohmann::json j{{"cp_pwm_duty_cycle", m.cp_pwm_duty_cycle}};
    if (m.rcd_current_mA) {
        j["rcd_current_mA"] = *m.rcd_current_mA;
    }
    m_publisher(m_topics.everest_to_extern("bsp_measurement"), j.dump());
}

void FsmContext::publish_e2m_command_ack(const std::string& command, const std::string& reason,
                                         const std::optional<std::string>& request_id) {
    using namespace API_types::ev_controller;
    CommandAck ack{command, CommandAckStatus::Rejected, reason, request_id};
    m_publisher(m_topics.everest_to_extern("command_ack"), serialize(ack));
}

void FsmContext::publish_e2m_command_ack_accepted(const std::string& command, const std::string& note,
                                                  const std::optional<std::string>& request_id) {
    using namespace API_types::ev_controller;
    CommandAck ack{command, CommandAckStatus::Accepted, note, request_id};
    m_publisher(m_topics.everest_to_extern("command_ack"), serialize(ack));
}

void FsmContext::publish_internal_bsp_event(const ::types::board_support_common::BspEvent& e) {
    if (peer_actions.publisher.present) {
        peer_actions.publisher.bsp_event(e);
    }
}

void FsmContext::publish_internal_ev_info() {
    if (!peer_actions.publisher.present) {
        return;
    }
    ::types::evse_manager::EVInfo ev_info{};
    ev_info.soc = vars.soc_pct;
    ev_info.battery_capacity = vars.battery_capacity_wh;
    peer_actions.publisher.ev_info(ev_info);
}

StateBase::Result transition_to_fault(FsmContext& ctx, const InternalFault& fault) {
    ctx.vars.last_fault = API_types::ev_controller::FaultReport{fault.type, fault.message, std::nullopt};
    return {false, std::make_unique<Faulted>(ctx)};
}

StateBase::Result handle_query_state(FsmContext& ctx, API_types::ev_controller::StateReport s) {
    ctx.publish_e2m_state(s);
    return {false, nullptr};
}

StateBase::Result transition_to_disabled(FsmContext& ctx) {
    return transition_to_disabled(ctx, ctx.release_as_ac());
}

StateBase::Result transition_to_disabled(FsmContext& ctx, bool release_as_ac) {
    const bool release_dc = ctx.vars.dc_sessions_on_plug.established() && !release_as_ac;
    ctx.set_cp(::types::ev_board_support::EvCpState::A);
    ctx.allow_power_on(false);
    ctx.slac_reset();
    ctx.iso_stop_charging();
    ctx.vars.session.reset();
    ctx.curve.reset();
    ctx.vars.last_fault.reset();
    ctx.vars.target_stop_queued = false;
    // Park the BSP peer's simulation loop. The set_cp(A) and
    // allow_power_on(false) above must run first so the peer observes a
    // clean teardown before its simulation_step is suspended.
    ctx.enable_bsp(false);
    return {false, std::make_unique<Disabled>(ctx, release_dc)};
}

StateBase::Result finish_stopping(FsmContext& ctx) {
    const bool charger_stopped = std::exchange(ctx.vars.charger_stopped, false);
    const bool ac = ctx.release_as_ac();
    ctx.reset_session_vars();
    if (charger_stopped) {
        // ISO 15118-2 and DIN have no charger pause: the charger ends the
        // session and wakes the EV with PWM, which needs a new SLAC match.
        ctx.slac_reset();
        return {false, std::make_unique<Plugged>(ctx, true)};
    }
    return {false, std::make_unique<Done>(ctx, ac)};
}

StateBase::Result stop_session(FsmContext& ctx) {
    if (ctx.vars.iso_session_active) {
        ctx.allow_power_on(false);
        ctx.set_cp(::types::ev_board_support::EvCpState::B);
        return {false, std::make_unique<Stopping>(ctx)};
    }
    // No IsoV2GFinished would reach Stopping. This drops a stored ISO 15118-20 pause.
    ctx.iso_stop_charging();
    return finish_stopping(ctx);
}

} // namespace module
