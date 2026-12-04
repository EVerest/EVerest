// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "ev_driver_sim/codec.hpp"
#include "ev_driver_sim/API.hpp"
#include "ev_driver_sim/json_codec.hpp"
#include "nlohmann/json.hpp"
#include "utilities/constants.hpp"
#include "utilities/json_codec_helpers.hpp"
#include <string>
#include <string_view>

namespace everest::lib::API::V1_0::types::ev_driver_sim {

WorldFault world_fault(InletFault value) {
    switch (value) {
    case InletFault::FailLock:
        return WorldFault::InletLockFailLock;
    case InletFault::FailUnlock:
        return WorldFault::InletLockFailUnlock;
    case InletFault::NoFeedback:
        return WorldFault::InletLockNoFeedback;
    }
    throw std::out_of_range("unknown inlet fault");
}

std::string serialize(InletFault val) {
    return serialize(world_fault(val));
}

std::string serialize(WorldFault val) {
    return nlohmann::json(val).dump(json_indent);
}

std::string serialize(PilotState val) {
    return nlohmann::json(val).dump(json_indent);
}

std::string serialize(CommandAckStatus val) {
    return nlohmann::json(val).dump(json_indent);
}

// NOLINTBEGIN(bugprone-exception-escape): matches trunk's API types convention
std::string serialize(InjectFaultParams const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}

std::string serialize(UnplugParams const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}

std::string serialize(ClearFaultParams const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}

std::string serialize(WorldState const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}

std::string serialize(CommandAck const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}
// NOLINTEND(bugprone-exception-escape)

std::ostream& operator<<(std::ostream& os, InletFault const& val) {
    return os << serialize(val);
}

std::ostream& operator<<(std::ostream& os, WorldFault const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, PilotState const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, CommandAckStatus const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, InjectFaultParams const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, UnplugParams const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, ClearFaultParams const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, WorldState const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, CommandAck const& val) {
    os << serialize(val);
    return os;
}

template <> InletFault deserialize(std::string_view val) {
    return utilities::parse_json<InletFault>(val);
}

template <> WorldFault deserialize(std::string_view val) {
    return utilities::parse_json<WorldFault>(val);
}

template <> PilotState deserialize(std::string_view val) {
    return utilities::parse_json<PilotState>(val);
}

template <> CommandAckStatus deserialize(std::string_view val) {
    return utilities::parse_json<CommandAckStatus>(val);
}

template <> InjectFaultParams deserialize(std::string_view val) {
    return utilities::parse_json<InjectFaultParams>(val);
}

template <> UnplugParams deserialize(std::string_view val) {
    return utilities::parse_json<UnplugParams>(val);
}

template <> ClearFaultParams deserialize(std::string_view val) {
    return utilities::parse_json<ClearFaultParams>(val);
}

template <> WorldState deserialize(std::string_view val) {
    return utilities::parse_json<WorldState>(val);
}

template <> CommandAck deserialize(std::string_view val) {
    return utilities::parse_json<CommandAck>(val);
}

std::string serialize(ScenarioName val) {
    return nlohmann::json(val).dump(json_indent);
}

// NOLINTBEGIN(bugprone-exception-escape): matches trunk's API types convention
std::string serialize(ScenarioTimingOverrides const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}

std::string serialize(RunScenarioParams const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}
// NOLINTEND(bugprone-exception-escape)

std::ostream& operator<<(std::ostream& os, ScenarioName const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, ScenarioTimingOverrides const& val) {
    os << serialize(val);
    return os;
}

std::ostream& operator<<(std::ostream& os, RunScenarioParams const& val) {
    os << serialize(val);
    return os;
}

template <> ScenarioName deserialize(std::string_view val) {
    return utilities::parse_json<ScenarioName>(val);
}

template <> ScenarioTimingOverrides deserialize(std::string_view val) {
    return utilities::parse_json<ScenarioTimingOverrides>(val);
}

template <> RunScenarioParams deserialize(std::string_view val) {
    return utilities::parse_json<RunScenarioParams>(val);
}

std::string serialize(ScenarioEventKind val) {
    return nlohmann::json(val).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, ScenarioEventKind const& val) {
    os << serialize(val);
    return os;
}
template <> ScenarioEventKind deserialize(std::string_view val) {
    return utilities::parse_json<ScenarioEventKind>(val);
}
// NOLINTNEXTLINE(bugprone-exception-escape): matches trunk's API types convention
std::string serialize(ScenarioEvent const& val) noexcept {
    return nlohmann::json(val).dump(json_indent);
}
std::ostream& operator<<(std::ostream& os, ScenarioEvent const& val) {
    os << serialize(val);
    return os;
}
template <> ScenarioEvent deserialize(std::string_view val) {
    return utilities::parse_json<ScenarioEvent>(val);
}

} // namespace everest::lib::API::V1_0::types::ev_driver_sim
