# Contact haptics module of Marathon Spatial (marathon_spatial_contact_haptics.h): vibration synthesised from simulated
# contacts. Standard C++ only, like the audio-to-haptics module, so a host's haptics code links it without the audio engine.
include_guard(GLOBAL)

get_filename_component(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

add_library(marathon_spatial_contact_haptics STATIC ${MARATHON_SPATIAL_ROOT}/src/haptics/ContactHaptics.cpp)
target_compile_features(marathon_spatial_contact_haptics PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_contact_haptics PUBLIC ${MARATHON_SPATIAL_ROOT}/include)
# Deterministic signal arithmetic: no fast-math, no contraction.
target_compile_options(marathon_spatial_contact_haptics PRIVATE -Wall -Wextra -fno-math-errno -fno-fast-math -ffp-contract=off)
add_library(MarathonSpatial::contact_haptics ALIAS marathon_spatial_contact_haptics)

if(MARATHON_SPATIAL_BUILD_TESTS)
    add_executable(marathon_spatial_contact_haptics_tests ${MARATHON_SPATIAL_ROOT}/tests/contact_haptics_tests.cpp)
    target_link_libraries(marathon_spatial_contact_haptics_tests PRIVATE marathon_spatial_contact_haptics)
    target_compile_definitions(marathon_spatial_contact_haptics_tests PRIVATE
        MS_CONTACT_TABLE="${MARATHON_SPATIAL_ROOT}/data/haptics/contact_haptics.cfg")
    add_test(NAME marathon_spatial_contact_haptics COMMAND marathon_spatial_contact_haptics_tests)
    set_tests_properties(marathon_spatial_contact_haptics PROPERTIES LABELS "cpu;haptics" TIMEOUT 120)
endif()
