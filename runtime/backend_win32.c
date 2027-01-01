/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* win32 backend: window, WGL, keyboard, XInput.
   F1 menu  F3 screenshot  F4 fps limit  F11 fullscreen  Esc quit
   The same window first shows the Play screen / setup (dread_ui/fe.cpp, Direct3D 11, no pixel format), then the game. */
#include "rt.h"
#include <math.h>
#include <ctype.h>
#include "pad_remap.h"
#include <windows.h>
#include <tlhelp32.h>   /* gl_driver_threads */
#include <mmsystem.h>  /* timeBeginPeriod (windows.h leaves it out with WIN32_LEAN_AND_MEAN) */

static HWND g_hwnd; static HDC g_hdc; static HGLRC g_ctx, g_wctx;
static volatile LONG g_kbm_press;   /* keys and clicks that went down (wndproc), for swr_autofreeze_poll */
static volatile int g_app_active=1;   /* WM_ACTIVATEAPP: the in-game menu takes the controller only while the window is active */
static int vkp_hdr_check(void);   /* vk_present.inc: hdr=1 with OpenGL -> Vulkan presentation */
static HWND g_glwnd; static int g_want_vk;   /* renderer=vulkan: GL renders on the hidden g_glwnd, Vulkan presents on g_hwnd */
static int g_mraw=1, g_mraw_miss;   /* free aim: relative raw mouse input comes (mouse_cursor_moved) */
static volatile int g_ww=1280, g_wh=720; static u64 keys_held,keys_tapped;static int test_tap_sample; static int g_fullscreen=0, g_want_fs=1;
static WINDOWPLACEMENT g_wp={sizeof(WINDOWPLACEMENT)};
/* test: SWR_TEST_WINDOW_AT=x,y creates the windows at that desktop position, so OpenGL starts on the GPU of that monitor (OpenGL always uses the GPU driving the window's screen) */
static int test_window_at(int* x, int* y){ const char* e=getenv("SWR_TEST_WINDOW_AT"); return e && sscanf(e,"%d,%d",x,y)==2; }

static int g_seconds=0; static char g_shot[1024]; static u64 g_start; static volatile int g_shot_req;
static char g_script[8192];
static HANDLE g_ready;
static volatile int g_fe_mode;   /* the front end owns the window (its messages go to fe_wndproc) */
static HANDLE g_fe_done, g_video_go; static int g_fe_result, g_win_started;
static HWND g_fe_hwnd;
/* mouse free aim: raw movement since the last poll (WM_INPUT, any thread adds, the input thread takes), and the buttons
   held (1 left, 2 right, 4 middle, 8 back, 16 forward) */
static volatile LONG g_mdx, g_mdy, g_mbtn;
static volatile LONG g_mtap, g_aim_on;   /* buttons pressed since the last poll (a touchpad tap presses and releases at once); mouse_aim_toggle: aiming */   /* the front end's window, retired at Play (its messages go to DefWindowProc) */
#define PAD_HOME (1ull<<30)   /* Home / Guide / PS: physical only, opens the in-game menu, never reaches the game */
extern int g_opt_fps;

static int g_ls_mode=0; static char g_ls_path[1024];

void backend_ini(const char* k, const char* v){
  if(!strcmp(k,"fullscreen")) g_want_fs=atoi(v);
  else if(!strcmp(k,"lossless_scaling")) g_ls_mode=atoi(v);
  else if(!strcmp(k,"lossless_path")) strncpy(g_ls_path,v,1023);
  else if(!strcmp(k,"seconds")) g_seconds=atoi(v);
  else if(!strcmp(k,"shot")) strncpy(g_shot,v,1023);
  else if(!strcmp(k,"script")) {strncpy(g_script,v,sizeof g_script-1);g_script[sizeof g_script-1]=0;}
  else if(!strcmp(k,"renderer")){ extern int g_amd_test; extern const char* g_amd_test_renderer; if(g_amd_test) v=g_amd_test_renderer; g_want_vk= !strcmp(v,"vulkan"); extern void snxvk_ini(const char*); snxvk_ini(v); }   /* vulkan_native: snxvk_glue.c */
}

/* a status after the window title (shader pre-build progress); NULL restores the title */
static void backend_status_win(const char* s){ if(!g_hwnd) return; char* c=NULL; if(s){ size_t n=strlen(s)+1; c=malloc(n); if(!c) return; memcpy(c,s,n); }
  if(!PostMessageA(g_hwnd,WM_APP+10,0,(LPARAM)c)) free(c); }
void backend_ff_status(int on, int speed){ if(g_hwnd) PostMessageA(g_hwnd,WM_APP+9,(WPARAM)on,(LPARAM)speed); }
int video_has_gl(void){ return 1; }

int g_crash_report_wanted;   /* the player chose to report the crash: fatal() starts --crash-report after the log is written (main.c) */
/* the message's buttons named for what they do: a hook of this thread's alone, gone once the box is up */
static HHOOK g_box_hook;
static LRESULT CALLBACK box_labels(int code, WPARAM w, LPARAM l){
  if(code==HCBT_ACTIVATE && GetDlgItem((HWND)w,IDYES)){ SetDlgItemTextA((HWND)w,IDYES,"Report it"); SetDlgItemTextA((HWND)w,IDNO,"Start again"); SetDlgItemTextA((HWND)w,IDCANCEL,"Close");
    HHOOK h=g_box_hook; g_box_hook=NULL; if(h) UnhookWindowsHookEx(h); return 0; }
  return CallNextHookEx(NULL,code,w,l); }
/* Native Vulkan can't start. 1 = go on with OpenGL. Where that is AMD's OpenGL driver, which crashes for many players, only
   when the player says so; else the game ends here */
int backend_gpu_amd(void);
int backend_vk_failed(const char* why){
  if(!backend_gpu_amd()) return 1;
  extern int crash_quiet(void), crash_test_answer(void);
  LOG("vulkan_native: %s. OpenGL would run in AMD's driver, which crashes on many PCs: not used without asking\n",why); log_flush();
  if(!crash_quiet() && !crash_test_answer()){
    HWND own=g_hwnd; UINT top=0; if(g_fe_hwnd && g_fe_hwnd==g_hwnd){ ShowWindowAsync(g_fe_hwnd,SW_HIDE); own=NULL; top=MB_TOPMOST; }   /* as win_fatal_box */
    if(MessageBoxA(own,"Native Vulkan could not start on this graphics card.\n\nRestarting the PC or updating the graphics driver may help. Metroid Dread.log has the details.\n\n"
        "Start with OpenGL this time? On many Radeon cards the game crashes with it.\n(On the Play screen, Graphics > Renderer sets it for good.)",
        "Metroid Dread",MB_YESNO|MB_DEFBUTTON2|MB_ICONWARNING|MB_SETFOREGROUND|top)==IDYES){ LOG("vulkan_native: the player chose OpenGL for this start\n"); return 1; }
    log_flush(); fflush(NULL); TerminateProcess(GetCurrentProcess(),1); }
  fatal("Native Vulkan could not start on this graphics card. Update the graphics driver, or choose OpenGL on the Play screen (Graphics > Renderer).");
  return 0; }

void win_fatal_box(const char* msg){ extern int crash_quiet(void), crash_offer(const char** text), crash_test_answer(void), g_crash_restart_wanted;
  const char* again=NULL; int offer=crash_offer(&again), ta=crash_test_answer();
  if(ta){ g_crash_report_wanted= ta==1; g_crash_restart_wanted= offer && ta==2; return; }   /* tests: answered without the box */
  if(crash_quiet()) return;
  /* before the game's window exists (the Play screen's window waits for it, owned by the window thread): the box gets
     no owner, stays on top and the frozen Play screen goes. Owned by that window from this thread, the two threads
     shared one input queue and the Play screen window could stop answering: Windows then closed the game (#136) */
  HWND own=g_hwnd; UINT top=0; if(g_fe_hwnd && g_fe_hwnd==g_hwnd){ ShowWindowAsync(g_fe_hwnd,SW_HIDE); own=NULL; top=MB_TOPMOST; }
#ifdef SWR_HAVE_FRONTEND
  if(offer){
    char m[4900]; snprintf(m,sizeof m,"%s\n\nPlease report it on GitHub so it can be fixed.\n\nReport it: the logs are packed into a zip, its folder opens, and a new GitHub issue opens in your browser with what is known filled in; drag the zip into it. After that the game can start again.\n%s\nClose: just close the game.",msg,again);
    g_box_hook=SetWindowsHookExA(WH_CBT,box_labels,NULL,GetCurrentThreadId());
    if(!g_box_hook) snprintf(m,sizeof m,"%s\n\nPlease report it on GitHub so it can be fixed.\n\nYes: report it (the logs are packed, and a new GitHub issue opens in your browser).\nNo: %s\nCancel: just close the game.",msg,again);
    int r=MessageBoxA(own,m,"Metroid Dread - the game stopped",MB_YESNOCANCEL|MB_ICONERROR|MB_SETFOREGROUND|top);
    if(g_box_hook){ UnhookWindowsHookEx(g_box_hook); g_box_hook=NULL; }
    if(r==IDYES) g_crash_report_wanted=1; else if(r==IDNO) g_crash_restart_wanted=1;
    return; }
  char m[4700]; snprintf(m,sizeof m,"%s\n\nPlease report it on GitHub so it can be fixed.\n\nYes: the logs are packed into a zip, its folder opens, and a new GitHub issue opens in your browser with what is known filled in; drag the zip into it.\nNo: just close the game.",msg);
  if(MessageBoxA(own,m,"Metroid Dread - the game stopped",MB_YESNO|MB_ICONERROR|MB_SETFOREGROUND|top)==IDYES) g_crash_report_wanted=1;
#else
  if(offer){ char m[4700]; snprintf(m,sizeof m,"%s\n\n%s\n\nStart again now?",msg,again); if(MessageBoxA(own,m,"Metroid Dread",MB_YESNO|MB_ICONERROR|MB_SETFOREGROUND|top)==IDYES) g_crash_restart_wanted=1; return; }
  MessageBoxA(own,msg,"Metroid Dread",MB_OK|MB_ICONERROR|top);
#endif
}

/* Laptops with two graphics chips: ask NVIDIA's driver to run this program on the GeForce. Without it OpenGL runs on the
   processor's own graphics, which drives the screen: slower, and on a Radeon in AMD's OpenGL driver, which crashes (#155:
   Radeon 780M + RTX 4050). The driver looks for this name among the EXE's exports; PCs with one card are not affected.
   AMD's counterpart (AmdPowerXpressRequestHighPerformance) is left out on purpose: it would move OpenGL from working
   Intel graphics to a Radeon and AMD's OpenGL driver. Native Vulkan picks the faster card itself */
__declspec(dllexport) unsigned long NvOptimusEnablement=1;

/* PC with cards of two makers: which one OpenGL gets is up to Windows and the drivers, so make a context on a window of
   its own and ask. On its own thread, so nothing of the caller's (current context, windows) changes */
static void set_pixel_format(HDC dc); static void dpi_aware(void);
static char g_probe_vendor[64], g_probe_name[128];
static DWORD WINAPI gl_probe_thread(LPVOID arg){ (void)arg;
  WNDCLASSA wc; memset(&wc,0,sizeof wc); wc.style=CS_OWNDC; wc.lpfnWndProc=DefWindowProcA; wc.hInstance=GetModuleHandle(NULL); wc.lpszClassName="MetroidDreadGLProbe";
  RegisterClassA(&wc);
  HWND w=CreateWindowA(wc.lpszClassName,"",WS_POPUP,0,0,16,16,NULL,NULL,wc.hInstance,NULL); if(!w) return 0;
  HDC dc=GetDC(w); set_pixel_format(dc); HGLRC c=wglCreateContext(dc);
  if(c && wglMakeCurrent(dc,c)){
    typedef const unsigned char* (WINAPI *GGS)(unsigned); HMODULE gl=GetModuleHandleA("opengl32.dll"); GGS ggs= gl? (GGS)(void*)GetProcAddress(gl,"glGetString") : NULL;
    const char* v= ggs? (const char*)ggs(0x1F00) : NULL; const char* n= ggs? (const char*)ggs(0x1F01) : NULL;   /* GL_VENDOR, GL_RENDERER */
    snprintf(g_probe_name,sizeof g_probe_name,"%s",n? n : "?"); snprintf(g_probe_vendor,sizeof g_probe_vendor,"%s",v? v : "");
    wglMakeCurrent(NULL,NULL); }
  if(c) wglDeleteContext(c);
  ReleaseDC(w,dc); DestroyWindow(w); return 0; }
static const char* gl_probe_vendor(void){   /* "" = could not tell */
  dpi_aware();   /* before the process's first window */
  HANDLE h=CreateThread(NULL,0,gl_probe_thread,NULL,0,NULL); if(!h) return "";
  DWORD r=WaitForSingleObject(h,10000); CloseHandle(h); return r==WAIT_OBJECT_0? g_probe_vendor : ""; }

/* 1 when OpenGL would run on an AMD Radeon. AMD's OpenGL driver crashes for many players (atio6axx.dll; #12 #39 #49 #68
   #155), so main.c starts Native Vulkan there unless the player chose otherwise (amd_opengl=1). Under Wine/Proton the
   driver is Mesa: not counted. OpenGL runs on the card that drives the main display, except in laptops whose driver
   moves it: so NVIDIA display = no, only AMD cards = yes, and with an AMD card next to another make the driver is asked.
   (Until 0.7.0 a GeForce anywhere in the PC counted as "the GeForce plays"; #155's laptop ran OpenGL on the Radeon.)
   SWR_FAKE_AMD=0|1 (tests); SWR_FAKE_GPUS=1002,10de (tests): the makers' PCI ids, the main display's first */
enum { GPU_NV=1, GPU_AMD=2, GPU_INTEL=4 };
static int gpu_make(const char* id){ return strstr(id,"10DE")||strstr(id,"10de")? GPU_NV : strstr(id,"1002")? GPU_AMD : strstr(id,"8086")? GPU_INTEL : 0; }
static int gpu_amd_rule(int prim, int all, const char* (*vendor)(void)){
  if(prim==GPU_NV || !(all&GPU_AMD)) return 0;
  if(!(all&(GPU_NV|GPU_INTEL))) return prim==GPU_AMD;
  const char* v=vendor(); if(!v[0]) return prim==GPU_AMD;
  return strstr(v,"ATI")!=NULL || strstr(v,"AMD")!=NULL || strstr(v,"Advanced Micro")!=NULL; }
int backend_gpu_amd(void){ static int r=-1; if(r>=0) return r;
  const char* f=getenv("SWR_FAKE_AMD"); if(f) return r=atoi(f)!=0;
  HMODULE nt=GetModuleHandleA("ntdll.dll"); if(nt && GetProcAddress(nt,"wine_get_version")) return r=0;
  int prim=0, all=0;
  if((f=getenv("SWR_FAKE_GPUS"))!=NULL){ char b[64]; snprintf(b,sizeof b,"%s",f); for(char* t=strtok(b,", ");t;t=strtok(NULL,", ")){ int m=gpu_make(t); if(!all) prim=m; all|=m; } }
  else for(DWORD i=0;;i++){ DISPLAY_DEVICEA d; memset(&d,0,sizeof d); d.cb=sizeof d; if(!EnumDisplayDevicesA(NULL,i,&d,0)) break;
    if(d.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) continue;
    const char* v=strstr(d.DeviceID,"VEN_"); char id[9]="";   /* PCI\VEN_10DE&DEV_... */
    if(v) memcpy(id,v,8); int m=gpu_make(id); all|=m;
    if(d.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) prim=m; }
  r=gpu_amd_rule(prim,all,gl_probe_vendor);
  if(g_probe_vendor[0]) LOG("renderer: graphics cards of two makers: OpenGL runs on %s (%s)\n",g_probe_name,g_probe_vendor);
  return r; }

/* ---------------------------------------------------------------- XInput, loaded dynamically */
typedef struct { WORD wButtons; BYTE bLeftTrigger, bRightTrigger; SHORT sThumbLX, sThumbLY, sThumbRX, sThumbRY; } XGP;
typedef struct { DWORD dwPacketNumber; XGP Gamepad; } XST;
typedef DWORD (WINAPI *XGetState)(DWORD, XST*);
static XGetState xget, xget_ex;   /* xget_ex: XInputGetStateEx (ordinal 100), the same plus the Guide button 0x0400 */
typedef struct { WORD wLeftMotorSpeed, wRightMotorSpeed; } XVIB;
typedef DWORD (WINAPI *XSetState)(DWORD, XVIB*);
static XSetState xset; static int g_xpad=-1;   /* the XInput pad input last came from: rumble goes there */

static void xinput_load(void){
  static int done; if(done) return; done=1;   /* also called early by backend_pad_family */
  const char* dl[]={"xinput1_4.dll","xinput1_3.dll","xinput9_1_0.dll"};
  for(int i=0;i<3 && !xget;i++){ HMODULE h=LoadLibraryA(dl[i]); if(h){ xget=(XGetState)GetProcAddress(h,"XInputGetState"); xset=(XSetState)GetProcAddress(h,"XInputSetState"); if(i<2) xget_ex=(XGetState)GetProcAddress(h,(LPCSTR)(size_t)100); } }
  if(xset){ extern void rumble_stop_all(void); atexit(rumble_stop_all); }
}
/* pad i's state, 1 when it is connected. Asking for a slot with no pad makes Windows look for one, which is slow (up to
   milliseconds, on the input thread): an empty slot is asked again only every 1.5 s, the four at different times */
static int xin_state(DWORD i, XST* s){
  static u64 next[4], ok[4]; u64 now=plat_ns(); if(now<next[i]) return 0;
  if((xget_ex? xget_ex : xget)(i,s)){ if(!ok[i] || now-ok[i]>1000000000ull) next[i]=now+1500000000ull+i*100000000ull; return 0; }   /* a pad that was there a moment ago: one missed read */
  ok[i]=now; return 1; }
void xinput_rumble_off(void){ if(xset){ XVIB v={0,0}; for(DWORD i=0;i<4;i++) xset(i,&v); } }   /* a motor left on would keep going after exit */

/* ---------------------------------------------------------------- SDL3 game controllers (sdl3.c, loaded at run time)
   SDL3.dll next to the game adds every controller SDL knows over USB and Bluetooth: Switch Pro / Joy-Con pair, Switch 2
   Pro / Joy-Con / GameCube (USB, through libusb-1.0.dll), DualShock 4, DualSense, 8BitDo, Xbox. Buttons map by position
   like XInput (Switch A = right face button). Back buttons (paddles) press the positions [Input] paddle_* name.
   [Input] controller_api: auto (SDL when available, else XInput), sdl, xinput. */
#include "sdl3.h"
#include "rumble_ren.h"
#include "gyro.h"
static int sdl_ok; static SdlPad* sdl_pad[8]; static int sdl_npad; static u64 sdl_rescan;
static volatile int g_one=-1;   /* controller_index: the place in sdl_pad of the only pad that plays, -1 = every pad (sdl3_player1) */
static void sdl_load(void){
  static int done; if(done) return; done=1;   /* also called early by backend_pad_family */
  extern int g_opt_ctrl_api;
  if(g_opt_ctrl_api==2){ sdl3_pads_quit(); return; }   /* XInput only: the Play screen leaves SDL running (fe_sys.cpp pads_shutdown): stop it */
  if(!sdl3_pads_init()){ if(g_opt_ctrl_api==1) LOG("input: controller_api=sdl but SDL3 is not available\n"); return; }
  sdl_ok=1; LOG("input: SDL3 controllers active (XInput pads also read)\n"); }
/* the kind of controller player 1 has, for the button icons (svc_fs.c), asked before the window and the input thread
   exist: 1 Xbox (or any other), 2 DualShock 4, 3 DualSense, 4 Switch controllers, 0 none */
static int g_live_family;   /* the kind of the SDL pad that last sent input (sdl_poll), 0 before any */
/* live button icons (prompts.c): the pad that last sent input, else player 1's; XInput pads are Xbox */
int backend_pad_family_live(void){
  if(g_live_family) return g_live_family;
  if(sdl_ok && sdl_npad){ int i=g_one; return sdl3_family(sdl3_type(sdl_pad[i>0 && i<sdl_npad? i : 0])); }
  if(xget){ XST s; if(xin_state(0,&s)) return 1; }
  return 0; }
/* a pad with a button down or a stick out of its dead zone is the one that last sent input (live button icons) */
static void pad_seen(SdlPad* g){
  int on=0; for(int k=0;k<15 && !on;k++) on=sdl3_button(g,k);
  for(int k=0;k<6 && !on;k++) on= abs(sdl3_axis(g,k))>12000;
  if(on) g_live_family=sdl3_family(sdl3_type(g)); }
int backend_pad_family(void){
  sdl_load(); xinput_load();
  if(sdl_ok){ sdl3_update(); unsigned ids[16]; int n=sdl3_pad_ids(ids,16); extern int g_opt_ctrl_index; int one=g_opt_ctrl_index;
    if(n) return sdl3_family(sdl3_type_id(ids[one>0 && one<=n? one-1 : 0])); }
  if(xget){ for(DWORD i=0;i<4;i++){ XST s; if(xget(i,&s)==0) return 1; } }
  return 0; }
static void sdl_scan(void){
  for(int i=0;i<sdl_npad;) if(!sdl3_connected(sdl_pad[i])){ LOG("input: controller disconnected: %s\n",sdl3_name(sdl_pad[i])? sdl3_name(sdl_pad[i]) : "?"); gyro_pad_closed(sdl_pad[i]); sdl3_close(sdl_pad[i]);
      sdl_npad--; memmove(sdl_pad+i,sdl_pad+i+1,sizeof sdl_pad[0]*(size_t)(sdl_npad-i)); } else i++;   /* the others keep their order */
  unsigned ids[16]; int n=sdl3_pad_ids(ids,16);
  for(int j=0;j<n && sdl_npad<8;j++){ int have=0; for(int i=0;i<sdl_npad;i++) if(sdl3_id(sdl_pad[i])==ids[j]) have=1;
    if(have) continue;
    SdlPad* g=sdl3_open(ids[j]); if(!g) continue;
    sdl_pad[sdl_npad++]=g; unsigned pp=sdl3_paddles_present(g);
    LOG("input: controller %d connected: %s%s\n",sdl_npad,sdl3_name(g)? sdl3_name(g) : "?",pp? " (has back buttons)" : ""); } }
/* stick_deadzone (main.c), round: a stick inside it reads 0, outside it is rescaled from the dead zone's edge to full,
   in its own direction. Per axis it was a cross: aiming near an axis snapped onto it, and diagonals came in late
   (GitHub #20). The right stick uses stick_deadzone_right when it is set (svc_hid.c) */
static void stick_dz(i32* x, i32* y, int right){
  extern int g_opt_deadzone, g_opt_deadzone_r; int dz= right && g_opt_deadzone_r>=0? g_opt_deadzone_r : g_opt_deadzone;
  float dzv=(float)dz, fx=(float)*x, fy=(float)*y, m=sqrtf(fx*fx+fy*fy);
  if(m<=dzv || m<1.0f){ *x=*y=0; return; }
  float out=(m-dzv)/(32767.0f-dzv); if(out>1.0f) out=1.0f;
  float k=out*32767.0f/m; *x=(i32)lrintf(fx*k); *y=(i32)lrintf(fy*k); }
/* returns 1 when SDL handled input this frame */
static int sdl_poll(u64* b, i32* lx, i32* ly, i32* rx, i32* ry){
  if(!sdl_ok) return 0;
  sdl3_vpad_test();
  u64 now=plat_ns(); if(now-sdl_rescan>1000000000ull){ sdl_rescan=now; sdl3_pump(); sdl3_update(); sdl_scan(); }
  sdl3_update();
  int one=g_one=sdl3_player1(sdl_pad,sdl_npad), first= one>=0? one : 0, last= one>=0? one+1 : sdl_npad;
  for(int i=first;i<last;i++){ SdlPad* g=sdl_pad[i]; pad_seen(g);
    /* SDL: 0 A(south) 1 B(east) 2 X(west) 3 Y(north) 4 back 5 guide 6 start 7 lstick 8 rstick 9 lb 10 rb 11 up 12 down 13 left 14 right */
    if(sdl3_button(g,1)) *b|=1<<0; if(sdl3_button(g,0)) *b|=1<<1; if(sdl3_button(g,3)) *b|=1<<2; if(sdl3_button(g,2)) *b|=1<<3;
    if(sdl3_button(g,7)) *b|=1<<4; if(sdl3_button(g,8)) *b|=1<<5; if(sdl3_button(g,9)) *b|=1<<6; if(sdl3_button(g,10)) *b|=1<<7;
    if(sdl3_axis(g,4)>8000) *b|=1<<8; if(sdl3_axis(g,5)>8000) *b|=1<<9;
    if(sdl3_button(g,6)) *b|=1<<10; if(sdl3_button(g,4)) *b|=1<<11; if(sdl3_button(g,5)) *b|=PAD_HOME;
    if(sdl3_button(g,13)) *b|=1<<12; if(sdl3_button(g,11)) *b|=1<<13; if(sdl3_button(g,14)) *b|=1<<14; if(sdl3_button(g,12)) *b|=1<<15;
    { unsigned pd=sdl3_paddles(g); if(pd){ *b|=sdl3_paddle_positions(pd);   /* back buttons: the positions they are set to press */
        static unsigned said; if(!(said&pd)){ said|=pd; LOG("input: back button(s) %x pressed (as %llx)\n",pd,(unsigned long long)sdl3_paddle_positions(pd)); } } }
    i32 ax=sdl3_axis(g,0), ay=-(i32)sdl3_axis(g,1), bx=sdl3_axis(g,2), by=-(i32)sdl3_axis(g,3);
    if(ay<-32767) ay=-32767; if(ay>32767) ay=32767; if(by<-32767) by=-32767; if(by>32767) by=32767;   /* SDL y is down-positive */
    stick_dz(&ax,&ay,0); stick_dz(&bx,&by,1);
    if(!*lx && !*ly){ *lx=ax; *ly=ay; } if(!*rx && !*ry){ *rx=bx; *ry=by; }
    gyro_pad_read(g); }   /* gyro aim (gyro.c) */
  return 1; }

/* Windows sets the cursor on the next mouse move: set it now (wndproc's WM_SETCURSOR rules), so it shows or hides at once */
static void cursor_refresh(HWND h){
  POINT p; RECT c; if(!h || !GetCursorPos(&p) || WindowFromPoint(p)!=h) return;
  ScreenToClient(h,&p); GetClientRect(h,&c); if(PtInRect(&c,p)) SendMessageA(h,WM_SETCURSOR,(WPARAM)h,MAKELPARAM(HTCLIENT,WM_MOUSEMOVE)); }
static void set_fullscreen(int on){
  DWORD st=GetWindowLong(g_hwnd,GWL_STYLE);
  if(on && !g_fullscreen){
    MONITORINFO mi={sizeof mi};
    if(GetWindowPlacement(g_hwnd,&g_wp) && GetMonitorInfo(MonitorFromWindow(g_hwnd,MONITOR_DEFAULTTOPRIMARY),&mi)){
      SetWindowLong(g_hwnd,GWL_STYLE,st&~WS_OVERLAPPEDWINDOW);
      SetWindowPos(g_hwnd,HWND_TOP,mi.rcMonitor.left,mi.rcMonitor.top,mi.rcMonitor.right-mi.rcMonitor.left,mi.rcMonitor.bottom-mi.rcMonitor.top,SWP_NOOWNERZORDER|SWP_FRAMECHANGED); }
    g_fullscreen=1;
  } else if(!on && g_fullscreen){
    SetWindowLong(g_hwnd,GWL_STYLE,st|WS_OVERLAPPEDWINDOW); SetWindowPlacement(g_hwnd,&g_wp);
    SetWindowPos(g_hwnd,NULL,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_FRAMECHANGED);
    g_fullscreen=0; }
  /* The cursor is hidden only by WM_SETCURSOR (fullscreen, mouse free aim) and shown there while the in-game menu is
     open. ShowCursor(FALSE) used to hide it here too: its counter then stayed below 0, which hides any cursor, so the
     menu's arrow never appeared in fullscreen (GitHub #99) */
  cursor_refresh(g_hwnd);
}

/* fullscreen on/off from any thread (in-game menu, settings): done on the window thread */
/* the front end (same thread as the window) switches fullscreen with the game's own code; its cursor stays visible
   (fe_wndproc handles the window then, not the WM_SETCURSOR rules below) */
void backend_fe_fullscreen(int on){ if((on!=0)==(g_fullscreen!=0)) return; set_fullscreen(on); }
void backend_set_fullscreen(int on){ if(g_hwnd) PostMessageA(g_hwnd,WM_APP+11,(WPARAM)(on!=0),0); }
/* F11 / Alt+Enter: saved like the menu's switch. Applying the saved value finds the window in that state already, so it
   does nothing more; a --fullscreen given for one start is only replaced by such a key press */
static void fullscreen_key(void){ extern void settings_queue(const char*,const char*); set_fullscreen(!g_fullscreen); settings_queue("fullscreen",g_fullscreen? "1" : "0"); }
int backend_is_fullscreen(void){ return g_fullscreen; }
/* nothing is held any more: the menu opened, or the window lost the focus, and the releases may go elsewhere */
void backend_release_keys(void){ extern volatile int g_ff_key_held; keys_held=0; keys_tapped=0; g_ff_key_held=0; InterlockedExchange(&g_mbtn,0); InterlockedExchange(&g_mtap,0); }
void backend_request_quit(void){ if(g_hwnd) PostMessageA(g_hwnd,WM_CLOSE,0,0); }   /* the in-game menu's Quit */
void* backend_hwnd(void){ return g_hwnd; }

/* optional: launch the Lossless Scaling app next to the game (lossless_scaling=1).
   This path doesn't touch its dll, the app just captures our window. */
static int file_exists_(const char* p){ DWORD a=GetFileAttributesA(p); return a!=INVALID_FILE_ATTRIBUTES && !(a&FILE_ATTRIBUTE_DIRECTORY); }

static int ls_find(char* out){
  if(g_ls_path[0] && file_exists_(g_ls_path)){ strcpy(out,g_ls_path); return 1; }
  static char libs[10][600]; int nl=0;
  typedef LONG (WINAPI*RGV)(HKEY,LPCSTR,LPCSTR,DWORD,LPDWORD,PVOID,LPDWORD);
  HMODULE a=LoadLibraryA("advapi32.dll"); RGV rgv= a? (RGV)GetProcAddress(a,"RegGetValueA") : NULL;
  char sp[600]; DWORD sz=sizeof sp;
  if(rgv && rgv(HKEY_CURRENT_USER,"Software\\Valve\\Steam","SteamPath",0x0000ffff,NULL,sp,&sz)==0 && sp[0]){ strncpy(libs[nl],sp,599); libs[nl][599]=0; nl++; }
  strcpy(libs[nl++],"C:\\Program Files (x86)\\Steam"); strcpy(libs[nl++],"C:\\Program Files\\Steam");
  { char vdf[700]; snprintf(vdf,sizeof vdf,"%s\\steamapps\\libraryfolders.vdf",libs[0]); FILE* f=fopen(vdf,"r");
    if(f){ char ln[800]; while(fgets(ln,sizeof ln,f) && nl<10){ char* p=strstr(ln,"\"path\""); if(!p) continue; p=strchr(p+6,'"'); if(!p) continue; p++; char* e=strchr(p,'"'); if(!e) continue; *e=0;
        int k=0; for(char* q=p;*q && k<599;q++){ if(q[0]=='\\' && q[1]=='\\') q++; libs[nl][k++]=*q; } libs[nl][k]=0; nl++; }
      fclose(f); } }
  for(int i=0;i<nl;i++){ char c[800]; snprintf(c,sizeof c,"%s\\steamapps\\common\\Lossless Scaling\\LosslessScaling.exe",libs[i]); for(char* q=c;*q;q++) if(*q=='/') *q='\\';
    if(file_exists_(c)){ strcpy(out,c); return 1; } }
  return 0; }

static void ls_launch(void){
  if(!g_ls_mode) return;
  if(FindWindowA(NULL,"Lossless Scaling")){ LOG("lossless scaling: already running\n"); return; }
  char p[1024]; if(!ls_find(p)){ LOG("lossless scaling: not found (install it from Steam, or set lossless_path=C:\\...\\LosslessScaling.exe in the .ini)\n"); return; }
  char dir[1024]; strcpy(dir,p); char* sl=strrchr(dir,'\\'); if(sl) *sl=0;
  STARTUPINFOA si; memset(&si,0,sizeof si); si.cb=sizeof si; si.dwFlags=STARTF_USESHOWWINDOW; si.wShowWindow=SW_SHOWMINNOACTIVE; PROCESS_INFORMATION pi;
  if(CreateProcessA(p,NULL,NULL,NULL,FALSE,0,NULL,dir,&si,&pi)){ CloseHandle(pi.hThread); CloseHandle(pi.hProcess); LOG("lossless scaling: started (%s)\n",p); }
  else LOG("lossless scaling: could not open %s (error %lu)\n",p,(unsigned long)GetLastError());
  SetForegroundWindow(g_hwnd); }

/* window title update for lsfg on/off, posted from the GPU thread */
static char g_title[256];

void backend_lsfg_state(int on, int mult){ if(g_hwnd) PostMessageA(g_hwnd,WM_APP+7,(WPARAM)on,(LPARAM)mult); }
/* F7 recording state in the title bar */
volatile int g_rec_toggle;

void backend_rec_state(int on){ if(g_hwnd) PostMessageA(g_hwnd,WM_APP+8,(WPARAM)on,0); }
static const char* HELP=
  "Metroid Dread - controls\n\n"
  "XInput (Xbox) controller: same as the Switch controller (A/B swapped by position).\n\n"
  "Keyboard:\n"
  "  Arrows = D-Pad     W A S D = Left stick    I J K L = Right stick\n"
  "  Space / Z = B (jump)    X = A    C = X    V = Y    (Space confirms in menus)\n"
  "  Q = L   E = R   1 = ZL   3 = ZR   Enter = +   Backspace = -\n"
  "  Shift = L3 (left stick click)   F = R3 (right stick click)\n\n"
  "F1 = menu   F3 = screenshot   F4 = FPS limit 60 / your limit   F5 = diagnostic dump (trace)\n"
  "F7 = record .mp4 video (press F7 again to stop; saved in the recordings folder)\n"
  "F8 = instant full-resolution screenshot (PNG in the captures folder)\n"
  "F11 / Alt+Enter = fullscreen   Esc = quit";

/* keyboard_map (main.c): 24 entries, buttons 0..15 then the stick keys 40..47 (turned into axes later), each up to
   two Windows key codes joined by '+', 0 = none. Esc, Tab and the F keys are handled before this table. */
extern char g_opt_kb_map[256];
static const char KB_DEFAULT[]="88,32+90,67,86,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75";   /* L3 Shift, R3 F: R3 had no key (GitHub #32, Phantom Cloak) */
static u64 keymap(WPARAM k){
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
  return t[k&255]; }
/* mouse buttons in keyboard_map (#95): Windows' own codes for them, VK_LBUTTON 1, VK_RBUTTON 2, VK_MBUTTON 4, VK_XBUTTON1 5,
   VK_XBUTTON2 6; g_mbtn bits 1 left 2 right 4 middle 8 X1 16 X2 */
static const int MB_VK[5]={1,2,4,5,6};
static int kb_mouse_mask(void){ int m=0; for(int i=0;i<5;i++) if(keymap(MB_VK[i])) m|=1<<i; return m; }   /* buttons the player gave a job there */

extern int fe_wndproc(void* h, unsigned m, unsigned long long w, long long l, long long* result);   /* dread_ui/fe.cpp */
extern int ov_wndproc(void* h, unsigned m, unsigned long long w, long long l);   /* dread_ui/ov.cpp: 1 = the menu took it */
extern int ov_is_open(void);
/* The mice Windows has, for the log (#176: "the game does not see my mouse"): USB vendor and product numbers and the
   button count only, never the rest of the device's name (it can hold a serial number or a Bluetooth address) */
static void mice_log(void){
  static char last[600]; char t[600]; int n=0, at=0; UINT nd=0; unsigned seen[16]; t[0]=0;
  if(GetRawInputDeviceList(NULL,&nd,sizeof(RAWINPUTDEVICELIST))==(UINT)-1){ LOG("input: Windows' list of mice could not be read (error %lu)\n",(unsigned long)GetLastError()); return; }
  nd+=8; RAWINPUTDEVICELIST* dl=calloc(nd,sizeof *dl); if(!dl) return;
  UINT got=GetRawInputDeviceList(dl,&nd,sizeof *dl); if(got==(UINT)-1) got=0;
  for(UINT i=0;i<got;i++){ if(dl[i].dwType!=RIM_TYPEMOUSE) continue;
    char nm[512]={0}; UINT sz=sizeof nm-1; if((int)GetRawInputDeviceInfoA(dl[i].hDevice,RIDI_DEVICENAME,nm,&sz)<=0) nm[0]=0;
    RID_DEVICE_INFO di; memset(&di,0,sizeof di); di.cbSize=sizeof di; sz=sizeof di;
    if((int)GetRawInputDeviceInfoA(dl[i].hDevice,RIDI_DEVICEINFO,&di,&sz)<=0) memset(&di,0,sizeof di);
    for(char* c=nm;*c;c++) *c=(char)toupper((unsigned char)*c);
    char* v=strstr(nm,"VID"); char* p=strstr(nm,"PID"); unsigned vid=0, pid=0;   /* USB "VID_046D&PID_C08B", Bluetooth LE "VID&02046D_PID&B023" */
    if(v && p){ vid=(unsigned)strtoul(v+4,NULL,16)&0xFFFF; pid=(unsigned)strtoul(p+4,NULL,16)&0xFFFF; }
    unsigned id=vid<<16|pid; int dup=0; for(int j=0;id && j<n && j<16;j++) if(seen[j]==id) dup=1;
    if(dup) continue;   /* one mouse can be several devices */
    if(n<16) seen[n]=id;
    n++; if(at>(int)sizeof t-60) continue;
    if(id) at+=snprintf(t+at,sizeof t-at,"%s%04X:%04X",at? ", " : "",vid,pid);
    else at+=snprintf(t+at,sizeof t-at,"%s%s",at? ", " : "",strstr(nm,"RDP")? "remote desktop" : "built in or virtual");
    at+=snprintf(t+at,sizeof t-at," (%lu buttons)",(unsigned long)di.mouse.dwNumberOfButtons); }
  free(dl);
  if(!n) snprintf(t,sizeof t,"none");
  if(strcmp(t,last)){ snprintf(last,sizeof last,"%s",t); LOG("input: mice Windows has: %s\n",t); } }
/* The mouse's own movement for free aim comes from raw input. Movement given as a place on the screen instead (virtual
   machines, remote desktop, some tablets) or no raw input at all (another program took it over) used to do nothing: the
   cursor's movement counts then */
static void mouse_cursor_moved(LPARAM l){
  static int have, px, py; int x=(short)LOWORD(l), y=(short)HIWORD(l), dx=x-px, dy=y-py;
  int moved= have && (dx || dy); have=1; px=x; py=y; if(!moved) return;
  if(GetForegroundWindow()!=g_hwnd) return;   /* the pointer passes over a window in the background: raw input doesn't come there */
  if(g_mraw && ++g_mraw_miss>8) g_mraw=0;
  if(g_mraw) return;
  InterlockedExchangeAdd(&g_mdx,dx); InterlockedExchangeAdd(&g_mdy,dy);
  { static int said; if(!said){ said=1; LOG("input: the mouse moves in the game (cursor movement: no relative raw input)\n"); } } }
static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l){
  if(h==g_fe_hwnd){ if(m==WM_CLOSE) return 0; return DefWindowProcA(h,m,w,l); }   /* retired or waiting for the game: closing it would leave the game without a window */
  if(m==WM_SIZE){ g_ww=LOWORD(l); g_wh=HIWORD(l); if(g_ww<1) g_ww=1; if(g_wh<1) g_wh=1; }
  if(g_fe_mode){ if(m==WM_MOUSEMOVE || m==WM_LBUTTONDOWN){   /* the log says whether the setup / Play screen gets the mouse */
      static int have, said; static LPARAM at; int b= m==WM_LBUTTONDOWN? 2 : have && l!=at? 1 : 0; if(m==WM_MOUSEMOVE){ have=1; at=l; }
      if(b && !(said&b)){ said|=b; LOG("input: first mouse %s on the setup / Play screen\n",b==2? "click" : "movement"); } }
    long long r=0; if(fe_wndproc(h,m,w,l,&r)) return (LRESULT)r; return DefWindowProcA(h,m,w,l); }
  if(m==WM_APP+11){ set_fullscreen((int)w); return 0; }
  if(m==WM_APP+12){   /* video_poll: the in-game menu opened (w=1) or closed: free the cursor for it, then aim again */
    extern int g_opt_mouse_aim, g_opt_mouse_toggle;
    if(w){ ClipCursor(NULL); if(GetCapture()==h) ReleaseCapture(); }
    else if(g_opt_mouse_aim && g_opt_mouse_toggle && g_aim_on && GetForegroundWindow()==h){ RECT c; GetClientRect(h,&c); MapWindowPoints(h,NULL,(POINT*)&c,2); ClipCursor(&c); }
    cursor_refresh(h); return 0; }
  if(((m==WM_KEYDOWN || m==WM_SYSKEYDOWN) && !(l&(1<<30))) || m==WM_LBUTTONDOWN || m==WM_RBUTTONDOWN || m==WM_MBUTTONDOWN || m==WM_XBUTTONDOWN)
    InterlockedIncrement(&g_kbm_press);   /* a key or click: ends a controller freeze (main.c swr_autofreeze_poll) */
  if(m==WM_MOUSEMOVE) mouse_cursor_moved(l);   /* before the menu takes it (video_poll drops movement made in the menu) */
  if(!(m==WM_KEYDOWN && w==VK_F11) && !(m==WM_SYSKEYDOWN && (w==VK_RETURN || w==VK_F4)) && ov_wndproc(h,m,w,l) &&
     m!=WM_KEYUP && m!=WM_SYSKEYUP && m!=WM_LBUTTONUP && m!=WM_RBUTTONUP) return 0;   /* a release always counts below: one the menu or a text field also took left its key held */
  switch(m){
  case WM_CLOSE: LOG("window: closed by the user or the system\n"); g_quit=1; return 0;
  case WM_DISPLAYCHANGE:   /* another resolution or screen (docking, remote desktop, a TV): the fullscreen window fits it again */
    if(g_fullscreen){ MONITORINFO mi={sizeof mi}; RECT r;
      if(GetMonitorInfo(MonitorFromWindow(h,MONITOR_DEFAULTTOPRIMARY),&mi) && GetWindowRect(h,&r) && !EqualRect(&r,&mi.rcMonitor)){
        LOG("window: the display changed, fullscreen is %ldx%ld now\n",mi.rcMonitor.right-mi.rcMonitor.left,mi.rcMonitor.bottom-mi.rcMonitor.top);
        SetWindowPos(h,NULL,mi.rcMonitor.left,mi.rcMonitor.top,mi.rcMonitor.right-mi.rcMonitor.left,mi.rcMonitor.bottom-mi.rcMonitor.top,SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_NOACTIVATE); } }
    break;
  case WM_QUERYENDSESSION: LOG("window: Windows is logging off / shutting down\n"); break;
  case WM_POWERBROADCAST: if(w==PBT_APMSUSPEND) LOG("window: the PC is going to sleep\n"); else if(w==PBT_APMRESUMEAUTOMATIC) LOG("window: the PC resumed from sleep\n"); break;
  /* GL/Vulkan cover the whole client area once frames come: a GDI erase then blinks the screen (fullscreen Vulkan), so
     no erase. Before the first frames nothing would paint it and Windows showed the window white at boot: paint it
     black until then */
  case WM_ERASEBKGND: { extern int g_frames; if(g_frames<3){ RECT rc; GetClientRect(h,&rc); FillRect((HDC)w,&rc,(HBRUSH)GetStockObject(BLACK_BRUSH)); } return 1; }
  case WM_PAINT: { extern int g_frames; if(g_frames<3){ PAINTSTRUCT ps; HDC dc=BeginPaint(h,&ps); FillRect(dc,&ps.rcPaint,(HBRUSH)GetStockObject(BLACK_BRUSH)); EndPaint(h,&ps); return 0; } break; }
  case WM_SIZE: g_ww=LOWORD(l); g_wh=HIWORD(l); if(g_ww<1) g_ww=1; if(g_wh<1) g_wh=1; return 0;
  case WM_SYSKEYDOWN: if(w==VK_RETURN){ if(!(l&(1<<30))) fullscreen_key(); return 0; } if(w==VK_F4) break; /* let Alt+F4 through */
  /* fallthrough */
  case WM_KEYDOWN:
    /* a held key auto-repeats (bit 30): the one-shot actions below only fire on the first press,
       or holding F7 would start and stop the recording every frame */
    if((l&(1<<30)) && (w==VK_ESCAPE||w==VK_F1||w==VK_F3||w==VK_F4||w==VK_F5||w==VK_F7||w==VK_F8||w==VK_F11)) return 0;
    if(w==VK_ESCAPE){ extern int photo_active(void); extern void photo_toggle(const char*);   /* Esc leaves photo mode */
      if(photo_active()){ photo_toggle("Esc"); return 0; }
      extern void ov_escape(void); ov_escape(); return 0; }   /* menu, not an instant quit (#38) */
    if(w==VK_F11){ fullscreen_key(); return 0; }
    if(w==VK_F1){ return 0; }   /* the in-game menu (ov_wndproc) */
    if(0){ MessageBoxA(h,HELP,"Metroid Dread",MB_OK); }
    if(w==VK_F3){ g_shot_req=1; return 0; }
    if(w==VK_F7){ g_rec_toggle=1; return 0; }
    { extern int g_opt_freeze_key; extern void swr_freeze_toggle(const char*);   /* freeze game (#129), Pause by default */
      if(g_opt_freeze_key>7 && (int)w==g_opt_freeze_key){ if(!(l&(1<<30))) swr_freeze_toggle("key"); return 0; } }
    { extern int g_opt_photo_key, g_opt_photo_mode; extern int photo_active(void); extern void photo_toggle(const char*);   /* photo mode, F9 by default */
      if(g_opt_photo_key>7 && (int)w==g_opt_photo_key && (g_opt_photo_mode || photo_active())){ if(!(l&(1<<30))) photo_toggle("key"); return 0; } }
    if(w==VK_TAB){ { extern volatile int g_ff_key_held; g_ff_key_held=1; } if(!(l & (1L<<30))){ extern volatile int g_ff_presses; g_ff_presses++; } return 0; }   /* fast forward toggle (fast_forward=1) */
    if(w==VK_F8){ extern volatile int g_shot8_req; g_shot8_req=1; return 0; }
    if(w==VK_F5){ extern void gpu_gl_dump_rts(void); extern void kernel_dump_threads(void); extern __thread FILE* g_log_redirect;
      path_mkdir(SP_LOGS,"captures"); char tp[400]; snprintf(tp,sizeof tp,"%scaptures/threads.txt",path_cwd(SP_LOGS)); FILE* f=fopen(tp,"w");   /* written next to the trace */
      if(f){ g_log_redirect=f; kernel_dump_threads(); g_log_redirect=NULL; fclose(f); }
      kernel_dump_threads(); gpu_gl_dump_rts(); return 0; }
    if(w==VK_F4){ if(l & (1L<<30)) return 0;
      /* 60 and back to the player's own cap (unlimited when that is 60), for this session: it used to flip between 60 and
         unlimited and save that, which replaced a 240 cap in the .ini (GitHub #20) */
      static int cap=-1; if(cap<0) cap= g_opt_fps==1? 0 : g_opt_fps;
      if(g_opt_fps==1) g_opt_fps=cap; else { cap=g_opt_fps; g_opt_fps=1; }
      char t[64]; if(g_opt_fps==0) snprintf(t,sizeof t,"FPS limit: unlimited"); else snprintf(t,sizeof t,"FPS limit: %d",g_opt_fps==1? 60 : g_opt_fps);
      SetWindowTextA(h,t); LOG("settings: F4 fps_limit=%d (not saved)\n",g_opt_fps); return 0; }
    /* a movement key (stick bits 40..47) tapped for less than a frame still moves for one, at caps up to 60 as main.c input_read does for the buttons */
    if(g_opt_fps>0 && g_opt_fps<=60) keys_tapped|=keymap(w)&~keys_held&(0xFFull<<40);
    keys_held|=keymap(w);if(test_tap_sample)keys_tapped|=keymap(w); return 0;
  case WM_SYSKEYUP: case WM_KEYUP: keys_held&=~keymap(w); if(w==VK_TAB){ extern volatile int g_ff_key_held; g_ff_key_held=0; } return 0;
  case WM_ACTIVATEAPP: { extern volatile int g_rumble_mute;   /* in the background the pad stays still (#93) */
      if(w) InterlockedAnd((volatile LONG*)&g_rumble_mute,~1); else InterlockedOr((volatile LONG*)&g_rumble_mute,1);
      g_app_active=w?1:0; }
    return DefWindowProcA(h,m,w,l);
  case WM_KILLFOCUS: backend_release_keys(); InterlockedExchange(&g_aim_on,0); ClipCursor(NULL); ReleaseCapture(); return 0;
  case WM_APP+8: { char t[300]; if(w) snprintf(t,sizeof t,"%s  |  RECORDING (F7 to stop)",g_title); else snprintf(t,sizeof t,"%s  |  Video saved in the recordings folder",g_title); SetWindowTextA(h,t); return 0; }
  case WM_APP+10: { char t[400]; char* s=(char*)l; if(s){ snprintf(t,sizeof t,"%s  |  %s",g_title,s); free(s); } else snprintf(t,sizeof t,"%s",g_title); SetWindowTextA(h,t); return 0; }   /* backend_status_win */
  case WM_APP+9: { char t[160]; if(w) snprintf(t,sizeof t,"%s  |  FAST FORWARD x%d (Tab or L3+R3)",g_title,(int)l); else snprintf(t,sizeof t,"%s",g_title); SetWindowTextA(h,t); return 0; }
  case WM_APP+7: { char t[160]; if(w) snprintf(t,sizeof t,"%s  |  LSFG ON x%d (frame generation)",g_title,(int)l); else snprintf(t,sizeof t,"%s  |  LSFG standby",g_title); SetWindowTextA(h,t); return 0; }
  case WM_INPUT: { RAWINPUT ri; UINT sz=sizeof ri;
      if(GetRawInputData((HRAWINPUT)l,RID_INPUT,&ri,&sz,sizeof(RAWINPUTHEADER))!=(UINT)-1 && ri.header.dwType==RIM_TYPEMOUSE){
        LONG x=ri.data.mouse.lLastX, y=ri.data.mouse.lLastY;
        if(ri.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) g_mraw=0;   /* mouse_cursor_moved */
        else if(x || y){ g_mraw=1; g_mraw_miss=0; InterlockedExchangeAdd(&g_mdx,x); InterlockedExchangeAdd(&g_mdy,y);
          static int said; if(!said){ said=1; LOG("input: the mouse moves in the game (raw input)\n"); } } }
      break; }   /* DefWindowProc cleans up after the read */
  case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: case WM_XBUTTONDOWN:
  case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: case WM_XBUTTONUP: {
      LONG bit= (m==WM_LBUTTONDOWN||m==WM_LBUTTONUP)? 1 : (m==WM_RBUTTONDOWN||m==WM_RBUTTONUP)? 2 : (m==WM_MBUTTONDOWN||m==WM_MBUTTONUP)? 4
              : (HIWORD(w)==XBUTTON1? 8 : 16);
      int down= m==WM_LBUTTONDOWN||m==WM_RBUTTONDOWN||m==WM_MBUTTONDOWN||m==WM_XBUTTONDOWN;
      LONG now= down? (g_mbtn|bit) : (g_mbtn&~bit); InterlockedExchange(&g_mbtn,now); if(down) InterlockedOr(&g_mtap,bit);
      { int vk= MB_VK[bit==1?0:bit==2?1:bit==4?2:bit==8?3:4];   /* a mouse button set in keyboard_map acts like that key */
        if(down){ keys_held|=keymap(vk); keys_tapped|=keymap(vk); } else keys_held&=~keymap(vk); }   /* a quick click still counts (tap_hold) */
      extern int mouse_aim_button(void); extern int g_opt_mouse_toggle;
      if(now && GetCapture()!=h) SetCapture(h); else if(!now) ReleaseCapture();   /* releases still arrive outside the window */
      if(bit&mouse_aim_button()){   /* with mouse_aim_toggle a press turns aiming on or off: a touchpad can't hold a button while the finger moves */
        if(g_opt_mouse_toggle && down) InterlockedExchange(&g_aim_on,!g_aim_on);
        if(g_opt_mouse_toggle && !down){}   /* a toggle's release changes nothing */
        else if(g_opt_mouse_toggle? g_aim_on : down){ RECT c; GetClientRect(h,&c); MapWindowPoints(h,NULL,(POINT*)&c,2); ClipCursor(&c); }   /* aiming: the cursor stays in */
        else ClipCursor(NULL); }
      return (m==WM_XBUTTONDOWN||m==WM_XBUTTONUP)? TRUE : 0; }
  case WM_SETCURSOR: { extern int ov_wants_cursor(void); if(LOWORD(l)==HTCLIENT && ov_wants_cursor()){ SetCursor(LoadCursor(NULL,IDC_ARROW)); return TRUE; } }
    { extern int g_opt_mouse_aim; if(g_opt_mouse_aim && LOWORD(l)==HTCLIENT){ SetCursor(NULL); return TRUE; } }   /* free aim: no cursor over the game */
    if(g_fullscreen && LOWORD(l)==HTCLIENT){ SetCursor(NULL); return TRUE; } break;
  }
  return DefWindowProcA(h,m,w,l);
}

static char g_title[256];

static void set_pixel_format(HDC dc){
  PIXELFORMATDESCRIPTOR pfd={sizeof pfd,1,PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER,PFD_TYPE_RGBA,32};
  pfd.cDepthBits=24; pfd.cStencilBits=8; pfd.iLayerType=PFD_MAIN_PLANE;
  SetPixelFormat(dc,ChoosePixelFormat(dc,&pfd),&pfd); }

/* window + message pump on their own thread so nothing stalls them */
extern int fe_run(void* hwnd);   /* dread_ui/fe.cpp: its own message loop; 0 = play, 1 = quit */
/* Per-monitor DPI aware, before the first window. Without it, on a display with Windows scaling (150% on a 4K or
   1440p screen) Windows told the game the window was smaller than it is and stretched the picture up: no internal
   resolution showed more detail than that smaller size (GitHub issue #17), and a Vulkan swapchain made at the real
   size got the picture placed by the smaller numbers, in part of the screen (issue #12, about a third at 150%) */
static void dpi_aware(void){
  static int done; if(done) return; done=1;
  HMODULE u=GetModuleHandleA("user32.dll");
  typedef BOOL (WINAPI *SPDAC)(HANDLE); SPDAC f= u? (SPDAC)(void*)GetProcAddress(u,"SetProcessDpiAwarenessContext") : NULL;
  if(f && f((HANDLE)(intptr_t)-4)) return;   /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 (Windows 10 1703+) */
  SetProcessDPIAware(); }
static void win_thread(void* arg){
  dpi_aware();
  HINSTANCE hi=GetModuleHandle(NULL);
  WNDCLASSA wc={0}; wc.style=CS_OWNDC; wc.lpfnWndProc=wndproc; wc.hInstance=hi; wc.hCursor=LoadCursor(NULL,IDC_ARROW);
  wc.hIcon=LoadIcon(hi,MAKEINTRESOURCE(1)); if(!wc.hIcon) wc.hIcon=LoadIcon(NULL,IDI_APPLICATION);
  wc.hbrBackground=(HBRUSH)GetStockObject(BLACK_BRUSH); wc.lpszClassName="MetroidDreadWnd";
  RegisterClassA(&wc);
  RECT r={0,0,1280,720}; AdjustWindowRect(&r,WS_OVERLAPPEDWINDOW,FALSE);
  { int wx=CW_USEDEFAULT, wy=CW_USEDEFAULT; test_window_at(&wx,&wy);
  g_hwnd=CreateWindowA("MetroidDreadWnd",g_title,WS_OVERLAPPEDWINDOW|(arg? 0 : WS_VISIBLE),wx,wy,r.right-r.left,r.bottom-r.top,NULL,NULL,hi,NULL); }
  { typedef UINT (WINAPI *GDFW)(HWND); GDFW gd=(GDFW)(void*)GetProcAddress(GetModuleHandleA("user32.dll"),"GetDpiForWindow");
    mice_log();
    if(gd && g_hwnd) LOG("display: Windows scaling %u%% (the game works in real pixels)\n",gd(g_hwnd)*100/96); }
  { /* players' logs never said which Windows they ran (Windows 10 reports could not be told apart): RtlGetVersion
       gives the real build, GetVersionEx would answer for an unmanifested Windows 8 */
    typedef struct { ULONG sz, major, minor, build, plat; WCHAR sp[128]; } OSV; typedef LONG (WINAPI *RGV)(OSV*);
    HMODULE nt=GetModuleHandleA("ntdll.dll"); RGV rgv= nt? (RGV)(void*)GetProcAddress(nt,"RtlGetVersion") : NULL; OSV v; memset(&v,0,sizeof v); v.sz=sizeof v;
    if(rgv && rgv(&v)==0) LOG("system: Windows %s (%lu.%lu build %lu)\n",v.major==10 && v.build>=22000? "11" : v.major==10? "10" : "older than 10",v.major,v.minor,v.build); }
  if(arg){   /* front end first, in this window; the game continues in it after Play */
    g_fe_mode=1; g_fe_result=fe_run(g_hwnd); g_fe_mode=0;
    if(g_fe_result){ SetEvent(g_fe_done); return; }   /* the process ends */
    SetEvent(g_fe_done);
    /* main loads the game code, RomFS, mods and SDL before video_init (0.2 s usually, 25 s in one field log: SDL_Init
       stalled 22 s). Without a message pump here the Play screen window froze and Windows marked it "Not responding"
       after 5 s; players closed it. Pump while waiting; its messages go to DefWindowProc meanwhile. */
    g_fe_hwnd=g_hwnd;
    for(;;){ DWORD r=MsgWaitForMultipleObjectsEx(1,&g_video_go,INFINITE,QS_ALLINPUT,0x0004);   /* MWMO_INPUTAVAILABLE: also wakes for input already in the queue (another thread's message box shares it, #136) */
      if(r==WAIT_OBJECT_0) break;
      MSG pm; while(PeekMessageA(&pm,NULL,0,0,PM_REMOVE)){ if(pm.message!=WM_QUIT){ TranslateMessage(&pm); DispatchMessageA(&pm); } } }
    g_fe_hwnd=NULL;
    extern int fe_used_flip(void);   /* dread_ui/fe.cpp: the Play screen presented with a flip model (SWR_FE_FLIP=1 or fallback) */
    if(!fe_used_flip()){   /* BitBlt model or no Direct3D: the game keeps this window, its size and fullscreen state */
      RECT cr; GetClientRect(g_hwnd,&cr); g_ww=cr.right>0? cr.right : 1; g_wh=cr.bottom>0? cr.bottom : 1;
      LOG("window: the game continues in the Play screen's window (%dx%d%s)\n",g_ww,g_wh,g_fullscreen? ", fullscreen" : ""); }
    else { /* The front end drew with a D3D11 flip-model swapchain. Once DXGI has had such a swapchain on a window, OpenGL
         and Vulkan presents to that window never reach the screen (MEASURED 2026-10-22: after Play the Play screen
         stayed up while the game ran, OpenGL and Vulkan, windowed and fullscreen). The game gets a new window in the
         same place, size and fullscreen state; the front end's goes. g_wp keeps the windowed placement for F11 */
      HWND old=g_hwnd; int fs=g_fullscreen; WINDOWPLACEMENT wp={sizeof wp};
      if(fs) wp=g_wp; else GetWindowPlacement(old,&wp);   /* fullscreen: the windowed placement it was entered from */
      HWND nw=CreateWindowA("MetroidDreadWnd",g_title,WS_OVERLAPPEDWINDOW,CW_USEDEFAULT,CW_USEDEFAULT,1280,720,NULL,NULL,hi,NULL);
      if(nw){ g_fe_hwnd=old; g_hwnd=nw;
        if(fs){ wp.showCmd=SW_HIDE; SetWindowPlacement(nw,&wp); g_fullscreen=0; set_fullscreen(1); }   /* as F11 does: borderless over the monitor, g_wp saved */
        else SetWindowPlacement(nw,&wp);   /* normal or maximized, as the player left it */
        ShowWindow(nw,SW_SHOW); SetForegroundWindow(nw);
        ShowWindow(old,SW_HIDE); DestroyWindow(old);
        { RECT cr; GetClientRect(nw,&cr); g_ww=cr.right>0? cr.right : 1; g_wh=cr.bottom>0? cr.bottom : 1; }
        LOG("window: the game continues in a new window (%dx%d%s)\n",g_ww,g_wh,g_fullscreen? ", fullscreen" : ""); }
      else WARN("window: could not make the game's window: the picture may not show\n"); }
    SetWindowTextA(g_hwnd,g_title);
    if(!g_want_fs && g_fullscreen) set_fullscreen(0); }
  /* a window with a GL pixel format can't take a Vulkan swapchain reliably: with renderer=vulkan the GL
     context lives on a hidden window and the visible one is left to Vulkan */
  { extern int g_snxvk_want;   /* HDR output with OpenGL presents through Vulkan (vk_present.inc) */
    if(!g_snxvk_want && vkp_hdr_check() && !g_want_vk){ g_want_vk=1; LOG("renderer: OpenGL, shown through Vulkan for HDR output\n"); } }
  if(g_want_vk){ WNDCLASSA gc={0}; gc.style=CS_OWNDC; gc.lpfnWndProc=DefWindowProcA; gc.hInstance=hi; gc.lpszClassName="MetroidDreadGL"; gc.hbrBackground=(HBRUSH)GetStockObject(BLACK_BRUSH);   /* own class: its size must not reach wndproc */
    RegisterClassA(&gc); { int gx=0, gy=0; test_window_at(&gx,&gy); g_glwnd=CreateWindowA("MetroidDreadGL","Metroid Dread GL",WS_POPUP,gx,gy,64,64,NULL,NULL,hi,NULL); } }
  g_hdc=GetDC(g_glwnd? g_glwnd : g_hwnd);
  { extern int g_snxvk_want; if(!g_snxvk_want) set_pixel_format(g_hdc); }   /* native Vulkan: no GL pixel format on its window (set later if it falls back) */
  if(g_want_fs) set_fullscreen(1);
  ShowWindow(g_hwnd,SW_SHOW);
  { RAWINPUTDEVICE d={1,2,0,g_hwnd}; if(!RegisterRawInputDevices(&d,1,sizeof d)) LOG("input: raw mouse input unavailable (error %lu): free aim follows the cursor\n",(unsigned long)GetLastError()); }
  mice_log();   /* generic desktop mouse */
  ls_launch();
  SetEvent(g_ready);
  MSG msg; while(GetMessageA(&msg,NULL,0,0)>0){ TranslateMessage(&msg); DispatchMessageA(&msg); }
  g_quit=1;
}

void video_init(const char* title){
  { extern void (*g_backend_status)(const char*); g_backend_status=backend_status_win; }
  test_tap_sample=getenv("SWR_AUTOMATION_INPUT")!=NULL;
  snprintf(g_title,sizeof g_title,"%s",title);
  { extern int g_amd_test; const char* m= g_amd_test? getenv("SWR_AMD_TEST_MODE") : NULL; if(m) snprintf(g_title,sizeof g_title,"%s",m); }   /* the AMD test's window says which run this is */
  xinput_load(); sdl_load(); timeBeginPeriod(1);
  { const char* d=getenv("SWR_TEST_PLAY_DELAY_MS"); if(d && g_win_started) Sleep((DWORD)atoi(d)); }   /* test: a slow start after PLAY (the Play screen window must keep answering) */
  if(!g_win_started){ g_ready=CreateEventA(NULL,TRUE,FALSE,NULL); _beginthread(win_thread,1<<20,NULL); }
  else SetEvent(g_video_go);   /* the front end ran in the window: continue there */
  WaitForSingleObject(g_ready,INFINITE);
  g_start=plat_ns(); if(getenv("SWR_REC")) g_rec_toggle=1;
  { /* under Proton the driver is Mesa; glthread has to be enabled from the Steam launch options */
    HMODULE nt=GetModuleHandleA("ntdll.dll"); if(nt && GetProcAddress(nt,"wine_get_version"))
      LOG("Proton/Wine detected: for more FPS put   mesa_glthread=true %%command%%   in the game's Steam launch options (moves the OpenGL driver work to another core)\n"); }
  { extern int snxvk_start(void); extern int g_snxvk_want;
    if(g_snxvk_want && snxvk_start()) return;   /* renderer=vulkan_native: the ScarletNX Vulkan renderer draws, no GL */
    if(g_snxvk_want) set_pixel_format(g_hdc); }
  extern void gpu_gl_start(void); gpu_gl_start();
}

/* Play screen / first-run setup before the game starts (main.c). 0 = go on with the game, 1 = quit.
   Skipped for test runs (replays, exit frame, --no-launcher) and when the front end decides to (skip_launcher=1, --play). */
extern int fe_should_show(int argc, char** argv, const char* exedir, const char* exename);   /* dread_ui/fe.cpp */
int backend_frontend(int argc, char** argv, const char* exedir, const char* exename){
  if(!getenv("SWR_FE_TEST") && (getenv("SWR_TEST_SCRIPT") || getenv("SWR_TEST_EXIT_FRAME") || getenv("SWR_TEST_RECORD"))) return 0;   /* SWR_FE_TEST: front-end tests */
  for(int i=1;i<argc;i++) if(!strcmp(argv[i],"--no-launcher")) return 0;
  if(!fe_should_show(argc,argv,exedir,exename)) return 0;
  snprintf(g_title,sizeof g_title,"Metroid Dread");
  g_ready=CreateEventA(NULL,TRUE,FALSE,NULL); g_fe_done=CreateEventA(NULL,TRUE,FALSE,NULL); g_video_go=CreateEventA(NULL,TRUE,FALSE,NULL);
  g_win_started=1; _beginthread(win_thread,1<<20,(void*)1);
  WaitForSingleObject(g_fe_done,INFINITE);
  return g_fe_result; }

#ifdef SWR_HAVE_SNXVK
/* the window side of renderer=vulkan_native (snxvk_glue.c): the loader, the instance extensions and a surface on g_hwnd */
void* backend_vk_loader(void){ HMODULE m=LoadLibraryA("vulkan-1.dll"); return m? (void*)GetProcAddress(m,"vkGetInstanceProcAddr") : NULL; }
const char* const* backend_vk_extensions(u32* n){ static const char* const e[2]={"VK_KHR_surface","VK_KHR_win32_surface"}; *n=2; return e; }
int backend_vk_surface(void* instance, u64* surface){
  typedef void* (__stdcall *GIPA)(void*,const char*); typedef int (__stdcall *CWS)(void*,const void*,const void*,u64*);
  struct { int sType; const void* pNext; u32 flags; HINSTANCE hinstance; HWND hwnd; } ci={1000009000,NULL,0,GetModuleHandle(NULL),g_hwnd};
  GIPA gipa=(GIPA)backend_vk_loader(); CWS cws= gipa? (CWS)gipa(instance,"vkCreateWin32SurfaceKHR") : NULL;
  if(!cws || cws(instance,&ci,NULL,surface)){ LOG("vulkan_native: no Vulkan surface on the window\n"); return 0; }
  return 1; }
u32 backend_window_generation(void){ return 1; }   /* the swapchain follows the window size by itself */
void backend_window_safe(int* x, int* y, int* w, int* h){ *x=0; *y=0; *w=g_ww; *h=g_wh; }
int backend_window_shown(void){ return g_hwnd && !IsIconic(g_hwnd); }
#endif
void* backend_window_monitor(void){ return g_hwnd? (void*)MonitorFromWindow(g_hwnd,MONITOR_DEFAULTTOPRIMARY) : NULL; }   /* HDR peak lookup (snxvk_glue.c) */

/* ---------------------------------------------------------------- GL, GPU thread */
typedef HGLRC (WINAPI *CCA)(HDC,HGLRC,const int*);
typedef BOOL (WINAPI *SWI)(int);
static void* backend_gl_proc_raw(const char* n);
#include "vk_present.inc"

/* The AMD test (issue #12), SWR_GL_DRIVER_ONE_CPU=1: the threads the OpenGL driver starts all run on one CPU, so no two of
   them run at the same time (AMD's crash is in code its own compile threads share). The process has one CPU while the
   context is made, for a driver that counts them there; its threads are looked for again as it starts more */
static int gl_one_cpu(void){ static int on=-1; if(on<0) on=getenv("SWR_GL_DRIVER_ONE_CPU")!=NULL; return on; }
static void gl_driver_threads(void* a){ (void)a; extern int plat_module_of(const void*,char*,int,u64*);
  typedef LONG (WINAPI*QIT)(HANDLE,int,void*,ULONG,ULONG*); QIT q=(QIT)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"),"NtQueryInformationThread");
  static DWORD done[256]; int n=0, said=-1;
  for(;q && !g_quit;Sleep(n? 50 : 10)){ HANDLE s=CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD,0); if(s==INVALID_HANDLE_VALUE) continue;
    THREADENTRY32 e; memset(&e,0,sizeof e); e.dwSize=sizeof e;
    for(BOOL ok=Thread32First(s,&e);ok;ok=Thread32Next(s,&e)){ if(e.th32OwnerProcessID!=GetCurrentProcessId() || n>=256) continue;
      int k=0; while(k<n && done[k]!=e.th32ThreadID) k++; if(k<n) continue;
      HANDLE t=OpenThread(THREAD_QUERY_INFORMATION|THREAD_SET_INFORMATION,FALSE,e.th32ThreadID); if(!t) continue;
      void* sa=NULL; char m[260]; u64 off=0;
      if(q(t,9 /* ThreadQuerySetWin32StartAddress */,&sa,sizeof sa,NULL)>=0 && plat_module_of(sa,m,sizeof m,&off) && (!_strnicmp(m,"ati",3) || !_strnicmp(m,"amd",3) || !_strnicmp(m,"nvogl",5) || !_strnicmp(m,"ig",2)) && SetThreadAffinityMask(t,1)) done[n++]=e.th32ThreadID;
      CloseHandle(t); }
    CloseHandle(s); if(n!=said){ said=n; LOG("OpenGL: %d of the driver's own threads share one CPU (SWR_GL_DRIVER_ONE_CPU)\n",n); } } }
int backend_gl_create(void){
  DWORD_PTR cpus=0, sys=0; if(gl_one_cpu() && GetProcessAffinityMask(GetCurrentProcess(),&cpus,&sys)) SetProcessAffinityMask(GetCurrentProcess(),cpus&(~cpus+1)); else cpus=0;
  /* Right after the Play screen hands over to the new window, context creation sometimes failed on a GPU that has
     OpenGL 4.6 (3 of 12 fullscreen starts on an RTX 5070, MEASURED 2026-10-30; v0.4.0 0 of 6): log why and try again
     a few times before giving up */
  for(int attempt=0;attempt<10 && !g_ctx;attempt++){
    if(attempt){ Sleep(100); if(!GetPixelFormat(g_hdc)) set_pixel_format(g_hdc); }
    HGLRC tmp=wglCreateContext(g_hdc);
    if(!tmp){ WARN("OpenGL: no context on the window (attempt %d, pixel format %d, error %lu)\n",attempt+1,GetPixelFormat(g_hdc),GetLastError()); continue; }
    wglMakeCurrent(g_hdc,tmp);
    CCA cca=(CCA)wglGetProcAddress("wglCreateContextAttribsARB");
    static const int vers[4][2]={{4,6},{4,5},{4,4},{4,3}};
    for(int i=0;i<4 && !g_ctx && cca;i++){ int ca[]={0x2091,vers[i][0],0x2092,vers[i][1],0x9126,0x00000001,0x2094,getenv("SWR_GL_DRIVER_DEBUG")?1:0,0}; g_ctx=cca(g_hdc,NULL,ca);
      if(g_ctx && !getenv("SWR_GL_NO_SHARED_CTX")) g_wctx=cca(g_hdc,g_ctx,ca); }   /* second shared context for the shader compile thread (the variable: AMD test) */
    if(!g_ctx){ typedef const unsigned char* (WINAPI *GGS)(unsigned); GGS ggs=(GGS)backend_gl_proc_raw("glGetString");
      const char* rn= ggs? (const char*)ggs(0x1F01) : NULL;   /* GL_RENDERER */
      WARN("OpenGL: no 4.3+ context (attempt %d, pixel format %d, %s, renderer %s, error %lu)\n",attempt+1,GetPixelFormat(g_hdc),
           cca? "attribs entry found" : "no attribs entry",rn? rn : "?",GetLastError()); }
    wglMakeCurrent(NULL,NULL); wglDeleteContext(tmp); }
  if(cpus){ SetProcessAffinityMask(GetCurrentProcess(),cpus); _beginthread(gl_driver_threads,256*1024,NULL); }
  if(!g_ctx){ fatal("Could not start OpenGL 4.3 on the game window.\nUpdate your GPU driver, or pick Native Vulkan in the settings.\nMetroid Dread.log says why."); return 0; }
  wglMakeCurrent(g_hdc,g_ctx);
  if(g_glwnd && !vkp_init()){
    /* Vulkan unavailable: give the real window the same pixel format and render to it with GL as usual */
    HDC dc=GetDC(g_hwnd); set_pixel_format(dc);
    if(wglMakeCurrent(dc,g_ctx)){ g_hdc=dc; vkp.fallback_window=1; }
    else fatal("Vulkan output failed and the OpenGL fallback could not use the window.\nSet renderer=opengl in the .ini (or pick OpenGL in the launcher)."); }
  SWI si=(SWI)wglGetProcAddress("wglSwapIntervalEXT"); extern int g_opt_vsync; if(si) si(g_opt_vsync?1:0);
  return 1; }

static void* backend_gl_proc_raw(const char* n){
  void* p=(void*)wglGetProcAddress(n);
  if(!p || p==(void*)1 || p==(void*)2 || p==(void*)3 || p==(void*)-1){ static HMODULE gl; if(!gl) gl=LoadLibraryA("opengl32.dll"); p=(void*)GetProcAddress(gl,n); }
  return p; }

void* backend_gl_proc(const char* n){
  if(vkp.on && !strcmp(n,"glBindFramebuffer")) return (void*)vkp_bind_framebuffer;   /* framebuffer 0 = the image Vulkan presents */
  return backend_gl_proc_raw(n); }

void backend_gl_vsync(int on){ SWI si=(SWI)wglGetProcAddress("wglSwapIntervalEXT"); if(si) si(on?1:0); }   /* GL thread */
/* Swap interval as WGL takes it (negative = adaptive: WGL_EXT_swap_control_tear). GL thread. */
void backend_gl_interval(int n){ SWI si=(SWI)wglGetProcAddress("wglSwapIntervalEXT"); if(si) si(n); }
/* Auto vsync (forced_vsync=0, presentation pacing on): when the frame rate fits the screen (60 FPS on 60 Hz, 30 on 60 Hz,
   60 on 120 Hz, 144 on 144 Hz) presents wait for the vertical blank: adaptive where the driver has
   WGL_EXT_swap_control_tear (a late frame shows at once with a tear instead of waiting a whole refresh), else a plain
   wait. Without it presents went out at any moment and a fullscreen Intel laptop tore (owner, 2026-12-12). The pacer
   then uses a period a little shorter than the screen's measured one (DWM), so its deadline never lands after the
   vertical blank it aims for (no doubled frames) while the blank does the exact pacing. A rate that doesn't fit, an
   unknown screen rate or an unlimited cap: interval 0 as before. SWR_NO_AUTO_VSYNC=1 = old behaviour (tests).
   Intel graphics only (GL_VENDOR): the tearing was seen there, while on an RTX 5070 at 240 Hz a 240 cap lost on-time
   frames with it (94.5-98.6% vs 99.6-99.9%, p99 5.2-6.1 vs 4.6-4.8 ms, MEASURED 2026-12-12); other GPUs pace exactly
   as before.
   Only while the game covers the whole screen: in a window Windows' compositor already prevents tearing, and Intel's
   driver waited for the blank on top of it: 33 FPS instead of 58 on an Iris Xe laptop (MEASURED 2026-12-24).
   *in_window = 1 then: the rate fits but no interval is needed, also with forced_vsync=1 (38 FPS there).
   Returns the interval to use (0 = none) and sets *period_ns when vsync paces. */
int backend_vsync_auto(int pf, u64* period_ns, int* in_window){
  static int off=-1, tear=-1; static u64 per, at; static int hz; static HMONITOR mon; static RECT scr;
  if(off<0){ off= getenv("SWR_NO_AUTO_VSYNC")!=NULL;
    if(!off){ typedef const unsigned char* (WINAPI *GGS)(unsigned); GGS ggs=(GGS)backend_gl_proc_raw("glGetString");   /* GL thread */
      const char* v= ggs? (const char*)ggs(0x1F00) : NULL;   /* GL_VENDOR */
      if(!v || !strstr(v,"Intel")){ off=1; LOG("vsync: no automatic V-Sync on this GPU (%s): Intel graphics only\n",v? v : "?"); } } }
  if(off || pf<=0 || !g_hwnd || vkp.on) return 0;   /* Vulkan output presents with its own mode */
  if(tear<0){ typedef const char* (WINAPI*GES)(void); typedef const char* (WINAPI*GESA)(HDC);   /* ARB list first: drivers may leave it out of the EXT one */
    GESA ga=(GESA)wglGetProcAddress("wglGetExtensionsStringARB"); GES ges=(GES)wglGetProcAddress("wglGetExtensionsStringEXT");
    const char* e= ga? ga(wglGetCurrentDC()) : NULL; const char* e2= ges? ges() : NULL;
    tear= (e && strstr(e,"WGL_EXT_swap_control_tear")) || (e2 && strstr(e2,"WGL_EXT_swap_control_tear"))? 1 : 0; }
  u64 now=plat_ns(); HMONITOR m=MonitorFromWindow(g_hwnd,MONITOR_DEFAULTTOPRIMARY);
  if(!at || m!=mon || now-at>10000000000ull){   /* another screen, or the rate changed: look again (every 10 s at most otherwise) */
    at=now; mon=m; per=0; hz=0;
    MONITORINFOEXA mi; mi.cbSize=sizeof mi; DEVMODEA dm; memset(&dm,0,sizeof dm); dm.dmSize=sizeof dm;
    SetRectEmpty(&scr); if(GetMonitorInfoA(m,(MONITORINFO*)&mi)) scr=mi.rcMonitor;
    if(!IsRectEmpty(&scr) && EnumDisplaySettingsA(mi.szDevice,ENUM_CURRENT_SETTINGS,&dm))
      hz=(int)dm.dmDisplayFrequency;
    static HRESULT (WINAPI*gti)(HWND,void*); static int got;
    if(!got){ got=1; HMODULE d=LoadLibraryA("dwmapi.dll"); if(d) *(FARPROC*)&gti=GetProcAddress(d,"DwmGetCompositionTimingInfo"); }
    unsigned char buf[512]; memset(buf,0,sizeof buf); *(UINT32*)buf=292;   /* sizeof(DWM_TIMING_INFO): packed, 292 bytes */
    UINT32 rn=0, rd=0;
    if(gti && gti(NULL,buf)==S_OK){ memcpy(&rn,buf+4,4); memcpy(&rd,buf+8,4); }   /* rateRefresh */
    if(rn && rd){
      double r=(double)rn/rd;
      if(hz>1 && fabs(r-hz)<=1.5) per=(u64)(1e9/r); }   /* the composition rate is this screen's (one screen, or the same rate) */
    static int said; if(said<4){ said++; LOG("vsync: screen %d Hz, measured period %.4f ms, adaptive %s\n",hz,per/1e6,tear?"yes":"no"); } }
  if(!per) return 0;
  RECT c; int win= !GetClientRect(g_hwnd,&c) || c.right<scr.right-scr.left || c.bottom<scr.bottom-scr.top;
  for(int k=1;k<=4;k++){ double d=1e9/((double)per*k);   /* rate of every k-th blank */
    if(fabs(d-pf)<=0.01*pf){ if(win){ *in_window=1; return 0; } *period_ns=(u64)((double)per*k*0.997); return tear? -k : k; } }
  return 0; }
void backend_gl_swap(void){ if(vkp.on) vkp_swap(); else SwapBuffers(g_hdc); }

int backend_gl_worker_current(void){ return g_wctx && wglMakeCurrent(g_hdc,g_wctx); }

void backend_window_size(int* w, int* h){ *w=g_ww; *h=g_wh; }
void backend_window_settle(void){}   /* the size is known once the window exists */

void video_present_rgba(const u32* px, int w, int h, int stride){ extern void gpu_gl_present_cpu(const u32*,int,int,int); gpu_gl_present_cpu(px,w,h,stride); }

static i32 axis(u64 b, int neg, int pos){ return ((b>>pos)&1? 32767:0) - ((b>>neg)&1? 32767:0); }




/* Test-only virtual-controller replay. CSV: guest_frame,hex_buttons,lx,ly,rx,ry.
   State holds until the next row. Normal input is untouched when env is unset.
   Frame numbers are present submissions, not wall-clock timestamps. */
typedef struct {u32 frame;u64 buttons;i32 lx,ly,rx,ry;} TestInput;
static TestInput* test_inputs;static u32 test_n,test_i;static int test_loaded,test_replay;
static FILE*test_record;static TestInput test_previous;static int test_recorded;
/* SWR_TEST_SCRIPT_MS=1 (tests, ported from the 2026-10-26 Codex diagnostics): the replay's first column is milliseconds
   since the guest started (backend_test_guest_start) instead of presented frames, so inputs land at the same game time
   whatever the frame rate. SWR_TEST_EXIT_MS ends the run the same way */
static int test_ms; static u64 test_clock_start;
static void test_input_load(void){
  if(test_loaded)return;test_loaded=1;
  const char*path=getenv("SWR_TEST_SCRIPT");
  if(path&&*path){test_replay=1;FILE*f=fopen(path,"r");char line[256];u32 cap=8192;
    if(!f){WARN("test input: cannot open replay %s\n",path);ExitProcess(2);}
    test_inputs=calloc(cap,sizeof*test_inputs);if(!test_inputs){fclose(f);ExitProcess(2);}
    while(fgets(line,sizeof line,f)){if(line[0]=='#'||line[0]=='\n')continue;TestInput v={0};unsigned long long mask;
      if(sscanf(line,"%u,%llx,%d,%d,%d,%d",&v.frame,&mask,&v.lx,&v.ly,&v.rx,&v.ry)!=6||test_n==cap||(test_n&&v.frame<test_inputs[test_n-1].frame)||v.lx< -32768||v.lx>32767||v.ly< -32768||v.ly>32767||v.rx< -32768||v.rx>32767||v.ry< -32768||v.ry>32767){fclose(f);WARN("test input: invalid replay row\n");ExitProcess(2);}
      v.buttons=(u64)mask;test_inputs[test_n++]=v;
    }fclose(f);if(!test_n||test_inputs[0].frame!=0){WARN("test input: replay must start at frame 0\n");ExitProcess(2);}
    LOG("test input: frame replay active, %u states\n",test_n);
  }
  path=getenv("SWR_TEST_RECORD");if(path&&*path){test_record=fopen(path,"w");if(!test_record)ExitProcess(2);fprintf(test_record,"# guest_frame,buttons,lx,ly,rx,ry\n");}
}
static void test_input_apply(u64*b,i32*lx,i32*ly,i32*rx,i32*ry){
  test_input_load(); extern int swr_test_frames(void); u32 frame=(u32)swr_test_frames();
  { static int done; const char*se; if(!done&&(se=getenv("SWR_TEST_SETENV"))&&*se){ u32 at=(u32)strtoul(se,NULL,10); const char*kv=strchr(se,':');   /* test only: "FRAME:NAME=VALUE" sets an env var at that guest frame */
      if(!kv){done=1;} else if(frame>=at){ char k[64]; const char*eq=strchr(kv+1,'='); if(eq&&eq-kv-1<64){ memcpy(k,kv+1,eq-kv-1); k[eq-kv-1]=0; SetEnvironmentVariableA(k,eq+1); { char pe[200]; snprintf(pe,sizeof pe,"%s=%s",k,eq+1); _putenv(pe); } LOG("test: frame %u set %s=%s\n",frame,k,eq+1); } done=1; } } }
  if(test_replay){u64 pos=frame; if(test_ms){ if(!test_clock_start) test_clock_start=plat_ns(); pos=(plat_ns()-test_clock_start)/1000000ull; }
    while(test_i+1<test_n&&test_inputs[test_i+1].frame<=pos)test_i++;TestInput*v=&test_inputs[test_i];*b=v->buttons;*lx=v->lx;*ly=v->ly;*rx=v->rx;*ry=v->ry;
    { static int raw=-1; if(raw<0) raw= getenv("SWR_TEST_PAD_RAW")!=NULL; if(raw){ stick_dz(lx,ly,0); stick_dz(rx,ry,1); } } }   /* test only: the replayed sticks as a controller's readings, through its dead zones */
  if(test_record&&(!test_recorded||*b!=test_previous.buttons||*lx!=test_previous.lx||*ly!=test_previous.ly||*rx!=test_previous.rx||*ry!=test_previous.ry)){
    { static int rms=-1; if(rms<0) rms=getenv("SWR_TEST_RECORD_MS")!=NULL;
      if(rms) frame= test_clock_start? (u32)((plat_ns()-test_clock_start)/1000000ull) : 0; }
    fprintf(test_record,"%u,%llx,%d,%d,%d,%d\n",frame,(unsigned long long)*b,*lx,*ly,*rx,*ry);fflush(test_record);
    test_previous=(TestInput){frame,*b,*lx,*ly,*rx,*ry};test_recorded=1;
  }
}

/* Mouse free aim. Dread aims freely while L is held, in the left stick's direction: while the mouse button set to l
   (right by default) is held, the mouse moves a virtual stick, which turns the aim. It starts centred (the arm points
   ahead), the mouse pushes it, and it stays where it was pushed (a stick needs no holding): ~150 counts at 100%
   sensitivity swing it from centre to the edge. The other mouse buttons press their Switch buttons */
static int g_mb_bit[5]={-2,-2,-2,-2,-2};   /* -2 not parsed yet, -1 none */
void mouse_map_reset(void){ g_mb_bit[0]=-2; }
static void mouse_map(void){
  if(g_mb_bit[0]!=-2) return;
  extern char g_opt_mouse_buttons[]; static const struct { const char* n; int bit; } N[]={{"a",0},{"b",1},{"x",2},{"y",3},
    {"lstick",4},{"rstick",5},{"l",6},{"r",7},{"zl",8},{"zr",9},{"plus",10},{"minus",11}};
  const char* p=g_opt_mouse_buttons;
  for(int i=0;i<5;i++){ char t[16]; int k=0; while(*p==' ') p++; while(*p && *p!=',' && k<15) t[k++]=(char)tolower((unsigned char)*p++); t[k]=0; if(*p==',') p++;
    g_mb_bit[i]=-1; for(size_t j=0;j<sizeof N/sizeof *N;j++) if(!strcmp(t,N[j].n)) g_mb_bit[i]=N[j].bit; } }
int mouse_aim_button(void){ mouse_map(); int m=0; for(int i=0;i<5;i++) if(g_mb_bit[i]==6) m|=1<<i; return m&~kb_mouse_mask(); }   /* the mouse buttons set to L (not ones keyboard_map uses) */
/* test only: SWR_TEST_MOUSE="FRAME:DX,DY,BUTTONS;..." adds that movement at that guest frame and holds those buttons
   (hex, 1 left 2 right 4 middle) from there to the next entry */
static void mouse_test(LONG* dx, LONG* dy, LONG* btn){
  static const char* s; static int init, held; if(!init){ init=1; s=getenv("SWR_TEST_MOUSE"); }
  if(!s) return; extern int g_frames;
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
  LONG dx=InterlockedExchange(&g_mdx,0), dy=InterlockedExchange(&g_mdy,0), btn=g_mbtn|(LONG)tap_hold((u64)InterlockedExchange(&g_mtap,0),&tap,&tap_until);
  static float vx, vy; static int was, pway; extern int swr_game_menu(void);
  mouse_test(&dx,&dy,&btn);
  btn&=~kb_mouse_mask();   /* those act as keys (wndproc) */
  int menu=swr_game_menu();   /* the game's menus: the mouse buttons stay buttons, nothing aims, so the movement keys pick (#179) */
  if((menu || !g_opt_mouse_aim || !g_opt_mouse_toggle) && InterlockedExchange(&g_aim_on,0)) ClipCursor(NULL);   /* a toggled aim ends there, and with its setting */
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

void video_poll(void){
  static u64 tap, tap_until;
  u64 k=keys_held|tap_hold(keys_tapped,&tap,&tap_until), b=0;keys_tapped=0;
  { extern u64 swr_kb_space(u64); k=swr_kb_space(k); }
  i32 lx=axis(k,40,42), ly=axis(k,43,41), rx=axis(k,44,46), ry=axis(k,47,45);
  int full= (lx||ly? 1 : 0)|(rx||ry? 2 : 0);   /* sticks pushed by keys or the mouse (g_stick_full, svc_hid.c) */
  int sdl_on=sdl_poll(&b,&lx,&ly,&rx,&ry);
  extern int g_opt_ctrl_api;
  { static int seen; if(sdl_on && !(seen&1) && (b&0xFFFF)){ seen|=1; LOG("input: first button press seen through SDL3\n"); } }
  /* controller_index names a pad SDL has: only that one plays. XInput's slots have their own order, so its first pad could
     be another player's, and was mixed in. A motor left on there is switched off once */
  int one= sdl_on && g_one>=0;
  if(one && g_xpad>=0){ if(xset){ XVIB v={0,0}; xset((DWORD)g_xpad,&v); } g_xpad=-1; }
  int xconn=0, xread= xget && !one && (!sdl_on || g_opt_ctrl_api!=1);
  if(xread){   /* auto: XInput pads also read directly, so they work even if SDL misses them */
    for(DWORD i=0;i<4;i++){ XST s; if(!xin_state(i,&s)) continue; XGP* g=&s.Gamepad; WORD x=g->wButtons; if(x&0x0400) b|=PAD_HOME;
      /* map by position like a Switch pad: A right (xbox B), B bottom (xbox A), X top, Y left */
      if(x&0x2000) b|=1<<0; if(x&0x1000) b|=1<<1; if(x&0x8000) b|=1<<2; if(x&0x4000) b|=1<<3;
      if(x&0x0040) b|=1<<4; if(x&0x0080) b|=1<<5; if(x&0x0100) b|=1<<6; if(x&0x0200) b|=1<<7;
      if(g->bLeftTrigger>60) b|=1<<8; if(g->bRightTrigger>60) b|=1<<9;
      if(x&0x0010) b|=1<<10; if(x&0x0020) b|=1<<11;
      if(x&0x0004) b|=1<<12; if(x&0x0001) b|=1<<13; if(x&0x0008) b|=1<<14; if(x&0x0002) b|=1<<15;
      if(!lx&&!ly){ lx=g->sThumbLX; ly=g->sThumbLY; stick_dz(&lx,&ly,0); } if(!rx&&!ry){ rx=g->sThumbRX; ry=g->sThumbRY; stick_dz(&rx,&ry,1); }
      { static int xseen; if(!xseen && x){ xseen=1; LOG("input: first button press seen through XInput (pad %lu)\n",(unsigned long)i); } }
      if(xset && g_xpad>=0 && g_xpad!=(int)i){ XVIB v={0,0}; xset((DWORD)g_xpad,&v); }   /* another pad now: the old one would rumble on */
      g_xpad=(int)i; xconn=1;
      break; }
  }
  u64 phys=b; i32 plx=lx, ply=ly; b&=~PAD_HOME;
  int fz_latch;
  { /* freeze on focus / controller loss (main.c): player 1's controller = the chosen SDL pad, any SDL or XInput pad while every
       pad plays; the chosen one gone = gone, whatever else is connected. A button or a stick pushed out is a controller press */
    extern int swr_autofreeze_poll(int,int,int,int);
    int pad= sdl_ok || xread? (sdl_npad>0 || xconn) && !sdl3_player1_away() : -1;
    static u64 pb; static int ps; u64 bb=phys&(0xFFFFull|PAD_HOME); int st= abs(lx)>16000 || abs(ly)>16000 || abs(rx)>16000 || abs(ry)>16000;
    int pressed= (InterlockedExchange(&g_kbm_press,0)? 1 : 0) | ((bb&~pb) || (st && !ps)? 2 : 0); pb=bb; ps=st;
    fz_latch=swr_autofreeze_poll(g_app_active,pad,pressed,(k&0xFF000000FFFFull) || g_mbtn || bb || st); }
  { extern void prompts_input_seen(int); extern int g_opt_mouse_aim;   /* the device in use, for the prompts' keys or buttons (#94) */
    if((k&0xFF000000FFFFull) || (g_opt_mouse_aim && g_mbtn)) prompts_input_seen(1);
    else if((phys&0xFFFF) || abs(lx)>12000 || abs(ly)>12000 || abs(rx)>12000 || abs(ry)>12000) prompts_input_seen(0); }
  b=swr_pad_remap(b)|(k&0xFFFFull);
  /* stick-as-button bits 16..23 */
  if(lx<-16000) b|=1ull<<16; if(ly>16000) b|=1ull<<17; if(lx>16000) b|=1ull<<18; if(ly<-16000) b|=1ull<<19;
  if(rx<-16000) b|=1ull<<20; if(ry>16000) b|=1ull<<21; if(rx>16000) b|=1ull<<22; if(ry<-16000) b|=1ull<<23;
  if(g_script[0]){ /* test input like the X11 backend: "ms:hex,ms:hex,..." holds those buttons for 300 ms */
    u64 el=(plat_ns()-g_start)/1000000ull; const char* p=g_script;
    while(*p){ u64 t=strtoull(p,(char**)&p,10); if(*p!=':') break; p++; u64 m=strtoull(p,(char**)&p,16); if(el>=t && el<t+300){ b|=m; if(m&(1ull<<16))lx=-32767; if(m&(1ull<<18))lx=32767; if(m&(1ull<<17))ly=32767; if(m&(1ull<<19))ly=-32767; if(m&(1ull<<20))rx=-32767; if(m&(1ull<<22))rx=32767; if(m&(1ull<<21))ry=32767; if(m&(1ull<<23))ry=-32767; } if(*p==',') p++; } }
  test_input_apply(&b,&lx,&ly,&rx,&ry);
  { extern u64 swr_menu_buttons(u64); b=swr_menu_buttons(b); }   /* menu_buttons=swap (main.c), after the test replay like a player's own presses */
  if(test_replay){ phys=b; plx=lx; ply=ly; full=0; }   /* tests drive the menu with the replayed buttons */
  { extern int ov_pad(unsigned long long phys, int lx, int ly);   /* dread_ui/ov.cpp: 1 = the menu has the controller */
    if(!g_app_active && !test_replay){ phys=0; plx=ply=0; }   /* in the background: the controller cannot open or drive the menu (two instances, one pad) */
    { extern void ov_pad_rs(int ry); ov_pad_rs(g_app_active || test_replay ? ry : 0); }   /* the right stick scrolls the menu's panes */
    if(ov_pad(phys,plx,ply)){ b=0; lx=ly=rx=ry=0; } }
  int photo_on=0;
  { extern int photo_input(u64,int,int,int,int);   /* photo.c: photo mode takes the controls (the game gets none) */
    if(photo_input(ov_is_open()? 0 : b|(phys&PAD_HOME),lx,ly,rx,ry)){ b=0; lx=ly=rx=ry=0; photo_on=1; } }
  i32 sx=lx, sy=ly;
  if(!ov_is_open()) mouse_apply(&b,&lx,&ly);
  else { InterlockedExchange(&g_mtap,0); InterlockedExchange(&g_mdx,0); InterlockedExchange(&g_mdy,0); }   /* the menu uses the mouse itself while open; its movement is not aim afterwards */
  gyro_apply(&b,&lx,&ly,ov_is_open() || photo_on);   /* gyro aim (gyro.c), after the mouse */
  if(lx!=sx || ly!=sy) full|=1;
  { static int was; int o=ov_is_open(); if(o!=was){ was=o; if(g_hwnd) PostMessageA(g_hwnd,WM_APP+12,(WPARAM)o,0); } }   /* cursor for the menu (#99) */
  { /* rumble (svc_hid.c hid_rumble_get) to the pads input comes from: on a change, else refreshed every 100 ms
       (SDL's rumble runs for the duration given, so it stops by itself when the game stops sending) */
    extern void hid_rumble_get(float*,float*); float lo, hi; hid_rumble_get(&lo,&hi);
    { extern int hd_rumble_open(void* (*)(const char*));   /* HD rumble (rumble_hd.c, its own thread) */
      if(sdl_ok){ hd_rumble_open(sdl3_sym); rumble_ren_pads(sdl_pad,sdl_npad,g_one); } }   /* and RenHDrum (rumble_ren.c): the pads that play */
    static unsigned short plo=1, phi=1; static u64 last; u64 now=plat_ns();
    unsigned short ulo=(unsigned short)(lo*65535.0f), uhi=(unsigned short)(hi*65535.0f);
    if(ulo!=plo || uhi!=phi || ((ulo||uhi) && now-last>100000000ull)){ plo=ulo; phi=uhi; last=now;
      extern int hd_rumble_covers(int,const char*);
      if(sdl_ok){ int p1=g_one, first= p1>=0? p1 : 0, lastp= p1>=0? p1+1 : sdl_npad;
        for(int i=first;i<lastp;i++){ int t=sdl3_type(sdl_pad[i]);
          if(rumble_ren_covers(sdl_pad[i]) || hd_rumble_covers(t,NULL)) continue;   /* a Nintendo pad / DualSense: HD rumble (rumble_hd.c) plays it */
          sdl3_rumble(sdl_pad[i],ulo,uhi,ulo||uhi? 250 : 0); } }
      if(xset && g_xpad>=0 && !rumble_ren_xbox()){ XVIB v={ulo,uhi}; xset((DWORD)g_xpad,&v); } } }
  { static int reg; if(!reg && sdl_ok){ reg=1; extern void rumble_stop_all(void); atexit(rumble_stop_all); } }
  { extern u64 skip_hold_filter(u64); if(!ov_is_open()) b=skip_hold_filter(b); }   /* main.c: hold - to skip a cutscene */
  { extern unsigned long long ov_hold_filter(unsigned long long); b=ov_hold_filter(b); }   /* dread_ui/ov.cpp: a plugin's "hold (-) to accept" takes its button */
  { extern int plugins_input(PadState*);   /* plugin/plugin.c: code mods filter or take the input (a chat line open) */
    PadState t={b,lx,ly,rx,ry,0,0,0}; if(plugins_input(&t)){ b=0; lx=ly=rx=ry=0; } else { b=t.buttons; lx=t.lx; ly=t.ly; rx=t.rx; ry=t.ry; } }
  if(fz_latch){ b=0; lx=ly=rx=ry=0; }   /* the press that ended a controller freeze stays out of the game until let go */
  { extern int g_stick_full; g_stick_full=full; }
  g_pad.buttons=b; g_pad.lx=lx; g_pad.ly=ly; g_pad.rx=rx; g_pad.ry=ry;
  { extern volatile u64 g_cheat_keys; g_cheat_keys=b; }   /* cheats.c keypress conditions: the buttons the game gets, after every filter (menu, plugins, a window in the background) */
}

/* Every pad's motors off, now and for good: the game is closing (normal exit, a fatal error, a crash, atexit). A pad
   keeps its last rumble state until told otherwise, so without this a rumble playing at exit kept going after the game
   was gone (#93). HD rumble pads get their stop from their own thread, which sees the mute within a millisecond. */
void rumble_stop_all(void){
  extern volatile int g_rumble_mute; static volatile LONG once; if(InterlockedExchange(&once,1)) return;
  InterlockedOr((volatile LONG*)&g_rumble_mute,2);
  if(sdl_ok) for(int i=0;i<sdl_npad;i++) sdl3_rumble(sdl_pad[i],0,0,0);
  xinput_rumble_off();
  Sleep(60); }

void backend_test_guest_start(void){if(g_script[0]&&getenv("SWR_SCRIPT_GUEST_CLOCK"))g_start=plat_ns();
  if(getenv("SWR_TEST_SCRIPT_MS") || getenv("SWR_TEST_RECORD_MS")){ test_ms=getenv("SWR_TEST_SCRIPT_MS")!=NULL; test_clock_start=plat_ns(); LOG("test input clock: start_ns=%llu\n",(unsigned long long)test_clock_start); } }

void frontend_frame(void){
  extern u64 gpu_gl_screenshot(const char* path);
  if(g_script[0] || getenv("SWR_TEST_SCRIPT")){
    static int configured;static const char*times;static const char*prefix;static u64 next;
    if(!configured){configured=1;times=getenv("SWR_TEST_CAPTURE_MS");prefix=getenv("SWR_TEST_CAPTURE_PREFIX");if(times&&prefix)next=strtoull(times,(char**)&times,10);else times=NULL;}
    u64 elapsed=(plat_ns()-g_start)/1000000ull;
    if(times&&next&&elapsed>=next){char path[240];snprintf(path,sizeof path,"%s-%llu",prefix,(unsigned long long)next);
      LOG("test capture: due=%llu elapsed=%llu ns=%llu\n",(unsigned long long)next,(unsigned long long)elapsed,(unsigned long long)plat_ns());gpu_gl_screenshot(path);
      if(*times==','){times++;next=strtoull(times,(char**)&times,10);}else{times=NULL;next=0;}
    }
  }


  if(getenv("SWR_TEST_SCRIPT")){
    static int configured;static const char*times;static const char*prefix;static u64 next;
    if(!configured){configured=1;times=getenv("SWR_TEST_CAPTURE_FRAMES");prefix=getenv("SWR_TEST_CAPTURE_PREFIX");if(times&&prefix)next=strtoull(times,(char**)&times,10);else times=NULL;}
    extern int swr_test_frames(void); if(times&&next&&(u64)swr_test_frames()>=next){char path[1024];snprintf(path,sizeof path,"%s-f%llu",prefix,(unsigned long long)next);
      LOG("test capture: requested_frame=%llu actual_frame=%d ns=%llu\n",(unsigned long long)next,g_frames,(unsigned long long)plat_ns());gpu_gl_screenshot(path);
      if(*times==','){times++;next=strtoull(times,(char**)&times,10);}else{times=NULL;next=0;}
    }

    {static int changed;const char*target=getenv("SWR_TEST_FPS_AFTER_LOAD");
      static int at=-1; if(at<0){ const char* e=getenv("SWR_TEST_FPS_AFTER_FRAME"); at= e? atoi(e) : 2300; }   /* the frame it switches at */
      if(target&&!changed&&g_frames>=at){int fps=atoi(target);if(fps<0||(fps>0&&fps<30)||fps>360){WARN("test FPS: invalid target\n");ExitProcess(2);}
        changed=1;g_opt_fps=fps;LOG("test FPS: selected=%d frame=%d ns=%llu\n",fps,g_frames,(unsigned long long)plat_ns());
      }
    }
    static u64 heartbeat;u64 now=plat_ns();if(!heartbeat||now-heartbeat>=1000000000ull){heartbeat=now;LOG("test heartbeat: frame=%d fps_limit=%d ns=%llu\n",g_frames,g_opt_fps,(unsigned long long)now);}
    /* SWR_TEST_CRASH_FRAME=N: a crash inside a C-library DLL on this runtime thread (tests the crash report) */
    { const char*cr=getenv("SWR_TEST_CRASH_FRAME"); if(cr&&(u64)g_frames>=strtoull(cr,NULL,10)){ void*(*volatile ms)(void*,int,size_t)=memset; ms((void*)(uintptr_t)0x10,0,16); } }
    /* SWR_TEST_FREEZE_FRAME=N: freeze the game there (#129 freeze), so desktop grabs of runs with other settings show the same frame */
    { static int fz; const char*f=getenv("SWR_TEST_FREEZE_FRAME"); if(f&&!fz&&(u64)g_frames>=strtoull(f,NULL,10)){ extern void swr_freeze_toggle(const char*); fz=1; swr_freeze_toggle("test"); } }
    const char*stop=getenv("SWR_TEST_EXIT_FRAME"),*stop_ms=getenv("SWR_TEST_EXIT_MS");
    if((stop&&(u64)swr_test_frames()>=strtoull(stop,NULL,10)) || (stop_ms&&test_clock_start&&(plat_ns()-test_clock_start)/1000000ull>=strtoull(stop_ms,NULL,10))){LOG("test complete: frame=%d\n",g_frames);extern void save_backup_finish(void);save_backup_finish();extern void save_hints(void);save_hints();if(getenv("SWR_VK_RECIPES_RECORD")){extern void snxvk_exit(void);snxvk_exit();}
      {extern void* g_code_mod;extern void* plat_dl_sym(void*,const char*);void(*gd)(void)=g_code_mod?(void(*)(void))plat_dl_sym(g_code_mod,"swr_gcov_dump"):NULL;if(gd){LOG("test: writing the PGO profile\n");gd();}}   /* PGO training builds only */
      {extern void gpu_gl_rec_finish(void);gpu_gl_rec_finish();}log_flush();fflush(NULL);TerminateProcess(GetCurrentProcess(),0);}   /* as a normal quit (main.c): with ExitProcess the graphics driver's DLL detach ran while the GL thread was still in a call, and Intel's OpenGL driver crashed there */
  }

  if(g_shot_req){ g_shot_req=0; char p[400]; SYSTEMTIME t; GetLocalTime(&t); path_mkdir(SP_LOGS,"captures");
    snprintf(p,sizeof p,"%scaptures/screenshot_%04d%02d%02d_%02d%02d%02d",path_cwd(SP_LOGS),t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond); gpu_gl_screenshot(p); }
  if(g_seconds && plat_ns()-g_start>=(u64)g_seconds*1000000000ull){
    u64 h=gpu_gl_screenshot(g_shot[0]? g_shot : NULL); fprintf(stderr,"\nframes=%d hash=%016llx\n",g_frames,(unsigned long long)h);
    extern void save_backup_finish(void); save_backup_finish(); extern void save_hints(void); save_hints(); { extern void gpu_gl_rec_finish(void); gpu_gl_rec_finish(); } log_flush(); fflush(NULL); TerminateProcess(GetCurrentProcess(),0); }   /* see the test exit above */
}

int backend_glq_ok(void){ return 1; }   /* GL calls go through glq */

/* plugin API window_focused (plugin.c): the app is active (WM_ACTIVATEAPP) */
int backend_window_focused(void){ return g_app_active; }
