// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <utils/config/config_service_core.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <optional>
#include <regex>
#include <stdexcept>

#include <date/tz.h>
#include <everest/logging.hpp>
#include <fmt/format.h>

#include <everest/utils/yaml_loader.hpp>
#include <utils/config.hpp>
#include <utils/config/storage_sqlite.hpp>
#include <utils/config/types.hpp>
#include <utils/date.hpp>

namespace ec = everest::config;
namespace Everest::config {

// ============================================================================
// Threading model: single-writer actor
// ============================================================================
//
// All mutable state (m_module_configs, m_active_slot_id, m_module_status,
// m_active_storage, the handler lists, m_set_parameter_callback, ...) is owned by
// a single "actor" thread running process_queue(), which executes queued tasks
// one at a time. Because every mutation happens on that one thread, the
// internal_* methods need no locks.
//
//   * Public methods just hand a lambda to post_to_actor() and wait for it.
//     post_to_actor() detects calls made from the actor thread itself and runs
//     them inline instead of queueing (which would deadlock: the actor would
//     block on a task only it could run).
//   * internal_* methods hold the real logic, always run on the actor thread,
//     and call other internal_* methods directly for clarity.
//   * Registered update handlers (active-slot/config updates) and the runtime
//     set-parameter callback are invoked on the actor thread as part of the
//     mutating task and block all further processing while they run. Thanks to
//     the inline re-entrancy above they may call public methods, but they must
//     not block on anything that itself waits for the config service.
//
// Lock-free reads: get_active_module_configurations() bypasses the actor and
// std::atomic_load()s the current immutable snapshot. The actor publishes a new
// snapshot via std::atomic_store() on every change, so readers never block the
// actor nor see a half-written config.
//
// Runtime module callbacks are processed sequentially.
//
// Shutdown: ~ConfigServiceCore() clears m_worker_thread_running, stops
// m_command_queue and joins the worker thread.
// ============================================================================

namespace {
std::string now_rfc3339() {
    return Everest::Date::to_rfc3339(date::utc_clock::now());
}

std::optional<std::pair<ec::ConfigurationParameter*, ec::Access*>>
get_parameter(ec::ConfigurationParameterIdentifier const& id, ec::ModuleConfigurations& configurations) {
    auto mod_it = configurations.find(id.module_id);
    if (mod_it == configurations.end()) {
        return std::nullopt;
    }

    auto impl_id = id.module_implementation_id.value_or("!module");
    auto params_it = mod_it->second.configuration_parameters.find(impl_id);
    if (params_it == mod_it->second.configuration_parameters.end()) {
        return std::nullopt;
    }
    auto it = std::find_if(params_it->second.begin(), params_it->second.end(),
                           [&](const auto& p) { return p.name == id.configuration_parameter_name; });
    if (it == params_it->second.end()) {
        return std::nullopt;
    }
    return std::optional{std::pair{&*it, &mod_it->second.access}};
}

// Look up the parameter targeted by \p id. On success returns the parameter and its module's
// access rules; on failure fills \p per_result.status_info with a human-readable reason and
// returns nullopt (leaving the status enum untouched).
std::optional<std::pair<ec::ConfigurationParameter*, ec::Access*>>
find_parameter_or_explain(const ec::ConfigurationParameterIdentifier& id, ec::ModuleConfigurations& configurations,
                          SetConfigPerParameterResult& per_result) {
    auto lookup = get_parameter(id, configurations);
    if (lookup.has_value()) {
        return lookup;
    }
    if (configurations.find(id.module_id) == configurations.end()) {
        per_result.status_info = fmt::format("Unknown target module: {}", id.module_id);
    } else {
        per_result.status_info =
            fmt::format("Unknown parameter: {} in module: {}", id.configuration_parameter_name, id.module_id);
    }
    return std::nullopt;
}

// Persist a parameter update to the slot's storage. This runs *before* the module is consulted
// (persist-first): on success the value applies on the next restart regardless of the runtime
// outcome. The value is stored as-is - no datatype or range validation happens at this layer.
// Returns false on a storage error, in which case the change is NOT persisted and will not
// apply on restart.
bool persist_parameter_change(ec::SqliteStorage& storage, const ec::ConfigurationParameterIdentifier& identifier,
                              const ec::ConfigurationParameterCharacteristics& characteristics,
                              const std::string& value) {
    const auto write_status =
        storage.write_configuration_parameter(identifier, characteristics, value, ec::ConfigurationSource::User);
    if (write_status != ec::GetSetResponseStatus::OK) {
        EVLOG_error << "ConfigServiceCore: Couldn't persist the configuration parameter change to storage; "
                       "the change will not apply on restart.";
        return false;
    }
    return true;
}

// std::stod also accepts leading whitespace, a leading plus sign, hexadecimal numbers, "nan" and "inf"
bool is_decimal_literal(const std::string& value) {
    return not value.empty() and value.front() != '+' and
           value.find_first_not_of("0123456789+-.eE") == std::string::npos;
}

ec::ConfigEntry parse_parameter_value(ec::Datatype datatype, const ParameterValue& parameter) {
    const auto& value = parameter.value;
    switch (datatype) {
    case ec::Datatype::String:
        return value;
    case ec::Datatype::Boolean:
        if (value == "true" or value == "false") {
            return value == "true";
        }
        break;
    case ec::Datatype::Integer: {
        int parsed = 0;
        const auto* end = value.data() + value.size();
        const auto [ptr, error] = std::from_chars(value.data(), end, parsed);
        if (error == std::errc() and ptr == end) {
            return parsed;
        }
        break;
    }
    case ec::Datatype::Decimal:
        if (is_decimal_literal(value)) {
            try {
                std::size_t consumed = 0;
                const double parsed = std::stod(value, &consumed);
                if (consumed == value.size() and std::isfinite(parsed)) {
                    return parsed;
                }
            } catch (const std::exception&) {
                // reported below
            }
        }
        break;
    default:
        break;
    }
    throw std::invalid_argument(fmt::format("Value '{}' of parameter '{}' is not a valid {}", value, parameter.name,
                                            ec::datatype_to_string(datatype)));
}

// Converts parameter values to the datatypes that \p config_schema, a config map of a manifest, declares.
std::vector<ec::ConfigurationParameter> build_parameters(const std::vector<ParameterValue>& parameters,
                                                         const nlohmann::json& config_schema,
                                                         const std::string& owner) {
    std::vector<ec::ConfigurationParameter> result;
    for (const auto& parameter : parameters) {
        if (not config_schema.contains(parameter.name)) {
            throw std::invalid_argument(fmt::format("Unknown parameter '{}' of {}", parameter.name, owner));
        }
        if (std::any_of(result.begin(), result.end(), [&](const auto& p) { return p.name == parameter.name; })) {
            throw std::invalid_argument(fmt::format("Duplicate parameter '{}' of {}", parameter.name, owner));
        }
        const auto& entry = config_schema.at(parameter.name);
        ec::ConfigurationParameter typed;
        typed.name = parameter.name;
        typed.characteristics.datatype = ec::string_to_datatype(entry.at("type").get<std::string>());
        typed.characteristics.mutability = ec::string_to_mutability(entry.value("mutability", "ReadOnly"));
        typed.value = parse_parameter_value(typed.characteristics.datatype, parameter);
        result.push_back(std::move(typed));
    }
    return result;
}

bool is_valid_module_id(const std::string& module_id) {
    // the pattern the configuration file schema requires of a module id, which becomes part of MQTT topics
    static const std::regex pattern{"^[a-zA-Z_][a-zA-Z0-9_.-]*$"};
    return std::regex_match(module_id, pattern);
}

ec::ModuleConfig build_module_config(const ModuleDefinition& module, const nlohmann::json& manifests) {
    if (not is_valid_module_id(module.module_id)) {
        throw std::invalid_argument(fmt::format("Invalid module id '{}'", module.module_id));
    }
    if (not manifests.contains(module.module_name)) {
        throw std::invalid_argument(
            fmt::format("Unknown module '{}' of module id '{}'", module.module_name, module.module_id));
    }
    const auto& manifest = manifests.at(module.module_name);
    const auto provides = manifest.value("provides", nlohmann::json::object());
    const auto owner = fmt::format("module id '{}'", module.module_id);
    const auto require_implementation = [&](const std::string& implementation_id) {
        if (not provides.contains(implementation_id)) {
            throw std::invalid_argument(fmt::format("Unknown implementation '{}' of {}", implementation_id, owner));
        }
    };

    ec::ModuleConfig config;
    config.module_id = module.module_id;
    config.module_name = module.module_name;
    config.standalone = module.standalone;
    config.access = module.access;

    for (const auto& connection : module.connections) {
        if (config.connections.count(connection.requirement_id) != 0) {
            throw std::invalid_argument(
                fmt::format("Duplicate requirement '{}' of {}", connection.requirement_id, owner));
        }
        auto& fulfillments = config.connections[connection.requirement_id];
        for (const auto& target : connection.fulfillments) {
            fulfillments.push_back(
                {target.module_id, target.implementation_id, {connection.requirement_id, fulfillments.size()}});
        }
    }

    config.configuration_parameters["!module"] =
        build_parameters(module.module_parameters, manifest.value("config", nlohmann::json::object()), owner);
    for (const auto& implementation : module.implementation_parameters) {
        require_implementation(implementation.implementation_id);
        if (config.configuration_parameters.count(implementation.implementation_id) != 0) {
            throw std::invalid_argument(
                fmt::format("Duplicate implementation '{}' of {}", implementation.implementation_id, owner));
        }
        config.configuration_parameters[implementation.implementation_id] =
            build_parameters(implementation.parameters,
                             provides.at(implementation.implementation_id).value("config", nlohmann::json::object()),
                             fmt::format("implementation '{}' of {}", implementation.implementation_id, owner));
    }

    for (const auto& [implementation_id, implementation_mapping] : module.mapping.implementations) {
        require_implementation(implementation_id);
    }
    config.mapping = module.mapping;

    return config;
}

// Builds module configurations from \p modules. They still have to pass the regular configuration validation;
// this only rejects what that validation would accept silently or could not attribute to the request.
ec::ModuleConfigurations build_module_configs(const std::vector<ModuleDefinition>& modules,
                                              const nlohmann::json& manifests) {
    ec::ModuleConfigurations module_configs;
    for (const auto& module : modules) {
        if (module_configs.count(module.module_id) != 0) {
            throw std::invalid_argument(fmt::format("Duplicate module id '{}'", module.module_id));
        }
        module_configs.emplace(module.module_id, build_module_config(module, manifests));
    }
    return module_configs;
}
} // namespace

ConfigServiceCore::ConfigServiceCore(const ConfigParseSettings& parse_settings,
                                     std::shared_ptr<everest::db::sqlite::ConnectionInterface> db_connection,
                                     std::unique_ptr<everest::config::StorageInterface> persistence_mirror) :
    m_parse_settings(parse_settings),
    m_slot_manager(db_connection),
    m_db(std::move(db_connection)),
    m_next_boot_slot_id(m_slot_manager.get_next_boot_slot_id()),
    m_persistence_mirror(std::move(persistence_mirror)) {
    m_active_configs_ptr = std::make_shared<const ec::ModuleConfigurations>();

    m_worker_thread_running = true;
    m_worker_thread = std::thread(&ConfigServiceCore::process_queue, this);

    try {
        post_to_actor([this]() { internal_reinitialize_from_db(true); });
    } catch (...) {
        // The initial reload can throw (e.g. on a corrupt or unreadable database). A throwing
        // constructor never runs the destructor, so the worker thread must be stopped here;
        // otherwise stack unwinding would destroy a joinable std::thread and abort the whole
        // process via std::terminate instead of letting the caller handle the error.
        stop_worker();
        throw;
    }
}

ConfigServiceCore::~ConfigServiceCore() {
    stop_worker();
}

void ConfigServiceCore::stop_worker() {
    m_worker_thread_running = false;
    m_command_queue.stop();
    if (m_worker_thread.joinable()) {
        m_worker_thread.join();
    }
}

void ConfigServiceCore::process_queue() {
    while (m_worker_thread_running) {
        try {
            auto task = m_command_queue.wait_and_pop();
            if (task) {
                (*task)();
            }
        } catch (const std::exception& e) {
            EVLOG_error << "Caught exception in process_queue(): " << e.what();
        } catch (...) {
            EVLOG_error << "Caught non-std::exception in process_queue().";
        }
    }
}

void ConfigServiceCore::reinitialize_from_db(bool force_reload) {
    post_to_actor([this, force_reload]() { internal_reinitialize_from_db(force_reload); });
}

void ConfigServiceCore::internal_reinitialize_from_db(bool force_reload) {
    if (not modules_are_down(m_module_status)) {
        // Re-pointing the active slot underneath live or half-started modules would desynchronize
        // the running processes from the in-memory configuration.
        EVLOG_warning << "Skipping configuration reload from the database: the modules are not at rest (status: "
                      << to_string(m_module_status) << "). The in-memory configuration is unchanged.";
        return;
    }
    m_next_boot_slot_id = m_slot_manager.get_next_boot_slot_id();
    const int new_active_slot_id = m_next_boot_slot_id;
    bool slot_changed = (new_active_slot_id != m_active_slot_id);
    if (slot_changed or force_reload) {
        slot_changed = true;
        m_active_slot_id = new_active_slot_id;
        m_active_storage = make_storage(m_active_slot_id);
    }
    // always reload module configuration in order to include possible WillApplyOnRestart changes
    reload_from_storage();
    if (slot_changed) {
        publish_active_slot_update(ActiveSlotUpdateCause::SlotInfo);
    }
}

std::unique_ptr<ec::SqliteStorage> ConfigServiceCore::make_storage(int slot_id) {
    return std::make_unique<ec::SqliteStorage>(m_db, slot_id);
}

void ConfigServiceCore::publish_active_slot_update(ActiveSlotUpdateCause cause) {
    const ActiveSlotUpdate update{now_rfc3339(), m_active_slot_id, m_next_boot_slot_id, m_module_status, cause};
    auto handlers_copy = m_active_slot_handlers;

    for (const auto& handler : handlers_copy) {
        handler(update);
    }
}

void ConfigServiceCore::publish_config_update(const ConfigurationUpdate& update) {
    auto handlers_copy = m_config_update_handlers;

    for (const auto& [id, handler] : handlers_copy) {
        // A handler may unregister another one
        if (m_config_update_handlers.count(id) != 0) {
            handler(update);
        }
    }
}

// --- Active-slot in-memory access ---

std::shared_ptr<const ec::ModuleConfigurations> ConfigServiceCore::get_active_module_configurations() const {
    return std::atomic_load(&m_active_configs_ptr);
}

void ConfigServiceCore::reload_from_storage() {
    if (not m_slot_manager.exists(m_active_slot_id)) {
        return;
    }
    const auto resp = m_active_storage->get_module_configs();
    if (resp.status != ec::GenericResponseStatus::OK) {
        return;
    }
    try {
        // Validate against manifests, interfaces and requirements; enriches configs with manifest metadata.
        auto validated = Everest::validate_preloaded_module_configs(m_parse_settings, resp.module_configs);
        persist_manifest_default_changes(resp.module_configs, validated.module_configs);
        m_module_configs = std::move(validated.module_configs);
        m_manifests.update(validated.manifests);
        std::atomic_store(&m_active_configs_ptr, std::make_shared<const ec::ModuleConfigurations>(m_module_configs));
    } catch (const std::exception& e) {
        EVLOG_error << "Configuration loaded from database for slot " << m_active_slot_id
                    << " failed validation: " << e.what() << " -> Keeping the previous in-memory configuration.";
    }
}

void ConfigServiceCore::persist_manifest_default_changes(const ec::ModuleConfigurations& stored,
                                                         const ec::ModuleConfigurations& validated) {
    const std::vector<ec::ConfigurationParameter> no_stored_params;
    // One transaction for all writes: the first load of a slot stored without origins rewrites every parameter
    auto transaction = m_db->begin_transaction();
    for (const auto& [module_id, validated_module] : validated) {
        const auto stored_module = stored.find(module_id);
        if (stored_module == stored.end()) {
            continue;
        }
        for (const auto& [impl_id, validated_params] : validated_module.configuration_parameters) {
            const auto stored_params_it = stored_module->second.configuration_parameters.find(impl_id);
            const auto& stored_params = stored_params_it != stored_module->second.configuration_parameters.end()
                                            ? stored_params_it->second
                                            : no_stored_params;
            for (const auto& validated_param : validated_params) {
                const auto stored_param =
                    std::find_if(stored_params.begin(), stored_params.end(),
                                 [&validated_param](const auto& param) { return param.name == validated_param.name; });
                const auto new_value = ec::config_entry_to_storage_string(validated_param.value);

                if (stored_param == stored_params.end()) {
                    // A parameter without default that is missing in the slot fails validation before reaching here
                    if (validated_param.source != ec::ConfigurationSource::Default) {
                        continue;
                    }
                    EVLOG_warning << fmt::format("Config slot {}: manifest added {}:{}:{}, storing its default value "
                                                 "'{}'",
                                                 m_active_slot_id, module_id, impl_id, validated_param.name, new_value);
                } else if (stored_param->source == ec::ConfigurationSource::User) {
                    continue;
                } else if (stored_param->source == ec::ConfigurationSource::Default) {
                    const auto old_datatype = stored_param->characteristics.datatype;
                    const auto new_datatype = validated_param.characteristics.datatype;
                    const bool type_changed = old_datatype != new_datatype;
                    const bool value_changed = stored_param->value != validated_param.value;
                    if (not type_changed and not value_changed and stored_param->source == validated_param.source) {
                        continue;
                    }

                    const auto old_value = ec::config_entry_to_storage_string(stored_param->value);
                    if (validated_param.source == ec::ConfigurationSource::User) {
                        std::string type_note;
                        if (type_changed) {
                            type_note = fmt::format(" (datatype changed from {} to {}, stored as '{}')",
                                                    ec::datatype_to_string(old_datatype),
                                                    ec::datatype_to_string(new_datatype), new_value);
                        }
                        EVLOG_warning << fmt::format("Config slot {}: manifest no longer defines a default for "
                                                     "{}:{}:{}, keeping the stored value '{}' as user value{}",
                                                     m_active_slot_id, module_id, impl_id, validated_param.name,
                                                     old_value, type_note);
                    } else if (type_changed) {
                        EVLOG_warning << fmt::format(
                            "Config slot {}: manifest changed the datatype of {}:{}:{} from {} to {}, replacing the "
                            "stored default value '{}' with the new default '{}'",
                            m_active_slot_id, module_id, impl_id, validated_param.name,
                            ec::datatype_to_string(old_datatype), ec::datatype_to_string(new_datatype), old_value,
                            new_value);
                    } else {
                        EVLOG_warning << fmt::format("Config slot {}: manifest default of {}:{}:{} changed, updating "
                                                     "the stored default value from '{}' to '{}'",
                                                     m_active_slot_id, module_id, impl_id, validated_param.name,
                                                     old_value, new_value);
                    }
                }
                // A parameter of unknown origin is always written, with the origin the validation settled on; a
                // value it replaced is logged there

                const ec::ConfigurationParameterIdentifier identifier{module_id, validated_param.name, impl_id};
                if (m_active_storage->write_configuration_parameter(identifier, validated_param.characteristics,
                                                                    new_value, validated_param.source) !=
                    ec::GetSetResponseStatus::OK) {
                    EVLOG_error << fmt::format("Config slot {}: failed to persist the manifest default change of "
                                               "{}:{}:{}; it is applied again on the next load",
                                               m_active_slot_id, module_id, impl_id, validated_param.name);
                }
            }
        }
    }
    transaction->commit();
}

std::optional<std::string> ConfigServiceCore::validate_update(const ec::ModuleConfigurations& configurations,
                                                              const ec::ConfigurationParameter& parameter,
                                                              const ConfigParameterUpdate& update) {
    if (auto datatype_error = ec::validate_config_value(parameter.characteristics, update.value)) {
        return datatype_error;
    }

    const auto& module_name = configurations.at(update.identifier.module_id).module_name;
    if (not m_manifests.contains(module_name)) {
        // Only an inactive slot that was not validated by this process refers to a module not cached yet
        const auto manifest_path = m_parse_settings.modules_dir / module_name / "manifest.yaml";
        try {
            m_manifests[module_name] = Everest::load_yaml(manifest_path);
        } catch (const std::exception& e) {
            return fmt::format("Failed to load manifest {}: {}", manifest_path.string(), e.what());
        }
    }

    return Everest::validate_config_parameter_value(
        m_manifests.at(module_name), update.identifier,
        ec::parse_config_value(parameter.characteristics.datatype, update.value));
}

// --- Slot management ---

std::vector<SlotInfo> ConfigServiceCore::list_all_slots() {
    return post_to_actor([this]() { return internal_list_all_slots(); });
}
std::vector<SlotInfo> ConfigServiceCore::internal_list_all_slots() {
    return m_slot_manager.list_slots();
}

int ConfigServiceCore::get_active_slot_id() {
    return post_to_actor([this]() { return internal_get_active_slot_id(); });
}
int ConfigServiceCore::internal_get_active_slot_id() {
    return m_active_slot_id;
}

int ConfigServiceCore::get_next_boot_slot_id() {
    return post_to_actor([this]() { return internal_get_next_boot_slot_id(); });
}
int ConfigServiceCore::internal_get_next_boot_slot_id() {
    return m_next_boot_slot_id;
}

SetActiveSlotStatus ConfigServiceCore::mark_active_slot(int slot_id) {
    return post_to_actor([this, slot_id]() { return internal_mark_active_slot(slot_id); });
}
SetActiveSlotStatus ConfigServiceCore::internal_mark_active_slot(int slot_id) {
    if (slot_id == m_next_boot_slot_id) {
        return SetActiveSlotStatus::NoChangeRequired;
    }
    if (not m_slot_manager.exists(slot_id)) {
        EVLOG_warning << "Failed to mark slot " << slot_id << " as active: slot does not exist.";
        return SetActiveSlotStatus::DoesNotExist;
    }
    const auto status = m_slot_manager.set_next_boot_slot_id(slot_id);
    if (status != ec::GenericResponseStatus::OK) {
        EVLOG_error << "Failed to mark slot " << slot_id << " as active in database.";
        return SetActiveSlotStatus::Failed;
    }
    m_next_boot_slot_id = slot_id;
    publish_active_slot_update(ActiveSlotUpdateCause::SlotInfo);
    EVLOG_info << "Successfully marked slot " << slot_id << " as active for next boot.";
    return SetActiveSlotStatus::Success;
}

DeleteSlotStatus ConfigServiceCore::delete_slot(int slot_id) {
    return post_to_actor([this, slot_id]() { return internal_delete_slot(slot_id); });
}
DeleteSlotStatus ConfigServiceCore::internal_delete_slot(int slot_id) {
    if (slot_id == m_active_slot_id and m_active_slot_id != m_next_boot_slot_id and modules_are_down(m_module_status)) {
        m_active_slot_id = m_next_boot_slot_id;
        internal_reinitialize_from_db(true);
        EVLOG_warning << "Switched the active slot to the next boot slot (" << m_active_slot_id
                      << ") and deleted the old one.";
    }
    if (slot_id == m_active_slot_id or slot_id == m_next_boot_slot_id) {
        EVLOG_warning << "Failed to delete slot " << slot_id << ": cannot delete the active or next boot slot.";
        return DeleteSlotStatus::CannotDeleteActiveSlot;
    }
    if (not m_slot_manager.exists(slot_id)) {
        EVLOG_warning << "Failed to delete slot " << slot_id << ": slot does not exist.";
        return DeleteSlotStatus::DoesNotExist;
    }
    const auto status = m_slot_manager.delete_slot(slot_id);
    if (status != ec::GenericResponseStatus::OK) {
        EVLOG_error << "Failed to delete slot " << slot_id << " from database.";
        return DeleteSlotStatus::Failed;
    }
    EVLOG_info << "Successfully deleted slot " << slot_id << ".";
    return DeleteSlotStatus::Success;
}

DuplicateSlotResult ConfigServiceCore::duplicate_slot(int slot_id, std::optional<std::string> description) {
    return post_to_actor([this, slot_id, description]() { return internal_duplicate_slot(slot_id, description); });
}
DuplicateSlotResult ConfigServiceCore::internal_duplicate_slot(int slot_id, std::optional<std::string> description) {
    auto result = m_slot_manager.duplicate_slot(slot_id, description);
    if (result.success) {
        EVLOG_info << "Successfully duplicated slot " << slot_id << " to new slot " << result.slot_id.value_or(-1)
                   << " with description: " << description.value_or("<none>");
    } else {
        EVLOG_error << "Failed to duplicate slot " << slot_id << ".";
    }
    return result;
}

LoadFromYamlResult ConfigServiceCore::load_from_yaml(const std::string& raw_yaml,
                                                     std::optional<std::string> description,
                                                     std::optional<int> slot_id) {
    return post_to_actor(
        [this, raw_yaml, description, slot_id]() { return internal_load_from_yaml(raw_yaml, description, slot_id); });
}
LoadFromYamlResult ConfigServiceCore::internal_load_from_yaml(const std::string& raw_yaml,
                                                              const std::optional<std::string>& description,
                                                              std::optional<int> slot_id) {
    return internal_load_config(
        [this, &raw_yaml]() {
            return Everest::validate_module_configs(m_parse_settings, Everest::load_yaml_from_string(raw_yaml));
        },
        description, slot_id);
}

LoadFromModulesResult ConfigServiceCore::load_from_modules(const std::vector<ModuleDefinition>& modules,
                                                           std::optional<std::string> description,
                                                           std::optional<int> slot_id) {
    return post_to_actor(
        [this, modules, description, slot_id]() { return internal_load_from_modules(modules, description, slot_id); });
}
LoadFromModulesResult ConfigServiceCore::internal_load_from_modules(const std::vector<ModuleDefinition>& modules,
                                                                    const std::optional<std::string>& description,
                                                                    std::optional<int> slot_id) {
    return internal_load_config(
        [this, &modules]() {
            return Everest::validate_preloaded_module_configs(
                m_parse_settings, build_module_configs(modules, internal_get_module_manifests()));
        },
        description, slot_id);
}

nlohmann::json ConfigServiceCore::get_module_manifests() {
    return post_to_actor([this]() { return internal_get_module_manifests(); });
}
const nlohmann::json& ConfigServiceCore::internal_get_module_manifests() {
    if (not m_available_manifests.has_value()) {
        m_available_manifests =
            Everest::load_available_manifests(m_parse_settings.modules_dir, m_parse_settings.schemas_dir).manifests;
    }
    return m_available_manifests.value();
}

LoadFromYamlResult
ConfigServiceCore::internal_load_config(const std::function<ValidatedModuleConfigurations()>& validate_config,
                                        const std::optional<std::string>& description, std::optional<int> slot_id) {
    int target_slot_id = slot_id.value_or(m_slot_manager.next_slot_id());

    if (target_slot_id == m_active_slot_id and not modules_are_down(m_module_status)) {
        const char* err_msg =
            "Cannot load a configuration into the active slot while the modules are running or mid-transition";
        EVLOG_warning << "Failed to load configuration into slot " << target_slot_id << ": " << err_msg
                      << " (status: " << to_string(m_module_status) << ")";
        return {false, std::nullopt, err_msg};
    }
    const bool into_new_slot = not m_slot_manager.exists(target_slot_id);
    try {
        // Validate against manifests, interfaces and requirements; enriches configs with manifest metadata.
        auto validated = validate_config();
        m_manifests.update(validated.manifests);
        const auto module_configs = std::move(validated.module_configs);

        // If the slot doesn't exist, create it and write the config
        if (into_new_slot) {
            if (m_slot_manager.write_config_slot(target_slot_id, nlohmann::json(module_configs).dump(), std::nullopt,
                                                 description) != ec::GenericResponseStatus::OK) {
                const char* err_msg = "Failed to create new config slot";
                EVLOG_error << "Failed to load configuration into slot " << target_slot_id << ": " << err_msg;
                return {false, std::nullopt, err_msg};
            }

            auto storage = make_storage(target_slot_id);

            if (storage->write_module_configs(module_configs) != ec::GenericResponseStatus::OK) {
                m_slot_manager.delete_slot(target_slot_id);
                const char* err_msg = "Failed to write module configs to new slot";
                EVLOG_error << "Failed to load configuration into slot " << target_slot_id << ": " << err_msg;
                return {false, std::nullopt, err_msg};
            }
        } else {
            if (m_slot_manager.update_config_slot(target_slot_id, nlohmann::json(module_configs).dump(), std::nullopt,
                                                  description) != ec::GenericResponseStatus::OK) {
                const char* err_msg = "Failed to replace config slot";
                EVLOG_error << "Failed to load configuration into slot " << target_slot_id << ": " << err_msg;
                return {false, std::nullopt, err_msg};
            }
            // overwrite its config with the new one
            auto storage = make_storage(target_slot_id);

            if (storage->replace_module_configs(module_configs) != ec::GenericResponseStatus::OK) {
                // Do nothing - if writing to an existing slot failed, we don't want to delete it;
                const char* err_msg = "Failed to write module configs to existing slot";
                EVLOG_error << "Failed to load configuration into slot " << target_slot_id << ": " << err_msg;
                return {false, std::nullopt, err_msg};
            }
        }

        // The active slot's in-memory configuration follows the database, whether the slot was replaced or
        // just created (a service constructed on an empty database has a default active slot 0 that does not
        // exist yet).
        if (target_slot_id == m_active_slot_id) {
            internal_reinitialize_from_db(true);
        }

        EVLOG_info << "Successfully loaded configuration into slot " << target_slot_id << ".";
        return {true, target_slot_id, ""};
    } catch (const std::exception& e) {
        std::string err_msg = fmt::format("Validation failed: {}", e.what());
        EVLOG_error << "Failed to load configuration into slot " << target_slot_id << ": " << err_msg;
        return {false, std::nullopt, err_msg};
    }
}

bool ConfigServiceCore::set_description(int slot_id, const std::string& description) {
    return post_to_actor([this, slot_id, description]() { return internal_set_description(slot_id, description); });
}
bool ConfigServiceCore::internal_set_description(int slot_id, const std::string& description) {
    if (m_slot_manager.exists(slot_id)) {
        if (m_slot_manager.update_description(slot_id, {description}) == ec::GenericResponseStatus::OK) {
            EVLOG_info << "Successfully set description for slot " << slot_id << ".";
            return true;
        } else {
            EVLOG_error << "Failed to set description for slot " << slot_id << " in database.";
            return false;
        }
    } else {
        EVLOG_warning << "Failed to set description for slot " << slot_id << ": slot does not exist.";
        return false;
    }
}

// --- Slot-scoped configuration ---

GetConfigurationResult ConfigServiceCore::get_configuration_v(int slot_id, bool force_read_from_db) {
    return post_to_actor(
        [this, slot_id, force_read_from_db]() { return internal_get_configuration(slot_id, force_read_from_db); });
}
GetConfigurationResult ConfigServiceCore::internal_get_configuration(int slot_id, bool force_read_from_db) {
    const int resolved_slot_id = (slot_id == ConfigServiceInterface::ACTIVE_SLOT) ? m_active_slot_id : slot_id;
    if (resolved_slot_id == m_active_slot_id and not force_read_from_db) {
        return {GetConfigurationStatus::Success, m_module_configs};
    }

    if (not m_slot_manager.exists(resolved_slot_id)) {
        return {GetConfigurationStatus::SlotDoesNotExist, {}};
    }

    auto storage = make_storage(resolved_slot_id);
    const auto response = storage->get_module_configs();
    if (response.status != ec::GenericResponseStatus::OK) {
        return {GetConfigurationStatus::Failed, {}};
    }
    return {GetConfigurationStatus::Success, response.module_configs};
}

SetConfigParameterResult ConfigServiceCore::set_config_parameters(int slot_id,
                                                                  const std::vector<ConfigParameterUpdate>& updates,
                                                                  const Origin& origin) {
    return post_to_actor(
        [this, slot_id, updates, origin]() { return internal_set_config_parameters(slot_id, updates, origin); });
}
SetConfigParameterResult
ConfigServiceCore::internal_set_config_parameters(int slot_id, const std::vector<ConfigParameterUpdate>& updates,
                                                  const Origin& origin) {
    SetConfigParameterResult result;

    const int resolved_slot_id = (slot_id == ConfigServiceInterface::ACTIVE_SLOT) ? m_active_slot_id : slot_id;
    const bool modifies_active_slot = resolved_slot_id == m_active_slot_id;
    // FailedToStart is a resting status, not a transient one: the modules are down, so the write is
    // resolved here and now (persisted, WillApplyOnRestart) instead of being deferred to a settling
    // that would never come.
    const bool modules_in_transient = modules_in_transient_state(m_module_status);

    result.status = SetConfigParameterStatus::Ok;
    result.parameter_results.emplace(updates.size(),
                                     SetConfigPerParameterResult{SetConfigParameterResultEnum::DoesNotExist, ""});

    ConfigurationUpdate event;
    event.timestamp = now_rfc3339();
    event.slot_id = resolved_slot_id;
    event.origin = origin;

    if (modifies_active_slot and modules_in_transient) {
        // Modules are mid-transition; the caller should retry once they settle.
        result.status = SetConfigParameterStatus::ModulesInTransientState;
        std::fill(result.parameter_results->begin(), result.parameter_results->end(),
                  SetConfigPerParameterResult{SetConfigParameterResultEnum::RetryLater, ""});
    } else if (modifies_active_slot) {
        apply_active_slot_updates(updates, result, event);
    } else {
        apply_inactive_slot_updates(resolved_slot_id, updates, result, event);
    }

    if (not event.updates.empty()) {
        if (modifies_active_slot) {
            std::atomic_store(&m_active_configs_ptr,
                              std::make_shared<const ec::ModuleConfigurations>(m_module_configs));
        }
        publish_config_update(event);
        EVLOG_info << "Successfully set " << event.updates.size() << " of " << updates.size()
                   << " config parameter(s) for slot " << resolved_slot_id << ".";
    } else if (!updates.empty()) {
        EVLOG_error << "Failed to set any config parameters for slot " << resolved_slot_id
                    << "; all updates were rejected or invalid.";
    }

    return result;
}

void ConfigServiceCore::apply_active_slot_updates(const std::vector<ConfigParameterUpdate>& updates,
                                                  SetConfigParameterResult& result, ConfigurationUpdate& event) {
    const bool modules_are_running = m_module_status == ActiveSlotStatus::Running;
    const bool modules_down = modules_are_down(m_module_status);

    for (size_t i = 0; i < updates.size(); ++i) {
        const auto& update = updates[i];
        auto& per_result = result.parameter_results.value()[i];
        SetConfigParameterResultEnum& result_enum = per_result.status;

        auto lookup = find_parameter_or_explain(update.identifier, m_module_configs, per_result);
        if (not lookup.has_value()) {
            // result_enum already set to DoesNotExist
            continue;
        }
        auto [in_memory_parameter, parameter_access] = lookup.value();
        const auto mutability = in_memory_parameter->characteristics.mutability;

        if (const auto validation_error = validate_update(m_module_configs, *in_memory_parameter, update)) {
            result_enum = SetConfigParameterResultEnum::Rejected;
            per_result.status_info = validation_error.value();
            continue;
        }

        // When a persistence mirror is configured (in-memory database deployments), the mirror is
        // the only persistence that survives a restart, so it is written first: a failed mirror write
        // rejects the update before it leaves any trace in the slot storage.
        if (m_persistence_mirror != nullptr) {
            auto mirror_status = ec::GetSetResponseStatus::Failed;
            try {
                mirror_status = m_persistence_mirror->write_configuration_parameter(
                    update.identifier, in_memory_parameter->characteristics, update.value,
                    ec::ConfigurationSource::User);
            } catch (const std::exception& e) {
                EVLOG_error << "ConfigServiceCore: Persisting the configuration parameter change to the "
                               "user-config failed: "
                            << e.what();
            }
            if (mirror_status != ec::GetSetResponseStatus::OK) {
                result_enum = SetConfigParameterResultEnum::Rejected;
                per_result.status_info = "Failed to persist change to user-config";
                continue;
            }
        }

        // The parameter exists and the value is well-formed -> store the update in the database so
        // it can be applied on the next restart. Persist-first: this happens before the module is
        // consulted.
        if (not persist_parameter_change(*m_active_storage, update.identifier, in_memory_parameter->characteristics,
                                         update.value)) {
            result_enum = SetConfigParameterResultEnum::Rejected;
            per_result.status_info = "Failed to persist change";
            continue;
        }
        result_enum = SetConfigParameterResultEnum::WillApplyOnRestart;

        // With the modules down there is no runtime value to keep: the in-memory configuration is
        // exactly what the next start uses, so it follows the persisted value right away. While the
        // modules run, it only changes once the module confirms the runtime change (see below).
        if (modules_down) {
            in_memory_parameter->value =
                ec::parse_config_value(in_memory_parameter->characteristics.datatype, update.value);
            in_memory_parameter->source = ec::ConfigurationSource::User;
        }

        // Now test if the module applies the update at runtime
        if (mutability == ec::Mutability::ReadWrite and modules_are_running) {
            if (not m_set_parameter_callback) {
                // The value is already persisted; without a runtime-change callback it simply
                // takes effect on the next restart.
                per_result.status_info = "No runtime-change callback registered; value persisted and "
                                         "applies on next restart";
                EVLOG_warning << "ConfigServiceCore: No callback registered for setting the configuration parameter "
                                 "change in the module -> change applies on next restart.";
            } else {
                switch (m_set_parameter_callback(update.identifier, update.value)) {
                case SetParameterResponse::SetCallFailed:
                    per_result.status_info = "Module not responding";
                    break;
                case SetParameterResponse::ModuleReplied_Rejected:
                    per_result.status_info = "Runtime change rejected by module";
                    break;
                case SetParameterResponse::ModuleReplied_Applied: {
                    result_enum = SetConfigParameterResultEnum::Applied;
                    // Module confirmed it immediately applied the value; mutate the in-memory state
                    const auto parsed_value =
                        ec::parse_config_value(in_memory_parameter->characteristics.datatype, update.value);
                    in_memory_parameter->value = parsed_value;
                    in_memory_parameter->source = ec::ConfigurationSource::User;
                    break;
                }
                case SetParameterResponse::ModuleReplied_RequiresRestart:
                    break;
                default:
                    EVLOG_error << "ConfigServiceCore: Unexpected SetParameterResponse from runtime-change callback; "
                                   "the value stays persisted and applies on next restart.";
                    break;
                }
            }
        }
        // Now that we know if the change was applied at runtime or only after the next reboot, extend the update notice
        // record
        event.updates.push_back({update.identifier, update.value, result_enum});
    }
}

void ConfigServiceCore::apply_inactive_slot_updates(int slot_id, const std::vector<ConfigParameterUpdate>& updates,
                                                    SetConfigParameterResult& result, ConfigurationUpdate& event) {
    if (not m_slot_manager.exists(slot_id)) {
        std::fill(result.parameter_results->begin(), result.parameter_results->end(),
                  SetConfigPerParameterResult{SetConfigParameterResultEnum::DoesNotExist, "Slot does not exist"});
        return;
    }

    auto storage = make_storage(slot_id);
    auto inactive_configuration = storage->get_module_configs();
    if (inactive_configuration.status != ec::GenericResponseStatus::OK) {
        std::fill(result.parameter_results->begin(), result.parameter_results->end(),
                  SetConfigPerParameterResult{SetConfigParameterResultEnum::Rejected, ""});
        return;
    }

    for (size_t i = 0; i < updates.size(); ++i) {
        const auto& update = updates[i];
        auto& per_result = result.parameter_results.value()[i];

        auto lookup = find_parameter_or_explain(update.identifier, inactive_configuration.module_configs, per_result);
        if (not lookup.has_value()) {
            continue;
        }
        auto [parameter, parameter_access] = lookup.value();

        if (const auto validation_error = validate_update(inactive_configuration.module_configs, *parameter, update)) {
            per_result.status = SetConfigParameterResultEnum::Rejected;
            per_result.status_info = validation_error.value();
            continue;
        }

        const auto write_status = storage->write_configuration_parameter(update.identifier, parameter->characteristics,
                                                                         update.value, ec::ConfigurationSource::User);
        if (write_status == ec::GetSetResponseStatus::OK) {
            per_result.status = SetConfigParameterResultEnum::WillApplyOnRestart;
            event.updates.push_back(
                {update.identifier, update.value, SetConfigParameterResultEnum::WillApplyOnRestart});
        } else {
            per_result.status = SetConfigParameterResultEnum::Rejected;
        }
    }
}

GetConfigParametersResult ConfigServiceCore::get_config_parameters_v(
    int slot_id, const std::vector<ec::ConfigurationParameterIdentifier>& parameters, bool force_read_from_db) {
    return post_to_actor([this, slot_id, parameters, force_read_from_db]() {
        return internal_get_config_parameters(slot_id, parameters, force_read_from_db);
    });
}
GetConfigParametersResult ConfigServiceCore::internal_get_config_parameters(
    int slot_id, const std::vector<ec::ConfigurationParameterIdentifier>& parameters, bool force_read_from_db) {
    GetConfigurationResult get_cfg_result = internal_get_configuration(slot_id, force_read_from_db);

    GetConfigParametersResult result;
    result.status = GetConfigurationStatus::SlotDoesNotExist;

    if (get_cfg_result.status == GetConfigurationStatus::Success) {
        result.status = GetConfigurationStatus::Success;

        auto& module_cfgs = get_cfg_result.module_configurations;

        for (const auto& requested_param : parameters) {
            auto param = get_parameter(requested_param, module_cfgs);

            if (param.has_value()) {
                auto [parameter, parameter_access] = param.value();
                result.parameters.push_back(*parameter);
            } else {
                result.parameters.push_back(std::nullopt);
            }
        }
    }

    return result;
}

// --- Push-event subscriptions ---

void ConfigServiceCore::register_active_slot_update_handler(std::function<void(const ActiveSlotUpdate&)> handler) {
    post_to_actor(
        [this, handler = std::move(handler)]() mutable { m_active_slot_handlers.push_back(std::move(handler)); });
}

std::function<void()>
ConfigServiceCore::register_config_update_handler(std::function<void(const ConfigurationUpdate&)> handler) {
    const auto id = post_to_actor([this, handler = std::move(handler)]() mutable {
        const auto id = m_next_config_update_handler_id++;
        m_config_update_handlers.emplace(id, std::move(handler));
        return id;
    });
    // Handlers run on the actor thread, so none is running once the actor removed it
    return [this, id]() { post_to_actor([this, id]() { m_config_update_handlers.erase(id); }); };
}

void ConfigServiceCore::register_set_runtime_parameter_handler(const SetParamCallback& callback) {
    post_to_actor([this, callback]() { m_set_parameter_callback = callback; });
}

// --- Module state ---
void ConfigServiceCore::set_modules_running() {
    post_to_actor([this]() { internal_set_modules_running(); });
}
void ConfigServiceCore::internal_set_modules_running() {
    m_module_status = ActiveSlotStatus::Running;
    publish_active_slot_update(ActiveSlotUpdateCause::ModuleStatus);
}

void ConfigServiceCore::set_modules_stopped() {
    post_to_actor([this]() { internal_set_modules_stopped(); });
}
void ConfigServiceCore::internal_set_modules_stopped() {
    m_module_status = ActiveSlotStatus::Stopped;
    publish_active_slot_update(ActiveSlotUpdateCause::ModuleStatus);
}

void ConfigServiceCore::set_modules_starting() {
    post_to_actor([this]() { internal_set_modules_starting(); });
}
void ConfigServiceCore::internal_set_modules_starting() {
    m_module_status = ActiveSlotStatus::Starting;
    publish_active_slot_update(ActiveSlotUpdateCause::ModuleStatus);
}

void ConfigServiceCore::set_modules_stopping() {
    post_to_actor([this]() { internal_set_modules_stopping(); });
}
void ConfigServiceCore::internal_set_modules_stopping() {
    m_module_status = ActiveSlotStatus::Stopping;
    publish_active_slot_update(ActiveSlotUpdateCause::ModuleStatus);
}

void ConfigServiceCore::notice_cfg_validation_failed() {
    post_to_actor([this]() { internal_notice_cfg_validation_failed(); });
}
void ConfigServiceCore::internal_notice_cfg_validation_failed() {
    m_module_status = ActiveSlotStatus::FailedToStart;
    publish_active_slot_update(ActiveSlotUpdateCause::ModuleStatus);
}

void ConfigServiceCore::notice_module_restart_triggered() {
    post_to_actor([this]() { internal_notice_module_restart_triggered(); });
}
void ConfigServiceCore::internal_notice_module_restart_triggered() {
    m_module_status = ActiveSlotStatus::RestartTriggered;
    publish_active_slot_update(ActiveSlotUpdateCause::ModuleStatus);
}

void ConfigServiceCore::set_modules_at_rest() {
    post_to_actor([this]() { internal_set_modules_at_rest(); });
}
void ConfigServiceCore::internal_set_modules_at_rest() {
    if (modules_are_down(m_module_status)) {
        // Already resting: keep a recorded FailedToStart and do not emit a duplicate event.
        return;
    }
    internal_set_modules_stopped();
}

} // namespace Everest::config
