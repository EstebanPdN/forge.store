# Store updates and GitHub cache

## Store updates

The store opens at once. It checks for its own updates in the background on every launch;
nothing waits for the answer. It is separate from game releases and the Store resources package.

Both launchers check GitHub’s latest stable release and select the versioned CIA or
3DSX for that exact tag. When the GitHub API gives no usable answer (rate limit, timeout, no
connection), the store reads the compact update manifest attached to the latest release. A
release the API does describe but that is not valid (pre-release, malformed tag) is final.

- When a new version is available, choose **Update** (A) to continue or **Exit** (B) to close the store.
- **Settings → Check for updates** (the last option) runs the same check by hand and reports
  that the store is current, that it could not check, or shows the notice.
- Metadata is limited to 16 KiB. Each request has 20 seconds to connect and 30 in total; the
  check tries three times, ten seconds apart. Until 1.6 it had 2.5 and 4.5 seconds and gave
  up after five, which a slow connection or an Old 3DS could not meet: the update was never offered.
- The personal edition follows the same public update feed. Updating replaces it with the public build.
- Release tags use numeric versions compatible with the CIA title-version format.
  Both the asset size and SHA-256 are checked.
- Updates require a newer version. The touch screen shows the version from the release.
  No binary request, staging file or installation starts before **Update**. This decision has
  no timeout; HOME/exit can cancel the waiting worker. Once accepted, the update screen shows the
  download and installation. A failure closes the store.
- After confirmation, the complete file is staged on SD, flushed,
  and checked against its declared size and hash before installation. Failed downloads leave
  the installed version intact. The next launch checks again.
- CIA updates require both the staged CIA and the running title to match the store's fixed
  title ID, `000400000F0F5E00`. The staged CIA version must match the release tag. Installation uses AM's overwrite transaction and finalizes only
  after every byte was written. It never deletes the installed title to make room.
- 3DSX updates require the actual `sdmc:/.../*.3dsx` launch path. The old executable is retained
  beside it as `*.forge-previous.3dsx`. A failed replacement attempts to restore it. FAT rename
  is not a power-loss-atomic overwrite; the backup can be opened from Homebrew Launcher if the
  replacement was interrupted. Restart uses the available HBL handoff and depends on the loader.

The startup screen uses the same background renderer, typography and sounds as the rest of
the interface. A single native pixel icon family rotates while checking, morphs into a check
when current or into a download arrow when an update is available. The arrow moves during
download/installation and becomes the same check when finished. Its three-pixel strokes use
binary coverage and integer LCD coordinates, without filtered textures. Compact confirmation
buttons share their drawing and touch bounds. The store logo appears only in the following
introduction. Download/install progress appears
before a black fade and restart. HOME/sleep
pauses worker callbacks; final shutdown cancels work and observes the shared join deadline.
Production-source host tests cover failure paths with AM services mocked. Actual self-update,
restart and interrupted-write recovery still require physical-console qualification.

## Publishing another build

1. Increase `STORE_BUILD` and set `STORE_VERSION` in `3ds/source/store_version.h`; never reuse or
   decrease a published build value.
2. Build with `FORGE_DEBUG=0 zsh 3ds/build.sh` and complete the applicable checks.
3. Run `python3 tools/package-build.py`. It copies CIA/3DSX and generates `SHA256SUMS`, the full
   source fingerprint manifest and the compact `update.json` from those exact files.
4. Attach `update.json` to the GitHub release alongside the versioned CIA and 3DSX.
   Publish generated metadata and binaries with the matching source. Repository checks
   reject disagreement between the compact update record and the full build manifest.
5. Run `python3 tools/public_build.py /path/to/release` on the versioned files
   before publishing and again on a fresh download. It compares both installers,
   `SHA256SUMS.txt` and `update.json` with the reviewed build in this checkout.
6. Verify the anonymous download URLs and the startup check against the published record.

Old builds that predate this updater need one manual CIA/3DSX installation to gain it.

## Resource packs

The [delivery and encoding guide](MEDIA.md) describes the pack index and publishing checks.
A single worker reads cached packs first, verifying size and SHA-256 on the SD before
making each one available to the renderer. Visible artwork gets priority. Unrequested
trailers and optional Universal-DB artwork stay out of the automatic byte count.

The worker verifies a completed `.part` before promotion and can resume a partial file
under the same hash. A wrong range or checksum on a resumed file triggers a clean
restart. Missing or invalid pack manifests disable pruning. Clearing the video cache
keeps the artwork and pauses automatic video downloads until retry or the next launch.

## Catalog synchronization

Three layers keep the catalog on the releases each repository publishes, with no manual step:

1. **Repository.** The `Sync catalog releases` GitHub Action (`.github/workflows/sync-catalog.yml`)
   runs every 30 minutes, on demand and on a `port-released` repository dispatch. It runs
   `tools/sync-releases.py`, which follows every listed repository, and commits
   `catalog/forge-store.json` with its bundled copy when something changed.
2. **Store, from the repository.** `catalog_remote.c` reads that file from
   raw.githubusercontent.com (no API rate limit) on launch and every 30 minutes. It keeps the
   last copy on the SD card for offline launches and adopts newer releases and install plans
   for the apps the store ships. Art and text stay bundled.
3. **Store, from each repository.** `catalog_sync.c` cycles through the repositories' release
   lists every 30 minutes; GitHub answers unchanged lists with 304. A rate limit pauses it for
   ten minutes instead of stopping it. Opening a game page also requests a priority
   check with a one-second cache lifetime. The background cycle uses five minutes.
   Release timestamps arbitrate same-day updates. A new installation folder is
   committed together with its validated requirements, plan and matching assets.
   A complete release list with a valid stable version can withdraw a missing beta.
   A stale or truncated response cannot establish a withdrawal.

Home and the port details show the website’s **All files** total for the ten public
ports that have a `downloadCount` in the catalog. The total includes uploaded assets
from public releases and prereleases, including QR images and extras. It counts file
downloads, not unique players. The MB badge is the separate install size.

Run `python3 tools/sync-releases.py --downloads-only` before a build to refresh
the offline snapshot. With Wi-Fi the store updates each total during release checks
and on opening a port. Only the first page can update release selection. Later pages
contribute counts only. Incomplete reads, duplicate pages and API failures leave the
last complete number in place. On a cold offline launch the bundled snapshot applies.

The catalog includes a GitHub star count for each curated repository. The Action
updates the bundled counts, including pinned ports and projects without releases.
Run `python3 tools/sync-releases.py --stars-only` for a snapshot without changing release data.
A renamed repository can use `starsRepo` for its current GitHub name while its original
URL still identifies the bundled README.

On launch the store reads its last counts from the SD card. After refreshing releases
it queries GitHub directly in batches of up to nine repositories. This runs again every
30 minutes while the store is open. The worker waits for active installs before starting
a pass. Only matches by full repository name can replace a count. Missing results and
network errors leave the previous values intact. Zero is a valid count. The cache belongs
to the current store build so an older snapshot cannot override a new installation.
Universal-DB entries use their own catalog refresh.

The Action also keeps what the store needs to recognize apps installed without it: each
release's CIA title and version (read from the first bytes of its CIA), the Universal-DB entry
of the same repository (title IDs, installed files and the name Universal-Updater records it
under) and, for 3DSX packages, the `.3dsx` paths inside their zip. A pinned release that its
author keeps replacing under the same tag (`rolling`) is followed by file name without its
build id, with the new hashes.

Development percentages come from the Progress page of my website
(https://estebanpdn.github.io/). Apps name their card with `progressCard` (for example
`port-worms`); the store reads the page once per launch with `site_progress.h`, and the
Action copies the same values into the catalog for offline launches.

The newest release is stable; the newest pre-release is experimental only when it is newer
than stable. Neither layer moves a channel back to an older date. Installed apps update
through the normal status (`Update to …`), and every installed app also offers **Update** to
switch between stable and experimental. A failed download asks GitHub again for that app,
then retries after a 10-second countdown, up to five times.

## Checking game data before launch

Both **Open** buttons wait for new SD checks, including alternate filenames the port accepts.
If a required file is missing, the store shows its path. Forge Mode can restore matching
downloads from its authenticated catalog, including a bundle that contains the missing file.
A retry repeats only the selected data steps. A successful repair leaves the title and
installed record alone. Its recovery marker is `data-finished` in the transaction folder.
A restart before that marker rolls back the repair. A restart after it finishes cleanup.

## Interrupted installations

Every installation stages its files in `sdmc:/3ds/forge-store/install-transaction/`. Before
it changes a live file it writes `recovery.json` (format 2): each path with its staged and
backup names, what will be published or removed, the CIA title with its old and new
versions, and a transaction id. Folders it creates are listed in `dirs.txt`;
`cia-started` and `cia-finished` mark the AM installation. The installed record carries the
same transaction id and is the commit point.

A power cut, a crash or closing the store can leave that folder behind. `tx_recover()` settles
it at launch and before the next installation, from the SD alone:

- **Committed** (the record has the transaction id; for an uninstallation, the record is gone):
  backups are removed and the installation is complete.
- **Not committed:** published files are removed, backups go back to their paths, created
  folders are removed when empty and a new CIA title is deleted again.
- **AM committed an update:** since 1.4.2 no package is kept to return to, so the update is
  completed instead: the remaining staged files take their places.
- **No readable inventory:** nothing was published yet, so the staged files are deleted.
- Anything that cannot be settled safely (backups without an inventory, paths outside the
  rules) is moved to `install-transaction-kept-N` and never deleted.

Undoing is the exact inverse of publishing: a new file goes back to its staged name before the
previous one returns, and staged files are deleted only after the inventory. The SD therefore
reads the same way at every step, and an installation that fails in the middle of a session,
even when its own cleanup fails too, is settled by the next installation without restarting.
Recovery is silent. `3ds/tests/run-install-recovery.py` cuts the power before every SD and AM
mutation of real installations, updates and uninstallations (also with the record commit or AM
failing, so the cut lands inside the rollback), then cuts it again at every mutation of the
recovery itself. Both streamed and extracted CIA updates publish the staged files before
the final AM commit. The host assertions require a matching title and data after recovery.
A physical interruption between two different builds sharing a title version still
needs hardware testing.

## Installing and uninstalling CIAs (since 1.4.2)

As FBI's "Install from URL" does, a CIA downloads straight into AM: each 256 KB block is
written to the `AM_StartCiaInstall` handle as it arrives, with no temporary file, no kept
copy and no second read. The title ID comes from the CIA header (FBI's `cia_get_title_id`);
the catalog's SHA-256 is computed on the way. The store verifies the download and places
the game's files on the SD card before `AM_FinishCiaInstall` makes the streamed CIA visible.
The installed record keeps the digest under `title:<id>`. Before skipping a CIA,
the installer checks the console's installed version against the expected version. Plans run the game's folders first, then its data files, then the CIA.
Progress is the bytes downloaded over the bytes to download.

Uninstalling deletes the title and its ticket (`AM_DeleteTitle`, `AM_DeleteTicket`, as in
FBI's `deletetitle.c`). "Uninstall and delete files" also removes the files the store
recorded, the port's personal data and its catalog folder, never `/3ds` or the store's own
folder.

## Apps installed without forge.store

`detect.c` scans once Home is ready, after every installation and after catalog changes:
AM's SD title list, the files each app is known by (`detect.files`, then every `.3dsx` its
own 3DSX plan writes; `%3DSX%/x.3dsx` is also looked for in `/3ds/x/`), and
`sdmc:/3ds/Universal-Updater/MetaData.json`. An app found this way shows **Installed** and
can be opened and updated, but not uninstalled here (forge.store has no inventory of it).
It shows **Update** when Universal-Updater installed an older entry (its own rule, compared
at the precision both dates have) or when the installed CIA's title version is below the one
the current release ships. The devkitPro template ID `0xFF3FF` never identifies an app.

Updating a CIA installed some other way has no original package to go back to. AM only
replaces the title once the new package is verified; from then on the update is completed
instead of undone. Such a replacement is allowed only for a title the app's catalog entry
or an earlier installation names.

## Persistent GitHub responses

`http_cache.c` stores bounded response bodies under `sdmc:/3ds/forge-store/http-v1/`, keyed by
SHA-256 of URL and Accept header. Bodies use the existing CRC-checked cache format. Metadata
retains ETag, Last-Modified and the last successful validation time; a shared lock protects
publication and invalidation across workers. Readers open complete files without waiting behind
cache pruning; FAT replacement preserves the prior file until promotion succeeds.

The store also prepares 168 public metadata, README, release and commit responses for
the curated repositories and profile (a resource pack). Foreground reads use CRC-verified SD data or
the prepared response immediately; a failed refresh falls back to the last usable copy.
The background pass revalidates metadata, while catalog synchronization owns release refreshes
and keeps pinned multi-file packages on their reviewed version.

My repository README pages always use the prepared snapshot, ignoring SD copies and background refreshes, once its pack is installed. They change only with a store update. Their prepared artwork is included locally; missing raw images from my repositories fail immediately instead of waiting for the network. Other foreground pages use available local data immediately, regardless of age.
Background metadata freshness is six hours, commits one day, and READMEs/images seven days.
Bundled timestamps can satisfy ordinary page reads. Release lists need an SD validation timestamp. Background validation uses
`If-None-Match` or `If-Modified-Since`; a 304 updates freshness without replacing the body.
Only successful, bounded responses are published, and API JSON must parse. A failed image
decode invalidates that cached payload. A usable prior response remains available during
network errors.

Uncached foreground reader requests have a six-second deadline; the page has an independent
eight-second ceiling so a stuck resolver cannot leave its spinner running indefinitely.

Transient connection/reset/partial-transfer errors and HTTP 502/503/504 receive one bounded
retry. Each attempt has a four-second connection timeout and a twelve-second total timeout.
The cache is capped at 192 payload files; GitHub JSON is limited to 1 MiB and each image to
2 MiB. This is a file-count cap, not a small fixed SD byte budget.

## Prefetch and rendering priority

After the startup update gate, during the introduction, `github_prefetch.c` makes one background pass per launch over the public
profile and six rotating curated repositories, including community apps, emulators,
utilities and forge.store. The rotation cursor uses the same CRC-checked, FAT-safe save path
as cached responses. The bundled baseline covers all of them; Universal-DB stays separate. It validates metadata, READMEs, commit
summaries, avatars and every image emitted by the bounded README parser, for both themes. Repeated image URLs
are deduplicated using 32-byte hashes (up to 512 per launch), saving 496 KiB compared
with retaining full URL buffers. Background metadata freshness is six hours and
image freshness seven days. This pass allocates no GPU textures and never needs an account or token.

Prefetch yields while the GitHub reader, installer, video player or Forge Mode derivation is active. Foreground
GitHub metadata uses at most two concurrent request slots; visible image decoding remains
single-worker. The avatar and first visible document images are prioritized over a large image
farther down. Downloads from the resource package pause while GitHub is foreground.

Decoded images have a 1 MiB GPU budget. Leaving the reader frees large images and retains at
most 128 KiB of small avatars/badges to reduce placeholders on return. This cache does not turn
the reader into a browser: supported image formats and the bounded Markdown/HTML/SVG subset
still determine what can be displayed. GitHub rate limits and an interrupted connection can
still delay content; retries do not guarantee remote availability.

## Prepared art and warm galleries

The store prepares 209 public README images and avatars (resource packs), resized to at most 376×240 (avatars to 64×64) and stored as
CRC-checked, zlib-compressed RGBA (`RIM1`). Their original URLs and hashes are recorded in
`assets/reader-art/manifest.json`. Those exact bundled URLs need no network request or
PNG/WebP/SVG decode on the console. Other decoded images use an atomic SD cache capped at
128 files; a changed HTTP payload invalidates only its decoded copy. Bundled art changes
with a store update, while live badges and new URLs continue through the normal HTTP path.

Gallery thumbnails use independent 46×28 textures. Full-size pictures occupy individual
512×256 RGB565 sheets. At most three top/bottom pairs stay resident: selected, previous and
next (1.5 MiB combined). Video playback and the GitHub reader preserve that working set.
Returning with B therefore reuses ready textures; Home or a different game releases them.
Sparse lower-screen entries retain their original index, fixing missing Mutiny previews.

The Old 3DS emulator test observed ready gallery slots on the first sampled frame after B
from cached video, and the same slots after GitHub. This is a resource-lifetime observation,
not a measured latency guarantee for physical SD cards.


## Home working set and startup

After the update screen fades to black, the native loader warms the Forge banners before
starting the usual introduction. It continues when ready (minimum 0.5 seconds), with a
six-second ceiling. It never inserts six seconds of idle time on an already ready device.

`stage-romfs.py` combines the unchanged FTX payloads of my ports' banners into one sequential
`FBN1` bank (about 1.3 MiB) held in ordinary RAM; the other banners come from resource packs. Runtime GPU residency uses an 8 MiB LRU budget,
protects the current/previous banner, and prefetches nearby entries. Returning to a resident
banner does not decode or read it again. Visible requests outrank speculative work; one
decoded sheet at a time waits for upload, with a 384 KiB per-frame upload budget.

Web V2 retains decoded local images in a bounded 128-entry working set, warms Forge before
the intro and nearby/category images before hover. It also ships prepared reader HTML and
images, so the local preview does not require GitHub to open a curated page.

## Music, sounds and Forge Mode

The build encodes music and sounds as Ogg Vorbis (32 kHz stereo, quality 0.4, about 80 kbit/s)
with `3ds/tools/vorbis-encode.c`; 17 MB of PCM become 1.4 MB. The console decodes them with
Tremor, the integer Vorbis decoder in the 3DS portlibs. The music worker decodes into the same
read-ahead ring and DSP buffers and applies the existing gain. Effects are decoded once by a
background worker and moved to linear memory on the main thread.
Build 2026.11.12.5 doubles the music gain, with a smooth stereo-linked shoulder above
PCM magnitude 24,576 that approaches 31,744. Quiet samples receive the full gain;
transient peaks avoid hard clipping. Saved master volume, muting and video ducking still apply.
The production-source test checks that every encoded sound keeps its exact length, compares
every sample across opening/loop boundaries and restarts, and rejects damaged, empty, missing
and wrongly formatted files.

Forge Mode reuses the SHA-256 states after the HMAC pads instead of hashing those pads for
every PBKDF2 round. Its 100,000-round envelope, encrypted data and existing persistent unlock
remain compatible. Background transfers yield during derivation. No code or decrypted link
is logged or included in the test evidence.

## Updating the bundled reader

Export the committed public snapshot with `python3 3ds/tools/reader-snapshot.py`.
Use `--refresh owner/repo` for explicitly selected curated repositories, review the local
snapshot, then run `pack-reader-data.py --snapshot <snapshot.json> --web` and
`pack-reader-art.py --readmes <readmes.json> --include-community --extra-urls <avatars.json>`.
The HTML authoring step uses the pinned `markdown-it-py` dependency; image packing needs
Pillow and Sharp. Neither is needed during an ordinary native build.

The packer and repository checks require metadata, README, releases and commits for every
curated public repository, including forge.store. This prevents a future catalog addition
from silently losing its offline page. A repository without a public URL cannot have a
bundled GitHub page. The prepared profile uses a native layout of my public terminal card,
with live repository/follower counts and compact support links.

Unbundled native README requests try the public raw `HEAD/README.md` endpoint first,
then GitHub’s README resolver for nonstandard filenames. They start before optional
metadata requests; the text and images have independent worker lifetimes. The API may
still withhold stars/releases when rate-limited, and repositories without a README
cannot provide one. Highlighted repositories retain their bundled baseline.
