# Host-independent Harma Waves musical core from vladleng/Smart-Voicing
# fe078ce558e8b454ea456017213d4abc7fd6fb98 (0.5b fix1).
set(harma_dir "${PROJECT_SOURCE_DIR}/core/harmony/harma_waves")
add_library(mrs_harma_waves_core STATIC
  "${harma_dir}/ChordModel.cpp"
  "${harma_dir}/CloseVoicingHarmonizer.cpp"
  "${harma_dir}/ClusterVoicing.cpp"
  "${harma_dir}/HarmonicFunction.cpp"
  "${harma_dir}/HarmonyModeKeyswitch.cpp"
  "${harma_dir}/KeyModel.cpp"
  "${harma_dir}/LiveReharmonizer.cpp"
  "${harma_dir}/QuartalVoicing.cpp"
  "${harma_dir}/SpreadVoicing.cpp"
  "${harma_dir}/TensionKeyswitch.cpp"
  "${harma_dir}/TensionPolicy.cpp"
  "${harma_dir}/UpperStructureTriadVoicing.cpp"
  "${harma_dir}/VoiceLeading.cpp"
  "${harma_dir}/VoicingKeyswitch.cpp"
  "${harma_dir}/VoicingStrategy.cpp")
target_include_directories(mrs_harma_waves_core PUBLIC "${harma_dir}")
target_compile_features(mrs_harma_waves_core PUBLIC cxx_std_20)
target_sources(mrs_audio PRIVATE core/audio/src/smart_voicing.cpp core/audio/src/direct_midi_router.cpp)
target_link_libraries(mrs_audio PRIVATE mrs_harma_waves_core)

if(BUILD_TESTING)
  add_executable(mrs_smart_voicing_tests tests/smart_voicing_tests.cpp)
  target_link_libraries(mrs_smart_voicing_tests PRIVATE mrs_audio)
  add_test(NAME audio_smart_voicing COMMAND mrs_smart_voicing_tests
    "${PROJECT_SOURCE_DIR}/tests/fixtures/smart-voicing-0.5b-fix1.csv")
endif()
