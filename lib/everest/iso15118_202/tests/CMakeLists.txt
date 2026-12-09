# The targets and tests are prefixed with iso15118_202_ because they share one namespace with all of
# EVerest; the executables keep their short names (tests/test_oer.py starts oer_cli).
set(VECTORS ${CMAKE_CURRENT_SOURCE_DIR}/vectors)

#
# The codec under test
#

# The tests link their own copy of the codec, built from the same sources with AddressSanitizer and
# UndefinedBehaviorSanitizer. So every test run, especially the fuzz smoke tests, also catches
# out-of-bounds accesses and undefined behaviour. The library EVerest links is not instrumented.
set(SANITIZE -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
list(TRANSFORM ISO15118_202_SOURCES PREPEND ../ OUTPUT_VARIABLE codec_sources)

add_library(iso15118_202_codec_sanitized STATIC ${codec_sources})
set_target_properties(iso15118_202_codec_sanitized PROPERTIES C_STANDARD 99 C_EXTENSIONS OFF)
target_include_directories(iso15118_202_codec_sanitized
    PUBLIC
        ../include
        ../src # the tests use the internal C API too
    PRIVATE
        ../include/everest/iso15118_202
)
target_compile_features(iso15118_202_codec_sanitized PUBLIC cxx_std_17)
target_compile_options(iso15118_202_codec_sanitized PUBLIC ${SANITIZE}) # PUBLIC: the tests are instrumented too
target_link_options(iso15118_202_codec_sanitized PUBLIC ${SANITIZE})

function(iso15118_202_test_executable name source)
    add_executable(iso15118_202_${name} ${source})
    set_target_properties(iso15118_202_${name} PROPERTIES OUTPUT_NAME ${name})
    target_include_directories(iso15118_202_${name} PRIVATE c)
    target_link_libraries(iso15118_202_${name} PRIVATE iso15118_202_codec_sanitized)
    ev_register_test_target(iso15118_202_${name})
endfunction()

#
# C codec: scan + read in place, encode from structs
#

iso15118_202_test_executable(test_unit c/test_unit.c)
iso15118_202_test_executable(test_accessors c/test_accessors.c)
iso15118_202_test_executable(fuzz_decode c/fuzz_decode.c)

# Line-based CLI for the differential tests against the Python oracles (tests/test_oer.py)
iso15118_202_test_executable(oer_cli c/oer_cli.c)

add_test(NAME iso15118_202_unit COMMAND iso15118_202_test_unit ${VECTORS})
add_test(NAME iso15118_202_accessors COMMAND iso15118_202_test_accessors ${VECTORS})
add_test(NAME iso15118_202_fuzz_smoke COMMAND iso15118_202_fuzz_decode 200000 ${VECTORS})

#
# C++ backend, and the C API used from C++
#

iso15118_202_test_executable(test_cpp cpp/test_cpp.cpp)
add_test(NAME iso15118_202_cpp COMMAND iso15118_202_test_cpp ${VECTORS})

iso15118_202_test_executable(test_c_from_cpp cpp/test_c_from_cpp.cpp)
add_test(NAME iso15118_202_c_from_cpp COMMAND iso15118_202_test_c_from_cpp)
