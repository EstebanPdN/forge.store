#!/usr/bin/env python3
"""Check every compact FTX/RIM against the actual native pixel decoders on a host."""
from collections import Counter
import importlib.util
import math
from pathlib import Path
import struct
import subprocess
import tempfile
import time
import zlib

root = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('compact_textures', root/'tools/compact_textures.py')
compact = importlib.util.module_from_spec(spec)
spec.loader.exec_module(compact)

# Host storage for the production FTX decoder. Both C decoders are run before
# GPU upload. SDK types and RomFS file opening are the only adapters needed.
texture = (root/'source/texture_stream.inc').read_text()
reader = (root/'source/reader_image.c').read_text()
native = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#include <zlib.h>
#define asset_fopen(path) fopen(path,"rb")
#define IMAGE_LIMIT (376u * 240u * 4u)
typedef struct {int width,height;float left,right,top,bottom;} Tex3DS_SubTexture;
typedef struct {int w,h,fmt,count; size_t size; void *pixels; Tex3DS_SubTexture sub[SHEET_MAX];} Sheet;
'''
native += texture[texture.index('static unsigned read16'):texture.index('static unsigned char *sheet_file')]
native += texture[texture.index('static bool decode_bytes'):texture.index('static bool decode(')]
native += reader[reader.index('static unsigned get32'):reader.index('static void put32')]
native += reader[reader.index('static bool read_image('):reader.index('bool reader_image_load(')]
native += r'''
int main(void) {
    char name[96];
    while(fgets(name,sizeof name,stdin)) {
        name[strcspn(name,"\n")]=0;
        if(strstr(name,".ftx")) {
            FILE *file=fopen(name,"rb");assert(file && !fseek(file,0,SEEK_END));
            long size=ftell(file);
            assert(size>0 && size<=4*1024*1024+1024);
            rewind(file);
            unsigned char *bytes=malloc(size);
            assert(bytes && fread(bytes,1,size,file)==(size_t)size);
            fclose(file);
            Sheet s={0};
            assert(decode_bytes(&s,bytes,size));
            free(bytes);free(s.pixels);
        } else {
            unsigned char *pixels=NULL;int w=0,h=0;
            assert(read_image(name,&pixels,&w,&h));
            free(pixels);
        }
    }
    return 0;
}
'''


def check(source, staged):
    assert len(staged) <= len(source)
    if source.startswith(b'RIM1'):
        assert source[:12] == staged[:12] and source[16:20] == staged[16:20]
        assert zlib.decompress(source[20:]) == zlib.decompress(staged[20:])
        return math.inf
    at = 20 + source[9] * 8
    assert source[:at - 4] == staged[:at - 4]
    a, b = zlib.decompress(source[at:]), zlib.decompress(staged[at:])
    assert len(a) == len(b)
    if a == b:
        return math.inf
    assert source[8:10] == bytes((1, 1))
    w, h = struct.unpack_from('<HH', source, 16)
    assert w >= 256 and h >= 160
    # Changing only green bit 0 in RGB565 changes the expanded byte by four.
    assert a[1::2] == b[1::2]
    delta = (int.from_bytes(a, 'little') ^ int.from_bytes(b, 'little')).to_bytes(len(a), 'little')
    assert not set(delta[::2]) - {0, 32}
    changed = delta.count(32)
    psnr = 10 * math.log10(255**2 * 3 * w * h / (16 * changed))
    assert psnr >= 43 and 10 * math.log10(63**2 * 3 * w * h / changed) >= 43
    return psnr


def run(work):
    source = root/'romfs'
    files = sorted(p for p in source.rglob('*') if p.suffix in {'.ftx', '.rimg'})
    compiled = []
    totals = Counter()
    # Scalar oracle for all possible 565 words, including neutral colours.
    complete = struct.pack('<65536H', *range(65536))
    words = struct.unpack('<65536H', compact._round_green(complete, 65536))
    for original, staged in enumerate(words):
        r, g, b = original >> 11, (original >> 5) & 63, original & 31
        rounded = (g // 2) * 2 + (g >> 5)
        assert (staged >> 5) & 63 == (g if r == b else rounded)
        assert not (original ^ staged) & ~32
    worst = math.inf
    started = time.perf_counter()
    for i, path in enumerate(files):
        raw = path.read_bytes()
        result = compact.compact(path, raw)
        psnr = check(raw, result)
        worst = min(worst, psnr)
        totals['changed_pixels'] += math.isfinite(psnr)
        totals[path.suffix] += 1
        totals[path.suffix+'_before'] += len(raw)
        totals[path.suffix+'_after'] += len(result)
        name = str(i) + path.suffix
        (work/name).write_bytes(result)
        compiled.append(name)
    print(f'First pass and quality checks: {time.perf_counter()-started:.2f}s')
    started = time.perf_counter()
    for path, name in zip(files, compiled):
        assert compact.compact(Path(name), path.read_bytes()) == (work/name).read_bytes()
    print(f'Cached pass: {time.perf_counter()-started:.2f}s')
    for ext in ['.ftx', '.rimg']:
        sample = next(p for p in files if p.suffix == ext)
        raw = sample.read_bytes()
        expected = compact.compact(sample, raw)
        cache = compact.CACHE
        compact.CACHE = work / ('cache' + ext)
        try:
            assert compact.compact(sample, raw) == expected
            target = next(compact.CACHE.iterdir())
            target.write_bytes(b'interrupted')
            assert compact.compact(sample, raw) == expected
            try:
                compact.compact(sample, raw[:-1])
            except ValueError:
                pass
            else:
                raise AssertionError('truncated input accepted')
        finally:
            compact.CACHE = cache
        print(ext, totals[ext], totals[ext+'_before'], totals[ext+'_after'])
    print(f"{totals['changed_pixels']} sheets with green rounding, worst RGB PSNR >= {worst:.2f} dB")
    (work/'decode.c').write_text(native)
    maximum = next(line.split()[-1] for line in (root/'source/gfx.h').read_text().splitlines() if line.startswith('#define SHEET_MAX '))
    subprocess.run(['clang','-std=gnu11','-O1','-fsanitize=address,undefined',f'-DSHEET_MAX={maximum}',
                    'decode.c','-lz','-o','decode'], cwd=work, check=True)
    subprocess.run([work/'decode'], input='\n'.join(compiled)+'\n', cwd=work, text=True, check=True)
    print('PASS: FTX/RIM quality and native decoding with ASan and UBSan')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory(prefix='forge-compact-') as tmp:
        run(Path(tmp))
