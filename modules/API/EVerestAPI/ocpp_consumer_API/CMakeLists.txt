#
# AUTO GENERATED - MARKED REGIONS WILL BE KEPT
# template version 7
#

# module setup:
#   - ${MODULE_NAME}: module name
ev_setup_cpp_module()

# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1
# insert your custom targets and additional config variables here

target_compile_options(${MODULE_NAME}
  PUBLIC  -Wall -Wextra -pedantic -Werror=switch)

target_link_libraries(${MODULE_NAME}
  PRIVATE
    atomic
    everest::everest_api_types
    everest::everest_api_module_helpers
)
# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1

target_sources(${MODULE_NAME}
    PRIVATE
        "main/ocpp_data_transferImpl.cpp"
        "remote_start_validator/ocpp_remote_start_validatorImpl.cpp"
        "generic_error/generic_errorImpl.cpp"
)

# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
# insert other things like install cmds etc here
# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
