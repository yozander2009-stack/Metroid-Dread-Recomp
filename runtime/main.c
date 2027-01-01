/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
#define _GNU_SOURCE
/* startup: load GAME_code.dll/.so, set up memory + services + main thread, then run the frontend
   loop (window, input, vsync). */
#include "rt.h"
#include <sys/stat.h>
#include <ctype.h>
#include <errno.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <dlfcn.h>
#if defined(__linux__) && !defined(__ANDROID__)
#include <execinfo.h>
#include <sys/prctl.h>
#endif
#else
#include <windows.h>
#endif

const SwrModule* g_mod;
GuestFn* g_disp;
GuestFn swr_interp_entry;
char g_datadir[1024], g_exename[256], g_exedir[1024];
#include "paths.inc"   /* where each kind of file lives: game, saves, settings, cache, logs, runtime */
volatile int g_quit;
int g_frames;
int g_opt_video_async_retire=0;
int g_present_pacing_candidate;
int g_opt_audio_surround_downmix=0;
/* FPS counter ([Graphics] show_fps 1; 2 and 3 = the performance overlay, perf_overlay.c): a seven-segment "123 FPS" in the top-left corner as plain rectangles, so every
   build and renderer can draw it with clears (gpu_gl.c window pass, snxvk hdr.c present pass). Counted from presents,
   i.e. the frames that reach the screen, over half a second. Each rect: x, y (top-left origin), w, h, 0 back / 1 text */
int g_opt_show_fps=0;
/* Hold - to skip ([Gameplay] skip_cutscenes): while a cutscene the game marks skippable plays, holding - for 0.7 s
   presses + then - for the player (the game's own skip: + shows its prompt, - confirms; the DLL patch in code_141.c
   lets it work the first time). The prompt (gpu_gl.c skip_prompt_draw) shows "Hold (-) to skip" meanwhile.
   Dread v2.1.0 layout: cutscene manager = [[GOT 0x9CBF0F0]], its player at +88; on the player +116 = skippable,
   +1200 = state (2 playing, 6 skipping) - read the way the game's can-skip check F_906E2A0 reads them.
   skip_cutscenes=2: the same skip runs by itself as soon as a skippable cutscene or the story pages play */
int g_opt_skip_cut=0;
volatile int g_skip_prompt;            /* a skippable cutscene is playing */
volatile float g_skip_hold;            /* 0..1 while - is held, 1 while the skip is sent */
static int guest_readable(u64 a, u64 n){ if(!a || a>=AS_SIZE || n>AS_SIZE-a) return 0; MemBlock b; mem_query(a,&b);
  return (b.perm&PERM_R) && a>=b.addr && a-b.addr+n<=b.size; }
/* 1 = a skippable cutscene plays, 2 = story pages (the new-game intro): their page controller is [[GOT 0x9D30938]],
   +89 enabled and +88 showing; the DLL patch in code_127.c runs its own finish F_8ECEA24 on SWR_SKIP_INTRO=1 */
int cutscene_skippable_now(void){
  static int force=-1; if(force<0) force=getenv("SWR_TEST_SKIP_PROMPT")!=NULL;   /* test: show the prompt at any time */
  if(force) return 1;
  if(!g_opt_skip_cut) return 0;
  { u64 slot=0x9D30938; if(guest_readable(slot,8)){ u64 p=gr64(slot); if(guest_readable(p,8)){ u64 o=gr64(p);
        if(guest_readable(o,90) && GP(o)[89] && GP(o)[88]) return 2; } } }
  u64 slot=0x9CBF0F0; if(!guest_readable(slot,8)) return 0;
  u64 p=gr64(slot); if(!guest_readable(p,8)) return 0;
  u64 mgr=gr64(p); if(!guest_readable(mgr+88,8)) return 0;
  u64 pl=gr64(mgr+88); if(!guest_readable(pl,1204)) return 0;
  return GP(pl)[116] && gr32(pl+1200)==2;
}
static void env_switch(const char* name, int on);
static u64 g_t0;
/* Start in the newest save ([Launcher] continue=1, --continue). The game patch in code_154.c (dread_v210_patches.json)
   makes the calls the file select makes once the main menu shows its title: LoadProfile, the menu to its file menu,
   LoadGame "savedata" (CONTINUE), in one frame, so no menu is drawn. The runtime picks the file: the profile folder
   whose files were written last (the save files hold no date), in the folder the game uses (a Randovania seed's own one
   when a seed runs), and writes it into the game code's swr_continue_slot. swr_continue_step comes back: 1 profile
   loading, 2 game loading, -1 failed. A file that does not start within 30 s is given up: the title stays as usual */
int g_opt_continue=0;
int g_again;                    /* this copy was started again by a crash's message: 1 a crash, 2 a lost GPU device (crash_start_again) */
static int g_again_slot=-2;     /* with the file that was played: 0..2, -1 unknown, -2 none was loaded */
static volatile int* g_cont_slot; static volatile int* g_cont_step; static u64 g_cont_t0; static int g_cont_seen;
static int continue_newest_slot(void){
  int best=-1; long long bt=0; char base[1300]; extern const char* rando_running(void); const char* seed=rando_running();
  if(seed[0]) snprintf(base,sizeof base,"%srandovania/%s/user",path_dir(SP_SAVES),seed); else snprintf(base,sizeof base,"%suser",path_dir(SP_SAVES));
  for(int s=0;s<3;s++){ static const char* const F[]={"pkprfl.bmssv","common.bmssv","samus.bmssv"};
    for(int i=0;i<3;i++){ char p[1400]; struct stat st; snprintf(p,sizeof p,"%s/profile%d/%s",base,s,F[i]);
      if(!stat(p,&st) && (best<0 || (long long)st.st_mtime>bt)){ best=s; bt=(long long)st.st_mtime; } } }
  return best; }
static void continue_setup(void){   /* after the game code and the RomFS mods are loaded, before the game starts */
  if(!g_opt_continue) return;
  extern void* g_code_mod;
  g_cont_slot= g_code_mod? (volatile int*)plat_dl_sym(g_code_mod,"swr_continue_slot") : NULL;
  g_cont_step= g_code_mod? (volatile int*)plat_dl_sym(g_code_mod,"swr_continue_step") : NULL;
  if(!g_cont_slot || !g_cont_step){ WARN("continue: needs the game code rebuilt (PLAY on the Play screen does it)\n"); return; }
  int known= g_again && g_again_slot>=0, slot= known? g_again_slot : continue_newest_slot();
  if(slot<0){ LOG("continue: no save file: the game starts as usual\n"); return; }
  *g_cont_slot=slot; g_cont_t0=plat_ns(); LOG("continue: file %02d, %s\n",slot+1,known? "the one played before the restart" : "the newest save"); }
static void continue_poll(void){   /* 60 Hz loop: what the patch did, and when */
  extern int swr_scenario_seen(void);
  if(!g_cont_slot || *g_cont_slot<0) return;
  int st=*g_cont_step; double t=(double)(plat_ns()-g_t0)/1e9;
  if(st!=g_cont_seen){ g_cont_seen=st;
    if(st==1) LOG("continue: file %02d loading (%.1f s after start)\n",*g_cont_slot+1,t);
    else if(st==2) LOG("continue: game loading (%.1f s after start)\n",t);
    else if(st<0){ WARN("continue: the game did not take the call: the title stays\n"); *g_cont_slot=-1; return; } }
  if(st==2 && swr_scenario_seen()){ LOG("continue: playing, %.1f s after start\n",t); *g_cont_slot=-1; return; }
  if(st<2 && plat_ns()-g_cont_t0>30000000000ull){ WARN("continue: no main menu title in 30 s: the game starts as usual\n"); *g_cont_slot=-1; } }
/* 3 = an ADAM (or professor) conversation at a Navigation Station: the game's dialog sequence [0x7A753A80] (0xa0
   bytes: +0x18/+0x20 the finish callback, set while a conversation with a finish runs; +0x60/+0x68 the lines still
   queued) has a page up on the game's dialog composition (game manager [[GOT 0x9CBF088]] +0x2260 -> +0x10, +0xb4
   shown). A skip sets SWR_SKIP_DIALOG=1: the patch in code_135.c (F_8FBE564, the page-close callback) then drops the
   queued lines, so closing the page runs the conversation's own finish (the station's +0x3c0 callback), as after the
   last line; the runtime presses A until the finish has run (the text completes, the page closes) */
static u64 dialog_seq(void){ u64 s=0x7A753A80; if(!guest_readable(s,8)) return 0; u64 d=gr64(s); return guest_readable(d,0xa0)? d : 0; }
static u64 dialog_page(void){ u64 s=0x9CBF088; if(!guest_readable(s,8)) return 0; u64 g=gr64(s); if(!guest_readable(g,8)) return 0;
  u64 gm=gr64(g); if(!guest_readable(gm+0x2260,8)) return 0; u64 h=gr64(gm+0x2260); if(!guest_readable(h+0x10,8)) return 0;
  u64 t=gr64(h+0x10); return guest_readable(t,0xb8)? t : 0; }
static int dialog_skippable_now(void){ u64 d=dialog_seq(); if(!d || !gr64(d+0x20)) return 0; u64 t=dialog_page(); return t && GP(t)[0xb4]; }
/* TEST: SWR_TRACE_SKIP=1 logs the cutscene player and the dialog state as they change */
static void skip_trace(u64 b, int can){
  static int on=-1; if(on<0) on=getenv("SWR_TRACE_SKIP")!=NULL; if(!on) return;
  static u8 snap[1280]; static u64 snap_t; static int pp;
  u64 pl=0, dl=dialog_seq(), pg=dialog_page();
  { u64 s=0x9CBF0F0; if(guest_readable(s,8)){ u64 p=gr64(s); if(guest_readable(p,8)){ u64 m=gr64(p); if(guest_readable(m+88,8)){ u64 q=gr64(m+88); if(guest_readable(q,1280)) pl=q; } } } }
  u64 now=plat_ns(); int p=(b&(1ull<<10))!=0;
  static char last[320]; char cur[320];
  snprintf(cur,sizeof cur,"can %d pl %d skp %d st %u 504 %d | dlg %d fn %llx n %u done %d voice %llx | page %d shown %d",can,pl!=0,pl?GP(pl)[116]:-1,pl?gr32(pl+1200):0,pl?GP(pl)[0x504]:-1,
    dl!=0,dl?(unsigned long long)gr64(dl+0x20):0ull,dl?gr32(dl+0x68):0,dl?GP(dl)[0x99]:-1,dl?(unsigned long long)gr64(dl+8):0ull,pg!=0,pg?GP(pg)[0xb4]:-1);
  if(strcmp(cur,last)){ strcpy(last,cur); LOG("skiptrace: %s (buttons %llx)\n",cur,(unsigned long long)b); }
  if(p && !pp){ if(pl) memcpy(snap,GP(pl),sizeof snap); snap_t=now; LOG("skiptrace: + down\n"); }
  if(snap_t && now-snap_t>400000000ull){ snap_t=0; char o[2048]; int n=0;
    if(pl) for(int i=0;i<1280 && n<1900;i++) if(GP(pl)[i]!=snap[i]) n+=snprintf(o+n,sizeof o-n," %x:%02x>%02x",i,snap[i],GP(pl)[i]);
    o[n]=0; LOG("skiptrace: player bytes changed 0.4 s after +:%s\n",o); }
  pp=p; }
/* One skip for everything skip_cutscenes covers, with one prompt (ours, both renderers) and one button: hold - for
   0.7 s, or with skip_cutscenes=2 by itself. In a cutscene the game's own gesture (+, then -) still skips: + is kept
   from the game, so its own "skip" prompt never opens over ours, and - within 3 s of it skips at once, the same way.
   A cutscene skip is the game's own: + then - sent to it (as a player skipping a seen cutscene). Story pages: the
   code_127.c patch (SWR_SKIP_INTRO). Conversations: the code_135.c patch (SWR_SKIP_DIALOG) and A presses */
u64 skip_hold_filter(u64 b){   /* Switch button bits: 0 = A, 10 = +, 11 = - */
  static u64 held_since, seq, tap, plus_t, dlg_t, dlg_last; static int done, intro_req, pm_prev, plus_mask;
  const u64 A=1, PLUS=1ull<<10, MINUS=1ull<<11, HOLD=700000000ull;
  u64 now=plat_ns(); int can=cutscene_skippable_now(); if(!can && g_opt_skip_cut && dialog_skippable_now()) can=3;
  extern int g_opt_skip_rides, ride_skippable_now(void), ride_hidden(void); extern void ride_skip(void);   /* 4 = a ride (rideskip.c) */
  if(ride_hidden()){ g_skip_prompt=0; g_skip_hold=0; held_since=0; tap=0; done=1; return 0; }   /* nothing reaches the game while it runs unseen */
  if(!can && ride_skippable_now()) can=4;
  g_skip_prompt=can; skip_trace(b,can);
  { static int pc=-1, pm; int m=(b&MINUS)!=0; if(can!=pc || m!=pm){ if(g_opt_skip_cut) LOG("cutscene: skippable %d, - %s\n",can,m? "down" : "up"); pc=can; pm=m; } }
  int m_edge=(b&MINUS) && !pm_prev; pm_prev=(b&MINUS)!=0;
  if(intro_req && can!=2){ intro_req=0; env_switch("SWR_SKIP_INTRO",0); }   /* the pages closed: request done */
  if(dlg_t){   /* a conversation skip: A, 60 ms down / 60 ms up, until its finish has run (6 s at most) */
    u64 d=dialog_seq(), el=now-dlg_t;
    if(!d || !gr64(d+0x20) || el>6000000000ull){ dlg_t=0; done=1; env_switch("SWR_SKIP_DIALOG",0);
      LOG("cutscene: the conversation %s\n", el>6000000000ull? "did not end in 6 s" : "ended"); }
    else { b&=~(A|MINUS); if((el/60000000ull)&1) b|=A; g_skip_hold=1; return b; } }
  if(can!=1) plus_t=0;
  if(!(b&PLUS)) plus_mask=0;
  if(can==1 && (b&PLUS)){ plus_mask=1; if(!seq) plus_t=now; }   /* the game's prompt stays shut: ours is the one */
  if(plus_mask) b&=~PLUS;   /* until released, also after the cutscene (no pause menu from it) */
  int go=0;
  if(can==4){ if(g_opt_skip_rides==2) go=2; }
  else if(g_opt_skip_cut==2 && can && !seq && !intro_req && !done){   /* skip by itself: what a held - does, tried again after 1.5 s */
    static u64 last; if(!last || now-last>1500000000ull){ last=now; go=2; } }
  if(can==1 && plus_t && m_edge && now-plus_t<3000000000ull && !seq){ plus_t=0; go=3; }
  if(seq){ u64 el=now-seq; b&=~(PLUS|MINUS);   /* + for 120 ms, nothing, then - for 120 ms */
    if(el<120000000ull) b|=PLUS; else if(el>=240000000ull && el<360000000ull) b|=MINUS; else if(el>=480000000ull){ seq=0; done=1; }
    g_skip_hold=1; return b; }
  if(!go){
    if(tap){ if(now-tap<120000000ull) b|=MINUS; else tap=0; }   /* a short press, handed on after its release */
    if(!(b&MINUS) || tap){ if(held_since && now-held_since<300000000ull && !(b&MINUS)) tap=now;
      held_since=0; if(!(b&MINUS)) done=0; g_skip_hold=0; return b; }
    if(done){ b&=~MINUS; held_since=0; g_skip_hold=0; return b; }   /* - still held after a skip: kept from the game */
    if(!can){ held_since=0; g_skip_hold=0; return b; }
    b&=~MINUS; if(!held_since) held_since=now;
    float f=(float)(now-held_since)/(float)HOLD; g_skip_hold=f>1? 1 : f;
    if(now-held_since<HOLD) return b;
    go=1; }
  held_since=0; tap=0; b&=~MINUS;
  static const char* const how[]={"","hold -","by itself","+ then -"};
  if(can==4){ done=1; ride_skip(); }
  else if(can==2){ intro_req=1; done=1; env_switch("SWR_SKIP_INTRO",1); LOG("cutscene: the story pages skip (%s)\n",how[go]); }
  else if(can==3){ if(dlg_last && now-dlg_last<1000000000ull) return b;   /* the last one just ended */
    dlg_t=dlg_last=now; env_switch("SWR_SKIP_DIALOG",1); LOG("cutscene: the conversation skips (%s)\n",how[go]); }
  else { seq=now; g_skip_hold=1; LOG("cutscene: skips (%s)\n",how[go]); }
  return b;
}
static int fps_rects(int W,int H,int (*r)[5],int max){
  static u64 t0;static u32 frames;static int fps=-1;
  if(!g_opt_show_fps){t0=0;frames=0;fps=-1;return 0;}
  u64 now=plat_ns();if(!t0)t0=now;else frames++;
  if(now-t0>=500000000ull){fps=(int)(((u64)frames*2000000000ull/(now-t0)+1)/2);t0=now;frames=0;}
  static const u8 digit[10]={0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F};
  u8 glyph[8];int ng=0;
  if(fps<0)glyph[ng++]=0x40;
  else{char t[8];int k=snprintf(t,sizeof t,"%d",fps>999?999:fps);for(int i=0;i<k;i++)glyph[ng++]=digit[t[i]-'0'];}
  glyph[ng++]=0;glyph[ng++]=0x71;glyph[ng++]=0x73;glyph[ng++]=0x6D;   /* space F P S */
  float s=(float)H/1080.f;if(s<0.5f)s=0.5f;(void)W;
  int dh=(int)(26*s+0.5f),dw=(int)(14*s+0.5f),t=(int)(3*s+0.5f),gap=(int)(6*s+0.5f),pad=(int)(8*s+0.5f),x0=(int)(16*s+0.5f),y0=x0;
  if(t<2)t=2;
  int n=0,total=ng*dw+(ng-1)*gap;
  if(n<max){r[n][0]=x0-pad;r[n][1]=y0-pad;r[n][2]=total+2*pad;r[n][3]=dh+2*pad;r[n][4]=0;n++;}
  int half=dh/2;
  for(int i=0;i<ng;i++){int x=x0+i*(dw+gap),y=y0;
    const int seg[7][4]={{x,y,dw,t},{x+dw-t,y,t,half+t/2},{x+dw-t,y+half-t/2,t,dh-half+t/2},{x,y+dh-t,dw,t},{x,y+half-t/2,t,dh-half+t/2},{x,y,t,half+t/2},{x,y+half-t/2,dw,t}};
    for(int k=0;k<7&&n<max;k++)if(glyph[i]>>k&1){r[n][0]=seg[k][0];r[n][1]=seg[k][1];r[n][2]=seg[k][2];r[n][3]=seg[k][3];r[n][4]=1;n++;}}
  return n;
}
/* top left: the performance overlay (perf_overlay.c) or else the FPS counter, the speedrun timer below them (speedrun.c);
   the input display in a bottom corner (perf_overlay.c) */
int fps_overlay_rects(int W,int H,int (*r)[5],int max){
  extern int speedrun_overlay_rects(int,int,int,int(*)[5],int), perf_box_rects(int,int,int(*)[5],int), perf_box_lines(void);
  extern int input_display_rects(int,int,int(*)[5],int);
  int n=perf_box_rects(W,H,r,max), lines;
  if(n) lines=perf_box_lines(); else { n=fps_rects(W,H,r,max); lines=n>0; }
  n+=speedrun_overlay_rects(W,H,lines,r+n,max-n);
  return n+input_display_rects(W,H,r+n,max-n); }
/* colour of an overlay rectangle (r[4] of fps_overlay_rects), sRGB 0..1 */
void overlay_rgb(int code, float c[3]){
  static const float t[8][3]={{0,0,0},{1.0f,0.92f,0.2f},{1,1,1},{0.35f,1.0f,0.45f},{0.6f,0.6f,0.6f},{0.45f,0.8f,1.0f},{1.0f,0.3f,0.25f},{0.22f,0.22f,0.22f}};   /* 6 red, 7 dark grey */
  int i= code>=0 && code<8? code : 2; c[0]=t[i][0]; c[1]=t[i][1]; c[2]=t[i][2]; }
/* lines of seven-segment text in the top-left corner (the skip prompt goes below them) */
int overlay_lines(void){ extern int speedrun_overlay_lines(void), perf_box_lines(void);
  return (g_opt_show_fps>=2? perf_box_lines() : g_opt_show_fps? 1 : 0)+speedrun_overlay_lines(); }
int g_opt_audio_eos_sample_count=1;   /* always on (cinematic clock ~2x and cut music without it); SWR_AUDIO_OLD_EOS=1 = off, tests only */
char g_opt_pad_map[128]="";   /* physical-position button remapping, empty = identity */
char g_opt_kb_map[256]="";    /* keyboard keys per game button (backend_win32.c keymap), empty = default */
int g_opt_ctrl_api=0, g_opt_ctrl_index=0, g_opt_deadzone=7000;
char g_opt_button_icons[16]="auto";
int g_opt_mouse_aim=1, g_opt_mouse_sens=100, g_opt_mouse_toggle=0;   /* [Input] mouse free aim (backend_win32.c / backend_linux.c mouse_apply) */
int g_opt_paddle[4]={-1,-1,-1,-1};   /* [Input] paddle_*: back buttons (sdl3.c) */
char g_opt_mouse_buttons[64]="y,l,r,-,-";   /* left, right, middle, back, forward -> Switch buttons */   /* [Input] button_icons: auto, switch, xbox, ps4, ps5 (svc_fs.c romfs_apply_mods) */   /* [Input]: api 0 auto, 1 SDL2, 2 XInput */
int g_opt_diag=0;
int g_opt_docked=0, g_opt_lang=1, g_opt_res=1, g_opt_fps=1, g_opt_vsync=0, g_opt_drs=0;
int g_opt_ao=0;           /* ambient_occlusion 0..100, read by gpu_gl.c / snxvk dlss.c (XeGTAO) */
int g_opt_ssr=0;          /* rough_ssr 0..100: reflections on rough surfaces (ssr/ssr.glsl) */
int ssr_started(void){ static int on=-1; if(on<0) on= g_opt_ssr>0; return on; }   /* asked first by the renderer, after the .ini: turning it on later needs a restart */
int g_opt_gi=0;           /* ssgi 0..100, screen-space global illumination (ssgi/ssgi.glsl) */
int g_opt_rtao=0;         /* ray_traced_ao 0..100, read by snxvk dlss.c (native Vulkan, ray queries; Windows only; restart) */
int g_rt_supported=0;     /* the native Vulkan device can ray-trace (snxvk_glue.c, after the device starts): the F1 menu's row */
int g_opt_taa=0;          /* taa, read by gpu_gl.c (restart: it changes the vertex shaders) */
int g_opt_fast_load=0;     /* fast_loading, read by kernel.c SleepThread and fastload.c */
int g_opt_sleep_waits=1;   /* sleep_waits, read by glq.c */
static int aspect_given;   /* ini aspect= seen: ultrawide= no longer applies */
int g_opt_hdr_ui=0;   /* HDR from the game's tone map (snxvk tonemap.c): HUD and menus in nits (0 = paper white) */
int g_opt_hdr=0, g_opt_hdr_paper=0, g_opt_hdr_peak=0;   /* HDR output (native Vulkan): on, paper white (UI white) in nits (0 = Windows' SDR content brightness), peak (0 = the display's) */
/* its grading, RenoDX's sliders: exposure 0-2 (1 = none); highlights, shadows, contrast, saturation 0-100 (50 = none) */
float g_opt_hdr_exposure=1.0f; int g_opt_hdr_highlights=50, g_opt_hdr_shadows=50, g_opt_hdr_contrast=50, g_opt_hdr_saturation=50;
int g_opt_aniso=0;         /* anisotropy: 0 = the game's, else at least that much (gpu_gl.c samplers, native Vulkan) */
int g_opt_tex_threads=0;   /* texture_threads, read by gpu_gl.c pf_run: 0 auto, 1 off */
int g_opt_ff=0, g_opt_ff_speed=3;   /* fast_forward (Tab / L3+R3 toggles a faster game clock), fast_forward_speed */
int g_opt_ff_hold=0, g_opt_game_speed=100;   /* fast_forward_hold (turbo only while held), game_speed (slow motion, percent) */
extern volatile int g_fatal_up;   /* plat.c fatal(): its message is on screen */
int g_opt_volume=100;      /* [Audio] volume: master output level in percent (audio.c), live */
float g_opt_resf=1.0f; int g_opt_shadows=1; int g_opt_shadow_res=1; int g_opt_bloom_hq=0; int g_opt_game_fxaa=0; int g_opt_cmp_low=1; int g_opt_resdyn=0; int g_opt_prof=0; float g_opt_resmin=0.6f;
static char g_hints_path[1200];

/* ============================================================ exports for the generated code */
static PMutex g_hint_lock; static u64* g_hints; static int g_nhints, g_caphints, g_hints_dirty;

static void rt_note_hint(u64 pc){
  pm_lock(&g_hint_lock);
  for(int i=g_nhints-1;i>=0 && i>=g_nhints-64;i--) if(g_hints[i]==pc){ pm_unlock(&g_hint_lock); return; }
  int found=0; for(int i=0;i<g_nhints;i++) if(g_hints[i]==pc){ found=1; break; }
  if(!found){ if(g_nhints==g_caphints){ g_caphints=g_caphints?g_caphints*2:256; g_hints=realloc(g_hints,8*g_caphints); } g_hints[g_nhints++]=pc; g_hints_dirty=1;
    LOGV("interpreter: entering %llx (not recompiled)\n",(unsigned long long)pc); }
  pm_unlock(&g_hint_lock); }

static void hints_write(void){
  if(!g_hints_dirty) return; FILE* f=fopen(g_hints_path,"w"); if(!f) return;
  pm_lock(&g_hint_lock); for(int i=0;i<g_nhints;i++) fprintf(f,"%llx\n",(unsigned long long)g_hints[i]); g_hints_dirty=0; pm_unlock(&g_hint_lock); fclose(f); }
void save_hints(void){ extern void ach_exit(void); ach_exit(); hints_write(); }   /* every normal exit; ach_exit can wait for a slow disk, so not for the 60 Hz loop */

static void load_hints(void){ FILE* f=fopen(g_hints_path,"r"); if(!f) return; char ln[64]; while(fgets(ln,sizeof ln,f)){ u64 v=strtoull(ln,NULL,16); if(v){ if(g_nhints==g_caphints){ g_caphints=g_caphints?g_caphints*2:256; g_hints=realloc(g_hints,8*g_caphints);} g_hints[g_nhints++]=v; } } fclose(f); }

void kernel_dump_regs(CPU* c);

/* #147: the game called through a null function pointer (pc 0 = a missing object's vtable). Its own code has no check
   there, so a Switch stops at the same point (a data abort on the null object). In practice a mod, a cheat or an edited
   save gives the game a state it never reaches by itself: say so, with the calling game code and the mods and cheats
   that were on, instead of "Unsupported instruction 00000000 at 0". Known site: lr 8309F8C = CAbilityEnergyWave start
   (Omega Cannon) with ITEM_CENTRAL_UNIT_DECAYED_ENERGY > 0: it looks up a gun by a CStrId no game code constructs */
static void rt_null_call(CPU* c, u64 pc){
  extern char g_mods_on[]; extern int g_cheats_on; u64 lr=c->x[30];
  const char* here= lr==0x8309F8Cull? "\n\nHere: Samus had decayed central-unit energy (ITEM_CENTRAL_UNIT_DECAYED_ENERGY) when the "
    "Omega Cannon started. The game never gives that energy by itself: a mod or an edited save did." : "";
  fatal("The game called a function that doesn't exist (address %llx, from game code at %llx).%s\n\n"
        "The game has no check for this, so it would stop here on a Switch too. It usually comes from a mod, a cheat or an "
        "edited save that puts the game in a state it never reaches by itself.\n\n"
        "Mods on: %s\nCheats on: %d\n\nPlay on without that mod or cheat, or load a save from before it was used.",
        (unsigned long long)pc,(unsigned long long)lr,here,g_mods_on[0]? g_mods_on : "none",g_cheats_on); }

static void rt_undef(CPU* c, u64 pc, u32 w){
  WARN("\nUnsupported instruction %08x at %llx\n",w,(unsigned long long)pc); c->pc=pc; kernel_dump_regs(c);
  save_hints(); if(pc<0x1000) rt_null_call(c,pc);
  fatal("Unsupported instruction %08x at %llx",w,(unsigned long long)pc); }

static void rt_brk(CPU* c, u64 pc, u32 imm){ WARN("\nBRK #%u at %llx\n",imm,(unsigned long long)pc); c->pc=pc; kernel_dump_regs(c); save_hints(); fatal("The game executed BRK at %llx",(unsigned long long)pc); }

u64 g_t0_ns(void){ return g_t0; }
/* guest clock. Normally == real time. In smooth recording mode (F7) it runs slower than real time so that
   every frame spans ~1/recording_fps of guest time, which gives a steady video even when the PC can't keep up.
   It never stops, so guest timeouts still fire. vsync follows it too. */
volatile int g_vt_on, g_rec_active; int g_opt_rec_smooth=1, g_opt_rec_fps=60;
static PMutex g_vt_m; static int g_vt_mi;
static u64 g_vt_ar, g_vt_av, g_vt_lastfr; static double g_vt_s=1.0, g_vt_fr=0;   /* anchor + rate */
static volatile u64 g_vt_max;

/* time since an anchor, never negative: a time read just before another thread moved the anchor is older than it. The
   unsigned difference was then centuries; g_vt_max kept that value and the guest clock stood still for good */
static double ns_since(u64 r, u64 anchor){ i64 d=(i64)(r-anchor); return d>0? (double)d : 0.0; }
static u64 guest_ns_raw(u64 r){ return g_vt_av+(u64)(ns_since(r,g_vt_ar)*g_vt_s); }

/* Fast forward: while active the guest clock runs g_ff_s times faster than real time (elevator and other
   rides are fixed-length animations driven by the game's measured delta time). Kept as an accumulated
   offset so the clock never steps back when it is switched on or off. Unused until switched on.
   Slow motion (game_speed below 100) is the same clock at g_ff_s below 1: the offset then goes negative, and the clock
   still only moves forward. The audio renderer's 5 ms event runs on real time (svc_core.c audio_clock), so the sound
   keeps its pitch at every speed. */
static volatile int g_ff_used; static double g_ff_s=1.0; static u64 g_ff_r0; static i64 g_ff_off; static PMutex g_ff_m;
static i64 ff_off(u64 r){ return g_ff_s!=1.0? g_ff_off+(i64)(ns_since(r,g_ff_r0)*(g_ff_s-1.0)) : g_ff_off; }
/* Freeze game (#129): g_freeze_req = asked for (freeze key, freeze button, in-game menu); g_freeze_on = in effect. The thread
   that presents parks in vi QUEUE_BUFFER (svc_vi.c freeze_hold) and shows its frame again, the guest clock stands still (rate 0
   on this clock) and the audio renderer's 5 ms event pauses (svc_core.c audio_clock), so the game stops in place, no pause menu */
volatile int g_freeze_req, g_freeze_on; int g_opt_freeze_key=19;   /* [Input] freeze_key, 19 = Pause */
static volatile double g_ff_cur=1.0;   /* the rate ff_poll wants; the freeze puts it back */
/* the clock takes the rate wanted now. The time and the rate are read inside the lock: ff_poll and the freeze call this
   from two threads, and guest_ns reads on all of them. g_ff_m: pm_init in swr_main */
static void ff_set(void){ pm_lock(&g_ff_m); u64 r=plat_ns()-g_t0;
  g_ff_off=ff_off(r); g_ff_r0=r; g_ff_s= g_freeze_on? 0.0 : g_ff_cur; g_ff_used=1; pm_unlock(&g_ff_m); }
/* Freeze when the window goes to the background ([Input] freeze_on_focus_loss) or player 1's controller goes away
   (freeze_on_pad_loss); both off by default. They ask for the #129 freeze. g_fz_auto = what this freeze is for (1 the
   window, 2 the controller); it ends when none is left: the window back in front, or a controller back / any key,
   click or button (a keyboard player is never left frozen). The freeze key, button or menu takes it over (clears
   g_fz_auto); a freeze the player started is never ended by these. The backends call swr_autofreeze_poll from their
   input poll, on the frontend thread, which keeps running while the game is frozen */
int g_opt_fz_focus, g_opt_fz_pad; static volatile int g_fz_auto;
/* tests: with SWR_TEST_SKIP_FROZEN=1 the replay, captures and exit frame count only the game's own pictures, not the ones
   shown again during a freeze (svc_vi.c freeze_hold), so a route with a freeze stays in step with one without */
volatile u32 g_fz_presents;
int swr_test_frames(void){ static int on=-1; if(on<0) on=getenv("SWR_TEST_SKIP_FROZEN")!=NULL; return on? g_frames-(int)g_fz_presents : g_frames; }
void swr_freeze_toggle(const char* by){ g_fz_auto=0; g_freeze_req=!g_freeze_req; LOG("freeze: %s (%s)\n",g_freeze_req? "on" : "off",by? by : "?"); }
/* focused: the window is in front. pad: player 1 has a controller (1), has none (0), unknown (-1). pressed: since the last call a key or
   click (1) or a controller button (2) went down; held: one is down now. Returns 1 while the input that ended a controller
   freeze is still held: the backend gives the game no input then (it would jump or shoot on resuming) */
int swr_autofreeze_poll(int focused, int pad, int pressed, int held){
  static int pad_was=-1, latch, foc_was=1; static u64 gone_at;
  /* tests: SWR_TEST_FOCUS / SWR_TEST_PAD = "ms:0,ms:1,..." = the window / controller lost (0) or back (1) from that time
     (ms since the first poll); SWR_TEST_PAD_PRESS = "ms,ms,..." = a button pressed then */
  { static const char *tf, *tp, *tk; static int ld; static u64 t0, tk_last; if(!ld){ ld=1; tf=getenv("SWR_TEST_FOCUS"); tp=getenv("SWR_TEST_PAD"); tk=getenv("SWR_TEST_PAD_PRESS"); t0=plat_ns(); }
    u64 el=(plat_ns()-t0)/1000000ull;
    for(int w=0;w<2;w++){ const char* q= w? tp : tf; int v=-1;
      while(q && *q){ u64 t=strtoull(q,(char**)&q,10); if(*q!=':') break; q++; int x=(int)strtol(q,(char**)&q,10); if(el>=t) v=x; if(*q==',') q++; }
      if(v>=0){ if(w) pad=v; else focused=v; } }
    for(const char* q=tk; q && *q;){ u64 t=strtoull(q,(char**)&q,10); if(el>=t && t>tk_last){ tk_last=t; pressed|=2; } if(*q!=',') break; q++; } }
  int a=g_fz_auto, n=a; const char* why=NULL; int mine= !g_freeze_req || a;   /* not a freeze the player started */
  if(a&1){ if(focused || (pressed&1)) n&=~1; }   /* a key or click only reaches a window in front (gamescope may send no FocusIn) */
  else if(!focused && foc_was && g_opt_fz_focus && mine){ n|=1; why="the window is in the background"; }   /* on going to the background only */
  foc_was=focused;
  if(pad>0){ gone_at=0; pad_was=1; if(a&2){ n&=~2; latch=1; } }
  else if(pad==0 && pad_was==1 && !gone_at){ gone_at=plat_ns(); if(!gone_at) gone_at=1; }
  if(gone_at && plat_ns()-gone_at>200000000ull){ gone_at=0; pad_was=0;   /* gone for 200 ms: not one missed read */
    LOG("input: player 1's controller is gone\n");
    if(g_opt_fz_pad && mine){ n|=2; why="player 1's controller was disconnected"; } }
  if((a&2) && pressed){ n&=~2; latch=1; }
  if(n!=a){ g_fz_auto=n;
    if(n && !a){ g_freeze_req=1; LOG("freeze: on (%s)\n",why); }
    else if(!n){ if(g_freeze_req){ g_freeze_req=0; LOG("freeze: off (%s)\n",(a&1)? "the window is in front again" : "a controller is back or a key / button was pressed"); } }
    else if(why) LOG("freeze: also %s\n",why); }
  static u64 quiet; if(held || pressed) quiet=plat_ns();
  if(latch && !held && !pressed && plat_ns()-quiet>30000000ull) latch=0;   /* a quick click is held for 25 ms (tap_hold): it stays out of the game too */
  return latch; }
/* real time without the freezes (animspeed.c's timers): stands still while the game is frozen */
static volatile u64 g_fz_t0, g_fz_ns;
u64 swr_unfrozen_ns(void){ pm_lock(&g_ff_m); u64 n=g_freeze_on? g_fz_t0 : plat_ns(), v=n-g_fz_ns; pm_unlock(&g_ff_m); return v; }
void swr_clock_freeze(int on){ on=on!=0;
  pm_lock(&g_ff_m); if(on!=g_freeze_on){ u64 n=plat_ns(); if(on) g_fz_t0=n; else g_fz_ns+=n-g_fz_t0; g_freeze_on=on; } pm_unlock(&g_ff_m);
  ff_set(); }
volatile int g_ff_presses;   /* Tab presses (backend) */
volatile int g_ff_key_held;   /* Tab is down (backend): fast_forward_hold */
static void ff_poll(void){ static int on, seen, pad_prev; double want=1.0; double cur=g_ff_cur;
  extern int g_opt_ff, g_opt_ff_speed, g_opt_ff_hold, g_opt_game_speed;
  if(g_opt_ff){   /* Tab, or both stick clicks (L3+R3) on a controller, toggles it; with fast_forward_hold only while held */
    extern char g_photo_menu_sc[16], g_photo_fz[16], g_opt_photo_button[16]; extern int g_opt_photo_mode;   /* the same buttons open the menu, freeze or photo mode: Tab only */
    int taken= !strcmp(g_photo_menu_sc,"l3_r3") || !strcmp(g_photo_fz,"l3_r3") || (g_opt_photo_mode && !strcmp(g_opt_photo_button,"l3_r3"));
    int pad= !taken && (g_pad.buttons&0x30)==0x30;
    if(g_opt_ff_hold){ on= pad || g_ff_key_held; seen=g_ff_presses; }
    else { if(pad && !pad_prev) on=!on; if(g_ff_presses!=seen){ seen=g_ff_presses; on=!on; } }
    pad_prev=pad; }
  else on=0;
  if(on) want= g_opt_ff_speed>=2? (double)g_opt_ff_speed : 3.0;
  else if(g_opt_game_speed>=50 && g_opt_game_speed<100) want=g_opt_game_speed/100.0;   /* slow motion */
  /* animspeed.c: an elevator or train ride with fast_transit runs on this clock too (no on-screen fast-forward sign) */
  int ride=0; { extern double animspeed_poll(void); double r=animspeed_poll(); if(r>1.0 && !on){ want=r; ride=1; } }
  { extern void travelmap_poll(void); travelmap_poll(); }   /* travelmap.c: fast_travel_map */
  { extern void rideskip_poll(void); rideskip_poll(); }   /* rideskip.c: skip_rides */
  const char* e=getenv("SWR_FF"); if(e && *e && atof(e)>1.0) want=atof(e);   /* test hook (SWR_TEST_SETENV) */
  if(want!=cur){ g_ff_cur=want; ff_set(); LOG("%s: game clock x%.2f%s\n",want<1.0? "slow motion" : "fast forward",want,ride? " (ride)" : ""); }
  /* the sign on its own: a ride and the player's fast forward can want the same rate */
  { static int shown; int sign= want>1.0 && !ride? (int)want : 0; if(sign!=shown){ shown=sign; extern void backend_ff_status(int,int); backend_ff_status(sign!=0,(int)want); } } }

u64 guest_ns(void){
  u64 r, v;
  if(!g_vt_mi){ if(g_ff_used){ pm_lock(&g_ff_m); r=plat_ns()-g_t0; v=r+(u64)ff_off(r); pm_unlock(&g_ff_m); } else v=plat_ns()-g_t0; } else { pm_lock(&g_vt_m); v=guest_ns_raw(plat_ns()-g_t0); pm_unlock(&g_vt_m); }
  u64 m=__atomic_load_n(&g_vt_max,__ATOMIC_RELAXED);
  while(v>m){ if(__atomic_compare_exchange_n(&g_vt_max,&m,v,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)) return v; }
  return m; }

static void vt_rebase(u64 r, double s){ g_vt_av=guest_ns_raw(r); g_vt_ar=r; g_vt_s=s; }

static void vt_frame(void){
  if(!g_vt_mi) return;
  pm_lock(&g_vt_m); u64 r=plat_ns()-g_t0;
  /* cost per frame = GPU thread busy time. don't use full frame time, the game's own waits
     would feed back and slow the clock further */
  { extern u64 gpu_busy_ns(void); u64 b=gpu_busy_ns(); static u64 lb;
    if(g_vt_lastfr){ double d=(double)(b-lb); if(d>2e9) d=2e9;
      /* attack fast, release slow */
      if(g_vt_fr<=0 || d>g_vt_fr) g_vt_fr=d; else g_vt_fr=g_vt_fr*0.92+d*0.08; } lb=b; }
  g_vt_lastfr=r;
  double s=1.0; if(g_vt_on && g_vt_fr>0){ s=(1e9/(double)g_opt_rec_fps)/(g_vt_fr*1.25); if(s>1) s=1; if(s<0.02) s=0.02; }
  { static double fs=-1; if(fs<0){ const char* e=getenv("SWR_VT_SCALE"); fs= e? atof(e) : 0; } if(g_vt_on && fs>0) s=fs; }   /* test hook: force the clock rate */
  vt_rebase(r,s); pm_unlock(&g_vt_m); }

void vt_set(int on){
  static int lk; if(!lk){ if(!on) return; lk=1; pm_init(&g_vt_m); }
  if(!on){   /* the recording is over: the fast-forward clock goes on from here (fast forward, slow motion, freeze, rides) */
    g_vt_on=0; pm_lock(&g_vt_m); pm_lock(&g_ff_m);
    if(g_vt_mi){ u64 r=plat_ns()-g_t0; vt_rebase(r,1.0); g_ff_off=(i64)(g_vt_av-r); g_ff_r0=r; g_ff_used=1; g_vt_mi=0; }
    pm_unlock(&g_ff_m); pm_unlock(&g_vt_m); return; }
  if(!g_vt_mi){ g_vt_ar=plat_ns()-g_t0; g_vt_av=guest_ns(); g_vt_s=1.0; g_vt_mi=1; }   /* goes on from the guest clock: real time is behind it after a fast forward */
  pm_lock(&g_vt_m); vt_rebase(plat_ns()-g_t0,1.0); g_vt_fr=0; g_vt_lastfr=0; pm_unlock(&g_vt_m);
  g_vt_on= on && g_opt_rec_smooth; }

/* vsync ticks on guest time */
static void vsync_tick_vt(void){
  static u64 next; if(!g_vt_on){ next=0; vi_vsync_tick(); return; }
  u64 v=guest_ns(); if(!next) next=v;
  if(v>=next){ vi_vsync_tick(); next+=16666667ull; if(v>next+50000000ull) next=v; } }

u64 g_t0_ticks;   /* tick-domain counterpart of g_t0, taken right after it */
/* Hottest callee (every guest CNTVCT read and svcGetSystemTick). Normal play: one QPC read and one
   multiply-shift, instead of guest_ns() (double divide + a CAS on a global every thread contends on,
   which the game's busy-wait frame limiter hammers) and a second double multiply. Same epoch, same
   19.2 MHz rate, same truncation. The F7 smooth-recording clock (g_vt_mi) keeps the old path. */
static u64 rt_ticks(void){
  u64 value= LIKELY(!g_vt_mi && !g_ff_used)? plat_ticks_raw()-g_t0_ticks : (u64)((double)guest_ns()*0.0192);
  /* Observation only: layout resolved from F_8085CB8 in this game's C.
     No clock changes or sleeps; validate mapped storage before reading. */
  {static int checked;static FILE*f;static int frame=-1;static u64 polls;
   if(!checked){checked=1;const char*p=getenv("SWR_FRAME_CLOCK_CSV");if(p&&*p){f=fopen(p,"w");if(f)fprintf(f,"ns,frame,object,previous_polls,previous_us,current_us,elapsed_us,minimum_ms,target_fps,clamp_dt,output_dt\n");}}
   if(f){KThread*t=kthread_cur();if(t&&t->is_main&&t->cpu.x[30]==0x8085d70ull){
     if(frame!=g_frames){u64 obj=t->cpu.x[19];MemBlock b;mem_query(obj,&b);
       if((b.perm&PERM_R)&&obj>=b.addr&&b.size>=76&&obj-b.addr<=b.size-76){
         i64 prev,cur,elapsed,minimum;float fps,clamp,dt;
         memcpy(&prev,GP(obj+16),8);memcpy(&cur,GP(obj+24),8);memcpy(&elapsed,GP(obj+32),8);memcpy(&minimum,GP(obj+56),8);
         memcpy(&fps,GP(obj+64),4);memcpy(&clamp,GP(obj+68),4);memcpy(&dt,GP(obj+48),4);
         fprintf(f,"%llu,%d,%llx,%llu,%lld,%lld,%lld,%lld,%.9g,%.9g,%.9g\n",(unsigned long long)plat_ns(),g_frames,(unsigned long long)obj,(unsigned long long)polls,(long long)prev,(long long)cur,(long long)elapsed,(long long)minimum,fps,clamp,dt);
         if(g_frames%60==0)fflush(f);
       }frame=g_frames;polls=0;
     }polls++;
   }}
  }

  /* Inert diagnostic: observe actual SDK tick callers on the guest main thread.
     Return the same unscaled timestamp; never alter game timing. */
  static int checked;static FILE*trace;
  if(!checked){checked=1;const char*path=getenv("SWR_TRACE_MAIN_TICKS");if(path&&*path){trace=fopen(path,"w");if(trace)fprintf(trace,"guest_frame,pc,lr,ticks,host_ns,x19,x20,x21,x22\n");}}
  if(trace){KThread*t=kthread_cur();if(t&&t->is_main){
    static u64 last_lr[128];static int last_frame[128],used,rows;u64 lr=t->cpu.x[30];int slot=0;
    for(;slot<used;slot++)if(last_lr[slot]==lr)break;
    if(slot==used&&used<128){last_lr[used]=lr;last_frame[used++]=-1;}
    if(slot<128&&last_frame[slot]!=g_frames){last_frame[slot]=g_frames;
      fprintf(trace,"%d,%llx,%llx,%llu,%llu,%llx,%llx,%llx,%llx\n",g_frames,(unsigned long long)t->cpu.pc,(unsigned long long)lr,(unsigned long long)value,(unsigned long long)plat_ns(),(unsigned long long)t->cpu.x[19],(unsigned long long)t->cpu.x[20],(unsigned long long)t->cpu.x[21],(unsigned long long)t->cpu.x[22]);if((++rows&255)==0)fflush(trace);
    }
  }}return value;
}

void swr_fpcr_apply(CPU* c){
#if defined(__aarch64__)
  /* arm64 host: just load the guest FPCR (FZ, rounding, DN, AHP) */
  u64 v=(u64)(c->fpcr&0x07C00000u); __asm__ __volatile__("msr fpcr, %0"::"r"(v));
#elif defined(__x86_64__) || defined(_M_X64)
  u32 mx; __asm__ __volatile__("stmxcsr %0":"=m"(mx));
  mx&=~(0x8040u|0x6000u);
  if(c->fpcr&(1u<<24)) mx|=0x8040;                        /* FZ -> FTZ+DAZ */
  static const u32 rm[4]={0,0x4000,0x2000,0x6000}; mx|=rm[(c->fpcr>>22)&3];
  __asm__ __volatile__("ldmxcsr %0"::"m"(mx));
#else
  (void)c;
#endif
}

static void rt_fpcr(CPU* c){ swr_fpcr_apply(c); }

static void rt_sev(void){}

static void rt_wfe(CPU* c){ (void)c; plat_yield(); }
const RtAPI g_rtapi={swr_svc,rt_undef,rt_note_hint,rt_ticks,rt_brk,rt_fpcr,rt_sev,rt_wfe};

/* ============================================================ system errors */
/* Hang watchdog. A hang used to leave a log that just stops: the player kills the game and nothing says where it stood.
   This thread only looks: when the game has queued no picture for 10 s (not counting a freeze or the photo mode, which
   hold the picture on purpose) it logs once where the main thread is and what the renderer was doing, and when pictures
   come back, after how long. SWR_NO_WATCHDOG=1 = off */
static void watchdog_thread(void* a){ (void)a;
  extern volatile u32 g_vi_presents; extern volatile u64 g_msvc_lr, g_msvc_fp; extern volatile u32 g_msvc_imm, g_msvc_in, g_msvc_seq;
  extern volatile int g_freeze_req, g_freeze_on;
  u32 last=0, seq=g_msvc_seq, seq_pic=seq; u64 t_last=plat_ns(), t_seq=t_last; int said=0;
  for(;;){ plat_sleep_ns(1000000000ll);
    u32 n=g_vi_presents, s=g_msvc_seq; u64 now=plat_ns();
    if(s!=seq){ seq=s; t_seq=now; }   /* the main thread finished a service call since the last look */
    if(n!=last || g_freeze_req || g_freeze_on){ if(said) LOG("watchdog: pictures again after %.1f s\n",(now-t_last)/1e9); said=0; last=n; t_last=now; seq_pic=s; continue; }
    if(!n || said || g_exiting || now-t_last<10000000000ull) continue;
    said=1;
    u32 imm=g_msvc_imm; u64 lr=g_msvc_lr, fp=g_msvc_fp; int in=g_msvc_in && now-t_seq>=1500000000ull;
    if(in) logf_(0,"\n*** watchdog: no new picture for %.0f s; the game's main thread has been in service call 0x%x for about %.0f s (called from game code %llx) ***\n",
                 (now-t_last)/1e9,imm,(now-t_seq)/1e9,(unsigned long long)lr);
    else logf_(0,"\n*** watchdog: no new picture for %.0f s; the game's main thread still runs (%u service calls since the last picture, the last 0x%x from game code %llx) ***\n",
               (now-t_last)/1e9,s-seq_pic,imm,(unsigned long long)lr);
    if(in) for(int k=0;k<8&&fp;k++){ MemBlock b; mem_query(fp,&b); if(!(b.perm&PERM_R)||fp<b.addr||fp+16>b.addr+b.size) break;
        u64 next=gr64(fp),ret=gr64(fp+8); logf_(0,"  main thread stack[%d]=%llx\n",k,(unsigned long long)ret); if(next<=fp) break; fp=next; }
    { extern void glq_crash_note(void); glq_crash_note(); }
    { extern void snxvk_crash_note(void); snxvk_crash_note(); }
    { extern void snxvk_stall_note(void); snxvk_stall_note(); } } }   /* last: it asks the driver, which may be stuck too */
static void watchdog_start(void){ if(!getenv("SWR_NO_WATCHDOG")) plat_thread(watchdog_thread,NULL,256*1024); }

#if defined(_WIN32) && defined(SWR_HAVE_FRONTEND)
/* OpenGL crashed inside AMD's driver: a small file says so, and the next start picks Native Vulkan (dread_ui/fe.cpp
   amd_gl_crash_apply). Not when this launch was told which renderer to use, and not in the AMD test. Windows' own calls
   only: the crash may have left the C library's locks held */
static int amd_gl_remember(const void* pc){ extern int plat_module_of(const void*, char*, int, u64*); char mod[260]="?"; u64 off=0; plat_module_of(pc,mod,sizeof mod,&off);
  extern int g_amd_test; extern const char* settings_cli(const char*); if(g_amd_test || settings_cli("renderer")) return 0;
  char p[1400], m[340]; path_in(p,sizeof p,SP_SETTINGS,g_exedir,"amd_opengl_crashed.txt");
  int n=snprintf(m,sizeof m,"%s +%llx\r\n",mod,(unsigned long long)off); DWORD w=0;
  HANDLE f=CreateFileA(p,GENERIC_WRITE,0,NULL,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,NULL); if(f==INVALID_HANDLE_VALUE) return 0;
  int ok=WriteFile(f,m,(DWORD)n,&w,NULL) && w==(DWORD)n; CloseHandle(f); return ok; }
#endif

void crash_report(void* host_pc, void* fault, int sig){
  { extern void crash_freeze(void); crash_freeze(); }   /* glq.c; the handler already did, before its own first lines */
  fatal_own(); { extern int g_crash_offer; if(!g_crash_offer) g_crash_offer=1; }   /* plat.c: one report; its message offers to start again */
  KThread* t=kthread_cur(); int amd_gl=0;   /* in AMD's OpenGL driver; 2 = and the next start uses Native Vulkan */
  u64 ga=(u64)((u8*)fault-g_mem);
  logf_(0,"\n*** Crash (signal %d) at host pc=%p, access to %p (game address %llx) ***\n",sig,host_pc,fault,(unsigned long long)ga);
  { extern void rumble_stop_all(void); rumble_stop_all(); }   /* a crash during a rumble left the pad shaking (#93) */
  { extern void mem_report(char*,int); char mr[200]; mem_report(mr,sizeof mr); logf_(0,"  memory: %s\n",mr);
#ifdef _WIN32
    { extern char __ImageBase; u64 b=(u64)(size_t)&__ImageBase, p=(u64)(size_t)host_pc; if(p>=b && p<b+0x10000000ull) logf_(0,"  in the runtime itself (exe offset +%llx), thread %s\n",(unsigned long long)(p-b), kthread_cur()? "of the game" : "of the runtime (GPU, audio or window)");
      /* elsewhere: which DLL (a graphics driver's, a system one, the game code's) */
      else { extern int plat_module_of(const void*, char*, int, u64*); char mn[260]; u64 mo=0;
        if(plat_module_of(host_pc,mn,sizeof mn,&mo)) amd_gl= !_strnicmp(mn,"atio",4), logf_(0,"  in %s (+%llx), a thread %s\n",mn,(unsigned long long)mo, kthread_cur()? "of the game" : "of the runtime (GPU, audio, video or window): a graphics driver's DLL here points at the driver");
        else logf_(0,"  in no loaded module, a thread %s\n", kthread_cur()? "of the game" : "of the runtime"); } }
#ifdef SWR_HAVE_FRONTEND
    if(amd_gl || getenv("SWR_TEST_GL_CRASH_AMD")) amd_gl= amd_gl_remember(host_pc)? 2 : 1;   /* the variable: tests, SWR_TEST_GL_CRASH counts as AMD's */
#endif
#else
    { Dl_info di; if(dladdr(host_pc,&di) && di.dli_fname)   /* which shared object: a graphics driver's, a system one, the game code's */
        logf_(0,"  in %s (+%llx), a thread %s\n",di.dli_fname,(unsigned long long)((u8*)host_pc-(u8*)di.dli_fbase), kthread_cur()? "of the game" : "of the runtime (GPU, audio, video or window)"); }
#if defined(__linux__) && !defined(__ANDROID__)
    if(!kthread_cur()){ char tn[17]={0}; prctl(PR_GET_NAME,tn,0,0,0); logf_(0,"  runtime thread: %s\n",tn[0]? tn : "unnamed"); }
    { /* the calls that led here (through the signal frame): a driver crash shows which of our calls into it, and from where.
         The first lines are this handler. Offsets resolve with the same build's symbols */
      void* bt[32]; int n=backtrace(bt,32);
      for(int i=0;i<n;i++){ Dl_info d; if(dladdr(bt[i],&d) && d.dli_fname){ const char* b=strrchr(d.dli_fname,'/');
          logf_(0,"  call %2d: %s +%llx%s%s\n",i,b? b+1 : d.dli_fname,(unsigned long long)((u8*)bt[i]-(u8*)d.dli_fbase),d.dli_sname? " " : "",d.dli_sname? d.dli_sname : ""); }
        else logf_(0,"  call %2d: %p\n",i,bt[i]); } }
#endif
#endif
    if(ga && ga<0x1000000ull) logf_(0,"  the address is a null pointer plus an offset: the game probably got NULL from its allocator (out of memory?). Try memory_gb=6 in the .ini\n"); }
  if(g_mod){ /* closest recompiled fn below host pc */
    u64 best=0, ga2=0; for(u32 i=0;i<g_mod->nentries;i++){ u64 f=(u64)(size_t)g_mod->entry_fn[i]; if(f<=(u64)(size_t)host_pc && f>best){ best=f; ga2=g_mod->entry_addr[i]; } }
    if(best && (u64)(size_t)host_pc-best<0x100000) logf_(0,"  inside the recompiled code of game function %llx (+%llx on the host)\n",(unsigned long long)ga2,(unsigned long long)((u64)(size_t)host_pc-best)); }
  if(t){ logf_(0,"  thread %llu (%s)\n",(unsigned long long)t->id,t->name); kernel_dump_regs(&t->cpu); }
#ifdef _WIN32
  else { extern const char* plat_diag_role_get(void); const char* r=plat_diag_role_get(); logf_(0,"  runtime thread: %s\n", r? r : "none: a thread the graphics driver, Windows or another program started"); }
#endif
  { extern void glq_crash_note(void); glq_crash_note(); }
  { extern void snxvk_crash_note(void); snxvk_crash_note(); }
  save_hints();
#ifdef _WIN32
  { extern void plat_crash_details(void); plat_crash_details(); }
#endif
  if(amd_gl==2) fatal("AMD's OpenGL driver crashed. The game also runs without it: it uses Native Vulkan from the next start on (Graphics > Renderer).");
  if(amd_gl) fatal("AMD's OpenGL driver crashed. The game also runs without it: on the Play screen, set Graphics > Renderer to Native Vulkan.");
  fatal("The game crashed (invalid memory access). See the .log.");
}

/* ============================================================ options */
/* legacy (spanish) key names -> current ones */
static const char* const INI_ALIAS[][2]={
  {"modo_tv","docked"},{"idioma","language"},{"resolucion","resolution"},{"resolucion_dinamica","dynamic_resolution"},
  {"resolucion_minima","dynamic_resolution_min"},{"resolucion_dinamica_del_juego","game_dynamic_resolution"},{"sombras","shadows"},
  {"perfil","profile"},{"compilador_prioridad_baja","low_priority_shader_compiler"},{"vsync_forzado","forced_vsync"},
  {"grabacion_fluida","smooth_recording"},{"grabacion_fps","recording_fps"},{"lsfg_objetivo","lsfg_target"},
  {"lsfg_multiplicador","lsfg_multiplier"},{"lsfg_flujo","lsfg_flow"},{"lsfg_resolucion","lsfg_resolution"},
  {"lossless_ruta","lossless_path"},{"controles","touch_controls"},{"controles_opacidad","touch_controls_opacity"},{NULL,NULL}};

static const char* ini_norm(const char* k){ for(int i=0;INI_ALIAS[i][0];i++) if(!strcmp(k,INI_ALIAS[i][0])) return INI_ALIAS[i][1]; return k; }
/* everything we read, so the rewrite keeps unknown keys */
#define INI_MAXK 512
static char g_ini_k[INI_MAXK][64], g_ini_v[INI_MAXK][1024]; static int g_ini_n;
static int g_ini_got;     /* the last ini_load: 1 = read, 0 = no such file, -1 = it is there but can't be read (locked, no permission) */
static int g_ini_newer;   /* the first this many stored keys were changed in game while the file couldn't be read: they win over it */

static void ini_store(const char* k, const char* v){ for(int i=0;i<g_ini_n;i++) if(!strcmp(g_ini_k[i],k)){ strncpy(g_ini_v[i],v,1023); return; }
  if(g_ini_n<INI_MAXK){ strncpy(g_ini_k[g_ini_n],k,63); strncpy(g_ini_v[g_ini_n],v,1023); g_ini_n++; }
  else { static int said; if(!said){ said=1; WARN("settings: more than %d keys: %s and any others past that are not kept\n",INI_MAXK,k); } } }

static const char* ini_saved(const char* k, const char* def){ for(int i=0;i<g_ini_n;i++) if(!strcmp(g_ini_k[i],k)) return g_ini_v[i]; return def; }
/* one-launch settings (--key=value on the command line, cli_parse): they sit on top of the saved values for this launch
   only. ini_write never writes them, and a change of the same key in game replaces them (and that change is saved) */
#define CLI_MAXK 64
static char g_cli_k[CLI_MAXK][64], g_cli_v[CLI_MAXK][1024]; static int g_cli_n;
const char* settings_cli_at(int i, const char** v){ if(i<0 || i>=g_cli_n) return NULL; *v=g_cli_v[i]; return g_cli_k[i]; }   /* svc_launcher.c: a restart passes them on */
static const char* cli_get(const char* k){ for(int i=0;i<g_cli_n;i++) if(!strcmp(g_cli_k[i],k)) return g_cli_v[i]; return NULL; }
static void cli_drop(const char* k){ for(int i=0;i<g_cli_n;i++) if(!strcmp(g_cli_k[i],k)){
    LOG("settings: %s changed in game: its one-launch value (%s) ends\n",k,g_cli_v[i]);
    g_cli_n--; if(i<g_cli_n){ memcpy(g_cli_k[i],g_cli_k[g_cli_n],64); memcpy(g_cli_v[i],g_cli_v[g_cli_n],1024); } return; } }
static const char* ini_get(const char* k, const char* def){ const char* v=cli_get(k); return v? v : ini_saved(k,def); }
const char* settings_cli(const char* k){ return cli_get(k); }   /* the Play screen (dread_ui/fe.cpp) shows and drops them too */
void settings_cli_drop(const char* k){ cli_drop(k); }

static void env_switch(const char* name, int on);
int hid_ini(const char* k, const char* v);   /* svc_hid.c */
/* [Graphics] screen_shake on|reduced|off (or a percent): the game patch in code_146.c / code_063.c scales what the
   game's camera shakes add to the camera by swr_shake_pct. Position, physics and timing are the game's own */
static int g_opt_shake=100; static volatile int* g_shake_p;
static void shake_sync(void){ if(!g_shake_p || *g_shake_p==g_opt_shake) return; *g_shake_p=g_opt_shake; LOG("screen shake: %d%%\n",g_opt_shake); }
/* SWR_TRACE_SHAKE=file (tests): one line per shake update: frame, shake id (1 cross, 2 motion, 3 rand, 4 rotation,
   5 oscillation), then position xyz, direction xyz and roll before the shake, shaken, and kept */
static FILE* g_shake_tf;
static void shake_trace(unsigned m, const f32* w, const f32* n, const f32* o){
  if(!g_shake_tf) return; fprintf(g_shake_tf,"%d,%u",g_frames,m>>8);
  for(int i=0;i<7;i++) fprintf(g_shake_tf,",%.9g",w[i]); for(int i=0;i<7;i++) fprintf(g_shake_tf,",%.9g",n[i]); for(int i=0;i<7;i++) fprintf(g_shake_tf,",%.9g",o[i]);
  fputc('\n',g_shake_tf); static int lf; if(g_frames-lf>=30){ lf=g_frames; fflush(g_shake_tf); } }
int animspeed_ini(const char*, const char*);
static void ini_apply(const char* k, const char* v){
    if(!strcmp(k,"docked")) g_opt_docked=atoi(v);
    else if(!strcmp(k,"controller_map")){ snprintf(g_opt_pad_map,sizeof g_opt_pad_map,"%s",v); }
    else if(!strcmp(k,"menu_buttons")){ extern int g_opt_menu_swap; g_opt_menu_swap= !strcmp(v,"swap"); }
    else if(!strcmp(k,"remap_in_menus")){ extern int g_opt_remap_in_menus; g_opt_remap_in_menus= *v? atoi(v)!=0 : 1; }
    else if(!strcmp(k,"keyboard_map")){ snprintf(g_opt_kb_map,sizeof g_opt_kb_map,"%s",v); }
    else if(!strcmp(k,"freeze_key")){ extern int g_opt_freeze_key; g_opt_freeze_key= *v? atoi(v) : 19; if(g_opt_freeze_key<0 || g_opt_freeze_key>255) g_opt_freeze_key=0; }
    else if(!strcmp(k,"photo_key")){ extern int g_opt_photo_key; g_opt_photo_key= *v? atoi(v) : 120; if(g_opt_photo_key<0 || g_opt_photo_key>255) g_opt_photo_key=0; }   /* photo.c */
    else if(!strcmp(k,"photo_button")){ extern char g_opt_photo_button[16]; snprintf(g_opt_photo_button,16,"%s",*v? v : "l3_r3"); }
    else if(!strcmp(k,"menu_shortcut")){ extern char g_photo_menu_sc[16]; snprintf(g_photo_menu_sc,16,"%s",*v? v : "home"); }   /* photo.c: these win over photo_button */
    else if(!strcmp(k,"freeze_on_focus_loss")){ extern int g_opt_fz_focus; g_opt_fz_focus=atoi(v)!=0; }
    else if(!strcmp(k,"freeze_on_pad_loss")){ extern int g_opt_fz_pad; g_opt_fz_pad=atoi(v)!=0; }
    else if(!strcmp(k,"freeze_button")){ extern char g_photo_fz[16]; snprintf(g_photo_fz,16,"%s",*v? v : "none"); }
    else if(!strcmp(k,"photo_mode")){ extern int g_opt_photo_mode; g_opt_photo_mode=atoi(v)!=0; }
    else if(!strcmp(k,"photo_scale")){ extern int g_opt_photo_scale; int s=atoi(v); g_opt_photo_scale= s>=4? 4 : s>=2? 2 : 1; }   /* photo.c */
    else if(!strcmp(k,"show_boss_health") || !strcmp(k,"show_enemy_health") || !strcmp(k,"show_damage_dealt") || !strcmp(k,"show_damage_taken")){
      extern int g_opt_aidebug; int b= k[5]=='b'? 1 : k[5]=='e'? 2 : k[12]=='d'? 4 : 8;   /* svc_fs.c aidebug_cfg: the game's debug display */
      if(atoi(v)) g_opt_aidebug|=b; else g_opt_aidebug&=~b; }
    else if(!strcmp(k,"hud")){ extern int g_opt_hud; g_opt_hud= *v? atoi(v)!=0 : 1; }
    else if(!strcmp(k,"mirror")){ extern int g_opt_mirror; g_opt_mirror=atoi(v)!=0; }   /* mirror mode (svc_hid.c, gpu_gl.c, snxvk hdr.c), live */
    else if(!strcmp(k,"mouse_aim")) g_opt_mouse_aim=atoi(v)!=0;
    else if(!strcmp(k,"gyro_aim")){ extern int g_opt_gyro_aim; g_opt_gyro_aim= atoi(v)!=0; }   /* gyro.c */
    else if(!strcmp(k,"gyro_sensitivity")){ extern int g_opt_gyro_sens; g_opt_gyro_sens= *v? atoi(v) : 100; if(g_opt_gyro_sens<10) g_opt_gyro_sens=10; if(g_opt_gyro_sens>1000) g_opt_gyro_sens=1000; }
    else if(!strcmp(k,"gyro_invert_x")){ extern int g_opt_gyro_inv_x; g_opt_gyro_inv_x=atoi(v)!=0; }
    else if(!strcmp(k,"gyro_invert_y")){ extern int g_opt_gyro_inv_y; g_opt_gyro_inv_y=atoi(v)!=0; }
    else if(!strcmp(k,"mouse_aim_toggle")) g_opt_mouse_toggle=atoi(v)!=0;
    else if(!strcmp(k,"mouse_sensitivity")){ g_opt_mouse_sens=atoi(v); if(g_opt_mouse_sens<10) g_opt_mouse_sens=10; if(g_opt_mouse_sens>1000) g_opt_mouse_sens=1000; }
    else if(!strcmp(k,"mouse_buttons")){ snprintf(g_opt_mouse_buttons,sizeof g_opt_mouse_buttons,"%s",v); extern void mouse_map_reset(void); mouse_map_reset(); }
    else if(!strcmp(k,"button_icons")) snprintf(g_opt_button_icons,sizeof g_opt_button_icons,"%s",v);
    else if(!strcmp(k,"live_button_icons")){ extern int g_opt_live_icons; g_opt_live_icons=atoi(v)!=0; }   /* prompts.c, live */
    else if(!strcmp(k,"keyboard_icons")){ extern int g_opt_kb_icons; g_opt_kb_icons=atoi(v)!=0; }   /* prompts.c, live (#94) */
    else if(!strcmp(k,"controller_api")) g_opt_ctrl_api= !strcmp(v,"sdl")? 1 : !strcmp(v,"xinput")? 2 : 0;
    else if(!strcmp(k,"controller_index")){ g_opt_ctrl_index=atoi(v); if(g_opt_ctrl_index<0) g_opt_ctrl_index=0; }
    else if(!strcmp(k,"hd_rumble")){ extern int g_opt_hd_rumble; g_opt_hd_rumble=atoi(v)!=0; }   /* rumble_hd.c */
    else if(!strcmp(k,"hd_rumble_xbox")){ extern int g_opt_ren_xbox; g_opt_ren_xbox=atoi(v)!=0; }   /* rumble_ren.c, these three live */
    else if(!strcmp(k,"trigger_effect")){ extern int g_opt_ren_trigger; int t=atoi(v); g_opt_ren_trigger= t<0? 0 : t>125? 125 : t; }
    else if(!strcmp(k,"controller_speaker")){ extern int g_opt_ren_speaker; int t=atoi(v); g_opt_ren_speaker= t<0? 0 : t>100? 100 : t; }
    else if(!strcmp(k,"stick_sensitivity")){ extern int g_opt_stick_sens; g_opt_stick_sens=atoi(v); if(g_opt_stick_sens<25) g_opt_stick_sens=25; if(g_opt_stick_sens>300) g_opt_stick_sens=300; }
    else if(!strcmp(k,"stick_snapback")){ extern int g_opt_snapback; g_opt_snapback=atoi(v)!=0; }
    else if(!strcmp(k,"dpad_movement")){ extern int g_opt_dpad_move; g_opt_dpad_move=atoi(v)!=0; }
    else if(!strncmp(k,"paddle_",7)){   /* back buttons (sdl3.c): the button position each presses, empty / -1 = none */
      static const char* const PK[4]={"paddle_right","paddle_left","paddle_right2","paddle_left2"};
      for(int i=0;i<4;i++) if(!strcmp(k,PK[i])){ int p= *v? atoi(v) : -1; g_opt_paddle[i]= p>=0 && p<16? p : -1; } }
    else if(!strcmp(k,"deck_trackpad_rumble")){ extern int g_opt_deck_pads; g_opt_deck_pads=atoi(v)!=0; }   /* rumble_hd.c */
    else if(!strcmp(k,"rumble")){ extern int g_opt_rumble; g_opt_rumble=atoi(v); if(g_opt_rumble<0) g_opt_rumble=0; if(g_opt_rumble>200) g_opt_rumble=200; }   /* svc_hid.c */
    else if(!strcmp(k,"stick_deadzone")){ g_opt_deadzone=atoi(v); if(g_opt_deadzone<0) g_opt_deadzone=0; if(g_opt_deadzone>30000) g_opt_deadzone=30000; }
    else if(hid_ini(k,v)){}   /* svc_hid.c: controller options */
    else if(!strcmp(k,"language")) g_opt_lang=atoi(v);
    else if(!strcmp(k,"log")) g_verbose=atoi(v);
    else if(!strcmp(k,"diag")) g_opt_diag=atoi(v);
    else if(!strcmp(k,"smooth_recording")) g_opt_rec_smooth=atoi(v);
    else if(!strcmp(k,"recording_fps")){ g_opt_rec_fps=atoi(v); if(g_opt_rec_fps<15) g_opt_rec_fps=15; if(g_opt_rec_fps>60) g_opt_rec_fps=60; }
    else if(!strcmp(k,"fps_limit")) g_opt_fps=atoi(v);
    else if(!strcmp(k,"video_async_retire")) g_opt_video_async_retire=atoi(v)!=0;
    else if(!strcmp(k,"video_avx2") || !strcmp(k,"video_block_copy")) {}   /* always on since 0.7.x (same bytes): old .ini values are ignored */
    else if(!strcmp(k,"audio_eos_sample_count")) {}   /* always on since v0.3.1: old .ini values (often 0) are ignored */
    else if(!strcmp(k,"audio_surround_downmix")) g_opt_audio_surround_downmix=atoi(v)!=0;
    else if(!strcmp(k,"audio_channels")){ extern int g_opt_audio_51, g_opt_audio_mono; g_opt_audio_51= !strcmp(v,"5.1"); g_opt_audio_mono= !strcmp(v,"mono"); }
    else if(!strcmp(k,"resolution")){ g_opt_resf=(float)atof(v); if(g_opt_resf<0.25f) g_opt_resf=0.25f; if(g_opt_resf>9.6f) g_opt_resf=9.6f; }   /* 9.6x = 16K at 16:9; the renderers lower it to what the GPU can hold */
    else if(!strcmp(k,"shadows")) g_opt_shadows=atoi(v);
    else if(!strcmp(k,"shadow_resolution")){ int s=atoi(v); g_opt_shadow_res= s>=4? 4 : s>=2? 2 : 1; }
    else if(!strcmp(k,"bloom_quality")){ g_opt_bloom_hq= atoi(v); if(g_opt_bloom_hq<0||g_opt_bloom_hq>2) g_opt_bloom_hq=0; }
    else if(!strcmp(k,"game_fxaa")) g_opt_game_fxaa= atoi(v)>0;
    else if(!strcmp(k,"profile")) g_opt_prof=atoi(v);
    else if(!strcmp(k,"low_priority_shader_compiler")) g_opt_cmp_low=atoi(v);
    else if(!strcmp(k,"dynamic_resolution")) g_opt_resdyn=atoi(v);
    else if(!strcmp(k,"dynamic_resolution_min")){ g_opt_resmin=(float)atof(v); if(g_opt_resmin<0.25f) g_opt_resmin=0.25f; if(g_opt_resmin>1) g_opt_resmin=1; }
    else if(!strcmp(k,"forced_vsync")) g_opt_vsync=atoi(v);
    else if(!strcmp(k,"game_dynamic_resolution")) g_opt_drs=atoi(v);   /* 1 = let the game's own DRS work */
    else if(!strcmp(k,"memory_gb")){ extern int g_opt_mem_gb; g_opt_mem_gb=atoi(v); }
    else if(!strcmp(k,"serialize_media_threads")) {}   /* gone in 0.8.0 (kernel.c core0_*): old .ini values are ignored */
    else if(!strcmp(k,"fast_loading")) g_opt_fast_load=atoi(v);
    else if(!strcmp(k,"sleep_waits")) g_opt_sleep_waits=atoi(v);
    else if(!strcmp(k,"hdr")) g_opt_hdr=atoi(v);   /* native Vulkan HDR output (snxvk hdr.c) */
    else if(!strcmp(k,"hdr_paper_white")){ g_opt_hdr_paper=atoi(v); if(g_opt_hdr_paper<=0) g_opt_hdr_paper=0; else if(g_opt_hdr_paper<80) g_opt_hdr_paper=80; if(g_opt_hdr_paper>1000) g_opt_hdr_paper=1000; }
    else if(!strcmp(k,"hdr_peak")){ g_opt_hdr_peak=atoi(v); if(g_opt_hdr_peak<0) g_opt_hdr_peak=0; if(g_opt_hdr_peak>10000) g_opt_hdr_peak=10000; }
    else if(!strcmp(k,"hdr_ui_brightness")){ g_opt_hdr_ui=atoi(v); if(g_opt_hdr_ui<=0) g_opt_hdr_ui=0; else if(g_opt_hdr_ui<80) g_opt_hdr_ui=80; if(g_opt_hdr_ui>1000) g_opt_hdr_ui=1000; }
    else if(!strcmp(k,"hdr_exposure")){ g_opt_hdr_exposure= *v && !strchr(v,',')? (float)atof(v) : 1.0f; if(!(g_opt_hdr_exposure>=0.0f)) g_opt_hdr_exposure=0.0f; if(g_opt_hdr_exposure>2.0f) g_opt_hdr_exposure=2.0f; }
    else if(!strcmp(k,"hdr_highlights")){ int n= *v? atoi(v) : 50; g_opt_hdr_highlights=n<0?0:n>100?100:n; }
    else if(!strcmp(k,"hdr_shadows")){ int n= *v? atoi(v) : 50; g_opt_hdr_shadows=n<0?0:n>100?100:n; }
    else if(!strcmp(k,"hdr_contrast")){ int n= *v? atoi(v) : 50; g_opt_hdr_contrast=n<0?0:n>100?100:n; }
    else if(!strcmp(k,"hdr_saturation")){ int n= *v? atoi(v) : 50; g_opt_hdr_saturation=n<0?0:n>100?100:n; }
    else if(!strcmp(k,"prebuild_shaders")){ extern int g_opt_prebuild; g_opt_prebuild=atoi(v); }   /* gpu_gl.c prebuild_shaders */
    else if(!strcmp(k,"taa")) g_opt_taa=atoi(v)!=0;
    else if(!strcmp(k,"upscaler")){ extern int g_opt_upscaler; g_opt_upscaler= !strcmp(v,"fsr1")? 1 : !strcmp(v,"fsr3")? 2 : !strcmp(v,"dlss")? 3 : 0; }   /* gpu_gl.c, snxvk fsr.c */
    else if(!strcmp(k,"upscale_quality")){ extern float g_opt_upscale; g_opt_upscale= !strcmp(v,"native")? 1.0f : !strcmp(v,"ultra")? 1.3f : !strcmp(v,"balanced")? 1.7f : !strcmp(v,"performance")? 2.0f : 1.5f; }
    else if(!strcmp(k,"ambient_occlusion")){ g_opt_ao=atoi(v); if(g_opt_ao<0) g_opt_ao=0; if(g_opt_ao>100) g_opt_ao=100; }
    else if(!strcmp(k,"rough_ssr")){ g_opt_ssr=atoi(v); if(g_opt_ssr<0) g_opt_ssr=0; if(g_opt_ssr>100) g_opt_ssr=100; }
    else if(!strcmp(k,"ssgi")){ g_opt_gi=atoi(v); if(g_opt_gi<0) g_opt_gi=0; if(g_opt_gi>100) g_opt_gi=100; }
    else if(!strcmp(k,"ray_traced_ao")){ g_opt_rtao=atoi(v); if(g_opt_rtao<0) g_opt_rtao=0; if(g_opt_rtao>100) g_opt_rtao=100;
#ifndef _WIN32
      g_opt_rtao=0;   /* Windows only (off on Linux and the Steam Deck) */
#endif
    }
    else if(!strcmp(k,"antialiasing")){ extern int g_opt_aa; g_opt_aa=atoi(v)!=0; }
    else if(!strcmp(k,"sharpening")){ extern int g_opt_sharp; g_opt_sharp=atoi(v); if(g_opt_sharp<0) g_opt_sharp=0; if(g_opt_sharp>100) g_opt_sharp=100; }   /* gpu_gl.c present pass, snxvk hdr.c */   /* FXAA: gpu_gl.c present pass, snxvk hdr.c */
    else if(!strcmp(k,"show_fps")){ int m=atoi(v); g_opt_show_fps= m>=0 && m<=3? m : 0; }   /* FPS counter / performance overlay, live */
    else if(!strcmp(k,"input_display")){ extern int g_opt_input_display; int d=atoi(v); g_opt_input_display= d>=0 && d<=2? d : 0; }   /* perf_overlay.c, live */
    else if(!strcmp(k,"speedrun_timer")){ extern int g_opt_sr; g_opt_sr=atoi(v); if(g_opt_sr<0||g_opt_sr>3) g_opt_sr=0; }   /* speedrun.c, live */
    else if(!strcmp(k,"speedrun_start")){ extern int g_opt_sr_start; g_opt_sr_start=atoi(v)!=0; }
    else if(!strcmp(k,"speedrun_splits")){ extern int g_opt_sr_splits; g_opt_sr_splits=atoi(v); if(g_opt_sr_splits<0||g_opt_sr_splits>3) g_opt_sr_splits=1; }
    else if(!strcmp(k,"livesplit")){ extern int g_opt_livesplit; g_opt_livesplit=atoi(v)!=0; }
    else if(!strcmp(k,"livesplit_port")){ extern int g_opt_ls_port; int p=atoi(v); g_opt_ls_port= p>0 && p<65536? p : 16834; }
    else if(!strcmp(k,"practice_tools")){ extern int g_opt_practice; g_opt_practice=atoi(v)!=0; }   /* practice.c, at start */
    else if(!strcmp(k,"achievements")){ extern int g_opt_ach; g_opt_ach=atoi(v)!=0; }   /* achievements.c, live */
    else if(!strcmp(k,"achievement_popups")){ extern int g_opt_ach_popups; g_opt_ach_popups=atoi(v)!=0; }
    else if(!strcmp(k,"new_game_plus")){ extern int g_opt_ngplus; g_opt_ngplus=atoi(v)!=0; }   /* practice.c, live */
    else if(!strcmp(k,"discord_presence")){ extern int g_opt_discord; g_opt_discord=atoi(v)!=0; }   /* discord.c, live */
    else if(!strcmp(k,"discord_app_id")){ extern char g_opt_discord_app[32]; size_t n=strlen(v), ok=n>0 && n<32;   /* digits only */
      for(size_t i=0;ok && i<n;i++) if(v[i]<'0' || v[i]>'9') ok=0;
      extern const char* discord_default_app(void);
      if(ok || !n) snprintf(g_opt_discord_app,32,"%s",n? v : discord_default_app()); else LOG("discord: discord_app_id \"%s\" is not a Discord application ID (digits): ignored\n",v); }
    else if(!strcmp(k,"discord_image")){ extern char g_opt_discord_image[64]; snprintf(g_opt_discord_image,64,"%s",v); }
    else if(!strcmp(k,"colour_filter")){ extern int g_opt_cfilter; g_opt_cfilter= !strcmp(v,"protanopia")? 1 : !strcmp(v,"deuteranopia")? 2 : !strcmp(v,"tritanopia")? 3 : 0; }   /* gpu_gl.c picture step, snxvk hdr.c; live */
    else if(!strcmp(k,"brightness")){ extern int g_opt_bright; g_opt_bright=atoi(v); if(g_opt_bright<50) g_opt_bright=50; if(g_opt_bright>150) g_opt_bright=150; }   /* gpu_gl.c picture step, snxvk hdr.c; live */
    else if(!strcmp(k,"contrast")){ extern int g_opt_contrast; g_opt_contrast=atoi(v); if(g_opt_contrast<50) g_opt_contrast=50; if(g_opt_contrast>150) g_opt_contrast=150; }   /* gpu_gl.c picture step, snxvk hdr.c; live */
    else if(!strcmp(k,"flash_damping")){ extern int g_opt_flash; g_opt_flash=atoi(v)!=0; }   /* gpu_gl.c picture step, snxvk hdr.c; live */
    else if(!strcmp(k,"screen_shake")){ g_opt_shake= !strcmp(v,"off")? 0 : !strcmp(v,"reduced")? 35 : (*v>='0' && *v<='9')? atoi(v) : 100;
      if(g_opt_shake>100) g_opt_shake=100; shake_sync(); }   /* live */
#ifndef SWR_NO_SKIPCUT
    else if(!strcmp(k,"skip_cutscenes")){ g_opt_skip_cut=atoi(v); if(g_opt_skip_cut<0||g_opt_skip_cut>2) g_opt_skip_cut=1; env_switch("SWR_SKIP_CUTSCENES",g_opt_skip_cut!=0); }   /* read by the game DLL (code_141.c F_906E2A0), live */
#endif
    else if(!strcmp(k,"videos_16x9")){ extern int g_opt_videos_169; g_opt_videos_169=atoi(v)!=0; }   /* host1x.c, live */
    else if(!strcmp(k,"room_blackout")){ extern int g_opt_room_fade; g_opt_room_fade=atoi(v)!=0; }   /* roomfade.c, live */
    else if(!strcmp(k,"anisotropy")){ g_opt_aniso=atoi(v); if(g_opt_aniso<0) g_opt_aniso=0; if(g_opt_aniso>16) g_opt_aniso=16; }
    else if(!strncmp(k,"suit_",5)){ extern char g_opt_suit[4][64]; extern int suit_count(void); extern const char* suit_key(int);   /* suitcolor.c, at start */
      for(int i=0;i<suit_count();i++) if(!strcmp(k,suit_key(i))) snprintf(g_opt_suit[i],64,"%s",v);
      if(!strcmp(k,"suit_helmet")){ extern char g_opt_suit_helmet[16]; snprintf(g_opt_suit_helmet,16,"%s",v); } }
    else if(!strcmp(k,"ultrawide")){ extern int g_opt_ultrawide; if(!aspect_given) g_opt_ultrawide=atoi(v); }   /* loader.c: theboy181's 21:9 patch */
    else if(!strcmp(k,"aspect") && *v){ extern int g_opt_ultrawide;   /* aspect=16:9|21:9|16:10|32:9|window; overrides ultrawide= in any order */
      aspect_given=1; g_opt_ultrawide= !strcmp(v,"21:9")? 1 : !strcmp(v,"16:10")? 2 : !strcmp(v,"window")? 3 : !strcmp(v,"32:9")? 4 : 0; }
    else if(!strcmp(k,"vk_dynamic_vertex_input")){ extern void snxvk_ini_dyn_vi(const char*); snxvk_ini_dyn_vi(v); }   /* auto|0|1, snxvk_glue.c */
    else if(!strcmp(k,"vk_vertex_capture")){ extern void snxvk_ini_vertex_capture(const char*); snxvk_ini_vertex_capture(v); }   /* auto|0|1|2, snxvk_glue.c (#170) */
    else if(!strcmp(k,"vk_recording_thread") || !strcmp(k,"vk_gpu_markers")){ extern void snxvk_ini_switch(const char*,const char*); snxvk_ini_switch(k,v); }   /* 1 (default) | 0, snxvk_glue.c (#131 tests) */
    else if(!strcmp(k,"dlss")){ extern int snxvk_dlss_mode; snxvk_dlss_mode=atoi(v); }   /* native Vulkan: snxvk dlss.c; OpenGL: dlss_gl.c + gpu_gl.c dlg_* */
    else if(!strcmp(k,"texture_threads")){ g_opt_tex_threads=atoi(v); if(g_opt_tex_threads<0) g_opt_tex_threads=0; if(g_opt_tex_threads>16) g_opt_tex_threads=16; }
    else if(!strcmp(k,"fast_forward")) g_opt_ff=atoi(v);
    else if(animspeed_ini(k,v)){}   /* animspeed.c: fast_map_stations, fast_generators, fast_lava_drain, fast_transit, fast_station_start, animation_speed */
    else if(!strcmp(k,"damage_taken")){ extern void cheats_damage_ini(const char*); cheats_damage_ini(v); }   /* cheats.c */
    else if(!strcmp(k,"save_backups")){ extern int g_opt_savebackup; g_opt_savebackup=atoi(v)!=0; }   /* save_guard.inc, live */
    else if(!strcmp(k,"fast_travel_map")){ extern int g_opt_fast_travel_map; g_opt_fast_travel_map=atoi(v)!=0; }   /* travelmap.c, live */
    else if(!strcmp(k,"skip_rides")){ extern int g_opt_skip_rides; int n=atoi(v); g_opt_skip_rides= n<0||n>2? 1 : n; }   /* rideskip.c, live */
    else if(!strcmp(k,"save_backup_keep")){ extern int g_opt_savebackup_keep; int n=atoi(v); g_opt_savebackup_keep= n<1? 1 : n>150? 150 : n; }
    else if(!strcmp(k,"save_backup_minutes")){ extern int g_opt_savebackup_minutes; int n=atoi(v); g_opt_savebackup_minutes= n<1? 1 : n>1440? 1440 : n; }
    else if(!strcmp(k,"continue")) g_opt_continue=atoi(v)!=0;   /* continue_setup, read at start */
    else if(!strcmp(k,"fast_forward_speed")){ g_opt_ff_speed=atoi(v); if(g_opt_ff_speed<2) g_opt_ff_speed=2; if(g_opt_ff_speed>8) g_opt_ff_speed=8; }
    else if(!strcmp(k,"fast_forward_hold")) g_opt_ff_hold=atoi(v)!=0;
    else if(!strcmp(k,"game_speed")){ g_opt_game_speed=atoi(v); if(g_opt_game_speed<50) g_opt_game_speed=50; if(g_opt_game_speed>100) g_opt_game_speed=100; }
    else if(!strcmp(k,"volume")){ g_opt_volume=atoi(v); if(g_opt_volume<0) g_opt_volume=0; if(g_opt_volume>200) g_opt_volume=200; }
    else if(!strcmp(k,"music_volume")){ extern int g_opt_music_volume; g_opt_music_volume=atoi(v); if(g_opt_music_volume<0) g_opt_music_volume=0; if(g_opt_music_volume>100) g_opt_music_volume=100; }   /* audio.c */
    else if(!strcmp(k,"fanfare_volume")){ extern int g_opt_fanfare_volume; g_opt_fanfare_volume=atoi(v); if(g_opt_fanfare_volume<0) g_opt_fanfare_volume=0; if(g_opt_fanfare_volume>100) g_opt_fanfare_volume=100; }
    else if(!strcmp(k,"ambience_volume")){ extern int g_opt_ambience_volume; g_opt_ambience_volume=atoi(v); if(g_opt_ambience_volume<0) g_opt_ambience_volume=0; if(g_opt_ambience_volume>100) g_opt_ambience_volume=100; }
    else if(!strcmp(k,"effects_volume")){ extern int g_opt_effects_volume; g_opt_effects_volume=atoi(v); if(g_opt_effects_volume<0) g_opt_effects_volume=0; if(g_opt_effects_volume>100) g_opt_effects_volume=100; }
    else if(!strcmp(k,"heap_max_mb")){ extern u64 g_heap_max; g_heap_max=(u64)atoi(v)<<20; }
    { extern void lsfg_ini(const char*, const char*); lsfg_ini(k,v); }
    backend_ini(k,v); }

/* the one-launch values over the saved ones, with the switches the game DLL reads (as settings_drain sets them) */
static void cli_apply(void){
  for(int i=0;i<g_cli_n;i++){ const char* k=g_cli_k[i]; const char* v=g_cli_v[i]; ini_apply(k,v);
    if(!strcmp(k,"cutscenes_60fps")) env_switch("SWR_CUTSCENES_60FPS",atoi(v)!=0);
    else if(!strcmp(k,"loading_60fps")) env_switch("SWR_LOADING_60",atoi(v)!=0);
    else if(!strcmp(k,"wait_for_shaders")) env_switch("SWR_SYNC_SHADERS",atoi(v)!=0); } }
void ini_load(const char* path){
  FILE* f=fopen(path,"r"); if(!f){ g_ini_got= errno==ENOENT? 0 : -1; cli_apply(); return; } char ln[1200];
  while(fgets(ln,sizeof ln,f)){ char* eq=strchr(ln,'='); if(!eq||ln[0]==';'||ln[0]=='#'||ln[0]=='[') continue; *eq=0; char* v=eq+1; char* nl=strpbrk(v,"\r\n"); if(nl) *nl=0;
    char* k=ln; while(*k==' '||*k=='\t') k++; char* ke=k+strlen(k); while(ke>k && (ke[-1]==' '||ke[-1]=='\t')) *--ke=0; while(*v==' '||*v=='\t') v++;
    { char* ve=v+strlen(v); while(ve>v && (ve[-1]==' '||ve[-1]=='\t')) *--ve=0; }
    if(!strcmp(k,"vsync")) continue;   /* removed option */
    const char* kn=ini_norm(k); int nw=0; while(nw<g_ini_newer && strcmp(g_ini_k[nw],kn)) nw++;
    if(nw<g_ini_newer) continue;
    ini_store(kn,v); ini_apply(kn,v); }
  g_ini_got= ferror(f)? -1 : 1; fclose(f); cli_apply(); }
/* rewrite the ini on every start: sorted, all keys, with help text */
typedef struct { const char* key; const char* def; const char* help; } IniOpt;
typedef struct { const char* title; const IniOpt* o; } IniSec;
static const IniOpt INI_DISPLAY[]={
  {"docked","0","1 = TV mode (1920x1080 / 1600x900 games), 0 = handheld mode (1280x720)"},
  {"fullscreen","1","1 = start in fullscreen (F11 or Alt+Enter toggles it in game)"},
  {"aspect","","Picture shape (docked mode): 16:9, 21:9 (= ultrawide=1), 32:9 (2560x720 base, super-ultrawide) or\n;   16:10 (1440x900 base, fills a Steam Deck 1280x800 or a 1920x1200 screen). Empty = use ultrawide=; when set it overrides ultrawide=\n;   window = the window's own shape: wider windows show more at the sides, taller ones more above and below\n;   (restart needed after the window changes shape)"},
  {"room_blackout","0","1 = with a picture wider or taller than 16:9, the scene fades to black past the edges of the room (Samus Returns style).\n;   What a 16:9 picture can show, the HUD, menus and videos are never touched"},
  {"videos_16x9","1","1 = the story videos (prologue, flashbacks, ending) keep their 16:9 shape at 21:9, 32:9 and 16:10, with black\n;   bars. 0 = they fill the screen and lose the top and bottom (or the sides at 16:10)"},
  {"ultrawide","0","1 = 21:9 picture for ultrawide monitors (theboy181's 21:9 patch for Dread v2.1.0,\n;   github.com/theboy181/switch-ptchtxt-mods; minor cut-offs in videos and some menus). 0 = 16:9"},
  {"language","1","Game language: 0 Japanese, 1 English (US), 2 French, 3 German, 4 Italian, 5 Spanish,\n;   6 Chinese, 7 Korean, 8 Dutch, 10 Russian, 11 Taiwanese, 12 English (UK),\n;   13 French (Canada), 14 Spanish (Latin America). Fan translations you add on the Play screen: 9 Portuguese (Brazil), 100 Arabic"},
  {NULL,NULL,NULL}};
static const IniOpt INI_GRAPHICS[]={
  {"resolution","1","Internal 3D resolution: 1 = native, 2 = double, 0.75 / 0.5 = faster (applies live)"},
  {"dynamic_resolution","0","1 = lower the resolution automatically when the GPU can't keep up (down to dynamic_resolution_min)"},
  {"dynamic_resolution_min","0.6","Lowest internal resolution allowed by dynamic_resolution"},
  {"game_dynamic_resolution","0","1 = let the game lower its own resolution like on the console (0 = always full resolution)"},
#ifndef SWR_NO_SKIPCUT
  {"skip_cutscenes","0","1 = hold - (or + then -) to skip any cutscene the game lets you skip, even the first time; a prompt shows top left.\n;   2 = they skip by themselves, and so do the story pages of a new game"},
#endif
  {"skip_rides","0","1 = hold - to skip Samus getting into and out of an elevator, train, capsule or teleporter; the same prompt.\n;   Only the loading stays. Story rides play in full until their cutscene has been seen. 2 = they skip by themselves"},
  {"hud","1","0 = no HUD (energy, ammo, minimap) while playing; menus, the map and dialogs still show"},
  {"show_boss_health","0","1 = the game's own (debug) health bar for bosses and mini-bosses; applies on the next start"},
  {"show_enemy_health","0","1 = the game's own (debug) health numbers above enemies; applies on the next start"},
  {"show_damage_dealt","0","1 = the game's own (debug) numbers for the damage Samus deals; applies on the next start"},
  {"show_damage_taken","0","1 = the game's own (debug) numbers for the damage Samus takes; applies on the next start"},
  {"mirror","0","1 = mirror mode: the world drawn mirrored left-right, and left and right swapped on the sticks, D-pad,\n;   mouse and gyro aim while playing. The HUD, text, menus and the map stay as they are"},
  {"photo_mode","0","1 = photo_key / photo_button start photo mode: the game holds still, the camera moves freely, no HUD;\n;   A = screenshot (screenshots folder), Y = HUD, X = camera back, B = leave. The in-game menu's START button always works.\n;   D-pad up / down = field of view, D-pad left / right = screenshot size"},
  {"photo_scale","1","photo mode screenshots at 1, 2 or 4 times the render resolution (D-pad left / right in photo mode)"},
  {"show_fps","0","Top-left corner, counted from the frames that reach the screen: 0 = off, 1 = FPS counter,\n;   2 = simple box (FPS, frame time, 1% low), 3 = full box (also average / max / min of the last 5 s,\n;   frame-rate and frame-time graphs, how busy the game's main thread and the render thread are)"},
  {"input_display","0","On-screen controller showing the buttons and sticks the game sees: 0 = off, 1 = bottom left, 2 = bottom right"},
  {"speedrun_timer","0","Speedrun timer in the top-left corner: 0 = off, 1 = real time, 2 = time without loads, 3 = both.\n;   It starts with a new game (speedrun_start) and stops at Raven Beak X's defeat; splits go to LiveSplit (livesplit)"},
  {"speedrun_start","0","0 = the timer starts when a new game starts, 1 = when any save is loaded (practice)"},
  {"speedrun_splits","1","Automatic splits: 0 = bosses, 1 = bosses and upgrades, 2 = also each area, 3 = also each room"},
  {"livesplit","0","1 = send the run to LiveSplit (start, splits, game time without loads) through LiveSplit's TCP server\n;   (in LiveSplit: right-click > Control > Start TCP Server)"},
  {"livesplit_port","16834","Port of LiveSplit's TCP server (LiveSplit's default is 16834)"},
  {"practice_tools","0","1 = the in-game menu's PRACTICE tab: warps, Boss Rush fights, upgrades, map, a save and a readout (restart to apply)"},
  {"achievements","1","Achievements of this port (Play screen and in-game menu): 1 = on, 0 = off. Kept in <name>_data/achievements.txt, never in\n;   the game's saves. Cheats, damage taken 50%, practice tools, New Game+ files and Randovania seeds don't earn any"},
  {"achievement_popups","1","A short message in the corner when an achievement is earned: 1 = on, 0 = off"},
  {"new_game_plus","0","1 = with practice_tools, a new file starts with every upgrade"},
  {"discord_presence","0","1 = Discord shows the area, the boss being fought and the time played (Discord app running on this PC)"},
  {"discord_app_id","","Discord application ID that names the game in Discord (digits); empty = the built-in one"},
  {"discord_image","logo","Picture in Discord: an art asset key of that application, or an https URL; empty = none"},
  {"antialiasing","0","1 = smooth jagged edges (FXAA on the final picture; OpenGL and native Vulkan). Not needed at\n;   resolution above 1 (the downscale already averages) or with DLAA"},
  {"upscaler","off","off (looks best), fsr1 or fsr3: AMD FidelityFX Super Resolution, or dlss: NVIDIA DLSS. The 3D picture is drawn smaller (upscale_quality) and\n;   upscaled to the resolution setting; the HUD, text and menus keep the full size. Faster where the graphics chip\n;   is the limit, for example above 1x on a laptop. fsr1: OpenGL and native Vulkan, works on one picture. fsr3 (native Vulkan, after a restart;\n;   OpenGL uses fsr1): builds on the previous frames too, smoother edges, costs far more. sharpening sets FSR's own.\n;   dlss (native Vulkan on Windows, RTX cards, nvngx_dlss.dll as for dlss=1, after a restart; fsr1 where it can't run): replaces taa and dlss=1"},
  {"upscale_quality","quality","How much smaller upscaler draws the 3D picture, per side: ultra (1.3x), quality (1.5x), balanced (1.7x),\n;   performance (2x), or native (fsr3 and dlss only: full size, anti-aliasing instead of taa)"},
  {"taa","0","1 = temporal anti-aliasing (OpenGL and native Vulkan): smooths edges and shimmer with the previous frames; restart to apply.\n;   Not used while DLAA runs"},
  {"ambient_occlusion","0","0 = off, 1..100 = ambient occlusion strength (Intel XeGTAO; darkens creases and contact areas;\n;   OpenGL and native Vulkan)"},
  {"ssgi","0","0 = off, 1..100 = strength of bounced light (screen-space global illumination): lit surfaces and lamps on\n;   the screen colour what is near them; OpenGL and native Vulkan"},
  {"rough_ssr","0","0 = off, 1..100 = strength of reflections on metal and floors that are not mirror-smooth (screen-space, in place\n;   of the game's cube-map highlight where they are brighter); OpenGL and native Vulkan. Turning it on needs a restart"},
  {"ray_traced_ao","0","0 = off, 1..100 = ray-traced ambient occlusion strength (native Vulkan on Windows, graphics cards with\n;   ray queries: RTX, Radeon RX 6000 and newer; replaces ambient_occlusion while it runs; restart to apply)"},
  {"sharpening","0","0 = off, 1..100 = sharpen the final picture (contrast-adaptive, like AMD CAS; OpenGL and native Vulkan)"},
  {"colour_filter","off","off, protanopia, deuteranopia or tritanopia: a colour filter for colour-blind players on the final picture\n;   (daltonize: colours this eye confuses are shifted to ones it tells apart; OpenGL and native Vulkan; menus stay as they are)"},
  {"brightness","100","50..150, 100 = as the game draws it: above 100 lifts dark parts of the final picture, below darkens them;\n;   black stays black and white stays white (OpenGL and native Vulkan; menus stay as they are)"},
  {"contrast","100","50..150, 100 = as the game draws it: the difference between dark and light parts of the final picture;\n;   black stays black and white stays white (OpenGL and native Vulkan; menus stay as they are)"},
  {"flash_damping","0","1 = limit full-screen flashes and fast brightness rises of the final picture (the mean brightness\n;   rises gradually: black to white takes at least 2 s; darker pictures show at once; OpenGL and native Vulkan)"},
  {"screen_shake","on","Camera shake from explosions, boss slams and hits: on, reduced (about a third) or off. Only the\n;   view shakes less; the game itself is unchanged"},
  {"anisotropy","0","Texture filtering at an angle: 0 = as the game asks, 2/4/8/16 = at least that much\n;   (sharper floors and walls seen at an angle; samplers are made at first use, so a change applies on the next start)"},
  {"hdr","0","1 = HDR output (Windows with \"Use HDR\" on; every renderer, OpenGL is then shown through Vulkan. Linux: Native Vulkan with the desktop's HDR on for the display): the game's picture on an\n;   HDR swapchain. With the native Vulkan renderer, HDR made from the game's own tone mapping: its light carried past SDR\n;   white up to hdr_peak, the game's picture exactly as it is up to half its white, bright colours the same on any display. Otherwise (OpenGL) its brightest tones are expanded toward the\n;   display's peak (like Windows Auto HDR). HUD, menus and videos stay at paper white. SDR output when the display or driver has no HDR"},
  {"hdr_paper_white","0","HDR output: brightness of white HUD, menus, videos and normal scenes, in nits (80-1000; with\n;   native Vulkan the HUD and menus can have their own, hdr_ui_brightness);\n;   0 = Windows' \"SDR content brightness\" for that display, so the game matches the desktop"},
  {"hdr_peak","0","HDR output: brightest highlight in nits (200-10000); 0 = what the display reports"},
  {"hdr_ui_brightness","0","HDR made from the game's tone mapping (native Vulkan only): brightness of white HUD and menus in\n;   nits (80-1000, at most hdr_peak); 0 = hdr_paper_white"},
  {"hdr_exposure","1","HDR made from the game's tone mapping (native Vulkan only): exposure of the game world before tone\n;   mapping, 0-2, 1 = no change"},
  {"hdr_highlights","50","HDR made from the game's tone mapping (native Vulkan only): highlights of the game world before tone\n;   mapping, 0-100, 50 = no change"},
  {"hdr_shadows","50","HDR made from the game's tone mapping (native Vulkan only): shadows of the game world before tone\n;   mapping, 0-100, 50 = no change"},
  {"hdr_contrast","50","HDR made from the game's tone mapping (native Vulkan only): contrast of the game world before tone\n;   mapping, 0-100, 50 = no change (unlike contrast=, which acts on the final\n;   picture)"},
  {"hdr_saturation","50","HDR made from the game's tone mapping (native Vulkan only): saturation of the game world after tone\n;   mapping, 0-100, 50 = no change"},
  {"prebuild_shaders","0","1 = before the game draws, build every shader the game ships (romfs/system/shd) into the\n;   shader cache, so they don't compile the first time they're used. The first start takes longer; later starts only\n;   look at changed files. Native Vulkan: the game's shaders are translated in the background at start and the\n;   pipeline recipes (vulkan_native/pipeline_recipes.bin) made from them"},
  {"shadows","1","0 = disable shadow maps (more FPS)"},
  {"shadow_resolution","1","1, 2 or 4: shadow map resolution on top of the resolution scale (sharper shadow edges; restart)"},
  {"game_fxaa","0","1 = the game's own FXAA edge smoothing (softer). 0 = off: crisper (the default; at 2x and above it is always off)"},
  {"suit_power","","Suit colours (from your own game files, at start): the Power Suit's Main and Trim colours as RRGGBB,\n;   '-' = the game's own, e.g. suit_power=1E64DC,- ; empty = the game's colours. A mod that replaces a suit texture keeps its own"},
  {"suit_varia","","Varia Suit colours: Main, Trim, Accent (RRGGBB or '-'); empty = the game's"},
  {"suit_gravity","","Gravity Suit colours: Main, Trim, Accent (RRGGBB or '-'); empty = the game's"},
  {"suit_metroid","","Metroid Suit colours: Main, Trim, Accent (RRGGBB or '-'); empty = the game's"},
  {"suit_helmet","auto","Cutscene close-ups use one helmet for the Power, Varia and Gravity Suits: auto (the first of them\n;   with colours) | power | varia | gravity. The Metroid Suit's helmet follows suit_metroid"},
  {"bloom_quality","0","0 = bloom and lens flares as the game draws them, 1 = smooth: spread over the screen with a cubic filter (no blocky steps at 2x and above), 2 = off: no glow"},
  {"renderer","opengl","opengl, or vulkan = the game still renders with OpenGL but Vulkan puts the frames on screen\n;   (falls back to OpenGL output if the GPU driver can't share images between the two; restart required),\n;   or vulkan_native = native Vulkan renderer from ScarletNX (GPL-3.0; falls back to OpenGL if it can't start)"},
  {"dlss","0","1 = NVIDIA DLAA anti-aliasing (renderer=opengl or vulkan_native, RTX GPU, NVIDIA's nvngx_dlss.dll in the game folder: the Play screen downloads it from NVIDIA):\n;   DLSS at the internal resolution with the game's own motion vectors; the HUD is untouched. 0 = off"},
  {NULL,NULL,NULL}};
static const IniOpt INI_PERF[]={
  {"audio_channels","stereo","stereo, mono (left and right both play the whole mix; applies live), or 5.1: the game's\n;   six-channel mix (front, centre, LFE, rear) to a 5.1 speaker set (Windows; a stereo device gets Windows' own downmix)"},
  {"audio_surround_downmix","0","1 = include all six audio channels in stereo output (experimental)"},
  {"fps_limit","1","1 = 60 FPS (the speed of a Switch), 0 = unlimited, or a cap: 30 and 40 save battery (#39), 90..240 for fast screens.\n;   The game measures real elapsed time, so it keeps its speed at any cap, and slow-motion moments follow the cap too (below 60 they run\n;   at 60). F4 changes it in game"},
  {"video_async_retire","0","1 = retire obsolete video pictures on a bounded worker (experimental; restart required)"},
  {"forced_vsync","0","1 = always wait for vsync (can lower FPS a lot on slow PCs)"},
  {"memory_gb","0","Memory the game sees: 0 = automatic (3.2 GB like the console, more for games that need it,\n;   e.g. Tears of the Kingdom), 4 = console (3.2 GB), 6 or 8 = extended (like yuzu's extended memory layout)"},
  {"low_priority_shader_compiler","1","1 = compile shaders at low priority (less stutter on weak CPUs)"},
  {"fast_forward","0","1 = Tab (or both stick clicks, L3+R3) toggles fast forward: the game clock runs faster, e.g. to\n;   shorten elevator and train rides (their animations follow the clock). Turn it off again before playing"},
  {"fast_forward_speed","3","Fast forward speed, 2-8 times"},
  {"fast_forward_hold","0","1 = fast forward runs only while Tab (or L3+R3) is held; 0 = each press switches it on or off"},
  {"game_speed","100","Slow motion: the game runs at this percent of its speed (50-100; 100 = normal). The sound keeps its pitch"},
  {"fast_map_stations","0","1 = map stations play their animation faster (animation_speed)"},
  {"fast_generators","0","1 = blackout generators play their animation faster (animation_speed)"},
  {"fast_lava_drain","0","1 = thermal devices and the lava they drain play faster (animation_speed)"},
  {"fast_transit","0","1 = elevator, train and teleporter rides run faster (animation_speed): the ride runs on a faster\n;   game clock, like fast_forward, only while the ride lasts"},
  {"fast_travel_map","0","1 = the map before an elevator, train, capsule or teleporter asks where to go keeps its movements and\n;   drops the pauses (about 4 s to 1.4 s)"},
  {"animation_speed","3","How much faster the fast_* sequences above play: 2-4 times"},
  {"fast_loading","0","1 = faster loading: an area's textures are read and unpacked ahead on several CPU cores, and the\n;   game's fixed pauses during loads are shortened (60 ms to 1 ms, the last second to 0.4 s);\n;   0 = keep the console's original timing"},
  {"fast_station_start","0","1 = after a save is opened at a station, Samus leaves it at once instead of after the whole music\n;   (about 8 seconds)"},
  {"sleep_waits","1","1 = threads waiting on the OpenGL thread sleep instead of spinning (frees CPU on 2-4 core\n;   PCs and laptops); 0 = spin like older versions"},
  {"texture_threads","0","Threads that unpack texture loads: 0 = automatic (all cores), 1 = one thread like older versions"},
  {NULL,NULL,NULL}};
static const IniOpt INI_FG[]={
#ifndef SWR_RELEASE
  {"lsfg","0","In-game frame generation (LSFG). Uses the Lossless.dll from YOUR Lossless Scaling\n;   (copy it into this folder or set lsfg_dll). Only generates frames when the game is below lsfg_target"},
  {"lsfg_target","60","Target FPS for frame generation"},
  {"lsfg_multiplier","2","2 = x2, 3 = x3, 4 = x4"},
  {"lsfg_flow","0.5","Flow scale: 1 = best quality, 0.5 = faster (recommended on integrated GPUs)"},
  {"lsfg_resolution","720","Resolution (height) used for frame generation"},
  {"lsfg_dll","","Path to Lossless.dll (empty = search automatically)"},
  {"lossless_scaling","0","1 = also launch the Lossless Scaling app with the game (not needed when using lsfg)"},
  {"lossless_path","","Path to LosslessScaling.exe (empty = search in Steam)"},
#endif
  {NULL,NULL,NULL}};
static const IniOpt INI_INPUT[]={
  {"controller_map","","16 comma-separated button destinations (0..15, -1 disabled); empty = default. Keyboard and sticks unchanged."},
  {"remap_in_menus","","1 = the game's menus use controller_map too; 0 = in menus the right and bottom buttons stay A and B\n;   (menu_buttons decides which is which). Empty = 1, as for installs that remapped buttons before this setting"},
  {"menu_buttons","game","game = the buttons as the game has them; swap = A and B exchanged while a menu is open\n;   (pause, map, options, dialogs, Game Over, title, file select and Boss Rush's screens)\n;   and while a dialogue box is open (ADAM, other conversations): confirm on the bottom button like on Xbox and\n;   PlayStation, gameplay unchanged"},
  {"keyboard_map","","keyboard keys for A B X Y L3 R3 L R ZL ZR + - D-pad left up right down, then left stick left up right\n;   down and right stick left up right down: 24 comma-separated Windows key codes, two keys joined by + (32+90),\n;   0 = none. Empty = default (the Play screen's Controls page sets it)"},
  {"freeze_key","19","keyboard key that freezes the game in place (no pause menu; the sound stops too) and lets it run\n;   again: a Windows key code, 19 = Pause, 0 = none. The in-game menu's FREEZE button does the same"},
  {"photo_key","120","keyboard key for photo mode (with photo_mode=1): a Windows key code, 120 = F9, 0 = none"},
  {"photo_button","l3_r3","controller buttons for photo mode (with photo_mode=1): none, home, minus_plus, l3_r3"},
  {"freeze_button","none","controller buttons for the same: none, home = Home / Guide / PS, minus_plus = - and + together,\n;   l3_r3 = both stick clicks together. When it is the in-game menu's button (menu_shortcut) the menu wins"},
  {"freeze_on_focus_loss","0","1 = freeze the game (as the freeze key) while its window is in the background; it runs again when\n;   the window is back in front"},
  {"freeze_on_pad_loss","0","1 = freeze the game when player 1's controller disconnects; it runs again when a controller is\n;   back or on any key, click or button"},
  {"mouse_aim","1","1 = mouse free aim: hold the right mouse button (the game's L, free aim) and move the mouse to aim\n;   in any direction; left click shoots (Y), middle click arms missiles (R). The cursor hides over the game"},
  {"mouse_aim_toggle","0","1 = the aim button (right) turns free aim on and off instead of being held: for touchpads, where a\n;   button can't be held while the finger moves"},
  {"mouse_sensitivity","100","mouse free aim: how far the mouse moves for a full turn of the aim, in percent (10-1000)"},
  {"gyro_aim","0","controller gyro aim (DualSense, DualShock 4, Switch Pro / Joy-Con / Switch 2, Steam Deck): 1 = while free\n;   aim (L) is held, turning the controller aims like the mouse does; 0 = off.\n;   Steam Deck: turn Steam Input off for this game (with it on, the game gets Steam's controller, which has no gyro)"},
  {"gyro_sensitivity","100","gyro aim: how far the controller turns for full aim, in percent (100 = 20 degrees; 10-1000)"},
  {"gyro_invert_x","0","1 = gyro aim left and right swapped"},
  {"gyro_invert_y","0","1 = gyro aim up and down swapped"},
  {"mouse_buttons","y,l,r,-,-","mouse buttons left, right, middle, back, forward as Switch buttons: a b x y l r zl zr plus\n;   minus lstick rstick, - for none. The one set to l aims with the mouse while held"},
  {"button_icons","auto","the game's button pictures: auto = from the controller connected at start (Xbox and Steam Deck:\n;   Xbox icons, DualShock 4: PS4, DualSense: PS5, Switch or none: the originals), or switch, xbox, ps4, ps5.\n;   Needs the icon packs in Metroid Dread_data\\mods (the Play screen downloads them: Controls > Button icons).\n;   The packs cover the Latin font only: in Chinese, Japanese, Korean, Russian and the Portuguese translation the\n;   runtime draws that pack's icons itself"},
  {"live_button_icons","0","1 = the runtime draws the button icons itself, from the game's own font: they follow\n;   button_icons (auto: the controller in use, live), controller_map and menu_buttons, with no icon pack;\n;   0 = the game's own icons, or the icon packs above"},
  {"keyboard_icons","1","1 = while you play with the keyboard (or mouse), the game's button prompts show your keys from\n;   keyboard_map; a controller's input brings its icons back. 0 = controller icons only"},
  {"controller_api","auto","auto = SDL3 when SDL3.dll is next to the game (Switch 2 over USB, Bluetooth/USB Switch Pro,\n;   DualShock 4, DualSense, 8BitDo, Xbox...), else XInput. sdl or xinput to force one"},
  {"controller_index","0","0 = any connected controller (all of them play), 1.. = only that controller (in connection order)"},
  {"stick_deadzone","7000","stick dead zone (0..30000, out of 32767)"},
  {"rumble","100","controller rumble strength in percent (0 = off, up to 200): the game's HD rumble on the pad's two motors"},
  {"hd_rumble","1","1 = HD rumble on Switch Pro Controller, Switch 2 Pro Controller, Joy-Con and DualSense: the game's own\n;   vibration frequencies, left and right (RenHDrum). Other pads use their two motors"},
  {"hd_rumble_xbox","0","1 = RenHDrum also plays Xbox controllers and DualShock 4: finer, but much softer than their normal rumble"},
  {"trigger_effect","100","DualSense: how hard L2 and R2 kick with the game's rumble while held, in percent (0 = off; 25 50 75 100 125)"},
  {"controller_speaker","60","DualSense: the clicks its speaker plays with the game's rumble, in percent (0 = off, up to 100)"},
  {"stick_sensitivity","100","stick sensitivity in percent after the dead zone (25..300; 100 = as read)"},
  {"stick_deadzone_right","","the right stick's own dead zone (0..30000); empty = the same as stick_deadzone"},
  {"stick_sensitivity_right","","the right stick's own sensitivity in percent (25..300); empty = the same as stick_sensitivity"},
  {"toggle_buttons","","buttons that toggle instead of being held: one press holds the button down, the next lets it go.\n;   Comma-separated game buttons: a b x y l r zl zr lstick rstick (l = free aim). Empty = none. Opening a menu\n;   (the in-game menu, or the game's pause menu, map or a dialog) lets go of every held one"},
  {"stick_snapback","0","1 = ignore the left stick springing back past the centre for 60 ms after a release (no accidental turns)"},
  {"dpad_movement","0","1 = the D-pad also moves Samus (8-way, full tilt); the D-pad's own buttons move to the right stick"},
  {"paddle_right","","back button (Switch 2 GR, Elite / Edge paddle, Deck R4): the button position it presses, 0-15 as controller_map; empty = none"},
  {"paddle_left","","back button (Switch 2 GL, Elite / Edge paddle, Deck L4): the button position it presses; empty = none"},
  {"paddle_right2","","second right back button (Elite paddle, Deck R5): the button position it presses; empty = none"},
  {"paddle_left2","","second left back button (Elite paddle, Deck L5): the button position it presses; empty = none"},
  {"auto_repeat_buttons","","buttons that repeat while held: the game sees them pressed and let go auto_repeat_rate times a\n;   second, for prompts that ask for fast presses. Comma-separated game buttons: a b x y l r zl zr lstick rstick\n;   (y = shoot). Empty = none. Stops while a menu is open"},
  {"auto_repeat_rate","10","auto_repeat_buttons: presses per second (2..15)"},
  {"deck_trackpad_rumble","0","1 = on a Steam Deck the trackpads also play the game's vibration frequencies, on top of the grip motors"},
  {NULL,NULL,NULL}};
static const IniOpt INI_AUDIO[]={
  {"volume","100","Master volume in percent (0-200, applies live)"},
  {"music_volume","100","Music in percent of its level (0-100, applies live; 0 = no music): area, boss and title music and\n;   cutscene scores. Sound effects, ambience and voices keep their level"},
  {"fanfare_volume","100","Item and upgrade jingles in percent of their level (0-100, applies live)"},
  {"ambience_volume","100","Room ambience (wind, machines, water, creatures in the background) in percent (0-100, applies live)"},
  {"effects_volume","100","Everything else in percent (0-100, applies live): sound effects, voices and menu sounds"},
  {NULL,NULL,NULL}};
static const IniOpt INI_CHEATS[]={   /* cheats.c; the cheats themselves are switched in Metroid Dread_data/cheats/enabled.txt */
  {"damage_taken","100","Damage Samus takes, in percent: 50 (half), 100 (as the game), 200 (double) or 400 (quadruple). Applies live"},
  {NULL,NULL,NULL}};
/* front end (dread_ui/fe.cpp) and in-game menu (dread_ui/ov.cpp); the runtime itself only stores them */
static const IniOpt INI_LAUNCHER[]={
  {"wait_for_shaders","1","1 = wait for new shaders before drawing (no missing objects, a short stutter the first time);\n;   0 = compile them in the background (no stutter, objects can pop in). Applies on the next start"},
  {"loading_60fps","1","1 = draw elevator, train and loading screens at the frame-rate limit (the game draws them at 30)"},
  {"cutscenes_60fps","1","1 = cutscenes at the frame-rate limit (port of theboy181's 60fps patch for Dread v2.1.0);\n;   0 = the game's own 30 FPS"},
  {"skip_launcher","0","1 = start the game directly, without the Play screen"},
  {"continue","0","1 = start in the newest save: no title, no menu (--continue for one start). Applies on the next start"},
  {"menu_shortcut","home","Controller button that opens the in-game menu (F1 on the keyboard always works):\n;   home = Home / Guide / PS button, minus_plus = - and + together, l3_r3 = both stick clicks held 1 second"},
  {"launcher_nav","1","1 = navigate the Play screen and menus with a controller"},
  {"launcher_prompts","auto","Button prompts: auto, xbox, playstation, nintendo, positions"},
  {"menu_game_layout","0","1 = the Play screen and the in-game menu confirm / go back with the game's buttons and show its icons\n;   (controller_map, menu_buttons, button_icons); 0 = launcher_bindings and launcher_prompts"},
  {"launcher_bindings","1,0,6,7,10","Menu buttons by position (confirm, back, previous page, next page, play):\n;   0 right, 1 bottom, 2 top, 3 left face button, 6 L, 7 R, 10 +, 11 -"},
  {"migrated_from","","Where settings and saves were imported from on the first start (informational)"},
  {"setup_base","","The game folder used by the last setup (for Check game files and rebuild)"},
  {"setup_update","","The separate update folder used by the last setup, if any"},
  {NULL,NULL,NULL}};
static const IniOpt INI_SAVES[]={   /* save_guard.inc */
  {"save_backups","1","1 = back the saves up by themselves: when the game starts, after a save during play and when it ends, and\n;   only if they changed. Restore them on the Play screen (Saves). 0 = off"},
  {"save_backup_keep","10","How many automatic backups to keep; older ones are deleted (backups you made yourself never are)"},
  {"save_backup_minutes","30","During play: at least this many minutes between two automatic backups"},
  {NULL,NULL,NULL}};
static const IniOpt INI_REC[]={
  {"smooth_recording","1","1 = F7 recordings are always smooth: the game runs in slow motion while recording\n;   if the PC can't keep up, but the exported video plays at normal speed with no stutter"},
  {"recording_fps","60","FPS of the exported video (constant)"},
  {NULL,NULL,NULL}};
static const IniOpt INI_DBG[]={
  {"log","1","Log detail: 1 = normal, 2 = everything (slow)"},
  {"diag","0","1 = automatic diagnostic dumps (F5 always works)"},
  {"profile","0","1 = write profile.txt every 10 seconds (CPU profiler)"},
  {NULL,NULL,NULL}};
#ifndef SWR_RELEASE
static const IniSec INI_SECS[]={{"Display",INI_DISPLAY},{"Graphics",INI_GRAPHICS},{"Performance",INI_PERF},{"Frame generation",INI_FG},{"Input",INI_INPUT},{"Audio",INI_AUDIO},{"Cheats",INI_CHEATS},{"Launcher",INI_LAUNCHER},{"Saves",INI_SAVES},{"Recording",INI_REC},{"Debug",INI_DBG},{NULL,NULL}};
#else
static const IniSec INI_SECS[]={{"Display",INI_DISPLAY},{"Graphics",INI_GRAPHICS},{"Performance",INI_PERF},{"Input",INI_INPUT},{"Audio",INI_AUDIO},{"Cheats",INI_CHEATS},{"Launcher",INI_LAUNCHER},{"Saves",INI_SAVES},{"Recording",INI_REC},{"Debug",INI_DBG},{NULL,NULL}};
#endif
static char g_ini_path[1400]; static u64 g_ini_mtime;

static u64 file_mtime(const char* p){ struct stat st; if(stat(p,&st)) return 0; return (u64)st.st_mtime; }

static int ini_known(const char* k){ for(int s=0;INI_SECS[s].title;s++) for(const IniOpt* o=INI_SECS[s].o;o->key;o++) if(!strcmp(o->key,k)) return 1; return 0; }

/* --key=value for every key of the tables above, for this launch only, and --help from the same tables. Keys that are
   records, not choices, are left out. A flag wins over the environment variable that otherwise overrides its setting */
static const char* const CLI_RECORDS[]={"migrated_from","setup_base","setup_update",NULL};
static const char* const CLI_ENV[][2]={{"aspect","SWR_ULTRAWIDE"},{"ultrawide","SWR_ULTRAWIDE"},{"fast_loading","SWR_FAST_LOADING"},
  {"game_fxaa","SWR_NO_FXAA"},{NULL,NULL}};
/* the runtime's own test options, which backend_ini reads (backend_*.c) */
static const char* const CLI_TEST[]={"seconds","frames","shot","shot_every","script","press","press_at","press_len",NULL};
static int cli_listed(const char* const* l, const char* k){ for(;*l;l++) if(!strcmp(*l,k)) return 1; return 0; }
static int cli_flag(const char* k){ return ini_known(k) && !cli_listed(CLI_RECORDS,k); }
static int cli_number(const char* s){ char* e; if(!*s) return 0; (void)strtod(s,&e); return *e==0; }
static void cli_help(void){
  printf("Usage: %s [--play | --launcher] [--key=value ...]\n\n"
         "  --play          start the game without the Play screen\n"
         "  --launcher      show the Play screen even with skip_launcher=1\n"
         "  -v              log everything (as log=2)\n"
         "  --help          this list\n"
         "  --paths         print the folder of each kind of file, and why, then exit\n"
         "  --setup --setup-base=DIR [--setup-update=DIR]\n"
         "                  set the game up from your own copy without a window, then exit: progress and errors are\n"
         "                  printed, the exit code is 0 when it worked. Without --setup-base: rebuild the installed game\n\n"
         "Folders, for this launch (each also as a variable: SWR_GAME_DIR, SWR_SAVES_DIR, ...; a flag wins):\n"
         "  --game-dir=DIR      the game files: %s_code and %s_data/ (setup writes them there)\n"
         "  --saves-dir=DIR     the saves, in the game's own layout (what %s_data/save holds)\n"
         "  --settings-dir=DIR  %s.ini and cheats/\n"
         "  --cache-dir=DIR     shader caches (shader_cache/, vulkan_native/)\n"
         "  --logs-dir=DIR      the log, threads.txt, performance.txt, captures/\n"
         "  --runtime-dir=DIR   the lock that keeps a second copy from starting\n"
         "  --user-dir=DIR      every kind but the game files, each in DIR/<kind> (SWR_USER_DIR)\n"
         "  Unset, a kind stays where it always was (next to the program, or in %s_data).\n\n"
         "Settings for this launch only: --key=value with any key below. The .ini keeps its own values; a setting you\n"
         "change in game is saved as usual. The values are those of %s.ini:\n",g_exename,g_exename,g_exename,g_exename,g_exename,g_exename,g_exename);
  for(int s=0;INI_SECS[s].title;s++){ int any=0;
    for(const IniOpt* o=INI_SECS[s].o;o->key;o++){ if(!cli_flag(o->key)) continue;
      if(!any){ printf("\n[%s]\n",INI_SECS[s].title); any=1; }
      printf("  --%s=VALUE   (default: %s)\n      ",o->key,*o->def? o->def : "empty");
      for(const char* h=o->help;*h;h++){ if(h[0]=='\n' && h[1]==';'){ h+=1; while(h[1]==' ') h++; printf("\n      "); } else putchar(*h); }
      putchar('\n'); } }
  fflush(stdout); }
/* 0 = go on, else the exit code */
static int cli_parse(int argc, char** argv){
  for(int i=1;i<argc;i++){
    if(!strcmp(argv[i],"--help") || !strcmp(argv[i],"-h")){ cli_help(); return -1; }
    if(strncmp(argv[i],"--",2) || !strchr(argv[i],'=') || path_flag(argv[i]) || !strncmp(argv[i],"--setup-",8)) continue;   /* --setup-base= ...: fe_setup_cli */
    char k[64]; const char* opt=argv[i]+2; const char* e=strchr(opt,'='); size_t n=(size_t)(e-opt); if(n>=sizeof k) n=sizeof k-1;
    memcpy(k,opt,n); k[n]=0; const char* v=e+1; const char* kn=ini_norm(k);
    if(!cli_flag(kn)){ if(!cli_listed(CLI_TEST,kn)) fprintf(stderr,"%s: --%s is not a setting (--help lists them); ignored\n",g_exename,k); continue; }
    { const char* def="";   /* a setting whose default is a number takes a number */
      for(int s=0;INI_SECS[s].title;s++) for(const IniOpt* o=INI_SECS[s].o;o->key;o++) if(!strcmp(o->key,kn)) def=o->def;
      if(cli_number(def) && !cli_number(v)){ fprintf(stderr,"%s: --%s=%s: a number is needed (default %s; --help lists the values)\n",g_exename,k,v,def); return 2; } }
    if(strlen(v)>=sizeof g_cli_v[0]){ fprintf(stderr,"%s: --%s: value too long\n",g_exename,k); return 2; }
    int j=0; while(j<g_cli_n && strcmp(g_cli_k[j],kn)) j++;
    if(j==g_cli_n){ if(g_cli_n==CLI_MAXK) continue; g_cli_n++; }
    snprintf(g_cli_k[j],sizeof g_cli_k[j],"%s",kn); snprintf(g_cli_v[j],sizeof g_cli_v[j],"%s",v);
    for(int x=0;CLI_ENV[x][0];x++) if(!strcmp(CLI_ENV[x][0],kn)) env_switch(CLI_ENV[x][1],0); }
  return 0; }
/* the new file takes the old one's place in one step: a locked file or a crash in between never leaves no settings */
int file_replace(const char* from, const char* to){   /* svc_launcher.c too */
#ifdef _WIN32
  return MoveFileExA(from,to,MOVEFILE_REPLACE_EXISTING)!=0;
#else
  return rename(from,to)==0;
#endif
  }
static int g_ini_failed;   /* the last write failed (logged once) */
static int ini_not_saved(void){ if(!g_ini_failed) WARN("settings: %s could not be written (disk full, or the file is locked or read-only): the old one is kept\n",g_ini_path); g_ini_failed=1; return 0; }
static int g_ini_unread;   /* the player's file is there but couldn't be read: it is not written until it could be */
int ini_write(void){   /* 0 = not saved, the old file is untouched */
  if(!g_ini_path[0]) return 1; if(g_ini_unread) return 0;
  char tmp[1450]; snprintf(tmp,sizeof tmp,"%s.tmp",g_ini_path); FILE* f=fopen(tmp,"w"); if(!f) return ini_not_saved();
  fprintf(f,"; =====================================================================\n");
  fprintf(f,";  Metroid Dread - settings\n");
  fprintf(f,";  Edit a value and save: most settings apply live while the game runs.\n");
  fprintf(f,";  These wait for the next start: docked, aspect, ultrawide, language,\n");
  fprintf(f,";  fullscreen (F11 switches at once), renderer, taa, ray_traced_ao, hdr,\n");
  fprintf(f,";  anisotropy, shadow_resolution, game_fxaa, bloom_quality,\n");
  fprintf(f,";  prebuild_shaders, wait_for_shaders, loading_60fps, cutscenes_60fps,\n");
  fprintf(f,";  low_priority_shader_compiler, memory_gb, sleep_waits, texture_threads,\n");
  fprintf(f,";  button_icons, show_boss_health, rough_ssr and upscaler=fsr3 / dlss (on),\n");
  fprintf(f,";  show_enemy_health, show_damage_dealt, show_damage_taken,\n");
  fprintf(f,";  practice_tools, suit_power, suit_varia, suit_gravity, suit_metroid,\n");
  fprintf(f,";  suit_helmet, skip_launcher,\n");
  fprintf(f,";  controller_api, hd_rumble, deck_trackpad_rumble, continue, profile.\n");
#ifndef SWR_RELEASE
  fprintf(f,";  dlss and frame generation (lsfg) too.\n");
#endif
  fprintf(f,";  Keys in game: F1 menu, F3 screenshot, F4 FPS limit, F5 trace,\n");
  fprintf(f,";  F7 record video, F8 full-res screenshot, F11 fullscreen.\n");
  fprintf(f,"; =====================================================================\n");
  for(int s=0;INI_SECS[s].title;s++){
    fprintf(f,"\n[%s]\n",INI_SECS[s].title);
    for(const IniOpt* o=INI_SECS[s].o;o->key;o++) fprintf(f,"; %s\n%s=%s\n",o->help,o->key,ini_saved(o->key,o->def)); }
  int other=0; for(int i=0;i<g_ini_n;i++) if(!ini_known(g_ini_k[i])){ if(!other){ fprintf(f,"\n[Other]\n"); other=1; } fprintf(f,"%s=%s\n",g_ini_k[i],g_ini_v[i]); }
  int ok=!ferror(f); if(fclose(f)) ok=0;   /* a full disk often shows only at the close */
  if(!ok || !file_replace(tmp,g_ini_path)){ remove(tmp); return ini_not_saved(); }
  g_ini_failed=0; g_ini_mtime=file_mtime(g_ini_path); return 1; }
/* in-game toggles (F4) get persisted */
volatile int g_ini_dirty;

void ini_set(const char* k, const char* v){ cli_drop(k); ini_store(k,v); g_ini_dirty=1; }

void ini_open(const char* path){ strncpy(g_ini_path,path,sizeof g_ini_path-1); ini_load(path);
  if(g_ini_got<0){ g_ini_unread=1; g_ini_n=0; WARN("settings: %s could not be read (locked by another program, or no permission): the game runs with the defaults, and the file stays as it is until it can be read\n",g_ini_path); }
  ini_write(); }
/* 1 = it can be read, or there is none */
static int ini_readable(void){ FILE* f=fopen(g_ini_path,"r"); if(!f) return errno==ENOENT; (void)fgetc(f); int ok=!ferror(f); fclose(f); return ok; }

/* ini edited while running: reload and apply what we can live */
void ini_poll(void){
  if(!g_ini_path[0]) return;
  if(g_ini_unread){ if(!ini_readable()) return;   /* the player's settings now, under what was changed in game meanwhile */
    int n=g_ini_newer=g_ini_n; ini_load(g_ini_path); g_ini_newer=0; if(g_ini_got<0){ g_ini_n=n; return; }
    g_ini_unread=0; g_ini_dirty=1; LOG("settings: %s can be read again: loaded\n",g_ini_path); }
  if(g_ini_dirty){ static u64 again; u64 now=plat_ns(); if(now<again) return;
    g_ini_dirty=0; if(!ini_write()){ g_ini_dirty=1; again=now+10000000000ull; } return; }   /* not saved: tried again every 10 s and at exit */
  u64 m=file_mtime(g_ini_path); if(!m || m==g_ini_mtime || !ini_readable()) return;   /* an editor may still hold it: next second */
  g_ini_mtime=m; g_ini_n=0; ini_load(g_ini_path); if(g_ini_got<0){ g_ini_unread=1; g_ini_n=0; return; } LOG("settings: %s reloaded\n",g_ini_path); ini_write(); }

/* settings changed by the in-game menu (GL thread) or the test hook: applied on the 60 Hz frontend loop like an ini
   edit, then written back. Launcher keys that the game DLL reads from the environment are switched here too. */
static PMutex g_setq_lock; static int g_setq_init; static char g_setq[32][2][256]; static int g_setq_n;
void settings_queue(const char* k, const char* v){
  if(!g_setq_init) return; pm_lock(&g_setq_lock);
  if(g_setq_n<32){ snprintf(g_setq[g_setq_n][0],256,"%s",k); snprintf(g_setq[g_setq_n][1],256,"%s",v); g_setq_n++; }
  pm_unlock(&g_setq_lock); }
static void env_switch(const char* name, int on){
#if defined(_WIN32)
  SetEnvironmentVariableA(name,on?"1":NULL); { char b[160]; snprintf(b,sizeof b,"%s=%s",name,on?"1":""); _putenv(b); }
#else
  if(on) setenv(name,"1",1); else unsetenv(name);
#endif
  }
/* The game's own FXAA (a post pass with 1x texel steps from its constants). Off by default ([Graphics] game_fxaa=0):
   at 1x the picture is crisper without it (the owner's call, 2026-11-07), and above 1x it smears edges in steps of whole
   guest pixels (stair-stepped edges on native Vulkan at 2x/3x), so it is always off there. Switched through SWR_NO_FXAA
   (theboy181's flag, read by the game when its renderer starts at 0x8153888). A SWR_NO_FXAA set from outside is left
   alone */
static void game_fxaa_sync(void){
  static int user=-1, was=-1; extern float g_opt_resf; extern int g_opt_game_fxaa;
  if(user<0) user= getenv("SWR_NO_FXAA")!=NULL;
  if(user) return;
  int off= !g_opt_game_fxaa || g_opt_resf>1.001f;
  if(off!=was){ was=off; env_switch("SWR_NO_FXAA",off); LOG("game FXAA %s\n",off? "off" : "on (game_fxaa=1, internal resolution 1x)"); } }
const char* settings_get(const char* k, const char* def){ return ini_get(k,def); }
/* before a restart from the in-game menu (svc_launcher.c game_restart_on_exit): changes still queued are stored, the
   file written, so the next copy starts with them (not applied here: the game is closing) */
void settings_save_now(void){
  char q[32][2][256]; int n; pm_lock(&g_setq_lock); n=g_setq_n; memcpy(q,g_setq,sizeof q); g_setq_n=0; pm_unlock(&g_setq_lock);
  for(int i=0;i<n;i++){ cli_drop(q[i][0]); ini_store(q[i][0],q[i][1]); g_ini_dirty=1; }
  if(g_ini_path[0] && g_ini_dirty){ g_ini_dirty=0; if(ini_write()) LOG("settings: saved at exit\n"); } }
static void settings_drain(void){
  char q[32][2][256]; int n; pm_lock(&g_setq_lock); n=g_setq_n; memcpy(q,g_setq,sizeof q); g_setq_n=0; pm_unlock(&g_setq_lock);
  for(int i=0;i<n;i++){ const char* k=q[i][0]; const char* v=q[i][1];
    cli_drop(k); ini_store(k,v); ini_apply(k,v); g_ini_dirty=1; LOG("settings: %s=%s (in game)\n",k,v);
    if(!strcmp(k,"cutscenes_60fps")) env_switch("SWR_CUTSCENES_60FPS",atoi(v)!=0);   /* read by the game DLL at every call */
    else if(!strcmp(k,"loading_60fps")) env_switch("SWR_LOADING_60",atoi(v)!=0);
    else if(!strcmp(k,"fullscreen")){ extern void backend_set_fullscreen(int); backend_set_fullscreen(atoi(v)!=0); } } }
/* test only: SWR_TEST_SETTING="FRAME:key=value;FRAME:key=value" queues those changes at those guest frames */
static void settings_test_hook(void){
  static const char* s; static int init; if(!init){ init=1; s=getenv("SWR_TEST_SETTING"); }
  while(s && *s){ char* e; long f=strtol(s,&e,10); if(e==s||*e!=':'){ s=NULL; break; } if(g_frames<f) break;
    const char* kv=e+1; const char* end=strchr(kv,';'); const char* eq=strchr(kv,'='); size_t n=end? (size_t)(end-kv) : strlen(kv);
    if(eq && eq<kv+n){ char k[128],v[256]; size_t kl=(size_t)(eq-kv); if(kl>127) kl=127; memcpy(k,kv,kl); k[kl]=0; size_t vl=n-kl-1; if(vl>255) vl=255; memcpy(v,eq+1,vl); v[vl]=0;
      LOG("test setting: frame %d %s=%s\n",g_frames,k,v); settings_queue(k,v); }
    s= end? end+1 : NULL; } }
static void rando_test_hook(void){   /* test only: SWR_TEST_RANDO=FRAME:SEED ("-" = none) = the in-game menu's seed choice + RESTART */
  static const char* s; static int init; if(!init){ init=1; s=getenv("SWR_TEST_RANDO"); }
  if(!s || !*s) return; char* e; long f=strtol(s,&e,10); if(e==s || *e!=':'){ s=NULL; return; } if(g_frames<f) return;
  extern int rando_choose(const char*); extern void rando_restart(void);
  LOG("test: Randovania seed %s, restart\n",e+1); rando_choose(strcmp(e+1,"-")? e+1 : ""); s=NULL;
#ifdef _WIN32
  _putenv("SWR_TEST_RANDO=");   /* the restarted copy must not do it again */
#else
  unsetenv("SWR_TEST_RANDO");
#endif
  rando_restart(); }

/* ============================================================ present */
static u32* g_frame; static int g_fw, g_fh; static PMutex g_flock;
static u64 g_last_present;

void vi_convert_cpu(u64 a, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt, u32* out){
  u32 bpp= (fmt==4||fmt==6||fmt==7)? 2 : 4;
  u8* lin=malloc((size_t)w*h*bpp);
  if(layout==3 || layout==2){
    extern void deswizzle(u8* dst, u32 dst_pitch, const u8* src, u32 w_bytes, u32 h, u32 bh_log2);
    deswizzle(lin,w*bpp,GP(a),w*bpp,h,bhl);
  } else { for(u32 y=0;y<h;y++) memcpy(lin+(size_t)y*w*bpp,GP(a+(u64)y*pitch),w*bpp); }
  if(bpp==4){ if(fmt==5){ for(size_t i=0;i<(size_t)w*h;i++){ u32 p=((u32*)lin)[i]; out[i]=(p&0xFF00FF00u)|((p>>16)&0xFF)|((p&0xFF)<<16); } } else memcpy(out,lin,(size_t)w*h*4); }
  else { u16* s=(u16*)lin; for(size_t i=0;i<(size_t)w*h;i++){ u32 p=s[i], r,g,b;
      if(fmt==4){ r=(p>>11)&31; g=(p>>5)&63; b=p&31; r=(r<<3)|(r>>2); g=(g<<2)|(g>>4); b=(b<<3)|(b>>2); }
      else if(fmt==6){ r=(p>>11)&31; g=(p>>6)&31; b=(p>>1)&31; r=(r<<3)|(r>>2); g=(g<<3)|(g>>2); b=(b<<3)|(b>>2); }
      else { r=((p>>12)&15)*17; g=((p>>8)&15)*17; b=((p>>4)&15)*17; }
      out[i]=r|(g<<8)|(b<<16)|0xFF000000u; } }
  free(lin);
}

/* Metroid Dread's slow motion (sliding under the wrecked E.M.M.I.): the main loop passes a time scale
   (game object [[GOT 0x9CBF088]] +1700, float) to its frame timer F_8085CB8. Some game logic stops making
   progress when the scaled step gets very small: at 240 FPS x 0.2 (0.8 ms per frame) Samus stays stuck under
   the legs and dies. With a cap above 60, slow-motion frames are paced at 60, where it works as on the Switch.
   g_pace_fps is the cap the pacers use; SWR_NO_SLOWMO_60=1 = old behaviour (tests). */
volatile int g_pace_fps=1;
/* The pacers' period for a cap (30 for cinematics, 60..240). Pacing 60 FPS to a 59.93 Hz panel's own rate (Steam Deck)
   measured no better (2026-11-07: more late frames), so 60 stays 60. g_disp_hz: the screen's rate where the backend
   knows it (backend_linux.c, logged) */
volatile double g_disp_hz;
u64 pace_period_ns(int pf){ if(pf<30 || pf>240) pf=60; return 1000000000ull/(u64)pf; }
void* g_code_mod;   /* the loaded game code module */
static const volatile int* g_particle_pool;   /* swr_particle_pool in a patched code DLL: the game's particle vertex-buffer
                                                 pool size, set when the game makes the pool (1024 or 2048) */
static const volatile int* g_slowmo_native;   /* swr_slowmo_native in a patched code DLL (code_043.c, 2026-12-12) */
/* Game code with the native slow-motion patches (the game's 1 ms step thresholds and the E.M.M.I. contact grab work at any
   frame rate): above 60 FPS and with no cap, slow motion stays at the cap. MEASURED (lockstep, E.M.M.I. slide save, owner
   inputs, no pacing): 60, 240 and 360 escape the slide alike (end x 21057.5-21057.9), grab and counter as at 60.
   SWR_NO_DT_NATIVE=1 (the patches off) keeps the 60 FPS pacing. Caps below 60 keep it too (#39). */
static int slowmo_native(int f){
  static int nodt=-1; if(nodt<0) nodt=getenv("SWR_NO_DT_NATIVE")!=NULL;
  return g_slowmo_native && *g_slowmo_native && !nodt && (f>60 || f==0); }
static void pace_update(void){
  static int off=-1; if(off<0) off=getenv("SWR_NO_SLOWMO_60")!=NULL;
  int f=g_opt_fps;
  /* tests: SWR_TEST_SLOWMO="T:DUR:S0:S1;..." writes the game's time scale (linear S0 -> S1) for DUR seconds from T s
     after the first present, then 1.0 once after the last segment: a hit pause (0.01:0.01) or a slide-like ramp anywhere on a route */
  { static const char* ts; static int init; static u64 ns0; static int act;
    if(!init){ init=1; ts=getenv("SWR_TEST_SLOWMO"); ns0=plat_ns(); }
    if(ts && *ts){ double t,d; float s0,s1; double now=(double)(plat_ns()-ns0)*1e-9;
      if(sscanf(ts,"%lf:%lf:%f:%f",&t,&d,&s0,&s1)!=4){ ts=NULL; }
      else if(now>=t){ u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
        const char* nx=strchr(ts,';');   /* a following segment continues from S1 (no 1.0 in between) */
        float w= now<t+d? s0+(s1-s0)*(float)((now-t)/d) : (nx? s1 : 1.0f); u32 v; memcpy(&v,&w,4);
        if(o && o<(1ull<<40)) *(volatile u32*)GP(o+1700)=v;
        if(!act){ act=1; LOG("test: time scale %.3f -> %.3f for %.2f s\n",s0,s1,d); }
        if(now>=t+d){ act=0; ts= nx? nx+1 : NULL; } } } }
  /* below 60 too (30 and 40 FPS caps, #39): slow motion is paced at 60 there as well, the console's rate for those moments */
  if(f!=1 && f!=60 && !off){ u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
    if(o && o<(1ull<<40)){ float s; u32 v=*(volatile u32*)GP(o+1700); memcpy(&s,&v,4);
      /* Two kinds (MEASURED, owner's 240 FPS runs on the E.M.M.I. save): a hit pause (a parry, a hit) drops the scale
         from 1 to 0.010 in one frame and is back within ~0.22 s; the E.M.M.I. slide ramps DOWN (first slow frame
         0.92-0.95), holds 0.2 and lasts ~1.7 s. Slow motion that starts above 0.1 gets 60 from its first frame, with no
         cap too (#85, #80, #21: with a 0.4 s delay the slide fell short at 240 and Samus died right after it at 144).
         A hit pause stays at the cap: at 60 every parry showed as a 0.22 s drop, and parries play out the same at 240
         (same game-time length). One still slow after 0.4 s, or ramping down again, gets 60 as well. Caps below 60
         (30, 40, #39) pace all slow motion at 60, the console's rate. SWR_SLOWMO_HITPAUSE_60=1 = hit pauses at 60 too
         (the 2026-11-20 behaviour, tests) */
      static int was, kind, hp60=-1; static float prev=1.0f; static u64 t0;
      if(hp60<0) hp60=getenv("SWR_SLOWMO_HITPAUSE_60")!=NULL;
      extern volatile int g_photo_on;   /* photo mode's 1e-4 is not slow motion: the free camera stays at the cap */
      int slow= s>0.0f && s<0.95f && !g_photo_on; u64 now=plat_ns();
      if(!slow) kind=0;
      else if(!kind){ kind= s<0.1f? 1 : 2; t0=now; }
      else if(kind==1 && ((s>=0.1f && s<prev-0.001f) || now-t0>=400000000ull)) kind=2;
      prev=s;
      int st= kind==2 || (kind==1 && (hp60 || (f>0 && f<60)))? 2 : kind;
      if(st!=was){ was=st;
        if(st==1) LOG("hit pause on (time scale %.3f): staying at the frame cap\n",s);
        else LOG("slow motion %s (time scale %.3f): pacing at %d FPS\n",st?"on":"ended",s,st && !slowmo_native(f)? 60 : f); }
      if(st==2 && !slowmo_native(f)) f=60; } }
  /* A video the game fast-forwards (a button held on the title screen or in a story video): 2x on the console, but the
     game asks for its pictures faster the more often it runs, so 4x at 144 FPS (#93). Paced at 60 while it lasts
     (host1x.c vp9video.inc v9_rate_note). SWR_NO_VIDEO_FF_60=1 = old behaviour (tests) */
  { static int offv=-1; if(offv<0) offv=getenv("SWR_NO_VIDEO_FF_60")!=NULL;
    extern volatile u64 g_v9_fast_until; static int was; int ff= !offv && (f>60 || f==0) && plat_ns()<g_v9_fast_until;
    if(ff!=was){ was=ff; LOG("video fast-forward %s: pacing at %s\n",ff? "on" : "ended",ff? "60 FPS" : "the frame cap"); }
    if(ff) f=60; }
  /* Particle vertex-buffer pool. The game keeps 1024 of them (F_8173910; [GOT+2000] -> the count in use; F_8174D48 takes
     array[count] and count++ with no check). Effects take them every frame and give them back about 0.5 s later, so at
     high frame rates more are in use at once, and an acid splash takes ~125 in one or two frames. At 1025 the game read
     past the pool and crashed (F_8173AE4/F_8166D70; every crash had a count of 1026-1027). MEASURED 2026-10-29 (pool
     logger work-profiler/snxup/mk_patch_pool.py, acid replay): peaks at a 60 cap 72-109; at 240 560 (our renderer,
     ~100-190 FPS), 800-1040 with faster renderer variants. A guard at 768 came too late (one run went 900 -> 1025 in
     two frames). So: over 400 in use pace at 120, over 600 at 60, back to the cap under 200. A cap of 60 or less is
     never touched; SWR_NO_POOL_GUARD=1 = off (tests).
     The game patch in code_011.c (2026-11-06) makes the pool 2048 and exports swr_particle_pool (g_particle_pool). It
     also enlarges the per-frame particle staging blocks: with the game's 144 KB they overflowed into the next allocation
     at ~1500 in use, which is why the old limits had to stay so low. With the patch: 120 FPS over 1600, 60 over 1800,
     back to the cap under 1200 (MEASURED unguarded peaks at 240 FPS: 1636-1914; 4096 entries do not fit the game's GPU
     memory) */
  { static int off2=-1; if(off2<0) off2=getenv("SWR_NO_POOL_GUARD")!=NULL;
    static int lvl; static u32 peak; u32 n=0, sz=1024;
    if(g_particle_pool){ int v=*g_particle_pool; if(v>=1024 && v<=4096) sz=(u32)v; }
    if(f>60 || f==0){ u64 p=*(volatile u64*)GP(164409344ull+2000); if(p && p<(1ull<<40)) n=*(volatile u32*)GP(p); }
    if(n>4096) n=0;   /* not the pool's count (before the game made it) */
    if(n>=256 && n>=peak+64){ peak=n; LOG("particle pool: %u of %u in use (highest so far)\n",n,sz); }
    if(off2) n=0;
    u32 hi= sz>=2048? sz-248 : 600, mid= sz>=2048? sz-448 : 400, lo= sz>=2048? sz-848 : 200;
    int want= n>hi? 2 : n>mid? (lvl>1? 2 : 1) : n<lo? 0 : lvl;
    if(want!=lvl){ lvl=want; LOG("particle pool: %u of %u in use, pacing at %s\n",n,sz,lvl==2?"60 FPS":lvl==1?"120 FPS":"the frame cap"); }
    if(lvl==2) f=60; else if(lvl==1 && (f>120 || f==0)) f=120; }
  /* Cinematics run at 30: the main loop sets its frame timer's target ([[GOT 0x9CBF0E8]] +64, float) to 30 and the game
     makes a new picture every ~33 ms, give or take 2 ms. Shown the moment each arrives, they stayed on screen 29 or 37 ms
     on a 240 Hz monitor (MEASURED, hold-0: 32-35 ms gaps) and stuttered; the Switch shows them every second 60 Hz
     refresh. So while the target is 30 the pacers present on an exact 33.3 ms grid. Only when finished pictures are
     shown changes. Not with the 60 FPS cutscene patch; SWR_NO_CINEMATIC_30=1 = old behaviour (tests) */
  { static int no30=-1; if(no30<0) no30=getenv("SWR_NO_CINEMATIC_30")!=NULL;
    static int was30; int c30=0;
    if(!no30 && f!=0){ char b[8]; const char* e=getenv("SWR_CUTSCENES_60FPS"); (void)b;
      if(!(e && e[0]=='1')){ u64 g=*(volatile u64*)GP(0x9CBF0E8ull); u64 t= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
        if(t && t<(1ull<<40)){ float fps; u32 v=*(volatile u32*)GP(t+64); memcpy(&fps,&v,4); c30= fps>29.0f && fps<31.0f; } } }
    if(c30!=was30){ was30=c30; LOG("cinematic pacing: %s\n",c30? "30 FPS, even 33.3 ms frames" : "back to the frame cap"); }
    if(c30) f=30; }
  /* SWR_TRACE_CINE=file (tests, #81): per guest present the cutscene player's picture clock ([[[GOT 0x9CBF0F0]]+88]
     +1212), the music clock it follows (F_919F3D0's last stream time, main 0x7AA1FCA0), the frame timer and the audio
     output queue, to measure picture against sound at any cap */
  { static int ck; static FILE* tf;
    if(!ck){ ck=1; const char* p=getenv("SWR_TRACE_CINE"); if(p && *p){ tf=fopen(p,"w"); if(tf) fprintf(tf,"ns,frame,state,skippable,pic_s,music_s,dt_s,timer_fps,scale,aq_frames,pace\n"); } }
    if(tf){ extern int g_frames; extern volatile int g_aout_queued; u32 st=0, sk=0; float pic=0, mus=0, dt=0, tf_=0, sc=0; u32 v;
      u64 g=*(volatile u64*)GP(0x9CBF0F0ull); u64 m= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
      u64 pl= (m && m<(1ull<<40))? *(volatile u64*)GP(m+88) : 0;
      if(pl && pl<(1ull<<40)){ st=*(volatile u32*)GP(pl+1200); sk=*(volatile u8*)GP(pl+116); v=*(volatile u32*)GP(pl+1212); memcpy(&pic,&v,4); }
      v=*(volatile u32*)GP(0x7AA10CA0ull); memcpy(&mus,&v,4);
      g=*(volatile u64*)GP(0x9CBF0E8ull); m= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
      if(m && m<(1ull<<40)){ v=*(volatile u32*)GP(m+48); memcpy(&dt,&v,4); v=*(volatile u32*)GP(m+64); memcpy(&tf_,&v,4); }
      g=*(volatile u64*)GP(0x9CBF088ull); m= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
      if(m && m<(1ull<<40)){ v=*(volatile u32*)GP(m+1700); memcpy(&sc,&v,4); }
      fprintf(tf,"%llu,%d,%u,%u,%.6f,%.6f,%.6f,%.1f,%.4f,%d,%d\n",(unsigned long long)plat_ns(),g_frames,st,sk,pic,mus,dt,tf_,sc,g_aout_queued,f);
      if((g_frames&63)==0) fflush(tf);
      /* SWR_TEST_CINE_SLEEP=N:MS (tests, #81): every Nth frame of a playing cutscene sleeps MS ms (a slow PC or a hitch) */
      { static int hn=-1, hms; static unsigned hk; if(hn<0){ const char* h=getenv("SWR_TEST_CINE_SLEEP"); hn=0; if(h && sscanf(h,"%d:%d",&hn,&hms)!=2) hn=0; }
        if(hn>0 && st==2 && (++hk%(unsigned)hn)==0) plat_sleep_ns((i64)hms*1000000); } } }
  g_pace_fps=f; }

void vi_show_buffer(u32 nvmap_id, u32 offset, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt){
  pace_update();
  { extern void photo_frame(void); photo_frame(); }   /* photo.c: the game held still at any frame rate */
  { extern void mirror_frame(void); mirror_frame(); }   /* svc_hid.c: mirror mode moves the health and damage numbers too */
  { extern void roomfade_frame(void); roomfade_frame(); }   /* roomfade.c: the room's edges for this picture */
  { extern void station_start_frame(void); station_start_frame(); }   /* animspeed.c: fast_station_start */
  static int trace_configured;static FILE*limiter_trace;static unsigned trace_rows;
  if(!trace_configured){trace_configured=1;const char*path=getenv("SWR_TRACE_LIMITER");if(path&&path[0]){limiter_trace=fopen(path,"w");if(limiter_trace)fprintf(limiter_trace,"frame,thread,enter_ns,enqueued_ns,limit_begin_ns,end_ns,requested_sleep_ms,actual_sleep_ms,deadline_ns\n");}}
  u64 trace_enter=limiter_trace?plat_ns():0,trace_enqueued=0,trace_begin=0,trace_sleep=0,trace_actual=0,trace_deadline=0;
  extern u64 nvmap_addr_by_id(u32 id); extern int g_gl;
  u64 a=nvmap_addr_by_id(nvmap_id); if(!a){ WARN("vi: buffer without memory (nvmap %u)\n",nvmap_id); return; }
  a+=offset;
  { extern int g_snxvk_on; extern void snxvk_present(u64,u32,u32,u32,u32,u32,u32); if(g_snxvk_on) snxvk_present(a,w,h,pitch,layout,bhl,fmt);
  else if(g_gl){ extern void gpu_gl_present_buffer(u64,u32,u32,u32,u32,u32,u32); gpu_gl_present_buffer(a,w,h,pitch,layout,bhl,fmt); }
  else {
    pm_lock(&g_flock);
    if(g_fw!=(int)w || g_fh!=(int)h){ free(g_frame); g_frame=malloc((size_t)w*h*4); g_fw=(int)w; g_fh=(int)h; }
    vi_convert_cpu(a,w,h,pitch,layout,bhl,fmt,g_frame);
    video_present_rgba(g_frame,(int)w,(int)h,(int)w);
    pm_unlock(&g_flock);
  } }
  { static int once; if(!once){ once=1; if(getenv("SWR_VT")) vt_set(1); } }   /* test smooth clock w/o recording */
  if(limiter_trace)trace_enqueued=plat_ns();
  g_frames++; vt_frame();
  /* fps_limit: 1 = 60, otherwise N fps */
  /* in smooth recording the limiter has to count guest time, not real time.
     games that tick once per frame would otherwise run sped up in the video */
  if(g_vt_on){ u64 per= g_opt_fps>=60 && g_opt_fps<=240? 1000000000ull/(u64)g_opt_fps : 16666667ull;
    static u64 last_g; u64 g=guest_ns(), next=last_g+per, t0=plat_ns();
    if(last_g && g<next && next-g<per*2){ while(g<next && plat_ns()-t0<1000000000ull){ plat_sleep_ns(500000); g=guest_ns(); } }
    g=guest_ns(); last_g= (last_g && g-last_g<2*per)? next : g; g_last_present=plat_ns();
    { extern void companion_frame(void), speedrun_frame(void), discord_frame(void), ach_frame(void); speedrun_frame(); companion_frame(); discord_frame(); ach_frame(); }   /* speedrun.c: timer, splits, game events; companion.c: chk_frame (sees this frame's events); discord.c; main thread only */
    return; }
  {extern int gpu_gl_present_pacing(void);extern void gpu_gl_frame_consumed(void);
    { extern int snxvk_pacing(void); if(snxvk_pacing()){ g_last_present=plat_ns(); goto limiter_finished; } }   /* native Vulkan paces before its present */
    if(g_gl && gpu_gl_present_pacing()){
      /* Guest RAM is no longer read for this frame before the next guest
         update starts. The existing GL queue bounds outstanding presents.
         (2026-10-23: skipping this wait measured no gain at 240: in heavy rooms the GL call thread is the limit) */
      gpu_gl_frame_consumed();g_last_present=plat_ns();goto limiter_finished;
    }
  }
  /* while recording keep at least the 60 cap, uncapped + per-frame logic = sped up video */
  /* no cap (fps_limit=0): g_pace_fps is 0 unless pace_update asks for 60 or 120 (slow motion, the particle pool): the
     presentation pacers stay off then, so this limiter does it */
  if(g_opt_fps || g_rec_active || g_pace_fps){ int pf=g_pace_fps; u64 per= pace_period_ns(pf);
    if(g_opt_fps>=2 && g_opt_fps<30){ static int said; if(!said){ said=1; WARN("fps_limit=%d is below 30: using 60\n",g_opt_fps); } }
    u64 now=plat_ns(); u64 next=g_last_present+per;
    if(limiter_trace){trace_begin=now;trace_deadline=next;}
    if(g_last_present && now<next){if(limiter_trace)trace_sleep=next-now;plat_sleep_ns((i64)(next-now));}
    now=plat_ns();if(limiter_trace&&trace_sleep)trace_actual=now-trace_begin;
    g_last_present= (g_last_present && now-g_last_present<2*per)? next : now; }
limiter_finished:
  { extern void companion_frame(void), speedrun_frame(void), discord_frame(void), ach_frame(void); speedrun_frame(); companion_frame(); discord_frame(); ach_frame(); }   /* speedrun.c: timer, splits, game events; companion.c: chk_frame (sees this frame's events); discord.c; main thread only */
  if(limiter_trace){extern u64 kernel_current_thread_id(void);u64 end=plat_ns();
    fprintf(limiter_trace,"%d,%llu,%llu,%llu,%llu,%llu,%.6f,%.6f,%llu\n",g_frames,(unsigned long long)kernel_current_thread_id(),(unsigned long long)trace_enter,(unsigned long long)trace_enqueued,(unsigned long long)trace_begin,(unsigned long long)end,trace_sleep/1e6,trace_actual/1e6,(unsigned long long)trace_deadline);
    if((++trace_rows&255)==0)fflush(limiter_trace);
  }
}

/* ============================================================ code module */
typedef const SwrModule* (*ModFn)(void);
#if !defined(_WIN32)
__attribute__((weak)) const SwrModule* swr_module_static(void);
#else
const SwrModule* swr_module_static(void) __attribute__((weak));
#endif
int g_code_tcc;

static int load_code(void){
  if(swr_module_static){ g_mod=swr_module_static(); return g_mod? 0 : -1; }
  char p[1200];
#if defined(_WIN32)
  path_in(p,sizeof p,SP_GAME,g_exedir,"%s_code.dll",g_exename);
#elif defined(__ANDROID__)
  snprintf(p,sizeof p,"lib%s_code.so",g_exename);   /* lives in the apk's lib dir */
#else
  path_in(p,sizeof p,SP_GAME,g_exedir,"%s_code.so",g_exename);
#endif
  void* h=plat_dl_open(p);
  if(!h){
#if !defined(_WIN32)
    extern char* dlerror(void); WARN("dlopen: %s\n",dlerror());
#endif
    WARN("Cannot find the recompiled code: %s\n",p); return -1; }
  ModFn f=(ModFn)plat_dl_sym(h,"swr_module"); if(!f){ WARN("%s is not a SwitchRecomp module\n",p); return -1; }
  g_code_mod=h;
  g_particle_pool=(const volatile int*)plat_dl_sym(h,"swr_particle_pool");
  if(g_particle_pool) LOG("code: particle pool size from the game patch\n");
  g_slowmo_native=(const volatile int*)plat_dl_sym(h,"swr_slowmo_native");
  if(g_slowmo_native) LOG("code: native slow motion (no 60 FPS pacing above 60)\n");
  g_shake_p=(volatile int*)plat_dl_sym(h,"swr_shake_pct"); shake_sync();
  { const char* tf=getenv("SWR_TRACE_SHAKE"); void (*volatile* cb)(unsigned,const f32*,const f32*,const f32*)=
      (void (*volatile*)(unsigned,const f32*,const f32*,const f32*))plat_dl_sym(h,"swr_shake_cb");
    if(tf && *tf && cb && (g_shake_tf=fopen(tf,"w"))){ setvbuf(g_shake_tf,NULL,_IOFBF,1<<16); *cb=shake_trace; LOG("screen shake: tracing to %s\n",tf); } }
  if(!g_shake_p && g_opt_shake<100) WARN("screen shake: needs the game code rebuilt (PLAY on the Play screen does it)\n");
#if defined(_WIN32)
  { /* tell gcc from tcc builds by the PE linker version (ld 2.x vs tcc 6.0). tcc code is a lot slower */
    const u8* b=(const u8*)h; u32 lf; memcpy(&lf,b+0x3C,4); u8 mj=b[lf+24+2], mn=b[lf+24+3];
    g_code_tcc= mj==6 && mn==0;
    if(g_code_tcc) LOG("code: %s_code.dll was compiled with TCC. It runs several times slower than with GCC: recompile with GCC (SwitchRecomp, compiler GCC) for much better performance\n",g_exename);
    else LOG("code: %s_code.dll compiled with %s (linker %u.%u)\n",g_exename,mj>=10? "Clang" : "GCC",mj,mn); }   /* lld writes 14.0, GNU ld 2.x */
#endif
  g_mod=f(); return 0; }

static void build_dispatch(void){
  g_code_lo=g_mod->code_lo; g_code_hi=g_mod->code_hi;
  u64 n=(g_code_hi-g_code_lo)/4;
#ifdef _WIN32
  /* #136: the range runs from main to the SDK, through main's 1.6 GB of static pools and the empty gap: 3.7 GB of table,
     which Windows counted in full against its commit limit (RAM + page file) though code fills ~1/30 of it. Reserved
     instead; the parts that hold code (holes up to 16 MB of code filled) committed now, anything else on first touch */
  { u64 bytes=(n?n:1)*sizeof(GuestFn), ng=(bytes+0xFFFF)>>16; u8* gm=calloc(ng,1);
    g_disp=gm? plat_lazy_zeroed(bytes) : NULL;
    if(g_disp){
      for(u32 i=0;i<g_mod->nentries;i++){ u64 a=g_mod->entry_addr[i]; if(a>=g_code_lo && a<g_code_hi) gm[((a-g_code_lo)/4*sizeof(GuestFn))>>16]=1; }
      u64 done=0;
      for(u64 g=0; g<ng && g_disp; ){ if(!gm[g]){ g++; continue; }
        u64 last=g; for(u64 e=g+1; e<ng && e-last<=512; e++) if(gm[e]) last=e;
        u64 s=g<<16, z=(last+1)<<16; if(z>bytes) z=bytes;
        if(plat_vm_commit((u8*)g_disp+s,z-s)) g_disp=NULL; else done+=z-s;
        g=last+1; }
      if(g_disp) LOG("code: dispatch table %.0f MB reserved, %.0f MB in use\n",(double)bytes/1048576.0,(double)done/1048576.0); }
    free(gm); }
#else
  g_disp=calloc(n?n:1,sizeof(GuestFn));
#endif
  if(!g_disp){ char why[400]; plat_mem_report(why,sizeof why);   /* #136: memory refused at start: say so, don't crash */
    WARN("memory: no room for the code table (%.0f MB): %s\n",(double)(n*sizeof(GuestFn))/1048576.0,why);
    fatal("The game could not get the %.0f MB of memory it needs to start (%s).\n\nClose other programs and start the game again.",
          (double)(n*sizeof(GuestFn))/1048576.0,why); }
  for(u32 i=0;i<g_mod->nentries;i++){ u64 a=g_mod->entry_addr[i]; if(a>=g_code_lo && a<g_code_hi) g_disp[(a-g_code_lo)/4]=g_mod->entry_fn[i]; }
  swr_interp_entry=g_mod->interp;
}

/* Diagnostic, opt-in. SWR_TRACE_HOOK=path plus either SWR_TRACE_HOOK_PTR=<guest
   address of a function-pointer global> (hooked once the game stores a pointer
   there) or SWR_TRACE_HOOK_PC=<pc>[,<pc>...] (hooked at startup). The dispatch
   entry is swapped for a wrapper that records the call -- entry pc, caller lr,
   x0..x3, six u32 at x2, four u32 at x0+SWR_TRACE_HOOK_HOFF (default 8) and the u32
   at the register named by SWR_TRACE_HOOK_W (1, 2 or 3; default 1), both read before the
   call), host time inside -- and then calls the original unchanged. Only CALLDYN
   calls are seen; direct calls from generated code bypass the dispatch table.
   Every hooked function must take pointer arguments where these reads happen. */
#define HOOKMAX 8
typedef struct { u64 t, ns, pc, x0, x1, x3, lr; i32 r[6]; u32 h[4], w1, tid; } HookRec;
static HookRec* g_hk; static u32 g_hk_cap; static volatile u32 g_hk_n; static volatile u64 g_hk_total, g_hk_lost;
static GuestFn g_hk_orig[HOOKMAX]; static u64 g_hk_pc[HOOKMAX]; static int g_hk_cnt; static i64 g_hk_hoff=8; static int g_hk_wreg=1;
/* SWR_TRACE_HOOK_TEXHASH=1 (with the nvnTextureWriteTexels hook): once uploads to a
   texture have been quiet for 200 ms, hash its backing store. Layout from the
   game's texture-create helper F_8165F60: object = x0-24, width @0, height @4,
   storage guest address @248; hashed size = width*height*4. Main thread only. */
static int g_hk_texhash; static u64 g_hk_tex[8]; static volatile u32 g_hk_texn[8]; static volatile u64 g_hk_last; static u64 g_hk_ptr; static const char* g_hk_path; static u32 g_hk_done;
/* Guest reads from hooked arguments must not fault: a hooked function's registers
   are not necessarily pointers. Only read committed, readable host pages. */
static int hook_readable(const u8* M, u64 a, u64 n){
  if(a>(1ull<<40)) return 0;
#ifndef _WIN32
  (void)M; (void)n; return 1;
#else
  MEMORY_BASIC_INFORMATION mi; const u8* p=M+a;
  if(!VirtualQuery(p,&mi,sizeof mi) || mi.State!=MEM_COMMIT || (mi.Protect&(PAGE_NOACCESS|PAGE_GUARD))) return 0;
  return p+n <= (const u8*)mi.BaseAddress+mi.RegionSize;
#endif
}
static u32 hook_rd32(const u8* M, u64 a){ return hook_readable(M,a,4)? *(const u32*)(M+a) : 0; }
static void hook_wrap(CPU* RESTRICT c, u64 e){
  u8* const M=c->mem; u64 lr=c->x[30], a0=c->x[0], a1=c->x[1], a2=c->x[2], a3=c->x[3]; u32 hv[4]={0,0,0,0}, w1=0;
  GuestFn orig=NULL; for(int k=0;k<g_hk_cnt;k++) if(g_hk_pc[k]==e){ orig=g_hk_orig[k]; break; }
  if(!orig){ c->pc=e; swr_interp_entry(c,e); return; }
  if(a0) for(int k=0;k<4;k++) hv[k]=hook_rd32(M,a0+(u64)g_hk_hoff+4*k);
  { u64 wp= g_hk_wreg==3? a3 : g_hk_wreg==2? a2 : a1; if(wp) w1=hook_rd32(M,wp); }
  u64 t0=plat_ns(); orig(c,e); u64 t1=plat_ns();
  if(g_hk_texhash && a0){ int k; for(k=0;k<8 && g_hk_tex[k] && g_hk_tex[k]!=a0;k++){} if(k<8){ g_hk_tex[k]=a0; g_hk_texn[k]++; } g_hk_last=t1; }
  __atomic_fetch_add(&g_hk_total,1,__ATOMIC_RELAXED);
  u32 i=__atomic_fetch_add(&g_hk_n,1,__ATOMIC_RELAXED);
  if(i>=g_hk_cap){ __atomic_fetch_add(&g_hk_lost,1,__ATOMIC_RELAXED); return; }
  HookRec* h=&g_hk[i]; h->t=t0; h->ns=t1-t0; h->pc=e; h->x0=a0; h->x1=a1; h->x3=a3; h->lr=lr; h->w1=w1;
  for(int k=0;k<4;k++) h->h[k]=hv[k];
  u32 tid= c->thread? (u32)((KThread*)c->thread)->id : 0;
  for(int k=0;k<6;k++) h->r[k]= a2? (i32)hook_rd32(M,a2+4*k) : 0;
  __atomic_store_n(&h->tid,tid|0x80000000u,__ATOMIC_RELEASE); }
static void hook_flush(int final){
  FILE* f=fopen(g_hk_path,"a"); if(!f) return;
  u32 n=g_hk_n; if(n>g_hk_cap) n=g_hk_cap;
  for(u32 i=g_hk_done;i<n;i++){ HookRec* h=&g_hk[i]; u32 tid=__atomic_load_n(&h->tid,__ATOMIC_ACQUIRE); if(!(tid&0x80000000u)){ n=i; break; }
    fprintf(f,"%llu,%llu,%u,%llx,%llx,%llx,%llx,%llx,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,%u\n",(unsigned long long)h->t,(unsigned long long)h->ns,tid&0x7FFFFFFFu,
      (unsigned long long)h->pc,(unsigned long long)h->lr,(unsigned long long)h->x0,(unsigned long long)h->x1,(unsigned long long)h->x3,
      h->r[0],h->r[1],h->r[2],h->r[3],h->r[4],h->r[5],h->h[0],h->h[1],h->h[2],h->h[3],h->w1); }
  g_hk_done=n;
  if(final) fprintf(f,"# end: %llu calls, %llu not recorded (buffer full)\n",(unsigned long long)g_hk_total,(unsigned long long)g_hk_lost);
  fclose(f); }
static void hook_atexit(void){ hook_flush(1); }
static int hook_install(u64 pc){
  if(g_hk_cnt>=HOOKMAX || !pc || pc<g_code_lo || pc>=g_code_hi || (pc&3) || !g_disp[(pc-g_code_lo)/4]) return 0;
  g_hk_pc[g_hk_cnt]=pc; g_hk_orig[g_hk_cnt]=g_disp[(pc-g_code_lo)/4]; g_hk_cnt++;
  g_disp[(pc-g_code_lo)/4]=hook_wrap; return 1; }
static void hook_thread(void* unused){ (void)unused; int ptr_done= g_hk_ptr==0;
  for(;;){ plat_sleep_ns(20000000ull);
    if(!ptr_done){ u64 pc=*(volatile u64*)GP(g_hk_ptr); if(pc && getenv("SWR_TRACE_HOOK_DEREF")) pc=*(volatile u64*)GP(pc);   /* GOT slot -> table entry -> function */
      if(pc && hook_install(pc)){ ptr_done=1; LOG("hook: [%llx] = %llx, dispatch wrapped -> %s\n",(unsigned long long)g_hk_ptr,(unsigned long long)pc,g_hk_path); } }
    if(g_hk_texhash && g_hk_last && plat_ns()-g_hk_last>200000000ull)
      for(int k=0;k<8 && g_hk_tex[k];k++){ u32 n=g_hk_texn[k]; if(!n) continue;
        u64 obj=g_hk_tex[k]-24; u32 w=*(u32*)GP(obj), hgt=*(u32*)GP(obj+4); u64 st=*(u64*)GP(obj+248);
        u64 sz=(u64)w*hgt*4, h=1469598103934665603ull; const u8* d=GP(st);
        if(st && sz && sz<=(64u<<20)) for(u64 i=0;i<sz;i++){ h^=d[i]; h*=1099511628211ull; }
        LOG("hook: texture %llx (%ux%u, storage %llx) after %u writes: fnv64 %016llx\n",(unsigned long long)g_hk_tex[k],w,hgt,(unsigned long long)st,n,(unsigned long long)h);
        g_hk_texn[k]-=n; }
    { static u64 lastf; u64 now=plat_ns(); if(g_hk_n-g_hk_done>=4096 || (g_hk_n!=g_hk_done && now-lastf>2000000000ull)){ lastf=now; hook_flush(0); } } } }
static void hook_init(void){
  const char* p=getenv("SWR_TRACE_HOOK_PTR"), *pcs=getenv("SWR_TRACE_HOOK_PC"), *path=getenv("SWR_TRACE_HOOK");
  if((!p && !pcs) || !path || !path[0]) return;
  g_hk_texhash= getenv("SWR_TRACE_HOOK_TEXHASH")!=NULL;
  { const char* o=getenv("SWR_TRACE_HOOK_HOFF"); if(o) g_hk_hoff=strtoll(o,NULL,0); o=getenv("SWR_TRACE_HOOK_W"); if(o) g_hk_wreg=atoi(o); }
  g_hk_cap=4u<<20; g_hk=calloc(g_hk_cap,sizeof(HookRec)); if(!g_hk) return; g_hk_path=path;
  FILE* f=fopen(path,"w"); if(f){ fprintf(f,"t_ns,inside_ns,tid,pc,lr,x0,x1,x3,r0,r1,r2,r3,r4,r5,h0,h1,h2,h3,w1\n"); fclose(f); }
  if(pcs){ const char* q=pcs; while(*q){ char* e; u64 pc=strtoull(q,&e,16); if(e==q) break;
      LOG("hook: pc %llx %s\n",(unsigned long long)pc,hook_install(pc)? "wrapped" : "NOT in dispatch table"); q= *e==','? e+1 : e; } }
  if(p){ g_hk_ptr=strtoull(p,NULL,0); LOG("hook: watching guest pointer %llx\n",(unsigned long long)g_hk_ptr); }
  atexit(hook_atexit); plat_thread(hook_thread,NULL,64*1024); }

/* Diagnostic: SWR_TRACE_FRAMETIMER=1 logs Metroid Dread's frame timer (F_8085CB8)
   about once a second: object = [[0x9CBF0E8]]; +44 frame counter, +48 dt (s),
   +56 minimum frame time (ms), +64 target fps, +68 frame duration, +72 clamp flag. */
static void frametimer_trace(void){
  static int on=-1; static u64 last;
  if(on<0) on= getenv("SWR_TRACE_FRAMETIMER")!=NULL;
  if(!on) return;
  u64 now=plat_ns(); if(now-last<1000000000ull) return; last=now;
  u64 g=*(volatile u64*)GP(0x9CBF0E8ull);
  u64 t= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
  { static int said; if(said<3){ said++; LOG("frametimer: got %llx -> %llx\n",(unsigned long long)g,(unsigned long long)t); } }
  if(!t || t>(1ull<<40)) return;
  float dt,fps,dur; u32 a=*(volatile u32*)GP(t+48),b=*(volatile u32*)GP(t+64),d=*(volatile u32*)GP(t+68);
  memcpy(&dt,&a,4); memcpy(&fps,&b,4); memcpy(&dur,&d,4);
  LOG("frametimer: obj %llx frames %u dt %.5f min_ms %lld fps %.2f dur %.5f clamp %u\n",(unsigned long long)t,*(volatile u32*)GP(t+44),dt,
      (long long)*(volatile i64*)GP(t+56),fps,dur,(unsigned)*(volatile u8*)GP(t+72)); }

/* The game's mode by name, "" when there is none: the game manager ([[GOT 0x9CBF088]]) keeps the current mode object at
   +1176 (F_8DF3270 changes it), whose +8 is the name's text. The game's own Lua GetCurrentGameModeID (F_907D010) reads
   the same */
static const char* game_mode(void){
  u64 g=*(volatile u64*)GP(0x9CBF088ull); if(!guest_readable(g,8)) return "";
  u64 o=*(volatile u64*)GP(g); if(!guest_readable(o+1176,8)) return "";
  u64 m=*(volatile u64*)GP(o+1176); if(!guest_readable(m+8,8)) return "";
  u64 n=*(volatile u64*)GP(m+8); return guest_readable(n,16)? (const char*)GP(n) : ""; }

/* The game's GUI root (global 0x7A7238F8) and the object that has its focus (root +0x230 = weak handle, target at +0x10):
   the pad's Accept and Back go to that object. gui_name: a display object's id (+0x130 -> pool entry, text at +0x10) */
static u64 gui_focus(void){
  u64 r=*(volatile u64*)GP(0x7A7238F8ull); if(!guest_readable(r+0x230,8)) return 0;
  u64 h=*(volatile u64*)GP(r+0x230); if(!guest_readable(h+0x10,8)) return 0;
  u64 o=*(volatile u64*)GP(h+0x10); return guest_readable(o,0x198)? o : 0; }
static const char* gui_name(u64 o){
  u64 e= guest_readable(o+0x130,8)? *(volatile u64*)GP(o+0x130) : 0; if(!guest_readable(e+0x10,8)) return "";
  u64 t=*(volatile u64*)GP(e+0x10); return guest_readable(t,64)? (const char*)GP(t) : ""; }

/* Diagnostic (menu-state search): SWR_TRACE_MENU=FRAME,FRAME,...:PREFIX writes the first 64 KB of the game object
   ([[GOT 0x9CBF088]]) to PREFIX-fN.bin at those frames, and logs the time scale (+1700) whenever it changes */
static void menu_trace(void){
  static const char* s=(const char*)1; if(s==(const char*)1) s=getenv("SWR_TRACE_MENU"); if(!s) return;
  extern int g_frames; u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
  if(!o || o>=(1ull<<40)) return;
  { static u32 prev=0xFFFFFFFFu; u32 v=*(volatile u32*)GP(o+1700); if(v!=prev){ float f; memcpy(&f,&v,4); prev=v; LOG("menu trace: frame %d time scale %.3f\n",g_frames,f); } }
  { static int prev=-1; int sc= *(volatile u64*)GP(o+0x220)!=0, pz=*(volatile u8*)GP(o+0x231c); int v=sc*2+pz;
    if(v!=prev){ prev=v; LOG("menu trace: frame %d scenario %d paused %d\n",g_frames,sc,pz); } }
  { static int prev=-1; u64 r=*(volatile u64*)GP(0x7A6C1570ull); u64 q= guest_readable(r,0xc0)? *(volatile u64*)GP(r+0x18) : 0;
    int v= guest_readable(q,0x14)? *(volatile int*)GP(q+0x10)*2+(*(volatile u8*)GP(r+0xb8)!=0) : 0;
    if(v!=prev){ prev=v; LOG("menu trace: frame %d boss rush %d state %d\n",g_frames,v&1,v>>1); } }
  { static char pm[24]; const char* m=game_mode(); if(strncmp(m,pm,sizeof pm-1)){ snprintf(pm,sizeof pm,"%s",m); LOG("menu trace: frame %d mode %s\n",g_frames,pm); } }
  { static u64 pf=1; static char pn[200]; u64 f=gui_focus(); char n[200]; int k=0; n[0]=0;
    for(u64 q=f; q && k<150; ){ k+=snprintf(n+k,sizeof n-k,"%s%.40s",k?" < ":"",gui_name(q)); q=guest_readable(q+0x120,8)? *(volatile u64*)GP(q+0x120) : 0; if(!guest_readable(q,0x198)) q=0; }
    if(f!=pf || strcmp(n,pn)){ pf=f; strcpy(pn,n); LOG("menu trace: frame %d focus %llx vt %llx shown %d: %s\n",g_frames,(unsigned long long)f,(unsigned long long)(f? *(volatile u64*)GP(f) : 0),f? *(volatile u8*)GP(f+0xb4) : 0,n); } }
  { static int pp=-1; u64 r=*(volatile u64*)GP(o+0x2258); u64 q= guest_readable(r+0x10,8)? *(volatile u64*)GP(r+0x10) : 0; int v= guest_readable(q,0x2f0)? *(volatile u8*)GP(q+0x2e1)*16+*(volatile u8*)GP(q+0x2e8) : -2;
    if(v!=pp){ pp=v; LOG("menu trace: frame %d popup closed*16+mode %d\n",g_frames,v); } }
  const char* pre=strchr(s,':'); if(!pre) return;
  for(const char* p=s; p<pre;){ char* e; long f=strtol(p,&e,10); if(e==p) break;
    if(f==g_frames){ static int done_f=-1; if(done_f!=g_frames){ done_f=g_frames; char path[600]; snprintf(path,sizeof path,"%s-f%ld.bin",pre+1,f);
        FILE* fp=fopen(path,"wb"); if(fp){ fwrite((const void*)GP(o),1,65536,fp); fclose(fp); } } }
    p= *e==','? e+1 : e; } }

static void frametimer_poll(void){ extern void cheats_tick(void), amiibo_tick(void), prompts_tick(void); frametimer_trace(); menu_trace(); cheats_tick(); amiibo_tick(); prompts_tick(); }

/* menu_buttons=swap (#13): A and B exchanged while the game shows a menu, so confirm is on the bottom button and
   back on the right one there, while jump stays where it is. In a menu = no scenario loaded yet (title, file select:
   game object [[GOT 0x9CBF088]] +0x220 is 0) or the game is paused (+0x231C = 1: pause menu, map, options, dialogs,
   Game Over), MEASURED over the regression route (menu2), or a dialogue box is open (swr_game_dialog). After the
   credits +0x220 still holds the finished scenario at the title (#141), so the game's own mode decides there: play is
   INGAME, and the others (MAINMENU, CREDITS, REWARDS = the clear screens, BOSSRUSHREWARDS = Boss Rush's results, #12)
   are menus whatever +0x220 says. So is Boss Rush's screen before a fight (boss_rush_screen): from the second run on, +0x220
   holds the last fight there. The swap
   only changes while neither A nor B is held, so a press never turns into the other button halfway. Called by the
   backends before the test replay. */
int g_opt_menu_swap;
int g_opt_remap_in_menus=1;   /* #129: 0 = A and B stay on the right and bottom buttons in menus (pad_remap.h) */
volatile int g_pad_menu_now; /* pad_remap.h: the menu map is in use now (prompts.c shows its buttons) */
/* the controller_map used in a menu when remap_in_menus=0: the right and bottom positions send A and B, and positions
   that sent A or B in play send what those two positions send in play */
void swr_pad_menu_map(const int map[16], int out[16]){
  for(int i=0;i<16;i++) out[i]=map[i];
  for(int p=2;p<16;p++){ if(map[p]==0) out[p]=map[0]; else if(map[p]==1) out[p]=map[1]; }
  out[0]=0; out[1]=1; }
static int game_mode_menu(void){ const char* m=game_mode(); return m[0] && strcmp(m,"INGAME"); }
/* #12: Boss Rush's screen before a fight (Start or Retry, and Quit; the times after a boss) is up: its manager (global
   0x7A6C1570, null outside Boss Rush) has the current state's object at +0x18, whose number at +0x10 is 3 there, 2 in the
   fight (F_8DD1FBC goes from 3 to 2 on Start and to 1 on Quit) */
static int boss_rush_screen(void){
  u64 r=*(volatile u64*)GP(0x7A6C1570ull); if(!guest_readable(r,0xc0) || !*(volatile u8*)GP(r+0xb8)) return 0;
  u64 s=*(volatile u64*)GP(r+0x18); return guest_readable(s,0x14) && *(volatile u32*)GP(s+0x10)==3; }
int swr_game_menu(void){   /* 1 = the game shows a menu (above); svc_hid.c's toggled and repeated buttons stop there too */
  u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
  return !o || o>=(1ull<<40) || *(volatile u64*)GP(o+0x220)==0 || *(volatile u8*)GP(o+0x231c)!=0 || game_mode_menu() || boss_rush_screen(); }
/* #141: a dialogue box is open (ADAM, other conversations). The game is not paused then, so swr_game_menu says 0.
   The game object's +0x2260 is the dialogue's GUI reference (like +0x2258 for pop-ups), its +0x10 the
   GUI::CDialogComposition (vtable 0x9A9EF28), whose byte +0xB4 is 1 while it is shown. MEASURED: 1 from the first
   line of ADAM's talk at the Network Station; with A and B as in the game only A turns the page there. */
static int swr_game_dialog(void){
  u64 g=*(volatile u64*)GP(0x9CBF088ull); if(!guest_readable(g,8)) return 0;
  u64 o=*(volatile u64*)GP(g); if(!guest_readable(o+0x2260,8)) return 0;
  u64 r=*(volatile u64*)GP(o+0x2260); if(!guest_readable(r+0x10,8)) return 0;
  u64 d=*(volatile u64*)GP(r+0x10); if(!guest_readable(d,0xb8) || *(volatile u64*)GP(d)!=0x9A9EF28ull) return 0;
  return *(volatile u8*)GP(d+0xb4)!=0; }
/* Space on the keyboard (#172): it jumps (B), but B is Back in the game's menus, where Space confirms everywhere else.
   While Space does B and nothing else, and B has another key too (Z), Space presses A in the game's menus, dialogues and
   photo mode. With Space as B's only key it stays B, so Back keeps a key. The key map (both backends' keymap) marks Space
   with a bit of its own; what it means is decided when it goes down, so a press never changes halfway */
#define KB_SPACE (1ull<<32)
static volatile int g_kb_space_on;
volatile int g_kb_space_menu;   /* prompts.c: Space confirms now, so Back shows B's other key */
void swr_kb_space_rule(u64 n[256]){
  int other=0; for(int i=0;i<256;i++) if(i!=32 && (n[i]&2)) other=1;
  g_kb_space_on= n[32]==2 && other; if(g_kb_space_on) n[32]=KB_SPACE; else g_kb_space_menu=0; }
u64 swr_kb_space(u64 k){   /* the keys held -> the same with Space as A or B; both backends, before anything reads them */
  static u64 as;
  if(!(k&KB_SPACE) || !as){ extern int photo_active(void);
    int menu= g_kb_space_on && (swr_game_menu() || swr_game_dialog() || photo_active());
    g_kb_space_menu= menu && !g_opt_menu_swap;   /* with menu_buttons=swap B already confirms (swr_menu_buttons) */
    as= !(k&KB_SPACE)? 0 : g_kb_space_menu? 1 : 2; }
  return (k&~KB_SPACE)|as; }
u64 swr_menu_buttons(u64 b){
  static int active;
  if(!g_opt_menu_swap){ active=0; return b; }
  if(!(b&3)){ int menu=swr_game_menu()? 1 : swr_game_dialog()? 2 : 0;
    if(!menu!=!active){ static int said; if(said<16){ said++; LOG("input: menu buttons %s\n",menu==1? "swapped (menu)" : menu? "swapped (dialogue)" : "as in the game"); } }
    active=menu; }
  if(active) b=(b&~3ull)|((b&1)<<1)|((b>>1)&1);
  { extern int g_menu_swap_now; g_menu_swap_now=!!active; }   /* prompts.c: A and B swapped now */
  return b; }

/* a save has been loaded at least once this run (game object +0x220, the scenario, is 0 at boot, the title and file
   select). Fast loading waits for it: with it on from boot the title stalled after its first video */
int swr_scenario_seen(void){
  static volatile int seen;
  if(!seen){ u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
    if(o && o<(1ull<<40) && *(volatile u64*)GP(o+0x220)!=0) seen=1; }
  return seen; }
/* a scenario is loaded right now (0 at the title and the file select, after the credits too): discord.c's "Main menu" */
int swr_in_scenario(void){
  u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
  return o && o<(1ull<<40) && *(volatile u64*)GP(o+0x220)!=0 && strcmp(game_mode(),"MAINMENU"); }

void services_init(void){
  extern void svc_core_init(void), svc_hid_init(void), svc_fs_init(void), svc_vi_init(void), svc_pl_init(void), svc_launcher_init(void);
  svc_core_init(); svc_hid_init(); svc_fs_init(); svc_vi_init(); nv_init(); svc_pl_init(); svc_launcher_init();
}

/* AMD test mode (issue #68): the game's program copied next to it as "<anything> AMD test.exe" (Windows) or
   "Metroid Dread AMD test" (Linux: the AMD-test AppImage puts it in the installed game's folder) uses the installed game.
   Windows: it runs the game many times by itself, on copies of the saves and settings (dread_ui/fe_amdtest.inc; its runs
   are this program too, with SWR_AMD_RUN set). Linux: it uses the game's own files, skips the Play screen, runs the next
   test of k_amd_tests, and at exit (crash and errors included) starts itself again with --amd-report, which packs the
   logs, shows the zip and opens the issue page */
int g_amd_test;
#ifdef _WIN32
const char* g_amd_test_renderer = "opengl";
#else
const char* g_amd_test_renderer = "vulkan_native";   /* this launch's renderer (k_amd_tests) */
/* one test per launch, in this order, then from the start again (amd_test_next.txt has the next one's number). 0.8.0's two
   OpenGL precautions were on in #12's crash and didn't help, and AMD's driver has no setting for its own compile threads: those
   tests are gone. Now: which shaders does it stop at (gpu_gl.c fu_before), is it the driver's optimizer (sh_no_opt),
   which render pass is it (ps_pass), does it need our less usual features */
static const struct { const char* renderer; const char* what; const char* env; } k_amd_tests[]={
  {"opengl","OpenGL, every new pair of shaders finished at its first draw","SWR_GL_FIRST_SYNC=1"},
  {"opengl","OpenGL with shaders the driver doesn't optimize","SWR_GL_NO_OPT=1"},
  {"opengl","OpenGL one render pass at a time (slow)","SWR_GL_PASS_SYNC=1 SWR_GL_FIRST_SYNC=1"},
  {"opengl","OpenGL with its less usual features off","SWR_NO_GLQ=1 SWR_NO_SEP=1 SWR_NO_UBO_RING=1 SWR_NO_MULTIBIND=1 SWR_NO_TEXVIEW=1 SWR_NO_RT_PREFILTER=1"},
  {"vulkan_native","Native Vulkan",""},
};
#define N_AMD_TESTS ((int)(sizeof k_amd_tests/sizeof *k_amd_tests))
#endif
void amd_test_report(void){
#if !defined(_WIN32) && defined(SWR_HAVE_FRONTEND)
  /* may run in the crash handler: only fork, setsid, open, dup2 and exec until the new program runs */
  static int done; if(!g_amd_test || done++) return;
  static char self[1024]; ssize_t n=readlink("/proc/self/exe",self,sizeof self-1); if(n<=0) return; self[n]=0;
  pid_t pid=fork();
  if(pid==0){ setsid(); int fd=open("/dev/null",O_RDWR); if(fd>=0){ dup2(fd,0); dup2(fd,1); dup2(fd,2); }
    execl(self,self,"--amd-report",(char*)NULL); _exit(127); }
#endif
}
/* ---- start again after a crash or a lost GPU device, when the player wants it (never by itself): this program anew, straight
   into the file that was played, from its last save. It gets RECOMP_START_AGAIN=<g_crash_offer>:<file>, a name the Play screen's
   start keeps (it drops SWR_*) */
int g_crash_offer;               /* set where it makes sense: 1 crash_report, 2 snxvk's vk_device_lost */
int g_crash_restart_wanted;      /* the player's answer */
static volatile int g_played=-2; /* the file played, as g_again_slot: a crashed game's memory isn't read for it */
static u64 crc64_name(const char* s){ u64 h=~0ull; for(;*s;s++){ h^=(u8)*s; for(int i=0;i<8;i++) h= h&1? (h>>1)^0xC96C5795D7870F42ull : h>>1; } return h; }   /* the game's name hash */
static void played_poll(void){   /* once a second: the current profile's name hash at the game object's +0x7F0+32 (as the continue patch in code_154.c) */
  static u64 names[3]; if(!names[0]) for(int i=0;i<3;i++){ char n[16]; snprintf(n,sizeof n,"profile%d",i); names[i]=crc64_name(n); }
  int v=-2; if(swr_in_scenario()){ v=-1; u64 h=gr64(gr64(gr64(0x9CBF088ull))+0x7F0+32); for(int i=0;i<3;i++) if(h==names[i]) v=i;
    static u64 was; if(h!=was){ was=h; if(v<0) LOG("restart: the file being played is not known (%016llx)\n",(unsigned long long)h); } }
  g_played=v; }
/* 1 = the crash's message offers it, *text = the sentence about it. Never in test runs (already_running's list), whose
   SWR_TEST_CRASH_ANSWER=report|again|close answers without a message, and =ask shows it all the same */
static int crash_ask(void){ const char* e=getenv("SWR_TEST_CRASH_ANSWER"); return e && !strcmp(e,"ask"); }
int crash_test_answer(void){ const char* e=getenv("SWR_TEST_CRASH_ANSWER"); return !e || crash_ask()? 0 : !strcmp(e,"report")? 1 : !strcmp(e,"again")? 2 : 3; }
int crash_quiet(void){ return !crash_ask() && (g_amd_test || getenv("SWR_TEST_SCRIPT") || getenv("SWR_NO_FATAL_BOX")); }   /* test runs and the AMD test: no message, the game closes by itself (the .log has it) */
int crash_offer(const char** text){
  static const char* const T[]={"SWR_TEST_SCRIPT","SWR_TEST_EXIT_FRAME","SWR_TEST_LAUNCHER","SWR_FE_TEST","SWR_NO_FATAL_BOX","SWR_AMD_REPORT_QUIET",NULL};
  if(!g_crash_offer || g_amd_test) return 0;
  if(!crash_test_answer() && !crash_ask()) for(int i=0;T[i];i++) if(getenv(T[i])) return 0;
  *text= g_played!=-2? "Start again: the game starts again from your last save." : "Start again: the game starts again.";
  return 1; }
static void again_env(void){ char v[32]; snprintf(v,sizeof v,"%d:%d",g_crash_offer,(int)g_played);
#ifdef _WIN32
  SetEnvironmentVariableA("RECOMP_START_AGAIN",v); { char b[64]; snprintf(b,sizeof b,"RECOMP_START_AGAIN=%s",v); _putenv(b); } }
#else
  setenv("RECOMP_START_AGAIN",v,1); }
#endif
void crash_start_again(void){ extern int start_self(const char*); again_env(); start_self(NULL); }
/* a crash or fatal error the player chose to report (win_fatal_box's Yes): this program again with --crash-report, which
   packs the logs, shows the zip and opens a new issue on this build's GitHub repository (dread_ui/fe_mods.cpp) */
void crash_report_launch(void){
#if defined(_WIN32) && defined(SWR_HAVE_FRONTEND)
  extern int g_crash_report_wanted, start_self(const char*); static int done; if(!g_crash_report_wanted || g_amd_test || done++) return;
  const char* s; if(crash_offer(&s)) again_env();   /* the reporter offers the start then: both at once would put the game over the browser */
  start_self("--crash-report");
#endif
}
#ifndef _WIN32
static void amd_env(const char* k, const char* v){ setenv(k,v,1); }
#endif

static char g_renamed_from[256];   /* split_path: this program's own name when it uses the game's files */
static void split_path(const char* argv0){
  char p[1024]; strncpy(p,argv0?argv0:"",1023); p[1023]=0;
  char* s1=strrchr(p,'/'), *s2=strrchr(p,'\\'), *s=s1>s2? s1 : s2;
  const char* base= s? s+1 : p;
  strncpy(g_exename,base,255); char* dot=strrchr(g_exename,'.'); if(dot && (!strcmp(dot,".exe")||!strcmp(dot,".EXE"))) *dot=0;
#if defined(SWR_HAVE_FRONTEND)
  { /* letters and digits only, lowercase: "AMD test", "AMD-test" and GitHub's "AMD.test" all read "amdtest" */
    char low[256]; size_t k=0; for(size_t i=0;g_exename[i] && k<255;i++) if(isalnum((unsigned char)g_exename[i])) low[k++]=(char)tolower((unsigned char)g_exename[i]); low[k]=0;
    if(strstr(low,"amdtest")){ g_amd_test=1; strcpy(g_exename,"Metroid Dread"); } }
#endif
  if(s){ s[1]=0; strncpy(g_exedir,p,1023); } else g_exedir[0]=0;
#if defined(SWR_HAVE_FRONTEND)
  /* a renamed copy next to the game ("Metroid-Dread-dynvi-test.exe", a test build): with no data folder of its own and the
     game set up there, it uses the game's ini, saves and game code. Before, it set up a second copy with no saves (#68) */
  if(!g_amd_test && strcmp(g_exename,"Metroid Dread")){
    char own[1400], game[1400];
    snprintf(own,sizeof own,"%s%s_data",g_exedir,g_exename);
#ifdef _WIN32
    snprintf(game,sizeof game,"%sMetroid Dread_data\\setup.ok",g_exedir);
    int has_own= GetFileAttributesA(own)!=INVALID_FILE_ATTRIBUTES, has_game= GetFileAttributesA(game)!=INVALID_FILE_ATTRIBUTES;
#else
    snprintf(game,sizeof game,"%sMetroid Dread_data/setup.ok",g_exedir);
    int has_own= access(own,F_OK)==0, has_game= access(game,F_OK)==0;
#endif
    if(!has_own && has_game){ strncpy(g_renamed_from,g_exename,255); strcpy(g_exename,"Metroid Dread"); } }
#endif
}

#ifdef _WIN32
/* A second start (one copy per install, below) used to end without a word: it says so, then the running copy's window comes
   to the front (the window of a program in this folder: another install's is left alone). Test runs just end */
static BOOL CALLBACK other_copy_window(HWND w, LPARAM out){
  char c[64]; if(!GetClassNameA(w,c,sizeof c) || strcmp(c,"MetroidDreadWnd") || !IsWindowVisible(w)) return TRUE;   /* backend_win32.c's class */
  wchar_t a[1024]={0}, b[1024]={0}; DWORD n=1024, pid=0; GetWindowThreadProcessId(w,&pid);
  HANDLE p=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid); if(!p) return TRUE;
  int ok= QueryFullProcessImageNameW(p,0,a,&n) && GetModuleFileNameW(NULL,b,1023); CloseHandle(p);
  wchar_t *x=wcsrchr(a,L'\\'), *y=wcsrchr(b,L'\\'); if(!ok || !x || !y) return TRUE;
  *x=*y=0; if(_wcsicmp(a,b)) return TRUE;
  *(HWND*)out=w; return FALSE; }
static void already_running(void){
  static const char* const TESTS[]={"SWR_TEST_SCRIPT","SWR_TEST_EXIT_FRAME","SWR_TEST_LAUNCHER","SWR_FE_TEST","SWR_NO_FATAL_BOX",NULL};
  for(int i=0;TESTS[i];i++) if(getenv(TESTS[i])) return;
  if(getenv("SWR_AMD_REPORT_QUIET")) return;
  char m[300]; snprintf(m,sizeof m,"%s is already running.",g_exename); MessageBoxA(NULL,m,g_exename,MB_OK|MB_ICONINFORMATION|MB_SETFOREGROUND);
  HWND w=NULL; EnumWindows(other_copy_window,(LPARAM)&w);
  if(w){ if(IsIconic(w)) ShowWindowAsync(w,SW_RESTORE); SetForegroundWindow(w); } }
#endif

/* The controls are read every ~4 ms at every cap, the default 60 FPS included (the console reads its pads at ~200 Hz):
   read 60 times a second, a press reached the game up to 16 ms later. SWR_INPUT_60HZ=1 = 60 reads a second (tests).
   A press shorter than a frame (a quick mouse click or key tap lasts one read) could then start and end between two of
   the game's frames: at caps up to 60 it stays down for 1/60 s, as long as one read lasted before */
static int input_60hz(void){ static int on=-1; if(on<0) on=getenv("SWR_INPUT_60HZ")!=NULL; return on; }
static void input_read(void){
  static u64 prev, t[16]; video_poll();
  u64 b=g_pad.buttons, now=plat_ns(); int keep= !input_60hz() && g_opt_fps>0 && g_opt_fps<=60;
  for(int i=0;i<16;i++){ u64 m=1ull<<i;
    if(b&m){ if(!(prev&m)) t[i]=now; } else if(keep && t[i] && now-t[i]<16666667ull) g_pad.buttons|=m; }
  prev=b; hid_update(); }

int swr_main(int argc, char** argv){
  split_path(argv[0]);
#if defined(_WIN32) && defined(SWR_HAVE_FRONTEND)
  for(int i=1;i<argc;i++) if(!strcmp(argv[i],"--crash-report")){ extern int fe_crash_report(const char*, const char*);
    { int rc=paths_init(argc,argv); if(rc) _exit(rc<0? 0 : rc); }   /* the crashed run's folders: paths_init set them in the environment it inherited */
    cli_parse(argc,argv);   /* its settings for this launch, for a start after the report */
    fe_crash_report(g_exedir,g_exename); _exit(0); }
#endif
  { const char* a=getenv("RECOMP_START_AGAIN");   /* crash_start_again; for this copy only */
    if(a){ g_again=atoi(a); const char* c=strchr(a,':'); if(c) g_again_slot=atoi(c+1); if(g_again<1 || g_again>2) g_again=0;
#ifdef _WIN32
      _putenv("RECOMP_START_AGAIN="); SetEnvironmentVariableA("RECOMP_START_AGAIN",NULL);
#else
      unsetenv("RECOMP_START_AGAIN");
#endif
    } }
  { int rc=cli_parse(argc,argv); if(rc) _exit(rc<0? 0 : rc); }
  { int rc=paths_init(argc,argv); if(rc) _exit(rc<0? 0 : rc); }   /* --paths prints them and exits */
#if defined(SWR_HAVE_FRONTEND)
  if(g_amd_test){
#ifdef _WIN32
    char ok[1300]; snprintf(ok,sizeof ok,"%sMetroid Dread_data\\setup.ok",g_exedir);
    if(GetFileAttributesA(ok)==INVALID_FILE_ATTRIBUTES){
      MessageBoxA(NULL,"Put this file in your Metroid Dread folder, next to Metroid Dread.exe, and run it from there.\n\n"
                  "(The game must have been set up once with Metroid Dread.exe.)","Metroid Dread - AMD test",MB_OK|MB_ICONINFORMATION);
      _exit(0); }
    if(getenv("SWR_AMD_RUN")){ const char* m=getenv("SWR_AMD_TEST_MODE"); LOG("%s\n",m? m : "AMD test"); }   /* one of the test's runs */
#else
    for(int i=1;i<argc;i++) if(!strcmp(argv[i],"--amd-report")){ extern int fe_amd_report(const char*); fe_amd_report(g_exedir); _exit(0); }
    char ok[1300]; snprintf(ok,sizeof ok,"%sMetroid Dread_data/setup.ok",g_exedir);
    if(access(ok,F_OK)!=0){
      plat_message("Set up Metroid Dread once with its AppImage, then start this test again.",0,1);
      _exit(0); }
    { /* which test this launch runs; a file an older test build left ("opengl") counts as the first */
      char st[1300]; snprintf(st,sizeof st,"%samd_test_next.txt",g_exedir);
      int t=1; FILE* f=fopen(st,"r"); if(f){ char b[32]={0}; if(fgets(b,sizeof b,f)) t=atoi(b); fclose(f); }
      { const char* e=getenv("SWR_AMD_TEST_RUN"); if(e) t=atoi(e); }   /* tests of this mode */
      if(t<1 || t>N_AMD_TESTS) t=1;
      f=fopen(st,"w"); if(f){ fprintf(f,"%d\n",t%N_AMD_TESTS+1); fclose(f); }
      g_amd_test_renderer=k_amd_tests[t-1].renderer;
      char ev[400]; snprintf(ev,sizeof ev,"%s",k_amd_tests[t-1].env);
      for(char* k=strtok(ev," ");k;k=strtok(NULL," ")){ char* v=strchr(k,'='); if(v){ *v=0; amd_env(k,v+1); } }
      char mode[200]; snprintf(mode,sizeof mode,"test %d of %d: %s",t,N_AMD_TESTS,k_amd_tests[t-1].what);
      amd_env("SWR_AMD_TEST_MODE",mode);   /* the report process says which */
      LOG("AMD test build: %s%s%s\n",mode,k_amd_tests[t-1].env[0]? ": " : "",k_amd_tests[t-1].env); }
#endif
  }
#endif
  if(g_renamed_from[0]) LOG("files: this program (%s) uses Metroid Dread's settings, saves and game code\n",g_renamed_from);
  char ini[1400];
  path_in(ini,sizeof ini,SP_SETTINGS,g_exedir,"%s.ini",g_exename);
  int setup=0; for(int i=1;i<argc;i++) if(!strcmp(argv[i],"--setup")) setup=1;   /* set up without a window (dread_ui/fe.cpp fe_setup_cli) */
  { /* one copy per install: two would share the saves (a double click on a Linux desktop icon starts two). An update's
       restart overlaps the old process for a moment, so the lock is tried for 3 s; after a crash 15 s, as a program whose
        GPU is stuck can take long to end. The system frees it at exit, crash included */
    int got=0, tries= g_again? 150 : 30;
#ifdef _WIN32
    char name[300]="Local\\SwitchRecompGame"; u32 hash=2166136261u; for(const char* c=path_dir(SP_RUNTIME);*c;c++) hash=(hash^(u8)*c)*16777619u; snprintf(name+strlen(name),32,"%08x",hash);
    for(int k=0;k<tries && !got;k++){ HANDLE h=CreateMutexA(NULL,TRUE,name); if(h && GetLastError()!=ERROR_ALREADY_EXISTS) got=1; else { if(h) CloseHandle(h); plat_sleep_ns(100000000); } }
#else
    char lk[1300]; path_in(lk,sizeof lk,SP_RUNTIME,g_exedir,"%s.lock",g_exename); int fd=open(lk,O_CREAT|O_RDWR|O_CLOEXEC,0644);
    for(int k=0;k<tries && !got && fd>=0;k++){ if(!flock(fd,LOCK_EX|LOCK_NB)) got=1; else plat_sleep_ns(100000000); }
    if(fd<0) got=1;
#endif
    if(!got && setup){ printf("%s is already running. Close it, then try again.\n",g_exename); fflush(NULL); _exit(1); }
    if(!got){ fprintf(stderr,"%s is already running.\n",g_exename);   /* no log: it would replace the running copy's */
#ifdef _WIN32
      already_running();
#endif
      _exit(0); } }
#if defined(_WIN32) && defined(SWR_HAVE_FRONTEND)
  /* the AMD test itself: it holds the game's lock above while its runs go (they have folders, and so locks, of their own),
     and writes no log, which would replace the player's */
  if(g_amd_test && !getenv("SWR_AMD_RUN")){ extern int fe_amd_selftest(const char*, const char*); _exit(fe_amd_selftest(g_exedir,g_exename)); }
#endif
  if(!setup) paths_log();   /* the log's first lines: where each kind of file is, and why */
  pm_init(&g_setq_lock); g_setq_init=1;
#if defined(SWR_HAVE_FRONTEND)
  if(setup){ extern int fe_setup_cli(int argc, char** argv, const char* exedir, const char* exename);
    int rc=fe_setup_cli(argc,argv,g_exedir,g_exename); log_flush(); fflush(NULL);
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(),(UINT)rc);
#else
    _exit(rc);
#endif
  }
  { /* Play screen / first-run setup in the game window (dread_ui/fe.cpp; on Linux its own window); returns 0 = start the game, 1 = quit */
    extern int backend_frontend(int argc, char** argv, const char* exedir, const char* exename);
#ifdef _WIN32
    if(backend_frontend(argc,argv,g_exedir,g_exename)){ log_flush(); fflush(NULL); TerminateProcess(GetCurrentProcess(),0); } }
#else
    if(backend_frontend(argc,argv,g_exedir,g_exename)){ log_flush(); fflush(NULL); _exit(0); } }
#endif
#endif
  ini_open(ini);
  { /* the [Launcher] choices the game reads as switches, as the Play screen (fe.cpp) sets them: also when the game starts
       without the Play screen (Linux, a shortcut or script straight to the game), so loading screens and cutscenes run at
       the frame rate however it was started. A switch already in the environment (tests, a launch script) is left as it is */
    static const char* const L[][3]={{"wait_for_shaders","SWR_SYNC_SHADERS","1"},{"loading_60fps","SWR_LOADING_60","1"},{"cutscenes_60fps","SWR_CUTSCENES_60FPS","1"}};
    if((!getenv("SWR_TEST_SCRIPT") && !getenv("SWR_TEST_EXIT_FRAME")) || getenv("SWR_TEST_LAUNCHER"))   /* SWR_TEST_LAUNCHER=1: tests that start like a player */
      for(int i=0;i<3;i++) if(!getenv(L[i][1]) && atoi(ini_get(L[i][0],L[i][2]))) env_switch(L[i][1],1); }
  /* settings from the command line were applied with the saved ones (ini_open, cli_apply); the rest are test options */
  for(int i=1;i<argc;i++){ if(!strcmp(argv[i],"-v")) g_verbose=2; else if(!strncmp(argv[i],"--",2) && strchr(argv[i],'=')){ char k[256]; const char* opt=argv[i]+2; const char* e=strchr(opt,'='); size_t key_len=(size_t)(e-opt); if(key_len>=sizeof k) continue; memcpy(k,opt,key_len); k[key_len]=0; const char* value=e+1; if(!cli_flag(ini_norm(k)) && !path_flag(argv[i])) backend_ini(k,value); } else if(!strcmp(argv[i],"--continue")) g_opt_continue=1; }
  if(g_again && g_again_slot>=-1) g_opt_continue=1;
  for(int i=0;i<g_cli_n;i++) LOG("settings: %s=%s for this launch (saved: %s)\n",g_cli_k[i],g_cli_v[i],ini_saved(g_cli_k[i],"default"));
#ifdef _WIN32
  { /* AMD graphics: Native Vulkan, unless the player chose OpenGL or Vulkan output anyway (the Play screen and the menu
       write amd_opengl=1 with that choice). Test runs keep their renderer unless they start like a player */
    extern int g_snxvk_want; extern int backend_gpu_amd(void);
    int test= (getenv("SWR_TEST_SCRIPT") || getenv("SWR_TEST_EXIT_FRAME")) && !getenv("SWR_TEST_LAUNCHER");
    if(!g_amd_test && !test && !g_snxvk_want && !cli_get("renderer") && !getenv("SWR_AMD_OPENGL") && strcmp(ini_get("amd_opengl","0"),"1") && backend_gpu_amd()){
      backend_ini("renderer","vulkan_native");
      LOG("renderer: AMD graphics card: Native Vulkan (OpenGL crashes in AMD's driver on many PCs; choosing OpenGL on the Play screen uses it anyway)\n"); } }
#endif
  path_in(g_hints_path,sizeof g_hints_path,SP_CACHE,g_exedir,"%s.hints",g_exename);   /* g_datadir: paths_init */
  pm_init(&g_hint_lock); pm_init(&g_flock); pm_init(&g_ff_m);
  plat_install_crash_handler(); watchdog_start();
  g_t0=plat_ns(); g_t0_ticks=plat_ticks_raw();
  g_present_pacing_candidate=!getenv("SWR_NO_PRESENT_PACING")&&(getenv("SWR_PRESENT_PACING")!=NULL||!strcmp(g_exename,"Metroid Dread"));
  if(g_again) LOG("restart: started again after %s\n",g_again==2? "a lost GPU device" : "a crash");
  LOG("%s (recompiled; SwitchRecomp runtime by MZ Labs)\n",g_exename); LOG("settings: startup fps_limit=%d, forced_vsync=%d\n",g_opt_fps,g_opt_vsync);
  if(load_code()) fatal("Could not load the game's recompiled code.");
  if(g_mod->abi!=1) fatal("The recompiled code is from another SwitchRecomp version.");
  g_title_id=g_mod->title_id;
  mem_init(); kernel_init(); build_dispatch(); hook_init();
  if(g_mod->init) g_mod->init(&g_rtapi);
  { extern void plugins_load(void); plugins_load(); }   /* plugin/plugin.c: code mods (<data>/mods/<mod>/plugin), before the game runs */
  load_hints();
  if(loader_load()) fatal("Could not load the game executables from %sexefs/",g_datadir);
  { extern void cheats_init(void); cheats_init(); }   /* cheats.c: <game>_data/cheats/*.txt */
  { extern void amiibo_init(void); amiibo_init(); }   /* amiibo.c: <game>_data/amiibo/*.bin */
  { extern void companion_init(void); companion_init(); }   /* companion.c: <game>_data/companion/ */
  { /* npdm SystemResourceSize; newer SDKs only init their VM allocator when > 0 */
    extern u64 g_sysres_size; char q[1200]; snprintf(q,sizeof q,"%sexefs/main.npdm",g_datadir); FILE* f=fopen(q,"rb");
    if(f){ u8 h[0x20]; if(fread(h,1,0x20,f)==0x20 && !memcmp(h,"META",4)){ u32 v; memcpy(&v,h+0x14,4); g_sysres_size=v; } fclose(f); }
    LOG("npdm: system resource %.1f MB\n",g_sysres_size/1048576.0); }
  services_init(); romfs_init(); { extern void practice_init(void); practice_init(); } continue_setup(); gpu_init(); { extern void snxvk_gpu_init(void); snxvk_gpu_init(); }
  video_init(g_mod->title? g_mod->title : g_exename);
  { extern void plat_prof_start(int); if(g_opt_prof){ plat_prof_start(0); LOG("profile: active (profile.txt every 10 s)\n"); } }
  { extern void dread_aspect_window(void); dread_aspect_window(); }   /* loader.c: aspect=window, needs the window's size */
  kernel_run_main(g_mod->mods[0].base+g_mod->mods[0].text_off,g_mod->main_stack?g_mod->main_stack:0x100000,(int)g_mod->main_prio,(int)g_mod->main_core);
  plat_thread_diag_start();
  /* 60Hz frontend loop */
  u64 next=plat_ns(); int tick=0;
  while(!g_quit){
    input_read(); vsync_tick_vt(); frametimer_poll(); ff_poll(); { extern void photo_tick(void); photo_tick(); } settings_test_hook(); rando_test_hook(); settings_drain(); continue_poll();
    if(tick%60==0){ ini_poll(); if(!g_fatal_up) played_poll(); }
    { extern void kernel_heal_mutexes(void); kernel_heal_mutexes(); }
    /* bail out of the slow clock if nothing was presented for 3s */
    { static int lf=-1, still; if(g_vt_on){ if(g_frames!=lf){ lf=g_frames; still=0; } else if(++still==180){ vt_set(0); WARN("smooth recording: the game stopped presenting images; back to the normal clock (recording continues)\n"); } } else { lf=-1; still=0; } }
    frontend_frame();
    { extern void plugins_frame(void); plugins_frame(); }
    if(++tick%300==0) hints_write();
    game_fxaa_sync();
    { extern void snxvk_tick(int); snxvk_tick(tick); }   /* native Vulkan: saves its pipeline cache every 5 s */
    /* dump thread states to threads.txt every 15s, useful when something hangs */
    if(tick%900==0){ extern char* kernel_dump_threads_mem(const char*,size_t*); char p[1200], hd[64]; path_in(p,sizeof p,SP_LOGS,g_exedir,"threads.txt");
      snprintf(hd,sizeof hd,"second %d, frames %d\n",tick/60,g_frames); size_t n=0; char* d=kernel_dump_threads_mem(hd,&n);
      if(d){ plat_awrite(p,d,n,0); free(d); } }   /* written by the log's thread: a slow disk must not hold up the controls read here */
    /* auto diag only with diag=1, F5 always works */
    { extern int g_opt_diag; if(g_opt_diag && (tick==60*20 || tick==60*40)){ extern void gpu_gl_dump_rts(void); gpu_gl_dump_rts(); } }
    { static int at=-2; if(at==-2){ const char* e=getenv("SWR_DUMP_RTS_AT_FRAME"); at= e? atoi(e) : -1; }   /* test only: dump render targets once at this guest frame */
      if(at>0 && g_frames>=at){ at=-1; extern void gpu_gl_dump_rts(void); gpu_gl_dump_rts(); } }
    { static int last_frames=-1, still=0, dumps=0; if(g_frames!=last_frames){ last_frames=g_frames; still=0; }
      else if(++still==60*15 && dumps<4 && !g_fatal_up){ dumps++; still=0; extern void kernel_dump_threads(void);
        LOG("warning: %d s without a new image (frames=%d, GPU submits=%llu)\n",15,g_frames,(unsigned long long)g_gpu_submits); kernel_dump_threads(); } }
    next+=16666667ull; u64 now=plat_ns();
    /* The controls are also read every ~4 ms in between (input_read): read at 60 Hz only, a 240 FPS game saw the same
       input for four frames (GitHub #20) */
#if defined(__linux__) && !defined(__ANDROID__)
    if(!input_60hz()) while(next>now+4500000ull){ backend_present_wait(4000000); input_read(); now=plat_ns(); }
    if(next>now) backend_present_wait((i64)(next-now)); else if(now-next>100000000ull) next=now;
#else
    if(!input_60hz()) while(next>now+4500000ull){ plat_sleep_ns(4000000); input_read(); now=plat_ns(); }
    if(next>now) plat_sleep_ns((i64)(next-now)); else if(now-next>100000000ull) next=now;
#endif
  }
  settings_save_now();   /* ini_poll writes once a second: a change just before quitting */
  { extern void plugins_exit(void); plugins_exit(); }   /* plugin/plugin.c: on_exit callbacks */
  { extern void rumble_stop_all(void); rumble_stop_all(); }   /* the pad keeps its last rumble otherwise (#93) */
  { extern void rumble_ren_stop(void); rumble_ren_stop(); }   /* rumble_ren.c: a DualSense's triggers, speaker and motors let go */
  { extern void save_backup_finish(void); save_backup_finish(); }   /* save_guard.inc: a last save backup if the saves changed */
  save_hints(); { extern void gpu_gl_rec_finish(void); gpu_gl_rec_finish(); } { extern void snxvk_exit(void); snxvk_exit(); } LOG("Exit.\n"); log_flush(); fflush(NULL);
  amd_test_report();
  { extern void game_restart_on_exit(void); game_restart_on_exit(); }   /* the in-game menu's Randovania RESTART */
  { extern void launcher_on_exit(void); launcher_on_exit(); }
#if defined(_WIN32)
  TerminateProcess(GetCurrentProcess(),0);   /* don't join the guest threads */
#endif
  _exit(0);
}

#if !defined(_WIN32)
#include <dlfcn.h>

int dladdr_name(void* pc, char* out, int n){ Dl_info i; if(dladdr(pc,&i) && i.dli_sname){ snprintf(out,n,"%s+%lx",i.dli_sname,(unsigned long)((u8*)pc-(u8*)i.dli_saddr)); return 1; } return 0; }
#endif

/* ============================================================ audio renderer */
/* RequestUpdate status and 240-sample PCM output for each renderer frame. */

/* RequestUpdate layout as in yuzu's InfoUpdater.
   header (in and out): revision, behaviour, memory_pools, voices, voice_resources, effects, mixes, sinks,
   performance, splitter, render_info, pad[4], total. */
int audren_update(SvcObj* o, IpcCtx* c){
  u64 ia,is,oa,os; buf_in(c,0,&ia,&is); buf_out(c,0,&oa,&os);
  if(!ia || !oa || is<0x40) return 0;
  u8* in=GP(ia); u8* out=GP(oa);
  u32 ih[16]; memcpy(ih,in,64);
  u64 required=64;
  for(int k=1;k<=10;k++)required+=(u64)ih[k];
  if(required>is || ih[3]%0x170 || ih[4]%0x70 || ih[2]%0x20 || ih[7]%0x140){
    WARN("audren: malformed update layout\n");return RC(153,4);
  }
  u32 rev=ih[0]; int revn=(int)((rev>>24)&0xFF)-'0'; if(revn<0) revn=0;
  u32 behav=ih[1], mp=ih[2], vo=ih[3], vr=ih[4], ef=ih[5];
  u32 npools=mp/0x20, nvoices=vo/0x170, neff=ef/0xC0, nsinks=ih[7]/0x140;
  u8* p=in+0x40+behav;
  u8* pools_in=p; p+=mp; p+=vr; u8* voices_in=p; p+=vo; u8* eff_in=p;
  int eff_v2 = revn>=9;
  u32 o_mp=npools*0x10, o_vo=nvoices*0x10, o_ef=neff*(eff_v2? 0x90 : 0x10), o_sk=nsinks*0x20, o_pf=0x10, o_bh=0xB0, o_ri= revn>=5? 0x10 : 0;
  u32 oh[16]; memset(oh,0,sizeof oh);
  oh[0]=rev; oh[1]=o_bh; oh[2]=o_mp; oh[3]=o_vo; oh[4]=0; oh[5]=o_ef; oh[6]=0; oh[7]=o_sk; oh[8]=o_pf; oh[9]=0; oh[10]=o_ri;
  oh[15]=0x40+o_mp+o_vo+o_ef+o_sk+o_pf+o_bh+o_ri;
  if(oh[15]>os){ WARN("audren: output buffer too small (%u > %llu)\n",oh[15],(unsigned long long)os); return RC(153,4); }
  static int said; if(!said){ said=1; LOG("audren: REV%d, %u pools, %u voices, %u effects, %u sinks\n",revn,npools,nvoices,neff,nsinks); }
  memset(out,0,oh[15]); memcpy(out,oh,64);
  u8* q=out+0x40;
  /* pools: RequestAttach(4)->Attached(5), RequestDetach(2)->Detached(3) */
  for(u32 i=0;i<npools;i++){ u32 st; memcpy(&st,pools_in+i*0x20+0x10,4);
    u32 ns= st==4? 5 : st==2? 3 : st; memcpy(q+i*0x10,&ns,4); }
  q+=o_mp;
  extern void audio_render(SvcObj*,const u32*,const u8*,u64,const u8*,u32,u8*);
  audio_render(o,ih,in,is,voices_in,nvoices,q);
  q+=o_vo;
  /* effects: Enabled(3) / Disabled(4) */
  for(u32 i=0;i<neff;i++){ u8 en=eff_in[i*0xC0+2]; q[i*(eff_v2?0x90:0x10)]= en? 3 : 4; }
  q+=o_ef; q+=o_sk; q+=o_pf; q+=o_bh;
  if(o_ri){ u64 frames=o->u[5]++; memcpy(q,&frames,8); }
  return 0;
}

/* pl:u shared fonts. We don't ship Nintendo's: use GAME_data/fonts/<Name>.bfttf|.ttf if there,
   else a system ttf (Arial, Segoe UI, DejaVu) wrapped in BFTTF. */
static const char* g_font_names[6]={"FontStandard","FontChineseSimplified","FontExtendedChineseSimplified","FontChineseTraditional","FontKorean","FontNintendoExtended"};
static u32 g_font_off[6], g_font_size[6]; static int g_fonts_ready;

static u8* read_file_all(const char* path, u64* size){
  FILE* f=fopen(path,"rb"); if(!f) return NULL; fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
  if(n<=0){ fclose(f); return NULL; } u8* d=malloc((size_t)n+4); memset(d+n,0,4); if(fread(d,1,(size_t)n,f)!=(size_t)n){ fclose(f); free(d); return NULL; } fclose(f); *size=(u64)n; return d; }

static u32 bswap32_(u32 v){ return (v>>24)|((v>>8)&0xFF00)|((v<<8)&0xFF0000)|(v<<24); }

static u8* font_fallback(u64* size){
  const char* cands[8]; int n=0; char w1[512], w2[512], w3[512];
#if defined(_WIN32)
  const char* wd=getenv("WINDIR"); if(!wd) wd="C:\\Windows";
  snprintf(w1,sizeof w1,"%s\\Fonts\\arial.ttf",wd); snprintf(w2,sizeof w2,"%s\\Fonts\\segoeui.ttf",wd); snprintf(w3,sizeof w3,"%s\\Fonts\\tahoma.ttf",wd);
  cands[n++]=w1; cands[n++]=w2; cands[n++]=w3;
#else
  (void)w1; (void)w2; (void)w3;
  cands[n++]="/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"; cands[n++]="/usr/share/fonts/TTF/DejaVuSans.ttf"; cands[n++]="/usr/share/fonts/truetype/freefont/FreeSans.ttf";
#endif
  for(int i=0;i<n;i++){ u8* d=read_file_all(cands[i],size); if(d){ LOG("pl: system font -> %s\n",cands[i]); return d; } }
  return NULL; }

static void fonts_fill(u8* shm, u64 cap){
  if(g_fonts_ready) return; g_fonts_ready=1;
  const u32 RESULT=0x7f9a0218u, MAGIC=0x36f81a1eu; u32 key=bswap32_(RESULT^MAGIC);
  u64 off=0; u8* fb=NULL; u64 fbs=0; u32 fb_off=0, fb_size=0;
  for(int i=0;i<6;i++){
    char p[1200]; u64 sz=0; u8* d=NULL; int is_bfttf=0;
    snprintf(p,sizeof p,"%sfonts/%s.bfttf",g_datadir,g_font_names[i]); d=read_file_all(p,&sz); if(d) is_bfttf=1;
    if(!d){ snprintf(p,sizeof p,"%sfonts/%s.ttf",g_datadir,g_font_names[i]); d=read_file_all(p,&sz); }
    if(!d){ /* one fallback font for every slot */
      if(fb_size){ g_font_off[i]=fb_off; g_font_size[i]=fb_size; continue; }
      if(!fb) fb=font_fallback(&fbs); if(!fb){ WARN("pl: no TTF font found; system text will not be shown\n"); return; }
      d=fb; sz=fbs; }
    else LOG("pl: %s <- %s\n",g_font_names[i],p);
    u64 words=(sz+3)/4;
    if(off+8+words*4>cap){ WARN("pl: font %s does not fit\n",g_font_names[i]); if(d!=fb) free(d); continue; }
    u32 h0=bswap32_(MAGIC), h1=bswap32_((u32)(words*4))^key; memcpy(shm+off,&h0,4); memcpy(shm+off+4,&h1,4);
    if(is_bfttf){ /* bfttf -> decrypt, shmem holds plain ttf */
      u32 w0, w1; memcpy(&w0,d,4); memcpy(&w1,d+4,4); u32 k2=w0^RESULT; u32 tsz=bswap32_(w1^k2); if(tsz>sz-8) tsz=(u32)(sz-8);
      for(u64 k=0;k+8<sz;k+=4){ u32 w; memcpy(&w,d+8+k,4); w=bswap32_(w^k2); memcpy(shm+off+8+k,&w,4); }
      g_font_off[i]=(u32)off+8; g_font_size[i]=tsz; }
    else { memcpy(shm+off+8,d,sz); g_font_off[i]=(u32)off+8; g_font_size[i]=(u32)sz; }
    if(d==fb){ fb_off=g_font_off[i]; fb_size=g_font_size[i]; }
    off=(off+8+words*4+0xF)&~0xFull;
    if(d!=fb) free(d);
  }
  if(fb) free(fb);
}

static int pl_disp(SvcObj* o, IpcCtx* c){
  static KShmem* shm; extern KShmem* kshmem_new(u64,const char*); extern u8* kshmem_ptr(KShmem*);
  if(!shm){ shm=kshmem_new(0x1100000,"font"); kobj_ref(&shm->o); fonts_fill(kshmem_ptr(shm),0x1100000); }
  u32 id=in32(c,0); if(id>5) id=0;
  switch(c->cmd){
    case 0: return 0;                                                       /* RequestLoad */
    case 1: out32(c,1); return 0;                                           /* GetLoadState: loaded */
    case 2: out32(c,g_font_size[id]); return 0;                             /* GetSize */
    case 3: out32(c,g_font_off[id]); return 0;                              /* GetSharedMemoryAddressOffset */
    case 4: out_copy_h(c,h_new(&shm->o)); return 0;
    case 5: case 6: {                                                       /* GetSharedFontInOrderOfPriority */
      u64 a0,s0,a1,s1,a2,s2; buf_out(c,0,&a0,&s0); buf_out(c,1,&a1,&s1); buf_out(c,2,&a2,&s2);
      u32 n=6; for(u32 i=0;i<n;i++){ if(a0 && (i+1)*4<=s0) gw32(a0+i*4,i); if(a1 && (i+1)*4<=s1) gw32(a1+i*4,g_font_off[i]); if(a2 && (i+1)*4<=s2) gw32(a2+i*4,g_font_size[i]); }
      out8(c,1); c->out_size=4; out32(c,n); return 0; }
  }
  return stub_ok(o,c); }

static SvcObj* new_pl(void){ return svcobj_new("pl:u",pl_disp,0); }

void svc_pl_init(void){ svc_register("pl:u",new_pl); svc_register("pl:s",new_pl); }
