/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Opt-in animation speed-ups ([Performance] fast_map_stations, fast_generators, fast_lava_drain, fast_transit; all 0 by
   default; animation_speed 2-4, default 3). Asked for in open-dread-rando #300 (Game.SetSlomo on these sequences).

   Where the sequences are. Map stations (CMapAcquisitionComponent), blackout generators (CElectricGeneratorComponent),
   thermal devices (CThermalDeviceComponent), elevators, trains, capsules and teleporters are all usable components
   (CUsableComponent). Their base class runs four Lua events, "CurrentScenario.OnUsablePrepareUse" / CancelUse / Use /
   FinishInteract; a game patch (code_091.c, setup's dread_v210_patches.json) calls swr_usable_cb(event, component) at
   the start of each. The component's vtable gives its class. The lava drain itself is a CLavaPoolComponent level change
   (F_8901438, code_077.c: +3248 = the change runs, +3249 = the pool is already drained).

   How it goes faster. The same path as Game.SetSlomo: the main loop (F_8005D40, code_000.c) multiplies its time scale
   (game object +1700) by swr_anim_cb() each gameplay frame; that is 1 except while a chosen usable's sequence runs,
   from PrepareUse to FinishInteract or CancelUse. For the lava, only the pool's own step is multiplied
   (swr_lava_cb), nothing else in the room. Elevator and train rides are loading screens drawn by another thread with
   the main loop stopped; their length follows the game clock, so a ride runs on the fast-forward clock (main.c ff_poll,
   as the fast_forward toggle does) from Use until the destination's FinishInteract (Samus has left the car; 4 s at
   most after the ride). Cutscenes run on their music clock and are not touched.

   Safety ends: a sequence longer than 30 s (a ride: 90 s) ends by itself, and so does one whose option is switched off.
   With every option off the game patch's pointers stay NULL: the game runs as before.

   fast_station_start, a separate option: a save opened from the menu starts with Samus inside the station (save, navigation
   or map station), where the game holds her until the music saveload_jingle has ended (8.4 s). The game has its own limit
   for that wait, CTunableUsableComponent::fOnLoadBackGroundTimeMax (+36, seconds; 0 = none, its value in 2.1.0), read by
   those three stations only, and goes on the same way when the limit is reached as when the music ends. This sets it to
   0.5 s; the exit animation and an ordinary save are untouched.
   SWR_TRACE_ANIMSPEED=1 (tests) logs every usable event with its class, the length of each sequence, the lava pool's
   level changes, and installs the hooks with every option off (the scale then stays exactly 1). */
#include "rt.h"

int g_opt_fast_map, g_opt_fast_gen, g_opt_fast_lava, g_opt_fast_transit, g_opt_anim_speed=3, g_opt_fast_station;

enum { K_NONE, K_MAP, K_GEN, K_THERMAL, K_TRANSIT, K_OTHER };
/* vptrs (the class's table, main + 0x8005000 + offset; dread-decomp data/vtable_classes.csv) */
static const struct { u64 vt; int k; const char* name; } CLS[]={
  {0x9A96D60ull,K_MAP,"map station"}, {0x9A95BE0ull,K_GEN,"generator"}, {0x9A97EE0ull,K_THERMAL,"thermal device"},
  {0x9A96590ull,K_TRANSIT,"elevator"}, {0x9A986F0ull,K_TRANSIT,"train"}, {0x9A95780ull,K_TRANSIT,"capsule"},
  {0x9A97B10ull,K_TRANSIT,"teleporter"},
  {0x9A961D0ull,K_OTHER,"elevator commander"}, {0x9A94E20ull,K_OTHER,"access point"}, {0x9A953C0ull,K_OTHER,"ammo recharge"},
  {0x9A96950ull,K_OTHER,"energy recharge"}, {0x9A97310ull,K_OTHER,"save station"}, {0x9A97750ull,K_OTHER,"ship recharge"},
  {0x9A99230ull,K_OTHER,"usable"}};
static const char* EV[]={"prepare use","cancel use","use","finish"};

u64 swr_unfrozen_ns(void);   /* main.c: every timer here stands still while the game is frozen */
static int g_trace=-1;
static volatile int g_kind;          /* the running usable sequence (K_NONE = none) */
static volatile u64 g_comp, g_t0;    /* its component, its start */
static volatile int g_seq_frames;        /* main-loop frames since its start */
/* rides: 1 = boarding (Use seen, main loop still running), 2 = the ride (main loop stopped), 3 = arriving */
static volatile int g_ride; static volatile u64 g_ride_t0, g_last_frame, g_arrive_t0;
static volatile u64 g_lava_last; static volatile u64 g_lava_pool;

static int classify(u64 comp, const char** name){
  u64 vt= comp && comp<(1ull<<40)? *(volatile u64*)GP(comp) : 0;
  for(unsigned i=0;i<sizeof CLS/sizeof CLS[0];i++) if(CLS[i].vt==vt){ if(name) *name=CLS[i].name; return CLS[i].k; }
  if(name) *name="?";
  return K_OTHER; }
static int kind_on(int k){
  return k==K_MAP? g_opt_fast_map : k==K_GEN? g_opt_fast_gen : k==K_THERMAL? g_opt_fast_lava : k==K_TRANSIT? g_opt_fast_transit : 0; }
static float speed(void){ int s=g_opt_anim_speed; return (float)(s<2? 2 : s>4? 4 : s); }

static void seq_end(const char* why){
  if(g_kind!=K_NONE && g_trace>0) LOG("animspeed: sequence ended (%s) after %.2f s, %d frames\n",why,(double)(swr_unfrozen_ns()-g_t0)*1e-9,g_seq_frames);
  g_kind=K_NONE; g_comp=0; if(g_ride){ if(g_trace>0) LOG("animspeed: ride clock back to normal (%s)\n",why); g_ride=0; } }

/* the game's main thread, at the start of the usable's Lua event */
static void usable_cb(int ev, u64 comp){
  { extern void ride_event(int,u64); ride_event(ev,comp); }   /* rideskip.c */
  const char* name; int k=classify(comp,&name);
  if(g_trace>0) LOG("animspeed: %s %s (0x%llx, vt 0x%llx)%s\n",name,ev>=0 && ev<4? EV[ev] : "?",(unsigned long long)comp,
    (unsigned long long)(comp && comp<(1ull<<40)? *(volatile u64*)GP(comp) : 0),kind_on(k)? " [faster]" : "");
  if(ev==0){   /* PrepareUse: a new sequence (any running one ends) */
    if(g_kind!=K_NONE) seq_end("another usable");
    if(kind_on(k)){ g_kind=k; g_comp=comp; g_t0=swr_unfrozen_ns(); g_seq_frames=0;
      if(g_trace>0) LOG("animspeed: %s sequence at x%.0f\n",name,(double)speed()); } }
  else if(ev==2){   /* Use: a ride starts its level change */
    if(g_kind==K_TRANSIT && comp==g_comp){ g_ride=1; g_ride_t0=swr_unfrozen_ns(); g_last_frame=g_ride_t0; g_arrive_t0=0;
      if(g_trace>0) LOG("animspeed: %s ride on the fast clock\n",name); } }
  else {   /* CancelUse / FinishInteract */
    if(g_kind!=K_NONE && (comp==g_comp || (g_ride>=2 && k==K_TRANSIT))) seq_end(ev==1? "cancel" : "finish"); } }

/* the main loop, each gameplay frame: the factor for its time scale */
static f32 anim_cb(void){
  if(g_kind==K_NONE) return 1.0f;
  u64 now=swr_unfrozen_ns(); g_seq_frames++;
  if(!kind_on(g_kind)){ seq_end("option off"); return 1.0f; }
  if(g_ride){   /* the ride runs on the fast clock: no extra scale on top */
    if(g_ride==1 && now-g_last_frame>300000000ull) g_ride=2;   /* the main loop stopped: the ride's loading screen */
    if(g_ride==2 && now-g_last_frame<50000000ull){ g_ride=3; g_arrive_t0=now; if(g_trace>0) LOG("animspeed: ride over after %.2f s, arriving\n",(double)(now-g_ride_t0)*1e-9); }
    g_last_frame=now;
    /* arriving: Samus leaves the car on the same clock until the destination's FinishInteract (usable_cb); 4 s at most */
    if(g_ride==3 && now-g_arrive_t0>4000000000ull) seq_end("arrival timeout");
    else if(g_ride==1 && now-g_ride_t0>8000000000ull) seq_end("no ride");   /* the main loop never stopped: no loading screen */
    else if(now-g_t0>90000000000ull) seq_end("timeout");
    return 1.0f; }
  if(now-g_t0>30000000000ull){ seq_end("timeout"); return 1.0f; }
  return speed(); }

/* the lava pool's level change, each frame it updates: the factor for its step */
static f32 lava_cb(u64 pool){
  if(!pool || pool>=(1ull<<40)) return 1.0f;
  const volatile u8* p=(const volatile u8*)GP(pool);
  int run= p[3248] && !p[3249];
  if(run){ u64 now=swr_unfrozen_ns();
    if(g_trace>0 && (pool!=g_lava_pool || now-g_lava_last>500000000ull)){ f32 tm, ct; memcpy(&tm,(const void*)(p+3256),4); memcpy(&ct,(const void*)(p+3260),4);
      LOG("animspeed: lava level change (pool 0x%llx, %.2f of %.2f s)%s\n",(unsigned long long)pool,(double)tm,(double)ct,g_opt_fast_lava? " [faster]" : ""); }
    g_lava_pool=pool; g_lava_last=now; }
  return run && g_opt_fast_lava? speed() : 1.0f; }

/* main.c ff_poll, the front-end loop: puts the game patch's pointers in place; >1 = the ride's fast clock */
double animspeed_poll(void){
  if(g_trace<0){ const char* t=getenv("SWR_TRACE_ANIMSPEED"); g_trace= t && *t=='1'; }
  extern int g_opt_skip_rides;
  int want= g_opt_fast_map || g_opt_fast_gen || g_opt_fast_lava || g_opt_fast_transit || g_opt_skip_rides || g_trace>0;
  static int tried; static f32 (*volatile* s_anim)(void); static void (*volatile* s_usable)(int,u64); static f32 (*volatile* s_lava)(u64);
  extern void* g_code_mod;
  if(want && !tried && g_code_mod){ tried=1;
    s_anim=(f32(*volatile*)(void))plat_dl_sym(g_code_mod,"swr_anim_cb");
    s_usable=(void(*volatile*)(int,u64))plat_dl_sym(g_code_mod,"swr_usable_cb");
    s_lava=(f32(*volatile*)(u64))plat_dl_sym(g_code_mod,"swr_lava_cb");
    if(!s_anim || !s_usable || !s_lava) LOG("animspeed: this game code was made before the animation speed-ups: they come with its next rebuild (PLAY on the Play screen)\n");
    else LOG("animspeed: on (map stations %d, generators %d, lava drain %d, rides %d, x%d)\n",g_opt_fast_map,g_opt_fast_gen,g_opt_fast_lava,g_opt_fast_transit,(int)speed()); }
  if(s_anim && s_usable && s_lava){
    if(want){ if(*s_usable!=usable_cb){ *s_lava=lava_cb; *s_anim=anim_cb; *s_usable=usable_cb; } }
    else { g_kind=K_NONE; g_ride=0; } }   /* the pointers stay: the game code tests and calls them in two reads, and they do nothing when all is off */
  if(g_ride && !g_opt_fast_transit) g_ride=0;
  if(g_ride==2 && swr_unfrozen_ns()-g_ride_t0>90000000000ull){ seq_end("ride timeout"); }
  return g_ride? (double)speed() : 1.0; }

/* main.c vi_show_buffer, the game's thread at each picture: fast_station_start */
#define STATION_TUNABLES 0x9D08AB0ull   /* the pointer to the game's CTunableUsableComponent */
#define STATION_WAIT 0.5f
void station_start_frame(void){ static int ours; static f32 own; if(!ours && !g_opt_fast_station) return;
  u64 t=gr64(STATION_TUNABLES); if(t<0x1000 || t>=(1ull<<40)) return;
  f32 v; memcpy(&v,GP(t+36),4);
  if(g_opt_fast_station){ if(v<=0.0f || v>STATION_WAIT){ if(!ours) LOG("animspeed: the start in a station waits %.1f s at most\n",(double)STATION_WAIT);
      own=v; ours=1; v=STATION_WAIT; memcpy(GP(t+36),&v,4); } }
  else { if(v==STATION_WAIT) memcpy(GP(t+36),&own,4); ours=0; } }

/* main.c ini_apply: 1 = handled */
int animspeed_ini(const char* k, const char* v){
  if(!strcmp(k,"fast_map_stations")) g_opt_fast_map=atoi(v)!=0;
  else if(!strcmp(k,"fast_generators")) g_opt_fast_gen=atoi(v)!=0;
  else if(!strcmp(k,"fast_lava_drain")) g_opt_fast_lava=atoi(v)!=0;
  else if(!strcmp(k,"fast_transit")) g_opt_fast_transit=atoi(v)!=0;
  else if(!strcmp(k,"fast_station_start")) g_opt_fast_station=atoi(v)!=0;
  else if(!strcmp(k,"animation_speed")){ g_opt_anim_speed=atoi(v); if(g_opt_anim_speed<2) g_opt_anim_speed=2; if(g_opt_anim_speed>4) g_opt_anim_speed=4; }
  else return 0;
  return 1; }
