# Radio voice module of Marathon Spatial (marathon_spatial_radio.h): band-limited channel, soft clipping, hiss and squelch for
# hand-held radios, comms sets and small device speakers. Standard C++ only, so a host or a tool can add it by itself.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_radio STATIC ${MARATHON_SPATIAL_ROOT}/src/core/Radio.cpp)
target_compile_features(marathon_spatial_radio PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_radio PUBLIC ${MARATHON_SPATIAL_ROOT}/include)
target_compile_options(marathon_spatial_radio PRIVATE -Wall -Wextra -fno-math-errno)
add_library(MarathonSpatial::radio ALIAS marathon_spatial_radio)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_radio_tests ${MARATHON_SPATIAL_ROOT}/tests/radio_tests.cpp)
    target_link_libraries(marathon_spatial_radio_tests PRIVATE marathon_spatial_radio)
    add_test(NAME marathon_spatial_radio COMMAND marathon_spatial_radio_tests)
    set_tests_properties(marathon_spatial_radio PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
endif()
