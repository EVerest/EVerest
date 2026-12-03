set(TEST_TARGET ${PROJECT_NAME}_EvController_tests)
add_executable(${TEST_TARGET})

# Depend on module build so ev-cli has generated Conf + Intf headers
add_dependencies(${TEST_TARGET} ${MODULE_NAME})
get_target_property(GENERATED_INCLUDE_DIR generate_cpp_files EVEREST_GENERATED_INCLUDE_DIR)
target_include_directories(${TEST_TARGET} PRIVATE
    ..                                                  # module root (FsmContext.hpp etc.)
    ${GENERATED_INCLUDE_DIR}                            # framework-generated common headers
    ${CMAKE_BINARY_DIR}/generated/modules/${MODULE_NAME} # module-specific generated headers (Conf, *Intf)
)

target_include_directories(${TEST_TARGET} SYSTEM PRIVATE ${PROJECT_SOURCE_DIR}/tests/include)

target_sources(${TEST_TARGET} PRIVATE
    ../EvController.cpp
    ../ev_manager/ev_managerImpl.cpp
    InletLockTest.cpp
    ../main/InletLock.cpp
    ../main/InletLockPeer.cpp
    StartRulesTest.cpp
    PilotStartTest.cpp
    EventsTest.cpp
    EveryEventKindTest.cpp
    StateTransitionsTest.cpp
    AcLimitTest.cpp
    ExternalSocTest.cpp
    SocIntegratorTest.cpp
    PowerFlowTest.cpp
    IsoEvCapabilitiesTest.cpp
    BcbTogglingTest.cpp
    PausedResumeGateTest.cpp
    CurvePlayerTest.cpp
    RampInterpolatorTest.cpp
    TimerFdFlushTest.cpp
    SilentFailureFixesTest.cpp
    CommandRouterTest.cpp
    PatchCarTest.cpp
    SessionEndTest.cpp
    IsoSessionTest.cpp
    RuntimeTickTimerTest.cpp
    ShippedCarsTest.cpp
    PeerMocks.cpp
    PublisherSink.cpp
    TimerSink.cpp
    ../main/EventDispatch.cpp
    ../main/Events.cpp
    ../main/FsmContext.cpp
    ../main/PowerFlow.cpp
    ../main/IsoSession.cpp
    ../main/StateBase.cpp
    ../main/states/Disabled.cpp
    ../main/states/Unplugged.cpp
    ../main/states/AcBasic.cpp
    ../main/states/Plugged.cpp
    ../main/states/SlacMatching.cpp
    ../main/states/V2GNegotiating.cpp
    ../main/states/BcbToggling.cpp
    ../main/states/Charging.cpp
    ../main/states/ChargingPwmPaused.cpp
    ../main/states/Paused.cpp
    ../main/states/Done.cpp
    ../main/states/Stopping.cpp
    ../main/states/ChargerFault.cpp
    ../main/states/Faulted.cpp
    ../main/RampInterpolator.cpp
    ../main/CurvePlayer.cpp
    ../main/SocIntegrator.cpp
    # The event loop and the two subscription registrars it calls. Without these the tests can
    # only ever exercise copies of the runtime's composition.
    ../main/EvCtlRuntime.cpp
    ../main/CommandRouter.cpp
    ../main/PeerSubscriptions.cpp)
target_compile_definitions(${TEST_TARGET} PRIVATE BUILD_TESTING_MODULE_EV_CONTROLLER
    EVEREST_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    POWER_FLOW_DIAGRAM="${CMAKE_CURRENT_SOURCE_DIR}/../docs/images/state_machine_power_flow.mmd")
# Wrap libstdc++ steady_clock::now only in the test executable for controlled-clock cases.
target_link_options(${TEST_TARGET} PRIVATE "-Wl,--wrap=_ZNSt6chrono3_V212steady_clock3nowEv")
target_link_libraries(${TEST_TARGET}
    PRIVATE everest::framework everest::log everest::util everest::everest_api_module_helpers everest::everest_api_types
            everest::io everest::iso15118_ev everest::iso15118_ev_session
            Catch2::Catch2WithMain Threads::Threads)

if (NOT DISABLE_EDM)
    list(APPEND CMAKE_MODULE_PATH ${CPM_PACKAGE_catch2_SOURCE_DIR}/extras)
    include(Catch)
    catch_discover_tests(${TEST_TARGET})
else ()
    add_test(${TEST_TARGET} ${TEST_TARGET})
endif ()
ev_register_test_target(${TEST_TARGET})

# IsoSession on the fake Controller: the seam links in place of the library's Controller, so this
# needs its own binary.
set(ISO_SESSION_TEST_TARGET ${PROJECT_NAME}_EvController_iso_session_tests)
add_executable(${ISO_SESSION_TEST_TARGET})
add_dependencies(${ISO_SESSION_TEST_TARGET} ${MODULE_NAME})
target_include_directories(${ISO_SESSION_TEST_TARGET} PRIVATE
    ..
    ${GENERATED_INCLUDE_DIR}
    ${CMAKE_BINARY_DIR}/generated/modules/${MODULE_NAME}
)
target_sources(${ISO_SESSION_TEST_TARGET} PRIVATE
    IsoSessionFakeTest.cpp
    ../main/IsoSession.cpp
    ../main/Events.cpp
)
target_link_libraries(${ISO_SESSION_TEST_TARGET}
    PRIVATE everest::framework everest::log everest::util everest::everest_api_types everest::iso15118_ev
            everest::iso15118_ev_session everest::iso15118_ev_fake_controller Catch2::Catch2WithMain Threads::Threads)
if (NOT DISABLE_EDM)
    catch_discover_tests(${ISO_SESSION_TEST_TARGET})
else ()
    add_test(${ISO_SESSION_TEST_TARGET} ${ISO_SESSION_TEST_TARGET})
endif ()
ev_register_test_target(${ISO_SESSION_TEST_TARGET})
