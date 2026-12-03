// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "ev_driver_sim/json_codec.hpp"
#include "ev_driver_sim/API.hpp"
#include "ev_driver_sim/codec.hpp"
#include "evse_board_support/json_codec.hpp"
#include "nlohmann/json.hpp"
#include "utilities/json_codec_helpers.hpp"
#include <cstdint>
#include <stdexcept>
#include <string>

namespace everest::lib::API::V1_0::types::ev_driver_sim {

using utilities::json_number;

void to_json(json& j, WorldFault const& k) {
    switch (k) {
    case WorldFault::DiodeFail:
        j = "DiodeFail";
        return;
    case WorldFault::RcdError:
        j = "RcdError";
        return;
    case WorldFault::InletLockFailLock:
        j = "inlet_lock_fail_lock";
        return;
    case WorldFault::InletLockFailUnlock:
        j = "inlet_lock_fail_unlock";
        return;
    case WorldFault::InletLockNoFeedback:
        j = "inlet_lock_no_feedback";
        return;
    case WorldFault::AbruptUnplug:
        j = "AbruptUnplug";
        return;
    case WorldFault::CpErrorE:
        j = "CpErrorE";
        return;
    }
    throw std::out_of_range("everest::lib::API::V1_0::types::ev_driver_sim::WorldFault unknown enum value");
}

void from_json(json const& j, WorldFault& k) {
    std::string s = j;
    if (s == "DiodeFail") {
        k = WorldFault::DiodeFail;
        return;
    }
    if (s == "RcdError") {
        k = WorldFault::RcdError;
        return;
    }
    if (s == "inlet_lock_fail_lock") {
        k = WorldFault::InletLockFailLock;
        return;
    }
    if (s == "inlet_lock_fail_unlock") {
        k = WorldFault::InletLockFailUnlock;
        return;
    }
    if (s == "inlet_lock_no_feedback") {
        k = WorldFault::InletLockNoFeedback;
        return;
    }
    if (s == "AbruptUnplug") {
        k = WorldFault::AbruptUnplug;
        return;
    }
    if (s == "CpErrorE") {
        k = WorldFault::CpErrorE;
        return;
    }
    throw std::out_of_range(
        "Provided string " + s +
        " could not be converted to enum of type everest::lib::API::V1_0::types::ev_driver_sim::WorldFault");
}

void to_json(json& j, PilotState const& k) {
    switch (k) {
    case PilotState::Withheld:
        j = "Withheld";
        return;
    case PilotState::Passed:
        j = "Passed";
        return;
    }
    throw std::out_of_range("everest::lib::API::V1_0::types::ev_driver_sim::PilotState unknown enum value");
}

void from_json(json const& j, PilotState& k) {
    std::string s = j;
    if (s == "Withheld") {
        k = PilotState::Withheld;
        return;
    }
    if (s == "Passed") {
        k = PilotState::Passed;
        return;
    }
    throw std::out_of_range(
        "Provided string " + s +
        " could not be converted to enum of type everest::lib::API::V1_0::types::ev_driver_sim::PilotState");
}

void to_json(json& j, CommandAckStatus const& k) {
    switch (k) {
    case CommandAckStatus::Accepted:
        j = "Accepted";
        return;
    case CommandAckStatus::Rejected:
        j = "Rejected";
        return;
    }
    throw std::out_of_range("everest::lib::API::V1_0::types::ev_driver_sim::CommandAckStatus unknown enum value");
}

void from_json(json const& j, CommandAckStatus& k) {
    std::string s = j;
    if (s == "Accepted") {
        k = CommandAckStatus::Accepted;
        return;
    }
    if (s == "Rejected") {
        k = CommandAckStatus::Rejected;
        return;
    }
    throw std::out_of_range(
        "Provided string " + s +
        " could not be converted to enum of type everest::lib::API::V1_0::types::ev_driver_sim::CommandAckStatus");
}

void to_json(json& j, InjectFaultParams const& k) noexcept {
    j = json{{"type", k.type}};
    if (k.rcd_mA) {
        j["rcd_mA"] = k.rcd_mA.value();
    }
    if (k.message) {
        j["message"] = k.message.value();
    }
}

void from_json(json const& j, InjectFaultParams& k) {
    k.type = j.at("type");
    if (k.type == WorldFault::AbruptUnplug) {
        throw std::invalid_argument("AbruptUnplug is a removal event");
    }
    if (j.contains("rcd_mA")) {
        k.rcd_mA.emplace(json_number<float>(j.at("rcd_mA")));
    }
    if (j.contains("message")) {
        k.message.emplace(j.at("message").get<std::string>());
    }
}

void to_json(json& j, UnplugParams const& k) noexcept {
    j = json::object();
    if (k.abrupt) {
        j["abrupt"] = *k.abrupt;
    }
}
void from_json(const json& j, UnplugParams& k) {
    if (!j.is_object() || j.size() > j.count("abrupt")) {
        throw std::invalid_argument("bad unplug payload");
    }
    if (j.contains("abrupt")) {
        k.abrupt = j.at("abrupt").get<bool>();
    }
}
void to_json(json& j, InletFault const& k) {
    j = world_fault(k);
}

void from_json(const json& j, InletFault& k) {
    const auto fault = j.get<WorldFault>();
    if (fault == WorldFault::InletLockFailLock) {
        k = InletFault::FailLock;
    } else if (fault == WorldFault::InletLockFailUnlock) {
        k = InletFault::FailUnlock;
    } else if (fault == WorldFault::InletLockNoFeedback) {
        k = InletFault::NoFeedback;
    } else {
        throw std::invalid_argument("expected an inlet actuator fault");
    }
}

void to_json(json& j, ClearFaultParams const& k) noexcept {
    j = json::object();
    if (k.type) {
        j["type"] = *k.type;
    }
}
void from_json(const json& j, ClearFaultParams& k) {
    if (!j.is_object() || j.size() > j.count("type")) {
        throw std::invalid_argument("bad clear_fault payload");
    }
    if (j.contains("type")) {
        k.type = j.at("type").get<InletFault>();
    }
}
void to_json(json& j, WorldState const& k) noexcept {
    j = json{{"pilot", k.pilot}};
    if (k.inlet_locked) {
        j["inlet_locked"] = *k.inlet_locked;
    }
    if (k.inlet_lock_state) {
        j["inlet_lock_state"] = *k.inlet_lock_state;
    }
    if (k.fault) {
        j["fault"] = k.fault.value();
    }
}

void from_json(json const& j, WorldState& k) {
    k.pilot = j.at("pilot");
    if (j.contains("inlet_locked")) {
        k.inlet_locked = j.at("inlet_locked").get<bool>();
    }
    if (j.contains("inlet_lock_state")) {
        k.inlet_lock_state = j.at("inlet_lock_state").get<evse_board_support::LockState>();
    }
    if (j.contains("fault")) {
        k.fault.emplace(j.at("fault").get<WorldFault>());
    }
}

void to_json(json& j, CommandAck const& k) noexcept {
    j = json{{"command", k.command}, {"status", k.status}};
    if (k.message) {
        j["reason"] = k.message.value();
    }
}

void from_json(json const& j, CommandAck& k) {
    k.command = j.at("command");
    k.status = j.at("status");
    if (j.contains("reason")) {
        k.message.emplace(j.at("reason").get<std::string>());
    }
}

void to_json(json& j, ScenarioName const& k) {
    switch (k) {
    case ScenarioName::AcIecBasic:
        j = "AcIecBasic";
        return;
    case ScenarioName::AcIecPauseResume:
        j = "AcIecPauseResume";
        return;
    case ScenarioName::AcIsoBasic:
        j = "AcIsoBasic";
        return;
    case ScenarioName::AcIsoD20Basic:
        j = "AcIsoD20Basic";
        return;
    case ScenarioName::DcIsoBasic:
        j = "DcIsoBasic";
        return;
    case ScenarioName::DcIsoD20Basic:
        j = "DcIsoD20Basic";
        return;
    case ScenarioName::DcIsoPauseResume:
        j = "DcIsoPauseResume";
        return;
    case ScenarioName::DcIsoBpt:
        j = "DcIsoBpt";
        return;
    case ScenarioName::DcIsoMcs:
        j = "DcIsoMcs";
        return;
    case ScenarioName::DiodeFailSmoke:
        j = "DiodeFailSmoke";
        return;
    case ScenarioName::AcIecRampUp:
        j = "AcIecRampUp";
        return;
    case ScenarioName::DcIsoTaper:
        j = "DcIsoTaper";
        return;
    }
    throw std::out_of_range("everest::lib::API::V1_0::types::ev_driver_sim::ScenarioName unknown enum value");
}

void from_json(json const& j, ScenarioName& k) {
    std::string s = j;
    if (s == "AcIecBasic") {
        k = ScenarioName::AcIecBasic;
        return;
    }
    if (s == "AcIecPauseResume") {
        k = ScenarioName::AcIecPauseResume;
        return;
    }
    if (s == "AcIsoBasic") {
        k = ScenarioName::AcIsoBasic;
        return;
    }
    if (s == "AcIsoD20Basic") {
        k = ScenarioName::AcIsoD20Basic;
        return;
    }
    if (s == "DcIsoBasic") {
        k = ScenarioName::DcIsoBasic;
        return;
    }
    if (s == "DcIsoD20Basic") {
        k = ScenarioName::DcIsoD20Basic;
        return;
    }
    if (s == "DcIsoPauseResume") {
        k = ScenarioName::DcIsoPauseResume;
        return;
    }
    if (s == "DcIsoBpt") {
        k = ScenarioName::DcIsoBpt;
        return;
    }
    if (s == "DcIsoMcs") {
        k = ScenarioName::DcIsoMcs;
        return;
    }
    if (s == "DiodeFailSmoke") {
        k = ScenarioName::DiodeFailSmoke;
        return;
    }
    if (s == "AcIecRampUp") {
        k = ScenarioName::AcIecRampUp;
        return;
    }
    if (s == "DcIsoTaper") {
        k = ScenarioName::DcIsoTaper;
        return;
    }

    throw std::out_of_range(
        "Provided string " + s +
        " could not be converted to enum of type everest::lib::API::V1_0::types::ev_driver_sim::ScenarioName");
}

void to_json(json& j, ScenarioTimingOverrides const& k) noexcept {
    j = json::object();
    if (k.pause_at_ms) {
        j["pause_at_ms"] = k.pause_at_ms.value();
    }
    if (k.resume_at_ms) {
        j["resume_at_ms"] = k.resume_at_ms.value();
    }
    if (k.stop_after_ms) {
        j["stop_after_ms"] = k.stop_after_ms.value();
    }
    if (k.fault_at_ms) {
        j["fault_at_ms"] = k.fault_at_ms.value();
    }
    if (k.clear_fault_at_ms) {
        j["clear_fault_at_ms"] = k.clear_fault_at_ms.value();
    }
}

void from_json(json const& j, ScenarioTimingOverrides& k) {
    if (j.contains("pause_at_ms")) {
        k.pause_at_ms.emplace(json_number<int32_t>(j.at("pause_at_ms")));
    }
    if (j.contains("resume_at_ms")) {
        k.resume_at_ms.emplace(json_number<int32_t>(j.at("resume_at_ms")));
    }
    if (j.contains("stop_after_ms")) {
        k.stop_after_ms.emplace(json_number<int32_t>(j.at("stop_after_ms")));
    }
    if (j.contains("unplug_after_ms")) {
        throw std::invalid_argument("unplug_after_ms is not a scenario phase");
    }
    if (j.contains("fault_at_ms")) {
        k.fault_at_ms.emplace(json_number<int32_t>(j.at("fault_at_ms")));
    }
    if (j.contains("clear_fault_at_ms")) {
        k.clear_fault_at_ms.emplace(json_number<int32_t>(j.at("clear_fault_at_ms")));
    }
}

void to_json(json& j, RunScenarioParams const& k) noexcept {
    j = json{{"name", k.name}};
    if (k.timing) {
        j["timing"] = k.timing.value();
    }
}

void from_json(json const& j, RunScenarioParams& k) {
    k.name = j.at("name");
    if (j.contains("timing")) {
        k.timing.emplace(j.at("timing"));
    }
}

void to_json(json& j, ScenarioEventKind const& k) {
    switch (k) {
    case ScenarioEventKind::Started:
        j = "Started";
        return;
    case ScenarioEventKind::StepFired:
        j = "StepFired";
        return;
    case ScenarioEventKind::Finished:
        j = "Finished";
        return;
    case ScenarioEventKind::Rejected:
        j = "Rejected";
        return;
    }
    throw std::out_of_range("unknown ScenarioEventKind");
}
void from_json(json const& j, ScenarioEventKind& k) {
    const std::string s = j;
    if (s == "Started") {
        k = ScenarioEventKind::Started;
        return;
    }
    if (s == "StepFired") {
        k = ScenarioEventKind::StepFired;
        return;
    }
    if (s == "Finished") {
        k = ScenarioEventKind::Finished;
        return;
    }
    if (s == "Rejected") {
        k = ScenarioEventKind::Rejected;
        return;
    }
    throw std::out_of_range("unknown ScenarioEventKind: " + s);
}
void to_json(json& j, ScenarioEvent const& k) noexcept {
    j = json{{"name", k.name}, {"kind", k.kind}};
    if (k.message) {
        j["message"] = *k.message;
    }
}
void from_json(json const& j, ScenarioEvent& k) {
    k.name = j.at("name");
    k.kind = j.at("kind");
    if (j.contains("message")) {
        k.message.emplace(j.at("message").get<std::string>());
    }
}

} // namespace everest::lib::API::V1_0::types::ev_driver_sim
