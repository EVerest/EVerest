# ftxui powers the interactive terminal status UI and is mandatory for this application. It is
# provided either by the dependency manager (EVEREST_DEPENDENCY_ENABLED_FTXUI) or, for system
# dependency builds, by find_package(ftxui 7 QUIET) in the top level CMakeLists.txt. If it is not
# available, skip only this application instead of failing the whole project configuration.
if(NOT TARGET ftxui::component)
    message(WARNING "Not building pionix_chargebridge because dependency ftxui is not available. "
            "Remove ftxui from EVEREST_EXCLUDE_DEPENDENCIES, set EVEREST_DEPENDENCY_ENABLED_FTXUI=ON "
            "or install ftxui 7 for system dependency builds.")
    return()
endif()

find_package(ryml QUIET)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)


# The config parser on its own, so the tests can feed it configs without the bridges behind it.
add_library(pionix_chargebridge_config STATIC
  src/utilities/parse_config.cpp
  src/utilities/string.cpp
  src/utilities/type_converters.cpp
)

target_link_libraries(pionix_chargebridge_config
  PUBLIC
    everest::everest_api_types
    everest::io
    ryml::ryml
)

target_include_directories(pionix_chargebridge_config
  PUBLIC include
  PUBLIC shared
)

add_executable(pionix_chargebridge
  src/everest_api/api_connector.cpp
  src/everest_api/evse_bsp_api.cpp
  src/everest_api/ovm_api.cpp
  src/everest_api/ev_bsp_api.cpp

  src/firmware_update/sync_fw_updater.cpp

  src/utilities/filesystem.cpp
  src/utilities/logging.cpp
  src/utilities/print_config.cpp
  src/utilities/print_status.cpp
  src/utilities/symlink.cpp
  src/utilities/sync_udp_client.cpp
  src/status_ui.cpp

  src/io_bridge.cpp
  src/can_bridge.cpp
  src/charge_bridge.cpp
  src/bsp_bridge.cpp
  src/heartbeat_service.cpp
  src/plc_bridge.cpp
  src/serial_bridge.cpp
  src/discovery.cpp

  main.cpp
)

target_link_libraries(pionix_chargebridge
  pionix_chargebridge_config
  everest::io
  everest::everest_api_types
  nlohmann_json::nlohmann_json
  ryml::ryml
  ftxui::component
  ftxui::dom
  ftxui::screen
)

target_include_directories(pionix_chargebridge
  PRIVATE include
  PRIVATE shared
)

set(cb_firmware_binary config/firmware/charge-bridge-fw_complete.cbfw)

add_custom_command(
  TARGET pionix_chargebridge
  POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy
  "${CMAKE_CURRENT_SOURCE_DIR}/${cb_firmware_binary}"
  "$<TARGET_FILE_DIR:pionix_chargebridge>/"
  COMMENT "Copying Pionix ChargeBridge firmware binary..."
)


if(BUILD_TESTING)
    # Most tests cover pure functions in headers; parse_config_test links the config parser, and
    # safety_flag_api_test runs the EVerest API adapters against a recorded MQTT sink.
    add_executable(pionix_chargebridge_tests
      test/bsp_status_test.cpp
      test/carrier_policy_test.cpp
      test/cb_role_test.cpp
      test/mcs_bsp_test.cpp
      test/heartbeat_reply_test.cpp
      test/mcu_uptime_test.cpp
      test/parse_config_test.cpp
      test/plc_keepalive_test.cpp
      test/safety_flag_text_test.cpp
      test/safety_flag_api_test.cpp
      test/update_refusal_test.cpp
      # The three API adapters under test in safety_flag_api_test, with the logging they print to.
      src/everest_api/evse_bsp_api.cpp
      src/everest_api/ev_bsp_api.cpp
      src/everest_api/ovm_api.cpp
      src/utilities/logging.cpp
    )

    target_include_directories(pionix_chargebridge_tests
      PRIVATE include
      PRIVATE shared
    )

    # heartbeat_reply_test pins the CbStructType message ids down with a switch that has no default
    # arm, so an enumerator added to the protocol without being added to the test's list makes that
    # switch non-exhaustive. Promoting that warning to an error here is what turns it into a gate.
    target_compile_options(pionix_chargebridge_tests PRIVATE -Werror=switch)

    target_compile_definitions(pionix_chargebridge_tests
      PRIVATE CB_CONFIG_DIR="${CMAKE_CURRENT_SOURCE_DIR}/config"
    )

    target_link_libraries(pionix_chargebridge_tests
      PRIVATE
        pionix_chargebridge_config
        GTest::gtest_main
    )

    include(GoogleTest)
    gtest_discover_tests(pionix_chargebridge_tests TEST_PREFIX "pionix_chargebridge.")
endif()

install (TARGETS pionix_chargebridge)
install (FILES "${CMAKE_CURRENT_SOURCE_DIR}/${cb_firmware_binary}" DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/chargebridge/firmware)
install (FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/config-CB-EVAL.yaml" DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/chargebridge RENAME "config-CB-EVAL.yaml-example")
install (FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/config-CB-SAT-AC.yaml" DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/chargebridge RENAME "config-CB-SAT-AC.yaml-example")
install (FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/config-CB-EVAL-EV.yaml" DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/chargebridge RENAME "config-CB-EVAL-EV.yaml-example")
install (FILES "${CMAKE_CURRENT_SOURCE_DIR}/config/config-CB-EVAL-SIM.yaml" DESTINATION ${CMAKE_INSTALL_SYSCONFDIR}/chargebridge RENAME "config-CB-EVAL-SIM.yaml-example")
