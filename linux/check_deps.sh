#!/bin/bash
# Linux build: the glibc version and the shared libraries each binary needs (what SteamOS must have).
# check_deps.sh [FILE...]: without files, everything built here. Fails when one needs a glibc newer than MAX_GLIBC, the
# version docs/linux.md and the README name: it would not start on the older systems they promise.
source "$(dirname "$(readlink -f "$0")")/env.sh"
need readelf "binutils"
MAX=${MAX_GLIBC:-2.35}; bad=0
[ $# -gt 0 ] || set -- "$RUNTIME" "$CODE_SO" "$CACHE"/sdl3-*/lib/libSDL3.so.0 "$CACHE"/sdl3-*/lib/libusb-1.0.so.0
for f in "$@"; do
  echo "== $f"
  [ -f "$f" ] || { echo "   (not built)"; continue; }
  # the versions of the symbols it uses; GLIBC_ABI_DT_RELR (relocations packed by a newer linker) came with glibc 2.36
  v=$(readelf -VW "$f" | grep -oE 'GLIBC_([0-9]+\.[0-9.]*[0-9]|ABI_DT_RELR)' | sed 's/^GLIBC_//; s/^ABI_DT_RELR$/2.36/' | sort -uV | tail -1)
  echo "   glibc ${v:-(no version found)}"
  readelf -dW "$f" | grep NEEDED
  if [ -z "$v" ] || [ "$(printf '%s\n%s\n' "$v" "$MAX" | sort -V | tail -1)" != "$MAX" ]; then
    echo "error: $f needs glibc ${v:-(unknown)}, and $MAX is the newest allowed: build it on an older system (Ubuntu 22.04)" >&2; bad=1
  fi
done
exit $bad
