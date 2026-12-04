"""Choose an object cache only for a complete, low-risk MR Live PR diff."""
import json
import os
import re
import subprocess

LIVE_SOURCE = 'apps/studio-juce/src/'
LIVE_FILES = {
    'LiveActionMenu.h', 'LiveCardEditor.h', 'LiveClipEdit.h', 'LiveClipEditor.h',
    'LiveClipProjection.h', 'LiveInterfaceSmoke.cpp', 'LiveItemEditor.h', 'LiveLayout.h',
    'LiveMusicalEditor.h', 'LiveTheme.h', 'LiveWindowLayout.h',
}
SAFE_DOCS = {'AGENTS.md', 'PROJECT_CONTEXT.md'}
SAFE_PREFIXES = ('docs/', '.agents/skills/', 'tools/design-lab/live/')
SAFE_RESOURCE = {
    'assets/ui/mr-uds/layouts/mr-live-interface-defaults-v1.json',
    'assets/ui/mr-uds/layouts/mr-live-layout-v5.json',
}


def safe_path(path):
    if path.startswith(LIVE_SOURCE):
        return path[len(LIVE_SOURCE):] in LIVE_FILES
    return (path in SAFE_DOCS or path.startswith(SAFE_PREFIXES) or path in SAFE_RESOURCE
            or re.fullmatch(r'tests/live_[a-z0-9_]+_checks\.hpp', path) is not None)


def git(*args):
    return subprocess.check_output(['git', *args], stderr=subprocess.PIPE)


def cache_eligibility(base, head):
    try:
        if not all(re.fullmatch(r'[0-9a-f]{40}', ref) for ref in (base, head)):
            return False, 'missing immutable base or head SHA'
        if git('rev-parse', 'HEAD').decode().strip() != head:
            return False, 'checkout SHA does not match the request'
        ancestors = git('merge-base', '--all', base, head).decode().splitlines()
        if len(ancestors) != 1 or git('rev-parse', '--is-shallow-repository').strip() != b'false':
            return False, 'complete PR ancestry unavailable'
        fields = git('diff', '--raw', '--no-renames', '--no-ext-diff', '-z',
                     ancestors[0], head, '--').decode().split('\0')
        if fields == ['']:
            return False, 'empty PR diff'
        if fields[-1] != '' or len(fields) % 2 != 1:
            return False, 'unrecognized PR diff'
        for meta, path in zip(fields[0:-1:2], fields[1:-1:2]):
            old_mode, new_mode, _, _, status = meta.split()
            # No renames, deletions, symlinks, submodules or mode changes.
            if (status not in {'A', 'M'} or old_mode not in {':100644', ':000000'}
                    or new_mode != '100644' or not safe_path(path)):
                return False, f'path outside low-risk Live scope: {path!r}'
        return True, 'complete PR diff within low-risk Live scope'
    except (OSError, ValueError, subprocess.CalledProcessError):
        return False, 'could not verify PR diff'


def main():
    allowed, reason = False, 'manual/integration builds are clean'
    if os.environ.get('GITHUB_EVENT_NAME') == 'pull_request':
        with open(os.environ['GITHUB_EVENT_PATH'], encoding='utf-8') as file:
            pr = json.load(file).get('pull_request', {})
        allowed, reason = cache_eligibility(pr.get('base', {}).get('sha', ''),
                                            os.environ.get('SOURCE_SHA', ''))
    print(f"Live build: {'object cache' if allowed else 'clean'} ({reason})")
    if os.environ.get('GITHUB_OUTPUT') and allowed:
        with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as output:
            output.write('profile=live-no-ara\n')


if __name__ == '__main__':
    main()
