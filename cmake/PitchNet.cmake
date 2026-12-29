# PitchNet algorithm core for MR Studio.
# Keep the upstream revision and model assets pinned; do not build PitchNet's
# standalone UI, VST3/ARA wrappers, or unrelated resynthesis models here.

include(FetchContent)

set(MRS_PITCHNET_UPSTREAM_COMMIT "871e8dc675016552bdad9e48310a98fd2904df58")
set(MRS_PITCHNET_ORT_VERSION "1.19.2")
set(MRS_PITCHNET_GAME_VERSION "v1.0.3")
set(MRS_PITCHNET_GAME_SHA256 "00ba0c64115b6b874d9ea4afd3e6cf822abda2a04e52569233b0a044fd40e4e8")

FetchContent_Declare(mrs_pitchnet_upstream
  GIT_REPOSITORY https://github.com/SessionLoops/PitchNet.git
  GIT_TAG ${MRS_PITCHNET_UPSTREAM_COMMIT}
  GIT_SHALLOW FALSE
  GIT_SUBMODULES third_party/r8brain-free-src
  GIT_SUBMODULES_RECURSE TRUE
)
# Windows Release prefetches the SDKs and deliberately disables general
# FetchContent downloads. PitchNet is a separately pinned dependency.
# Opt in to its fetch only, without changing the enclosing SDK policy.
option(MRS_PITCHNET_ALLOW_PINNED_FETCH "Allow fetching pinned PitchNet source in disconnected configure" OFF)
function(mrs_populate_pitchnet_source)
  if(MRS_PITCHNET_ALLOW_PINNED_FETCH)
    set(FETCHCONTENT_FULLY_DISCONNECTED OFF)
  endif()
  FetchContent_GetProperties(mrs_pitchnet_upstream)
  if(NOT mrs_pitchnet_upstream_POPULATED)
    FetchContent_Populate(mrs_pitchnet_upstream)
  endif()
  set(MRS_PITCHNET_SOURCE_DIR "${mrs_pitchnet_upstream_SOURCE_DIR}" PARENT_SCOPE)
endfunction()
mrs_populate_pitchnet_source()
if(EXISTS "${MRS_PITCHNET_SOURCE_DIR}/.git")
  find_package(Git REQUIRED)
  execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
    WORKING_DIRECTORY "${MRS_PITCHNET_SOURCE_DIR}"
    OUTPUT_VARIABLE _mrs_pitch_head OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
  if(NOT _mrs_pitch_head STREQUAL MRS_PITCHNET_UPSTREAM_COMMIT)
    message(FATAL_ERROR "PitchNet checkout ${_mrs_pitch_head} differs from pinned ${MRS_PITCHNET_UPSTREAM_COMMIT}")
  endif()
endif()
if(NOT EXISTS "${MRS_PITCHNET_SOURCE_DIR}/Source/Audio/OctaveErrorRepair.h")
  message(FATAL_ERROR "Pinned PitchNet source is missing. Supply FETCHCONTENT_SOURCE_DIR_MRS_PITCHNET_UPSTREAM or explicitly allow its pinned fetch with MRS_PITCHNET_ALLOW_PINNED_FETCH.")
endif()

# MSVC /WX compatibility for pinned NoteEdges.h: std::fill takes int 1
# for a uint8_t vector, which triggers C4244 inside the standard library.
# Generate a build-local copy with an explicitly typed value. Keep the
# fetched checkout unchanged and retain the original algorithm and /WX.
set(MRS_PITCHNET_COMPAT_DIR "${CMAKE_BINARY_DIR}/_deps/mrs-pitchnet-compat")
file(MAKE_DIRECTORY "${MRS_PITCHNET_COMPAT_DIR}")
file(READ "${MRS_PITCHNET_SOURCE_DIR}/Source/Audio/NoteEdges.h" _mrs_note_edges)
set(_mrs_note_edges_old "std::fill(vowel.begin() + last + 1, vowel.begin() + frame, 1);")
set(_mrs_note_edges_new "std::fill(vowel.begin() + last + 1, vowel.begin() + frame, std::uint8_t{1});")
string(FIND "${_mrs_note_edges}" "${_mrs_note_edges_old}" _mrs_note_edges_pos)
if(_mrs_note_edges_pos EQUAL -1)
  message(FATAL_ERROR "Pinned PitchNet NoteEdges compatibility patch no longer matches")
endif()
string(REPLACE "${_mrs_note_edges_old}" "${_mrs_note_edges_new}" _mrs_note_edges "${_mrs_note_edges}")
# The generated header lives outside the upstream Audio directory.
string(REPLACE "#include \"BreathSibilanceDetector.h\"" "#include <Audio/BreathSibilanceDetector.h>" _mrs_note_edges "${_mrs_note_edges}")
file(CONFIGURE OUTPUT "${MRS_PITCHNET_COMPAT_DIR}/mrs_pitchnet_note_edges.hpp"
  CONTENT "${_mrs_note_edges}" @ONLY NEWLINE_STYLE UNIX)


# Reuse PitchNet's NuGet helper, but only fetch the CPU ONNX Runtime package.
include("${MRS_PITCHNET_SOURCE_DIR}/cmake/FetchOnnxRuntimeNuGet.cmake")
set(MRS_PITCHNET_ORT_ROOT "${CMAKE_BINARY_DIR}/_deps/mrs-pitchnet-onnxruntime-${MRS_PITCHNET_ORT_VERSION}")
if(NOT EXISTS "${MRS_PITCHNET_ORT_ROOT}/include/onnxruntime_cxx_api.h")
  pitchnet_fetch_onnxruntime_nuget(DEST "${MRS_PITCHNET_ORT_ROOT}" VERSION "${MRS_PITCHNET_ORT_VERSION}")
endif()
set(MRS_PITCHNET_ORT_LIBRARY "${MRS_PITCHNET_ORT_ROOT}/lib/onnxruntime.lib")
if(NOT EXISTS "${MRS_PITCHNET_ORT_LIBRARY}")
  message(FATAL_ERROR "PitchNet ONNX Runtime import library not found: ${MRS_PITCHNET_ORT_LIBRARY}")
endif()
file(GLOB MRS_PITCHNET_RUNTIME_DLLS CONFIGURE_DEPENDS "${MRS_PITCHNET_ORT_ROOT}/lib/*.dll")
if(NOT MRS_PITCHNET_RUNTIME_DLLS)
  message(FATAL_ERROR "PitchNet ONNX Runtime CPU DLLs are missing")
endif()

# Preserve the notices from the exact NuGet package that supplies the CPU DLLs.
# Upstream's pinned NuGet helper retains the extracted package under _deps/nuget.
set(MRS_PITCHNET_NOTICE_DIR "${CMAKE_BINARY_DIR}/_deps/mrs-pitchnet-notices")
set(_mrs_ort_package "${CMAKE_BINARY_DIR}/_deps/nuget/Microsoft.ML.OnnxRuntime.${MRS_PITCHNET_ORT_VERSION}")
file(MAKE_DIRECTORY "${MRS_PITCHNET_NOTICE_DIR}")
set(_mrs_ort_license "")
foreach(_candidate LICENSE LICENSE.txt LICENSE.md)
  if(EXISTS "${_mrs_ort_package}/${_candidate}")
    set(_mrs_ort_license "${_mrs_ort_package}/${_candidate}")
    break()
  endif()
endforeach()
if(NOT _mrs_ort_license OR NOT EXISTS "${_mrs_ort_package}/ThirdPartyNotices.txt")
  message(FATAL_ERROR "Pinned ONNX Runtime NuGet package license/third-party notices missing")
endif()
file(COPY_FILE "${_mrs_ort_license}" "${MRS_PITCHNET_NOTICE_DIR}/ONNXRuntime-LICENSE.txt" ONLY_IF_DIFFERENT)
file(COPY_FILE "${_mrs_ort_package}/ThirdPartyNotices.txt" "${MRS_PITCHNET_NOTICE_DIR}/ONNXRuntime-ThirdPartyNotices.txt" ONLY_IF_DIFFERENT)
file(WRITE "${MRS_PITCHNET_NOTICE_DIR}/UPSTREAM.txt"
  "PitchNet: https://github.com/SessionLoops/PitchNet/tree/${MRS_PITCHNET_UPSTREAM_COMMIT}\n"
  "SwiftF0 model, PSOLA and BasePitchCurve source: pinned PitchNet revision above\n"
  "Pitch-only regional render: adaptation of IncrementalSynthesizer.cpp and BreathSibilanceProtection.h; CommitPhaseAlign.h used directly. See apps/studio-desktop/src/pitch_net_incremental.hpp.\n"
  "NoteEdges.h: build-local explicit uint8_t fill value and include-path adaptation; see cmake/PitchNet.cmake in MR Studio corresponding source. No algorithm change.\n"
  "GAME: ${MRS_PITCHNET_GAME_VERSION}, small ONNX archive SHA256=${MRS_PITCHNET_GAME_SHA256}\n"
  "GAME archive: https://github.com/openvpi/GAME/releases/tag/${MRS_PITCHNET_GAME_VERSION}\n"
  "ONNX Runtime CPU: Microsoft.ML.OnnxRuntime ${MRS_PITCHNET_ORT_VERSION} (NuGet)\n"
  "This provenance file is not a corresponding-source distribution offer.\n")

# SwiftF0 is pinned in the PitchNet source revision. GAME's compact CPU models
# are pinned independently by the official release asset SHA-256.
set(MRS_PITCHNET_MODEL_DIR "${CMAKE_BINARY_DIR}/_deps/mrs-pitchnet-models")
file(MAKE_DIRECTORY "${MRS_PITCHNET_MODEL_DIR}/GAME")
set(MRS_PITCHNET_SWIFT_MODEL "${MRS_PITCHNET_SOURCE_DIR}/Resources/models/swift_f0.onnx")
if(NOT EXISTS "${MRS_PITCHNET_SWIFT_MODEL}")
  message(FATAL_ERROR "Pinned PitchNet SwiftF0 model is missing: ${MRS_PITCHNET_SWIFT_MODEL}")
endif()
file(COPY_FILE "${MRS_PITCHNET_SWIFT_MODEL}" "${MRS_PITCHNET_MODEL_DIR}/swift_f0.onnx" ONLY_IF_DIFFERENT)

set(MRS_PITCHNET_GAME_ZIP "${CMAKE_BINARY_DIR}/_deps/GAME-${MRS_PITCHNET_GAME_VERSION}-small-onnx.zip")
set(MRS_PITCHNET_GAME_URL "https://github.com/openvpi/GAME/releases/download/${MRS_PITCHNET_GAME_VERSION}/GAME-1.0.3-small-onnx.zip")
set(MRS_PITCHNET_GAME_UNPACK "${CMAKE_BINARY_DIR}/_deps/mrs-pitchnet-game-unpack")
if(EXISTS "${MRS_PITCHNET_GAME_ZIP}")
  file(SHA256 "${MRS_PITCHNET_GAME_ZIP}" _mrs_game_existing_sha)
  if(NOT _mrs_game_existing_sha STREQUAL MRS_PITCHNET_GAME_SHA256)
    file(REMOVE "${MRS_PITCHNET_GAME_ZIP}")
  endif()
endif()
if(NOT EXISTS "${MRS_PITCHNET_GAME_ZIP}")
  file(DOWNLOAD "${MRS_PITCHNET_GAME_URL}" "${MRS_PITCHNET_GAME_ZIP}"
    EXPECTED_HASH "SHA256=${MRS_PITCHNET_GAME_SHA256}"
    STATUS _mrs_game_download_status SHOW_PROGRESS)
  list(GET _mrs_game_download_status 0 _mrs_game_download_code)
  if(NOT _mrs_game_download_code EQUAL 0)
    list(GET _mrs_game_download_status 1 _mrs_game_download_message)
    message(FATAL_ERROR "Could not download pinned GAME models: ${_mrs_game_download_message}")
  endif()
endif()
file(REMOVE_RECURSE "${MRS_PITCHNET_GAME_UNPACK}")
file(MAKE_DIRECTORY "${MRS_PITCHNET_GAME_UNPACK}")
file(ARCHIVE_EXTRACT INPUT "${MRS_PITCHNET_GAME_ZIP}" DESTINATION "${MRS_PITCHNET_GAME_UNPACK}")
file(GLOB_RECURSE _mrs_pitchnet_game_files LIST_DIRECTORIES FALSE
  "${MRS_PITCHNET_GAME_UNPACK}/*.onnx" "${MRS_PITCHNET_GAME_UNPACK}/config.json")
set(MRS_PITCHNET_GAME_REQUIRED encoder.onnx segmenter.onnx estimator.onnx bd2dur.onnx config.json)
foreach(_mrs_model IN LISTS MRS_PITCHNET_GAME_REQUIRED)
  set(_mrs_found FALSE)
  foreach(_mrs_candidate IN LISTS _mrs_pitchnet_game_files)
    get_filename_component(_mrs_candidate_name "${_mrs_candidate}" NAME)
    if(_mrs_candidate_name STREQUAL _mrs_model)
      file(COPY_FILE "${_mrs_candidate}" "${MRS_PITCHNET_MODEL_DIR}/GAME/${_mrs_model}" ONLY_IF_DIFFERENT)
      set(_mrs_found TRUE)
      break()
    endif()
  endforeach()
  if(NOT _mrs_found)
    message(FATAL_ERROR "Pinned GAME model archive does not contain ${_mrs_model}")
  endif()
endforeach()

add_library(mrs_pitchnet_core STATIC
  "${PROJECT_SOURCE_DIR}/apps/studio-desktop/src/pitch_net_ort.cpp"
  "${MRS_PITCHNET_SOURCE_DIR}/Source/Audio/SwiftF0PitchDetector.cpp"
  "${MRS_PITCHNET_SOURCE_DIR}/Source/Audio/GAMEDetector.cpp"
  "${MRS_PITCHNET_SOURCE_DIR}/Source/Audio/BreathSibilanceDetector.cpp"
  "${MRS_PITCHNET_SOURCE_DIR}/Source/Audio/Synthesis/PsolaSynthesizer.cpp"
  "${MRS_PITCHNET_SOURCE_DIR}/Source/Utils/AudioResampler.cpp"
  "${MRS_PITCHNET_SOURCE_DIR}/Source/Utils/BasePitchCurve.cpp"
)
target_include_directories(mrs_pitchnet_core PUBLIC
  "${MRS_PITCHNET_SOURCE_DIR}/Source"
  "${MRS_PITCHNET_COMPAT_DIR}"
  "${MRS_PITCHNET_SOURCE_DIR}/third_party/r8brain-free-src"
  "${MRS_PITCHNET_ORT_ROOT}/include"
)
target_compile_features(mrs_pitchnet_core PUBLIC cxx_std_20)
target_compile_definitions(mrs_pitchnet_core PUBLIC
  HAVE_ONNXRUNTIME=1
  PITCHNET_LOGGING_ENABLED=0
  JUCE_WEB_BROWSER=0
  JUCE_USE_CURL=0
)
target_link_libraries(mrs_pitchnet_core PUBLIC
  juce::juce_audio_basics
  juce::juce_audio_devices
  juce::juce_audio_formats
  juce::juce_audio_utils
  juce::juce_core
  juce::juce_data_structures
  juce::juce_dsp
  juce::juce_events
  juce::juce_graphics
  juce::juce_gui_basics
  juce::juce_gui_extra
  "${MRS_PITCHNET_ORT_LIBRARY}"
)
if(MSVC)
  # Upstream is kept intact and is not subjected to MR Studio's /WX policy.
  target_compile_options(mrs_pitchnet_core PRIVATE /W3 /WX- /utf-8)
endif()
set_target_properties(mrs_pitchnet_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

function(mrs_deploy_pitchnet_runtime target)
  if(NOT MRS_ENABLE_PITCHNET OR NOT TARGET ${target})
    return()
  endif()
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:${target}>/PitchNet/models"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${MRS_PITCHNET_MODEL_DIR}" "$<TARGET_FILE_DIR:${target}>/PitchNet/models"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${MRS_PITCHNET_NOTICE_DIR}" "$<TARGET_FILE_DIR:${target}>/PitchNet"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${MRS_PITCHNET_SOURCE_DIR}/LICENSE" "$<TARGET_FILE_DIR:${target}>/PitchNet/LICENSE"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/tools/mr-pitch-prototype/THIRD_PARTY_NOTICES.txt" "$<TARGET_FILE_DIR:${target}>/PitchNet/THIRD_PARTY_NOTICES.txt"
    VERBATIM
  )
  foreach(_mrs_dll IN LISTS MRS_PITCHNET_RUNTIME_DLLS)
    get_filename_component(_mrs_dll_name "${_mrs_dll}" NAME)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_mrs_dll}" "$<TARGET_FILE_DIR:${target}>/${_mrs_dll_name}"
      VERBATIM
    )
  endforeach()
endfunction()
