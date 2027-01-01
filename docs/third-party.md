# Credits and licenses

## People
- **yozander2009-stack**: project lead, testing and direction.
- **Claude** (Anthropic): AI pair programmer: runtime fixes and performance work, the launcher and in-game menu,
  setup, the Linux build, testing and documentation.
- **DaniSald**: Linux build, Linux keyboard and mouse, Z-57 at 16:10.
- **ignaciotapie**: ultrawide pop-in fix.
- **theboy181**: 60 FPS cutscenes, 21:9 and other Dread patches
  ([switch-ptchtxt-mods](https://github.com/theboy181/switch-ptchtxt-mods)); 21:9 commissioned by Nikorasu081.
- **JumpmanClub Brasil**: Brazilian Portuguese fan translation: MrVtR (Vitor Ribeiro), translator, romhacker and
  proofreader; CaninosVermelhos (Philipe Rodrigues), Davi Prado and hhgo cb, translators; EsaanAlencar, proofreader.
- **Hesham**: Arabic fan translation (Metroid Dread - Arabic).
- **Krydar, Nova77, xSeRosiSx**: Xbox, PS4 and PS5 button-icon mods (downloaded from GameBanana on request), with
  PlayStation art from Xelu's FREE Controller Prompts.
- **Smashicons (Flaticon)**: the program icon, [Metroid icon](https://www.flaticon.com/free-icons/metroid) (Flaticon
  licence, free with attribution).

## Code this builds on
| Project | Use | License |
|---|---|---|
| SwitchRecomp by MZ Labs | the recompiler and runtime | Apache-2.0 (credit and NOTICE.txt kept) |
| ScarletNX | Native Vulkan renderer, Maxwell to SPIR-V shader translation | GPL-3.0 |
| [Open Dread Rando](https://github.com/randovania/open-dread-rando) | Randovania 2.1.0 executable patch definitions and controller-input replacement; the seed file redirection follows [open-dread-rando-exlaunch](https://github.com/randovania/open-dread-rando-exlaunch) (behaviour only, no code used) | GPL-3.0 |
| volk, Vulkan Memory Allocator | Native Vulkan renderer: loading Vulkan, GPU memory | MIT |
| xxHash | shader and pipeline cache keys | BSD |
| texture2ddecoder by K0lb3, FP16 | texture decoding | MIT |
| Dear ImGui | launcher and in-game menu | MIT |
| Intel XeGTAO | ambient occlusion, ported to GLSL | MIT |
| AMD FidelityFX FSR 1.0.2 (`runtime/fsr/fsr1.glsl`) | spatial upscaling, ported to GLSL | MIT |
| AMD FidelityFX SDK 1.1.4 (`runtime/fsr/ffx-sdk-1.1.4`), FSR 3 upscaler shaders only | temporal upscaling on Native Vulkan | MIT |
| [RenoDX](https://github.com/clshortfuse/renodx) | HDR: user colour grading, the Neutwo roll-off, ICtCp and HueICtCp hue correction, the Stockman-Sharpe LMS matrices of its PsychoV tone mapper, the hue-correction strength of its World of Tanks mod and the saturation (purity) of its Death Stranding 2 mod, ported to GLSL | MIT |
| Ryujinx | reverb port (audio) | MIT |
| SDL3 | controllers, Linux audio and the Linux window (Native Vulkan and OpenGL); built with Wayland/X11 video and OpenGL support, its 3.4.22 public headers vendored for the Linux window/HDR path; built with RenHDrum's three HD rumble patches by Three-Dola (`runtime/sdl3/patches`) | zlib |
| [RenHDrum](https://github.com/trzz1214/RenHDrum) by Three-Dola (`runtime/renhdrum`, and its library next to the game; libopus inside, BSD) | HD rumble: DualSense, Switch Pro, Switch 2 Pro, optionally Xbox and DualShock 4 | MIT or Apache-2.0 |
| libusb | Switch 2 controllers over USB (through SDL3) | LGPL-2.1 (source shipped beside it) |
| zlib | game-data decompression | zlib |
| libvpx | VP9 video | BSD |
| TweetNaCl by Bernstein, van Gastel, Janssen, Lange, Schwabe, Smetsers | checking the signature of updates (`runtime/ed25519/`) | public domain |
| Clang / LLVM (llvm-mingw on Windows) | bundled compiler | Apache-2.0 with LLVM exception |
| MinGW-w64 | C headers and import libraries for it (Windows) | ZPL / public domain / MIT-style |
| GNU C library, GNU ld, libgcc and libstdc++ | C headers, linker and runtime libraries for it (AppImage) | LGPL / GPL-3.0 / GPL-3.0 with runtime exception |
| Python | runs setup | PSF |
| [dread-decomp](https://github.com/var-flotsam/dread-decomp) by var-flotsam | game-function names, addresses and sizes for log and profile tools (`work-profiler/decomp_names.py`; no decompiled code) | MIT |

The Ryujinx and yuzu projects' public documentation of the Switch audio renderer and services was used as reference.

## License of the release
The released program is **GPL-3.0** (`LICENSE-GPL-3.0.txt`) because it contains the ScarletNX renderer. Each source
file keeps its own license; Apache-2.0 and MIT code is GPL-3.0-compatible. Full license texts ship in the `licenses`
folder next to the game.

NVIDIA DLAA and DLSS call NVIDIA's NGX through the graphics driver; no NVIDIA SDK code or header is compiled in, and NVIDIA's
`nvngx_dlss.dll` is never in this repository or the release. See [DLSS.md](../DLSS.md).

*Metroid Dread* is © Nintendo. This project is not affiliated with or endorsed by Nintendo.
