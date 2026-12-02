#!/usr/bin/env python3
"""Installs Forge Mode resources over the real network with the production install.c and
checks every file. The manifest is private: pass its plain JSON path; nothing is stored here.
Usage: run-personal-network.py MANIFEST.json [APP...]"""
import json, pathlib, shutil, subprocess, sys, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
manifest = pathlib.Path(sys.argv[1]).resolve()
apps = sys.argv[2:] or list(json.load(open(manifest)))
with tempfile.TemporaryDirectory(prefix='forge-personal-net-') as temp:
    p = pathlib.Path(temp)
    (p/'install-types.h').write_text((root/'source/install.h').read_text().replace('#include "catalog.h"', ''))
    (p/'malloc.h').write_text('#include <stdlib.h>\nstatic void *memalign(size_t a,size_t n){void*p=0;return posix_memalign(&p,a,n)?0:p;}\n')
    subprocess.run(['clang', '-std=gnu11', '-g', '-O2', '-Wno-deprecated-declarations', '-Wno-format', '-I' + temp,
                    '-I/opt/homebrew/include', '-I/opt/homebrew/opt/libarchive/include', str(root/'tests/personal-network.c'),
                    '-L/opt/homebrew/lib', '-L/opt/homebrew/opt/libarchive/lib', '-ljansson', '-larchive', '-lcurl', '-lz',
                    '-o', str(p/'test')], check=True)
    (p/'romfs:').mkdir(); shutil.copy(root/'romfs/cacert.pem', p/'romfs:'/'cacert.pem')
    sys.exit(subprocess.run([str(p/'test'), str(manifest), *apps], cwd=p).returncode)
