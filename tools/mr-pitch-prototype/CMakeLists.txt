# SPDX-License-Identifier: AGPL-3.0-only
cmake_minimum_required(VERSION 3.22)
project(MRPitchPrototype LANGUAGES C CXX)

include(CTest)
include(FetchContent)

# Development-only, CPU prototype. Do not fetch ARA or build PitchNet UI/plugin targets.
set(PITCHNET_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(USE_ASIO OFF CACHE BOOL "" FORCE)
set(USE_GPU OFF CACHE BOOL "" FORCE)
set(USE_CUDA OFF CACHE BOOL "" FORCE)
set(USE_DIRECTML OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    pitchnet
    GIT_REPOSITORY https://github.com/SessionLoops/PitchNet.git
    GIT_TAG bf41c3b81a2b7abd74813a0638db26d22682ac6c
    GIT_SHALLOW FALSE
    GIT_SUBMODULES "third_party/JUCE;third_party/r8brain-free-src"
    GIT_SUBMODULES_RECURSE TRUE
)

FetchContent_MakeAvailable(pitchnet)

if(NOT TARGET pitchnet_core)
    message(FATAL_ERROR "Pinned PitchNet revision did not provide pitchnet_core")
endif()

add_executable(mr_pitch_probe src/main.cpp)
target_include_directories(mr_pitch_probe PRIVATE "${pitchnet_SOURCE_DIR}/Source")
target_link_libraries(mr_pitch_probe PRIVATE pitchnet_core)
target_compile_features(mr_pitch_probe PRIVATE cxx_std_17)

if(BUILD_TESTING)
    add_test(
        NAME mr_pitch_probe_self_test
        COMMAND mr_pitch_probe --self-test "${pitchnet_SOURCE_DIR}/Resources/models"
    )
    set_tests_properties(mr_pitch_probe_self_test PROPERTIES TIMEOUT 180)
endif()
