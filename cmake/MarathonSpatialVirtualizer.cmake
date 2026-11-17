# Stereo virtualizer for headphones (marathon_spatial_virtualizer.h). It interpolates the engine's HRTF sets, so unlike virtual
# bass it is part of the core rather than a library of its own; this file adds its source and its tests.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

target_sources(marathon_spatial_core PRIVATE ${MARATHON_SPATIAL_ROOT}/src/core/StereoVirtualizer.cpp)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_virtualizer_tests ${MARATHON_SPATIAL_ROOT}/tests/virtualizer_tests.cpp)
    target_include_directories(marathon_spatial_virtualizer_tests PRIVATE ${MARATHON_SPATIAL_ROOT}/tests/core)
    target_link_libraries(marathon_spatial_virtualizer_tests PRIVATE marathon_spatial_core marathon_spatial_rt_probe)
    add_test(NAME marathon_spatial_virtualizer COMMAND marathon_spatial_virtualizer_tests)
    set_tests_properties(marathon_spatial_virtualizer PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
endif()
