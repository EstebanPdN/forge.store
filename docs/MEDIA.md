# Store resources

The native store opens with its interface, icons, fonts, sounds, my ports’ banners and the Twilight gallery in RomFS. Other artwork, GitHub pages and short gameplay clips arrive in the background. **Downloads** shows one combined progress bar. Game installations take priority.

## What downloads

| Selection | Files fetched on an empty SD | Payload |
| --- | ---: | ---: |
| Default catalog and five gameplay clips | 37 packs + 5 clips | 20,640,328 bytes |
| Enable Universal-DB | 18 more artwork packs | 8,859,969 bytes |
| Select all eight trailers and announcements | 8 individual videos | 21,627,076 bytes |
| Everything | 68 | 51,127,373 bytes |

Sizes refer to build 2026122505, excluding the application, SD cluster rounding, protocol headers, retries and unrelated dynamic requests. A second pass over a fully verified cache requested zero resource bytes in the host test. The first upgrade from the old pack layout needs the new compressed packs once.

In **Screens**, the button shows the cost before fetching a trailer. Playback starts after verification if the same trailer is still selected. Switching screens lets the download finish without opening the player. Clearing videos removes those cached files. Artwork and other verified packs remain available.

| Game | Video selection |
| --- | --- |
| A Link to the Past | v4.0 trailer, Light World clip, Japanese v4.1 announcement |
| Mario Kart 64 | v2.0 trailer and Luigi Raceway clip |
| Starwing | v2.0 trailer and Corneria clip |
| Super Mario 64 DS | v1 launch video |
| Twilight Princess 3D | v1.0 trailer, v1.1 performance announcement and the earlier Beta 03 teaser |
| The Minish Cap | Minish Woods clip |
| Legend of Doom | Forest clip |

## Incremental updates

`3ds/tools/store_packs.py` groups new objects in batches targeting 512 KiB. It keeps Universal-DB art separate. `assets/store-resources/pack-index.json` records the accepted pack names, file hashes and byte ranges. A changed file gets a new range in a new pack. Unchanged files stay in their immutable packs. Reordering the catalog does not change the pack assignments. Each video has its own hash, URL and SD filename.

A fresh installation can still fetch superseded bytes inside a shared historical pack. Once none of its members are referenced the entire pack drops out of the manifest. The client removes obsolete store packs only after loading a valid manifest. The current registry accepts 96 packs and 128 total entries. Packaging fails if the pack budget is exceeded. Review consolidation before that limit, as consolidating a group requires that group to be downloaded again.

The worker verifies cached files in the background. Downloads write to `.part` and publish only after a size and SHA-256 check. A matching partial transfer requests the remaining range. An ignored or invalid range and a resumed digest failure trigger a bounded restart. If GitHub replies 503, retries back off and let other entries run. The player cannot open a partial file.

## Formats

The FVD2 video stream uses Theora 4:2:0 at 20 fps, 400 × 240 on top and optionally 320 × 240 below. A 60 FPS label describes the game. Trailers retain their original audio in mono IMA ADPCM at 16 or 24 kHz. The top of `3ds/tools/pack-video.py` documents the file layout. Frame records carry seekable audio state and reuse duplicate pictures. The native decoder publishes bounded queues to the renderer and DSP.

FTX1 and RIM1 use zlib-compatible compression. The build retains the original dimensions and trials a limited green-channel rounding only for large, opaque, single-image RGB565 sheets. It keeps the change only when it saves at least 5% over the lossless trial and passes the quality bound. Text, alpha textures and RIM1 pixels stay lossless. FGZ2 compresses individual prepared GitHub responses, retaining the uncompressed length, timestamp and CRC. The same loader still reads FGH2.

## Preparing a change

1. Use the native catalog and its identical RomFS copy. For a trailer, add the localized title and poster to its game. Keep master files outside the repository. An optional local JSON map for `pack-video.py --sources` maps `game/video` keys to source paths. Use `--only game-video` for one encode. Without a master, native-only entries reuse their verified FVD2 file. Inspect the new encode before replacing a reviewed file.
2. Update the matching file record in `report.json` and its hash-named entry in `hosting.json`. Run `python 3ds/tools/media-manifest.py` and `python 3ds/tools/pack-video-posters.py --check`. Regenerate changed posters without the check flag when necessary.
3. Run `python 3ds/tools/check-media.py`, `python 3ds/tests/run-video-test.py --all`, `python 3ds/tests/run-compact-textures.py`, `python 3ds/tests/run-assets.py` and `python 3ds/tests/run-media-queue.py`.
4. Fetch `origin/store-packs` and run `python 3ds/tools/store_packs.py preview`. Check the proposed additions. The command only prepares local Git objects. When authorized, `python 3ds/tools/store_packs.py publish` appends the verified packs and videos, checks the remote commit and advances the local index. Commit that index with the corresponding local source changes. Never overwrite or remove a previously published object.
5. Verify the resource URLs, build with `zsh 3ds/build.sh` and run `python tools/package-build.py` for the reviewed public binaries. It checks both embedded manifests against the fetched Git objects. Publishing the app is a separate action.
