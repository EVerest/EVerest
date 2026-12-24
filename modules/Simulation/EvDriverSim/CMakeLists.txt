#
# AUTO GENERATED - MARKED REGIONS WILL BE KEPT
# template version 7
#

# module setup:
#   - ${MODULE_NAME}: module name
ev_setup_cpp_module()

# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1
# insert your custom targets and additional config variables here
# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1

target_sources(${MODULE_NAME}
    PRIVATE
        "board_support/ev_board_supportImpl.cpp"
        "inlet_lock/connector_lockImpl.cpp"
)

# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
target_sources(${MODULE_NAME} PRIVATE main/PilotGate.cpp main/WorldFaults.cpp main/ScenarioRunner.cpp)
target_link_libraries(${MODULE_NAME} PRIVATE everest::everest_api_module_helpers everest::everest_api_types everest::util
    Threads::Threads)
if (BUILD_TESTING)
    add_subdirectory(tests)
endif ()
# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
