#!/bin/bash
# Linux build: the AppImage, one file that sets up, configures and runs the game like the Windows EXE. Inside: the runtime
# with the Play / setup screens, the recompiler (the Python scripts, patches and RomFS manifest), Clang (the official
# LLVM build, with the C library and linker of a Bootlin toolchain) and Python (python-build-standalone), so the player
# needs none of them. No game files inside.
# The game is installed in ~/.local/share/MetroidDreadRecomp (METROID_DREAD_HOME moves it), see appimage/AppRun.
# Downloads are checked against the SHA-256 below (appimagetool: env.sh) and kept in linux/appimage/cache.
# Output: linux/dist/Metroid_Dread-x86_64.AppImage, and linux/dist/update-linux.txt for the in-game updater
# (dread_ui/fe_update_linux.cpp). VERSION=x.y.z names the release (default: 0.0.0-dev); publish both files as release
# assets of tag vVERSION (TAG=... otherwise). With a public key in dread_ui/fe_sign.h, update-linux.txt.sig too
# (docs/UPDATER.md, Signed updates).
# Build it on Ubuntu 22.04 (or in a container of it): the programs need the glibc of the system they are built on, and
# check_deps.sh stops here when that is newer than docs/linux.md says.
set -e -o pipefail
source "$(dirname "$(readlink -f "$0")")/env.sh"
need curl "curl"; need "$PY" "python3"
need desktop-file-validate "desktop-file-utils (appimagetool makes no AppImage without it, and says nothing)"
need file "file (appimagetool needs it)"
C="$CACHE"; A="$W/linux/appimage/AppDir"; R="$A/usr/share/metroid-dread/recompiler"
OUT="$W/linux/dist/Metroid_Dread-x86_64.AppImage"
GCC_URL=https://toolchains.bootlin.com/downloads/releases/toolchains/x86-64/tarballs/x86-64--glibc--stable-2025.08-1.tar.xz   # glibc 2.41, GNU ld; its GCC 14.3.0 is not used
GCC_SHA=760acd5c3159448b618e237b61935335baada74fe0cdc0d7611826cb49b41c8c
PY_URL=https://github.com/astral-sh/python-build-standalone/releases/download/20261009/cpython-3.12.15%2B20261009-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz
PY_SHA=ffa8f85f1b56e88b687f08d743d817015524b86a9365fd921243132b80f1a36d
LLVM_URL=https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.4/LLVM-23.1.4-Linux-X64.tar.xz   # 1.9 GB, kept in the cache
LLVM_SHA=25d814fda50d5fb0084b42be09605d8b1595d49d5e2e03a3345d7e112ff6f9f3
# SDL3 (controllers, sound; video/OpenGL support built in for the Linux game window on Wayland/X11 with HDR) with libusb
# (Switch 2 controllers over USB, GitHub #64), built here: the systems' SDL is often older than 3.4, built without
# libusb or without video
SDL_URL=https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
SDL_SHA=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
USB_URL=https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2
USB_SHA=fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf
# RenHDrum 0.9.1 (HD rumble, MIT or Apache-2.0): its own Linux library, see runtime/renhdrum/README.txt
REN_URL=https://github.com/trzz1214/RenHDrum/releases/download/v0.9.1/librenhdrum-linux-x64.so
REN_SHA=1f0c099bd1eab0a6c5da78a65486fbaf2d2164c90256fd4879e571d2e352d391

fetch gcc.tar.xz "$GCC_URL" "$GCC_SHA"
fetch python.tar.gz "$PY_URL" "$PY_SHA"
fetch_appimagetool
fetch llvm.tar.xz "$LLVM_URL" "$LLVM_SHA"
fetch SDL3-3.4.22.tar.gz "$SDL_URL" "$SDL_SHA"
fetch libusb-1.0.30.tar.bz2 "$USB_URL" "$USB_SHA"
fetch librenhdrum-0.9.1.so "$REN_URL" "$REN_SHA"

# the runtime as released on Windows (SWR_RELEASE: no frame generation, no DLSS notes), with the front end
# renderer=vulkan_native: ScarletNX's renderer (GPL-3.0, its source is in runtime/snxvk), built without DLSS
need "$(command -v glslang || command -v glslangValidator || echo glslang)" "glslang-tools"
"$PY" "$W/work-profiler/build_snxvk2.py" | tail -1
SWR_RELEASE=1 bash "$W/linux/setup_and_build_runtime.sh" > /dev/null
grep -qa "FIRST-TIME SETUP" "$RUNTIME" || { echo "error: the runtime was built without the front end (SWR_NO_LINUX_FRONTEND?)" >&2; exit 1; }

# libusb 1.0.30 (LGPL-2.1, no udev: hotplug by netlink) and SDL3 3.4.22 (zlib) using it, built once into the cache.
# SDL loads libusb itself (SDL_HIDAPI_LIBUSB_SHARED); the runtime loads both from the game's lib/ folder (sdl3.c).
# SDL video is built in for the Linux game window of both renderers on Wayland (X11 fallback): its Vulkan surface with HDR display
# info: Wayland, X11, EGL/GL, xkbcommon and libdecor are loaded at run time, so libSDL3.so.0 links only
# libc/libm. Optional backends that depend on host packages are pinned off for the same SDL everywhere; the ones the
# runtime needs are checked in SDL_build_config.h below. The cache directory has -video: an older cached build has
# SDL_VIDEO off.
# RenHDrum's three SDL patches (runtime/sdl3/patches, zlib): finer HD rumble on Switch Pro Controllers, and any on the
# Switch 2 Pro Controller, whose raw reports plain SDL refuses.
need patch "patch"; need pkg-config "pkg-config (pkgconf)"; need cmake "cmake"; need ninja "ninja-build"; need readelf "binutils"
SL="$C/sdl3-3.4.22-usb1.0.30-video-ren1"
if [ ! -f "$SL/lib/libSDL3.so.0" ] || [ ! -f "$SL/lib/libusb-1.0.so.0" ]; then
  rm -rf "$C/sdlb"; mkdir -p "$C/sdlb"
  tar -xjf "$C/libusb-1.0.30.tar.bz2" -C "$C/sdlb"; tar -xzf "$C/SDL3-3.4.22.tar.gz" -C "$C/sdlb"
  for p in "$W"/runtime/sdl3/patches/*.patch; do patch -s -p1 -d "$C/sdlb/SDL3-3.4.22" < "$p"; done
  ( cd "$C/sdlb/libusb-1.0.30" && ./configure --prefix="$SL" --disable-static --disable-udev -q && make -s -j"$(nproc)" && make -s install )
  PKG_CONFIG_PATH="$SL/lib/pkgconfig" cmake -S "$C/sdlb/SDL3-3.4.22" -B "$C/sdlb/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$SL" -DCMAKE_INSTALL_LIBDIR=lib -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF \
    -DSDL_EXAMPLES=OFF -DSDL_HIDAPI=ON -DSDL_HIDAPI_LIBUSB=ON -DSDL_HIDAPI_LIBUSB_SHARED=ON -DSDL_VIDEO=ON -DSDL_RENDER=OFF -DSDL_GPU=OFF \
    -DSDL_VULKAN=ON -DSDL_WAYLAND=ON -DSDL_WAYLAND_SHARED=ON -DSDL_WAYLAND_LIBDECOR=ON -DSDL_WAYLAND_LIBDECOR_SHARED=ON \
    -DSDL_X11=ON -DSDL_X11_SHARED=ON -DSDL_OPENGL=ON -DSDL_OPENGLES=OFF \
    -DSDL_KMSDRM=OFF -DSDL_DBUS=OFF -DSDL_IBUS=OFF -DSDL_FRIBIDI=OFF -DSDL_LIBTHAI=OFF -DSDL_JACK=OFF -DSDL_SNDIO=OFF \
    -DSDL_CAMERA=OFF -DSDL_DIALOG=OFF -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_ALSA=ON -DSDL_PULSEAUDIO=ON -DSDL_PIPEWIRE=ON > "$C/sdlb/cmake.txt"
  CFG=$(find "$C/sdlb/build" -name SDL_build_config.h | head -n 1)
  for d in SDL_VIDEO_DRIVER_WAYLAND SDL_VIDEO_DRIVER_X11 SDL_VIDEO_VULKAN SDL_VIDEO_OPENGL SDL_VIDEO_OPENGL_EGL SDL_VIDEO_OPENGL_GLX; do
    grep -q "^#define $d 1$" "$CFG" || { echo "error: SDL3 was configured without $d: install the Wayland/X11/EGL build packages (bash linux/install_deps.sh)" >&2; exit 1; }
  done
  for d in SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_EGL SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_CURSOR \
           SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_XKBCOMMON SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_LIBDECOR SDL_VIDEO_DRIVER_X11_DYNAMIC; do
    grep -q "^#define $d \"" "$CFG" || { echo "error: SDL3 was built without $d: install the Wayland/X11/libdecor build packages (bash linux/install_deps.sh)" >&2; exit 1; }
  done
  for d in SDL_VIDEO_DRIVER_X11_XCURSOR SDL_VIDEO_DRIVER_X11_XDBE SDL_VIDEO_DRIVER_X11_XFIXES SDL_VIDEO_DRIVER_X11_XINPUT2 \
           SDL_VIDEO_DRIVER_X11_XRANDR SDL_VIDEO_DRIVER_X11_XSCRNSAVER SDL_VIDEO_DRIVER_X11_XSHAPE SDL_VIDEO_DRIVER_X11_XSYNC \
           SDL_VIDEO_DRIVER_X11_XTEST; do
    grep -q "^#define $d 1$" "$CFG" || { echo "error: SDL3 was built without $d: install the X11 extension build packages (bash linux/install_deps.sh)" >&2; exit 1; }
  done
  grep -q "^#define HAVE_LIBUSB 1$" "$CFG" && grep -q "^#define SDL_LIBUSB_DYNAMIC \"" "$CFG" || { echo "error: SDL3 was built without libusb (Switch 2 controllers over USB)" >&2; exit 1; }
  for d in SDL_AUDIO_DRIVER_ALSA SDL_AUDIO_DRIVER_PULSEAUDIO SDL_AUDIO_DRIVER_PIPEWIRE; do
    grep -q "^#define $d 1$" "$CFG" || { echo "error: SDL3 was built without $d: install the audio build packages (bash linux/install_deps.sh)" >&2; exit 1; }
  done
  for d in SDL_AUDIO_DRIVER_ALSA_DYNAMIC SDL_AUDIO_DRIVER_PULSEAUDIO_DYNAMIC SDL_AUDIO_DRIVER_PIPEWIRE_DYNAMIC; do
    grep -q "^#define $d \"" "$CFG" || { echo "error: SDL3 was built without $d (static audio libraries)" >&2; exit 1; }
  done
  cmake --build "$C/sdlb/build" > /dev/null
  cmake --install "$C/sdlb/build" > /dev/null
  strip --strip-unneeded "$SL/lib/libSDL3.so.0" "$SL/lib/libusb-1.0.so.0"
  grep -qa SDL_HDRumbleSetNoQueueBluetooth "$SL/lib/libSDL3.so.0" || { echo "error: SDL3 was built without RenHDrum's patches" >&2; exit 1; }
  NEED=$(readelf -dW "$SL/lib/libSDL3.so.0" | grep '(NEEDED)' | grep -vE '\[(libc|libm)\.so\.6\]' || true)
  [ -z "$NEED" ] || { echo "error: libSDL3.so.0 links system libraries at build time instead of loading them at run time: $NEED" >&2; exit 1; }
  cp "$C/sdlb/SDL3-3.4.22/LICENSE.txt" "$SL/LICENSE-SDL3.txt"; cp "$C/sdlb/libusb-1.0.30/COPYING" "$SL/LICENSE-libusb.txt"
  rm -rf "$C/sdlb"
fi

rm -rf "$A"; mkdir -p "$A/usr/bin" "$A/usr/lib" "$R/dread" "$R/runtime" "$R/linux" "$A/usr/share/metroid-dread/licenses"
cp "$RUNTIME" "$A/usr/bin/metroid-dread"
cp -L "$SL/lib/libSDL3.so.0" "$SL/lib/libusb-1.0.so.0" "$A/usr/lib/"   # AppRun copies them to the game's lib/
cp "$C/librenhdrum-0.9.1.so" "$A/usr/lib/librenhdrum.so"   # and this one next to the program, where RenHDrum's bridge looks
bash "$W/linux/check_deps.sh" "$A/usr/bin/metroid-dread" "$A/usr/lib/libSDL3.so.0" "$A/usr/lib/libusb-1.0.so.0" "$A/usr/lib/librenhdrum.so"
cp "$W/dread/pipeline_recipes_shipped.bin" "$W/dread/pipeline_recipes_layouts.bin" "$A/usr/share/metroid-dread/"   # Native Vulkan's pipeline list (AppRun)
# the recompiler, laid out as dread_setup.py expects it (as in the Windows release's recompiler folder)
cp "$W"/{switchrecomp,codegen,a64,nxloader,metroid_perf}.py "$W/dread/dread_setup.py" "$R/"
# moving the installation to another folder (Play screen MOVE): outside the recompiler, whose hash means "rebuild"
cp "$W/linux/move_install.py" "$A/usr/share/metroid-dread/"
cp "$W/dread/dread_v210_patches.json" "$W/dread/romfs_v210.manifest" "$W/dread/randovania.py" "$W/dread/plugin_hooks.py" "$R/dread/"   # get_clang.py is for Windows: Clang is always in the AppImage
cp "$W/runtime/cpu.h" "$W/runtime/cpu_helpers.c" "$R/runtime/"
mkdir -p "$R/runtime/plugin"; cp "$W/runtime/plugin/swr_plugin.h" "$R/runtime/plugin/"   # code mods build against it (as on Windows)
cp "$W/linux/lx_compat.h" "$R/linux/"
LIC="$A/usr/share/metroid-dread/licenses"
copy_licenses "$LIC"
cp "$SL/LICENSE-SDL3.txt" "$SL/LICENSE-libusb.txt" "$LIC/"; cp "$C/libusb-1.0.30.tar.bz2" "$LIC/"   # LGPL: libusb's source with it

# Clang: the compiler binary and its own headers only (the LLVM package is 1.9 GB), and beside it what C needs to compile
# and link the same way on every distribution: the C library's headers and link files, the startup files, libgcc and the
# GNU linker, from the Bootlin toolchain (its GCC is not used and stays out). clang-23 itself needs libstdc++ from GCC 12
# or newer: this system's libstdc++, libgcc_s and zlib go into clang/lib, where it looks first ($ORIGIN/../lib), so it
# starts on every system whose glibc is new enough for the game (check_deps.sh)
echo "unpacking Clang"
CL="$R/clang"; T=x86_64-buildroot-linux-gnu; GV=14.3.0; B=$(mktemp -d)
mkdir -p "$CL/lib/gcc/$T/$GV" "$CL/$T/sysroot/usr/lib" "$CL/$T/sysroot/lib"
tar -xJf "$C/llvm.tar.xz" -C "$CL" --strip-components=1 --wildcards '*/bin/clang-23' '*/lib/clang/23/include/*' \
    '*/include/llvm/Support/LICENSE.TXT'
mv "$CL/include/llvm/Support/LICENSE.TXT" "$CL/LICENSE.TXT"; rm -rf "$CL/include"
tar -xf "$C/gcc.tar.xz" -C "$B" --strip-components=1
"$B/bin/$T-strip" --strip-unneeded "$CL/bin/clang-23"
cp "$B/bin/$T-ld" "$CL/bin/ld"; "$B/bin/$T-strip" --strip-unneeded "$CL/bin/ld"
cp "$B/lib/gcc/$T/$GV"/{crtbegin,crtbeginS,crtend,crtendS}.o "$B/lib/gcc/$T/$GV"/libgcc{,_eh}.a "$CL/lib/gcc/$T/$GV/"
cp -L "$B/$T/sysroot/lib/libgcc_s.so.1" "$CL/lib/gcc/$T/$GV/libgcc_s.so"
S="$B/$T/sysroot"; ln -s lib "$CL/$T/sysroot/lib64"; ln -s lib "$CL/$T/sysroot/usr/lib64"
cp -r "$S/usr/include" "$CL/$T/sysroot/usr/"; rm -rf "$CL/$T/sysroot/usr/include"/{c++,drm,rdma,sound}
cp "$S/usr/lib"/{crt1,Scrt1,crti,crtn}.o "$S/usr/lib"/lib{c,m}.so "$S/usr/lib"/lib{c_nonshared,dl,pthread,rt}.a "$CL/$T/sysroot/usr/lib/"
cp -L "$S/lib"/{libc.so.6,libm.so.6,libmvec.so.1,ld-linux-x86-64.so.2} "$CL/$T/sysroot/lib/"
rm -rf "$B"
for l in libstdc++.so.6 libgcc_s.so.1 libz.so.1; do
  f=$(ldconfig -p | awk -v l="$l" '$1==l && /x86-64/ {print $NF; exit}')
  [ -n "$f" ] || { echo "error: $l not found on this system" >&2; exit 1; }
  cp -L "$f" "$CL/lib/"
done
cat > "$CL/bin/clang" <<'EOF'
#!/bin/sh
# Clang with the C library, startup files and linker beside it, so the game code doesn't depend on the system's
# development packages
R="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"; T=x86_64-buildroot-linux-gnu
exec "$R/bin/clang-23" --target=$T --gcc-toolchain="$R" --sysroot="$R/$T/sysroot" --ld-path="$R/bin/ld" -Qunused-arguments "$@"
EOF
chmod +x "$CL/bin/clang"
bash "$W/linux/check_deps.sh" "$CL/bin/clang-23" "$CL/bin/ld" "$CL/lib"/lib{stdc++.so.6,gcc_s.so.1,z.so.1}
cp "$CL/LICENSE.TXT" "$LIC/LICENSE-LLVM.txt"
cat > "$LIC/LICENSE-compiler-parts.txt" <<'EOF'
Beside Clang / LLVM (LICENSE-LLVM.txt), the compiler folder inside the AppImage has:
- GNU ld from GNU binutils: GPL-3.0 (LICENSE-GPL-3.0.txt)
- the headers, startup and link files of the GNU C library: LGPL-2.1 (the text in LICENSE-libusb.txt), with the Linux
  kernel's user-space headers (GPL-2.0 with the Linux syscall note)
- libgcc, its startup files and libstdc++ from GCC: GPL-3.0 with the GCC runtime library exception
- zlib: zlib licence
Built by Bootlin (https://toolchains.bootlin.com, x86-64 glibc stable 2025.08-1, where their sources are listed), except
libstdc++, libgcc_s.so.1 and zlib in clang/lib: Ubuntu 22.04 (https://packages.ubuntu.com, sources there).
EOF

# Python: the standard library dread_setup.py and SwitchRecomp use (no Tk, IDLE, tests, pip)
echo "unpacking Python"
tar -xzf "$C/python.tar.gz" -C "$R"
( cd "$R/python"
  rm -rf include share lib/pkgconfig lib/itcl* lib/tcl* lib/tk* lib/thread* lib/libtcl* lib/libtk*
  cd lib/python3.12 && rm -rf test idlelib tkinter turtledemo ensurepip venv lib2to3 pydoc_data site-packages/* lib-dynload/_tkinter* config-3.12-* )

# the compiler must still build and link the game's C, and Python run the recompiler
T=$(mktemp -d)
printf 'unsigned long GetEnvironmentVariableA(const char*,char*,unsigned long);\nint f(void){ char b[8]; return (int)GetEnvironmentVariableA("X",b,8); }\n' > "$T/t.c"
"$CL/bin/clang" -O2 -fPIC -fvisibility=hidden -I "$R/runtime" -include "$R/linux/lx_compat.h" -c "$T/t.c" -o "$T/t.o"
"$CL/bin/clang" -shared -o "$T/t.so" "$T/t.o" -lm -ldl
"$R/python/bin/python3" -I -c "import hashlib, json, zipfile, concurrent.futures, argparse, struct; import sys; sys.path.insert(0, '$R'); import switchrecomp; from dread import plugin_hooks, randovania"   # what dread_setup.py imports
rm -rf "$T" "$R/__pycache__" "$R/dread/__pycache__"

# the updater's record of this build: version, release tag, and a hash over the recompiler (not Clang or Python), whose
# change means the game code must be rebuilt after an update
VERSION=${VERSION:-0.0.0-dev}; TAG=${TAG:-v$VERSION}
RHASH=$( cd "$R" && find . -path ./clang -prune -o -path ./python -prune -o -type f -print | LC_ALL=C sort | xargs -d '\n' sha256sum | sha256sum | cut -c1-64 )
printf 'version %s\ntag %s\nrecompiler %s\n' "$VERSION" "$TAG" "$RHASH" > "$A/usr/share/metroid-dread/update.txt"

# desktop entry, icon (the 256 px PNG inside runtime/app.ico) and AppRun
cp "$W/linux/appimage/AppRun" "$A/AppRun"; chmod +x "$A/AppRun"
cp "$W/linux/appimage/metroid-dread.desktop" "$A/"
"$PY" -I - "$W/runtime/app.ico" "$A/metroid-dread.png" <<'EOF'
import struct, sys
d = open(sys.argv[1], 'rb').read(); n = struct.unpack_from('<HHH', d)[2]
best = max((struct.unpack_from('<BBBBHHII', d, 6 + 16 * i) for i in range(n)), key=lambda e: e[0] or 256)
open(sys.argv[2], 'wb').write(d[best[7]:best[7] + best[6]])
EOF
ln -sf metroid-dread.png "$A/.DirIcon"

mkdir -p "$(dirname "$OUT")"
du -sh "$R/clang" "$R/python" "$A"
ARCH=x86_64 "$C/appimagetool" --appimage-extract-and-run --no-appstream "$A" "$OUT"
ls -la "$OUT"
{ cat "$A/usr/share/metroid-dread/update.txt"
  printf 'package %s %s %s\n' "$(basename "$OUT")" "$(sha256sum "$OUT" | cut -c1-64)" "$(stat -c %s "$OUT")"; } > "$(dirname "$OUT")/update-linux.txt"
cat "$(dirname "$OUT")/update-linux.txt"
# signed when the project has a key (dread_ui/fe_sign.h): here if the private key is on this machine, else by hand
UL="$(dirname "$OUT")/update-linux.txt"; rm -f "$UL.sig"
if ! grep -qF 'UPDATE_KEYS[2][65] = {"", ""};' "$W/runtime/dread_ui/fe_sign.h"; then
  if [ -n "$SWR_UPDATE_KEY" ] || [ -f "$HOME/.metroid-dread-recomp/update.key" ]; then "$PY" "$W/dread/sign_update.py" sign "$UL"
  else echo "NOT SIGNED: installed copies refuse this update until 'dread/sign_update.py sign update-linux.txt' has run where the private key is, and its .sig is published too" >&2; fi
fi
