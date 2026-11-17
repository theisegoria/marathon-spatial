# Audio-to-haptics module of Marathon Spatial. Depends on nothing but the C++ standard library, so a host's haptics code
# can link it without the audio engine.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_haptics STATIC ${MARATHON_SPATIAL_ROOT}/src/haptics/AudioHaptics.cpp)
target_compile_features(marathon_spatial_haptics PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_haptics PUBLIC ${MARATHON_SPATIAL_ROOT}/include PRIVATE ${MARATHON_SPATIAL_ROOT}/src)
target_compile_options(marathon_spatial_haptics PRIVATE -Wall -Wextra -fno-math-errno)
add_library(MarathonSpatial::haptics ALIAS marathon_spatial_haptics)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_haptics_tests ${MARATHON_SPATIAL_ROOT}/tests/haptics_tests.cpp)
    target_link_libraries(marathon_spatial_haptics_tests PRIVATE marathon_spatial_haptics)
    add_test(NAME marathon_spatial_haptics COMMAND marathon_spatial_haptics_tests)
    set_tests_properties(marathon_spatial_haptics PROPERTIES LABELS "cpu;haptics" TIMEOUT 120)
endif()
