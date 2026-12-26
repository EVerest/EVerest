find_package(Threads REQUIRED)

add_library(timer timer.cpp)
add_library(everest::timer ALIAS timer)

target_compile_features(timer PUBLIC cxx_std_17)

# also linked into shared libraries
set_target_properties(timer PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(timer
    PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if(Boost_VERSION_STRING VERSION_LESS "1.69.0")
    set(EVEREST_LIBTIMER_BOOST_SYSTEM_LINK_LIBRARY Boost::system)
endif()

target_link_libraries(timer
    PUBLIC
        Threads::Threads
        ${EVEREST_LIBTIMER_BOOST_SYSTEM_LINK_LIBRARY}
        date::date-tz
)
