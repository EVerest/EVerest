target_sources(libocpp_unit_tests PRIVATE
    test_charging_station_base.cpp
    test_connection_failure_log.cpp
    test_connectivity_manager.cpp
    test_database_migration_files.cpp
    test_date_time.cpp
    test_json_number.cpp
    test_message_queue.cpp
    test_ocpp_logging.cpp
    test_registration_endpoints.cpp
    test_tls_curves.cpp
    test_tls_policy.cpp
    test_websocket_authorization_header.cpp
    test_websocket_receive.cpp
    test_websocket_teardown.cpp
    test_websocket_tls.cpp
    test_websocket_uri.cpp
)

target_link_libraries(libocpp_unit_tests PRIVATE OpenSSL::Crypto OpenSSL::SSL)


set(TEST_UTILS_SOURCES ${LIBOCPP_LIB_PATH}/ocpp/common/utils.cpp)

target_sources(libocpp_utils_tests PRIVATE ${TEST_UTILS_SOURCES})
