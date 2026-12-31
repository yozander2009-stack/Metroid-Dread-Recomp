# Linux and Steam Deck

## Playing

Download `Metroid_Dread-x86_64.AppImage` from the
[latest release](https://github.com/yozander2009-stack/Metroid-Dread-Recomp/releases/latest), make it executable
(right-click > Properties > Allow executing, or `chmod +x`) and run it. It has everything it needs inside: the
program, the recompiler, a compiler (Clang) and Python. No game files are inside.

- The game is installed in `~/.local/share/MetroidDreadRecomp`. To put it on another drive, choose the folder under
  **Install folder** in first-time setup, or use **Folders > MOVE** on the Play screen later: saves, settings and mods
  go with it, and the AppImage starts the game from there (the folder is remembered in
  `~/.config/MetroidDreadRecomp/game-folder`). The drive must let programs run from it (ext4, btrfs, NTFS or exFAT, not
  mounted `noexec`; not FAT32). `METROID_DREAD_HOME` still overrides it.
- Needs glibc 2.35 or newer (SteamOS 3.5+, Ubuntu 22.04+), and an OpenGL 4.3 driver. The AppImage brings SDL3 (controllers, sound).
- Native Vulkan needs Linux 6.7 or later; OpenGL is used otherwise.
- The AppImage updates itself from the Play screen.
- **Steam Deck:** set it up in Desktop Mode, then **Add to Steam** on the Play screen to play from Game Mode.
- Native Vulkan HDR output works on Wayland when the desktop has HDR enabled for the display (Graphics > HDR output, or `hdr=1`); OpenGL output is SDR only.
- Not on Linux: NVIDIA DLAA and DLSS, HDR with OpenGL, ray-traced AO, Vulkan output, F7 recording.

## Building from source

Native Linux: OpenGL and Native Vulkan in an SDL window on Wayland (X11 fallback; X11/GLX if SDL video or its OpenGL setup fails), built from this repository with the system's GCC. The scripts in
`linux/` keep everything inside the repository: the runtime in `bin/`, the installed game in `games/`. You need your
own Metroid Dread 2.1.0 extracted to an ExeFS and a RomFS folder, as for Windows.

```
bash linux/install_deps.sh                    # gcc, X11/OpenGL headers, static libvpx, SDL3 (asks for sudo)
bash linux/setup_and_build_runtime.sh         # bin/runtime_linux, with the in-game menu
bash linux/setup_game.sh GAME_FOLDER [UPDATE_FOLDER]   # checks the files, compiles games/Metroid Dread_code.so
bash linux/run.sh                             # play; settings in games/Metroid Dread.ini, log in games/Metroid Dread.log
```

`linux/run.sh` opens the same Play / setup / settings screens as the Windows program (`--play` skips them,
`--launcher` brings them back). `linux/build_game_so.sh` recompiles only what changed, `linux/package.sh` makes the
Steam Deck package in `linux/dist/`, and `run_test.sh`, `menu_test.sh` and `run_route_linux.sh` run the automated
tests on a copy of the game folder (`SWR_SOFTGL=1` for Mesa's software OpenGL).

### AppImage

`VERSION=x.y.z bash linux/make_appimage.sh` builds `linux/dist/Metroid_Dread-x86_64.AppImage` and
`linux/dist/update-linux.txt` (publish both with a release; with a signing key also `update-linux.txt.sig`, see
[UPDATER.md](UPDATER.md#signed-updates)). Run `bash linux/install_deps.sh` first: it installs the compiler and the
Wayland/X11 and audio development packages that build the bundled SDL3. Build it on Ubuntu 22.04 or in a container of it: a program needs the glibc it was
built with, and `linux/check_deps.sh` stops the build when that is newer than 2.35. It bundles Clang / LLVM with the C
library's headers and GNU ld of a [Bootlin](https://toolchains.bootlin.com) toolchain, the libstdc++ of the system it is
built on, and Python 3.12
([python-build-standalone](https://github.com/astral-sh/python-build-standalone)). Downloads are checked against their
SHA-256 and cached in `linux/appimage/cache/`.
