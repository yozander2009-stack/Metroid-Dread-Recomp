RenHDrum by Three-Dola (https://github.com/trzz1214/RenHDrum): HD rumble for DualSense, Switch Pro and Switch 2 Pro
Controllers, Xbox pads and DualShock 4. MIT or Apache-2.0, at your option (LICENSE-MIT, LICENSE-APACHE, NOTICE); its
library has libopus inside (BSD, LICENSE-opus.txt).

In this folder, unchanged from commit 97def2ab1636 (main right after 0.9.1, for its one-time audio start):
  renhdrum_recomp_bridge.c, .h, renhdrum_posix.h   integrations/recomp-c/bridge
  renhdrum.h                                       include
Nothing is taken from its GPL parts (the emulator and game patches under integrations/).

runtime/rumble_ren.c connects it to the game. The bridge loads the library from the game's own folder:
  redist/renhdrum.dll   4961f1d3d03e64c74fbb0905c4b96c677b0744475defee9678a7007993885bfc
    https://github.com/trzz1214/RenHDrum/releases/download/v0.9.1/renhdrum.dll
  librenhdrum.so        1f0c099bd1eab0a6c5da78a65486fbaf2d2164c90256fd4879e571d2e352d391  (linux/make_appimage.sh fetches it)
    https://github.com/trzz1214/RenHDrum/releases/download/v0.9.1/librenhdrum-linux-x64.so
Without it the built-in HD rumble (runtime/rumble_hd.c) plays. SWR_NO_RENHDRUM=1 does the same for a comparison.

Updating: take the four files from a newer release, both libraries with their SHA-256 (here, dread/make_release.py,
linux/make_appimage.sh), and run work-profiler/test_renhdrum.py.
