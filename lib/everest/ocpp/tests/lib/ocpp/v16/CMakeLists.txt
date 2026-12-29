target_include_directories(libocpp_unit_tests PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}/../common/mocks
)

target_sources(libocpp_unit_tests PRIVATE
        v2config/memory_storage.cpp
        v2config/test_california_pricing.cpp
        v2config/test_config.cpp
        v2config/test_core.cpp
        v2config/test_custom.cpp
        v2config/test_firmware_management.cpp
        v2config/test_internal.cpp
        v2config/test_local_auth_list.cpp
        v2config/test_pnc.cpp
        v2config/test_security.cpp
        v2config/test_smart_charging.cpp
        v2config/test_integrity.cpp
        v2config/test_legacy_key_override.cpp
        v2config/test_user_config.cpp
        profile_tests_common.cpp
        profile_testsA.cpp
        profile_testsB.cpp
        profile_testsC.cpp
        test_database_migration_files.cpp
        test_smart_charging_handler.cpp
        database_tests.cpp
        test_message_queue.cpp
        test_charge_point_state_machine.cpp
        test_composite_schedule.cpp
        test_charge_point_connectivity.cpp
        test_devicemodel_connectivity.cpp
        test_charge_point_status_notification.cpp
        test_charge_point_suspend_reason.cpp
        test_charge_point_malformed_call.cpp
        test_charge_point_malformed_call_result.cpp
        test_charge_point_stop_transaction_auth_cache.cpp
        test_charge_point_change_configuration.cpp
        test_charge_point_firmware_status.cpp
        test_charge_point_boot_notification.cpp
        test_charge_point_firmware_connectors.cpp
        test_charge_point_profile_switch.cpp
        test_charge_point_remote_start_charging_profile.cpp
        test_charge_point_certificate_tasks.cpp
        test_config_validation.cpp
        utils_tests.cpp
        test_configuration.cpp
        test_custom_key_hooks.cpp
        test_utils.cpp
        test_variable_resolver.cpp
        test_known_keys_yaml.cpp
        test_message_from_json.cpp
        test_transaction_handler.cpp
)

# Copy the json files used for testing to the destination directory
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/json DESTINATION ${TEST_PROFILES_LOCATION_V16})
