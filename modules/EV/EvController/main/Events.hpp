// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <chrono>
#include <everest_api_types/ev_controller/API.hpp>
#include <generated/types/board_support_common.hpp>
#include <generated/types/connector_lock.hpp>
#include <generated/types/ev_board_support.hpp>
#include <generated/types/evse_manager.hpp>
#include <generated/types/iso15118.hpp>
#include <utils/date.hpp>
#include <utils/error.hpp>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace module {

namespace API_types = everest::lib::API::V1_0::types;

// kind_of derives the event kind from its payload, so the two always agree.
enum class EventKind : std::uint8_t {
    Enable,
    Disable,
    ResetCar,
    ForceUnlock,
    SetBehaviors,
    PatchCar,
    StopSession,
    PauseSession,
    ResumeSession,
    SetChargingCurrent,
    SetPresentValues,
    BcbToggle,
    RaiseError, // out-of-band error raise, routed onto the loop thread
    ClearError, // out-of-band error clear, routed onto the loop thread
    QueryState, // pull-model state discovery for late subscribers
    BspEvent,
    BspMeasurement,
    EvInfo,
    SlacState,
    IsoNegotiation,
    IsoAcMaxCurrent,
    IsoAcTargetPower,
    IsoStopFromCharger,
    IsoV2GFinished,
    IsoDcPowerOn,
    IsoPauseFromCharger,
    IsoPowerDeliveryStopped,
    DcEvseLimits,
    DcEvsePresentCurrent,
    DcEvsePresentVoltage,
    DcInletVoltage,
    IsoDerNegotiated,
    IsoDerControl,
    IsoWeldingDetectionFailed,
    InletLockUpdate,
    InternalFault,
    BeginSession,
    StateDeadline,
    Shutdown,
};

// Empty tag types for the events that carry no payload. Named `XxxCmd` for
// external commands and `XxxEvt` for peer/internal events.
struct EnableCmd {};
struct DisableCmd {};
// `abort` selects an immediate V2G termination over the SessionStop exchange.
// The MQTT stop_session payload selects it; internal stop requests default
// to a clean stop.
struct StopSessionCmd {
    bool abort{false};
};
struct PauseSessionCmd {};
struct ResumeSessionCmd {};
struct InternalFault {
    API_types::ev_controller::FaultType type{API_types::ev_controller::FaultType::Internal};
    std::optional<std::string> message;
};
struct QueryStateCmd {};
struct InletLockUpdate {
    enum class Error {
        LockFailed,
        UnlockFailed,
        LockCleared,
        UnlockCleared
    };
    std::variant<std::monostate, ::types::connector_lock::LockState, Error> value;
    std::chrono::steady_clock::time_point observed_at{std::chrono::steady_clock::now()};
};
enum class IsoMilestone {
    PowerReady,
    PowerDeliveryStartSent,
    VoltageRejected,
    SessionStopAcknowledged,
    SessionEstablished,
    DcSessionEstablished
};
struct IsoNegotiationEvt {
    std::variant<IsoMilestone, API_types::ev_controller::Substate, API_types::ev_controller::Selected,
                 API_types::ev_controller::MismatchReason>
        value{IsoMilestone::PowerReady};
    std::optional<int> ac_phases{};
};
// AC EVSE-communicated limit forwards. Unlike the other ISO edge events
// these carry a payload: the most recent ac_evse_max_current value, and
// the ac_evse_target_power struct from which a per-phase current is
// derived. The FSM clamps the applied charge current against them.
struct IsoAcMaxCurrentEvt {
    float max_current_a{0.0f};
};
struct IsoAcTargetPowerEvt {
    ::types::iso15118::AcTargetPower target_power{};
};
struct IsoDerNegotiatedEvt {
    ::types::iso15118::DerNegotiatedFunctions value;
};
struct IsoDerControlEvt {
    ::types::iso15118::DerControlReceived value;
};
struct IsoStopFromChargerEvt {};
struct IsoV2GFinishedEvt {};
struct IsoDcPowerOnEvt {};
struct IsoPauseFromChargerEvt {};
// The SECC accepted PowerDelivery(Stop): the EV may open its contactor and set CP B.
struct IsoPowerDeliveryStoppedEvt {};
// The EV gave up on welding detection; the session ends with its own IsoV2GFinished.
struct IsoWeldingDetectionFailedEvt {
    ::types::iso15118::WeldingDetectionFailure failure{};
};
// The current plug generation, so an event queued before a replug is ignored.
struct BeginSessionEvt {
    std::uint32_t plug_generation{0};
};
struct StateDeadlineEvt {};
struct ShutdownEvt {};

struct BspEventPayload {
    ::types::board_support_common::BspEvent bsp_event;
};

struct BspMeasurementPayload {
    float cp_pwm_duty_cycle;
    std::optional<float> rcd_current_mA;
    ::types::board_support_common::ProximityPilot proximity_pilot;
};

struct EvInfoPayload {
    ::types::evse_manager::EVInfo ev_info;
};

struct SlacStatePayload {
    std::string state;
};

struct DcEvseLimitsEvt {
    float current_a;
    std::optional<float> power_w;
};

// DC live present-current / present-voltage forwards from the SECC. The ISO
// 15118 session routes these into vars so the SoC integrator switches from
// open-loop fallback to closed-loop live current.
struct DcEvsePresentCurrentPayload {
    double current_a;
};

struct DcInletVoltage {
    float voltage_V;
    std::string timestamp;
};

struct DcEvsePresentVoltagePayload {
    double voltage_v;
};

// Parsed `raise_error` / `clear_error` command args. The MQTT-thread command
// router decodes the payload and enqueues one of these so the actual
// p_main error interaction happens on the loop thread, which owns all
// peer/error publishing. Carrying the parsed fields (not the raw payload)
// keeps the loop-thread side free of any JSON decoding.
struct RaiseErrorCmd {
    std::string type;
    std::string sub_type;
    std::string message;
    Everest::error::Severity severity{Everest::error::Severity::High};
};

struct ClearErrorCmd {
    std::string type;
    std::optional<std::string> sub_type;
};

using EventPayload =
    std::variant<EnableCmd, DisableCmd, API_types::ev_controller::ResetCar, API_types::ev_controller::ForceUnlock,
                 API_types::ev_controller::BehaviorsPatch,
                 API_types::ev_controller::CarProfilePatch, StopSessionCmd, PauseSessionCmd, ResumeSessionCmd,
                 API_types::ev_controller::SetChargingCurrentParams, API_types::ev_controller::SetPresentValuesParams,
                 InternalFault, API_types::ev_controller::BcbToggleParams, RaiseErrorCmd, ClearErrorCmd, QueryStateCmd,
                 BspEventPayload, BspMeasurementPayload, EvInfoPayload, SlacStatePayload, IsoNegotiationEvt,
                 IsoAcMaxCurrentEvt, IsoAcTargetPowerEvt, IsoStopFromChargerEvt, IsoV2GFinishedEvt, IsoDcPowerOnEvt,
                 IsoPauseFromChargerEvt, IsoPowerDeliveryStoppedEvt, DcEvseLimitsEvt, DcEvsePresentCurrentPayload,
                 DcEvsePresentVoltagePayload, DcInletVoltage, IsoDerNegotiatedEvt, IsoDerControlEvt,
                 IsoWeldingDetectionFailedEvt, InletLockUpdate, BeginSessionEvt, StateDeadlineEvt, ShutdownEvt>;

// One variant alternative per EventKind value. If a future alternative is
// added without a matching EventKind (or vice versa) this fails to compile.
static_assert(std::variant_size_v<EventPayload> == static_cast<std::size_t>(EventKind::Shutdown) + 1,
              "EventPayload alternatives and EventKind values must stay in lockstep");

namespace detail {
// Build the default payload for an event kind.
EventPayload default_payload_for(EventKind kind);
} // namespace detail

struct BoardEventTime {
    static std::chrono::nanoseconds time_since_boot();
    std::chrono::nanoseconds since_boot{time_since_boot()};
    date::utc_clock::time_point utc{date::utc_clock::now()};
};

struct Event {
    EventPayload payload;
    std::optional<std::uint32_t> curve_generation;
    BoardEventTime observed_at;
    // The in-process ISO 15118 session that produced this event, or 0 when no session did.
    // The loop admits a session's event only while that session is the live one.
    std::uint32_t iso_session{0};

    Event() : payload(EnableCmd{}) {
    }

    // Implicit so producers can `enqueue(SomePayload{})` and write
    // `Event{SomePayload{}}`.
    Event(EventPayload p) : payload(std::move(p)) {
    }

    // Construct from a discriminant alone (payload-less events, and the
    // common test pattern `Event ev{EventKind::X}; ev.payload = P{};`).
    explicit Event(EventKind kind) : payload(detail::default_payload_for(kind)) {
    }
};

// Derive the event kind from its active payload alternative.
EventKind kind_of(const Event& ev);

// MQTT command name for acknowledgments, or an empty string for other events.
std::string_view command_verb(EventKind kind);

// The externally published ISO lifecycle edge an event carries, or nullopt when it is not
// one. The harness waits on these edges, so they are published from the dispatch loop rather than
// from the states: several of them reach the state that is running in its silent-ignore arm.
std::optional<API_types::ev_controller::IsoSessionEventKind> iso_session_event_kind(const Event& ev);

} // namespace module
