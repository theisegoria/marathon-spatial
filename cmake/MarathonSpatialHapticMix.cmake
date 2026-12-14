# Haptic mix module of Marathon Spatial: bus graph, sidechain and cross-modal ducks, snapshots, output-aware bass handoff and
# accessibility (marathon_spatial_haptic_mix.h). Standard C++ only, so a host's haptics code can link it without the audio engine.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_haptic_mix STATIC ${MARATHON_SPATIAL_ROOT}/src/haptics/HapticMixGraph.cpp)
target_compile_features(marathon_spatial_haptic_mix PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_haptic_mix PUBLIC ${MARATHON_SPATIAL_ROOT}/include)
target_compile_options(marathon_spatial_haptic_mix PRIVATE -Wall -Wextra -fno-math-errno)
add_library(MarathonSpatial::haptic_mix ALIAS marathon_spatial_haptic_mix)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_haptic_mix_tests ${MARATHON_SPATIAL_ROOT}/tests/haptic_mix_tests.cpp)
    target_link_libraries(marathon_spatial_haptic_mix_tests PRIVATE marathon_spatial_haptic_mix)
    add_test(NAME marathon_spatial_haptic_mix COMMAND marathon_spatial_haptic_mix_tests)
    set_tests_properties(marathon_spatial_haptic_mix PROPERTIES LABELS "cpu;haptics" TIMEOUT 120)
endif()
