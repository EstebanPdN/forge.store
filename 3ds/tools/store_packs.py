#!/usr/bin/env python3
"""Store resource packs: what stays in the CIA and what the store downloads afterwards.

The checked-in 3ds/romfs stays the single source of truth. This module decides which
files ship in RomFS (the interface, fonts, sounds, icons and my ports' banners) and
groups everything else into immutable packs, in the order the store downloads them:

  1. banners of the other curated apps (seen on Home),
  2. galleries, video posters and install art per app (my ports first),
  3. Universal-DB banners (most-starred first; Universal-DB is optional),
  4. bundled GitHub pages, then their images.

Videos keep their own manifest and come last. A pack is the plain concatenation of its
files; its name carries the first 12 hex digits of its SHA-256, so unchanged content keeps
its name and is never downloaded twice. Packs are published on the `store-packs` branch.

  python3 3ds/tools/store_packs.py build     # write 3ds/build/store-packs and the manifest
  python3 3ds/tools/store_packs.py publish   # add new packs to origin/store-packs
  python3 3ds/tools/store_packs.py verify    # check every URL serves the exact bytes
"""
from pathlib import Path
import gzip, hashlib, importlib.util, json, re, subprocess, sys, urllib.request, zlib
spec = importlib.util.spec_from_file_location('compact_textures', Path(__file__).with_name('compact_textures.py'))
textures = importlib.util.module_from_spec(spec)
spec.loader.exec_module(textures)

ROOT = Path(__file__).resolve().parents[2]
ROMFS = ROOT / '3ds/romfs'
OUT = ROOT / '3ds/build/store-packs'
REPO = 'EstebanPdN/forge.store'
BRANCH = 'store-packs'
BASE_URL = f'https://raw.githubusercontent.com/{REPO}/{BRANCH}/'
TARGET = 512 * 1024
LOCK = ROOT / 'assets/store-resources/pack-index.json'
# Frozen groups let a single changed file take its own download. The others
# still point at their verified byte ranges in the last published packs.
DEFAULT_OUT = OUT
# RomFS folders that move entirely into packs (banner/ is split: my ports stay inside).
MOVED = ('gfx/universal', 'gfx/shots', 'gfx/install', 'video', 'reader-art', 'reader-data')


def catalog_apps():
    return json.loads((ROMFS / 'catalog.json').read_text())['apps']


def my_ports():
    """My ports keep their banners in the CIA: the ones with an assets/ports folder."""
    return {p.name for p in (ROOT / 'assets/ports').iterdir() if p.is_dir()}


def core_banner_files():
    mine = my_ports()
    return [p for app in catalog_apps() if app['id'] in mine
            for layer in ('bg', 'fg') if (p := ROMFS / 'gfx/banner' / f"{app['id']}-{layer}.ftx").exists()]


def _chunks(prefix, files):
    packs, current, size = [], [], 0
    for f in files:
        if current and size + f.stat().st_size > TARGET:
            packs.append(current)
            current, size = [], 0
        current.append(f)
        size += f.stat().st_size
    if current:
        # A small remainder joins the previous pack instead of becoming its own download.
        if packs and size < TARGET // 4:
            packs[-1] += current
        else:
            packs.append(current)
    return [(f'{prefix}-{i + 1}', group) for i, group in enumerate(packs)]


def plan():
    """[(pack id, [absolute paths])] in download order."""
    apps = catalog_apps()
    mine = my_ports()
    order = sorted(range(len(apps)), key=lambda i: (apps[i]['id'] not in mine, i))
    packs = []
    banners = [ROMFS / 'gfx/banner' / f"{apps[i]['id']}-{layer}.ftx" for i in order if apps[i]['id'] not in mine
               for layer in ('bg', 'fg')]
    packs += _chunks('banners', [p for p in banners if p.exists()])
    for i in order:
        app = apps[i]['id']
        files = sorted((ROMFS / 'gfx/shots').glob(f'{app}-*.ftx'))
        files += [p for p in (ROMFS / 'video' / f'{app}-posters.ftx', ROMFS / 'video' / f'{app}-bottom-posters.ftx',
                              ROMFS / 'gfx/install' / f'{app}.ftx') if p.exists()]
        if files:
            packs.append((f'app-{app}', files))
    universal = json.loads((ROMFS / 'universal.json').read_text())['apps']
    ranked = sorted(universal, key=lambda a: (not a.get('featured'), -(a.get('stars') or 0)))
    seen = set()
    udb = []
    for a in ranked:
        p = ROMFS / 'gfx/universal' / f"{a['id']}.ftx"
        if p.exists() and p not in seen:
            udb.append(p)
            seen.add(p)
    udb += [p for p in sorted((ROMFS / 'gfx/universal').glob('*.ftx')) if p not in seen]
    packs += _chunks('udb-banners', udb)
    packs += _chunks('github-pages', sorted((ROMFS / 'reader-data').iterdir()))
    packs += _chunks('github-images', sorted((ROMFS / 'reader-art').glob('*.rimg')))
    # Nothing may be lost between the CIA and the packs.
    packed = [p for _, files in packs for p in files]
    moved = {p for folder in MOVED for p in (ROMFS / folder).rglob('*') if p.is_file() and p.name != '.DS_Store'}
    # Banners of apps no longer in the catalog were never shipped (the bank skipped them too).
    moved |= {p for app in apps for layer in ('bg', 'fg')
              if (p := ROMFS / 'gfx/banner' / f"{app['id']}-{layer}.ftx").exists()} - set(core_banner_files())
    if len(packed) != len(set(packed)) or set(packed) != moved:
        missing = sorted(str(p.relative_to(ROMFS)) for p in moved - set(packed))
        raise SystemExit(f'Pack plan disagrees with RomFS (unpacked: {missing[:5]})')
    return packs


def packed_bytes(path):
    raw = path.read_bytes()
    if path.parent.name in ('reader-data', 'reader-core') and raw[:4] == b'FGH2':
        data = zlib.compress(raw[20:], 9)
        if len(data) < len(raw)-20:
            return b'FGZ2' + raw[4:20] + data
    return textures.compact(path, raw)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def store_blob(name, data):
    dest = OUT / name
    if not dest.exists() or dest.read_bytes() != data:
        tmp = dest.with_suffix('.tmp')
        tmp.write_bytes(data)
        tmp.replace(dest)


def reuse_bytes(group, blobs):
    # A clean checkout can rebuild a complete group offline. A partially
    # superseded group also needs its original immutable bytes.
    name = group['file']
    for folder in (OUT, DEFAULT_OUT):
        path = folder / name
        if path.is_file():
            data = path.read_bytes()
            if digest(data) == group['sha256']:
                return data
    data = b''.join(blobs.get(k, b'') for k, _, _ in group['files'])
    if digest(data) != group['sha256']:
        try:
            data = git('show', 'refs/remotes/origin/' + BRANCH + ':' + name)
        except subprocess.CalledProcessError:
            raise SystemExit(f'Need the original {name}. Fetch origin/store-packs before rebuilding.')
    if digest(data) != group['sha256']:
        raise ValueError(f'Bad frozen pack: {name}')
    return data


def assemble(blobs, previous):
    """Return only reachable byte ranges. Published pack files stay immutable."""
    packs, used, seen = [], set(), set()
    def add(group, data):
        name = group['file']
        if name != group['id'] + '-' + digest(data)[:12] + '.fpk' or Path(name).name != name:
            raise ValueError('Unexpected pack name: ' + name)
        if (group['url'] != BASE_URL + name or group['bytes'] != len(data) or
                group['sha256'] != digest(data)):
            raise ValueError('Inconsistent pack metadata')
        if group['id'] in used or len(group['id']) > 48:
            raise ValueError('Duplicate or long pack id')
        used.add(group['id'])
        for rel, off, size in group['files']:
            if rel in seen or data[off:off+size] != blobs[rel]:
                raise ValueError('Bad pack mapping: '+rel)
            seen.add(rel)
        store_blob(name, data)
        packs.append(group)

    for old in previous.get('packs', []):
        refs = [ref for ref in old['files'] if ref[0] in blobs and
                previous['hashes'][ref[0]] == digest(blobs[ref[0]])]
        if not refs: continue
        data = reuse_bytes(old, blobs)
        add(dict(old, files=refs), data)

    def flush(bucket, rows):
        if not rows: return
        data, refs = bytearray(), []
        for rel in rows:
            blob = blobs[rel]
            refs.append([rel, len(data), len(blob)])
            data.extend(blob)
        sha = digest(data)
        pack_id = bucket + '-' + sha[12:20]
        name = pack_id + '-' + sha[:12] + '.fpk'
        item = dict(id=pack_id, file=name, url=BASE_URL+name, sha256=sha, bytes=len(data), files=refs)
        if bucket == 'udb': item['onDemand'] = True
        add(item, data)

    # Keep the optional catalog separate. An open gallery should not wait
    # for unrelated banners, nor should reordering a title fan out updates.
    buckets = {}
    for rel in blobs:
        if rel in seen: continue
        bucket = ('udb' if rel.startswith('gfx/universal/') else
                  'pages' if rel.startswith('reader-data/') else
                  'images' if rel.startswith('reader-art/') else
                  'banners' if rel.startswith('gfx/banner/') else 'gallery')
        buckets.setdefault(bucket, []).append(rel)
    for bucket, paths in buckets.items():
        rows, total = [], 0
        for rel in paths:
            if rows and total + len(blobs[rel]) > TARGET:
                flush(bucket, rows)
                rows, total = [], 0
            rows.append(rel)
            total += len(blobs[rel])
        flush(bucket, rows)
    if seen != set(blobs): raise ValueError('Incomplete asset plan')
    if len(packs)>96:
        raise ValueError('Pack limit reached. Review a consolidated baseline before packaging.')
    return {'format':1, 'packs':packs}


def build(*, stage=None):
    OUT.mkdir(parents=True, exist_ok=True)
    blobs = {}
    for pack_id, files in plan():
        for f in files:
            rel = f.relative_to(ROMFS)
            if pack_id == 'app-dusklight':
                if stage is not None:
                    dest = stage / rel
                    dest.parent.mkdir(parents=True, exist_ok=True)
                    dest.write_bytes(packed_bytes(f))
                continue
            blobs[rel.as_posix()] = packed_bytes(f)
    before = json.loads(LOCK.read_text()) if LOCK.is_file() else {}
    manifest = assemble(blobs, before)
    # Always leave the tracked lock alone on ordinary builds. Publishing or
    # explicitly accepting a checked baseline advances it to this generation.
    candidate = dict(manifest, hashes={k:digest(v) for k,v in blobs.items()})
    (OUT/'pack-index.json').write_text(json.dumps(candidate, ensure_ascii=False, separators=(',',':'))+'\n')
    (OUT/'manifest.json').write_text(json.dumps(manifest, indent=1)+'\n')
    return manifest


def freeze():
    LOCK.write_bytes((OUT/'pack-index.json').read_bytes())


def manifest_bytes(manifest):
    """The compact, gzip-compressed copy that goes into RomFS (byte-identical every build)."""
    return gzip.compress(json.dumps(manifest, separators=(',', ':')).encode(), compresslevel=9, mtime=0)


def git(*args, input=None, env=None):
    return subprocess.run(['git', *args], cwd=ROOT, input=input, env=env, check=True,
                          capture_output=True).stdout


def payloads(manifest):
    """Only reviewed public packs and hash-named FVD2 files. Never stage a directory."""
    out = {}
    for pack in manifest['packs']:
        name = pack['file']
        if not re.fullmatch(r'[a-z0-9-]+-[a-f0-9]{12}\.fpk', name) or pack['url'] != BASE_URL + name:
            raise ValueError('Unexpected pack destination')
        if any(not rel.startswith(('gfx/', 'video/', 'reader-data/', 'reader-art/'))
               or '..' in rel or rel.startswith('/') for rel, _, _ in pack['files']):
            raise ValueError('Unreviewed file in public pack')
        out[name] = (OUT / name, pack)
    media = ROOT / 'assets/store-resources'
    for key, entry in json.loads((ROMFS / 'media.json').read_text()).items():
        if not entry['url'].startswith(BASE_URL): continue  # existing immutable clip
        source = key.replace('/', '-')
        name = source + '-' + entry['sha256'][:16] + '.fvid'
        if not re.fullmatch(r'[a-z0-9-]+-[a-f0-9]{16}\.fvid', name) or entry['url'] != BASE_URL + name:
            raise ValueError('Unexpected video destination')
        out[name] = (media / (source + '.fvid'), entry)
    for name, (source, meta) in out.items():
        data = source.read_bytes()
        if source.is_symlink() or len(data) != meta['bytes'] or digest(data) != meta['sha256']:
            raise ValueError(f'Public asset changed: {name}')
        if name.endswith('.fvid') and data[:4] != b'FVD2':
            raise ValueError(f'Invalid public video: {name}')
    return out


def publish(dry_run=False):
    """Append only the audited immutable objects, never source, credentials or builds."""
    manifest = build()
    resources = payloads(manifest)
    git('fetch', 'origin', f'{BRANCH}:refs/remotes/origin/{BRANCH}')
    parent = git('rev-parse', '--verify', f'refs/remotes/origin/{BRANCH}').decode().strip()
    entries = git('ls-tree', parent).decode().splitlines()
    existing = {line.split('\t', 1)[1]:line.split('\t', 1)[0].split()[-1] for line in entries}
    added = []
    for name, (path, item) in resources.items():
        blob = git('hash-object', '-w', '--no-filters', str(path)).decode().strip()
        if name in existing:
            if existing[name] != blob: raise ValueError(f'Immutable path collision: {name}')
            continue
        entries.append(f"100644 blob {blob}\t{name}")
        added.append(name)
        print(f"ADD {name} {item['bytes']}")
    tree = git('mktree', input=('\n'.join(sorted(entries)) + '\n').encode()).decode().strip()
    changes = git('diff', '--name-status', parent, tree).decode().splitlines()
    if set(changes) != {'A\t' + name for name in added}:
        raise ValueError('Resource tree changed unexpectedly')
    print(f'{len(added)} additions, {len(resources)} verified assets, parent {parent[:12]}, tree {tree}')
    if dry_run: return
    if added:
        message = f'Add {len(added)} immutable store resources'
        commit = git('commit-tree', tree, '-p', parent, '-m', message).decode().strip()
        subprocess.run(['git', 'push', 'origin', f'{commit}:refs/heads/{BRANCH}'], cwd=ROOT, check=True)
        git('fetch', 'origin', f'{BRANCH}:refs/remotes/origin/{BRANCH}')
        git('merge-base', '--is-ancestor', commit, f'refs/remotes/origin/{BRANCH}')
    freeze()


def verify():
    """Downloads every pack from its public URL and checks its size and SHA-256."""
    manifest = json.loads((OUT / 'manifest.json').read_text())
    entries = payloads(manifest)
    for _, p in entries.values():
        request = urllib.request.Request(p['url'], headers={'User-Agent': 'forge.store-pack-check'})
        with urllib.request.urlopen(request, timeout=60) as response:
            data = response.read()
        if len(data) != p['bytes'] or hashlib.sha256(data).hexdigest() != p['sha256']:
            raise SystemExit(f"{p['file']}: published bytes differ")
    print(f"PASS: {len(manifest['packs'])} packs served with matching size and SHA-256")


if __name__ == '__main__':
    command = sys.argv[1] if len(sys.argv) > 1 else 'build'
    if command == 'build':
        m = build()
        total = sum(p['bytes'] for p in m['packs'])
        print(f"{len(m['packs'])} packs, {total} bytes, {sum(len(p['files']) for p in m['packs'])} files")
    elif command in ('publish', 'preview'):
        publish(dry_run=command == 'preview')
    elif command == 'verify':
        verify()
    else:
        raise SystemExit(__doc__)
