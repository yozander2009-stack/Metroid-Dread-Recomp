#!/bin/bash
# Linux build: the AppImage, one file that sets up, configures and runs the game like the Windows EXE. Inside: the runtime
# with the Play / setup screens, the recompiler (the Python scripts, patches and RomFS manifest), a relocatable GCC
# (Bootlin), Clang (the official LLVM build, using the GCC's C library and linker) and Python
# (python-build-standalone), so the player needs none of them. No game files inside.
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
GCC_URL=https://toolchains.bootlin.com/downloads/releases/toolchains/x86-64/tarballs/x86-64--glibc--stable-2025.08-1.tar.xz   # GCC 14.3.0, glibc 2.41
GCC_SHA=760acd5c3159448b618e237b61935335baada74fe0cdc0d7611826cb49b41c8c
PY_URL=https://github.com/astral-sh/python-build-standalone/releases/download/20261009/cpython-3.12.15%2B20261009-x86_64-unknown-linux-gnu-install_only_stripped.tar.gz
PY_SHA=ffa8f85f1b56e88b687f08d743d817015524b86a9365fd921243132b80f1a36d
LLVM_URL=https://github.com/llvm/llvm-project/releases/download/llvmorg-23.1.4/LLVM-23.1.4-Linux-X64.tar.xz   # 1.9 GB, kept in the cache
LLVM_SHA=25d814fda50d5fb0084b42be09605d8b1595d49d5e2e03a3345d7e112ff6f9f3
# SDL3 (controllers, sound) with libusb (Switch 2 controllers over USB, GitHub #64), built here: the systems' SDL is
# often older than 3.4 or built without libusb
SDL_URL=https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
SDL_SHA=60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
USB_URL=https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2
USB_SHA=fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf

fetch gcc.tar.xz "$GCC_URL" "$GCC_SHA"
fetch python.tar.gz "$PY_URL" "$PY_SHA"
fetch_appimagetool
fetch llvm.tar.xz "$LLVM_URL" "$LLVM_SHA"
fetch SDL3-3.4.22.tar.gz "$SDL_URL" "$SDL_SHA"
fetch libusb-1.0.30.tar.bz2 "$USB_URL" "$USB_SHA"

# the runtime as released on Windows (SWR_RELEASE: no frame generation, no DLSS notes), with the front end
# renderer=vulkan_native: ScarletNX's renderer (GPL-3.0, its source is in runtime/snxvk), built without DLSS
need "$(command -v glslang || command -v glslangValidator || echo glslang)" "glslang-tools"
"$PY" "$W/work-profiler/build_snxvk2.py" | tail -1
SWR_RELEASE=1 bash "$W/linux/setup_and_build_runtime.sh" > /dev/null
grep -qa "FIRST-TIME SETUP" "$RUNTIME" || { echo "error: the runtime was built without the front end (SWR_NO_LINUX_FRONTEND?)" >&2; exit 1; }

# libusb 1.0.30 (LGPL-2.1, no udev: hotplug by netlink) and SDL3 3.4.22 (zlib) using it, built once into the cache.
# SDL loads libusb itself (SDL_HIDAPI_LIBUSB_SHARED); the runtime loads both from the game's lib/ folder (sdl3.c)
need cmake "cmake"; need ninja "ninja-build"
SL="$C/sdl3-3.4.22-usb1.0.30"
if [ ! -f "$SL/lib/libSDL3.so.0" ] || [ ! -f "$SL/lib/libusb-1.0.so.0" ]; then
  rm -rf "$C/sdlb"; mkdir -p "$C/sdlb"
  tar -xjf "$C/libusb-1.0.30.tar.bz2" -C "$C/sdlb"; tar -xzf "$C/SDL3-3.4.22.tar.gz" -C "$C/sdlb"
  ( cd "$C/sdlb/libusb-1.0.30" && ./configure --prefix="$SL" --disable-static --disable-udev -q && make -s -j"$(nproc)" && make -s install )
  PKG_CONFIG_PATH="$SL/lib/pkgconfig" cmake -S "$C/sdlb/SDL3-3.4.22" -B "$C/sdlb/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$SL" -DCMAKE_INSTALL_LIBDIR=lib -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_TESTS=OFF \
    -DSDL_EXAMPLES=OFF -DSDL_HIDAPI=ON -DSDL_HIDAPI_LIBUSB=ON -DSDL_HIDAPI_LIBUSB_SHARED=ON -DSDL_VIDEO=OFF -DSDL_RENDER=OFF -DSDL_GPU=OFF \
    -DSDL_CAMERA=OFF -DSDL_DIALOG=OFF -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_ALSA=ON -DSDL_PULSEAUDIO=ON -DSDL_PIPEWIRE=ON > "$C/sdlb/cmake.txt"
  grep -q "HIDAPI_LIBUSB.*ON" "$C/sdlb/build/CMakeCache.txt" || { echo "error: SDL3 configured without libusb" >&2; exit 1; }
  cmake --build "$C/sdlb/build" > /dev/null && cmake --install "$C/sdlb/build" > /dev/null
  strip --strip-unneeded "$SL/lib/libSDL3.so.0" "$SL/lib/libusb-1.0.so.0"
  cp "$C/sdlb/SDL3-3.4.22/LICENSE.txt" "$SL/LICENSE-SDL3.txt"; cp "$C/sdlb/libusb-1.0.30/COPYING" "$SL/LICENSE-libusb.txt"
  rm -rf "$C/sdlb"
fi

rm -rf "$A"; mkdir -p "$A/usr/bin" "$A/usr/lib" "$R/dread" "$R/runtime" "$R/linux" "$A/usr/share/metroid-dread/licenses"
cp "$RUNTIME" "$A/usr/bin/metroid-dread"
cp -L "$SL/lib/libSDL3.so.0" "$SL/lib/libusb-1.0.so.0" "$A/usr/lib/"   # AppRun copies them to the game's lib/
bash "$W/linux/check_deps.sh" "$A/usr/bin/metroid-dread" "$A/usr/lib/libSDL3.so.0" "$A/usr/lib/libusb-1.0.so.0"
cp "$W/dread/pipeline_recipes_shipped.bin" "$W/dread/pipeline_recipes_layouts.bin" "$A/usr/share/metroid-dread/"   # Native Vulkan's pipeline list (AppRun)
# the recompiler, laid out as dread_setup.py expects it (as in the Windows release's recompiler folder)
cp "$W"/{switchrecomp,codegen,a64,nxloader,metroid_perf}.py "$W/dread/dread_setup.py" "$R/"
# moving the installation to another folder (Play screen MOVE): outside the recompiler, whose hash means "rebuild"
cp "$W/linux/move_install.py" "$A/usr/share/metroid-dread/"
cp "$W/dread/dread_v210_patches.json" "$W/dread/romfs_v210.manifest" "$W/dread/randovania.py" "$W/dread/plugin_hooks.py" "$R/dread/"
cp "$W/runtime/cpu.h" "$W/runtime/cpu_helpers.c" "$R/runtime/"
mkdir -p "$R/runtime/plugin"; cp "$W/runtime/plugin/swr_plugin.h" "$R/runtime/plugin/"   # code mods build against it (as on Windows)
cp "$W/linux/lx_compat.h" "$R/linux/"
LIC="$A/usr/share/metroid-dread/licenses"
copy_licenses "$LIC"
cp "$SL/LICENSE-SDL3.txt" "$SL/LICENSE-libusb.txt" "$LIC/"; cp "$C/libusb-1.0.30.tar.bz2" "$LIC/"   # LGPL: libusb's source with it

# GCC: only what compiling and linking C needs (no C++, gdb and its Python, sanitizers, docs)
echo "unpacking GCC"
mkdir -p "$R/gcc"; tar -xf "$C/gcc.tar.xz" -C "$R/gcc" --strip-components=1
( cd "$R/gcc"
  T=x86_64-buildroot-linux-gnu; L=libexec/gcc/$T/14.3.0
  rm -rf share lib/python3* lib/libpython* bin/*gdb* bin/*gcov* bin/*lto-dump* bin/*c++* bin/*g++* bin/*gfortran* relocate-sdk.sh
  rm -rf $L/cc1plus $L/lto1 $L/g++-mapper-server $L/plugin $L/install-tools
  rm -rf $T/sysroot/usr/share $T/sysroot/usr/bin $T/sysroot/usr/sbin $T/sysroot/sbin $T/sysroot/usr/libexec
  rm -f $T/lib64/lib{asan,hwasan,lsan,tsan,ubsan,stdc++,stdc++fs,supc++,gfortran}* $T/sysroot/usr/lib/lib{asan,hwasan,lsan,tsan,ubsan,stdc++,stdc++fs,supc++,gfortran}*
  rm -f $T/sysroot/usr/lib/libc.a $T/sysroot/usr/lib/libm-2.*.a $T/sysroot/usr/lib/libmvec.a
  rm -rf $T/sysroot/usr/include/c++ include/c++ )
# Clang: the compiler binary and its own headers only (the LLVM package is 1.9 GB). It compiles against the bundled GCC's
# C library and startup files and links with its GNU ld, so the game code is built the same way on every distribution.
# Setup uses it when it runs here (it needs libstdc++ from GCC 12 or newer on the system), else GCC (dread_setup.py)
echo "unpacking Clang"
mkdir -p "$R/clang"
tar -xJf "$C/llvm.tar.xz" -C "$R/clang" --strip-components=1 --wildcards '*/bin/clang-23' '*/lib/clang/23/include/*' \
    '*/include/llvm/Support/LICENSE.TXT'
mv "$R/clang/include/llvm/Support/LICENSE.TXT" "$R/clang/LICENSE.TXT"; rm -rf "$R/clang/include"
"$R/gcc/bin/x86_64-buildroot-linux-gnu-strip" --strip-unneeded "$R/clang/bin/clang-23"
cat > "$R/clang/bin/clang" <<'EOF'
#!/bin/sh
# Clang with the bundled GCC's C library, startup files and linker (recompiler/gcc), so the game code doesn't depend on
# the system's development packages
R="$(cd "$(dirname "$(readlink -f "$0")")/../.." && pwd)"; T=x86_64-buildroot-linux-gnu
exec "$R/clang/bin/clang-23" --target=$T --gcc-toolchain="$R/gcc" --sysroot="$R/gcc/$T/sysroot" \
    --ld-path="$R/gcc/bin/$T-ld" -Qunused-arguments "$@"
EOF
chmod +x "$R/clang/bin/clang"
cp "$R/clang/LICENSE.TXT" "$LIC/LICENSE-LLVM.txt"

# Python: the standard library dread_setup.py and SwitchRecomp use (no Tk, IDLE, tests, pip)
echo "unpacking Python"
tar -xzf "$C/python.tar.gz" -C "$R"
( cd "$R/python"
  rm -rf include share lib/pkgconfig lib/itcl* lib/tcl* lib/tk* lib/thread* lib/libtcl* lib/libtk*
  cd lib/python3.12 && rm -rf test idlelib tkinter turtledemo ensurepip lib2to3 pydoc_data site-packages/* lib-dynload/_tkinter* config-3.12-* )

# the toolchain must still build and link the game's C, and Python run the recompiler
GCC_BIN="$R/gcc/bin/x86_64-buildroot-linux-gnu-gcc"; T=$(mktemp -d)
printf 'unsigned long GetEnvironmentVariableA(const char*,char*,unsigned long);\nint f(void){ char b[8]; return (int)GetEnvironmentVariableA("X",b,8); }\n' > "$T/t.c"
"$GCC_BIN" -O2 -fPIC -fvisibility=hidden -I "$R/runtime" -include "$R/linux/lx_compat.h" -c "$T/t.c" -o "$T/t.o"
"$GCC_BIN" -shared -o "$T/t.so" "$T/t.o" -lm -ldl
CL_BIN="$R/clang/bin/clang"
"$CL_BIN" -O2 -fPIC -fvisibility=hidden -I "$R/runtime" -include "$R/linux/lx_compat.h" -c "$T/t.c" -o "$T/c.o"
"$CL_BIN" -shared -o "$T/c.so" "$T/c.o" -lm -ldl
"$R/python/bin/python3" -I -c "import hashlib, json, zipfile, concurrent.futures, argparse, struct; import sys; sys.path.insert(0, '$R'); import switchrecomp; from dread import plugin_hooks, randovania"   # what dread_setup.py imports
rm -rf "$T" "$R/__pycache__" "$R/dread/__pycache__"

# the updater's record of this build: version, release tag, and a hash over the recompiler (not GCC or Python), whose
# change means the game code must be rebuilt after an update
VERSION=${VERSION:-0.0.0-dev}; TAG=${TAG:-v$VERSION}
RHASH=$( cd "$R" && find . -path ./gcc -prune -o -path ./clang -prune -o -path ./python -prune -o -type f -print | LC_ALL=C sort | xargs -d '\n' sha256sum | sha256sum | cut -c1-64 )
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
du -sh "$R/gcc" "$R/clang" "$R/python" "$A"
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
