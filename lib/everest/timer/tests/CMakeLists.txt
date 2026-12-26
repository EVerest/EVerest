set(TEST_TARGET_NAME ${PROJECT_NAME}_tests)
add_executable(${TEST_TARGET_NAME} libtimer_unit_test.cpp)

target_link_libraries(${TEST_TARGET_NAME} PRIVATE
        GTest::gtest_main
        everest::timer
)

add_test(${TEST_TARGET_NAME} ${TEST_TARGET_NAME})

# fake_kernel.cpp contains the library, built on clocks that the tests control
set(TIMER_TEST_SOURCES
        fake_kernel.cpp
        timer_test.cpp
        timer_thread_test.cpp
        timer_stress_test.cpp
)

add_executable(${PROJECT_NAME}_unit_tests ${TIMER_TEST_SOURCES})
target_link_libraries(${PROJECT_NAME}_unit_tests PRIVATE
        GTest::gtest_main
        everest::timer
)
add_test(${PROJECT_NAME}_unit_tests ${PROJECT_NAME}_unit_tests)

# ThreadSanitizer binaries do not start on every host, for example in containers that forbid changing the address
# space layout.
option(EVEREST_TIMER_TSAN_TESTS "Build the timer tests with ThreadSanitizer as well" OFF)

include(CheckCXXSourceCompiles)
include(GoogleTest)

# Builds SOURCES with the sanitizer FLAGS and registers them as everest-timer.<name>.*, if the compiler supports it
function(add_timer_sanitizer_tests NAME)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "FLAGS;SOURCES")

    list(JOIN ARG_FLAGS " " CMAKE_REQUIRED_FLAGS)
    set(CMAKE_REQUIRED_LINK_OPTIONS ${ARG_FLAGS})
    string(TOUPPER "EVEREST_TIMER_HAVE_${NAME}" HAVE_SANITIZER)
    check_cxx_source_compiles("int main() { return 0; }" ${HAVE_SANITIZER})
    if(NOT ${HAVE_SANITIZER})
        message(STATUS "everest-timer: ${ARG_FLAGS} not available, skipping ${PROJECT_NAME}_${NAME}_tests")
        return()
    endif()

    set(TARGET ${PROJECT_NAME}_${NAME}_tests)
    add_executable(${TARGET} ${ARG_SOURCES})
    target_compile_options(${TARGET} PRIVATE ${ARG_FLAGS} -fno-omit-frame-pointer -g)
    target_link_options(${TARGET} PRIVATE ${ARG_FLAGS})
    target_link_libraries(${TARGET} PRIVATE
            GTest::gtest_main
            everest::timer
    )

    # one process per test: a sanitizer aborts at its first finding
    gtest_discover_tests(${TARGET} TEST_PREFIX "everest-timer.${NAME}.")
endfunction()

# The vptr check opens a pipe, which fails in the test that runs out of descriptors.
add_timer_sanitizer_tests(asan
        FLAGS -fsanitize=address,undefined -fno-sanitize=vptr -fno-sanitize-recover=undefined
        SOURCES ${TIMER_TEST_SOURCES}
)

if(EVEREST_TIMER_TSAN_TESTS)
    add_timer_sanitizer_tests(tsan
            FLAGS -fsanitize=thread
            SOURCES ${TIMER_TEST_SOURCES}
    )
endif()
