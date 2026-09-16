// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <algorithm>
#include <fstream>

#include <catch2/catch_all.hpp>

#include <framework/runtime.hpp>
#include <tests/helpers.hpp>
#include <utils/config.hpp>
#include <utils/config/slot_manager.hpp>

namespace fs = std::filesystem;

SCENARIO("Check ManagerSettings Constructor", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    GIVEN("An invalid prefix, but a valid config file") {
        THEN("It should throw BootException") {
            CHECK_THROWS_AS(
                Everest::ManagerSettings(bin_dir + "non-valid-prefix/", bin_dir + "valid_config/config.yaml"),
                Everest::BootException);
        }
    }
    GIVEN("A valid prefix, but a non existing config file") {
        THEN("It should throw BootException about the user provided path (not the short-form lookup)") {
            CHECK_THROWS_AS(Everest::ManagerSettings(bin_dir + "valid_config/", bin_dir + "non-existing-config.yaml"),
                            Everest::BootException);
            CHECK_THROWS_WITH(Everest::ManagerSettings(bin_dir + "valid_config/", bin_dir + "non-existing-config.yaml"),
                              Catch::Matchers::ContainsSubstring("User provided config"));
        }
    }
    GIVEN("A valid prefix and a valid config file") {
        THEN("It should not throw") {
            CHECK_NOTHROW(Everest::ManagerSettings(bin_dir + "valid_config/", bin_dir + "valid_config/config.yaml"));
        }
    }
    GIVEN("A valid config file that sets deprecated settings") {
        THEN("They are accepted, reported as deprecated and their values are ignored") {
            const auto ms = Everest::ManagerSettings(bin_dir + "valid_config/", bin_dir + "valid_config/config.yaml");
            CHECK(ms.deprecated_settings ==
                  std::vector<std::string>{"www_dir", "controller_port", "controller_rpc_timeout_ms"});
            CHECK(ms.deprecated_settings_block);
        }
    }
    GIVEN("A valid prefix and a valid config file with a custom prefix") {
        THEN("It should not throw") {
            auto ms = Everest::ManagerSettings(bin_dir + "valid_config_custom_prefix/usr",
                                               bin_dir + "valid_config_custom_prefix/usr/config.yaml");
            CHECK(ms.runtime_settings.etc_dir == bin_dir + "valid_config_custom_prefix/etc/everest");
        }
    }
    GIVEN("A broken yaml file") {
        // FIXME (aw): this also throws, if the folder doesn't even exists or some other things fail
        THEN("It should throw") {
            CHECK_THROWS(Everest::ManagerSettings(bin_dir + "broken_yaml/", bin_dir + "broken_yaml/config.yaml"));
        }
    }
    GIVEN("A empty yaml file") {
        THEN("It shouldn't throw") {
            CHECK_NOTHROW(Everest::ManagerSettings(bin_dir + "empty_yaml/", bin_dir + "empty_yaml/config.yaml"));
        }
    }
    GIVEN("A empty yaml object file") {
        THEN("It shouldn't throw") {
            CHECK_NOTHROW(
                Everest::ManagerSettings(bin_dir + "empty_yaml_object/", bin_dir + "empty_yaml_object/config.yaml"));
        }
    }
    GIVEN("A null yaml file") {
        THEN("It shouldn't throw") {
            CHECK_NOTHROW(Everest::ManagerSettings(bin_dir + "null_yaml/", bin_dir + "null_yaml/config.yaml"));
        }
    }
    GIVEN("A string yaml file") {
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerSettings(bin_dir + "string_yaml/", bin_dir + "string_yaml/config.yaml"),
                            Everest::BootException);
        }
    }
    GIVEN("A non-exsiting database file") {
        THEN("It should not throw and create the file") {
            Everest::ManagerSettings ms(bin_dir + "valid_config/", bin_dir + "valid_config/config.yaml",
                                        bin_dir + "valid_config/non_existing.db");
            CHECK_NOTHROW(Everest::init_database_bootstrap(ms));
        }
    }
}

SCENARIO("Check ManagerSettings with a settings file", "[!throws]") {
    const auto dir = Everest::tests::get_bin_dir().string() + "/settings_file/";
    const auto boot_with = [&dir](const std::string& config, const std::string& db, const std::string& settings) {
        return Everest::ManagerSettings(dir, Everest::resolve_boot_source(config, db, false, false, settings));
    };

    GIVEN("Only --db and a settings file") {
        const auto ms = boot_with("", dir + "unused.db", dir + "valid_settings.yaml");
        THEN("The settings come from the settings file") {
            CHECK(ms.config_file.empty());
            CHECK(ms.settings_file == fs::canonical(dir + "valid_settings.yaml"));
            CHECK(ms.mqtt_settings.everest_prefix == "settings-file-prefix/");
            CHECK(ms.runtime_settings.telemetry_enabled);
            CHECK_FALSE(ms.settings_block_ignored);
            CHECK_FALSE(ms.deprecated_settings_block);
        }
    }
    GIVEN("A config with a settings block and a settings file") {
        const auto ms = boot_with(dir + "config.yaml", "", dir + "valid_settings.yaml");
        THEN("The settings file wins and the settings block is reported as ignored") {
            CHECK(ms.mqtt_settings.everest_prefix == "settings-file-prefix/");
            CHECK(ms.runtime_settings.telemetry_enabled);
            CHECK(ms.settings_block_ignored);
            CHECK_FALSE(ms.deprecated_settings_block);
        }
    }
    GIVEN("A config with a settings block and no settings file") {
        const auto ms = boot_with(dir + "config.yaml", "", "");
        THEN("The settings block is applied and reported as deprecated") {
            CHECK(ms.settings_file.empty());
            CHECK(ms.mqtt_settings.everest_prefix == "block-prefix/");
            CHECK_FALSE(ms.runtime_settings.telemetry_enabled);
            CHECK(ms.deprecated_settings_block);
            CHECK_FALSE(ms.settings_block_ignored);
        }
    }
    GIVEN("An unusable settings file") {
        THEN("It throws BootException naming the settings file") {
            for (const auto* file : {"non_existing.yaml", "settings_deprecated_key.yaml", "settings_unknown_key.yaml",
                                     "settings_wrong_type.yaml"}) {
                CAPTURE(file);
                CHECK_THROWS_AS(boot_with("", dir + "unused.db", dir + file), Everest::BootException);
                CHECK_THROWS_WITH(boot_with("", dir + "unused.db", dir + file),
                                  Catch::Matchers::ContainsSubstring(file));
            }
        }
    }
}

SCENARIO("Check the errors directory in RuntimeSettings", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    GIVEN("A config without an errors_dir setting") {
        auto ms = Everest::ManagerSettings(Everest::ManagerSettings::WithoutConfig{}, bin_dir + "empty_yaml/", "");
        THEN("The runtime settings carry the default errors directory resolved by the manager") {
            CHECK(ms.runtime_settings.errors_dir == ms.errors_dir);
            CHECK(ms.runtime_settings.errors_dir == ms.runtime_settings.data_dir / Everest::defaults::ERRORS_DIR);
        }
    }
    GIVEN("A config with a custom errors_dir setting") {
        auto ms = Everest::ManagerSettings(bin_dir + "valid_config_custom_errors_dir/",
                                           bin_dir + "valid_config_custom_errors_dir/config.yaml");
        THEN("The runtime settings carry the custom errors directory") {
            CHECK(ms.runtime_settings.errors_dir == ms.errors_dir);
            CHECK(fs::equivalent(ms.runtime_settings.errors_dir,
                                 bin_dir + "valid_config_custom_errors_dir/custom_errors"));
        }
        THEN("The errors directory survives the serialization to modules and reaches the module paths") {
            const Everest::RuntimeSettings received = nlohmann::json(ms.runtime_settings);
            CHECK(received.errors_dir == ms.runtime_settings.errors_dir);

            ModuleInfo module_info;
            module_info.name = "TESTModule";
            Everest::populate_module_info_path_from_runtime_settings(module_info, received);
            CHECK(module_info.paths.errors == ms.runtime_settings.errors_dir);
        }
    }
    GIVEN("Serialized runtime settings without an errors directory") {
        auto settings_json = nlohmann::json(Everest::create_runtime_settings(
            "/prefix", "/prefix/etc", "/prefix/share/everest", "/prefix/libexec", "/elsewhere/errors",
            "/prefix/etc/logging.ini", "everest/", false, false, false));
        settings_json.erase("errors_dir");
        THEN("The errors directory defaults to the one in the data directory") {
            const Everest::RuntimeSettings received = settings_json;
            CHECK(received.errors_dir == fs::path("/prefix/share/everest") / Everest::defaults::ERRORS_DIR);
        }
    }
}

SCENARIO("Check ManagerSettings without a config file", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    // The empty_yaml fixture uses the filesystem hierarchy standard layout (share/everest/...,
    // etc/everest/default_logging.cfg, libexec/everest/modules) but contains no etc/everest/default.yaml.
    auto prefix = bin_dir + "empty_yaml/";

    GIVEN("A valid prefix without any config file and without a default.yaml") {
        THEN("The WithoutConfig constructor never looks for default.yaml and uses built-in defaults") {
            auto ms = Everest::ManagerSettings(Everest::ManagerSettings::WithoutConfig{}, prefix, "");
            CHECK(ms.config_file.empty());
            CHECK(ms.config.is_object());
            CHECK(ms.config.empty());
            CHECK(ms.db_dir == fs::path(Everest::defaults::IN_MEMORY_DB_URI));
        }
        THEN("The default config lookup (no --config) tolerates the missing default.yaml") {
            CHECK_NOTHROW(Everest::ManagerSettings(prefix, ""));
            auto ms = Everest::ManagerSettings(prefix, "");
            CHECK(ms.config_file.empty());
            CHECK(ms.config.is_object());
            CHECK(ms.config.empty());
        }
        THEN("The three-argument constructor without --config and --db falls back to an in-memory database") {
            auto ms = Everest::ManagerSettings(prefix, "", "");
            CHECK(ms.config_file.empty());
            CHECK(ms.db_dir == fs::path(Everest::defaults::IN_MEMORY_DB_URI));
        }
        THEN("An explicitly given short-form config name that does not exist still throws") {
            CHECK_THROWS_AS(Everest::ManagerSettings(prefix, "does-not-exist"), Everest::BootException);
        }
        THEN("An explicitly given config path that does not exist still throws") {
            CHECK_THROWS_AS(Everest::ManagerSettings(prefix, prefix + "does-not-exist.yaml"), Everest::BootException);
        }
    }
    GIVEN("A valid prefix without default.yaml, no --config and an explicit database path") {
        auto db_path = bin_dir + "empty_yaml/no_default_config.db";
        if (fs::exists(db_path)) {
            fs::remove(db_path);
        }
        Everest::ManagerSettings ms(prefix, "", db_path);
        CHECK(ms.config_file.empty());
        CHECK(ms.db_dir == fs::path(db_path));

        THEN("Bootstrap on a fresh database should seed an empty config slot without a config file path") {
            auto bs = Everest::init_database_bootstrap(ms);
            CHECK(bs.module_configs_initialized == true);
            CHECK_FALSE(bs.seed_failure.has_value());

            everest::config::SqliteConfigSlotManager slot_mgr(bs.db_connection);
            const auto slots = slot_mgr.list_slots();
            REQUIRE(slots.size() == 1);
            CHECK_FALSE(slots.front().config_file_path.has_value());
            CHECK_FALSE(slots.front().description.has_value());
        }
    }
    GIVEN("A valid prefix without a config file and an explicit database path") {
        auto db_path = bin_dir + "empty_yaml/no_config.db";
        if (fs::exists(db_path)) {
            fs::remove(db_path);
        }
        Everest::ManagerSettings ms(Everest::ManagerSettings::WithoutConfig{}, prefix, db_path);
        CHECK(ms.db_dir == fs::path(db_path));

        THEN("Bootstrap on a fresh database should seed an empty config slot") {
            auto bs = Everest::init_database_bootstrap(ms);
            CHECK(bs.module_configs_initialized == true);
            CHECK_FALSE(bs.seed_failure.has_value());

            everest::config::SqliteConfigSlotManager slot_mgr(bs.db_connection);
            const auto boot_slot_id = slot_mgr.get_next_boot_slot_id();
            CHECK(slot_mgr.exists(boot_slot_id));

            auto storage = std::make_unique<everest::config::SqliteStorage>(bs.db_connection, boot_slot_id);
            auto get_mod_cfg_response = storage->get_module_configs();
            CHECK(get_mod_cfg_response.status == everest::config::GenericResponseStatus::OK);
            CHECK(get_mod_cfg_response.module_configs.empty());

            const auto slots = slot_mgr.list_slots();
            REQUIRE(slots.size() == 1);
            CHECK(slots.front().id == boot_slot_id);
            CHECK_FALSE(slots.front().config_file_path.has_value());
            CHECK_FALSE(slots.front().description.has_value());

            THEN("A second bootstrap (restart) without a YAML keeps the existing empty slot") {
                auto bs2 = Everest::init_database_bootstrap(ms);
                CHECK(bs2.module_configs_initialized == true);
                CHECK_FALSE(bs2.seed_failure.has_value());
                CHECK(slot_mgr.list_slots().size() == 1);
            }
        }
        THEN("Bootstrap with reset-from-yaml should throw, since there is no YAML to re-seed from") {
            CHECK_THROWS_AS(Everest::init_database_bootstrap(ms, true), Everest::BootException);
        }
    }
}

SCENARIO("Check ManagerSettings default config lookup", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    // The default_yaml fixture is the only FHS fixture that contains etc/everest/default.yaml.
    auto prefix = bin_dir + "default_yaml/";
    const auto default_config = fs::canonical(bin_dir + "default_yaml/etc/everest/default.yaml");

    GIVEN("A valid prefix that contains etc/everest/default.yaml") {
        THEN("No --config resolves to the default config file") {
            auto ms = Everest::ManagerSettings(prefix, "");
            CHECK(ms.config_file == default_config);
            CHECK(ms.config.is_object());
        }
        THEN("The short form 'default' resolves to the same file") {
            auto ms = Everest::ManagerSettings(prefix, "default");
            CHECK(ms.config_file == default_config);
        }
    }
}

SCENARIO("Check resolve_boot_source", "[!throws]") {
    using Everest::BootMode;
    GIVEN("Neither --config nor --db") {
        THEN("The YAML mode with an in-memory database is selected (optional default config lookup)") {
            const auto src = Everest::resolve_boot_source("", "", false, false);
            CHECK(src.mode == BootMode::YamlWithInMemoryDb);
            CHECK(src.config_path.empty());
            CHECK(src.db_path.empty());
        }
    }
    GIVEN("Only --config") {
        THEN("The YAML mode with an in-memory database is selected") {
            const auto src = Everest::resolve_boot_source("config.yaml", "", false, false);
            CHECK(src.mode == BootMode::YamlWithInMemoryDb);
            CHECK(src.config_path == "config.yaml");
        }
    }
    GIVEN("Only --db") {
        THEN("The database is the only configuration source") {
            const auto src = Everest::resolve_boot_source("", "everest.db", false, false);
            CHECK(src.mode == BootMode::DatabaseOnly);
            CHECK(src.db_path == "everest.db");
        }
    }
    GIVEN("--config and --db") {
        THEN("The database wins when valid, otherwise it is seeded from YAML") {
            const auto src = Everest::resolve_boot_source("config.yaml", "everest.db", false, false);
            CHECK(src.mode == BootMode::DatabaseWithYamlSeed);
        }
    }
    GIVEN("The deprecated --db-init flag") {
        THEN("With both --config and --db it is a no-op (only warns)") {
            const auto src = Everest::resolve_boot_source("config.yaml", "everest.db", false, true);
            CHECK(src.mode == BootMode::DatabaseWithYamlSeed);
        }
        THEN("Without both options it is ignored (warns), not an error") {
            CHECK(Everest::resolve_boot_source("config.yaml", "", false, true).mode == BootMode::YamlWithInMemoryDb);
            CHECK(Everest::resolve_boot_source("", "everest.db", false, true).mode == BootMode::DatabaseOnly);
            CHECK(Everest::resolve_boot_source("", "", false, true).mode == BootMode::YamlWithInMemoryDb);
        }
    }
    GIVEN("--reset-from-yaml") {
        THEN("Without --config it throws BootException") {
            CHECK_THROWS_AS(Everest::resolve_boot_source("", "everest.db", true, false), Everest::BootException);
            CHECK_THROWS_AS(Everest::resolve_boot_source("", "", true, false), Everest::BootException);
        }
        THEN("With --config it is passed through") {
            CHECK(Everest::resolve_boot_source("config.yaml", "", true, false).reset_from_yaml);
            CHECK(Everest::resolve_boot_source("config.yaml", "everest.db", true, false).reset_from_yaml);
        }
    }
    GIVEN("--user-config") {
        THEN("Without --config it throws BootException") {
            CHECK_THROWS_AS(Everest::resolve_boot_source("", "", false, false, "", "uc.yaml"), Everest::BootException);
            CHECK_THROWS_AS(Everest::resolve_boot_source("", "everest.db", false, false, "", "uc.yaml"),
                            Everest::BootException);
        }
        THEN("With --config it is passed through") {
            CHECK(Everest::resolve_boot_source("config.yaml", "", false, false, "", "uc.yaml").user_config_path ==
                  "uc.yaml");
            CHECK(Everest::resolve_boot_source("config.yaml", "everest.db", false, false, "", "uc.yaml")
                      .user_config_path == "uc.yaml");
        }
    }
    GIVEN("--settings") {
        THEN("It is passed through in every mode") {
            CHECK(Everest::resolve_boot_source("", "", false, false, "s.yaml").settings_path == "s.yaml");
            CHECK(Everest::resolve_boot_source("", "everest.db", false, false, "s.yaml").settings_path == "s.yaml");
            CHECK(Everest::resolve_boot_source("config.yaml", "everest.db", false, false, "s.yaml").settings_path ==
                  "s.yaml");
        }
    }
}

SCENARIO("Check database bootstrap with an in-memory database", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";

    GIVEN("A valid config and no database path") {
        Everest::ManagerSettings ms(bin_dir + "valid_config/", bin_dir + "valid_config/config.yaml", "");
        // A shared-cache in-memory database persists within this test process for as long as one
        // connection stays open, so give each scenario its own database instead of the default URI.
        ms.db_dir = fs::path("file:test_config_in_memory_bootstrap?mode=memory&cache=shared");

        THEN("Bootstrap seeds the database from YAML and the data survives the bootstrap scopes") {
            const auto bs = Everest::init_database_bootstrap(ms);
            CHECK(bs.module_configs_initialized == true);

            // Reading through fresh storage/slot-manager instances proves the connection keepalive:
            // without it the in-memory database would have been dropped when the bootstrap-internal
            // consumers closed their connection.
            everest::config::SqliteConfigSlotManager slot_mgr(bs.db_connection);
            const auto boot_slot_id = slot_mgr.get_next_boot_slot_id();
            CHECK(slot_mgr.exists(boot_slot_id));

            auto storage = std::make_unique<everest::config::SqliteStorage>(bs.db_connection, boot_slot_id);
            const auto get_mod_cfg_response = storage->get_module_configs();
            CHECK(get_mod_cfg_response.status == everest::config::GenericResponseStatus::OK);

            const auto slots = slot_mgr.list_slots();
            REQUIRE(slots.size() == 1);
            CHECK(slots.front().config_file_path == ms.config_file.string());
            CHECK_FALSE(slots.front().description.has_value());
            CHECK_FALSE(bs.seed_failure.has_value());

            THEN("A second bootstrap while the connection is held boots from the existing slot") {
                const auto bs2 = Everest::init_database_bootstrap(ms);
                CHECK(bs2.module_configs_initialized == true);
            }
        }
    }
}

SCENARIO("Check ManagerConfig Constructor", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    GIVEN("A config without modules") {
        auto ms = Everest::ManagerSettings(bin_dir + "empty_config/", bin_dir + "empty_config/config.yaml");
        auto config = Everest::ManagerConfig(ms);
        THEN("It should not contain the module some_module") {
            CHECK(!config.contains("some_module"));
        }
    }
    GIVEN("A config file referencing a non existent module") {
        auto ms = Everest::ManagerSettings(bin_dir + "missing_module/", bin_dir + "missing_module/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file using a module with broken manifest (missing meta data)") {
        auto ms = Everest::ManagerSettings(bin_dir + "broken_manifest_1/", bin_dir + "broken_manifest_1/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file using a module with broken manifest (empty file)") {
        auto ms = Everest::ManagerSettings(bin_dir + "broken_manifest_2/", bin_dir + "broken_manifest_2/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            // FIXME: an empty manifest breaks the test?
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file using a module with broken manifest (broken module config)") {
        auto ms = Everest::ManagerSettings(bin_dir + "broken_manifest_3/", bin_dir + "broken_manifest_3/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file using a module with broken manifest (broken implementation config)") {
        auto ms = Everest::ManagerSettings(bin_dir + "broken_manifest_4/", bin_dir + "broken_manifest_4/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file with an unknown implementation config") {
        auto ms = Everest::ManagerSettings(bin_dir + "unknown_impls/", bin_dir + "unknown_impls/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file with an missing config entry") {
        auto ms =
            Everest::ManagerSettings(bin_dir + "missing_config_entry/", bin_dir + "missing_config_entry/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file with an missing implementation config entry") {
        auto ms = Everest::ManagerSettings(bin_dir + "missing_impl_config_entry/",
                                           bin_dir + "missing_impl_config_entry/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file with an invalid type of an implementation config entry") {
        auto ms = Everest::ManagerSettings(bin_dir + "invalid_config_entry_type/",
                                           bin_dir + "invalid_config_entry_type/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A config file using a module with an invalid interface (missing "
          "interface)") {
        auto ms = Everest::ManagerSettings(bin_dir + "missing_interface/", bin_dir + "missing_interface/config.yaml");
        THEN("It should throw Everest::EverestConfigError") {
            CHECK_THROWS_AS(Everest::ManagerConfig(ms), Everest::EverestConfigError);
        }
    }
    GIVEN("A valid config") {
        auto ms = Everest::ManagerSettings(bin_dir + "valid_config/", bin_dir + "valid_config/config.yaml");
        THEN("It should not throw at all") {
            CHECK_NOTHROW(Everest::ManagerConfig(ms));
        }
    }
    GIVEN("A valid config with a valid module") {
        auto ms =
            Everest::ManagerSettings(bin_dir + "valid_module_config/", bin_dir + "valid_module_config/config.yaml");
        THEN("It should not throw at all") {
            CHECK_NOTHROW(Everest::ManagerConfig(ms));
        }
        THEN("Values taken from the manifest defaults are marked as such") {
            auto mc = Everest::ManagerConfig(ms);
            const auto config_params =
                mc.get_module_configurations().at("valid_module").configuration_parameters.at("!module");
            const auto source_of = [&config_params](const std::string& name) {
                const auto it = std::find_if(config_params.begin(), config_params.end(),
                                             [&name](const auto& param) { return param.name == name; });
                REQUIRE(it != config_params.end());
                return it->source;
            };
            CHECK(source_of("valid_config_entry") == everest::config::ConfigurationSource::User);
            CHECK(source_of("valid_config_entry_with_default") == everest::config::ConfigurationSource::Default);
            CHECK(source_of("valid_bool_config_entry") == everest::config::ConfigurationSource::Default);
        }
    }
    GIVEN("A config with module ID placeholders") {
        auto ms =
            Everest::ManagerSettings(bin_dir + "module_id_expansion/", bin_dir + "module_id_expansion/config.yaml");
        auto mc = Everest::ManagerConfig(ms);

        const auto& module_configs = mc.get_module_configurations();
        const auto get_value =
            [&module_configs](const std::string& module_id, const std::string& implementation_id,
                              const std::string& parameter_name) -> const everest::config::ConfigEntry& {
            const auto& parameters = module_configs.at(module_id).configuration_parameters.at(implementation_id);
            const auto parameter = std::find_if(parameters.begin(), parameters.end(),
                                                [&parameter_name](const auto& p) { return p.name == parameter_name; });
            REQUIRE(parameter != parameters.end());
            return parameter->value;
        };

        THEN("known placeholders are expanded for module and implementation configuration") {
            CHECK(std::get<std::string>(get_value("connector_1", "!module", "valid_config_entry")) ==
                  "prefix-connector_1-${unknown}-connector_1");
            CHECK(std::get<std::string>(get_value("connector_1", "main", "valid_config_entry")) == "impl-connector_1");
            CHECK(std::get<std::string>(get_value("connector-2", "!module", "valid_config_entry")) ==
                  "/srv/everest/connector-2");
            CHECK(std::get<std::string>(get_value("connector-2", "main", "valid_config_entry")) == "unchanged");
        }

        THEN("manifest defaults are expanded before schema validation") {
            CHECK(std::get<std::string>(get_value("connector_1", "!module", "module_id_default")) ==
                  "/logs/connector_1");
            CHECK(std::get<std::string>(get_value("connector-2", "!module", "module_id_default")) ==
                  "/logs/connector-2");
            CHECK(std::get<double>(get_value("connector_1", "!module", "valid_config_entry_with_default")) == 42.0);
        }

        THEN("serialized module configuration contains expanded values") {
            const auto serialized = Everest::get_serialized_module_config("connector_1", module_configs);
            const auto serialized_module = serialized.at("module_config").get<everest::config::ModuleConfig>();
            const auto& parameters = serialized_module.configuration_parameters.at("!module");
            const auto parameter = std::find_if(parameters.begin(), parameters.end(),
                                                [](const auto& p) { return p.name == "valid_config_entry"; });
            REQUIRE(parameter != parameters.end());
            CHECK(std::get<std::string>(parameter->value) == "prefix-connector_1-${unknown}-connector_1");
        }
    }
    GIVEN("A valid config with a valid module and a user-config applied") {
        auto ms = Everest::ManagerSettings(bin_dir + "valid_module_config_userconfig/",
                                           bin_dir + "valid_module_config_userconfig/config.yaml");
        THEN("It should not throw at all") {
            CHECK_NOTHROW([&]() {
                auto mc = Everest::ManagerConfig(ms);
                auto module_configs = mc.get_module_configurations();

                bool found = false;
                const auto config_params = module_configs.at("valid_module").configuration_parameters;
                for (const auto& param : config_params.at("!module")) {
                    if (param.name == "valid_config_entry") {
                        found = true;
                        CHECK(std::get<std::string>(param.value) == "hi-valid_module");
                    }
                }

                if (!found) {
                    FAIL("Expected configuration parameter 'valid_config_entry' not found.");
                }
            }());
        }
    }
    GIVEN("A valid config with a valid module and an explicit user-config path") {
        const auto dir = bin_dir + "valid_module_config_userconfig/";
        const auto tmp_dir = fs::temp_directory_path() / "everest_test_config_explicit_user_config";
        fs::remove_all(tmp_dir);
        fs::create_directories(tmp_dir);
        const auto explicit_user_config = tmp_dir / "explicit.yaml";
        std::ofstream(explicit_user_config)
            << "active_modules:\n  valid_module:\n    config_module:\n      valid_config_entry: \"explicit\"\n";

        const auto boot_with_user_config = [&dir](const fs::path& user_config) {
            return Everest::ManagerSettings(
                dir, Everest::resolve_boot_source(dir + "config.yaml", "", false, false, "", user_config.string()));
        };
        const auto valid_config_entry = [](const Everest::ManagerSettings& ms) {
            auto mc = Everest::ManagerConfig(ms);
            const auto config_params =
                mc.get_module_configurations().at("valid_module").configuration_parameters.at("!module");
            const auto it = std::find_if(config_params.begin(), config_params.end(),
                                         [](const auto& param) { return param.name == "valid_config_entry"; });
            REQUIRE(it != config_params.end());
            return std::get<std::string>(it->value);
        };

        THEN("Without --user-config the default location next to the config is used") {
            const Everest::ManagerSettings ms(dir, Everest::resolve_boot_source(dir + "config.yaml", "", false, false));
            CHECK(ms.user_config_file == fs::canonical(dir + "config.yaml").parent_path() / "user-config/config.yaml");
            CHECK(valid_config_entry(ms) == "hi-valid_module");
        }
        THEN("The explicit user-config is merged instead of the default one") {
            const auto ms = boot_with_user_config(explicit_user_config);
            CHECK(ms.user_config_file == explicit_user_config);
            CHECK(valid_config_entry(ms) == "explicit");
        }
        THEN("A missing explicit user-config is not an error and nothing is merged") {
            const auto ms = boot_with_user_config(tmp_dir / "missing.yaml");
            CHECK(valid_config_entry(ms) == "hello there");
        }
        THEN("A user-config in a missing directory throws BootException") {
            CHECK_THROWS_AS(boot_with_user_config(tmp_dir / "missing_dir" / "uc.yaml"), Everest::BootException);
        }
        THEN("A user-config path that is a directory throws BootException") {
            CHECK_THROWS_AS(boot_with_user_config(tmp_dir), Everest::BootException);
        }
        fs::remove_all(tmp_dir);
    }
    GIVEN("A valid config with a valid module and enabled schema validation") {
        auto ms = Everest::ManagerSettings(bin_dir + "valid_module_config_validate/",
                                           bin_dir + "valid_module_config_validate/config.yaml");
        THEN("It should not throw at all") {
            CHECK_NOTHROW([&]() {
                auto mc = Everest::ManagerConfig(ms);
                auto interfaces = mc.get_interfaces();
                CHECK(interfaces.size() == 1);
                CHECK(interfaces.contains("TESTValidManifestCmdVar"));
                CHECK(interfaces.at("TESTValidManifestCmdVar").at("main") == "test_interface_cmd_var");
                auto types = mc.get_types();
                CHECK(types.size() == 1);
                CHECK(types.contains("/test_type"));
            }());
        }
    }
    GIVEN("A valid config in legacy json format with a valid module") {
        auto ms = Everest::ManagerSettings(bin_dir + "valid_module_config_json/",
                                           bin_dir + "valid_module_config_json/config.json");
        THEN("It should not throw at all") {
            CHECK_NOTHROW(Everest::ManagerConfig(ms));
        }
    }
    GIVEN("A config file that does not exist") {
        THEN("It should throw Everest::BootException") {
            CHECK_THROWS_AS(Everest::ManagerSettings(bin_dir + "valid_module_config_json/",
                                                     bin_dir + "valid_module_config_json/config.yaml"),
                            Everest::BootException);
        }
    }
    GIVEN("A valid config in legacy json format with multiple connected valid modules") {
        auto ms =
            Everest::ManagerSettings(bin_dir + "valid_complete_config/", bin_dir + "valid_complete_config/config.json");
        THEN("It should not throw at all") {
            CHECK_NOTHROW(Everest::ManagerConfig(ms));
        }
    }
    GIVEN("Bootstrap is called two times - first with fallback to init from config file, second with database") {
        auto db_path = bin_dir + "valid_config/everest.db";

        // Clean up before test
        if (fs::exists(db_path)) {
            fs::remove(db_path);
        }
        Everest::ManagerSettings ms(bin_dir + "valid_config/", bin_dir + "valid_config/config.yaml", db_path);
        auto bs = Everest::init_database_bootstrap(ms);
        CHECK(bs.module_configs_initialized == true);
        THEN("In the first instantiation the database is not initialized — ManagerConfig parses YAML") {
            auto config = Everest::ManagerConfig(ms);

            THEN("In the second instantiation the database is initialized and valid") {
                auto bs2 = Everest::init_database_bootstrap(ms);
                auto storage = std::make_unique<everest::config::SqliteStorage>(bs2.db_connection);
                auto get_mod_cfg_response = storage->get_module_configs();
                CHECK(get_mod_cfg_response.status == everest::config::GenericResponseStatus::OK);
                CHECK(bs2.module_configs_initialized == true);
                CHECK_NOTHROW(Everest::ManagerConfig(ms, std::move(get_mod_cfg_response.module_configs)));
            }
            THEN("It should be possible to bootstrap again from the initialized database") {
                auto bs3 = Everest::init_database_bootstrap(ms);
                auto storage = std::make_unique<everest::config::SqliteStorage>(bs3.db_connection);
                auto get_mod_cfg_response = storage->get_module_configs();
                CHECK(get_mod_cfg_response.status == everest::config::GenericResponseStatus::OK);
                CHECK(bs3.module_configs_initialized == true);
                CHECK_NOTHROW(Everest::ManagerConfig(ms, std::move(get_mod_cfg_response.module_configs)));
            }
        }
    }
    GIVEN("A YAML config without active_modules and an uninitialized database") {
        auto db_path = bin_dir + "empty_yaml_object/everest.db";
        if (fs::exists(db_path)) {
            fs::remove(db_path);
        }
        Everest::ManagerSettings ms(bin_dir + "empty_yaml_object/", bin_dir + "empty_yaml_object/config.yaml", db_path);
        auto bs = Everest::init_database_bootstrap(ms);
        CHECK(bs.module_configs_initialized == true);
        CHECK_FALSE(bs.seed_failure.has_value());
        THEN("Reconstructing ManagerConfig from the (empty) database-backed module configs should not throw, "
             "mirroring what Manager::reload_and_update_context does on restart") {
            auto storage = std::make_unique<everest::config::SqliteStorage>(bs.db_connection);
            auto get_mod_cfg_response = storage->get_module_configs();
            CHECK(get_mod_cfg_response.status == everest::config::GenericResponseStatus::OK);
            CHECK(get_mod_cfg_response.module_configs.empty());
            CHECK_NOTHROW(Everest::ManagerConfig(ms, std::move(get_mod_cfg_response.module_configs)));
        }
        THEN("A second bootstrap re-seeds the module-less boot slot from the same YAML, idempotently") {
            auto bs2 = Everest::init_database_bootstrap(ms);
            CHECK(bs2.module_configs_initialized == true);
            CHECK_FALSE(bs2.seed_failure.has_value());

            everest::config::SqliteConfigSlotManager slot_mgr(bs2.db_connection);
            const auto slots = slot_mgr.list_slots();
            REQUIRE(slots.size() == 1);
            CHECK(slots.front().config_file_path == ms.config_file.string());
            CHECK_FALSE(slots.front().description.has_value());

            auto storage = std::make_unique<everest::config::SqliteStorage>(bs2.db_connection);
            auto get_mod_cfg_response = storage->get_module_configs();
            CHECK(get_mod_cfg_response.status == everest::config::GenericResponseStatus::OK);
            CHECK(get_mod_cfg_response.module_configs.empty());
        }
    }
}

SCENARIO("Check database bootstrap with an invalid YAML config", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";

    GIVEN("A YAML config referencing a non existent module and a fresh database") {
        auto db_path = bin_dir + "missing_module/everest.db";
        if (fs::exists(db_path)) {
            fs::remove(db_path);
        }
        Everest::ManagerSettings ms_bad(bin_dir + "missing_module/", bin_dir + "missing_module/config.yaml", db_path);

        THEN("Bootstrap writes an empty placeholder boot slot that records the failure") {
            auto bs = Everest::init_database_bootstrap(ms_bad);
            CHECK(bs.module_configs_initialized == true);
            REQUIRE(bs.seed_failure.has_value());
            CHECK_THAT(*bs.seed_failure, Catch::Matchers::ContainsSubstring(ms_bad.config_file.string()));
            // The readable validation message, not boost's scope tag line
            CHECK_THAT(*bs.seed_failure, Catch::Matchers::ContainsSubstring("Failed to load and parse configuration"));

            everest::config::SqliteConfigSlotManager slot_mgr(bs.db_connection);
            const auto boot_slot_id = slot_mgr.get_next_boot_slot_id();
            REQUIRE(slot_mgr.exists(boot_slot_id));
            auto slots = slot_mgr.list_slots();
            REQUIRE(slots.size() == 1);
            CHECK(slots.front().id == boot_slot_id);
            CHECK(slots.front().config_file_path == ms_bad.config_file.string());
            CHECK(slots.front().description == bs.seed_failure);

            everest::config::SqliteStorage storage(bs.db_connection, boot_slot_id);
            auto response = storage.get_module_configs();
            CHECK(response.status == everest::config::GenericResponseStatus::OK);
            CHECK(response.module_configs.empty());

            // Make the boot slot selection explicit and add a second slot: neither may be disturbed by the
            // re-seeds below.
            REQUIRE(slot_mgr.set_next_boot_slot_id(boot_slot_id) == everest::config::GenericResponseStatus::OK);
            const auto duplicate = slot_mgr.duplicate_slot(boot_slot_id, std::string{"other"});
            REQUIRE(duplicate.success);

            THEN("A second bootstrap with the same broken YAML keeps the placeholder") {
                auto bs2 = Everest::init_database_bootstrap(ms_bad);
                CHECK(bs2.module_configs_initialized == true);
                CHECK(bs2.seed_failure.has_value());
                CHECK(slot_mgr.get_next_boot_slot_id() == boot_slot_id);
                slots = slot_mgr.list_slots();
                REQUIRE(slots.size() == 2);
                CHECK(slots.front().description == bs2.seed_failure);
                CHECK(slots.back().description == std::optional<std::string>{"other"});
                CHECK(storage.get_module_configs().module_configs.empty());
            }
            THEN("A bootstrap with a fixed YAML replaces the placeholder with the modules") {
                // valid_module_config holds a module; the valid_config fixture is module-less and would be
                // re-seeded on every boot like any other empty boot slot.
                Everest::ManagerSettings ms_ok(bin_dir + "valid_module_config/",
                                               bin_dir + "valid_module_config/config.yaml", db_path);
                auto bs3 = Everest::init_database_bootstrap(ms_ok);
                CHECK(bs3.module_configs_initialized == true);
                CHECK_FALSE(bs3.seed_failure.has_value());
                CHECK(slot_mgr.get_next_boot_slot_id() == boot_slot_id);
                slots = slot_mgr.list_slots();
                REQUIRE(slots.size() == 2);
                CHECK(slots.front().config_file_path == ms_ok.config_file.string());
                CHECK_FALSE(slots.front().description.has_value());
                CHECK(slots.back().description == std::optional<std::string>{"other"});
                CHECK_FALSE(storage.get_module_configs().module_configs.empty());

                THEN("The database now wins over the broken YAML") {
                    auto bs4 = Everest::init_database_bootstrap(ms_bad);
                    CHECK(bs4.module_configs_initialized == true);
                    CHECK_FALSE(bs4.seed_failure.has_value());
                    CHECK_FALSE(storage.get_module_configs().module_configs.empty());
                    CHECK(slot_mgr.list_slots().front().config_file_path == ms_ok.config_file.string());
                }
                THEN("--reset-from-yaml with the broken YAML aborts and leaves the database untouched") {
                    auto bs5 = Everest::init_database_bootstrap(ms_bad, true);
                    CHECK(bs5.module_configs_initialized == false);
                    CHECK(bs5.seed_failure.has_value());
                    CHECK(slot_mgr.get_next_boot_slot_id() == boot_slot_id);
                    slots = slot_mgr.list_slots();
                    REQUIRE(slots.size() == 2);
                    CHECK(slots.front().config_file_path == ms_ok.config_file.string());
                    CHECK_FALSE(slots.front().description.has_value());
                    CHECK_FALSE(storage.get_module_configs().module_configs.empty());
                }
            }
        }
    }
}

SCENARIO("Check everest config parsing", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    auto valid_complete_config_json = bin_dir + "valid_complete_config/config.json";
    GIVEN("A complete and valid config") {
        auto config = Everest::load_yaml(valid_complete_config_json);
        THEN("It should not throw") {
            CHECK_NOTHROW(everest::config::parse_module_configs(config.value("active_modules", json::object())));
        }
    }
    GIVEN("A valid config that misses module connections") {
        auto config = Everest::load_yaml(valid_complete_config_json);
        config["active_modules"]["valid_module_requires"].erase("connections");
        THEN("It should not throw") {
            CHECK_NOTHROW(everest::config::parse_module_configs(config.value("active_modules", json::object())));
        }
    }
    GIVEN("A valid config that misses a mapping") {
        auto config = Everest::load_yaml(valid_complete_config_json);
        config["active_modules"]["valid_module"].erase("mapping");
        THEN("It should not throw") {
            CHECK_NOTHROW(everest::config::parse_module_configs(config.value("active_modules", json::object())));
        }
    }
    GIVEN("A config where a module is missing the 'module' field") {
        auto config = Everest::load_yaml(valid_complete_config_json);
        config["active_modules"]["valid_module"].erase("module");
        THEN("It should throw ConfigParseException for missing 'module'") {
            CHECK_THROWS_AS(everest::config::parse_module_configs(config.value("active_modules", json::object())),
                            ConfigParseException);
        }
    }
    GIVEN("A config with only 'active_modules' and no 'settings'") {
        json config;
        config["active_modules"] = {{"valid_module", {{"module", "TESTValidManifest"}}}};
        THEN("It should not throw and parse default settings") {
            CHECK_NOTHROW(everest::config::parse_module_configs(config.value("active_modules", json::object())));
        }
    }
    GIVEN("A config with empty 'active_modules'") {
        json config;
        config["active_modules"] = json::object(); // empty object
        THEN("It should not throw and result in no modules") {
            auto result = everest::config::parse_module_configs(config.value("active_modules", json::object()));
            CHECK(result.empty());
        }
    }

    GIVEN("A config with unsupported JSON type in configuration parameter") {
        json config;
        config["active_modules"] = {
            {"test_module", {{"module", "test"}, {"config_module", {{"param1", json::array({1, 2, 3})}}}}}};
        THEN("It should throw due to unsupported config parameter type") {
            CHECK_THROWS(everest::config::parse_module_configs(config.value("active_modules", json::object())));
        }
    }
}

json complete_serialized_mod_config(json& serialized_mod_config, Everest::ManagerConfig& mc) {
    serialized_mod_config["interface_definitions"] = mc.get_interface_definitions();
    serialized_mod_config["types"] = mc.get_types();
    serialized_mod_config["module_provides"] = mc.get_interfaces();
    serialized_mod_config["settings"] = mc.get_settings();
    serialized_mod_config["schemas"] = mc.get_schemas();
    serialized_mod_config["module_names"] = mc.get_module_names();
    serialized_mod_config["manifests"] = mc.get_manifests();
    serialized_mod_config["error_map"] = mc.get_error_types();
    return serialized_mod_config;
}

SCENARIO("Check config constructor and functions", "[!throws]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    auto ms = Everest::ManagerSettings(bin_dir + "two_module_test/", bin_dir + "two_module_test/config.yaml");
    GIVEN("A config with two connected modules") {
        THEN("It should not throw") {
            CHECK_NOTHROW([&]() {
                auto mc = Everest::ManagerConfig(ms);
                auto serialized_mod_config =
                    Everest::get_serialized_module_config("module_a", mc.get_module_configurations());
                complete_serialized_mod_config(serialized_mod_config, mc);
                Everest::MQTTSettings mqtt_settings;
                const auto config = Everest::Config(mqtt_settings, serialized_mod_config);
                config.get_requirement_initialization("module_a");
            }());
        }
    }
}

SCENARIO("Config constructor throws on missing required fields in serialized config", "[Config][throws]") {
    GIVEN("A serialized config missing required fields") {
        Everest::MQTTSettings mqtt_settings;
        Everest::json serialized_config = Everest::json::object();
        serialized_config["module_config"] = Everest::json::object();
        serialized_config["module_config"]["module_a"] = Everest::json::object();

        THEN("It should throw an exception") {
            CHECK_THROWS_AS(Everest::Config(mqtt_settings, serialized_config), json::exception);
        }
    }
}

SCENARIO("Config returns correct module info", "[Config]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    auto ms = Everest::ManagerSettings(bin_dir + "two_module_test/", bin_dir + "two_module_test/config.yaml");
    auto mc = Everest::ManagerConfig(ms);
    auto serialized = Everest::get_serialized_module_config("module_a", mc.get_module_configurations());
    complete_serialized_mod_config(serialized, mc);
    Everest::MQTTSettings mqtt_settings;

    GIVEN("A valid serialized config") {
        Everest::Config config(mqtt_settings, serialized);

        WHEN("Calling get_module_info") {
            auto info = config.get_module_info("module_a");

            THEN("It should return the correct name and license") {
                CHECK(info.id == "module_a");
                CHECK(info.name == "TESTModuleA");
                CHECK(info.license == "https://opensource.org/licenses/Apache-2.0");
                CHECK(info.authors.at(0) == "author@example.com");
            }
        }
    }
}

SCENARIO("Config returns parsed module configs", "[Config]") {
    auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    auto ms = Everest::ManagerSettings(bin_dir + "two_module_test/", bin_dir + "two_module_test/config.yaml");
    auto mc = Everest::ManagerConfig(ms);
    auto serialized = Everest::get_serialized_module_config("module_a", mc.get_module_configurations());
    complete_serialized_mod_config(serialized, mc);
    Everest::MQTTSettings mqtt_settings;
    Everest::Config config(mqtt_settings, serialized);

    GIVEN("A valid config for module_a") {
        auto configs = config.get_module_configs("module_a");

        THEN("It should contain the correct config values") {
            CHECK(configs.find("main") != configs.end());
            CHECK(configs.find("!module") != configs.end());
            CHECK(std::get<std::string>(configs["!module"]["valid_module_config_entry"]) == "test");
            CHECK(std::get<int>(configs["main"]["valid_impl_config_entry"]) == 42);
        }
    }
}

SCENARIO("ConfigurationParameterCharacteristics serialization of min_value and max_value", "[types]") {
    using everest::config::ConfigurationParameterCharacteristics;
    using everest::config::Datatype;
    using everest::config::Mutability;

    GIVEN("A characteristics struct with min_value and max_value set") {
        ConfigurationParameterCharacteristics c;
        c.datatype = Datatype::Integer;
        c.mutability = Mutability::ReadWrite;
        c.min_value = -10;
        c.max_value = 100;

        WHEN("Serialized to JSON") {
            nlohmann::json j = c;

            THEN("min_value and max_value appear in the JSON") {
                REQUIRE(j.contains("min_value"));
                REQUIRE(j.contains("max_value"));
                CHECK(j["min_value"].get<int32_t>() == -10);
                CHECK(j["max_value"].get<int32_t>() == 100);
            }
        }

        WHEN("Round-tripped through JSON") {
            nlohmann::json j = c;
            auto c2 = j.get<ConfigurationParameterCharacteristics>();

            THEN("min_value and max_value are preserved") {
                REQUIRE(c2.min_value.has_value());
                REQUIRE(c2.max_value.has_value());
                CHECK(c2.min_value.value() == -10);
                CHECK(c2.max_value.value() == 100);
            }
        }
    }

    GIVEN("A characteristics struct without min_value or max_value") {
        ConfigurationParameterCharacteristics c;
        c.datatype = Datatype::String;
        c.mutability = Mutability::ReadOnly;

        WHEN("Serialized to JSON") {
            nlohmann::json j = c;

            THEN("min_value and max_value are absent from the JSON") {
                CHECK_FALSE(j.contains("min_value"));
                CHECK_FALSE(j.contains("max_value"));
            }
        }

        WHEN("Round-tripped through JSON") {
            nlohmann::json j = c;
            auto c2 = j.get<ConfigurationParameterCharacteristics>();

            THEN("min_value and max_value remain nullopt") {
                CHECK_FALSE(c2.min_value.has_value());
                CHECK_FALSE(c2.max_value.has_value());
            }
        }
    }

    GIVEN("A JSON object with only min_value set") {
        nlohmann::json j = {{"datatype", "integer"}, {"mutability", "ReadWrite"}, {"min_value", 5}};

        WHEN("Deserialized") {
            auto c = j.get<ConfigurationParameterCharacteristics>();

            THEN("min_value is populated and max_value is absent") {
                REQUIRE(c.min_value.has_value());
                CHECK(c.min_value.value() == 5);
                CHECK_FALSE(c.max_value.has_value());
            }
        }
    }

    GIVEN("A JSON object with only max_value set") {
        nlohmann::json j = {{"datatype", "integer"}, {"mutability", "ReadWrite"}, {"max_value", 50}};

        WHEN("Deserialized") {
            auto c = j.get<ConfigurationParameterCharacteristics>();

            THEN("max_value is populated and min_value is absent") {
                CHECK_FALSE(c.min_value.has_value());
                REQUIRE(c.max_value.has_value());
                CHECK(c.max_value.value() == 50);
            }
        }
    }

    GIVEN("A characteristics struct with unit, min_value and max_value") {
        ConfigurationParameterCharacteristics c;
        c.datatype = Datatype::Integer;
        c.mutability = Mutability::ReadWrite;
        c.unit = "ms";
        c.min_value = 0;
        c.max_value = 60000;

        WHEN("Serialized to JSON") {
            nlohmann::json j = c;

            THEN("All optional fields appear") {
                CHECK(j.contains("unit"));
                CHECK(j.contains("min_value"));
                CHECK(j.contains("max_value"));
                CHECK(j["unit"].get<std::string>() == "ms");
                CHECK(j["min_value"].get<int32_t>() == 0);
                CHECK(j["max_value"].get<int32_t>() == 60000);
            }
        }
    }
}

TEST_CASE("Preloaded values that originated from a manifest default follow the manifest", "[config]") {
    using everest::config::ConfigurationSource;
    using everest::config::Datatype;

    const auto bin_dir = Everest::tests::get_bin_dir().string() + "/";
    const Everest::ManagerSettings ms(bin_dir + "valid_module_config/", bin_dir + "valid_module_config/config.yaml");
    auto module_configs = Everest::ManagerConfig(ms).get_module_configurations();
    auto& stored_params = module_configs.at("valid_module").configuration_parameters.at("!module");

    const auto find_param = [](auto& params, const std::string& name) -> auto& {
        const auto it =
            std::find_if(params.begin(), params.end(), [&name](const auto& param) { return param.name == name; });
        REQUIRE(it != params.end());
        return *it;
    };
    const auto validated_param = [&](const std::string& name) {
        auto validated = Everest::validate_preloaded_module_configs(ms, module_configs);
        return find_param(validated.module_configs.at("valid_module").configuration_parameters.at("!module"), name);
    };

    auto& with_default = find_param(stored_params, "valid_config_entry_with_default");
    REQUIRE(with_default.source == ConfigurationSource::Default);

    SECTION("A stale default value is replaced by the manifest default") {
        with_default.value = 7.0;
        const auto param = validated_param("valid_config_entry_with_default");
        CHECK(std::get<double>(param.value) == 42);
        CHECK(param.source == ConfigurationSource::Default);
    }
    SECTION("A user value is kept") {
        with_default.value = 7.0;
        with_default.source = ConfigurationSource::User;
        const auto param = validated_param("valid_config_entry_with_default");
        CHECK(std::get<double>(param.value) == 7);
        CHECK(param.source == ConfigurationSource::User);
    }
    SECTION("A default value of a different datatype adopts the manifest default and its datatype") {
        with_default.value = std::string("stale");
        with_default.characteristics.datatype = Datatype::String;
        const auto param = validated_param("valid_config_entry_with_default");
        CHECK(std::get<double>(param.value) == 42);
        CHECK(param.characteristics.datatype == Datatype::Decimal);
        CHECK(param.source == ConfigurationSource::Default);
    }
    SECTION("A default value without a manifest default is kept as user value") {
        auto& without_default = find_param(stored_params, "valid_config_entry");
        without_default.source = ConfigurationSource::Default;
        const auto param = validated_param("valid_config_entry");
        CHECK(std::get<std::string>(param.value) == "hello there");
        CHECK(param.source == ConfigurationSource::User);
    }
    SECTION("A value of unknown origin that equals the manifest default becomes a default value") {
        with_default.source = ConfigurationSource::Unknown;
        const auto param = validated_param("valid_config_entry_with_default");
        CHECK(std::get<double>(param.value) == 42);
        CHECK(param.source == ConfigurationSource::Default);
    }
    SECTION("A valid value of unknown origin that differs from the manifest default becomes a user value") {
        with_default.value = 7.0;
        with_default.source = ConfigurationSource::Unknown;
        const auto param = validated_param("valid_config_entry_with_default");
        CHECK(std::get<double>(param.value) == 7);
        CHECK(param.source == ConfigurationSource::User);
    }
    SECTION("A value of unknown origin with a datatype the manifest rejects falls back to the manifest default") {
        with_default.value = std::string("stale");
        with_default.characteristics.datatype = Datatype::String;
        with_default.source = ConfigurationSource::Unknown;
        const auto param = validated_param("valid_config_entry_with_default");
        CHECK(std::get<double>(param.value) == 42);
        CHECK(param.characteristics.datatype == Datatype::Decimal);
        CHECK(param.source == ConfigurationSource::Default);
    }
    SECTION("A value of unknown origin without a manifest default becomes a user value") {
        auto& without_default = find_param(stored_params, "valid_config_entry");
        without_default.source = ConfigurationSource::Unknown;
        const auto param = validated_param("valid_config_entry");
        CHECK(std::get<std::string>(param.value) == "hello there");
        CHECK(param.source == ConfigurationSource::User);
    }
}

TEST_CASE("Preloaded module-id placeholders preserve configuration origins", "[config]") {
    using everest::config::ConfigurationSource;

    const auto dir = Everest::tests::get_bin_dir().string() + "/module_id_expansion/";
    const Everest::ManagerSettings ms(dir, dir + "config.yaml");
    auto module_configs = Everest::ManagerConfig(ms).get_module_configurations();
    const auto find_param = [](auto& configs) -> auto& {
        auto& params = configs.at("connector_1").configuration_parameters.at("!module");
        const auto it = std::find_if(params.begin(), params.end(),
                                     [](const auto& param) { return param.name == "module_id_default"; });
        REQUIRE(it != params.end());
        return *it;
    };
    auto& stored = find_param(module_configs);
    auto expected_source = ConfigurationSource::Default;
    std::string expected_value = "/logs/connector_1";

    SECTION("A stale default follows the expanded manifest default") {
        stored.value = "/logs/old_instance";
    }
    SECTION("A user placeholder is expanded before validating the schema") {
        stored.value = "/logs/custom_${module_id}";
        stored.source = ConfigurationSource::User;
        expected_source = ConfigurationSource::User;
        expected_value = "/logs/custom_connector_1";
    }
    SECTION("An unknown placeholder equal to the expanded default becomes a default") {
        stored.value = "/logs/${module_id}";
        stored.source = ConfigurationSource::Unknown;
    }
    SECTION("An unknown placeholder different from the expanded default becomes a user value") {
        stored.value = "/logs/custom_${module_id}";
        stored.source = ConfigurationSource::Unknown;
        expected_source = ConfigurationSource::User;
        expected_value = "/logs/custom_connector_1";
    }
    SECTION("An invalid user value is rejected after expansion") {
        stored.value = "/invalid/${module_id}";
        stored.source = ConfigurationSource::User;
        CHECK_THROWS_AS(Everest::validate_preloaded_module_configs(ms, module_configs), Everest::EverestConfigError);
        return;
    }
    SECTION("An invalid value of unknown origin falls back to the expanded default") {
        stored.value = "/invalid/${module_id}";
        stored.source = ConfigurationSource::Unknown;
    }

    auto validated = Everest::validate_preloaded_module_configs(ms, module_configs);
    const auto& param = find_param(validated.module_configs);
    CHECK(std::get<std::string>(param.value) == expected_value);
    CHECK(param.source == expected_source);
}
