# Equal-loudness compensation module of Marathon Spatial (ISO 226:2023). Standard C++ only, so a host can add it by itself
# where the rest of the library does not build. The library's core links it, so anything linking the core has it too.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_loudness STATIC ${MARATHON_SPATIAL_ROOT}/src/core/LoudnessCompensation.cpp)
target_compile_features(marathon_spatial_loudness PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_loudness PUBLIC ${MARATHON_SPATIAL_ROOT}/include)
target_compile_options(marathon_spatial_loudness PRIVATE -Wall -Wextra -fno-math-errno)
add_library(MarathonSpatial::loudness ALIAS marathon_spatial_loudness)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_loudness_comp_tests ${MARATHON_SPATIAL_ROOT}/tests/loudness_comp_tests.cpp)
    target_link_libraries(marathon_spatial_loudness_comp_tests PRIVATE marathon_spatial_loudness)
    add_test(NAME marathon_spatial_loudness_comp COMMAND marathon_spatial_loudness_comp_tests)
    set_tests_properties(marathon_spatial_loudness_comp PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
endif()
