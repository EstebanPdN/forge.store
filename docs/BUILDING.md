# Building and testing

## Normal native build

The repository includes reviewed RomFS assets. Do **not** use `--pack` for an ordinary
build: that option replaces RomFS from intermediate rendering output and must only be used
as part of a complete asset regeneration.

Dependencies:

- devkitARM and libctru; Citro2D, Citro3D and tex3ds development support.
- 3DS portlibs: curl, mbedTLS, libarchive, Jansson, FreeType, PNG, JPEG, GIF, Theora,
  Tremor (`libvorbisidec`), Ogg, bzip2, LZMA, LZ4, Zstandard and zlib.
- On the build host, libvorbis (Homebrew `libvorbis`) to encode music and sounds.
- devkitPro tools: `3dsxtool`, `smdhtool`, `bannertool`, `makerom`.
- Python 3.10+, CMake, zsh and libdeflate (tested with 1.26) on the build host.

The verified local toolchain uses devkitARM GCC 16.1.0. libwebp 1.6.0 is pinned in
`3ds/vendor/` and compiled offline as a decoder-only static library by `build-webp.sh`.
The build handles paths containing spaces and uses the installed SDK; it does not upgrade it.

```sh
export DEVKITPRO="$HOME/devkitpro"   # or your installed SDK root
export DEVKITARM="$DEVKITPRO/devkitARM"
zsh 3ds/build.sh
```

Outputs: `3ds/build/forge-store.cia`, `.3dsx`, `.elf`, `.smdh`, a linker map and `manifest.json`.
Every build rechecks the media manifest. `stage-romfs.py` creates a disposable
`3ds/build/romfs` with my ports' banner bank, Ogg Vorbis sound and gzip-compressed fonts and
JSON, and writes every other asset into resource packs in `3ds/build/store-packs` (see
[Updates and cache](UPDATES-AND-CACHE.md#resource-packs)); the checked-in RomFS inputs remain
unchanged. Public builds use `FORGE_DEBUG=0` by default.
To reproduce a personal build, set `FORGE_PERSONAL_MANIFEST` to the path of its sealed
`FM01` file when invoking the same build command. Staging copies it to RomFS for both
the CIA and the 3DSX. Keep the personal manifest and resulting binaries under `.local/`.
Public builds include the versioned `forge-code-assets.fme` catalog. The code is entered on
the console. Keep both the personal manifest and the activation key out of public builds.
A personal FBI install QR can pass a fresh AES key through its URL fragment. On first launch
the store authenticates the manifest with that key and saves the activation on the SD card.
Keep the QR private and open the store before scanning another FBI download.
Personal builds update to the next public version.
For an offline edition that carries its own decryption key, also set `FORGE_DEFAULT_ACTIVATION` to the matching
FMK1 activation file. Both packages carry the activation and can open the personal catalog
on first launch with a fresh SD card. This build requires the matching embedded
activation before it will install any ports.
Changing compiler/debug flags invalidates cached objects. Do not share a changing executable
with an active emulator: the runner copies an immutable execution image before launch.

## Host validation

Create a local environment for image/font/decoder fixtures:

```sh
python3 -m venv 3ds/tools/.venv
3ds/tools/.venv/bin/pip install -r 3ds/tools/font-requirements.txt
```

The video harness also needs FFmpeg, a host C compiler, pthreads, libtheoradec, libogg and
libjpeg-turbo (on macOS: Homebrew packages `ffmpeg theora jpeg-turbo`). Installer/catalog
harnesses need host Jansson and libarchive. The Forge Mode host shim also needs OpenSSL
libcrypto; the production binary uses the existing mbedTLS portlib. Some host transport shims currently use macOS
CommonCrypto, so the full queue suite is macOS-specific.

```sh
python3 tools/check-repository.py
python3 3ds/tests/catalog-host.py
python3 3ds/tests/run-catalog-stars.py
python3 3ds/tests/run-catalog-sync.py
python3 3ds/tests/run-download-contracts.py
python3 3ds/tests/run-compact-textures.py
python3 3ds/tests/run-install-integrity.py
python3 3ds/tests/run-install-recovery.py
python3 3ds/tests/run-detect.py
python3 3ds/tests/run-rom-find.py
python3 3ds/tests/run-forge-mode.py
python3 3ds/tests/run-reader-image.py
python3 3ds/tests/run-store-network.py
python3 3ds/tests/run-reader-priority.py
python3 3ds/tests/run-audio-gain.py
python3 3ds/tests/run-music-stream.py
python3 3ds/tests/run-texture-stream.py
python3 3ds/tests/run-assets.py
python3 3ds/tests/run-media-queue.py
python3 3ds/tests/run-reader-cache-fs.py
python3 3ds/tests/run-update-icon.py
python3 3ds/tools/check-file-view.py
3ds/tools/.venv/bin/python -I 3ds/tools/check-media.py
3ds/tools/.venv/bin/python -I 3ds/tests/run-video-test.py --all
```

The video test compiles the actual production decoder against a host platform shim and
compares output with FFmpeg; it covers malformed files, seek, overload, pause, stop and
shutdown with address/undefined-behavior/thread sanitizers. Other `3ds/tools/check-*` tools
cover fonts, tabs, rich text, audio evidence and Universal conversion; read their CLI help.

## Emulator and hardware

```sh
FORGE_DEBUG=1 zsh 3ds/build.sh
3ds/tools/.venv/bin/python -I 3ds/tools/azahar_run.py \
  --name smoke --seconds 40 --input '240:kA;400:shome;450:q'
```

Set `FORGE_AZAHAR` to your Azahar executable if it is not at the runner's macOS default.
Use `--new3ds` for the New model, and `--seed-media` only for an explicitly labeled cached
playback test. A real first-download test must start without a seeded cache. The runner
creates an isolated SD/profile; it never runs against your SD card. It may copy the locally
available DSP firmware into that isolated profile, but that firmware is never published.

SELECT dumps in debug builds contain private memory. Keep them local. An upload endpoint
is opt-in via `FORGE_DUMP_URL`; the distributed build must leave it unset.

## Asset regeneration

The native HOME Menu model, resource budgets and checks are documented in
[HOME banner](HOME-BANNER.md). Ordinary builds use the checked-in CGFX/WAV.

- Exact Inter fonts: `3ds/tools/render-fonts.py`, `render-fonts.mjs` and `FONTS-V2.md`.
- Home icons: `render-home-icons.py`; Universal: `pack-universal-art.py`.
- Native previews: `pack-video.py` → review output → `check-media.py`; see [Media](MEDIA.md).
- Browser-based art/audio renderers are offline authoring utilities, not build dependencies.
  The generated RomFS is the normal build input. In Code Atlas, use its preview tools for
  browser inspection and do not replace them with standalone automation.
- `tools/prepare-assets.sh` is a legacy local import helper; it requires my other local source
  projects and is not needed to build or run this repository.

Before publishing a build, return to `FORGE_DEBUG=0`, rebuild, run repository checks and use
`tools/package-build.py` to copy exactly the reviewed binaries and hashes into `builds/3ds/`.
Fetch the current store-packs branch before packaging. Packaging checks the embedded manifests against the fetched Git objects. Publish any new resource packs first with `python3 3ds/tools/store_packs.py publish` after explicit authorization (only new resource packs and verified videos are added to the `store-packs` branch) and check them with `store_packs.py verify`.
Increase `STORE_BUILD` and set `STORE_VERSION` in `3ds/source/store_version.h` for each published update. Packaging
also writes the compact `update.json` used by the automatic startup check. Publish it together
with both binaries and the full manifest; see [Updates and cache](UPDATES-AND-CACHE.md).
