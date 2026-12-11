#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Builds the layer-1 companion module (chk_socket.so) for this machine. Install: copy it into <data root>/companion/
# (for Metroid Dread: "Metroid Dread_data/companion/"); the runtime loads it at the next start.
set -e
cd "$(dirname "$0")"
${CC:-cc} -O2 -Wall -Wextra -shared -fPIC -pthread chk_socket.c -o chk_socket.so
echo "built $(pwd)/chk_socket.so"
