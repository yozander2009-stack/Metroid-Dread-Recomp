#!/bin/bash
# Linux build, step 0: the compiler and the development libraries the runtime links against (X11, OpenGL, static
# libvpx for the .webm videos), plus SDL3 (controllers and audio, loaded at run time) and zlib. Also what the AppImage
# build needs for SDL3's video and audio: pkg-config, cmake/ninja, Wayland and X11 headers with wayland-scanner, and
# ALSA, PulseAudio and PipeWire. Asks for sudo.
set -e
if command -v apt-get > /dev/null; then
  sudo apt-get update
  sudo apt-get install -y build-essential python3 libx11-dev libgl-dev libvpx-dev zlib1g binutils desktop-file-utils curl glslang-tools
  sudo apt-get install -y libsdl3-0 || echo "No SDL3 package here (Ubuntu 25.04+ / Debian 13 have one): controllers and sound need it (the AppImage brings its own)."
  sudo apt-get install -y pkg-config cmake patch ninja-build libwayland-dev libwayland-bin libxkbcommon-dev libegl1-mesa-dev libdecor-0-dev \
    libxext-dev libxi-dev libxcursor-dev libxfixes-dev libxrandr-dev libxrender-dev libxss-dev libxtst-dev \
    libasound2-dev libpulse-dev libpipewire-0.3-dev
elif command -v dnf > /dev/null; then
  sudo dnf install -y gcc gcc-c++ make python3 libX11-devel mesa-libGL-devel libvpx-devel libvpx-static SDL3 zlib binutils desktop-file-utils curl glslang || \
  sudo dnf install -y gcc gcc-c++ make python3 libX11-devel mesa-libGL-devel libvpx-devel SDL3 zlib binutils desktop-file-utils curl glslang
  sudo dnf install -y pkgconf-pkg-config cmake patch ninja-build wayland-devel libxkbcommon-devel mesa-libEGL-devel libdecor-devel \
    libXext-devel libXi-devel libXcursor-devel libXfixes-devel libXrandr-devel libXrender-devel libXScrnSaver-devel libXtst-devel \
    alsa-lib-devel pulseaudio-libs-devel pipewire-devel
elif command -v pacman > /dev/null; then
  # Arch ships no libvpx.a: the runtime is then built without the VP9 videos (see setup_and_build_runtime.sh)
  sudo pacman -S --needed --noconfirm base-devel python libx11 libglvnd mesa libvpx sdl3 zlib binutils desktop-file-utils curl glslang
  sudo pacman -S --needed --noconfirm pkgconf cmake patch ninja wayland libxkbcommon libdecor libxext libxi libxcursor libxfixes libxrandr libxrender libxss libxtst \
    alsa-lib libpulse pipewire
else
  echo "Unknown package manager. Install by hand: gcc/g++, python3, X11 and OpenGL headers, libvpx (static), SDL3, zlib." >&2
  exit 1
fi
gcc --version | head -1
