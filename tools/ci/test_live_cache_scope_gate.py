"""Complete-diff and workflow contracts for the MR Live compiler cache."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from live_cache_scope import cache_eligibility


class LiveCacheDiffTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.run_git('init', '-q')
        self.run_git('config', 'user.name', 'CI')
        self.run_git('config', 'user.email', 'ci@example.invalid')
        self.write('apps/studio-juce/src/LiveItemEditor.h', 'original')
        self.base = self.commit()

    def run_git(self, *args):
        return subprocess.check_output(['git', *args], cwd=self.root, stderr=subprocess.PIPE)

    def commit(self):
        self.run_git('add', '.')
        self.run_git('commit', '-qm', 'fixture')
        return self.run_git('rev-parse', 'HEAD').decode().strip()

    def write(self, file, text):
        path = self.root / file
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def eligible(self, base, head):
        with patch('live_cache_scope.git', self.run_git):
            return cache_eligibility(base, head)

    def test_isolated_functional_live_editor_change_is_eligible(self):
        self.write('apps/studio-juce/src/LiveItemEditor.h', 'a new edit operation')
        self.write('tests/live_item_editor_checks.hpp', 'contract')
        self.assertTrue(self.eligible(self.base, self.commit())[0])

    def test_mix_with_foundation_or_unknown_path_is_clean(self):
        for file in (
            'core/audio/src/engine.cpp', 'apps/studio-juce/src/Desktop.cpp',
            'apps/studio-juce/src/LivePlaybackState.h', 'apps/studio-juce/src/LiveDocument.h',
            'CMakeLists.txt', 'cmake/Juce.cmake', 'sdk/vendor.zip',
            'tools/ci/sdk-lock.json', 'tools/ci/Package-Windows.ps1', 'unclassified.txt',
        ):
            with self.subTest(file=file):
                self.run_git('reset', '--hard', self.base)
                self.write('apps/studio-juce/src/LiveItemEditor.h', 'functional change')
                self.write(file, 'changed')
                allowed, reason = self.eligible(self.base, self.commit())
                self.assertFalse(allowed)
                self.assertIn(file, reason)

    def test_missing_empty_or_wrong_sha_is_clean(self):
        self.assertFalse(self.eligible(self.base, self.base)[0])
        self.assertFalse(self.eligible('', self.base)[0])
        self.assertFalse(self.eligible('c' * 40, self.base)[0])
        self.assertFalse(self.eligible(self.base, 'c' * 40)[0])

    def test_rename_or_mode_change_is_clean(self):
        self.run_git('mv', 'apps/studio-juce/src/LiveItemEditor.h',
                     'apps/studio-juce/src/LiveCardEditor.h')
        self.assertFalse(self.eligible(self.base, self.commit())[0])
        self.run_git('reset', '--hard', self.base)
        editor = self.root / 'apps/studio-juce/src/LiveItemEditor.h'
        editor.chmod(0o755)
        self.assertFalse(self.eligible(self.base, self.commit())[0])

    def test_shallow_history_is_clean(self):
        self.write('apps/studio-juce/src/LiveItemEditor.h', 'changed')
        head = self.commit()
        original_git = self.run_git

        def shallow_git(*args):
            if args == ('rev-parse', '--is-shallow-repository'):
                return b'true\n'
            return original_git(*args)

        with patch('live_cache_scope.git', shallow_git):
            self.assertFalse(cache_eligibility(self.base, head)[0])


class LiveCacheWorkflowTests(unittest.TestCase):
    def test_manual_release_never_selects_live_cache(self):
        from live_cache_scope import main
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory) / 'outputs'
            with patch.dict(os.environ, {'GITHUB_EVENT_NAME': 'workflow_dispatch',
                                         'GITHUB_OUTPUT': str(output)}):
                main()
            self.assertFalse(output.exists())

    def test_checkout_and_tools_gate_cache_but_not_package_contracts(self):
        workflow = Path('.github/workflows/audio-engine.yml').read_text()
        self.assertIn("needs.plan.outputs.scope == 'live' && '0' || '2'", workflow)
        self.assertIn("if($env:CHECK_SCOPE -eq 'live' -and $env:BUILD_ARA -eq 'false')", workflow)
        self.assertIn('python tools/ci/live_cache_scope.py', workflow)
        self.assertIn('steps.release_toolchain.outcome == \'success\'', workflow)
        self.assertLess(workflow.index('Reject superseded candidate'),
                        workflow.index('Select Release object cache or clean build'))
        self.assertIn('mrs-release-objects-v1-${{ steps.release_cache.outputs.profile }}-', workflow)
        self.assertIn("needs.studio.outputs.scope != 'separation'", workflow)
        self.assertIn('Confirm tested binaries match staged payload', workflow)
