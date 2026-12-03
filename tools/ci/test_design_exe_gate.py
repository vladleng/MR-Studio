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
