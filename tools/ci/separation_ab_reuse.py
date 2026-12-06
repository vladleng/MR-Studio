"""Reuse only the real-weight A/B sub-test after a version-only Separation PR update."""
import argparse
import csv
from datetime import datetime, timedelta, timezone
import hashlib
import io
import json
import os
from pathlib import Path
import platform
import re
import stat
import subprocess
import sys
from urllib.parse import urlencode
from urllib.request import Request, build_opener
import zipfile

from verify_ci_evidence import SafeRedirect


VERSION = 'apps/studio-desktop/include/mrs/version.hpp'
BANNER = '.github/workflows/audio-engine.yml'
ARTIFACT = 'separation-ab-fresh'
VERSION_VALUE = rb'0\.[0-9]+\.[0-9]+(?:-(?:fix|Upd)[0-9]+)?'
MAX_ZIP = 2 * 1024 * 1024
MAX_ENTRY = 512 * 1024


def git(*args):
    return subprocess.check_output(['git', *args], timeout=30)


def normalized_metadata(path, data):
    if path == VERSION:
        return re.sub(
            rb'(?m)^(inline constexpr std::string_view (?:live_)?application_version[ \t]*=[ \t]*")'
            + VERSION_VALUE + rb'(";\r?)$', rb'\g<1><VERSION>\g<2>', data)
    if path == BANNER:
        return b''.join(
            re.sub(rb'(MR (?:Studio|Live) )' + VERSION_VALUE + rb'(?=[ \'"\r\n]|$)', rb'\1<VERSION>', line)
            if line.startswith((b'run-name: ', b'  RELEASE_BANNER: ')) else line
            for line in data.splitlines(keepends=True)
        )
    raise ValueError('not version metadata')


def tree_fingerprint(sha):
    # All committed paths/modes/blob IDs, not an incomplete dependency
    # allowlist. Only these two files have narrowly normalized value fields.
    digest = hashlib.sha256()
    for entry in git('ls-tree', '-rz', sha).split(b'\0'):
        if not entry:
            continue
        meta, name = entry.split(b'\t', 1)
        if name in (VERSION.encode(), BANNER.encode()):
            path = name.decode()
            mode, kind, _ = meta.split()
            content = normalized_metadata(path, git('show', f'{sha}:{path}'))
            meta = b' '.join((mode, kind, hashlib.sha256(content).hexdigest().encode()))
        digest.update(meta + b'\t' + name + b'\0')
    return digest.hexdigest()


def candidate_source(event_name, event, repo, target, source, changed):
    if event_name != 'pull_request' or event.get('action') != 'synchronize':
        return None
    pr = event['pull_request']
    head, base = pr['head'], pr['base']
    if (head.get('sha') != target or not re.fullmatch('[a-f0-9]{40}', source)
            or source == target or head['repo']['full_name'] != repo
            or base['repo']['full_name'] != repo or base['ref'] != 'main'
            or not head.get('ref') or VERSION not in changed or not changed <= {VERSION, BANNER}):
        return None
    return head['ref']


def runtime_fingerprint(freeze, models):
    # Include the executable/importable runtime bytes. Installation inventory
    # and generated CLI launchers are not loaded by the isolated Python A/B:
    # pip embeds the random staging path in those launchers and their RECORDs.
    root = Path(sys.executable).resolve().parent
    if not (root / 'python311.dll').is_file() or not (root / 'Lib' / 'site-packages').is_dir():
        raise ValueError('managed Windows runtime is not available')
    files = []
    for path in sorted(root.rglob('*')):
        if getattr(path.lstat(), 'st_file_attributes', 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT:
            raise ValueError('linked managed runtime entries are not reusable')
        relative = path.relative_to(root)
        if path.is_file() and relative.parts[0] not in {'Scripts', 'managed.json'}:
            files.append(path)
    import torch

    runner = {key: os.environ.get(key) for key in ('ImageOS', 'ImageVersion', 'RUNNER_ARCH')}
    runner.update(platform=platform.platform(), cpu=platform.processor(), cpu_count=os.cpu_count(),
                  torch_cpu=torch.backends.cpu.get_cpu_capability(), python=sys.version)
    if not all(runner.values()):
        raise ValueError('runner fingerprint is incomplete')
    digest = hashlib.sha256(json.dumps(runner, sort_keys=True).encode())
    digest.update(hashlib.sha256(freeze.read_bytes()).digest())
    for path in files:
        name = path.relative_to(root).as_posix().encode()
        if path.name == 'RECORD' and path.parent.name.endswith('.dist-info'):
            # Ignore only launcher bookkeeping, not metadata or installed bytes.
            records = csv.reader(io.StringIO(path.read_text(encoding='utf-8')))
            kept = [row for row in records if row and not row[0].replace('\\', '/').startswith('../../Scripts/')]
            file_hash = hashlib.sha256(json.dumps(kept, sort_keys=True).encode()).digest()
        else:
            with path.open('rb') as file:
                file_hash = hashlib.file_digest(file, 'sha256').digest()
        digest.update(name + b'\0' + file_hash)
    # The A/B worker verifies weights again during a fresh run; reuse must
    # independently verify every current weight/config byte first.
    profiles = load_profiles()
    for profile in profiles:
        for entry in profile['files']:
            path = models / profile['id'] / entry['name']
            if not path.is_file() or path.is_symlink():
                raise ValueError('missing or linked model input')
            with path.open('rb') as file:
                actual = hashlib.file_digest(file, 'sha256').hexdigest()
            if actual != entry['sha256']:
                raise ValueError('model input differs from pin')
            digest.update(f"{profile['id']}/{entry['name']}:{actual}\n".encode())
    return digest.hexdigest()


def load_profiles():
    doc = json.loads(Path('tools/separation/mr_separation_profiles.json').read_text(encoding='utf-8'))
    return doc


def check_report(report, expected_profiles):
    data = json.loads(report)
    profiles = data['profiles']
    if (data.get('status') != 'PASS' or data.get('threads') != 2 or not expected_profiles
            or set(profiles) != expected_profiles
            or any(result.get('status') != 'PASS' for result in profiles.values())):
        raise ValueError('missing all-profile A/B PASS')


def artifact_payload(sha, fingerprint, run_id, run_attempt, report):
    return dict(schema=1, sha=sha, fingerprint=fingerprint, run_id=run_id,
                run_attempt=run_attempt, report_sha256=hashlib.sha256(report).hexdigest())


def reusable_report(runs, source, branch, repo, fingerprint, now, read_artifact, profiles):
    candidates = [run for run in runs if run.get('head_sha') == source
                  and run.get('head_branch') == branch
                  and (run.get('head_repository') or {}).get('full_name') == repo
                  and run.get('event') == 'pull_request']
    if not candidates:
        return None
    run = max(candidates, key=lambda row: (row['id'], row['run_attempt']))
    if run.get('status') != 'completed' or run.get('conclusion') != 'success':
        return None
    age = now - datetime.fromisoformat(run['created_at'])
    if not timedelta() <= age <= timedelta(days=1):
        return None
    receipt, report = read_artifact(run)
    if receipt != artifact_payload(source, fingerprint, run['id'], run['run_attempt'], report):
        return None
    try:
        check_report(report, profiles)
    except (ValueError, KeyError, TypeError):
        return None
    return run['id'], report


def github(path, binary=False):
    base = os.environ['GITHUB_API_URL'] + '/repos/' + os.environ['GITHUB_REPOSITORY']
    request = Request(base + '/' + path, headers={
        'Authorization': 'Bearer ' + os.environ['GITHUB_TOKEN'],
        'Accept': 'application/vnd.github+json',
        'X-GitHub-Api-Version': '2022-11-28',
    })
    with build_opener(SafeRedirect()).open(request, timeout=15) as result:
        data = result.read(MAX_ZIP + 1)
    if len(data) > MAX_ZIP:
        raise ValueError('oversized GitHub evidence response')
    return data if binary else json.loads(data)


def read_github_artifact(run):
    items = github(f'actions/runs/{run["id"]}/artifacts?per_page=100')
    name = f'{ARTIFACT}-{run["id"]}-{run["run_attempt"]}'
    matches = [a for a in items['artifacts'] if a['name'] == name and not a['expired']]
    if items['total_count'] > len(items['artifacts']) or len(matches) != 1:
        raise ValueError('missing, expired or ambiguous fresh A/B artifact')
    data = github(f'actions/artifacts/{matches[0]["id"]}/zip', binary=True)
    with zipfile.ZipFile(io.BytesIO(data)) as archive:
        if sorted(archive.namelist()) != ['receipt.json', 'selected-stem-ab.json']:
            raise ValueError('unexpected A/B artifact content')
        if any(info.file_size > MAX_ENTRY for info in archive.infolist()):
            raise ValueError('oversized A/B artifact entry')
        return json.loads(archive.read('receipt.json')), archive.read('selected-stem-ab.json')


def prepare(args):
    # Reuse is an optimization, never a requirement for running the actual test.
    event_name = os.environ['GITHUB_EVENT_NAME']
    if event_name != 'pull_request':
        return
    event = json.loads(Path(os.environ['GITHUB_EVENT_PATH']).read_bytes())
    repo = os.environ['GITHUB_REPOSITORY']
    head = event['pull_request']['head']
    if head['repo']['full_name'] != repo or event['pull_request']['base']['ref'] != 'main':
        return
    target = git('rev-parse', 'HEAD').decode().strip()
    if target != head['sha']:
        return
    current_tree = tree_fingerprint(target)
    runtime = runtime_fingerprint(args.freeze, args.models)
    fingerprint = hashlib.sha256(f'{current_tree}:{runtime}'.encode()).hexdigest()
    args.fingerprint.write_text(fingerprint, encoding='ascii')
    # A missing ancestor (e.g. a root/shallow checkout) simply forces fresh A/B.
    parents = git('rev-list', '--parents', '-n', '1', target).decode().split()[1:]
    if len(parents) != 1:
        return
    source = parents[0]
    changed = set(git('diff', '--name-only', '--no-renames', '-z', source, target).decode().split('\0')) - {''}
    branch = candidate_source(event_name, event, repo, target, source, changed)
    if not branch or current_tree != tree_fingerprint(source):
        return
    query = urlencode(dict(head_sha=source, branch=branch, event='pull_request', per_page=100))
    data = github(f'actions/workflows/separation.yml/runs?{query}')
    if data['total_count'] > len(data['workflow_runs']):
        return
    result = reusable_report(data['workflow_runs'], source, branch, repo, fingerprint,
                             datetime.now(timezone.utc), read_github_artifact,
                             {profile['id'] for profile in load_profiles()})
    if result is None:
        return
    run_id, report = result
    args.report.write_bytes(report)
    provenance = dict(status='REUSED', source_sha=source, target_sha=target, run_id=run_id,
                      fingerprint=fingerprint)
    args.reuse.write_text(json.dumps(provenance), encoding='utf-8')
    print(f'A/B reused from SHA {source}, run {run_id}, for {target}', flush=True)


def record(args):
    if not args.fingerprint.is_file():
        return
    # Reused reports are never eligible as a source for another reuse.
    report = args.report.read_bytes()
    check_report(report, {profile['id'] for profile in load_profiles()})
    target = git('rev-parse', 'HEAD').decode().strip()
    payload = artifact_payload(target, args.fingerprint.read_text(encoding='ascii'),
                               int(os.environ['GITHUB_RUN_ID']), int(os.environ['GITHUB_RUN_ATTEMPT']), report)
    args.receipt.parent.mkdir(parents=True, exist_ok=True)
    args.receipt.write_text(json.dumps(payload), encoding='utf-8')
    args.receipt.with_name('selected-stem-ab.json').write_bytes(report)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['prepare', 'record'])
    for name in ('models', 'freeze', 'report', 'fingerprint', 'reuse', 'receipt'):
        parser.add_argument(f'--{name}', type=Path)
    args = parser.parse_args()
    if args.action == 'record':
        record(args)
    else:
        try:
            prepare(args)
        except Exception as error:
            # No credentials or external response bodies in logs.
            print(f'A/B reuse unavailable ({type(error).__name__}); running fresh A/B', flush=True)


if __name__ == '__main__':
    main()
