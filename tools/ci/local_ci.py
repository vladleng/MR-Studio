"""MR Studio Local CI: check a committed snapshot or build a local candidate package.

The worker runs outside DSH in its own process. `submit` starts it automatically
(detached, or through a Windows autostart entry when a detached process is not
possible) and reuses an already running worker via the worker.lock guard.
"""

import argparse
import contextlib
import json
import os
import re
import sqlite3
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path

try:  # running as a script: tools/ci is sys.path[0]
    import build_processes
    from verify_package_versions import read_source_versions, validate_configured, validate_sources
except ImportError:  # imported as tools.ci.local_ci (tests)
    from . import build_processes
    from .verify_package_versions import read_source_versions, validate_configured, validate_sources

CHECK_STAGES = ('source-preflight', 'fast-core', 'gui-compile', 'packaging-contracts')
CANDIDATE_STAGES = ('source-preflight', 'configure', 'configured-resources', 'build', 'staging', 'package')
STAGES = CHECK_STAGES  # compatibility for scripts and tests that import the check stages
PROFILES = {'check': CHECK_STAGES, 'candidate': CANDIDATE_STAGES}
PRODUCTS = ('auto', 'studio', 'live', 'both')
POWERSHELL = ('powershell.exe', '-NoLogo', '-NoProfile', '-NonInteractive', '-ExecutionPolicy', 'Bypass')
DETACHED_FLAGS = 0x00000008 | 0x00000200 | 0x01000000  # DETACHED_PROCESS | NEW_PROCESS_GROUP | BREAKAWAY_FROM_JOB
TASK_NAME = 'MR Studio Local CI'


def worker_executable():
    """Prefer pythonw.exe so the background worker has no console to be interrupted from."""
    executable = Path(sys.executable)
    windowed = executable.with_name('pythonw.exe')
    return str(windowed) if windowed.is_file() else str(executable)

# Targets and build trees per product. Candidate reuses the same profile trees as
# tools/Build-Local.ps1 so an incremental build stays incremental.
PRODUCT_SPEC = {
    'studio': {'tree': 'build/local-windows/studio', 'live': False, 'ara': True,
               'targets': ['MoonRiverStudioJuce', 'mrs_vst3_scan', 'mrs_crash_reporter', 'mrs_ara_scan'],
               'scope': 'studio'},
    'live': {'tree': 'build/local-windows/live', 'live': True, 'ara': False,
             'targets': ['MRLiveJuce', 'mrs_vst3_scan', 'mrs_crash_reporter'],
             'scope': 'live'},
    'both': {'tree': 'build/local-windows/both', 'live': True, 'ara': True,
             'targets': ['MoonRiverStudioJuce', 'MRLiveJuce', 'mrs_vst3_scan', 'mrs_crash_reporter', 'mrs_ara_scan'],
             'scope': 'studio-live'},
}

SDK_FILES = ('juce/CMakeLists.txt', 'vst3/public.sdk/source/vst/hosting/module.h', 'portaudio/CMakeLists.txt')


def now():
    return datetime.now(timezone.utc).isoformat(timespec='milliseconds')


def clamp(number, low, high):
    return max(low, min(high, number))


def resolve_jobs(value):
    """Return the compiler parallelism: 'auto' uses half the logical CPUs, 4..12."""
    if value is None or str(value).lower() == 'auto':
        logical = os.cpu_count() or 4
        return clamp(logical // 2, 4, 12)
    try:
        jobs = int(value)
    except (TypeError, ValueError):
        raise RuntimeError(f'Invalid --jobs value: {value}')
    if not 1 <= jobs <= 32:
        raise RuntimeError('--jobs must be between 1 and 32.')
    return jobs


def git(repo, *args):
    result = subprocess.run(['git', '--no-replace-objects', '-C', str(repo), *args],
                            capture_output=True, check=False)
    if result.returncode:
        raise RuntimeError(result.stderr.decode('utf-8', errors='replace').strip()
                           or f'Git failed: {args[0]}')
    return result.stdout.decode('utf-8', errors='replace').strip()


def changes(repo):
    return git(repo, 'status', '--porcelain', '--untracked-files=all', '--ignore-submodules=none')


def head(repo):
    return git(repo, 'rev-parse', '--verify', 'HEAD^{commit}')


def commit_for(repo, sha):
    if sha is None:
        if changes(repo):
            raise RuntimeError('Working copy is dirty; commit changes or pass the exact committed --sha explicitly.')
        return head(repo)
    if not re.fullmatch(r'[0-9a-fA-F]{40}|[0-9a-fA-F]{64}', sha):
        raise RuntimeError('--sha must be a full Git commit SHA.')
    if git(repo, 'cat-file', '-t', sha) != 'commit':
        raise RuntimeError('--sha must identify a commit, not a tag or tree.')
    return sha.lower()


def changed_paths(repo, sha):
    parent = subprocess.run(['git', '--no-replace-objects', '-C', str(repo), 'rev-parse', '--verify', f'{sha}^'],
                            capture_output=True, check=False)
    if parent.returncode:
        return git(repo, 'ls-tree', '-r', '--name-only', sha).splitlines()
    return git(repo, 'diff', '--name-only', f'{sha}^', sha).splitlines()


def resolve_product(repo, sha, requested):
    """Pick the affected product only; never default to building both applications."""
    if requested in ('studio', 'live', 'both'):
        return requested
    paths = changed_paths(repo, sha)
    live = any(path.startswith(('apps/live', 'live/')) for path in paths)
    studio = any(path.startswith('apps/studio') for path in paths)
    shared = any(path.startswith(('core/', 'cmake/', 'third_party/', 'CMakeLists.txt', 'assets/'))
                 for path in paths)
    if live and not studio:
        return 'live'
    if studio and not live:
        return 'studio'
    if live and studio:
        return 'both'
    if shared:
        return 'both'
    return 'studio'


class Queue:
    def __init__(self, repo):
        self.root = repo / 'build' / 'local-ci'
        self.root.mkdir(parents=True, exist_ok=True)
        self.db = sqlite3.connect(self.root / 'queue.sqlite3', isolation_level=None, timeout=30)
        self.db.row_factory = sqlite3.Row
        self.db.execute('''CREATE TABLE IF NOT EXISTS jobs (
            id INTEGER PRIMARY KEY, sha TEXT NOT NULL, profile TEXT NOT NULL,
            product TEXT NOT NULL, jobs INTEGER NOT NULL, status TEXT NOT NULL,
            queued TEXT NOT NULL, started TEXT, finished TEXT, report TEXT NOT NULL
        )''')

    def close(self):
        self.db.close()

    def submit(self, sha, profile, product, jobs, stages=None):
        stages = {name: {'status': 'waiting'} for name in (stages or PROFILES[profile])}
        report = {'profile': profile, 'stages': stages}
        return self.db.execute('''INSERT INTO jobs (sha, profile, product, jobs, status, queued, report)
            VALUES (?, ?, ?, ?, 'queued', ?, ?)''',
                               (sha, profile, product, jobs, now(), json.dumps(report))).lastrowid

    def rows(self, clause='', params=()):
        rows = list(self.db.execute('SELECT * FROM jobs ' + clause, params))
        return [dict(row) | {'report': json.loads(row['report'])} for row in rows]

    def save(self, job):
        self.db.execute('UPDATE jobs SET status=?, started=?, finished=?, report=? WHERE id=?',
                        (job['status'], job['started'], job['finished'], json.dumps(job['report']), job['id']))

    def finish(self, job, status, error=None):
        job.update(status=status, finished=now())
        if error:
            job['report']['error'] = error
        for stage in job['report']['stages'].values():
            if stage['status'] == 'waiting':
                stage['status'] = 'skipped'
            elif stage['status'] == 'running':
                stage.update(status='interrupted', finished=now())
        self.save(job)

    @contextlib.contextmanager
    def worker_lock(self):
        # Windows releases this byte-range lock if the worker exits or crashes.
        import msvcrt
        with (self.root / 'worker.lock').open('a+b') as handle:
            handle.seek(0)
            try:
                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            except OSError as exc:
                raise RuntimeError('Another worker is active for this checkout (worker.lock).') from exc
            yield  # closing the descriptor also unlocks it


def worker_running(queue):
    import msvcrt
    with (queue.root / 'worker.lock').open('a+b') as handle:
        handle.seek(0)
        try:
            msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
        except OSError:
            return True
        return False


def install_autostart(repo):
    """Create (idempotently) a Startup-folder launcher so Windows starts the worker at logon."""
    script = repo / 'tools' / 'Install-LocalCI-Autostart.ps1'
    if not script.is_file():
        return False
    result = subprocess.run([*POWERSHELL, '-File', str(script)], capture_output=True, text=True, check=False)
    return result.returncode == 0


def run_scheduled_worker(repo):
    """Start the worker through Windows Task Scheduler (survives the caller)."""
    target = f'"{worker_executable()}" "{(Path(__file__).resolve())}" work --drain --auto'
    subprocess.run(['schtasks', '/Create', '/F', '/TN', TASK_NAME, '/SC', 'ONCE', '/ST', '23:59',
                    '/TR', target], capture_output=True, text=True, check=False)
    result = subprocess.run(['schtasks', '/Run', '/TN', TASK_NAME], capture_output=True, text=True, check=False)
    return result.returncode == 0


def wait_for_worker(queue, wait):
    deadline = time.time() + wait
    while time.time() < deadline:
        if worker_running(queue):
            return True
        time.sleep(0.25)
    return False


def start_worker(repo, queue, wait=20.0):
    """Ensure exactly one worker for this checkout: reuse a live one, else start a new process.

    Windows Task Scheduler is tried first because its process is owned by the service and
    therefore survives the DSH tool call; a detached child is only a fallback.
    """
    if worker_running(queue):
        return 'running'
    if run_scheduled_worker(repo) and wait_for_worker(queue, wait):
        return 'scheduled'
    log_path = queue.root / 'worker.log'
    try:
        with log_path.open('ab') as log:
            subprocess.Popen([worker_executable(), '-u', str(Path(__file__).resolve()), 'work', '--drain', '--auto'],
                             cwd=str(repo), stdin=subprocess.DEVNULL, stdout=log, stderr=subprocess.STDOUT,
                             creationflags=DETACHED_FLAGS, close_fds=True)
        if wait_for_worker(queue, wait):
            return 'detached'
    except (OSError, subprocess.SubprocessError):
        pass
    if run_scheduled_worker(repo) and wait_for_worker(queue, wait):
        return 'scheduled'
    install_autostart(repo)
    raise RuntimeError('The Local CI worker did not start. Run tools/Start-LocalCI.cmd once; '
                       'it also installs the Windows autostart entry.')


CREATE_NEW_PROCESS_GROUP = 0x00000200


def execute(command, source, output, env, stage=None, queue=None, job=None):
    print(subprocess.list2cmdline(command), file=output, flush=True)
    flags = CREATE_NEW_PROCESS_GROUP if os.name == 'nt' else 0
    process = subprocess.Popen(command, cwd=str(source), env=env, stdin=subprocess.DEVNULL,
                               stdout=output, stderr=subprocess.STDOUT, creationflags=flags)
    if stage is not None and queue is not None and job is not None:
        stage['pid'] = process.pid
        queue.save(job)
    if process.wait():
        raise subprocess.CalledProcessError(process.returncode, command)


# --------------------------------------------------------------------------- check profile

def candidate_stages(test_regex=None):
    stages = list(CANDIDATE_STAGES)
    if test_regex:
        stages.insert(stages.index('package'), 'tests')
    return tuple(stages)


def source_preflight(repo, source, job, output):
    sha = job['sha']
    if any(row.startswith('160000 ') for row in git(repo, 'ls-tree', '-r', sha).splitlines()):
        raise RuntimeError('Snapshot contains Git submodules; runner does not initialize them.')
    if source.exists():
        # A previous worker may have been stopped before removing its worktree.
        subprocess.run(['git', '--no-replace-objects', '-C', str(repo), 'worktree', 'remove', '--force',
                        str(source)], capture_output=True, check=False)
    print(git(repo, 'worktree', 'add', '--detach', str(source), sha), file=output)
    verify_source(source, sha)
    for path in ('tools/Enter-DevEnvironment.ps1', 'tools/ci/check_core.py', 'tools/ci/Test-GuiCompile.ps1',
                 'tools/ci/Test-RemovedNativePackage.ps1', 'tools/ci/sdk-lock.json',
                 'tools/ci/test_existing_gate.py'):
        if not (source / path).is_file():
            raise RuntimeError(f'Pinned commit has no {path}; use a commit that supports Local CI.')
    print(f'Checked out {sha}', file=output)


def verify_source(source, sha):
    if git(source, 'rev-parse', 'HEAD') != sha or changes(source):
        raise RuntimeError('Isolated source differs from the queued snapshot.')


def check_job(queue, repo, job, scratch_root):
    folder = queue.root / 'runs' / str(job['id'])
    source = folder / 'src'
    stages = job['report']['stages']
    # Keep fixtures writable and close to the checkout root: some Win32 APIs
    # still enforce MAX_PATH on the nested project/media paths used by CTest.
    scratch = scratch_root / str(job['id'])
    job['report']['scratch'] = str(scratch)
    env = os.environ | {'PYTHONDONTWRITEBYTECODE': '1', 'GIT_NO_REPLACE_OBJECTS': '1',
                        'MRS_CI_PYTHON': sys.executable, 'MRS_CI_BUILD': str(folder / 'core'),
                        'MRS_CI_JOBS': str(job['jobs']), 'TMP': str(scratch), 'TEMP': str(scratch),
                        'TMPDIR': str(scratch)}
    commands = {
        'fast-core': (*POWERSHELL, '-Command',
                      "$ErrorActionPreference = 'Stop'; & './tools/Enter-DevEnvironment.ps1' -BuildToolsOnly; "
                      "& $env:MRS_CI_PYTHON tools/ci/check_core.py --local-windows "
                      "--build-dir $env:MRS_CI_BUILD --jobs $env:MRS_CI_JOBS; exit $LASTEXITCODE"),
        'gui-compile': (*POWERSHELL, '-File', 'tools/ci/Test-GuiCompile.ps1', '-LocalWindows',
                        '-Product', job['product'], '-BuildDir', str(folder / 'gui'), '-SdkRoot',
                        str(repo / 'build' / 'sdk'), '-Jobs', str(job['jobs'])),
        'packaging-contracts': (*POWERSHELL, '-File', 'tools/ci/Test-RemovedNativePackage.ps1'),
    }
    job.update(status='running', started=now())
    queue.save(job)
    status, error = 'interrupted', 'Worker stopped before finishing the check.'
    try:
        for name, stage in stages.items():
            log = folder / f'{name}.log'
            stage.update(status='running', started=now(), log=str(log))
            queue.save(job)
            try:
                folder.mkdir(parents=True, exist_ok=True)
                with log.open('x', encoding='utf-8') as output:
                    try:
                        if name == 'source-preflight':
                            scratch.mkdir(parents=True, exist_ok=True)
                            source_preflight(repo, source, job, output)
                            execute([sys.executable, '-m', 'unittest', 'discover', '-s', 'tools/ci',
                                     '-p', 'test_*gate.py', '-v'], source, output, env)
                        else:
                            execute(commands[name], source, output, env, stage, queue, job)
                        verify_source(source, job['sha'])
                    except Exception as exc:
                        print(f'{type(exc).__name__}: {exc}', file=output)
                        raise
            except Exception as exc:
                stage.update(status='fail', finished=now())
                if isinstance(exc, subprocess.CalledProcessError):
                    stage['exit_code'] = exc.returncode
                status, error = 'fail', f'{name}: {type(exc).__name__}: {exc}'
                break
            stage.update(status='pass', finished=now())
            queue.save(job)
        else:
            status, error = 'pass', None
    except KeyboardInterrupt:
        stop_running_stages(job)
        status, error = 'interrupted', 'Worker interrupted; submit a new request to retry.'
        raise
    finally:
        if (source / '.git').is_file():
            try:
                git(repo, 'worktree', 'remove', str(source))
            except (RuntimeError, OSError) as exc:
                job['report']['cleanup_error'] = str(exc)
                if status == 'pass':
                    status, error = 'fail', f'Worktree cleanup: {exc}'
        queue.finish(job, status, error)


# ----------------------------------------------------------------------- candidate profile

def expected_cache(repo, product):
    spec = PRODUCT_SPEC[product]
    return {
        'CMAKE_HOME_DIRECTORY': str(repo),
        'CMAKE_GENERATOR': 'Visual Studio 18 2026',
        'CMAKE_GENERATOR_PLATFORM': 'x64',
        'BUILD_TESTING': 'ON',
        'MRS_BUILD_ASIO': 'ON',
        'MRS_BUILD_DESKTOP': 'ON',
        'MRS_BUILD_JUCE_UI': 'ON',
        'MRS_BUILD_VST3': 'ON',
        'MRS_BUILD_LIVE': 'ON' if spec['live'] else 'OFF',
        'MRS_BUILD_ARA': 'ON' if spec['ara'] else 'OFF',
        'MRS_ARA_RENDER_TEST_PLUGIN': '',
        'MRS_ARA_TEST_PLUGIN': '',
        'MRS_ARA_TEST_PLUGIN_GAIN': '1',
    }


def _norm(value):
    return str(value).replace('\\', '/').rstrip('/')


def read_cache(tree):
    cache = {}
    path = tree / 'CMakeCache.txt'
    if not path.is_file():
        return cache
    for line in path.read_text(encoding='utf-8', errors='replace').splitlines():
        if line.startswith('//') or line.startswith('#') or ':' not in line:
            continue
        key, _, value = line.partition(':')
        cache[key] = value.split('=', 1)[1] if '=' in value else ''
    return cache


def cache_matches(repo, product, tree):
    expected = expected_cache(repo, product)
    cache = read_cache(tree)
    for key, wanted in expected.items():
        if key not in cache or _norm(cache[key]) != _norm(wanted):
            return False, key
    return True, None


def configure_arguments(repo, tree, product):
    spec = PRODUCT_SPEC[product]
    sdk = repo / 'build' / 'sdk'
    arguments = ['-S', str(repo), '-B', str(tree), '-G', 'Visual Studio 18 2026', '-A', 'x64',
                 '-DBUILD_TESTING=ON', '-DFETCHCONTENT_FULLY_DISCONNECTED=ON',
                 '-DMRS_BUILD_ASIO=ON', '-DMRS_BUILD_DESKTOP=ON', '-DMRS_BUILD_JUCE_UI=ON',
                 '-DMRS_BUILD_VST3=ON',
                 f"-DMRS_BUILD_LIVE={'ON' if spec['live'] else 'OFF'}",
                 f"-DMRS_BUILD_ARA={'ON' if spec['ara'] else 'OFF'}",
                 f'-DMRS_JUCE_SDK_ROOT={sdk / "juce"}', f'-DMRS_VST3_SDK_ROOT={sdk / "vst3"}',
                 f'-DMRS_ASIO_SDK_ZIP={repo / "build" / "private-sdk" / "asio.zip"}',
                 f'-DFETCHCONTENT_SOURCE_DIR_PORTAUDIO={sdk / "portaudio"}']
    if spec['ara']:
        arguments.append(f'-DMRS_ARA_SDK_ROOT={sdk / "ara"}')
    arguments += ['-DMRS_ARA_RENDER_TEST_PLUGIN=', '-DMRS_ARA_TEST_PLUGIN=', '-DMRS_ARA_TEST_PLUGIN_GAIN=1']
    return arguments


def package_label(product, versions, sha, ara):
    short = sha[:8]
    flag = 'true' if ara else 'false'
    if product == 'studio':
        return f"studio-{versions['studio']}-ara-{flag}-{short}"
    if product == 'live':
        return f"live-{versions['live']}-ara-false-{short}"
    return f"studio-live-{versions['studio']}-{versions['live']}-ara-{flag}-{short}"


def release_banner(versions):
    return f"MR Studio {versions['studio']} / MR Live {versions['live']} - Windows Release"


def package_environment(versions, product, tests, sha):
    spec = PRODUCT_SPEC[product]
    return {
        'MR_STUDIO_VERSION': versions['studio'],
        'MR_LIVE_VERSION': versions['live'],
        'CHECK_SCOPE': spec['scope'],
        'INTEGRATION': 'false',
        'GITHUB_RUN_ID': f'local-{sha[:8]}',
        'ImageVersion': 'local',
        'CI_TEST_RESULT': tests,
    }


def devtool(repo, out, env, exe, arguments, stage=None, queue=None, job=None):
    execute([*POWERSHELL, '-File', str(repo / 'tools' / 'ci' / 'Invoke-DevTool.ps1'),
             '-Exe', exe, '-ArgumentsJson', json.dumps(arguments)], repo, out, env, stage, queue, job)


def package_script(repo, out, env, output, product, stage_only=False, stage=None, queue=None, job=None):
    spec = PRODUCT_SPEC[product]
    command = [*POWERSHELL, '-File', str(repo / 'tools' / 'ci' / 'Package-Windows.ps1'),
               '-Build', str(repo / spec['tree']), '-Output', str(output)]
    if stage_only:
        command.append('-StageOnly')
    if spec['ara']:
        command.append('-Ara')
    if product == 'live':
        command.append('-LiveOnly')
    elif product == 'studio':
        command.append('-StudioOnly')
    execute(command, repo, out, env, stage, queue, job)


def verify_build_outputs(repo, tree, product, out):
    spec = PRODUCT_SPEC[product]
    required = []
    if product in ('studio', 'both'):
        required.append(tree / 'MoonRiverStudioJuce_artefacts' / 'Release' / 'Moon River Studio JUCE.exe')
    if product in ('live', 'both'):
        required.append(tree / 'MRLiveJuce_artefacts' / 'Release' / 'MR Live.exe')
    required += [tree / 'Release' / name for name in ('mrs_vst3_scan.exe', 'mrs_crash_reporter.exe')]
    if spec['ara']:
        required.append(tree / 'Release' / 'mrs_ara_scan.exe')
    missing = [str(path.relative_to(repo)) for path in required if not path.is_file()]
    if missing:
        raise RuntimeError('Missing build output(s): ' + ', '.join(missing))
    for path in required:
        print(f'  {path.relative_to(repo)}', file=out)


def candidate_job(queue, repo, job, scratch_root):
    folder = queue.root / 'runs' / str(job['id'])
    folder.mkdir(parents=True, exist_ok=True)
    product = job['product']
    if product not in PRODUCT_SPEC:
        raise RuntimeError(f'Unknown product for a candidate: {product}')
    spec = PRODUCT_SPEC[product]
    tree = repo / spec['tree']
    stages = job['report']['stages']
    scratch = scratch_root / str(job['id'])
    scratch.mkdir(parents=True, exist_ok=True)
    env = os.environ | {'PYTHONDONTWRITEBYTECODE': '1', 'GIT_NO_REPLACE_OBJECTS': '1',
                        'TMP': str(scratch), 'TEMP': str(scratch), 'TMPDIR': str(scratch)}
    job['report'].update(build_dir=str(tree), scratch=str(scratch), jobs=job['jobs'])
    job.update(status='running', started=now())
    queue.save(job)
    state = {'versions': None, 'numeric': None, 'tests': 'not-run', 'package': None}
    status, error = 'interrupted', 'Worker stopped before finishing the candidate.'
    try:
        for name, stage in stages.items():
            log = folder / f'{name}.log'
            stage.update(status='running', started=now(), log=str(log))
            queue.save(job)
            try:
                with log.open('x', encoding='utf-8') as out:
                    try:
                        run_candidate_stage(name, repo, job, spec, tree, folder, env, out, state, stage, queue)
                    except Exception as exc:
                        print(f'{type(exc).__name__}: {exc}', file=out)
                        raise
            except Exception as exc:
                stage.update(status='fail', finished=now())
                if isinstance(exc, subprocess.CalledProcessError):
                    stage['exit_code'] = exc.returncode
                status, error = 'fail', f'{name}: {type(exc).__name__}: {exc}'
                break
            if stage['status'] == 'running':
                stage.update(status='pass', finished=now())
            elif stage['status'] == 'skipped' and not stage.get('finished'):
                stage['finished'] = now()
            queue.save(job)
        else:
            status, error = 'pass', None
    except KeyboardInterrupt:
        stop_running_stages(job)
        status, error = 'interrupted', 'Worker interrupted; submit a new request to retry.'
        raise
    finally:
        queue.finish(job, status, error)


def run_candidate_stage(name, repo, job, spec, tree, folder, env, out, state, stage, queue):
    sha = job['sha']
    if name == 'source-preflight':
        if head(repo) != sha or changes(repo):
            raise RuntimeError('Candidate requires a clean checkout at the requested SHA; commit first.')
        versions = read_source_versions(repo)
        state['versions'] = versions
        banner = release_banner(versions)
        state['numeric'] = validate_sources(repo, banner, check_workflow=False)
        print(f"Versions: MR Studio {versions['studio']}, MR Live {versions['live']}", file=out)
        print('LOCAL preflight: release banner is derived from version.hpp; cloud run-name is not required.',
              file=out)
        live_argument = '$true' if spec['live'] else '$false'
        studio_only = '$true' if job['product'] == 'studio' else '$false'
        ara_argument = '$true' if spec['ara'] else '$false'
        script = (f". '{repo / 'tools' / 'ci' / 'Package-Inputs.ps1'}'; "
                  f"$inputs = Get-PackageInputs '{tree}' {live_argument} {studio_only} {ara_argument} 'source'; "
                  "Assert-PackageInputs $inputs; Write-Host ('Package source inputs OK: ' + $inputs.Count)")
        execute([*POWERSHELL, '-Command', script], repo, out, env)

    elif name == 'configure':
        matched, key = cache_matches(repo, job['product'], tree)
        if matched:
            stage.update(status='skipped', note='profile cache unchanged')
            print(f'Configure skipped: {tree.relative_to(repo)} already matches the profile.', file=out)
        else:
            reason = f'profile key {key} differs' if key else 'build tree not configured yet'
            print(f'Configure required: {reason}.', file=out)
            devtool(repo, out, env, 'cmake', configure_arguments(repo, tree, job['product']),
                    stage, queue, job)
            matched, key = cache_matches(repo, job['product'], tree)
            if not matched:
                raise RuntimeError(f'Configure did not produce the expected profile ({key}).')

    elif name == 'configured-resources':
        validate_configured(tree, state['numeric'], spec['scope'])
        print('Configured resource preflight PASS.', file=out)

    elif name == 'build':
        if not tree.is_dir():
            raise RuntimeError(f'Missing build tree {tree}; run configure first.')
        devtool(repo, out, env, 'cmake', ['--build', str(tree), '--config', 'Release', '--target',
                                          *spec['targets'], '--parallel', str(job['jobs'])],
                stage, queue, job)
        verify_build_outputs(repo, tree, job['product'], out)

    elif name == 'staging':
        package_script(repo, out, env | package_environment(state['versions'], job['product'],
                                                            state['tests'], sha),
                       folder / 'stage', job['product'], stage_only=True, stage=stage, queue=queue, job=job)
        print('Staging preflight PASS: binaries and package inputs verified before packaging.', file=out)

    elif name == 'tests':
        devtool(repo, out, env, 'ctest', ['--test-dir', str(tree), '-C', 'Release',
                                          '--output-on-failure', '--no-tests=error',
                                          '-R', job['report']['test_regex']],
                stage, queue, job)
        state['tests'] = 'success'

    elif name == 'package':
        label = package_label(job['product'], state['versions'], sha, spec['ara'])
        output = repo / 'build' / 'deliveries' / label
        if output.exists():
            output = repo / 'build' / 'deliveries' / f'{label}-run{job["id"]}'
        package_script(repo, out, env | package_environment(state['versions'], job['product'],
                                                            state['tests'], sha), output, job['product'],
                       stage=stage, queue=queue, job=job)
        state['package'] = str(output)
        stage['package'] = str(output)
        manifest = json.loads((output / 'SHA256.json').read_text(encoding='utf-8-sig'))
        job['report']['package'] = {'path': str(output), 'label': label,
                                    'application': manifest['application'],
                                    'version': manifest['version'],
                                    'files': len(manifest['files'])}
        print(f"Package: {output}", file=out)
    else:
        raise RuntimeError(f'Unknown candidate stage: {name}')


# ------------------------------------------------------------------------------- worker

def work(queue, repo, drain, scratch_root, auto=False):
    try:
        with queue.worker_lock():
            abandoned = queue.rows("WHERE status='running'")
            for job in abandoned:
                queue.finish(job, 'interrupted',
                             'Previous worker exited without reporting completion; snapshot retained.')
            failed = bool(abandoned)
            while True:
                queued = queue.rows("WHERE status='queued' ORDER BY id LIMIT 1")
                if queued:
                    job = queued[0]
                    print(f"#{job['id']} {job['profile']}/{job['product']} {job['sha']}", flush=True)
                    try:
                        if job['profile'] == 'candidate':
                            candidate_job(queue, repo, job, scratch_root)
                        else:
                            check_job(queue, repo, job, scratch_root)
                    finally:
                        current = queue.rows('WHERE id=?', (job['id'],))[0]
                    print(f"#{job['id']} {current['status']}", flush=True)
                    failed |= current['status'] != 'pass'
                elif drain:
                    return int(failed)
                else:
                    time.sleep(1)
    except RuntimeError as exc:
        if auto and 'Another worker is active' in str(exc):
            print('Another worker already owns this checkout; nothing to do.', flush=True)
            return 0
        raise


def stop_running_stages(job):
    """Stop only the process trees this job started (used on an explicit worker interrupt)."""
    for stage in job['report'].get('stages', {}).values():
        pid = stage.get('pid')
        if stage.get('status') != 'running' or not pid or os.name != 'nt':
            continue
        try:
            print(f"stopping stage process tree {pid}", flush=True)
            build_processes.stop_tree(pid, force=True)
            stage['stopped'] = True
        except (RuntimeError, OSError) as exc:
            stage['stop_error'] = str(exc)


def describe(job):
    report = job['report']
    stages = report.get('stages', {})
    info = {'id': job['id'], 'profile': job['profile'], 'product': job['product'], 'sha': job['sha'],
            'status': job['status'], 'queued': job['queued'], 'started': job['started'],
            'finished': job['finished'], 'jobs': job['jobs'], 'stages': {}, 'error': report.get('error')}
    if job.get('worker'):
        info['worker'] = job['worker']
    if report.get('build_dir'):
        info['build_dir'] = report['build_dir']
    if report.get('package'):
        info['package'] = report['package']
    info['report'] = report
    for name, stage in stages.items():
        detail = {'status': stage['status'], 'started': stage.get('started'),
                  'finished': stage.get('finished'), 'log': stage.get('log')}
        for key in ('note', 'exit_code', 'pid'):
            if key in stage:
                detail[key] = stage[key]
        if stage.get('pid') and os.name == 'nt':
            detail['pid_alive'] = build_processes.alive(stage['pid'])
        if stage.get('log') and Path(stage['log']).is_file():
            detail['log_bytes'] = Path(stage['log']).stat().st_size
        detail['quiet_for'] = quiet_for(stage)
        info['stages'][name] = detail
    return info


def quiet_for(stage):
    if stage['status'] != 'running' or not stage.get('log'):
        return None
    path = Path(stage['log'])
    if not path.is_file():
        return None
    return int(time.time() - path.stat().st_mtime)


def stop_job(queue, job_id, force):
    rows = queue.rows('WHERE id=?', (job_id,))
    if not rows:
        raise RuntimeError(f'Unknown request #{job_id}.')
    job = rows[0]
    if job['status'] != 'running':
        raise RuntimeError(f"Request #{job_id} is {job['status']}, not running.")
    roots = [stage['pid'] for stage in job['report']['stages'].values()
             if stage['status'] == 'running' and stage.get('pid')]
    if not roots:
        raise RuntimeError(f'No process recorded for request #{job_id}.')
    results = []
    for pid in roots:
        results.append(build_processes.stop_tree(pid, force=force))
    job['report']['stop_requested'] = now()
    job['report']['stopped_pids'] = roots
    queue.save(job)
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--repo', type=Path, default=Path(__file__).resolve().parents[2])
    commands = parser.add_subparsers(dest='command', required=True)

    submit = commands.add_parser('submit', help='enqueue a check or candidate and ensure a worker is running')
    submit.add_argument('--profile', choices=tuple(PROFILES), default='check')
    submit.add_argument('--product', choices=PRODUCTS, default='auto')
    submit.add_argument('--sha', help='full SHA of a trusted commit; required for a dirty checkout')
    submit.add_argument('--jobs', default='auto', metavar='auto|1..32')
    submit.add_argument('--test-regex', help='candidate only: run ctest with this regex before packaging')
    submit.add_argument('--no-autostart', action='store_true', help='enqueue without starting the worker')
    submit.add_argument('--dry-run', action='store_true', help='print the plan without enqueueing')

    worker = commands.add_parser('work', help='run the worker in this process (one worker per checkout)')
    worker.add_argument('--drain', action='store_true', help='exit when the queue empties')
    worker.add_argument('--scratch-root', type=Path, help='short writable TEMP root for this checkout')
    worker.add_argument('--auto', action='store_true', help=argparse.SUPPRESS)

    status = commands.add_parser('status', help='read reports as JSON, optionally for one request ID')
    status.add_argument('id', type=int, nargs='?')

    stop = commands.add_parser('stop', help="stop this checkout's running build process tree")
    stop.add_argument('id', type=int)
    stop.add_argument('--force', action='store_true', help='stop even while the process is still active')

    args = parser.parse_args()
    try:
        repo = Path(git(args.repo, 'rev-parse', '--show-toplevel')).resolve()
        if args.command == 'submit':
            sha = commit_for(repo, args.sha)
        with contextlib.closing(Queue(repo)) as queue:
            if args.command == 'work':
                if os.name != 'nt':
                    raise RuntimeError('Local CI worker requires Windows.')
                scratch_root = args.scratch_root or repo / 'build' / 'ci-t'
                return work(queue, repo, args.drain, scratch_root.resolve(), auto=args.auto)
            if args.command == 'submit':
                jobs = resolve_jobs(args.jobs)
                product = resolve_product(repo, sha, args.product)
                if args.dry_run:
                    plan = {
                        'profile': args.profile, 'product': product, 'sha': sha, 'jobs': jobs,
                        'stages': list(PROFILES[args.profile]),
                        'build_dir': str(repo / PRODUCT_SPEC[product]['tree']) if args.profile == 'candidate' else None,
                        'targets': PRODUCT_SPEC[product]['targets'] if args.profile == 'candidate' else None,
                        'package_dir': str(repo / 'build' / 'deliveries') if args.profile == 'candidate' else None,
                        'test_regex': args.test_regex,
                    }
                    print(json.dumps(plan, indent=2))
                    return 0
                stages = candidate_stages(args.test_regex) if args.profile == 'candidate' else None
                args.id = queue.submit(sha, args.profile, product, jobs, stages)
                if args.test_regex:
                    job = queue.rows('WHERE id=?', (args.id,))[0]
                    job['report']['test_regex'] = args.test_regex
                    queue.save(job)
                rows = queue.rows('WHERE id=?', (args.id,))
                if not args.no_autostart:
                    mode = start_worker(repo, queue)
                    rows[0]['worker'] = mode
                print(json.dumps(describe(rows[0]), indent=2))
                return 0
            if args.command == 'stop':
                print(json.dumps(stop_job(queue, args.id, args.force), indent=2))
                return 0
            rows = queue.rows('WHERE id=?', (args.id,)) if args.id is not None else queue.rows('ORDER BY id DESC')
            if args.id is not None and not rows:
                raise RuntimeError(f'Unknown request #{args.id}.')
            print(json.dumps(describe(rows[0]) if args.id is not None else [describe(row) for row in rows],
                             indent=2))
        return 0
    except (RuntimeError, OSError, sqlite3.Error) as exc:
        print(str(exc), file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == '__main__':
    raise SystemExit(main())
