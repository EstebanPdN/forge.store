"""Synthetic fixtures for the versioned store distribution check."""
import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import public_build


class PublicBuildTest(unittest.TestCase):
    def test_downloads_match_reviewed_packages_and_both_receipts(self):
        with TemporaryDirectory() as temp:
            folder = Path(temp)
            catalog = folder / 'catalog'
            catalog.write_bytes(b'synthetic catalog')
            manifest = {'version': '1.2', 'store_build': 42, 'files': {}}
            sums = []
            for name in public_build.PACKAGES:
                data = 'forge-code-assets.fme'.encode('utf-16le') + catalog.read_bytes() + name.encode()
                file = folder / name.replace('forge-store', 'forge-store-v1.2')
                file.write_bytes(data)
                digest = hashlib.sha256(data).hexdigest()
                manifest['files'][name] = {'bytes': len(data), 'sha256': digest}
                sums.append(f'{digest}  {file.name}')
            (folder / 'SHA256SUMS.txt').write_text('\n'.join(reversed(sums)))
            (folder / 'update.json').write_text(json.dumps(manifest))

            with patch.object(public_build, 'CATALOG', catalog):
                public_build.check_files(folder, manifest, versioned=True)
                for path in folder.iterdir():
                    with self.subTest(file=path.name):
                        original = path.read_bytes()
                        path.write_bytes(original + b'!')
                        with self.assertRaises(ValueError):
                            public_build.check_files(folder, manifest, versioned=True)
                        path.write_bytes(original)

    def test_mixed_edition_is_rejected_even_with_the_public_catalog(self):
        binary = 'forge-code-assets.fme'.encode('utf-16le') + b'fixture'
        for extra in ('personal-assets.fme', 'forge-default.key'):
            with self.assertRaises(ValueError):
                public_build.check_package(binary + extra.encode('utf-16le'), b'fixture')
