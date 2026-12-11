// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace everest::lib::API::V1_0::types::configuration {

enum class MarkActiveSlotResultEnum {
    Success,
    NoChangeRequired,
    DoesNotExist,
    Failed,
    AccessDenied
};

enum class DeleteSlotResultEnum {
    Success,
    CannotDeleteActiveSlot,
    DoesNotExist,
    Failed,
    AccessDenied
};

enum class ConfigurationParameterUpdateResultEnum {
    Applied,
    WillApplyOnRestart,
    DoesNotExist,
    RetryLater,
    AccessDenied,
    Rejected,
};

enum class ActiveSlotStatusEnum {
    Running,
    Stopped,
    Starting,
    Stopping,
    FailedToStart,
    RestartTriggered,
};

enum class ConfigurationParameterDatatype {
    String,
    Decimal,
    Integer,
    Boolean,
    Unknown,
};

enum class ConfigurationParameterMutability {
    ReadOnly,
    ReadWrite,
    WriteOnly,
};

enum class GetConfigurationStatusEnum {
    Success,
    SlotDoesNotExist,
    Failed
};

enum class ConfigurationParameterGetResultEnum {
    OK,
    DoesNotExist,
};

struct ConfigMetadata {
    int32_t slot_id;
    std::string last_updated;
    std::optional<std::string> description;
    std::optional<std::string> config_file_path;
};

struct ListSlotIdsResult {
    std::vector<ConfigMetadata> slots;
};

struct GetActiveSlotIdResult {
    std::optional<int32_t> active_slot_id;
    std::optional<int32_t> next_boot_slot_id;
};

struct MarkActiveSlotResult {
    MarkActiveSlotResultEnum result;
};

struct DeleteSlotResult {
    DeleteSlotResultEnum result;
};

struct DuplicateSlotResult {
    bool success;
    std::optional<int32_t> slot_id;
};

struct LoadFromYamlResult {
    bool success;
    std::string error_message;
    std::optional<int32_t> slot_id;
};

struct SetDescriptionRequest {
    int32_t slot_id;
    std::string description;
};
struct SetDescriptionResult {
    bool success;
};

struct ConfigurationParameterIdentifier {
    std::string module_id;
    std::string parameter_name;
    std::optional<std::string> implementation_id;
};

struct ConfigurationParameterUpdate {
    ConfigurationParameterIdentifier cfg_param_id;
    std::string value;
};

struct ConfigurationParameterUpdateRequest {
    int32_t slot_id;
    std::vector<ConfigurationParameterUpdate> parameter_updates;
};

struct ConfigurationParameterUpdateRequestResult {
    std::vector<ConfigurationParameterUpdateResultEnum> results;
};

struct OriginOfChange {
    bool external;
    std::optional<std::string> identifier;
};

struct ActiveSlotUpdateNotice {
    std::string tstamp;
    int32_t active_slot_id;
    std::optional<int32_t> next_boot_slot_id;
    ActiveSlotStatusEnum status;
};

struct ConfigurationParameterUpdateResultRecord {
    ConfigurationParameterUpdate update;
    ConfigurationParameterUpdateResultEnum result;
};

struct ConfigurationParameterUpdateNotice {
    std::string tstamp;
    int32_t slot_id;
    std::vector<ConfigurationParameterUpdateResultRecord> update_results;
    OriginOfChange origin;
};

struct Mapping {
    int32_t evse;
    std::optional<int32_t> connector;
};

struct ImplMapping {
    std::string implementation_id;
    Mapping mapping;
};

struct ModuleTierMappings {
    std::optional<Mapping> module;
    std::vector<ImplMapping> implementations;
};

struct ReqFulfillment {
    std::string module_id;
    std::string implementation_id;
    int32_t index;
};

struct ModuleConnection {
    std::string requirement_id;
    std::vector<ReqFulfillment> fulfillments;
};

struct ConfigurationParameterCharacteristics {
    ConfigurationParameterDatatype datatype;
    ConfigurationParameterMutability mutability;
    std::optional<std::string> unit;
    std::optional<int32_t> min_value;
    std::optional<int32_t> max_value;
};

struct ConfigurationParameter {
    std::string name;
    std::string value;
    ConfigurationParameterCharacteristics characteristics;
};

struct GetConfigurationParameterRequest {
    int32_t slot_id;
    std::vector<ConfigurationParameterIdentifier> parameters;
    std::optional<bool> force_read_from_db;
};

struct ConfigurationParameterGetValueResult {
    ConfigurationParameterGetResultEnum status;
    std::optional<ConfigurationParameter> parameter;
};

struct GetConfigurationParameterResult {
    GetConfigurationStatusEnum status;
    std::optional<std::vector<ConfigurationParameterGetValueResult>> parameter_values;
};

struct ImplementationConfigurationParameter {
    std::string implementation_id;
    std::vector<ConfigurationParameter> configuration_parameters;
};

struct TelemetryConfig {
    int32_t id;
};

struct ModuleConfigAccess {
    std::string module_id;
    bool allow_read;
    bool allow_write;
    bool allow_set_read_only;
};

struct ConfigAccess {
    bool allow_global_read;
    bool allow_global_write;
    bool allow_set_read_only;
    std::vector<ModuleConfigAccess> module_config_access;
};

struct ConfigAccessControl {
    std::optional<ConfigAccess> config;
};

struct ModuleConfiguration {
    std::string module_id;
    std::string module_name;
    std::vector<ModuleConnection> connections;
    ModuleTierMappings mapping;
    std::vector<ConfigurationParameter> module_configuration_parameters;
    std::vector<ImplementationConfigurationParameter> implementation_configuration_parameters;
    bool standalone;
    bool telemetry_enabled;
    std::optional<TelemetryConfig> telemetry_config;
    ConfigAccessControl config_access;
};

struct GetConfigurationResult {
    GetConfigurationStatusEnum status;
    std::optional<std::vector<ModuleConfiguration>> module_configurations;
};

struct MarkActiveSlotRequest {
    int32_t slot_id;
};

struct DeleteSlotRequest {
    int32_t slot_id;
};

struct DuplicateSlotRequest {
    int32_t slot_id;
    std::optional<std::string> new_description;
};

struct LoadFromYamlRequest {
    std::string raw_yaml;
    std::optional<int32_t> slot_id;
    std::optional<std::string> description;
};

struct GetConfigurationRequest {
    int32_t slot_id;
    std::optional<bool> force_read_from_db;
};

struct ConfigParameterDefinition {
    std::string name;
    ConfigurationParameterDatatype datatype;
    ConfigurationParameterMutability mutability;
    std::string description;
    std::string schema; // serialized JSON object; a JSON object on the wire
    std::optional<std::string> default_value;
};

struct Implementation {
    std::string implementation_id;
    std::string interface;
    std::string description;
    std::vector<ConfigParameterDefinition> config;
};

struct Requirement {
    std::string requirement_id;
    std::string interface;
    int32_t min_connections;
    int32_t max_connections;
};

struct ModuleMetadata {
    std::string license;
    std::vector<std::string> authors;
    std::optional<std::string> base_license;
};

struct ModuleManifest {
    std::string module_name;
    std::string description;
    ModuleMetadata metadata;
    std::vector<Implementation> provides;
    std::vector<Requirement> requirements;
    std::vector<ConfigParameterDefinition> config;
    bool enable_external_mqtt;
    bool enable_telemetry;
    bool enable_global_errors;
    std::optional<std::vector<std::string>> capabilities;
};

struct GetModulesRequest {
    std::optional<std::vector<std::string>> module_names;
};

struct GetModulesResult {
    std::vector<ModuleManifest> modules;
};

struct GetModuleNamesResult {
    std::vector<std::string> module_names;
};

struct ConnectionTarget {
    std::string module_id;
    std::string implementation_id;
};

struct ModuleConnectionDefinition {
    std::string requirement_id;
    std::vector<ConnectionTarget> fulfillments;
};

struct ParameterValue {
    std::string name;
    std::string value;
};

struct ImplementationParameterValues {
    std::string implementation_id;
    std::vector<ParameterValue> parameters;
};

struct ModuleDefinition {
    std::string module_id;
    std::string module_name;
    std::optional<std::vector<ModuleConnectionDefinition>> connections;
    std::optional<ModuleTierMappings> mapping;
    std::optional<std::vector<ParameterValue>> module_parameters;
    std::optional<std::vector<ImplementationParameterValues>> implementation_parameters;
    std::optional<bool> standalone;
    std::optional<ConfigAccessControl> config_access;
};

struct LoadFromModulesRequest {
    std::vector<ModuleDefinition> modules;
    std::optional<int32_t> slot_id;
    std::optional<std::string> description;
};

struct LoadFromModulesResult {
    bool success;
    std::string error_message;
    std::optional<int32_t> slot_id;
};

} // namespace everest::lib::API::V1_0::types::configuration
