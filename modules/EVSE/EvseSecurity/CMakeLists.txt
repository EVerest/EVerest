#
# AUTO GENERATED - MARKED REGIONS WILL BE KEPT
# template version 3
#

# module setup:
#   - ${MODULE_NAME}: module name
ev_setup_cpp_module()

# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1
# insert your custom targets and additional config variables here

target_link_libraries(${MODULE_NAME}
    PRIVATE
        everest::everest_api_types
        everest::evse_security
        everest::evse_security_conversions
)

if(TARGET everest::evse_security_ctl)
    target_link_libraries(${MODULE_NAME} PRIVATE everest::evse_security_ctl)
    target_compile_definitions(${MODULE_NAME} PRIVATE LIBEVSE_SECURITY_CTL)
endif()

# ev@bcc62523-e22b-41d7-ba2f-825b493a3c97:v1

target_sources(${MODULE_NAME}
    PRIVATE
        "main/evse_securityImpl.cpp"
)

# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
# insert other things like install cmds etc here
# ev@c55432ab-152c-45a9-9d2e-7281d50c69c3:v1
