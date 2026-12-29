// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <everest/logging.hpp>
#include <ocpp/common/cistring.hpp>
#include <ocpp/common/utils.hpp>
#include <ocpp/common/websocket/websocket_uri.hpp>
#include <ocpp/v16/charge_point_configuration_devicemodel.hpp>
#include <ocpp/v16/known_keys.hpp>
#include <ocpp/v16/ocpp_types.hpp>
#include <ocpp/v16/types.hpp>
#include <ocpp/v16/utils.hpp>
#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/device_model_interface.hpp>
#include <ocpp/v2/ocpp16_key_mappings.hpp>
#include <ocpp/v2/ocpp_enums.hpp>
#include <ocpp/v2/ocpp_types.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace ocpp {
// CiString has issues - no support for string_view and creates many temporary
// strings. e.g. lhs.get() returns a copy of the string ...
template <size_t L> bool operator==(const CiString<L>& lhs, const std::string_view& rhs) {
    return iequals(lhs.get(), std::string{rhs});
}
} // namespace ocpp

namespace {
using namespace ocpp;
using SetResult = v16::ChargePointConfigurationDeviceModel::SetResult;
using DeviceModelInterface = v2::DeviceModelVariablesInterface;
using SupportedFeatureProfiles = v16::SupportedFeatureProfiles;

constexpr const std::string_view cost_and_price_feature{"CostAndPrice"};
constexpr const std::string_view custom_feature{"Custom"};
constexpr const std::string_view pnc_feature{"PnC"};

// Matches the shipped OCPPCommCtrlr.NetworkProfileConnectionAttempts component-config default.
constexpr std::int32_t default_network_profile_connection_attempts{3};
// OCPP 1.6 KeyValue.value is a CiString500Type
constexpr std::size_t max_configuration_value_length{500};

constexpr v16::ConfigurationStatus convert(SetResult res) {
    switch (res) {
    case SetResult::Accepted:
        return v16::ConfigurationStatus::Accepted;
    case SetResult::Rejected:
        return v16::ConfigurationStatus::Rejected;
    case SetResult::RebootRequired:
        return v16::ConfigurationStatus::RebootRequired;
    case SetResult::NotSupportedAttributeType:
    case SetResult::UnknownComponent:
    case SetResult::UnknownVariable:
    default:
        return v16::ConfigurationStatus::NotSupported;
    }
}

// std::to_string uses "1" and "0"
constexpr const char* to_string(bool value) {
    return (value) ? "true" : "false";
}

/// \brief check if a key is valid against the supported features
inline bool ignore_key(v16::keys::valid_keys key, const std::set<v16::SupportedFeatureProfiles>& profiles,
                       v16::SupportedFeatureProfiles profile) {
    // if the profile is not valid and the key is then return true
    bool supported = profiles.find(profile) != profiles.end();
    v16::keys::sections section{v16::keys::sections::Custom};

    switch (profile) {
    case v16::SupportedFeatureProfiles::Core:
        section = v16::keys::sections::Core;
        break;
    case v16::SupportedFeatureProfiles::CostAndPrice:
        section = v16::keys::sections::CostAndPrice;
        break;
    case v16::SupportedFeatureProfiles::Custom:
        section = v16::keys::sections::Custom;
        break;
    case v16::SupportedFeatureProfiles::FirmwareManagement:
        section = v16::keys::sections::FirmwareManagement;
        break;
    case v16::SupportedFeatureProfiles::Internal:
        section = v16::keys::sections::Internal;
        break;
    case v16::SupportedFeatureProfiles::LocalAuthListManagement:
        section = v16::keys::sections::LocalAuthListManagement;
        break;
    case v16::SupportedFeatureProfiles::PnC:
        section = v16::keys::sections::PnC;
        break;
    case v16::SupportedFeatureProfiles::Reservation:
        section = v16::keys::sections::Reservation;
        break;
    case v16::SupportedFeatureProfiles::Security:
        section = v16::keys::sections::Security;
        break;
    case v16::SupportedFeatureProfiles::SmartCharging:
        section = v16::keys::sections::SmartCharging;
        break;
    case v16::SupportedFeatureProfiles::RemoteTrigger:
    default:
        break;
    }

    bool valid = v16::keys::to_section(key) == section;
    return !supported && valid;
}

/// \brief raise exception when accessing a key that doesn't exist
void raise_not_found(const std::string_view& section, const std::string_view& name) {
    EVLOG_critical << "Directly requested value for ComponentVariable that doesn't exist in the device model: "
                   << section << '.' << name;
    EVLOG_AND_THROW(
        std::runtime_error("Directly requested value for ComponentVariable that doesn't exist in the device model."));
}

// Component/Variable support ...

std::optional<bool> isReadOnly(DeviceModelInterface& storage, const v2::Component& component,
                               const v2::Variable& variable, v2::AttributeEnum attribute) {
    // known keys are checked via is_readonly() in known_keys.hpp
    // for other keys get_mutability() is used
    const auto mutability = storage.get_mutability(component, variable, attribute);
    if (!mutability) {
        return std::nullopt;
    }
    return mutability.value() == v2::MutabilityEnum::ReadOnly;
}

/// readonly when the device model mutability is ReadOnly (or unknown)
bool isReadOnly(DeviceModelInterface& storage, const v16::VariableResolver& resolver, v16::keys::valid_keys key) {
    const auto cv = resolver.known_key_to_cv(key);
    if (cv) {
        const auto mutability = storage.get_mutability(cv->first, cv->second, v2::AttributeEnum::Actual);
        return mutability.value_or(v2::MutabilityEnum::ReadOnly) == v2::MutabilityEnum::ReadOnly;
    }
    return true;
}

inline bool is_same(const ocpp::v2::RequiredComponentVariable& var, const ocpp::v2::Component& component,
                    const ocpp::v2::Variable& variable) {
    return ((var.component == component) && (var.variable == variable));
}

template <typename T>
std::optional<T> get_optional(DeviceModelInterface& storage, const v2::Component& component,
                              const v2::Variable& variable, v2::AttributeEnum attribute, bool writeOnly = false) {
    std::string value;
    const auto get_result =
        storage.get_variable(component, variable, attribute, value, writeOnly, v2::UnsetValue::NotSupported);
    if (get_result == v2::GetVariableStatusEnum::Accepted) {
        try {
            if constexpr (std::is_same_v<bool, T>) {
                return v16::ChargePointConfigurationBase::toBool(value);
            } else if constexpr (std::is_same_v<std::string, T>) {
                return value;
            } else {
                return v2::to_specific_type<T>(value);
            }
        } catch (const std::exception& ex) {
            EVLOG_warning << component.name << '[' << variable.name << "] '" << value
                          << "' to_specific_type exception: " << ex.what();
        }
    }
    return std::nullopt;
}

template <typename T, typename C>
std::optional<T> get_optional(DeviceModelInterface& storage, const C& var, v2::AttributeEnum attribute,
                              bool writeOnly = false) {
    if (var.variable) {
        return get_optional<T>(storage, var.component, var.variable.value(), attribute, writeOnly);
    }
    return std::nullopt;
}

template <typename T>
std::optional<T> get_optional(DeviceModelInterface& storage, const std::string_view& component,
                              const std::string_view& variable, v2::AttributeEnum attribute, bool writeOnly = false) {
    const v2::Component component_v{std::string{component}};
    const v2::Variable variable_v{std::string{variable}};
    return get_optional<T>(storage, component_v, variable_v, attribute, writeOnly);
}

template <typename T>
std::optional<T> get_optional(DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                              v16::keys::valid_keys key, bool writeOnly = false) {
    const auto cv = resolver.known_key_to_cv(key);
    if (!cv) {
        return std::nullopt;
    }
    if (v16::keys::is_max_limit_key(key)) {
        const auto meta = storage.get_variable_meta_data(cv->first, cv->second);
        if (meta && meta->characteristics.maxLimit) {
            if constexpr (std::is_same_v<T, std::string>) {
                return std::to_string(static_cast<std::int32_t>(meta->characteristics.maxLimit.value()));
            } else {
                return static_cast<T>(meta->characteristics.maxLimit.value());
            }
        }
        return std::nullopt;
    }
    return get_optional<T>(storage, cv->first, cv->second, v2::AttributeEnum::Actual, writeOnly);
}

template <typename T>
T inline get_value(DeviceModelInterface& storage, const v16::VariableResolver& resolver, v16::keys::valid_keys key,
                   bool allow_write_only = false) {
    const auto result = get_optional<T>(storage, resolver, key);
    if (!result) {
        raise_not_found(v16::keys::to_section_string_view(key), v16::keys::convert(key));
    }
    return result.value();
}

template <typename T, typename C>
T get_value(DeviceModelInterface& storage, const C& var, v2::AttributeEnum attribute) {
    const auto result = get_optional<T>(storage, var, attribute);
    if (!result) {
        const std::string component = var.component.name;
        std::string variable;
        if (var.variable) {
            variable = var.variable.value().name;
        }
        raise_not_found(component, variable);
    }
    return result.value();
}

template <typename T>
inline void get_value(std::optional<T>& value, DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                      v16::keys::valid_keys key, bool allow_write_only = false) {
    value = get_optional<T>(storage, resolver, key);
}

template <typename T>
inline void get_value(T& value, DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                      v16::keys::valid_keys key, bool allow_write_only = false) {
    value = get_value<T>(storage, resolver, key, allow_write_only);
}

std::optional<v16::KeyValue> get_derived_key_value_optional(DeviceModelInterface& storage,
                                                            const v16::VariableResolver& resolver,
                                                            v16::keys::valid_keys key,
                                                            std::optional<std::int32_t> connected_slot);

bool key_exists(DeviceModelInterface& storage, const v2::Component& component, const v2::Variable& variable) {
    const auto result = storage.get_variable_meta_data(component, variable);
    return result.has_value();
}

bool key_exists(DeviceModelInterface& storage, const std::string_view& component, const std::string_view& variable) {
    const v2::Component component_v{std::string{component}};
    const v2::Variable variable_v{std::string{variable}};
    return key_exists(storage, component_v, variable_v);
}

bool key_exists(DeviceModelInterface& storage, const v16::VariableResolver& resolver, v16::keys::valid_keys key) {
    const auto cv = resolver.known_key_to_cv(key);
    if (!cv) {
        return false;
    }
    return key_exists(storage, cv->first, cv->second);
}

/// \param connected_slot the slot of the CSMS connection, for the keys backed by a NetworkConfiguration slot
std::optional<v16::KeyValue> get_key_value_optional(DeviceModelInterface& storage,
                                                    const v16::VariableResolver& resolver, v16::keys::valid_keys key,
                                                    std::optional<std::int32_t> connected_slot = std::nullopt) {
    if (const auto derived = get_derived_key_value_optional(storage, resolver, key, connected_slot);
        derived.has_value()) {
        return derived;
    }

    auto get_result = get_optional<std::string>(storage, resolver, key);
    std::optional<v16::KeyValue> result;
    if (get_result) {
        v16::KeyValue kv;
        kv.key = std::move(std::string{v16::keys::convert(key)});
        kv.readonly = v16::keys::is_readonly(key) || isReadOnly(storage, resolver, key);
        kv.value = std::move(get_result.value());
        result = kv;
    }
    return result;
}

template <typename T>
v16::KeyValue get_key_value(DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                            v16::keys::valid_keys key) {
    const auto result = get_key_value_optional(storage, resolver, key);
    if (!result) {
        raise_not_found(v16::keys::to_section_string_view(key), v16::keys::convert(key));
    }
    return result.value();
}

inline v16::KeyValue get_key_value(DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                                   v16::keys::valid_keys key) {
    return get_key_value<std::string>(storage, resolver, key);
}

/// set known key to specified value; ReadOnly mutability binds the CSMS only and is checked by the
/// ChangeConfiguration.req handler
SetResult set_value(DeviceModelInterface& storage, const v2::Component& component, const v2::Variable& variable,
                    const std::string& value) {
    return storage.set_value(component, variable, v2::AttributeEnum::Actual, value, "OCPP 1.6", true);
}

SetResult set_value(DeviceModelInterface& storage, const v2::RequiredComponentVariable& var, const std::string& value) {
    auto result = SetResult::UnknownVariable;
    if (var.variable) {
        result = set_value(storage, var.component, var.variable.value(), value);
    }
    return result;
}

SetResult set_value(DeviceModelInterface& storage, const std::string_view& component, const std::string_view& variable,
                    const std::string& value) {
    const v2::Component component_v{std::string{component}};
    const v2::Variable variable_v{std::string{variable}};
    return set_value(storage, component_v, variable_v, value);
}

SetResult set_value(DeviceModelInterface& storage, const v16::VariableResolver& resolver, v16::keys::valid_keys key,
                    const std::string& value) {
    auto result = SetResult::UnknownVariable;
    const auto cv = resolver.known_key_to_cv(key);
    if (cv) {
        result = set_value(storage, cv->first, cv->second, value);
    }
    return result;
}

/// set known key to optional specified value
constexpr SetResult set_value(DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                              v16::keys::valid_keys key, const std::optional<std::string>& value) {
    // using accepted since there isn't a value to set - so not an error
    SetResult result{SetResult::Accepted};
    if (value) {
        result = set_value(storage, resolver, key, value.value());
    }
    return result;
}

using check_fn = std::function<bool(const std::string&)>;

/// set known key to specified value checking the value is valid
inline SetResult set_value(check_fn fn, DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                           v16::keys::valid_keys key, const std::string& value) {
    SetResult result{SetResult::Rejected};
    if (fn(value)) {
        result = set_value(storage, resolver, key, value);
    } else {
        EVLOG_warning << "set " << v16::keys::to_section_string_view(key) << '[' << v16::keys::convert(key)
                      << "]=" << value << " failed, invalid value";
    }
    return result;
}

/// set known key to specified value checking the key already exists
inline SetResult set_value_check(DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                                 v16::keys::valid_keys key, const std::string& value) {
    SetResult result{SetResult::UnknownVariable};
    if (key_exists(storage, resolver, key)) {
        result = set_value(storage, resolver, key, value);
    } else {
        EVLOG_warning << "set " << v16::keys::to_section_string_view(key) << '[' << v16::keys::convert(key)
                      << "]=" << value << " failed, key doesn't exist";
    }
    return result;
}

/// set known key to specified value checking the key already exists and the value is valid
inline SetResult set_value_check(check_fn fn, DeviceModelInterface& storage, const v16::VariableResolver& resolver,
                                 v16::keys::valid_keys key, const std::string& value) {
    SetResult result{SetResult::UnknownVariable};
    if (key_exists(storage, resolver, key)) {
        if (fn(value)) {
            result = set_value(storage, resolver, key, value);
        } else {
            EVLOG_warning << "set " << v16::keys::to_section_string_view(key) << '[' << v16::keys::convert(key)
                          << "]=" << value << " failed, value not valid";
        }
    } else {
        EVLOG_warning << "set " << v16::keys::to_section_string_view(key) << '[' << v16::keys::convert(key)
                      << "]=" << value << " failed, key doesn't exist";
        result = SetResult::Rejected;
    }
    return result;
}

void add_to_list(v16::utils::OrderedUniqueStringList& list, const ocpp::v2::ReportData& entry) {
    // VariableCharacteristics of valuesList are added to the set of they exist
    if (entry.variableCharacteristics) {
        std::optional<std::string> csl = entry.variableCharacteristics.value().valuesList;
        if (csl) {
            auto vec = v16::utils::from_csl(csl.value());
            for (auto& i : vec) {
                list.insert(std::move(i));
            }
        }
    } else {
        EVLOG_info << "ReportData with no variableCharacteristics: " << entry.component.name << '['
                   << entry.variable.name << ']';
    }
}

bool is_slot_usable_for_ocpp16(DeviceModelInterface& storage, int32_t slot) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto ocpp_version = get_optional<std::string>(storage, NC::get_component_variable(slot, NC::OcppVersion),
                                                        v2::AttributeEnum::Actual);
    // Unset/empty means no protocol restriction; a slot pinned to any other version is not usable for 1.6.
    return !ocpp_version.has_value() || ocpp_version->empty() || *ocpp_version == "OCPP16";
}

/// \param warn_on_invalid_token whether to log the tokens that are not slot numbers
std::vector<int32_t> get_priority_slots(DeviceModelInterface& storage, bool warn_on_invalid_token = false) {
    std::vector<int32_t> slots;
    const auto priority =
        get_optional<std::string>(storage, "OCPPCommCtrlr", "NetworkConfigurationPriority", v2::AttributeEnum::Actual);
    if (!priority.has_value()) {
        return slots;
    }
    for (const auto& token : v16::utils::split_string(',', *priority)) {
        try {
            slots.push_back(std::stoi(token));
        } catch (const std::exception& e) {
            if (warn_on_invalid_token) {
                EVLOG_warning << "Ignoring non-integer NetworkConfigurationPriority token '" << token
                              << "': " << e.what();
            }
        }
    }
    return slots;
}

/// \brief The slot the OCPP 1.6 connection keys refer to: the slot of the CSMS connection once there has been one,
/// otherwise the slot the connectivity manager dials first, the first listed slot that is usable for OCPP 1.6 and holds
/// a complete profile. ActiveNetworkProfile has a value before the first connection, so it is used only when no listed
/// slot qualifies.
int32_t select_network_slot(DeviceModelInterface& storage, std::optional<std::int32_t> connected_slot) {
    if (connected_slot.has_value()) {
        return connected_slot.value();
    }
    const auto priority_slots = get_priority_slots(storage);
    const auto first_connectable = std::find_if(priority_slots.begin(), priority_slots.end(), [&storage](int32_t slot) {
        return is_slot_usable_for_ocpp16(storage, slot) &&
               ocpp::v2::NetworkConfigurationComponentVariables::read_profile_from_device_model(storage, slot)
                   .has_value();
    });
    if (first_connectable != priority_slots.end()) {
        return *first_connectable;
    }
    const auto active_network_profile =
        get_optional<int32_t>(storage, "OCPPCommCtrlr", "ActiveNetworkProfile", v2::AttributeEnum::Actual);
    if (active_network_profile.has_value()) {
        return active_network_profile.value();
    }
    return priority_slots.empty() ? 1 : priority_slots.front();
}

// TODO(piet): the mutability of a known key is defined twice, in known_keys.cpp and in the component config. Derived
// keys only honour known_keys.cpp, so a ReadOnly NetworkConfiguration slot variable does not make SecurityProfile or
// AuthorizationKey ReadOnly for the CSMS. Make the component config the only source.
std::optional<v16::KeyValue> get_derived_key_value_optional(DeviceModelInterface& storage,
                                                            const v16::VariableResolver& resolver,
                                                            v16::keys::valid_keys key,
                                                            std::optional<std::int32_t> connected_slot) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    namespace CC = ocpp::v2::ControllerComponentVariables;

    const auto network_slot = [&]() { return select_network_slot(storage, connected_slot); };

    // Simple NC-slot-backed key: value taken directly from the active NetworkConfiguration slot.
    auto make_nc_kv = [&](const v2::ComponentVariable& cv) -> std::optional<v16::KeyValue> {
        v16::KeyValue kv;
        kv.key = std::string{v16::keys::convert(key)};
        kv.readonly = v16::keys::is_readonly(key);
        kv.value = get_optional<std::string>(storage, cv, v2::AttributeEnum::Actual);
        return kv;
    };
    // NC-slot value with SecurityCtrlr fallback for keys where the NC slot write may have been skipped.
    auto make_nc_kv_with_fallback = [&](const v2::Variable& nc_var, const v2::ComponentVariable& fallback_cv,
                                        bool writeOnly = false) -> std::optional<v16::KeyValue> {
        v16::KeyValue kv;
        kv.key = std::string{v16::keys::convert(key)};
        kv.readonly = v16::keys::is_readonly(key);
        const auto nc_val = get_optional<std::string>(storage, NC::get_component_variable(network_slot(), nc_var),
                                                      v2::AttributeEnum::Actual, writeOnly);
        kv.value = (nc_val.has_value() && !nc_val->empty())
                       ? nc_val
                       : get_optional<std::string>(storage, fallback_cv, v2::AttributeEnum::Actual, writeOnly);
        return kv;
    };

    if (key == v16::keys::valid_keys::CentralSystemURI) {
        return make_nc_kv(NC::get_component_variable(network_slot(), NC::OcppCsmsUrl));
    }
    if (key == v16::keys::valid_keys::SecurityProfile) {
        return make_nc_kv(NC::get_component_variable(network_slot(), NC::SecurityProfile));
    }
    if (key == v16::keys::valid_keys::HostName) {
        return make_nc_kv(NC::get_component_variable(network_slot(), NC::HostName));
    }
    if (key == v16::keys::valid_keys::ChargePointId) {
        return make_nc_kv_with_fallback(NC::Identity, CC::SecurityCtrlrIdentity);
    }
    if (key == v16::keys::valid_keys::AuthorizationKey) {
        return make_nc_kv_with_fallback(NC::BasicAuthPassword, CC::BasicAuthPassword, true);
    }

    if (key == v16::keys::valid_keys::ChargingScheduleAllowedChargingRateUnit) {
        const auto raw = get_optional<std::string>(storage, resolver, key);
        if (!raw.has_value()) {
            return std::nullopt;
        }
        auto tokens = v16::utils::from_csl(*raw);
        for (auto& t : tokens) {
            if (t == "A") {
                t = "Current";
            } else if (t == "W") {
                t = "Power";
            }
        }
        v16::KeyValue kv;
        kv.key = std::string{v16::keys::convert(key)};
        kv.readonly = v16::keys::is_readonly(key);
        kv.value = v16::utils::to_csl(tokens);
        return kv;
    }

    if (key != v16::keys::valid_keys::SupportedMeasurands) {
        return std::nullopt;
    }

    using namespace ocpp::v2::ControllerComponentVariables;
    const std::vector<v2::ComponentVariable> component_variables = {
        {AlignedDataMeasurands.component, AlignedDataMeasurands.variable},
        {AlignedDataTxEndedMeasurands.component, AlignedDataTxEndedMeasurands.variable},
        {SampledDataTxEndedMeasurands.component, SampledDataTxEndedMeasurands.variable},
        {SampledDataTxStartedMeasurands.component, SampledDataTxStartedMeasurands.variable},
        {SampledDataTxUpdatedMeasurands.component, SampledDataTxUpdatedMeasurands.variable},
    };

    const auto report = storage.get_custom_report_data(component_variables);
    v16::utils::OrderedUniqueStringList valid_measurands;
    for (const auto& entry : report) {
        add_to_list(valid_measurands, entry);
    }

    v16::KeyValue kv;
    kv.key = std::string{v16::keys::convert(key)};
    kv.readonly = v16::keys::is_readonly(key);

    const auto value = v16::utils::to_csl(valid_measurands.get());
    if (!value.empty()) {
        kv.value = value;
    }

    return kv;
}

} // namespace

// ----------------------------------------------------------------------------
// ChargePointConfigurationDeviceModel

namespace ocpp::v16 {

// ----------------------------------------------------------------------------
// Protected methods

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalAllowChargingProfileWithoutStartSchedule(const std::string& value) {
    return set_value_check(isBool, *storage, resolver, keys::valid_keys::AllowChargingProfileWithoutStartSchedule,
                           value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalRejectRemoteStartTransactionWithoutConnectorId(
    const std::string& value) {
    if (not getRejectRemoteStartTransactionWithoutConnectorId().has_value()) {
        return SetResult::UnknownVariable;
    }
    if (not isBool(value)) {
        return SetResult::Rejected;
    }
    return set_value_check(*storage, resolver, keys::valid_keys::RejectRemoteStartTransactionWithoutConnectorId, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalBootNotificationAfterNetworkProfileSwitch(const std::string& value) {
    if (not getBootNotificationAfterNetworkProfileSwitch().has_value()) {
        return SetResult::UnknownVariable;
    }
    if (not isBool(value)) {
        return SetResult::Rejected;
    }
    return set_value_check(*storage, resolver, keys::valid_keys::BootNotificationAfterNetworkProfileSwitch, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalRemoteStartTransactionWithoutConnectorIdFindFirst(
    const std::string& value) {
    if (not getRemoteStartTransactionWithoutConnectorIdFindFirst().has_value()) {
        return SetResult::UnknownVariable;
    }
    if (not isBool(value)) {
        return SetResult::Rejected;
    }
    return set_value_check(*storage, resolver, keys::valid_keys::RemoteStartTransactionWithoutConnectorIdFindFirst,
                           value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalReportSuspendedEVSEReasonChange(const std::string& value) {
    return set_value(isBool, *storage, resolver, keys::valid_keys::ReportSuspendedEVSEReasonChange, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCustomDisplayCostAndPrice(const std::string& value) {
    if (not isBool(value)) {
        return SetResult::Rejected;
    }
    return set_value_check(*storage, resolver, keys::valid_keys::CustomDisplayCostAndPrice, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCentralSystemURI(const std::string& value) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::OcppCsmsUrl);
    auto result = set_value(*storage, cv.component, cv.variable.value(), value);
    if (result == SetResult::Accepted) {
        EVLOG_warning << "CentralSystemURI changed to: " << value;
        result = SetResult::RebootRequired;
    }
    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCompositeScheduleDefaultLimitAmps(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::CompositeScheduleDefaultLimitAmps,
                           value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCompositeScheduleDefaultLimitWatts(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::CompositeScheduleDefaultLimitWatts,
                           value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCompositeScheduleDefaultNumberPhases(const std::string& value) {
    auto check = [](const std::string& value) {
        bool result{false};
        try {
            const auto [valid, num_phases] = is_positive_integer(value);
            result = valid;
            if (num_phases <= 0 or num_phases > 3) {
                result = false;
            }
        } catch (const std::invalid_argument& e) {
        } catch (const std::out_of_range& e) {
        }
        return result;
    };
    return set_value_check(check, *storage, resolver, keys::valid_keys::CompositeScheduleDefaultNumberPhases, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalConnectorEvseIds(const std::string& value) {
    if (!getConnectorEvseIds()) {
        return SetResult::Rejected;
    }
    if (!areValidEvseIds(value)) {
        EVLOG_warning << "Invalid ConnectorEvseIds: " << value;
        return SetResult::Rejected;
    }
    return set_value(*storage, resolver, keys::valid_keys::ConnectorEvseIds, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalIgnoredProfilePurposesOffline(const std::string& value) {
    SetResult result{SetResult::UnknownVariable};

    if (key_exists(*storage, resolver, keys::valid_keys::IgnoredProfilePurposesOffline)) {
        // check the purposes are valid
        const auto purposes = utils::from_csl(value);
        bool invalid{false};
        for (const auto& purpose : purposes) {
            try {
                conversions::string_to_charging_profile_purpose_type(purpose);
            } catch (const StringToEnumException& e) {
                EVLOG_warning << "Could not convert element of IgnoredProfilePurposesOffline: " << purpose;
                invalid = true;
                result = SetResult::Rejected;
            }
        }

        if (!invalid) {
            result =
                set_value(*storage, resolver, keys::valid_keys::IgnoredProfilePurposesOffline, utils::to_csl(purposes));
        }
    }

    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalOcspRequestInterval(const std::string& value) {
    auto check = [](const std::string& value) {
        bool result{false};
        try {
            const auto [valid, ocsp_request_interval] = is_positive_integer(value);
            result = valid;
            if (ocsp_request_interval < OCSP_REQUEST_INTERVAL_MIN) {
                result = false;
            }
        } catch (const std::invalid_argument& e) {
        } catch (const std::out_of_range& e) {
        }
        return result;
    };
    return set_value(check, *storage, resolver, keys::valid_keys::OcspRequestInterval, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalRetryBackoffRandomRange(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::RetryBackoffRandomRange, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalRetryBackoffRepeatTimes(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::RetryBackoffRepeatTimes, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalRetryBackoffWaitMinimum(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::RetryBackoffWaitMinimum, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalSeccLeafSubjectCommonName(const std::string& value) {
    SetResult result{SetResult::Rejected};
    if (value.size() >= SECC_LEAF_SUBJECT_COMMON_NAME_MIN_LENGTH &&
        value.size() <= SECC_LEAF_SUBJECT_COMMON_NAME_MAX_LENGTH) {
        result = set_value_check(*storage, resolver, keys::valid_keys::SeccLeafSubjectCommonName, value);
    } else {
        EVLOG_warning << "Attempt to set SeccLeafSubjectCommonName with invalid number of characters";
    }
    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalSeccLeafSubjectCountry(const std::string& value) {
    SetResult result{SetResult::Rejected};
    if (value.size() == SECC_LEAF_SUBJECT_COUNTRY_LENGTH) {
        result = set_value_check(*storage, resolver, keys::valid_keys::SeccLeafSubjectCountry, value);
    } else {
        EVLOG_warning << "Attempt to set SeccLeafSubjectCountry with invalid number of characters";
    }
    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalSeccLeafSubjectOrganization(const std::string& value) {
    SetResult result{SetResult::Rejected};
    if (value.size() <= SECC_LEAF_SUBJECT_ORGANIZATION_MAX_LENGTH) {
        result = set_value_check(*storage, resolver, keys::valid_keys::SeccLeafSubjectOrganization, value);
    } else {
        EVLOG_warning << "Attempt to set SeccLeafSubjectOrganization with invalid number of characters";
    }
    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalStopTransactionIfUnlockNotSupported(const std::string& value) {
    return set_value_check(isBool, *storage, resolver, keys::valid_keys::StopTransactionIfUnlockNotSupported, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalSupplyVoltage(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::SupplyVoltage, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalSwitchSecurityProfileConnectionTimeout(const std::string& value) {
    if (not getSwitchSecurityProfileConnectionTimeout().has_value()) {
        return SetResult::UnknownVariable;
    }
    if (not isPositiveInteger(value) or std::stoi(value) < 1) {
        return SetResult::Rejected;
    }
    return set_value_check(*storage, resolver, keys::valid_keys::SwitchSecurityProfileConnectionTimeout, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalVerifyCsmsAllowWildcards(const std::string& value) {
    return set_value(isBool, *storage, resolver, keys::valid_keys::VerifyCsmsAllowWildcards, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalWaitForStopTransactionsOnResetTimeout(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::WaitForStopTransactionsOnResetTimeout,
                     value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalAllowOfflineTxForUnknownId(const std::string& value) {
    return set_value_check(isBool, *storage, resolver, keys::valid_keys::AllowOfflineTxForUnknownId, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalAuthorizationCacheEnabled(const std::string& value) {
    return set_value_check(isBool, *storage, resolver, keys::valid_keys::AuthorizationCacheEnabled, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalAuthorizeRemoteTxRequests(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::AuthorizeRemoteTxRequests, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalBlinkRepeat(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::BlinkRepeat, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalClockAlignedDataInterval(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::ClockAlignedDataInterval, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalConnectionTimeOut(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::ConnectionTimeOut, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalConnectorPhaseRotation(const std::string& value) {
    auto check = [this](const auto& v) { return isConnectorPhaseRotationValid(getNumberOfConnectors(), v); };
    return set_value(check, *storage, resolver, keys::valid_keys::ConnectorPhaseRotation, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalHeartbeatInterval(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::HeartbeatInterval, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalLightIntensity(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::LightIntensity, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalLocalAuthorizeOffline(const std::string& value) {
    return set_value(isBool, *storage, resolver, keys::valid_keys::LocalAuthorizeOffline, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalLocalPreAuthorize(const std::string& value) {
    return set_value(isBool, *storage, resolver, keys::valid_keys::LocalPreAuthorize, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalMaxEnergyOnInvalidId(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::MaxEnergyOnInvalidId, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalMeterValuesAlignedData(const std::string& value) {
    SetResult result{SetResult::Rejected};

    if (isValidSupportedMeasurands(value)) {
        result = set_value(*storage, resolver, keys::valid_keys::MeterValuesAlignedData, value);
    }

    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalMeterValuesSampledData(const std::string& value) {
    SetResult result{SetResult::Rejected};

    if (isValidSupportedMeasurands(value)) {
        result = set_value(*storage, resolver, keys::valid_keys::MeterValuesSampledData, value);
    }

    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalMeterValueSampleInterval(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::MeterValueSampleInterval, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalMinimumStatusDuration(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::MinimumStatusDuration, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalResetRetries(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::ResetRetries, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalStopTransactionOnInvalidId(const std::string& value) {
    return set_value(isBool, *storage, resolver, keys::valid_keys::StopTransactionOnInvalidId, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalStopTxnAlignedData(const std::string& value) {
    SetResult result{SetResult::Rejected};

    if (isValidSupportedMeasurands(value)) {
        result = set_value(*storage, resolver, keys::valid_keys::StopTxnAlignedData, value);
    }

    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalStopTxnSampledData(const std::string& value) {
    SetResult result{SetResult::Rejected};

    if (isValidSupportedMeasurands(value)) {
        result = set_value(*storage, resolver, keys::valid_keys::StopTxnSampledData, value);
    }

    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalTransactionMessageAttempts(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::TransactionMessageAttempts, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalTransactionMessageRetryInterval(const std::string& value) {
    return set_value(isPositiveInteger, *storage, resolver, keys::valid_keys::TransactionMessageRetryInterval, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalUnlockConnectorOnEVSideDisconnect(const std::string& value) {
    return set_value(isBool, *storage, resolver, keys::valid_keys::UnlockConnectorOnEVSideDisconnect, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalWebsocketPingInterval(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::WebSocketPingInterval, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalAuthorizationKey(const std::string& value) {
    SetResult result{SetResult::Rejected};

    // TODO(piet): SecurityLog entry

    std::string str;
    if (isHexNotation(value)) {
        str = hexToString(value);
    } else {
        str = value;
    }

    if (str.size() >= AUTHORIZATION_KEY_MIN_LENGTH) {
        namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
        const auto cv = NC::get_component_variable(active_network_slot(), NC::BasicAuthPassword);
        result = set_value(*storage, cv.component, cv.variable.value(), str);
    } else {
        EVLOG_warning << "Attempt to change AuthorizationKey to value with < 8 characters";
    }

    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCpoName(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::CpoName, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalDisableSecurityEventNotifications(const std::string& value) {
    return set_value_check(*storage, resolver, keys::valid_keys::DisableSecurityEventNotifications, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalSecurityProfile(const std::string& value) {
    // TODO(piet): add boundaries for value of security profile
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::SecurityProfile);
    return set_value(*storage, cv.component, cv.variable.value(), value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalISO15118CertificateManagementEnabled(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::ISO15118CertificateManagementEnabled, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalLocalAuthListEnabled(const std::string& value) {
    SetResult result{SetResult::UnknownVariable};
    if (supported_feature_profiles.find(SupportedFeatureProfiles::LocalAuthListManagement) !=
        supported_feature_profiles.end()) {
        result = set_value(isBool, *storage, resolver, keys::valid_keys::LocalAuthListEnabled, value);
    }
    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalContractValidationOffline(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::ContractValidationOffline, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCentralContractValidationAllowed(const std::string& value) {
    return set_value_check(*storage, resolver, keys::valid_keys::CentralContractValidationAllowed, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCertSigningRepeatTimes(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::CertSigningRepeatTimes, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCertSigningWaitMinimum(const std::string& value) {
    return set_value_check(isPositiveInteger, *storage, resolver, keys::valid_keys::CertSigningWaitMinimum, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalISO15118PnCEnabled(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::ISO15118PnCEnabled, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalCustomIdleFeeAfterStop(const std::string& value) {
    return set_value(isBool, *storage, resolver, keys::valid_keys::CustomIdleFeeAfterStop, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalDefaultPrice(const std::string& value) {
    SetResult result{SetResult::Rejected};
    try {
        auto default_price = json::parse(value);

        // perform schema validation on value
        json test_value;
        test_value["CustomDisplayCostAndPrice"] = true;
        test_value["DefaultPrice"] = default_price;

        if (validate("CostAndPrice.json", test_value)) {
            result = set_value(*storage, resolver, keys::valid_keys::DefaultPrice, value);
        } else {
            EVLOG_error << "DefaultPrice is invalid: " << value;
        }
    } catch (const std::exception& e) {
        EVLOG_error << "Default price json not correct, can not store default price : " << e.what();
    }
    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalDefaultPriceText(const std::string& key, const std::string& value) {
    SetResult result{SetResult::Rejected};
    const auto default_prices = utils::split_string(',', key);
    std::string language;
    bool found{false};

    if (default_prices.size() == 2) {
        // Second value is language.
        language = default_prices.at(1);
        // Check if language is allowed. It should be in the list of config item multi language supported languages
        const auto supported_languages = getMultiLanguageSupportedLanguages();
        if (supported_languages) {
            const auto languages = utils::split_string(',', supported_languages.value());
            const auto& found_it =
                std::find_if(languages.begin(), languages.end(), [&language](const std::string& supported_language) {
                    return trim_string(supported_language) == trim_string(language);
                });

            if (found_it != languages.end()) {
                found = true;
            } else {
                EVLOG_error << "Can not set default price text for language '" << language
                            << "', because the language is currently not supported in this charging station. Supported "
                               "languages: "
                            << supported_languages.value();
            }
        } else {
            EVLOG_error << "Can not set a default price text for language '" << language
                        << "', because the config item for multi language support is not set in the config.";
        }
    } else {
        EVLOG_error << "Configuration DefaultPriceText is set, but does not contain a language (Configuration should "
                       "be something like 'DefaultPriceText,en', but is "
                    << key << ").";
    }

    if (found) {
        // add/update existing
        json default_price_json = json::object();

        // DefaultPriceText is a JSON string
        const auto& default_price_text =
            get_optional<std::string>(*storage, resolver, keys::valid_keys::DefaultPriceText);
        if (default_price_text) {
            try {
                default_price_json = json::parse(default_price_text.value());
            } catch (const std::exception& ex) {
                EVLOG_error << "Default price text json not correct, can not fetch default price text : " << ex.what();
            }
        }

        try {
            auto value_json = json::parse(value);

            // priceText is mandatory
            if (value_json.contains("priceText")) {
                value_json["language"] = language;

                if (!default_price_json.contains("priceTexts")) {
                    default_price_json["priceTexts"] = json::array();
                }

                auto& price_texts = default_price_json.at("priceTexts");

                if (price_texts.is_array()) {
                    bool language_found = false;

                    // update the information if it exists
                    for (auto& price_text : price_texts.items()) {
                        if (price_text.value().at("language").get<std::string>() == language) {
                            price_text.value() = value_json;
                            language_found = true;
                            break;
                        }
                    }
                    if (!language_found) {
                        // add new info
                        default_price_json["priceTexts"].push_back(value_json);
                    }

                    // perform schema validation on default_price
                    json test_value;
                    test_value["CustomDisplayCostAndPrice"] = true;
                    test_value["DefaultPriceText"] = default_price_json;

                    if (validate("CostAndPrice.json", test_value)) {
                        result = set_value(*storage, resolver, keys::valid_keys::DefaultPriceText,
                                           default_price_json.dump(2));
                    } else {
                        EVLOG_error << "DefaultPriceText value is invalid: " << value;
                    }
                } else {
                    EVLOG_error << "Error while setting default price: 'priceTexts' is not an array";
                }

            } else {
                EVLOG_error << "Configuration DefaultPriceText is set, but does not contain 'priceText'";
            }
        } catch (const std::exception& ex) {
            EVLOG_error << "Configuration DefaultPriceText not JSON : " << ex.what();
        }
    }

    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalDisplayTimeOffset(const std::string& value) {
    return set_value(isTimeOffset, *storage, resolver, keys::valid_keys::TimeOffset, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalLanguage(const std::string& value) {
    return set_value(*storage, resolver, keys::valid_keys::Language, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalNextTimeOffsetTransitionDateTime(const std::string& value) {
    SetResult result{SetResult::Rejected};
    DateTime dt(value);
    if (dt.to_time_point() > date::utc_clock::now()) {
        result = set_value(*storage, resolver, keys::valid_keys::NextTimeOffsetTransitionDateTime, value);
    }
    return result;
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalTimeOffsetNextTransition(const std::string& value) {
    return set_value(isTimeOffset, *storage, resolver, keys::valid_keys::TimeOffsetNextTransition, value);
}

ChargePointConfigurationDeviceModel::SetResult
ChargePointConfigurationDeviceModel::setInternalWaitForSetUserPriceTimeout(const std::string& value) {
    auto check = [](const std::string& value) {
        bool result{false};
        try {
            const auto [valid, timeout] = is_positive_integer(value);
            result = valid;
            if (timeout > MAX_WAIT_FOR_SET_USER_PRICE_TIMEOUT_MS) {
                result = false;
            }
        } catch (const std::invalid_argument& e) {
        } catch (const std::out_of_range& e) {
        }
        return result;
    };
    return set_value_check(check, *storage, resolver, keys::valid_keys::WaitForSetUserPriceTimeout, value);
}

std::string ChargePointConfigurationDeviceModel::calculateSupportedMeasurands() {
    // these are not in a single place in the V2 device model
    // - AlignedDataCtrlr->Measurands
    // - AlignedDataCtrlr->TxEndedMeasurands
    // - SampledDataCtrlr->TxEndedMeasurands
    // - SampledDataCtrlr->TxStartedMeasurands
    // - SampledDataCtrlr->TxUpdatedMeasurands

    using namespace ocpp::v2::ControllerComponentVariables;

    const std::vector<v2::ComponentVariable> component_variables = {
        {AlignedDataMeasurands.component, AlignedDataMeasurands.variable},
        {AlignedDataTxEndedMeasurands.component, AlignedDataTxEndedMeasurands.variable},
        {SampledDataTxEndedMeasurands.component, SampledDataTxEndedMeasurands.variable},
        {SampledDataTxStartedMeasurands.component, SampledDataTxStartedMeasurands.variable},
        {SampledDataTxUpdatedMeasurands.component, SampledDataTxUpdatedMeasurands.variable},
    };

    const auto report = storage->get_custom_report_data(component_variables);
    v16::utils::OrderedUniqueStringList valid_measurands;
    for (const auto& i : report) {
        add_to_list(valid_measurands, i);
    }
    return v16::utils::to_csl(valid_measurands.get());
}

// ----------------------------------------------------------------------------
// Public methods

ChargePointConfigurationDeviceModel::ChargePointConfigurationDeviceModel(
    const std::string_view& ocpp_main_path, std::unique_ptr<v2::DeviceModelVariablesInterface> device_model_interface,
    v2::Ocpp16KeyMappings custom_key_mappings, Load load_mode, RuntimeTargetOwner runtime_target_owner) :
    ChargePointConfigurationBase(ocpp_main_path),
    storage(std::move(device_model_interface)),
    custom_key_mappings(std::move(custom_key_mappings)),
    runtime_target_owner(std::move(runtime_target_owner)) {
    if (load_mode == Load::OnConstruction) {
        load();
    }
}

// The migration sees the component configuration only, so a target of a runtime owner gets no migrated value
bool ChargePointConfigurationDeviceModel::is_mapping_target_owner(const std::string& owner) const {
    return owner == v2::VARIABLE_OWNER_COMPONENT_CONFIG || (runtime_target_owner && runtime_target_owner(owner));
}

bool ChargePointConfigurationDeviceModel::is_mapping_target(const v2::Component& component,
                                                            const v2::Variable& variable) const {
    const auto meta = storage->get_variable_meta_data(component, variable);
    return meta.has_value() && is_mapping_target_owner(meta->owner);
}

v2::Ocpp16KeyMappings ChargePointConfigurationDeviceModel::usable_key_mappings() const {
    v2::Ocpp16KeyMappings checked;
    // A custom key is looked up at every access, so it is kept for a runtime owner that registers its target later
    v2::Ocpp16KeyMappings awaiting_owner;
    for (const auto& [key, target] : custom_key_mappings) {
        const bool awaits_owner = runtime_target_owner && !keys::convert(key).has_value() &&
                                  !storage->get_variable_meta_data(target.first, target.second).has_value();
        (awaits_owner ? awaiting_owner : checked).emplace(key, target);
    }
    auto usable = v2::usable_key_mappings(
        checked,
        [this](const v2::Component& component, const v2::Variable& variable) -> std::optional<v2::MappingTargetInfo> {
            const auto meta = storage->get_variable_meta_data(component, variable);
            if (!meta.has_value() || !is_mapping_target_owner(meta->owner)) {
                return std::nullopt;
            }
            const auto actual = storage->get_mutability(component, variable, v2::AttributeEnum::Actual);
            return v2::MappingTargetInfo{meta->characteristics.dataType, actual.has_value()};
        },
        true);
    usable.merge(awaiting_owner);
    return usable;
}

void ChargePointConfigurationDeviceModel::load() {
    resolver.replace_file_mappings(usable_key_mappings());
    // logged here rather than in the loader, which runs twice on a migration boot, and after unusable overrides
    // were dropped
    for (const auto& [key, target] : resolver.overrides()) {
        const auto builtin = keys::convert_v2(key);
        EVLOG_info << "OCPP 1.6 key " << keys::convert(key) << " is custom-mapped to "
                   << v2::describe_mapping_target(target.first, target.second) << " instead of its built-in "
                   << v2::describe_mapping_target(builtin->first, builtin->second);
    }

    const auto profiles = get_optional<std::string>(*storage, resolver, keys::valid_keys::SupportedFeatureProfiles);
    const auto measurands = calculateSupportedMeasurands();
    ProfilesSet initial;

    // Mirror OCPP 1.6 behavior: add behind-the-scenes profiles only when the corresponding
    // OCPP 1.6 parameter set is present in migrated configuration values.
    const bool pnc_config_present =
        get_optional<std::string>(*storage, resolver, keys::valid_keys::ISO15118PnCEnabled).has_value() &&
        get_optional<std::string>(*storage, resolver, keys::valid_keys::ISO15118CertificateManagementEnabled)
            .has_value() &&
        get_optional<std::string>(*storage, resolver, keys::valid_keys::ContractValidationOffline).has_value();
    const bool cost_and_price_config_present =
        get_optional<std::string>(*storage, resolver, keys::valid_keys::CustomDisplayCostAndPrice).has_value();
    const bool custom_key_mappings_present = !resolver.custom_keys().empty();

    if (pnc_config_present) {
        // add PnC behind the scenes as supported feature profile
        initial.insert(conversions::string_to_supported_feature_profiles(pnc_feature));
    }

    if (cost_and_price_config_present) {
        // Add California Pricing Requirements behind the scenes as supported feature profile
        initial.insert(conversions::string_to_supported_feature_profiles(cost_and_price_feature));
    }

    if (custom_key_mappings_present) {
        // add Custom behind the scenes as supported feature profile
        initial.insert(conversions::string_to_supported_feature_profiles(custom_feature));
    }

    initialise(initial, profiles, measurands);
}

void ChargePointConfigurationDeviceModel::check_integrity(int32_t expected_number_of_connectors) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    namespace CC = ocpp::v2::ControllerComponentVariables;
    std::vector<std::string> errors;

    // Helper: check a key is present in storage.
    // Uses get_optional so both regular keys (VariableAttribute.value) and max-limit keys
    // (VariableCharacteristics.maxLimit, e.g. LocalAuthListMaxLength) are handled correctly.
    const auto require = [&](keys::valid_keys key) {
        if (!get_optional<std::string>(*storage, resolver, key).has_value()) {
            errors.emplace_back(std::string(keys::convert(key)));
        }
    };

    // Helper: check at least one of the keys is present in storage
    const auto require_one_of = [&](keys::valid_keys key, keys::valid_keys alternative) {
        if (!get_optional<std::string>(*storage, resolver, key).has_value() &&
            !get_optional<std::string>(*storage, resolver, alternative).has_value()) {
            errors.emplace_back(std::string(keys::convert(key)) + " or " + std::string(keys::convert(alternative)));
        }
    };

    const auto has_non_empty = [&](const v2::ComponentVariable& cv) {
        const auto val = get_optional<std::string>(*storage, cv, v2::AttributeEnum::Actual);
        return val.has_value() && !val->empty();
    };
    // Names of the NetworkConfiguration slot-backed keys that are missing for the given slot.
    // B09.FR.16: an empty per-slot Identity falls back to the SecurityCtrlr global.
    const auto missing_slot_keys = [&](int32_t slot) {
        std::vector<std::string> missing;
        const auto slot_suffix = " (NetworkConfiguration slot " + std::to_string(slot) + ")";
        if (!has_non_empty(NC::get_component_variable(slot, NC::OcppCsmsUrl))) {
            missing.emplace_back("CentralSystemURI" + slot_suffix);
        }
        if (!has_non_empty(NC::get_component_variable(slot, NC::Identity)) &&
            !has_non_empty(CC::SecurityCtrlrIdentity)) {
            missing.emplace_back("ChargePointId" + slot_suffix);
        }
        if (!has_non_empty(NC::get_component_variable(slot, NC::SecurityProfile))) {
            missing.emplace_back("SecurityProfile" + slot_suffix);
        }
        return missing;
    };
    // The connectivity manager dials only these slots, so one of them must be usable.
    std::optional<std::vector<std::string>> slot_errors;
    for (const auto& token : utils::split_string(',', get_network_configuration_priority())) {
        int32_t slot = 0;
        try {
            slot = std::stoi(token);
        } catch (const std::exception&) {
            continue;
        }
        auto missing = missing_slot_keys(slot);
        if (missing.empty()) {
            slot_errors = std::vector<std::string>{};
            break;
        }
        if (!slot_errors.has_value()) {
            slot_errors = std::move(missing);
        }
    }
    if (slot_errors.has_value()) {
        errors.insert(errors.end(), slot_errors->begin(), slot_errors->end());
    }

    // NumberOfConnectors: must be present and match the actual number of connected EVSEs
    const auto num_opt = get_optional<int32_t>(*storage, resolver, keys::valid_keys::NumberOfConnectors);
    if (!num_opt.has_value()) {
        errors.emplace_back("NumberOfConnectors (missing)");
    } else if (num_opt.value() != expected_number_of_connectors) {
        errors.emplace_back("NumberOfConnectors=" + std::to_string(num_opt.value()) + " but " +
                            std::to_string(expected_number_of_connectors) + " EVSE(s) are connected");
    }

    // Core profile required keys
    require(keys::valid_keys::AuthorizeRemoteTxRequests);
    require(keys::valid_keys::ClockAlignedDataInterval);
    require(keys::valid_keys::ConnectionTimeOut);
    require(keys::valid_keys::ConnectorPhaseRotation);
    require(keys::valid_keys::GetConfigurationMaxKeys);
    require(keys::valid_keys::HeartbeatInterval);
    require(keys::valid_keys::LocalAuthorizeOffline);
    require(keys::valid_keys::LocalPreAuthorize);
    require(keys::valid_keys::MeterValuesAlignedData);
    require(keys::valid_keys::MeterValuesSampledData);
    require(keys::valid_keys::MeterValueSampleInterval);
    require(keys::valid_keys::ResetRetries);
    require(keys::valid_keys::StopTransactionOnInvalidId);
    require(keys::valid_keys::StopTxnAlignedData);
    require(keys::valid_keys::StopTxnSampledData);
    require(keys::valid_keys::SupportedFeatureProfiles);
    require(keys::valid_keys::TransactionMessageAttempts);
    require(keys::valid_keys::TransactionMessageRetryInterval);
    require(keys::valid_keys::UnlockConnectorOnEVSideDisconnect);

    // ChargeBoxSerialNumber is deprecated; ChargePointSerialNumber is accepted instead if available
    require_one_of(keys::valid_keys::ChargeBoxSerialNumber, keys::valid_keys::ChargePointSerialNumber);
    require(keys::valid_keys::ChargePointModel);
    require(keys::valid_keys::ChargePointVendor);
    require(keys::valid_keys::FirmwareVersion);

    // Profile-conditional required keys: warn and strip the profile rather than failing, to preserve
    // backwards compatibility with migrated OCPP 1.6 configs that listed a profile without its full key set.
    const auto check_profile = [&](SupportedFeatureProfiles profile, auto check_fn) {
        if (!supported_feature_profiles.count(profile)) {
            return;
        }
        std::vector<std::string> profile_errors;
        const auto require_for_profile = [&](keys::valid_keys key) {
            if (!get_optional<std::string>(*storage, resolver, key).has_value()) {
                profile_errors.emplace_back(std::string(keys::convert(key)));
            }
        };
        check_fn(require_for_profile);
        if (!profile_errors.empty()) {
            const auto name = conversions::supported_feature_profiles_to_string(profile);
            EVLOG_warning << "OCPP 1.6 device model: profile " << name
                          << " is listed in SupportedFeatureProfiles but is missing required key(s):";
            for (const auto& err : profile_errors) {
                EVLOG_warning << "  - " << err;
            }
            EVLOG_warning << "Removing " << name << " from supported feature profiles.";
            supported_feature_profiles.erase(profile);
        }
    };

    check_profile(SupportedFeatureProfiles::LocalAuthListManagement, [&](auto require_for_profile) {
        require_for_profile(keys::valid_keys::LocalAuthListEnabled);
        require_for_profile(keys::valid_keys::LocalAuthListMaxLength);
        require_for_profile(keys::valid_keys::SendLocalListMaxLength);
    });

    check_profile(SupportedFeatureProfiles::SmartCharging, [&](auto require_for_profile) {
        require_for_profile(keys::valid_keys::ChargeProfileMaxStackLevel);
        require_for_profile(keys::valid_keys::ChargingScheduleAllowedChargingRateUnit);
        require_for_profile(keys::valid_keys::ChargingScheduleMaxPeriods);
        require_for_profile(keys::valid_keys::MaxChargingProfilesInstalled);
    });

    check_profile(SupportedFeatureProfiles::PnC, [&](auto require_for_profile) {
        require_for_profile(keys::valid_keys::ISO15118PnCEnabled);
        require_for_profile(keys::valid_keys::ContractValidationOffline);
    });

    check_profile(SupportedFeatureProfiles::CostAndPrice,
                  [&](auto require_for_profile) { require_for_profile(keys::valid_keys::CustomDisplayCostAndPrice); });

    if (!errors.empty()) {
        for (const auto& err : errors) {
            EVLOG_error << "OCPP 1.6 device model integrity check: missing or misconfigured key: " << err;
        }
        EVLOG_AND_THROW(
            std::runtime_error("OCPP 1.6 device model integrity check failed: " + std::to_string(errors.size()) +
                               " required configuration key(s) missing or misconfigured"));
    }

    EVLOG_info << "OCPP 1.6 device model integrity check passed.";
}

bool ChargePointConfigurationDeviceModel::shouldExposeKey(keys::valid_keys key) const {
    if (keys::is_hidden(key)) {
        return false;
    }

    for (const auto profile :
         {SupportedFeatureProfiles::FirmwareManagement, SupportedFeatureProfiles::PnC,
          SupportedFeatureProfiles::SmartCharging, SupportedFeatureProfiles::Security,
          SupportedFeatureProfiles::LocalAuthListManagement, SupportedFeatureProfiles::CostAndPrice}) {
        if (ignore_key(key, supported_feature_profiles, profile)) {
            return false;
        }
    }

    return true;
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCustomKeyValue(const std::string& key) {
    const auto target = resolver.custom_key_to_cv(key);
    if (!target.has_value()) {
        return std::nullopt;
    }

    const auto& [component, variable] = target.value();
    if (!is_mapping_target(component, variable)) {
        return std::nullopt;
    }

    // a known key without a value is reported without one (OCPP 1.6 KeyValue.value)
    KeyValue kv;
    kv.key = key;
    kv.readonly = isReadOnly(*storage, component, variable, v2::AttributeEnum::Actual).value_or(true);
    if (const auto value = get_optional<std::string>(*storage, component, variable, v2::AttributeEnum::Actual)) {
        kv.value = value.value();
    }
    return kv;
}

void ChargePointConfigurationDeviceModel::appendDefaultPriceTextKeyValues(std::vector<KeyValue>& all) {
    const auto default_price_texts = getAllDefaultPriceTextKeyValues();
    if (!default_price_texts.has_value()) {
        return;
    }

    for (auto& kv : default_price_texts.value()) {
        all.push_back(std::move(kv));
    }
}

void ChargePointConfigurationDeviceModel::appendMeterPublicKeyKeyValues(std::vector<KeyValue>& all,
                                                                        const std::string& meter_public_keys) const {
    const auto keys_list = utils::split_string(',', meter_public_keys);
    for (std::size_t idx = 0; idx < keys_list.size(); ++idx) {
        if (keys_list.at(idx).empty()) {
            continue;
        }
        KeyValue kv;
        kv.key = meterPublicKeyString(static_cast<std::uint32_t>(idx + 1));
        kv.value = keys_list.at(idx);
        kv.readonly = true;
        all.push_back(std::move(kv));
    }
}

void ChargePointConfigurationDeviceModel::appendCustomKeyValues(std::vector<KeyValue>& all) {
    for (const auto& [ocpp16_key, _] : resolver.custom_keys()) {
        const auto kv = getCustomKeyValue(ocpp16_key);
        if (kv.has_value()) {
            all.push_back(std::move(kv.value()));
        }
    }
}

void ChargePointConfigurationDeviceModel::appendActiveNetworkConfigKeyValues(std::vector<KeyValue>& all) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto slot = active_network_slot();

    const auto append = [&](const v2::Variable& nc_var, v16::keys::valid_keys v16_key) {
        const auto value =
            get_optional<std::string>(*storage, NC::get_component_variable(slot, nc_var), v2::AttributeEnum::Actual);
        if (value.has_value()) {
            KeyValue kv;
            kv.key = std::string{v16::keys::convert(v16_key)};
            kv.value = value;
            kv.readonly = v16::keys::is_readonly(v16_key);
            all.push_back(std::move(kv));
        }
    };

    using K = v16::keys::valid_keys;
    append(NC::OcppCsmsUrl, K::CentralSystemURI);
    append(NC::Identity, K::ChargePointId);
    append(NC::SecurityProfile, K::SecurityProfile);
    append(NC::HostName, K::HostName);
}

void ChargePointConfigurationDeviceModel::appendReportKeyValue(std::vector<KeyValue>& all, keys::valid_keys key,
                                                               const std::optional<std::string>& value,
                                                               v2::MutabilityEnum mutability) {
    if (key == keys::valid_keys::DefaultPriceText) {
        appendDefaultPriceTextKeyValues(all);
        return;
    }

    if (key == keys::valid_keys::MeterPublicKeys) {
        if (value.has_value()) {
            appendMeterPublicKeyKeyValues(all, value.value());
        }
        return;
    }

    if (key == keys::valid_keys::ChargingScheduleAllowedChargingRateUnit) {
        if (value.has_value()) {
            KeyValue kv;
            kv.key = std::string{keys::convert(key)};
            kv.value = getChargingScheduleAllowedChargingRateUnit();
            kv.readonly = keys::is_readonly(key) || (mutability == v2::MutabilityEnum::ReadOnly);
            all.push_back(std::move(kv));
        }
        return;
    }

    if (!value.has_value()) {
        return;
    }

    KeyValue kv;
    kv.key = std::string{keys::convert(key)};
    kv.value = value.value();
    kv.readonly = keys::is_readonly(key) || (mutability == v2::MutabilityEnum::ReadOnly);
    all.push_back(std::move(kv));
}

void ChargePointConfigurationDeviceModel::appendMaxLimitKeyValues(std::vector<KeyValue>& all) const {
    for (const auto& [key, cv] : v16::keys::max_limit_entries) {
        if (cv->variable) {
            const auto meta = storage->get_variable_meta_data(cv->component, cv->variable.value());
            if (meta && meta->characteristics.maxLimit) {
                KeyValue kv;
                kv.key = std::string{v16::keys::convert(key)};
                kv.value = std::to_string(static_cast<std::int32_t>(meta->characteristics.maxLimit.value()));
                kv.readonly = v16::keys::is_readonly(key);
                all.push_back(std::move(kv));
            }
        }
    }
}

void ChargePointConfigurationDeviceModel::appendSupportedMeasurandsKeyValue(
    std::vector<KeyValue>& all, const utils::OrderedUniqueStringList& valid_measurands) const {
    std::string supported_measurands;
    if (!valid_measurands.empty()) {
        supported_measurands = v16::utils::to_csl(valid_measurands.get());
    }

    KeyValue kv;
    const auto key = keys::valid_keys::SupportedMeasurands;
    kv.key = std::move(std::string{v16::keys::convert(key)});
    if (!supported_measurands.empty()) {
        kv.value = supported_measurands;
    }
    kv.readonly = v16::keys::is_readonly(key);
    all.push_back(std::move(kv));
}

std::optional<ConfigurationStatus> ChargePointConfigurationDeviceModel::setCustomKey(const std::string& key,
                                                                                     const std::string& value) {
    const auto target = resolver.custom_key_to_cv(key);
    if (!target.has_value()) {
        return std::nullopt;
    }

    const auto& [component, variable] = target.value();
    if (!is_mapping_target(component, variable)) {
        return std::nullopt;
    }

    return convert(set_value(*storage, component, variable, value));
}

// ----------------------------------------------------------------------------
// UserConfig and Internal

std::string ChargePointConfigurationDeviceModel::getSerialNumber() {
    // ChargeBoxSerialNumber is deprecated; ChargePointSerialNumber is the fallback
    if (const auto serial = get_optional<std::string>(*storage, resolver, keys::valid_keys::ChargeBoxSerialNumber)) {
        return serial.value();
    }
    if (const auto serial = get_optional<std::string>(*storage, resolver, keys::valid_keys::ChargePointSerialNumber)) {
        return serial.value();
    }
    EVLOG_AND_THROW(std::runtime_error("Neither ChargeBoxSerialNumber nor ChargePointSerialNumber is configured"));
}

std::optional<CiString<25>> ChargePointConfigurationDeviceModel::getChargeBoxSerialNumber() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::ChargeBoxSerialNumber);
}

std::optional<CiString<25>> ChargePointConfigurationDeviceModel::getChargePointSerialNumber() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::ChargePointSerialNumber);
}

CiString<50> ChargePointConfigurationDeviceModel::getFirmwareVersion() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::FirmwareVersion);
}

std::optional<CiString<20>> ChargePointConfigurationDeviceModel::getICCID() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::ICCID);
}

std::optional<CiString<20>> ChargePointConfigurationDeviceModel::getIMSI() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::IMSI);
}

std::optional<CiString<25>> ChargePointConfigurationDeviceModel::getMeterSerialNumber() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::MeterSerialNumber);
}

std::optional<CiString<25>> ChargePointConfigurationDeviceModel::getMeterType() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::MeterType);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getChargeBoxSerialNumberKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::ChargeBoxSerialNumber);
}

KeyValue ChargePointConfigurationDeviceModel::getFirmwareVersionKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::FirmwareVersion);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getChargePointSerialNumberKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::ChargePointSerialNumber);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getICCIDKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::ICCID);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getIMSIKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::IMSI);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMeterSerialNumberKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MeterSerialNumber);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMeterTypeKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MeterType);
}

void ChargePointConfigurationDeviceModel::setChargepointInformation(
    const std::string& chargePointVendor, const std::string& chargePointModel,
    const std::optional<std::string>& chargePointSerialNumber, const std::optional<std::string>& chargeBoxSerialNumber,
    const std::optional<std::string>& firmwareVersion) {
    set_value(*storage, resolver, keys::valid_keys::ChargePointVendor, chargePointVendor);
    set_value(*storage, resolver, keys::valid_keys::ChargePointModel, chargePointModel);
    set_value(*storage, resolver, keys::valid_keys::ChargePointSerialNumber, chargePointSerialNumber);
    set_value(*storage, resolver, keys::valid_keys::ChargeBoxSerialNumber, chargeBoxSerialNumber);
    set_value(*storage, resolver, keys::valid_keys::FirmwareVersion, firmwareVersion);
}

void ChargePointConfigurationDeviceModel::setChargepointMeterInformation(
    const std::optional<std::string>& meterSerialNumber, const std::optional<std::string>& meterType) {
    set_value(*storage, resolver, keys::valid_keys::MeterSerialNumber, meterSerialNumber);
    set_value(*storage, resolver, keys::valid_keys::MeterType, meterType);
}

void ChargePointConfigurationDeviceModel::setChargepointModemInformation(const std::optional<std::string>& ICCID,
                                                                         const std::optional<std::string>& IMSI) {
    set_value(*storage, resolver, keys::valid_keys::ICCID, ICCID);
    set_value(*storage, resolver, keys::valid_keys::IMSI, IMSI);
}

// ----------------------------------------------------------------------------
// Internal

std::string ChargePointConfigurationDeviceModel::getCentralSystemURI() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::OcppCsmsUrl);
    return get_value<std::string>(*storage, cv, v2::AttributeEnum::Actual);
}

// ----------------------------------------------------------------------------
// Connectivity: device-model-backed multi-slot network profiles

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::connected_network_slot() const {
    const auto slot = m_connected_slot.load();
    return slot == NO_CONNECTED_SLOT ? std::nullopt : std::optional<std::int32_t>{slot};
}

std::int32_t ChargePointConfigurationDeviceModel::active_network_slot() {
    return select_network_slot(*storage, connected_network_slot());
}

bool ChargePointConfigurationDeviceModel::is_slot_usable_for_ocpp16(int32_t slot) {
    return ::is_slot_usable_for_ocpp16(*storage, slot);
}

std::int32_t ChargePointConfigurationDeviceModel::getNetworkProfileConnectionAttempts() {
    const auto attempts = get_optional<std::int32_t>(*storage, "OCPPCommCtrlr", "NetworkProfileConnectionAttempts",
                                                     v2::AttributeEnum::Actual);
    if (!attempts.has_value()) {
        // -1 (retry forever) would silently disable websocket-failure-driven slot failover.
        EVLOG_warning << "OCPPCommCtrlr.NetworkProfileConnectionAttempts is not set in the device model; defaulting "
                      << "to " << default_network_profile_connection_attempts << " attempts per slot";
        return default_network_profile_connection_attempts;
    }
    return attempts.value();
}

std::optional<int32_t> ChargePointConfigurationDeviceModel::get_network_config_timeout() {
    return get_optional<std::int32_t>(*storage, "InternalCtrlr", "NetworkConfigTimeout", v2::AttributeEnum::Actual);
}

std::string ChargePointConfigurationDeviceModel::get_network_configuration_priority() {
    std::vector<std::string> usable_slots;
    for (const auto slot : get_priority_slots(*storage, true)) {
        if (is_slot_usable_for_ocpp16(slot)) {
            usable_slots.push_back(std::to_string(slot));
        }
    }
    if (usable_slots.empty()) {
        // No usable slot configured: fall back to the single active slot (legacy single-profile behavior).
        return std::to_string(active_network_slot());
    }
    return utils::to_csl(usable_slots);
}

std::optional<ocpp::v2::NetworkConnectionProfile>
ChargePointConfigurationDeviceModel::read_network_connection_profile(int32_t slot) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const bool usable_for_ocpp16 = is_slot_usable_for_ocpp16(slot);
    if (usable_for_ocpp16) {
        if (auto profile = NC::read_profile_from_device_model(*storage, slot); profile.has_value()) {
            return profile;
        }
    }

    if (slot == active_network_slot()) {
        if (!usable_for_ocpp16) {
            EVLOG_warning << "NetworkConfiguration slot " << slot
                          << " is pinned to a non-OCPP16 OcppVersion but is the active slot; using the legacy "
                             "single-profile synthesis for OCPP 1.6";
        }
        try {
            return synthesize_legacy_network_connection_profile();
        } catch (const std::exception& e) {
            EVLOG_error << "Could not synthesize legacy network connection profile for slot " << slot << ": "
                        << e.what();
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::optional<WebsocketConnectionOptions>
ChargePointConfigurationDeviceModel::get_websocket_connection_options(int32_t slot) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    namespace CC = ocpp::v2::ControllerComponentVariables;

    const auto profile =
        is_slot_usable_for_ocpp16(slot) ? NC::read_profile_from_device_model(*storage, slot) : std::nullopt;
    if (!profile.has_value()) {
        // Unconfigured (or version-filtered) slot -> legacy single-profile connection options.
        auto fallback = ChargePointConfigurationConnectivity::get_websocket_connection_options(slot);
        if (fallback.has_value()) {
            // The legacy options retry forever (-1), which would pin the connection to this slot and
            // disable websocket-failure-driven failover to the other configured slots.
            fallback->max_connection_attempts = getNetworkProfileConnectionAttempts();
        }
        return fallback;
    }

    try {
        // Identity: per-slot value, else the global SecurityCtrlr.Identity. ':' is invalid in the basic-auth user.
        std::string identity = profile->identity.has_value() ? profile->identity->get() : std::string{};
        if (identity.empty()) {
            identity =
                get_optional<std::string>(*storage, CC::SecurityCtrlrIdentity, v2::AttributeEnum::Actual).value_or("");
        }
        if (identity.find(':') != std::string::npos) {
            // Returning std::nullopt lets the caller fall back to another profile instead.
            EVLOG_error << "ChargePointId must not contain ':'";
            return std::nullopt;
        }

        // Password: per-slot value, else the global SecurityCtrlr.BasicAuthPassword. Kept optional.
        std::optional<std::string> basic_auth_password;
        if (profile->basicAuthPassword.has_value()) {
            basic_auth_password = profile->basicAuthPassword->get();
        } else {
            basic_auth_password =
                get_optional<std::string>(*storage, CC::BasicAuthPassword, v2::AttributeEnum::Actual, true);
        }

        const auto hostname = get_optional<std::string>(*storage, NC::get_component_variable(slot, NC::HostName),
                                                        v2::AttributeEnum::Actual);

        auto uri = Uri::parse_and_validate(profile->ocppCsmsUrl.get(), identity, profile->securityProfile);

        WebsocketConnectionOptions opts{{OcppProtocolVersion::v16},
                                        uri,
                                        profile->securityProfile,
                                        basic_auth_password,
                                        // Per-slot NetworkConfiguration[N].MessageTimeout, as in the 2.x path.
                                        std::chrono::seconds(std::max(profile->messageTimeout, 1)),
                                        getRetryBackoffRandomRange(),
                                        getRetryBackoffRepeatTimes(),
                                        getRetryBackoffWaitMinimum(),
                                        getNetworkProfileConnectionAttempts(),
                                        getSupportedCiphers12(),
                                        getSupportedCiphers13(),
                                        getWebsocketPingInterval().value_or(0),
                                        getWebsocketPingPayload(),
                                        getWebsocketPongTimeout(),
                                        getUseSslDefaultVerifyPaths(),
                                        getAdditionalRootCertificateCheck().value_or(false),
                                        hostname,
                                        getVerifyCsmsCommonName(),
                                        getUseTPM(),
                                        getVerifyCsmsAllowWildcards(),
                                        getIFace(),
                                        getEnableTLSKeylog(),
                                        getTLSKeylogFile()};
        opts.max_incoming_message_size = static_cast<std::size_t>(getMaxIncomingMessageSize());
        return opts;
    } catch (const ocpp::v2::DeviceModelError& e) {
        EVLOG_error << "Could not configure v1.6 connection options, device model error: " << e.what();
        return std::nullopt;
    } catch (const std::invalid_argument& e) {
        EVLOG_error << "Could not configure v1.6 connection options, invalid argument: " << e.what();
        return std::nullopt;
    } catch (const std::exception& e) {
        EVLOG_error << "Could not configure v1.6 connection options: " << e.what();
        return std::nullopt;
    }
}

void ChargePointConfigurationDeviceModel::set_active_network_profile_slot(int32_t slot, const std::string& source) {
    m_connected_slot = slot;
    const auto& cv = ocpp::v2::ControllerComponentVariables::ActiveNetworkProfile;
    if (cv.variable.has_value()) {
        storage->set_read_only_value(cv.component, cv.variable.value(), v2::AttributeEnum::Actual, std::to_string(slot),
                                     source);
    }
}

int32_t ChargePointConfigurationDeviceModel::get_security_profile() {
    const auto& cv = ocpp::v2::ControllerComponentVariables::SecurityProfile;
    const auto confirmed = get_optional<std::int32_t>(*storage, cv, v2::AttributeEnum::Actual);
    if (!confirmed.has_value()) {
        // 0 = "nothing confirmed yet": never prunes, so all configured slots stay attemptable.
        EVLOG_warning << "SecurityCtrlr.SecurityProfile is not set in the device model; "
                         "treating the confirmed security profile as 0";
        return 0;
    }
    return confirmed.value();
}

void ChargePointConfigurationDeviceModel::set_active_security_profile(int32_t security_profile,
                                                                      const std::string& source) {
    const auto& cv = ocpp::v2::ControllerComponentVariables::SecurityProfile;
    if (cv.variable.has_value()) {
        storage->set_read_only_value(cv.component, cv.variable.value(), v2::AttributeEnum::Actual,
                                     std::to_string(security_profile), source);
    }
}

void ChargePointConfigurationDeviceModel::set_security_ctrl_security_profile(int32_t security_profile,
                                                                             const std::string& source) {
    // Same cell as set_active_security_profile, mirroring the 2.x device model.
    set_active_security_profile(security_profile, source);
}

std::string ChargePointConfigurationDeviceModel::getChargePointId() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    namespace CC = ocpp::v2::ControllerComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::Identity);
    const auto nc_identity = get_optional<std::string>(*storage, cv, v2::AttributeEnum::Actual);
    if (nc_identity.has_value() && !nc_identity->empty()) {
        return *nc_identity;
    }
    // Per-slot Identity is empty: fall back to the global SecurityCtrlr.Identity
    return get_value<std::string>(*storage, CC::SecurityCtrlrIdentity, v2::AttributeEnum::Actual);
}

std::string ChargePointConfigurationDeviceModel::getSupportedCiphers12() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::SupportedCiphers12);
}

std::string ChargePointConfigurationDeviceModel::getSupportedCiphers13() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::SupportedCiphers13);
}

std::string ChargePointConfigurationDeviceModel::getSupportedMeasurands() {
    return calculateSupportedMeasurands();
}

std::string ChargePointConfigurationDeviceModel::getTLSKeylogFile() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::TLSKeylogFile);
}

std::string ChargePointConfigurationDeviceModel::getWebsocketPingPayload() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::WebsocketPingPayload);
}

CiString<20> ChargePointConfigurationDeviceModel::getChargePointModel() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::ChargePointModel);
}

CiString<20> ChargePointConfigurationDeviceModel::getChargePointVendor() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::ChargePointVendor);
}

bool ChargePointConfigurationDeviceModel::getAuthorizeConnectorZeroOnConnectorOne() {
    bool result{false};
    if (getNumberOfConnectors() == 1) {
        get_value(result, *storage, resolver, keys::valid_keys::AuthorizeConnectorZeroOnConnectorOne);
    }
    return result;
}

bool ChargePointConfigurationDeviceModel::getEnableTLSKeylog() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::EnableTLSKeylog);
}

bool ChargePointConfigurationDeviceModel::getLogMessages() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::LogMessages);
}

bool ChargePointConfigurationDeviceModel::getLogMessagesRaw() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::LogMessagesRaw);
}

bool ChargePointConfigurationDeviceModel::getLogRotation() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::LogRotation);
}

bool ChargePointConfigurationDeviceModel::getLogRotationDateSuffix() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::LogRotationDateSuffix);
}

bool ChargePointConfigurationDeviceModel::getReportSuspendedEVSEReasonChange() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::ReportSuspendedEVSEReasonChange);
}

bool ChargePointConfigurationDeviceModel::getStopTransactionIfUnlockNotSupported() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::StopTransactionIfUnlockNotSupported);
}

bool ChargePointConfigurationDeviceModel::getUseSslDefaultVerifyPaths() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::UseSslDefaultVerifyPaths);
}

bool ChargePointConfigurationDeviceModel::getUseTPM() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::UseTPM);
}

bool ChargePointConfigurationDeviceModel::getUseTPMSeccLeafCertificate() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::UseTPMSeccLeafCertificate);
}

bool ChargePointConfigurationDeviceModel::getVerifyCsmsAllowWildcards() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::VerifyCsmsAllowWildcards);
}

bool ChargePointConfigurationDeviceModel::getVerifyCsmsCommonName() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::VerifyCsmsCommonName);
}

int ChargePointConfigurationDeviceModel::getMaxMessageSize() {
    return get_value<int>(*storage, resolver, keys::valid_keys::MaxMessageSize);
}

int ChargePointConfigurationDeviceModel::getMaxIncomingMessageSize() {
    return get_optional<int>(*storage, resolver, keys::valid_keys::MaxIncomingMessageSize)
        .value_or(static_cast<int>(DEFAULT_MAX_INCOMING_MESSAGE_SIZE));
}

std::int32_t ChargePointConfigurationDeviceModel::getMaxCompositeScheduleDuration() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::MaxCompositeScheduleDuration);
}

std::int32_t ChargePointConfigurationDeviceModel::getOcspRequestInterval() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::OcspRequestInterval);
}

std::int32_t ChargePointConfigurationDeviceModel::getRetryBackoffRandomRange() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::RetryBackoffRandomRange);
}

std::int32_t ChargePointConfigurationDeviceModel::getRetryBackoffRepeatTimes() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::RetryBackoffRepeatTimes);
}

std::int32_t ChargePointConfigurationDeviceModel::getRetryBackoffWaitMinimum() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::RetryBackoffWaitMinimum);
}

std::int32_t ChargePointConfigurationDeviceModel::getWaitForStopTransactionsOnResetTimeout() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::WaitForStopTransactionsOnResetTimeout);
}

std::int32_t ChargePointConfigurationDeviceModel::getWebsocketPongTimeout() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::WebsocketPongTimeout);
}

std::uint64_t ChargePointConfigurationDeviceModel::getLogRotationMaximumFileCount() {
    return get_value<std::uint64_t>(*storage, resolver, keys::valid_keys::LogRotationMaximumFileCount);
}

std::uint64_t ChargePointConfigurationDeviceModel::getLogRotationMaximumFileSize() {
    return get_value<std::uint64_t>(*storage, resolver, keys::valid_keys::LogRotationMaximumFileSize);
}

std::vector<std::string> ChargePointConfigurationDeviceModel::getLogMessagesFormat() {
    std::string csl;
    get_value(csl, *storage, resolver, keys::valid_keys::LogMessagesFormat);
    return utils::from_csl(csl);
}

std::vector<ChargingProfilePurposeType> ChargePointConfigurationDeviceModel::getIgnoredProfilePurposesOffline() {
    std::optional<std::string> get_result;
    get_value(get_result, *storage, resolver, keys::valid_keys::IgnoredProfilePurposesOffline);
    std::vector<ChargingProfilePurposeType> purpose_types;

    if (get_result) {
        const auto purposes = utils::from_csl(get_result.value());

        for (const auto& purpose : purposes) {
            try {
                purpose_types.push_back(conversions::string_to_charging_profile_purpose_type(purpose));
            } catch (const StringToEnumException& e) {
                EVLOG_warning << "Could not convert element of IgnoredProfilePurposesOffline: " << purpose;
            }
        }
    }

    return purpose_types;
}

std::vector<ChargingProfilePurposeType> ChargePointConfigurationDeviceModel::getSupportedChargingProfilePurposeTypes() {
    std::string get_result;
    get_value(get_result, *storage, resolver, keys::valid_keys::SupportedChargingProfilePurposeTypes);
    const auto purposes = utils::from_csl(get_result);

    std::vector<ChargingProfilePurposeType> supported_purpose_types;
    for (const auto& purpose : purposes) {
        try {
            supported_purpose_types.push_back(conversions::string_to_charging_profile_purpose_type(purpose));
        } catch (const StringToEnumException& e) {
            EVLOG_warning << "Could not convert element of SupportedChargingProfilePurposeTypes: " << purpose;
        }
    }
    return supported_purpose_types;
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getConnectorEvseIds() {
    auto stored = get_optional<std::string>(*storage, resolver, keys::valid_keys::ConnectorEvseIds);
    if (stored.has_value() && stored->empty()) {
        const auto n = getNumberOfConnectors();
        stored = (n > 1) ? std::string(static_cast<std::size_t>(n - 1), ',') : std::string{};
    }
    return stored;
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getHostName() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), ocpp::v2::Variable{"HostName"});
    return get_optional<std::string>(*storage, cv, v2::AttributeEnum::Actual);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getIFace() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::IFace);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getMessageTypesDiscardForQueueing() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::MessageTypesDiscardForQueueing);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getSeccLeafSubjectCommonName() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::SeccLeafSubjectCommonName);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getSeccLeafSubjectCountry() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::SeccLeafSubjectCountry);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getSeccLeafSubjectOrganization() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::SeccLeafSubjectOrganization);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getAllowChargingProfileWithoutStartSchedule() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::AllowChargingProfileWithoutStartSchedule);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getRejectRemoteStartTransactionWithoutConnectorId() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::RejectRemoteStartTransactionWithoutConnectorId);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getBootNotificationAfterNetworkProfileSwitch() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::BootNotificationAfterNetworkProfileSwitch);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getRemoteStartTransactionWithoutConnectorIdFindFirst() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::RemoteStartTransactionWithoutConnectorIdFindFirst);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getAllowOfflineTxForUnknownId() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::AllowOfflineTxForUnknownId);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getQueueAllMessages() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::QueueAllMessages);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getReportClearedErrors() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::ReportClearedErrors);
}

std::optional<int> ChargePointConfigurationDeviceModel::getMessageQueueSizeThreshold() {
    return get_optional<int>(*storage, resolver, keys::valid_keys::MessageQueueSizeThreshold);
}

std::optional<int32_t> ChargePointConfigurationDeviceModel::getCompositeScheduleDefaultLimitAmps() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::CompositeScheduleDefaultLimitAmps);
}

std::optional<int32_t> ChargePointConfigurationDeviceModel::getCompositeScheduleDefaultLimitWatts() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::CompositeScheduleDefaultLimitWatts);
}

std::optional<int32_t> ChargePointConfigurationDeviceModel::getCompositeScheduleDefaultNumberPhases() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::CompositeScheduleDefaultNumberPhases);
}

std::optional<int32_t> ChargePointConfigurationDeviceModel::getSupplyVoltage() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::SupplyVoltage);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getSwitchSecurityProfileConnectionTimeout() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::SwitchSecurityProfileConnectionTimeout);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getPublicKeyKeyValue(const std::uint32_t connector_id) {
    if (connector_id < 1 || connector_id > static_cast<std::uint32_t>(getNumberOfConnectors())) {
        EVLOG_warning << "Cannot get MeterPublicKey for connector " << connector_id
                      << ", because the connector id does not exist.";
        return std::nullopt;
    }

    const auto meter_public_keys = get_optional<std::string>(*storage, resolver, keys::valid_keys::MeterPublicKeys);
    const auto keys_list = utils::split_string(',', meter_public_keys.value_or(""));
    const auto index = static_cast<std::size_t>(connector_id - 1);
    if (index >= keys_list.size() || keys_list.at(index).empty()) {
        return std::nullopt;
    }

    KeyValue kv;
    kv.key = meterPublicKeyString(connector_id);
    kv.readonly = true;
    kv.value = keys_list.at(index);
    return kv;
}

KeyValue ChargePointConfigurationDeviceModel::getAuthorizeConnectorZeroOnConnectorOneKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::AuthorizeConnectorZeroOnConnectorOne);
}

KeyValue ChargePointConfigurationDeviceModel::getCentralSystemURIKeyValue() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::OcppCsmsUrl);
    v16::KeyValue kv;
    kv.key = std::string{v16::keys::convert(v16::keys::valid_keys::CentralSystemURI)};
    kv.value = get_optional<std::string>(*storage, cv, v2::AttributeEnum::Actual);
    const auto mutability = storage->get_mutability(cv.component, cv.variable.value(), v2::AttributeEnum::Actual);
    kv.readonly = mutability.has_value() ? (mutability.value() == v2::MutabilityEnum::ReadOnly) : true;
    return kv;
}

KeyValue ChargePointConfigurationDeviceModel::getChargePointIdKeyValue() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    v16::KeyValue kv;
    kv.key = std::string{v16::keys::convert(v16::keys::valid_keys::ChargePointId)};
    kv.value = getChargePointId();
    kv.readonly = v16::keys::is_readonly(v16::keys::valid_keys::ChargePointId);
    return kv;
}

KeyValue ChargePointConfigurationDeviceModel::getChargePointModelKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ChargePointModel);
}

KeyValue ChargePointConfigurationDeviceModel::getChargePointVendorKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ChargePointVendor);
}

KeyValue ChargePointConfigurationDeviceModel::getEnableTLSKeylogKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::EnableTLSKeylog);
}

KeyValue ChargePointConfigurationDeviceModel::getLogMessagesFormatKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LogMessagesFormat);
}

KeyValue ChargePointConfigurationDeviceModel::getLogMessagesKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LogMessages);
}

KeyValue ChargePointConfigurationDeviceModel::getLogMessagesRawKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LogMessagesRaw);
}

KeyValue ChargePointConfigurationDeviceModel::getLogRotationDateSuffixKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LogRotationDateSuffix);
}

KeyValue ChargePointConfigurationDeviceModel::getLogRotationKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LogRotation);
}

KeyValue ChargePointConfigurationDeviceModel::getLogRotationMaximumFileCountKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LogRotationMaximumFileCount);
}

KeyValue ChargePointConfigurationDeviceModel::getLogRotationMaximumFileSizeKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LogRotationMaximumFileSize);
}

KeyValue ChargePointConfigurationDeviceModel::getMaxCompositeScheduleDurationKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::MaxCompositeScheduleDuration);
}

KeyValue ChargePointConfigurationDeviceModel::getMaxMessageSizeKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::MaxMessageSize);
}

KeyValue ChargePointConfigurationDeviceModel::getMaxIncomingMessageSizeKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::MaxIncomingMessageSize);
}

KeyValue ChargePointConfigurationDeviceModel::getOcspRequestIntervalKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::OcspRequestInterval);
}

KeyValue ChargePointConfigurationDeviceModel::getRetryBackoffRandomRangeKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::RetryBackoffRandomRange);
}

KeyValue ChargePointConfigurationDeviceModel::getRetryBackoffRepeatTimesKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::RetryBackoffRepeatTimes);
}

KeyValue ChargePointConfigurationDeviceModel::getRetryBackoffWaitMinimumKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::RetryBackoffWaitMinimum);
}

KeyValue ChargePointConfigurationDeviceModel::getStopTransactionIfUnlockNotSupportedKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::StopTransactionIfUnlockNotSupported);
}

KeyValue ChargePointConfigurationDeviceModel::getSupportedChargingProfilePurposeTypesKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::SupportedChargingProfilePurposeTypes);
}

KeyValue ChargePointConfigurationDeviceModel::getSupportedCiphers12KeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::SupportedCiphers12);
}

KeyValue ChargePointConfigurationDeviceModel::getSupportedCiphers13KeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::SupportedCiphers13);
}

KeyValue ChargePointConfigurationDeviceModel::getSupportedMeasurandsKeyValue() {
    auto result = calculateSupportedMeasurands();
    const auto key = keys::valid_keys::SupportedMeasurands;
    v16::KeyValue kv;
    kv.key = std::move(std::string{v16::keys::convert(key)});
    kv.readonly = v16::keys::is_readonly(key);
    if (!result.empty()) {
        kv.value = std::move(result);
    }
    return kv;
}

KeyValue ChargePointConfigurationDeviceModel::getUseSslDefaultVerifyPathsKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::UseSslDefaultVerifyPaths);
}

KeyValue ChargePointConfigurationDeviceModel::getVerifyCsmsCommonNameKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::VerifyCsmsCommonName);
}

KeyValue ChargePointConfigurationDeviceModel::getVerifyCsmsAllowWildcardsKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::VerifyCsmsAllowWildcards);
}

KeyValue ChargePointConfigurationDeviceModel::getReportSuspendedEVSEReasonChangeKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ReportSuspendedEVSEReasonChange);
}

KeyValue ChargePointConfigurationDeviceModel::getWaitForStopTransactionsOnResetTimeoutKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::WaitForStopTransactionsOnResetTimeout);
}

KeyValue ChargePointConfigurationDeviceModel::getWebsocketPingPayloadKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::WebsocketPingPayload);
}

KeyValue ChargePointConfigurationDeviceModel::getWebsocketPongTimeoutKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::WebsocketPongTimeout);
}

KeyValue ChargePointConfigurationDeviceModel::getTLSKeylogFileKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::TLSKeylogFile);
}

KeyValue ChargePointConfigurationDeviceModel::getUseTPMKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::UseTPM);
}

KeyValue ChargePointConfigurationDeviceModel::getUseTPMSeccLeafCertificateKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::UseTPMSeccLeafCertificate);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getAllowChargingProfileWithoutStartScheduleKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::AllowChargingProfileWithoutStartSchedule);
}

std::optional<KeyValue>
ChargePointConfigurationDeviceModel::getRejectRemoteStartTransactionWithoutConnectorIdKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::RejectRemoteStartTransactionWithoutConnectorId);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getBootNotificationAfterNetworkProfileSwitchKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::BootNotificationAfterNetworkProfileSwitch);
}

std::optional<KeyValue>
ChargePointConfigurationDeviceModel::getRemoteStartTransactionWithoutConnectorIdFindFirstKeyValue() {
    return get_key_value_optional(*storage, resolver,
                                  keys::valid_keys::RemoteStartTransactionWithoutConnectorIdFindFirst);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getAllowOfflineTxForUnknownIdKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::AllowOfflineTxForUnknownId);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCompositeScheduleDefaultLimitAmpsKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CompositeScheduleDefaultLimitAmps);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCompositeScheduleDefaultLimitWattsKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CompositeScheduleDefaultLimitWatts);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCompositeScheduleDefaultNumberPhasesKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CompositeScheduleDefaultNumberPhases);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getConnectorEvseIdsKeyValue() {
    auto stored = getConnectorEvseIds();
    if (!stored.has_value()) {
        return std::nullopt;
    }
    const auto key = keys::valid_keys::ConnectorEvseIds;
    v16::KeyValue kv;
    kv.key = std::string{v16::keys::convert(key)};
    kv.readonly = v16::keys::is_readonly(key);
    kv.value = std::move(*stored);
    return kv;
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getHostNameKeyValue() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), ocpp::v2::Variable{"HostName"});
    const auto value = get_optional<std::string>(*storage, cv, v2::AttributeEnum::Actual);
    if (!value.has_value()) {
        return std::nullopt;
    }
    v16::KeyValue kv;
    kv.key = std::string{v16::keys::convert(v16::keys::valid_keys::HostName)};
    kv.value = value;
    kv.readonly = v16::keys::is_readonly(v16::keys::valid_keys::HostName);
    return kv;
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getIFaceKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::IFace);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getIgnoredProfilePurposesOfflineKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::IgnoredProfilePurposesOffline);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMessageTypesDiscardForQueueingKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MessageTypesDiscardForQueueing);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMessageQueueSizeThresholdKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MessageQueueSizeThreshold);
}

std::optional<std::vector<KeyValue>> ChargePointConfigurationDeviceModel::getAllMeterPublicKeyKeyValues() {
    std::optional<std::vector<KeyValue>> result;
    std::vector<KeyValue> list;

    const auto max = getNumberOfConnectors();

    for (std::uint32_t i = 1; i <= max; i++) {
        auto res = getPublicKeyKeyValue(i);
        if (res) {
            list.push_back(std::move(res.value()));
        }
    }

    if (!list.empty()) {
        result = std::move(list);
    }

    return result;
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getQueueAllMessagesKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::QueueAllMessages);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getReportClearedErrorsKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::ReportClearedErrors);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getSeccLeafSubjectCommonNameKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SeccLeafSubjectCommonName);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getSeccLeafSubjectCountryKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SeccLeafSubjectCountry);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getSeccLeafSubjectOrganizationKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SeccLeafSubjectOrganization);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getSupplyVoltageKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SupplyVoltage);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getSwitchSecurityProfileConnectionTimeoutKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SwitchSecurityProfileConnectionTimeout);
}

void ChargePointConfigurationDeviceModel::setAllowChargingProfileWithoutStartSchedule(bool allow) {
    setInternalAllowChargingProfileWithoutStartSchedule(to_string(allow));
}

void ChargePointConfigurationDeviceModel::setRejectRemoteStartTransactionWithoutConnectorId(bool reject) {
    setInternalRejectRemoteStartTransactionWithoutConnectorId(to_string(reject));
}

void ChargePointConfigurationDeviceModel::setBootNotificationAfterNetworkProfileSwitch(bool enabled) {
    setInternalBootNotificationAfterNetworkProfileSwitch(to_string(enabled));
}

void ChargePointConfigurationDeviceModel::setRemoteStartTransactionWithoutConnectorIdFindFirst(bool find_first) {
    setInternalRemoteStartTransactionWithoutConnectorIdFindFirst(to_string(find_first));
}

void ChargePointConfigurationDeviceModel::setAllowOfflineTxForUnknownId(bool enabled) {
    setInternalAllowOfflineTxForUnknownId(to_string(enabled));
}

void ChargePointConfigurationDeviceModel::setCentralSystemURI(const std::string& centralSystemUri) {
    setInternalCentralSystemURI(centralSystemUri);
}

void ChargePointConfigurationDeviceModel::setCompositeScheduleDefaultLimitAmps(std::int32_t limit_amps) {
    setInternalCompositeScheduleDefaultLimitAmps(std::to_string(limit_amps));
}

void ChargePointConfigurationDeviceModel::setCompositeScheduleDefaultLimitWatts(std::int32_t limit_watts) {
    setInternalCompositeScheduleDefaultLimitWatts(std::to_string(limit_watts));
}

void ChargePointConfigurationDeviceModel::setCompositeScheduleDefaultNumberPhases(std::int32_t number_phases) {
    setInternalCompositeScheduleDefaultNumberPhases(std::to_string(number_phases));
}

void ChargePointConfigurationDeviceModel::setConnectorEvseIds(const std::string& connector_evse_ids) {
    setInternalConnectorEvseIds(connector_evse_ids);
}

bool ChargePointConfigurationDeviceModel::setIgnoredProfilePurposesOffline(
    const std::string& ignored_profile_purposes_offline) {
    return setInternalIgnoredProfilePurposesOffline(ignored_profile_purposes_offline) == SetResult::Accepted;
}

bool ChargePointConfigurationDeviceModel::setMeterPublicKey(const std::int32_t connector_id,
                                                            const std::string& public_key_pem) {
    const auto number_of_connectors = getNumberOfConnectors();
    if (connector_id > number_of_connectors || connector_id < 1) {
        EVLOG_warning << "Cannot set MeterPublicKey for connector " << connector_id
                      << ", because the connector id does not exist.";
        return false;
    }
    if (public_key_pem.find(',') != std::string::npos) {
        EVLOG_warning << "Cannot set MeterPublicKey for connector " << connector_id
                      << ", because the key contains a comma.";
        return false;
    }
    if (public_key_pem.size() > max_configuration_value_length) {
        EVLOG_warning << "Cannot set MeterPublicKey for connector " << connector_id << ", because the key exceeds "
                      << max_configuration_value_length << " characters.";
        return false;
    }

    const std::lock_guard<std::mutex> lock(m_meter_public_keys_mutex);
    // one list element per connector, an empty element for a connector without a key
    const auto stored = get_optional<std::string>(*storage, resolver, keys::valid_keys::MeterPublicKeys);
    auto keys_list = utils::split_string(',', stored.value_or(""));
    if (keys_list.size() < static_cast<std::size_t>(number_of_connectors)) {
        keys_list.resize(static_cast<std::size_t>(number_of_connectors));
    }
    keys_list.at(static_cast<std::size_t>(connector_id - 1)) = public_key_pem;

    const auto res = set_value(*storage, resolver, keys::valid_keys::MeterPublicKeys, utils::to_csl(keys_list));
    if (res != SetResult::Accepted) {
        EVLOG_warning << "Cannot set MeterPublicKey for connector " << connector_id
                      << ", because the device model did not accept the value: " << res;
        return false;
    }
    return true;
}

void ChargePointConfigurationDeviceModel::setOcspRequestInterval(const std::int32_t ocsp_request_interval) {
    setInternalOcspRequestInterval(std::to_string(ocsp_request_interval));
}

void ChargePointConfigurationDeviceModel::setRetryBackoffRandomRange(std::int32_t retry_backoff_random_range) {
    setInternalRetryBackoffRandomRange(std::to_string(retry_backoff_random_range));
}

void ChargePointConfigurationDeviceModel::setRetryBackoffRepeatTimes(std::int32_t retry_backoff_repeat_times) {
    setInternalRetryBackoffRepeatTimes(std::to_string(retry_backoff_repeat_times));
}

void ChargePointConfigurationDeviceModel::setRetryBackoffWaitMinimum(std::int32_t retry_backoff_wait_minimum) {
    setInternalRetryBackoffWaitMinimum(std::to_string(retry_backoff_wait_minimum));
}

void ChargePointConfigurationDeviceModel::setSeccLeafSubjectCommonName(
    const std::string& secc_leaf_subject_common_name) {
    setInternalSeccLeafSubjectCommonName(secc_leaf_subject_common_name);
}

void ChargePointConfigurationDeviceModel::setSeccLeafSubjectCountry(const std::string& secc_leaf_subject_country) {
    setInternalSeccLeafSubjectCountry(secc_leaf_subject_country);
}

void ChargePointConfigurationDeviceModel::setSeccLeafSubjectOrganization(
    const std::string& secc_leaf_subject_organization) {
    setInternalSeccLeafSubjectOrganization(secc_leaf_subject_organization);
}

void ChargePointConfigurationDeviceModel::setStopTransactionIfUnlockNotSupported(
    bool stop_transaction_if_unlock_not_supported) {
    setInternalStopTransactionIfUnlockNotSupported(to_string(stop_transaction_if_unlock_not_supported));
}

void ChargePointConfigurationDeviceModel::setSupplyVoltage(std::int32_t supply_voltage) {
    setInternalSupplyVoltage(std::to_string(supply_voltage));
}

void ChargePointConfigurationDeviceModel::setSwitchSecurityProfileConnectionTimeout(
    std::int32_t switch_security_profile_connection_timeout) {
    setInternalSwitchSecurityProfileConnectionTimeout(std::to_string(switch_security_profile_connection_timeout));
}

void ChargePointConfigurationDeviceModel::setVerifyCsmsAllowWildcards(bool verify_csms_allow_wildcards) {
    setInternalVerifyCsmsAllowWildcards(to_string(verify_csms_allow_wildcards));
}

void ChargePointConfigurationDeviceModel::setReportSuspendedEVSEReasonChange(bool report_suspended_evse_reason_change) {
    setInternalReportSuspendedEVSEReasonChange(to_string(report_suspended_evse_reason_change));
}

void ChargePointConfigurationDeviceModel::setWaitForStopTransactionsOnResetTimeout(
    const int32_t wait_for_stop_transactions_on_reset_timeout) {
    setInternalWaitForStopTransactionsOnResetTimeout(std::to_string(wait_for_stop_transactions_on_reset_timeout));
}

// ----------------------------------------------------------------------------
// Core

std::string ChargePointConfigurationDeviceModel::getConnectorPhaseRotation() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::ConnectorPhaseRotation);
}

std::string ChargePointConfigurationDeviceModel::getMeterValuesAlignedData() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::MeterValuesAlignedData);
}

std::string ChargePointConfigurationDeviceModel::getMeterValuesSampledData() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::MeterValuesSampledData);
}

std::string ChargePointConfigurationDeviceModel::getStopTxnAlignedData() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::StopTxnAlignedData);
}

std::string ChargePointConfigurationDeviceModel::getStopTxnSampledData() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::StopTxnSampledData);
}

std::string ChargePointConfigurationDeviceModel::getSupportedFeatureProfiles() {
    return get_value<std::string>(*storage, resolver, keys::valid_keys::SupportedFeatureProfiles);
}

bool ChargePointConfigurationDeviceModel::getAuthorizeRemoteTxRequests() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::AuthorizeRemoteTxRequests);
}

bool ChargePointConfigurationDeviceModel::getLocalAuthorizeOffline() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::LocalAuthorizeOffline);
}

bool ChargePointConfigurationDeviceModel::getLocalPreAuthorize() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::LocalPreAuthorize);
}

bool ChargePointConfigurationDeviceModel::getStopTransactionOnInvalidId() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::StopTransactionOnInvalidId);
}

bool ChargePointConfigurationDeviceModel::getUnlockConnectorOnEVSideDisconnect() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::UnlockConnectorOnEVSideDisconnect);
}

std::int32_t ChargePointConfigurationDeviceModel::getClockAlignedDataInterval() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::ClockAlignedDataInterval);
}

std::int32_t ChargePointConfigurationDeviceModel::getConnectionTimeOut() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::ConnectionTimeOut);
}

std::int32_t ChargePointConfigurationDeviceModel::getGetConfigurationMaxKeys() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::GetConfigurationMaxKeys);
}

std::int32_t ChargePointConfigurationDeviceModel::getHeartbeatInterval() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::HeartbeatInterval);
}

std::int32_t ChargePointConfigurationDeviceModel::getMeterValueSampleInterval() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::MeterValueSampleInterval);
}

std::int32_t ChargePointConfigurationDeviceModel::getNumberOfConnectors() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::NumberOfConnectors);
}

std::int32_t ChargePointConfigurationDeviceModel::getResetRetries() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::ResetRetries);
}

std::int32_t ChargePointConfigurationDeviceModel::getTransactionMessageAttempts() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::TransactionMessageAttempts);
}

std::int32_t ChargePointConfigurationDeviceModel::getTransactionMessageRetryInterval() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::TransactionMessageRetryInterval);
}

std::vector<MeasurandWithPhase> ChargePointConfigurationDeviceModel::getMeterValuesAlignedDataVector() {
    std::vector<MeasurandWithPhase> result;
    auto vec = csvToMeasurandWithPhaseVector(getMeterValuesAlignedData());
    if (vec) {
        result = std::move(vec.value());
    }
    return result;
}

std::vector<MeasurandWithPhase> ChargePointConfigurationDeviceModel::getMeterValuesSampledDataVector() {
    std::vector<MeasurandWithPhase> result;
    auto vec = csvToMeasurandWithPhaseVector(getMeterValuesSampledData());
    if (vec) {
        result = std::move(vec.value());
    }
    return result;
}

std::optional<bool> ChargePointConfigurationDeviceModel::getAuthorizationCacheEnabled() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::AuthorizationCacheEnabled);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getReserveConnectorZeroSupported() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::ReserveConnectorZeroSupported);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getStopTransactionOnEVSideDisconnect() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::StopTransactionOnEVSideDisconnect);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getBlinkRepeat() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::BlinkRepeat);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getConnectorPhaseRotationMaxLength() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::ConnectorPhaseRotationMaxLength);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getLightIntensity() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::LightIntensity);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getMaxEnergyOnInvalidId() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::MaxEnergyOnInvalidId);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getMeterValuesAlignedDataMaxLength() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::MeterValuesAlignedDataMaxLength);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getMeterValuesSampledDataMaxLength() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::MeterValuesSampledDataMaxLength);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getMinimumStatusDuration() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::MinimumStatusDuration);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getStopTxnAlignedDataMaxLength() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::StopTxnAlignedDataMaxLength);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getStopTxnSampledDataMaxLength() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::StopTxnSampledDataMaxLength);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getSupportedFeatureProfilesMaxLength() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::SupportedFeatureProfilesMaxLength);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getWebsocketPingInterval() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::WebSocketPingInterval);
}

std::set<SupportedFeatureProfiles> ChargePointConfigurationDeviceModel::getSupportedFeatureProfilesSet() {
    return supported_feature_profiles;
}

KeyValue ChargePointConfigurationDeviceModel::getAuthorizeRemoteTxRequestsKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::AuthorizeRemoteTxRequests);
}

KeyValue ChargePointConfigurationDeviceModel::getClockAlignedDataIntervalKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ClockAlignedDataInterval);
}

KeyValue ChargePointConfigurationDeviceModel::getConnectionTimeOutKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ConnectionTimeOut);
}

KeyValue ChargePointConfigurationDeviceModel::getConnectorPhaseRotationKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ConnectorPhaseRotation);
}

KeyValue ChargePointConfigurationDeviceModel::getGetConfigurationMaxKeysKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::GetConfigurationMaxKeys);
}

KeyValue ChargePointConfigurationDeviceModel::getHeartbeatIntervalKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::HeartbeatInterval);
}

KeyValue ChargePointConfigurationDeviceModel::getLocalAuthorizeOfflineKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LocalAuthorizeOffline);
}

KeyValue ChargePointConfigurationDeviceModel::getLocalPreAuthorizeKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LocalPreAuthorize);
}

KeyValue ChargePointConfigurationDeviceModel::getMeterValuesAlignedDataKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::MeterValuesAlignedData);
}

KeyValue ChargePointConfigurationDeviceModel::getMeterValueSampleIntervalKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::MeterValueSampleInterval);
}

KeyValue ChargePointConfigurationDeviceModel::getMeterValuesSampledDataKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::MeterValuesSampledData);
}

KeyValue ChargePointConfigurationDeviceModel::getNumberOfConnectorsKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::NumberOfConnectors);
}

KeyValue ChargePointConfigurationDeviceModel::getResetRetriesKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ResetRetries);
}

KeyValue ChargePointConfigurationDeviceModel::getStopTransactionOnInvalidIdKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::StopTransactionOnInvalidId);
}

KeyValue ChargePointConfigurationDeviceModel::getStopTxnAlignedDataKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::StopTxnAlignedData);
}

KeyValue ChargePointConfigurationDeviceModel::getStopTxnSampledDataKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::StopTxnSampledData);
}

KeyValue ChargePointConfigurationDeviceModel::getSupportedFeatureProfilesKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::SupportedFeatureProfiles);
}

KeyValue ChargePointConfigurationDeviceModel::getTransactionMessageAttemptsKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::TransactionMessageAttempts);
}

KeyValue ChargePointConfigurationDeviceModel::getTransactionMessageRetryIntervalKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::TransactionMessageRetryInterval);
}

KeyValue ChargePointConfigurationDeviceModel::getUnlockConnectorOnEVSideDisconnectKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::UnlockConnectorOnEVSideDisconnect);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getAuthorizationCacheEnabledKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::AuthorizationCacheEnabled);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getBlinkRepeatKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::BlinkRepeat);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getConnectorPhaseRotationMaxLengthKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::ConnectorPhaseRotationMaxLength);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getLightIntensityKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::LightIntensity);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMaxEnergyOnInvalidIdKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MaxEnergyOnInvalidId);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMeterValuesAlignedDataMaxLengthKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MeterValuesAlignedDataMaxLength);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMeterValuesSampledDataMaxLengthKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MeterValuesSampledDataMaxLength);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMinimumStatusDurationKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::MinimumStatusDuration);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getReserveConnectorZeroSupportedKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::ReserveConnectorZeroSupported);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getStopTransactionOnEVSideDisconnectKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::StopTransactionOnEVSideDisconnect);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getStopTxnAlignedDataMaxLengthKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::StopTxnAlignedDataMaxLength);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getStopTxnSampledDataMaxLengthKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::StopTxnSampledDataMaxLength);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getSupportedFeatureProfilesMaxLengthKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SupportedFeatureProfilesMaxLength);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getWebsocketPingIntervalKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::WebSocketPingInterval);
}

void ChargePointConfigurationDeviceModel::setAuthorizationCacheEnabled(bool enabled) {
    setInternalAuthorizationCacheEnabled(to_string(enabled));
}

void ChargePointConfigurationDeviceModel::setAuthorizeRemoteTxRequests(bool enabled) {
    setInternalAuthorizeRemoteTxRequests(to_string(enabled));
}

void ChargePointConfigurationDeviceModel::setBlinkRepeat(std::int32_t blink_repeat) {
    setInternalBlinkRepeat(std::to_string(blink_repeat));
}

void ChargePointConfigurationDeviceModel::setClockAlignedDataInterval(std::int32_t interval) {
    setInternalClockAlignedDataInterval(std::to_string(interval));
}

void ChargePointConfigurationDeviceModel::setConnectionTimeOut(std::int32_t timeout) {
    setInternalConnectionTimeOut(std::to_string(timeout));
}

void ChargePointConfigurationDeviceModel::setConnectorPhaseRotation(const std::string& connector_phase_rotation) {
    setInternalConnectorPhaseRotation(connector_phase_rotation);
}

void ChargePointConfigurationDeviceModel::setHeartbeatInterval(std::int32_t interval) {
    setInternalHeartbeatInterval(std::to_string(interval));
}

void ChargePointConfigurationDeviceModel::setLightIntensity(std::int32_t light_intensity) {
    setInternalLightIntensity(std::to_string(light_intensity));
}

void ChargePointConfigurationDeviceModel::setLocalAuthorizeOffline(bool local_authorize_offline) {
    setInternalLocalAuthorizeOffline(to_string(local_authorize_offline));
}

void ChargePointConfigurationDeviceModel::setLocalPreAuthorize(bool local_pre_authorize) {
    setInternalLocalPreAuthorize(to_string(local_pre_authorize));
}

void ChargePointConfigurationDeviceModel::setMaxEnergyOnInvalidId(std::int32_t max_energy) {
    setInternalMaxEnergyOnInvalidId(std::to_string(max_energy));
}

bool ChargePointConfigurationDeviceModel::setMeterValuesAlignedData(const std::string& meter_values_aligned_data) {
    return setInternalMeterValuesAlignedData(meter_values_aligned_data) == SetResult::Accepted;
}

bool ChargePointConfigurationDeviceModel::setMeterValuesSampledData(const std::string& meter_values_sampled_data) {
    return setInternalMeterValuesSampledData(meter_values_sampled_data) == SetResult::Accepted;
}

void ChargePointConfigurationDeviceModel::setMeterValueSampleInterval(std::int32_t interval) {
    setInternalMeterValueSampleInterval(std::to_string(interval));
}

void ChargePointConfigurationDeviceModel::setMinimumStatusDuration(std::int32_t minimum_status_duration) {
    setInternalMinimumStatusDuration(std::to_string(minimum_status_duration));
}

void ChargePointConfigurationDeviceModel::setResetRetries(std::int32_t retries) {
    setInternalResetRetries(std::to_string(retries));
}

void ChargePointConfigurationDeviceModel::setStopTransactionOnInvalidId(bool stop_transaction_on_invalid_id) {
    setInternalStopTransactionOnInvalidId(to_string(stop_transaction_on_invalid_id));
}

bool ChargePointConfigurationDeviceModel::setStopTxnAlignedData(const std::string& stop_txn_aligned_data) {
    return setInternalStopTxnAlignedData(stop_txn_aligned_data) == SetResult::Accepted;
}

bool ChargePointConfigurationDeviceModel::setStopTxnSampledData(const std::string& stop_txn_sampled_data) {
    return setInternalStopTxnSampledData(stop_txn_sampled_data) == SetResult::Accepted;
}

void ChargePointConfigurationDeviceModel::setTransactionMessageAttempts(std::int32_t attempts) {
    setInternalTransactionMessageAttempts(std::to_string(attempts));
}

void ChargePointConfigurationDeviceModel::setTransactionMessageRetryInterval(std::int32_t retry_interval) {
    setInternalTransactionMessageRetryInterval(std::to_string(retry_interval));
}

void ChargePointConfigurationDeviceModel::setUnlockConnectorOnEVSideDisconnect(
    bool unlock_connector_on_ev_side_disconnect) {
    setInternalUnlockConnectorOnEVSideDisconnect(to_string(unlock_connector_on_ev_side_disconnect));
}

void ChargePointConfigurationDeviceModel::setWebsocketPingInterval(std::int32_t websocket_ping_interval) {
    setInternalWebsocketPingInterval(std::to_string(websocket_ping_interval));
}

// ----------------------------------------------------------------------------
// Firmware Management

std::optional<std::string> ChargePointConfigurationDeviceModel::getSupportedFileTransferProtocols() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::SupportedFileTransferProtocols);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getSupportedFileTransferProtocolsKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SupportedFileTransferProtocols);
}

// ----------------------------------------------------------------------------
// Smart Charging

// Convert a single OCPP 2.x charging rate unit token ("A", "W") to the OCPP 1.6 representation
// ("Current", "Power"). Unknown tokens pass through unchanged.
static std::string charging_rate_unit_token_v2_to_v16(const std::string& token) {
    if (token == "A") {
        return "Current";
    }
    if (token == "W") {
        return "Power";
    }
    return token;
}

// Convert a CSL of charging rate units from OCPP 2.x ("A", "W") to OCPP 1.6 ("Current", "Power").
static std::string charging_rate_unit_csl_v2_to_v16(const std::string& v2_csl) {
    const auto tokens = utils::from_csl(v2_csl);
    std::vector<std::string> result;
    result.reserve(tokens.size());
    for (const auto& token : tokens) {
        result.push_back(charging_rate_unit_token_v2_to_v16(token));
    }
    return utils::to_csl(result);
}

std::string ChargePointConfigurationDeviceModel::getChargingScheduleAllowedChargingRateUnit() {
    const auto raw =
        get_value<std::string>(*storage, resolver, keys::valid_keys::ChargingScheduleAllowedChargingRateUnit);
    return charging_rate_unit_csl_v2_to_v16(raw);
}

std::int32_t ChargePointConfigurationDeviceModel::getChargeProfileMaxStackLevel() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::ChargeProfileMaxStackLevel);
}

std::int32_t ChargePointConfigurationDeviceModel::getChargingScheduleMaxPeriods() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::ChargingScheduleMaxPeriods);
}

std::int32_t ChargePointConfigurationDeviceModel::getMaxChargingProfilesInstalled() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::MaxChargingProfilesInstalled);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getConnectorSwitch3to1PhaseSupported() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::ConnectorSwitch3to1PhaseSupported);
}

std::vector<ChargingRateUnit> ChargePointConfigurationDeviceModel::getChargingScheduleAllowedChargingRateUnitVector() {
    std::vector<ChargingRateUnit> result;
    const auto csl =
        get_optional<std::string>(*storage, resolver, keys::valid_keys::ChargingScheduleAllowedChargingRateUnit);
    if (csl) {
        const auto components = utils::from_csl(csl.value());
        for (const auto& component : components) {
            if (component == "Current" || component == "A") {
                result.push_back(ChargingRateUnit::A);
            } else if (component == "Power" || component == "W") {
                result.push_back(ChargingRateUnit::W);
            }
        }
    }
    return result;
}

KeyValue ChargePointConfigurationDeviceModel::getChargeProfileMaxStackLevelKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ChargeProfileMaxStackLevel);
}

KeyValue ChargePointConfigurationDeviceModel::getChargingScheduleAllowedChargingRateUnitKeyValue() {
    auto kv = get_key_value(*storage, resolver, keys::valid_keys::ChargingScheduleAllowedChargingRateUnit);
    kv.value.emplace(getChargingScheduleAllowedChargingRateUnit());
    return kv;
}

KeyValue ChargePointConfigurationDeviceModel::getChargingScheduleMaxPeriodsKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ChargingScheduleMaxPeriods);
}

KeyValue ChargePointConfigurationDeviceModel::getMaxChargingProfilesInstalledKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::MaxChargingProfilesInstalled);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getConnectorSwitch3to1PhaseSupportedKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::ConnectorSwitch3to1PhaseSupported);
}

// ----------------------------------------------------------------------------
// Security

bool ChargePointConfigurationDeviceModel::getDisableSecurityEventNotifications() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::DisableSecurityEventNotifications);
}

std::int32_t ChargePointConfigurationDeviceModel::getSecurityProfile() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::SecurityProfile);
    return get_value<std::int32_t>(*storage, cv, v2::AttributeEnum::Actual);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getAuthorizationKey() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    namespace CC = ocpp::v2::ControllerComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::BasicAuthPassword);
    const auto nc_val = get_optional<std::string>(*storage, cv, v2::AttributeEnum::Actual, true);
    if (nc_val.has_value() && !nc_val->empty()) {
        return nc_val;
    }
    // Per-slot BasicAuthPassword is empty: fall back to the global SecurityCtrlr.BasicAuthPassword
    return get_optional<std::string>(*storage, CC::BasicAuthPassword, v2::AttributeEnum::Actual, true);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getCpoName() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::CpoName);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getAdditionalRootCertificateCheck() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::AdditionalRootCertificateCheck);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getCertificateSignedMaxChainSize() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::CertificateSignedMaxChainSize);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getCertificateStoreMaxLength() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::CertificateStoreMaxLength);
}

KeyValue ChargePointConfigurationDeviceModel::getDisableSecurityEventNotificationsKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::DisableSecurityEventNotifications);
}

KeyValue ChargePointConfigurationDeviceModel::getSecurityProfileKeyValue() {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::SecurityProfile);
    v16::KeyValue kv;
    kv.key = std::string{v16::keys::convert(v16::keys::valid_keys::SecurityProfile)};
    kv.value = get_optional<std::string>(*storage, cv, v2::AttributeEnum::Actual);
    kv.readonly = v16::keys::is_readonly(v16::keys::valid_keys::SecurityProfile);
    return kv;
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getAdditionalRootCertificateCheckKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::AdditionalRootCertificateCheck);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getAuthorizationKeyKeyValue() {
    // AuthorizationKey is writeOnly so we return a dummy when a value is set
    // a KeyValue is always returned
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(active_network_slot(), NC::BasicAuthPassword);
    const auto key = keys::valid_keys::AuthorizationKey;
    v16::KeyValue kv;
    kv.key = std::move(std::string{v16::keys::convert(key)});
    kv.readonly = v16::keys::is_readonly(key);
    if (key_exists(*storage, cv.component, cv.variable.value())) {
        kv.value = "DummyAuthorizationKey";
    }
    return kv;
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCertificateSignedMaxChainSizeKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CertificateSignedMaxChainSize);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCertificateStoreMaxLengthKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CertificateStoreMaxLength);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCpoNameKeyValue() {
    // a KeyValue is always returned
    const auto key = keys::valid_keys::CpoName;
    v16::KeyValue kv;
    kv.key = std::move(std::string{v16::keys::convert(key)});
    kv.readonly = v16::keys::is_readonly(key);
    kv.value = get_optional<std::string>(*storage, resolver, key);
    return kv;
}

void ChargePointConfigurationDeviceModel::setAuthorizationKey(const std::string& authorization_key) {
    setInternalAuthorizationKey(authorization_key);
}

void ChargePointConfigurationDeviceModel::setCpoName(const std::string& cpo_name) {
    setInternalCpoName(cpo_name);
}

void ChargePointConfigurationDeviceModel::setDisableSecurityEventNotifications(
    bool disable_security_event_notifications) {
    setInternalDisableSecurityEventNotifications(to_string(disable_security_event_notifications));
}

void ChargePointConfigurationDeviceModel::setSecurityProfile(std::int32_t security_profile) {
    setInternalSecurityProfile(std::to_string(security_profile));
}

void ChargePointConfigurationDeviceModel::set_security_profile_for_slot(std::int32_t slot,
                                                                        std::int32_t security_profile) {
    namespace NC = ocpp::v2::NetworkConfigurationComponentVariables;
    const auto cv = NC::get_component_variable(slot, NC::SecurityProfile);
    set_value(*storage, cv.component, cv.variable.value(), std::to_string(security_profile));
}

// ----------------------------------------------------------------------------
// Local Auth List Management

bool ChargePointConfigurationDeviceModel::getLocalAuthListEnabled() {
    const auto get_result = get_optional<bool>(*storage, resolver, keys::valid_keys::LocalAuthListEnabled);
    return get_result.value_or(false);
}

std::int32_t ChargePointConfigurationDeviceModel::getLocalAuthListMaxLength() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::LocalAuthListMaxLength);
}

std::int32_t ChargePointConfigurationDeviceModel::getSendLocalListMaxLength() {
    return get_value<std::int32_t>(*storage, resolver, keys::valid_keys::SendLocalListMaxLength);
}

KeyValue ChargePointConfigurationDeviceModel::getLocalAuthListEnabledKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LocalAuthListEnabled);
}

KeyValue ChargePointConfigurationDeviceModel::getLocalAuthListMaxLengthKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::LocalAuthListMaxLength);
}

KeyValue ChargePointConfigurationDeviceModel::getSendLocalListMaxLengthKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::SendLocalListMaxLength);
}

void ChargePointConfigurationDeviceModel::setLocalAuthListEnabled(bool local_auth_list_enabled) {
    setInternalLocalAuthListEnabled(to_string(local_auth_list_enabled));
}

// ----------------------------------------------------------------------------
// PnC

bool ChargePointConfigurationDeviceModel::getContractValidationOffline() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::ContractValidationOffline);
}

bool ChargePointConfigurationDeviceModel::getISO15118CertificateManagementEnabled() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::ISO15118CertificateManagementEnabled);
}

bool ChargePointConfigurationDeviceModel::getISO15118PnCEnabled() {
    return get_value<bool>(*storage, resolver, keys::valid_keys::ISO15118PnCEnabled);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getCentralContractValidationAllowed() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::CentralContractValidationAllowed);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getCertSigningRepeatTimes() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::CertSigningRepeatTimes);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getCertSigningWaitMinimum() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::CertSigningWaitMinimum);
}

KeyValue ChargePointConfigurationDeviceModel::getContractValidationOfflineKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ContractValidationOffline);
}

KeyValue ChargePointConfigurationDeviceModel::getISO15118CertificateManagementEnabledKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ISO15118CertificateManagementEnabled);
}

KeyValue ChargePointConfigurationDeviceModel::getISO15118PnCEnabledKeyValue() {
    return get_key_value(*storage, resolver, keys::valid_keys::ISO15118PnCEnabled);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCentralContractValidationAllowedKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CentralContractValidationAllowed);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCertSigningRepeatTimesKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CertSigningRepeatTimes);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCertSigningWaitMinimumKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CertSigningWaitMinimum);
}

void ChargePointConfigurationDeviceModel::setContractValidationOffline(bool contract_validation_offline) {
    setInternalContractValidationOffline(to_string(contract_validation_offline));
}

void ChargePointConfigurationDeviceModel::setCentralContractValidationAllowed(
    bool central_contract_validation_allowed) {
    setInternalCentralContractValidationAllowed(to_string(central_contract_validation_allowed));
}

void ChargePointConfigurationDeviceModel::setCertSigningRepeatTimes(std::int32_t cert_signing_repeat_times) {
    setInternalCertSigningRepeatTimes(std::to_string(cert_signing_repeat_times));
}

void ChargePointConfigurationDeviceModel::setCertSigningWaitMinimum(std::int32_t cert_signing_wait_minimum) {
    setInternalCertSigningWaitMinimum(std::to_string(cert_signing_wait_minimum));
}

void ChargePointConfigurationDeviceModel::setISO15118CertificateManagementEnabled(
    bool iso15118_certificate_management_enabled) {
    setInternalISO15118CertificateManagementEnabled(to_string(iso15118_certificate_management_enabled));
}

void ChargePointConfigurationDeviceModel::setISO15118PnCEnabled(bool iso15118_pnc_enabled) {
    setInternalISO15118PnCEnabled(to_string(iso15118_pnc_enabled));
}

// ----------------------------------------------------------------------------
// California Pricing

bool ChargePointConfigurationDeviceModel::getCustomDisplayCostAndPriceEnabled() {
    const auto get_result = get_optional<bool>(*storage, resolver, keys::valid_keys::CustomDisplayCostAndPrice);
    return get_result.value_or(false);
}

TariffMessage ChargePointConfigurationDeviceModel::getDefaultTariffMessage(bool offline) {
    // DefaultPrice and DefaultPriceText are JSON strings

    TariffMessage tariff_message;
    const auto& default_price = get_optional<std::string>(*storage, resolver, keys::valid_keys::DefaultPrice);
    const auto& default_price_text = get_optional<std::string>(*storage, resolver, keys::valid_keys::DefaultPriceText);
    const std::string_view key = offline ? "priceTextOffline" : "priceText";

    if (default_price) {
        try {
            const auto default_price_json = json::parse(default_price.value());
            if (default_price_json.contains(key)) {
                DisplayMessageContent content;
                content.message = default_price_json.at(key);
                content.language = getLanguage();
                tariff_message.message.push_back(content);
            }
        } catch (const std::exception& ex) {
            EVLOG_error << "Default price json not correct, can not fetch default price : " << ex.what();
        }
    }

    if (default_price_text) {
        try {
            const auto default_price_text_json = json::parse(default_price_text.value());
            if (default_price_text_json.contains("priceTexts")) {
                for (const auto& item : default_price_text_json.at("priceTexts")) {
                    if (item.contains(key) && item.contains("language")) {
                        DisplayMessageContent content;
                        content.message = item.at(key);
                        content.language = item.at("language");
                        tariff_message.message.push_back(content);
                    }
                }
            }
        } catch (const std::exception& ex) {
            EVLOG_error << "Default price text json not correct, can not fetch default price text : " << ex.what();
        }
    }

    if (!default_price && !default_price_text) {
        EVLOG_warning << "No CostAndPrice configuration found, returning empty TariffMessage.";
    } else if (tariff_message.message.empty()) {
        EVLOG_warning << "No tariff message found in CostAndPrice configuration, returning empty TariffMessage.";
    }

    return tariff_message;
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getDefaultPrice() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::DefaultPrice);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getDefaultPriceText(const std::string& language) {
    // DefaultPriceText is a JSON string

    const auto& default_price_text = get_optional<std::string>(*storage, resolver, keys::valid_keys::DefaultPriceText);
    std::optional<std::string> result;

    if (default_price_text) {
        try {
            const auto default_price_text_json = json::parse(default_price_text.value());
            json json_result = json::object();

            if (default_price_text_json.contains("priceTexts")) {
                for (const auto& price_text : default_price_text_json.at("priceTexts").items()) {
                    if (language == price_text.value().at("language").get<std::string>()) {
                        // Language found.
                        json_result["priceText"] = price_text.value().at("priceText");
                        if (price_text.value().contains("priceTextOffline")) {
                            json_result["priceTextOffline"] = price_text.value().at("priceTextOffline");
                        }
                        result = json_result.dump(2);
                        break;
                    }
                }
            }
        } catch (const std::exception& ex) {
            EVLOG_error << "Default price text json not correct, can not fetch default price text : " << ex.what();
        }
    }

    return result;
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getDisplayTimeOffset() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::TimeOffset);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getLanguage() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::Language);
}
std::optional<std::string> ChargePointConfigurationDeviceModel::getMultiLanguageSupportedLanguages() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::SupportedLanguages);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getNextTimeOffsetTransitionDateTime() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::NextTimeOffsetTransitionDateTime);
}

std::optional<std::string> ChargePointConfigurationDeviceModel::getTimeOffsetNextTransition() {
    return get_optional<std::string>(*storage, resolver, keys::valid_keys::TimeOffsetNextTransition);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getCustomIdleFeeAfterStop() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::CustomIdleFeeAfterStop);
}

std::optional<bool> ChargePointConfigurationDeviceModel::getCustomMultiLanguageMessagesEnabled() {
    return get_optional<bool>(*storage, resolver, keys::valid_keys::CustomMultiLanguageMessages);
}

std::optional<std::int32_t> ChargePointConfigurationDeviceModel::getWaitForSetUserPriceTimeout() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::WaitForSetUserPriceTimeout);
}

std::optional<std::uint32_t> ChargePointConfigurationDeviceModel::getPriceNumberOfDecimalsForCostValues() {
    return get_optional<std::int32_t>(*storage, resolver, keys::valid_keys::NumberOfDecimalsForCostValues);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCustomDisplayCostAndPriceEnabledKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CustomDisplayCostAndPrice);
}

KeyValue ChargePointConfigurationDeviceModel::getDefaultPriceTextKeyValue(const std::string& language) {
    KeyValue result;
    result.key = "DefaultPriceText," + language;
    result.readonly = false;
    const auto get_result = getDefaultPriceText(language);
    if (get_result) {
        result.value = get_result.value();
    } else {
        // It's a bit odd to return an empty string here, but it must be possible to set a default price text for a
        // new language. But since the 'set' function for configurations first performs a 'get' and does not
        // continue if it receives a nullopt, we can better just return an empty string so the 'set' function can
        // continue. Resolving it differently required more complexer code, this was the easiest way to do it.
        result.value = "";
    }
    return result;
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCustomIdleFeeAfterStopKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CustomIdleFeeAfterStop);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getCustomMultiLanguageMessagesEnabledKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::CustomMultiLanguageMessages);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getDefaultPriceKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::DefaultPrice);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getDisplayTimeOffsetKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::TimeOffset);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getLanguageKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::Language);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getMultiLanguageSupportedLanguagesKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::SupportedLanguages);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getNextTimeOffsetTransitionDateTimeKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::NextTimeOffsetTransitionDateTime);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getPriceNumberOfDecimalsForCostValuesKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::NumberOfDecimalsForCostValues);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getTimeOffsetNextTransitionKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::TimeOffsetNextTransition);
}

std::optional<KeyValue> ChargePointConfigurationDeviceModel::getWaitForSetUserPriceTimeoutKeyValue() {
    return get_key_value_optional(*storage, resolver, keys::valid_keys::WaitForSetUserPriceTimeout);
}

std::optional<std::vector<KeyValue>> ChargePointConfigurationDeviceModel::getAllDefaultPriceTextKeyValues() {
    std::optional<std::vector<KeyValue>> result;

    // DefaultPriceText is a JSON string
    const auto& default_price_text = get_optional<std::string>(*storage, resolver, keys::valid_keys::DefaultPriceText);

    if (default_price_text) {
        std::vector<KeyValue> key_values;
        try {
            const auto default_price_text_json = json::parse(default_price_text.value());
            if (default_price_text_json.contains("priceTexts")) {
                for (auto& price_text : default_price_text_json.at("priceTexts").items()) {
                    json result = json::object();
                    const std::string language = price_text.value().at("language");
                    result["priceText"] = price_text.value().at("priceText");
                    if (price_text.value().contains("priceTextOffline")) {
                        result["priceTextOffline"] = price_text.value().at("priceTextOffline");
                    }

                    KeyValue kv;
                    kv.value = result.dump(2);
                    kv.readonly = false;
                    kv.key = "DefaultPriceText," + language;
                    key_values.push_back(kv);
                }
            }
        } catch (const std::exception& ex) {
            EVLOG_error << "Default price text json not correct, can not fetch default price text : " << ex.what();
        }

        if (!key_values.empty()) {
            result = std::move(key_values);
        }
    }

    return result;
}

void ChargePointConfigurationDeviceModel::setCustomIdleFeeAfterStop(bool value) {
    setInternalCustomIdleFeeAfterStop(to_string(value));
}

ConfigurationStatus ChargePointConfigurationDeviceModel::setDefaultPrice(const std::string& value) {
    return convert(setInternalDefaultPrice(value));
}

ConfigurationStatus ChargePointConfigurationDeviceModel::setDefaultPriceText(const CiString<50>& key,
                                                                             const CiString<500>& value) {
    return convert(setInternalDefaultPriceText(key, value));
}

ConfigurationStatus ChargePointConfigurationDeviceModel::setDisplayTimeOffset(const std::string& offset) {
    return convert(setInternalDisplayTimeOffset(offset));
}

void ChargePointConfigurationDeviceModel::setLanguage(const std::string& language) {
    setInternalLanguage(language);
}

ConfigurationStatus
ChargePointConfigurationDeviceModel::setNextTimeOffsetTransitionDateTime(const std::string& date_time) {
    return convert(setInternalNextTimeOffsetTransitionDateTime(date_time));
}

ConfigurationStatus ChargePointConfigurationDeviceModel::setTimeOffsetNextTransition(const std::string& offset) {
    return convert(setInternalTimeOffsetNextTransition(offset));
}

void ChargePointConfigurationDeviceModel::setWaitForSetUserPriceTimeout(std::int32_t wait_for_set_user_price_timeout) {
    setInternalWaitForSetUserPriceTimeout(std::to_string(wait_for_set_user_price_timeout));
}

// ----------------------------------------------------------------------------
// Custom

std::optional<KeyValue> ChargePointConfigurationDeviceModel::get(const CiString<50>& key) {
    const std::string key_str{key};
    const auto sv_key_opt = keys::convert(key_str);

    if (sv_key_opt) {
        if (!shouldExposeKey(sv_key_opt.value())) {
            return std::nullopt;
        }

        return get_key_value_optional(*storage, resolver, sv_key_opt.value(), connected_network_slot());
    }

    if (supported_feature_profiles.find(SupportedFeatureProfiles::CostAndPrice) != supported_feature_profiles.end() &&
        key_str.rfind("DefaultPriceText", 0) == 0 && getCustomMultiLanguageMessagesEnabled().value_or(false)) {
        const auto language_parts = utils::split_string(',', key_str);
        if (language_parts.size() > 1) {
            return getDefaultPriceTextKeyValue(language_parts.at(1));
        }
    }

    if (key_str.rfind("MeterPublicKey", 0) == 0) {
        const auto connector_id = extractConnectorIdFromMeterPublicKey(key_str);
        if (connector_id.has_value()) {
            return getPublicKeyKeyValue(connector_id.value());
        }
    }

    return getCustomKeyValue(key_str);
}

std::vector<KeyValue> ChargePointConfigurationDeviceModel::get_all_key_value() {
    using namespace v2::ControllerComponentVariables;

    std::vector<KeyValue> all;
    v16::utils::OrderedUniqueStringList valid_measurands;
    const auto report = storage->get_base_report_data(v2::ReportBaseEnum::FullInventory);
    for (const auto& entry : report) {
        const auto& component = entry.component;
        const auto& variable = entry.variable;
        const auto& value_attribute = entry.variableAttribute;
        auto attribute = v2::AttributeEnum::Actual;
        auto mutability = v2::MutabilityEnum::ReadOnly;
        std::optional<std::string> value;
        if (!value_attribute.empty()) {
            attribute = value_attribute.front().type.value_or(v2::AttributeEnum::Actual);
            mutability = value_attribute.front().mutability.value_or(v2::MutabilityEnum::ReadOnly);
            value = value_attribute.front().value;
        }
        try {
            // convert to OCPP 1.6 key
            const auto v16_key_opt = resolver.cv_to_known_key(component, variable, attribute);
            if (v16_key_opt) {
                // convert string to enum
                const auto key = keys::convert(*v16_key_opt);
                if (key) {
                    if (keys::is_hidden(key.value())) {
                        continue;
                    }

                    const auto feature = keys::get_profile(*key);
                    if (feature) {
                        // check key is valid against the supported profiles
                        if (const auto it = supported_feature_profiles.find(*feature);
                            it != supported_feature_profiles.end()) {
                            appendReportKeyValue(all, key.value(), value, mutability);
                        }
                    } else {
                        EVLOG_warning << "OCPP 1.6 key not associated with a profile: " << *v16_key_opt;
                    }

                    if (key == keys::valid_keys::MeterValuesAlignedData) {
                        add_to_list(valid_measurands, entry);
                    } else if (key == keys::valid_keys::StopTxnAlignedData) {
                        add_to_list(valid_measurands, entry);
                    } else if (key == keys::valid_keys::StopTxnSampledData) {
                        add_to_list(valid_measurands, entry);
                    } else if (key == keys::valid_keys::MeterValuesSampledData) {
                        add_to_list(valid_measurands, entry);
                    }
                } else {
                    EVLOG_warning << "OCPP 1.6 key not recognised: " << *v16_key_opt;
                }
            } else {
                if (is_same(SampledDataTxStartedMeasurands, component, variable)) {
                    add_to_list(valid_measurands, entry);
                }
            }
        } catch (std::exception& ex) {
            EVLOG_error << "Device model '" << component.name << "' not supported: " << ex.what();
        }
    }

    appendCustomKeyValues(all);
    appendActiveNetworkConfigKeyValues(all);

    appendMaxLimitKeyValues(all);
    appendSupportedMeasurandsKeyValue(all, valid_measurands);

    return all;
}

std::optional<ConfigurationStatus> ChargePointConfigurationDeviceModel::set(const CiString<50>& key,
                                                                            const CiString<500>& value) {
    std::optional<ConfigurationStatus> result;
    const std::string key_str{key};
    const std::string value_str{value};
    const auto sv_key_opt = keys::convert(key_str);

    if (sv_key_opt) {
        const auto sv_key = sv_key_opt.value();

        switch (sv_key) {
        case keys::valid_keys::AllowChargingProfileWithoutStartSchedule:
            result = convert(setInternalAllowChargingProfileWithoutStartSchedule(value_str));
            break;
        case keys::valid_keys::AllowOfflineTxForUnknownId:
            result = convert(setInternalAllowOfflineTxForUnknownId(value_str));
            break;
        case keys::valid_keys::CompositeScheduleDefaultLimitAmps:
            result = convert(setInternalCompositeScheduleDefaultLimitAmps(value_str));
            break;
        case keys::valid_keys::CompositeScheduleDefaultLimitWatts:
            result = convert(setInternalCompositeScheduleDefaultLimitWatts(value_str));
            break;
        case keys::valid_keys::CompositeScheduleDefaultNumberPhases:
            result = convert(setInternalCompositeScheduleDefaultNumberPhases(value_str));
            break;
        case keys::valid_keys::ConnectorEvseIds:
            result = convert(setInternalConnectorEvseIds(value_str));
            break;
        case keys::valid_keys::CustomDisplayCostAndPrice:
            result = convert(setInternalCustomDisplayCostAndPrice(value_str));
            break;
        case keys::valid_keys::IgnoredProfilePurposesOffline:
            result = convert(setInternalIgnoredProfilePurposesOffline(value_str));
            break;
        case keys::valid_keys::OcspRequestInterval:
            result = convert(setInternalOcspRequestInterval(value_str));
            break;
        case keys::valid_keys::RejectRemoteStartTransactionWithoutConnectorId:
            result = convert(setInternalRejectRemoteStartTransactionWithoutConnectorId(value_str));
            break;
        case keys::valid_keys::BootNotificationAfterNetworkProfileSwitch:
            result = convert(setInternalBootNotificationAfterNetworkProfileSwitch(value_str));
            break;
        case keys::valid_keys::RemoteStartTransactionWithoutConnectorIdFindFirst:
            result = convert(setInternalRemoteStartTransactionWithoutConnectorIdFindFirst(value_str));
            break;
        case keys::valid_keys::ReportSuspendedEVSEReasonChange:
            result = convert(setInternalReportSuspendedEVSEReasonChange(value_str));
            break;
        case keys::valid_keys::RetryBackoffRandomRange:
            result = convert(setInternalRetryBackoffRandomRange(value_str));
            break;
        case keys::valid_keys::RetryBackoffRepeatTimes:
            result = convert(setInternalRetryBackoffRepeatTimes(value_str));
            break;
        case keys::valid_keys::RetryBackoffWaitMinimum:
            result = convert(setInternalRetryBackoffWaitMinimum(value_str));
            break;
        case keys::valid_keys::SeccLeafSubjectCommonName:
            result = convert(setInternalSeccLeafSubjectCommonName(value_str));
            break;
        case keys::valid_keys::SeccLeafSubjectCountry:
            result = convert(setInternalSeccLeafSubjectCountry(value_str));
            break;
        case keys::valid_keys::SeccLeafSubjectOrganization:
            result = convert(setInternalSeccLeafSubjectOrganization(value_str));
            break;
        case keys::valid_keys::StopTransactionIfUnlockNotSupported:
            result = convert(setInternalStopTransactionIfUnlockNotSupported(value_str));
            break;
        case keys::valid_keys::SupplyVoltage:
            result = convert(setInternalSupplyVoltage(value_str));
            break;
        case keys::valid_keys::SwitchSecurityProfileConnectionTimeout:
            result = convert(setInternalSwitchSecurityProfileConnectionTimeout(value_str));
            break;
        case keys::valid_keys::VerifyCsmsAllowWildcards:
            result = convert(setInternalVerifyCsmsAllowWildcards(value_str));
            break;
        case keys::valid_keys::WaitForStopTransactionsOnResetTimeout:
            result = convert(setInternalWaitForStopTransactionsOnResetTimeout(value_str));
            break;
        case keys::valid_keys::AuthorizationCacheEnabled:
            result = convert(setInternalAuthorizationCacheEnabled(value_str));
            break;
        case keys::valid_keys::AuthorizeRemoteTxRequests:
            result = convert(setInternalAuthorizeRemoteTxRequests(value_str));
            break;
        case keys::valid_keys::BlinkRepeat:
            result = convert(setInternalBlinkRepeat(value_str));
            break;
        case keys::valid_keys::ClockAlignedDataInterval:
            result = convert(setInternalClockAlignedDataInterval(value_str));
            break;
        case keys::valid_keys::ConnectionTimeOut:
            result = convert(setInternalConnectionTimeOut(value_str));
            break;
        case keys::valid_keys::ConnectorPhaseRotation:
            result = convert(setInternalConnectorPhaseRotation(value_str));
            break;
        case keys::valid_keys::HeartbeatInterval:
            result = convert(setInternalHeartbeatInterval(value_str));
            break;
        case keys::valid_keys::LightIntensity:
            result = convert(setInternalLightIntensity(value_str));
            break;
        case keys::valid_keys::LocalAuthorizeOffline:
            result = convert(setInternalLocalAuthorizeOffline(value_str));
            break;
        case keys::valid_keys::LocalPreAuthorize:
            result = convert(setInternalLocalPreAuthorize(value_str));
            break;
        case keys::valid_keys::MaxEnergyOnInvalidId:
            result = convert(setInternalMaxEnergyOnInvalidId(value_str));
            break;
        case keys::valid_keys::MeterValuesAlignedData:
            result = convert(setInternalMeterValuesAlignedData(value_str));
            break;
        case keys::valid_keys::MeterValuesSampledData:
            result = convert(setInternalMeterValuesSampledData(value_str));
            break;
        case keys::valid_keys::MeterValueSampleInterval:
            result = convert(setInternalMeterValueSampleInterval(value_str));
            break;
        case keys::valid_keys::MinimumStatusDuration:
            result = convert(setInternalMinimumStatusDuration(value_str));
            break;
        case keys::valid_keys::ResetRetries:
            result = convert(setInternalResetRetries(value_str));
            break;
        case keys::valid_keys::StopTransactionOnInvalidId:
            result = convert(setInternalStopTransactionOnInvalidId(value_str));
            break;
        case keys::valid_keys::StopTxnAlignedData:
            result = convert(setInternalStopTxnAlignedData(value_str));
            break;
        case keys::valid_keys::StopTxnSampledData:
            result = convert(setInternalStopTxnSampledData(value_str));
            break;
        case keys::valid_keys::TransactionMessageAttempts:
            result = convert(setInternalTransactionMessageAttempts(value_str));
            break;
        case keys::valid_keys::TransactionMessageRetryInterval:
            result = convert(setInternalTransactionMessageRetryInterval(value_str));
            break;
        case keys::valid_keys::UnlockConnectorOnEVSideDisconnect:
            result = convert(setInternalUnlockConnectorOnEVSideDisconnect(value_str));
            break;
        case keys::valid_keys::WebSocketPingInterval:
            result = convert(setInternalWebsocketPingInterval(value_str));
            break;
        case keys::valid_keys::AuthorizationKey:
            result = convert(setInternalAuthorizationKey(value_str));
            break;
        case keys::valid_keys::CpoName:
            result = convert(setInternalCpoName(value_str));
            break;
        case keys::valid_keys::DisableSecurityEventNotifications:
            result = convert(setInternalDisableSecurityEventNotifications(value_str));
            break;
        case keys::valid_keys::SecurityProfile:
            result = ConfigurationStatus::Accepted; // do nothing here (key is valid!); actual update done via
                                                    // setSecurityProfile() after validation
            break;
        case keys::valid_keys::ISO15118CertificateManagementEnabled:
            result = convert(setInternalISO15118CertificateManagementEnabled(value_str));
            break;
        case keys::valid_keys::LocalAuthListEnabled:
            result = convert(setInternalLocalAuthListEnabled(value_str));
            break;
        case keys::valid_keys::ContractValidationOffline:
            result = convert(setInternalContractValidationOffline(value_str));
            break;
        case keys::valid_keys::CentralContractValidationAllowed:
            result = convert(setInternalCentralContractValidationAllowed(value_str));
            break;
        case keys::valid_keys::CertSigningRepeatTimes:
            result = convert(setInternalCertSigningRepeatTimes(value_str));
            break;
        case keys::valid_keys::CertSigningWaitMinimum:
            result = convert(setInternalCertSigningWaitMinimum(value_str));
            break;
        case keys::valid_keys::ISO15118PnCEnabled:
            result = convert(setInternalISO15118PnCEnabled(value_str));
            break;
        case keys::valid_keys::CustomIdleFeeAfterStop:
            result = convert(setInternalCustomIdleFeeAfterStop(value_str));
            break;
        case keys::valid_keys::DefaultPrice:
            result = convert(setInternalDefaultPrice(value_str));
            break;
        case keys::valid_keys::DefaultPriceText:
            // should never match - language expected: DefaultPriceText,de
            EVLOG_error << R"(ChargePointConfiguration::set("DefaultPriceText", )" << value << R"(") not supported)";
            result = ConfigurationStatus::NotSupported;
            break;
        case keys::valid_keys::MeterPublicKeys:
            // should never match - connector ID expected: MeterPublicKey1
            EVLOG_error << R"(ChargePointConfiguration::set("MeterPublicKey", )" << value << R"(") not supported)";
            result = ConfigurationStatus::NotSupported;
            break;
        case keys::valid_keys::TimeOffset:
            result = convert(setInternalDisplayTimeOffset(value_str));
            break;
        case keys::valid_keys::Language:
            result = convert(setInternalLanguage(value_str));
            break;
        case keys::valid_keys::NextTimeOffsetTransitionDateTime:
            result = convert(setInternalNextTimeOffsetTransitionDateTime(value_str));
            break;
        case keys::valid_keys::TimeOffsetNextTransition:
            result = convert(setInternalTimeOffsetNextTransition(value_str));
            break;
        case keys::valid_keys::WaitForSetUserPriceTimeout:
            result = convert(setInternalWaitForSetUserPriceTimeout(value_str));
            break;

        case keys::valid_keys::ChargeBoxSerialNumber:
        case keys::valid_keys::ChargePointModel:
        case keys::valid_keys::ChargePointSerialNumber:
        case keys::valid_keys::ChargePointVendor:
        case keys::valid_keys::FirmwareVersion:
        case keys::valid_keys::ICCID:
        case keys::valid_keys::IMSI:
        case keys::valid_keys::MeterSerialNumber:
        case keys::valid_keys::MeterType:
        case keys::valid_keys::EnableTLSKeylog:
        case keys::valid_keys::LogRotation:
        case keys::valid_keys::LogRotationDateSuffix:
        case keys::valid_keys::LogRotationMaximumFileCount:
        case keys::valid_keys::LogRotationMaximumFileSize:
        case keys::valid_keys::TLSKeylogFile:
        case keys::valid_keys::UseTPM:
        case keys::valid_keys::UseTPMSeccLeafCertificate:
        case keys::valid_keys::ConnectorPhaseRotationMaxLength:
        case keys::valid_keys::GetConfigurationMaxKeys:
        case keys::valid_keys::StopTransactionOnEVSideDisconnect:
        case keys::valid_keys::SupportedFeatureProfilesMaxLength:
        case keys::valid_keys::CustomMultiLanguageMessages:
        case keys::valid_keys::NumberOfDecimalsForCostValues:
        case keys::valid_keys::SupportedLanguages:
        case keys::valid_keys::SupportedFileTransferProtocols:
        case keys::valid_keys::AuthorizeConnectorZeroOnConnectorOne:
        case keys::valid_keys::IFace:
        case keys::valid_keys::LogMessages:
        case keys::valid_keys::LogMessagesFormat:
        case keys::valid_keys::LogMessagesRaw:
        case keys::valid_keys::MaxCompositeScheduleDuration:
        case keys::valid_keys::MaxMessageSize:
        case keys::valid_keys::MaxIncomingMessageSize:
        case keys::valid_keys::MessageQueueSizeThreshold:
        case keys::valid_keys::MessageTypesDiscardForQueueing:
        case keys::valid_keys::QueueAllMessages:
        case keys::valid_keys::ReportClearedErrors:
        case keys::valid_keys::SupportedChargingProfilePurposeTypes:
        case keys::valid_keys::SupportedCiphers12:
        case keys::valid_keys::SupportedCiphers13:
        case keys::valid_keys::UseSslDefaultVerifyPaths:
        case keys::valid_keys::VerifyCsmsCommonName:
        case keys::valid_keys::WebsocketPingPayload:
        case keys::valid_keys::WebsocketPongTimeout:
        case keys::valid_keys::SendLocalListMaxLength:
        case keys::valid_keys::ReserveConnectorZeroSupported:
        case keys::valid_keys::AdditionalRootCertificateCheck:
        case keys::valid_keys::CertificateSignedMaxChainSize:
        case keys::valid_keys::ChargeProfileMaxStackLevel:
        case keys::valid_keys::ChargingScheduleMaxPeriods:
        case keys::valid_keys::ConnectorSwitch3to1PhaseSupported:
            // ReadOnly for the CSMS only; plain stored values a local caller may write
            result = convert(set_value(*storage, resolver, sv_key, value_str));
            break;

        case keys::valid_keys::CentralSystemURI:
        case keys::valid_keys::ChargePointId:
        case keys::valid_keys::HostName:
        case keys::valid_keys::NumberOfConnectors:
        case keys::valid_keys::SupportedFeatureProfiles:
        case keys::valid_keys::SupportedMeasurands:
        case keys::valid_keys::ChargingScheduleAllowedChargingRateUnit:
        case keys::valid_keys::MeterValuesAlignedDataMaxLength:
        case keys::valid_keys::MeterValuesSampledDataMaxLength:
        case keys::valid_keys::StopTxnAlignedDataMaxLength:
        case keys::valid_keys::StopTxnSampledDataMaxLength:
        case keys::valid_keys::LocalAuthListMaxLength:
        case keys::valid_keys::MaxChargingProfilesInstalled:
        case keys::valid_keys::CertificateStoreMaxLength:
        default:
            // derived by the stack, e.g. CentralSystemURI from the active network slot, or reported from limits
            break;
        }
    } else {
        if (key_str.rfind("DefaultPriceText", 0) == 0) {
            if (supported_feature_profiles.find(SupportedFeatureProfiles::CostAndPrice) !=
                supported_feature_profiles.end()) {
                result = convert(setInternalDefaultPriceText(key_str, value_str));
            } else {
                result = ConfigurationStatus::NotSupported;
            }
        } else {
            result = setCustomKey(key_str, value_str);
        }
    }

    return result;
}

std::set<MessageType> ChargePointConfigurationDeviceModel::getSupportedMessageTypesSending() {
    return supported_message_types_sending;
}

std::set<MessageType> ChargePointConfigurationDeviceModel::getSupportedMessageTypesReceiving() {
    return supported_message_types_receiving;
}

} // namespace ocpp::v16
