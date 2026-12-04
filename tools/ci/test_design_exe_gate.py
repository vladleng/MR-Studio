import json
import os
import tempfile
import unittest
from pathlib import Path
from design_exe_request import requested
from stage_design_exe import stage
from studio_ui_profile import TESTS, TARGETS


class DesignExeTests(unittest.TestCase):
    def test_explicit_same_repository_opt_in_only(self):
        env = dict(GITHUB_REPOSITORY='o/r', GITHUB_WORKFLOW='Windows JUCE GUI compile')
        event = dict(pull_request=dict(title='[design-ui] Design checks',
                     base=dict(ref='main'), head=dict(repo=dict(full_name='o/r'))))
        self.assertTrue(requested('pull_request', event, env))
        event['pull_request']['head']['repo']['full_name'] = 'fork/r'
        self.assertFalse(requested('pull_request', event, env))
        self.assertFalse(requested('workflow_dispatch', {}, env))
        env['REQUEST_DESIGN_EXE'] = 'true'
        self.assertTrue(requested('workflow_dispatch', {}, env))
        env['GITHUB_WORKFLOW'] = 'Windows Studio Release'
        self.assertFalse(requested('workflow_dispatch', {}, env))

    def test_shared_profile_contains_design_checks_without_unrelated_suites(self):
        self.assertIn('juce_track_header_layout', TESTS)
        self.assertIn('juce_svg_runtime', TESTS)
        self.assertIn('juce_track_folders', TESTS)
        self.assertIn('juce_track_rename', TESTS)
        self.assertEqual(len(set(TESTS)), len(TESTS))
        self.assertIn('MoonRiverStudioJuce', TARGETS)
        for name in (*TESTS, *TARGETS):
            for unrelated in ('transcription', 'separation', 'dsp', 'mrs_core_tests', 'mrs_audio_tests'):
                self.assertNotIn(unrelated, name)

    def test_design_compile_cache_is_opt_in_and_keeps_runtime_gates(self):
        workflow = Path('.github/workflows/windows-juce-gui-compile.yml').read_text()
        cmake = Path('CMakeLists.txt').read_text()
        juce = Path('cmake/Juce.cmake').read_text()
        self.assertIn('option(MRS_DESIGN_COMPILE_CACHE', cmake)
        self.assertLess(cmake.index('cmake_policy(SET CMP0141 NEW)'), cmake.index('project(MoonRiverStudio'))
        self.assertIn('set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT Embedded)', cmake)
        self.assertIn('set(mrs_debug_records /Zi)', juce)
        self.assertIn('set(mrs_debug_records /Z7)', juce)
        self.assertIn("'-G','Ninja Multi-Config'", workflow)
        self.assertIn("'-DCMAKE_CXX_COMPILER_LAUNCHER=sccache'", workflow)
        self.assertIn("else{$generator=@('-G','Visual Studio 17 2022','-A','x64')}", workflow)
        self.assertIn('SCCACHE_CACHE_SIZE: 2G', workflow)
        self.assertIn('Restore Design UI compiled object cache', workflow)
        self.assertIn('Save reusable compiled object cache', workflow)
        self.assertIn('sccache --show-stats', workflow)
        self.assertLess(workflow.index('name: Run required studio-ui checks on diagnostic EXE'),
                        workflow.index('name: Upload separate diagnostic EXE'))
        # No cached application executable, private SDK or CI evidence.
        self.assertEqual(workflow.count('path: ${{ env.SCCACHE_DIR }}'), 2)
        self.assertNotIn('MRS_DESIGN_COMPILE_CACHE', Path('.github/workflows/audio-engine.yml').read_text())

    def test_release_cache_is_separate_and_never_weakens_packaging_or_asio_policy(self):
        workflow = Path('.github/workflows/audio-engine.yml').read_text()
        configure = Path('tools/ci/Configure-Windows.ps1').read_text()
        cmake = Path('CMakeLists.txt').read_text()
        juce = Path('cmake/Juce.cmake').read_text()
        self.assertIn('option(MRS_RELEASE_COMPILE_CACHE', cmake)
        self.assertIn('if(MRS_DESIGN_COMPILE_CACHE AND MRS_RELEASE_COMPILE_CACHE)', cmake)
        self.assertIn('set_target_properties(portaudio mrs_asio PROPERTIES', cmake)
        self.assertIn('C_COMPILER_LAUNCHER "" CXX_COMPILER_LAUNCHER ""', cmake)
        self.assertIn('if(NOT MRS_BUILD_ASIO OR NOT BUILD_TESTING)', juce)
        self.assertIn('STREQUAL "studio-ui" AND MRS_BUILD_ARA AND NOT MRS_BUILD_LIVE', juce)
        self.assertIn('STREQUAL "live" AND NOT MRS_BUILD_ARA AND MRS_BUILD_LIVE', juce)
        self.assertIn("'-DMRS_BUILD_ASIO=ON'", configure)
        self.assertIn("'-DBUILD_TESTING=ON'", configure)
        self.assertIn("'-G','Ninja Multi-Config'", configure)
        self.assertIn("'-DMRS_RELEASE_COMPILE_CACHE=ON'", configure)
        self.assertIn("$generator=@('-G','Visual Studio 17 2022','-A','x64')", configure)
        self.assertIn("$studioCache=$StudioOnly -and $Ara -and $env:CHECK_SCOPE -eq 'studio-ui'", configure)
        self.assertIn("$liveCache=!$StudioOnly -and !$Ara -and $env:CHECK_SCOPE -eq 'live'", configure)
        self.assertIn("$env:CHECK_SCOPE -eq 'studio-ui' -and $env:BUILD_ARA -eq 'true'", workflow)
        self.assertIn("mrs-release-sccache", workflow)
        self.assertIn("profile=studio-ara", workflow)
        self.assertNotIn("mrs-design-objects-v1-", workflow)
        self.assertEqual(workflow.count('path: ${{ env.SCCACHE_DIR }}'), 2)
        self.assertIn("key: windows-sdk-", workflow)
        self.assertIn("Verify SDKs; never cache ASIO", workflow)
        self.assertLess(workflow.index('name: Packaging configure preflight'),
                        workflow.index('name: Build Release'))
        self.assertLess(workflow.index('name: Stage and verify package binaries before tests'),
                        workflow.index('name: Test profile'))
        self.assertIn('python tools/ci/studio_ui_profile.py tests', workflow)
        self.assertIn('needs.studio.result == \'success\'', workflow)

    def test_staging_allowlist_hashes_and_diagnostic_identity(self):
        previous = Path.cwd()
        with tempfile.TemporaryDirectory() as directory:
            try:
                os.chdir(directory)
                paths = ['build/gui/MoonRiverStudioJuce_artefacts/Release/Moon River Studio JUCE.exe',
                         'build/gui/Release/mrs_vst3_scan.exe', 'build/gui/Release/mrs_crash_reporter.exe',
                         'apps/studio-juce/assets/OFL.txt', 'third_party/signalsmith-stretch/LICENSE.txt',
                         'third_party/signalsmith-linear/LICENSE.txt', 'build/sdk/juce/LICENSE.md',
                         'build/sdk/vst3/LICENSE.txt', 'build/sdk/vst3/base/LICENSE.txt',
                         'build/sdk/vst3/pluginterfaces/LICENSE.txt', 'build/sdk/vst3/public.sdk/LICENSE.txt',
                         'build/gui/Release/private.wav', 'tools/ci/sdk-lock.json']
                for name in paths:
                    path = Path(name); path.parent.mkdir(parents=True, exist_ok=True); path.write_bytes(b'fixture')
                cache = Path('build/gui/CMakeCache.txt')
                cache.write_text('MRS_BUILD_ASIO:BOOL=OFF\nMRS_BUILD_ARA:BOOL=OFF\nMRS_BUILD_LIVE:BOOL=OFF\nBUILD_TESTING:BOOL=ON\n')
                stage(Path('build/gui'), Path('out'), 'a'*40)
                manifest = json.loads(Path('out/design-ui.json').read_text())
                self.assertFalse(manifest['acceptancePackage'])
                self.assertFalse(manifest['ara'])
                self.assertEqual(manifest['source'], 'a'*40)
                self.assertEqual(len(manifest['files']), 11)
                self.assertFalse(Path('out/private.wav').exists())
                for entry in manifest['files']:
                    self.assertEqual(len(entry['sha256']), 64)
                    self.assertEqual(entry['bytes'], Path('out', entry['name']).stat().st_size)
                cache.write_text('MRS_BUILD_ASIO:BOOL=ON\n')
                with self.assertRaisesRegex(ValueError, 'configuration'):
                    stage(Path('build/gui'), Path('bad'), 'a'*40)
            finally:
                os.chdir(previous)
