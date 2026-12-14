# Failure precursors of Marathon Spatial (marathon_spatial_precursor.h): creaks, pings, groans and crackle, as sound and as
# a haptic signal, from how hard a loaded element is working. Depends on nothing but the C++ standard library.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_precursor STATIC ${MARATHON_SPATIAL_ROOT}/src/precursor/Precursor.cpp)
target_compile_features(marathon_spatial_precursor PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_precursor PUBLIC ${MARATHON_SPATIAL_ROOT}/include)
# Bit-identical output for the same states at the same frames, on every build.
target_compile_options(marathon_spatial_precursor PRIVATE -Wall -Wextra -fno-math-errno -fno-fast-math -ffp-contract=off)
add_library(MarathonSpatial::precursor ALIAS marathon_spatial_precursor)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_precursor_tests ${MARATHON_SPATIAL_ROOT}/tests/precursor_tests.cpp)
    target_link_libraries(marathon_spatial_precursor_tests PRIVATE marathon_spatial_precursor)
    add_test(NAME marathon_spatial_precursor COMMAND marathon_spatial_precursor_tests)
    set_tests_properties(marathon_spatial_precursor PROPERTIES LABELS "cpu;audio;haptics" TIMEOUT 120)
endif()
