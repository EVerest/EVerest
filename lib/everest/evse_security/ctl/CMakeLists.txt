# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
#
# Optional CTL (Certificate Trust List) support for evse_security.
# Only included when LIBEVSE_SECURITY_CTL is ON (see top-level CMakeLists.txt).
 
add_library(evse_security_ctl)
add_library(everest::evse_security_ctl ALIAS evse_security_ctl)
 
target_sources(evse_security_ctl
    PRIVATE
        load_ctl.cpp
        openssl_ASN1_ctl.cpp
        sync.cpp
        state_file.cpp
)
 
target_include_directories(evse_security_ctl
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:include>
)
 
target_link_libraries(evse_security_ctl
    PUBLIC
        evse_security
    PRIVATE
        OpenSSL::Crypto
)
 
target_compile_features(evse_security_ctl PUBLIC cxx_std_17)
set_target_properties(evse_security_ctl PROPERTIES POSITION_INDEPENDENT_CODE ON)


if(DEFINED nlohmann_json_SOURCE_DIR)
    target_include_directories(evse_security_ctl PRIVATE
        "${nlohmann_json_SOURCE_DIR}/include")
elseif(EXISTS "${CMAKE_BINARY_DIR}/_deps/nlohmann_json-src/include")
    target_include_directories(evse_security_ctl PRIVATE
        "${CMAKE_BINARY_DIR}/_deps/nlohmann_json-src/include")
else()
    message(FATAL_ERROR "nlohmann_json not found — check framework/CMakeLists.txt FetchContent")
endif()

if(LIBEVSE_CRYPTO_SUPPLIER_OPENSSL)
    target_compile_definitions(evse_security_ctl PRIVATE LIBEVSE_CRYPTO_SUPPLIER_OPENSSL)
endif()

install(
    TARGETS evse_security_ctl
    EXPORT everest-base-targets
    LIBRARY
)
 
# Only the public header is installed
install(
    FILES sync.hpp
    DESTINATION include/ctl
)
 