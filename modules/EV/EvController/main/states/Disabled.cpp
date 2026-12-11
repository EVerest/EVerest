// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "Disabled.hpp"

#include "../FsmContext.hpp"
#include "Plugged.hpp"
#include "Unplugged.hpp"

namespace module {

void Disabled::enter() {
    if (m_release_dc)
        ctx.release_inlet(false);
    ctx.publish_e2m_state({API_types::ev_controller::State::Disabled, std::nullopt});
}

StateBase::Result Disabled::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::Enable:
        if (ctx.pilot_present) {
            ctx.enable_bsp(true);
            return {false, std::make_unique<Plugged>(ctx)};
        }
        return {false, std::make_unique<Unplugged>(ctx)};
    case EK::QueryState:
        return handle_query_state(ctx, {API_types::ev_controller::State::Disabled, std::nullopt});
    case EK::Disable:
        return {true, nullptr};
    case EK::StopSession:
    case EK::SetChargingCurrent:
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::BcbToggle:
        return reject(ev, "module disabled");
    case EK::InletLockUpdate:
    case EK::BspEvent:
    case EK::IsoNegotiation:
    case EK::DcInletVoltage:
    case EK::SetPresentValues:
        if (m_release_dc && ctx.active_car)
            ctx.release_inlet(false);
        return {true, nullptr};
    case EK::BspMeasurement:
    case EK::IsoDerNegotiated:
    case EK::IsoDerControl:
    case EK::IsoWeldingDetectionFailed:
    case EK::EvInfo:
    case EK::SlacState:
    case EK::DcEvseLimits:
    case EK::DcEvsePresentCurrent:
    case EK::DcEvsePresentVoltage:
    case EK::IsoPowerDeliveryStopped:
    case EK::IsoAcMaxCurrent:
    case EK::IsoAcTargetPower:
    case EK::IsoStopFromCharger:
    case EK::IsoV2GFinished:
    case EK::IsoDcPowerOn:
    case EK::IsoPauseFromCharger:
    case EK::StateDeadline:
    case EK::SetBehaviors:
    case EK::ResetCar:
    case EK::ForceUnlock:
    case EK::PatchCar:
    case EK::BeginSession:
    case EK::RaiseError:
    case EK::ClearError:
    case EK::InternalFault:
    case EK::Shutdown:
        return {true, nullptr};
    }
    return {true, nullptr};
}

} // namespace module
