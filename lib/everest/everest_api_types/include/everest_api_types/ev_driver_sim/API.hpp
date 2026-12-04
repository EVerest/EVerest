// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <cstdint>
#include <everest_api_types/evse_board_support/API.hpp>
#include <optional>
#include <string>

namespace everest::lib::API::V1_0::types::ev_driver_sim {

// NOLINTBEGIN(performance-enum-size): matches trunk's API types convention
enum class WorldFault {
    DiodeFail,
    RcdError,
    CpErrorE,
    InletLockFailLock,
    InletLockFailUnlock,
    InletLockNoFeedback,
    AbruptUnplug,
};

enum class PilotState {
    Withheld,
    Passed,
};

enum class CommandAckStatus {
    Accepted,
    Rejected,
};

struct InjectFaultParams {
    WorldFault type;
    std::optional<float> rcd_mA;
    std::optional<std::string> message;
};

struct UnplugParams {
    std::optional<bool> abrupt;
};

enum class InletFault {
    FailLock,
    FailUnlock,
    NoFeedback,
};

struct ClearFaultParams {
    std::optional<InletFault> type;
};

struct WorldState {
    PilotState pilot;
    std::optional<WorldFault> fault;
    std::optional<bool> inlet_locked{};
    std::optional<evse_board_support::LockState> inlet_lock_state{};
};

struct CommandAck {
    std::string command;
    CommandAckStatus status;
    std::optional<std::string> message; // JSON key "reason", shared with ev_controller acknowledgements.
};

enum class ScenarioName {
    AcIecBasic,
    AcIecPauseResume,
    AcIsoBasic,
    AcIsoD20Basic,
    DcIsoBasic,
    DcIsoD20Basic,
    DcIsoPauseResume,
    DcIsoBpt,
    DcIsoMcs,
    DiodeFailSmoke,
    AcIecRampUp,
    DcIsoTaper,
};

struct ScenarioTimingOverrides {
    std::optional<int32_t> pause_at_ms;
    std::optional<int32_t> resume_at_ms;
    std::optional<int32_t> stop_after_ms;
    std::optional<int32_t> fault_at_ms;
    std::optional<int32_t> clear_fault_at_ms;
};

struct RunScenarioParams {
    ScenarioName name;
    std::optional<ScenarioTimingOverrides> timing;
};

enum class ScenarioEventKind {
    Started,
    StepFired,
    Finished,
    Rejected,
};
// NOLINTEND(performance-enum-size)

struct ScenarioEvent {
    ScenarioName name;
    ScenarioEventKind kind;
    std::optional<std::string> message;
};

} // namespace everest::lib::API::V1_0::types::ev_driver_sim
