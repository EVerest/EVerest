// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "Events.hpp"

#include <cerrno>
#include <ctime>
#include <system_error>
#include <variant>

namespace module {

std::chrono::nanoseconds BoardEventTime::time_since_boot() {
    timespec ts{};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0)
        throw std::system_error(errno, std::generic_category(), "clock_gettime(CLOCK_BOOTTIME)");
    return std::chrono::seconds(ts.tv_sec) + std::chrono::nanoseconds(ts.tv_nsec);
}

namespace {

namespace api = API_types::ev_controller;

// An overload for each payload lets std::visit catch a missing mapping at compile time.
struct KindVisitor {
    EventKind operator()(const EnableCmd&) const {
        return EventKind::Enable;
    }
    EventKind operator()(const DisableCmd&) const {
        return EventKind::Disable;
    }
    EventKind operator()(const api::ResetCar&) const {
        return EventKind::ResetCar;
    }
    EventKind operator()(const api::ForceUnlock&) const {
        return EventKind::ForceUnlock;
    }
    EventKind operator()(const api::BehaviorsPatch&) const {
        return EventKind::SetBehaviors;
    }
    EventKind operator()(const api::CarProfilePatch&) const {
        return EventKind::PatchCar;
    }
    EventKind operator()(const StopSessionCmd&) const {
        return EventKind::StopSession;
    }
    EventKind operator()(const PauseSessionCmd&) const {
        return EventKind::PauseSession;
    }
    EventKind operator()(const ResumeSessionCmd&) const {
        return EventKind::ResumeSession;
    }
    EventKind operator()(const api::SetChargingCurrentParams&) const {
        return EventKind::SetChargingCurrent;
    }
    EventKind operator()(const api::SetPresentValuesParams&) const {
        return EventKind::SetPresentValues;
    }
    EventKind operator()(const InternalFault&) const {
        return EventKind::InternalFault;
    }
    EventKind operator()(const api::BcbToggleParams&) const {
        return EventKind::BcbToggle;
    }
    EventKind operator()(const RaiseErrorCmd&) const {
        return EventKind::RaiseError;
    }
    EventKind operator()(const ClearErrorCmd&) const {
        return EventKind::ClearError;
    }
    EventKind operator()(const QueryStateCmd&) const {
        return EventKind::QueryState;
    }
    EventKind operator()(const BspEventPayload&) const {
        return EventKind::BspEvent;
    }
    EventKind operator()(const BspMeasurementPayload&) const {
        return EventKind::BspMeasurement;
    }
    EventKind operator()(const EvInfoPayload&) const {
        return EventKind::EvInfo;
    }
    EventKind operator()(const SlacStatePayload&) const {
        return EventKind::SlacState;
    }
    EventKind operator()(const IsoNegotiationEvt&) const {
        return EventKind::IsoNegotiation;
    }
    EventKind operator()(const IsoAcMaxCurrentEvt&) const {
        return EventKind::IsoAcMaxCurrent;
    }
    EventKind operator()(const IsoAcTargetPowerEvt&) const {
        return EventKind::IsoAcTargetPower;
    }
    EventKind operator()(const IsoStopFromChargerEvt&) const {
        return EventKind::IsoStopFromCharger;
    }
    EventKind operator()(const IsoV2GFinishedEvt&) const {
        return EventKind::IsoV2GFinished;
    }
    EventKind operator()(const IsoDcPowerOnEvt&) const {
        return EventKind::IsoDcPowerOn;
    }
    EventKind operator()(const IsoPauseFromChargerEvt&) const {
        return EventKind::IsoPauseFromCharger;
    }
    EventKind operator()(const IsoPowerDeliveryStoppedEvt&) const {
        return EventKind::IsoPowerDeliveryStopped;
    }
    EventKind operator()(const DcEvseLimitsEvt&) const {
        return EventKind::DcEvseLimits;
    }
    EventKind operator()(const DcEvsePresentCurrentPayload&) const {
        return EventKind::DcEvsePresentCurrent;
    }
    EventKind operator()(const DcInletVoltage&) const {
        return EventKind::DcInletVoltage;
    }
    EventKind operator()(const DcEvsePresentVoltagePayload&) const {
        return EventKind::DcEvsePresentVoltage;
    }
    EventKind operator()(const IsoDerNegotiatedEvt&) const {
        return EventKind::IsoDerNegotiated;
    }
    EventKind operator()(const IsoDerControlEvt&) const {
        return EventKind::IsoDerControl;
    }
    EventKind operator()(const InletLockUpdate&) const {
        return EventKind::InletLockUpdate;
    }
    EventKind operator()(const IsoWeldingDetectionFailedEvt&) const {
        return EventKind::IsoWeldingDetectionFailed;
    }
    EventKind operator()(const BeginSessionEvt&) const {
        return EventKind::BeginSession;
    }
    EventKind operator()(const StateDeadlineEvt&) const {
        return EventKind::StateDeadline;
    }
    EventKind operator()(const ShutdownEvt&) const {
        return EventKind::Shutdown;
    }
};

} // namespace

namespace detail {

EventPayload default_payload_for(EventKind kind) {
    switch (kind) {
    case EventKind::Enable:
        return EnableCmd{};
    case EventKind::Disable:
        return DisableCmd{};
    case EventKind::ResetCar:
        return api::ResetCar{};
    case EventKind::ForceUnlock:
        return api::ForceUnlock{};
    case EventKind::SetBehaviors:
        return api::BehaviorsPatch{};
    case EventKind::PatchCar:
        return api::CarProfilePatch{};
    case EventKind::StopSession:
        return StopSessionCmd{};
    case EventKind::PauseSession:
        return PauseSessionCmd{};
    case EventKind::ResumeSession:
        return ResumeSessionCmd{};
    case EventKind::SetChargingCurrent:
        return api::SetChargingCurrentParams{};
    case EventKind::SetPresentValues:
        return api::SetPresentValuesParams{};
    case EventKind::InternalFault:
        return InternalFault{};
    case EventKind::BcbToggle:
        return api::BcbToggleParams{};
    case EventKind::RaiseError:
        return RaiseErrorCmd{};
    case EventKind::ClearError:
        return ClearErrorCmd{};
    case EventKind::QueryState:
        return QueryStateCmd{};
    case EventKind::BspEvent:
        return BspEventPayload{};
    case EventKind::BspMeasurement:
        return BspMeasurementPayload{};
    case EventKind::EvInfo:
        return EvInfoPayload{};
    case EventKind::SlacState:
        return SlacStatePayload{};
    case EventKind::IsoNegotiation:
        return IsoNegotiationEvt{IsoMilestone::PowerReady};
    case EventKind::IsoAcMaxCurrent:
        return IsoAcMaxCurrentEvt{};
    case EventKind::IsoAcTargetPower:
        return IsoAcTargetPowerEvt{};
    case EventKind::IsoStopFromCharger:
        return IsoStopFromChargerEvt{};
    case EventKind::IsoV2GFinished:
        return IsoV2GFinishedEvt{};
    case EventKind::IsoDcPowerOn:
        return IsoDcPowerOnEvt{};
    case EventKind::IsoPauseFromCharger:
        return IsoPauseFromChargerEvt{};
    case EventKind::IsoPowerDeliveryStopped:
        return IsoPowerDeliveryStoppedEvt{};
    case EventKind::DcEvseLimits:
        return DcEvseLimitsEvt{};
    case EventKind::DcEvsePresentCurrent:
        return DcEvsePresentCurrentPayload{};
    case EventKind::DcInletVoltage:
        return DcInletVoltage{};
    case EventKind::DcEvsePresentVoltage:
        return DcEvsePresentVoltagePayload{};
    case EventKind::IsoDerNegotiated:
        return IsoDerNegotiatedEvt{};
    case EventKind::IsoDerControl:
        return IsoDerControlEvt{};
    case EventKind::InletLockUpdate:
        return InletLockUpdate{};
    case EventKind::IsoWeldingDetectionFailed:
        return IsoWeldingDetectionFailedEvt{};
    case EventKind::BeginSession:
        return BeginSessionEvt{};
    case EventKind::StateDeadline:
        return StateDeadlineEvt{};
    case EventKind::Shutdown:
        return ShutdownEvt{};
    }
    // -Werror=switch makes a missing case a compile error; this satisfies
    // control-flow analysis for an out-of-range cast value.
    return EnableCmd{};
}

} // namespace detail

EventKind kind_of(const Event& ev) {
    return std::visit(KindVisitor{}, ev.payload);
}

std::string_view command_verb(EventKind kind) {
    switch (kind) {
    case EventKind::ResetCar:
        return "reset_car";
    case EventKind::ForceUnlock:
        return "force_unlock";
    case EventKind::SetBehaviors:
        return "set_behaviors";
    case EventKind::PatchCar:
        return "patch_car";
    case EventKind::StopSession:
        return "stop_session";
    case EventKind::PauseSession:
        return "pause_session";
    case EventKind::ResumeSession:
        return "resume_session";
    case EventKind::SetChargingCurrent:
        return "set_charging_current";
    case EventKind::SetPresentValues:
        return "set_present_values";
    case EventKind::BcbToggle:
        return "bcb_toggle";
    // Non-command kinds never reach a blanket reject() arm; an empty verb
    // keeps command_verb total without inventing a literal.
    case EventKind::Enable:
    case EventKind::Disable:
    case EventKind::RaiseError:
    case EventKind::ClearError:
    case EventKind::QueryState:
    case EventKind::BspEvent:
    case EventKind::BspMeasurement:
    case EventKind::EvInfo:
    case EventKind::SlacState:
    case EventKind::IsoNegotiation:
    case EventKind::IsoAcMaxCurrent:
    case EventKind::IsoAcTargetPower:
    case EventKind::IsoStopFromCharger:
    case EventKind::IsoV2GFinished:
    case EventKind::IsoDcPowerOn:
    case EventKind::IsoPauseFromCharger:
    case EventKind::IsoPowerDeliveryStopped:
    case EventKind::DcEvseLimits:
    case EventKind::DcEvsePresentCurrent:
    case EventKind::DcInletVoltage:
    case EventKind::DcEvsePresentVoltage:
    case EventKind::IsoDerNegotiated:
    case EventKind::IsoDerControl:
    case EventKind::InletLockUpdate:
    case EventKind::IsoWeldingDetectionFailed:
    case EventKind::BeginSession:
    case EventKind::StateDeadline:
    case EventKind::InternalFault:
    case EventKind::Shutdown:
        return "";
    }
    // -Werror=switch makes a missing case a compile error; this satisfies
    // control-flow analysis for an out-of-range cast value.
    return "";
}

std::optional<API_types::ev_controller::IsoSessionEventKind> iso_session_event_kind(const Event& ev) {
    using ISEK = API_types::ev_controller::IsoSessionEventKind;
    switch (kind_of(ev)) {
    case EventKind::IsoNegotiation: {
        const auto& value = std::get<IsoNegotiationEvt>(ev.payload).value;
        if (const auto* milestone = std::get_if<IsoMilestone>(&value);
            milestone && *milestone == IsoMilestone::PowerReady)
            return ISEK::PowerReady;
        return std::nullopt;
    }
    case EventKind::IsoDcPowerOn:
        return ISEK::DcPowerOn;
    case EventKind::IsoStopFromCharger:
        return ISEK::StopFromCharger;
    case EventKind::IsoPauseFromCharger:
        return ISEK::PauseFromCharger;
    case EventKind::IsoV2GFinished:
        return ISEK::V2GFinished;
    default:
        return std::nullopt;
    }
}

} // namespace module
