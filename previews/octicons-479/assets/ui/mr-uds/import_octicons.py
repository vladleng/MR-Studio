"""Import or validate pinned Primer Octicons without external Python dependencies."""
import argparse
import hashlib
import io
import json
import re
import urllib.request
import zipfile
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parent
PACK = ROOT / 'svg' / 'octicons'
LOCK = json.loads((ROOT / 'octicons-lock.json').read_text(encoding='utf-8'))
COMMIT = LOCK['commit']
NS = '{http://www.w3.org/2000/svg}'

def git_sha(data):
    return hashlib.sha1(b'blob ' + str(len(data)).encode() + b'\0' + data).hexdigest()

def validate_svg(name, data):
    if git_sha(data) != LOCK['icons'][name]:
        raise ValueError('Upstream hash mismatch: ' + name)
    if re.search(rb'<!DOCTYPE|<!ENTITY', data, re.I):
        raise ValueError('Unsafe XML: ' + name)
    node = ET.fromstring(data)
    if node.tag != NS + 'svg':
        raise ValueError('Not SVG: ' + name)
    box = [float(x) for x in node.attrib['viewBox'].split()]
    if len(box) != 4 or box[:2] != [0, 0] or not all(0 < x <= 64 for x in box[2:]):
        raise ValueError('Invalid viewBox: ' + name)
    for el in node.iter():
        if el.tag not in {NS + tag for tag in ('svg','path','g','rect','circle','ellipse','polygon','polyline','line','title','desc')}:
            raise ValueError('Unsupported SVG element: ' + name)
        for key, value in el.attrib.items():
            if key.lower().startswith('on') or 'href' in key.lower() or key.lower() == 'style' or re.search(r'url\(|javascript:|data:',value,re.I):
                raise ValueError('Unsafe SVG attribute: ' + name)
    return [int(x) if x.is_integer() else x for x in box[2:]]

def record(name, data):
    return {'id':'icons/octicons/'+name[:-4], 'file':'svg/octicons/'+name,
            'size':validate_svg(name,data), 'category':'icon','usage':'icon',
            'description':'Primer Octicons '+name[:-4],
            'source':'https://github.com/primer/octicons/tree/'+COMMIT+'/icons',
            'license':'MIT','pack':'octicons'}

def verify(manifest, complete=False):
    ids = [a['id'] for a in manifest['assets']]
    if len(ids) != len(set(ids)) or manifest['total_asset_svg'] != len(ids):
        raise ValueError('Invalid MR UDS manifest')
    entries = [a for a in manifest['assets'] if a.get('pack') == 'octicons']
    actual = {p.name for p in PACK.glob('*.svg')}
    if actual != {Path(a['file']).name for a in entries}:
        raise ValueError('Manifest / file mismatch')
    if complete and actual != set(LOCK['icons']):
        raise ValueError('Incomplete Octicons import: '+str(len(actual)))
    if git_sha((PACK/'LICENSE').read_bytes()) != LOCK['license_sha']:
        raise ValueError('LICENSE hash mismatch')
    for name in sorted(actual):
        expected = record(name, (PACK/name).read_bytes())
        if expected not in entries:
            raise ValueError('Manifest entry mismatch: '+name)
    print(f'PASS: {len(actual)} Octicons, {len(ids)} total manifest entries; full target {len(LOCK["icons"])}')

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--import-all', action='store_true', help='Download pinned archive and import all selected 16/24 icons')
    parser.add_argument('--archive', type=Path, help='Use a local pinned upstream ZIP instead of downloading')
    parser.add_argument('--require-complete', action='store_true')
    args = parser.parse_args()
    manifest_path = ROOT/'manifest.json'
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    if args.import_all:
        verify(manifest)
        if args.archive:
            archive = args.archive.read_bytes()
        else:
            with urllib.request.urlopen('https://codeload.github.com/primer/octicons/zip/'+COMMIT,timeout=90) as response:
                archive = response.read()
        prefix = 'octicons-'+COMMIT+'/'
        with zipfile.ZipFile(io.BytesIO(archive)) as z:
            license_data = z.read(prefix+'LICENSE')
            if git_sha(license_data) != LOCK['license_sha']:
                raise ValueError('Upstream LICENSE mismatch')
            data = {name:z.read(prefix+'icons/'+name) for name in LOCK['icons']}
        entries = [record(name, data[name]) for name in sorted(data)]
        old = [a for a in manifest['assets'] if a.get('pack') != 'octicons']
        combined = old + entries
        if len({a['id'] for a in combined}) != len(combined):
            raise ValueError('Duplicate manifest IDs')
        for name, content in data.items():
            (PACK/name).write_bytes(content)
        (PACK/'LICENSE').write_bytes(license_data)
        manifest['assets'] = combined
        manifest['total_asset_svg'] = len(combined)
        manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2)+'\n',encoding='utf-8')
    verify(manifest, args.require_complete or args.import_all)

if __name__ == '__main__':
    main()
