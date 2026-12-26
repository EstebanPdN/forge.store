#!/usr/bin/env python3
"""Check public store packages in a checkout or in a versioned download directory."""
import argparse
import hashlib
import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CATALOG = ROOT / '3ds/romfs/forge-code-assets.fme'
PACKAGES = ('forge-store.cia', 'forge-store.3dsx')


def check_package(binary, catalog):
    """Check the finished RomFS directory entries, which use UTF-16LE."""
    if any(name.encode('utf-16le') in binary for name in ('personal-assets.fme', 'forge-default.key')):
        raise ValueError('Rebuild the public edition before packaging')
    if not catalog or 'forge-code-assets.fme'.encode('utf-16le') not in binary or catalog not in binary:
        raise ValueError('Missing approved code-activated catalog')


def check_files(folder, manifest, *, versioned=False):
    """Compare actual bytes to the reviewed build, not just the adjacent checksums."""
    if set(manifest['files']) != set(PACKAGES):
        raise ValueError('Expected both CIA and 3DSX in the build manifest')
    if json.loads((folder / 'update.json').read_text()) != {
            key: manifest[key] for key in ('store_build', 'version', 'files')}:
        raise ValueError('Compact update manifest differs')
    catalog = CATALOG.read_bytes()
    sums = []
    for name in PACKAGES:
        filename = name.replace('forge-store', 'forge-store-v' + manifest['version']) if versioned else name
        data = (folder / filename).read_bytes()
        check_package(data, catalog)
        digest = hashlib.sha256(data).hexdigest()
        expected = manifest['files'][name]
        if len(data) != expected['bytes'] or digest != expected['sha256']:
            raise ValueError(f'Build checksum or size differs for {filename}')
        sums.append(f'{digest}  {filename}')
    checksum_file = folder / ('SHA256SUMS.txt' if versioned else 'SHA256SUMS')
    if sorted(checksum_file.read_text().splitlines()) != sorted(sums):
        raise ValueError('Checksum list does not match the packages')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', type=Path, help='Directory containing the versioned release files')
    args = parser.parse_args()
    manifest = json.loads((ROOT / 'builds/3ds/manifest.json').read_text())
    try:
        check_files(args.folder, manifest, versioned=True)
    except (OSError, ValueError, KeyError) as error:
        raise SystemExit(f'FAIL: {error}') from None
    print(f"PASS: both public packages and manifests match v{manifest['version']}")
