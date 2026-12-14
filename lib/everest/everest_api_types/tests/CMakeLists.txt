set(TEST_TARGET_NAME ${PROJECT_NAME}_API_serialize_tests)

add_executable(${TEST_TARGET_NAME})

####################### Testing types/*.yaml file hashes against expected values
set(EXPECTED_TYPE_HASHES_CSV "${CMAKE_CURRENT_SOURCE_DIR}/expected_types_file_hashes.csv")
set(ACTUAL_TYPE_HASHES_CSV ${CMAKE_BINARY_DIR}/generated/lib/everest/everest_api_types/tests/actual_types_file_hashes.csv)
file(GLOB ALL_TYPE_FILES "${PROJECT_SOURCE_DIR}/types/*")

set(GENERATE_ACTUAL_TYPE_HASHES_CMD ${CMAKE_CURRENT_SOURCE_DIR}/manual_tests/source_file_hash_check/create_file_hashes.cmake)
set(VERIFY_TYPE_HASHES_CMD ${CMAKE_CURRENT_SOURCE_DIR}/manual_tests/source_file_hash_check/verify_file_hashes.cmake)

add_custom_command(
  OUTPUT ${ACTUAL_TYPE_HASHES_CSV}
  COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_CSV=${EXPECTED_TYPE_HASHES_CSV}
        -DPROJECT_SRC_FOLDER=${PROJECT_SOURCE_DIR}
        -DACTUAL_CSV=${ACTUAL_TYPE_HASHES_CSV}
        -P ${GENERATE_ACTUAL_TYPE_HASHES_CMD}
  # On mismatch: Print a warning during configuration/build time
  COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_CSV=${EXPECTED_TYPE_HASHES_CSV}
        -DACTUAL_CSV=${ACTUAL_TYPE_HASHES_CSV}
        -P ${VERIFY_TYPE_HASHES_CMD}
  DEPENDS ${GENERATE_ACTUAL_TYPE_HASHES_CMD} ${VERIFY_TYPE_HASHES_CMD} ${EXPECTED_TYPE_HASHES_CSV} ${ALL_TYPE_FILES}
  COMMENT "Generating ${ACTUAL_TYPE_HASHES_CSV} from source files..."
)

add_custom_target(generate_actual_hash_csv ALL
    DEPENDS ${ACTUAL_TYPE_HASHES_CSV}
)

####################### Testing interfaces/*.yaml file hashes against expected values
set(EXPECTED_IFC_HASHES_CSV "${CMAKE_CURRENT_SOURCE_DIR}/expected_interfaces_file_hashes.csv")
set(ACTUAL_IFC_HASHES_CSV ${CMAKE_BINARY_DIR}/generated/lib/everest/everest_api_types/tests/actual_interfaces_file_hashes.csv)
file(GLOB ALL_IFC_FILES "${PROJECT_SOURCE_DIR}/interfaces/*")

set(GENERATE_ACTUAL_IFC_HASHES_CMD ${CMAKE_CURRENT_SOURCE_DIR}/manual_tests/source_file_hash_check/create_file_hashes.cmake)
set(VERIFY_IFC_HASHES_CMD ${CMAKE_CURRENT_SOURCE_DIR}/manual_tests/source_file_hash_check/verify_file_hashes.cmake)

add_custom_command(
  OUTPUT ${ACTUAL_IFC_HASHES_CSV}
  COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_CSV=${EXPECTED_IFC_HASHES_CSV}
        -DPROJECT_SRC_FOLDER=${PROJECT_SOURCE_DIR}
        -DACTUAL_CSV=${ACTUAL_IFC_HASHES_CSV}
        -P ${GENERATE_ACTUAL_IFC_HASHES_CMD}
  # On mismatch: Print a warning during configuration/build time
  COMMAND ${CMAKE_COMMAND}
        -DEXPECTED_CSV=${EXPECTED_IFC_HASHES_CSV}
        -DACTUAL_CSV=${ACTUAL_IFC_HASHES_CSV}
        -P ${VERIFY_IFC_HASHES_CMD}
  DEPENDS ${GENERATE_ACTUAL_IFC_HASHES_CMD} ${VERIFY_IFC_HASHES_CMD} ${EXPECTED_IFC_HASHES_CSV} ${ALL_IFC_FILES}
  COMMENT "Generating ${ACTUAL_IFC_HASHES_CSV} from source files..."
)

add_custom_target(generate_actual_type_hash_csv ALL
    DEPENDS ${ACTUAL_TYPE_HASHES_CSV}
)

add_custom_target(generate_actual_ifc_hash_csv ALL
    DEPENDS ${ACTUAL_IFC_HASHES_CSV}
)

# configure the gtest with the filenames containing the file hashess
target_compile_definitions(${TEST_TARGET_NAME} PRIVATE
  EXPECTED_TYPE_FILE_HASHES_CSV_PATH="${EXPECTED_TYPE_HASHES_CSV}"
  ACTUAL_TYPE_FILE_HASHES_CSV_PATH="${ACTUAL_TYPE_HASHES_CSV}"
  EXPECTED_IFC_FILE_HASHES_CSV_PATH="${EXPECTED_IFC_HASHES_CSV}"
  ACTUAL_IFC_FILE_HASHES_CSV_PATH="${ACTUAL_IFC_HASHES_CSV}"
  EVEREST_API_SPEC_DIR="${PROJECT_SOURCE_DIR}/docs/source/reference/EVerest_API"
)

####################### GTest and automatic (de-)serialization tests

set(INCLUDE_DIR
  "${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/include"
  "${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests"
)

target_include_directories(${TEST_TARGET_NAME} PUBLIC
  ${INCLUDE_DIR}
)

target_sources(${TEST_TARGET_NAME} PRIVATE
  manual_tests/serialization/generic.hpp
  manual_tests/serialization/generic.cpp
  manual_tests/serialization/ocpp_device_model.cpp
  manual_tests/serialization/auth.cpp
  manual_tests/serialization/date_time.cpp
  manual_tests/serialization/dc_external_derate.cpp
  manual_tests/serialization/energy.cpp
  manual_tests/serialization/error_history.cpp
  manual_tests/serialization/evse_board_support.cpp
  manual_tests/serialization/evse_manager.cpp
  manual_tests/serialization/evse_manager_enable_disable.cpp
  manual_tests/serialization/powermeter.cpp
  manual_tests/serialization/strict_inputs.cpp
  manual_tests/serialization/telemetry.cpp
  manual_tests/source_file_hash_check/source_file_hash_check.cpp
  manual_tests/spec_check/e2m_channel_depth.cpp
  manual_tests/spec_check/ocpp_device_model_examples.cpp
)

target_link_libraries(${TEST_TARGET_NAME} PRIVATE
  GTest::gmock
  GTest::gtest_main
  everest::log
  everest::framework
  everest::everest_api_types
)

add_test(${TEST_TARGET_NAME} ${TEST_TARGET_NAME})

file(GLOB API_FILES CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/include/everest_api_types/*/API.hpp)
file(GLOB TEST_GENERATOR_PY_FILES ${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests/test_file_autogenerator/*.py)
set (TEST_DISABLE_FILE ${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests/test_file_autogenerator/disable.csv)
set (TEST_DATE_TIME_FIELDS_FILE ${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests/test_file_autogenerator/date_time_fields.csv)
set (TEST_JSON_OBJECT_FIELDS_FILE ${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests/test_file_autogenerator/json_object_fields.csv)
set (SERIALIZATION_TEST_HELPERS_HPP ${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests/SerializationTestHelpers.hpp)

set(GENERATED_TESTS_LOCATION ${CMAKE_BINARY_DIR}/generated/lib/everest/everest_api_types/tests/)

#update tests on api file change

set(
    GENERATE_COMMAND
    ${Python3_EXECUTABLE} -B "${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests/test_file_autogenerator/main.py"
     "${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/include/"
     "${PROJECT_SOURCE_DIR}/lib/everest/everest_api_types/tests/"
     "${TEST_DISABLE_FILE}"
     "${GENERATED_TESTS_LOCATION}"
     "${TEST_DATE_TIME_FIELDS_FILE}"
     "${TEST_JSON_OBJECT_FIELDS_FILE}"
)

execute_process(
    COMMAND ${GENERATE_COMMAND}
    RESULT_VARIABLE GENERATE_TESTS_RESULT
)
if(NOT GENERATE_TESTS_RESULT EQUAL 0)
    message(FATAL_ERROR
        "Failed to generate the API serialization tests (exit code: ${GENERATE_TESTS_RESULT})")
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${API_FILES}
    ${TEST_GENERATOR_PY_FILES}
    ${TEST_DISABLE_FILE}
    ${TEST_DATE_TIME_FIELDS_FILE}
    ${TEST_JSON_OBJECT_FIELDS_FILE}
    ${SERIALIZATION_TEST_HELPERS_HPP}
)

add_dependencies(${TEST_TARGET_NAME} generate_actual_hash_csv generate_actual_ifc_hash_csv)

add_subdirectory(${GENERATED_TESTS_LOCATION} ${GENERATED_TESTS_LOCATION})
