# Marathon Spatial: spatial and physics-based audio for any headphones. macOS 27+, Apple silicon M3+.
# Stands alone, or joins a host through add_subdirectory. It takes nothing from any host project.
cmake_minimum_required(VERSION 3.28)
project(MarathonSpatial VERSION 0.3.0 LANGUAGES C CXX)
set(MARATHON_SPATIAL_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

# The one switch for every test of the library. Off in a host, where they stay out of its build and out of its ctest.
option(MARATHON_SPATIAL_BUILD_TOOLS "Build the HRTF cook tool" ${PROJECT_IS_TOP_LEVEL})
option(MARATHON_SPATIAL_BUILD_TESTS "Build the library's tests" ${PROJECT_IS_TOP_LEVEL})
option(MARATHON_SPATIAL_BUILD_EXAMPLES "Build the offline examples" ${PROJECT_IS_TOP_LEVEL})

if(NOT APPLE OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "arm64")
    message(FATAL_ERROR "Marathon Spatial is macOS on Apple silicon only.")
endif()

if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# Only the sources the SOFA reader needs. See third_party/libmysofa/PROVENANCE.md.
add_library(marathon_spatial_mysofa STATIC
    third_party/libmysofa/src/hdf/btree.c third_party/libmysofa/src/hdf/dataobject.c third_party/libmysofa/src/hdf/fractalhead.c
    third_party/libmysofa/src/hdf/gcol.c third_party/libmysofa/src/hdf/gunzip.c third_party/libmysofa/src/hdf/superblock.c
    third_party/libmysofa/src/hrtf/check.c third_party/libmysofa/src/hrtf/reader.c third_party/libmysofa/src/hrtf/spherical.c
    third_party/libmysofa/src/hrtf/tools.c)
target_include_directories(marathon_spatial_mysofa PUBLIC third_party/libmysofa/src/hrtf)
target_compile_options(marathon_spatial_mysofa PRIVATE -w)
target_compile_definitions(marathon_spatial_mysofa PRIVATE _GNU_SOURCE)
target_link_libraries(marathon_spatial_mysofa PUBLIC z)

# The whole engine except device output: anything linking this alone cannot open an audio device.
add_library(marathon_spatial_core STATIC
    src/core/Api.cpp src/core/Ambisonics.cpp src/core/Dsp.cpp src/core/Engine.cpp src/core/Speakers.cpp src/core/DeviceChannels.cpp src/core/Crosstalk.cpp src/core/Latency.cpp src/core/RoomFloor.cpp src/core/Dynamics.cpp src/core/AppleSpatial.cpp src/core/OutputEq.cpp src/core/HeadLatency.cpp src/core/SpeakerCal.cpp src/core/Eval.cpp src/core/HeadMotion.cpp
    src/hrtf/HrtfBuild.cpp src/hrtf/HrtfFile.cpp src/hrtf/SphereHead.cpp src/hrtf/HrtfCatalogue.cpp src/hrtf/HrtfTournament.cpp)
target_compile_features(marathon_spatial_core PUBLIC cxx_std_20)
target_include_directories(marathon_spatial_core PUBLIC include PRIVATE src)
target_compile_options(marathon_spatial_core PRIVATE -Wall -Wextra)
target_compile_options(marathon_spatial_core PRIVATE -fvectorize -fno-math-errno)
target_link_libraries(marathon_spatial_core PRIVATE marathon_spatial_mysofa
    "-framework Accelerate" "-framework AudioToolbox" "-framework CoreFoundation")
target_link_libraries(marathon_spatial_core INTERFACE "-framework Accelerate" "-framework AudioToolbox" "-framework CoreFoundation")

add_library(marathon_spatial_output STATIC src/core/CoreAudioOutput.cpp src/core/CameraHeadTracker.mm)
set_source_files_properties(src/core/CameraHeadTracker.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
target_compile_features(marathon_spatial_output PUBLIC cxx_std_20)
target_compile_options(marathon_spatial_output PRIVATE -Wall -Wextra)
target_link_libraries(marathon_spatial_output PUBLIC marathon_spatial_core "-framework CoreAudio" "-framework AVFoundation" "-framework Vision"
    "-framework CoreMedia" "-framework CoreVideo" "-framework QuartzCore")

add_library(marathon_spatial INTERFACE)
target_link_libraries(marathon_spatial INTERFACE marathon_spatial_core marathon_spatial_output)
add_library(MarathonSpatial::spatial ALIAS marathon_spatial)
add_library(MarathonSpatial::core ALIAS marathon_spatial_core)

if(MARATHON_SPATIAL_BUILD_TOOLS)
    add_executable(ms_listening_pack tools/listening_pack.cpp)
    target_compile_features(ms_listening_pack PRIVATE cxx_std_20)
    target_link_libraries(ms_listening_pack PRIVATE marathon_spatial_core marathon_spatial_acoustics)
    # Compile this offline-only variant separately. Never replace the runtime renderer’s Accelerate kernels.
    add_executable(marathon_spatial_hrtf_cook tools/hrtf_cook.cpp src/hrtf/HrtfBuild.cpp
        src/hrtf/HrtfFile.cpp src/hrtf/SphereHead.cpp src/core/Dsp.cpp)
    target_include_directories(marathon_spatial_hrtf_cook PRIVATE src include)
    target_compile_features(marathon_spatial_hrtf_cook PRIVATE cxx_std_20)
    target_compile_options(marathon_spatial_hrtf_cook PRIVATE -O3 -fno-fast-math -ffp-contract=off -fblocks
        -include "${CMAKE_CURRENT_SOURCE_DIR}/tools/hrtf_cook_deterministic.hpp")
    target_link_libraries(marathon_spatial_hrtf_cook PRIVATE marathon_spatial_mysofa "-framework Accelerate")
    if(MARATHON_SPATIAL_BUILD_TESTS)
        add_executable(marathon_spatial_cook_fft_tests tools/hrtf_repro_fft_test.cpp)
        target_compile_features(marathon_spatial_cook_fft_tests PRIVATE cxx_std_20)
        target_link_libraries(marathon_spatial_cook_fft_tests PRIVATE "-framework Accelerate")
        add_test(NAME marathon_spatial_cook_fft COMMAND marathon_spatial_cook_fft_tests)
        set_tests_properties(marathon_spatial_cook_fft PROPERTIES LABELS "cpu;audio")
    endif()
    add_executable(marathon_spatial_hrtf_catalogue tools/hrtf_catalogue.cpp)
    target_link_libraries(marathon_spatial_hrtf_catalogue PRIVATE marathon_spatial_core)
endif()

# Isolated probes never enter production routing and never run in CTest.
option(MARATHON_SPATIAL_BUILD_PHASE_PROBE "Build the opt-in Apple PHASE comparison" OFF)
if(MARATHON_SPATIAL_BUILD_PHASE_PROBE)
    add_executable(ms_phase_probe tools/phase_probe.mm)
    target_compile_options(ms_phase_probe PRIVATE -fobjc-arc -Wall -Wextra)
    target_compile_features(ms_phase_probe PRIVATE cxx_std_20)
    target_link_libraries(ms_phase_probe PRIVATE marathon_spatial_core "-framework PHASE" "-framework Foundation" "-framework AVFoundation")
endif()

# The route latency harness plays a chirp through the default output. Off unless asked for,
# never run by ctest, and it refuses to play without --play.
option(MARATHON_SPATIAL_BUILD_LATENCY_HARNESS "Build the route latency harness (plays sound when run with --play)" OFF)
if(MARATHON_SPATIAL_BUILD_LATENCY_HARNESS)
    add_executable(marathon_spatial_route_latency tools/route_latency.mm)
    set_source_files_properties(tools/route_latency.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    target_compile_features(marathon_spatial_route_latency PRIVATE cxx_std_20)
    target_link_libraries(marathon_spatial_route_latency PRIVATE marathon_spatial_core "-framework AVFAudio" "-framework Foundation")
endif()

if(MARATHON_SPATIAL_BUILD_TESTS)
    enable_testing()
    # A dylib, because interposing only works from one. It counts allocations and blocking calls on one chosen thread.
    add_library(marathon_spatial_rt_probe SHARED tests/core/RtProbe.cpp)
    target_compile_features(marathon_spatial_rt_probe PRIVATE cxx_std_20)
    foreach(probe IN ITEMS air reflection_band octave)
        add_executable(marathon_spatial_${probe}_tests tests/${probe}_tests.cpp)
        target_include_directories(marathon_spatial_${probe}_tests PRIVATE src)
        target_compile_options(marathon_spatial_${probe}_tests PRIVATE -UNDEBUG)
        target_link_libraries(marathon_spatial_${probe}_tests PRIVATE marathon_spatial_core)
        add_test(NAME marathon_spatial_${probe} COMMAND marathon_spatial_${probe}_tests)
        set_tests_properties(marathon_spatial_${probe} PROPERTIES LABELS "cpu;audio" TIMEOUT 180)
    endforeach()
    target_compile_definitions(marathon_spatial_air_tests PRIVATE MS_AIR_ENGINE_TESTS=1)

    add_executable(marathon_spatial_fit_tests tests/fit_tests.cpp)
    target_include_directories(marathon_spatial_fit_tests PRIVATE src)
    target_compile_options(marathon_spatial_fit_tests PRIVATE -UNDEBUG)
    target_link_libraries(marathon_spatial_fit_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_fit COMMAND marathon_spatial_fit_tests)
    set_tests_properties(marathon_spatial_fit PROPERTIES LABELS "cpu;audio")

    add_executable(marathon_spatial_profile_tests tests/profile_tests.cpp)
    target_link_libraries(marathon_spatial_profile_tests PRIVATE marathon_spatial_core marathon_spatial_rt_probe)
    target_compile_options(marathon_spatial_profile_tests PRIVATE -UNDEBUG)
    add_test(NAME marathon_spatial_profiles COMMAND marathon_spatial_profile_tests)
    set_tests_properties(marathon_spatial_profiles PROPERTIES LABELS "cpu;audio" TIMEOUT 120)

    add_executable(marathon_spatial_output_route_tests tests/output_route_tests.cpp)
    target_include_directories(marathon_spatial_output_route_tests PRIVATE src include)
    target_compile_features(marathon_spatial_output_route_tests PRIVATE cxx_std_20)
    target_compile_options(marathon_spatial_output_route_tests PRIVATE -UNDEBUG)
    add_test(NAME marathon_spatial_output_route COMMAND marathon_spatial_output_route_tests)
    set_tests_properties(marathon_spatial_output_route PROPERTIES LABELS "cpu;audio" TIMEOUT 30)

    add_executable(marathon_spatial_core_tests tests/core/CoreTests.cpp)
    target_include_directories(marathon_spatial_core_tests PRIVATE src tests/core)
    target_compile_features(marathon_spatial_core_tests PRIVATE cxx_std_20)
    target_link_libraries(marathon_spatial_core_tests PRIVATE marathon_spatial_core marathon_spatial_rt_probe)
    target_compile_definitions(marathon_spatial_core_tests PRIVATE MS_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/hrtf"
                                                                   MS_PROJECT_VERSION="${PROJECT_VERSION}")
    add_test(NAME marathon_spatial_core COMMAND marathon_spatial_core_tests)
    set_tests_properties(marathon_spatial_core PROPERTIES LABELS "cpu;audio" TIMEOUT 600)
    # Apple's spatial mixer, offline; skipped where the system has none. It renders into memory and opens no device.
    add_executable(marathon_spatial_apple_tests tests/apple_spatial_tests.cpp)
    target_link_libraries(marathon_spatial_apple_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_apple COMMAND marathon_spatial_apple_tests)
    set_tests_properties(marathon_spatial_apple PROPERTIES LABELS "cpu;audio" TIMEOUT 120 SKIP_RETURN_CODE 77)
    add_executable(marathon_spatial_room_tests tests/room_tests.cpp)
    target_link_libraries(marathon_spatial_room_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_room COMMAND marathon_spatial_room_tests)
    set_tests_properties(marathon_spatial_room PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
    add_executable(marathon_spatial_room_match_tests tests/room_match_tests.cpp)
    target_link_libraries(marathon_spatial_room_match_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_room_match COMMAND marathon_spatial_room_match_tests)
    set_tests_properties(marathon_spatial_room_match PROPERTIES LABELS "cpu;audio" TIMEOUT 180)
    add_executable(marathon_spatial_dynamics_tests tests/dynamics_tests.cpp)
    target_link_libraries(marathon_spatial_dynamics_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_dynamics COMMAND marathon_spatial_dynamics_tests)
    set_tests_properties(marathon_spatial_dynamics PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
    add_executable(marathon_spatial_latency_tests tests/latency_tests.cpp)
    target_link_libraries(marathon_spatial_latency_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_latency COMMAND marathon_spatial_latency_tests)
    add_executable(marathon_spatial_speaker_cal_tests tests/speaker_cal_tests.cpp)
    target_include_directories(marathon_spatial_speaker_cal_tests PRIVATE src)
    target_compile_features(marathon_spatial_speaker_cal_tests PRIVATE cxx_std_20)
    target_link_libraries(marathon_spatial_speaker_cal_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_speaker_cal COMMAND marathon_spatial_speaker_cal_tests)

    add_executable(marathon_spatial_hrtf_catalogue_tests tests/hrtf_catalogue_tests.cpp)
    target_link_libraries(marathon_spatial_hrtf_catalogue_tests PRIVATE marathon_spatial_core)
    target_compile_definitions(marathon_spatial_hrtf_catalogue_tests PRIVATE MS_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/hrtf")
    add_test(NAME marathon_spatial_hrtf_catalogue COMMAND marathon_spatial_hrtf_catalogue_tests)
    set_tests_properties(marathon_spatial_hrtf_catalogue PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
    # Frontier B1: the tournament, the bank's manifest, and with MS_HRTF_BANK set the bank harness (localisation model, leave one out).
    add_executable(marathon_spatial_hrtf_bank_tests tests/hrtf_bank_tests.cpp)
    target_link_libraries(marathon_spatial_hrtf_bank_tests PRIVATE marathon_spatial_core)
    target_compile_definitions(marathon_spatial_hrtf_bank_tests PRIVATE MS_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/hrtf")
    add_test(NAME marathon_spatial_hrtf_bank COMMAND marathon_spatial_hrtf_bank_tests)
    set_tests_properties(marathon_spatial_hrtf_bank PROPERTIES LABELS "cpu;audio" TIMEOUT 900)
    set_tests_properties(marathon_spatial_latency PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
    add_executable(marathon_spatial_head_latency_tests tests/head_latency_tests.cpp)
    target_link_libraries(marathon_spatial_head_latency_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_head_latency COMMAND marathon_spatial_head_latency_tests)
    set_tests_properties(marathon_spatial_head_latency PROPERTIES LABELS "cpu;audio" TIMEOUT 300)
    add_executable(marathon_spatial_extent_tests tests/extent_tests.cpp)
    target_include_directories(marathon_spatial_extent_tests PRIVATE tests/core)
    target_link_libraries(marathon_spatial_extent_tests PRIVATE marathon_spatial_core marathon_spatial_rt_probe)
    add_test(NAME marathon_spatial_extent COMMAND marathon_spatial_extent_tests)
    set_tests_properties(marathon_spatial_extent PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
    add_executable(marathon_spatial_magls_tests tests/magls_tests.cpp)
    target_include_directories(marathon_spatial_magls_tests PRIVATE src)
    target_compile_features(marathon_spatial_magls_tests PRIVATE cxx_std_20)
    target_link_libraries(marathon_spatial_magls_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_magls COMMAND marathon_spatial_magls_tests)
    set_tests_properties(marathon_spatial_magls PROPERTIES LABELS "cpu;audio" TIMEOUT 300)
    # The objective evaluation harness (marathon_spatial_eval.h): closed-form signals, then the vendored sets.
    add_executable(marathon_spatial_eval_tests tests/eval_tests.cpp)
    target_include_directories(marathon_spatial_eval_tests PRIVATE src)
    target_compile_features(marathon_spatial_eval_tests PRIVATE cxx_std_20)
    target_link_libraries(marathon_spatial_eval_tests PRIVATE marathon_spatial_core)
    target_compile_definitions(marathon_spatial_eval_tests PRIVATE MS_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/hrtf")
    add_test(NAME marathon_spatial_eval COMMAND marathon_spatial_eval_tests)
    set_tests_properties(marathon_spatial_eval PROPERTIES LABELS "cpu;audio" TIMEOUT 300)
    # Head pose conditioning (marathon_spatial_head.h): jitter, lag, no drift back, re-centre only on request.
    add_executable(marathon_spatial_head_motion_tests tests/head_motion_tests.cpp)
    target_link_libraries(marathon_spatial_head_motion_tests PRIVATE marathon_spatial_core)
    add_test(NAME marathon_spatial_head_motion COMMAND marathon_spatial_head_motion_tests)
    set_tests_properties(marathon_spatial_head_motion PROPERTIES LABELS "cpu;audio" TIMEOUT 120)
    # Render cost per block at a busy game's load; serial, so other tests do not share its core.
    add_executable(marathon_spatial_cost_tests tests/cost_tests.cpp)
    target_link_libraries(marathon_spatial_cost_tests PRIVATE marathon_spatial_core)
    target_compile_definitions(marathon_spatial_cost_tests PRIVATE MS_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data/hrtf")
    add_test(NAME marathon_spatial_cost COMMAND marathon_spatial_cost_tests)
    set_tests_properties(marathon_spatial_cost PROPERTIES LABELS "cpu;audio;perf" TIMEOUT 120 RUN_SERIAL TRUE)
    # Needs a SOFA file named by MS_TEST_SOFA. None ships with the library, so without one ctest says Skipped, not Passed.
    add_test(NAME marathon_spatial_sofa COMMAND marathon_spatial_core_tests --sofa)
    set_tests_properties(marathon_spatial_sofa PROPERTIES LABELS "cpu;audio" TIMEOUT 120 SKIP_RETURN_CODE 77)
endif()

# The other parts of the library add themselves from cmake/.
file(GLOB marathon_spatial_parts CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cmake/*.cmake")
foreach(part IN LISTS marathon_spatial_parts)
    include("${part}")
endforeach()
# Virtual bass is its own small library (cmake/MarathonSpatialBass.cmake); the core carries it along.
target_link_libraries(marathon_spatial_core PUBLIC marathon_spatial_bass)
# So is equal-loudness compensation (cmake/MarathonSpatialLoudness.cmake).
target_link_libraries(marathon_spatial_core PUBLIC marathon_spatial_loudness)

add_subdirectory(src/physics)
add_library(MarathonSpatial::physics ALIAS marathon_spatial_physics)
add_library(MarathonSpatial::acoustics ALIAS marathon_spatial_acoustics)
if(MARATHON_SPATIAL_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(MARATHON_SPATIAL_BUILD_TESTS)
    # The parts together, through the public C API, the way a host drives them.
    add_executable(marathon_spatial_integration_tests tests/integration/IntegrationTests.cpp)
    target_include_directories(marathon_spatial_integration_tests PRIVATE tests/core)
    target_link_libraries(marathon_spatial_integration_tests PRIVATE
        marathon_spatial_core marathon_spatial_physics marathon_spatial_acoustics marathon_spatial_rt_probe)
    add_test(NAME marathon_spatial_integration COMMAND marathon_spatial_integration_tests)
    set_tests_properties(marathon_spatial_integration PROPERTIES LABELS "cpu;audio" TIMEOUT 300)
    # What a host gets from add_subdirectory(... EXCLUDE_FROM_ALL), checked by configuring one.
    add_test(NAME marathon_spatial_host_contract
        COMMAND ${CMAKE_COMMAND} -DLIBRARY=${CMAKE_CURRENT_SOURCE_DIR} -DWORK=${CMAKE_CURRENT_BINARY_DIR}/host-contract
                -DGENERATOR=${CMAKE_GENERATOR} -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/HostContract.cmake)
    set_tests_properties(marathon_spatial_host_contract PROPERTIES LABELS "cpu" TIMEOUT 180)
endif()
