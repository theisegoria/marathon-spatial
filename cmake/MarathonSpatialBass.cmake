# Virtual bass module of Marathon Spatial. Standard C++ only, so a host can add it by itself where the rest of the
# library does not build. The library's core links it, so anything linking the core has it too.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_bass STATIC ${MARATHON_SPATIAL_ROOT}/src/core/VirtualBass.cpp)
target_compile_features(marathon_spatial_bass PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_bass PUBLIC ${MARATHON_SPATIAL_ROOT}/include)
target_compile_options(marathon_spatial_bass PRIVATE -Wall -Wextra -fno-math-errno)
add_library(MarathonSpatial::bass ALIAS marathon_spatial_bass)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_bass_tests ${MARATHON_SPATIAL_ROOT}/tests/bass_tests.cpp)
    target_link_libraries(marathon_spatial_bass_tests PRIVATE marathon_spatial_bass)
    add_test(NAME marathon_spatial_bass COMMAND marathon_spatial_bass_tests)
    set_tests_properties(marathon_spatial_bass PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
endif()
