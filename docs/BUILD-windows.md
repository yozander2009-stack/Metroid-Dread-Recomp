# Building on Windows

Players don't need this: download the release zip instead. This is for building the program from source.

## Repository layout

| path | what |
|---|---|
| `switchrecomp.py`, `codegen.py`, `a64.py`, `nxloader.py`, `metroid_perf.py` | SwitchRecomp: ARM64 → C translator (Apache-2.0) |
| `runtime/` | the runtime: kernel, services, GPU → OpenGL, audio, video, input |
| `runtime/dread_ui/` | launcher: `fe.cpp` (setup, Play, settings), `ov.cpp` (in-game menu), `ui.cpp` (theme, widgets, settings table) |
| `runtime/snxvk/` | ScarletNX's native Vulkan renderer (GPL-3.0) in `src_new/`, vendored, symbols prefixed `snxv_`; DLSS code in `src_new/nx/gpu/vk/dlss.c` |
| `dread/` | setup driver run by the program, patch set, RomFS manifest, release script, design notes |
| `third_party/imgui-1.92.5/` | Dear ImGui (MIT) |
| `linux/` | Linux and Steam Deck build ([linux.md](linux.md)) |

## What is in this repository

- Source code only, plus one prebuilt third-party static library, kept so the build doesn't need MSYS2:
  `runtime/vp9/win/libvpx.a` (libvpx 1.14.1, VP9 decoder only, build options in `runtime/vp9/README.txt`). Rebuild it
  from the upstream sources if you prefer.
- `.gitignore` keeps out toolchains, build output, EXEs, DLLs, archives and anything from a game folder.
- `dread/dread_v210_patches.json` holds only this project's own edits: for each patched file, the SHA-256 of the C
  that setup generates from the player's ExeFS, the line range to replace, and the replacement lines (frame pacing,
  vector growth, zlib, cutscene skip, cheats, ...). It contains no game code and no game data.
- `dread/romfs_v210.manifest` lists RomFS file names, sizes and SHA-1 hashes, used only to check the player's files.

## Toolchain

The toolchain is **not** in this repository: put your own downloads at these paths. GCC builds the EXE; Clang compiles
the game code, on the player's PC too: the release zip bundles Clang and Python for that, and no GCC.

- `gcc\` in the repository root: [winlibs](https://winlibs.com) GCC 14.2.0, UCRT, POSIX threads, x64
- `python\` in the repository root: Python 3.12 for Windows (the embeddable package is enough)
- glslang 16.6.0 (Vulkan SDK or KhronosGroup release) for the renderer's shaders: `GLSLANG=` or on PATH
- `clang\` in the repository root, or `SWR_RELEASE_CLANG=<folder>`: [llvm-mingw](https://github.com/mstorsjo/llvm-mingw)
  (UCRT, x86_64). The game compiler: needed to run setup from the repository and to pack a release, which bundles it.

## Build

`build.bat` checks for the tools and runs the steps below (`build.bat release X.Y.Z` also packs a release):

```
python\python.exe work-profiler\build_imgui.py
set GLSLANG=<path to glslang.exe 16.6.0> && python\python.exe work-profiler\build_snxvk2.py
set SWR_RELEASE=1&& set SWR_VERSION=X.Y.Z&& python\python.exe switchrecomp.py --build-runtime --cc gcc
python\python.exe dread\make_release.py release <empty folder> --version X.Y.Z --exe bin\runtime_win64_win32.exe
```

`SWR_VERSION` is the number in the EXE's Properties; `make_release.py` stops when it isn't the release's. Without it
the EXE says "development build".

The release step also needs `redist\zlib1.dll` (zlib 1.4, x64), `redist\SDL3.dll` and `redist\libusb-1.0.dll` (the
DLLs the game ships beside it) and `redist\libusb-1.0.30.tar.bz2` (libusb's source, shipped for its LGPL). They are not
in this repository: `runtime/sdl3/README.txt` has the downloads, hashes and the SDL3 build (with libusb), and
`work-profiler/build_zlib.py` makes `zlib1.dll` from zlib's official source with the Clang above. `redist\renhdrum.dll`
(HD rumble) is RenHDrum's own release file, named with its hash in `runtime/renhdrum/README.txt`. zlib:

```
python\python.exe work-profiler\build_zlib.py <path to zlib-1.4.tar.gz>
```

A release must attach `update.txt`, `update-<version>.zip` and `clang-<version>.zip` (made by `make_release.py`) along
with the zip, or installed copies won't see the update. Once the project has a signing key, `update.txt.sig` too
([UPDATER.md](UPDATER.md#signed-updates)).
