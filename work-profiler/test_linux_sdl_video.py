# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The AppImage's bundled SDL3 has video on (Wayland/X11/Vulkan/OpenGL), not just controllers and sound.

linux/make_appimage.sh must configure SDL3 with SDL_VIDEO=ON, the Wayland and X11 drivers (dynamically loaded) and
Vulkan and OpenGL, pin host-dependent optional backends off, keep the video-less cache directory from being reused, and stop the
build when SDL3's generated config lacks those backends, libusb or the dynamic ALSA/PulseAudio/PipeWire audio drivers.
linux/install_deps.sh installs the packages that build needs, including pkg-config and libdecor.
Run: python3 work-profiler/test_linux_sdl_video.py
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
app = (ROOT / 'linux/make_appimage.sh').read_text(encoding='utf-8')
deps = (ROOT / 'linux/install_deps.sh').read_text(encoding='utf-8')
readme = (ROOT / 'runtime/sdl3/README.txt').read_text(encoding='utf-8')

# SDL3 video is requested, with the dynamic Wayland/X11 backends and Vulkan; no silent video-less flags left
for flag in ('-DSDL_VIDEO=ON', '-DSDL_VULKAN=ON', '-DSDL_WAYLAND=ON', '-DSDL_WAYLAND_SHARED=ON',
             '-DSDL_WAYLAND_LIBDECOR=ON', '-DSDL_WAYLAND_LIBDECOR_SHARED=ON',
             '-DSDL_X11=ON', '-DSDL_X11_SHARED=ON', '-DSDL_OPENGL=ON'):
    assert flag in app, 'make_appimage.sh does not configure SDL3 with ' + flag
assert '-DSDL_VIDEO=OFF' not in app, 'make_appimage.sh still turns SDL3 video off'

# optional host-dependent backends are pinned off so everyone gets the same SDL
for flag in ('-DSDL_KMSDRM=OFF', '-DSDL_DBUS=OFF', '-DSDL_IBUS=OFF', '-DSDL_FRIBIDI=OFF',
             '-DSDL_LIBTHAI=OFF', '-DSDL_JACK=OFF', '-DSDL_SNDIO=OFF'):
    assert flag in app, 'make_appimage.sh does not pin ' + flag

# a cached SDL3 without video, or without runtime/sdl3/patches, must not be reused, and the patches must be in the result
assert 'SL="$C/sdl3-3.4.22-usb1.0.30-video-ren1"' in app, 'keep a separate SDL3 cache directory for the patched video build'
assert 'runtime/sdl3/patches' in app and 'SDL_HDRumbleSetNoQueueBluetooth' in app, 'make_appimage.sh does not apply or check the SDL3 patches'
assert len(list((ROOT / 'runtime/sdl3/patches').glob('*.patch'))) == 4, 'runtime/sdl3/patches is incomplete'

# the configure checks fail loudly when Wayland/X11/Vulkan, libusb or dynamic audio did not make it into SDL_build_config.h
one_macros = (
    'SDL_VIDEO_DRIVER_WAYLAND', 'SDL_VIDEO_DRIVER_X11', 'SDL_VIDEO_VULKAN',
    'SDL_VIDEO_OPENGL', 'SDL_VIDEO_OPENGL_EGL', 'SDL_VIDEO_OPENGL_GLX',
    'SDL_VIDEO_DRIVER_X11_XCURSOR', 'SDL_VIDEO_DRIVER_X11_XDBE', 'SDL_VIDEO_DRIVER_X11_XFIXES',
    'SDL_VIDEO_DRIVER_X11_XINPUT2', 'SDL_VIDEO_DRIVER_X11_XRANDR', 'SDL_VIDEO_DRIVER_X11_XSCRNSAVER',
    'SDL_VIDEO_DRIVER_X11_XSHAPE', 'SDL_VIDEO_DRIVER_X11_XSYNC', 'SDL_VIDEO_DRIVER_X11_XTEST',
    'HAVE_LIBUSB', 'SDL_AUDIO_DRIVER_ALSA', 'SDL_AUDIO_DRIVER_PULSEAUDIO', 'SDL_AUDIO_DRIVER_PIPEWIRE',
)
str_macros = (
    'SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC', 'SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_EGL',
    'SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_CURSOR', 'SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_XKBCOMMON',
    'SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_LIBDECOR', 'SDL_VIDEO_DRIVER_X11_DYNAMIC',
    'SDL_LIBUSB_DYNAMIC', 'SDL_AUDIO_DRIVER_ALSA_DYNAMIC',
    'SDL_AUDIO_DRIVER_PULSEAUDIO_DYNAMIC', 'SDL_AUDIO_DRIVER_PIPEWIRE_DYNAMIC',
)
for macro in one_macros + str_macros:
    assert macro in app, 'make_appimage.sh does not check ' + macro
assert '"HIDAPI_LIBUSB.*ON"' not in app, 'the CMakeCache libusb check only tests the requested option'
assert 'need pkg-config' in app, 'make_appimage.sh does not require pkg-config'
assert 'need readelf' in app, 'make_appimage.sh does not require readelf'
assert 'links system libraries at build time' in app, 'make_appimage.sh does not check libSDL3.so.0 NEEDED entries'

# run the production config-check block against generated SDL_build_config.h files: good passes, a missing macro fails
start = app.index('  CFG=$(find')
end = app.index('  cmake --build', start)
check_block = app[start:end]
with tempfile.TemporaryDirectory() as td:
    cfg = Path(td) / 'sdlb' / 'build' / 'include-config-release' / 'build_config' / 'SDL_build_config.h'
    cfg.parent.mkdir(parents=True)
    good = ''.join('#define %s 1\n' % m for m in one_macros)
    good += ''.join('#define %s "lib-%s.so.0"\n' % (m, m.lower()) for m in str_macros)
    env = dict(os.environ, C=td)
    cfg.write_text(good, encoding='utf-8')
    r = subprocess.run(['bash', '-c', check_block], env=env, capture_output=True, text=True)
    assert r.returncode == 0, 'good SDL_build_config.h rejected: ' + r.stderr
    for missing in ('SDL_VIDEO_DRIVER_WAYLAND', 'SDL_VIDEO_DRIVER_X11', 'SDL_VIDEO_VULKAN',
                    'SDL_VIDEO_OPENGL', 'SDL_VIDEO_OPENGL_EGL', 'SDL_VIDEO_OPENGL_GLX',
                    'HAVE_LIBUSB', 'SDL_LIBUSB_DYNAMIC', 'SDL_AUDIO_DRIVER_ALSA_DYNAMIC',
                    'SDL_VIDEO_DRIVER_X11_XINPUT2', 'SDL_VIDEO_DRIVER_WAYLAND_DYNAMIC_LIBDECOR'):
        bad = ''.join(l for l in good.splitlines(True) if (' %s 1\n' % missing) not in l and (' %s "' % missing) not in l)
        cfg.write_text(bad, encoding='utf-8')
        r = subprocess.run(['bash', '-c', check_block], env=env, capture_output=True, text=True)
        assert r.returncode != 0, 'config check accepted a header without ' + missing

# develop packages for SDL3 video and audio are installed by install_deps.sh
for pkg in ('pkg-config', 'libwayland-dev', 'libxkbcommon-dev', 'libegl1-mesa-dev', 'libdecor-0-dev', 'libxext-dev',
            'libasound2-dev', 'libpulse-dev', 'libpipewire-0.3-dev',
            'pkgconf-pkg-config', 'wayland-devel', 'libxkbcommon-devel', 'libdecor-devel',
            'alsa-lib-devel', 'pulseaudio-libs-devel', 'pipewire-devel',
            'pkgconf', 'wayland', 'libdecor', 'alsa-lib', 'libpulse', 'pipewire'):
    assert pkg in deps, 'install_deps.sh lacks SDL3 build package ' + pkg

assert 'SDL_VIDEO=ON' in readme and 'sdl3-3.4.22-usb1.0.30-video' in readme, 'runtime/sdl3/README.txt is out of date'
assert 'configure fails' not in readme, 'runtime/sdl3/README.txt claims SDL configure fails on missing backends'
assert 'SDL_build_config.h' in readme and 'readelf' in readme, 'runtime/sdl3/README.txt lacks the build checks'
print('Linux AppImage SDL3 video build configuration: PASS')
