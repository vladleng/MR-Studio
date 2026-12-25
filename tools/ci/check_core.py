"""Fast Core commands shared by GitHub Actions and the local runner."""

import argparse
import subprocess
from pathlib import Path

TARGETS = """
mrs_audio_tests mrs_parallel_tests mrs_live_preload_tests mrs_subpatch_settings_tests
mrs_core_tests mrs_audio_to_midi_tests mrs_ace_midi_protocol_tests
mrs_audio_to_midi_worker_tests mrs_python_transcription_tests mrs_transcription_controller_tests
mrs_midi_import_tests mrs_core_check mrs_rig_tests mrs_ai_tests mrs_ai_query_tests
mrs_ai_tool_tests mrs_sample_library_tests mrs_wav_import_tests mrs_desktop_tests
mrs_clip_stretch_tests mrs_track_stretch_mode_tests mrs_clip_response_tests
mrs_separation_assets_tests mrs_persistence_tests mr_timestretch_drums_tests
mr_timestretch_drums_example mrs_stretch_contract_tests mrs_stretch_tests mrs_stretch_bench
""".split()
TESTS = (
    r"^(audio_(state_snapshot|transport|streaming|recording|pdc|insert_switch|callback_blocks|riff_preview|master_export|parallel_.*)"
    r"|desktop_live_preload|processing_subpatch_settings|core_.*|stretch_.*|clip_stretch_.*|track_stretch_mode"
    r"|drums_sdk_.*|ai_.*|audio_sample_library|desktop_transcription_controller|desktop_audio_to_midi_worker"
    r"|desktop_python_transcription|midi_import|desktop_wav_import|desktop_remove_tracks|desktop_recording"
    r"|desktop_riff_import|desktop_offline_export|desktop_clip_response|desktop_separation_assets"
    r"|persistence_(show|roundtrip|migrations|compatibility|atomic|recovery))$"
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', default='build/core')
    parser.add_argument('--jobs', default='auto', metavar='auto|1..32')
    parser.add_argument('--local-windows', action='store_true')
    args = parser.parse_args()
    jobs = args.jobs
    if str(jobs).lower() == 'auto':
        import os
        jobs = max(4, min(12, (os.cpu_count() or 4) // 2))
    root = Path(__file__).resolve().parents[2]
    configure = ['cmake', '-S', '.', '-B', args.build_dir, '-DCMAKE_BUILD_TYPE=Release',
                 '-DMRS_BUILD_ASIO=OFF', '-DMRS_BUILD_VST3=OFF', '-DMRS_BUILD_ARA=OFF', '-DMRS_BUILD_JUCE_UI=OFF']
    build = ['cmake', '--build', args.build_dir, '--config', 'Release', '--target', *TARGETS,
             '--parallel', str(jobs)]
    if args.local_windows:
        configure += ['-G', 'Visual Studio 18 2026', '-A', 'x64', '-DMRS_BUILD_DESKTOP=OFF',
                      '-DFETCHCONTENT_FULLY_DISCONNECTED=ON']
    else:
        build += ['--', '-k']  # preserve the Ubuntu Make CI behavior
    test = ['ctest', '--test-dir', args.build_dir, '-C', 'Release', '--output-on-failure',
            '--no-tests=error', '-R', TESTS]
    for command in (configure, build, test):
        result = subprocess.run(command, cwd=root, check=False)
        if result.returncode:
            return result.returncode
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
