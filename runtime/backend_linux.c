/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Linux backend, the counterpart of backend_win32.c: an SDL3 window for both renderers (Wayland preferred, X11
   fallback), with a Vulkan surface for renderer=vulkan_native (HDR's path) or an SDL OpenGL context for renderer=opengl;
   X11 + GLX remains the fallback when SDL video or the SDL OpenGL setup fails. Controllers come from SDL3 (sdl3.c),
   loaded at run time like XInput on Windows.
   F1 menu  F3 screenshot  F4 fps limit  F5 trace  F8 full-res screenshot  F11/Alt+Enter fullscreen  Tab fast forward
   Esc quit. The keyboard follows keyboard_map and the mouse aims freely, as on Windows
   Also what the Xvfb tests run on (screenshots, scripted input). */
#include "rt.h"
#include "pad_remap.h"
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <GL/glx.h>
#include <dlfcn.h>
#include <time.h>
#include <math.h>
#include <ctype.h>
#include "x11_vk.h"

/* Keep the screen on while the game runs (issue #50: Bazzite/KDE dimmed and locked after 30 min of controller play;
   controller input is not user activity for the desktop's idle timer). Windows does this with SetThreadExecutionState
   (plat.c). Here: org.freedesktop.ScreenSaver.Inhibit (KDE, Xfce, LXQt, the portal's backends) and
   org.gnome.SessionManager.Inhibit (GNOME, flags 8 = idle), on a session-bus connection kept open for the whole run
   (an inhibit ends when its connection closes). libdbus is loaded at run time; without it nothing changes.
   SWR_NO_IDLE_INHIBIT=1 = off. */
/* The screen's exact refresh rate for the 60 FPS pacer (main.c pace_period_ns): the active CRTC's mode timing through
   XRandR (loaded at run time; minimal struct layouts of Xrandr.h, a stable ABI). Steam Deck: 59.93 Hz */
typedef struct { unsigned long id; unsigned int width, height; unsigned long dotClock; unsigned int hSyncStart, hSyncEnd, hTotal, hSkew,
  vSyncStart, vSyncEnd, vTotal; char* name; unsigned int nameLength; unsigned long modeFlags; } SwrRRMode;
typedef struct { unsigned long timestamp, configTimestamp; int ncrtc; unsigned long* crtcs; int noutput; unsigned long* outputs;
  int nmode; SwrRRMode* modes; } SwrRRRes;
typedef struct { unsigned long timestamp; int x, y; unsigned int width, height; unsigned long mode; unsigned short rotation; int noutput;
  unsigned long* outputs; unsigned short rotations; int npossible; unsigned long* possible; } SwrRRCrtc;
static void disp_rate(void* dpy_, unsigned long root){
  void* d=dlopen("libXrandr.so.2",RTLD_NOW|RTLD_LOCAL); if(!d) return;
  SwrRRRes* (*gr)(void*,unsigned long)=(SwrRRRes*(*)(void*,unsigned long))dlsym(d,"XRRGetScreenResourcesCurrent");
  SwrRRCrtc* (*gc)(void*,SwrRRRes*,unsigned long)=(SwrRRCrtc*(*)(void*,SwrRRRes*,unsigned long))dlsym(d,"XRRGetCrtcInfo");
  void (*fr)(SwrRRRes*)=(void(*)(SwrRRRes*))dlsym(d,"XRRFreeScreenResources"); void (*fc)(SwrRRCrtc*)=(void(*)(SwrRRCrtc*))dlsym(d,"XRRFreeCrtcInfo");
  if(!gr||!gc||!fr||!fc) return;
  SwrRRRes* r=gr(dpy_,root); if(!r) return;
  double hz=0;
  for(int i=0;i<r->ncrtc && hz==0;i++){ SwrRRCrtc* c=gc(dpy_,r,r->crtcs[i]); if(!c) continue;
    if(c->mode) for(int m=0;m<r->nmode;m++) if(r->modes[m].id==c->mode && r->modes[m].hTotal && r->modes[m].vTotal){
      double v=(double)r->modes[m].vTotal; if(r->modes[m].modeFlags & 0x10) v/=2;   /* RR_Interlace */
      hz=(double)r->modes[m].dotClock/((double)r->modes[m].hTotal*v); break; }
    fc(c); }
  fr(r);
  if(hz>1){ extern volatile double g_disp_hz; g_disp_hz=hz; LOG("display: %.3f Hz\n",hz); } }
static void idle_inhibit(unsigned long xwin){
  if(getenv("SWR_NO_IDLE_INHIBIT")) return;
  void* d=dlopen("libdbus-1.so.3",RTLD_NOW|RTLD_LOCAL); if(!d){ LOG("display: libdbus not found, the desktop may dim the screen during controller play\n"); return; }
  typedef struct { void* a; void* b; unsigned c; void* p; } DErr;   /* DBusError layout (name, message, flags, padding) */
  union { DErr e; char pad[64]; } err; memset(&err,0,sizeof err);
  void  (*ei)(void*)=(void(*)(void*))dlsym(d,"dbus_error_init");
  void* (*bg)(int,void*)=(void*(*)(int,void*))dlsym(d,"dbus_bus_get");
  void* (*mc)(const char*,const char*,const char*,const char*)=(void*(*)(const char*,const char*,const char*,const char*))dlsym(d,"dbus_message_new_method_call");
  int   (*aa)(void*,int,...)=(int(*)(void*,int,...))dlsym(d,"dbus_message_append_args");
  void* (*sr)(void*,void*,int,void*)=(void*(*)(void*,void*,int,void*))dlsym(d,"dbus_connection_send_with_reply_and_block");
  void  (*mu)(void*)=(void(*)(void*))dlsym(d,"dbus_message_unref");
  int   (*es)(void*)=(int(*)(void*))dlsym(d,"dbus_error_is_set");
  void  (*ef)(void*)=(void(*)(void*))dlsym(d,"dbus_error_free");
  void  (*se)(void*,int)=(void(*)(void*,int))dlsym(d,"dbus_connection_set_exit_on_disconnect");
  if(!ei||!bg||!mc||!aa||!sr||!mu||!es||!ef){ LOG("display: libdbus incomplete, no idle inhibit\n"); return; }
  ei(&err); void* conn=bg(0 /*DBUS_BUS_SESSION*/,&err);
  if(!conn || es(&err)){ if(es(&err)) ef(&err); LOG("display: no session bus, no idle inhibit\n"); return; }
  if(se) se(conn,0);   /* a lost session bus must not end the game */
  const char* app="Metroid Dread"; const char* why="Playing"; int ok=0;
  void* m=mc("org.freedesktop.ScreenSaver","/org/freedesktop/ScreenSaver","org.freedesktop.ScreenSaver","Inhibit");
  if(m){ aa(m,'s',&app,'s',&why,0); void* r=sr(conn,m,2000,&err); mu(m);
    if(r){ mu(r); ok|=1; } else if(es(&err)) ef(&err); }
  unsigned xid=(unsigned)xwin, fl=8;
  m=mc("org.gnome.SessionManager","/org/gnome/SessionManager","org.gnome.SessionManager","Inhibit");
  if(m){ aa(m,'s',&app,'u',&xid,'s',&why,'u',&fl,0); void* r=sr(conn,m,2000,&err); mu(m);
    if(r){ mu(r); ok|=2; } else if(es(&err)) ef(&err); }
  LOG("display: screen kept on while playing (%s)\n",ok==3? "screensaver + GNOME" : ok==1? "screensaver" : ok==2? "GNOME" : "no desktop service answered"); }

static Display* dpy; static Window win; static Atom wm_delete, a_state, a_fs; static Cursor g_blank;
static int g_use_sdl; static void* g_sdl_win; static unsigned g_sdl_id; static int g_sdl_rel;   /* SDL window (Wayland/X11) for both renderers; g_sdl_win NULL = X11+GLX fallback */
static void* g_sdl_gl_win2, *g_sdl_gl_ctx, *g_sdl_gl_wctx;   /* SDL OpenGL: main window's context and the shader thread's shared context on its own worker window */
static int g_sdl_gl_major, g_sdl_gl_minor;   /* the SDL OpenGL context version accepted (4.6 down to 4.3 core) */
static volatile int g_sdl_swap_iv, g_sdl_swap_iv_applied=-2;   /* requested swap interval; SDL applies it on the main thread with the context current */
static PMutex g_sdl_pres_m; static PCond g_sdl_pres_cv; static int g_sdl_pres_init;   /* SWR_SDL_MAIN_SWAP=1: the GL thread hands presents over */
static int g_sdl_pres_req, g_sdl_pres_done;   /* present sequence handed to the SDL main thread */
static pthread_t g_sdl_main_thread; static int g_sdl_main_thread_ok;
static volatile int g_ww=1280, g_wh=720; static int g_fullscreen=0, g_want_fs=1;
static volatile u32 g_sdl_gen=1;   /* bump when the swapchain must be made again (display HDR state changed) */
static volatile int g_sdl_size_evt;   /* a pixel-size/resize event arrived since the last check */
static int g_sdl_text;   /* SDL text input is on (menu or a plugin HUD text field) */
static int g_hdr_known, g_hdr_on, g_hdr_peak, g_hdr_sdr;   /* cached display HDR properties, read on the event thread */
static int g_seconds=0, g_maxframes=-1; static char g_shot[1024]; static u64 g_start; static u64 g_press=0, g_press_at=0, g_press_len=300;
static char g_script[1024]; static char g_title[256]; static volatile int g_shot_req;
static u64 keys_held;
/* mouse free aim (mouse_apply): raw movement since the last poll and the buttons held (1 left, 2 right, 4 middle,
   8 back, 16 forward), both from the event loop in video_poll, the thread that reads them */
static double g_mdx, g_mdy; static int g_mbtn, g_focus=1;
static int g_kbm_press, g_focus_fz=1;   /* keys / clicks that went down; the window in front, for swr_autofreeze_poll (main.c) */
static int g_mtap, g_aim_on;   /* buttons pressed since the last poll (a touchpad tap presses and releases at once); mouse_aim_toggle: aiming */
static int xi_opcode; static int g_mlast=0, g_mlx, g_mly;   /* XInput2 raw motion; without it the cursor's own moves */
extern int g_opt_fps;
void backend_ini(const char* k, const char* v){
  if(!strcmp(k,"fullscreen")) g_want_fs=atoi(v);
  else if(!strcmp(k,"renderer")){ extern int g_amd_test; extern const char* g_amd_test_renderer; if(g_amd_test) v=g_amd_test_renderer;   /* AMD test mode (main.c) */
    extern void snxvk_ini(const char*); snxvk_ini(v); }   /* vulkan_native: snxvk_glue.c */
  else if(!strcmp(k,"seconds")) g_seconds=atoi(v);
  else if(!strcmp(k,"frames")) g_maxframes=atoi(v);
  else if(!strcmp(k,"shot")) strncpy(g_shot,v,1023);
  else if(!strcmp(k,"press")) g_press=strtoull(v,NULL,16);
  else if(!strcmp(k,"press_at")) g_press_at=strtoull(v,NULL,10);
  else if(!strcmp(k,"press_len")) g_press_len=strtoull(v,NULL,10);
  else if(!strcmp(k,"script")) strncpy(g_script,v,1023);
}

int video_has_gl(void){ return 1; }

/* ---------------------------------------------------------------- SDL3 game controllers (sdl3.c, loaded at run time)
   The AppImage brings libSDL3 with libusb (Switch 2 controllers over USB); else the system's libSDL3.so.0. */
#include "sdl3.h"
#include "rumble_ren.h"
#include <SDL3/SDL.h>
#include "gyro.h"
static SdlPad* g_gc[8]; static unsigned g_gc_model[8]; static int g_ngc; static u64 g_pad_scan;   /* the open pads in connection order; vendor<<16 | product */
static SdlPad* g_live;   /* the pad that last sent input (live button icons) */
static int g_sdl_ok;
static void sdl_load(void){
  static int done; if(done) return; done=1;   /* also called early by backend_pad_family */
  if(!sdl3_pads_init()){ LOG("controllers: SDL3 not available, keyboard only\n"); return; }
  g_sdl_ok=1; }

/* controller_index as on Windows: the place in g_gc of the only pad that plays, -1 = every pad (sdl3_player1). With too few
   pads, or the chosen one gone, every pad: a Steam Deck taken out of its dock still has its own controls */
static volatile int g_one=-1;
/* for the freeze on controller loss (main.c): player 1 has a controller. The chosen one gone = gone, whatever else is connected */
static int pad_here(void){ return g_ngc>0 && !sdl3_player1_away(); }
/* pad i is read: the chosen one, or all of them except the Steam Deck's own controls when Steam Input also shows them as
   its virtual pad (the player's Steam layout would be mixed with the plain buttons) */
static int pad_plays(int i){
  int one=g_one; if(one>=0) return i==one;
  if(g_gc_model[i]==0x28DE1205u) for(int k=0;k<g_ngc;k++) if(g_gc_model[k]==0x28DE11FFu) return 0;
  return 1; }

/* the kind of controller connected, for the button icons (svc_fs.c), asked before the window exists: 1 Xbox or any
   other (the Steam Deck's controls and Steam Input pads among them), 2 DualShock 4, 3 DualSense, 4 Switch, 0 none */
int backend_pad_family(void){
  sdl_load(); if(!g_sdl_ok) return 0;
  sdl3_update(); unsigned ids[16]; int n=sdl3_pad_ids(ids,16); extern int g_opt_ctrl_index; int one=g_opt_ctrl_index;
  return n? sdl3_family(sdl3_type_id(ids[one>0 && one<=n? one-1 : 0])) : 0; }
/* the same for the pad that last sent input, else player 1's (live button icons, prompts.c), from SDL's controller type */
int backend_pad_family_live(void){
  int one=g_one; SdlPad* g= g_live? g_live : g_ngc? g_gc[one>0 && one<g_ngc? one : 0] : NULL;
  if(!g) return 0;
  int t=sdl3_type(g); static int said=-1;
  if(t!=said){ said=t; LOG("controllers: SDL type %d (%s)\n",t,sdl3_name(g)? sdl3_name(g) : "?"); }
  return sdl3_family(t); }
/* stick_deadzone (main.c), round, as on Windows: inside it 0, outside rescaled from its edge in the stick's own direction.
   The old per-axis dead zone was a cross that snapped aiming onto the axes (#40). The right stick uses
   stick_deadzone_right when it is set (svc_hid.c) */
static void stick_dz(i32* x, i32* y, int right){
  extern int g_opt_deadzone, g_opt_deadzone_r; int dz= right && g_opt_deadzone_r>=0? g_opt_deadzone_r : g_opt_deadzone;
  float dzv=(float)dz, fx=(float)*x, fy=(float)*y, m=sqrtf(fx*fx+fy*fy);
  if(m<=dzv || m<1.0f){ *x=*y=0; return; }
  float out=(m-dzv)/(32767.0f-dzv); if(out>1.0f) out=1.0f;
  float k=out*32767.0f/m; *x=(i32)lrintf(fx*k); *y=(i32)lrintf(fy*k); }

/* unplugged pads out (the others keep their order), new ones in: looked for once a second */
static void pads_scan(void){
  for(int i=0;i<g_ngc;) if(!sdl3_connected(g_gc[i])){ SdlPad* g=g_gc[i];
      if(g_live==g) g_live=NULL; gyro_pad_closed(g); g_ngc--; g_pad_scan=0;   /* its replacement (Steam's pad after a suspend) opens in this poll */
      memmove(g_gc+i,g_gc+i+1,sizeof g_gc[0]*(size_t)(g_ngc-i)); memmove(g_gc_model+i,g_gc_model+i+1,sizeof g_gc_model[0]*(size_t)(g_ngc-i));
      sdl3_close(g); LOG("controllers: disconnected\n"); }
    else i++;
  u64 now=plat_ns(); if(now-g_pad_scan<1000000000ull) return; g_pad_scan=now;
  static unsigned short (*vendor)(void*), (*product)(void*);
  if(!vendor){ *(void**)&vendor=sdl3_sym("SDL_GetGamepadVendor"); *(void**)&product=sdl3_sym("SDL_GetGamepadProduct"); }
  unsigned ids[16]; int n=sdl3_pad_ids(ids,16);
  for(int j=0;j<n && g_ngc<8;j++){ int have=0; for(int i=0;i<g_ngc;i++) if(sdl3_id(g_gc[i])==ids[j]) have=1;
    if(have) continue;
    SdlPad* g=sdl3_open(ids[j]); if(!g) continue;
    g_gc_model[g_ngc]= vendor && product? (unsigned)vendor(g)<<16|product(g) : 0; g_gc[g_ngc++]=g;
    unsigned pp=sdl3_paddles_present(g);
    LOG("controllers: %s%s (controller %d)\n",sdl3_name(g)? sdl3_name(g) : "connected",pp? " (has back buttons)" : "",g_ngc); } }
static void pad_poll(u64* b, i32* lx, i32* ly, i32* rx, i32* ry){
  if(!g_sdl_ok) return;
  sdl3_vpad_test();
  sdl3_update();
  { extern int hd_rumble_open(void* (*)(const char*)); hd_rumble_open(sdl3_sym); }   /* HD rumble (rumble_hd.c, its own thread) */
  pads_scan(); g_one=sdl3_player1(g_gc,g_ngc);
  { SdlPad* pl[8]; int n=0; for(int p=0;p<g_ngc;p++) if(pad_plays(p)) pl[n++]=g_gc[p]; rumble_ren_pads(pl,n,-1); }   /* RenHDrum (rumble_ren.c): the pads that play */
  if(!g_ngc) return;
  for(int p=0;p<g_ngc;p++){ if(!pad_plays(p)){ if(g_one<0) gyro_pad_read(g_gc[p]); continue; }   /* the Deck's gyro: the virtual pad has none */
  SdlPad* g=g_gc[p];
  { int on=0; for(int k=0;k<15 && !on;k++) on=sdl3_button(g,k); for(int k=0;k<6 && !on;k++) on=abs(sdl3_axis(g,k))>12000; if(on) g_live=g; }
  /* SDL names buttons by Xbox position: A bottom, B right, X left, Y top */
  static const struct { int sdl, bit; } m[]={{1,0},{0,1},{3,2},{2,3},{7,4},{8,5},{9,6},{10,7},{6,10},{4,11},{13,12},{11,13},{14,14},{12,15}};
  for(unsigned i=0;i<sizeof m/sizeof m[0];i++) if(sdl3_button(g,m[i].sdl)) *b|=1ull<<m[i].bit;
  if(sdl3_button(g,5)) *b|=1ull<<30;   /* Guide / Home: the in-game menu only, never the game (video_poll) */
  if(sdl3_axis(g,4)>7700) *b|=1ull<<8; if(sdl3_axis(g,5)>7700) *b|=1ull<<9;
  { unsigned pd=sdl3_paddles(g); if(pd){ *b|=sdl3_paddle_positions(pd);   /* back buttons: the positions they are set to press */
      static unsigned said; if(!(said&pd)){ said|=pd; LOG("controllers: back button(s) %x pressed (as %llx)\n",pd,(unsigned long long)sdl3_paddle_positions(pd)); } } }
  /* SDL's Y axes point down, the Switch's up */
  i32 x=sdl3_axis(g,0), y=-(i32)sdl3_axis(g,1), x2=sdl3_axis(g,2), y2=-(i32)sdl3_axis(g,3);
  if(y>32767) y=32767; if(y2>32767) y2=32767;
  stick_dz(&x,&y,0); stick_dz(&x2,&y2,1);
  if(!*lx && !*ly){ *lx=x; *ly=y; } if(!*rx && !*ry){ *rx=x2; *ry=y2; }
  gyro_pad_read(g); }   /* gyro aim (gyro.c) */
  { /* rumble (svc_hid.c hid_rumble_get): on a change, else refreshed every 100 ms; on a Steam Deck
       Steam Input passes it to the haptics */
    extern void hid_rumble_get(float*,float*); float lo, hi; hid_rumble_get(&lo,&hi);
    static u16 plo=1, phi=1; static u64 last; u64 now=plat_ns(); u16 ulo=(u16)(lo*65535.0f), uhi=(u16)(hi*65535.0f);
    if(ulo!=plo || uhi!=phi || ((ulo||uhi) && now-last>100000000ull)){ plo=ulo; phi=uhi; last=now;
      extern int hd_rumble_covers(int,const char*);   /* Nintendo pads, DualSense: HD rumble plays it */
      for(int p=0;p<g_ngc;p++) if(pad_plays(p) && !rumble_ren_covers(g_gc[p]) && !hd_rumble_covers(sdl3_type(g_gc[p]),sdl3_name(g_gc[p]))) sdl3_rumble(g_gc[p],ulo,uhi,ulo||uhi? 250 : 0);
      static int reg; if(!reg){ reg=1; extern void rumble_stop_all(void); atexit(rumble_stop_all); } } }
}
/* the pads' motors off when the game closes (normal exit, fatal error, crash): a pad keeps its last rumble (#93) */
void rumble_stop_all(void){
  extern volatile int g_rumble_mute; static int once; if(once) return; once=1; g_rumble_mute|=2;
  for(int i=0;i<g_ngc;i++) sdl3_rumble(g_gc[i],0,0,0);
  plat_sleep_ns(60000000); }
/* ---------------------------------------------------------------- window */
static void set_fullscreen(int on){
  if(on==g_fullscreen) return;
  if(g_use_sdl){ if(sdl3_window_set_fullscreen(g_sdl_win,on)) g_fullscreen=on; return; }   /* the cursor follows in cursor_sync */
  XEvent e; memset(&e,0,sizeof e); e.xclient.type=ClientMessage; e.xclient.window=win; e.xclient.message_type=a_state; e.xclient.format=32;
  e.xclient.data.l[0]=on? 1 : 0; e.xclient.data.l[1]=(long)a_fs; e.xclient.data.l[3]=1;
  XSendEvent(dpy,DefaultRootWindow(dpy),False,SubstructureRedirectMask|SubstructureNotifyMask,&e);
  XFlush(dpy); g_fullscreen=on; }   /* the cursor follows in cursor_sync */
/* F11 / Alt+Enter: saved like the menu's switch. Applying the saved value finds the window in that state already, so it
   does nothing more; a --fullscreen given for one start is only replaced by such a key press */
static void fullscreen_key(void){ extern void settings_queue(const char*,const char*); set_fullscreen(!g_fullscreen); settings_queue("fullscreen",g_fullscreen? "1" : "0"); }
/* the cursor is hidden in fullscreen and with mouse free aim, but shown while the in-game menu is open (its mouse /
   touch), as backend_win32.c does with WM_SETCURSOR; checked on every poll */
extern int ov_is_open(void); extern int ov_wants_cursor(void);
static void sdl_capture(int on){
  if(!g_use_sdl || !g_sdl_win) return;
  on=on!=0; if(g_sdl_rel==on) return;
  if(!sdl3_window_relative_mouse(g_sdl_win,on)){
    static int said; if(!said){ said=1; LOG("input: SDL relative mouse mode failed: %s\n", sdl3_error()); }
    return; }
  g_sdl_rel=on;
}
static void sdl_text_sync(void){
  if(!g_use_sdl || !g_sdl_win) return;
  int want=ov_wants_cursor()? 1 : 0;
  if(want==g_sdl_text) return;
  if(sdl3_text_input(g_sdl_win,want)) g_sdl_text=want; }
static void cursor_sync(void){
  extern int g_opt_mouse_aim;
  static int hidden=-1; int want= (g_fullscreen || g_opt_mouse_aim) && !ov_wants_cursor();
  if(want==hidden) return;
  hidden=want;
  if(g_use_sdl){ sdl3_cursor_show(!want); return; }
  if(want) XDefineCursor(dpy,win,g_blank); else XUndefineCursor(dpy,win); XFlush(dpy); }

static void set_title(const char* t){ if(g_use_sdl){ if(g_sdl_win) sdl3_window_set_title(g_sdl_win,t); return; } XStoreName(dpy,win,t); XFlush(dpy); }
/* fast forward on/off in the title, as backend_win32.c does it (main.c ff_*) */
void backend_ff_status(int on, int speed){ if(g_use_sdl? !g_sdl_win : (!dpy || !win)) return; char t[320];
  if(on) snprintf(t,sizeof t,"%s  |  FAST FORWARD x%d (Tab or L3+R3)",g_title,speed); else snprintf(t,sizeof t,"%s",g_title); set_title(t); }

static const char* HELP=
  "SwitchRecomp - controls\n\n"
  "Controller: same as the Switch controller (buttons by position).\n\n"
  "Keyboard:\n"
  "  Arrows = D-Pad     W A S D = Left stick    I J K L = Right stick\n"
  "  Space / Z = B (jump)    X = A    C = X    V = Y    (Space confirms in menus)\n"
  "  Q = L   E = R   1 = ZL   3 = ZR   Enter = +   Backspace = -\n"
  "  Shift = L3 (left stick click)   F = R3 (right stick click)\n\n"
  "F1 = this help   F3 = screenshot   F4 = FPS limit 60 / your limit   F5 = diagnostic dump (trace)\n"
  "F8 = instant full-resolution screenshot (PNG in the captures folder)\n"
  "F11 / Alt+Enter = fullscreen   Esc = quit";

/* Mouse free aim reads the mouse's own movement, as Windows' raw input does: XInput2 raw motion (libXi, loaded at run
   time; XWayland has it too), which goes on at the window's edge and has no pointer acceleration. The declarations are
   XInput2.h's, which not every system has installed */
typedef struct { int deviceid; int mask_len; unsigned char* mask; } XIEventMask_;
typedef struct { int mask_len; unsigned char* mask; double* values; } XIValuatorState_;
typedef struct { int type; unsigned long serial; Bool send_event; Display* display; int extension; int evtype; Time time;
                 int deviceid; int sourceid; int detail; int flags; XIValuatorState_ valuators; double* raw_values; } XIRawEvent_;
static void xi_init(void){
  int ev, err; if(!XQueryExtension(dpy,"XInputExtension",&xi_opcode,&ev,&err)){ xi_opcode=0; goto none; }
  { void* h=dlopen("libXi.so.6",RTLD_NOW|RTLD_LOCAL); if(!h){ xi_opcode=0; goto none; }
    Status (*qv)(Display*,int*,int*)=(Status(*)(Display*,int*,int*))dlsym(h,"XIQueryVersion");
    int (*se)(Display*,Window,XIEventMask_*,int)=(int(*)(Display*,Window,XIEventMask_*,int))dlsym(h,"XISelectEvents");
    /* 2.1 or later: under 2.0 the server sends no raw events while the pointer is grabbed, and aiming grabs it */
    int ma=2, mi=2; if(!qv || !se || qv(dpy,&ma,&mi)!=Success || mi<1){ xi_opcode=0; goto none; }
    unsigned char m[3]={0}; m[17>>3]|=1<<(17&7);   /* XI_RawMotion */
    XIEventMask_ em={1 /* XIAllMasterDevices */,sizeof m,m}; se(dpy,DefaultRootWindow(dpy),&em,1); XFlush(dpy);
    LOG("input: mouse free aim reads XInput2 raw motion\n"); return; }
  none: LOG("input: no XInput2 (libXi): mouse free aim follows the cursor, which stops at the window's edge\n"); }
static void xi_event(XEvent* e){
  XGenericEventCookie* c=&e->xcookie;
  if(c->extension!=xi_opcode || !XGetEventData(dpy,c)) return;
  if(c->evtype==17 && g_focus){ XIRawEvent_* r=(XIRawEvent_*)c->data; const double* v=r->raw_values;
    for(int i=0;i<r->valuators.mask_len*8 && i<2;i++) if(r->valuators.mask[i>>3]>>(i&7)&1){ if(i==0) g_mdx+=*v; else g_mdy+=*v; v++; }
    { static int said; if(!said && (g_mdx || g_mdy)){ said=1; LOG("input: first mouse movement seen (XInput2 raw motion)\n"); } } }
  XFreeEventData(dpy,c); }
/* a mouse button (X11 1 left, 2 middle, 3 right, 8 back, 9 forward): held for mouse_apply; the one set to l keeps the
   pointer in the window while it aims, as ClipCursor on Windows. With mouse_aim_toggle a press of it turns aiming on
   or off: a touchpad can't hold a button while the finger moves */
extern int mouse_aim_button(void);
static u64 keymap_vk(int vk); static const int MB_VK[5]; static u64 g_kb_mtap;   /* keyboard_map, below */
static void mouse_button(unsigned bt, int down){
  int bit= bt==1? 1 : bt==3? 2 : bt==2? 4 : bt==8? 8 : bt==9? 16 : 0; if(!bit) return;
  g_mbtn= down? g_mbtn|bit : g_mbtn&~bit; if(down) g_mtap|=bit;
  { int vk= MB_VK[bit==1?0:bit==2?1:bit==4?2:bit==8?3:4];   /* a mouse button set in keyboard_map acts like that key */
    if(down){ if(!ov_wants_cursor()){ keys_held|=keymap_vk(vk); g_kb_mtap|=keymap_vk(vk); } } else keys_held&=~keymap_vk(vk); }
  extern int g_opt_mouse_aim, g_opt_mouse_toggle;
  if(!(bit&mouse_aim_button()) || !g_opt_mouse_aim || ov_wants_cursor()) return;
  if(g_opt_mouse_toggle){ if(!down) return; g_aim_on=!g_aim_on; }
  if(g_use_sdl){ sdl_capture(g_opt_mouse_toggle? g_aim_on : (g_mbtn & mouse_aim_button())!=0); return; }
  if(g_opt_mouse_toggle? g_aim_on : down) XGrabPointer(dpy,win,False,ButtonPressMask|ButtonReleaseMask|PointerMotionMask,GrabModeAsync,GrabModeAsync,win,None,CurrentTime);
  else XUngrabPointer(dpy,CurrentTime); }

static void x11_window_init(void){
  XInitThreads();
  dpy=XOpenDisplay(NULL); if(!dpy) fatal("No X11 display (DISPLAY is not set). Start the game from a desktop session.");
  int scr=DefaultScreen(dpy);
  static int att[]={GLX_X_RENDERABLE,True,GLX_DRAWABLE_TYPE,GLX_WINDOW_BIT,GLX_RENDER_TYPE,GLX_RGBA_BIT,GLX_RED_SIZE,8,GLX_GREEN_SIZE,8,GLX_BLUE_SIZE,8,GLX_ALPHA_SIZE,8,GLX_DEPTH_SIZE,24,GLX_DOUBLEBUFFER,True,None};
  int n=0; GLXFBConfig* fc=glXChooseFBConfig(dpy,scr,att,&n); if(!fc||!n) fatal("Your graphics driver has no OpenGL support for this display (GLX).");
  XVisualInfo* vi=glXGetVisualFromFBConfig(dpy,fc[0]);
  XSetWindowAttributes swa; memset(&swa,0,sizeof swa); swa.colormap=XCreateColormap(dpy,RootWindow(dpy,vi->screen),vi->visual,AllocNone);
  swa.background_pixel=BlackPixel(dpy,scr);
  swa.event_mask=KeyPressMask|KeyReleaseMask|StructureNotifyMask|FocusChangeMask|ButtonPressMask|ButtonReleaseMask|PointerMotionMask;   /* the mouse / touch: the in-game menu */
  win=XCreateWindow(dpy,RootWindow(dpy,vi->screen),0,0,g_ww,g_wh,0,vi->depth,InputOutput,vi->visual,CWColormap|CWEventMask|CWBackPixel,&swa);
  XStoreName(dpy,win,g_title);
  { XClassHint ch={(char*)"metroid-dread",(char*)"MetroidDread"}; XSetClassHint(dpy,win,&ch); }   /* = StartupWMClass in metroid-dread.desktop */
  wm_delete=XInternAtom(dpy,"WM_DELETE_WINDOW",False); XSetWMProtocols(dpy,win,&wm_delete,1);
  a_state=XInternAtom(dpy,"_NET_WM_STATE",False); a_fs=XInternAtom(dpy,"_NET_WM_STATE_FULLSCREEN",False);
  { static char none[8]; XColor black; memset(&black,0,sizeof black);
    Pixmap p=XCreateBitmapFromData(dpy,win,none,8,8); g_blank=XCreatePixmapCursor(dpy,p,p,&black,&black,0,0); XFreePixmap(dpy,p); }
  /* without this X11 sends a release before every auto-repeated press */
  XkbSetDetectableAutoRepeat(dpy,True,NULL);
  /* start fullscreen: the window manager reads the state when the window is mapped */
  if(g_want_fs){ XChangeProperty(dpy,win,a_state,XA_ATOM,32,PropModeReplace,(unsigned char*)&a_fs,1); g_fullscreen=1; }
  XMapWindow(dpy,win); XFlush(dpy);
  idle_inhibit((unsigned long)win);
  disp_rate(dpy,RootWindow(dpy,DefaultScreen(dpy)));
  xi_init();
}

static int sdl_on_main_thread(void){ return g_sdl_main_thread_ok && pthread_equal(pthread_self(),g_sdl_main_thread); }
static void sdl_pres_init(void){
  if(g_sdl_pres_init) return;
  pm_init(&g_sdl_pres_m); pc_init(&g_sdl_pres_cv);
  g_sdl_pres_req=g_sdl_pres_done=0;
  g_sdl_main_thread=pthread_self(); g_sdl_main_thread_ok=1;
  g_sdl_swap_iv_applied=-2;
  g_sdl_pres_init=1; }
static int sdl_gl_set_attr(int attr, int val){
  if(!sdl3_gl_set_attribute(attr,val)){ LOG("display: SDL_GL_SetAttribute(%d, %d) failed: %s\n",attr,val,sdl3_error()); return 0; }
  return 1; }
static int sdl_gl_setup_attrs(int major, int minor, int share){
  return sdl_gl_set_attr(SDL_GL_CONTEXT_MAJOR_VERSION,major) && sdl_gl_set_attr(SDL_GL_CONTEXT_MINOR_VERSION,minor)
      && sdl_gl_set_attr(SDL_GL_CONTEXT_PROFILE_MASK,SDL_GL_CONTEXT_PROFILE_CORE)
      && sdl_gl_set_attr(SDL_GL_DEPTH_SIZE,24) && sdl_gl_set_attr(SDL_GL_ALPHA_SIZE,8)
      && sdl_gl_set_attr(SDL_GL_DOUBLEBUFFER,1) && sdl_gl_set_attr(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,share); }
static int sdl_gl_context_version(int* major, int* minor){
  GLint mj=0, mn=0, prof=0;
  glGetIntegerv(GL_MAJOR_VERSION,&mj); glGetIntegerv(GL_MINOR_VERSION,&mn); glGetIntegerv(GL_CONTEXT_PROFILE_MASK,&prof);
  if(!((mj>4 || (mj==4 && mn>=3)) && (prof & GL_CONTEXT_CORE_PROFILE_BIT))){
    LOG("display: SDL OpenGL context is not 4.3 core (%d.%d, profile mask 0x%x)\n",(int)mj,(int)mn,(unsigned)prof); return 0; }
  if(major) *major=(int)mj; if(minor) *minor=(int)mn; return 1; }
typedef struct { int main_ok, worker_ok; } SdlGlProbe;
static void* sdl_gl_probe_fn(void* arg){
  SdlGlProbe* p=(SdlGlProbe*)arg;
  if(sdl3_gl_make_current(g_sdl_win,g_sdl_gl_ctx) && sdl3_gl_make_current(NULL,NULL)) p->main_ok=1;
  if(sdl3_gl_make_current(g_sdl_gl_win2,g_sdl_gl_wctx) && sdl3_gl_make_current(NULL,NULL)) p->worker_ok=1;
  return NULL; }
/* before the window is shown: GL and shader threads must be able to make their contexts current */
static int sdl_gl_probe_threads(void){
  SdlGlProbe p={0,0}; pthread_t t;
  if(pthread_create(&t,NULL,sdl_gl_probe_fn,&p)!=0){ LOG("display: could not start the SDL OpenGL thread check\n"); return 0; }
  pthread_join(t,NULL);
  if(!p.main_ok){ LOG("display: SDL OpenGL context could not be made current on another thread\n"); return 0; }
  if(!p.worker_ok){ LOG("display: SDL shared OpenGL context could not be made current on another thread\n"); return 0; }
  return 1; }

/* close the SDL windows and contexts (the GL contexts must go before their windows) */
static void sdl_window_close(void){
  if(g_sdl_gl_ctx) sdl3_gl_make_current(NULL,NULL);
  if(g_sdl_gl_ctx){ sdl3_gl_destroy_context(g_sdl_gl_ctx); g_sdl_gl_ctx=NULL; }
  if(g_sdl_gl_wctx){ sdl3_gl_destroy_context(g_sdl_gl_wctx); g_sdl_gl_wctx=NULL; }
  if(g_sdl_gl_win2){ sdl3_window_destroy(g_sdl_gl_win2); g_sdl_gl_win2=NULL; }
  if(g_sdl_win){ sdl3_window_destroy(g_sdl_win); g_sdl_win=NULL; }
  if(g_sdl_pres_init){ pm_lock(&g_sdl_pres_m); g_sdl_pres_req=g_sdl_pres_done=0; pm_unlock(&g_sdl_pres_m); }
  g_use_sdl=0; g_sdl_rel=0; g_sdl_id=0; g_sdl_text=0; g_fullscreen=0; g_sdl_swap_iv_applied=-2;
  __atomic_store_n(&g_hdr_known,0,__ATOMIC_RELAXED); }
/* the SDL window for one renderer (vulkan or opengl), created on the main thread; OpenGL makes its contexts here too
   (SDL_GL_CreateContext is main-thread) and leaves them for the GL and shader threads to make current */
static int sdl_window_open(int vulkan, int opengl){
  static const int vers[4][2]={{4,6},{4,5},{4,4},{4,3}};
  if(opengl){
    if(!sdl3_gl_load()) return 0;
    sdl_pres_init();
    if(!sdl_gl_setup_attrs(vers[0][0],vers[0][1],0)) return 0;
  }
  void* sw=sdl3_window_create(g_title,(int)g_ww,(int)g_wh,vulkan,opengl,1,1);   /* hidden, shown below, resizable */
  if(!sw) return 0;
  g_sdl_win=sw; g_use_sdl=1; g_sdl_id=sdl3_window_id(sw); g_fullscreen=0;
  if(opengl){
    int got_maj=0, got_minor=0;
    for(int i=0;i<4 && !g_sdl_gl_ctx;i++){
      if(i>0 && (!sdl_gl_set_attr(SDL_GL_CONTEXT_MAJOR_VERSION,vers[i][0]) || !sdl_gl_set_attr(SDL_GL_CONTEXT_MINOR_VERSION,vers[i][1]))) break;
      void* c=sdl3_gl_create_context(sw);
      if(!c) continue;
      if(sdl_gl_context_version(&got_maj,&got_minor)){ g_sdl_gl_ctx=c; break; }
      sdl3_gl_destroy_context(c);
    }
    if(!g_sdl_gl_ctx){ LOG("display: SDL OpenGL 4.3 core context could not be made: %s\n", sdl3_error()); sdl_window_close(); return 0; }
    g_sdl_gl_major=got_maj; g_sdl_gl_minor=got_minor;
    /* the shader compiler thread needs a context current with a window of its own (SDL has no surfaceless current) */
    if(!sdl_gl_setup_attrs(got_maj,got_minor,0)){ sdl_window_close(); return 0; }
    g_sdl_gl_win2=sdl3_window_create("Metroid Dread shader worker",64,64,0,1,1,0);
    if(!g_sdl_gl_win2){ LOG("display: SDL shader-worker window could not be made: %s\n", sdl3_error()); sdl_window_close(); return 0; }
    if(!sdl_gl_set_attr(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,1) || !(g_sdl_gl_wctx=sdl3_gl_create_context(g_sdl_gl_win2))){
      sdl3_gl_set_attribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,0);
      LOG("display: SDL shared OpenGL context could not be made: %s\n", sdl3_error()); sdl_window_close(); return 0; }
    if(!sdl_gl_set_attr(SDL_GL_SHARE_WITH_CURRENT_CONTEXT,0)){ sdl_window_close(); return 0; }
    /* the main thread does not draw: release the context for the GL thread */
    if(!sdl3_gl_make_current(NULL,NULL)){ LOG("display: SDL_GL_MakeCurrent release failed: %s\n", sdl3_error()); sdl_window_close(); return 0; }
    if(!sdl_gl_probe_threads()){ sdl_window_close(); return 0; }
    LOG("display: SDL OpenGL %d.%d core context\n",got_maj,got_minor);
  }
  { int w=0, h=0; if(sdl3_window_size(sw,&w,&h)){ if(w>0) g_ww=w; if(h>0) g_wh=h; } }
  if(g_want_fs && sdl3_window_set_fullscreen(sw,1)) g_fullscreen=1;
  sdl3_window_show(sw);
  { int w=0, h=0; if(sdl3_window_size(sw,&w,&h)){ if(w>0) g_ww=w; if(h>0) g_wh=h; } }   /* fullscreen's size */
  if(opengl && sdl3_gl_make_current(sw,g_sdl_gl_ctx)){   /* a black picture at once: a Wayland window is not on screen before its first one, which is seconds away */
    glViewport(0,0,g_ww,g_wh); glClearColor(0,0,0,1); glClear(GL_COLOR_BUFFER_BIT); sdl3_gl_swap_window(sw); sdl3_gl_make_current(NULL,NULL); }
  g_sdl_text=0; g_sdl_rel=0; g_sdl_gen=1;
  { double hz=sdl3_display_refresh(sw); if(hz>1){ extern volatile double g_disp_hz; g_disp_hz=hz; LOG("display: %.3f Hz\n",hz); } }
  { const char* d=sdl3_video_driver(); const char* n=sdl3_display_name(sw);
    LOG("display: SDL window on %s, %dx%d, fullscreen=%d%s%s\n", d? d : "?", (int)g_ww, (int)g_wh, g_fullscreen,
        n? ", display " : "", n? n : ""); }
  { extern void sdl_hdr_refresh(void); extern int sdl_hdr_check(u64 now, int first); sdl_hdr_refresh(); sdl_hdr_check(0,1); }
  return 1;
}

void video_init(const char* title){
  snprintf(g_title,sizeof g_title,"%s",title);   /* same window name as on Windows */
  extern int snxvk_start(void); extern void gpu_gl_start(void);
  /* let Mesa run its own glthread so driver work isn't on our GPU thread (Deck, AMD/Intel on Linux); before any GL
     context, the SDL ones and the X11 ones */
  if(!getenv("SWR_NO_GLTHREAD")) setenv("mesa_glthread","true",0);
  { extern int g_snxvk_want; const int want_vk=g_snxvk_want;
    /* Both renderers use the SDL window: Wayland when there is one, else X11. Native Vulkan gets a Vulkan surface (HDR's
       path); OpenGL gets SDL OpenGL contexts. SWR_NO_SDL_WINDOW=1 keeps both on X11/GLX (tests); if SDL video or its
       OpenGL setup fails, X11/GLX is the fallback too */
    if(!getenv("SWR_NO_SDL_WINDOW") && sdl3_video_init("wayland,x11")){
      sdl3_app_metadata(g_title,"0.0.0","metroid-dread");   /* Wayland app_id metroid-dread, like the desktop entry */
      if(want_vk && sdl_window_open(1,0)){
        sdl_load();
        g_start=plat_ns();
        if(snxvk_start()){ idle_inhibit(0); return; }   /* the ScarletNX Vulkan renderer draws, no GL */
        WARN("renderer: Native Vulkan could not start in the SDL window: using SDL OpenGL instead\n");
        sdl_window_close();
      }
      if(sdl_window_open(0,1)){
        sdl_load();
        g_start=plat_ns();
        idle_inhibit(0);
        gpu_gl_start();
        return;
      }
      sdl3_video_quit();
    }
    x11_window_init();
    sdl_load();
    g_start=plat_ns();
    if(want_vk && snxvk_start()) return;   /* renderer=vulkan_native on X11 (no SDL window): the ScarletNX renderer draws */
    gpu_gl_start();
  }
}
/* GPU thread */
static GLXContext ctx, wctx; static GLXFBConfig wfc;

static int xerr_ignore(Display* d, XErrorEvent* e){ (void)d;(void)e; return 0; }

int backend_gl_create(void){
  extern int g_opt_vsync;
  if(g_use_sdl){
    if(!g_sdl_gl_ctx || !sdl3_gl_make_current(g_sdl_win,g_sdl_gl_ctx)) return 0;
    __atomic_store_n(&g_sdl_swap_iv,g_opt_vsync?1:0,__ATOMIC_RELAXED);
    return 1; }
  int scr=DefaultScreen(dpy);
  static int att[]={GLX_X_RENDERABLE,True,GLX_DRAWABLE_TYPE,GLX_WINDOW_BIT,GLX_RENDER_TYPE,GLX_RGBA_BIT,GLX_RED_SIZE,8,GLX_GREEN_SIZE,8,GLX_BLUE_SIZE,8,GLX_ALPHA_SIZE,8,GLX_DOUBLEBUFFER,True,None};
  int n=0; GLXFBConfig* fc=glXChooseFBConfig(dpy,scr,att,&n); if(!fc||!n) return 0;
  typedef GLXContext (*CCA)(Display*,GLXFBConfig,GLXContext,Bool,const int*);
  CCA cca=(CCA)glXGetProcAddressARB((const GLubyte*)"glXCreateContextAttribsARB");
  static const int vers[4][2]={{4,6},{4,5},{4,4},{4,3}};
  int (*old)(Display*,XErrorEvent*)=XSetErrorHandler(xerr_ignore);
  for(int i=0;i<4 && !ctx && cca;i++){ int ca[]={0x2091,vers[i][0],0x2092,vers[i][1],0x9126,0x00000001,None}; ctx=cca(dpy,fc[0],NULL,True,ca); XSync(dpy,False);
    if(ctx){ wctx=cca(dpy,fc[0],ctx,True,ca); XSync(dpy,False); } }
  wfc=fc[0];
  XSetErrorHandler(old);
  if(!ctx){ fatal("Your graphics driver does not support OpenGL 4.3.\nPlease update Mesa or your GPU driver."); return 0; }
  glXMakeCurrent(dpy,win,ctx);
  typedef void (*SIE)(Display*,GLXDrawable,int); typedef int (*SIM)(unsigned);
  SIE sie=(SIE)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalEXT"); SIM sim=(SIM)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalMESA");
  if(sie) sie(dpy,win,g_opt_vsync? 1 : 0); else if(sim) sim(g_opt_vsync? 1 : 0);
  return 1; }

/* the window side of renderer=vulkan_native (snxvk_glue.c): the loader, the instance extensions and a surface on win */
u32 backend_window_generation(void){ return g_use_sdl? __atomic_load_n(&g_sdl_gen,__ATOMIC_RELAXED) : 1; }   /* the swapchain follows the window size by itself */
void backend_window_safe(int* x, int* y, int* w, int* h){ *x=0; *y=0; *w=g_ww; *h=g_wh; }
int backend_window_shown(void){ return g_use_sdl? g_sdl_win!=NULL : win!=0; }
void* backend_vk_loader(void){ static void* m; if(!m) m=dlopen("libvulkan.so.1",RTLD_NOW|RTLD_LOCAL); return m? dlsym(m,"vkGetInstanceProcAddr") : NULL; }
const char* const* backend_vk_extensions(u32* n){
  if(g_use_sdl){ const char* const* e=NULL; int c=sdl3_vk_extensions(&e); *n=c>0? (u32)c : 0; return e; }
  static const char* const e[2]={"VK_KHR_surface","VK_KHR_xlib_surface"}; *n=2; return e; }
int backend_vk_surface(void* instance, u64* surface){
  if(g_use_sdl){ unsigned long long s=0; if(!sdl3_vk_surface(g_sdl_win,instance,&s)) return 0; if(surface) *surface=(u64)s; return 1; }
  typedef struct { u32 type; const void* next; u32 flags; Display* dpy; Window window; } Info;   /* VkXlibSurfaceCreateInfoKHR */
  typedef void* (*GIPA)(void*,const char*); typedef int (*CXS)(void*,const Info*,const void*,u64*);
  GIPA gipa=(GIPA)backend_vk_loader(); CXS cxs= gipa? (CXS)gipa(instance,"vkCreateXlibSurfaceKHR") : NULL; if(!cxs) return 0;
  Info i={1000004000u,NULL,0,dpy,win}; return cxs(instance,&i,NULL,surface)==0; }
/* HDR output (snxvk hdr.c): the SDL window's display HDR properties on Linux (Wayland color management), read on the
   event thread and cached here so the GPU thread never touches SDL. *peak is the display's SDR white times its
   headroom, capped at 4000 nits: compositors can report a 10,000-nit mastering target (hdr_peak in the .ini overrides
   it). 0 = unknown / no SDL window (the swapchain formats decide). */
static float g_hdr_white, g_hdr_headroom;
void sdl_hdr_refresh(void){
  if(!g_use_sdl || !g_sdl_win){ __atomic_store_n(&g_hdr_known,0,__ATOMIC_RELAXED); return; }
  int hdr=0; float sw=1.0f, hd=1.0f;
  if(!sdl3_window_hdr(g_sdl_win,&hdr,&sw,&hd)){ __atomic_store_n(&g_hdr_known,0,__ATOMIC_RELAXED); return; }
  /* SDL's X11 driver knows nothing about HDR and always says off: not an answer. Under gamescope (Steam Deck OLED) its
     Vulkan layer lists HDR formats only while the display is in HDR, so there the swapchain formats decide */
  { const char* d=sdl3_video_driver(); if(!hdr && d && !strcmp(d,"x11")){ __atomic_store_n(&g_hdr_known,0,__ATOMIC_RELAXED); return; } }
  /* the nits of our own swapchain, not the display's: a compositor puts the reference white of an scRGB or HDR10 surface,
     203 nits (color-management-v1, BT.2408), at the brightness the desktop's SDR white has. So 203 matches the desktop
     whatever its brightness slider says, and the display's peak is the headroom times that */
  int sdr= hdr? 203 : 0, peak=0;
  if(hdr && hd>1.0f){ double pk=203.0*(double)hd; peak= pk>4000.0? 4000 : (int)lrint(pk); }
  g_hdr_white=sw*80.0f; g_hdr_headroom=hd;   /* for the log */
  __atomic_store_n(&g_hdr_on,hdr,__ATOMIC_RELAXED); __atomic_store_n(&g_hdr_sdr,sdr,__ATOMIC_RELAXED);
  __atomic_store_n(&g_hdr_peak,peak,__ATOMIC_RELAXED); __atomic_store_n(&g_hdr_known,1,__ATOMIC_RELAXED);
}
int backend_hdr_display(int* on, int* peak, int* sdr){
  if(on) *on=0; if(peak) *peak=0; if(sdr) *sdr=0;
  if(!__atomic_load_n(&g_hdr_known,__ATOMIC_RELAXED)) return 0;
  if(on) *on=__atomic_load_n(&g_hdr_on,__ATOMIC_RELAXED);
  if(peak) *peak=__atomic_load_n(&g_hdr_peak,__ATOMIC_RELAXED);
  if(sdr) *sdr=__atomic_load_n(&g_hdr_sdr,__ATOMIC_RELAXED);
  return 1; }
/* 1 = the swapchain must be made again for the display's HDR state (event thread, every poll). HDR on or off counts at
   once. A new peak only when it moved by more than 5% and then stayed for a second: KWin raises and lowers the headroom of
   an ordinary panel in small steps, one per frame for seconds, and a new swapchain for each of them stutters */
int sdl_hdr_check(u64 now, int first){
  static int ak, aon, apk, last; static u64 since; int on,pk,sw, k=backend_hdr_display(&on,&pk,&sw);
  if(pk!=last){ last=pk; since=now; }
  if(!first && k==ak && on==aon && (abs(pk-apk)*20<=apk || now-since<1000000000ull)) return 0;
  if(on) LOG("display: HDR on, desktop SDR white %.0f nits, headroom %.2f: peak %d nits, SDR white %d nits\n",g_hdr_white,g_hdr_headroom,pk,sw);
  else if(!first && k && ak && aon) LOG("display: HDR off\n");
  int again= !first && (on || aon); ak=k; aon=on; apk=pk; return again; }

/* The GL thread swaps itself, its context stays current. SDL's documentation wants SDL_GL_SwapWindow on the main thread, but
   in SDL 3.4.22 both drivers only pass it on: Wayland to eglSwapBuffers, with an event queue of its own for the swap interval;
   X11 to glXSwapBuffers, with XInitThreads done. The hand-over below costs four context changes and two thread wake-ups per
   picture: MEASURED on a Steam Deck, 90-91% of the frames on time instead of 93.5-94%. SWR_SDL_MAIN_SWAP=1 brings it back.
   With it the GL thread releases its context and waits; the SDL main thread makes the
   main context current, swaps and releases it again for the GL thread (backend_present_pump / backend_present_wait run
   it from video_poll and the main loop's sleeps; gpu_gl_start and gpu_gl_screenshot pump while they wait on the GPU) */
static void sdl_gl_swap_interval_apply(void){
  int want=__atomic_load_n(&g_sdl_swap_iv,__ATOMIC_RELAXED);
  if(want==g_sdl_swap_iv_applied) return;
  sdl3_gl_set_swap_interval(want);   /* SDL logs a failure */
  g_sdl_swap_iv_applied=want; }
static int g_sdl_main_swap=-1;
static int sdl_main_swap(void){ if(g_sdl_main_swap<0) g_sdl_main_swap=getenv("SWR_SDL_MAIN_SWAP")!=NULL; return g_sdl_main_swap; }
static void sdl_gl_present_service(void){
  for(;;){
    int seq;
    pm_lock(&g_sdl_pres_m);
    seq=g_sdl_pres_req;
    if(!seq || g_sdl_pres_done>=seq){ pm_unlock(&g_sdl_pres_m); return; }
    pm_unlock(&g_sdl_pres_m);
    if(sdl3_gl_make_current(g_sdl_win,g_sdl_gl_ctx)){
      sdl_gl_swap_interval_apply();
      sdl3_gl_swap_window(g_sdl_win);
      sdl3_gl_make_current(NULL,NULL);
    } else {
      static int said; if(!said++){ said=1; LOG("display: SDL_GL_MakeCurrent on the SDL main thread failed: %s\n", sdl3_error()); }
    }
    pm_lock(&g_sdl_pres_m);
    g_sdl_pres_done=seq;
    pc_broadcast(&g_sdl_pres_cv);
    pm_unlock(&g_sdl_pres_m);
  } }
void backend_present_pump(void){
  if(!g_use_sdl || !g_sdl_gl_ctx || !g_sdl_pres_init || !sdl_on_main_thread()) return;
  pm_lock(&g_sdl_pres_m); int pending=g_sdl_pres_req>g_sdl_pres_done; pm_unlock(&g_sdl_pres_m);
  if(pending) sdl_gl_present_service(); }
void backend_present_wait(i64 ns){
  if(ns<=0) return;
  if(!g_use_sdl || !g_sdl_gl_ctx || !g_sdl_pres_init || !sdl_on_main_thread()){ plat_sleep_ns(ns); return; }
  u64 deadline=plat_ns()+(u64)ns;
  pm_lock(&g_sdl_pres_m);
  if(g_sdl_pres_req>g_sdl_pres_done){ pm_unlock(&g_sdl_pres_m); sdl_gl_present_service(); return; }
  for(;;){
    u64 now=plat_ns(); if(now>=deadline) break;
    pc_wait(&g_sdl_pres_cv,&g_sdl_pres_m,(i64)(deadline-now));
    if(g_sdl_pres_req>g_sdl_pres_done){ pm_unlock(&g_sdl_pres_m); sdl_gl_present_service(); return; }
  }
  pm_unlock(&g_sdl_pres_m); }

void* backend_gl_proc(const char* n){ return g_use_sdl? sdl3_gl_get_proc_address(n) : (void*)glXGetProcAddressARB((const GLubyte*)n); }

void backend_gl_swap(void){
  if(g_use_sdl){
    if(sdl_on_main_thread() || !sdl_main_swap()){ sdl_gl_swap_interval_apply(); sdl3_gl_swap_window(g_sdl_win); return; }
    if(!g_sdl_pres_init || !g_sdl_gl_ctx){
      static int said; if(!said++){ said=1; LOG("display: SDL OpenGL present without the main-thread handoff\n"); }
      return; }
    if(!sdl3_gl_make_current(NULL,NULL)){
      static int said; if(!said++){ said=1; LOG("display: SDL_GL_MakeCurrent release before present failed: %s\n", sdl3_error()); }
      return; }
    int my;
    pm_lock(&g_sdl_pres_m);
    my=++g_sdl_pres_req;
    pc_broadcast(&g_sdl_pres_cv);
    while(g_sdl_pres_done<my) pc_wait(&g_sdl_pres_cv,&g_sdl_pres_m,-1);
    pm_unlock(&g_sdl_pres_m);
    if(!sdl3_gl_make_current(g_sdl_win,g_sdl_gl_ctx)){
      static int said; if(!said++){ said=1; LOG("display: SDL_GL_MakeCurrent after present failed: %s\n", sdl3_error()); } }
    return; }
  glXSwapBuffers(dpy,win); }
/* forced_vsync applies live (glq.c, the GL thread) */
void backend_gl_vsync(int on){
  if(g_use_sdl){ __atomic_store_n(&g_sdl_swap_iv,on?1:0,__ATOMIC_RELAXED); return; }
  typedef void (*SIE)(Display*,GLXDrawable,int); typedef int (*SIM)(unsigned);
  static SIE sie; static SIM sim; static int got;
  if(!got){ got=1; sie=(SIE)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalEXT"); sim=(SIM)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalMESA"); }
  if(sie) sie(dpy,win,on? 1 : 0); else if(sim) sim(on? 1 : 0); }
/* fullscreen from another thread (settings): done by the event loop, Xlib being single-threaded here */
static volatile int g_fs_req=-1;
void backend_set_fullscreen(int on){ g_fs_req= on!=0; }
int backend_is_fullscreen(void){ return g_fullscreen; }
void backend_release_keys(void){}   /* the menu opened: nothing to do, every release still comes through video_poll (on Windows the menu took them) */

int backend_gl_worker_current(void){
  if(g_use_sdl) return g_sdl_gl_wctx && g_sdl_gl_win2 && sdl3_gl_make_current(g_sdl_gl_win2,g_sdl_gl_wctx);
  if(!wctx) return 0; int pa[]={GLX_PBUFFER_WIDTH,4,GLX_PBUFFER_HEIGHT,4,None};
  int (*old)(Display*,XErrorEvent*)=XSetErrorHandler(xerr_ignore); GLXPbuffer pb=glXCreatePbuffer(dpy,wfc,pa); XSync(dpy,False); XSetErrorHandler(old);
  if(pb && glXMakeContextCurrent(dpy,pb,pb,wctx)) return 1;
  return glXMakeContextCurrent(dpy,None,None,wctx)? 1 : 0; }

void backend_window_size(int* w, int* h){ *w=g_ww; *h=g_wh; }
/* the window's size once the window manager has placed it (aspect=window sizes the game's picture from it before the
   game starts, loader.c): the window is mapped and no configure has come for 200 ms; at most 2 s */
static void sdl_poll_events(void);
void backend_window_settle(void){
  if(g_use_sdl){
    if(!g_sdl_win) return;
    u64 t0=plat_ns(), last=t0; int saw=0;
    __atomic_store_n(&g_sdl_size_evt,0,__ATOMIC_RELAXED);
    while(plat_ns()-t0<2000000000ull){
      sdl_poll_events();
      if(__atomic_exchange_n(&g_sdl_size_evt,0,__ATOMIC_RELAXED)){ saw=1; last=plat_ns(); }
      { int w=0, h=0; if(sdl3_window_size(g_sdl_win,&w,&h)){
          if(w>0 && w!=g_ww){ g_ww=w; saw=1; last=plat_ns(); } if(h>0 && h!=g_wh){ g_wh=h; saw=1; last=plat_ns(); } } }
      if(saw && plat_ns()-last>=200000000ull) break;
      if(!g_fullscreen && !saw && plat_ns()-t0>=200000000ull) break;
      plat_sleep_ns(5000000); }
    { int w=0, h=0; if(sdl3_window_size(g_sdl_win,&w,&h)){ if(w>0) g_ww=w; if(h>0) g_wh=h; } }
    if(!saw && g_fullscreen){ int dw=0, dh=0;   /* fullscreen configure not seen yet: use the display's mode */
      if(sdl3_display_mode_size(g_sdl_win,&dw,&dh) && dw>0 && dh>0){ g_ww=dw; g_wh=dh; } }
    LOG("window: %dx%d (SDL%s)\n",g_ww,g_wh, !saw && g_fullscreen? ", fullscreen configure not seen yet" : ""); return; }
  if(!dpy || !win) return;
  u64 t0=plat_ns(), last=t0; int mapped=0; XEvent e; XSync(dpy,False);
  while(plat_ns()-t0<2000000000ull){ int got=0;
    while(XCheckTypedWindowEvent(dpy,win,MapNotify,&e)){ mapped=1; got=1; last=plat_ns(); }
    while(XCheckTypedWindowEvent(dpy,win,ConfigureNotify,&e)){ g_ww=e.xconfigure.width>0? e.xconfigure.width : 1; g_wh=e.xconfigure.height>0? e.xconfigure.height : 1; got=1; last=plat_ns(); }
    if(mapped && plat_ns()-last>=200000000ull) break;
    if(!got) plat_sleep_ns(5000000); }
  LOG("window: %dx%d after %.2f s%s\n",g_ww,g_wh,(double)(plat_ns()-t0)/1e9,mapped? "" : " (not mapped yet)"); }

void video_present_rgba(const u32* px, int w, int h, int stride){ extern void gpu_gl_present_cpu(const u32*,int,int,int); gpu_gl_present_cpu(px,w,h,stride); }

/* keyboard_map (main.c): 24 entries, buttons 0..15 then the stick keys 40..47 (turned into axes later), each up to
   two Windows key codes joined by '+', 0 = none, as backend_win32.c; X11 keys become those codes in x11_vk.h. Esc, Tab
   and the F keys are handled before this table. The default is backend_win32.c's (KP Enter is Enter there too) */
extern char g_opt_kb_map[256];
static const char KB_DEFAULT[]="88,32+90,67,86,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75";
static u64 keymap_vk(int vk){   /* by Windows key code: the mouse buttons are 1, 2, 4, 5, 6 there too (#95) */
  static u64 t[256]; static char built[256]; static int ready;
  if(!ready || strcmp(built,g_opt_kb_map)){
    u64 n[256]; memset(n,0,sizeof n); int ok=1;
    for(int pass=0;pass<2;pass++){
      const char* p= pass? KB_DEFAULT : g_opt_kb_map; if(!pass && !*p) continue;
      memset(n,0,sizeof n); ok=1;
      for(int i=0;i<24 && ok;i++){
        int bit= i<16? i : 40+(i-16);
        for(;;){ char* e; long v=strtol(p,&e,10); if(e==p || v<0 || v>255){ ok=0; break; }
          if(v) n[v]|=1ull<<bit; p=e; if(*p=='+'){ p++; continue; } break; }
        if(ok && i<23){ if(*p!=',') ok=0; else p++; }
      }
      if(ok && *p) ok=0;
      if(ok) break;
      if(!pass){ static int said; if(!said){ said=1; LOG("input: keyboard_map is not valid, using the default keys\n"); } }
    }
    { extern void swr_kb_space_rule(u64*); swr_kb_space_rule(n); }   /* Space: jump in play, confirm in menus */
    memcpy(t,n,sizeof t); snprintf(built,sizeof built,"%s",g_opt_kb_map); ready=1;
  }
  return t[vk&255]; }
static u64 keymap(KeySym ks){ return keymap_vk(x11_vk(ks)); }
/* mouse buttons in keyboard_map (#95), bits as g_mbtn (1 left 2 right 4 middle 8 back 16 forward); a quick click still
   counts (g_kb_mtap, tap_hold) */
static const int MB_VK[5]={1,2,4,5,6};
static int kb_mouse_mask(void){ int m=0; for(int i=0;i<5;i++) if(keymap_vk(MB_VK[i])) m|=1<<i; return m; }

/* one-shot keys act on the first press only, not on auto-repeat */
static long g_once[8];
static int key_once_i(long k, int down){
  long* held=g_once; int i;
  for(i=0;i<8;i++) if(held[i]==k) break;
  if(!down){ if(i<8) held[i]=0; return 0; }
  if(i<8) return 0;
  for(i=0;i<8;i++) if(!held[i]){ held[i]=k; break; }
  return 1; }
static int key_once(KeySym k, int down){ return key_once_i((long)k,down); }
/* the window has the focus again: a key let go while another window had it would have its next press ignored */
static void key_once_sync(void){
  char km[32]; XQueryKeymap(dpy,km);
  for(int i=0;i<8;i++) if(g_once[i]){ unsigned c=XKeysymToKeycode(dpy,(KeySym)g_once[i])&255; if(!(km[c>>3]>>(c&7)&1)) g_once[i]=0; } }

/* the in-game menu (dread_ui/ov.cpp): F1 toggles it; while it is open it takes the keyboard and the mouse */
extern void ov_input_toggle(void); extern void ov_input_key(int ovk, int down); extern void ov_input_char(unsigned c);
extern void ov_input_mouse(float x, float y); extern void ov_input_button(int b, int down); extern void ov_input_wheel(float dy);
extern int ov_is_open(void); extern int ov_pad(unsigned long long phys, int lx, int ly);
static int ovk_from_keysym(KeySym k){
  switch(k){ case XK_Up: return 1; case XK_Down: return 2; case XK_Left: return 3; case XK_Right: return 4; case XK_Return: case XK_KP_Enter: return 5;
    case XK_Escape: return 6; case XK_Tab: return 7; case XK_Prior: return 8; case XK_Next: return 9; case XK_space: return 10; case XK_Home: return 11; case XK_End: return 12; }
  return 0; }
/* SDL key (physical scancode -> Windows key code for keyboard_map; keycode -> the menu's key numbers) */
static int sdl_char_vk(SDL_Keycode key){   /* a character's Windows key code, 0 = none; as X11_VK in x11_vk.h */
    if(key>='a' && key<='z') return 'A'+(int)(key-'a');
    if(key>='A' && key<='Z') return (int)key;
    if(key>='0' && key<='9') return (int)key;
    switch(key){
      case ';': case 0xE7: case 0xC7: return 0xBA;   /* and c-cedilla */
      case '=': return 0xBB; case ',': return 0xBC; case '-': return 0xBD; case '.': return 0xBE; case '/': return 0xBF;
      case '`': return 0xC0; case '[': return 0xDB; case '\\': return 0xDC; case ']': return 0xDD;
      case '\'': case 0xB4: return 0xDE;             /* and the dead acute */
      case '<': return 0xE2; }
    return 0; }
static int sdl_vk(SDL_Scancode sc, SDL_Keycode key){
  /* letters, digits and punctuation follow the layout (keycode), as Windows key codes and x11_vk.h (the Play screen's
     keyboard page) do: AZERTY A is A, QWERTZ Z is Z, and AZERTY's comma is the comma, not the M whose place it has */
  { int vk=sdl_char_vk(key); if(vk) return vk; }
  if(sc>=SDL_SCANCODE_1 && sc<=SDL_SCANCODE_9) return '1'+(int)(sc-SDL_SCANCODE_1);
  if(sc==SDL_SCANCODE_0) return '0';
  /* another printable character: the one it has with Shift (German # is '), as x11_key_sym; without a code for that
     either 0, never the key that sits there on a US keyboard */
  if(key>32 && key<0x100 && key!=0x7F) return sdl_char_vk(sdl3_shift_key(sc));
  if(sc>=SDL_SCANCODE_A && sc<=SDL_SCANCODE_Z) return 'A'+(int)(sc-SDL_SCANCODE_A);
  if(sc>=SDL_SCANCODE_F1 && sc<=SDL_SCANCODE_F12) return 0x70+(int)(sc-SDL_SCANCODE_F1);
  if(sc>=SDL_SCANCODE_F13 && sc<=SDL_SCANCODE_F24) return 0x7C+(int)(sc-SDL_SCANCODE_F13);
  switch(sc){
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 13;
    case SDL_SCANCODE_ESCAPE: return 27;
    case SDL_SCANCODE_BACKSPACE: return 8;
    case SDL_SCANCODE_TAB: return 9;
    case SDL_SCANCODE_SPACE: return 32;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_BACKSLASH: case SDL_SCANCODE_NONUSHASH: return 0xDC;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_NONUSBACKSLASH: return 0xE2;
    case SDL_SCANCODE_CAPSLOCK: return 0x14;
    case SDL_SCANCODE_PRINTSCREEN: return 0x2C;
    case SDL_SCANCODE_SCROLLLOCK: return 0x91;
    case SDL_SCANCODE_PAUSE: return 0x13;
    case SDL_SCANCODE_INSERT: return 0x2D;
    case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_PAGEUP: return 0x21;
    case SDL_SCANCODE_DELETE: return 0x2E;
    case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_PAGEDOWN: return 0x22;
    case SDL_SCANCODE_RIGHT: return 0x27;
    case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_DOWN: return 0x28;
    case SDL_SCANCODE_UP: return 0x26;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x90;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6F;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6A;
    case SDL_SCANCODE_KP_MINUS: return 0x6D;
    case SDL_SCANCODE_KP_PLUS: return 0x6B;
    case SDL_SCANCODE_KP_1: return 0x61; case SDL_SCANCODE_KP_2: return 0x62; case SDL_SCANCODE_KP_3: return 0x63;
    case SDL_SCANCODE_KP_4: return 0x64; case SDL_SCANCODE_KP_5: return 0x65; case SDL_SCANCODE_KP_6: return 0x66;
    case SDL_SCANCODE_KP_7: return 0x67; case SDL_SCANCODE_KP_8: return 0x68; case SDL_SCANCODE_KP_9: return 0x69;
    case SDL_SCANCODE_KP_0: return 0x60; case SDL_SCANCODE_KP_PERIOD: case SDL_SCANCODE_KP_DECIMAL: return 0x6E;
    case SDL_SCANCODE_APPLICATION: return 0x5D;
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return 0x11;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
    case SDL_SCANCODE_LGUI: return 0x5B;
    case SDL_SCANCODE_RGUI: return 0x5C;
    case SDL_SCANCODE_MUTE: return 0xAD;
    case SDL_SCANCODE_VOLUMEUP: return 0xAF;
    case SDL_SCANCODE_VOLUMEDOWN: return 0xAE;
    default: return 0; }
}
static int ovk_from_sdl(SDL_Keycode k){
  switch(k){ case SDLK_UP: return 1; case SDLK_DOWN: return 2; case SDLK_LEFT: return 3; case SDLK_RIGHT: return 4; case SDLK_RETURN: case SDLK_KP_ENTER: return 5;
    case SDLK_ESCAPE: return 6; case SDLK_TAB: return 7; case SDLK_PAGEUP: return 8; case SDLK_PAGEDOWN: return 9; case SDLK_SPACE: return 10;
    case SDLK_HOME: return 11; case SDLK_END: return 12; case SDLK_BACKSPACE: return 13; case SDLK_DELETE: return 14; }
  return 0; }
void backend_request_quit(void){ g_quit=1; }
static void key_down(XKeyEvent* e){
  KeySym k=x11_key_sym(e);
  int once=key_once(k,1);
  if(k==XK_F1){ if(once) ov_input_toggle(); return; }
  if(ov_wants_cursor() && k!=XK_F11){ ov_input_key(ovk_from_keysym(k),1);
    { char c[8]; KeySym ks; int n=XLookupString(e,c,sizeof c,&ks,NULL); if(n==1 && (unsigned char)c[0]>=32) ov_input_char((unsigned char)c[0]); }
    return; }
  if(k==XK_Return && (e->state&Mod1Mask)){ if(once) fullscreen_key(); return; }
  { extern int g_opt_freeze_key; extern void swr_freeze_toggle(const char*);   /* freeze game (#129), Pause by default */
    if(g_opt_freeze_key>7 && x11_vk(k)==g_opt_freeze_key){ if(once) swr_freeze_toggle("key"); return; } }
  { extern int g_opt_photo_key, g_opt_photo_mode; extern int photo_active(void); extern void photo_toggle(const char*);   /* photo mode, F9 by default */
    if(g_opt_photo_key>7 && x11_vk(k)==g_opt_photo_key && (g_opt_photo_mode || photo_active())){ if(once) photo_toggle("key"); return; } }
  switch(k){
    case XK_Escape: if(once){ extern int photo_active(void); extern void photo_toggle(const char*);   /* Esc leaves photo mode */
        if(photo_active()) photo_toggle("Esc"); else { extern void ov_escape(void); ov_escape(); } } return;   /* menu, not an instant quit (#38) */
    case XK_F11: if(once) fullscreen_key(); return;
    case XK_Tab: case XK_ISO_Left_Tab: { extern volatile int g_ff_key_held; g_ff_key_held=1; } if(once){ extern volatile int g_ff_presses; g_ff_presses++; } return;   /* fast forward toggle (fast_forward=1) */
    case XK_F3: if(once) g_shot_req=1; return;
    case XK_F7: if(once) LOG("F7 video recording is only available on Windows\n"); return;
    case XK_F8: if(once){ extern volatile int g_shot8_req; g_shot8_req=1; } return;
    case XK_F5: if(once){ extern void gpu_gl_dump_rts(void); extern void kernel_dump_threads(void); extern __thread FILE* g_log_redirect;
        path_mkdir(SP_LOGS,"captures"); char tp[400]; snprintf(tp,sizeof tp,"%scaptures/threads.txt",path_cwd(SP_LOGS)); FILE* f=fopen(tp,"w");   /* written next to the trace */
        if(f){ g_log_redirect=f; kernel_dump_threads(); g_log_redirect=NULL; fclose(f); }
        kernel_dump_threads(); gpu_gl_dump_rts(); } return;
    case XK_F4: if(once){   /* 60 and back to the player's own cap, this session only (as backend_win32.c, GitHub #20) */
        static int cap=-1; if(cap<0) cap= g_opt_fps==1? 0 : g_opt_fps;
        if(g_opt_fps==1) g_opt_fps=cap; else { cap=g_opt_fps; g_opt_fps=1; }
        char t[300]; if(g_opt_fps==0) snprintf(t,sizeof t,"%s  |  FPS limit: unlimited",g_title); else snprintf(t,sizeof t,"%s  |  FPS limit: %d",g_title,g_opt_fps==1? 60 : g_opt_fps);
        set_title(t); LOG("settings: F4 fps_limit=%d (not saved)\n",g_opt_fps); } return;
  }
  /* a movement key (stick bits 40..47) tapped for less than a frame still moves for one, at caps up to 60 as main.c input_read does for the buttons */
  if(g_opt_fps>0 && g_opt_fps<=60) g_kb_mtap|=keymap(k)&~keys_held&(0xFFull<<40);
  keys_held|=keymap(k); }

static i32 axis(u64 b, int neg, int pos){ return ((b>>pos)&1? 32767:0) - ((b>>neg)&1? 32767:0); }

/* Test-only frame-indexed replay, as backend_win32.c has it (the same route files run on both): SWR_TEST_SCRIPT CSV
   guest_frame,hex_buttons,lx,ly,rx,ry, held until the next row; SWR_TEST_SETENV=FRAME:NAME=VALUE; captures at
   SWR_TEST_CAPTURE_FRAMES (SWR_TEST_CAPTURE_PREFIX-fN); SWR_TEST_EXIT_FRAME. SWR_TEST_PAD_RAW=1: the replayed sticks are
   a controller's readings and go through its dead zones. Inert when unset */
typedef struct { u32 frame; u64 buttons; i32 lx, ly, rx, ry; } TestInput;
static TestInput* test_inputs; static u32 test_n, test_i; static int test_loaded, test_replay;
/* SWR_TEST_SCRIPT_MS=1: the first column is milliseconds since the replay started (the first input poll, right after the
   guest main thread starts) instead of presented frames, as backend_win32.c; SWR_TEST_EXIT_MS ends the run the same way */
static int test_ms; static u64 test_clock_start;
static void test_input_apply(u64* b, i32* lx, i32* ly, i32* rx, i32* ry){
  if(!test_loaded){ test_loaded=1; const char* path=getenv("SWR_TEST_SCRIPT");
    if(path && *path){ FILE* f=fopen(path,"r"); char line[256]; u32 cap=8192;
      if(!f){ WARN("test input: cannot open replay %s\n",path); _exit(2); }
      test_inputs=calloc(cap,sizeof *test_inputs);
      while(fgets(line,sizeof line,f)){ if(line[0]=='#'||line[0]=='\n'||line[0]=='\r') continue; TestInput v={0}; unsigned long long m;
        if(sscanf(line,"%u,%llx,%d,%d,%d,%d",&v.frame,&m,&v.lx,&v.ly,&v.rx,&v.ry)!=6 || test_n==cap){ fclose(f); WARN("test input: invalid replay row\n"); _exit(2); }
        v.buttons=(u64)m; test_inputs[test_n++]=v; }
      fclose(f); test_replay= test_n>0; LOG("test input: frame replay active, %u states\n",test_n); }
    test_clock_start=plat_ns(); if(getenv("SWR_TEST_SCRIPT_MS")) test_ms=1;
    if(path && *path){ LOG("test input clock: start_ns=%llu\n",(unsigned long long)test_clock_start); } }
  extern int swr_test_frames(void); u32 frame=(u32)swr_test_frames();
  { static int done; const char* se; if(!done && (se=getenv("SWR_TEST_SETENV")) && *se){ u32 at=(u32)strtoul(se,NULL,10); const char* kv=strchr(se,':');
      if(!kv) done=1; else if(frame>=at){ char k[64]; const char* eq=strchr(kv+1,'=');
        if(eq && eq-kv-1<64){ memcpy(k,kv+1,eq-kv-1); k[eq-kv-1]=0; setenv(k,eq+1,1); LOG("test: frame %u set %s=%s\n",frame,k,eq+1); } done=1; } } }
  u64 pos= test_ms? (plat_ns()-test_clock_start)/1000000ull : frame;
  if(test_replay){ while(test_i+1<test_n && test_inputs[test_i+1].frame<=pos) test_i++; TestInput* v=&test_inputs[test_i];
    *b=v->buttons; *lx=v->lx; *ly=v->ly; *rx=v->rx; *ry=v->ry;
    { static int raw=-1; if(raw<0) raw= getenv("SWR_TEST_PAD_RAW")!=NULL; if(raw){ stick_dz(lx,ly,0); stick_dz(rx,ry,1); } } }
}
static void test_frame_hooks(void){
  extern u64 gpu_gl_screenshot(const char* path);
  if(!getenv("SWR_TEST_SCRIPT")) return;
  static int configured; static const char* times; static const char* prefix; static u64 next;
  if(!configured){ configured=1; times=getenv("SWR_TEST_CAPTURE_FRAMES"); prefix=getenv("SWR_TEST_CAPTURE_PREFIX"); if(times&&prefix) next=strtoull(times,(char**)&times,10); else times=NULL; }
  extern int swr_test_frames(void); if(times && next && (u64)swr_test_frames()>=next){ char path[1024]; snprintf(path,sizeof path,"%s-f%llu",prefix,(unsigned long long)next);
    LOG("test capture: requested_frame=%llu actual_frame=%d ns=%llu\n",(unsigned long long)next,g_frames,(unsigned long long)plat_ns()); gpu_gl_screenshot(path);
    if(*times==','){ times++; next=strtoull(times,(char**)&times,10); } else { times=NULL; next=0; } }
  static u64 heartbeat; u64 now=plat_ns(); if(!heartbeat || now-heartbeat>=1000000000ull){ heartbeat=now; LOG("test heartbeat: frame=%d fps_limit=%d ns=%llu\n",g_frames,g_opt_fps,(unsigned long long)now); }
  const char* stop=getenv("SWR_TEST_EXIT_FRAME"), *stop_ms=getenv("SWR_TEST_EXIT_MS");
  if((stop && (u64)swr_test_frames()>=strtoull(stop,NULL,10)) || (stop_ms && test_clock_start && (plat_ns()-test_clock_start)/1000000ull>=strtoull(stop_ms,NULL,10))){ LOG("test complete: frame=%d\n",g_frames); extern void save_backup_finish(void); save_backup_finish(); extern void save_hints(void); save_hints(); { extern void gpu_gl_rec_finish(void); gpu_gl_rec_finish(); } log_flush(); fflush(NULL); _exit(0); }
}

/* Mouse free aim, as backend_win32.c: while the mouse button set to l (right by default) is held, the mouse moves a
   virtual left stick, which turns Dread's free aim. It starts centred, the mouse pushes it and it stays where it was
   pushed: ~150 counts at 100% sensitivity swing it from centre to the edge. The other mouse buttons press their
   Switch buttons */
static int g_mb_bit[5]={-2,-2,-2,-2,-2};   /* -2 not parsed yet, -1 none */
void mouse_map_reset(void){ g_mb_bit[0]=-2; }
static void mouse_map(void){
  if(g_mb_bit[0]!=-2) return;
  extern char g_opt_mouse_buttons[]; static const struct { const char* n; int bit; } N[]={{"a",0},{"b",1},{"x",2},{"y",3},
    {"lstick",4},{"rstick",5},{"l",6},{"r",7},{"zl",8},{"zr",9},{"plus",10},{"minus",11}};
  const char* p=g_opt_mouse_buttons;
  for(int i=0;i<5;i++){ char t[16]; int k=0; while(*p==' ') p++; while(*p && *p!=',' && k<15) t[k++]=(char)tolower((unsigned char)*p++); t[k]=0; if(*p==',') p++;
    g_mb_bit[i]=-1; for(size_t j=0;j<sizeof N/sizeof *N;j++) if(!strcmp(t,N[j].n)) g_mb_bit[i]=N[j].bit; } }
int mouse_aim_button(void){ mouse_map(); int m=0; for(int i=0;i<5;i++) if(g_mb_bit[i]==6) m|=1<<i; return m&~kb_mouse_mask(); }   /* the mouse buttons set to l (not ones keyboard_map uses) */
/* test only: SWR_TEST_MOUSE="FRAME:DX,DY,BUTTONS;..." adds that movement at that guest frame and holds those buttons
   (hex, 1 left 2 right 4 middle) from there to the next entry */
static void mouse_test(double* dx, double* dy, int* btn){
  static const char* s; static int init, held; if(!init){ init=1; s=getenv("SWR_TEST_MOUSE"); }
  if(!s) return;
  while(*s){ char* e; long f=strtol(s,&e,10); if(e==s || *e!=':' || g_frames<f) break;
    long x=strtol(e+1,&e,10); if(*e==',') e++; long y=strtol(e,&e,10); if(*e==',') e++; long b=strtol(e,&e,16);
    *dx+=x; *dy+=y; held=(int)b; s= *e==';'? e+1 : e; }
  *btn|=held; }
/* a tap shorter than a game frame still presses its button for 25 ms (it was one poll, and polls can be 4 ms apart) */
static u64 tap_hold(u64 tapped, u64* held, u64* until){
  u64 now=plat_ns(); if(tapped){ *held|=tapped; *until=now+25000000ull; } else if(now>*until) *held=0;
  return *held; }
/* the way the left stick or the movement keys are pushed, 0 = not */
static int stick_way(i32 x, i32 y){ return (x>16000)-(x<-16000)+3*((y>16000)-(y<-16000)); }
static void mouse_apply(u64* b, i32* lx, i32* ly){
  extern int g_opt_mouse_aim, g_opt_mouse_sens, g_opt_mouse_toggle;
  static u64 tap, tap_until;
  double dx=g_mdx, dy=g_mdy; int btn=g_mbtn|(int)tap_hold((u64)g_mtap,&tap,&tap_until); g_mdx=g_mdy=0; g_mtap=0;
  static float vx, vy; static int was, pway; extern int swr_game_menu(void);
  mouse_test(&dx,&dy,&btn);
  btn&=~kb_mouse_mask();   /* those act as keys (mouse_button) */
  int menu=swr_game_menu();   /* the game's menus: the mouse buttons stay buttons, nothing aims, so the movement keys pick (#179) */
  if(((menu || !g_opt_mouse_toggle) && g_aim_on) || (!g_opt_mouse_aim && (was || g_aim_on))){   /* a toggled aim ends there, and with its setting */
    g_aim_on=0; if(g_use_sdl) sdl_capture(0); else if(dpy) XUngrabPointer(dpy,CurrentTime); }
  if(!g_opt_mouse_aim){ was=0; return; }
  mouse_map();
  if(g_opt_mouse_toggle && !menu){ btn&=~mouse_aim_button(); if(g_aim_on) btn|=mouse_aim_button(); }   /* l held while aiming is on */
  for(int i=0;i<5;i++) if((btn>>i&1) && g_mb_bit[i]>=0) *b|=1ull<<g_mb_bit[i];
  int aiming= !menu && (btn & mouse_aim_button());
  if(aiming){
    int way=stick_way(*lx,*ly); if(!was || (way && way!=pway)) vx=vy=0; pway=way;   /* a movement key pressed now aims, until the mouse moves again (#179) */
    float s=(float)g_opt_mouse_sens/100.0f/150.0f;
    vx+=(float)dx*s; vy-=(float)dy*s;   /* screen y is down, the stick's up */
    float m=sqrtf(vx*vx+vy*vy); if(m>1.0f){ vx/=m; vy/=m; m=1.0f; }
    if(m>=0.25f){ *lx=(i32)(vx/m*32767.0f); *ly=(i32)(vy/m*32767.0f); }   /* aimed: full tilt that way; not yet: the stick and the movement keys as they are */
    { static int said; if(!said){ said=1; LOG("input: mouse free aim in use\n"); } } }
  was=aiming; }

/* ---------------------------------------------------------------- SDL window events (Wayland/X11, both renderers) */
static void sdl_key_down(const SDL_KeyboardEvent* e){
  SDL_Keycode k=e->key; int vk=sdl_vk(e->scancode,k), once=key_once_i((long)k,1);
  if(k==SDLK_F1){ if(once) ov_input_toggle(); return; }
  if(ov_wants_cursor() && k!=SDLK_F11){ ov_input_key(ovk_from_sdl(k),1); return; }
  if((k==SDLK_RETURN || k==SDLK_KP_ENTER) && (e->mod & SDL_KMOD_LALT)){ if(once) fullscreen_key(); return; }
  { extern int g_opt_freeze_key; extern void swr_freeze_toggle(const char*);
    if(g_opt_freeze_key>7 && vk==g_opt_freeze_key){ if(once) swr_freeze_toggle("key"); return; } }
  { extern int g_opt_photo_key, g_opt_photo_mode; extern int photo_active(void); extern void photo_toggle(const char*);
    if(g_opt_photo_key>7 && vk==g_opt_photo_key && (g_opt_photo_mode || photo_active())){ if(once) photo_toggle("key"); return; } }
  switch(k){
    case SDLK_ESCAPE: if(once){ extern int photo_active(void); extern void photo_toggle(const char*);
        if(photo_active()) photo_toggle("Esc"); else { extern void ov_escape(void); ov_escape(); } } return;
    case SDLK_F11: if(once) fullscreen_key(); return;
    case SDLK_TAB: { extern volatile int g_ff_key_held; g_ff_key_held=1; } if(once){ extern volatile int g_ff_presses; g_ff_presses++; } return;
    case SDLK_F3: if(once) g_shot_req=1; return;
    case SDLK_F7: if(once) LOG("F7 video recording is only available on Windows\n"); return;
    case SDLK_F8: if(once){ extern volatile int g_shot8_req; g_shot8_req=1; } return;
    case SDLK_F5: if(once){ extern void gpu_gl_dump_rts(void); extern void kernel_dump_threads(void); extern __thread FILE* g_log_redirect;
        path_mkdir(SP_LOGS,"captures"); char tp[400]; snprintf(tp,sizeof tp,"%scaptures/threads.txt",path_cwd(SP_LOGS)); FILE* f=fopen(tp,"w");
        if(f){ g_log_redirect=f; kernel_dump_threads(); g_log_redirect=NULL; fclose(f); }
        kernel_dump_threads(); gpu_gl_dump_rts(); } return;
    case SDLK_F4: if(once){ static int cap=-1; if(cap<0) cap= g_opt_fps==1? 0 : g_opt_fps;
        if(g_opt_fps==1) g_opt_fps=cap; else { cap=g_opt_fps; g_opt_fps=1; }
        char t[300]; if(g_opt_fps==0) snprintf(t,sizeof t,"%s  |  FPS limit: unlimited",g_title); else snprintf(t,sizeof t,"%s  |  FPS limit: %d",g_title,g_opt_fps==1? 60 : g_opt_fps);
        set_title(t); LOG("settings: F4 fps_limit=%d (not saved)\n",g_opt_fps); } return;
  }
  if(g_opt_fps>0 && g_opt_fps<=60) g_kb_mtap|=keymap_vk(vk)&~keys_held&(0xFFull<<40);
  keys_held|=keymap_vk(vk); }
static void sdl_key_up(const SDL_KeyboardEvent* e){
  SDL_Keycode k=e->key; int vk=sdl_vk(e->scancode,k);
  key_once_i((long)k,0);
  if(k==SDLK_TAB){ extern volatile int g_ff_key_held; g_ff_key_held=0; }
  keys_held&=~keymap_vk(vk);
  if(ov_wants_cursor()) ov_input_key(ovk_from_sdl(k),0); }
static void ov_text_utf8(const char* t){
  const unsigned char* p=(const unsigned char*)t;
  while(p && *p){ unsigned c, n=0;
    if(*p<0x80){ c=*p++; }
    else if((*p&0xE0)==0xC0){ c=p[0]&0x1F; n=2; }
    else if((*p&0xF0)==0xE0){ c=p[0]&0x0F; n=3; }
    else if((*p&0xF8)==0xF0){ c=p[0]&0x07; n=4; }
    else { p++; continue; }
    if(n){ int ok=1;
      for(unsigned i=1;i<n;i++){ if((p[i]&0xC0)!=0x80){ ok=0; break; } c=(c<<6)|(p[i]&0x3F); }
      if(!ok){ p++; continue; }
      if((n==2 && c<0x80) || (n==3 && c<0x800) || (n==4 && c<0x10000) || c>0x10FFFF || (c>=0xD800 && c<=0xDFFF)){ p+=n; continue; }
      p+=n; }
    ov_input_char(c); } }
static void sdl_poll_events(void){
  if(!g_use_sdl || !g_sdl_win) return;
  SDL_Event e;
  while(sdl3_poll_event(&e)){
    switch(e.type){
      case SDL_EVENT_QUIT: LOG("window: quit requested\n"); g_quit=1; break;
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED: if(!g_sdl_id || e.window.windowID==g_sdl_id){ LOG("window: closed by the user\n"); g_quit=1; } break;
      case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: case SDL_EVENT_WINDOW_RESIZED:
        if(g_sdl_id && e.window.windowID && e.window.windowID!=g_sdl_id) break;
        __atomic_store_n(&g_sdl_size_evt,1,__ATOMIC_RELAXED);   /* fall through to update the size */
      case SDL_EVENT_WINDOW_SHOWN:
        if(g_sdl_id && e.window.windowID && e.window.windowID!=g_sdl_id) break;
        { int w=0, h=0; if(sdl3_window_size(g_sdl_win,&w,&h)){ if(w>0) g_ww=w; if(h>0) g_wh=h; } } break;
      case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: if(g_sdl_id && e.window.windowID && e.window.windowID!=g_sdl_id) break;
        g_fullscreen=1; break;
      case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: if(g_sdl_id && e.window.windowID && e.window.windowID!=g_sdl_id) break;
        g_fullscreen=0; break;
      case SDL_EVENT_WINDOW_FOCUS_GAINED: if(g_sdl_id && e.window.windowID && e.window.windowID!=g_sdl_id) break;
        g_focus=1; g_focus_fz=1; { static int n; if(n++<40) LOG("window: focus in (SDL)\n"); } break;
      case SDL_EVENT_WINDOW_FOCUS_LOST: if(g_sdl_id && e.window.windowID && e.window.windowID!=g_sdl_id) break;
        { static int n; if(n++<40) LOG("window: focus out (SDL)\n"); }
        { extern volatile int g_ff_key_held; g_ff_key_held=0; }
        keys_held=g_kb_mtap=0; g_mbtn=g_mtap=g_aim_on=0; g_mdx=g_mdy=0; g_focus=0; g_focus_fz=0; g_mlast=0; memset(g_once,0,sizeof g_once); sdl_capture(0); break;
      case SDL_EVENT_WINDOW_HDR_STATE_CHANGED: if(!g_sdl_id || !e.window.windowID || e.window.windowID==g_sdl_id){
          sdl_hdr_refresh(); } break;   /* sdl_hdr_check decides whether the swapchain changes */
      case SDL_EVENT_WINDOW_DISPLAY_CHANGED: if(!g_sdl_id || !e.window.windowID || e.window.windowID==g_sdl_id){
          sdl_hdr_refresh(); } break;
      case SDL_EVENT_KEY_DOWN: if(g_sdl_id && e.key.windowID && e.key.windowID!=g_sdl_id) break;
        g_kbm_press=1; sdl_key_down(&e.key); break;
      case SDL_EVENT_KEY_UP: if(g_sdl_id && e.key.windowID && e.key.windowID!=g_sdl_id) break; sdl_key_up(&e.key); break;
      case SDL_EVENT_TEXT_INPUT: if(e.text.windowID && g_sdl_id && e.text.windowID!=g_sdl_id) break; ov_text_utf8(e.text.text); break;
      case SDL_EVENT_MOUSE_MOTION: if(g_sdl_id && e.motion.windowID && e.motion.windowID!=g_sdl_id) break;
        ov_input_mouse(e.motion.x,e.motion.y);
        if(g_focus){ g_mdx+=e.motion.xrel; g_mdy+=e.motion.yrel;
          { static int said; if(!said && (g_mdx || g_mdy)){ said=1; LOG("input: first mouse movement seen (SDL)\n"); } } }
        break;
      case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
        if(g_sdl_id && e.button.windowID && e.button.windowID!=g_sdl_id) break;
        { unsigned bt= e.button.button==SDL_BUTTON_LEFT? 1 : e.button.button==SDL_BUTTON_MIDDLE? 2 : e.button.button==SDL_BUTTON_RIGHT? 3 :
                       e.button.button==SDL_BUTTON_X1? 8 : e.button.button==SDL_BUTTON_X2? 9 : 0;
          ov_input_mouse(e.button.x,e.button.y);
          if(bt){ mouse_button(bt,e.button.down); if(e.button.down) g_kbm_press=1;
            if(bt==1 || bt==3) ov_input_button(bt==1? 0 : 1, e.button.down); } }
        break;
      case SDL_EVENT_MOUSE_WHEEL: if(g_sdl_id && e.wheel.windowID && e.wheel.windowID!=g_sdl_id) break;
        { float dy=e.wheel.y; if(e.wheel.direction==SDL_MOUSEWHEEL_FLIPPED) dy=-dy;
          if(dy!=0) ov_input_wheel(dy); } break;
      default: break;
    }
  }
}

/* focus events in the log (the first 40): gamescope / Game Mode and window managers differ in what they send */
static void focus_log(XFocusChangeEvent* f){ static int n; if(n++<40) LOG("window: focus %s (mode %d, detail %d)\n",f->type==FocusIn? "in" : "out",f->mode,f->detail); }
void video_poll(void){
  { int r=g_fs_req; if(r>=0){ g_fs_req=-1; set_fullscreen(r); } }
  cursor_sync();
  if(g_use_sdl){ sdl_poll_events(); if(sdl_hdr_check(plat_ns(),0)) __atomic_add_fetch(&g_sdl_gen,1,__ATOMIC_RELAXED);
    sdl_text_sync(); backend_present_pump(); }
  else while(XPending(dpy)){ XEvent e; XNextEvent(dpy,&e);
    if(e.type==KeyPress){ g_kbm_press=1; key_down(&e.xkey); }
    else if(e.type==KeyRelease){ KeySym k=x11_key_sym(&e.xkey); key_once(k,0);
      if(k==XK_Tab || k==XK_ISO_Left_Tab){ extern volatile int g_ff_key_held; g_ff_key_held=0; } keys_held&=~keymap(k); if(ov_wants_cursor()) ov_input_key(ovk_from_keysym(k),0); }
    else if(e.type==MotionNotify){ ov_input_mouse((float)e.xmotion.x,(float)e.xmotion.y);
      if(!xi_opcode){ if(g_mlast){ g_mdx+=e.xmotion.x-g_mlx; g_mdy+=e.xmotion.y-g_mly; } g_mlx=e.xmotion.x; g_mly=e.xmotion.y; g_mlast=1;
        { static int said; if(!said && (g_mdx || g_mdy)){ said=1; LOG("input: first mouse movement seen (cursor)\n"); } } } }
    else if(e.type==GenericEvent) xi_event(&e);
    else if(e.type==ButtonPress || e.type==ButtonRelease){ unsigned bt=e.xbutton.button; ov_input_mouse((float)e.xbutton.x,(float)e.xbutton.y);
      mouse_button(bt,e.type==ButtonPress); if(e.type==ButtonPress) g_kbm_press=1;
      if(bt==1 || bt==3) ov_input_button(bt==1? 0 : 1, e.type==ButtonPress); else if(e.type==ButtonPress && (bt==4 || bt==5)) ov_input_wheel(bt==4? 1.0f : -1.0f); }
    else if(e.type==FocusIn){ g_focus=1; g_focus_fz=1; key_once_sync(); focus_log(&e.xfocus); }
    else if(e.type==FocusOut){ focus_log(&e.xfocus);
      if(e.xfocus.mode!=NotifyGrab && e.xfocus.detail!=NotifyInferior) g_focus_fz=0;   /* not for a keyboard grab (a window switcher's) or a child window */
      extern volatile int g_ff_key_held; g_ff_key_held=0; keys_held=g_kb_mtap=0; g_mbtn=g_mtap=g_aim_on=0; g_mdx=g_mdy=0; g_focus=0; g_mlast=0; XUngrabPointer(dpy,CurrentTime); }
    else if(e.type==ConfigureNotify){ g_ww=e.xconfigure.width>0? e.xconfigure.width : 1; g_wh=e.xconfigure.height>0? e.xconfigure.height : 1; }
    else if(e.type==ClientMessage && (Atom)e.xclient.data.l[0]==wm_delete){ LOG("window: closed by the user\n"); g_quit=1; } }
  static u64 tap, tap_until;
  u64 k=keys_held|tap_hold(g_kb_mtap,&tap,&tap_until), b=0; g_kb_mtap=0;
  { extern u64 swr_kb_space(u64); k=swr_kb_space(k); }
  i32 lx=axis(k,40,42), ly=axis(k,43,41), rx=axis(k,44,46), ry=axis(k,47,45);
  int full= (lx||ly? 1 : 0)|(rx||ry? 2 : 0);   /* sticks pushed by keys or the mouse (g_stick_full, svc_hid.c) */
  pad_poll(&b,&lx,&ly,&rx,&ry);
  u64 phys=b; i32 plx=lx, ply=ly; b&=~(1ull<<30);
  int fz_latch;
  { /* freeze on focus / controller loss (main.c): player 1's controller = the open SDL pad; a button or a stick pushed
       out is a controller press */
    extern int swr_autofreeze_poll(int,int,int,int);
    static u64 pb; static int ps; u64 bb=phys&(0xFFFFull|(1ull<<30)); int st= abs(lx)>16000 || abs(ly)>16000 || abs(rx)>16000 || abs(ry)>16000;
    int pressed= (g_kbm_press? 1 : 0) | ((bb&~pb) || (st && !ps)? 2 : 0); g_kbm_press=0; pb=bb; ps=st;
    fz_latch=swr_autofreeze_poll(g_focus_fz,g_sdl_ok? pad_here() : -1,pressed,(k&0xFF000000FFFFull) || g_mbtn || bb || st); }
  { extern void prompts_input_seen(int); extern int g_opt_mouse_aim;   /* the device in use, for the prompts' keys or buttons (#94) */
    if((k&0xFF000000FFFFull) || (g_opt_mouse_aim && g_mbtn)) prompts_input_seen(1);
    else if((phys&0xFFFF) || abs(lx)>12000 || abs(ly)>12000 || abs(rx)>12000 || abs(ry)>12000) prompts_input_seen(0); }
  b=swr_pad_remap(b)|(k&0xFFFFull);
  /* stick-as-button bits 16..23 */
  if(lx<-16000) b|=1ull<<16; if(ly>16000) b|=1ull<<17; if(lx>16000) b|=1ull<<18; if(ly<-16000) b|=1ull<<19;
  if(rx<-16000) b|=1ull<<20; if(ry>16000) b|=1ull<<21; if(rx>16000) b|=1ull<<22; if(ry<-16000) b|=1ull<<23;
  /* test input: --press=hex --press_at=ms, or --script=ms:hex,ms:hex,... */
  u64 el=(plat_ns()-g_start)/1000000ull;
  if(g_press && el>=g_press_at && el<g_press_at+g_press_len) b|=g_press;
  if(g_script[0]){ const char* p=g_script; while(*p){ u64 t=strtoull(p,(char**)&p,10); if(*p!=':') break; p++; u64 m=strtoull(p,(char**)&p,16); if(el>=t && el<t+g_press_len) b|=m; if(*p==',') p++; } }
  test_input_apply(&b,&lx,&ly,&rx,&ry);
  { extern u64 swr_menu_buttons(u64); b=swr_menu_buttons(b); }   /* menu_buttons=swap (main.c), after the test replay like a player's own presses */
  if(test_replay){ phys=b; plx=lx; ply=ly; full=0; }   /* tests drive the menu with the replayed buttons */
  if(!g_focus && !test_replay){ phys=0; plx=ply=0; }   /* in the background: the controller cannot open or drive the menu (two instances, one pad) */
  { extern void ov_pad_rs(int ry); ov_pad_rs(g_focus || test_replay ? ry : 0); }   /* the right stick scrolls the menu's panes */
  if(ov_pad(phys,plx,ply)){ b=0; lx=ly=rx=ry=0; }   /* the menu has the controller (and the game neutral input) */
  int photo_on=0;
  { extern int photo_input(u64,int,int,int,int);   /* photo.c: photo mode takes the controls (the game gets none) */
    if(photo_input(ov_is_open()? 0 : b|(phys&(1ull<<30)),lx,ly,rx,ry)){ b=0; lx=ly=rx=ry=0; photo_on=1; } }
  i32 sx=lx, sy=ly;
  if(!ov_wants_cursor()) mouse_apply(&b,&lx,&ly); else { g_mtap=0; g_mdx=g_mdy=0; }   /* the menu uses the mouse itself while open; its movement is not aim afterwards */
  gyro_apply(&b,&lx,&ly,ov_is_open() || photo_on);   /* gyro aim (gyro.c), after the mouse */
  if(lx!=sx || ly!=sy) full|=1;
  { static int was; int o=ov_wants_cursor(); if(o!=was){ was=o; extern int g_opt_mouse_aim, g_opt_mouse_toggle;   /* the pointer is free for the menu (#99), then aims again */
      if(g_use_sdl){
        if(o) sdl_capture(0);
        else if(g_opt_mouse_aim && g_opt_mouse_toggle && g_aim_on && g_focus) sdl_capture(1);
      } else {
        if(o) XUngrabPointer(dpy,CurrentTime);
        else if(g_opt_mouse_aim && g_opt_mouse_toggle && g_aim_on && g_focus) XGrabPointer(dpy,win,False,ButtonPressMask|ButtonReleaseMask|PointerMotionMask,GrabModeAsync,GrabModeAsync,win,None,CurrentTime);
      }
      cursor_sync(); } }
  { extern u64 skip_hold_filter(u64); if(!ov_is_open()) b=skip_hold_filter(b); }   /* main.c: hold - to skip a cutscene */
  { extern unsigned long long ov_hold_filter(unsigned long long); b=ov_hold_filter(b); }   /* dread_ui/ov.cpp: a plugin's "hold (-) to accept" takes its button */
  { extern int plugins_input(PadState*);   /* plugin/plugin.c: code mods filter or take the input (a chat line open) */
    PadState t={b,lx,ly,rx,ry,0,0,0}; if(plugins_input(&t)){ b=0; lx=ly=rx=ry=0; } else { b=t.buttons; lx=t.lx; ly=t.ly; rx=t.rx; ry=t.ry; } }
  if(fz_latch){ b=0; lx=ly=rx=ry=0; }   /* the press that ended a controller freeze stays out of the game until let go */
  { extern int g_stick_full; g_stick_full=full; }
  g_pad.buttons=b; g_pad.lx=lx; g_pad.ly=ly; g_pad.rx=rx; g_pad.ry=ry;
  { extern volatile u64 g_cheat_keys; g_cheat_keys=b; }   /* cheats.c keypress conditions: the buttons the game gets, after every filter (menu, plugins, a window in the background) */
}

void frontend_frame(void){
  extern u64 gpu_gl_screenshot(const char* path);
  test_frame_hooks();
  if(g_shot_req){ g_shot_req=0; char p[300]; time_t now=time(NULL); struct tm t; localtime_r(&now,&t); path_mkdir(SP_LOGS,"captures");
    snprintf(p,sizeof p,"%scaptures/screenshot_%04d%02d%02d_%02d%02d%02d",path_cwd(SP_LOGS),t.tm_year+1900,t.tm_mon+1,t.tm_mday,t.tm_hour,t.tm_min,t.tm_sec); gpu_gl_screenshot(p); }
  u64 el=plat_ns()-g_start;
  if((g_maxframes>=0 && g_frames>=g_maxframes) || (g_seconds && el>=(u64)g_seconds*1000000000ull)){
    u64 h=gpu_gl_screenshot(g_shot[0]? g_shot : NULL);
    fprintf(stderr,"\nframes=%d hash=%016llx\n",g_frames,(unsigned long long)h);
    extern void save_backup_finish(void); save_backup_finish(); extern void save_hints(void); save_hints(); { extern void gpu_gl_rec_finish(void); gpu_gl_rec_finish(); } log_flush(); fflush(NULL); _exit(0); }
}

int backend_glq_ok(void){ return 1; }   /* GL calls go through glq */

/* Play screen / first-run setup (dread_ui/fe.cpp, in its own window) before the game starts (main.c). 0 = go on with the
   game, 1 = quit. Skipped for test runs and --no-launcher, as backend_win32.c does; builds without it link stub_fe.c */
extern int fe_should_show(int argc, char** argv, const char* exedir, const char* exename); extern int fe_run(void* hwnd);
int backend_frontend(int argc, char** argv, const char* exedir, const char* exename){
  if(!getenv("SWR_FE_TEST") && (getenv("SWR_TEST_SCRIPT") || getenv("SWR_TEST_EXIT_FRAME") || getenv("SWR_TEST_RECORD"))) return 0;
  for(int i=1;i<argc;i++) if(!strcmp(argv[i],"--no-launcher") || !strncmp(argv[i],"--seconds=",10) || !strncmp(argv[i],"--frames=",9)) return 0;   /* timed runs are tests */
  if(!fe_should_show(argc,argv,exedir,exename)) return 0;
  return fe_run(NULL); }

/* plugin API window_focused (plugin.c): the window has the keyboard focus (FocusIn / FocusOut) */
int backend_window_focused(void){ return g_focus; }
