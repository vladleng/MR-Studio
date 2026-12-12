"""The Windows timeout exception must not admit changed or unverified inputs."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

from verify_ci_evidence import (RELEASE_WORKFLOW, timeout_only_parent,
                                verify_existing)

WORKFLOW = b'jobs:\n  studio:\n    runs-on: windows-2022\n    timeout-minutes: 60\n  package:\n    timeout-minutes: 10\n'
CORE = 'core-contracts.yml'


class TimeoutOnlyGitTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        cwd = Path.cwd()
        os.chdir(temp.name)
        self.addCleanup(os.chdir, cwd)
        self.git('init', '-q')
        self.git('config', 'user.email', 'tests@example.invalid')
        self.git('config', 'user.name', 'CI tests')
        self.workflow = Path(RELEASE_WORKFLOW)
        self.workflow.parent.mkdir(parents=True)
        self.workflow.write_bytes(WORKFLOW)
        self.git('add', '.')
        self.git('commit', '-qm', 'base')
        self.parent = self.git('rev-parse', 'HEAD')

    def git(self, *args):
        return subprocess.check_output(['git', *args], text=True).strip()

    def commit(self, workflow, extra=False, chmod=False):
        self.workflow.write_bytes(workflow)
        if extra:
            Path('source.cpp').write_text('changed')
        self.git('add', '.')
        if chmod:
            self.git('update-index', '--chmod=+x', RELEASE_WORKFLOW)
        self.git('commit', '-qm', 'test change')
        return self.git('rev-parse', 'HEAD')

    def test_only_studio_timeout_reuses_first_parent(self):
        sha = self.commit(WORKFLOW.replace(b'60', b'90'))
        self.assertEqual(timeout_only_parent(sha), self.parent)

    def test_other_file_disables_reuse(self):
        sha = self.commit(WORKFLOW.replace(b'60', b'90'), extra=True)
        self.assertIsNone(timeout_only_parent(sha))

    def test_other_workflow_setting_disables_reuse(self):
        sha = self.commit(WORKFLOW.replace(b'60', b'90').replace(b'2022', b'2025'))
        self.assertIsNone(timeout_only_parent(sha))

    def test_timeout_of_another_job_is_not_allowed(self):
        sha = self.commit(WORKFLOW.replace(b'10', b'15'))
        self.assertIsNone(timeout_only_parent(sha))

    def test_executable_bit_change_is_not_allowed(self):
        sha = self.commit(WORKFLOW.replace(b'60', b'90'), chmod=True)
        self.assertIsNone(timeout_only_parent(sha))

    def test_no_parent_disables_reuse(self):
        self.assertIsNone(timeout_only_parent(self.parent))


class TimeoutEvidenceTests(unittest.TestCase):
    def setUp(self):
        stub = patch('verify_ci_evidence.definition_hash', return_value='definition')
        stub.start()
        self.addCleanup(stub.stop)
        self.prior_run = self.run_for('previous', 1)

    @staticmethod
    def run_for(sha, number, status='completed', conclusion='success'):
        return dict(head_sha=sha, id=number, event='pull_request',
                    path=f'.github/workflows/{CORE}', status=status, conclusion=conclusion)

    @staticmethod
    def artifact(sha, definition='definition'):
        return dict(schema=1, sha=sha, workflow=CORE, definition=definition, checks=['core'])

    def verify(self, current=(), prior_artifact=None):
        def available():
            return ('previous', [self.prior_run],
                    prior_artifact or (lambda *_: self.artifact('previous')))
        return verify_existing('current', 'studio-ui', False, current,
                               lambda *_: self.artifact('current'), 'my-branch', available)

    def test_parent_pass_used_only_to_fill_missing_check(self):
        self.assertIn('reused for current', self.verify()[0])
        self.assertNotIn('reused', self.verify([self.run_for('current', 2)])[0])

    def test_current_failure_or_pending_cannot_be_replaced(self):
        for status, conclusion, message in [('completed', 'failure', 'Inspect'),
                                             ('in_progress', None, 'Wait')]:
            with self.subTest(status=status), self.assertRaisesRegex(ValueError, message):
                self.verify([self.run_for('current', 2, status, conclusion)])

    def test_parent_evidence_must_match_definition_and_sha(self):
        for sha, definition in [('previous', 'other'), ('other', 'definition')]:
            with self.subTest(sha=sha, definition=definition), self.assertRaisesRegex(ValueError, 'does not match'):
                self.verify(prior_artifact=lambda *_: self.artifact(sha, definition))

    def test_parent_artifact_missing_or_expired_denies_reuse(self):
        def expired(*_):
            raise ValueError('successful execution evidence missing or expired')
        with self.assertRaisesRegex(ValueError, 'expired'):
            self.verify(prior_artifact=expired)

    def test_no_eligible_parent_requires_new_result(self):
        with self.assertRaisesRegex(ValueError, 'missing check'):
            verify_existing('current', 'studio-ui', False, [], lambda *_: None,
                            'my-branch', lambda: None)
