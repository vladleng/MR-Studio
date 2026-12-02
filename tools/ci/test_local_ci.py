"""Local CI tests using tiny committed fixtures; no SDK, compile or package required."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

import build_processes
import local_ci
from local_ci import Queue, STAGES

RUNNER = Path(__file__).with_name('local_ci.py').resolve()


class PlanTests(unittest.TestCase):
    """Pure planning logic: profiles, products, parallelism and package names."""

    def test_jobs_auto_uses_half_of_the_logical_cpus(self):
        with mock.patch.object(local_ci.os, 'cpu_count', return_value=16):
            self.assertEqual(local_ci.resolve_jobs('auto'), 8)
        with mock.patch.object(local_ci.os, 'cpu_count', return_value=64):
            self.assertEqual(local_ci.resolve_jobs('auto'), 12)
        with mock.patch.object(local_ci.os, 'cpu_count', return_value=4):
            self.assertEqual(local_ci.resolve_jobs('auto'), 4)
        self.assertEqual(local_ci.resolve_jobs('6'), 6)
        with self.assertRaises(RuntimeError):
            local_ci.resolve_jobs('64')

    def test_affected_product_is_detected(self):
        cases = {
            ('apps/studio/src/Main.cpp',): 'studio',
            ('apps/live/src/Main.cpp',): 'live',
            ('core/audio/src/engine.cpp',): 'both',
            ('apps/studio/src/a.cpp', 'apps/live/src/b.cpp'): 'both',
            ('docs/README.md',): 'studio',
        }
        for paths, expected in cases.items():
            with mock.patch.object(local_ci, 'changed_paths', return_value=list(paths)):
                self.assertEqual(local_ci.resolve_product(Path('.'), 'a' * 40, 'auto'), expected)
        with mock.patch.object(local_ci, 'changed_paths', return_value=['apps/studio/src/Main.cpp']):
            self.assertEqual(local_ci.resolve_product(Path('.'), 'a' * 40, 'both'), 'both')

    def test_candidate_stage_order_and_optional_tests(self):
        self.assertEqual(local_ci.candidate_stages(), local_ci.CANDIDATE_STAGES)
        with_tests = local_ci.candidate_stages('^core$')
        self.assertLess(with_tests.index('staging'), with_tests.index('tests'))
        self.assertLess(with_tests.index('tests'), with_tests.index('package'))
        self.assertNotIn('tests', local_ci.candidate_stages())

    def test_package_labels_follow_the_delivery_convention(self):
        versions = {'studio': '0.16.1-Upd1', 'live': '0.9.8'}
        sha = 'f4f85df5' + '0' * 32
        self.assertEqual(local_ci.package_label('studio', versions, sha, True),
                         'studio-0.16.1-Upd1-ara-true-f4f85df5')
        self.assertEqual(local_ci.package_label('live', versions, sha, False),
                         'live-0.9.8-ara-false-f4f85df5')
        self.assertEqual(local_ci.package_label('both', versions, sha, True),
                         'studio-live-0.16.1-Upd1-0.9.8-ara-true-f4f85df5')

    def test_cache_match_detects_profile_drift(self):
        with tempfile.TemporaryDirectory() as name:
            repo = Path(name).resolve()
            tree = repo / 'build' / 'tree'
            tree.mkdir(parents=True)
            expected = local_ci.expected_cache(repo, 'studio')
            lines = [f'{key}:STRING={value}' for key, value in expected.items()]
            (tree / 'CMakeCache.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
            self.assertEqual(local_ci.cache_matches(repo, 'studio', tree), (True, None))
            lines = ['CMAKE_GENERATOR:INTERNAL=Ninja' if line.startswith('CMAKE_GENERATOR:') else line
                     for line in lines]
            (tree / 'CMakeCache.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
            matched, key = local_ci.cache_matches(repo, 'studio', tree)
            self.assertFalse(matched)
            self.assertEqual(key, 'CMAKE_GENERATOR')


class VersionPreflightTests(unittest.TestCase):
    """LOCAL derives versions from version.hpp; CLOUD still requires a matching run-name."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.file('apps/studio-desktop/include/mrs/version.hpp',
                  'inline constexpr std::string_view application_version = "0.16.1-Upd1";\n'
                  'inline constexpr std::string_view live_application_version = "0.9.8";\n')
        self.file('cmake/Juce.cmake',
                  'juce_add_gui_app(MoonRiverStudioJuce VERSION ${PROJECT_VERSION} PRODUCT_NAME "Studio")\n'
                  'juce_add_gui_app(MRLiveJuce VERSION ${MRS_LIVE_BINARY_VERSION} PRODUCT_NAME "Live")\n')
        self.file('CMakeLists.txt',
                  'project(MoonRiverStudio VERSION "${MRS_STUDIO_BINARY_VERSION}" LANGUAGES C CXX)\n'
                  'set(MRS_LIVE_BINARY_VERSION "${CMAKE_MATCH_2}")\n')
        self.file('.github/workflows/audio-engine.yml',
                  "run-name: MR Studio 0.15.4-Upd5 / MR Live 0.9.8 - Windows Release\n")
        self.banner = 'MR Studio 0.16.1-Upd1 / MR Live 0.9.8 - Windows Release'

    def file(self, path, text):
        target = self.root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding='utf-8')

    def test_local_reads_versions_from_the_header(self):
        self.assertEqual(local_ci.read_source_versions(self.root),
                         {'studio': '0.16.1-Upd1', 'live': '0.9.8'})

    def test_cloud_preflight_still_rejects_a_stale_run_name(self):
        with self.assertRaisesRegex(ValueError, 'workflow run-name'):
            local_ci.validate_sources(self.root, self.banner)

    def test_local_preflight_ignores_the_cloud_run_name(self):
        self.assertEqual(local_ci.validate_sources(self.root, self.banner, check_workflow=False),
                         {'studio': '0.16.1', 'live': '0.9.8'})

    def test_banner_mismatch_is_rejected_in_both_modes(self):
        for workflow in (True, False):
            with self.assertRaisesRegex(ValueError, 'release banner'):
                local_ci.validate_sources(self.root, self.banner.replace('0.9.8', '0.9.7'),
                                          check_workflow=workflow)


@unittest.skipUnless(os.name == 'nt' and shutil.which('powershell.exe'), 'requires Windows worker')
class LocalCiTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='mrs ci ')
        self.addCleanup(temp.cleanup)
        self.repo = Path(temp.name)
        self.git('init', '-q')
        self.git('config', 'user.name', 'Local CI Tests')
        self.git('config', 'user.email', 'ci@example.invalid')
        self.file('.gitignore', '/build/\n__pycache__/\n')
        self.file('tools/Enter-DevEnvironment.ps1', 'param([switch]$BuildToolsOnly)\n# Stub developer environment\n')
        self.file('tools/ci/sdk-lock.json', '{}')
        self.file('tools/ci/test_existing_gate.py', 'import unittest\nclass Check(unittest.TestCase):\n'
                  '    def test_snapshot(self):\n        self.assertTrue(True)\n')
        self.file('tools/ci/check_core.py',
                  'import os, sys, time\nfrom pathlib import Path\n'
                  'root = Path(os.environ["MRS_CI_BUILD"]).parent\n'
                  'scratch = Path(os.environ["TEMP"])\n'
                  'assert scratch == Path(os.environ["TMP"]) and scratch.name == root.name\n'
                  '(scratch / "fixture").write_text("writable scratch")\n'
                  'flag = root / "hold"\n'
                  'deadline = time.monotonic() + 20\n'
                  'while flag.exists() and time.monotonic() < deadline:\n    time.sleep(0.05)\n'
                  'assert not flag.exists(), "fixture timed out"\n'
                  'marker = Path("marker").read_text().strip()\n'
                  'print(f"snapshot={marker}")\nsys.exit(7 if marker == "bad" else 0)\n')
        self.file('tools/ci/Test-GuiCompile.ps1',
                  'param($Product,$BuildDir,$SdkRoot,$Jobs,[switch]$LocalWindows)\n'
                  'if (!$LocalWindows) { throw "Expected Windows mode" }; Write-Output "gui=$Product"\n')
        self.file('tools/ci/Test-RemovedNativePackage.ps1', 'Write-Output "contracts ran"\n')
        self.good = self.commit('good')

    def file(self, path, text):
        target = self.repo / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding='utf-8')

    def git(self, *args):
        return subprocess.check_output(['git', *args], cwd=self.repo, text=True).strip()

    def commit(self, marker):
        self.file('marker', marker + '\n')
        self.git('add', '.')
        self.git('commit', '-qm', marker)
        return self.git('rev-parse', 'HEAD')

    def cli(self, *args):
        return subprocess.run(self.command(*args), capture_output=True, text=True, timeout=60)

    def command(self, *args):
        return [sys.executable, str(RUNNER), '--repo', str(self.repo), *map(str, args)]

    def json(self, *args):
        args = list(args)
        if args and args[0] == 'submit' and '--no-autostart' not in args:
            args.append('--no-autostart')
        result = self.cli(*args)
        self.assertEqual(result.returncode, 0, result.stderr)
        return json.loads(result.stdout)

    def test_dirty_requires_full_commit_sha(self):
        self.file('marker', 'edited\n')
        self.assertIn('dirty', self.cli('submit', '--no-autostart').stderr)
        self.assertIn('full Git commit', self.cli('submit', '--sha', self.good[:7]).stderr)
        self.assertIn('not a tag or tree', self.cli('submit', '--sha', self.git('rev-parse', 'HEAD^{tree}')).stderr)
        self.assertEqual(self.json('submit', '--sha', self.good)['sha'], self.good)
        self.assertEqual(len(self.json('status')), 1)

    def test_submit_reports_the_plan_when_dry_run(self):
        plan = self.json('submit', '--profile', 'candidate', '--product', 'studio', '--dry-run')
        self.assertEqual(plan['profile'], 'candidate')
        self.assertEqual(plan['product'], 'studio')
        self.assertEqual(plan['stages'], list(local_ci.CANDIDATE_STAGES))
        self.assertIn('build', plan['stages'])
        self.assertGreaterEqual(plan['jobs'], 4)
        self.assertIn('build/local-windows/studio', plan['build_dir'].replace('\\', '/'))
        self.assertIn('mrs_crash_reporter', plan['targets'])
        self.assertEqual(self.json('status'), [])

    def test_fifo_lock_fail_fast_and_snapshot(self):
        first = self.json('submit', '--product', 'live')
        bad = self.commit('bad')
        self.git('replace', self.good, bad)
        self.assertEqual(self.git('show', f'{self.good}:marker'), 'bad')
        second = self.json('submit', '--sha', bad, '--product', 'studio')
        self.file('marker', 'uncommitted\n')
        release = self.repo / f"build/local-ci/runs/{first['id']}/hold"
        self.file(release.relative_to(self.repo), '')
        with subprocess.Popen(self.command('work', '--drain'), stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as worker:
            try:
                deadline = time.monotonic() + 20
                while time.monotonic() < deadline:
                    current = self.json('status', first['id'])
                    if current['report']['stages']['fast-core']['status'] == 'running':
                        break
                    self.assertIsNone(worker.poll(), 'worker exited before Fast Core started')
                    time.sleep(0.1)
                else:
                    self.fail('worker did not start Fast Core')
                self.assertEqual(self.json('status', second['id'])['status'], 'queued')
                competing = self.cli('work', '--drain')
                self.assertEqual(competing.returncode, 1)
                self.assertIn('Another worker', competing.stderr)
            finally:
                release.unlink()
            stdout, stderr = worker.communicate(timeout=60)
        self.assertEqual(worker.returncode, 1, stderr)
        passed, failed = [self.json('status', job['id']) for job in (first, second)]
        self.assertEqual(passed['sha'], self.good)
        self.assertEqual(passed['profile'], 'check')
        self.assertEqual(passed['product'], 'live')
        scratch = Path(passed['report']['scratch'])
        self.assertEqual(scratch, self.repo.resolve() / 'build' / 'ci-t' / str(first['id']))
        self.assertTrue((scratch / 'fixture').is_file())
        for name in STAGES:
            self.assertEqual(passed['report']['stages'][name]['status'], 'pass')
        self.assertIn('snapshot=good', self.log(passed, 'fast-core'))
        self.assertIn('gui=live', self.log(passed, 'gui-compile'))
        self.assertIn('contracts ran', self.log(passed, 'packaging-contracts'))
        self.assertEqual(failed['sha'], bad)
        self.assertEqual(failed['report']['stages']['fast-core']['exit_code'], 7)
        for name in STAGES[2:]:
            self.assertEqual(failed['report']['stages'][name], {'status': 'skipped'})
        self.assertEqual(self.git('rev-parse', 'HEAD'), bad)
        self.assertEqual((self.repo / 'marker').read_text().strip(), 'uncommitted')
        self.assertEqual(self.git('worktree', 'list', '--porcelain').count('worktree '), 1)

    def test_worker_accepts_custom_scratch_root(self):
        submitted = self.json('submit')
        custom = self.repo / 'build' / 'short'
        finished = self.cli('work', '--drain', '--scratch-root', custom)
        self.assertEqual(finished.returncode, 0, finished.stderr)
        result = self.json('status', submitted['id'])
        scratch = custom.resolve() / str(submitted['id'])
        self.assertEqual(Path(result['report']['scratch']), scratch)
        self.assertTrue((scratch / 'fixture').is_file())

    def test_older_commit_without_ci_scripts_fails_preflight(self):
        self.git('rm', '-q', 'tools/ci/check_core.py')
        self.git('commit', '-qm', 'missing check')
        job = self.json('submit')
        self.assertEqual(self.cli('work', '--drain').returncode, 1)
        result = self.json('status', job['id'])
        self.assertIn('no tools/ci/check_core.py', self.log(result, 'source-preflight'))
        self.assertEqual(result['report']['stages']['fast-core'], {'status': 'skipped'})

    def test_restart_marks_abandoned_run_interrupted(self):
        submitted = self.json('submit')
        queue = Queue(self.repo)
        try:
            submitted['status'] = 'running'
            submitted['report']['stages']['source-preflight']['status'] = 'running'
            queue.save(submitted)
        finally:
            queue.close()
        self.assertEqual(self.cli('work', '--drain').returncode, 1)
        result = self.json('status', submitted['id'])
        self.assertEqual(result['status'], 'interrupted')
        self.assertEqual(result['report']['stages']['source-preflight']['status'], 'interrupted')
        self.assertEqual(result['report']['stages']['fast-core']['status'], 'skipped')

    def log(self, job, stage):
        return Path(job['report']['stages'][stage]['log']).read_text(encoding='utf-8', errors='replace')


@unittest.skipUnless(os.name == 'nt', 'requires Windows process inspection')
class BuildProcessTests(unittest.TestCase):
    def test_own_process_tree_is_inspected_and_stopped(self):
        child = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(60)'])
        self.addCleanup(lambda: child.poll() is None and child.kill())
        self.assertTrue(build_processes.alive(child.pid))
        self.assertIn(child.pid, build_processes.descendants(os.getpid()))
        activity = build_processes.tree_activity(child.pid, interval=0.2)
        self.assertEqual(activity['root_pid'], child.pid)
        self.assertGreaterEqual(activity['processes'], 1)
        stopped = build_processes.stop_tree(child.pid)
        self.assertTrue(stopped['stopped'])
        time.sleep(0.5)
        self.assertFalse(build_processes.alive(child.pid))

    def test_unknown_pid_is_not_stopped(self):
        result = build_processes.stop_tree(999_999)
        self.assertFalse(result['stopped'])

    def test_stop_refuses_an_active_tree_and_only_touches_its_own_pid(self):
        repo = Path(tempfile.mkdtemp(prefix='mrs-stop-'))
        self.addCleanup(shutil.rmtree, repo, True)
        queue = local_ci.Queue(repo)
        self.addCleanup(queue.close)
        job_id = queue.submit('a' * 40, 'check', 'studio', 4)
        job = queue.rows('where id=?', (job_id,))[0]
        busy = subprocess.Popen([sys.executable, '-c', 'while True: pass'])
        self.addCleanup(lambda: busy.poll() is None and busy.kill())
        job['status'] = 'running'
        job['report']['stages']['source-preflight'] = {'status': 'running', 'pid': busy.pid}
        queue.save(job)
        with self.assertRaisesRegex(RuntimeError, 'still active'):
            local_ci.stop_job(queue, job_id, force=False)
        self.assertTrue(build_processes.alive(busy.pid))
        result = local_ci.stop_job(queue, job_id, force=True)
        self.assertTrue(result[0]['stopped'])
        time.sleep(0.5)
        self.assertFalse(build_processes.alive(busy.pid))
        self.assertEqual(queue.rows('where id=?', (job_id,))[0]['report']['stopped_pids'], [busy.pid])


if __name__ == '__main__':
    unittest.main()
