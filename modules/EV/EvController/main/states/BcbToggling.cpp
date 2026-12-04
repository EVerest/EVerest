// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "BcbToggling.hpp"

#include "../FsmContext.hpp"
#include "SlacMatching.hpp"
#include "V2GNegotiating.hpp"

#include <everest/logging.hpp>

#include <chrono>

namespace module {

namespace api = API_types::ev_controller;

void BcbToggling::enter() {
    // A resume normally seeds two edges per BCB round-trip.
    ctx.verify_inlet_lock(InletLock::Hook::Wake);
    if (ctx.vars.bcb_remaining == 0) {
        EVLOG_warning << "EvController: BcbToggling::enter found bcb_remaining=0; reseeding to default 6 "
                         "(caller should have set this)";
        ctx.vars.bcb_remaining = 6;
    }
    ctx.set_cp(::types::ev_board_support::EvCpState::B);
    ctx.arm_timer(std::chrono::milliseconds(250));
    ctx.publish_e2m_state({api::State::Charging, api::Substate::BcbToggling});
}

StateBase::Result BcbToggling::on_event(EventType ev) {
    using EK = EventKind;
    using CpS = ::types::ev_board_support::EvCpState;
    switch (kind_of(ev)) {
    case EK::StateDeadline: {
        if (ctx.vars.bcb_remaining % 2 == 0) {
            if (!ctx.inlet_lock.power_permitted()) {
                ctx.arm_timer(std::chrono::milliseconds(250));
                return {false, nullptr};
            }
            ctx.set_cp(CpS::C);
        } else {
            ctx.set_cp(CpS::B);
        }
        --ctx.vars.bcb_remaining;
        if (ctx.vars.bcb_remaining != 0) {
            ctx.arm_timer(std::chrono::milliseconds(250));
            return {false, nullptr};
        }

        // After the wake-up edges, wait for running PWM before restarting HLC.
        ctx.vars.resume_awaiting_pwm = true;
        // AC pause tears down SLAC. A DC pause retains the matched link, so matching again would stall.
        if (ctx.vars.slac_unmatched) {
            return {false, std::make_unique<SlacMatching>(ctx)};
        }
        return {false, std::make_unique<V2GNegotiating>(ctx)};
    }
    case EK::BspEvent:
        return handle_pilot_event(ev);
    case EK::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::QueryState:
        return handle_query_state(ctx, {api::State::Charging, api::Substate::BcbToggling});
    case EK::StopSession:
        return stop_session(ctx);
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::SetChargingCurrent:
    case EK::BcbToggle:
        return reject(ev, "BCB toggling in progress");
    case EK::Enable:
    case EK::BspMeasurement:
    case EK::IsoDerNegotiated:
    case EK::IsoDerControl:
    case EK::InletLockUpdate:
    case EK::IsoWeldingDetectionFailed:
    case EK::EvInfo:
    case EK::SlacState:
    case EK::DcEvseLimits:
    case EK::DcEvsePresentCurrent:
    case EK::DcInletVoltage:
    case EK::DcEvsePresentVoltage:
    case EK::IsoPowerDeliveryStopped:
    case EK::IsoNegotiation:
    case EK::IsoAcMaxCurrent:
    case EK::IsoAcTargetPower:
    case EK::IsoStopFromCharger:
    case EK::IsoV2GFinished:
    case EK::IsoDcPowerOn:
    case EK::IsoPauseFromCharger:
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
