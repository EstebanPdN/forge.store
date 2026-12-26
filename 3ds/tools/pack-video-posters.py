#!/usr/bin/env python3
"""Pack gallery posters in catalog order. Pass --check to compare without writing RomFS.

The upper screen and all thumbnails use a 400×240 frame per video. For a
dual-screen clip the lower screen reads the *same index* of the bottom atlas.
A trailer therefore still occupies a slot there, even though scenes.c displays
its upper frame on both screens. Native-only trailers need just their WebP.
"""
import argparse
import io
import json
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile

from PIL import Image

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / '3ds/romfs/video'


def frames(video):
    with Image.open(ROOT / video['poster']) as source:
        poster = source.convert('RGBA')
    upper = poster.resize((400, 240))
    if not video.get('bottom'):
        return upper, poster.resize((176, 99), Image.Resampling.BILINEAR)
    # The approved lower-screen clip preview uses the original pixel sampling.
    raw = subprocess.check_output([
        'ffmpeg', '-v', 'error', '-ss', '0.5', '-i', str(ROOT / video['bottom']),
        '-frames:v', '1', '-vf', 'scale=176:132:flags=neighbor',
        '-f', 'image2pipe', '-vcodec', 'png', '-threads', '1', '-',
    ])
    with Image.open(io.BytesIO(raw)) as source:
        return upper, source.convert('RGBA')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--check', action='store_true')
    args = parser.parse_args()
    # pack.py uses argv[1] for its project root. Import only the shared packer.
    sys.argv = [sys.argv[0], str(ROOT)]
    pack = runpy.run_path(str(ROOT / '3ds/tools/pack.py'))
    catalog = (ROOT / 'catalog/forge-store.json').read_bytes()
    if catalog != (ROOT / '3ds/romfs/catalog.json').read_bytes():
        raise SystemExit('The bundled and source catalogs must match')
    count = 0
    with tempfile.TemporaryDirectory(prefix='forge-posters-') as tmp:
        for app in json.loads(catalog)['apps']:
            videos = app.get('videos', [])
            if not videos:
                continue
            keys = [video['id'] for video in videos]
            if len(set(keys)) != len(keys) or len(keys) > 64:
                raise SystemExit(f"{app['id']}: duplicate video or too many slots")
            upper, lower = zip(*(frames(video) for video in videos))
            sizes = []
            for suffix, images in [('posters', upper), ('bottom-posters', lower)]:
                path = OUT / f"{app['id']}-{suffix}.ftx"
                generated = Path(tmp) / path.name
                width, height, _ = pack['write_sheet'](generated, images, pack['RGB565'])
                sizes.append(f'{width}x{height}')
                data = generated.read_bytes()
                if not path.is_file() or path.read_bytes() != data:
                    if args.check:
                        raise SystemExit(f'Missing or outdated poster sheet: {path.name}')
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_bytes(data)
            count += len(videos)
            print(f"{app['id']} ({', '.join(sizes)}): {', '.join(keys)}")
    print(f'{count} video slots checked on both screens')


if __name__ == '__main__':
    main()
