# Installing and using forge.store

## Requirements

- An Old or New Nintendo 3DS, 3DS XL, 2DS or 2DS XL with custom firmware (Luma3DS).
- FBI for the CIA, or the Homebrew Launcher for the 3DSX.
- At least 100 MB free on the SD card for the store and its resources. Each game needs its
  own additional space.
- Wi-Fi for downloads, updates and GitHub pages. The bundled catalog works offline.

## Install the CIA (recommended)

1. Open **FBI → Remote Install → Scan QR Code**.
2. Scan the QR code in the [README](../README.md#download-and-installation). It downloads the CIA from the v2.0 release.
3. Confirm the installation and return to the HOME Menu. **forge.store** appears with its
   own banner.

You can also download [forge-store.cia](https://github.com/EstebanPdN/forge.store/releases/download/v2.0/forge-store-v2.0.cia),
check it against [SHA256SUMS.txt](https://github.com/EstebanPdN/forge.store/releases/download/v2.0/SHA256SUMS.txt), copy it to the SD card and install it
from FBI. The CIA identity never changes: product `CTR-H-FRGS`, unique ID `0xF0F5E`.

## Install the 3DSX

Copy [forge-store.3dsx](https://github.com/EstebanPdN/forge.store/releases/download/v2.0/forge-store-v2.0.3dsx)
as `sdmc:/3ds/forge-store/forge-store.3dsx` and open it from the Homebrew Launcher.

## First start

Choose a theme and enter the store. With Wi-Fi on, artwork, bundled GitHub pages
and five short clips download in the background. On a fresh SD, with Universal-DB
off, this takes 20.64 MB. The store shows sizes in binary units (19.7 MiB).

In **Screens**, choose a trailer and tap its download button. Playback starts
when the file is verified if you're still on that trailer. Leaving its page
lets the download finish silently. The next time you open it, choose **Play**.
Universal-DB artwork downloads when you enable that catalog.

Game installations take priority. If a transfer gets interrupted, the store
checks the partial file and asks for the remaining bytes. If retries run out,
open **Downloads** and select the failed row. Verified files stay on the SD.

Settings, installed metadata, caches and temporary files live under `sdmc:/3ds/forge-store/`.
Updating the store never requires deleting that directory.

## Updating

Every launch checks for a newer store build in the background. When one is found,
the touch screen shows its version:

- **Update** downloads, verifies and installs it, then restarts the store.
- **Exit** closes the store. If installation fails, the store closes and checks again at the next launch.

If the check cannot reach GitHub, the store continues normally. Builds older than the
updater need one manual update first. Details are in [Updates and cache](UPDATES-AND-CACHE.md).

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
