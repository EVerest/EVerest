project(everest-timer
    VERSION 0.1.4
    DESCRIPTION "EVerest timer library"
    LANGUAGES CXX C
)

if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

add_subdirectory(lib)

# packaging
install(
    TARGETS timer
    EXPORT everest-base-targets
)

install(
    DIRECTORY include/
    TYPE INCLUDE
)
