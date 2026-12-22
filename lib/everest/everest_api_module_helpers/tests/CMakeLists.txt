set(COMM_CHECK_TEST_TARGET_NAME everest_api_module_helpers_comm_check_tests)

add_executable(${COMM_CHECK_TEST_TARGET_NAME}
  comm_check_handler.cpp
)

target_link_libraries(${COMM_CHECK_TEST_TARGET_NAME} PRIVATE
  GTest::gtest_main
  everest::everest_api_module_helpers
)

add_test(${COMM_CHECK_TEST_TARGET_NAME} ${COMM_CHECK_TEST_TARGET_NAME})

set(MQTT_PROVIDER_TEST_TARGET_NAME everest_api_module_helpers_mqtt_provider_tests)

add_executable(${MQTT_PROVIDER_TEST_TARGET_NAME}
  mqtt_provider_publish.cpp
)

target_link_libraries(${MQTT_PROVIDER_TEST_TARGET_NAME} PRIVATE
  GTest::gtest_main
  everest::everest_api_module_helpers
)

add_test(${MQTT_PROVIDER_TEST_TARGET_NAME} ${MQTT_PROVIDER_TEST_TARGET_NAME})

set(API_REQUEST_TEST_TARGET_NAME everest_api_module_helpers_api_request_tests)

add_executable(${API_REQUEST_TEST_TARGET_NAME}
  api_request.cpp
)

target_link_libraries(${API_REQUEST_TEST_TARGET_NAME} PRIVATE
  GTest::gtest_main
  everest::everest_api_module_helpers
)

add_test(${API_REQUEST_TEST_TARGET_NAME} ${API_REQUEST_TEST_TARGET_NAME})
# a handler that runs on the receiving thread again makes the tests wait instead of fail
set_tests_properties(${API_REQUEST_TEST_TARGET_NAME} PROPERTIES TIMEOUT 120)
