// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <algorithm>
#include <chrono>
#include <future>

#include <catch2/catch_all.hpp>
#include <everest/compile_time_settings.hpp>
#include <everest/database/sqlite/connection.hpp>
#include <everest/database/sqlite/schema_updater.hpp>

#include <everest/utils/yaml_loader.hpp>
#include <tests/helpers.hpp>
#include <utils/config/config_service_core.hpp>
#include <utils/config/settings.hpp>
#include <utils/config/storage_userconfig.hpp>

using namespace Everest;
using namespace Everest::config;
using namespace everest::db::sqlite;

// Helper to set up an in-memory DB and apply migrations
std::shared_ptr<ConnectionInterface> setup_in_memory_db() {
    const auto bin_dir = tests::get_bin_dir().string() + "/";
    const auto migrations_dir = bin_dir + "migrations";

    auto db = std::make_shared<Connection>("file::memory:?cache=shared");
    REQUIRE(db->open_connection());
    SchemaUpdater updater{db.get()};
    REQUIRE(updater.apply_migration_files(migrations_dir, TARGET_MIGRATION_FILE_VERSION));
    return db;
}

// Helper to set up dummy parse settings
ConfigParseSettings setup_parse_settings() {
    const auto bin_dir = tests::get_bin_dir().string() + "/";

    // Leverage ManagerSettings to automatically resolve the correct CMake test-directory paths
    ManagerSettings ms(bin_dir + "config_service_test/", bin_dir + "config_service_test/config.yaml");
    ms.validate_schema = false;
    return ms; // Safely slices to ConfigParseSettings
}

TEST_CASE("ConfigServiceCore Unit Tests", "[config_service_core]") {
    auto db = setup_in_memory_db();
    auto parse_settings = setup_parse_settings();

    // Instantiate the core service
    ConfigServiceCore config_service(parse_settings, db);

    SECTION("YAML Loading: into the non-existent active slot reloads the active configuration") {
        // A freshly migrated database holds no slot, yet the default active slot id is 0. The manager never
        // runs in this state (init_database_bootstrap always writes the boot slot), but a service
        // constructed directly on an empty database does. Loading a configuration into that slot must make
        // it the active in-memory configuration right away, exactly like loading into an already existing
        // active slot does.
        REQUIRE(config_service.list_all_slots().empty());
        REQUIRE(config_service.get_active_slot_id() == 0);

        // Without an explicit slot id, next_slot_id() resolves to 0 on an empty database, so both
        // spellings target the (non-existent) active slot.
        const auto requested_slot = GENERATE(values<std::optional<int>>({std::nullopt, 0}));
        INFO("requested slot: " << (requested_slot.has_value() ? std::to_string(*requested_slot) : "nullopt"));

        auto expected_status = ActiveSlotStatus::Stopped;
        SECTION("modules Stopped (--into-idle boot)") {
        }
        SECTION("modules FailedToStart (--idle-on-failure boot)") {
            // Publishes a ModuleStatus event of its own, hence before the handler is registered below.
            config_service.notice_cfg_validation_failed();
            expected_status = ActiveSlotStatus::FailedToStart;
        }

        std::vector<ActiveSlotUpdate> events;
        config_service.register_active_slot_update_handler(
            [&events](const ActiveSlotUpdate& update) { events.push_back(update); });

        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";

        auto result = config_service.load_from_yaml(valid_yaml, "Corrected after invalid boot", requested_slot);
        INFO(result.error_message);
        REQUIRE(result.success == true);
        REQUIRE(result.slot_id == 0);
        REQUIRE(config_service.list_all_slots().size() == 1);
        CHECK(config_service.get_active_slot_id() == 0);
        CHECK(config_service.get_next_boot_slot_id() == 0);

        // Every symptom below is a CHECK so that a regression reports the full picture at once.

        // The reload of the active slot is announced exactly once, as slot information.
        CHECK(events.size() == 1);
        if (not events.empty()) {
            CHECK(events[0].cause == ActiveSlotUpdateCause::SlotInfo);
            CHECK(events[0].active_slot_id == 0);
            REQUIRE(events[0].next_boot_slot_id.has_value());
            CHECK(events[0].next_boot_slot_id.value() == 0);
            CHECK(events[0].status == expected_status);
        }

        // The in-memory snapshot the manager starts the modules from holds the loaded module.
        auto active = config_service.get_active_module_configurations();
        REQUIRE(active != nullptr);
        CHECK(active->count("dummy_module") == 1);

        // Non-forced reads of the active slot, by id and via ACTIVE_SLOT, see the loaded module.
        for (const int slot : {0, ConfigServiceInterface::ACTIVE_SLOT}) {
            INFO("slot query: " << slot);
            auto cfg = config_service.get_configuration(slot);
            REQUIRE(cfg.status == GetConfigurationStatus::Success);
            CHECK(cfg.module_configurations.count("dummy_module") == 1);
        }

        // The in-memory view and the forced database read agree on the parameter value.
        const everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_config_entry",
                                                                         "!module"};
        auto in_memory = config_service.get_config_parameters(0, {param_id});
        auto from_db = config_service.get_config_parameters(0, {param_id}, true);
        REQUIRE(in_memory.status == GetConfigurationStatus::Success);
        REQUIRE(from_db.status == GetConfigurationStatus::Success);
        REQUIRE(in_memory.parameters.size() == 1);
        REQUIRE(from_db.parameters.size() == 1);
        REQUIRE(from_db.parameters[0].has_value());
        CHECK(std::get<std::string>(from_db.parameters[0]->value) == "hello there");
        CHECK(in_memory.parameters[0].has_value());
        if (in_memory.parameters[0].has_value()) {
            CHECK(in_memory.parameters[0]->value == from_db.parameters[0]->value);
        }

        // Writes to the active slot resolve against the loaded module. The modules are down, so the
        // change is persisted for the upcoming start.
        const Origin origin{true, std::nullopt};
        auto set_by_id =
            config_service.set_config_parameters(0, {ConfigParameterUpdate{param_id, "via slot 0"}}, origin);
        REQUIRE(set_by_id.status == SetConfigParameterStatus::Ok);
        REQUIRE(set_by_id.parameter_results.has_value());
        INFO(set_by_id.parameter_results->front().status_info);
        CHECK(set_by_id.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

        const everest::config::ConfigurationParameterIdentifier impl_param_id{"dummy_module", "valid_config_entry",
                                                                              "main"};
        auto set_active = config_service.set_config_parameters(
            ConfigServiceInterface::ACTIVE_SLOT, {ConfigParameterUpdate{impl_param_id, "via ACTIVE_SLOT"}}, origin);
        REQUIRE(set_active.status == SetConfigParameterStatus::Ok);
        REQUIRE(set_active.parameter_results.has_value());
        INFO(set_active.parameter_results->front().status_info);
        CHECK(set_active.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

        // Parameter writes publish ConfigurationUpdates, never ActiveSlotUpdates.
        CHECK(events.size() == 1);
    }

    SECTION("YAML Loading: into a non-active new slot leaves the active configuration alone") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        // Establish slot 0 as the active configuration independently of how load_from_yaml treats
        // the active slot (the explicit reload is what the section above must not need).
        REQUIRE(config_service.load_from_yaml(valid_yaml, "Slot 0", 0).success);
        config_service.reinitialize_from_db(true);
        REQUIRE(config_service.get_active_module_configurations()->count("dummy_module") == 1);

        std::vector<ActiveSlotUpdate> events;
        config_service.register_active_slot_update_handler(
            [&events](const ActiveSlotUpdate& update) { events.push_back(update); });

        std::string other_yaml = R"(
active_modules:
  other_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "staged"
    config_implementation:
      main:
        valid_config_entry: "staged"
)";
        auto result = config_service.load_from_yaml(other_yaml, "Staged", 1);
        INFO(result.error_message);
        REQUIRE(result.success == true);
        REQUIRE(result.slot_id == 1);

        // Nothing about the active slot changed, so no SlotInfo update is published ...
        CHECK(events.empty());
        CHECK(config_service.get_active_slot_id() == 0);
        CHECK(config_service.get_next_boot_slot_id() == 0);

        // ... and the active in-memory configuration is untouched.
        auto active = config_service.get_active_module_configurations();
        REQUIRE(active != nullptr);
        CHECK(active->count("dummy_module") == 1);
        CHECK(active->count("other_module") == 0);

        auto cfg0 = config_service.get_configuration(0);
        REQUIRE(cfg0.status == GetConfigurationStatus::Success);
        CHECK(cfg0.module_configurations.count("dummy_module") == 1);
        CHECK(cfg0.module_configurations.count("other_module") == 0);

        // The staged slot is readable from the database.
        auto cfg1 = config_service.get_configuration(1);
        REQUIRE(cfg1.status == GetConfigurationStatus::Success);
        CHECK(cfg1.module_configurations.count("other_module") == 1);
        CHECK(cfg1.module_configurations.count("dummy_module") == 0);
    }

    SECTION("Empty seeded slot: as produced by a no-config manager boot") {
        // Mirror init_database_bootstrap without a config file: an existing slot with zero modules
        everest::config::SqliteConfigSlotManager slot_mgr(db);
        const auto boot_slot_id = slot_mgr.get_next_boot_slot_id();
        REQUIRE(slot_mgr.write_config_slot(boot_slot_id, "{}", std::nullopt, std::nullopt) ==
                everest::config::GenericResponseStatus::OK);
        everest::config::SqliteStorage storage(db, boot_slot_id);
        REQUIRE(storage.write_module_configs({}) == everest::config::GenericResponseStatus::OK);

        config_service.reinitialize_from_db(true);

        auto active_configs = config_service.get_active_module_configurations();
        REQUIRE(active_configs != nullptr);
        CHECK(active_configs->empty());
        CHECK(config_service.get_active_slot_id() == boot_slot_id);

        // Runtime config arrival after a no-config boot: load a real config into a new slot
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        auto result = config_service.load_from_yaml(valid_yaml, "Loaded after no-config boot", std::nullopt);
        INFO(result.error_message);
        REQUIRE(result.success == true);
        REQUIRE(result.slot_id.has_value());
        CHECK(result.slot_id.value() != boot_slot_id);
    }

    SECTION("Set Parameters: for a running module") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";

        auto lfy_result = config_service.load_from_yaml(valid_yaml, "Test description", std::nullopt);
        INFO(lfy_result.error_message);
        REQUIRE(lfy_result.success == true);

        // load_from_yaml above (no explicit slot_id) populated slot 0
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        auto config = config_service.get_configuration(0);

        // Modules are running, so changes go through the callback
        config_service.set_modules_running();

        // Register a mock handler that simulates the module accepting the new value immediately
        config_service.register_set_runtime_parameter_handler(
            [](const everest::config::ConfigurationParameterIdentifier& id, const std::string& val) {
                if (val == "accept_me") {
                    return SetParameterResponse::ModuleReplied_Applied;
                } else if (val == "reboot_me") {
                    return SetParameterResponse::ModuleReplied_RequiresRestart;
                }
                return SetParameterResponse::ModuleReplied_Rejected;
            });

        everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_config_entry", "!module"};
        ConfigParameterUpdate update{param_id, "accept_me"};
        Origin origin{true, std::nullopt};

        // Capture the published config update event to verify its contents
        std::optional<ConfigurationUpdate> captured_event;
        const auto unregister = config_service.register_config_update_handler(
            [&captured_event](const ConfigurationUpdate& event) { captured_event = event; });

        auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);

        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(result.parameter_results.has_value());
        INFO(result.parameter_results->front().status_info);
        REQUIRE(result.parameter_results->front().status == SetConfigParameterResultEnum::Applied);

        // An applied change must publish a config update event carrying the correct data
        REQUIRE(captured_event.has_value());
        CHECK(captured_event->slot_id == 0); // ACTIVE_SLOT resolved to the active slot (0)
        CHECK(captured_event->origin.external == true);
        CHECK_FALSE(captured_event->origin.module_id.has_value());
        REQUIRE(captured_event->updates.size() == 1);
        CHECK(captured_event->updates.front().identifier.module_id == "dummy_module");
        CHECK(captured_event->updates.front().identifier.configuration_parameter_name == "valid_config_entry");
        CHECK(captured_event->updates.front().value == "accept_me");
        CHECK(captured_event->updates.front().result == SetConfigParameterResultEnum::Applied);

        // An unregistered handler is not called, the others are
        int remaining_calls = 0;
        config_service.register_config_update_handler(
            [&remaining_calls](const ConfigurationUpdate&) { ++remaining_calls; });
        unregister();
        captured_event.reset();
        config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);
        CHECK(remaining_calls == 1);
        CHECK_FALSE(captured_event.has_value());
    }

    SECTION("Set Parameters: RequiresRestart/Rejected module replies keep the persisted change") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "initial_in_memory_value"
    config_implementation:
      main:
        valid_config_entry: "initial_in_memory_value"
)";

        auto lfy_result = config_service.load_from_yaml(valid_yaml, "Test description", std::nullopt);
        INFO(lfy_result.error_message);
        REQUIRE(lfy_result.success == true);

        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_running();

        int callback_calls = 0;
        config_service.register_set_runtime_parameter_handler(
            [&callback_calls](const everest::config::ConfigurationParameterIdentifier&, const std::string& val) {
                callback_calls++;
                if (val == "reboot_me") {
                    return SetParameterResponse::ModuleReplied_RequiresRestart;
                }
                return SetParameterResponse::ModuleReplied_Rejected;
            });

        everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_config_entry", "!module"};
        Origin origin{false, "manager"};

        std::optional<ConfigurationUpdate> captured_event;
        config_service.register_config_update_handler(
            [&captured_event](const ConfigurationUpdate& event) { captured_event = event; });

        // Persist-first contract: in both cases below the value is already persisted when the
        // module replies, so the result stays WillApplyOnRestart - a runtime veto by the module
        // does NOT undo persistence. Only an Applied reply mutates the in-memory configuration.
        const auto check_persist_first_outcome = [&](const std::string& new_value,
                                                     const std::string& expected_status_info) {
            ConfigParameterUpdate update{param_id, new_value};

            auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);

            CHECK(callback_calls == 1); // the change went through the module round-trip
            REQUIRE(result.status == SetConfigParameterStatus::Ok);
            REQUIRE(result.parameter_results.has_value());
            CHECK(result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);
            CHECK(result.parameter_results->front().status_info == expected_status_info);

            // The value is persisted and applies on the next boot
            everest::config::SqliteStorage storage(db, 0);
            auto persisted = storage.get_configuration_parameter(param_id);
            REQUIRE(persisted.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<std::string>(persisted.configuration_parameter.value().value) == new_value);

            // The persisted change is published as a ConfigurationUpdate
            REQUIRE(captured_event.has_value());
            REQUIRE(captured_event->updates.size() == 1);
            CHECK(captured_event->updates.front().value == new_value);
            CHECK(captured_event->updates.front().result == SetConfigParameterResultEnum::WillApplyOnRestart);

            // The in-memory (runtime) value is untouched - only an Applied reply mutates it
            auto active_configs = config_service.get_active_module_configurations();
            const auto& params = active_configs->at("dummy_module").configuration_parameters.at("!module");
            const auto param_it = std::find_if(params.begin(), params.end(),
                                               [](const auto& p) { return p.name == "valid_config_entry"; });
            REQUIRE(param_it != params.end());
            CHECK(std::get<std::string>(param_it->value) == "initial_in_memory_value");
        };

        SECTION("module replies RequiresRestart") {
            check_persist_first_outcome("reboot_me", "");
        }

        SECTION("module rejects the runtime change") {
            check_persist_first_outcome("reject_me", "Runtime change rejected by module");
        }
    }

    SECTION("Set Parameters: for a stopped module") {
        std::string empty_yaml = R"({})";
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";

        // Make sure slot 0 exists
        auto empty_lfy_result = config_service.load_from_yaml(empty_yaml, "Test description", 0);
        INFO(empty_lfy_result.error_message);
        REQUIRE(empty_lfy_result.success == true);

        // Ensure active_slot is 0
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        // Load from YAML
        auto lfy_result = config_service.load_from_yaml(valid_yaml, "Test description", 0);
        INFO(lfy_result.error_message);
        REQUIRE(lfy_result.success == true);

        SECTION("modules Stopped") {
        }
        SECTION("modules FailedToStart") {
            config_service.notice_cfg_validation_failed();
        }

        everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_config_entry", "!module"};
        ConfigParameterUpdate update{param_id, "to_be_applied_later"};
        Origin origin{true, std::nullopt};

        auto result = config_service.set_config_parameters(0, {update}, origin);

        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(result.parameter_results.has_value());
        INFO(result.parameter_results->front().status_info);

        // Since modules are not running, the configuration update should be accepted
        // but it will only be applied after a restart.
        REQUIRE(result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

        // With the modules down, the in-memory configuration follows the persisted value right away.
        auto in_memory = config_service.get_config_parameters(0, {param_id});
        auto from_db = config_service.get_config_parameters(0, {param_id}, true);
        REQUIRE(in_memory.status == GetConfigurationStatus::Success);
        REQUIRE(from_db.status == GetConfigurationStatus::Success);
        REQUIRE(in_memory.parameters.size() == 1);
        REQUIRE(from_db.parameters.size() == 1);
        REQUIRE(in_memory.parameters[0].has_value());
        REQUIRE(from_db.parameters[0].has_value());
        CHECK(std::get<std::string>(in_memory.parameters[0]->value) == "to_be_applied_later");
        CHECK(in_memory.parameters[0]->value == from_db.parameters[0]->value);

        // The lock-free snapshot the manager starts the modules from is updated as well.
        const auto snapshot = config_service.get_active_module_configurations();
        const auto& module_params = snapshot->at("dummy_module").configuration_parameters.at("!module");
        const auto it = std::find_if(module_params.begin(), module_params.end(),
                                     [](const auto& p) { return p.name == "valid_config_entry"; });
        REQUIRE(it != module_params.end());
        CHECK(std::get<std::string>(it->value) == "to_be_applied_later");
    }

    SECTION("State Tracking: run-state transitions publish events with correct data") {
        std::vector<ActiveSlotUpdate> events;
        config_service.register_active_slot_update_handler(
            [&events](const ActiveSlotUpdate& update) { events.push_back(update); });

        // Drive the full run-state lifecycle; every call must publish exactly one event
        config_service.set_modules_starting();
        config_service.set_modules_running();
        config_service.set_modules_stopping();
        config_service.set_modules_stopped();
        config_service.notice_cfg_validation_failed();
        config_service.notice_module_restart_triggered();

        const std::vector<ActiveSlotStatus> expected_statuses{
            ActiveSlotStatus::Starting, ActiveSlotStatus::Running,       ActiveSlotStatus::Stopping,
            ActiveSlotStatus::Stopped,  ActiveSlotStatus::FailedToStart, ActiveSlotStatus::RestartTriggered};

        REQUIRE(events.size() == expected_statuses.size());
        for (size_t i = 0; i < expected_statuses.size(); ++i) {
            INFO("event index " << i);
            CHECK(events[i].status == expected_statuses[i]);
            // Labelled as a status event, which is what makes a status-only consumer forward it
            // (including a repeat of the same status).
            CHECK(events[i].cause == ActiveSlotUpdateCause::ModuleStatus);
            // Run-state changes never move the slot: every event reports the default active slot 0
            CHECK(events[i].active_slot_id == 0);
            REQUIRE(events[i].next_boot_slot_id.has_value());
            CHECK(events[i].next_boot_slot_id.value() == 0);
        }
    }

    SECTION("State Tracking: set_modules_at_rest settles transitional statuses but keeps FailedToStart") {
        std::vector<ActiveSlotUpdate> events;
        config_service.register_active_slot_update_handler(
            [&events](const ActiveSlotUpdate& update) { events.push_back(update); });

        config_service.set_modules_starting();
        config_service.set_modules_at_rest();
        REQUIRE(events.size() == 2);
        CHECK(events.back().status == ActiveSlotStatus::Stopped);

        // Idempotent: already resting, so no duplicate event. The usual ShutdownFinalizing -> Idle
        // sequence must emit exactly one Stopped update, not two.
        config_service.set_modules_at_rest();
        CHECK(events.size() == 2);

        // A recorded start failure survives arriving at rest, so it can still be reported while the
        // manager sits in Idle.
        config_service.notice_cfg_validation_failed();
        REQUIRE(events.size() == 3);
        config_service.set_modules_at_rest();
        REQUIRE(events.size() == 3);
        CHECK(events.back().status == ActiveSlotStatus::FailedToStart);

        // ...and the next start attempt clears it.
        config_service.set_modules_starting();
        CHECK(events.back().status == ActiveSlotStatus::Starting);
    }

    SECTION("State Tracking: FailedToStart stays recoverable") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        REQUIRE(config_service.load_from_yaml(valid_yaml, "Slot 0", 0).success);
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        // The manager could not start the modules from this configuration.
        config_service.notice_cfg_validation_failed();

        // Loading a corrected configuration into the ACTIVE slot is the recovery action: it must be
        // accepted, and it must actually replace the active configuration.
        std::string corrected_yaml = R"(
active_modules:
  corrected_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "corrected"
    config_implementation:
      main:
        valid_config_entry: "corrected"
)";
        auto load_result = config_service.load_from_yaml(corrected_yaml, "Corrected", 0);
        INFO(load_result.error_message);
        REQUIRE(load_result.success);

        auto active = config_service.get_active_module_configurations();
        REQUIRE(active != nullptr);
        CHECK(active->count("corrected_module") == 1);
        CHECK(active->count("dummy_module") == 0);
    }

    SECTION("Set Parameters: ReadOnly parameters are persisted for next boot, never forwarded live") {
        // ConfigServiceCore does not evaluate the allow_set_read_only access flag: that flag only
        // changes how parameters are *presented* to modules by the module-facing config service
        // (see update_mutability in mqtt_config_service.cpp). Here a write to a ReadOnly parameter
        // is always persisted and reported as WillApplyOnRestart, and is never forwarded to a
        // running module. Two modules with opposite flag values pin down that the flag makes no
        // difference in this code path.

        // 1. Manually craft the module configurations to inject into the database
        everest::config::ModuleConfigurations mock_configs;

        // Module A: has allow_set_read_only set
        everest::config::ModuleConfig flexible_module;
        flexible_module.module_name = "TESTCSTarget";
        flexible_module.module_id = "flexible_module";

        everest::config::ConfigAccess flex_access;
        flexible_module.access.config = flex_access;
        flexible_module.access.config->allow_set_read_only = true;

        everest::config::ConfigurationParameter flex_ro_param;
        flex_ro_param.name = "ro_param";
        flex_ro_param.value = "initial_value";
        flex_ro_param.characteristics.datatype = everest::config::Datatype::String;
        flex_ro_param.characteristics.mutability = everest::config::Mutability::ReadOnly;
        flexible_module.configuration_parameters["!module"].push_back(flex_ro_param);

        mock_configs["flexible_module"] = flexible_module;

        // Module B: allow_set_read_only not set (default)
        everest::config::ModuleConfig strict_module;
        strict_module.module_name = "TESTCSTarget";
        strict_module.module_id = "strict_module";

        everest::config::ConfigAccess strict_access;
        strict_module.access.config = strict_access;
        strict_module.access.config->allow_set_read_only = false;

        everest::config::ConfigurationParameter strict_ro_param;
        strict_ro_param.name = "ro_param";
        strict_ro_param.value = "initial_value";
        strict_ro_param.characteristics.datatype = everest::config::Datatype::String;
        strict_ro_param.characteristics.mutability = everest::config::Mutability::ReadOnly;
        strict_module.configuration_parameters["!module"].push_back(strict_ro_param);

        mock_configs["strict_module"] = strict_module;

        // 2. Write this configuration to an active slot (Slot 0)
        auto storage = std::make_unique<everest::config::SqliteStorage>(db, 0);
        // Create the slot metadata first
        everest::config::SqliteConfigSlotManager slot_manager(db);
        slot_manager.write_config_slot(0, "{}", std::nullopt, "Test Slot");
        // Persist the crafted modules
        storage->write_module_configs(mock_configs);

        // 3. Initialize the core service and simulate running modules
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_running();

        // Register a callback that will intentionally FAIL the test if called.
        // ReadOnly updates should NEVER be forwarded to running modules.
        config_service.register_set_runtime_parameter_handler(
            [](const everest::config::ConfigurationParameterIdentifier&, const std::string&) {
                FAIL("Callback should not be invoked for ReadOnly parameters");
                return SetParameterResponse::ModuleReplied_Rejected;
            });

        Origin origin{false, "manager"};

        // --- Verify flexible module behavior ---
        everest::config::ConfigurationParameterIdentifier flex_id{"flexible_module", "ro_param", "!module"};
        ConfigParameterUpdate flex_update{flex_id, "new_value"};

        auto flex_result =
            config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {flex_update}, origin);

        REQUIRE(flex_result.status == SetConfigParameterStatus::Ok);
        REQUIRE(flex_result.parameter_results.has_value());
        // Persisted to the DB, takes effect on next boot; not forwarded to the running module
        CHECK(flex_result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

        // --- Verify strict module behavior ---
        everest::config::ConfigurationParameterIdentifier strict_id{"strict_module", "ro_param", "!module"};
        ConfigParameterUpdate strict_update{strict_id, "new_value"};

        auto strict_result =
            config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {strict_update}, origin);

        REQUIRE(strict_result.status == SetConfigParameterStatus::Ok);
        REQUIRE(strict_result.parameter_results.has_value());
        // Same result without the flag: persisted for the next boot, not rejected
        CHECK(strict_result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);
        CHECK(strict_result.parameter_results->front().status_info == "");
    }

    SECTION("Slot Management: mark_active_slot and delete_slot") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";

        // Create slots 1 and 2 (Slot 0 is the default active slot initialized in the constructor)
        auto res1 = config_service.load_from_yaml(valid_yaml, "Slot 1", 1);
        REQUIRE(res1.success == true);
        auto res2 = config_service.load_from_yaml(valid_yaml, "Slot 2", 2);
        REQUIRE(res2.success == true);

        config_service.set_modules_running();

        // Verify initial state: next boot slot is 0
        REQUIRE(config_service.get_next_boot_slot_id() == 0);

        // Test mark_active_slot
        bool listener_called = false;
        config_service.register_active_slot_update_handler([&listener_called](const ActiveSlotUpdate& update) {
            listener_called = true;
            REQUIRE(update.next_boot_slot_id.has_value());
            CHECK(update.next_boot_slot_id.value() == 1);
            // Labelled as slot info, not a status change: the module status rides along unchanged,
            // so a status-only consumer must be able to drop this event.
            CHECK(update.cause == ActiveSlotUpdateCause::SlotInfo);
        });

        // 1. Success
        auto mark_res = config_service.mark_active_slot(1);
        REQUIRE(mark_res == SetActiveSlotStatus::Success);
        REQUIRE(config_service.get_next_boot_slot_id() == 1);
        REQUIRE(listener_called == true);

        // 2. NoChangeRequired
        mark_res = config_service.mark_active_slot(1);
        REQUIRE(mark_res == SetActiveSlotStatus::NoChangeRequired);

        // 3. DoesNotExist
        mark_res = config_service.mark_active_slot(99);
        REQUIRE(mark_res == SetActiveSlotStatus::DoesNotExist);

        // Test delete_slot
        // 1. CannotDeleteActiveSlot (Slot 0 is running right now)
        auto del_res = config_service.delete_slot(0);
        REQUIRE(del_res == DeleteSlotStatus::CannotDeleteActiveSlot);

        // 2. CannotDeleteActiveSlot (Slot 1 is staged for next boot)
        del_res = config_service.delete_slot(1);
        REQUIRE(del_res == DeleteSlotStatus::CannotDeleteActiveSlot);

        // 3. Success (slot 2 is neither running nor staged for next boot)
        del_res = config_service.delete_slot(2);
        REQUIRE(del_res == DeleteSlotStatus::Success);

        // 4. DoesNotExist
        del_res = config_service.delete_slot(2); // Already deleted
        REQUIRE(del_res == DeleteSlotStatus::DoesNotExist);
    }

    SECTION("Slot Management: delete_slot switches away from the active slot while FailedToStart") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        REQUIRE(config_service.load_from_yaml(valid_yaml, "Slot 0", 0).success);
        REQUIRE(config_service.load_from_yaml(valid_yaml, "Slot 1", 1).success);

        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        REQUIRE(config_service.get_active_slot_id() == 0);

        // Stage slot 1 for the next boot, then record a failed start. The convenience path that
        // switches the active slot to the staged one is gated on the modules being at rest, which
        // FailedToStart is - so deleting the failed active slot must succeed.
        REQUIRE(config_service.mark_active_slot(1) == SetActiveSlotStatus::Success);
        config_service.notice_cfg_validation_failed();

        REQUIRE(config_service.delete_slot(0) == DeleteSlotStatus::Success);
        CHECK(config_service.get_active_slot_id() == 1);
    }

    SECTION("Slot Management: duplicate_slot and set_description") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";

        // Create slot 1
        auto res1 = config_service.load_from_yaml(valid_yaml, "Original Slot", 1);
        REQUIRE(res1.success == true);

        // Test set_description
        // 1. Success
        bool desc_res = config_service.set_description(1, "Updated Original Slot");
        REQUIRE(desc_res == true);

        auto slots = config_service.list_all_slots();
        auto it1 = std::find_if(slots.begin(), slots.end(), [](const auto& s) { return s.id == 1; });
        REQUIRE(it1 != slots.end());
        REQUIRE(it1->description.has_value());
        CHECK(it1->description.value() == "Updated Original Slot");

        // 2. DoesNotExist
        desc_res = config_service.set_description(99, "Ghost Slot");
        REQUIRE(desc_res == false);

        // Test duplicate_slot
        // 1. Success with description
        auto dup_res = config_service.duplicate_slot(1, "Duplicated Slot");
        REQUIRE(dup_res.success == true);
        REQUIRE(dup_res.slot_id.has_value());
        int new_slot_id = dup_res.slot_id.value();

        slots = config_service.list_all_slots();
        auto it_dup =
            std::find_if(slots.begin(), slots.end(), [new_slot_id](const auto& s) { return s.id == new_slot_id; });
        REQUIRE(it_dup != slots.end());
        REQUIRE(it_dup->description.has_value());
        CHECK(it_dup->description.value() == "Duplicated Slot");

        // Verify config was actually duplicated
        auto cfg_res = config_service.get_configuration(new_slot_id);
        REQUIRE(cfg_res.status == GetConfigurationStatus::Success);
        CHECK(cfg_res.module_configurations.count("dummy_module") > 0);

        // 2. Success without new description (inherits description from original)
        auto dup_res_no_desc = config_service.duplicate_slot(1, std::nullopt);
        REQUIRE(dup_res_no_desc.success == true);
        REQUIRE(dup_res_no_desc.slot_id.has_value());
        int new_slot_id2 = dup_res_no_desc.slot_id.value();

        slots = config_service.list_all_slots();
        auto it_dup2 =
            std::find_if(slots.begin(), slots.end(), [new_slot_id2](const auto& s) { return s.id == new_slot_id2; });
        REQUIRE(it_dup2 != slots.end());
        REQUIRE(not it_dup2->description.has_value());

        // 3. DoesNotExist
        auto dup_res_fail = config_service.duplicate_slot(99, "Fail");
        REQUIRE(dup_res_fail.success == false);
        REQUIRE_FALSE(dup_res_fail.slot_id.has_value());
    }

    SECTION("Edge Cases: load_from_yaml overwriting an existing slot") {
        std::string yaml_v1 = R"(
active_modules:
  dummy_module_v1:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        auto res_v1 = config_service.load_from_yaml(yaml_v1, "Version 1", 5);
        REQUIRE(res_v1.success == true);

        // Overwrite the same slot
        std::string yaml_v2 = R"(
active_modules:
  dummy_module_v2:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        auto res_v2 = config_service.load_from_yaml(yaml_v2, "Version 2", 5);
        REQUIRE(res_v2.success == true);

        // Verify the overwrite was successful
        auto cfg_res = config_service.get_configuration(5);
        REQUIRE(cfg_res.status == GetConfigurationStatus::Success);
        CHECK(cfg_res.module_configurations.count("dummy_module_v2") > 0);
    }

    SECTION("Edge Cases: load_from_yaml") {
        std::string invalid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";

        config_service.set_modules_running();
        // Loading into active slot should fail
        auto res_active = config_service.load_from_yaml("active_modules: {}", "Active", 0);
        REQUIRE(res_active.success == false);
        CHECK(res_active.error_message ==
              "Cannot load a configuration into the active slot while the modules are running or mid-transition");
    }

    SECTION("Edge Cases: load_from_yaml into the active slot honours resting vs transient statuses") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        REQUIRE(config_service.load_from_yaml(valid_yaml, "Slot 0", 0).success);
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        SECTION("transient statuses reject the load") {
            const auto status_setter = GENERATE_REF(
                std::pair<std::function<void()>, const char*>{[&] { config_service.set_modules_starting(); },
                                                              "Starting"},
                std::pair<std::function<void()>, const char*>{[&] { config_service.set_modules_stopping(); },
                                                              "Stopping"},
                std::pair<std::function<void()>, const char*>{[&] { config_service.notice_module_restart_triggered(); },
                                                              "RestartTriggered"});
            INFO("status: " << status_setter.second);
            status_setter.first();
            CHECK_FALSE(config_service.load_from_yaml(valid_yaml, "Active", 0).success);
        }

        SECTION("resting statuses accept the load") {
            // FailedToStart is resting: loading a corrected configuration into the active slot is
            // exactly how a failed start is recovered from, so it must not be refused.
            const auto status_setter = GENERATE_REF(
                std::pair<std::function<void()>, const char*>{[&] { config_service.set_modules_stopped(); }, "Stopped"},
                std::pair<std::function<void()>, const char*>{[&] { config_service.notice_cfg_validation_failed(); },
                                                              "FailedToStart"});
            INFO("status: " << status_setter.second);
            status_setter.first();
            auto result = config_service.load_from_yaml(valid_yaml, "Active", 0);
            INFO(result.error_message);
            CHECK(result.success);
        }
    }

    SECTION("Edge Cases: set_config_parameters during transient states") {
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_starting(); // Transient state

        everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "some_param", "!module"};
        ConfigParameterUpdate update{param_id, "new_value"};
        Origin origin{false, "manager"};

        auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);

        REQUIRE(result.status == SetConfigParameterStatus::ModulesInTransientState);
        REQUIRE(result.parameter_results.has_value());
        CHECK(result.parameter_results->front().status == SetConfigParameterResultEnum::RetryLater);
    }

    SECTION("Edge Cases: set_config_parameters honours resting vs transient statuses") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        REQUIRE(config_service.load_from_yaml(valid_yaml, "Slot 0", 0).success);
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_config_entry", "!module"};
        ConfigParameterUpdate update{param_id, "written_while_down"};
        Origin origin{false, "manager"};

        SECTION("transient statuses defer the write") {
            // RestartTriggered is genuinely transient - a restart really is in flight - so deferring
            // with RetryLater is actionable there.
            const auto status_setter = GENERATE_REF(
                std::pair<std::function<void()>, const char*>{[&] { config_service.set_modules_starting(); },
                                                              "Starting"},
                std::pair<std::function<void()>, const char*>{[&] { config_service.set_modules_stopping(); },
                                                              "Stopping"},
                std::pair<std::function<void()>, const char*>{[&] { config_service.notice_module_restart_triggered(); },
                                                              "RestartTriggered"});
            INFO("status: " << status_setter.second);
            status_setter.first();

            auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);
            REQUIRE(result.status == SetConfigParameterStatus::ModulesInTransientState);
            REQUIRE(result.parameter_results.has_value());
            CHECK(result.parameter_results->front().status == SetConfigParameterResultEnum::RetryLater);
        }

        SECTION("FailedToStart is resting: the write is accepted and persisted") {
            config_service.notice_cfg_validation_failed();

            auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);
            REQUIRE(result.status == SetConfigParameterStatus::Ok);
            REQUIRE(result.parameter_results.has_value());
            // No module is alive after a failed start, so there is nothing to apply live.
            CHECK(result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

            // The load-bearing part: RetryLater was replaced by a write that actually reached the
            // database, which is what makes a failed start recoverable.
            auto get_result =
                config_service.get_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {param_id}, true);
            REQUIRE(get_result.parameters.size() == 1);
            REQUIRE(get_result.parameters[0].has_value());
            CHECK(std::get<std::string>(get_result.parameters[0]->value) == "written_while_down");
        }
    }

    SECTION("Retrieval: get_config_parameters usage") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        config_service.load_from_yaml(valid_yaml, "Slot 1", 1);

        everest::config::ConfigurationParameterIdentifier unknown_id{"dummy_module", "unknown_param", "!module"};

        auto result = config_service.get_config_parameters(1, {unknown_id});

        REQUIRE(result.status == GetConfigurationStatus::Success);
        REQUIRE(result.parameters.size() == 1);
        CHECK_FALSE(result.parameters[0].has_value()); // Parameter does not exist

        // Non-existent slot
        auto bad_result = config_service.get_config_parameters(99, {unknown_id});
        CHECK(bad_result.status == GetConfigurationStatus::SlotDoesNotExist);
    }

    SECTION("Retrieval: get_config_parameters after modification with running modules") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        config_service.load_from_yaml(valid_yaml, "Slot 1", 1);
        config_service.mark_active_slot(1);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_running();

        everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_bool_config_entry",
                                                                   "!module"};

        ConfigParameterUpdate update{param_id, "false"};
        Origin origin{false, "manager"};

        // Set a config parameter which is not runtime changeable and check that it will apply on restart (== written to
        // the DB)
        auto set_result = config_service.set_config_parameters(1, {update}, origin);

        REQUIRE(set_result.status == SetConfigParameterStatus::Ok);
        REQUIRE(set_result.parameter_results.has_value());
        CHECK(set_result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

        // get the runtime config parameter -> old value
        auto get_result = config_service.get_config_parameters(1, {param_id});

        REQUIRE(get_result.status == GetConfigurationStatus::Success);
        REQUIRE(get_result.parameters.size() == 1);
        CHECK(get_result.parameters[0].has_value());
        CHECK(std::get<bool>(get_result.parameters[0]->value) == true);

        // get the config parameter again, but force reading from db -> new value
        auto get_force_result = config_service.get_config_parameters(1, {param_id}, true);

        REQUIRE(get_force_result.status == GetConfigurationStatus::Success);
        REQUIRE(get_force_result.parameters.size() == 1);
        CHECK(get_force_result.parameters[0].has_value());
        CHECK(std::get<bool>(get_force_result.parameters[0]->value) == false);
    }

    SECTION("Edge Cases: reinitialize_from_db safety guard") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        // Populate both slots so that staging slot 1 can actually succeed; without this,
        // mark_active_slot(1) fails with DoesNotExist and the checks below pass regardless
        // of whether the guard exists.
        auto result0 = config_service.load_from_yaml(valid_yaml, "Slot 0", 0);
        REQUIRE(result0.success);
        auto result1 = config_service.load_from_yaml(valid_yaml, "Slot 1", 1);
        REQUIRE(result1.success);

        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        REQUIRE(config_service.get_active_slot_id() == 0);

        // Lock the state by setting it to running
        config_service.set_modules_running();

        // Stage a new slot; staging itself must succeed while modules are running
        REQUIRE(config_service.mark_active_slot(1) == SetActiveSlotStatus::Success);
        config_service.reinitialize_from_db(true); // Should return early

        // Verify active slot was NOT changed because modules are not stopped
        CHECK(config_service.get_active_slot_id() == 0);

        // Positive control: once the modules are stopped, the same reinitialize applies the
        // staged slot - proving the guard (and not a failed mark_active_slot) is what kept
        // the active slot unchanged above.
        config_service.set_modules_stopped();
        config_service.reinitialize_from_db(true);
        CHECK(config_service.get_active_slot_id() == 1);

        // FailedToStart is resting too, so the guard must be OPEN there: otherwise a start that
        // failed could never pick up a corrected configuration from the database.
        config_service.notice_cfg_validation_failed();
        REQUIRE(config_service.mark_active_slot(0) == SetActiveSlotStatus::Success);
        config_service.reinitialize_from_db(true);
        CHECK(config_service.get_active_slot_id() == 0);
    }

    SECTION("Edge Cases: set_config_parameters without registered callback") {
        everest::config::ModuleConfigurations mock_configs;

        everest::config::ModuleConfig dummy_module;
        dummy_module.module_name = "TESTCSTarget";
        dummy_module.module_id = "dummy_module";

        everest::config::ConfigurationParameter rw_param;
        rw_param.name = "rw_param";
        rw_param.value = "initial_value";
        rw_param.characteristics.datatype = everest::config::Datatype::String;
        rw_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(rw_param);

        everest::config::ConfigurationParameter rw_fail_param;
        rw_fail_param.name = "rw_fail_param";
        rw_fail_param.value = "initial_value_f";
        rw_fail_param.characteristics.datatype = everest::config::Datatype::String;
        rw_fail_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(rw_fail_param);

        mock_configs["dummy_module"] = dummy_module;

        auto storage = std::make_unique<everest::config::SqliteStorage>(db, 0);
        everest::config::SqliteConfigSlotManager slot_manager(db);
        slot_manager.write_config_slot(0, "{}", std::nullopt, "Test Slot");
        storage->write_module_configs(mock_configs);

        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_running();

        // Intentionally omit: config_service.register_set_runtime_parameter_handler(...)

        std::optional<ConfigurationUpdate> captured_event;
        config_service.register_config_update_handler(
            [&captured_event](const ConfigurationUpdate& event) { captured_event = event; });

        everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "rw_param", "!module"};
        everest::config::ConfigurationParameterIdentifier param_id2{"dummy_module", "rw_fail_param", "!module"};
        ConfigParameterUpdate update{param_id, "new_value"};
        ConfigParameterUpdate update2{param_id2, "new_value_f"};
        Origin origin{false, "manager"};

        auto result =
            config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update, update2}, origin);

        // Without a runtime-change callback the values are persisted and apply on the next
        // restart; the whole batch is processed and a ConfigurationUpdate event is published.
        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(result.parameter_results.has_value());
        REQUIRE(result.parameter_results->size() == 2);
        CHECK(result.parameter_results->at(0).status == SetConfigParameterResultEnum::WillApplyOnRestart);
        CHECK(result.parameter_results->at(1).status == SetConfigParameterResultEnum::WillApplyOnRestart);

        // Both changes are persisted in the active slot's storage.
        auto persisted = storage->get_configuration_parameter(param_id);
        REQUIRE(persisted.status == everest::config::GetSetResponseStatus::OK);
        CHECK(std::get<std::string>(persisted.configuration_parameter.value().value) == "new_value");
        auto persisted2 = storage->get_configuration_parameter(param_id2);
        REQUIRE(persisted2.status == everest::config::GetSetResponseStatus::OK);
        CHECK(std::get<std::string>(persisted2.configuration_parameter.value().value) == "new_value_f");

        // The published event contains both updates.
        REQUIRE(captured_event.has_value());
        REQUIRE(captured_event->updates.size() == 2);
        CHECK(captured_event->updates.at(0).result == SetConfigParameterResultEnum::WillApplyOnRestart);
        CHECK(captured_event->updates.at(1).result == SetConfigParameterResultEnum::WillApplyOnRestart);
    }

    SECTION("Set Parameters: values are validated against the datatype before persisting") {
        everest::config::ModuleConfigurations mock_configs;
        everest::config::ModuleConfig dummy_module;
        dummy_module.module_name = "TESTCSTarget";
        dummy_module.module_id = "dummy_module";

        everest::config::ConfigurationParameter int_param;
        int_param.name = "int_param";
        int_param.value = 5;
        int_param.characteristics.datatype = everest::config::Datatype::Integer;
        int_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(int_param);

        everest::config::ConfigurationParameter rw_param;
        rw_param.name = "rw_param";
        rw_param.value = "initial_value";
        rw_param.characteristics.datatype = everest::config::Datatype::String;
        rw_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(rw_param);

        mock_configs["dummy_module"] = dummy_module;

        everest::config::SqliteConfigSlotManager slot_manager(db);

        everest::config::ConfigurationParameterIdentifier int_param_id{"dummy_module", "int_param", "!module"};
        everest::config::ConfigurationParameterIdentifier rw_param_id{"dummy_module", "rw_param", "!module"};
        ConfigParameterUpdate bad_update{int_param_id, "abc"};
        ConfigParameterUpdate good_update{rw_param_id, "new_value"};
        Origin origin{false, "manager"};

        std::optional<ConfigurationUpdate> captured_event;
        config_service.register_config_update_handler(
            [&captured_event](const ConfigurationUpdate& event) { captured_event = event; });

        SECTION("on the active slot") {
            auto storage = std::make_unique<everest::config::SqliteStorage>(db, 0);
            slot_manager.write_config_slot(0, "{}", std::nullopt, "Test Slot");
            storage->write_module_configs(mock_configs);
            config_service.mark_active_slot(0);
            config_service.reinitialize_from_db(true);

            auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT,
                                                               {bad_update, good_update}, origin);

            REQUIRE(result.status == SetConfigParameterStatus::Ok);
            REQUIRE(result.parameter_results.has_value());
            REQUIRE(result.parameter_results->size() == 2);
            // The malformed value is rejected with an informative reason and nothing is persisted;
            // the rest of the batch is still processed.
            CHECK(result.parameter_results->at(0).status == SetConfigParameterResultEnum::Rejected);
            CHECK_FALSE(result.parameter_results->at(0).status_info.empty());
            CHECK(result.parameter_results->at(1).status == SetConfigParameterResultEnum::WillApplyOnRestart);

            auto persisted_int = storage->get_configuration_parameter(int_param_id);
            REQUIRE(persisted_int.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<int>(persisted_int.configuration_parameter.value().value) == 5);
            auto persisted_str = storage->get_configuration_parameter(rw_param_id);
            REQUIRE(persisted_str.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<std::string>(persisted_str.configuration_parameter.value().value) == "new_value");

            // Only the valid update appears in the published event.
            REQUIRE(captured_event.has_value());
            REQUIRE(captured_event->updates.size() == 1);
            CHECK(captured_event->updates.front().identifier.configuration_parameter_name == "rw_param");
        }

        SECTION("on an inactive slot") {
            auto storage = std::make_unique<everest::config::SqliteStorage>(db, 1);
            slot_manager.write_config_slot(1, "{}", std::nullopt, "Inactive Slot");
            storage->write_module_configs(mock_configs);

            auto result = config_service.set_config_parameters(1, {bad_update, good_update}, origin);

            REQUIRE(result.status == SetConfigParameterStatus::Ok);
            REQUIRE(result.parameter_results.has_value());
            REQUIRE(result.parameter_results->size() == 2);
            CHECK(result.parameter_results->at(0).status == SetConfigParameterResultEnum::Rejected);
            CHECK_FALSE(result.parameter_results->at(0).status_info.empty());
            CHECK(result.parameter_results->at(1).status == SetConfigParameterResultEnum::WillApplyOnRestart);

            auto persisted_int = storage->get_configuration_parameter(int_param_id);
            REQUIRE(persisted_int.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<int>(persisted_int.configuration_parameter.value().value) == 5);
            auto persisted_str = storage->get_configuration_parameter(rw_param_id);
            REQUIRE(persisted_str.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<std::string>(persisted_str.configuration_parameter.value().value) == "new_value");

            REQUIRE(captured_event.has_value());
            CHECK(captured_event->slot_id == 1);
            REQUIRE(captured_event->updates.size() == 1);
            CHECK(captured_event->updates.front().identifier.configuration_parameter_name == "rw_param");
        }
    }

    SECTION("Set Parameters: values are validated against the manifest schema before persisting") {
        everest::config::ModuleConfigurations mock_configs;
        everest::config::ModuleConfig dummy_module;
        dummy_module.module_name = "TESTCSTarget";
        dummy_module.module_id = "dummy_module";

        everest::config::ConfigurationParameter enum_param;
        enum_param.name = "enum_param";
        enum_param.value = "one";
        enum_param.characteristics.datatype = everest::config::Datatype::String;
        enum_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(enum_param);

        everest::config::ConfigurationParameter bounded_param;
        bounded_param.name = "bounded_param";
        bounded_param.value = 5;
        bounded_param.characteristics.datatype = everest::config::Datatype::Integer;
        bounded_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(bounded_param);

        everest::config::ConfigurationParameter impl_bounded_param;
        impl_bounded_param.name = "impl_bounded_param";
        impl_bounded_param.value = 1.0;
        impl_bounded_param.characteristics.datatype = everest::config::Datatype::Decimal;
        impl_bounded_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["main"].push_back(impl_bounded_param);

        mock_configs["dummy_module"] = dummy_module;

        everest::config::SqliteConfigSlotManager slot_manager(db);

        const everest::config::ConfigurationParameterIdentifier enum_id{"dummy_module", "enum_param", "!module"};
        const everest::config::ConfigurationParameterIdentifier bounded_id{"dummy_module", "bounded_param", "!module"};
        const everest::config::ConfigurationParameterIdentifier impl_bounded_id{"dummy_module", "impl_bounded_param",
                                                                                "main"};
        const std::vector<ConfigParameterUpdate> updates{
            {enum_id, "four"},  {bounded_id, "11"}, {impl_bounded_id, "2.0"}, // outside the manifest schema
            {enum_id, "three"}, {bounded_id, "10"}, {impl_bounded_id, "0.5"}, // inside the manifest schema
            {bounded_id, "-1"},                                               // below the minimum
        };
        Origin origin{false, "manager"};

        const auto check_result = [&](const SetConfigParameterResult& result, everest::config::SqliteStorage& storage) {
            REQUIRE(result.status == SetConfigParameterStatus::Ok);
            REQUIRE(result.parameter_results.has_value());
            REQUIRE(result.parameter_results->size() == updates.size());
            for (const auto i : {0, 1, 2, 6}) {
                INFO("update " << i << ": " << updates.at(i).value);
                CHECK(result.parameter_results->at(i).status == SetConfigParameterResultEnum::Rejected);
                CHECK_FALSE(result.parameter_results->at(i).status_info.empty());
            }
            for (const auto i : {3, 4, 5}) {
                INFO("update " << i << ": " << updates.at(i).value << " - "
                               << result.parameter_results->at(i).status_info);
                CHECK(result.parameter_results->at(i).status == SetConfigParameterResultEnum::WillApplyOnRestart);
            }

            // Only the valid values were persisted.
            auto persisted_enum = storage.get_configuration_parameter(enum_id);
            REQUIRE(persisted_enum.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<std::string>(persisted_enum.configuration_parameter.value().value) == "three");
            auto persisted_bounded = storage.get_configuration_parameter(bounded_id);
            REQUIRE(persisted_bounded.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<int>(persisted_bounded.configuration_parameter.value().value) == 10);
            auto persisted_impl = storage.get_configuration_parameter(impl_bounded_id);
            REQUIRE(persisted_impl.status == everest::config::GetSetResponseStatus::OK);
            CHECK(std::get<double>(persisted_impl.configuration_parameter.value().value) == 0.5);
        };

        SECTION("on the active slot") {
            auto storage = std::make_unique<everest::config::SqliteStorage>(db, 0);
            slot_manager.write_config_slot(0, "{}", std::nullopt, "Test Slot");
            storage->write_module_configs(mock_configs);
            config_service.mark_active_slot(0);
            config_service.reinitialize_from_db(true);

            check_result(config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, updates, origin),
                         *storage);
        }

        SECTION("on an inactive slot") {
            auto storage = std::make_unique<everest::config::SqliteStorage>(db, 1);
            slot_manager.write_config_slot(1, "{}", std::nullopt, "Inactive Slot");
            storage->write_module_configs(mock_configs);

            check_result(config_service.set_config_parameters(1, updates, origin), *storage);
        }
    }

    SECTION("Set Parameters: WriteOnly handling and SetCallFailed") {
        everest::config::ModuleConfigurations mock_configs;
        everest::config::ModuleConfig test_module;
        test_module.module_name = "TESTCSTarget";
        test_module.module_id = "test_module";

        everest::config::ConfigurationParameter wo_param;
        wo_param.name = "wo_param";
        wo_param.value = "initial_value";
        wo_param.characteristics.datatype = everest::config::Datatype::String;
        wo_param.characteristics.mutability = everest::config::Mutability::WriteOnly;
        test_module.configuration_parameters["!module"].push_back(wo_param);

        everest::config::ConfigurationParameter rw_fail_param;
        rw_fail_param.name = "rw_fail_param";
        rw_fail_param.value = "initial_value";
        rw_fail_param.characteristics.datatype = everest::config::Datatype::String;
        rw_fail_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        test_module.configuration_parameters["!module"].push_back(rw_fail_param);

        mock_configs["test_module"] = test_module;

        auto storage = std::make_unique<everest::config::SqliteStorage>(db, 0);
        everest::config::SqliteConfigSlotManager slot_manager(db);
        slot_manager.write_config_slot(0, "{}", std::nullopt, "Test Slot");
        storage->write_module_configs(mock_configs);

        config_service.reinitialize_from_db(true);
        auto cfg = config_service.get_configuration(0);
        INFO(cfg.module_configurations.size());
        config_service.set_modules_running();

        config_service.register_set_runtime_parameter_handler(
            [](const everest::config::ConfigurationParameterIdentifier& id, const std::string&) {
                if (id.configuration_parameter_name == "wo_param") {
                    FAIL("WriteOnly parameters should not trigger the runtime callback");
                }
                return SetParameterResponse::SetCallFailed;
            });

        Origin origin{false, "manager"};
        ConfigParameterUpdate wo_update{{"test_module", "wo_param", "!module"}, "new"};
        ConfigParameterUpdate rw_update{{"test_module", "rw_fail_param", "!module"}, "new"};

        auto result =
            config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {wo_update, rw_update}, origin);
        REQUIRE(result.parameter_results.has_value());
        INFO(result.status_info);
        INFO(result.parameter_results->at(0).status_info);
        CHECK(result.parameter_results->at(0).status == SetConfigParameterResultEnum::WillApplyOnRestart);
        INFO(result.parameter_results->at(1).status_info);
        CHECK(result.parameter_results->at(1).status == SetConfigParameterResultEnum::WillApplyOnRestart);
    }

    SECTION("Update handlers may call back into the config service without deadlocking") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        auto lfy_result = config_service.load_from_yaml(valid_yaml, "Test", 0);
        INFO(lfy_result.error_message);
        REQUIRE(lfy_result.success);
        config_service.mark_active_slot(0);

        // Handlers run on the actor thread. Calling back into a public method used to deadlock:
        // the actor would wait on a queued task that only the actor itself could run.
        std::optional<int> slot_id_seen_by_config_handler;
        config_service.register_config_update_handler(
            [&](const ConfigurationUpdate&) { slot_id_seen_by_config_handler = config_service.get_active_slot_id(); });

        std::optional<std::size_t> slots_seen_by_slot_handler;
        config_service.register_active_slot_update_handler(
            [&](const ActiveSlotUpdate&) { slots_seen_by_slot_handler = config_service.list_all_slots().size(); });

        // Publishes an ActiveSlotUpdate -> slot handler re-enters via list_all_slots()
        config_service.reinitialize_from_db(true);
        REQUIRE(slots_seen_by_slot_handler.has_value());
        CHECK(slots_seen_by_slot_handler.value() == 1);

        // Publishes a ConfigurationUpdate -> config handler re-enters via get_active_slot_id()
        ConfigParameterUpdate update{{"dummy_module", "valid_config_entry", "!module"}, "new_value"};
        Origin origin{false, "manager"};
        auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);
        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(slot_id_seen_by_config_handler.has_value());
        CHECK(slot_id_seen_by_config_handler.value() == 0);
    }

    SECTION("Set Parameters: a persist failure rejects only that parameter, batch continues") {
        everest::config::ModuleConfigurations mock_configs;
        everest::config::ModuleConfig dummy_module;
        dummy_module.module_name = "TESTCSTarget";
        dummy_module.module_id = "dummy_module";

        // rw_param is the parameter whose persistence gets sabotaged below; int_param persists fine
        everest::config::ConfigurationParameter rw_param;
        rw_param.name = "rw_param";
        rw_param.value = "initial_value";
        rw_param.characteristics.datatype = everest::config::Datatype::String;
        rw_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(rw_param);

        everest::config::ConfigurationParameter int_param;
        int_param.name = "int_param";
        int_param.value = 5;
        int_param.characteristics.datatype = everest::config::Datatype::Integer;
        int_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        dummy_module.configuration_parameters["!module"].push_back(int_param);

        mock_configs["dummy_module"] = dummy_module;

        auto storage = std::make_unique<everest::config::SqliteStorage>(db, 0);
        everest::config::SqliteConfigSlotManager slot_manager(db);
        slot_manager.write_config_slot(0, "{}", std::nullopt, "Test Slot");
        storage->write_module_configs(mock_configs);

        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        std::optional<ConfigurationUpdate> captured_event;
        config_service.register_config_update_handler(
            [&captured_event](const ConfigurationUpdate& event) { captured_event = event; });

        // Selectively sabotage persisting rw_param: any attempt to write it to the CONFIGURATION
        // table fails with a status error (not an exception), while other parameters still persist.
        REQUIRE(db->execute_statement("CREATE TRIGGER sabotage_rw_param BEFORE INSERT ON CONFIGURATION "
                                      "WHEN NEW.PARAMETER_NAME = 'rw_param' "
                                      "BEGIN SELECT RAISE(ABORT, 'sabotaged'); END;"));

        everest::config::ConfigurationParameterIdentifier failing_id{"dummy_module", "rw_param", "!module"};
        everest::config::ConfigurationParameterIdentifier good_id{"dummy_module", "int_param", "!module"};
        ConfigParameterUpdate failing_update{failing_id, "new_value"};
        ConfigParameterUpdate good_update{good_id, "7"};
        Origin origin{false, "manager"};

        auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT,
                                                           {failing_update, good_update}, origin);

        REQUIRE(db->execute_statement("DROP TRIGGER sabotage_rw_param;"));

        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(result.parameter_results.has_value());
        REQUIRE(result.parameter_results->size() == 2);
        // The unpersistable parameter is rejected - it must not be reported as applying on
        // restart when the database does not actually hold the new value.
        CHECK(result.parameter_results->at(0).status == SetConfigParameterResultEnum::Rejected);
        CHECK(result.parameter_results->at(0).status_info == "Failed to persist change");
        // The rest of the batch is still processed
        CHECK(result.parameter_results->at(1).status == SetConfigParameterResultEnum::WillApplyOnRestart);

        // Database: old value for the failed parameter, new value for the good one
        auto persisted_failed = storage->get_configuration_parameter(failing_id);
        REQUIRE(persisted_failed.status == everest::config::GetSetResponseStatus::OK);
        CHECK(std::get<std::string>(persisted_failed.configuration_parameter.value().value) == "initial_value");
        auto persisted_good = storage->get_configuration_parameter(good_id);
        REQUIRE(persisted_good.status == everest::config::GetSetResponseStatus::OK);
        CHECK(std::get<int>(persisted_good.configuration_parameter.value().value) == 7);

        // Only the persisted update is published
        REQUIRE(captured_event.has_value());
        REQUIRE(captured_event->updates.size() == 1);
        CHECK(captured_event->updates.front().identifier.configuration_parameter_name == "int_param");
        CHECK(captured_event->updates.front().result == SetConfigParameterResultEnum::WillApplyOnRestart);
    }

    SECTION("Set Parameters: direct modification of an inactive slot") {
        everest::config::ModuleConfigurations mock_configs;
        everest::config::ModuleConfig inactive_module;
        inactive_module.module_name = "TESTCSTarget";
        inactive_module.module_id = "inactive_module";

        everest::config::ConfigurationParameter rw_param;
        rw_param.name = "rw_param";
        rw_param.value = "old_value";
        rw_param.characteristics.datatype = everest::config::Datatype::String;
        rw_param.characteristics.mutability = everest::config::Mutability::ReadWrite;
        inactive_module.configuration_parameters["!module"].push_back(rw_param);

        mock_configs["inactive_module"] = inactive_module;

        // 1. Write this configuration to an inactive slot (Slot 3)
        int target_slot = 3;
        auto storage = std::make_unique<everest::config::SqliteStorage>(db, target_slot);
        everest::config::SqliteConfigSlotManager slot_manager(db);
        slot_manager.write_config_slot(target_slot, "{}", std::nullopt, "Inactive Slot");
        storage->write_module_configs(mock_configs);

        // 2. Set the active slot to 0 and verify we are targeting a different slot
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_running();

        // 3. Update the parameter in the INACTIVE slot (Slot 3)
        everest::config::ConfigurationParameterIdentifier param_id{"inactive_module", "rw_param", "!module"};
        ConfigParameterUpdate update{param_id, "new_value"};
        Origin origin{false, "manager"};

        // Capture the published config update event to verify its contents
        std::optional<ConfigurationUpdate> captured_event;
        config_service.register_config_update_handler(
            [&captured_event](const ConfigurationUpdate& event) { captured_event = event; });

        auto result = config_service.set_config_parameters(target_slot, {update}, origin);

        // 4. Verify the result and database persistence
        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(result.parameter_results.has_value());
        CHECK(result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

        // The event must target the inactive slot and carry the originating identity
        REQUIRE(captured_event.has_value());
        CHECK(captured_event->slot_id == target_slot);
        CHECK(captured_event->origin.external == false);
        REQUIRE(captured_event->origin.module_id.has_value());
        CHECK(captured_event->origin.module_id.value() == "manager");
        REQUIRE(captured_event->updates.size() == 1);
        CHECK(captured_event->updates.front().identifier.module_id == "inactive_module");
        CHECK(captured_event->updates.front().value == "new_value");
        CHECK(captured_event->updates.front().result == SetConfigParameterResultEnum::WillApplyOnRestart);

        auto get_res = config_service.get_config_parameters(target_slot, {param_id});
        REQUIRE(get_res.status == GetConfigurationStatus::Success);
        REQUIRE(get_res.parameters.size() == 1);
        REQUIRE(get_res.parameters[0].has_value());
        CHECK(std::get<std::string>(get_res.parameters[0]->value) == "new_value");
    }

    SECTION("Edge Cases: set_config_parameters with non-existent parameter") {
        everest::config::ModuleConfigurations mock_configs;
        everest::config::ModuleConfig dummy_module;
        dummy_module.module_name = "TESTCSTarget";
        dummy_module.module_id = "dummy_module";
        mock_configs["dummy_module"] = dummy_module;

        auto storage = std::make_unique<everest::config::SqliteStorage>(db, 0);
        everest::config::SqliteConfigSlotManager slot_manager(db);
        slot_manager.write_config_slot(0, "{}", std::nullopt, "Test Slot");
        storage->write_module_configs(mock_configs);

        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_running();

        bool config_event_fired = false;
        config_service.register_config_update_handler(
            [&config_event_fired](const ConfigurationUpdate&) { config_event_fired = true; });

        everest::config::ConfigurationParameterIdentifier unknown_id{"dummy_module", "ghost_param", "!module"};
        ConfigParameterUpdate update{unknown_id, "ghost_value"};
        Origin origin{false, "manager"};

        // 1. Target the active slot
        auto active_result =
            config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);

        REQUIRE(active_result.status == SetConfigParameterStatus::Ok);
        REQUIRE(active_result.parameter_results.has_value());
        CHECK(active_result.parameter_results->front().status == SetConfigParameterResultEnum::DoesNotExist);
        CHECK(active_result.parameter_results->front().status_info ==
              "Unknown parameter: ghost_param in module: dummy_module");

        // 2. Target an inactive slot directly
        int target_slot = 4;
        auto storage_inactive = std::make_unique<everest::config::SqliteStorage>(db, target_slot);
        slot_manager.write_config_slot(target_slot, "{}", std::nullopt, "Inactive Test Slot");
        storage_inactive->write_module_configs(mock_configs);

        auto inactive_result = config_service.set_config_parameters(target_slot, {update}, origin);
        REQUIRE(inactive_result.status == SetConfigParameterStatus::Ok);
        REQUIRE(inactive_result.parameter_results.has_value());
        CHECK(inactive_result.parameter_results->front().status == SetConfigParameterResultEnum::DoesNotExist);
        CHECK(inactive_result.parameter_results->front().status_info ==
              "Unknown parameter: ghost_param in module: dummy_module");
        // With no effective updates, publish_config_update() must not be called
        CHECK_FALSE(config_event_fired);
    }
}

TEST_CASE("ConfigServiceCore Concurrency Tests", "[config_service_core][concurrency]") {
    auto db = setup_in_memory_db();
    auto parse_settings = setup_parse_settings();

    // Instantiate with spawn_threads = true (the default) to enable concurrency features
    ConfigServiceCore config_service(parse_settings, db);

    SECTION("Concurrent calls to public API serialize safely via Actor Model") {
        std::string yaml_v1 = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        auto res_v1 = config_service.load_from_yaml(yaml_v1, "Version 1", 0);
        REQUIRE(res_v1.success == true);

        const int num_threads = 20;
        std::vector<std::thread> threads;

        for (int i = 0; i < num_threads; ++i) {
            threads.emplace_back([&config_service, i]() {
                // Interleave reads and writes to ensure actor model handles it safely
                (void)config_service.get_configuration(0);
                (void)config_service.list_all_slots();

                if (i % 2 == 0) {
                    config_service.set_description(0, "Updated Description " + std::to_string(i));
                } else {
                    (void)config_service.get_active_module_configurations();
                }
            });
        }

        for (auto& t : threads) {
            t.join();
        }

        SUCCEED("Concurrent reads and actor tasks completed without data races");
    }

    SECTION("Actor strictly serializes overlapping mutating calls") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        config_service.load_from_yaml(valid_yaml, "Test", 0);
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);
        config_service.set_modules_running();

        // Event-based coordination instead of wall-clock guesses: the callback signals when the
        // actor thread is provably inside it, and blocks until the test releases it. No Catch2
        // assertions in the callback - it runs on the actor thread.
        std::promise<void> callback_entered;
        auto entered = callback_entered.get_future();
        std::promise<void> release;
        auto release_future = release.get_future().share();

        config_service.register_set_runtime_parameter_handler(
            [&callback_entered, release_future](const everest::config::ConfigurationParameterIdentifier&,
                                                const std::string&) {
                callback_entered.set_value();
                // Defensive timeout so a failing test run cannot deadlock the whole suite.
                release_future.wait_for(std::chrono::seconds(10));
                return SetParameterResponse::ModuleReplied_Applied;
            });

        auto slow_call = std::async(std::launch::async, [&]() {
            everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_config_entry", "!module"};
            ConfigParameterUpdate update{param_id, "slow_val"};
            Origin origin{false, "manager"};
            config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);
        });

        // Deterministic happens-before: after this the actor thread is inside the slow callback.
        const bool actor_is_busy = entered.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        if (not actor_is_busy) {
            release.set_value(); // unblock whatever can still be unblocked before failing
        }
        REQUIRE(actor_is_busy);

        // This call MUST queue behind the slow set_config_parameters call.
        auto blocked_call = std::async(std::launch::async, [&]() { config_service.set_modules_stopped(); });

        // A correctly serializing actor CANNOT complete this call regardless of machine speed,
        // because completion requires our release below - so this check cannot flake on loaded
        // CI. A broken actor (bypassing the queue) completes the no-op state flip immediately.
        CHECK(blocked_call.wait_for(std::chrono::milliseconds(200)) == std::future_status::timeout);

        release.set_value();
        slow_call.get();
        blocked_call.get();
    }

    SECTION("Copy-on-Write (RCU) read safety during rapid writes") {
        std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";
        config_service.load_from_yaml(valid_yaml, "Test", 0);
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        std::atomic<bool> stop_readers{false};
        std::atomic<int> read_count{0};

        auto reader_fn = [&]() {
            while (!stop_readers) {
                // Atomically pull the config. Keep it alive in the shared_ptr while inspecting it.
                auto ptr = config_service.get_active_module_configurations();
                if (ptr && ptr->count("dummy_module") > 0) {
                    read_count++;
                }
            }
        };

        std::thread r1(reader_fn);
        std::thread r2(reader_fn);

        // Perform rapid writes to force multiple pointer allocations and swaps
        for (int i = 0; i < 50; ++i) {
            config_service.set_description(0, "Rapid Description " + std::to_string(i));
        }

        stop_readers = true;
        r1.join();
        r2.join();

        CHECK(read_count > 0);
        SUCCEED("Readers successfully traversed swapped pointers without crashing");
    }
}

TEST_CASE("ConfigServiceCore constructor propagates DB errors instead of aborting", "[config_service_core]") {
    auto db = setup_in_memory_db();
    auto parse_settings = setup_parse_settings();

    // Sabotage the schema so that the initial reload the constructor posts to the actor thread
    // throws (slot_manager_.exists() fails to prepare its statement). The constructor must stop
    // and join the worker thread and rethrow; before that fix, stack unwinding destroyed a
    // joinable std::thread and aborted the whole process via std::terminate.
    REQUIRE(db->execute_statement("DROP TABLE CONFIG_META;"));

    CHECK_THROWS(ConfigServiceCore(parse_settings, db));
}

TEST_CASE("ConfigServiceCore persistence mirror", "[config_service_core]") {
    namespace fs = std::filesystem;
    auto db = setup_in_memory_db();
    auto parse_settings = setup_parse_settings();

    const std::string valid_yaml = R"(
active_modules:
  dummy_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
)";

    const everest::config::ConfigurationParameterIdentifier param_id{"dummy_module", "valid_config_entry", "!module"};
    const ConfigParameterUpdate update{param_id, "persisted value"};
    const Origin origin{true, std::nullopt};

    SECTION("Active-slot writes are mirrored to the user-config YAML") {
        const auto user_config_dir = Everest::tests::get_bin_dir() / "mirror_test_user_config";
        fs::remove_all(user_config_dir);
        fs::create_directories(user_config_dir);
        const auto user_config_path = user_config_dir / "config.yaml";

        ConfigServiceCore config_service(parse_settings, db,
                                         std::make_unique<everest::config::UserConfigStorage>(user_config_path));

        auto lfy_result = config_service.load_from_yaml(valid_yaml, "Mirror test", std::nullopt);
        INFO(lfy_result.error_message);
        REQUIRE(lfy_result.success == true);
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);
        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(result.parameter_results.has_value());
        INFO(result.parameter_results->front().status_info);
        // The API answer is unchanged by the mirror: the user-config is merged back into the
        // config on the next start, so the value applies on restart.
        CHECK(result.parameter_results->front().status == SetConfigParameterResultEnum::WillApplyOnRestart);

        REQUIRE(fs::exists(user_config_path));
        const auto user_config = Everest::load_yaml(user_config_path);
        CHECK(user_config.at("active_modules").at("dummy_module").at("config_module").at("valid_config_entry") ==
              "persisted value");
    }

    SECTION("A failed mirror write rejects the update") {
        // A user-config path whose parent hierarchy cannot be created makes the mirror write fail.
        const auto unwritable_path = fs::path("/proc/everest-mirror-test/user-config/config.yaml");
        ConfigServiceCore config_service(parse_settings, db,
                                         std::make_unique<everest::config::UserConfigStorage>(unwritable_path));

        auto lfy_result = config_service.load_from_yaml(valid_yaml, "Mirror failure test", std::nullopt);
        INFO(lfy_result.error_message);
        REQUIRE(lfy_result.success == true);
        config_service.mark_active_slot(0);
        config_service.reinitialize_from_db(true);

        auto result = config_service.set_config_parameters(ConfigServiceInterface::ACTIVE_SLOT, {update}, origin);
        REQUIRE(result.status == SetConfigParameterStatus::Ok);
        REQUIRE(result.parameter_results.has_value());
        CHECK(result.parameter_results->front().status == SetConfigParameterResultEnum::Rejected);
        CHECK(result.parameter_results->front().status_info == "Failed to persist change to user-config");
    }
}

TEST_CASE("ConfigServiceCore persists manifest default changes", "[config_service_core]") {
    using everest::config::ConfigurationSource;
    using everest::config::Datatype;

    auto db = setup_in_memory_db();
    auto parse_settings = setup_parse_settings();
    ConfigServiceCore config_service(parse_settings, db);

    const std::string yaml = R"(
active_modules:
  cs_target:
    module: TESTCSTarget
  valid_module:
    module: TESTValidManifest
    config_module:
      valid_config_entry: "hello there"
    config_implementation:
      main:
        valid_config_entry: "hello there"
  no_default:
    module: TESTCSNoDefault
    config_module:
      decimal_param: 5.5
)";
    const auto result = config_service.load_from_yaml(yaml, "Manifest defaults", 0);
    INFO(result.error_message);
    REQUIRE(result.success);
    config_service.reinitialize_from_db(true);

    const auto stored = [&db](const std::string& module_id, const std::string& name,
                              const std::string& impl_id = "!module") {
        everest::config::SqliteStorage storage(db, 0);
        const auto response = storage.get_configuration_parameter({module_id, name, impl_id});
        REQUIRE(response.configuration_parameter.has_value());
        return response.configuration_parameter.value();
    };
    const auto in_memory = [&config_service](const std::string& module_id, const std::string& name,
                                             const std::string& impl_id = "!module") {
        const auto configs = config_service.get_active_module_configurations();
        REQUIRE(configs != nullptr);
        const auto& params = configs->at(module_id).configuration_parameters.at(impl_id);
        const auto it =
            std::find_if(params.begin(), params.end(), [&name](const auto& param) { return param.name == name; });
        REQUIRE(it != params.end());
        return *it;
    };
    // Simulates a database written against an older manifest, then loads the slot again
    const auto tamper_and_reload = [&db, &config_service](const std::string& sql) {
        REQUIRE(db->execute_statement(sql));
        config_service.reinitialize_from_db(true);
    };
    const auto where = [](const std::string& module_id, const std::string& name) {
        return " WHERE CONFIG_ID = 0 AND MODULE_ID = '" + module_id + "' AND PARAMETER_NAME = '" + name + "';";
    };

    REQUIRE(stored("cs_target", "int_param").source == ConfigurationSource::Default);
    REQUIRE(stored("valid_module", "valid_config_entry").source == ConfigurationSource::User);

    SECTION("A stale default value is replaced by the manifest default") {
        tamper_and_reload("UPDATE CONFIGURATION SET VALUE = '7', SOURCE = 'default'" + where("cs_target", "int_param"));
        for (const auto& param : {stored("cs_target", "int_param"), in_memory("cs_target", "int_param")}) {
            CHECK(std::get<int>(param.value) == 0);
            CHECK(param.source == ConfigurationSource::Default);
        }

        // A second load finds nothing to change
        config_service.reinitialize_from_db(true);
        const auto param = stored("cs_target", "int_param");
        CHECK(std::get<int>(param.value) == 0);
        CHECK(param.source == ConfigurationSource::Default);
    }

    SECTION("A user value is never changed") {
        tamper_and_reload("UPDATE CONFIGURATION SET VALUE = '7', SOURCE = 'user'" + where("cs_target", "int_param"));
        for (const auto& param : {stored("cs_target", "int_param"), in_memory("cs_target", "int_param")}) {
            CHECK(std::get<int>(param.value) == 7);
            CHECK(param.source == ConfigurationSource::User);
        }
    }

    SECTION("A default value of a changed datatype is replaced by the new default") {
        tamper_and_reload("UPDATE CONFIGURATION SET VALUE = 'stale', SOURCE = 'default', DATATYPE_ID = " +
                          std::to_string(static_cast<int>(Datatype::String)) + where("cs_target", "int_param"));
        for (const auto& param : {stored("cs_target", "int_param"), in_memory("cs_target", "int_param")}) {
            CHECK(param.characteristics.datatype == Datatype::Integer);
            CHECK(std::get<int>(param.value) == 0);
            CHECK(param.source == ConfigurationSource::Default);
        }
    }

    SECTION("A default value whose manifest default vanished is kept as user value") {
        tamper_and_reload("UPDATE CONFIGURATION SET SOURCE = 'default'" + where("valid_module", "valid_config_entry"));
        for (const auto& param :
             {stored("valid_module", "valid_config_entry"), in_memory("valid_module", "valid_config_entry")}) {
            CHECK(std::get<std::string>(param.value) == "hello there");
            CHECK(param.source == ConfigurationSource::User);
        }
    }

    SECTION("An integer default value without manifest default is widened to decimal and kept as user value") {
        tamper_and_reload("UPDATE CONFIGURATION SET VALUE = '5', SOURCE = 'default', DATATYPE_ID = " +
                          std::to_string(static_cast<int>(Datatype::Integer)) + where("no_default", "decimal_param"));
        for (const auto& param : {stored("no_default", "decimal_param"), in_memory("no_default", "decimal_param")}) {
            CHECK(param.characteristics.datatype == Datatype::Decimal);
            CHECK(std::get<double>(param.value) == 5.0);
            CHECK(param.source == ConfigurationSource::User);
        }
    }

    SECTION("A parameter newly defined with a default is added to the slot") {
        tamper_and_reload("DELETE FROM CONFIGURATION" + where("cs_target", "rw_param"));
        const auto param = stored("cs_target", "rw_param");
        CHECK(std::get<std::string>(param.value) == "default_value");
        CHECK(param.source == ConfigurationSource::Default);
    }

    SECTION("Values stored without origin") {
        // Simulates a database written by a release that did not record the origin
        const auto bounded_to = [&where](const std::string& value) {
            return "UPDATE CONFIGURATION SET VALUE = '" + value + "'" + where("cs_target", "bounded_param");
        };
        const auto check_bounded = [&](int value, ConfigurationSource source) {
            for (const auto& param : {stored("cs_target", "bounded_param"), in_memory("cs_target", "bounded_param")}) {
                CHECK(std::get<int>(param.value) == value);
                CHECK(param.source == source);
            }
        };

        SECTION("A value outside the range of the manifest is replaced by the manifest default") {
            REQUIRE(db->execute_statement(bounded_to("550")));
            tamper_and_reload("UPDATE CONFIGURATION SET SOURCE = NULL WHERE CONFIG_ID = 0;");
            check_bounded(5, ConfigurationSource::Default);
        }
        SECTION("A valid value that differs from the manifest default is kept as user value") {
            REQUIRE(db->execute_statement(bounded_to("7")));
            tamper_and_reload("UPDATE CONFIGURATION SET SOURCE = NULL WHERE CONFIG_ID = 0;");
            check_bounded(7, ConfigurationSource::User);

            // The origin is settled: the value no longer falls back once it is out of range
            tamper_and_reload(bounded_to("550"));
            CHECK(std::get<int>(stored("cs_target", "bounded_param").value) == 550);
            CHECK(std::get<int>(in_memory("cs_target", "bounded_param").value) == 7);
        }
        SECTION("Every value gets an origin") {
            tamper_and_reload("UPDATE CONFIGURATION SET SOURCE = NULL WHERE CONFIG_ID = 0;");
            check_bounded(5, ConfigurationSource::Default);
            CHECK(stored("valid_module", "valid_config_entry").source == ConfigurationSource::User);
            CHECK(stored("no_default", "decimal_param").source == ConfigurationSource::User);
            CHECK(stored("cs_target", "impl_bounded_param", "main").source == ConfigurationSource::Default);
        }
    }

    SECTION("Parameters of an implementation without stored parameters are added to the slot") {
        tamper_and_reload("DELETE FROM CONFIGURATION WHERE CONFIG_ID = 0 AND MODULE_ID = 'cs_target' AND "
                          "MODULE_IMPLEMENTATION_ID = 'main';");
        const auto param = stored("cs_target", "impl_bounded_param", "main");
        CHECK(std::get<double>(param.value) == 1.0);
        CHECK(param.source == ConfigurationSource::Default);
    }
}

namespace {
ModuleDefinition make_module(const std::string& module_id, const std::string& module_name) {
    ModuleDefinition module;
    module.module_id = module_id;
    module.module_name = module_name;
    return module;
}

// TESTModuleA has a mandatory module parameter, a mandatory implementation parameter and a mandatory requirement
ModuleDefinition make_consumer(const std::string& provider_id = "provider") {
    auto consumer = make_module("consumer", "TESTModuleA");
    consumer.connections = {{"req1", {{provider_id, "impl1"}}}};
    consumer.module_parameters = {{"valid_module_config_entry", "hello"}};
    consumer.implementation_parameters = {{"main", {{"valid_impl_config_entry", "7"}}}};
    return consumer;
}
} // namespace

TEST_CASE("ConfigServiceCore module manifests", "[config_service_core]") {
    auto db = setup_in_memory_db();
    ConfigServiceCore config_service(setup_parse_settings(), db);

    const auto manifests = config_service.get_module_manifests();

    CHECK(manifests.contains("TESTCSTarget"));
    CHECK(manifests.contains("TESTValidManifest"));
    CHECK(manifests.contains("TESTModuleA"));
    CHECK_FALSE(manifests.contains("TESTBrokenManifest1"));
    CHECK(manifests.at("TESTCSTarget").at("config").at("bounded_param").at("maximum") == 10);
    CHECK(manifests.at("TESTModuleA").at("requires").at("req1").at("interface") == "test_interface_cmd_var");
}

TEST_CASE("ConfigServiceCore load_from_modules", "[config_service_core]") {
    auto db = setup_in_memory_db();
    ConfigServiceCore config_service(setup_parse_settings(), db);

    // Make slot 0 the active configuration, so that added slots are inactive ones
    REQUIRE(config_service
                .load_from_yaml("active_modules:\n  base_module:\n    module: TESTModuleB\n", "Slot 0", std::nullopt)
                .success);
    REQUIRE(config_service.list_all_slots().size() == 1);

    std::vector<ActiveSlotUpdate> slot_events;
    config_service.register_active_slot_update_handler(
        [&slot_events](const ActiveSlotUpdate& update) { slot_events.push_back(update); });

    const auto expect_rejected = [&config_service](const std::vector<ModuleDefinition>& modules,
                                                   const std::string& expected_reason) {
        const auto result = config_service.load_from_modules(modules, std::nullopt, std::nullopt);
        INFO(result.error_message);
        CHECK_FALSE(result.success);
        CHECK_FALSE(result.slot_id.has_value());
        CHECK_THAT(result.error_message, Catch::Matchers::ContainsSubstring(expected_reason));
        CHECK(config_service.list_all_slots().size() == 1);
    };

    SECTION("a valid configuration is stored in a new slot") {
        auto consumer = make_consumer();
        consumer.mapping.module = Mapping{1};
        consumer.mapping.implementations["main"] = Mapping{1, 2};
        everest::config::ConfigAccess access;
        access.allow_global_read = true;
        access.modules["provider"] = {true, false, false};
        consumer.access.config = access;

        const auto result = config_service.load_from_modules({make_module("provider", "TESTModuleB"), consumer},
                                                             "Structured", std::nullopt);
        INFO(result.error_message);
        REQUIRE(result.success);
        REQUIRE(result.slot_id == 1);

        const auto slots = config_service.list_all_slots();
        REQUIRE(slots.size() == 2);
        CHECK(slots.at(1).description == "Structured");

        // Neither the active slot nor the slot to boot next changes
        CHECK(slot_events.empty());
        CHECK(config_service.get_active_slot_id() == 0);
        CHECK(config_service.get_next_boot_slot_id() == 0);

        const auto stored = config_service.get_configuration(1);
        REQUIRE(stored.status == GetConfigurationStatus::Success);
        REQUIRE(stored.module_configurations.size() == 2);
        CHECK(stored.module_configurations.at("provider").module_name == "TESTModuleB");

        const auto& stored_consumer = stored.module_configurations.at("consumer");
        REQUIRE(stored_consumer.connections.at("req1").size() == 1);
        CHECK(stored_consumer.connections.at("req1").front().module_id == "provider");
        CHECK(stored_consumer.connections.at("req1").front().implementation_id == "impl1");

        const auto& module_parameters = stored_consumer.configuration_parameters.at("!module");
        REQUIRE(module_parameters.size() == 1);
        CHECK(module_parameters.front().value == everest::config::ConfigEntry{std::string{"hello"}});
        const auto& implementation_parameters = stored_consumer.configuration_parameters.at("main");
        REQUIRE(implementation_parameters.size() == 1);
        CHECK(implementation_parameters.front().value == everest::config::ConfigEntry{7});
        CHECK(implementation_parameters.front().characteristics.datatype == everest::config::Datatype::Integer);

        REQUIRE(stored_consumer.mapping.module.has_value());
        CHECK(stored_consumer.mapping.module->evse == 1);
        REQUIRE(stored_consumer.mapping.implementations.at("main").has_value());
        CHECK(stored_consumer.mapping.implementations.at("main")->connector == 2);

        REQUIRE(stored_consumer.access.config.has_value());
        CHECK(stored_consumer.access.config->allow_global_read);
        CHECK(stored_consumer.access.config->modules.at("provider").allow_read);
        CHECK_FALSE(stored_consumer.access.config->modules.at("provider").allow_write);
    }

    SECTION("parameters that are not given get their default, every datatype is converted") {
        auto target = make_module("target", "TESTCSTarget");
        target.module_parameters = {{"int_param", "-3"}, {"enum_param", "two"}};
        target.implementation_parameters = {{"main", {{"impl_bounded_param", "1.25"}}}};
        auto valid = make_module("valid", "TESTValidManifest");
        valid.module_parameters = {{"valid_config_entry", "text"}, {"valid_bool_config_entry", "false"}};
        valid.implementation_parameters = {{"main", {{"valid_config_entry", "text"}}}};

        const auto result = config_service.load_from_modules({target, valid}, std::nullopt, std::nullopt);
        INFO(result.error_message);
        REQUIRE(result.success);

        const auto stored = config_service.get_configuration(result.slot_id.value());
        const auto value_of = [&stored](const std::string& module_id, const std::string& implementation_id,
                                        const std::string& name) {
            for (const auto& parameter :
                 stored.module_configurations.at(module_id).configuration_parameters.at(implementation_id)) {
                if (parameter.name == name) {
                    return parameter.value;
                }
            }
            FAIL("parameter " << name << " is not stored");
            return everest::config::ConfigEntry{};
        };
        CHECK(value_of("target", "!module", "int_param") == everest::config::ConfigEntry{-3});
        CHECK(value_of("target", "!module", "enum_param") == everest::config::ConfigEntry{std::string{"two"}});
        CHECK(value_of("target", "!module", "rw_param") == everest::config::ConfigEntry{std::string{"default_value"}});
        CHECK(value_of("target", "main", "impl_bounded_param") == everest::config::ConfigEntry{1.25});
        CHECK(value_of("valid", "!module", "valid_bool_config_entry") == everest::config::ConfigEntry{false});
    }

    SECTION("a decimal is accepted in every notation of a finite number") {
        const auto [value, expected] = GENERATE(
            table<std::string, double>({{"5", 5.0}, {"-0.5", -0.5}, {".5", 0.5}, {"1e+2", 100.0}, {"2.5E-1", 0.25}}));
        auto no_default = make_module("no_default", "TESTCSNoDefault");
        no_default.module_parameters = {{"decimal_param", value}};

        const auto result = config_service.load_from_modules({no_default}, std::nullopt, std::nullopt);
        INFO(result.error_message);
        REQUIRE(result.success);

        const auto stored = config_service.get_configuration(result.slot_id.value());
        const auto& parameters = stored.module_configurations.at("no_default").configuration_parameters.at("!module");
        REQUIRE(parameters.size() == 1);
        CHECK(parameters.front().value == everest::config::ConfigEntry{expected});
    }

    SECTION("a configuration loaded into an existing slot replaces it") {
        REQUIRE(
            config_service.load_from_modules({make_module("first", "TESTModuleB")}, "First", std::nullopt).slot_id ==
            1);

        const auto result = config_service.load_from_modules({make_module("second", "TESTModuleB")}, "Second", 1);
        INFO(result.error_message);
        REQUIRE(result.success);
        CHECK(result.slot_id == 1);

        const auto slots = config_service.list_all_slots();
        REQUIRE(slots.size() == 2);
        CHECK(slots.at(1).description == "Second");
        const auto stored = config_service.get_configuration(1);
        REQUIRE(stored.module_configurations.size() == 1);
        CHECK(stored.module_configurations.count("second") == 1);
        CHECK(slot_events.empty());
    }

    SECTION("a slot id that does not exist creates that slot") {
        const auto result = config_service.load_from_modules({make_module("provider", "TESTModuleB")}, "Chosen", 5);
        INFO(result.error_message);
        REQUIRE(result.success);
        CHECK(result.slot_id == 5);
        CHECK(config_service.get_configuration(5).status == GetConfigurationStatus::Success);
        CHECK(config_service.list_all_slots().size() == 2);
    }

    SECTION("an invalid configuration leaves the existing slot untouched") {
        const auto result = config_service.load_from_modules({make_module("ghost", "TESTNoSuchModule")}, "Broken", 0);
        CHECK_FALSE(result.success);
        const auto slots = config_service.list_all_slots();
        REQUIRE(slots.size() == 1);
        CHECK(slots.front().description == "Slot 0");
        CHECK(config_service.get_configuration(0).module_configurations.count("base_module") == 1);
    }

    SECTION("the active slot is replaced only while the modules are down") {
        const std::vector<ModuleDefinition> modules{make_module("replacement", "TESTModuleB")};

        config_service.set_modules_starting();
        const auto rejected = config_service.load_from_modules(modules, "Active", 0);
        CHECK_FALSE(rejected.success);
        CHECK(config_service.get_active_module_configurations()->count("base_module") == 1);

        config_service.set_modules_stopped();
        const auto accepted = config_service.load_from_modules(modules, "Active", 0);
        INFO(accepted.error_message);
        REQUIRE(accepted.success);
        CHECK(accepted.slot_id == 0);
        CHECK(config_service.get_active_module_configurations()->count("replacement") == 1);
    }

    SECTION("modules that require each other are accepted together") {
        auto cycle_a = make_module("cycle_a", "TESTCycleA");
        cycle_a.connections = {{"peer", {{"cycle_b", "main"}}}};
        auto cycle_b = make_module("cycle_b", "TESTCycleB");
        cycle_b.connections = {{"peer", {{"cycle_a", "main"}}}};

        const auto result = config_service.load_from_modules({cycle_a, cycle_b}, std::nullopt, std::nullopt);
        INFO(result.error_message);
        CHECK(result.success);
    }

    SECTION("an invalid configuration is rejected and no slot is created") {
        const auto provider = make_module("provider", "TESTModuleB");

        SECTION("module that is not installed") {
            expect_rejected({make_module("ghost", "TESTNoSuchModule")}, "Unknown module 'TESTNoSuchModule'");
        }
        SECTION("module name that is a path") {
            expect_rejected({make_module("ghost", "../modules/TESTModuleB")}, "Unknown module");
        }
        SECTION("module with a broken manifest") {
            expect_rejected({make_module("broken", "TESTBrokenManifest1")}, "Unknown module");
        }
        SECTION("module id that is not a valid identifier") {
            expect_rejected({make_module("not a valid id", "TESTModuleB")}, "Validation failed");
        }
        SECTION("module id used twice") {
            expect_rejected({provider, provider}, "Duplicate module id 'provider'");
        }
        SECTION("unknown module parameter") {
            auto consumer = make_consumer();
            consumer.module_parameters.push_back({"no_such_parameter", "1"});
            expect_rejected({provider, consumer}, "Unknown parameter 'no_such_parameter'");
        }
        SECTION("parameter given twice") {
            auto consumer = make_consumer();
            consumer.module_parameters.push_back({"valid_module_config_entry", "again"});
            expect_rejected({provider, consumer}, "Duplicate parameter 'valid_module_config_entry'");
        }
        SECTION("parameters of an implementation the module does not provide") {
            auto consumer = make_consumer();
            consumer.implementation_parameters.push_back({"no_such_implementation", {}});
            expect_rejected({provider, consumer}, "Unknown implementation 'no_such_implementation'");
        }
        SECTION("mapping of an implementation the module does not provide") {
            auto consumer = make_consumer();
            consumer.mapping.implementations["no_such_implementation"] = Mapping{1};
            expect_rejected({provider, consumer}, "Unknown implementation 'no_such_implementation'");
        }
        SECTION("value that is not of the datatype of its parameter") {
            auto consumer = make_consumer();
            const auto value = GENERATE(as<std::string>{}, "7abc", "", "7.5", " 7");
            consumer.implementation_parameters = {{"main", {{"valid_impl_config_entry", value}}}};
            expect_rejected({provider, consumer}, "is not a valid integer");
        }
        SECTION("value that is not a finite decimal number in plain notation") {
            auto no_default = make_module("no_default", "TESTCSNoDefault");
            const auto value =
                GENERATE(as<std::string>{}, "nan", "-nan", "inf", "-inf", "1e999", "0x10", " 5", "+5", "5,5", "5 ", "");
            no_default.module_parameters = {{"decimal_param", value}};
            expect_rejected({no_default}, "is not a valid number");
        }
        SECTION("boolean that is neither true nor false") {
            auto valid = make_module("valid", "TESTValidManifest");
            valid.module_parameters = {{"valid_config_entry", "text"}, {"valid_bool_config_entry", "1"}};
            valid.implementation_parameters = {{"main", {{"valid_config_entry", "text"}}}};
            expect_rejected({valid}, "is not a valid bool");
        }
        SECTION("value that the manifest forbids") {
            auto target = make_module("target", "TESTCSTarget");
            target.module_parameters = {{"bounded_param", "11"}};
            expect_rejected({target}, "bounded_param");
        }
        SECTION("missing mandatory parameter") {
            auto consumer = make_consumer();
            consumer.module_parameters.clear();
            expect_rejected({provider, consumer}, "valid_module_config_entry");
        }
        SECTION("missing mandatory connection") {
            auto consumer = make_consumer();
            consumer.connections.clear();
            expect_rejected({provider, consumer}, "req1");
        }
        SECTION("requirement given twice") {
            auto consumer = make_consumer();
            consumer.connections.push_back({"req1", {{"provider", "impl1"}}});
            expect_rejected({provider, consumer}, "Duplicate requirement 'req1'");
        }
        SECTION("connection to a module that is not part of the configuration") {
            expect_rejected({make_consumer("absent_provider")}, "absent_provider");
        }
        SECTION("connection to an implementation of the wrong interface") {
            auto consumer = make_consumer("target");
            consumer.connections = {{"req1", {{"target", "main"}}}};
            expect_rejected({make_module("target", "TESTCSTarget"), consumer}, "Validation failed");
        }

        CHECK(slot_events.empty());
    }
}

TEST_CASE("ConfigServiceCore load_from_modules into an empty database", "[config_service_core]") {
    auto db = setup_in_memory_db();
    ConfigServiceCore config_service(setup_parse_settings(), db);
    REQUIRE(config_service.list_all_slots().empty());

    // The first slot of an empty database is the active one: it is loaded right away while the modules are down
    const auto result =
        config_service.load_from_modules({make_module("provider", "TESTModuleB")}, std::nullopt, std::nullopt);
    INFO(result.error_message);
    REQUIRE(result.success);
    CHECK(result.slot_id == config_service.get_active_slot_id());
    CHECK(config_service.get_active_module_configurations()->count("provider") == 1);
}
