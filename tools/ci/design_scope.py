"""Conservative design routing from a complete Git diff; unknown changes stay normal."""
import argparse
import json
import os
import re
import subprocess
from pathlib import PurePosixPath

ROOT = 'assets/ui/mr-uds/'
SKINS = ROOT + 'layouts/mr-track-header-fader-skins.json'
LAYOUT = ROOT + 'layouts/mr-track-panel-layout-v1.json'
COLOUR_HEADERS = {'apps/studio-juce/src/ConceptSkin.h', 'apps/studio-juce/src/DesignTokens.h'}
VISUAL_FIELDS = {'x', 'y', 'w', 'h', 'visible', 'label', 'faderVisual'}


def git(*args):
    return subprocess.check_output(['git', *args])


def layout_bindings(text):
    value = json.loads(text)
    # Compare everything except implemented, editable visual properties. Adding a
    # role/schema/profile, changing kind/style/asset bindings needs normal checks.
    for profile in value['profiles'].values():
        profile['elements'] = [{k: v for k, v in e.items() if k not in VISUAL_FIELDS}
                               for e in profile['elements']]
    return value


def classify(changes):
    """changes: (path, old bytes or None, new bytes or None, status) tuples."""
    native = False
    if not changes:
        return 'normal'
    for path, before, after, status in changes:
        # Renames/deletions/mode changes are not inferred safe from the new path.
        if status not in {'M', 'A'} or after is None:
            return 'normal'
        if path.startswith('tools/design-lab/') and not path.startswith('tools/design-lab/live/'):
            continue  # Standalone editor, tests and snapshot tooling, no native bindings.
        if path.startswith(ROOT + 'svg/') and PurePosixPath(path).suffix == '.svg':
            continue
        if path.startswith(ROOT + 'tokens/') and PurePosixPath(path).suffix == '.json':
            continue
        if path == ROOT + 'manifest.json' and before is not None:
            try:
                old, new = json.loads(before), json.loads(after)
                old_assets, new_assets = old.pop('assets'), new.pop('assets')
                old.pop('total_asset_svg', None)
                new.pop('total_asset_svg', None)
                indexed = {entry['id']: entry for entry in new_assets}
                # Adding art is safe; removing/rebinding existing IDs is not.
                if (old == new and len(indexed) == len(new_assets)
                        and all(indexed.get(entry['id']) == entry for entry in old_assets)):
                    continue
            except (ValueError, KeyError, TypeError):
                pass
        if path == SKINS and before is not None:
            try:
                def preset_roles(data):
                    value = json.loads(data)
                    value['presets'] = [dict(preset=p['preset'], fields=sorted(p)) for p in value['presets']]
                    return value
                if preset_roles(before) == preset_roles(after):
                    continue
            except (ValueError, KeyError, TypeError):
                pass
        if path == LAYOUT and before is not None:
            try:
                if layout_bindings(before) == layout_bindings(after):
                    continue
            except (ValueError, KeyError, TypeError, AttributeError):
                pass
        if path in COLOUR_HEADERS and before is not None:
            strip = lambda data: re.sub(rb'0x[0-9a-fA-F]{8}\b', b'COLOUR', data)
            if strip(before) == strip(after):
                native = True
                continue
        return 'normal'
    return 'design-ui' if native else 'design-assets'


def diff_changes(base, head):
    # Validate both immutable commits; no path-list API pagination/truncation.
    for ref in (base, head):
        if not re.fullmatch(r'[0-9a-f]{40}', ref):
            raise ValueError('Scope requires full base/head commit SHAs')
        git('cat-file', '-e', ref + '^{commit}')
    ancestor = git('merge-base', base, head).decode().strip()
    records = git('diff', '--raw', '--no-renames', '-z', ancestor, head).split(b'\0')
    changes = []
    for i in range(0, len(records) - 1, 2):
        meta, raw_path = records[i:i+2]
        old_mode, new_mode, _, _, status = meta.decode().split()
        path = raw_path.decode('utf-8')
        before = None if status == 'A' else git('show', ancestor + ':' + path)
        after = None if status == 'D' else git('show', head + ':' + path)
        if new_mode != '100644' or old_mode not in {':100644', ':000000'}:
            status = 'mode-change'
        changes.append((path, before, after, status))
    return changes


def scope_for_event(event, head):
    base = event.get('pull_request', {}).get('base', {}).get('sha') or event.get('before')
    try:
        return classify(diff_changes(base or '', head))
    except (ValueError, OSError, subprocess.CalledProcessError, UnicodeError) as error:
        print(f'Scope unavailable; using normal checks: {error}')
        return 'normal'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--base')
    parser.add_argument('--head')
    args = parser.parse_args()
    if args.base and args.head:
        scope = classify(diff_changes(args.base, args.head))
    else:
        with open(os.environ['GITHUB_EVENT_PATH'], encoding='utf-8') as file:
            event = json.load(file)
        head = git('rev-parse', 'HEAD').decode().strip()
        scope = scope_for_event(event, head)
        # Explicit reusable/manual checks never skip mandatory evidence work.
        if os.environ.get('GITHUB_EVENT_NAME') not in {'pull_request', 'push'}:
            scope = 'normal'
    print(f'Diff scope: {scope}')
    if os.environ.get('GITHUB_OUTPUT'):
        with open(os.environ['GITHUB_OUTPUT'], 'a', encoding='utf-8') as file:
            file.write(f'scope={scope}\n')


if __name__ == '__main__':
    main()
