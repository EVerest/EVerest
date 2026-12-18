// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "Faulted.hpp"

#include "../FsmContext.hpp"
#include "Unplugged.hpp"

#include <everest/logging.hpp>
#include <fmt/format.h>

#include <string>

namespace module {

namespace api = API_types::ev_controller;

namespace {
// Faulted is where a throwing handler is rerooted, so its own enter() must not throw. A failure is
// logged and appended to `failures` for the fault report.
template <typename F> void contained(std::string& failures, const char* what, F&& f) {
    std::string reason;
    try {
        f();
        return;
    } catch (const std::exception& ex) {
        reason = ex.what();
    } catch (...) {
        reason = "unknown exception";
    }
    EVLOG_error << "EvController: Faulted could not " << what << ": " << reason;
    failures += fmt::format("; could not {}: {}", what, reason);
}
} // namespace

void Faulted::enter() {
    ctx.curve.reset();
    ctx.vars.session.reset();
    ctx.vars.target_stop_queued = false;
    std::string failures;
    // Software faults must also remove power permission, release a held C or D and stop the V2G session.
    contained(failures, "remove power permission", [this] { ctx.allow_power_on(false); });
    using Cp = ::types::ev_board_support::EvCpState;
    if (ctx.vars.commanded_cp == Cp::C || ctx.vars.commanded_cp == Cp::D) {
        contained(failures, "release CP to B", [this] { ctx.set_cp(Cp::B); });
    }
    contained(failures, "stop the V2G session", [this] { ctx.iso_stop_charging(); });
    if (!ctx.vars.last_fault) {
        EVLOG_error << "EvController: Faulted entered without last_fault set";
    }
    auto f = ctx.vars.last_fault.value_or(
        api::FaultReport{api::FaultType::Internal, std::string{"last_fault unset"}, std::nullopt});
    const auto reason = f.message;
    if (!failures.empty()) {
        f.message = reason.value_or("") + failures;
    }
    ctx.vars.last_fault = f;
    contained(failures, "publish the fault", [this, &f] { ctx.publish_e2m_fault(f); });
    contained(failures, "publish the state", [this] { ctx.publish_e2m_state({api::State::Faulted, std::nullopt}); });
    // The kept fault also names the publish failures that the report could not carry.
    if (!failures.empty()) {
        ctx.vars.last_fault->message = reason.value_or("") + failures;
    }
}

StateBase::Result Faulted::on_event(EventType ev) {
    using EK = EventKind;
    switch (kind_of(ev)) {
    case EK::Disable:
        return transition_to_disabled(ctx);
    case EK::BspEvent:
        if (ctx.pilot_present)
            return handle_pilot_event(ev);
        return {true, nullptr};
    case EK::QueryState:
        return handle_query_state(ctx, {api::State::Faulted, std::nullopt});
    case EK::Enable:
    case EK::StopSession:
    case EK::PauseSession:
    case EK::ResumeSession:
    case EK::SetChargingCurrent:
    case EK::InternalFault:
    case EK::BcbToggle:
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
