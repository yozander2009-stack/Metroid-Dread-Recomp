/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* fast_travel_map (off by default): the map the game shows before it asks "travel to X?".

   Standing on an elevator, train, capsule or teleporter opens the map by itself and plays a fixed sequence. Nothing loads
   behind it: every step is a timer of the game's, and most of them only hold the picture still.
     elevator, train, capsule   F_8B46FE8: 0.5 s of the local map (menu +2224), then it zooms out (0.4 s). World map state 2 (enter
       F_8B2D144, update F_8B2D66C; +1428 phase, +1432 timer): 2.0 s, the title changes, 1.0 s, the question. The destination
       plays "Transport_Destination", 120 frames at 60 a second: nothing up to frame 60, then one pulse until frame 105.
     teleporter   F_8B4BA4C: the same start; world map state 3 (F_8B2E530, +1952, 3.7 s) with an arrow that moves on the same time
       step; then the destination's own map for 2.0 s (F_8B4BF48; +256 timer, +260 phase), the question.
   A game patch (code_096.c, code_097.c, setup's dread_v210_patches.json) calls swr_travel_cb(step, object) at those places. With
   the option on, the still parts are shorter: the destination pulses at once, at its own speed, the title changes at the
   brightest point and the question opens when the pulse is over; the teleporter's arrow moves twice as fast. A timer is changed
   only while it holds the game's own value, and only from the opening of such a map to its question. The map the player
   opens, a teleporter's map with a free choice, the game's own input block and the question stay as they are. Off: the
   pointer stays NULL.
   SWR_TRACE_ANIMSPEED=1 (tests) logs how long each sequence took, also with the option off. */
#include "rt.h"

int g_opt_fast_travel_map;

#define MAP_STILL 0.15f     /* 0.5 s */
#define TITLE_AT 0.35f      /* 2.0 s */
#define ASK_AT 0.40f        /* 1.0 s */
#define ARROW_SPEED 2.0f
#define DEST_MAP 0.90f      /* 2.0 s: this map zooms in during that time */
#define PULSE_FRAME 60u
enum { T_OPEN, T_OPEN_TELEPORTER, T_WORLD, T_WORLD_STEP, T_ARROW, T_DEST_STEP };   /* as in the game patch */

static int g_trace; static u64 g_t0;
static int g_open;   /* the map that is open: 0 none of these, 1 elevator/train/capsule, 2 teleporter; until its question opens */
static int ptr_ok(u64 p){ return p>=0x1000 && p<(1ull<<40); }
static void timer(u64 at, f32 own, f32 want){ f32 v; memcpy(&v,GP(at),4); if(v==own && g_opt_fast_travel_map) memcpy(GP(at),&want,4); }

/* an object of the map: +32 the name of its animation (a string object, +16 its text), +48 the player (+0 the animation, whose
   first field is its length, +8 the frame, +17 ended). One whose "start an animation" (vtable +488) is F_91DEC84 has
   children, a list at +464 (object, next) */
static void pulse_now(u64 o, int depth){
  if(!ptr_ok(o) || depth>8) return;
  u64 player=gr64(o+48), name=gr64(o+32);
  if(ptr_ok(player) && ptr_ok(name)){ u64 anim=gr64(player), text=gr64(name+16);
    if(ptr_ok(anim) && ptr_ok(text) && !*GP(player+17) && !memcmp(GP(text),"Transport_Destination",22)){
      u32 len=gr32(anim); if(len>105 && len<=240) gw32(player+8,PULSE_FRAME); } }
  u64 vt=gr64(o); if(!ptr_ok(vt) || gr64(vt+488)!=0x91DEC84ull) return;
  u64 n=gr64(o+464); for(int i=0;i<256 && ptr_ok(n);i++){ pulse_now(gr64(n),depth+1); n=gr64(n+8); } }

/* the game's main thread; the result counts for T_ARROW only: the factor for its time step */
static f32 travel_cb(int step, u64 o){
  switch(step){
    case T_OPEN: case T_OPEN_TELEPORTER: g_open= step==T_OPEN? 1 : 2; g_t0=plat_ns(); timer(o+2224,0.5f,MAP_STILL); break;
    case T_WORLD: if(g_open==1 && g_opt_fast_travel_map) pulse_now(o,0); break;
    case T_WORLD_STEP: { if(g_open!=1) break; u32 phase=gr32(o+1428);
      if(phase==1) timer(o+1432,2.0f,TITLE_AT); else if(phase==2) timer(o+1432,1.0f,ASK_AT);
      else if(phase==3){ if(g_trace) LOG("travel map: the question after %.2f s\n",(double)(plat_ns()-g_t0)*1e-9); g_open=0; } } break;
    case T_ARROW: return g_open==2 && g_opt_fast_travel_map? ARROW_SPEED : 1.0f;
    case T_DEST_STEP: { if(g_open!=2) break; u32 phase=gr32(o+260); if(phase==2) timer(o+256,2.0f,DEST_MAP);
      else if(phase==3){ if(g_trace) LOG("travel map: the teleporter's question after %.2f s\n",(double)(plat_ns()-g_t0)*1e-9); g_open=0; } } break; }
  return 1.0f; }

/* main.c ff_poll, the front-end loop: puts the game patch's pointer in place */
void travelmap_poll(void){ static int tried; extern void* g_code_mod; if(tried || !g_code_mod) return;
  const char* t=getenv("SWR_TRACE_ANIMSPEED"); g_trace= t && *t=='1'; if(!g_opt_fast_travel_map && !g_trace) return;
  tried=1; f32 (*volatile* cb)(int,u64)=(f32(*volatile*)(int,u64))plat_dl_sym(g_code_mod,"swr_travel_cb");
  if(cb) *cb=travel_cb; else LOG("travel map: this game code was made before fast_travel_map: it comes with its next rebuild (PLAY on the Play screen)\n"); }
