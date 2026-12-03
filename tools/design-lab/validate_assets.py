"""Validate the existing MR UDS registry, JSON and SVG without native dependencies."""
import json
import math
import re
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ASSETS = ROOT / 'assets/ui/mr-uds'


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError(f'Duplicate JSON key: {key}')
        result[key] = value
    return result


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8'), object_pairs_hook=unique_object,
                      parse_constant=lambda value: (_ for _ in ()).throw(ValueError(value)))


def validate_svg(path):
    raw = path.read_text(encoding='utf-8')
    if re.search(r'<!DOCTYPE|<!ENTITY', raw, re.I):
        raise ValueError(f'Unsupported XML declaration: {path}')
    svg = ET.fromstring(raw)
    if svg.tag.split('}')[-1] != 'svg':
        raise ValueError(f'Expected SVG: {path}')
    box = [float(n) for n in re.split(r'[\s,]+', svg.attrib.get('viewBox', '').strip()) if n]
    if len(box) != 4 or not all(math.isfinite(n) for n in box) or min(box[2:]) <= 0:
        raise ValueError(f'Invalid viewBox: {path}')
    for node in svg.iter():
        if node.tag.split('}')[-1].lower() in {'script', 'foreignobject'}:
            raise ValueError(f'Executable SVG content: {path}')
        for key, value in node.attrib.items():
            name = key.split('}')[-1].lower()
            if name.startswith('on') or (name == 'href' and not value.startswith('#')):
                raise ValueError(f'External/executable SVG reference: {path}')
        for value in [*node.attrib.values(), node.text or '']:
            if any(not target.strip(' \t\r\n\'\"').startswith('#')
                   for target in re.findall(r'url\((.*?)\)', value, re.I)):
                raise ValueError(f'External SVG resource: {path}')


def main():
    documents = list(ASSETS.rglob('*.json'))
    for path in documents:
        if path.is_symlink():
            raise ValueError(f'Symlink JSON: {path}')
        read_json(path)
    manifest = read_json(ASSETS / 'manifest.json')
    ids = set()
    for entry in manifest['assets']:
        asset_id, relative = entry['id'], entry['file']
        if asset_id in ids or not re.fullmatch(r'svg/[a-zA-Z0-9_/-]+\.svg', relative):
            raise ValueError(f'Invalid/duplicate asset: {asset_id}')
        ids.add(asset_id)
        path = ASSETS / relative
        if path.is_symlink() or not path.is_file():
            raise ValueError(f'Missing/unsafe asset: {relative}')
    if manifest.get('total_asset_svg') != len(ids):
        raise ValueError('Manifest asset count differs from registered IDs')
    svgs = list((ASSETS / 'svg').rglob('*.svg'))
    for path in svgs:
        if path.is_symlink():
            raise ValueError(f'Symlink SVG: {path}')
        validate_svg(path)
    layout = read_json(ASSETS / 'layouts/mr-track-panel-layout-v1.json')
    for profile in layout['profiles'].values():
        for element in profile['elements']:
            asset_id = element.get('assetId')
            if asset_id and asset_id not in ids:
                raise ValueError(f'Unknown layout asset: {asset_id}')
    registry = read_json(ROOT / 'tools/design-lab/components.json')
    components = registry['components']
    if len({c['id'] for c in components}) != len(components):
        raise ValueError('Duplicate component ID')
    track = next(c for c in components if c['id'] == layout['component'])
    if track['status'] != 'layout':
        raise ValueError('Track Header editor/native contract is not registered')
    for component in components:
        source = (ROOT / component['source']).resolve()
        if not source.is_relative_to(ROOT) or not source.is_file() or component['symbol'] not in source.read_text(encoding='utf-8'):
            raise ValueError(f'Invalid component source: {component["id"]}')
    print(f'PASS: {len(documents)} JSON, {len(svgs)} SVG, {len(ids)} asset IDs, {len(components)} native component references')


if __name__ == '__main__':
    main()
