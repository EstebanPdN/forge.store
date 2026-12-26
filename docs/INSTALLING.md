# Installing and using forge.store

## Requirements

- An Old or New Nintendo 3DS, 3DS XL, 2DS or 2DS XL with custom firmware (Luma3DS).
- FBI for the CIA, or the Homebrew Launcher for the 3DSX.
- At least 100 MB free on the SD card for the store and its resources. Each game needs its
  own additional space.
- Wi-Fi for downloads, updates and GitHub pages. The bundled catalog works offline.

## Install the CIA (recommended)

1. Open **FBI → Remote Install → Scan QR Code**.
2. Scan the QR code in the [README](../README.md#download-and-installation). It downloads the same v1.7 CIA as the link below.
3. Confirm the installation and return to the HOME Menu. **forge.store** appears with its
   own banner.

You can also download [forge-store.cia](https://raw.githubusercontent.com/EstebanPdN/forge.store/41d7309737fafdaecea98ee21faa2823eb0af739/builds/3ds/forge-store.cia),
check it against [SHA256SUMS](https://raw.githubusercontent.com/EstebanPdN/forge.store/41d7309737fafdaecea98ee21faa2823eb0af739/builds/3ds/SHA256SUMS), copy it to the SD card and install it
from FBI. The CIA identity never changes: product `CTR-H-FRGS`, unique ID `0xF0F5E`.

## Install the 3DSX

Copy [forge-store.3dsx](https://raw.githubusercontent.com/EstebanPdN/forge.store/41d7309737fafdaecea98ee21faa2823eb0af739/builds/3ds/forge-store.3dsx)
as `sdmc:/3ds/forge-store/forge-store.3dsx` and open it from the Homebrew Launcher.

## First start

Choose a theme and enter the store. With Wi-Fi available, the **Store resources** package
starts automatically. Its seven compressed trailers total 16,044,949 bytes. Downloads shows
one row with combined progress, verification state and errors. Each trailer becomes playable
as soon as its own file passes its size and SHA-256 check, while the others keep downloading.

Downloads run one at a time in a background worker, and game installations take priority.
Verified files are reused on later starts. Without a connection, the bundled catalog and
screenshots remain usable and failed requests can be retried.

Settings, installed metadata, caches and temporary files live under `sdmc:/3ds/forge-store/`.
Updating the store never requires deleting that directory.

## Updating

The v1.7 build linked here checks for updates in the background at launch.
Press **B** or choose **Not now** to stay on this build. The prompt closes and
the store keeps running. The next launch checks again.

You can also check manually in **Settings → Check for updates**.
See [Updates and cache](UPDATES-AND-CACHE.md).

## Controls

| Input | Action |
| --- | --- |
| D-Pad / Touch screen | Navigate |
| A | Open / Confirm |
| B | Back |
| L / R | Change tabs; drag the category strip to reveal more |
| X | Open the GitHub page from a game’s detail view |
| Y / START / SELECT | Scene shortcuts; their touch buttons are always visible |
| Video: A | Pause / Resume |
| Video: ◀ ▶ | Seek |
| Video: Y | Mute |
| Video: B | Return |

In Captures, tap a lower-screen image to view it at 320×240; B returns to the gallery.
Open the SD browser with its touch toolbar button.

## Game files

Some ports need a legally obtained file of your own. Each detail page lists the expected
location and filename, and the store shows the file it found once it is accepted.
Press **Open** to check the SD card again. If a required file is missing, copy it
to the path shown and choose **Check files**. When Forge Mode has a download for
that file, choose **Download** to restore it or **Cancel** to go back. Restoring data
keeps the installed game version and saves in place. The store checks again the next
time you press **Open**.

## Freeing space

**Settings → Clean video cache** stops the active player and clears the cache in the
background. It reports completion only after the files are deleted, and also removes files
from older resource revisions. To download the trailers again, retry the package in
Downloads or restart the store.

## Forge Mode

In the public edition, open **Settings → Console** to enter your Forge Mode code. A valid
code unlocks the encrypted catalog and saves activation on the SD card. The orange
**forge mode enabled** indicator stays beside the console model after restarting. Open
a supported port and choose **Download** to fetch its missing files. The code and download
addresses stay out of logs.

For configured ports, installation downloads missing personal files through the same
size- and hash-checked transaction. Matching files are reused. When a personal resource has changed, the installer keeps the previous file beside its replacement with a numbered .forge-backup suffix. New personal files roll
back with a failed install but remain on the SD card when the application is uninstalled.
If the authenticated manifest supplies a private build for a development entry, its
detail page shows the version and offers the CIA. Choosing Download fetches that port's
data and installer. Large encrypted ZIP members are fetched in requests of up to
128 MiB and decoded directly into a staged file. The installer checks the final size
and SHA-256 before putting the file at the path the port expects.

The repository contains an authenticated encrypted manifest, not game payloads or its
decryption key. Activation stores a derived key on the local SD card (or localStorage in the
web reference). A short shared code can be guessed offline, so this is convenience
encryption, not access control for a public hosting service.

## Troubleshooting

| Problem | What to try |
| --- | --- |
| The update check is skipped | Check Wi-Fi; the store continues normally without it. |
| A trailer will not play | Open Downloads and retry the Store resources package. |
| An install fails | Free space on the SD card and try again; failed installs roll back. |
| HOME, sleep, sound or launch problems | Report them with the details below. |

When reporting a problem on [GitHub](https://github.com/EstebanPdN/forge.store/issues) or
[Discord](https://discord.com/servers/esteban-s-forge-1533248895663210506), include the console model, CIA or 3DSX, when you
installed the store and the steps to reproduce it. Emulator results are useful, but
they do not replace a test on a real console.
