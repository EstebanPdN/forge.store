# Changelog

## forge.store 2.0

- GitHub download counts for my ports.
- Twilight Princess 3D v1.2 is now available.
- Store resources reduced from 45.39 MB to 20.64 MB.
- On-demand trailers with offline playback.
- Improved downloads, resume, installation recovery and Old 3DS memory usage.
- Improved detection of games installed through FBI.

## forge.store 1.8

- DuskLight is now Twilight Princess 3D v1.0, the first stable release.
- New icon, logo and screenshots.
- The European disc supports five languages.
- The game data is now one file, `data.twilight`. Use [Forge 3DS Converter 2.0](https://github.com/EstebanPdN/forge-3ds-converter/releases/tag/v2.0) or later.
- Older catalogs no longer bring back beta installation steps.
- Fixed Starwing downloads on Old 3DS, Old 3DS XL and 2DS.
- When a store update is available, choose Update or Exit.

## forge.store 1.7

- Fixed store auto-update and port updates with mixed-case file names.
- Game files already on your SD are reused. Forge Mode can also download just the CIA or 3DSX.
- Missing files are shown before launch. You can download them again in Forge Mode.
- Download mode refreshes speed every second and time left every 5 seconds. Updated the speed tip.
- Queued downloads can be cancelled right away and no longer pause store resources.
- Interrupted installations no longer leave the queue stuck.
- Fixed SD space checks, low RAM messages and “Out of memory” when unpacking games like Celeste.
- GitHub stars refresh on launch and every 30 minutes.
- Fixed game icon borders. Game pages now show the year first.
- Super Mario 64 DS is now Super Mario 64 3DS v1.0. Game data is now one file, `data.sm64ds`.
- DuskLight Beta 02 improved performance. Beta 03 adds a new touchscreen UI and keeps your files and saves.
- Silent Hill v0.9.5 runs on Old 3DS with the original camera. New 3DS adds stereoscopic 3D and new cameras.
- Starwing v2.0 now runs on Old 3DS, Old 3DS XL and 2DS.

## forge.store 1.6

- Much faster downloads, especially on Old 3DS.
- Press Y to open Download mode or wait a minute.
- Download mode shows speed, time left and the queue. Downloads are about 30% faster.
- The store checks free SD space before downloading.
- Downloads continue with the lid closed.
- New update system.

## forge.store 1.5

- Forge Mode activation works again in **Settings → Console**.
- If Wi-Fi drops during a port download, the store waits and reconnects automatically. It resumes from accepted bytes when the source and SHA-256 allow it, or restarts the interrupted file. You can cancel while waiting.
- CIA downloads stream directly to the installer. Game files reach their SD folder before the title appears in HOME. The progress bar tracks bytes and reaches 100% after installation succeeds.
- Updates check files already on your SD card, reuse verified downloads and repair missing files. Downloads shows when the store is checking. Open launches an installed game, and uninstall lets you choose whether to keep its files.
- Pressing HOME works again. Downloads continue with the lid closed and the green light blinks when they finish. Large ROM sets share one download row.
- Celeste 3DS and Silent Hill appear in Community with new icons and banners. Silent Hill requires a New 3DS. Old 3DS and 2DS show a compatibility message for New 3DS-only games.
- Super Mario 64 DS installs the current beta-01. My public betas use one purple hammer and their full-color artwork.
- The intro displays the store version. On startup, the public store checks for the latest stable release and installs the matching CIA or 3DSX after you confirm.

## forge.store 1.4

- Download the public betas of Worms 3DS, DuskLight (Twilight Princess), Red Viper Color and Super Mario 64 DS from the store. A teal gear marks each beta on its full-color icon. The orange update indicator stays visible when an installed beta has an update.
- The galleries for Worms 3DS and DuskLight now include screenshots of both screens captured in Azahar.
- Each beta lists its available launchers and installation requirements. Prepare your own game data for the port you choose.

## forge.store 1.3

- The store installs in about 11 MB instead of 50 MB. Updates are just as small.
- Fonts, the interface, every app icon and my ports' banners come inside; the rest arrives in the background after the first start, in the order you are most likely to see it: banners, galleries, Universal-DB art, GitHub pages and images, then videos. Opening an app fetches its art first.
- Art that arrives while you are looking at it fades in on its own. An update only downloads the art that changed.
- Music and sounds take 1.4 MB instead of 17 MB (Ogg Vorbis).

## forge.store 1.2

- The in-app update no longer offers the same version again after it finishes. The CIA update now installs like FBI does and only reports success once the new version is really installed.
- The Homebrew Launcher no longer lists the previous version as a second forge.store after an update, and old copies left by earlier updates are removed.
- When the .3dsx sits in /3ds/forge-store/ under a download name such as forge-store-v1.1.3dsx, it is renamed to forge-store.3dsx so the Homebrew Launcher shows its icon directly in /3ds/.
- Every port finds your ROM by its contents, under any file name and in any byte order (.z64, .v64, .n64). Star Haven also looks in the same folders the port itself searches.
- Donkey Kong 64, Banjo-Kazooie, Mystical Ninja Goemon and Mario Kart 64 only open one exact file name: the store now copies your ROM there for you, as .z64, and keeps your original.
- OpenLara and Butterscotch no longer say their game files are missing when they are on the SD card, and the SD card view shows each file where it was found.

## forge.store 1.1

- An interrupted or failed installation no longer blocks the next one ("Install recovery files exist or SD unavailable"). After a power cut, a crash or closing the store mid-install, the store settles what was left behind at launch and before every installation, so installing again works right away without restarting the store: unfinished work is undone and the previous version stays; an installation that was already complete is finished.
- Every installation writes a recovery inventory before it touches an existing file, including its CIA title and the folders it created. Anything that cannot be settled safely is set aside, never deleted.
- Apps installed with FBI, Universal-Updater or copied by hand are recognized by their CIA title, their .3dsx and other files, and Universal-Updater's own record. They show **Installed**, or **Update** when Universal-Updater installed an older version or the installed CIA is older than the current release.
- A CIA installed without the store can be updated from it when the title belongs to that app.
- Donkey Kong 64, Banjo-Kazooie and Mystical Ninja Goemon downloaded files their rolling releases no longer have (404). The catalog now follows their current files by itself.
- The catalog sync also keeps each release's CIA title and version and the Universal-DB data used to recognize installed apps.

## forge.store 1.0

- First release.
