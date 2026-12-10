// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "ChargingPwmPaused.hpp"

#include "../FsmContext.hpp"
#include "Charging.hpp"
#include "Paused.hpp"
#include "Stopping.hpp"

namespace module {

namespace api = API_types::ev_controller;

void ChargingPwmPaused::enter() {
    ctx.set_cp(::types::ev_board_support::EvCpState::B);
    ctx.allow_power_on(false);
    ctx.publish_e2m_state({api::State::Charging, api::Substate::ChargingPwmPaused});
}

StateBase::Result ChargingPwmPaused::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::BspMeasurement:
        ctx.vars.pwm_duty_cycle = std::get<BspMeasurementPayload>(ev.payload).cp_pwm_duty_cycle;
        [[fallthrough]];
    case EK::InletLockUpdate: {
        const float duty = ctx.vars.pwm_duty_cycle;
        const bool ready = ctx.vars.basic_ac() ? pwm_nominal(duty) : ctx.vars.iso_session_active && pwm_running(duty);
        if (ready && ctx.verify_inlet_lock(InletLock::Hook::Wake))
            return {false, std::make_unique<Charging>(ctx)};
        return {false, nullptr};
    }
    case EK::BspEvent:
        return handle_pilot_event(ev);
    case EK::StopSession:
        if (ctx.vars.iso_session_active)
            return {false, std::make_unique<Stopping>(ctx)};
        return finish_stopping(ctx);
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::BcbToggle:
    case EK::SetChargingCurrent:
        return reject(ev, "waiting for PWM");
    case EK::IsoStopFromCharger:
        if (ctx.vars.iso_session_active) {
            ctx.vars.charger_stopped = true;
            return {false, std::make_unique<Stopping>(ctx)};
        }
        return {true, nullptr};
    case EK::IsoPauseFromCharger:
        if (ctx.vars.iso20() && ctx.vars.iso_session_active)
            return {false, std::make_unique<Paused>(ctx, true)};
        return {true, nullptr};
    case EK::IsoNegotiation:
        return {true, nullptr};
    case EK::IsoV2GFinished:
        if (ctx.vars.selected() && !ctx.vars.basic_ac()) {
            ctx.vars.charger_stopped = true;
            return finish_stopping(ctx);
        }
        return {true, nullptr};
    case EK::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::QueryState:
        return handle_query_state(ctx, {api::State::Charging, api::Substate::ChargingPwmPaused});
    case EK::Enable:
    case EK::IsoDerNegotiated:
    case EK::IsoDerControl:
    case EK::IsoWeldingDetectionFailed:
    case EK::EvInfo:
    case EK::SlacState:
    case EK::DcEvseLimits:
    case EK::DcEvsePresentCurrent:
    case EK::DcInletVoltage:
    case EK::DcEvsePresentVoltage:
    case EK::IsoPowerDeliveryStopped:
    case EK::IsoAcMaxCurrent:
    case EK::IsoAcTargetPower:
    case EK::IsoDcPowerOn:
    case EK::StateDeadline:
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
