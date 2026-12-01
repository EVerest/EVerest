set(TEST_TARGET_NAME ${PROJECT_NAME}_EvseManager_tests)

set(TESTS_INCLUDE_DIR "${PROJECT_SOURCE_DIR}/tests/include")

add_executable(${TEST_TARGET_NAME})

add_dependencies(${TEST_TARGET_NAME} ${MODULE_NAME})

get_target_property(GENERATED_INCLUDE_DIR generate_cpp_files EVEREST_GENERATED_INCLUDE_DIR)

target_include_directories(${TEST_TARGET_NAME} PRIVATE
    .. ${TESTS_INCLUDE_DIR}
    ${GENERATED_INCLUDE_DIR}
    ${CMAKE_BINARY_DIR}/generated/modules/${MODULE_NAME}
)

target_sources(${TEST_TARGET_NAME} PRIVATE
    BspCapabilitiesStoreTest.cpp
    ConnectorLockConfirmationTest.cpp
    CpStateFrameEmitterTest.cpp
    EnergyTransferModesTest.cpp
    EventQueueTest.cpp
    ErrorHandlingTest.cpp
    DcSetpointTest.cpp
    IECStateMachineTest.cpp
    PpAmpacityForwarderTest.cpp
    OverVoltageMonitorTest.cpp
    PersistentStoreTest.cpp
    PowermeterLimitsTest.cpp
    PowerSupplyMeasurementWaiterTest.cpp
    RandomDelayDurationTest.cpp
    ResumeTransactionTest.cpp
    SessionLogTest.cpp
    V2gMessageTest.cpp
    VoltagePlausibilityMonitorTest.cpp
    WeldingDetectionVoltageTest.cpp
    ../CpStateFrameEmitter.cpp
    ../ErrorHandling.cpp
    ../IECStateMachine.cpp
    ../PersistentStore.cpp
    ../SessionLog.cpp
    ../backtrace.cpp
    ../energy_transfer_modes.cpp
    ../dc_setpoint.cpp
    ../powermeter_limits.cpp
    ../resume_transaction.cpp
    ../transaction_storage.cpp
    ../cable_check/PowerSupplyMeasurementWaiter.cpp
    ../over_voltage/OverVoltageMonitor.cpp
    ../voltage_plausibility/VoltagePlausibilityMonitor.cpp
    ../welding_detection/WeldingDetectionVoltage.cpp
    ../v2gMessage.cpp
)

target_compile_definitions(${TEST_TARGET_NAME} PRIVATE
    BUILD_TESTING_MODULE_EVSE_MANAGER
)

target_link_libraries(${TEST_TARGET_NAME} PRIVATE
    GTest::gmock
    GTest::gtest_main
    everest::log
    everest::framework
    everest::helpers
    pugixml::pugixml
    everest::timer
    everest::util
    sigslot
)

add_test(${TEST_TARGET_NAME} ${TEST_TARGET_NAME})
ev_register_test_target(${TEST_TARGET_NAME})

set(CHARGER_TEST_TARGET_NAME ${PROJECT_NAME}_EvseManagerCharger_tests)
add_executable(${CHARGER_TEST_TARGET_NAME})

add_dependencies(${CHARGER_TEST_TARGET_NAME} ${MODULE_NAME})

target_include_directories(${CHARGER_TEST_TARGET_NAME} PRIVATE
    .. ${TESTS_INCLUDE_DIR}
    ${GENERATED_INCLUDE_DIR}
    ${CMAKE_BINARY_DIR}/generated/modules/${MODULE_NAME}
)

target_sources(${CHARGER_TEST_TARGET_NAME} PRIVATE
    ChargerTest.cpp
    ../Charger.cpp
    ../PersistentStore.cpp
    ../resume_transaction.cpp
    ../transaction_storage.cpp
)

target_compile_definitions(${CHARGER_TEST_TARGET_NAME} PRIVATE
    BUILD_TESTING_MODULE_EVSE_MANAGER
)

target_link_libraries(${CHARGER_TEST_TARGET_NAME} PRIVATE
    GTest::gmock
    GTest::gtest_main
    everest::framework
    everest::helpers
    everest::util
    sigslot
)

add_test(${CHARGER_TEST_TARGET_NAME} ${CHARGER_TEST_TARGET_NAME})
ev_register_test_target(${CHARGER_TEST_TARGET_NAME})
