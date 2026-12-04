# everest::iso15118_202 encodes and decodes the ESDP and ENP extensions of ISO 15118-202.
#
# Its users include only the C++ headers, e.g. <everest/iso15118_202/esdp_oer.hpp>.
# Underneath is a C codec; everything below is in src/:
#   oer.c, ext202.c            the runtime, written by hand
#   esdp_oer.c, enp_oer.c      generated: the C codec of each ASN.1 module
#   esdp_oer.cpp, enp_oer.cpp  generated: convert between the C++ values and the C structs
# The C headers in src/ are internal. A C-only build (e.g. for an MCU) compiles the four .c files.
set(ISO15118_202_SOURCES # tests/ builds a second copy from them, with sanitizers
    src/oer.c
    src/ext202.c
    src/esdp_oer.c
    src/enp_oer.c
    src/esdp_oer.cpp
    src/enp_oer.cpp
)

add_library(everest_iso15118_202 STATIC ${ISO15118_202_SOURCES})
add_library(everest::iso15118_202 ALIAS everest_iso15118_202)
set_target_properties(everest_iso15118_202 PROPERTIES
    EXPORT_NAME iso15118_202 # installed: everest::iso15118_202
    C_STANDARD 99            # the codec is C99
    C_EXTENSIONS OFF
)
target_include_directories(everest_iso15118_202
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE
        include/everest/iso15118_202 # the generated .cpp files include their .hpp without the prefix
)
target_compile_features(everest_iso15118_202 PUBLIC cxx_std_17)
target_compile_options(everest_iso15118_202 PRIVATE -Wall -Wextra -Wconversion -Wpedantic)

ev_register_library_target(everest_iso15118_202)

# Installed as part of the everest-iso15118 package: the library and the C++ headers
install(TARGETS everest_iso15118_202 EXPORT everest-iso15118-targets)
install(DIRECTORY include/ TYPE INCLUDE)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
