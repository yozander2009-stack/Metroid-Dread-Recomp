<!-- DRAFT for yozander2009-stack/Metroid-Dread-Recomp. Banner: docs/images/banner.png (own art only, no Nintendo assets). -->
<p align="center"><img src="docs/images/banner.png" alt="Metroid Dread Recomp" width="640"></p>

<p align="center">
  <a href="https://github.com/yozander2009-stack/Metroid-Dread-Recomp/releases/latest"><b>Download</b></a> ·
  <a href="#get-started">Get started</a> ·
  <a href="docs/ROADMAP.md">Road to 1.0</a> ·
  <a href="docs/FAQ.md">FAQ</a> ·
  <a href="https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues">Issues</a> ·
  <a href="CHANGELOG.md">Changelog</a>
</p>

<p align="center">
  <a href="https://github.com/yozander2009-stack/Metroid-Dread-Recomp/releases/latest"><img src="https://img.shields.io/github/v/release/yozander2009-stack/Metroid-Dread-Recomp?label=latest" alt="Latest release"></a>
  <a href="https://github.com/yozander2009-stack/Metroid-Dread-Recomp/releases"><img src="https://img.shields.io/github/downloads/yozander2009-stack/Metroid-Dread-Recomp/total" alt="Downloads"></a>
  <img src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20Steam%20Deck-informational" alt="Platforms">
  <a href="https://playported.com/ports/793-metroid-dread/"><img src="https://playported.com/badge.svg" alt="Listed on PlayPorted"></a>
</p>

**Metroid Dread Recomp** is a static recompilation of *Metroid Dread* (Nintendo Switch, version 2.1.0) into a native
application for Windows and Linux, built on your PC from your own copy of the game. No emulator: the game code is
translated from ARM64 to C once, compiled by a bundled compiler, and runs directly on your CPU.

<p align="center"><img src="docs/images/screenshots/shot1.jpg" alt="Samus at a save station in Metroid Dread Recomp" width="80%"></p>
<p align="center"><sub>Taken in Metroid Dread Recomp at 2.25x resolution with TAA and ambient occlusion. The game is © Nintendo; you need your own copy to run it.</sub></p>

<p align="center"><a href="https://www.youtube.com/watch?v=XnMeOuJZ_QY"><img src="https://img.youtube.com/vi/XnMeOuJZ_QY/maxresdefault.jpg" alt="Watch the v0.7.0 trailer on YouTube" width="70%"></a></p>
<p align="center"><sub>v0.7.0 trailer: click to watch on YouTube.</sub></p>

<p align="center"><img src="docs/images/play-screen.png" alt="The Play screen" width="70%"></p>

> [!IMPORTANT]
> **No game files are included.** You need your own copy of Metroid Dread, updated to **version 2.1.0** and dumped
> from **your own** Nintendo Switch. This project provides no game files, keys, firmware, dumping or decryption tools,
> and no instructions for obtaining them. The game code is recompiled locally, on your machine, from your files.

> [!NOTE]
> **Made with AI.** Most of the runtime fixes, performance work, launcher, setup and tooling were written by Claude
> (Anthropic, through Claude Code), directed, tested and reviewed by a human. Every change is built and measured on
> real hardware before release. The full source is here to read and build.

> [!WARNING]
> **Pre-1.0.** The whole game can be played from start to end, but expect rough edges on hardware that hasn't been
> tested yet. On AMD graphics cards, use **Native Vulkan** (the default there): AMD's OpenGL driver can crash.
> Read the [FAQ](docs/FAQ.md) before opening an issue.

## Features

- The whole game, from your own 2.1.0 copy, on Windows and Linux (Steam Deck included)
- Frame rates of 30, 40, 60, 90, 120, 144, 240 or unlimited, with cutscenes and loading screens at your frame rate
- Resolution scaling, 16:10, 21:9 and 32:9 with a wider view (Hor+) instead of a stretched one
- Two renderers: OpenGL and Native Vulkan
- TAA, FXAA, NVIDIA DLAA and DLSS (RTX, downloaded from NVIDIA when you ask for it), AMD FSR 1 and FSR 3 upscaling, sharpening,
  anisotropic filtering up to 16x, XeGTAO ambient occlusion, bounced light (SSGI), reflections on rough surfaces, higher shadow resolution, HDR (experimental)
- Any controller through SDL3 (Switch 2 over USB too), controller buttons per action, keyboard remapping, mouse aim, rumble and HD rumble (Switch Pro / Joy-Con, DualSense)
- Button prompts that follow your controller and remapped buttons; Xbox / PlayStation icon packs
- Skip any cutscene, built-in cheats and Atmosphere cheat files, virtual amiibo, [Randovania 2.1.0 seeds](docs/RANDOVANIA.md)
- Mods and texture packs (LayeredFS layout), [code mods](docs/CODE-MODS.md) through a plugin API, 5.1 audio, fan translations as a language (Brazilian Portuguese, Arabic)
- AUTO-SET picks settings for your PC; one-click updates with undo and repair; Add to Steam
- Play screen and in-game menu in every language the game has, fully usable with a controller
- One button to make a bug report with your logs and system info

## Get started

**You need:** your own Metroid Dread 2.1.0 dump (ExeFS **and** RomFS), Windows 10 or later or Linux on x86-64
(glibc 2.35+), a GPU with OpenGL 4.3 or Vulkan, and 8 GB of RAM.

1. Download the latest build from [Releases](https://github.com/yozander2009-stack/Metroid-Dread-Recomp/releases/latest):
   - **Windows:** the `.zip`. Extract it to a folder you can write to (not Program Files).
   - **Linux and Steam Deck:** `Metroid_Dread-x86_64.AppImage`. Make it executable and run it
     ([Linux and Steam Deck](docs/linux.md)).
2. Start it and choose the folder with your dump (ExeFS: `main`, `main.npdm`, ...; RomFS: `system`, `packs`, ...).
   If the 2.1.0 update is a separate dump, choose it as the update folder. Every file is checked against the 2.1.0
   file list, then the game code is compiled once (a few minutes). Your own files aren't changed.
3. Press **AUTO-SET** if you're not sure about settings, then **PLAY**. **F1** or the Home / Guide button opens the
   in-game menu.

**Updating:** the Play screen offers **UPDATE** when a new release is out. Only changed files are downloaded and checked
before anything is replaced; the game then rebuilds its code if needed and restarts by itself. An update cut short is
finished at the next start, and **UNDO** goes back. Saves, settings and mods are never touched.

## Saves

- **Windows:** `Metroid Dread_data\save` next to `Metroid Dread.exe`
- **Linux / Steam Deck:** `~/.local/share/MetroidDreadRecomp/Metroid Dread_data/save`

The game backs them up by itself and can restore them: **SAVES** on the Play screen ([FAQ](docs/FAQ.md)). To copy them by
hand, close the game and copy the whole folder.

## Controls

Any controller SDL3 knows works. Keyboard defaults (Switch button → key):

| Button | Key | Button | Key |
|---|---|---|---|
| Left stick | W A S D | Right stick | I J K L |
| A | X | B (jump) | Space or Z |
| X | C | Y | V |
| L / R | Q / E | ZL / ZR | 1 / 3 |
| L3 / R3 | Left Shift / F | + / − | Enter / Backspace |
| D-pad | Arrow keys | Menu | F1 or Esc |

In the game's menus and conversations Space confirms and Z goes back.

**Mouse:** hold the right button and move the mouse to aim in any direction. The left button shoots, the middle one arms missiles.

Every key, and any mouse button, can be rebound on the Play screen: **Controls > Keyboard and mouse settings**. Mouse aim, its
sensitivity and a toggle for touchpads are there too, and in the in-game menu under **Controls**.

## In-game menu

Press **F1** or **Esc**, or the **Home / Guide** button on a controller, to open the in-game menu while playing. Its
tabs are Display, Graphics, Gameplay, Audio, Controls, Cheats, [Achievements](docs/achievements.md) and Help. Most
settings change right away; the ones marked **NEXT START** apply the next time the game starts.

- **RETURN TO GAME** (or Esc, or **+** on a controller) closes the menu.
- **QUIT GAME** closes the game. Press it a second time to confirm, so unsaved progress isn't lost by accident.

<p align="center"><img src="docs/images/ingame-menu-display.png" alt="In-game menu, Display tab" width="49%"> <img src="docs/images/ingame-menu-graphics.png" alt="In-game menu, Graphics tab" width="49%"></p>

## Road to 1.0

0.x builds are previews. Windows and Linux get finished first; **0.9** brings Android; **1.0** is the first
release meant to be solid everywhere: no known crash, locked frame rates, every scripted moment right above 60 FPS,
and the experimental options finished. Left to do, by area:

| Area | Left for 1.0 |
|---|---|
| Performance | shorter hitches on video starts and first room entries, stalls on Intel graphics |
| Stability | AMD OpenGL driver crash, a few crashes in specific places |
| Graphics | door glitches, HDR out of experimental |
| 0.9 | Android port |

Every item, with its issue: [Road to 1.0](docs/ROADMAP.md).

## Found a bug?

Use the latest release, check the [FAQ](docs/FAQ.md) and the [existing issues](https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues?q=is%3Aissue),
then press **REPORT** on the Play screen: it zips your logs, settings and system info and opens a prefilled issue.
Attach that zip. GitHub accounts younger than 7 days can't open issues or comment here (spam protection).

## Building from source

See [Building on Windows](docs/BUILD-windows.md) and [Building on Linux](docs/linux.md). Pull requests are welcome:
[CONTRIBUTING.md](CONTRIBUTING.md).

## Respect copyright

- *Metroid Dread* is © Nintendo. This is a fan project, not affiliated with, endorsed or sponsored by Nintendo.
- This repository contains no game files, no game code (also not the C the recompiler generates from it), no assets
  and no keys, and release builds don't either. `dread/dread_v210_patches.json` holds only this project's own edits;
  `dread/romfs_v210.manifest` holds file names, sizes and hashes used to check your dump.
- The code you generate and the build made from it contain Nintendo's code: for your own use only. Don't share or
  upload them.
- Issues or pull requests with game files, keys, generated code or links to pirated copies are removed.

## Credits and licenses

Built on **SwitchRecomp** by MZ Labs (Apache-2.0) with the **ScarletNX** Vulkan renderer (GPL-3.0), Dear ImGui (MIT),
Intel XeGTAO (MIT), AMD FidelityFX FSR (MIT), RenoDX by Carlos Lopez Jr. (MIT), a Ryujinx reverb port (MIT), libvpx (BSD), SDL3, libusb (LGPL) and zlib. Brazilian Portuguese
translation by JumpmanClub Brasil; Arabic translation by Hesham; button-icon packs by Krydar, Nova77 and xSeRosiSx. Full list:
[Credits](docs/third-party.md).

The released program is under **GPL-3.0** because it contains ScarletNX; each source file keeps its own license.
NVIDIA's DLSS file is never in this repository or the release. See [DLSS.md](DLSS.md).
