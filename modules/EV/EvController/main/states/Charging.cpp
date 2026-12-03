// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "Charging.hpp"

#include "../FsmContext.hpp"
#include "ChargingPwmPaused.hpp"
#include "Paused.hpp"
#include "Stopping.hpp"

namespace module {

namespace api = API_types::ev_controller;

namespace {
api::StateReport waiting_for_lock(const SimVars& vars) {
    if (vars.basic_ac())
        return {api::State::AcBasic, {}};
    return {api::State::V2GNegotiating, api::Substate::Selected};
}
} // namespace

void Charging::enter() {
    if (m_entry == Entry::BeforePower && !ctx.verify_inlet_lock(InletLock::Hook::BeforePower)) {
        ctx.allow_power_on(false);
        ctx.set_cp(types::ev_board_support::EvCpState::B);
        ctx.publish_e2m_state(waiting_for_lock(ctx.vars));
        m_waiting_for_lock = true;
        return;
    }
    start_transfer();
}

void Charging::start_transfer() {
    m_waiting_for_lock = false;
    m_pwm_running = pwm_running(ctx.vars.pwm_duty_cycle);
    ctx.apply_battery_current();
    if (m_entry == Entry::BeforePower)
        ctx.set_cp(::types::ev_board_support::EvCpState::C);
    ctx.allow_power_on(true);
    ctx.vars.transferring = true;
    ctx.arm_tick(ctx.cfg.tick_interval_ms);
    ctx.publish_e2m_state({api::State::Charging, api::Substate::Transfer});

    if (!ctx.vars.session || !ctx.vars.session->pending_curve) {
        return;
    }
    const auto& curve = *ctx.vars.session->pending_curve;
    std::vector<CurveStep> curve_steps;
    curve_steps.reserve(curve.points.size());
    for (const auto& cp : curve.points) {
        api::SetChargingCurrentParams sc;
        sc.current_a = cp.current_a;
        sc.three_phases = cp.three_phases;
        sc.ramp_ms = cp.ramp_ms;
        Event point{sc};
        point.curve_generation = ctx.vars.plug_generation;
        curve_steps.push_back({std::chrono::milliseconds(cp.t_offset_ms), std::move(point)});
    }
    ctx.curve.append_steps(std::move(curve_steps), curve.loop, ctx);
    ctx.vars.session->pending_curve.reset();
}

void Charging::on_leave() {
    ctx.disarm_tick();
    ctx.vars.active_ramp.reset();
    ctx.vars.transferring = false;
    ctx.update_power_flow();
}

StateBase::Result Charging::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::InletLockUpdate:
        if (m_waiting_for_lock && ctx.inlet_lock.power_permitted())
            start_transfer();
        return {false, nullptr};
    case EK::StopSession:
        if (!ctx.vars.iso_session_active) {
            return finish_stopping(ctx);
        }
        return {false, std::make_unique<Stopping>(ctx)};
    case EK::PauseSession:
        return {false, std::make_unique<Paused>(ctx)};
    case EK::SetChargingCurrent: {
        const auto& p = std::get<api::SetChargingCurrentParams>(ev.payload);
        if (ev.curve_generation && (*ev.curve_generation != ctx.vars.plug_generation || m_waiting_for_lock))
            return {true, nullptr};
        const bool dc_curve = ev.curve_generation && ctx.vars.selected() && !ctx.vars.ac_transfer();
        if (!(dc_curve || ctx.vars.basic_ac() || (ctx.vars.ac_transfer() && !ctx.vars.iso20()))) {
            ctx.publish_e2m_command_ack("set_charging_current", "set_charging_current not supported in DC/ISO-20 mode");
            return {false, nullptr};
        }
        if (p.ramp_ms.value_or(0) > 0) {
            const auto now = std::chrono::steady_clock::now();
            const float start = dc_curve ? ctx.desired_dc_current() : ctx.vars.charging_current_a;
            ctx.vars.active_ramp =
                ActiveRamp{start, p.current_a, p.three_phases, now, now + std::chrono::milliseconds{*p.ramp_ms}};
        } else {
            ctx.vars.active_ramp.reset();
            ctx.set_transfer_current(p.current_a, p.three_phases);
        }
        return {false, nullptr};
    }
    case EK::IsoV2GFinished:
        // The session is already over: no second finish would end a Stopping wait.
        ctx.vars.charger_stopped = true;
        return finish_stopping(ctx);
    case EK::IsoStopFromCharger:
        ctx.vars.charger_stopped = true;
        return {false, std::make_unique<Stopping>(ctx)};
    case EK::IsoPauseFromCharger:
        if (!ctx.vars.iso20())
            return {true, nullptr};
        return {false, std::make_unique<Paused>(ctx, true)};
    case EK::BspMeasurement: {
        const auto& m = std::get<BspMeasurementPayload>(ev.payload);
        ctx.vars.pwm_duty_cycle = m.cp_pwm_duty_cycle;
        const bool was_running = m_pwm_running;
        m_pwm_running = pwm_running(m.cp_pwm_duty_cycle);
        const bool basic = ctx.vars.basic_ac();
        if ((basic && !pwm_nominal(m.cp_pwm_duty_cycle)) ||
            (!basic && ctx.vars.ac_transfer() && was_running && !m_pwm_running &&
             sample_behavior<BehaviorHook::IsoPwmOff>(ctx.behaviors()) == api::IsoPwmOff::DropToB)) {
            return {false, std::make_unique<ChargingPwmPaused>(ctx)};
        }
        return {false, nullptr};
    }
    case EK::BspEvent:
        return handle_pilot_event(ev);
    case EK::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::QueryState:
        if (m_waiting_for_lock)
            return handle_query_state(ctx, waiting_for_lock(ctx.vars));
        return handle_query_state(ctx, {api::State::Charging, api::Substate::Transfer});
    case EK::ResumeSession:
    case EK::BcbToggle:
    case EK::Enable:
    case EK::IsoDerNegotiated:
    case EK::IsoDerControl:
    case EK::IsoWeldingDetectionFailed:
    case EK::EvInfo:
    case EK::SlacState:
        return {true, nullptr};
    // EvCtlRuntime::apply_passthrough_vars has already recorded the limit.
    case EK::IsoAcMaxCurrent:
    case EK::IsoAcTargetPower:
        ctx.bsp_apply_ac_params_clamped(ctx.vars.three_phases);
        return {false, nullptr};
    case EK::IsoNegotiation:
    case EK::IsoDcPowerOn:
    case EK::StateDeadline:
    case EK::DcEvseLimits:
    case EK::DcEvsePresentCurrent:
    case EK::DcInletVoltage:
    case EK::DcEvsePresentVoltage:
    case EK::IsoPowerDeliveryStopped:
    case EK::SetBehaviors:
    case EK::ResetCar:
    case EK::ForceUnlock:
    case EK::PatchCar:
    case EK::BeginSession:
    case EK::SetPresentValues:
    case EK::RaiseError:
    case EK::ClearError:
    case EK::Shutdown:
        return {true, nullptr};
    }
    return {true, nullptr};
}

} // namespace module
