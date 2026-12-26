# Changelog

## forge.store 2.0

- See the total GitHub downloads for each of my ports on the home screen and in its details, just like on [Esteban’s Forge](https://estebanpdn.github.io/). The count includes all files from public releases and betas.
- **Twilight Princess 3D v1.2** is in the catalog. Update from v1.0 or v1.1 and keep your save and `/3ds/zeldatp/data.twilight`. If you're coming from a DuskLight beta, follow the [game data guide](https://estebanpdn.github.io/twilight-princess-3d.html#install).
- A fresh install downloads about **20.64 MB** of store resources by default, down from 45.39 MB in the previous test build. Artwork comes in small packs. After this upgrade, unchanged packs stay on your SD.
- Open **Screens** to choose a trailer. You can see its size before downloading it, watch it again offline and skip forward or back. Universal-DB artwork downloads when you enable the catalog.
- Interrupted transfers can resume. If GitHub is busy, the store retries while other downloads continue. Open a game page to check GitHub for newer releases.
- Improved installation recovery, low-memory downloads on Old 3DS and detection of games installed with FBI.

## forge.store 1.8

- DuskLight became Twilight Princess 3D. The stable release uses a single data.twilight file made with Forge 3DS Converter 2.0 or later.

## forge.store 1.7.1

- Fixed the New 3DS restriction that blocked Starwing (Star Fox) v2.0 downloads on Old 3DS, Old 3DS XL and 2DS.
- When a new version of forge.store is available, choose Update to continue or Exit to close the store.

## forge.store 1.7

- Game files already on the SD card are never downloaded again, even under another name, in another folder (such as /roms/) or in another revision the game accepts. Your files are never moved or renamed.
- Starwing installs v2.0: it now runs on Old 3DS, Old 3DS XL and 2DS, with improved stereoscopic 3D.
- In Forge Mode, choose whether to download a game with its files or only the CIA (or 3DSX), for example to update just the app.
- Game pages show the year first: “1993 · SNES → 3DS”.
- The download tip now reads “Enable Download mode to increase speed”.

## forge.store 1.6.4

- Silent Hill installs v0.9.5 and now runs on Old 3DS too, with the original camera. Start with the 30 FPS limit. On New 3DS it adds stereoscopic 3D and three new cameras.
- New releases of a port reach the store even when the file names use capital letters and the tag doesn't. That is why Silent Hill stayed on v0.9.1.1.

## forge.store 1.6.3

- GitHub stars refresh in the background when you open the store and every 30 minutes. The last counts stay on your SD card for offline use.
- Open checks the SD card again before starting a game. If a required file is missing, the store shows where it goes. With Forge Mode enabled, you can download supported files again without reinstalling the game.
- The white frames around game icons follow the corners at every size, including during installation.
- DuskLight now installs beta-03, with a new touch interface on the lower screen and faster rendering. Your beta-02 files and saves still work.

## forge.store 1.6.2

- Super Mario 64 DS is now Super Mario 64 3DS, with its new logo, and installs v1.0, the first stable release. The game data is now one file, `data.sm64ds`, made with Forge 3DS Converter 1.6 or later.
- Ports with many files, like Celeste, no longer fail with "Out of memory" while they unpack.
- If the console runs out of RAM during an installation, the message now says it is RAM and not SD space.
- The free space check no longer blocks an installation when the console doesn't answer how much space is left.

## forge.store 1.6.1

- Download mode updates the speed and its graph every second. The time left is the average of the whole download and changes every 5 seconds.
- You can cancel a queued download right away, even while another one is still running.
- If an installation was interrupted, the store finishes it at startup and says so instead of leaving the queue stuck. After three failed tries it sets it aside and the queue goes on.
- Store resources no longer stop while a download only waits in the queue.
- DuskLight (Twilight Princess) installs the new beta-02: much faster than beta-01.

## forge.store 1.6

- Downloads are much faster, especially on Old 3DS: big files come over several connections at once and the console does less work per byte.
- Download mode: press Y while something downloads, or leave the console for a minute and it opens by itself. It shows the speed, the time left and the queue, and downloads run about 30 % faster.
- Before a download starts, the store checks that everything fits on the SD card and tells you how much space is missing if it doesn't.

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
