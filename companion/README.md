<!-- SPDX-License-Identifier: Apache-2.0 -->
# Companion module: chk_socket

`chk_socket.c` is a companion module (layer 1 of the companion hook). It serves read-only, batched guest-memory
reads to programs of the same user on a local Unix socket, answered at the game's next frame. It uses only the
layer-0 ABI in `runtime/companion.h` and knows nothing about any game.

Build it with `./build.sh` (Linux), copy `chk_socket.so` into `Metroid Dread_data/companion/` and start the game.
The wire contract, limits and an example client are in [docs/companion-hook.md](../docs/companion-hook.md).
