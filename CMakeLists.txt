cmake_minimum_required(VERSION 3.16)

project(everest-core
    VERSION 2027.04.0
    DESCRIPTION "The open operating system for e-mobility charging stations"
	LANGUAGES CXX C
)

# CMake creates this cache entry empty unless -D or the environment variable of the same name sets it
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND "$CACHE{CMAKE_EXPORT_COMPILE_COMMANDS}" STREQUAL "")
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON CACHE BOOL "Write compile_commands.json, used by clang-tidy and clangd" FORCE)
endif()

find_package(everest-cmake 0.9
    COMPONENTS bundling
    PATHS ../everest-cmake
    NO_DEFAULT_PATH
)
find_package(everest-cmake 0.9
    COMPONENTS bundling
)

if (NOT everest-cmake_FOUND)
    message(STATUS "Retrieving everest-cmake using FetchContent")
    include(FetchContent)
    FetchContent_Declare(
        everest-cmake
        GIT_REPOSITORY https://github.com/EVerest/everest-cmake.git
        GIT_TAG        22049a66a67ced7863a94d8310dd27c31e12618b # v0.9.0
    )
    FetchContent_MakeAvailable(everest-cmake)
    set(everest-cmake_DIR "${everest-cmake_SOURCE_DIR}")
    set(everest-cmake_FIND_COMPONENTS "bundling")
    include("${everest-cmake_SOURCE_DIR}/everest-cmake-config.cmake")
endif()

# make own cmake modules available
list(INSERT CMAKE_MODULE_PATH 0 "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# test whether linking with libatomic is required on some platforms
include(CheckAtomic)
if(HAVE_CXX_ATOMICS_WITH_LIB OR HAVE_CXX_ATOMICS64_WITH_LIB)
    set(ATOMIC_LIBS "atomic")
else()
    set(ATOMIC_LIBS "")
endif()

# test whether we are building on a musl based system.
# On these we need to increase the stack size as it is very low by default
option(USING_MUSL "Using musl" OFF)
find_program(LDD_EXECUTABLE ldd)
find_program(LS_EXECUTABLE ls)
if(LDD_EXECUTABLE AND LS_EXECUTABLE)
    # we use ls as a testing executable as it is very likely to exist on any system. ldd prints the dynamic linked libraries
    # of the given executable, if musl is used it will print it as a linked object
    execute_process(COMMAND ${LDD_EXECUTABLE} ${LS_EXECUTABLE} OUTPUT_VARIABLE LDD_LS_OUTPUT ERROR_QUIET)
    if(LDD_LS_OUTPUT MATCHES "musl")
        message(STATUS "MUSL detected, increasing stack size to 8MiB")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -Wl,-z,stack-size=8388608")
        set(USING_MUSL ON)
    endif()
else()
    if(NOT LDD_EXECUTABLE)
        message(WARNING "ldd not found, skipping musl detection")
    endif()
    if(NOT LS_EXECUTABLE)
        message(WARNING "ls not found, skipping musl detection")
    endif()
endif()

option(CREATE_SYMLINKS "Create symlinks to javascript modules and auxillary files - for development purposes" OFF)
option(ISO15118_2_GENERATE_AND_INSTALL_CERTIFICATES "Automatically generate and install certificates for development purposes" ON)
option(EEBUS_GENERATE_AND_INSTALL_CERTIFICATES "Automatically generate and install certificates for development purposes" OFF)
option(EVEREST_ENABLE_RUN_SCRIPT_GENERATION "Enables the generation of run scripts (convenience scripts for starting available configurations)" ON)
option(EVEREST_BUILD_DOCS "Build EVerest documentation" OFF)
option(EVEREST_SKIP_BUILD_API_DOC "Skip building the async API html doc for the EVerest API" OFF)
option(${PROJECT_NAME}_BUILD_TESTING "Build unit tests, used if included as dependency" OFF)
option(BUILD_TESTING "Build unit tests, used if standalone project" OFF)
option(EVEREST_ENABLE_COMPILE_WARNINGS "Enable compile warnings set in the EVEREST_COMPILE_OPTIONS flag" OFF)
option(EVEREST_ENABLE_GLOBAL_COMPILE_WARNINGS "Enable compile warnings set in the EVEREST_COMPILE_OPTIONS flag globally" OFF)
option(EVEREST_ENABLE_DEBUG_BUILD "Enable debug build" OFF)
# When ON: enables compiler coverage flags where supported, defines EVEREST_COVERAGE_ENABLED for
# code that must only run under instrumentation (see helpers coverage helpers), and wires CTest
# coverage targets in test CMake files. Does not control whether library unit tests are built;
# that remains BUILD_TESTING / EVEREST_TEST_PACKAGES. Python integration tests that spawn
# the manager should use EverestCore so each run sets GCOV_PREFIX under a private workspace—parallel
# pytest workers would otherwise clobber shared .gcda files in the build tree.
option(EVEREST_ENABLE_COVERAGE "Enable code coverage instrumentation and coverage targets" OFF)
option(EVEREST_BUILD_APPLICATIONS "Build applications like drivers for the EVerest stable API" ON)
set(EVEREST_PACKAGES "base;iso15118;ocpp;core;runtime" CACHE STRING
    "Packages built from this tree (base, iso15118, ocpp, core, runtime); the others are taken from an installed prefix")
set(EVEREST_TEST_PACKAGES "base;iso15118;ocpp;core;runtime" CACHE STRING
    "Packages whose tests are built when BUILD_TESTING is on")
# Also declared by everest-framework, but everest-generate.cmake reads it before
# that subdirectory is added, so a -D would only be seen as a raw cache entry.
option(EVEREST_ENABLE_RS_SUPPORT "Enable everestrs for Rust modules" OFF)
# list of compile options that are passed to modules if EVEREST_ENABLE_COMPILE_WARNINGS=ON
# generated code has functions often not used
set(EVEREST_COMPILE_OPTIONS "-Wall;-Wno-unused-function" CACHE STRING "A list of compile options used for building modules")
if(EVEREST_ENABLE_GLOBAL_COMPILE_WARNINGS)
    add_compile_options(${EVEREST_COMPILE_OPTIONS})
endif()
if((${CMAKE_PROJECT_NAME} STREQUAL ${PROJECT_NAME} OR ${PROJECT_NAME}_BUILD_TESTING) AND BUILD_TESTING)
    set(EVEREST_BUILD_TESTING ON)
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/compat/removed-options.cmake)
include(ev-packages)
# This is a flag for building development tests, but not necessarily to run them, for expample in case
# tests requires hardware.
option(BUILD_DEV_TESTS "Build dev tests" OFF)

if(EVEREST_BUILD_CORE OR EVEREST_BUILD_RUNTIME)
    ev_setup_cmake_variables_python_wheel()
    option(${PROJECT_NAME}_INSTALL_EV_CLI_IN_PYTHON_VENV "Install ev-cli in python venv instead of using system" ON)
endif()

if(EVEREST_BUILD_CORE OR EVEREST_BUILD_RUNTIME OR NOT DISABLE_EDM)
    set(${PROJECT_NAME}_PYTHON_VENV_PATH "${CMAKE_BINARY_DIR}/venv" CACHE PATH "Path to python venv")
    ev_setup_python_executable(
        USE_PYTHON_VENV ${${PROJECT_NAME}_USE_PYTHON_VENV}
        PYTHON_VENV_PATH ${${PROJECT_NAME}_PYTHON_VENV_PATH}
    )
endif()

# Already include CTest here to allow it to find tests defined in subdirectories like lib and modules
if(EVEREST_BUILD_TESTING)
    include(CTest)

    if (NOT CMAKE_BUILD_TYPE)
        if(EVEREST_ENABLE_DEBUG_BUILD)
            set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
        else()
            set(CMAKE_BUILD_TYPE MinSizeRel CACHE STRING "Build type" FORCE)
        endif()
    endif()
endif()

include(ev-define-dependency)
include(ev-packaging)

if(EVEREST_BUILD_CORE OR EVEREST_BUILD_RUNTIME)
    include("module-dependencies.cmake")
elseif(NOT DEFINED ISO15118_BUILD_EV_SIDE)
    # not cached by option(), so adding core later still enables the EV side
    set(ISO15118_BUILD_EV_SIDE OFF)
endif()

# this policy allows us to continue using the removed FindBoost module for now
if(POLICY CMP0167)
    cmake_policy(SET CMP0167 OLD)
endif()

if(EVEREST_BUILD_CORE OR EVEREST_BUILD_RUNTIME)
  find_package(Boost
      COMPONENTS
          filesystem
          program_options
          thread
      REQUIRED
  )

  include(compatibility/boost)
endif()

set(everest-framework_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}/lib/everest/framework)
set(everest-framework_BINARY_DIR ${CMAKE_BINARY_DIR}/lib/everest/framework)
set(EVEREST_SCHEMA_DIR ${everest-framework_SOURCE_DIR}/schemas)
include(${CMAKE_CURRENT_SOURCE_DIR}/lib/everest/sqlite/cmake/CollectMigrationFiles.cmake)
if(NOT DEFINED EVEREST_ENABLE_PY_SUPPORT)
    set(EVEREST_ENABLE_PY_SUPPORT ON CACHE BOOL "Enable EVerest Python support" FORCE)
endif()

if(NOT DISABLE_EDM)
    # FIXME (aw): this implicit definition for child projects is hacky
    set(THIRD_PARTY_APP_DST "${CMAKE_INSTALL_LIBEXECDIR}/everest/3rd_party")

    # edm
    add_subdirectory(applications/dependency_manager)
    if(GRPC_EDM)
        enable_language(ASM)
    endif()

    evc_setup_edm()

    if(EVEREST_DEPENDENCY_ENABLED_SDBUS_CPP AND NOT TARGET SDBusCpp::sdbus-c++)
        add_library(SDBusCpp::sdbus-c++ ALIAS sdbus-c++)
    endif()

    # ev-cli and everest-testing
    if(EVEREST_BUILD_CORE OR EVEREST_BUILD_RUNTIME)
        add_subdirectory(applications/utils)
    endif()
else()
    if(EVEREST_BUILD_CORE OR EVEREST_BUILD_RUNTIME)
        find_package(PalSigslot REQUIRED)
        if(EVEREST_DEPENDENCY_ENABLED_LIBNFC_NCI)
            find_package(libnfc-nci REQUIRED)
        endif()
        find_package(pugixml REQUIRED)
        find_package(CURL 7.84.0 REQUIRED)
        find_package(ftxui 7 QUIET) # optional, if not available BringUp module will not be built
        if(EVEREST_DEPENDENCY_ENABLED_SDBUS_CPP)
            find_package(sdbus-c++ REQUIRED)
        endif()

        # modules consume these directly; the libraries find their own
        # external dependencies in their respective CMakeLists.txt
        find_package(ryml REQUIRED)
        find_package(nlohmann_json REQUIRED)
        find_package(fmt REQUIRED)
        find_package(date REQUIRED)
        find_package(OpenSSL 3 REQUIRED)
    endif()
endif()

# test frameworks for every package's tests; with EDM they come from dependencies.yaml
if(EVEREST_BUILD_TESTING)
    if(DISABLE_EDM)
        include(FetchContent)
        set(INSTALL_GTEST OFF CACHE BOOL "Install googletest")
        FetchContent_Declare(googletest
            URL https://github.com/google/googletest/archive/refs/tags/v1.18.0.zip)
        FetchContent_Declare(Catch2
            GIT_REPOSITORY https://github.com/catchorg/Catch2.git
            GIT_TAG v3.16.1)
        FetchContent_MakeAvailable(googletest Catch2)
        list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
    else()
        list(APPEND CMAKE_MODULE_PATH "${CPM_PACKAGE_catch2_SOURCE_DIR}/extras")
    endif()
endif()

if(EVEREST_BUILD_BASE OR EVEREST_BUILD_OCPP OR EVEREST_BUILD_RUNTIME)
    find_package(SQLite3 REQUIRED)
    if(NOT TARGET SQLite3::SQLite3) # CMake < 4.3
        set_target_properties(SQLite::SQLite3 PROPERTIES IMPORTED_GLOBAL TRUE)
        add_library(SQLite3::SQLite3 ALIAS SQLite::SQLite3)
    endif()
endif()

if(NOT EVEREST_BUILD_BASE AND NOT EVEREST_PACKAGES STREQUAL "")
    find_package(everest-base ${PROJECT_VERSION} REQUIRED)
endif()
if(EVEREST_BUILD_RUNTIME AND NOT EVEREST_BUILD_ISO15118)
    find_package(everest-iso15118 ${PROJECT_VERSION} REQUIRED)
endif()
if(EVEREST_BUILD_RUNTIME AND NOT EVEREST_BUILD_OCPP)
    find_package(everest-ocpp ${PROJECT_VERSION} REQUIRED)
endif()
if(EVEREST_BUILD_RUNTIME AND NOT EVEREST_BUILD_CORE)
    find_package(everest-core ${PROJECT_VERSION} REQUIRED)
endif()

if(EVEREST_BUILD_DOCS)
    add_subdirectory(docs)
endif()

if(EVEREST_BUILD_CORE)
    include(ev-project-bootstrap)
elseif(NOT EVEREST_BUILD_RUNTIME)
    include(ev-targets)
endif()

add_subdirectory(lib)

if(EVEREST_BUILD_CORE)
    ev_add_project()
elseif(EVEREST_BUILD_RUNTIME)
    add_subdirectory(modules)
endif()

if(DISABLE_EDM)
    ev_install_library_packages()
endif()

if(EVEREST_BUILD_CORE AND DISABLE_EDM)
    ev_install_project()
endif()

if(EVEREST_BUILD_RUNTIME)
    if (ISO15118_2_GENERATE_AND_INSTALL_CERTIFICATES)
        # the ISO 15118 modules load this PKI for TLS and Plug and Charge
        get_property(EVEREST_BUILT_MODULES GLOBAL PROPERTY EVEREST_MODULES)
        set(ISO15118_PKI_MODULES EvController Ev15118 Evse15118D20)
        set(ISO15118_PKI_NEEDED OFF)
        foreach(module IN LISTS ISO15118_PKI_MODULES)
            if(module IN_LIST EVEREST_BUILT_MODULES)
                set(ISO15118_PKI_NEEDED ON)
            endif()
        endforeach()
        # packaging builds (Yocto) set DISABLE_EDM and must not ship the development private keys
        if(NOT DISABLE_EDM AND ISO15118_PKI_NEEDED)
            # Run a build-tree copy so CSRs and other intermediate files stay out of the source tree.
            set(DEV_PKI_WORKING_DIR "${CMAKE_CURRENT_BINARY_DIR}/iso15118-pki")
            set(DEV_PKI_INSTALL_DIR "${PROJECT_SOURCE_DIR}")
            include("${PROJECT_SOURCE_DIR}/cmake/iso15118-dev-pki.cmake")
        elseif(DISABLE_EDM)
            message(STATUS "ISO 15118-2 development certificates not generated: DISABLE_EDM is set (packaging build)")
        else()
            list(JOIN ISO15118_PKI_MODULES ", " ISO15118_PKI_MODULE_NAMES)
            message(STATUS "ISO 15118-2 development certificates not generated: none of ${ISO15118_PKI_MODULE_NAMES} is built")
        endif()
        file(TOUCH config/certs/ca/mf/MF_ROOT_CA.pem)
    else()
        message(STATUS "ISO 15118-2 development certificates not generated: ISO15118_2_GENERATE_AND_INSTALL_CERTIFICATES is OFF")
    endif()

    # config
    # FIXME (aw): this should be optional
    add_subdirectory(config)

    if(EVEREST_BUILD_APPLICATIONS)
      add_subdirectory(applications)
    endif()
endif()

# build doxygen documentation if doxygen is available
find_package(Doxygen)
if(DOXYGEN_FOUND)
    set( DOXYGEN_OUTPUT_DIRECTORY dist/docs )
    doxygen_add_docs(doxygen-${PROJECT_NAME} everest.js include lib src)
endif()

# testing
if(EVEREST_BUILD_TESTING)
    if(EVEREST_TEST_CORE)
        add_subdirectory(types)
    endif()
    if(EVEREST_TEST_RUNTIME)
        add_subdirectory(tests)
    endif()
else()
    message("Not running unit tests")
endif()
