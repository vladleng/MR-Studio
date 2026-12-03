"""Stage only diagnostic runtime files and license notices, never SDKs or fixtures."""
import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path
from studio_ui_profile import TESTS


def stage(build, output, sha):
    cache = (build / 'CMakeCache.txt').read_text(encoding='utf-8')
    for key, value in {'MRS_BUILD_ASIO': 'OFF', 'MRS_BUILD_ARA': 'OFF',
                       'MRS_BUILD_LIVE': 'OFF', 'BUILD_TESTING': 'ON'}.items():
        if f'{key}:BOOL={value}' not in cache.splitlines():
            raise ValueError(f'Unexpected diagnostic build configuration: {key}')
    # Separate from Release packaging: no ASIO/ARA/runtime workers or acceptance claim.
    inputs = {
        'Moon River Studio JUCE.exe': build / 'MoonRiverStudioJuce_artefacts/Release/Moon River Studio JUCE.exe',
        'mrs_vst3_scan.exe': build / 'Release/mrs_vst3_scan.exe',
        'mrs_crash_reporter.exe': build / 'Release/mrs_crash_reporter.exe',
        'OFL.txt': Path('apps/studio-juce/assets/OFL.txt'),
        'Signalsmith-Stretch-LICENSE.txt': Path('third_party/signalsmith-stretch/LICENSE.txt'),
        'Signalsmith-Linear-LICENSE.txt': Path('third_party/signalsmith-linear/LICENSE.txt'),
        'JUCE-LICENSE.md': Path('build/sdk/juce/LICENSE.md'),
        'VST3-LICENSE.txt': Path('build/sdk/vst3/LICENSE.txt'),
        'VST3-base-LICENSE.txt': Path('build/sdk/vst3/base/LICENSE.txt'),
        'VST3-pluginterfaces-LICENSE.txt': Path('build/sdk/vst3/pluginterfaces/LICENSE.txt'),
        'VST3-public-sdk-LICENSE.txt': Path('build/sdk/vst3/public.sdk/LICENSE.txt'),
    }
    for path in inputs.values():
        if not path.is_file() or path.is_symlink():
            raise ValueError(f'Missing/unsafe diagnostic input: {path}')
    output.mkdir(parents=True, exist_ok=False)
    hashes = []
    for name, source in inputs.items():
        target = output / name
        shutil.copyfile(source, target)
        hashes.append(dict(name=name, bytes=target.stat().st_size,
                           sha256=hashlib.sha256(target.read_bytes()).hexdigest()))
    (output / 'design-ui.json').write_text(json.dumps(dict(
        source=sha, run=os.environ.get('GITHUB_RUN_ID'), profile='studio-ui',
        sdk=hashlib.sha256(Path('tools/ci/sdk-lock.json').read_bytes()).hexdigest(),
        diagnostic=True, acceptancePackage=False, ara=False, asio=False,
        tests=TESTS, files=hashes), indent=2)+'\n', encoding='utf-8')
    (output / 'README.txt').write_text(
        'MR Studio diagnostic design EXE. Not a Release/acceptance package.\n'
        'ASIO and ARA are not compiled in; no transcription/Separation runtime is supplied.\n'
        f'Source: {sha}\n'
        'Use Options > Load Track Header JSON, then explicitly enable Hot Reload.\n'
        'Only roles supported by this EXE can reload. Restore Default uses its embedded JSON.\n'
        'Do not use this diagnostic build for production audio or Release acceptance.\n', encoding='utf-8')


if __name__ == '__main__':
    sha = subprocess.check_output(['git', 'rev-parse', 'HEAD'], text=True).strip()
    with open(os.environ['GITHUB_EVENT_PATH'], encoding='utf-8') as file:
        event = json.load(file)
    expected = event.get('pull_request', {}).get('head', {}).get('sha') or os.environ['GITHUB_SHA']
    if sha != expected:
        raise ValueError('Diagnostic checkout SHA mismatch')
    stage(Path(sys.argv[1]), Path(sys.argv[2]), sha)
