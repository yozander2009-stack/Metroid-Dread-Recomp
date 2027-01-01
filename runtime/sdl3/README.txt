SDL3 3.4.22 (zlib licence, LICENSE-SDL3.txt) with libusb 1.0.30 (LGPL-2.1, LICENSE-libusb.txt): controllers on
Windows and Linux, sound on Linux, and the Linux game window for both renderers: Vulkan for renderer=vulkan_native,
OpenGL contexts for renderer=opengl (Wayland preferred, X11 fallback; X11/GLX remains the fallback if SDL video or its
OpenGL setup fails). SDL3 is built with video and OpenGL on Linux for this, including the compositor's HDR display
information. Loaded at run time by runtime/sdl3.c; the game runs without them
(Windows: XInput pads only; Linux: no controllers, no sound). libusb lets SDL3 talk to Switch 2 controllers over USB
(GitHub #64): they have no HID interface until a USB init sequence is sent. SDL loads libusb itself
(SDL_HIDAPI_LIBUSB_SHARED), so no program links it.

The public SDL3 3.4.22 headers are vendored unchanged under runtime/sdl3/include/SDL3 (from the same tarball, zlib
licence) so the runtime builds without SDL3 development headers on the machine: switchrecomp.py adds
runtime/sdl3/include to the compiler's include path. runtime/sdl3.c uses them for the dynamic video loader (window,
Vulkan surface, OpenGL contexts, events, HDR properties; loaded on first use apart from the gamepad symbols, so a
missing video or OpenGL symbol does not take controllers, audio or the other renderer down) and backend_linux.c uses
them for the Linux window.

Sources (SHA-256):
  SDL3-3.4.22.tar.gz        60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427
    https://github.com/libsdl-org/SDL/releases/download/release-3.4.22/SDL3-3.4.22.tar.gz
  libusb-1.0.30.tar.bz2     fea36f34f9156400209595e300840767ab1a385ede1dc7ee893015aea9c6dbaf
    https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.tar.bz2
  libusb-1.0.30.7z          7fb1dfec805b97983763d7d0ae244320da12add1003d4249c96cc4d586398c79
    https://github.com/libusb/libusb/releases/download/v1.0.30/libusb-1.0.30.7z (libusb's own Windows binaries)
    MinGW64/dll/libusb-1.0.dll  5bd409849825009b6fe25861a6147f76d256aab248f07049d78387e3bff12d94 (shipped unchanged)
(The official SDL3-3.4.22-win32-x64.zip, 274a51d0..., is built without libusb: not used.)

Patches (patches\, by Three-Dola, zlib licence; from RenHDrum 97def2ab1636, integrations/sdl3/sdl3-patches, unchanged):
  0001 and 0002: HD rumble on Switch Pro Controllers waits for an idle link, so it is finer and never blocks input.
  0003: the Switch 2 Pro Controller (USB) accepts raw HD rumble reports; plain SDL refuses them.
  0004 is this project's: it exports the three functions of 0002 from the shared library.
Both builds apply them in order:  patch -p1 -d SDL3-3.4.22 < patches/0001-hdrumble.patch  (then 0002, 0003, 0004)

Windows (redist\SDL3.dll, redist\libusb-1.0.dll, redist\libusb-1.0.30.tar.bz2 for make_release.py), built with the
w64devkit GCC in gcc\bin (cmake, ninja, dlltool):
  cmake -S SDL3-3.4.22 -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF \
    -DSDL_TEST_LIBRARY=OFF -DSDL_EXAMPLES=OFF -DSDL_HIDAPI=ON -DSDL_HIDAPI_LIBUSB=ON -DSDL_HIDAPI_LIBUSB_SHARED=ON \
    -DLibUSB_INCLUDE_PATH=<7z>/include -DLibUSB_LIBRARY=<7z>/MinGW64/static/libusb-1.0.dll.a
  cmake --build build; strip build/SDL3.dll
  Check: SDL3.dll does NOT import libusb-1.0.dll (objdump -p) and contains the string "libusb-1.0.dll".

Linux: linux/make_appimage.sh downloads both (hashes above), builds libusb (--disable-udev) and SDL3 (with
SDL_VIDEO=ON, Wayland and X11 shared, Vulkan, OpenGL/EGL/GLX, libdecor, libusb, ALSA/PulseAudio/PipeWire) into the cached
sdl3-3.4.22-usb1.0.30-video, and puts libSDL3.so.0 and libusb-1.0.so.0 in the AppImage; AppRun copies them to the
game's lib/ folder. libusb's source tarball ships in licenses (LGPL). SDL loads Wayland (libwayland-client,
wayland-egl, wayland-cursor), X11, xkbcommon, EGL/GL, libdecor and the audio libraries from the system at run time.
SDL's configure skips missing optional backends with a warning instead of failing, so make_appimage.sh checks the
generated SDL_build_config.h for the Wayland/X11/Vulkan/OpenGL, libusb and audio macros and checks with readelf that
libSDL3.so.0 links only libc and libm; a build that silently lost a backend cannot be cached. Building it needs the
development packages listed in linux/install_deps.sh.

Raw USB on Linux needs write access to the controller's /dev/bus/usb node (a udev rule such as SteamOS's
60-steam-input.rules or systemd's uaccess for game controllers). Without it SDL falls back to its other drivers and
the runtime logs that the Switch 2 controller needs USB access.
