#!/usr/bin/env python3
"""Copy a reviewed public build, its checksums and source fingerprints. Never publishes."""
from pathlib import Path
import gzip,hashlib,json,shutil,re,subprocess
from public_build import CATALOG, PACKAGES, check_package
ROOT=Path(__file__).resolve().parents[1]
source=ROOT/'3ds/build'; dest=ROOT/'builds/3ds'
flags=(source/'compile-config.txt').read_text()
if '-DFORGE_DEBUG=0' not in flags or 'FORGE_DUMP_URL' in flags:
    raise SystemExit('Rebuild with FORGE_DEBUG=0 and without FORGE_DUMP_URL before packaging')
# Validate both finished packages before copying either.
for name in PACKAGES:
    try:
        check_package((source/name).read_bytes(), CATALOG.read_bytes())
    except ValueError as error:
        raise SystemExit(f'{name}: {error}') from None
# Verify the actual embedded manifests against GitHub's published Git objects.
# Checking only the local pack directory would accept a never-published pack.
def verify_resources():
    romfs = source / 'romfs'
    packs = gzip.decompress((romfs / 'packs.json').read_bytes())
    videos = (romfs / 'media.json').read_bytes()
    for package in PACKAGES:
        binary = (source / package).read_bytes()
        for name in ('packs.json', 'media.json'):
            if (romfs / name).read_bytes() not in binary:
                raise SystemExit(f'Staged {name} differs from {package}')
    entries = json.loads(packs)['packs'] + list(json.loads(videos).values())
    for item in entries:
        prefix = 'https://raw.githubusercontent.com/EstebanPdN/forge.store/'
        url = item['url']
        if not url.startswith(prefix):
            raise SystemExit(f'Unexpected resource location: {url}')
        ref, path = url[len(prefix):].split('/', 1)
        if ref == 'store-packs':
            ref = 'refs/remotes/origin/store-packs'
        elif not re.fullmatch('[0-9a-f]{40}', ref):
            raise SystemExit(f'Expected pinned media commit: {url}')
        data = subprocess.run(['git', 'show', f'{ref}:{path}'], cwd=ROOT, capture_output=True)
        if data.returncode or len(data.stdout) != item['bytes'] or hashlib.sha256(data.stdout).hexdigest() != item['sha256']:
            raise SystemExit(f'Resource unavailable or different: {url}. Fetch origin/store-packs and check its contents.')
    print(f'Checked {len(entries)} resources against the fetched Git objects')
verify_resources()
watched=sorted([* (ROOT/'3ds/source').rglob('*.c'),*(ROOT/'3ds/source').rglob('*.h'),*(ROOT/'3ds/source').rglob('*.inc'),ROOT/'3ds/build.sh',ROOT/'3ds/forge-store.rsf',ROOT/'3ds/tools/stage-romfs.py',ROOT/'3ds/tools/store_packs.py',ROOT/'3ds/tools/compact_textures.py',ROOT/'3ds/tools/media-manifest.py',ROOT/'3ds/tools/vorbis-encode.c',CATALOG])
oldest=min((source/n).stat().st_mtime for n in PACKAGES)
if any(p.stat().st_mtime>oldest for p in watched):raise SystemExit('Source changed after compilation; rebuild')
dest.mkdir(parents=True,exist_ok=True)
build_number=int(re.search(r'#define STORE_BUILD (\d+)',(ROOT/'3ds/source/store_version.h').read_text())[1])
display_version=re.search(r'#define STORE_VERSION "([^"]+)"',(ROOT/'3ds/source/store_version.h').read_text())[1]
manifest={'store_build':build_number,'version':display_version,'kind':'public build','debug_dumps':False,'dump_upload':False,'files':{},'source_sha256':{},'media_manifest_sha256':hashlib.sha256((ROOT/'3ds/romfs/media.json').read_bytes()).hexdigest()}
for name in PACKAGES:
    shutil.copy2(source/name,dest/name)
    data=(dest/name).read_bytes()
    manifest['files'][name]={'bytes':len(data),'sha256':hashlib.sha256(data).hexdigest()}
for p in watched:manifest['source_sha256'][p.relative_to(ROOT).as_posix()]=hashlib.sha256(p.read_bytes()).hexdigest()
(dest/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
(dest/'update.json').write_text(json.dumps({k:manifest[k] for k in ('store_build','version','files')},indent=2)+'\n')
(dest/'SHA256SUMS').write_text(''.join(f"{v['sha256']}  {k}\n" for k,v in manifest['files'].items()))
print('Packaged public CIA and 3DSX with source/media fingerprints')
