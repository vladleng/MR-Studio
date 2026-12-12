"""Contract tests for the standalone Separation A/B reuse decision."""
import hashlib
import unittest
from datetime import datetime, timedelta, timezone

from separation_ab_reuse import (
    BANNER, VERSION, artifact_payload, candidate_source, normalized_metadata,
    reusable_report,
)

NOW = datetime(2026, 12, 6, tzinfo=timezone.utc)
TARGET, SOURCE = 'a' * 40, 'b' * 40
FINGERPRINT = 'c' * 64
SLUG = 'vladleng/MR-Studio'
BRANCH = 'mrs/478-separation'
RUN_ID = 101


class SeparationABReuseTests(unittest.TestCase):
    def setUp(self):
        self.event = {'action': 'synchronize', 'pull_request': {
            'head': {'sha': TARGET, 'ref': BRANCH, 'repo': {'full_name': SLUG}},
            'base': {'ref': 'main', 'repo': {'full_name': SLUG}},
        }}
        self.run = {'id': RUN_ID, 'head_sha': SOURCE, 'head_branch': BRANCH,
                    'head_repository': {'full_name': SLUG}, 'event': 'pull_request',
                    'status': 'completed', 'conclusion': 'success', 'run_attempt': 1,
                    'created_at': (NOW - timedelta(hours=2)).isoformat()}
        self.report = b'{"status":"PASS","threads":2,"profiles":{"dummy":{"status":"PASS"}}}'
        self.receipt = artifact_payload(SOURCE, FINGERPRINT, RUN_ID, 1, self.report)

    def test_metadata_normalization_only_removes_version_values(self):
        self.assertEqual(normalized_metadata(VERSION, b'inline constexpr std::string_view application_version = "0.19.1";\n'),
                         normalized_metadata(VERSION, b'inline constexpr std::string_view application_version = "0.19.1-Upd2";\n'))
        a = b"run-name: MR Studio 0.19.1\nenv:\n  RELEASE_BANNER: 'MR Studio 0.19.1'\n  JOBS: 2\n"
        b = a.replace(b'0.19.1', b'0.19.2')
        self.assertEqual(normalized_metadata(BANNER, a), normalized_metadata(BANNER, b))
        self.assertNotEqual(normalized_metadata(BANNER, a), normalized_metadata(BANNER, b.replace(b'JOBS: 2', b'JOBS: 3')))
        self.assertNotEqual(normalized_metadata(BANNER, a), normalized_metadata(BANNER, b.replace(b'RELEASE_BANNER', b'OTHER')))
        self.assertNotEqual(normalized_metadata(VERSION, b'// unrelated\n'), normalized_metadata(VERSION, b'// changed\n'))

    def test_only_same_repository_updated_pr_and_actual_version_metadata_change(self):
        self.assertEqual(candidate_source('pull_request', self.event, SLUG, TARGET, SOURCE, {VERSION, BANNER}), BRANCH)
        for event_name, changed in [('workflow_dispatch', {VERSION}), ('push', {VERSION}),
                                    ('pull_request', {BANNER}), ('pull_request', {VERSION, 'core/src/model.cpp'}),
                                    ('pull_request', {VERSION, '.github/workflows/separation.yml'})]:
            with self.subTest(event_name=event_name, changed=changed):
                self.assertIsNone(candidate_source(event_name, self.event, SLUG, TARGET, SOURCE, changed))
        self.event['pull_request']['head']['repo']['full_name'] = 'fork/MR-Studio'
        self.assertIsNone(candidate_source('pull_request', self.event, SLUG, TARGET, SOURCE, {VERSION}))

    def test_accepts_proven_fresh_pass(self):
        result = reusable_report([self.run], SOURCE, BRANCH, SLUG, FINGERPRINT, NOW,
                                 lambda run: (self.receipt, self.report), {'dummy'})
        self.assertEqual(result, (RUN_ID, self.report))

    def test_rejects_bad_fingerprint_expiry_foreign_branch_and_failed_evidence(self):
        for changed in [{'created_at': (NOW-timedelta(days=2)).isoformat()},
                        {'head_branch': 'other'}, {'head_repository': {'full_name': 'fork/MR-Studio'}},
                        {'head_sha': TARGET}, {'status': 'in_progress'}, {'conclusion': 'failure'}, {'conclusion': 'cancelled'}]:
            with self.subTest(changed=changed):
                self.assertIsNone(reusable_report([dict(self.run, **changed)], SOURCE, BRANCH, SLUG, FINGERPRINT, NOW,
                                                  lambda run: (self.receipt, self.report), {'dummy'}))
        self.assertIsNone(reusable_report([self.run], SOURCE, BRANCH, SLUG, 'd'*64, NOW,
                                          lambda run: (self.receipt, self.report), {'dummy'}))
        self.assertIsNone(reusable_report([self.run], SOURCE, BRANCH, SLUG, FINGERPRINT, NOW,
                                          lambda run: (self.receipt, self.report), {'another-profile'}))
        self.assertIsNone(reusable_report([self.run], SOURCE, BRANCH, SLUG, FINGERPRINT, NOW,
                                          lambda run: (self.receipt, self.report + b' '), {'dummy'}))
        wrong = dict(self.receipt, report_sha256=hashlib.sha256(self.report).hexdigest(), run_attempt=2)
        self.assertIsNone(reusable_report([self.run], SOURCE, BRANCH, SLUG, FINGERPRINT, NOW,
                                          lambda run: (wrong, self.report), {'dummy'}))

    def test_newest_pending_prevents_fallback_to_older_pass(self):
        newer = dict(self.run, id=102, status='in_progress')
        self.assertIsNone(reusable_report([self.run, newer], SOURCE, BRANCH, SLUG, FINGERPRINT, NOW,
                                          lambda run: (self.receipt, self.report), {'dummy'}))

    def test_exact_tree_normalization_in_git(self):
        import os
        from pathlib import Path
        import subprocess
        import tempfile

        from separation_ab_reuse import tree_fingerprint

        with tempfile.TemporaryDirectory() as directory:
            old = Path.cwd()
            try:
                os.chdir(directory)
                subprocess.run(['git', 'init', '-q'], check=True)
                def commit():
                    subprocess.run(['git', 'add', '.'], check=True)
                    subprocess.run(['git', '-c', 'user.name=CI', '-c', 'user.email=ci@example.test',
                                    'commit', '-qm', 'fixture'], check=True)
                    return tree_fingerprint('HEAD')
                for file, value in [(VERSION, 'inline constexpr std::string_view application_version = "0.19.1";\n'),
                                    (BANNER, 'run-name: MR Studio 0.19.1\n'), ('other.txt', 'original\n')]:
                    path = Path(file)
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(value, encoding='utf-8')
                original = commit()
                for path in (Path(VERSION), Path(BANNER)):
                    path.write_text(path.read_text().replace('0.19.1', '0.19.2'), encoding='utf-8')
                self.assertEqual(original, commit())
                Path('other.txt').write_text('changed\n', encoding='utf-8')
                self.assertNotEqual(original, commit())
            finally:
                os.chdir(old)

    def test_fresh_checks_and_release_evidence_still_surround_optional_reuse(self):
        from pathlib import Path

        workflow = Path('.github/workflows/separation.yml').read_text(encoding='utf-8')
        lookup = workflow.index('name: Look for a compatible')
        for fresh in ('name: Build and test Windows host', 'name: Real clip to project assets',
                      'name: Explicit managed runtime/model setup', 'name: Python offline contracts'):
            self.assertLess(workflow.index(fresh), lookup)
        self.assertIn('if ($LASTEXITCODE) { throw \'Real selected-stem A/B failed\' }', workflow)
        self.assertIn("steps.reuse.outcome }}' -eq 'success'", workflow)
        self.assertLess(lookup, workflow.index('name: Record successful source and profile evidence'))
        self.assertIn('python tools/ci/ci_evidence.py separation.yml separation', workflow)
