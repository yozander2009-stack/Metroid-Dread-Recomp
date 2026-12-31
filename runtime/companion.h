/* SPDX-License-Identifier: Apache-2.0
   Copyright 2026 Simon W. Jackson

   Companion hook, layer 0 (draft 0: every name may change). A small, game-agnostic C ABI between the runtime and one
   optional companion module (a shared library in <data root>/companion/). The runtime calls chk_frame once per game
   frame; the module may read guest memory with chk_guest_read and learn what it runs in with chk_runtime_info.
   Nothing else: no writes, no guest calls, no input, no drawing, no network port.

   A build without a module behaves as if the hook were absent: chk_frame has an empty weak default, and the runtime
   loads nothing unless <data root>/companion/ exists.

   docs/companion-hook.md describes the hook and the layer-1 socket module (companion/chk_socket.c). This header is
   the whole layer-0 contract. It includes only <stdint.h> and <stddef.h>, so a module can be built without
   the runtime's sources. */
#ifndef CHK_COMPANION_H
#define CHK_COMPANION_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The ABI version. Structs carry struct_size and only grow at the end; a field is never removed or reused. A module
   that needs a newer ABI refuses to load (chk_module_load). */
#define CHK_ABI_VERSION 1

struct chk_runtime_info;

/* ---------------------------------------------------------------- the runtime calls these (a module defines them) */

struct chk_frame_info {
  uint32_t struct_size;          /* sizeof(struct chk_frame_info) of the runtime */
  uint32_t paused;               /* 1 while the runtime holds the game. Always 0 for now, also in photo mode. (The game's
                                    own pause menu is game state, not a runtime fact.) */
  uint64_t frame;                /* the runtime's count of presented images, this one included. Counts every present,
                                    so it jumps where other threads presented (see presents_since_last) */
  uint64_t time_ns;              /* monotonic clock (CLOCK_MONOTONIC on Linux) when chk_frame was called */
  uint64_t presents_since_last;  /* images presented since the previous chk_frame call, this one included: 1 in steady
                                    play. Above 1: other threads presented in between (loading screens), so the game's
                                    main loop did not run its frame; 0 only on the first call. A long time_ns gap with
                                    presents_since_last == 1 is a stall, not a load */
};

/* Called once per game frame on the game's main thread, at the end of its present: after the game's update and
   render for this frame, after the frame pacing wait, before the next frame's update. At that point the main thread
   writes no guest memory. Other guest threads and the runtime's own threads still run (docs/companion-hook.md lists
   them for Metroid Dread); data they write is not consistent here.
   Not called for images that another thread presents (Metroid Dread's loading screens).
   Budget: the game waits for it. Keep it under 1 ms. A module that blocks stalls the game. */
void chk_frame(const struct chk_frame_info *info);

/* Optional. Called once on the runtime's start-up thread, after the module is loaded and before the game starts.
   Return 0 to stay loaded; anything else unloads the module (for example, info->abi_version is too old, or the game
   is not one the module knows). */
int chk_module_load(const struct chk_runtime_info *info);

/* ---------------------------------------------------------------- the runtime offers these */

struct chk_module_base {
  const char *name;              /* "rtld", "main", "subsdk0", "sdk", ... */
  uint64_t base;                 /* guest address of the module's start */
  uint64_t size;                 /* bytes */
  uint8_t build_id[32];          /* the module's build id (the first 8 bytes are the usual short form) */
};

struct chk_runtime_info {
  uint32_t struct_size;          /* sizeof(struct chk_runtime_info) of the runtime */
  uint32_t abi_version;          /* CHK_ABI_VERSION of the runtime */
  const char *runtime_name;      /* "SwitchRecomp" */
  const char *runtime_version;   /* the installed release's version (update.txt), or "unknown" */
  const char *game_title;        /* the game's name as the runtime knows it, or "" */
  uint64_t title_id;             /* the guest title id, e.g. 0x010093801237C000 */
  uint8_t build_id[32];          /* the main module's build id; all zero when there is none */
  uint64_t guest_base;           /* host address of guest address 0 (guest address a is host guest_base + a). Reading
                                    through it can fault: use chk_guest_read */
  uint64_t guest_size;           /* size of the guest address space in bytes */
  uint32_t module_count;
  const struct chk_module_base *modules;   /* module_count entries, in load order */
};

/* The runtime's description of itself and the game. Valid from chk_module_load on, for the life of the process. Any
   thread. */
const struct chk_runtime_info *chk_runtime_info(void);

#define CHK_READ_MAX (16u << 20)   /* the largest single chk_guest_read, in bytes */
enum {
  CHK_OK = 0,
  CHK_ERR_ARGS = -1,             /* buf is NULL, or n > CHK_READ_MAX */
  CHK_ERR_UNMAPPED = -2,         /* some byte of [addr, addr+n) is not readable guest memory; buf is unspecified */
  CHK_ERR_PLATFORM = -3,         /* the platform cannot read safely (draft 0: only Linux can) */
};

/* Copies n bytes of guest memory at guest address addr into buf. Never faults: the runtime checks the range against
   its mapped guest memory and copies with a call that reports a bad address instead of crashing. Any thread; only
   reads made inside chk_frame are frame-consistent. Returns CHK_OK or a CHK_ERR_* value. */
int chk_guest_read(uint64_t addr, void *buf, size_t n);

/* ---------------------------------------------------------------- game events (optional, added within ABI 1)
   What the game itself reported through its script calls, for trackers and autosplitters that should not need
   per-version memory offsets. A runtime that does not have it simply lacks the symbol: look it up with dlsym and
   treat NULL as "not offered". Metroid Dread: the event kinds and names are listed in docs/speedrun.md. */
struct chk_game_event {
  uint32_t seq;                  /* 1, 2, 3, ... in the order the game reported them; never reused */
  uint64_t frame;                /* chk_frame_info.frame when the runtime saw it */
  const char *kind;              /* "newgame", "load", "area", "room", "item", "boss", "emmi", "death" */
  const char *name;              /* what the game named: the area, room, boss spawn point, ...; may be "" */
};
struct chk_game_state {
  uint32_t struct_size;          /* sizeof(struct chk_game_state) of the runtime */
  uint32_t run;                  /* the speedrun timer: 0 not started, 1 running, 2 finished */
  uint32_t splits;               /* splits made in this run */
  uint64_t real_ns;              /* the run's real time */
  uint64_t game_ns;              /* the run's time without loads */
  const char *area;              /* current area (the game's scenario name, e.g. "s010_cave"), "" before the first */
  const char *room;              /* current room (the game's sub-area name, e.g. "collision_camera_002"), or "" */
  uint32_t event_seq;            /* seq of the newest event, 0 = none yet */
  uint32_t event_count;          /* valid entries in events (at most event_ring) */
  uint32_t event_ring;           /* size of the ring: events[(seq - 1) % event_ring] holds event seq */
  const struct chk_game_event *events;
};

/* The runtime's game state. Call it inside chk_frame only (the game's main thread writes it between frames); copy
   what you need, the strings change in place. Events keep arriving only while something needs them (a loaded
   module, the speedrun timer or LiveSplit). */
const struct chk_game_state *chk_game_state(void);

#ifdef __cplusplus
}
#endif
#endif
