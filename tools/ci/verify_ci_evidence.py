"""Read-only Release gate. Missing evidence never dispatches a workflow."""
import io
import json
import os
import re
import subprocess
from functools import lru_cache
from shlex import quote as shell_quote
import zipfile
from urllib.request import Request, HTTPRedirectHandler, build_opener
from urllib.parse import urlsplit
from urllib.parse import quote
from ci_evidence import definition_hash
from verify_candidate_gate import required_checks

class SafeRedirect(HTTPRedirectHandler):
    def redirect_request(self, request, fp, code, msg, headers, newurl):
        redirected = super().redirect_request(request, fp, code, msg, headers, newurl)
        if redirected is not None and urlsplit(request.full_url).netloc != urlsplit(newurl).netloc:
            redirected.remove_header('Authorization')
        return redirected


WORKFLOWS = dict(core='core-contracts.yml', gui='windows-juce-gui-compile.yml',
                 contracts='transcription-contracts.yml', runtime='transcription-runtime.yml',
                 separation='separation.yml', mp3='windows-mp3-export.yml')


def validate_evidence(data, sha, workflow, check):
    if (data.get('schema') != 1 or data.get('sha') != sha
            or data.get('workflow') != workflow
            or data.get('definition') != definition_hash(workflow)
            or check not in data.get('checks', [])):
        raise ValueError('source SHA, workflow definition or check profile does not match')


class PendingCheck(ValueError):
    pass


class FailedCheck(ValueError):
    pass


class MissingCheck(ValueError):
    pass


RELEASE_WORKFLOW = '.github/workflows/audio-engine.yml'
STUDIO_TIMEOUT = re.compile(rb'(?ms)(^  studio:\n(?:(?!^  [^\s#]).)*?^    timeout-minutes: )([1-9][0-9]{0,2})$')


def same_except_studio_timeout(before, after):
    def fingerprint(contents):
        matches = list(STUDIO_TIMEOUT.finditer(contents))
        if len(matches) != 1 or int(matches[0][2]) > 360:
            return None
        value = matches[0].span(2)
        return contents[:value[0]] + b'<timeout>' + contents[value[1]:]
    baseline = fingerprint(before)
    return before != after and baseline is not None and baseline == fingerprint(after)


def timeout_only_parent(sha):
    """Prove from Git objects, not a path filter or a user-supplied evidence SHA."""
    def git(*args):
        return subprocess.check_output(['git', *args], stderr=subprocess.DEVNULL)
    try:
        parent = git('rev-parse', '--verify', f'{sha}^1').decode('ascii').strip()
        changes = git('diff', '--raw', '--no-abbrev', '--no-renames',
                      '--ignore-submodules=none', '-z', parent, sha, '--').split(b'\0')
        if len(changes) != 3 or changes[1] != RELEASE_WORKFLOW.encode('ascii'):
            return None
        old_mode, new_mode, _, _, status = changes[0].split()
        if old_mode != b':100644' or new_mode != b'100644' or status != b'M':
            return None
        if same_except_studio_timeout(git('show', f'{parent}:{RELEASE_WORKFLOW}'),
                                      git('show', f'{sha}:{RELEASE_WORKFLOW}')):
            return parent
    except (subprocess.CalledProcessError, ValueError):
        pass
    return None


def expected_check(name, scope, integration):
    live = integration or scope in {'live', 'studio-live', 'profile'}
    return 'gui-live' if name == 'gui' and live else name


def existing_check(sha, name, scope, integration, runs, artifact_evidence):
    workflow = WORKFLOWS[name]
    check = expected_check(name, scope, integration)
    candidates = [r for r in runs if r.get('head_sha') == sha
                  and r.get('path') == f'.github/workflows/{workflow}'
                  and r.get('event') in {'pull_request', 'push', 'workflow_dispatch'}]
    for run in sorted(candidates, key=lambda r: (r['id'], r.get('run_attempt', 1)), reverse=True):
        location = run.get('html_url') or f'run {run["id"]}'
        if run.get('status') != 'completed':
            raise PendingCheck(f"{run.get('status')} ({location})")
        if run.get('conclusion') != 'success':
            raise FailedCheck(f"{run.get('status')}/{run.get('conclusion')} ({location})")
        data = artifact_evidence(run['id'], name)
        if check not in data.get('checks', []):
            continue
        validate_evidence(data, sha, workflow, check)
        return f'{check}: PASS at {sha} (run {run["id"]})'
    raise MissingCheck('missing check')


def verify_existing(sha, scope, integration, runs, artifact_evidence, ref, prior_evidence=None):
    errors = []
    evidence = []
    for name in sorted(required_checks(scope, integration)):
        workflow = WORKFLOWS[name]
        check = expected_check(name, scope, integration)
        command = f'gh workflow run {workflow} --ref {shell_quote(ref)}'
        if check == 'gui-live':
            command += ' -f live=true'
        if name == 'core':
            command += ' -f checks=profile'
        try:
            try:
                result = existing_check(sha, name, scope, integration, runs, artifact_evidence)
            except MissingCheck:
                prior = prior_evidence() if prior_evidence else None
                if prior is None:
                    raise
                prior_sha, prior_runs, prior_artifact = prior
                result = existing_check(prior_sha, name, scope, integration, prior_runs, prior_artifact)
                result += f'; reused for {sha}: only the Windows Release studio timeout changed'
            evidence.append(result)
        except PendingCheck as error:
            errors.append(f'{check}: {error}. Wait for this check before requesting a candidate.')
        except FailedCheck as error:
            errors.append(f'{check}: {error}. Inspect the failed check before requesting a candidate.')
        except (ValueError, KeyError, OSError, zipfile.BadZipFile) as error:
            errors.append(f'{check}: {error}. Run: {command}')
    if errors:
        raise ValueError('\n'.join(errors))
    return evidence


def main():
    sha = os.environ.get('CANDIDATE_SHA', os.environ['GITHUB_SHA'])
    if subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip() != sha:
        raise ValueError('Candidate checkout SHA mismatch')
    root = os.environ['GITHUB_API_URL'] + '/repos/' + os.environ['GITHUB_REPOSITORY'] + '/'
    def fetch(path, binary=False):
        request = Request(root + path, headers={'Authorization': 'Bearer ' + os.environ['GITHUB_TOKEN'],
                          'Accept': 'application/vnd.github+json', 'X-GitHub-Api-Version': '2022-11-28'})
        with build_opener(SafeRedirect()).open(request, timeout=25) as response:
            data = response.read(1024 * 1024)
        return data if binary else json.loads(data)
    def pages(path, field):
        result = []
        for page in range(1, 101):
            payload = fetch(f'{path}{"&" if "?" in path else "?"}per_page=100&page={page}')
            result.extend(payload[field])
            if len(result) >= payload['total_count']:
                return result
        raise ValueError('API pagination limit exceeded; evidence cannot be verified')
    def artifact(run_id, name, evidence_sha):
        items = pages(f'actions/runs/{run_id}/artifacts', 'artifacts')
        matching = [a for a in items if a['name'] == f'ci-evidence-{name}-{evidence_sha}' and not a['expired']]
        if len(matching) != 1:
            raise ValueError('successful execution evidence missing or expired')
        data = fetch(f'actions/artifacts/{matching[0]["id"]}/zip', binary=True)
        with zipfile.ZipFile(io.BytesIO(data)) as archive:
            info = archive.getinfo('ci-evidence.json')
            if info.file_size > 65536:
                raise ValueError('invalid evidence size')
            return json.loads(archive.read(info))
    scope = os.environ['RELEASE_CHECKS']
    integration = os.environ['INTEGRATION'] == 'true'
    ref = os.environ.get('CANDIDATE_REF', os.environ['GITHUB_REF_NAME'])
    runs = pages(f'actions/runs?head_sha={quote(sha)}', 'workflow_runs')
    @lru_cache(maxsize=1)
    def prior_evidence():
        parent = timeout_only_parent(sha)
        if parent is None:
            return None
        return (parent, pages(f'actions/runs?head_sha={quote(parent)}', 'workflow_runs'),
                lambda run_id, name: artifact(run_id, name, parent))

    lines = verify_existing(sha, scope, integration, runs,
                            lambda run_id, name: artifact(run_id, name, sha), ref, prior_evidence)
    for line in lines:
        print(line)


if __name__ == '__main__':
    try:
        main()
    except Exception as error:
        message = f'CI preflight BLOCKED: {error}'
        if os.environ.get('GITHUB_STEP_SUMMARY'):
            with open(os.environ['GITHUB_STEP_SUMMARY'], 'a') as summary:
                summary.write('```text\n' + message + '\n```\n')
        raise SystemExit(message)
