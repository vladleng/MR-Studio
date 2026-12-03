import json
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
from design_scope import classify, diff_changes, scope_for_event, LAYOUT


class DesignScopeTests(unittest.TestCase):
    def change(self, path, old=b'old', new=b'new', status='M'):
        return (path, old, new, status)

    def test_assets_and_browser_do_not_compile_engine(self):
        for path in ('tools/design-lab/app.js', 'assets/ui/mr-uds/svg/icons/play.svg',
                     'assets/ui/mr-uds/tokens/base.json'):
            self.assertEqual(classify([self.change(path)]), 'design-assets')

    def test_unknown_and_mixed_changes_stay_normal(self):
        for path in ('core/src/model.cpp', 'core/audio/src/mixer.cpp', 'sdk/x.h',
                     'apps/studio-juce/src/Desktop.cpp', 'apps/studio-juce/src/TrackHeaderLayout.h',
                     'tools/ci/design_scope.py', 'CMakeLists.txt', 'cmake/Juce.cmake',
                     'assets/ui/mr-uds/layouts/mr-live-layout.json'):
            self.assertEqual(classify([self.change('tools/design-lab/app.js'), self.change(path)]), 'normal')
        for status in ('D', 'R', 'mode-change'):
            self.assertEqual(classify([self.change('tools/design-lab/app.js', status=status)]), 'normal')
        self.assertEqual(classify([]), 'normal')

    def test_colour_literals_only_no_functional_connections(self):
        path = 'apps/studio-juce/src/ConceptSkin.h'
        old = b'colour=0xff112233; bind(gain);'
        self.assertEqual(classify([self.change(path, old, old.replace(b'112233', b'445566'))]), 'design-ui')
        self.assertEqual(classify([self.change(path, old, old.replace(b'gain', b'pan'))]), 'normal')

    def test_layout_geometry_vs_binding_schema(self):
        old = Path(LAYOUT).read_bytes()
        value = json.loads(old)
        value['profiles']['medium']['elements'][0]['x'] += 1
        self.assertEqual(classify([self.change(LAYOUT, old, json.dumps(value).encode())]), 'design-assets')
        value['profiles']['medium']['elements'][0]['kind'] = 'button'
        self.assertEqual(classify([self.change(LAYOUT, old, json.dumps(value).encode())]), 'normal')
        self.assertEqual(classify([self.change(LAYOUT, old, b'broken')]), 'normal')

    def test_manifest_additions_but_not_removed_or_rebound_ids(self):
        path = 'assets/ui/mr-uds/manifest.json'
        old = json.dumps({'version': 1, 'total_asset_svg': 1,
                          'assets': [{'id': 'play', 'file': 'svg/play.svg'}]}).encode()
        value = json.loads(old)
        value['assets'].append({'id': 'stop', 'file': 'svg/stop.svg'})
        value['total_asset_svg'] = 2
        self.assertEqual(classify([self.change(path, old, json.dumps(value).encode())]), 'design-assets')
        value['assets'][0]['file'] = 'svg/stop.svg'
        self.assertEqual(classify([self.change(path, old, json.dumps(value).encode())]), 'normal')
        value['assets'].pop(0)
        self.assertEqual(classify([self.change(path, old, json.dumps(value).encode())]), 'normal')

    def test_missing_base_fails_closed(self):
        self.assertEqual(scope_for_event({}, 'a'*40), 'normal')

    def test_real_diff_includes_renames_and_deletions(self):
        with tempfile.TemporaryDirectory() as directory:
            def run(*args):
                return subprocess.check_output(['git', '-C', directory, *args])
            run('init', '-q'); run('config', 'user.email', 'test@example.invalid'); run('config', 'user.name', 'Test')
            root = Path(directory)
            (root/'core.cpp').write_text('binding')
            run('add', '.'); run('commit', '-qm', 'base')
            base = run('rev-parse', 'HEAD').decode().strip()
            (root/'tools/design-lab').mkdir(parents=True)
            (root/'core.cpp').rename(root/'tools/design-lab/app.js')
            run('add', '-A'); run('commit', '-qm', 'rename')
            head = run('rev-parse', 'HEAD').decode().strip()
            with patch('design_scope.git', lambda *args: run(*args)):
                self.assertEqual(classify(diff_changes(base, head)), 'normal')

    def test_complete_branch_diff_cannot_hide_earlier_functional_commit(self):
        with tempfile.TemporaryDirectory() as directory:
            def run(*args):
                return subprocess.check_output(['git', '-C', directory, *args])
            run('init', '-q'); run('config', 'user.email', 'test@example.invalid'); run('config', 'user.name', 'Test')
            root = Path(directory)
            (root/'core.cpp').write_text('binding')
            run('add', '.'); run('commit', '-qm', 'base')
            base = run('rev-parse', 'HEAD').decode().strip()
            run('checkout', '-qb', 'topic')
            (root/'core.cpp').write_text('new binding')
            run('add', '.'); run('commit', '-qm', 'functional')
            (root/'tools/design-lab').mkdir(parents=True)
            (root/'tools/design-lab/app.js').write_text('editor')
            run('add', '.'); run('commit', '-qm', 'visual last commit')
            head = run('rev-parse', 'HEAD').decode().strip()
            # Compare a diverged base: only merge-base...head belongs to this task.
            run('checkout', '-qb', 'advanced-main', base)
            (root/'unrelated.txt').write_text('main advanced')
            run('add', '.'); run('commit', '-qm', 'unrelated main')
            advanced = run('rev-parse', 'HEAD').decode().strip()
            with patch('design_scope.git', lambda *args: run(*args)):
                changes = diff_changes(advanced, head)
                self.assertEqual({c[0] for c in changes}, {'core.cpp', 'tools/design-lab/app.js'})
                self.assertEqual(classify(changes), 'normal')
