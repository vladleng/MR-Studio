# MR Pitch prototype

Development-only algorithm probe for Issue #73. This is the first validation slice, not the final MR Studio editor and not part of a Studio release package.

## Integration boundary

- Fetches the upstream SessionLoops/PitchNet repository directly at commit `bf41c3b81a2b7abd74813a0638db26d22682ac6c`; no fork is created.
- Builds the upstream `pitchnet_core` static library and this small diagnostic executable.
- Does not build or embed PitchNet's UI, VST3 plugin, or ARA integration. The ARA SDK submodule is deliberately not fetched.
- Exercises the CPU path: SwiftF0 analysis, GAME note segmentation, and PSOLA resynthesis with formant preservation.
- Does not change MR Studio's playback engine, project model, Time Stretch, ARA host, or application version.

## Build

Requires CMake 3.22+, a C++17 compiler, Git, and the platform build dependencies required by JUCE.

```sh
cmake -S tools/mr-pitch-prototype -B build/mr-pitch-prototype -DCMAKE_BUILD_TYPE=Release
cmake --build build/mr-pitch-prototype --target mr_pitch_probe --parallel 2
ctest --test-dir build/mr-pitch-prototype --output-on-failure
```

CMake fetches the pinned PitchNet revision and only its JUCE and r8brain submodules. It downloads the required GAME model files into the fetched PitchNet source tree. The SwiftF0 model and its small support tables are part of that pinned source revision.

## Run on a real vocal or monophonic instrument

```sh
mr_pitch_probe input.wav output_shifted.wav build/mr-pitch-prototype/_deps/pitchnet-src/Resources/models 1.0
```

The last argument is a global semitone shift. The probe prints SwiftF0 pitch statistics and GAME note events, then writes a 24-bit mono WAV rendered by PSOLA. Use a copy of the source audio; the input is never modified.

For a zero-shift identity check, pass `0.0`. The automated self-test also checks a synthetic 220 Hz harmonic signal, model loading, identity rendering, and an octave-shifted PSOLA result.

## License boundary

PitchNet is licensed under AGPL-3.0. The `LICENSE` and `THIRD_PARTY_NOTICES.txt` files in this directory are copied verbatim from the pinned upstream revision and preserve its license and dependency notices. They cover the isolated prototype and the upstream components it uses. This development probe is isolated from the MR Studio product build and is not included in release packaging. Non-commercial intent does not by itself remove AGPL obligations when copies are conveyed or in applicable network-use scenarios. Any future linking of AGPL code into a distributed MR Studio build requires an explicit licensing decision and retention of all required notices.
