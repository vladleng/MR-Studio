import tempfile
import unittest
from pathlib import Path
from validate_assets import read_json, validate_svg


class AssetValidationTests(unittest.TestCase):
    def test_broken_or_active_svg_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'asset.svg'
            for body in ('<svg/>', '<svg viewBox="0 0 16 16"><script/></svg>',
                         '<svg viewBox="0 0 16 16"><image href="https://example.invalid/x"/></svg>',
                         '<svg viewBox="0 0 16 16"><path fill="url(file:///x)"/></svg>'):
                path.write_text(body)
                with self.assertRaises(ValueError):
                    validate_svg(path)
            path.write_text('<svg viewBox="0 0 16 16"><path fill="url(#gradient)"/></svg>')
            validate_svg(path)

    def test_invalid_json_and_duplicate_fields_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'tokens.json'
            for text in ('{"a":1,"a":2}', '{"n":NaN}', '{'):
                path.write_text(text)
                with self.assertRaises(ValueError):
                    read_json(path)
