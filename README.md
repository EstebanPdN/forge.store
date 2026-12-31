<h1 align="center">forge.store</h1>

<p align="center">
  <strong>Every Forge port. One place on your 3DS.</strong><br>
  Esteban’s Forge homebrew store, made natively for Nintendo 3DS.
</p>

<p align="center">
  <a href="#download-and-installation">Download</a> ·
  <a href="#features">Features</a> ·
  <a href="#controls">Controls</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="CHANGELOG.md">Changelog</a> ·
  <a href="CONTRIBUTING.md">Contribute</a> ·
  <a href="#community-and-bug-reports">Community</a>
</p>

<p align="center">
  <a href="https://github.com/EstebanPdN/forge.store/releases/tag/v2.0"><img src="docs/badges/status.svg" alt="Release v2.0" height="22"></a>
  <a href="docs/INSTALLING.md"><img src="docs/badges/platform.svg" alt="Old and New Nintendo 3DS" height="22"></a>
  <a href="docs/MEDIA.md"><img src="docs/badges/resources.svg" alt="Initial resources: 20.64 MB" height="22"></a>
  <a href="#license-and-legal-notice"><img src="docs/badges/license.svg" alt="Component-specific licenses" height="22"></a>
</p>

<p align="center"><img src="docs/images/forge-store-hero.png" alt="forge.store, the Nintendo 3DS store: the store home on the top screen and the touch-screen catalog below" width="900"></p>

<p align="center">
  <a href="https://estebanpdn.github.io/"><img src="docs/images/website.svg" alt="Visit Esteban’s Forge" width="142" height="46"></a>
  <a href="https://discord.com/servers/esteban-s-forge-1533248895663210506"><img src="docs/images/discord-official.svg" alt="Join our Discord community" width="166" height="46"></a>
  <a href="https://www.patreon.com/c/EstebanPdN"><img src="docs/images/patreon.svg" alt="Support EstebanPdN on Patreon" width="216" height="46"></a>
</p>

Native Nintendo 3DS store for my ports and for the community homebrew I use every day.
Browse banners, screenshots and trailers, read each project’s GitHub page, then download,
install and launch it without leaving the console.

This project was developed with the help of [OpenAI Codex](https://openai.com/codex/) and [Claude Code](https://claude.com/product/claude-code). Learn more about the development process [here](AI_DEVELOPMENT.md).

No ROMs, game data, DSP firmware or saves are included. Ports that need your own game
files tell you exactly which file to place on the SD card.

## Features

<table>
  <tr>
    <td width="50%" valign="top"><strong>All my ports</strong><br>See GitHub download counts for my ports, browse screenshots and choose a trailer to watch offline.</td>
    <td width="50%" valign="top"><strong>Community homebrew</strong><br>Curated emulators and tools, plus optional Universal-DB integration and search.</td>
  </tr>
  <tr>
    <td width="50%" valign="top"><strong>Look before you install</strong><br>A native GitHub reader for READMEs, releases, images and repository details.</td>
    <td width="50%" valign="top"><strong>Download, install, play</strong><br>Follow CIA downloads and installation by bytes written. If Wi-Fi drops, the store waits for the connection and retries the interrupted file. Verified files are reused. Open checks for missing game data on the SD card.</td>
  </tr>
  <tr>
    <td width="50%" valign="top"><strong>Made for two screens</strong><br>400×240 above, 320×240 touch below, crisp native type, light and dark themes and eight languages.</td>
    <td width="50%" valign="top"><strong>Keep it current</strong><br>Built-in updates and update marks for apps installed with FBI or Universal-Updater. GitHub stars refresh every 30 minutes and stay available offline.</td>
  </tr>
</table>

<a id="installation"></a>

## Download and installation

<p>
  <a href="https://github.com/EstebanPdN/forge.store/releases/download/v2.0/forge-store-v2.0.cia"><img src="docs/images/download-cia.svg" alt="Download forge.store CIA" width="210" height="46"></a>
  <a href="https://github.com/EstebanPdN/forge.store/releases/download/v2.0/forge-store-v2.0.3dsx"><img src="docs/images/download-3dsx.svg" alt="Download Homebrew Launcher 3DSX" width="210" height="46"></a>
</p>

**[Download v2.0](https://github.com/EstebanPdN/forge.store/releases/tag/v2.0)** · [Changelog](CHANGELOG.md#forgestore-20)

<img align="right" src="docs/images/forge-store-qr.png" alt="QR code for the forge.store CIA" width="160">

1. **CIA:** open FBI, choose **Remote Install → Scan QR Code** and scan the code on the
   right, or copy the CIA to your SD card and install it from FBI.
2. **3DSX:** copy `forge-store.3dsx` as `sdmc:/3ds/forge-store/forge-store.3dsx` and open it from the
   Homebrew Launcher.
3. Launch **forge.store**, choose a theme and enter the store.
4. With Wi-Fi on, **Store resources** downloads about 20.64 MB in the background on a
   fresh SD. You can browse and install while it finishes. Open **Screens** on a game
   page and choose a trailer to download it once. The button shows its size.

Keep at least 100 MB free for the store and its resources; each game needs its own space.
Compare your download with [SHA256SUMS.txt](https://github.com/EstebanPdN/forge.store/releases/download/v2.0/SHA256SUMS.txt) before installing.
The buttons and QR code above install v2.0. Each
[GitHub release](https://github.com/EstebanPdN/forge.store/releases) keeps its own CIA, 3DSX and QR code.

**Updates are built in.** Every launch checks for a newer store build in the background. When
a new version is available, choose **Update** to continue or **Exit** to close the store.
You can also check from **Settings → Check for updates**. See [Updates and cache](docs/UPDATES-AND-CACHE.md).

Enter your Forge Mode code in **Settings → Console**. See the [installation guide](docs/INSTALLING.md#forge-mode).

## Controls

| Input | Action |
| --- | --- |
| D-Pad / Touch screen | Navigate |
| A | Open / Confirm |
| B | Back |
| L / R | Change tabs |
| X | Open the GitHub page of the selected game |
| Y / START / SELECT | Scene shortcuts, always shown on the touch screen |
| Video: A · ◀ ▶ · Y · B | Pause · Seek · Mute · Return |
| Y while downloading | Download mode: speed, time left and queue on a light screen |

Drag the category strip sideways to reveal more tabs. In Captures, tap an image to view
it at full size. See the [installation guide](docs/INSTALLING.md) for everything else.

## Documentation

| Guide | Purpose |
| --- | --- |
| [Installing and using](docs/INSTALLING.md) | CIA/3DSX, first start, controls, game files and cleanup. |
| [Updates and cache](docs/UPDATES-AND-CACHE.md) | Startup updates, GitHub cache and prefetch. |
| [Building](docs/BUILDING.md) | Toolchain, build command, tests and asset generation. |
| [Architecture](docs/ARCHITECTURE.md) | Source layout, data flow and thread lifetimes. |
| [Web reference](docs/WEB.md) | The browser version of the interface used as the visual reference. |
| [Verification](docs/VERIFICATION.md) | What has been tested and what still needs hardware. |
| [All documentation](docs/README.md) | Media, HOME banner, credits and notices. |

To build it yourself, install devkitARM, libctru, Citro2D/Citro3D and the documented
portlibs, then run `zsh 3ds/build.sh`. Outputs go to `3ds/build/`.

## Community and bug reports

[Join the project Discord](https://discord.com/servers/esteban-s-forge-1533248895663210506) for updates, support and
suggestions. Report reproducible problems through
[GitHub issues](https://github.com/EstebanPdN/forge.store/issues), including your
console model, CIA or 3DSX, when you installed the store and the steps to reproduce it. Never attach tokens,
ROMs, memory dumps or personal SD contents to a public report.

## Credits

- The authors of every community app in the catalog; each detail page links to its
  original repository, and its artwork is listed in the [asset register](docs/ASSET-CREDITS.md).
- [Universal-Team](https://github.com/Universal-Team) — Universal-DB.
- [devkitPro](https://github.com/devkitPro) — devkitARM, libctru, Citro2D and Citro3D.
- libwebp, NanoSVG, Theora, libjpeg-turbo, curl, mbedTLS, Jansson, libarchive and the other
  libraries in the [third-party notices](docs/legal/THIRD_PARTY_NOTICES.md).
- The Nintendo 3DS homebrew community — tools, documentation and testing.
- EstebanPdN — store design, native application and catalog, with help from Codex and Claude Code.

## Use of AI

Everyone has explicit permission to let AI tools and agents access, clone and index this repository. You may provide EstebanPdN’s original code and documentation in this repository to any AI system for context, training or fine-tuning. You may also use AI to adapt and reuse those contributions in new projects, including commercial ones, without asking for further permission. Follow the licenses that apply to the code you use and keep all required notices. This permission excludes game data, game images and other third-party materials.

## License and legal notice

[Rights and licenses](LICENSE.md) are component-specific. Third-party software keeps its
original license. Game names, imagery and trademarks belong to their respective owners;
attribution is not a grant of reuse rights.

This is an unofficial homebrew project, unaffiliated with Nintendo.

---

<p align="center">
  <a href="https://estebanpdn.github.io/">Esteban’s Forge</a> ·
  <a href="https://discord.com/servers/esteban-s-forge-1533248895663210506">Discord</a> ·
  <a href="#documentation">Documentation</a> ·
  <a href="#license-and-legal-notice">License and notices</a><br>
  <sub>An independent fan project. Game names and content belong to their respective owners.</sub>
</p>
