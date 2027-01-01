#!/bin/bash
# Linux build: shared settings, sourced by the other scripts. Everything stays inside the repository (as on Windows):
#   bin/runtime_linux              the runtime                      (setup_and_build_runtime.sh)
#   games/Metroid Dread*           the installed game folder        (setup_game.sh)
#   linux/test/                    test copies of the game folder   (make_test_game.sh)
# SWR_GAMES and SWR_TEST move the last two (for example to a bigger disk).
W=${SWR_ROOT:-$(cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.." && pwd)}   # the repository (this script is in linux/)
NAME="Metroid Dread"
RUNTIME="$W/bin/runtime_linux"
GAMES=${SWR_GAMES:-$W/games}
TEST=${SWR_TEST:-$W/linux/test}
CODE_SO="$GAMES/${NAME}_code.so"
PY=${PYTHON:-python3}

need() {   # need CMD PACKAGE-HINT: stop with a clear message when a tool is missing
  command -v "$1" > /dev/null 2>&1 || { echo "error: '$1' not found. Install it first (bash linux/install_deps.sh): $2" >&2; exit 1; }
}

CACHE="$W/linux/appimage/cache"   # the AppImage scripts' downloads
fetch() {   # fetch FILE URL [SHA256]
  local f="$CACHE/$1"
  mkdir -p "$CACHE"
  if [ -n "$3" ] && [ -f "$f" ] && ! echo "$3  $f" | sha256sum -c --quiet - 2>/dev/null; then rm -f "$f"; fi
  [ -f "$f" ] || { echo "downloading $1"; curl -fL --retry 3 -o "$f.part" "$2" && mv "$f.part" "$f"; }
  [ -z "$3" ] || echo "$3  $f" | sha256sum -c --quiet - || { echo "error: $1 does not match its SHA-256" >&2; exit 1; }
}
fetch_appimagetool() {   # both AppImages are packed with the same, checked version
  fetch appimagetool https://github.com/AppImage/appimagetool/releases/download/1.9.1/appimagetool-x86_64.AppImage \
    ed4ce84f0d9caff66f50bcca6ff6f35aae54ce8135408b3fa33abfc3cb384eb0
  chmod +x "$CACHE/appimagetool"
}

# copy_licenses DIR: the licence texts of everything built into the Linux runtime (dread/make_release.py LICENSES is the
# Windows list); the packages add those of what they ship beside it
copy_licenses() {
  local d="$W/runtime/snxvk/deps"
  mkdir -p "$1"
  cp "$W/LICENSE.txt" "$1/LICENSE-SwitchRecomp.txt"; cp "$W/NOTICE.txt" "$W/LICENSE-GPL-3.0.txt" "$1/"
  cp "$W/runtime/snxvk/NOTICE" "$1/NOTICE-ScarletNX.txt"
  cp "$W/third_party/imgui-1.92.5/LICENSE.txt" "$1/LICENSE-ImGui.txt"; cp "$W/runtime/vp9/LICENSE-libvpx.txt" "$1/"
  cp "$W/runtime/xegtao/LICENSE.txt" "$1/LICENSE-XeGTAO.txt"; cp "$W/runtime/ryujinx-reverb/LICENSE.txt" "$1/LICENSE-Ryujinx-reverb.txt"
  cp "$W/runtime/bcn/LICENSE_texture2ddecoder.txt" "$1/LICENSE-texture2ddecoder.txt"; cp "$W/runtime/bcn/LICENSE_fp16.txt" "$1/LICENSE-FP16.txt"
  cp "$d/volk-vulkan-sdk-1.4.363.0/LICENSE.md" "$1/LICENSE-volk.txt"; cp "$d/VulkanMemoryAllocator-3.4.0/LICENSE.txt" "$1/LICENSE-VulkanMemoryAllocator.txt"
  cp "$d/xxHash-0.8.3/LICENSE" "$1/LICENSE-xxHash.txt"; cp "$W/runtime/renodx/LICENSE.txt" "$1/LICENSE-RenoDX.txt"
  cp "$W/runtime/fsr/LICENSE-FSR1.txt" "$1/LICENSE-AMD-FSR1.txt"; cp "$W/runtime/fsr/ffx-sdk-1.1.4/LICENSE.txt" "$1/LICENSE-AMD-FidelityFX-SDK.txt"
  cp "$W/runtime/renhdrum/LICENSE-MIT" "$1/LICENSE-RenHDrum-MIT.txt"; cp "$W/runtime/renhdrum/LICENSE-APACHE" "$1/LICENSE-RenHDrum-Apache-2.0.txt"
  cp "$W/runtime/renhdrum/NOTICE" "$1/NOTICE-RenHDrum.txt"; cp "$W/runtime/renhdrum/LICENSE-opus.txt" "$1/LICENSE-libopus.txt"
}

# the tests run on the real GPU; SWR_SOFTGL=1 forces Mesa's software OpenGL (slow, but works without a 4.3 driver)
softgl() {
  if [ "${SWR_SOFTGL:-0}" = 1 ]; then export LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe; fi
}
