// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "generic_ocpp.hpp"
#include "everest/logging.hpp"
#include "ocpp/common/types.hpp"
#include "ocpp/common/utils.hpp"
#include <set>

#include <everest/conversions/ocpp/ocpp_conversions.hpp>
#include <everest/external_energy_limits/external_energy_limits.hpp>
#include <everest/helpers/helpers.hpp>
#include <everest/ocpp_module_common/conversions.hpp>
#include <everest/ocpp_module_common/custom_error_mapping_validation.hpp>
#include <everest/ocpp_module_common/external_limits.hpp>
#include <ld-ev.hpp>
#include <ocpp/v2/component_state_manager.hpp>
#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <utils/exceptions.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <future>
#include <iterator>
#include <thread>

namespace fs = std::filesystem;

namespace {

// OCPP 2.0.1 specific configuration variable names
constexpr const auto CENTRAL_CONTRACT_VALIDATION_ALLOWED_VAR_NAME = "CentralContractValidationAllowed";
constexpr const auto CONTRACT_CERTIFICATE_INSTALLATION_ENABLED_VAR_NAME = "ContractCertificateInstallationEnabled";
constexpr const auto EV_CONNECTION_TIMEOUT_VAR_NAME = "EVConnectionTimeOut";
constexpr const auto MASTER_PASS_GROUP_ID_VAR_NAME = "MasterPassGroupId";
constexpr const auto PNC_ENABLED_VAR_NAME = "PnCEnabled";
constexpr const auto TX_START_POINT_VAR_NAME = "TxStartPoint";
constexpr const auto TX_STOP_POINT_VAR_NAME = "TxStopPoint";

constexpr std::int32_t LOWEST_SETPOINT_PRIORITY = 1000;
constexpr std::size_t RECENTLY_CLEARED_ERRORS = 32;
constexpr std::int32_t HIGHEST_SETPOINT_PRIORITY = 0;

class DeviceModelConnection : public module::device_model::DeviceModelOwnerConnection {
public:
    explicit DeviceModelConnection(ocpp_device_modelIntf& device_model) : device_model(device_model) {
    }

    std::string module_id() const override {
        return this->device_model.module_id;
    }

    void set_registration_result(const types::ocpp_device_model::RegistrationResult& result) override {
        this->device_model.call_set_registration_result(result);
    }

    types::ocpp::SetVariableStatusEnumType set_value(const types::ocpp_device_model::WriteRequest& request,
                                                     const std::string& request_id) override {
        return this->device_model.call_set_value(request, request_id);
    }

private:
    ocpp_device_modelIntf& device_model;
};

std::optional<ocpp::v2::IdToken> get_authorised_id_token(const types::evse_manager::SessionEvent& session_event) {
    using namespace module::conversions;

    std::optional<ocpp::v2::IdToken> result;

    const auto event_type = session_event.event;
    if (event_type == types::evse_manager::SessionEventEnum::SessionStarted) {
        if (!session_event.session_started.has_value()) {
            throw std::runtime_error("SessionEvent SessionStarted does not contain session_started context");
        }
        const auto session_started = session_event.session_started.value();
        if (session_started.id_tag.has_value()) {
            result = to_ocpp_id_token(session_started.id_tag.value().id_token);
        }
    } else if (event_type == types::evse_manager::SessionEventEnum::TransactionStarted) {
        if (!session_event.transaction_started.has_value()) {
            throw std::runtime_error("SessionEvent TransactionStarted does not contain transaction_started context");
        }
        const auto transaction_started = session_event.transaction_started.value();
        result = to_ocpp_id_token(transaction_started.id_tag.id_token);
    }

    return result;
}

// a misconfigured custom error mapping must not stop the charger: its offending entries are reported and left out,
// so the built-in mapping applies to their errors
void report_findings(const fs::path& file, const std::vector<module::custom_error_mapping::Finding>& findings) {
    using module::custom_error_mapping::Finding;
    for (const auto& finding : findings) {
        const auto ignored = finding.level == Finding::Level::Error && !finding.entry.empty();
        EVLOG_warning << file.string() << ": " << finding.to_string() << (ignored ? "; the entry is ignored" : "");
    }
}

std::shared_ptr<const module::custom_error_mapping::CustomFileErrorMapping>
without_reported(const fs::path& file, const module::custom_error_mapping::CustomFileErrorMapping& mapping,
                 const std::vector<module::custom_error_mapping::Finding>& findings) {
    report_findings(file, findings);
    return mapping.without(findings);
}

module::custom_error_mapping::DeviceModelLookup to_device_model_lookup(const ocpp::v2::GetVariableStatusEnum status) {
    using module::custom_error_mapping::DeviceModelLookup;
    switch (status) {
    case ocpp::v2::GetVariableStatusEnum::UnknownComponent:
        return DeviceModelLookup::UnknownComponent;
    case ocpp::v2::GetVariableStatusEnum::UnknownVariable:
        return DeviceModelLookup::UnknownVariable;
    case ocpp::v2::GetVariableStatusEnum::Accepted:
    case ocpp::v2::GetVariableStatusEnum::Rejected:
    case ocpp::v2::GetVariableStatusEnum::NotSupportedAttributeType:
        break;
    }
    return DeviceModelLookup::Known;
}

std::int32_t get_connector_id_from_error(const Everest::error::Error& error) {
    if (error.origin.mapping.has_value() and error.origin.mapping.value().connector.has_value()) {
        return error.origin.mapping.value().connector.value();
    }
    return 1;
}

std::set<module::TxStartStopPoint> get_tx_start_stop_points(const std::string& tx_start_stop_point_csl) {
    using namespace module;

    std::set<TxStartStopPoint> tx_start_stop_points;
    for (const auto& tx_start_stop_point : ocpp::split_string(tx_start_stop_point_csl, ',', true)) {
        if (tx_start_stop_point == "ParkingBayOccupancy") {
            tx_start_stop_points.insert(TxStartStopPoint::ParkingBayOccupancy);
        } else if (tx_start_stop_point == "EVConnected") {
            tx_start_stop_points.insert(TxStartStopPoint::EVConnected);
        } else if (tx_start_stop_point == "Authorized") {
            tx_start_stop_points.insert(TxStartStopPoint::Authorized);
        } else if (tx_start_stop_point == "PowerPathClosed") {
            tx_start_stop_points.insert(TxStartStopPoint::PowerPathClosed);
        } else if (tx_start_stop_point == "EnergyTransfer") {
            tx_start_stop_points.insert(TxStartStopPoint::EnergyTransfer);
        } else if (tx_start_stop_point == "DataSigned") {
            tx_start_stop_points.insert(TxStartStopPoint::DataSigned);
        } else {
            // default to PowerPathClosed for now
            tx_start_stop_points.insert(TxStartStopPoint::PowerPathClosed);
        }
    }
    return tx_start_stop_points;
}

ocpp::v2::ChargingRateUnitEnum get_unit_or_default(const std::string& unit_string) {
    try {
        return ocpp::v2::conversions::string_to_charging_rate_unit_enum(unit_string);
    } catch (const std::out_of_range& e) {
        EVLOG_warning << "RequestCompositeScheduleUnit configured incorrectly with: " << unit_string
                      << ". Defaulting to using Amps.";
        return ocpp::v2::ChargingRateUnitEnum::A;
    }
}

std::string ocpp_protocol_version_to_string(const ocpp::OcppProtocolVersion ocpp_protocol_version) {
    switch (ocpp_protocol_version) {
    case ocpp::OcppProtocolVersion::v16:
        return "1.6";
    case ocpp::OcppProtocolVersion::v201:
        return "2.0.1";
    case ocpp::OcppProtocolVersion::v21:
        return "2.1";
    case ocpp::OcppProtocolVersion::Unknown:
    default:
        break;
    }
    return "Unknown";
}

inline std::filesystem::path update_path(const std::string_view dir, const std::filesystem::path& share,
                                         const std::filesystem::path& path) {
    std::filesystem::path result;

    if (path.is_relative()) {
        result = share / dir / path;
    } else {
        result = path;
    }

    return std::filesystem::absolute(result);
}

std::filesystem::path update_path_multi(const std::filesystem::path& share, const std::filesystem::path& path) {
    return update_path("OCPPmulti", share, path);
}

std::filesystem::path update_path_v16(const std::filesystem::path& share, const std::filesystem::path& path) {
    return update_path("OCPP", share, path);
}

std::filesystem::path update_path_v2(const std::filesystem::path& share, const std::filesystem::path& path) {
    return update_path("OCPP201", share, path);
}

std::filesystem::path remove_dir(std::filesystem::path path) {
    std::filesystem::path result = path;
    if (!path.empty()) {
        auto tmp = path.string();
        if (auto pos = tmp.rfind('/'); pos != std::string::npos) {
            tmp.erase(pos);
            result = tmp;
        }
    }
    return result;
}

} // namespace

namespace ocpp_multi {

// ----------------------------------------------------------------------------
// GenericOcpp

types::authorization::ValidationResult
GenericOcpp::handle_validate_token(const types::authorization::ProvidedIdToken& provided_token) {
    types::authorization::ValidationResult validation_result;

    if (mv_started.load()) {
        const auto response = mv_charge_point.validate_token(provided_token);
        validation_result = module::conversions::to_everest_validation_result(response);
    } else {
        EVLOG_warning << "ChargePoint not initialized, cannot handle validate token command";
        validation_result.authorization_status = types::authorization::AuthorizationStatus::Unknown;
    }

    return validation_result;
}

types::ocpp::DataTransferResponse GenericOcpp::handle_data_transfer(const types::ocpp::DataTransferRequest& request) {
    using namespace module::conversions;

    types::ocpp::DataTransferResponse response{};

    if (mv_started.load()) {
        ocpp::v2::DataTransferRequest ocpp_request = to_ocpp_data_transfer_request(request);
        auto ocpp_response = mv_charge_point.data_transfer_req(ocpp_request);

        if (ocpp_response.has_value()) {
            response = to_everest_data_transfer_response(ocpp_response.value());
        } else {
            response.status = types::ocpp::DataTransferStatus::Offline;
        }
    } else {
        EVLOG_warning << "ChargePoint not initialized, cannot data transfer command";
        response.status = types::ocpp::DataTransferStatus::Offline;
    }

    return response;
}

bool GenericOcpp::handle_stop() {
    // Disconnects the websocket connection and stops the OCPP communication.
    // No OCPP messages will be stored and sent after a restart.

    bool result{false};
    if (mv_started.load()) {
        std::lock_guard lock(m_chargepoint_state_mutex);
        charging_schedules_timer_stop();
        mv_charge_point.stop();
        result = true;
    } else {
        EVLOG_warning << "ChargePoint not initialized, cannot handle stop command";
    }
    return result;
}

bool GenericOcpp::handle_restart() {
    // Connects the websocket and enables OCPP communication after a previous
    // stop call.

    bool result{false};
    if (mv_started.load()) {
        std::lock_guard lock(m_chargepoint_state_mutex);
        charging_schedules_timer_start();
        result = mv_charge_point.restart();
    } else {
        EVLOG_warning << "ChargePoint not initialized, cannot handle restart command";
    }
    return result;
}

void GenericOcpp::handle_security_event(const types::ocpp::SecurityEvent& event) {
    if (mv_started.load()) {
        std::optional<ocpp::DateTime> timestamp;
        if (event.timestamp.has_value()) {
            timestamp = ocpp_conversions::to_ocpp_datetime_or_now(event.timestamp.value());
        }
        const auto event_type = ocpp::CiString<50>(event.type, ocpp::StringTooLarge::Truncate);
        std::optional<ocpp::CiString<255>> tech_info;
        if (event.info.has_value()) {
            tech_info = ocpp::CiString<255>(event.info.value(), ocpp::StringTooLarge::Truncate);
        }
        mv_charge_point.on_security_event(event_type, tech_info, event.critical, timestamp);
    } else {
        EVLOG_warning << "ChargePoint not yet initialized. Cannot handle security event.";
    }
}

std::vector<types::ocpp::GetVariableResult>
GenericOcpp::handle_get_variables(const std::vector<types::ocpp::GetVariableRequest>& requests) {
    using namespace module::conversions;

    std::vector<types::ocpp::GetVariableResult> results;

    if (mv_started.load()) {
        const auto _requests = to_ocpp_get_variable_data_vector(requests);
        const auto response = mv_charge_point.get_variables(_requests);
        results = to_everest_get_variable_result_vector(response);
    } else {
        EVLOG_warning << "ChargePoint not yet initialized. Cannot handle get variables request.";
        for (const auto& req : requests) {
            types::ocpp::GetVariableResult result{};
            result.status = types::ocpp::GetVariableStatusEnumType::Rejected;
            result.component_variable.component = req.component_variable.component;
            result.component_variable.variable = req.component_variable.variable;
            result.attribute_type = req.attribute_type;
            results.push_back(result);
        }
    }

    return results;
}

std::vector<types::ocpp::SetVariableResult>
GenericOcpp::handle_set_variables(const std::vector<types::ocpp::SetVariableRequest>& requests,
                                  const std::string& source) {
    using namespace module::conversions;

    std::vector<types::ocpp::SetVariableResult> results;

    if (mv_started.load()) {
        const auto _requests = to_ocpp_set_variable_data_vector(requests);
        const auto outcomes = mv_charge_point.set_variables(_requests, source);
        std::vector<ocpp::v2::SetVariableResult> response_v2;
        response_v2.reserve(outcomes.size());
        for (const auto& outcome : outcomes) {
            response_v2.push_back(outcome.result);
        }
        results = to_everest_set_variable_result_vector(response_v2);

        // direct device-model writes (v16 mode) bypass the 1.6 key-change callback; synthesize the monitor event
        for (const auto& outcome : outcomes) {
            if (!outcome.monitor_value.has_value()) {
                continue;
            }
            bool monitored;
            {
                std::lock_guard lock(m_member_mux);
                monitored =
                    m_monitor_list.count(MonitorListEntry{outcome.result.component, outcome.result.variable}) > 0;
            }
            if (monitored) {
                cb_variable_monitor(outcome.result.component, outcome.result.variable, outcome.monitor_value.value());
            }
        }
    } else {
        EVLOG_warning << "ChargePoint not yet initialized. Cannot handle set variables request.";
        for (const auto& req : requests) {
            types::ocpp::SetVariableResult result;
            result.status = types::ocpp::SetVariableStatusEnumType::Rejected;
            result.component_variable.component = req.component_variable.component;
            result.component_variable.variable = req.component_variable.variable;
            result.attribute_type = req.attribute_type;
            results.push_back(result);
        }
    }

    return results;
}

types::ocpp::ChangeAvailabilityResponse
GenericOcpp::handle_change_availability(const types::ocpp::ChangeAvailabilityRequest& request) {
    using namespace module::conversions;
    using ChangeAvailabilityStatusEnum = ocpp::v2::ChangeAvailabilityStatusEnum;

    ocpp::v2::ChangeAvailabilityResponse result;
    result.status = ChangeAvailabilityStatusEnum::Rejected;

    if (mv_started.load()) {
        const auto ocpp_request = to_ocpp_change_availability_request(request);
        try {
            result = mv_charge_point.on_change_availability(ocpp_request);
        } catch (const ocpp::v2::EvseOutOfRangeException& e) {
            result.status = ChangeAvailabilityStatusEnum::Rejected;
            result.statusInfo = ocpp::v2::StatusInfo{"InvalidInput", e.what()};
        } catch (const ocpp::v2::ConnectorOutOfRangeException& e) {
            result.status = ChangeAvailabilityStatusEnum::Rejected;
            result.statusInfo = ocpp::v2::StatusInfo{"InvalidInput", e.what()};
        }
    } else {
        EVLOG_warning << "ChargePoint not initialized, cannot handle change availability command";
    }

    return to_everest_change_availability_response(result);
}

void GenericOcpp::handle_monitor_variables(const std::vector<types::ocpp::ComponentVariable>& component_variables) {
    using namespace module::conversions;

    if (mv_started.load()) {
        // canonical entry -> requested form; events echo the requested form
        std::vector<std::pair<MonitorListEntry, types::ocpp::ComponentVariable>> resolved;
        resolved.reserve(component_variables.size());
        for (const auto& cv : component_variables) {
            const auto component = to_ocpp_component(cv.component);
            const auto variable = to_ocpp_variable(cv.variable);
            const auto canonical = mv_charge_point.resolve_to_canonical(component, variable);
            if (!canonical.has_value() || !canonical->variable.has_value()) {
                EVLOG_warning << "handle_monitor_variables: cannot resolve " << cv.component.name << ':'
                              << cv.variable.name << " to a canonical ComponentVariable - skipped";
                continue;
            }
            resolved.emplace_back(MonitorListEntry{canonical->component, canonical->variable.value()}, cv);
        }

        {
            std::lock_guard lock(m_member_mux);
            for (const auto& [entry, requested] : resolved) {
                // skip exact duplicates: same canonical key and same requested form
                const auto range = m_monitor_list.equal_range(entry);
                bool duplicate = false;
                for (auto it = range.first; it != range.second; ++it) {
                    if (it->second == requested) {
                        duplicate = true;
                        break;
                    }
                }
                if (!duplicate) {
                    m_monitor_list.emplace(entry, requested);
                }
            }
        }

        // register outside m_member_mux with the canonical CV
        for (const auto& [entry, requested] : resolved) {
            mv_charge_point.register_variable_listener(entry.first, entry.second,
                                                       [this](auto&&... args) { cb_variable_monitor(args...); });
        }
    } else {
        EVLOG_warning << "ChargePoint not initialized, cannot handle monitor variables command";
    }
}

std::vector<types::ocpp::GetVariableResult>
GenericOcpp::handle_monitor_and_get_variables(const std::vector<types::ocpp::ComponentVariable>& component_variables) {
    // register the monitors first so that no change between reading the values and the registration is lost;
    // both delegates handle the not-yet-started case themselves (skip with warning / all Rejected)
    handle_monitor_variables(component_variables);

    std::vector<types::ocpp::GetVariableRequest> requests;
    requests.reserve(component_variables.size());
    for (const auto& cv : component_variables) {
        types::ocpp::GetVariableRequest request;
        request.component_variable = cv; // no attribute_type: Actual is the default
        requests.push_back(request);
    }
    return handle_get_variables(requests);
}

// ----------------------------------------------------------------------------
// internal methods

GenericOcpp::EventInfo GenericOcpp::convert_error(const Everest::error::Error& error, bool cleared) {
    using namespace module;

    EventInfo event_data{};
    event_data.evse_id = get_component_from_error(error).evse.value_or(ocpp::v2::EVSE{0}).id;
    event_data.error = error;
    event_data.event_cleared = cleared;

    auto ids = mv_error_event_ids.handle();
    const auto& uuid = error.uuid.uuid;
    if (cleared) {
        event_data.event_id = mv_event_id_counter++;
        const auto raised = ids->raised.find(uuid);
        if (raised != ids->raised.end()) {
            ids->recently_cleared.emplace_back(uuid, raised->second);
            if (ids->recently_cleared.size() > RECENTLY_CLEARED_ERRORS) {
                ids->recently_cleared.pop_front();
            }
            ids->raised.erase(raised);
        }
        const auto cause = ids->cause_of_inoperative.find(uuid);
        if (cause != ids->cause_of_inoperative.end()) {
            event_data.cause_event_id = cause->second;
            ids->cause_of_inoperative.erase(cause);
        }
        return event_data;
    }

    event_data.event_id = mv_event_id_counter++;
    ids->raised.insert_or_assign(uuid, event_data.event_id);

    if (error.type == EVSE_MANAGER_INOPERATIVE_ERROR) {
        event_data.cause_event_id = cause_event_id_of(*ids, error.caused_by);
        if (event_data.cause_event_id.has_value()) {
            ids->cause_of_inoperative.insert_or_assign(uuid, event_data.cause_event_id.value());
        }
    }
    return event_data;
}

// NotifyEvent.req can name a single cause, and only an event the module reported
std::optional<std::int32_t> GenericOcpp::cause_event_id_of(const ErrorEventIds& ids,
                                                           const std::vector<Everest::error::UUID>& causes) {
    for (const auto& cause : causes) {
        const auto raised = ids.raised.find(cause.uuid);
        if (raised != ids.raised.end()) {
            return raised->second;
        }
        const auto cleared = std::find_if(ids.recently_cleared.begin(), ids.recently_cleared.end(),
                                          [&cause](const auto& entry) { return entry.first == cause.uuid; });
        if (cleared != ids.recently_cleared.end()) {
            return cleared->second;
        }
    }
    return std::nullopt;
}

void GenericOcpp::init_custom_error_mapping() {
    const auto configured = mv_config.getCustomErrorMappingPath();
    if (configured.empty()) {
        return;
    }

    EVLOG_warning << "CustomErrorMappingPath is currently experimental! The custom error mapping file format and its "
                     "behavior may change without further notice";

    // relative paths resolve against the module share directory, like the other configured paths
    const auto resolved = update_path_multi(remove_dir(mv_info.paths.share), configured);
    if (!fs::exists(resolved)) {
        EVLOG_warning << "CustomErrorMappingPath '" << configured << "' not found at " << resolved.string()
                      << " (relative paths resolve against the OCPPmulti share directory), the built-in error mapping "
                         "applies";
        return;
    }

    auto result = module::custom_error_mapping::load_error_mapping(resolved);
    report_findings(resolved, result.findings);
    if (result.error_mapping == nullptr) {
        EVLOG_warning << resolved.string() << ": not usable, the built-in error mapping applies";
        return;
    }

    using namespace module::custom_error_mapping;
    auto mapping = std::move(result.error_mapping);
    if (const auto declared = read_declared_error_types(mv_info.paths.errors); declared.has_value()) {
        mapping = without_reported(resolved, *mapping, validate_error_types(*mapping, declared.value()));
    } else {
        EVLOG_warning << resolved.string() << ": error types not checked, errors directory "
                      << mv_info.paths.errors.string() << " not found";
    }
    mapping = without_reported(resolved, *mapping, validate_values(*mapping));

    for (const auto& key : replaced_builtin_entries(*mapping, builtin_error_types())) {
        EVLOG_info << resolved.string() << ": entry '" << key << "' overrides fields of the built-in MREC mapping";
    }
    mv_custom_error_mapping = std::move(mapping);
    mv_custom_error_mapping_path = resolved;
}

void GenericOcpp::ready_custom_error_mapping(
    const GenericChargePointInterface::ConnectorStructure& evse_connector_structure) {
    if (mv_custom_error_mapping == nullptr || !ocpp_2_selected()) {
        return;
    }

    using namespace module::custom_error_mapping;
    const auto lookup = [this](const ocpp::v2::Component& component, const ocpp::v2::Variable& variable) {
        const auto results = mv_charge_point.get_variables({{component, variable, ocpp::v2::AttributeEnum::Actual}});
        return results.empty() ? DeviceModelLookup::UnknownComponent
                               : to_device_model_lookup(results.front().attributeStatus);
    };
    report_findings(mv_custom_error_mapping_path, validate_device_model(*mv_custom_error_mapping, lookup,
                                                                        evse_connector_structure, /*strict=*/false));
}

void GenericOcpp::init() {
    // loaded before the error subscriptions and before the charge point starts,
    // so the first converted error already sees it
    init_custom_error_mapping();

    if (mv_config.getRemoteStartValidationEnabled()) {
        EVLOG_warning << "RemoteStartValidationEnabled is currently experimental! The configuration keys and the "
                         "behavior of the remote start validation may change without further notice";
    }

    // was originally in ready()
    const auto log_path = mv_config.getMessageLogPath();
    try {
        fs::create_directories(log_path);
    } catch (const fs::filesystem_error& ex) {
        EVLOG_error << "Cannot create MessageLogPath '" << log_path << "': " << ex.what();
    }

    init_check_energy_sink();
    init_evse_maps();
    init_subscribe();
    init_evse_subscribe();
    init_external_owners();
}

void GenericOcpp::ready(const ConfigServiceClient& client) {
    using namespace module::conversions;

    wait_all_ready();
    auto [evse_connector_structure, connector_mapping] = get_connector_structure();
    const auto connector_structure_for_validation = evse_connector_structure;

    const auto share_path = remove_dir(mv_info.paths.share);

    const auto charge_point_config_path = update_path_v16(share_path, mv_config.getChargePointConfigPath());
    const auto database_path = update_path_v16(share_path, mv_config.getDatabasePath());
    const auto user_config_path = update_path_v16(share_path, mv_config.getUserConfigPath());

    const auto core_database_path = update_path_v2(share_path, mv_config.getCoreDatabasePath());
    const auto device_model_config_path = update_path_v2(share_path, mv_config.getDeviceModelConfigPath());
    const auto device_model_database_migration_path =
        update_path_v2(share_path, mv_config.getDeviceModelDatabaseMigrationPath());
    const auto device_model_database_path = update_path_v2(share_path, mv_config.getDeviceModelDatabasePath());
    const auto everest_device_model_database_path =
        mv_config.getEverestDeviceModelDatabasePath().empty()
            ? std::filesystem::path{}
            : update_path_v2(share_path, mv_config.getEverestDeviceModelDatabasePath());

    EVLOG_info << "Configuration";
    EVLOG_info << "Share path:                         " << share_path;
    EVLOG_info << "v16 config path:                    " << charge_point_config_path;
    EVLOG_info << "v16 database path:                  " << database_path;
    EVLOG_info << "v16 user config path:               " << user_config_path;
    EVLOG_info << "v2 core database path:              " << core_database_path;
    EVLOG_info << "v2 device model config path:        " << device_model_config_path;
    EVLOG_info << "v2 device model migration path:     " << device_model_database_migration_path;
    EVLOG_info << "v2 device model database path:      " << device_model_database_path;
    EVLOG_info << "EVerest device model database path: " << everest_device_model_database_path;

    // Build the DER routing table first: its keys are the EVSEs with a wired grid_support connection,
    // which is what provisioning needs, and it stays empty on 1.6 where DER does not apply.
    if (ocpp_2_selected()) {
        init_grid_support_routing();
    } else if (not mv_requires.grid_support.empty()) {
        EVLOG_warning << "grid_support connections are wired but the active OCPP version is 1.6; DER is a "
                         "2.x-only feature and the grid_support wiring is inert";
    }

    std::set<std::int32_t> der_wired_evse_ids;
    for (const auto& [evse_id, _] : m_grid_support_by_evse) {
        der_wired_evse_ids.insert(evse_id);
    }

    {
        std::lock_guard lock(m_member_mux);
        // initialise everest device model
        mv_device_model_sources.everest_device_model = std::make_unique<module::device_model::EverestDeviceModel>(
            mv_requires.evse_manager, mv_requires.extensions_15118, m_evse_hardware_capabilities_map,
            m_evse_supported_energy_transfer_modes, m_evse_service_renegotiation_supported,
            /*with_der_components=*/true, der_wired_evse_ids);
    }
    mv_device_model_sources.config_service_access = module::device_model::make_config_service_access(client);
    ready_external_owners();

    // clang-format off
    ocpp_multi::GenericChargePointInterface::init_args_t args{
        mv_config.getMessageLogPath(),
        share_path,
        charge_point_config_path,
        database_path,
        user_config_path,
        core_database_path,
        device_model_config_path,
        device_model_database_migration_path,
        device_model_database_path,
        std::move(evse_connector_structure),
        std::move(connector_mapping),
        everest_device_model_database_path,
        mv_device_model_sources.everest_device_model.get(),
        mv_device_model_sources.config_service_access.get(),
        mv_device_model_sources.external_owners.get(),
        mv_config.getOcpp16KeyMappingsPath(),
        static_cast<std::int32_t>(mv_config.getOcpp16NetworkConfigSlot()),
        mv_config.getEnableLegacyConfigMigration(),
    };
    // clang-format on
    args.fail_on_device_model_conflicts = mv_config.getFailOnDeviceModelConflicts();

    // if charger information interface is connected, override only these specific
    // properties which were loaded from configuration file(s)
    if (!mv_requires.charger_information.empty()) {
        args.charger_info = mv_requires.charger_information.at(0)->call_get_charger_information();
    }

    mv_charge_point.init(args);
    ready_custom_error_mapping(connector_structure_for_validation);

    // publish charging schedules at least once on startup
    cb_set_charging_profiles();
    charging_schedules_timer_start();

    if (grid_support_active()) {
        flush_pending_grid_support();
        grid_support_heartbeat_timer_start();
    }

    ready_module_configuration();
    ready_transaction_handler();

    const auto boot_reason = to_ocpp_boot_reason(mv_requires.system.call_get_boot_reason());
    mv_charge_point.set_message_queue_resume_delay(std::chrono::seconds(mv_config.getMessageQueueResumeDelay()));
    std::set<std::string> resuming_session_ids;
    {
        std::lock_guard lock(m_member_mux);
        resuming_session_ids = m_resuming_session_ids;
    }
    // we can now initialise the charge point's state machine. It reads the connector availability from the internal
    // database and potentially triggers enable/disable callbacks at the evse.
    mv_charge_point.start(boot_reason, resuming_session_ids, false);
    // drain queued events, then open the live path: mv_started flips only once the queue is
    // observed empty, so queued events always stay ahead of live-path events
    ready_event_queue();
    mv_charge_point.on_startup_session_events_processed();
    EVLOG_info << "OCPP started";
    mv_provides.ocpp_generic.publish_ready(true);

    // Signal to EVSEs to start their internal state machines
    for (const auto& evse : mv_requires.evse_manager) {
        evse->call_external_ready_to_start_charging();
    }

    // wait for potential events from the evses in order to start OCPP with the correct initial state (e.g. EV might
    // be plugged in at startup)
    std::this_thread::sleep_for(std::chrono::milliseconds(mv_config.getDelayOcppStart()));
    // start OCPP connection
    mv_charge_point.connect_websocket();
}

void GenericOcpp::init_check_energy_sink() {
    // ensure all evse_energy_sink(s) that are connected have an evse id mapping
    for (const auto& evse_sink : mv_requires.evse_energy_sink) {
        if (not evse_sink->get_mapping().has_value()) {
            EVLOG_critical << "Please configure an evse mapping in your configuration file for the connected "
                              "r_evse_energy_sink with module_id: "
                           << evse_sink->module_id;
            throw std::runtime_error("At least one connected evse_energy_sink misses a mapping to an evse.");
        }
    }

    if (mv_requires.evse_energy_sink.empty()) {
        return;
    }
    for (std::int32_t evse_id = 0; evse_id <= static_cast<std::int32_t>(mv_requires.evse_manager.size()); evse_id++) {
        if (not external_energy_limits::is_evse_sink_configured(mv_requires.evse_energy_sink, evse_id)) {
            EVLOG_warning << "No evse energy sink configured for evse_id " << evse_id
                          << ", composite schedules for it are not applied as external limits";
        }
    }
}

void GenericOcpp::init_evse_maps() {
    const auto n_managers = mv_requires.evse_manager.size();

    {
        auto ready_handle = mv_evse_ready_map.handle();
        for (std::size_t evse_id = 1; evse_id <= n_managers; evse_id++) {
            (*ready_handle)[evse_id] = false;
        }
    }
    {
        auto soc_handle = mv_evse_soc_map.handle();
        for (std::size_t evse_id = 1; evse_id <= n_managers; evse_id++) {
            (*soc_handle)[evse_id] = std::nullopt;
        }
    }
    {
        auto evse_evcc_id_handle = mv_evse_evcc_id.handle();
        for (std::size_t evse_id = 1; evse_id <= n_managers; evse_id++) {
            (*evse_evcc_id_handle)[evse_id] = "";
        }
    }

    std::lock_guard lock(m_member_mux);
    for (std::size_t evse_id = 1; evse_id <= n_managers; evse_id++) {
        m_evse_hardware_capabilities_map[evse_id] = types::evse_board_support::HardwareCapabilities{};
        m_evse_supported_energy_transfer_modes[evse_id] = {};
        m_evse_service_renegotiation_supported[evse_id] = false;
    }
}

void GenericOcpp::init_subscribe() {
    mv_requires.system.subscribe_firmware_update_status([this](auto arg) { cb_firmware_update_status(arg); });
    mv_requires.system.subscribe_log_status([this](auto arg) { cb_log_status(arg); });

    if (mv_config.getDelegateNetworkConfigurationToSystem()) {
        mv_requires.system.subscribe_configure_network_status(
            [this](const types::network::ConfigureNetworkStatus status) {
                if (status.status != types::network::ConfigureNetworkFinalStatusEnum::Ready) {
                    EVLOG_warning << "configure_network_status for request_id " << status.request_id << " reported "
                                  << types::network::configure_network_final_status_enum_to_string(status.status)
                                  << "; treating as failure";
                }
                ocpp::ConfigNetworkResult result{};
                result.success = (status.status == types::network::ConfigureNetworkFinalStatusEnum::Ready);
                result.interface_address = status.interface_address;
                fulfill_network_request(status.request_id, result);
            });
    }

    if (!mv_requires.reservation.empty() && mv_requires.reservation.at(0) != nullptr) {
        mv_requires.reservation.at(0)->subscribe_reservation_update([this](auto arg) { cb_reservation_update(arg); });
    }

    // Capability payloads carry their own evse_id and alarms are station-level, so subscribe on every
    // connection and forward regardless of which one raised the update.
    for (const auto& grid_support : mv_requires.grid_support) {
        grid_support->subscribe_capability([this](types::grid_support::EVSECapability evse_capability) {
            on_grid_support_capability(evse_capability);
        });
        grid_support->subscribe_alarm([this](types::grid_support::GridAlarm alarm) { on_grid_support_alarm(alarm); });
    }
}

void GenericOcpp::init_evse_subscribe() {
    using namespace module;

    int evse_id = 0;
    for (const auto& evse : mv_requires.evse_manager) {
        // IDs start at 1
        evse_id++;

        evse->subscribe_waiting_for_external_ready(
            [this, evse_id](bool ready) { cb_waiting_for_external_ready(evse_id, ready); });
        evse->subscribe_ready([this, evse_id](bool ready) { cb_ready(evse_id, ready); });
        evse->subscribe_hw_capabilities(
            [this, evse_id](const auto& hw_capabilities) { cb_hw_capabilities(evse_id, hw_capabilities); });
        evse->subscribe_supported_energy_transfer_modes([this, evse_id](const auto& supported_energy_transfer_modes) {
            cb_supported_energy_transfer_modes(evse_id, supported_energy_transfer_modes);
        });
        evse->subscribe_session_event(
            [this, evse_id](const auto& session_event) { cb_session_event(evse_id, session_event); });
        evse->subscribe_powermeter([this, evse_id](const auto& power_meter) { cb_powermeter(evse_id, power_meter); });
        evse->subscribe_powermeter_public_key_ocmf(
            [this, evse_id](const auto& power_meter) { cb_powermeter_public_key_ocmf(evse_id, power_meter); });
        evse->subscribe_ev_info([this, evse_id](const auto& ev_info) { cb_ev_info(evse_id, ev_info); });
        evse->subscribe_enforced_limits([this, evse_id](const auto& limits) { cb_enforced_limits(evse_id, limits); });
        auto fault_handler = [this, evse_id](const auto& error) { cb_fault_handler(evse_id, error); };
        auto fault_cleared_handler = [this, evse_id](const auto& error) { cb_fault_cleared_handler(evse_id, error); };
        auto fault_updated_handler = [this, evse_id](const auto& error) { cb_fault_updated_handler(evse_id, error); };
        // A permanent fault from the evse requirement indicates that the evse should move to faulted state
        evse->subscribe_error(EVSE_MANAGER_INOPERATIVE_ERROR, fault_handler, fault_cleared_handler,
                              fault_updated_handler);
    }

    std::int32_t extensions_id = 0;
    for (const auto& extension : mv_requires.extensions_15118) {
        extension->subscribe_iso15118_certificate_request([this, extensions_id](const auto& certificate_request) {
            cb_iso15118_certificate_request(extensions_id, certificate_request);
        });
        extension->subscribe_charging_needs(
            [this, extensions_id](const auto& charging_needs) { cb_charging_needs(extensions_id, charging_needs); });
        extension->subscribe_service_renegotiation_supported(
            [this, extensions_id](bool service_renegotiation_supported) {
                cb_service_renegotiation_supported(extensions_id, service_renegotiation_supported);
            });

        extensions_id++;
    }
}

void GenericOcpp::ready_event_queue() {
    using namespace module;
    using namespace module::conversions;

    // Drain in rounds
    while (true) {
        EventQueue to_process;
        {
            std::lock_guard lock(m_member_mux);
            if (m_event_queue.empty()) {
                mv_started.store(true);
                break;
            }
            to_process = std::move(m_event_queue);
            m_event_queue.clear();
        }

        for (auto& [evse_id, evse_event_queue] : to_process) {
            while (!evse_event_queue.empty()) {
                // dispatch via the visit_impl overload set
                std::visit([this, evse_id = evse_id](const auto& arg) { visit_impl(evse_id, arg); },
                           evse_event_queue.front());
                evse_event_queue.pop();
            }
        }
    }
}

bool GenericOcpp::enqueue_if_not_started(std::int32_t evse_id, const Event& event) {
    std::lock_guard lock(m_member_mux);
    bool result{false};
    if (!mv_started) {
        m_event_queue[evse_id].emplace(event);
        result = true;
    }
    return result;
}

void GenericOcpp::init_external_owners() {
    std::vector<std::shared_ptr<module::device_model::DeviceModelOwnerConnection>> connections;
    for (const auto& device_model : mv_requires.device_model) {
        connections.push_back(std::make_shared<DeviceModelConnection>(*device_model));
    }
    mv_device_model_sources.external_owners =
        std::make_unique<module::device_model::ExternalOwners>(std::move(connections));

    for (std::size_t index = 0; index < mv_requires.device_model.size(); ++index) {
        mv_requires.device_model.at(index)->subscribe_owner_message(
            [this, index](const types::ocpp_device_model::OwnerMessage& message) {
                mv_device_model_sources.external_owners->on_owner_message(index, message);
            });
    }
}

void GenericOcpp::ready_external_owners() {
    // Asked in parallel, so that the time each module waits for its owners does not add up
    std::vector<std::future<types::ocpp_device_model::Registrations>> answers;
    for (const auto& device_model : mv_requires.device_model) {
        EVLOG_info << "Asking " << device_model->module_id << " for the registrations of its device model owners";
        answers.push_back(
            std::async(std::launch::async, [&device_model]() { return device_model->call_get_registrations(); }));
    }
    for (std::size_t index = 0; index < answers.size(); ++index) {
        types::ocpp_device_model::Registrations registrations;
        try {
            registrations = answers.at(index).get();
        } catch (const std::exception& e) {
            EVLOG_error << "No registrations from " << mv_requires.device_model.at(index)->module_id << ": "
                        << e.what();
        }
        mv_device_model_sources.external_owners->set_startup_registrations(index, registrations);
    }
}

void GenericOcpp::ready_module_configuration() {
    const auto ev_connection_timeout = mv_charge_point.get_ev_connection_timeout();
    if (ev_connection_timeout) {
        mv_requires.auth.call_set_connection_timeout(ev_connection_timeout.value());
    }

    const auto master_pass_group_id = mv_charge_point.get_master_pass_group_id();
    if (master_pass_group_id) {
        mv_requires.auth.call_set_master_pass_group_id(master_pass_group_id.value());
    }

    types::evse_manager::PlugAndChargeConfiguration pnc_config;

    const auto iso15118_pnc_enabled = mv_charge_point.get_pnc_enabled();
    pnc_config.pnc_enabled = iso15118_pnc_enabled;

    const auto central_contract_validation_allowed = mv_charge_point.get_central_contract_validation_allowed();
    pnc_config.central_contract_validation_allowed = central_contract_validation_allowed;

    const auto contract_certificate_installation_enabled =
        mv_charge_point.get_contract_certificate_installation_enabled();
    pnc_config.contract_certificate_installation_enabled = contract_certificate_installation_enabled;

    for (const auto& evse_manager : mv_requires.evse_manager) {
        evse_manager->call_set_plug_and_charge_configuration(pnc_config);
    }
}

void GenericOcpp::ready_transaction_handler() {
    std::set<module::TxStartStopPoint> tx_start_points;
    std::set<module::TxStartStopPoint> tx_stop_points;

    const auto tx_start_point_request_value = mv_charge_point.get_tx_start_point();
    if (tx_start_point_request_value) {
        auto tx_start_point_csl =
            tx_start_point_request_value.value(); // contains comma seperated list of TxStartPoints
        tx_start_points = get_tx_start_stop_points(tx_start_point_csl);
        EVLOG_info << "TxStartPoints from device model: " << tx_start_point_csl;
    }

    if (tx_start_points.empty()) {
        tx_start_points = {module::TxStartStopPoint::PowerPathClosed};
    }

    const auto tx_stop_point_request_value = mv_charge_point.get_tx_stop_point();
    if (tx_stop_point_request_value) {
        auto tx_stop_point_csl = tx_stop_point_request_value.value(); // contains comma seperated list of TxStopPoints
        tx_stop_points = get_tx_start_stop_points(tx_stop_point_csl);
        EVLOG_info << "TxStopPoints from device model: " << tx_stop_point_csl;
    }

    if (tx_stop_points.empty()) {
        tx_stop_points = {module::TxStartStopPoint::EVConnected, module::TxStartStopPoint::Authorized};
    }

    m_transaction_handler =
        std::make_unique<module::TransactionHandler>(mv_requires.evse_manager.size(), tx_start_points, tx_stop_points);
}

void GenericOcpp::visit_impl(std::int32_t evse_id, const types::evse_manager::SessionEvent& session_event) {
    EVLOG_info << "Processing queued event for evse_id: " << evse_id << ", event: " << session_event.event;
    process_session_event(evse_id, session_event);
}

void GenericOcpp::visit_impl(std::int32_t evse_id, const EventInfo& event) {
    EVLOG_debug << "Processing queued error event for evse_id: " << evse_id << ": "
                << (event.error ? event.error->type : std::string{"<no error>"})
                << (event.event_updated   ? " (updated)"
                    : event.event_cleared ? " (cleared)"
                                          : " (raised)");
    mv_charge_point.on_event(event);

    if (event.error and !event.event_updated) {
        // We do only report inoperative errors as faults
        if (event.error->type == module::EVSE_MANAGER_INOPERATIVE_ERROR) {
            if (evse_id <= 0) {
                // libocpp has no EVSE 0; a fault queued without an EVSE cannot be attributed
                EVLOG_warning << "Ignoring queued " << event.error->type << " without an EVSE (evse_id " << evse_id
                              << ")";
                return;
            }
            if (event.event_cleared) {
                mv_charge_point.on_fault_cleared(evse_id, get_connector_id_from_error(event.error.value()));
            } else {
                mv_charge_point.on_faulted(evse_id, get_connector_id_from_error(event.error.value()));
            }
        }
    }
}

void GenericOcpp::visit_impl(std::int32_t evse_id, const powermeter_t& meter) {
    if (meter.meter) {
        EVLOG_debug << "Processing queued meter value for evse_id: " << evse_id;
        mv_charge_point.on_meter_value(evse_id, meter.state_of_charge, meter.meter.value());
        if (meter.meter->power_W) {
            mv_device_model_sources.everest_device_model->update_power(evse_id, meter.meter->power_W->total);
        }
    }
    if (meter.public_key) {
        (void)mv_charge_point.set_powermeter_public_key(evse_id, meter.public_key.value());
    }
}

void GenericOcpp::visit_impl(std::int32_t evse_id, const types::system::FirmwareUpdateStatus& fw_update_status) {
    using namespace module::conversions;
    EVLOG_info << "Processing queued firmware update status";
    mv_charge_point.on_firmware_update_status_notification(
        fw_update_status.request_id, to_ocpp_firmware_status_enum(fw_update_status.firmware_update_status),
        ocpp_module_common::conversions::get_disable_connectors_during_install(fw_update_status));
}

void GenericOcpp::visit_impl(std::int32_t evse_id, const types::system::LogStatus& log_status) {
    using namespace module::conversions;
    EVLOG_info << "Processing queued log status";
    mv_charge_point.on_log_status_notification(to_ocpp_upload_logs_status_enum(log_status.log_status),
                                               log_status.request_id);
}

void GenericOcpp::visit_impl(std::int32_t evse_id, const types::reservation::ReservationUpdateStatus& status) {
    using namespace module::conversions;
    EVLOG_info << "Processing queued reservation status update for reservation " << status.reservation_id;
    try {
        mv_charge_point.on_reservation_status(status.reservation_id,
                                              to_ocpp_reservation_update_status_enum(status.reservation_status));
    } catch (const std::out_of_range& e) {
        EVLOG_error << "Failed to update status of reservation " << status.reservation_id
                    << "; the CSMS may still consider it active: " << e.what();
    }
}

// ----------------------------------------------------------------------------
// callbacks

void GenericOcpp::cb_all_connectors_unavailable() {
    EVLOG_info << "All connectors unavailable, proceed with firmware installation";
    mv_requires.system.call_allow_firmware_installation();
}

void GenericOcpp::cb_boot_notification(const ocpp::v2::BootNotificationResponse& boot_notification_response) {
    using namespace module::conversions;

    const auto everest_boot_notification_response = to_everest_boot_notification_response(boot_notification_response);
    mv_provides.ocpp_generic.publish_boot_notification_response(everest_boot_notification_response);
}

bool GenericOcpp::cb_cancel_reservation(std::int32_t reservation_id) {
    EVLOG_debug << "Received cancel reservation request for reservation id " << reservation_id;

    bool result{false};
    if (!mv_requires.reservation.empty() && mv_requires.reservation.at(0) != nullptr) {
        result = mv_requires.reservation.at(0)->call_cancel_reservation(reservation_id);
    }
    return result;
}

void GenericOcpp::cb_charging_needs(std::int32_t extensions_id, const types::iso15118::ChargingNeeds& charging_needs) {
    using namespace module::conversions;

    if (mv_started.load()) {
        const auto& mapping = mv_requires.extensions_15118.at(extensions_id)->get_mapping();
        if (mapping.has_value()) {
            try {
                ocpp::v2::NotifyEVChargingNeedsRequest charge_needs;
                charge_needs.chargingNeeds = to_ocpp_charging_needs(charging_needs);
                charge_needs.evseId = mapping.value().evse;

                mv_charge_point.on_ev_charging_needs(charge_needs);
            } catch (const std::out_of_range& e) {
                EVLOG_warning << "Could not convert iso15118 ChargingNeeds to OCPP NotifyEVChargingNeedsRequest: "
                              << e.what();
            }
        } else {
            EVLOG_warning << "ISO15118 Extension interface mapping not set! Not sending 'ChargingNeeds'!";
        }
    } else {
        EVLOG_info << "ISO15118 charging_needs received before OCPP was initialised, ignoring";
    }
}

ocpp::v2::ClearDisplayMessageResponse
GenericOcpp::cb_clear_display_message(const ocpp::v2::ClearDisplayMessageRequest& request) {
    using namespace module::conversions;

    ocpp::v2::ClearDisplayMessageResponse result;

    if (mv_requires.display_message.empty()) {
        result.status = ocpp::v2::ClearMessageStatusEnum::Unknown;
    } else {
        types::display_message::ClearDisplayMessageResponse response =
            mv_requires.display_message.at(0)->call_clear_display_message(
                to_everest_clear_display_message_request(request));
        result = to_ocpp_clear_display_message_response(response);
    }

    return result;
}

void GenericOcpp::fulfill_network_request(std::int32_t request_id, const ocpp::ConfigNetworkResult& result) {
    std::promise<ocpp::ConfigNetworkResult> promise;
    {
        auto handle = mv_pending_network_config_requests.handle();
        auto it = handle->find(request_id);
        if (it == handle->end()) {
            EVLOG_debug << "no pending network request for id " << request_id << " - late/orphaned";
            return;
        }
        promise = std::move(it->second.promise);
        handle->erase(it);
    }
    // set_value outside the lock
    promise.set_value(result);
}

void GenericOcpp::drain_pending_network_config_requests() {
    std::vector<std::promise<ocpp::ConfigNetworkResult>> pending;
    {
        auto handle = mv_pending_network_config_requests.handle();
        for (auto& [request_id, request] : *handle) {
            pending.push_back(std::move(request.promise));
        }
        handle->clear();
    }
    for (auto& promise : pending) {
        ocpp::ConfigNetworkResult result{};
        result.success = false;
        promise.set_value(result); // set_value outside the lock, like fulfill_network_request
    }
}

std::future<ocpp::ConfigNetworkResult> GenericOcpp::cb_configure_network_connection_profile(
    std::int32_t configuration_slot, const ocpp::v2::NetworkConnectionProfile& network_connection_profile) {
    std::promise<ocpp::ConfigNetworkResult> promise;
    std::future<ocpp::ConfigNetworkResult> future = promise.get_future();

    if (mv_shutting_down.load()) {
        ocpp::ConfigNetworkResult result{};
        result.success = false;
        promise.set_value(result);
        return future;
    }

    if (!mv_config.getDelegateNetworkConfigurationToSystem()) {
        // no provider round-trip: connect without an interface address
        ocpp::ConfigNetworkResult result{};
        result.success = true;
        promise.set_value(result);
        return future;
    }

    // Drop any still-pending attempt for the same slot, fulfilling it with failure rather than just
    // erasing: libocpp may still be waiting on that future, and a broken promise would throw in get().
    std::int32_t request_id;
    std::vector<std::promise<ocpp::ConfigNetworkResult>> stale_promises;
    {
        auto handle = mv_pending_network_config_requests.handle();
        for (auto it = handle->begin(); it != handle->end();) {
            if (it->second.configuration_slot == configuration_slot) {
                stale_promises.push_back(std::move(it->second.promise));
                it = handle->erase(it);
            } else {
                ++it;
            }
        }
        request_id = mv_next_network_config_request_id++;
        (*handle)[request_id] = PendingNetworkConfigRequest{configuration_slot, std::move(promise)};
    }
    for (auto& stale : stale_promises) {
        ocpp::ConfigNetworkResult result{};
        result.success = false;
        stale.set_value(result); // set_value outside the lock, like fulfill_network_request
    }

    try {
        const auto request =
            module::conversions::to_everest_configure_network_request(request_id, network_connection_profile);
        const auto response = mv_requires.system.call_configure_network(request);

        ocpp::ConfigNetworkResult result{};
        bool fulfill = true;
        switch (response.status) {
        case types::network::ConfigureNetworkStatusEnum::Ready:
            result.success = true;
            result.interface_address = response.interface_address;
            break;
        case types::network::ConfigureNetworkStatusEnum::Failed:
        case types::network::ConfigureNetworkStatusEnum::Rejected:
            result.success = false;
            break;
        case types::network::ConfigureNetworkStatusEnum::NotSupported:
            // legacy parity: connect as before, no interface_address
            result.success = true;
            break;
        case types::network::ConfigureNetworkStatusEnum::Processing:
            // Provider returns Processing promptly; the status-var subscription fulfills the promise later.
            fulfill = false;
            break;
        default:
            result.success = false;
            EVLOG_error << "Unexpected configure_network status for slot " << configuration_slot << " (request_id "
                        << request_id << ")";
            break;
        }
        if (fulfill) {
            fulfill_network_request(request_id, result);
        }
    } catch (const std::exception& e) {
        EVLOG_error << "call_configure_network threw for slot " << configuration_slot << " (request_id " << request_id
                    << ", " << e.what() << ")";
        ocpp::ConfigNetworkResult result{};
        result.success = false;
        fulfill_network_request(request_id, result);
    }

    return future;
}

bool GenericOcpp::cb_connector_effective_operative_status(std::int32_t evse_id, std::int32_t connector_id,
                                                          ocpp::v2::OperationalStatusEnum new_status) {
    bool result{false};

    if (evse_id > 0) {
        auto& evse = mv_requires.evse_manager.at(evse_id - 1);
        const bool enable_requested = new_status == ocpp::v2::OperationalStatusEnum::Operative;
        const auto enable_state =
            enable_requested ? types::evse_manager::Enable_state::Enable : types::evse_manager::Enable_state::Disable;

        // returns the effective enabled state across all sources, not a success flag
        const bool is_enabled =
            evse->call_enable_disable(connector_id, {types::evse_manager::Enable_source::CSMS, enable_state, 5000});

        if (is_enabled) {
            mv_charge_point.on_enabled(evse_id, connector_id);
        } else {
            mv_charge_point.on_unavailable(evse_id, connector_id);
        }

        result = is_enabled == enable_requested;
    } else {
        EVLOG_warning << "cb_connector_effective_operative_status: invalid evse_id: " << evse_id;
    }

    return result;
}

void GenericOcpp::cb_connection_state_changed(const types::ocpp::ConnectionStatus& connection_status,
                                              ocpp::OcppProtocolVersion protocol_version) {
    if (connection_status.connected) {
        mv_ocpp_protocol_version = protocol_version;
    } else {
        mv_ocpp_protocol_version = ocpp::OcppProtocolVersion::Unknown;
    }
    mv_provides.ocpp_generic.publish_connection_status(connection_status);
}

ocpp::v2::DataTransferResponse GenericOcpp::cb_data_transfer(const ocpp::v2::DataTransferRequest& request) {
    ocpp::v2::DataTransferResponse response{};
    if (mv_requires.data_transfer.empty()) {
        EVLOG_error << "data_transfer called with no configured connections";
        // If the data_transfer requirement is not fullfiled we reply with UnknownVendorId
        // Rejected is reserved for "Message has been accepted but the contained request is rejected" according
        // to the OCPP spec (similar definition through all protocol versions)
        response.status = ocpp::v2::DataTransferStatusEnum::UnknownVendorId;
    } else {
        using namespace module::conversions;

        types::ocpp::DataTransferRequest data_transfer_request = to_everest_data_transfer_request(request);
        types::ocpp::DataTransferResponse data_transfer_response =
            mv_requires.data_transfer.at(0)->call_data_transfer(data_transfer_request);
        response = to_ocpp_data_transfer_response(data_transfer_response);
    }
    return response;
}

void GenericOcpp::cb_default_price(const types::session_cost::DefaultPrice& messages) {
    mv_provides.session_cost.publish_default_price(messages);
}

void GenericOcpp::cb_error_cleared_handler(const Everest::error::Error& error) {
    using namespace module;

    // handled by specific evse_manager error handler
    if (error.type != EVSE_MANAGER_INOPERATIVE_ERROR) {
        auto event_data = convert_error(error, true);
        if (!enqueue_if_not_started(event_data.evse_id, event_data)) {
            mv_charge_point.on_event(event_data);
        }
    }
}

void GenericOcpp::cb_error_handler(const Everest::error::Error& error) {
    using namespace module;

    // handled by specific evse_manager error handler
    if (error.type != EVSE_MANAGER_INOPERATIVE_ERROR) {
        auto event_data = convert_error(error, false);
        if (!enqueue_if_not_started(event_data.evse_id, event_data)) {
            mv_charge_point.on_event(event_data);
        }
    }
}

void GenericOcpp::cb_enforced_limits(std::int32_t evse_id, const types::energy::EnforcedLimits& limits) {
    // not queued while starting: the limits are republished periodically
    if (not mv_started.load()) {
        return;
    }
    mv_charge_point.on_enforced_limits(evse_id, limits);
}

void GenericOcpp::cb_ev_info(std::int32_t evse_id, const types::evse_manager::EVInfo& ev_info) {
    if (mv_started.load()) {
        if (ev_info.soc.has_value()) {
            mv_evse_soc_map.handle()->at(evse_id) = ev_info.soc;
        }
        if (ev_info.evcc_id.has_value()) {
            mv_evse_evcc_id.handle()->at(evse_id) = ev_info.evcc_id.value();
            mv_device_model_sources.everest_device_model->update_connected_ev_vehicle_id(evse_id,
                                                                                         ev_info.evcc_id.value());
        }
    } else {
        EVLOG_debug << "EV Info received from evse_manager before OCPP was started, ignoring";
    }
}

// The fault handlers are subscribed per evse_manager requirement, so \p evse_id is known even when
// that module has no `mapping` in the config. convert_error() derives the EVSE from the mapping and
// falls back to 0 without one; queueing or reporting the fault under EVSE 0 makes libocpp throw
// EvseOutOfRangeException when the queue is replayed in ready() (the transient BSP
// CommunicationFault at start-up made EvseManager Inoperative before OCPP had started).
void GenericOcpp::cb_fault_cleared_handler(std::int32_t evse_id, const Everest::error::Error& error) {
    using namespace module;

    auto event_data = convert_error(error, true);
    event_data.evse_id = evse_id;
    if (!enqueue_if_not_started(evse_id, event_data)) {
        mv_charge_point.on_event(event_data);
        mv_charge_point.on_fault_cleared(evse_id, get_connector_id_from_error(error));
    }
}

// the EVSE stays faulted, and the update is no event of its own
void GenericOcpp::cb_fault_updated_handler(std::int32_t evse_id, const Everest::error::Error& error) {
    EventInfo event_data{};
    event_data.evse_id = evse_id;
    event_data.error = error;
    event_data.event_cleared = false;
    event_data.event_updated = true;
    if (!enqueue_if_not_started(evse_id, event_data)) {
        mv_charge_point.on_event(event_data);
    }
}

void GenericOcpp::cb_fault_handler(std::int32_t evse_id, const Everest::error::Error& error) {
    using namespace module;

    auto event_data = convert_error(error, false);
    event_data.evse_id = evse_id;
    if (!enqueue_if_not_started(evse_id, event_data)) {
        mv_charge_point.on_event(event_data);
        mv_charge_point.on_faulted(evse_id, get_connector_id_from_error(error));
    }
}

void GenericOcpp::cb_firmware_update_status(types::system::FirmwareUpdateStatus status) {
    using namespace module::conversions;

    if (!enqueue_if_not_started(0, status)) {
        mv_charge_point.on_firmware_update_status_notification(
            status.request_id, to_ocpp_firmware_status_enum(status.firmware_update_status),
            ocpp_module_common::conversions::get_disable_connectors_during_install(status));
    }
}

void GenericOcpp::cb_get_15118_ev_certificate_response(std::int32_t connector_id,
                                                       const ocpp::v2::Get15118EVCertificateResponse& response,
                                                       ocpp::v2::CertificateActionEnum certificate_action) {
    using namespace module::conversions;

    EVLOG_debug << "Received response from get_15118_ev_certificate_request";
    // transform response, inject action, send to associated EvseManager
    types::iso15118::ResponseExiStreamStatus everest_response;
    everest_response.status = to_everest_iso15118_status(response.status);
    everest_response.certificate_action = to_everest_certificate_action_enum(certificate_action);
    if (not response.exiResponse.get().empty()) {
        // since exi_response is an optional in the EVerest type we only set it when not empty
        everest_response.exi_response = response.exiResponse.get();
    }

    mv_requires.extensions_15118.at(connector_id)->call_set_get_certificate_response(everest_response);
}

std::vector<ocpp::DisplayMessage>
GenericOcpp::cb_get_display_message(const ocpp::v2::GetDisplayMessagesRequest& request) {
    using namespace module::conversions;

    std::vector<ocpp::DisplayMessage> result;

    if (!mv_requires.display_message.empty()) {
        types::display_message::GetDisplayMessageRequest get_request;

        types::display_message::GetDisplayMessageResponse response =
            mv_requires.display_message.at(0)->call_get_display_messages(to_everest_display_message_request(request));

        if (response.messages.has_value() && !response.messages.value().empty()) {
            for (const auto& message : response.messages.value()) {
                result.push_back(ocpp_conversions::to_ocpp_display_message(message));
            }
        }
    }
    return result;
}

ocpp::v2::GetLogResponse GenericOcpp::cb_get_log_request(const types::system::UploadLogsRequest& request) {
    using namespace module::conversions;

    auto req = request;
    if (req.retries.has_value()) {
        // As defined in OCPP the initial attempt does not count as a retry
        // hence the + 1
        req.retries = req.retries.value() + 1;
    }
    const auto response = mv_requires.system.call_upload_logs(req);
    return to_ocpp_get_log_response(response);
}

void GenericOcpp::cb_hw_capabilities(std::int32_t evse_id,
                                     const types::evse_board_support::HardwareCapabilities& hw_capabilities) {
    std::lock_guard lock(m_member_mux);
    m_evse_hardware_capabilities_map[evse_id] = hw_capabilities;
}

ocpp::ReservationCheckStatus
GenericOcpp::cb_is_reservation_for_token(std::int32_t evse_id, const ocpp::CiString<255>& idToken,
                                         const std::optional<ocpp::CiString<255>>& groupIdToken) {

    // for v1.6 the incoming id is the OCPP1.6 connector id, which maps 1:1 to the EVerest evse_id
    auto reservation_status = types::reservation::ReservationCheckStatus::NotReserved;

    if (!mv_requires.reservation.empty() && mv_requires.reservation.at(0) != nullptr) {
        types::reservation::ReservationCheck reservation_check_request;
        reservation_check_request.evse_id = evse_id;
        reservation_check_request.id_token = idToken.get();
        if (groupIdToken.has_value()) {
            reservation_check_request.group_id_token = groupIdToken.value().get();
        }

        reservation_status = mv_requires.reservation.at(0)->call_exists_reservation(reservation_check_request);
    }
    return ocpp_conversions::to_ocpp_reservation_check_status(reservation_status);
}

bool GenericOcpp::cb_is_reset_allowed(const std::optional<std::int32_t>& evse_id, ResetType type) {
    bool result{false};
    if (evse_id.has_value()) {
        EVLOG_debug << "Reset of EVSE is currently not supported";
    } else {
        auto r_type{types::system::ResetType::NotSpecified};
        bool do_reset{true};

        switch (type) {
        case ResetType::Hard:
            r_type = types::system::ResetType::Hard;
            break;
        case ResetType::Soft:
            r_type = types::system::ResetType::Soft;
            break;
        case ResetType::Immediate:
        case ResetType::ImmediateAndResume:
        case ResetType::OnIdle:
            break;
        default:
            EVLOG_warning << "Could not convert OCPP ResetEnum to EVerest ResetType while executing "
                             "is_reset_allowed_callback.";
            do_reset = false;
            break;
        }

        if (do_reset) {
            result = mv_requires.system.call_is_reset_allowed(r_type);
        }
    }

    return result;
}

void GenericOcpp::cb_iso15118_certificate_request(std::int32_t extensions_id,
                                                  const types::iso15118::RequestExiStreamSchema& certificate_request) {
    using namespace module::conversions;

    if (mv_started.load()) {
        // response is via cb_iso15118_certificate_response()
        mv_charge_point.on_get_15118_ev_certificate_request(extensions_id,
                                                            to_ocpp_get_15118_certificate_request(certificate_request));
    } else {
        EVLOG_info << "ISO15118 certificate_request received before OCPP was initialised, ignoring";
    }
}

void GenericOcpp::cb_log_status(types::system::LogStatus status) {
    using namespace module::conversions;

    if (!enqueue_if_not_started(0, status)) {
        mv_charge_point.on_log_status_notification(to_ocpp_upload_logs_status_enum(status.log_status),
                                                   status.request_id);
    }
}

void GenericOcpp::cb_ocpp_messages(const std::string& message, ocpp::MessageDirection direction) {
    types::ocpp::Message ocpp_message;
    ocpp_message.message = message;
    if (mv_ocpp_protocol_version != ocpp::OcppProtocolVersion::Unknown) {
        ocpp_message.version = ocpp_protocol_version_to_string(mv_ocpp_protocol_version);
    }
    switch (direction) {
    case ocpp::MessageDirection::CSMSToChargingStation:
        ocpp_message.direction = types::ocpp::MessageDirection::CSMSToChargingStation;
        break;
    case ocpp::MessageDirection::ChargingStationToCSMS:
        ocpp_message.direction = types::ocpp::MessageDirection::ChargingStationToCSMS;
        break;
    default:
        // unknown message direction (ignored)
        break;
    }
    mv_provides.ocpp_generic.publish_ocpp_message(ocpp_message);
}

bool GenericOcpp::cb_pause_charging(std::int32_t evse_id) {
    bool result{false};
    if (evse_id > 0 && static_cast<std::size_t>(evse_id) <= mv_requires.evse_manager.size()) {
        result = mv_requires.evse_manager.at(evse_id - 1)->call_pause_charging();
    }
    return result;
}

void GenericOcpp::cb_powermeter(std::int32_t evse_id, const types::powermeter::Powermeter& power_meter) {
    using namespace module::conversions;
    powermeter_t meter;
    meter.meter = power_meter;
    {
        auto evse_soc_map_handle = mv_evse_soc_map.handle();
        if (evse_soc_map_handle->at(evse_id).has_value()) {
            meter.state_of_charge = evse_soc_map_handle->at(evse_id);
        }
    }

    if (!enqueue_if_not_started(evse_id, meter)) {
        mv_charge_point.on_meter_value(evse_id, meter.state_of_charge, meter.meter.value());
        if (power_meter.power_W) {
            mv_device_model_sources.everest_device_model->update_power(evse_id, power_meter.power_W->total);
        }
    }
}

void GenericOcpp::cb_powermeter_public_key_ocmf(std::int32_t evse_id, const std::string& public_key) {
    if (!enqueue_if_not_started(evse_id, powermeter_t{{}, {}, public_key})) {
        (void)mv_charge_point.set_powermeter_public_key(evse_id, public_key);
    }
}

void GenericOcpp::cb_ready(std::int32_t evse_id, bool ready) {
    if (ready) {
        EVLOG_info << "EVSE " << evse_id << " ready.";
        mv_evse_ready_map.handle()->at(evse_id) = true;
        mv_evse_ready_map.notify_one();
    }
}

void GenericOcpp::cb_provide_token(const IdToken& id_token) {
    using namespace module::conversions;

    types::authorization::ProvidedIdToken provided_token;
    provided_token.id_token = to_everest_id_token(id_token.token);
    provided_token.authorization_type = types::authorization::AuthorizationType::OCPP;
    provided_token.prevalidated = id_token.prevalidated;
    provided_token.request_id = id_token.request_id;

    if (id_token.group_id_token.has_value()) {
        provided_token.parent_id_token = to_everest_id_token(id_token.group_id_token.value());
    }

    if (id_token.evse_id.has_value()) {
        provided_token.connectors = std::vector<std::int32_t>{id_token.evse_id.value()};
    } else if (!id_token.connectors.empty()) {
        provided_token.connectors = id_token.connectors;
    }
    mv_provides.auth_provider.publish_provided_token(provided_token);
}

GenericOcpp::RemoteStartVerdict GenericOcpp::cb_validate_remote_start(const RemoteStartRequest& request) {
    using namespace module::conversions;
    using namespace std::chrono_literals;

    const auto reject = [](const std::string& reason_code, const std::string& additional_info) {
        ocpp::v2::StatusInfo status_info;
        status_info.reasonCode = ocpp::CiString<20>(reason_code, ocpp::StringTooLarge::Truncate);
        status_info.additionalInfo = ocpp::CiString<1024>(additional_info, ocpp::StringTooLarge::Truncate);
        return RemoteStartVerdict{false, status_info};
    };

    if (!mv_config.getRemoteStartValidationEnabled()) {
        return {true, std::nullopt};
    }
    const auto timeout_ms = mv_config.getRemoteStartValidationTimeoutMs();

    types::ocpp::RemoteStartValidationRequest validation_request;
    validation_request.request_id = everest::helpers::get_uuid();
    switch (mv_ocpp_protocol_version.load()) {
    case ocpp::OcppProtocolVersion::v16:
        validation_request.ocpp_version = types::ocpp::OcppProtocolVersion::v16;
        break;
    case ocpp::OcppProtocolVersion::v21:
        validation_request.ocpp_version = types::ocpp::OcppProtocolVersion::v21;
        break;
    default:
        validation_request.ocpp_version = types::ocpp::OcppProtocolVersion::v201;
        break;
    }
    validation_request.id_token = to_everest_id_token(request.token);
    if (request.group_id_token.has_value()) {
        validation_request.group_id_token = to_everest_id_token(request.group_id_token.value());
    }
    validation_request.evse_id = request.evse_id;
    validation_request.remote_start_id = request.remote_start_id;

    *m_pending_remote_start.handle() = PendingRemoteStart{validation_request.request_id, true, std::nullopt};
    mv_provides.ocpp_generic.publish_remote_start_validation_request(validation_request);

    auto pending = m_pending_remote_start.handle();
    pending.wait_for([&pending]() { return pending->verdict.has_value(); }, std::chrono::milliseconds(timeout_ms));
    pending->awaits_verdict = false;
    if (!pending->verdict.has_value()) {
        EVLOG_error << "Rejecting remote start request " << validation_request.request_id << ": no verdict within "
                    << timeout_ms << " ms";
        return reject("ValidationTimeout", "No verdict on the remote start request in time");
    }

    const auto& response = pending->verdict.value();
    RemoteStartVerdict verdict;
    verdict.accepted = response.status == types::ocpp::RemoteStartValidationStatus::Accepted;
    if (response.status_info.has_value()) {
        ocpp::v2::StatusInfo status_info;
        status_info.reasonCode =
            ocpp::CiString<20>(response.status_info.value().reason_code, ocpp::StringTooLarge::Truncate);
        if (response.status_info.value().additional_info.has_value()) {
            status_info.additionalInfo = ocpp::CiString<1024>(response.status_info.value().additional_info.value(),
                                                              ocpp::StringTooLarge::Truncate);
        }
        verdict.status_info = status_info;
    }
    if (!verdict.accepted) {
        EVLOG_info << "Remote start request " << validation_request.request_id << " rejected"
                   << (response.status_info.has_value() ? ": " + response.status_info.value().reason_code : "");
    }
    return verdict;
}

bool GenericOcpp::handle_remote_start_verdict(const types::ocpp::RemoteStartValidationResponse& verdict) {
    auto pending = m_pending_remote_start.handle();
    if (!pending->awaits_verdict or pending->verdict.has_value() or pending->request_id != verdict.request_id) {
        EVLOG_warning << "Ignoring the verdict on remote start request " << verdict.request_id
                      << ": no such request is waiting for a verdict";
        return false;
    }
    pending->verdict = verdict;
    m_pending_remote_start.notify_all();
    return true;
}

void GenericOcpp::cb_remote_start_response(bool accepted, const std::optional<ocpp::v2::StatusInfo>& status_info) {
    std::optional<std::string> request_id;
    {
        auto pending = m_pending_remote_start.handle();
        request_id = pending->request_id;
        *pending = PendingRemoteStart{};
    }
    if (!request_id.has_value()) {
        return;
    }

    types::ocpp::RemoteStartResult result;
    result.request_id = request_id.value();
    result.status = accepted ? types::ocpp::RemoteStartValidationStatus::Accepted
                             : types::ocpp::RemoteStartValidationStatus::Rejected;
    if (status_info.has_value()) {
        types::ocpp::StatusInfoType info;
        info.reason_code = status_info.value().reasonCode.get();
        if (status_info.value().additionalInfo.has_value()) {
            info.additional_info = status_info.value().additionalInfo.value().get();
        }
        result.status_info = info;
    }
    mv_provides.ocpp_generic.publish_remote_start_result(result);
}

void GenericOcpp::cb_reservation_update(types::reservation::ReservationUpdateStatus status) {
    if (status.reservation_status == types::reservation::Reservation_status::Expired ||
        status.reservation_status == types::reservation::Reservation_status::Removed) {
        EVLOG_debug << "Received reservation status update for reservation " << status.reservation_id << ": "
                    << (status.reservation_status == types::reservation::Reservation_status::Expired ? "Expired"
                                                                                                     : "Removed");
        if (!enqueue_if_not_started(0, status)) {
            visit_impl(0, status);
        }
    }
}

ocpp::v2::ReserveNowStatusEnum GenericOcpp::cb_reserve_now(const ocpp::v2::ReserveNowRequest& request) {
    using namespace module::conversions;

    auto result = ocpp::v2::ReserveNowStatusEnum::Rejected;

    if (mv_requires.reservation.empty() || mv_requires.reservation.at(0) == nullptr) {
        EVLOG_info << "Reservation rejected because the interface r_reservation is a nullptr";
    } else {
        types::reservation::Reservation reservation;
        reservation.reservation_id = request.id;
        reservation.expiry_time = request.expiryDateTime.to_rfc3339();
        reservation.id_token = request.idToken.idToken;
        reservation.evse_id = request.evseId;
        if (request.groupIdToken.has_value()) {
            reservation.parent_id_token = request.groupIdToken.value().idToken;
        }
        if (request.connectorType.has_value()) {
            try {
                reservation.connector_type =
                    types::evse_manager::string_to_connector_type_enum(request.connectorType.value());
            } catch (const std::out_of_range&) {
                // CSMS-controlled input; must not throw into libocpp's message thread
                EVLOG_warning << "ReserveNow rejected: unknown connector type: " << request.connectorType.value();
                return ocpp::v2::ReserveNowStatusEnum::Rejected;
            }
        }
        const auto revervation_result = mv_requires.reservation.at(0)->call_reserve_now(reservation);
        result = to_ocpp_reservation_status(revervation_result);
    }
    return result;
}

void GenericOcpp::cb_reset(const std::optional<const std::int32_t>& evse_id, ResetType type,
                           const std::optional<TransactionResumption>& resumption) {
    if (evse_id.has_value()) {
        EVLOG_warning << "Reset of EVSE is currently not supported";
    } else {
        bool scheduled = type == ResetType::OnIdle;
        auto r_type{types::system::ResetType::NotSpecified};
        bool do_reset{true};

        switch (type) {
        case ResetType::Hard:
            r_type = types::system::ResetType::Hard;
            break;
        case ResetType::Soft:
            r_type = types::system::ResetType::Soft;
            break;
        case ResetType::Immediate:
        case ResetType::ImmediateAndResume:
        case ResetType::OnIdle:
            break;
        default:
            EVLOG_warning << "Could not convert OCPP ResetEnum to EVerest ResetType while executing reset_callack. No "
                             "reset will be executed.";
            do_reset = false;
            break;
        }

        if (do_reset) {
            auto reset = m_reset.handle();
            if (mv_shutting_down.load()) {
                EVLOG_warning << "Reset ignored: module is shutting down";
                return;
            }
            // joining a running reset here could block libocpp's receive thread on its own join
            if (reset->running) {
                EVLOG_warning << "Reset ignored: a reset is already in progress";
                return;
            }
            // not running, so the finished thread no longer needs m_reset
            if (reset->thread.joinable()) {
                reset->thread.join();
            }
            reset->running = true;
            reset->thread = std::thread([this, r_type, scheduled, resumption]() {
                bool ocpp_stopped{false};
                // Once OCPP is stopped the CSMS would not learn about the energy transfer, so the transactions
                // stay paused and kept for the next start.
                const auto reset_failed = [this, &resumption, &ocpp_stopped]() {
                    if (not resumption.has_value()) {
                        return;
                    }
                    if (ocpp_stopped) {
                        EVLOG_error << "OCPP is stopped: the transactions kept for the reset stay paused until "
                                       "the next start";
                    } else {
                        cancel_resume_after_reset();
                    }
                };
                try {
                    const auto reset_started = std::chrono::steady_clock::now();
                    const auto reset_stop_delay = std::chrono::seconds(mv_config.getResetStopDelay());
                    if (resumption.has_value()) {
                        // B13: energy transfer stops and the CSMS learns about it before the reset, as long as that
                        // takes no longer than the report timeout. ResetStopDelay is the least time the reset waits.
                        const auto deadline = reset_started + std::max(reset_stop_delay, resumption->report_timeout);
                        prepare_resume_after_reset(resumption.value(), r_type);
                        wait_for_reset_reports(deadline);
                        std::this_thread::sleep_until(reset_started + reset_stop_delay);
                        mv_charge_point.stop_keeping_transactions();
                        ocpp_stopped = true;
                    } else {
                        // small delay before stopping the charge point to make sure all responses are received
                        std::this_thread::sleep_for(reset_stop_delay);
                        mv_charge_point.stop();
                    }
                    try {
                        mv_requires.system.call_reset(r_type, scheduled);
                    } catch (const Everest::Shutdown& e) {
                        EVLOG_warning << "System reset request interrupted by module shutdown: " << e.what();
                    } catch (const std::exception& e) {
                        EVLOG_error << "System reset request failed: " << e.what();
                        reset_failed();
                    }
                } catch (const Everest::Shutdown& e) {
                    EVLOG_warning << "Reset interrupted by module shutdown: " << e.what();
                } catch (const std::exception& e) {
                    EVLOG_error << "Reset failed, no system reset requested: " << e.what();
                    reset_failed();
                }
                m_reset.handle()->running = false;
            });
        }
    }
}

void GenericOcpp::prepare_resume_after_reset(const TransactionResumption& resumption,
                                             types::system::ResetType reset_type) {
    {
        // registered before the pauses, whose session events may be processed before the calls return; locked while
        // the charging EVSEs are read, so that a pause reported meanwhile is not waited for
        auto pending = m_reset_pending_pauses.handle();
        *pending = *m_charging_evses.handle();
    }
    for (std::size_t index = 0; index < mv_requires.evse_manager.size(); ++index) {
        const auto& evse_manager = mv_requires.evse_manager.at(index);
        const auto evse_id = static_cast<std::int32_t>(index + 1);
        try {
            if (evse_manager->call_prepare_resume_after_reset(resumption.allow_energy_transfer)) {
                continue;
            }
        } catch (const Everest::Shutdown&) {
            throw;
        } catch (const std::exception& e) {
            EVLOG_warning << "EVSE " << evse_id << " could not prepare the resumption after the reset: " << e.what();
        }
        EVLOG_warning << "EVSE " << evse_id
                      << " cannot keep its transaction for resumption after the reset, stopping it instead";
        // registered before the stop, whose TransactionFinished may be processed before the call returns
        m_reset_pending_stops.handle()->insert(evse_id);
        types::evse_manager::StopTransactionRequest request;
        request.reason = reset_type == types::system::ResetType::Soft
                             ? types::evse_manager::StopTransactionReason::SoftReset
                             : types::evse_manager::StopTransactionReason::HardReset;
        bool stopping{false};
        try {
            stopping = evse_manager->call_stop_transaction(request);
        } catch (const Everest::Shutdown&) {
            throw;
        } catch (const std::exception& e) {
            EVLOG_warning << "EVSE " << evse_id << " could not stop its transaction before the reset: " << e.what();
        }
        if (not stopping) {
            m_reset_pending_stops.handle()->erase(evse_id);
        }
    }

    // the charge point is stopped next, so the stops have to be reported first
    auto pending = m_reset_pending_stops.handle();
    // shutdown() joins this thread, so it does not wait out the timeout
    pending.wait_for([this, &pending]() { return pending->empty() or mv_shutting_down.load(); }, m_reset_stop_timeout);
    if (not pending->empty()) {
        EVLOG_warning << "Resetting before all stopped transactions were reported";
        pending->clear();
    }
}

void GenericOcpp::wait_for_reset_reports(std::chrono::steady_clock::time_point deadline) {
    {
        auto pending = m_reset_pending_pauses.handle();
        // shutdown() joins this thread, so it does not wait out the deadline
        if (not pending.wait_until(deadline,
                                   [this, &pending]() { return pending->empty() or mv_shutting_down.load(); })) {
            EVLOG_warning << "Resetting before the pause of all kept transactions was reported";
        }
        pending->clear();
    }
    // the transaction messages the CSMS did not acknowledge in time are sent after the restart
    while (mv_charge_point.has_pending_transaction_messages() and std::chrono::steady_clock::now() < deadline and
           not mv_shutting_down.load()) {
        std::this_thread::sleep_for(m_reset_message_poll_interval);
    }
    if (mv_charge_point.has_pending_transaction_messages()) {
        EVLOG_warning << "Resetting before the CSMS acknowledged all transaction messages, they are sent after the "
                         "restart";
    }
}

void GenericOcpp::cancel_resume_after_reset() {
    for (std::size_t index = 0; index < mv_requires.evse_manager.size(); ++index) {
        try {
            mv_requires.evse_manager.at(index)->call_cancel_resume_after_reset();
        } catch (const std::exception& e) {
            EVLOG_error << "EVSE " << index + 1 << " could not cancel the resumption after the reset: " << e.what();
        }
    }
}

void GenericOcpp::cb_transaction_resumption_policy(const resume_policy::TransactionResumptionPolicy& policy) {
    for (std::size_t index = 0; index < mv_requires.evse_manager.size(); ++index) {
        try {
            mv_requires.evse_manager.at(index)->call_set_transaction_resumption_policy(
                policy.allow_resumption, policy.allow_energy_transfer, policy.max_outage_s,
                policy.random_delay_range_s);
        } catch (const Everest::Shutdown&) {
            throw;
        } catch (const std::exception& e) {
            EVLOG_error << "EVSE " << index + 1 << " could not take the transaction resumption policy: " << e.what();
        }
    }
}

bool GenericOcpp::cb_resume_charging(std::int32_t evse_id) {
    bool result{false};
    if (evse_id > 0 && static_cast<std::size_t>(evse_id) <= mv_requires.evse_manager.size()) {
        result = mv_requires.evse_manager.at(evse_id - 1)->call_resume_charging();
    }
    return result;
}

void GenericOcpp::cb_security_event(const ocpp::CiString<50>& event_type,
                                    const std::optional<ocpp::CiString<255>>& tech_info) {
    types::ocpp::SecurityEvent event;
    event.type = event_type.get();
    EVLOG_info << "Security Event in OCPP occurred: " << event.type;
    if (tech_info.has_value()) {
        event.info = tech_info.value().get();
    }
    mv_provides.ocpp_generic.publish_security_event(event);
}

void GenericOcpp::cb_service_renegotiation_supported(std::int32_t extensions_id, bool service_renegotiation_supported) {
    const auto& mapping = mv_requires.extensions_15118.at(extensions_id)->get_mapping();
    if (mapping.has_value()) {
        std::lock_guard lock(m_member_mux);
        m_evse_service_renegotiation_supported[mapping->evse] = service_renegotiation_supported;
    } else {
        EVLOG_warning << "ISO15118 Extension interface mapping not set! Not retrieving 'Service "
                         "Renegotiation Supported'!";
    }
}

void GenericOcpp::cb_session_event(std::int32_t evse_id, types::evse_manager::SessionEvent session_event) {
    if (session_event.event == types::evse_manager::SessionEventEnum::SessionResumed) {
        // collect resumed session ids so that start() can inform the charge point that these
        // transactions shall not be stopped; the event itself is still queued/processed since
        // OCPP2.x restores the transaction data in its session resumed handler
        std::lock_guard lock(m_member_mux);
        m_resuming_session_ids.insert(session_event.uuid);
    }
    if (enqueue_if_not_started(evse_id, session_event)) {
        EVLOG_debug << "OCPP not fully initialised, but received a session event on evse_id: " << evse_id
                    << " that will be queued up: " << session_event.event;
    } else {
        process_session_event(evse_id, session_event);
    }
}

void GenericOcpp::cb_set_charging_profiles() {
    // shutdown() has gated us; a stray timer/libocpp fire must not touch mv_charge_point during teardown.
    if (mv_shutting_down.load()) {
        return;
    }
    // Single-flight + coalesce: the recompute body publishes schedules within EVerest and applies the
    // external limits. It now fires concurrently from the interval timer, the libocpp message thread,
    // and the K28 on_deadline/reaper callbacks, so serialize it here (the convergence point) — concurrent
    // fires must not apply a stale composite over a fresh one, and a burst collapses into one recompute.
    recompute_pending.store(true);
    // Acquire / run / release / re-check: a fire whose store(true) lands after the holder's final
    // exchange(false) but before it releases the mutex would fail try_lock and otherwise be dropped
    // until the next trigger. Re-checking the flag after the lock is released runs that pending
    // request instead of losing it.
    while (recompute_pending.load()) {
        if (!recompute_mutex.try_lock()) {
            // Another thread holds the recompute; it will observe recompute_pending and run our update.
            return;
        }
        {
            try {
                std::lock_guard guard(recompute_mutex, std::adopt_lock);
                // Re-check under the lock: shutdown() sets the flag then drains this mutex, so a fire
                // that slipped past the check above cannot start a recompute once teardown has begun.
                if (mv_shutting_down.load()) {
                    recompute_pending.store(false);
                    return;
                }
                while (recompute_pending.exchange(false)) {
                    const auto composite_schedule_unit =
                        get_unit_or_default(mv_config.getRequestCompositeScheduleUnit());
                    const auto composite_schedules = mv_charge_point.get_all_composite_schedules(
                        mv_config.getRequestCompositeScheduleDurationS(), composite_schedule_unit);
                    publish_charging_schedules(composite_schedules);
                    set_external_limits(composite_schedules);
                }
            } catch (const std::exception& error) {
                EVLOG_warning << "Composite calculation failed, unable to send external_limits: " << error.what();
            }
        }
    }
}

ocpp::v2::SetDisplayMessageResponse
GenericOcpp::cb_set_display_message(const std::vector<ocpp::DisplayMessage>& messages) {
    using namespace module::conversions;

    ocpp::v2::SetDisplayMessageResponse response;
    if (mv_requires.display_message.empty()) {
        response.status = ocpp::v2::DisplayMessageStatusEnum::Rejected;
        return response;
    }

    std::vector<types::display_message::DisplayMessage> display_messages;
    for (const ocpp::DisplayMessage& message : messages) {
        const types::display_message::DisplayMessage m = ocpp_conversions::to_everest_display_message(message);
        display_messages.push_back(m);
    }

    const types::display_message::SetDisplayMessageResponse display_message_response =
        mv_requires.display_message.at(0)->call_set_display_message(display_messages);
    response = to_ocpp_set_display_message_response(display_message_response);

    return response;
}

void GenericOcpp::cb_set_running_cost(const ocpp::RunningCost& running_cost, std::uint32_t number_of_decimals,
                                      const std::optional<std::string>& currency_code) {
    std::optional<types::money::CurrencyCode> currency;
    if (currency_code.has_value()) {
        try {
            currency = types::money::string_to_currency_code(currency_code.value());
        } catch (const std::out_of_range& e) {
            // If conversion fails, we just don't add the currency code. But we want to see it in the
            // logging.
            EVLOG_error << e.what();
        }
    }
    const types::session_cost::SessionCost cost =
        ocpp_conversions::create_session_cost(running_cost, number_of_decimals, currency);
    mv_provides.session_cost.publish_session_cost(cost);
}

ocpp::v2::RequestStartStopStatusEnum
GenericOcpp::cb_stop_transaction(std::int32_t evse_id, types::evse_manager::StopTransactionReason stop_reason) {
    using namespace module::conversions;

    auto result = ocpp::v2::RequestStartStopStatusEnum::Rejected;

    if (evse_id > 0 && static_cast<std::size_t>(evse_id) <= mv_requires.evse_manager.size()) {
        types::evse_manager::StopTransactionRequest req;
        req.reason = stop_reason;
        result = mv_requires.evse_manager.at(evse_id - 1)->call_stop_transaction(req)
                     ? ocpp::v2::RequestStartStopStatusEnum::Accepted
                     : ocpp::v2::RequestStartStopStatusEnum::Rejected;
    }
    return result;
}

void GenericOcpp::cb_supported_energy_transfer_modes(
    std::int32_t evse_id, const std::vector<types::iso15118::EnergyTransferMode>& supported_energy_transfer_modes) {
    std::lock_guard lock(m_member_mux);
    m_evse_supported_energy_transfer_modes[evse_id] = supported_energy_transfer_modes;
}

void GenericOcpp::cb_tariff_message(const types::session_cost::TariffMessage& message) {
    mv_provides.session_cost.publish_tariff_message(message);
}

void GenericOcpp::cb_time_sync(const ocpp::DateTime& current_time) {
    mv_requires.system.call_set_system_time(current_time.to_rfc3339());
}

void GenericOcpp::cb_transaction_event(const ocpp::v2::TransactionEventRequest& transaction_event,
                                       const std::optional<std::string>& transaction_id,
                                       const ocpp::DateTime& timestamp) {
    using namespace module::conversions;

    auto ocpp_transaction_event = to_everest_ocpp_transaction_event(transaction_event);
    ocpp_transaction_event.transaction_id = transaction_id;
    ocpp_transaction_event.timestamp = timestamp.to_rfc3339();
    mv_provides.ocpp_generic.publish_ocpp_transaction_event(ocpp_transaction_event);
}

void GenericOcpp::cb_transaction_event_response(const ocpp::v2::TransactionEventRequest& transaction_event,
                                                const ocpp::v2::TransactionEventResponse& transaction_event_response,
                                                const std::optional<std::string>& transaction_id,
                                                const ocpp::DateTime& timestamp) {
    using namespace module::conversions;

    auto ocpp_transaction_event = to_everest_ocpp_transaction_event(transaction_event);
    ocpp_transaction_event.transaction_id = transaction_id;
    ocpp_transaction_event.timestamp = timestamp.to_rfc3339();
    auto ocpp_transaction_event_response = to_everest_transaction_event_response(transaction_event_response);
    ocpp_transaction_event_response.original_transaction_event = ocpp_transaction_event;
    mv_provides.ocpp_generic.publish_ocpp_transaction_event_response(ocpp_transaction_event_response);
    if (transaction_event_response.idTokenInfo.has_value() and transaction_event.evse.has_value()) {
        types::authorization::ValidationResultUpdate result_update;
        result_update.validation_result = to_everest_validation_result(transaction_event_response.idTokenInfo.value());
        result_update.connector_id = transaction_event.evse->id;
        mv_provides.auth_validator.publish_validate_result_update(result_update);
    }
}

ocpp::v2::UnlockConnectorResponse GenericOcpp::cb_unlock_connector(std::int32_t evse_id, std::int32_t connector_id) {
    // FIXME: This needs to properly handle different connectors
    ocpp::v2::UnlockConnectorResponse response;
    if (evse_id > 0 && static_cast<std::size_t>(evse_id) <= mv_requires.evse_manager.size()) {
        if (mv_requires.evse_manager.at(evse_id - 1)->call_force_unlock(connector_id)) {
            response.status = ocpp::v2::UnlockStatusEnum::Unlocked;
        } else {
            response.status = ocpp::v2::UnlockStatusEnum::UnlockFailed;
        }
    } else {
        response.status = ocpp::v2::UnlockStatusEnum::UnknownConnector;
    }
    return response;
}

bool GenericOcpp::cb_update_allowed_energy_transfer_modes(
    const std::vector<ocpp::v2::EnergyTransferModeEnum>& allowed_energy_transfer_modes,
    const ocpp::CiString<36>& transaction_id) {
    using namespace module::conversions;

    bool result{false};
    const auto evse_id = m_transaction_handler->get_evse_id(transaction_id);
    if (evse_id > 0 && static_cast<std::size_t>(evse_id) <= mv_requires.evse_manager.size()) {
        auto& evse = mv_requires.evse_manager.at(evse_id - 1); // evse_id starts at 1 if valid

        if (evse != nullptr) {
            result = evse->call_update_allowed_energy_transfer_modes(
                         to_everest_allowed_energy_transfer_modes(allowed_energy_transfer_modes)) ==
                     types::evse_manager::UpdateAllowedEnergyTransferModesResult::Accepted;
        }
    }
    return result;
}

ocpp::v2::UpdateFirmwareResponse
GenericOcpp::cb_update_firmware_request(const ocpp::v2::UpdateFirmwareRequest& request) {
    using namespace module::conversions;

    auto req = to_everest_firmware_update_request(request);
    if (req.retries.has_value()) {
        // As defined in OCPP the initial attempt does not count as a retry
        // hence the + 1
        req.retries = req.retries.value() + 1;
    }
    const auto response = mv_requires.system.call_update_firmware(req);
    return to_ocpp_update_firmware_response(response);
}

ocpp::v2::SetNetworkProfileStatusEnum
GenericOcpp::cb_validate_network_profile(const ocpp::v2::NetworkConnectionProfile& network_connection_profile) {
    const auto ws_uri = ocpp::uri(network_connection_profile.ocppCsmsUrl.get());
    return (ws_uri.get_valid()) ? ocpp::v2::SetNetworkProfileStatusEnum::Accepted
                                : ocpp::v2::SetNetworkProfileStatusEnum::Rejected;
    // TODO(piet): Add further validation of the NetworkConnectionProfile
}

void GenericOcpp::cb_variable_monitor(const ocpp::v2::Component& component, const ocpp::v2::Variable& variable,
                                      const std::string& value) {
    MonitorListEntry entry{component, variable};
    std::vector<types::ocpp::ComponentVariable> requested_forms;
    {
        std::lock_guard lock(m_member_mux);
        const auto range = m_monitor_list.equal_range(entry);
        for (auto it = range.first; it != range.second; ++it) {
            requested_forms.push_back(it->second);
        }
    }
    if (requested_forms.empty()) {
        // The variable listener reports every variable change, not only the monitored ones, so this is normal
        return;
    }
    // one echo per registered form (canonical or legacy key-only)
    for (const auto& form : requested_forms) {
        types::ocpp::EventData event_data;
        event_data.component_variable = form;
        event_data.event_id = 0;
        event_data.timestamp = ocpp::DateTime();
        event_data.trigger = types::ocpp::EventTriggerEnum::Alerting;
        event_data.actual_value = value;
        event_data.event_notification_type = types::ocpp::EventNotificationType::CustomMonitor;
        mv_provides.ocpp_generic.publish_event_data(event_data);
    }
}

void GenericOcpp::cb_variable_set(const ocpp::v2::SetVariableData& set_variable_data) {
    using namespace ocpp::v2;
    const auto& component = set_variable_data.component;
    const auto& name = set_variable_data.variable.name.get();

    if (component == ControllerComponents::TxCtrlr) {
        if (name == EV_CONNECTION_TIMEOUT_VAR_NAME) {
            try {
                auto ev_connection_timeout = std::stoi(set_variable_data.attributeValue.get());
                mv_requires.auth.call_set_connection_timeout(ev_connection_timeout);
            } catch (const std::exception& e) {
                EVLOG_error << "Could not parse EVConnectionTimeOut and did not set it in Auth module, error: "
                            << e.what();
            }
        } else if (name == TX_STOP_POINT_VAR_NAME) {
            const auto tx_stop_points = get_tx_start_stop_points(set_variable_data.attributeValue.get());
            if (tx_stop_points.empty()) {
                EVLOG_warning << "Could not set TxStartPoints";
            } else {
                m_transaction_handler->set_tx_stop_points(tx_stop_points);
            }
        } else if (name == TX_START_POINT_VAR_NAME) {
            const auto tx_start_points = get_tx_start_stop_points(set_variable_data.attributeValue.get());
            if (tx_start_points.empty()) {
                EVLOG_warning << "Could not set TxStartPoints";
            } else {
                m_transaction_handler->set_tx_start_points(tx_start_points);
            }
        }
    } else if (component == ControllerComponents::AuthCtrlr) {
        if (name == MASTER_PASS_GROUP_ID_VAR_NAME) {
            mv_requires.auth.call_set_master_pass_group_id(set_variable_data.attributeValue.get());
        }
    } else if (component == ControllerComponents::ISO15118Ctrlr) {
        if (name == PNC_ENABLED_VAR_NAME) {
            types::evse_manager::PlugAndChargeConfiguration pnc_config;
            pnc_config.pnc_enabled = ocpp::conversions::string_to_bool(set_variable_data.attributeValue.get());
            for (const auto& evse_manager : mv_requires.evse_manager) {
                evse_manager->call_set_plug_and_charge_configuration(pnc_config);
            }
        } else if (name == CENTRAL_CONTRACT_VALIDATION_ALLOWED_VAR_NAME) {
            types::evse_manager::PlugAndChargeConfiguration pnc_config;
            pnc_config.central_contract_validation_allowed =
                ocpp::conversions::string_to_bool(set_variable_data.attributeValue.get());
            for (const auto& evse_manager : mv_requires.evse_manager) {
                evse_manager->call_set_plug_and_charge_configuration(pnc_config);
            }
        } else if (name == CONTRACT_CERTIFICATE_INSTALLATION_ENABLED_VAR_NAME) {
            types::evse_manager::PlugAndChargeConfiguration pnc_config;
            pnc_config.contract_certificate_installation_enabled =
                ocpp::conversions::string_to_bool(set_variable_data.attributeValue.get());
            for (const auto& evse_manager : mv_requires.evse_manager) {
                evse_manager->call_set_plug_and_charge_configuration(pnc_config);
            }
        }
    } else if ((component.name == "DCDERCtrlr" || component.name == "ACDERCtrlr") and name == "Enabled" and
               set_variable_data.attributeType.value_or(AttributeEnum::Actual) == AttributeEnum::Actual) {
        if (not component.evse.has_value()) {
            EVLOG_warning << "DER Enabled write without an EVSE id; ignoring";
            return;
        }
        const auto evse_id = component.evse.value().id;
        const auto enabled = set_variable_data.attributeValue.get() == "true";
        {
            auto state_handle = m_grid_support_state.handle();
            state_handle->set_enabled(evse_id, enabled);
        }
        push_active_directive_sets();
    }
}

void GenericOcpp::cb_waiting_for_external_ready(std::int32_t evse_id, bool ready) {
    if (ready) {
        mv_evse_ready_map.handle()->at(evse_id) = true;
        mv_evse_ready_map.notify_one();
    }
}

std::shared_ptr<const module::custom_error_mapping::CustomFileErrorMapping> GenericOcpp::custom_error_mapping() const {
    return mv_custom_error_mapping;
}

bool GenericOcpp::report_causes_of_inoperative() const {
    return !mv_config.getReportInoperativeError();
}

std::chrono::milliseconds GenericOcpp::error_report_hold_time() const {
    return std::chrono::milliseconds(mv_config.getErrorReportHoldTimeMs());
}

void GenericOcpp::transaction_add(std::int32_t evse_id,
                                  const std::shared_ptr<module::TransactionData>& transaction_data) {
    if (m_transaction_handler) {
        m_transaction_handler->add_transaction_data(evse_id, transaction_data);
    }
}

std::shared_ptr<module::TransactionData> GenericOcpp::transaction_data(std::int32_t evse_id) {
    std::shared_ptr<module::TransactionData> result{};
    if (m_transaction_handler) {
        result = m_transaction_handler->get_transaction_data(evse_id);
    }
    return result;
}

module::TxEventEffect GenericOcpp::transaction_event(std::int32_t evse_id, module::TxEvent tx_event) {
    auto result{module::TxEventEffect::NONE};
    if (m_transaction_handler) {
        result = m_transaction_handler->submit_event(evse_id, tx_event);
    }
    return result;
}

bool GenericOcpp::transaction_is_ev_connect_timeout(std::int32_t evse_id, std::chrono::seconds ev_connection_timeout) {
    return m_transaction_handler and m_transaction_handler->is_ev_connect_timeout(evse_id, ev_connection_timeout);
}

void GenericOcpp::transaction_reset(std::int32_t evse_id) {
    if (m_transaction_handler) {
        m_transaction_handler->reset_transaction_data(evse_id);
    }
}

void GenericOcpp::update_evcc_id_token(std::int32_t evse, ocpp::v2::IdToken& id_token) {
    auto evse_evcc_id_handle = mv_evse_evcc_id.handle();
    if (!evse_evcc_id_handle->at(evse).empty()) {
        const auto evcc_id = evse_evcc_id_handle->at(evse);

        if (mv_ocpp_protocol_version == ocpp::OcppProtocolVersion::v21) {
            auto info_vector = id_token.additionalInfo.has_value() ? id_token.additionalInfo.value()
                                                                   : std::vector<ocpp::v2::AdditionalInfo>{};
            if (!id_token.additionalInfo.has_value() or
                (id_token.additionalInfo.has_value() and
                 std::find_if(id_token.additionalInfo->cbegin(), id_token.additionalInfo->cend(),
                              [evcc_id](const ocpp::v2::AdditionalInfo& info) {
                                  return info.additionalIdToken.get() == evcc_id;
                              }) == id_token.additionalInfo->cend())) {
                ocpp::v2::AdditionalInfo info;
                info.additionalIdToken = evcc_id;
                info.type = "EVCCID";
                info_vector.push_back(info);
                id_token.additionalInfo = info_vector;
            }
        }
    }
}

// ----------------------------------------------------------------------------
// general

bool GenericOcpp::charging_schedules_timer_running() {
    return m_charging_schedules_timer.is_running();
}

void GenericOcpp::charging_schedules_timer_start() {
    const auto interval = mv_config.getCompositeScheduleIntervalS();
    if (interval > 0) {
        m_charging_schedules_timer.interval([this]() { cb_set_charging_profiles(); }, std::chrono::seconds(interval));
    }
}

void GenericOcpp::charging_schedules_timer_stop() {
    m_charging_schedules_timer.stop();
}

void GenericOcpp::shutdown() {
    // Order matters: set both gates before stopping the timer, then block on recompute_mutex to
    // wait out a recompute already inside mv_charge_point.
    mv_started.store(false);
    mv_shutting_down.store(true);
    charging_schedules_timer_stop();
    grid_support_heartbeat_timer_stop();
    { std::lock_guard<std::mutex> lock(recompute_mutex); }

    // Unblock any ConnectivityManager thread waiting on a pending configure_network future.
    drain_pending_network_config_requests();

    // wakes a reset waiting for stopped transactions or pauses; taking the lock first means the wait sees
    // mv_shutting_down
    { auto pending = m_reset_pending_stops.handle(); }
    m_reset_pending_stops.notify_all();
    { auto pending = m_reset_pending_pauses.handle(); }
    m_reset_pending_pauses.notify_all();
    // the reset work uses the charge point, which the owner tears down after this
    join_reset_thread();
}

GenericOcpp::~GenericOcpp() {
    join_reset_thread();
}

void GenericOcpp::join_reset_thread() {
    auto reset_thread = std::move(m_reset.handle()->thread);
    if (reset_thread.joinable()) {
        reset_thread.join();
    }
}

bool GenericOcpp::ocpp_2_selected() const {
    const auto mode = mv_mode.load();
    return mode == GenericChargePointInterface::modes_t::ocpp_2_only ||
           mode == GenericChargePointInterface::modes_t::prefer_ocpp_2;
}

bool GenericOcpp::grid_support_active() const {
    return not mv_requires.grid_support.empty() and ocpp_2_selected();
}

void GenericOcpp::cb_der_active_directives(const std::vector<ocpp::v21::SetDERControlRequest>& active_controls) {
    if (not grid_support_active()) {
        EVLOG_warning << "Dropping DER active directives: grid_support is unwired or the active OCPP version is 1.6";
        return;
    }

    const auto received_at = ocpp::DateTime().to_rfc3339();
    auto directives = module::conversions::translate_active_controls(
        active_controls, [&received_at](const ocpp::v21::SetDERControlRequest& control) {
            return module::conversions::to_grid_support_directive(control, "ocpp", received_at);
        });

    {
        auto state_handle = m_grid_support_state.handle();
        state_handle->set_active_directives(std::move(directives));
    }
    push_active_directive_sets();
}

GenericOcpp::DerApplyResult GenericOcpp::apply_der_capability(std::int32_t evse_id,
                                                              const types::grid_support::DERCapability& capability) {
    DerApplyResult result;

    // Handle per access: a report to the device model runs its listeners, and on_der_republish re-enters
    // der_active_directives_callback (self-deadlock). get_variables only reads the device model, so it is safe
    // under the handle.
    std::optional<types::grid_support::DERCapability> previous;
    {
        auto state_handle = m_grid_support_state.handle();
        previous = state_handle->capability_for(evse_id);
        state_handle->set_capability(evse_id, capability);
        // Restore a CSMS-written Enabled so a persisted disable survives a live capability re-report.
        // Only seed from persistence: leave the runtime state untouched when nothing is persisted.
        const auto persisted_enabled = read_persisted_der_enabled(evse_id);
        if (persisted_enabled.has_value()) {
            state_handle->set_enabled(evse_id, persisted_enabled.value());
        }
    }

    // EverestDeviceModel owns the DER controller variables and reports the capability to the device model
    const auto report_capability = [this](const std::int32_t evse_id,
                                          const types::grid_support::DERCapability& capability) {
        std::string rejected_details;
        if (mv_device_model_sources.everest_device_model == nullptr) {
            return std::string{"device model not initialised"};
        }
        for (const auto& set_result :
             mv_device_model_sources.everest_device_model->update_der_capability(evse_id, capability)) {
            if (set_result.attributeStatus != ocpp::v2::SetVariableStatusEnum::Accepted) {
                if (not rejected_details.empty()) {
                    rejected_details += ", ";
                }
                rejected_details +=
                    set_result.variable.name.get() + "=" +
                    ocpp::v2::conversions::set_variable_status_enum_to_string(set_result.attributeStatus);
            }
        }
        return rejected_details;
    };

    const auto reject = [&](const std::string& rejected_details) {
        if (previous.has_value()) {
            EVLOG_error << "Rejecting set_capability for EVSE " << evse_id
                        << ": device model rejected DER capability variables: " << rejected_details
                        << "; rolling back to last accepted capability";
            {
                auto state_handle = m_grid_support_state.handle();
                state_handle->set_capability(evse_id, *previous);
            }
            // Best-effort restore of the previous config variables. Enabled stays untouched: the EVSE
            // keeps running its previous accepted config.
            // Variables the rejected capability wrote but the previous one does not define keep their new values.
            const auto rollback_rejected = report_capability(evse_id, *previous);
            if (not rollback_rejected.empty()) {
                EVLOG_warning << "DER capability rollback for EVSE " << evse_id
                              << " partially rejected: " << rollback_rejected;
            }
        } else {
            EVLOG_error << "Rejecting set_capability for EVSE " << evse_id
                        << ": device model rejected DER capability variables: " << rejected_details;
            {
                auto state_handle = m_grid_support_state.handle();
                state_handle->unregister(evse_id);
            }
            if (evse_id >= 1 and static_cast<std::size_t>(evse_id) <= mv_requires.evse_manager.size()) {
                // best-effort DER withdraw; a NoHlc result here is benign
                (void)mv_requires.evse_manager.at(evse_id - 1)->call_set_der_available(false);
            }
        }
        result.accepted = false;
        result.rejected_details = rejected_details;
    };

    // Config variables only (no Available/Enabled): a partial rejection leaves the component state untouched.
    const auto config_rejected = report_capability(evse_id, capability);
    if (not config_rejected.empty()) {
        reject(config_rejected);
        return result;
    }

    mv_charge_point.on_der_republish_active_directives();

    if (evse_id >= 1 and static_cast<std::size_t>(evse_id) <= mv_requires.evse_manager.size()) {
        const auto der_result = mv_requires.evse_manager.at(evse_id - 1)->call_set_der_available(true);
        if (der_result != types::evse_manager::SetDerAvailableResult::Accepted) {
            EVLOG_warning << "EvseManager did not accept DER availability for EVSE " << evse_id << ": "
                          << types::evse_manager::set_der_available_result_to_string(der_result);
        }
    }

    std::vector<types::grid_support::GridAlarm> pending_alarms;
    {
        auto state_handle = m_grid_support_state.handle();
        state_handle->set_alarms_live();
        pending_alarms = state_handle->take_pending_alarms();
    }
    for (const auto& alarm : pending_alarms) {
        try {
            mv_charge_point.on_der_alarm(module::conversions::to_ocpp_notify_der_alarm(alarm));
        } catch (const std::invalid_argument& e) {
            EVLOG_error << "Buffered DER alarm dropped: " << e.what();
        }
    }

    result.accepted = true;
    return result;
}

std::optional<bool> GenericOcpp::read_persisted_der_enabled(std::int32_t evse_id) {
    for (const auto& component_variable :
         {ocpp::v2::DERComponentVariables::get_ac_component_variable(evse_id, ocpp::v2::DERComponentVariables::Enabled),
          ocpp::v2::DERComponentVariables::get_dc_component_variable(evse_id,
                                                                     ocpp::v2::DERComponentVariables::Enabled)}) {
        ocpp::v2::GetVariableData data;
        data.component = component_variable.component;
        data.variable = component_variable.variable.value();
        data.attributeType = ocpp::v2::AttributeEnum::Actual;
        const auto results = mv_charge_point.get_variables({data});
        if (not results.empty() and results.front().attributeStatus == ocpp::v2::GetVariableStatusEnum::Accepted and
            results.front().attributeValue.has_value() and not results.front().attributeValue->get().empty()) {
            return ocpp::conversions::string_to_bool(results.front().attributeValue.value().get());
        }
    }
    return std::nullopt;
}

void GenericOcpp::flush_pending_grid_support() {
    // apply_der_capability restores each EVSE's persisted Enabled, so the flush only flips the live flag
    // and drains the pre-construction buffer.
    std::vector<std::pair<std::int32_t, types::grid_support::DERCapability>> pending;
    {
        auto state_handle = m_grid_support_state.handle();
        state_handle->set_capabilities_live();
        pending = state_handle->take_pending_capabilities();
    }
    for (const auto& [pending_evse_id, pending_capability] : pending) {
        const auto apply_result = apply_der_capability(pending_evse_id, pending_capability);
        if (not apply_result.accepted) {
            EVLOG_error << "Buffered DER capability for EVSE " << pending_evse_id
                        << " rejected on flush (consumer already received Accepted, not re-notified): "
                        << apply_result.rejected_details;
        }
    }
}

void GenericOcpp::push_active_directive_sets() {
    if (not grid_support_active()) {
        return;
    }

    std::vector<types::grid_support::ActiveDirectiveSet> snapshots;
    {
        auto state_handle = m_grid_support_state.handle();
        const auto evses = state_handle->registered_evses();
        snapshots.reserve(evses.size());
        for (const auto evse_id : evses) {
            snapshots.push_back(state_handle->build_active_set(evse_id));
        }
    }
    for (const auto& snapshot : snapshots) {
        auto* const target = grid_support_for_evse(snapshot.evse_id);
        if (target == nullptr) {
            continue;
        }
        const auto response = target->call_set_active_directives(snapshot);
        if (not response.accepted) {
            EVLOG_warning << "DER device rejected active directives for EVSE " << snapshot.evse_id
                          << (response.reason.has_value() ? ": " + response.reason.value() : "");
        }
    }
}

void GenericOcpp::init_grid_support_routing() {
    for (const auto& grid_support : mv_requires.grid_support) {
        const auto mapping = grid_support->get_mapping();
        if (not mapping.has_value()) {
            EVLOG_error << "grid_support connection on module " << grid_support->module_id
                        << " has no evse mapping; excluding it from DER routing";
            continue;
        }
        const auto [it, inserted] = m_grid_support_by_evse.emplace(mapping->evse, grid_support.get());
        if (not inserted) {
            EVLOG_error << "grid_support connection on module " << grid_support->module_id << " maps evse "
                        << mapping->evse << " already served by another connection; keeping the first";
        }
    }
}

grid_supportIntf* GenericOcpp::grid_support_for_evse(std::int32_t evse_id) const {
    const auto it = m_grid_support_by_evse.find(evse_id);
    if (it != m_grid_support_by_evse.end()) {
        return it->second;
    }
    return nullptr;
}

void GenericOcpp::grid_support_heartbeat_timer_callback() {
    push_active_directive_sets();
}

void GenericOcpp::grid_support_heartbeat_timer_start() {
    if (mv_config.getGridSupportHeartbeatS() > 0) {
        const auto grid_support_heartbeat_callback = [this]() { grid_support_heartbeat_timer_callback(); };
        m_grid_support_heartbeat_timer.interval(grid_support_heartbeat_callback,
                                                std::chrono::seconds(mv_config.getGridSupportHeartbeatS()));
    }
}

void GenericOcpp::grid_support_heartbeat_timer_stop() {
    m_grid_support_heartbeat_timer.stop();
}

void GenericOcpp::on_grid_support_capability(const types::grid_support::EVSECapability& evse_capability) {
    const auto evse_id = evse_capability.evse_id;
    const auto& capability = evse_capability.capability;

    if (not capability.ac.has_value() and not capability.dc.has_value()) {
        EVLOG_warning << "Ignoring DER capability for EVSE " << evse_id << ": no inverter class declared";
        return;
    }

    // Route on the flag under the handle (charge_point read races flush); deliver only after releasing it.
    {
        auto state_handle = m_grid_support_state.handle();
        if (not state_handle->capabilities_live()) {
            state_handle->buffer_pending_capability(evse_id, capability);
            return;
        }
    }

    const auto apply_result = apply_der_capability(evse_id, capability);
    if (not apply_result.accepted) {
        EVLOG_error << "Rejecting DER capability for EVSE " << evse_id
                    << ": device model rejected DER capability variables: " << apply_result.rejected_details;
    }
}

void GenericOcpp::on_grid_support_alarm(const types::grid_support::GridAlarm& alarm) {
    // Same rule as on_grid_support_capability; alarms_live implies charge_point exists.
    {
        auto state_handle = m_grid_support_state.handle();
        if (not state_handle->alarms_live()) {
            state_handle->buffer_pending_alarm(alarm);
            return;
        }
    }

    try {
        mv_charge_point.on_der_alarm(module::conversions::to_ocpp_notify_der_alarm(alarm));
    } catch (const std::invalid_argument& e) {
        EVLOG_warning << "Rejecting DER alarm: " << e.what();
    }
}

std::pair<GenericChargePointInterface::ConnectorStructure, GenericChargePointInterface::ConnectorStructureV16>
GenericOcpp::get_connector_structure() {
    GenericChargePointInterface::ConnectorStructure evse_connector_structure;
    GenericChargePointInterface::ConnectorStructureV16 connector_mapping;

    std::int32_t evse_id = 1;
    std::int32_t v16_connector_id = 1; // this represents the OCPP connector id

    for (const auto& evse : mv_requires.evse_manager) {
        auto evse_info = evse->call_get_evse();
        std::int32_t num_connectors = evse_info.connectors.size();
        std::map<int32_t, int32_t> v16_connector_map;

        if (evse_info.id != evse_id) {
            throw std::runtime_error("Configured evse_id(s) must start with 1 counting upwards");
        }
        if (num_connectors > 0) {
            std::int32_t connector_id = 1;
            for (const auto& connector : evse_info.connectors) {
                if (connector.id != connector_id) {
                    throw std::runtime_error("Configured connector_id(s) must start with 1 counting upwards");
                }
                v16_connector_map[connector_id++] = v16_connector_id++;
            }
        } else {
            v16_connector_map[1] = v16_connector_id++;
            num_connectors = 1;
        }

        evse_connector_structure[evse_id] = num_connectors;
        connector_mapping[evse_id] = std::move(v16_connector_map);
        evse_id++;
    }

    return {evse_connector_structure, connector_mapping};
}

void GenericOcpp::track_charging_evse(std::int32_t evse_id, types::evse_manager::SessionEventEnum event) {
    switch (event) {
    case types::evse_manager::SessionEventEnum::ChargingStarted:
        m_charging_evses.handle()->insert(evse_id);
        break;
    case types::evse_manager::SessionEventEnum::ChargingPausedEV:
    case types::evse_manager::SessionEventEnum::ChargingPausedEVSE:
    case types::evse_manager::SessionEventEnum::TransactionFinished:
    case types::evse_manager::SessionEventEnum::SessionFinished:
        m_charging_evses.handle()->erase(evse_id);
        break;
    default:
        break;
    }
}

void GenericOcpp::process_session_event(std::int32_t evse_id, const types::evse_manager::SessionEvent& session_event) {
    const auto connector_id = session_event.connector_id.value_or(1);
    std::lock_guard lock(m_session_event_mutex);
    track_charging_evse(evse_id, session_event.event);
    try {
        switch (session_event.event) {
        case types::evse_manager::SessionEventEnum::Authorized:
            mv_charge_point.on_event_authorised(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::ChargingPausedEV:
            mv_charge_point.on_event_charging_paused_ev(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::ChargingPausedEVSE:
            mv_charge_point.on_event_charging_paused_evse(evse_id, connector_id, session_event);
            if (m_reset_pending_pauses.handle()->erase(evse_id) > 0) {
                m_reset_pending_pauses.notify_all();
            }
            break;
        case types::evse_manager::SessionEventEnum::ChargingStarted:
            mv_charge_point.on_event_charging_started(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::Deauthorized:
            mv_charge_point.on_event_deauthorised(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::Disabled:
            mv_charge_point.on_event_disabled(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::Enabled:
            mv_charge_point.on_event_enabled(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::PluginTimeout:
            mv_charge_point.on_event_plugin_timeout(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::ReservationEnd:
            mv_charge_point.on_event_reservation_end(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::ReservationStart:
            mv_charge_point.on_event_reservation_start(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::SessionFinished:
            mv_evse_soc_map.handle()->at(evse_id).reset();
            mv_evse_evcc_id.handle()->at(evse_id) = "";
            mv_charge_point.on_event_session_finished(evse_id, connector_id, session_event);
            mv_device_model_sources.everest_device_model->update_connected_ev_available(evse_id, false);
            break;
        case types::evse_manager::SessionEventEnum::SessionResumed:
            mv_charge_point.on_event_session_resumed(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::TransactionResumed:
            mv_charge_point.on_event_transaction_resumed(evse_id, connector_id, session_event);
            mv_device_model_sources.everest_device_model->update_connected_ev_available(evse_id, true);
            break;
        case types::evse_manager::SessionEventEnum::SessionStarted:
            if (mv_charge_point.on_event_session_started(evse_id, connector_id, session_event)) {
                mv_device_model_sources.everest_device_model->update_connected_ev_available(evse_id, true);
            }
            break;
        case types::evse_manager::SessionEventEnum::SwitchingPhases:
            mv_charge_point.on_event_switching_phases(evse_id, connector_id, session_event);
            break;
        case types::evse_manager::SessionEventEnum::TransactionFinished:
            mv_charge_point.on_event_transaction_finished(evse_id, connector_id, session_event);
            if (m_reset_pending_stops.handle()->erase(evse_id) > 0) {
                m_reset_pending_stops.notify_all();
            }
            if (m_reset_pending_pauses.handle()->erase(evse_id) > 0) {
                m_reset_pending_pauses.notify_all();
            }
            break;
        case types::evse_manager::SessionEventEnum::TransactionStarted:
            if (mv_charge_point.on_event_transaction_started(evse_id, connector_id, session_event)) {
                mv_device_model_sources.everest_device_model->update_connected_ev_available(evse_id, true);
            }
            break;

        // explicitly ignore the following session events for now
        // TODO(kai): implement
        case types::evse_manager::SessionEventEnum::AuthRequired:
        case types::evse_manager::SessionEventEnum::ChargingFinished:
        case types::evse_manager::SessionEventEnum::PrepareCharging:
        case types::evse_manager::SessionEventEnum::StoppingCharging:
            break;
        }

        // process authorised event which will inititate a TransactionEvent(Updated) message in case the token has not
        // yet been authorised by the CSMS
        auto authorized_id_token = get_authorised_id_token(session_event);
        if (authorized_id_token.has_value()) {
            update_evcc_id_token(evse_id, authorized_id_token.value());
            mv_charge_point.on_authorized(evse_id, connector_id, authorized_id_token.value());
        }
    } catch (const std::exception& e) {
        EVLOG_error << "Failed to process session event " << session_event.event << " on evse_id " << evse_id
                    << ", connector_id " << connector_id << " (session " << session_event.uuid << "): " << e.what();
    }
}

void GenericOcpp::publish_charging_schedules(
    const std::vector<ocpp::v2::EnhancedCompositeSchedule>& composite_schedules) {
    using namespace module::conversions;

    const auto everest_schedules = to_everest_charging_schedules(composite_schedules);
    mv_provides.ocpp_generic.publish_charging_schedules(everest_schedules);
}

void GenericOcpp::set_external_limits(const std::vector<ocpp::v2::EnhancedCompositeSchedule>& composite_schedules) {
    const auto start_time = ocpp::DateTime();

    std::int32_t setpoint_priority = LOWEST_SETPOINT_PRIORITY;
    const auto resp = mv_charge_point.get_setpoint_priority();

    if (resp) {
        setpoint_priority = resp.value() == "CSMS" ? HIGHEST_SETPOINT_PRIORITY : LOWEST_SETPOINT_PRIORITY;
    }

    for (const auto& composite_schedule : composite_schedules) {
        auto evse_id = composite_schedule.evseId;
        if (not external_energy_limits::is_evse_sink_configured(mv_requires.evse_energy_sink, evse_id)) {
            continue;
        }

        auto& evse_sink = external_energy_limits::get_evse_sink_by_evse_id(mv_requires.evse_energy_sink, evse_id);
        evse_sink.call_set_external_limits(ocpp_module_common::external_limits::to_external_limits(
            composite_schedule, start_time, mv_info.id + "/OCPP_set_external_limits", setpoint_priority));
    }
}

void GenericOcpp::wait_all_ready() {
    auto ready_handle = mv_evse_ready_map.handle();
    ready_handle.wait([&ready_handle]() {
        for (const auto& [evse, ready] : *ready_handle) {
            if (!ready) {
                return false;
            }
        }
        EVLOG_info << "All EVSE ready. Starting OCPP service";
        return true;
    });
}

} // namespace ocpp_multi
