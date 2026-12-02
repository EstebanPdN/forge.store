#!/usr/bin/env python3
"""Large button badges (18 px) for the download mode: romfs/gfx/badges-lg.ftx.

Same colours as the store's small badges, drawn 8x larger and reduced with a box filter
so the edge is smooth at 1:1 on the console. Order: A, B, X, Y (download_mode.inc).
Usage: 3ds/tools/.venv/bin/python -I 3ds/tools/pack-badges-lg.py <project-root>
"""
import importlib.util
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

root = Path(sys.argv[1]).resolve()
spec = importlib.util.spec_from_file_location('pack', root / '3ds/tools/pack.py')
pack = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pack)  # pack.py only defines helpers unless run as a script

SIZE, SS = 18, 8
COLORS = {'A': (229, 72, 77), 'B': (224, 172, 16), 'X': (74, 124, 240), 'Y': (56, 183, 104)}
font = ImageFont.truetype(str(root / 'assets/fonts/inter/Inter-var.ttf'), 11 * SS)
try:
    font.set_variation_by_name('Bold')
except Exception:
    pass

images = []
for letter, color in COLORS.items():
    big = Image.new('RGBA', (SIZE * SS, SIZE * SS), (0, 0, 0, 0))
    d = ImageDraw.Draw(big)
    d.ellipse((0, 0, SIZE * SS - 1, SIZE * SS - 1), fill=color + (255,))
    box = d.textbbox((0, 0), letter, font=font)
    w, h = box[2] - box[0], box[3] - box[1]
    d.text(((SIZE * SS - w) / 2 - box[0], (SIZE * SS - h) / 2 - box[1]), letter, font=font, fill=(255, 255, 255, 255))
    images.append(big.resize((SIZE, SIZE), Image.Resampling.BOX))

out = root / '3ds/romfs/gfx/badges-lg.ftx'
print('badges-lg', *pack.write_sheet(out, images, pack.RGBA8))
preview = Image.new('RGBA', (SIZE * len(images) + 4 * (len(images) - 1), SIZE), (30, 24, 18, 255))
for i, im in enumerate(images):
    preview.alpha_composite(im, (i * (SIZE + 4), 0))
(root / '3ds/build').mkdir(exist_ok=True)
preview.resize((preview.width * 6, preview.height * 6), Image.Resampling.NEAREST).save(root / '3ds/build/badges-lg-preview.png')
