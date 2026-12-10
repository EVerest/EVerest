// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "Stopping.hpp"

#include "../FsmContext.hpp"

#include <chrono>

namespace module {

namespace api = API_types::ev_controller;

namespace {
void release_cp(FsmContext& ctx) {
    ctx.allow_power_on(false);
    ctx.set_cp(::types::ev_board_support::EvCpState::B);
}

// lock_fault_report cable_check: a DIN or ISO 15118-2 DC stack may resend CableCheckReq with the lock fault while
// the SECC answers Ongoing, which the ISO stack bounds by its minimum stop grace.
constexpr auto LOCK_FAULT_STOP_GRACE = std::chrono::milliseconds(3 * 2000 + 60000);

bool holds_lock_fault(const FsmContext& ctx) {
    return sample_behavior<BehaviorHook::IsoLockFaultReport>(ctx.behaviors()) == api::LockFaultReport::CableCheck &&
           ctx.inlet_lock.state() == InletLock::State::LockFailed && !ctx.vars.ac_transfer() && !ctx.vars.iso20();
}
} // namespace

void Stopping::enter() {
    ctx.iso_end_session();
    // CP stays C until PowerDelivery(Stop) is written (AC) or accepted (DC). An abort sends
    // none, and without a live session nothing answers.
    if (ctx.vars.abort_on_stop || !ctx.vars.iso_session_active) {
        release_cp(ctx);
    }
    ctx.arm_timer(holds_lock_fault(ctx) ? LOCK_FAULT_STOP_GRACE : std::chrono::seconds(10));
    ctx.publish_e2m_state({api::State::Stopping, std::nullopt});
}

StateBase::Result Stopping::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::IsoPowerDeliveryStopped:
        // MCS holds C until the session ends: a C exit under power is not verified there.
        if (!ctx.vars.mcs_transfer()) {
            release_cp(ctx);
        }
        return {false, nullptr};
    case EK::IsoV2GFinished:
        return finish_stopping(ctx);
    case EK::StateDeadline:
        // Forced timeout: the session never reported finished, so stop it
        // again before ending the stop as if it had.
        ctx.iso_stop_charging();
        return finish_stopping(ctx);
    case EK::BspEvent:
        return handle_pilot_event(ev);
    case EK::InternalFault:
        return transition_to_fault(ctx, std::get<InternalFault>(ev.payload));
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::QueryState:
        return handle_query_state(ctx, {api::State::Stopping, std::nullopt});
    case EK::StopSession:
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::SetChargingCurrent:
    case EK::BcbToggle:
        return reject(ev, "session stopping");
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
    case EK::IsoNegotiation:
    case EK::IsoAcMaxCurrent:
    case EK::IsoAcTargetPower:
    case EK::IsoStopFromCharger:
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
