# Trigger-break prediction module of Marathon Spatial (marathon_spatial_trigger.h): when a trigger pull will break, from the last
# input reports, so a host can issue the shot's haptic and trigger response ahead. Standard C++ only, no device.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_trigger STATIC ${MARATHON_SPATIAL_ROOT}/src/haptics/TriggerBreak.cpp)
target_compile_features(marathon_spatial_trigger PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_trigger PUBLIC ${MARATHON_SPATIAL_ROOT}/include)
target_compile_options(marathon_spatial_trigger PRIVATE -Wall -Wextra -fno-math-errno)
add_library(MarathonSpatial::trigger ALIAS marathon_spatial_trigger)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_trigger_tests ${MARATHON_SPATIAL_ROOT}/tests/trigger_break_tests.cpp)
    target_link_libraries(marathon_spatial_trigger_tests PRIVATE marathon_spatial_trigger)
    add_test(NAME marathon_spatial_trigger COMMAND marathon_spatial_trigger_tests)
    set_tests_properties(marathon_spatial_trigger PROPERTIES LABELS "cpu;haptics" TIMEOUT 120)
endif()
