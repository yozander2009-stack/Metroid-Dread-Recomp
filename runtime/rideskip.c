/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* skip_rides (off by default): skip Samus getting into and out of an elevator, train, capsule or teleporter.

   A ride is two sequences of the game's usable component (CUsableComponent, state object at +272, its id at +16) with the load
   between them: 5 = use, from the accepted question until the car has left, then the load; at the other side 6 = arrival, 7 = its
   end, and 1 = idle, where the player has control again (Lua OnUsableFinishInteract). A train has one more, 4, before its use: from
   the accepted question (F_8AA710C) Samus walks to the car (sUseInitLeft/RightAction, 135 frames at 30 a second), and only then
   comes the use event; the others have no such animation. A question that is declined goes to 1, never to 4. Each lasts as long as the
   animations of Samus and of the car. Neither moves her actor by itself: she hangs on the car's DC_Grab point, which every arrival ends at rest.

   The skip ends nothing by force. It fades the picture out (0.12 s, at the game's own speed), keeps it black, the sound silent and
   the pad still, keeps the buttons from the game, and gives the game steps of 0.1 s per picture until the sequence has ended the
   game's own way. 0.1 s is the largest step the game takes by itself (F_8085CB8 cuts a longer one), so animation events, doors,
   cameras, scripts and saves run as always, in order. 7.4 s are 74 pictures: 0.5 s at 144 a second, 1.2 s at 60. Then the picture
   and the sound come back in 0.3 s, the player already in control. The load is untouched. One skip while boarding covers the
   arrival: only the loading screen shows between the two. The main loop runs the load inside one of its rounds and draws the new
   area at the end of that same round, before the next step: so what is black follows the game's own loading-screen flag, not the steps.

   Game patches (setup's dread_v210_patches.json): code_000.c, the main loop, calls swr_step_cb with each gameplay step;
   code_091.c, F_8AA4AD8, calls swr_ride_tick for each usable that updates (none while the game is paused); swr_usable_cb
   (animspeed.c) gives the use and finish events. The pointers stay NULL while the option is off.

   Story rides: a cutscene can start only at the arrival, at one of two cars (STORY below), and only the first time: the arrival
   code (F_8AA6B08, F_8A9FD48) asks the game's own list of played cutscenes. The same list is read when the question is accepted, and
   a ride whose cutscene is still to come is not offered. Leaving from those two cars starts none. The trains through a portal
   are plain trains to the game. Not offered either: the elevator to the last boss, which leads to its cutscene without a load, and
   any ride that is not plainly one of the classes. The log says why. A ride that was not offered at its start is not offered at its
   end. A cutscene, a pause or 6 s without an end stop a skip.
   SWR_TRACE_ANIMSPEED=1 (tests) logs every part of a ride, and the pictures the renderer showed. */
#include "rt.h"

int g_opt_skip_rides;   /* 0 off, 1 hold -, 2 by itself */
static int g_trace;
#define TR(...) do{ if(g_trace) LOG(__VA_ARGS__); }while(0)

#define STEP 0.1f
#define MS 1000000ull
#define LIMIT (6000*MS)
#define SETTLE 3              /* pictures at normal speed after the end, still black: the camera is back behind Samus */
#define FADE_OUT (120*MS)
#define FADE_IN (300*MS)
#ifndef LS_FLAG                /* the test has its own */
#define LS_FLAG 0x7659AB6Cull /* the game's byte "the loading screen draws, from its own thread" (F_81D706C reads it, F_81D6FD0 sets it): on in
                                 F_8E15150, off in F_8E15AAC once the screen has faded to black */
#endif
#define LS_QUEUED (60*MS)     /* pictures of the game itself may still be on their way when it goes on */
u64 swr_unfrozen_ns(void);    /* main.c: stands still while the port's own freeze is on */
#define NEL(a) (int)(sizeof(a)/sizeof *(a))
/* to: where the component keeps the scenario it leads to; the platform there is 8 further (what each class gives F_8DF78D0, the level change) */
static const struct { u64 vt; const char* name; int to; } RIDE[]={
  {0x9A96590ull,"elevator",1376},{0x9A986F0ull,"train",1368},{0x9A98AB0ull,"train",1368},   /* CTrainUsableComponentCutScene */
  {0x9A98E70ull,"train",1368},   /* CTrainWithPortalUsableComponent */
  {0x9A95780ull,"capsule",1376},{0x9A97B10ull,"teleporter",1368}};
/* the only cars in the map data with a cutscene for the arrival. x: only once the X are out (Game.SetXparasite, the game's byte +9282) */
static const struct { const char *to, *at, *cut; int x; } STORY[]={
  {"s050_forest","wagontrain_quarantine_000_platform","0042professorxpresentation",1},
  {"s010_cave","elevator_aqua_000_platform","0007beginningofcooldown",0}};
enum { NONE, BOARDING, LOADING, ARRIVING, SETTLING };
/* written by the game's main thread; the input thread only sets g_ask */
static volatile int g_ph, g_skip, g_ask, g_resumed, g_left;
static volatile u64 g_comp, g_tick, g_step, g_hid, g_out, g_rev, g_ls_on, g_back;   /* g_out the fade-out began (0 = black at once), g_rev the fade-in */
static volatile int g_ls_seen, g_drawn, g_ls_pics, g_pics[2], g_bright[2]; static float g_pic; static int g_watch;   /* pictures presented, [0] boarding, [1] arrival: see ride_shown */
static u64 g_use, g_load, g_arr, g_fin, g_skip_at; static int g_boarded, g_steps[2]; static const char* g_name=""; static char g_dst[176];   /* where it leads: scenario, platform */
static int g_early; static u64 g_no;   /* in state 4, before the use event; a ride refused or given up there: not asked again at its use */

static int ptr_ok(u64 p){ return p>=0x1000 && p<(1ull<<40); }
static double sec(u64 a, u64 b){ return b>a? (double)(b-a)*1e-9 : 0.0; }
static int ride_class(u64 comp){ if(!ptr_ok(comp)) return -1; u64 vt=gr64(comp);
  for(int i=0;i<NEL(RIDE);i++) if(RIDE[i].vt==vt) return i; return -1; }
static u32 state(u64 comp){ u64 s=gr64(comp+272); return ptr_ok(s)? gr32(s+16) : 0; }
/* one of the game's shared strings: +16 the text, +24 its length */
static int text(u64 s, char* out, size_t n){ out[0]=0; if(!ptr_ok(s)) return 0; u64 t=gr64(s+16); u32 len=gr32(s+24); if(!ptr_ok(t) || !len || len>=n) return 0;
  memcpy(out,GP(t),len); out[len]=0; return 1; }
/* the actor's name: component +48 the actor, +48 its name */
static const char* actor(u64 comp, char* out, size_t n){ u64 a=gr64(comp+48); if(!ptr_ok(a) || !text(gr64(a+48),out,n)) snprintf(out,n,"?"); return out; }
/* has this cutscene been played? What F_919D6E0 (Lua HasCutsceneBeenPlayed) looks up: in the game's blackboard ([[GOT 0x9CBF088]] +2736,
   sections: +8 values, +16 keys, +24 count) the section "PlayedCutscenes" (its key: cutscene manager +2840; +32 values of 24 bytes, +40
   keys, +48 count), the property CutScenePlayed[<file>], a count. It is in the save, so it is known in every area. -1: can't be read */
static int played(const char* cut){
  u64 m=gr64(0x9CBF0F0ull), b=gr64(0x9CBF088ull); if(!ptr_ok(m) || !ptr_ok(b)) return -1; m=gr64(m); b=gr64(b); if(!ptr_ok(m) || !ptr_ok(b)) return -1;
  u64 key=gr64(m+2840), vals=gr64(b+2744), keys=gr64(b+2752), sec=0; u32 n=gr32(b+2760); if(!ptr_ok(key) || !ptr_ok(vals) || !ptr_ok(keys) || n>4096) return -1;
  for(u32 i=0;i<n;i++) if(gr64(keys+8*i)==key){ sec=gr64(vals+8*i); break; }
  if(!sec) return 0; if(!ptr_ok(sec)) return -1;
  vals=gr64(sec+32); keys=gr64(sec+40); n=gr32(sec+48); if(!n) return 0; if(!ptr_ok(vals) || !ptr_ok(keys) || n>4096) return -1;
  char want[200], k[200]; snprintf(want,sizeof want,"CutScenePlayed[cutscenes/%s/%s.bmscu]",cut,cut);
  for(u32 i=0;i<n;i++) if(text(gr64(keys+8*i),k,sizeof k) && !strcmp(k,want)){   /* the value: +0, itself or where it is, +8 its type (+24 the size), +20 is 1 = elsewhere */
    u64 e=vals+24*i, ty=gr64(e+8); if(!ptr_ok(ty)) return 0; if(gr32(e+20)==1 || gr64(ty+24)>8) e=gr64(e); return ptr_ok(e)? gr32(e)!=0 : -1; }
  return 0; }
static int x_out(void){ u64 b=gr64(0x9CBF088ull); if(!ptr_ok(b)) return 1; b=gr64(b); return !ptr_ok(b) || GP(b+9282)[0]!=0; }
/* why the ride isn't offered, NULL = it is. dst: where it leads */
static const char* story(u64 comp, int k, char* dst, size_t n){ static char why[160]; char to[64], at[96]; dst[0]=0;
  if(!text(gr64(comp+RIDE[k].to),to,sizeof to) || !text(gr64(comp+RIDE[k].to+8),at,sizeof at)) return "where it leads can't be read";
  snprintf(dst,n,"%s, %s",to,at);
  for(int i=0;i<NEL(STORY);i++) if(!strcmp(to,STORY[i].to) && !strcmp(at,STORY[i].at)){ int p=played(STORY[i].cut); if(p>0 || (!p && STORY[i].x && !x_out())) return NULL;
    snprintf(why,sizeof why,p? "whether its cutscene %s was played can't be read" : "a story ride, its cutscene %s is still to come",STORY[i].cut); return why; }
  return NULL; }
/* the cutscene player ([[GOT 0x9CBF0F0]] +88, state +1200): 2 playing, 6 skipping */
static int in_cutscene(void){ u64 p=gr64(0x9CBF0F0ull); if(!ptr_ok(p)) return 0; u64 m=gr64(p); if(!ptr_ok(m)) return 0;
  u64 pl=gr64(m+88); if(!ptr_ok(pl)) return 0; u32 s=gr32(pl+1200); return s==2 || s==6; }
int swr_in_cutscene(void){ return in_cutscene(); }   /* photo.c: no hold in a cutscene */

/* Photo mode or a cutscene while a ride is hidden: the main loop doesn't call ride_step then, so the threads that show the picture and
   read the buttons look for themselves. The picture is back at once and stays, ride_step ends the skip when it runs again */
static volatile int g_shown;
static int shown(void){ extern volatile int g_photo_on; if(!g_shown) g_shown= g_photo_on? 1 : in_cutscene()? 2 : 0; return g_shown; }
static int loading_screen(u64 now){ if(!GP(LS_FLAG)[0]){ g_ls_on=0; return 0; } g_ls_seen=1; u64 t=g_ls_on; if(!t){ g_ls_on=now; return 0; } return now>t && now-t>LS_QUEUED; }
/* 0 the picture as it is .. 1 black. Any thread */
static float cover(u64 now){
  int p=g_ph; u64 r=g_rev, o=g_out, s=g_step;
  if(p!=NONE && g_skip){
    if(shown() || loading_screen(now)) return 0;
    if(p!=LOADING && !(p==BOARDING && g_ls_seen) && now>s && now-s>2000*MS) return 0;   /* the game stands, and not for a load */
    if(!o || now>=o+FADE_OUT) return 1;
    return now>o? (float)(now-o)/(float)FADE_OUT : 0; }
  if(r && now<r+FADE_IN) return now>r? 1.0f-(float)(now-r)/(float)FADE_IN : 1;
  return 0; }
static void show(u64 now){ g_rev= g_shown? 0 : now; g_hid=0; g_skip=0; g_shown=0; }
/* what the renderer really showed of the hidden parts. No picture counted although there were some is a failure too: a renderer
   library older than its source, for one, does not know of the black. A failure is always logged */
static void report(void){ static const char* const part[2]={"boarding","arrival"};
  for(int i=0;i<2;i++){ int n=g_pics[i], b=g_bright[i], s=g_steps[i]; if(!s && !n) continue;
    int bad= b || (!n && s>2 && !g_shown); if(bad || g_trace) LOG("skip rides: %s: %s: %d pictures while hidden, %d of them not black: %s\n",g_name,part[i],n,b,b? "FAILED, it was seen" : bad? "FAILED, the renderer counted none" : "OK"); }
  if(g_boarded && (g_ls_pics || !g_shown)) TR("skip rides: %s: loading screen: %d pictures shown%s\n",g_name,g_ls_pics,g_ls_pics? "" : ": FAILED, it was not seen"); }
static void drop(const char* why){ u64 now=swr_unfrozen_ns(); if(g_ph!=NONE && (g_skip || g_trace)) LOG("skip rides: %s to %s: %s\n",g_name,g_dst,why); if(g_skip){ if(g_ph!=NONE) report(); show(now); } if(g_early) g_no=g_comp; g_early=0; g_ph=NONE; g_ask=0; }
static void hide(u64 now, int fade){ g_shown=0; g_out= fade? now : 0; g_hid=now; g_skip=1; }

/* a question was accepted: k the ride's class. early: a train's state 4 */
static void begin(u64 comp, int k, int early){
    u64 now=swr_unfrozen_ns(); if(g_ph!=NONE) drop("another ride starts"); if(!g_opt_skip_rides) return; g_no= early? comp : 0;
    if(!g_drawn){ LOG("skip rides: not offered: the renderer does not draw the black picture\n"); return; }
    char nm[96]; const char* why=story(comp,k,g_dst,sizeof g_dst); actor(comp,nm,sizeof nm);
    if(why){ LOG("skip rides: %s %s to %s: not offered: %s\n",RIDE[k].name,nm,g_dst[0]? g_dst : "?",why); return; }
    if(in_cutscene()){ LOG("skip rides: %s %s: during a cutscene, not offered\n",RIDE[k].name,nm); return; }
    g_name=RIDE[k].name; g_comp=comp; g_use=g_tick=now; g_load=g_arr=g_fin=0; g_skip=g_ask=g_boarded=0; g_ls_seen=g_ls_pics=0; for(int i=0;i<2;i++) g_pics[i]=g_bright[i]=g_steps[i]=0; g_early=early; g_no=0; g_ph=BOARDING;
    TR("skip rides: %s (%s to %s): boarding starts\n",g_name,nm,g_dst); }
/* a use that is no known ride: save stations and the like pass without a word */
static void other(u64 comp){ static const char* const w[]={"elevator","Elevator","train","teleport","Teleport","capsule"}; char nm[96]; if(!g_opt_skip_rides || !ptr_ok(comp)) return;
  actor(comp,nm,sizeof nm); for(int i=0;i<NEL(w);i++) if(strstr(nm,w[i])){
    LOG("skip rides: %s: not offered: %s\n",nm,gr64(comp)==0x9A961D0ull? "the elevator to the last boss leads to its cutscene, without a load" : "no known kind of ride"); return; } }

/* animspeed.c usable_cb, the game's main thread: 1 = cancel, 2 = use, 3 = finish */
void ride_event(int ev, u64 comp){
  u64 now=swr_unfrozen_ns();
  if(ev==2){ int k=ride_class(comp); if(k<0){ other(comp); return; } if(g_no==comp){ g_no=0; return; }
    if(g_ph==BOARDING && g_early && comp==g_comp){ g_early=0; g_tick=now; if(in_cutscene()) drop("a cutscene starts, shown as always"); return; }   /* Samus is at the car, the same ride goes on */
    begin(comp,k,0); }
  else if(ev==1 && g_early && comp==g_comp) drop("called off");
  else if(ev==3 && comp==g_comp){
    if(g_ph==BOARDING){ g_load=now; g_resumed=0; g_boarded=g_skip; g_out=0; g_hid=0; g_ph=LOADING;
      TR("skip rides: %s: boarding %s, %.2f s%s, the load starts\n",g_name,g_skip? "skipped" : "played",sec(g_use,now),g_skip? "" : " in full"); }
    else if(g_ph==ARRIVING){ g_fin=now; g_left=SETTLE;
      TR("skip rides: %s: arrival %s, %.2f s\n",g_name,g_skip? "skipped" : "played",sec(g_arr,now));
      if(g_skip) g_ph=SETTLING; else { TR("skip rides: %s: control returned, %.2f s after the ride was accepted\n",g_name,sec(g_use,now)); g_ph=NONE; } } } }

/* the game patch in F_8AA4AD8: a usable component updates */
static void ride_tick(u64 comp){
  if(g_no==comp && state(comp)!=4) g_no=0;
  if(g_ph==NONE){ int k; if(g_opt_skip_rides && comp!=g_no && (k=ride_class(comp))>=0 && state(comp)==4) begin(comp,k,1); return; }
  if(g_early && comp==g_comp && state(comp)!=4){ drop("called off"); return; }
  u64 now=swr_unfrozen_ns();
  if(g_ph==LOADING && comp==g_comp && (state(comp)==5 || state(comp)==4)){ g_ph=BOARDING; if(g_boarded) hide(now,0); }   /* it was a hitch, no load */
  if((g_ph==BOARDING || g_ph==ARRIVING) && comp==g_comp){ g_tick=now; return; }
  if(g_ph==LOADING && ride_class(comp)>=0 && state(comp)==6){
    g_comp=comp; g_arr=g_tick=now; g_ph=ARRIVING; g_ask=0;
    TR("skip rides: %s: arrived, the load took %.2f s\n",g_name,sec(g_load,now));
    if(g_boarded && !in_cutscene()) hide(now,0); else if(g_skip) show(now); } }

/* the game patch in the main loop F_8005D40: the time step of this picture, the result is used instead */
static f32 ride_step(f32 dt){
  if(g_ph==NONE) return dt;
  u64 now=swr_unfrozen_ns(), gap=now-g_step; g_step=now;
  if(g_ph==BOARDING && gap>300*MS && now-g_tick>300*MS){   /* the load ran without a finish event: the car's component is gone */
    g_load=now-gap; g_boarded=g_skip; g_out=0; g_hid=0; g_resumed=1; g_back=now; g_ph=LOADING; TR("skip rides: %s: boarding %s, %.2f s, the load starts\n",g_name,g_skip? "skipped" : "played",sec(g_use,g_load)); }
  if(g_skip && g_shown){ drop(g_shown==1? "photo mode, shown as always" : "a cutscene starts, shown as always"); return dt; }
  if(g_ph==LOADING){
    if(gap>300*MS && now-g_load>300*MS && !g_resumed){ g_resumed=1; g_back=now; }
    if(g_boarded && (g_resumed? now-g_back>1000*MS : now-g_load>2000*MS)) drop("no arrival, shown as always");   /* black until then */
    else if(now-g_load>90000*MS) drop("no arrival");
    return dt; }
  if(!g_opt_skip_rides){ drop("switched off"); return dt; }
  if(g_ph==SETTLING){
    if((g_left-->0 || (g_out && now<g_out+FADE_OUT)) && !in_cutscene()) return dt;
    LOG("skip rides: %s to %s: %s skipped, control %.2f s after the ride was accepted, %.2f s after the skip\n",g_name,g_dst,g_boarded? "boarding and arrival" : "arrival",sec(g_use,now),sec(g_skip_at,now));
    report(); show(now); g_ph=NONE; return dt; }
  if(g_ask){ g_ask=0; if(!g_skip && !in_cutscene()){ hide(now,1); g_skip_at=now; TR("skip rides: %s: skip pressed, %.2f s into the %s\n",g_name,sec(g_ph==BOARDING? g_use : g_arr,now),g_ph==BOARDING? "boarding" : "arrival"); } }
  if(!g_skip) { if(now-(g_ph==BOARDING? g_use : g_arr)>90000*MS) drop("no end"); return dt; }
  if(g_out && now<g_out+FADE_OUT) return dt;   /* what still shows of it goes at its own speed */
  if(in_cutscene()){ drop("a cutscene starts, shown as always"); return dt; }
  if(now-g_tick>500*MS){ drop("the ride stands still, shown as always"); return dt; }
  if(now-g_hid>LIMIT){ drop("no end in 6 s, shown as always"); return dt; }
  g_steps[g_ph==ARRIVING]++; return dt<STEP? STEP : dt; }

/* main.c skip_hold_filter, the input thread */
int ride_skippable_now(void){ int p=g_ph; if(!g_opt_skip_rides || g_skip || g_ask || (p!=BOARDING && p!=ARRIVING)) return 0;
  u64 now=swr_unfrozen_ns(), t=g_tick; return !(now>t && now-t>200*MS) && !in_cutscene(); }
void ride_skip(void){ if(ride_skippable_now()) g_ask=1; }
/* the hidden part runs: the game gets no buttons */
int ride_hidden(void){ return g_hid!=0 && !shown(); }
/* black, all of it: no rumble (svc_hid.c) */
int ride_black(void){ return (g_skip || g_rev) && cover(swr_unfrozen_ns())>=1; }
/* photo.c: photo mode would hide the loading picture with the HUD (memory must be up: game_obj() first) */
int swr_loading_screen(void){ return GP(LS_FLAG)[0]!=0; }
/* audio.c drops the short sounds that play then, not those of the loading screen as it comes up */
int ride_cut(void){ return ride_black() && !GP(LS_FLAG)[0]; }
/* the renderers, for each picture they present: how much of it is covered with black (ride_picture, once at its start; ride_pic is
   that value again), and whether it went out all black (ride_shown, from what was drawn, not from the plan). Counted: boarding, from
   the end of the fade-out until the loading screen is up; arrival, from the end of the loading screen (or of the fade-out) to the reveal */
float ride_picture(void){ g_drawn=1; g_watch=0; if(g_ph==NONE && !g_rev) return g_pic=0;
  u64 now=swr_unfrozen_ns(); g_pic=cover(now); int p=g_ph; u64 o=g_out, t=g_ls_on; int on=GP(LS_FLAG)[0], out=!o || now>=o+FADE_OUT;
  if(g_skip && !g_shown && p!=NONE && (out || p==LOADING)){   /* shown on purpose (photo mode, a cutscene): not counted */
    if(on) g_watch= !t || now<=t+LS_QUEUED? 1 : 3;
    else g_watch= p==ARRIVING || p==SETTLING || g_ls_seen? 2 : 1; }
  return g_pic; }
float ride_pic(void){ return g_pic; }
void ride_shown(int black){ int w=g_watch; g_watch=0; if(w==3){ if(!black) g_ls_pics++; } else if(w){ g_pics[w-1]++; if(!black) g_bright[w-1]++; } }
/* native Vulkan: its last pass draws the fade. It runs for the whole ride, so all it needs is made before the first picture that counts */
int ride_pass(void){ return g_ph!=NONE || g_pic>0; }
/* audio.c, once per chunk of 5 ms: the sound goes and comes back with the picture */
float ride_volume(void){ static float v=1.0f; float w= g_skip || g_rev? 1.0f-cover(swr_unfrozen_ns()) : 1.0f;
  if(w<v) v= v-0.1f>w? v-0.1f : w; else v= v+1.0f/60>w? w : v+1.0f/60; return v; }

/* main.c ff_poll, the front-end loop: puts the game patches' pointers in place */
void rideskip_poll(void){ static int tried; extern void* g_code_mod; if(tried || !g_code_mod || !g_opt_skip_rides) return; tried=1;
  const char* t=getenv("SWR_TRACE_ANIMSPEED"); g_trace= t && *t=='1';
  f32 (*volatile* step)(f32)=(f32(*volatile*)(f32))plat_dl_sym(g_code_mod,"swr_step_cb");
  void (*volatile* tick)(u64)=(void(*volatile*)(u64))plat_dl_sym(g_code_mod,"swr_ride_tick");
  if(step && tick){ *step=ride_step; *tick=ride_tick; LOG("skip rides: on (%s)\n",g_opt_skip_rides==2? "by itself" : "hold -"); }
  else LOG("skip rides: this game code was made before skip_rides: it comes with its next rebuild (PLAY on the Play screen)\n"); }
