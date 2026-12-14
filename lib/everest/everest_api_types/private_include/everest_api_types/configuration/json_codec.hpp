// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include "nlohmann/json_fwd.hpp"
#include <everest_api_types/configuration/API.hpp>

namespace everest::lib::API::V1_0::types::configuration {

using json = nlohmann::json;

void to_json(json& j, MarkActiveSlotResultEnum const& k) noexcept;
void from_json(const json& j, MarkActiveSlotResultEnum& k);

void to_json(json& j, DeleteSlotResultEnum const& k) noexcept;
void from_json(const json& j, DeleteSlotResultEnum& k);

void to_json(json& j, ConfigurationParameterUpdateResultEnum const& k) noexcept;
void from_json(const json& j, ConfigurationParameterUpdateResultEnum& k);

void to_json(json& j, ActiveSlotStatusEnum const& k) noexcept;
void from_json(const json& j, ActiveSlotStatusEnum& k);

void to_json(json& j, ConfigurationParameterDatatype const& k) noexcept;
void from_json(const json& j, ConfigurationParameterDatatype& k);

void to_json(json& j, ConfigurationParameterMutability const& k) noexcept;
void from_json(const json& j, ConfigurationParameterMutability& k);

void to_json(json& j, GetConfigurationStatusEnum const& k) noexcept;
void from_json(const json& j, GetConfigurationStatusEnum& k);

void to_json(json& j, ConfigurationParameterGetResultEnum const& k) noexcept;
void from_json(const json& j, ConfigurationParameterGetResultEnum& k);

void to_json(json& j, ConfigMetadata const& k) noexcept;
void from_json(const json& j, ConfigMetadata& k);

void to_json(json& j, ListSlotIdsResult const& k) noexcept;
void from_json(const json& j, ListSlotIdsResult& k);

void to_json(json& j, GetActiveSlotIdResult const& k) noexcept;
void from_json(const json& j, GetActiveSlotIdResult& k);

void to_json(json& j, MarkActiveSlotResult const& k) noexcept;
void from_json(const json& j, MarkActiveSlotResult& k);

void to_json(json& j, DeleteSlotResult const& k) noexcept;
void from_json(const json& j, DeleteSlotResult& k);

void to_json(json& j, DuplicateSlotResult const& k) noexcept;
void from_json(const json& j, DuplicateSlotResult& k);

void to_json(json& j, LoadFromYamlResult const& k) noexcept;
void from_json(const json& j, LoadFromYamlResult& k);

void to_json(json& j, ConfigurationParameterIdentifier const& k) noexcept;
void from_json(const json& j, ConfigurationParameterIdentifier& k);

void to_json(json& j, ConfigurationParameterUpdate const& k) noexcept;
void from_json(const json& j, ConfigurationParameterUpdate& k);

void to_json(json& j, ConfigurationParameterUpdateRequest const& k) noexcept;
void from_json(const json& j, ConfigurationParameterUpdateRequest& k);

void to_json(json& j, ConfigurationParameterUpdateRequestResult const& k) noexcept;
void from_json(const json& j, ConfigurationParameterUpdateRequestResult& k);

void to_json(json& j, OriginOfChange const& k) noexcept;
void from_json(const json& j, OriginOfChange& k);

void to_json(json& j, GetConfigurationParameterRequest const& k) noexcept;
void from_json(const json& j, GetConfigurationParameterRequest& k);

void to_json(json& j, ConfigurationParameterGetValueResult const& k) noexcept;
void from_json(const json& j, ConfigurationParameterGetValueResult& k);

void to_json(json& j, GetConfigurationParameterResult const& k) noexcept;
void from_json(const json& j, GetConfigurationParameterResult& k);

void to_json(json& j, ActiveSlotUpdateNotice const& k) noexcept;
void from_json(const json& j, ActiveSlotUpdateNotice& k);

void to_json(json& j, ConfigurationParameterUpdateResultRecord const& k) noexcept;
void from_json(const json& j, ConfigurationParameterUpdateResultRecord& k);

void to_json(json& j, ConfigurationParameterUpdateNotice const& k) noexcept;
void from_json(const json& j, ConfigurationParameterUpdateNotice& k);

void to_json(json& j, Mapping const& k) noexcept;
void from_json(const json& j, Mapping& k);

void to_json(json& j, ImplMapping const& k) noexcept;
void from_json(const json& j, ImplMapping& k);

void to_json(json& j, ModuleTierMappings const& k) noexcept;
void from_json(const json& j, ModuleTierMappings& k);

void to_json(json& j, ReqFulfillment const& k) noexcept;
void from_json(const json& j, ReqFulfillment& k);

void to_json(json& j, ModuleConnection const& k) noexcept;
void from_json(const json& j, ModuleConnection& k);

void to_json(json& j, ConfigurationParameterCharacteristics const& k) noexcept;
void from_json(const json& j, ConfigurationParameterCharacteristics& k);

void to_json(json& j, ConfigurationParameter const& k) noexcept;
void from_json(const json& j, ConfigurationParameter& k);

void to_json(json& j, ImplementationConfigurationParameter const& k) noexcept;
void from_json(const json& j, ImplementationConfigurationParameter& k);

void to_json(json& j, TelemetryConfig const& k) noexcept;
void from_json(const json& j, TelemetryConfig& k);

void to_json(json& j, ModuleConfigAccess const& k) noexcept;
void from_json(const json& j, ModuleConfigAccess& k);

void to_json(json& j, ConfigAccess const& k) noexcept;
void from_json(const json& j, ConfigAccess& k);

void to_json(json& j, ConfigAccessControl const& k) noexcept;
void from_json(const json& j, ConfigAccessControl& k);

void to_json(json& j, ModuleConfiguration const& k) noexcept;
void from_json(const json& j, ModuleConfiguration& k);

void to_json(json& j, GetConfigurationResult const& k) noexcept;
void from_json(const json& j, GetConfigurationResult& k);

void to_json(json& j, MarkActiveSlotRequest const& k) noexcept;
void from_json(const json& j, MarkActiveSlotRequest& k);

void to_json(json& j, DeleteSlotRequest const& k) noexcept;
void from_json(const json& j, DeleteSlotRequest& k);

void to_json(json& j, DuplicateSlotRequest const& k) noexcept;
void from_json(const json& j, DuplicateSlotRequest& k);

void to_json(json& j, LoadFromYamlRequest const& k) noexcept;
void from_json(const json& j, LoadFromYamlRequest& k);

void to_json(json& j, SetDescriptionRequest const& k) noexcept;
void from_json(const json& j, SetDescriptionRequest& k);

void to_json(json& j, SetDescriptionResult const& k) noexcept;
void from_json(const json& j, SetDescriptionResult& k);

void to_json(json& j, GetConfigurationRequest const& k) noexcept;
void from_json(const json& j, GetConfigurationRequest& k);

void to_json(json& j, ConfigParameterDefinition const& k) noexcept;
void from_json(const json& j, ConfigParameterDefinition& k);

void to_json(json& j, Implementation const& k) noexcept;
void from_json(const json& j, Implementation& k);

void to_json(json& j, Requirement const& k) noexcept;
void from_json(const json& j, Requirement& k);

void to_json(json& j, ModuleMetadata const& k) noexcept;
void from_json(const json& j, ModuleMetadata& k);

void to_json(json& j, ModuleManifest const& k) noexcept;
void from_json(const json& j, ModuleManifest& k);

void to_json(json& j, GetModulesRequest const& k) noexcept;
void from_json(const json& j, GetModulesRequest& k);

void to_json(json& j, GetModulesResult const& k) noexcept;
void from_json(const json& j, GetModulesResult& k);

void to_json(json& j, GetModuleNamesResult const& k) noexcept;
void from_json(const json& j, GetModuleNamesResult& k);

void to_json(json& j, ConnectionTarget const& k) noexcept;
void from_json(const json& j, ConnectionTarget& k);

void to_json(json& j, ModuleConnectionDefinition const& k) noexcept;
void from_json(const json& j, ModuleConnectionDefinition& k);

void to_json(json& j, ParameterValue const& k) noexcept;
void from_json(const json& j, ParameterValue& k);

void to_json(json& j, ImplementationParameterValues const& k) noexcept;
void from_json(const json& j, ImplementationParameterValues& k);

void to_json(json& j, ModuleDefinition const& k) noexcept;
void from_json(const json& j, ModuleDefinition& k);

void to_json(json& j, LoadFromModulesRequest const& k) noexcept;
void from_json(const json& j, LoadFromModulesRequest& k);

void to_json(json& j, LoadFromModulesResult const& k) noexcept;
void from_json(const json& j, LoadFromModulesResult& k);

} // namespace everest::lib::API::V1_0::types::configuration
