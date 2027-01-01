/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* SDL3, loaded at run time, for everything that used SDL2: controllers (backend_win32.c / backend_linux.c and the Play
   screen's dread_ui/fe_sys*.cpp), HD rumble's raw HID access (rumble_hd.c), the DualSense's USB audio device and the
   Linux sound output (audio.c), and on Linux the SDL window for both renderers: the Vulkan surface for
   renderer=vulkan_native and OpenGL contexts for renderer=opengl (backend_linux.c).
   SDL3 3.4 drives the Switch 2 controllers (Pro, Joy-Con, GameCube), which SDL2 does not know (#64: on Linux the Switch
   2 Pro sent nothing until Steam re-initialised it on a re-plug): they send no input until an init sequence goes to
   their USB bulk interface, which SDL3 does through libusb. So the bundled SDL3 is built with libusb, loaded by SDL3
   itself when such a controller is plugged in (libusb-1.0.dll / libusb-1.0.so.0 next to it; without it, or without the
   permission to open the USB device, the Switch 2 pad is just not listed and everything else works). Windows: SDL3.dll
   next to the game. Linux: lib/libSDL3.so.0 next to the game (the AppImage's AppRun puts it there), else the system's.
   The public SDL3 3.4.22 headers are vendored under runtime/sdl3/include/SDL3 (switchrecomp.py adds that include path). */
#include "rt.h"
#include "sdl3.h"
#include "rumble_ren.h"
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <dirent.h>
#include <unistd.h>
#include <time.h>
#endif

static void* g_h; static char g_where[1100];
static int g_tried, g_pads;   /* g_pads: 0 not started, 1 working, -1 failed */
#define F(ret, name, args) static ret (*name) args;
F(bool, s_Init, (unsigned)) F(void, s_QuitSubSystem, (unsigned)) F(bool, s_SetHint, (const char*, const char*)) F(const char*, s_GetError, (void))
F(int, s_GetVersion, (void)) F(void, s_free, (void*)) F(void, s_PumpEvents, (void)) F(void, s_UpdateGamepads, (void))
F(unsigned*, s_GetGamepads, (int*)) F(void*, s_OpenGamepad, (unsigned)) F(void, s_CloseGamepad, (void*)) F(bool, s_GamepadConnected, (void*))
F(unsigned, s_GetGamepadID, (void*)) F(const char*, s_GetGamepadName, (void*)) F(const char*, s_GetGamepadNameForID, (unsigned))
F(bool, s_GetGamepadButton, (void*, int)) F(short, s_GetGamepadAxis, (void*, int)) F(bool, s_RumbleGamepad, (void*, unsigned short, unsigned short, unsigned))
F(int, s_GetGamepadType, (void*)) F(int, s_GetGamepadTypeForID, (unsigned)) F(unsigned short, s_GetGamepadVendor, (void*)) F(unsigned short, s_GetGamepadProduct, (void*))
F(unsigned short, s_GetGamepadVendorForID, (unsigned)) F(unsigned short, s_GetGamepadProductForID, (unsigned)) F(bool, s_GamepadHasButton, (void*, int))
F(void, s_SetGamepadEventsEnabled, (bool)) F(void, s_SetJoystickEventsEnabled, (bool))
F(char*, s_GetGamepadMapping, (void*)) F(int, s_AddGamepadMapping, (const char*))   /* optional: looked up, not required */
#undef F

void* sdl3_sym(const char* n){
  if(!g_h) return NULL;
#ifdef _WIN32
  return (void*)GetProcAddress((HMODULE)g_h,n);
#else
  return dlsym(g_h,n);
#endif
}
const char* sdl3_where(void){ return g_where; }

#ifndef _WIN32
static void* try_dl(const char* dir, const char* name, int global){
  char p[1200]; snprintf(p,sizeof p,"%s%s",dir,name);
  void* h=dlopen(p,RTLD_NOW|(global? RTLD_GLOBAL : RTLD_LOCAL));
  if(h && !global) snprintf(g_where,sizeof g_where,"%s",p);
  return h; }
#endif

int sdl3_load(void){
  if(g_tried) return g_h!=NULL; g_tried=1;
  if(getenv("SWR_NO_SDL")){ LOG("input: SDL turned off (SWR_NO_SDL)\n"); return 0; }
#ifdef _WIN32
  { char p[1200]; snprintf(p,sizeof p,"%sSDL3.dll",g_exedir);
    /* SDL3 loads libusb-1.0.dll by name: Windows looks in the EXE's folder first, where it is */
    g_h=(void*)LoadLibraryA(p); if(g_h) snprintf(g_where,sizeof g_where,"%s",p);
    else { g_h=(void*)LoadLibraryA("SDL3.dll"); if(g_h) snprintf(g_where,sizeof g_where,"SDL3.dll (from the system)"); } }
  if(!g_h){ LOG("input: SDL3.dll not found next to the game: only Xbox (XInput) controllers work\n"); return 0; }
#else
  { /* the game's own copy first (lib/ next to the program, put there by the AppImage), then the system's. libusb is
       loaded first from the same folder and globally, so SDL3's later dlopen("libusb-1.0.so.0") finds that one */
    char dir[1100]; snprintf(dir,sizeof dir,"%slib/",g_exedir);
    void* u=try_dl(dir,"libusb-1.0.so.0",1); (void)u;
    g_h=try_dl(dir,"libSDL3.so.0",0);
    if(!g_h){ g_h=dlopen("libSDL3.so.0",RTLD_NOW|RTLD_LOCAL); if(g_h) snprintf(g_where,sizeof g_where,"libSDL3.so.0 (from the system)"); } }
  if(!g_h){ LOG("input: SDL3 (libSDL3.so.0) not found: keyboard only\n"); return 0; }
#endif
#define L(v,n) *(void**)&v=sdl3_sym(n); if(!v){ LOG("input: %s lacks %s: no controllers through SDL\n",g_where,n); g_h=NULL; return 0; }
  L(s_Init,"SDL_Init") L(s_QuitSubSystem,"SDL_QuitSubSystem") L(s_SetHint,"SDL_SetHint") L(s_GetError,"SDL_GetError") L(s_GetVersion,"SDL_GetVersion")
  L(s_free,"SDL_free") L(s_PumpEvents,"SDL_PumpEvents") L(s_UpdateGamepads,"SDL_UpdateGamepads") L(s_GetGamepads,"SDL_GetGamepads")
  L(s_OpenGamepad,"SDL_OpenGamepad") L(s_CloseGamepad,"SDL_CloseGamepad") L(s_GamepadConnected,"SDL_GamepadConnected") L(s_GetGamepadID,"SDL_GetGamepadID")
  L(s_GetGamepadName,"SDL_GetGamepadName") L(s_GetGamepadNameForID,"SDL_GetGamepadNameForID") L(s_GetGamepadButton,"SDL_GetGamepadButton")
  L(s_GetGamepadAxis,"SDL_GetGamepadAxis") L(s_RumbleGamepad,"SDL_RumbleGamepad") L(s_GetGamepadType,"SDL_GetGamepadType")
  L(s_GetGamepadTypeForID,"SDL_GetGamepadTypeForID") L(s_GetGamepadVendor,"SDL_GetGamepadVendor") L(s_GetGamepadProduct,"SDL_GetGamepadProduct")
  L(s_GetGamepadVendorForID,"SDL_GetGamepadVendorForID") L(s_GetGamepadProductForID,"SDL_GetGamepadProductForID") L(s_GamepadHasButton,"SDL_GamepadHasButton")
  L(s_SetGamepadEventsEnabled,"SDL_SetGamepadEventsEnabled") L(s_SetJoystickEventsEnabled,"SDL_SetJoystickEventsEnabled")
#undef L
  *(void**)&s_GetGamepadMapping=sdl3_sym("SDL_GetGamepadMapping"); *(void**)&s_AddGamepadMapping=sdl3_sym("SDL_AddGamepadMapping");
  { int v=s_GetVersion(); LOG("input: SDL %d.%d.%d from %s\n",v/1000000,v/1000%1000,v%1000,g_where); }
  return 1; }

/* ---------------------------------------------------------------- SDL video (window, Vulkan surface, OpenGL; backend_linux.c)
   Its symbols are looked up on first use, apart from the gamepad ones above: an SDL3 without them (not the bundled
   3.4.22) just has no SDL window, and controllers and audio still work. The vendored headers (runtime/sdl3/include) are
   upstream's 3.4.22. Order: sdl3_video_init(), then sdl3_app_metadata() and sdl3_window_create(), then sdl3_vk_*
   (only after a Vulkan window was made; SDL_Vulkan_GetInstanceExtensions would crash on an SDL3 built without Vulkan
   otherwise), or sdl3_gl_load() and the sdl3_gl_* wrappers for an OpenGL window. backend_linux.c's video_poll() uses
   sdl3_poll_event() with an SDL_Event. A window icon is not wrapped: backend_linux.c's X11 path does not set one either
   (metroid-dread.desktop has the icon). */
static int g_video;   /* 0 not started, 1 ready, -1 failed */
static int g_video_hint;   /* SDL_HINT_VIDEO_DRIVER was set here; clear it on quit */
static char g_vdriver[32];
static void* g_vk_window;   /* the Vulkan window: sdl3_vk_extensions/surface only work once one exists */
static int g_gl_tried, g_gl_ok;   /* SDL_GL_* symbols resolved */
#define FV(ret, name, args) static ret (*v_##name) args;
FV(bool, InitSubSystem, (SDL_InitFlags)) FV(void, QuitSubSystem, (SDL_InitFlags))
FV(SDL_InitFlags, WasInit, (SDL_InitFlags)) FV(bool, ResetHint, (const char*))
FV(bool, SetAppMetadata, (const char*, const char*, const char*)) FV(const char*, GetCurrentVideoDriver, (void))
FV(SDL_Window*, CreateWindow, (const char*, int, int, SDL_WindowFlags)) FV(void, DestroyWindow, (SDL_Window*))
FV(bool, GetWindowSizeInPixels, (SDL_Window*, int*, int*)) FV(SDL_WindowID, GetWindowID, (SDL_Window*))
FV(bool, ShowWindow, (SDL_Window*)) FV(bool, SetWindowTitle, (SDL_Window*, const char*))
FV(bool, SetWindowPosition, (SDL_Window*, int, int)) FV(bool, SetWindowMinimumSize, (SDL_Window*, int, int))
FV(bool, SetWindowResizable, (SDL_Window*, bool)) FV(bool, SetWindowFullscreen, (SDL_Window*, bool))
FV(bool, SetWindowRelativeMouseMode, (SDL_Window*, bool)) FV(bool, SetWindowMouseGrab, (SDL_Window*, bool))
FV(bool, ShowCursor, (void)) FV(bool, HideCursor, (void)) FV(void, WarpMouseInWindow, (SDL_Window*, float, float))
FV(bool, StartTextInput, (SDL_Window*)) FV(bool, StopTextInput, (SDL_Window*))
FV(SDL_PropertiesID, GetWindowProperties, (SDL_Window*))
FV(bool, GetBooleanProperty, (SDL_PropertiesID, const char*, bool)) FV(float, GetFloatProperty, (SDL_PropertiesID, const char*, float))
FV(SDL_DisplayID, GetDisplayForWindow, (SDL_Window*)) FV(SDL_PropertiesID, GetDisplayProperties, (SDL_DisplayID))
FV(bool, GetDisplayBounds, (SDL_DisplayID, SDL_Rect*)) FV(const SDL_DisplayMode*, GetCurrentDisplayMode, (SDL_DisplayID))
FV(const char*, GetDisplayName, (SDL_DisplayID))
FV(char const* const*, Vulkan_GetInstanceExtensions, (Uint32*))
FV(bool, Vulkan_CreateSurface, (SDL_Window*, VkInstance, const struct VkAllocationCallbacks*, VkSurfaceKHR*))
FV(void, Vulkan_DestroySurface, (VkInstance, VkSurfaceKHR, const struct VkAllocationCallbacks*))
FV(bool, PollEvent, (SDL_Event*))
FV(bool, GL_SetAttribute, (SDL_GLAttr, int)) FV(SDL_GLContext, GL_CreateContext, (SDL_Window*))
FV(bool, GL_MakeCurrent, (SDL_Window*, SDL_GLContext)) FV(bool, GL_SwapWindow, (SDL_Window*))
FV(bool, GL_SetSwapInterval, (int)) FV(SDL_FunctionPointer, GL_GetProcAddress, (const char*))
FV(bool, GL_DestroyContext, (SDL_GLContext))
#undef FV

int sdl3_video_ok(void){ return g_video==1; }
const char* sdl3_video_driver(void){ return g_video==1? g_vdriver : NULL; }
const char* sdl3_error(void){ return s_GetError? s_GetError() : "SDL3 not loaded"; }
static int vbool(bool ok, const char* what){ if(ok) return 1; LOG("display: SDL %s failed: %s\n", what, sdl3_error()); return 0; }
static void video_hint_clear(void){
  if(!g_video_hint) return;
  if(v_ResetHint) v_ResetHint(SDL_HINT_VIDEO_DRIVER); else s_SetHint(SDL_HINT_VIDEO_DRIVER, "");
  g_video_hint=0; }
static int drv_listed(const char* drv, const char* list){
  for(const char* p=list; p && *p; ){ const char* e=strchr(p,','); size_t n=e? (size_t)(e-p) : strlen(p);
    if(strlen(drv)==n && !strncmp(drv,p,n)) return 1; p=e? e+1 : NULL; }
  return 0; }

int sdl3_video_init(const char* drivers){
  if(g_video) return g_video==1;
  if(!sdl3_load()){ g_video=-1; return 0; }
#define LV(v,n) *(void**)&v=sdl3_sym(n); if(!v){ LOG("display: %s lacks %s: SDL window unavailable\n",g_where,n); g_video=-1; return 0; }
  LV(v_InitSubSystem,"SDL_InitSubSystem") LV(v_QuitSubSystem,"SDL_QuitSubSystem") LV(v_WasInit,"SDL_WasInit")
  LV(v_SetAppMetadata,"SDL_SetAppMetadata") LV(v_GetCurrentVideoDriver,"SDL_GetCurrentVideoDriver")
  LV(v_CreateWindow,"SDL_CreateWindow") LV(v_DestroyWindow,"SDL_DestroyWindow") LV(v_GetWindowSizeInPixels,"SDL_GetWindowSizeInPixels")
  LV(v_GetWindowID,"SDL_GetWindowID") LV(v_ShowWindow,"SDL_ShowWindow") LV(v_SetWindowTitle,"SDL_SetWindowTitle")
  LV(v_SetWindowPosition,"SDL_SetWindowPosition") LV(v_SetWindowMinimumSize,"SDL_SetWindowMinimumSize") LV(v_SetWindowResizable,"SDL_SetWindowResizable")
  LV(v_SetWindowFullscreen,"SDL_SetWindowFullscreen") LV(v_SetWindowRelativeMouseMode,"SDL_SetWindowRelativeMouseMode")
  LV(v_SetWindowMouseGrab,"SDL_SetWindowMouseGrab") LV(v_ShowCursor,"SDL_ShowCursor") LV(v_HideCursor,"SDL_HideCursor")
  LV(v_WarpMouseInWindow,"SDL_WarpMouseInWindow") LV(v_StartTextInput,"SDL_StartTextInput") LV(v_StopTextInput,"SDL_StopTextInput")
  LV(v_GetWindowProperties,"SDL_GetWindowProperties") LV(v_GetBooleanProperty,"SDL_GetBooleanProperty") LV(v_GetFloatProperty,"SDL_GetFloatProperty")
  LV(v_GetDisplayForWindow,"SDL_GetDisplayForWindow") LV(v_GetDisplayProperties,"SDL_GetDisplayProperties")
  LV(v_GetDisplayBounds,"SDL_GetDisplayBounds") LV(v_GetCurrentDisplayMode,"SDL_GetCurrentDisplayMode") LV(v_GetDisplayName,"SDL_GetDisplayName")
  LV(v_Vulkan_GetInstanceExtensions,"SDL_Vulkan_GetInstanceExtensions") LV(v_Vulkan_CreateSurface,"SDL_Vulkan_CreateSurface")
  LV(v_Vulkan_DestroySurface,"SDL_Vulkan_DestroySurface") LV(v_PollEvent,"SDL_PollEvent")
#undef LV
  *(void**)&v_ResetHint=sdl3_sym("SDL_ResetHint");   /* optional: only to clear the hint on quit */
  int was_video= v_WasInit(SDL_INIT_VIDEO)!=0;
  if(drivers && *drivers){
    if(!was_video){ s_SetHint(SDL_HINT_VIDEO_DRIVER, drivers); g_video_hint=1; }
    else LOG("display: SDL video was already started before the driver hint (%s)\n", drivers); }
  /* a scaled Wayland desktop: the window's size, the mouse and the picture in real pixels, not a smaller picture the
     compositor enlarges. SDL turns it off by itself where the compositor can't do it; the variable of the same name wins */
  if(!getenv(SDL_HINT_VIDEO_WAYLAND_SCALE_TO_DISPLAY)) s_SetHint(SDL_HINT_VIDEO_WAYLAND_SCALE_TO_DISPLAY,"1");
  /* text input is on while the in-game menu is open (its own on-screen keyboard is osk.cpp): without this SDL's X11
     driver opens Steam's keyboard over it when no real one is attached, as in a Steam Deck's Game Mode */
  if(!getenv(SDL_HINT_ENABLE_SCREEN_KEYBOARD)) s_SetHint(SDL_HINT_ENABLE_SCREEN_KEYBOARD,"0");
  if(!v_InitSubSystem(SDL_INIT_VIDEO)){ LOG("display: SDL video could not start: %s\n", sdl3_error()); video_hint_clear(); g_video=-1; return 0; }
  { const char* drv=v_GetCurrentVideoDriver(); snprintf(g_vdriver,sizeof g_vdriver,"%s",drv? drv : "?"); }
  if(drivers && *drivers && !drv_listed(g_vdriver,drivers)) LOG("display: SDL video is on %s, not the requested driver list (%s)\n", g_vdriver, drivers);
  g_video=1;
  LOG("display: SDL video on %s (%s)\n", g_vdriver, g_where);
  return 1; }

void sdl3_video_quit(void){
  if(g_video==1) v_QuitSubSystem(SDL_INIT_VIDEO);
  video_hint_clear();
  g_video=0; g_vdriver[0]=0; g_vk_window=NULL; g_gl_tried=g_gl_ok=0; }

int sdl3_app_metadata(const char* appname, const char* appversion, const char* appid){
  if(g_video!=1) return 0;
  return vbool(v_SetAppMetadata(appname,appversion,appid), "SDL_SetAppMetadata"); }

void* sdl3_window_create(const char* title, int w, int h, int vulkan, int opengl, int hidden, int resizable){
  if(g_video!=1) return NULL;
  SDL_WindowFlags fl=0;
  if(vulkan) fl|=SDL_WINDOW_VULKAN;
  if(opengl) fl|=SDL_WINDOW_OPENGL;
  if(hidden) fl|=SDL_WINDOW_HIDDEN;
  if(resizable) fl|=SDL_WINDOW_RESIZABLE;
  SDL_Window* win=v_CreateWindow(title? title : "", w>0? w : 1280, h>0? h : 720, fl);
  if(!win){ LOG("display: SDL window could not be made: %s\n", sdl3_error()); return NULL; }
  if(vulkan) g_vk_window=win;
  return win; }
void sdl3_window_destroy(void* window){ if(g_video==1 && window){ if(window==g_vk_window) g_vk_window=NULL; v_DestroyWindow((SDL_Window*)window); } }
int sdl3_window_size(void* window, int* w, int* h){ if(g_video!=1 || !window) return 0; return v_GetWindowSizeInPixels((SDL_Window*)window,w,h)?1:0; }
unsigned sdl3_window_id(void* window){ if(g_video!=1 || !window) return 0; return (unsigned)v_GetWindowID((SDL_Window*)window); }
/* shown, and the compositor's answer (fullscreen, its size) taken in before the first picture: Wayland keeps the window small
   and windowed until its events are read, and the first event read comes after the shader warm-up, seconds later */
int sdl3_window_show(void* window){ if(g_video!=1 || !window) return 0;
  if(!vbool(v_ShowWindow((SDL_Window*)window), "SDL_ShowWindow")) return 0;
  bool (*sync)(SDL_Window*); *(void**)&sync=sdl3_sym("SDL_SyncWindow"); if(sync) sync((SDL_Window*)window);
  return 1; }
int sdl3_window_set_title(void* window, const char* title){ if(g_video!=1 || !window) return 0; return vbool(v_SetWindowTitle((SDL_Window*)window,title? title : ""), "SDL_SetWindowTitle"); }
int sdl3_window_set_position(void* window, int x, int y){ if(g_video!=1 || !window) return 0; return vbool(v_SetWindowPosition((SDL_Window*)window,x,y), "SDL_SetWindowPosition"); }
int sdl3_window_set_min_size(void* window, int w, int h){ if(g_video!=1 || !window) return 0; return vbool(v_SetWindowMinimumSize((SDL_Window*)window,w,h), "SDL_SetWindowMinimumSize"); }
int sdl3_window_set_resizable(void* window, int on){ if(g_video!=1 || !window) return 0; return vbool(v_SetWindowResizable((SDL_Window*)window,on!=0), "SDL_SetWindowResizable"); }
int sdl3_window_set_fullscreen(void* window, int on){ if(g_video!=1 || !window) return 0; return vbool(v_SetWindowFullscreen((SDL_Window*)window,on!=0), "SDL_SetWindowFullscreen"); }
int sdl3_window_relative_mouse(void* window, int on){ if(g_video!=1 || !window) return 0; return vbool(v_SetWindowRelativeMouseMode((SDL_Window*)window,on!=0), "SDL_SetWindowRelativeMouseMode"); }
int sdl3_window_mouse_grab(void* window, int on){ if(g_video!=1 || !window) return 0; return vbool(v_SetWindowMouseGrab((SDL_Window*)window,on!=0), "SDL_SetWindowMouseGrab"); }
int sdl3_cursor_show(int on){
  if(g_video!=1) return 0;
  return on? vbool(v_ShowCursor(), "SDL_ShowCursor") : vbool(v_HideCursor(), "SDL_HideCursor"); }
void sdl3_mouse_warp(void* window, float x, float y){ if(g_video==1 && window) v_WarpMouseInWindow((SDL_Window*)window,x,y); }
int sdl3_text_input(void* window, int on){
  if(g_video!=1 || !window) return 0;
  return on? vbool(v_StartTextInput((SDL_Window*)window), "SDL_StartTextInput")
           : vbool(v_StopTextInput((SDL_Window*)window), "SDL_StopTextInput"); }

int sdl3_display_bounds(void* window, int* x, int* y, int* w, int* h){
  if(g_video!=1 || !window) return 0;
  SDL_DisplayID d=v_GetDisplayForWindow((SDL_Window*)window); if(!d) return 0;
  SDL_Rect r={0,0,0,0};
  if(!v_GetDisplayBounds(d,&r)){ LOG("display: SDL_GetDisplayBounds failed: %s\n", sdl3_error()); return 0; }
  if(x) *x=r.x; if(y) *y=r.y; if(w) *w=r.w; if(h) *h=r.h; return 1; }
int sdl3_window_display_hdr(void* window){
  if(g_video!=1 || !window) return 0;
  SDL_DisplayID d=v_GetDisplayForWindow((SDL_Window*)window); if(!d) return 0;
  SDL_PropertiesID p=v_GetDisplayProperties(d); if(!p) return 0;
  return v_GetBooleanProperty(p,SDL_PROP_DISPLAY_HDR_ENABLED_BOOLEAN,false)?1:0; }
double sdl3_display_refresh(void* window){
  if(g_video!=1 || !window) return 0.0;
  SDL_DisplayID d=v_GetDisplayForWindow((SDL_Window*)window); if(!d) return 0.0;
  const SDL_DisplayMode* m=v_GetCurrentDisplayMode(d); if(!m) return 0.0;
  if(m->refresh_rate_numerator>0 && m->refresh_rate_denominator>0) return (double)m->refresh_rate_numerator/(double)m->refresh_rate_denominator;
  return (double)m->refresh_rate; }
int sdl3_display_mode_size(void* window, int* w, int* h){
  if(g_video!=1 || !window) return 0;
  SDL_DisplayID d=v_GetDisplayForWindow((SDL_Window*)window); if(!d) return 0;
  const SDL_DisplayMode* m=v_GetCurrentDisplayMode(d); if(!m) return 0;
  if(w) *w=m->w; if(h) *h=m->h; return 1; }
const char* sdl3_display_name(void* window){
  if(g_video!=1 || !window) return NULL;
  SDL_DisplayID d=v_GetDisplayForWindow((SDL_Window*)window); if(!d) return NULL;
  return v_GetDisplayName(d); }

int sdl3_vk_extensions(const char* const** names){
  if(g_video!=1 || !g_vk_window){ if(g_video==1) LOG("display: SDL Vulkan extensions asked before a Vulkan window was made\n"); return 0; }
  Uint32 n=0; char const* const* e=v_Vulkan_GetInstanceExtensions(&n);
  if(!e){ LOG("display: SDL has no Vulkan instance extensions: %s\n", sdl3_error()); return 0; }
  if(names) *names=e;
  return (int)n; }
int sdl3_vk_surface(void* window, void* instance, unsigned long long* surface){
  if(g_video!=1 || !window || !surface) return 0;
  if(window!=g_vk_window){ LOG("display: SDL Vulkan surface asked for a window not made with Vulkan\n"); return 0; }
  VkSurfaceKHR s=(VkSurfaceKHR)0;
  if(!v_Vulkan_CreateSurface((SDL_Window*)window,(VkInstance)instance,NULL,&s)){ LOG("display: SDL could not make a Vulkan surface: %s\n", sdl3_error()); return 0; }
  *surface=(unsigned long long)s; return 1; }
void sdl3_vk_destroy_surface(void* instance, unsigned long long surface){
  if(g_video==1 && surface) v_Vulkan_DestroySurface((VkInstance)instance,(VkSurfaceKHR)surface,NULL); }

unsigned sdl3_shift_key(int scancode){
  static SDL_Keycode (*get)(SDL_Scancode, SDL_Keymod, bool); static int tried;
  if(g_video!=1) return 0;
  if(!tried){ tried=1; *(void**)&get=sdl3_sym("SDL_GetKeyFromScancode"); }   /* optional */
  return get? (unsigned)get((SDL_Scancode)scancode,SDL_KMOD_LSHIFT,false) : 0; }
int sdl3_poll_event(void* event){ if(g_video!=1 || !event) return 0; return v_PollEvent((SDL_Event*)event)?1:0; }

int sdl3_window_hdr(void* window, int* on, float* sdr_white, float* headroom){
  if(on) *on=0; if(sdr_white) *sdr_white=1.0f; if(headroom) *headroom=1.0f;
  if(g_video!=1 || !window) return 0;
  SDL_PropertiesID p=v_GetWindowProperties((SDL_Window*)window); if(!p) return 0;
  int hdr=v_GetBooleanProperty(p,SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN,false)?1:0;
  float sw=v_GetFloatProperty(p,SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT,1.0f);
  float hd=v_GetFloatProperty(p,SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT,1.0f);
  if(on) *on=hdr; if(sdr_white) *sdr_white=sw; if(headroom) *headroom=hd;
  return 1; }

/* OpenGL contexts: optional symbols, loaded only when renderer=opengl asks for a window. */
int sdl3_gl_load(void){
  if(g_video!=1) return 0;
  if(g_gl_tried) return g_gl_ok;
  g_gl_tried=1;
#define LG(v,n) *(void**)&v=sdl3_sym(n); if(!v){ LOG("display: %s lacks %s: SDL OpenGL unavailable\n",g_where,n); return 0; }
  LG(v_GL_SetAttribute,"SDL_GL_SetAttribute") LG(v_GL_CreateContext,"SDL_GL_CreateContext")
  LG(v_GL_MakeCurrent,"SDL_GL_MakeCurrent") LG(v_GL_SwapWindow,"SDL_GL_SwapWindow")
  LG(v_GL_SetSwapInterval,"SDL_GL_SetSwapInterval") LG(v_GL_GetProcAddress,"SDL_GL_GetProcAddress")
  LG(v_GL_DestroyContext,"SDL_GL_DestroyContext")
#undef LG
  g_gl_ok=1; return 1; }
int sdl3_gl_set_attribute(int attr, int value){
  if(g_video!=1 || !g_gl_ok || !v_GL_SetAttribute) return 0;
  return vbool(v_GL_SetAttribute((SDL_GLAttr)attr,value),"SDL_GL_SetAttribute"); }
void* sdl3_gl_create_context(void* window){
  if(g_video!=1 || !g_gl_ok || !window || !v_GL_CreateContext) return NULL;
  SDL_GLContext c=v_GL_CreateContext((SDL_Window*)window);
  if(!c) LOG("display: SDL_GL_CreateContext failed: %s\n", sdl3_error());
  return (void*)c; }
int sdl3_gl_make_current(void* window, void* context){
  if(g_video!=1 || !g_gl_ok || !v_GL_MakeCurrent) return 0;
  if(!window && !context) return vbool(v_GL_MakeCurrent(NULL,NULL),"SDL_GL_MakeCurrent");
  if(!window || !context) return 0;
  return vbool(v_GL_MakeCurrent((SDL_Window*)window,(SDL_GLContext)context),"SDL_GL_MakeCurrent"); }
int sdl3_gl_swap_window(void* window){
  if(g_video!=1 || !g_gl_ok || !window || !v_GL_SwapWindow) return 0;
  return vbool(v_GL_SwapWindow((SDL_Window*)window),"SDL_GL_SwapWindow"); }
int sdl3_gl_set_swap_interval(int interval){
  if(g_video!=1 || !g_gl_ok || !v_GL_SetSwapInterval) return 0;
  return vbool(v_GL_SetSwapInterval(interval),"SDL_GL_SetSwapInterval"); }
void* sdl3_gl_get_proc_address(const char* name){
  if(g_video!=1 || !g_gl_ok || !name || !v_GL_GetProcAddress) return NULL;
  return (void*)v_GL_GetProcAddress(name); }
int sdl3_gl_destroy_context(void* context){
  if(g_video!=1 || !g_gl_ok || !context || !v_GL_DestroyContext) return 0;
  return vbool(v_GL_DestroyContext((SDL_GLContext)context),"SDL_GL_DestroyContext"); }

int sdl3_pads_ok(void){ return g_pads==1; }
/* SWR_NO_S2_FACE_FIX=1: none of the #139 Switch 2 handling below (no added mappings, no swap) = old behaviour */
static int s2_fix_off(void){ static int v=-1; if(v<0){ const char* e=getenv("SWR_NO_S2_FACE_FIX"); v= e && *e=='1'; } return v; }
int sdl3_pads_init(void){
  if(g_pads) return g_pads==1;
  if(!sdl3_load()){ g_pads=-1; return 0; }
  { extern void hd_rumble_selftest(void); hd_rumble_selftest(); }
  /* SDL3 reads buttons by position (south, east, west, north) for every controller, Nintendo ones included */
  static const char* const H[][2]={
    {"SDL_JOYSTICK_HIDAPI_PS4","1"},{"SDL_JOYSTICK_HIDAPI_PS5","1"},
    /* PS4/PS5 pads rumble over Bluetooth only in their enhanced report mode: a DualSense felt nothing in game (#20) */
    {"SDL_JOYSTICK_ENHANCED_REPORTS","1"},
    {"SDL_JOYSTICK_HIDAPI_SWITCH","1"},{"SDL_JOYSTICK_HIDAPI_JOY_CONS","1"},{"SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS","1"},
    {"SDL_JOYSTICK_HIDAPI_SWITCH2","1"},{"SDL_HIDAPI_LIBUSB","1"},
    {"SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS","1"},
    /* the game polls from its own input thread, not the one that started SDL, and pumps events once a second: RawInput
       (SDL's default for XInput pads on Windows) only updates through window messages and would see no presses. The
       XInput backend and SDL's own device thread do it without them */
    {"SDL_JOYSTICK_RAWINPUT","0"},{"SDL_JOYSTICK_THREAD","1"}};
  for(unsigned i=0;i<sizeof H/sizeof H[0];i++) s_SetHint(H[i][0],H[i][1]);
  if(!s_Init(0x00002000u)){ LOG("input: SDL3 could not start its controllers: %s\n",s_GetError()); g_pads=-1; return 0; }   /* SDL_INIT_GAMEPAD */
  /* nothing reads SDL's event queue: the state is polled, so the events would only pile up */
  s_SetGamepadEventsEnabled(0); s_SetJoystickEventsEnabled(0);
#ifndef _WIN32
  /* Linux 7.4's own Switch 2 driver (hid-nintendo) reports the face buttons by their printed letters (A = BTN_SOUTH,
     X = BTN_NORTH), and SDL 3.4.22 has no mapping for it, so its guess put A on the bottom button and X on the left one
     (#139: melee counter on Y, shooting on X). These are SDL's own mappings for that driver (libsdl-org/SDL commit
     8c59fed, zlib licence), which later SDL versions ship; a player's SDL_GAMECONTROLLERCONFIG keeps the last word */
  if(s_AddGamepadMapping && !getenv("SDL_GAMECONTROLLERCONFIG") && !s2_fix_off()){
    static const char* const M[]={
      "030000007e0500006920000011010000,Nintendo Switch 2 Pro Controller,crc:6902,a:b1,b:b0,back:b9,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,guide:b11,leftshoulder:b5,leftstick:b12,lefttrigger:b7,leftx:a0,lefty:a1,misc1:b16,paddle1:b15,paddle2:b14,rightshoulder:b6,rightstick:b13,righttrigger:b8,rightx:a2,righty:a3,start:b10,x:b4,y:b3,",
      "030000007e0500006720000011010000,Nintendo Joy-Con 2 (L),a:b6,b:b5,guide:b11,leftshoulder:b9,leftstick:b3,leftx:a1,lefty:a0~,paddle2:b0,paddle4:b1,rightshoulder:b10,start:b2,x:b4,y:b7,",
      "030000007e0500006620000011010000,Nintendo Joy-Con 2 (R),a:b0,b:b3,guide:b8,leftshoulder:b12,leftstick:b9,leftx:a1~,lefty:a0,misc1:b2,paddle1:b5,paddle3:b6,rightshoulder:b10,start:b7,x:b1,y:b4,",
      "030000007e0500007320000011010000,Nintendo GameCube Controller,crc:7142,a:b0,b:b3,back:b9,dpdown:h0.4,dpleft:h0.8,dpright:h0.2,dpup:h0.1,guide:b11,leftshoulder:b5,lefttrigger:a2,leftx:a0,lefty:a1,misc1:b12,rightshoulder:b6,righttrigger:a5,rightx:a3,righty:a4,start:b10,x:b1,y:b4,hint:!SDL_GAMECONTROLLER_USE_GAMECUBE_LABELS:=1,"};
    for(unsigned i=0;i<sizeof M/sizeof M[0];i++) s_AddGamepadMapping(M[i]); }
#endif
  g_pads=1; return 1; }
void sdl3_pads_quit(void){ if(g_pads==1) s_QuitSubSystem(0x00002000u); g_pads=0; }

void sdl3_pump(void){ if(g_pads==1 || g_video==1) s_PumpEvents(); }
void sdl3_update(void){ if(g_pads==1) s_UpdateGamepads(); }
#ifndef _WIN32
/* Linux: SDL3 reaches a Switch 2 controller through libusb, which needs write access to its /dev/bus/usb node. Distros
   give it for known controllers only (SteamOS 3.7's udev rules: Switch Pro hidraw, no Switch 2 USB node). Without it SDL
   leaves the controller out; say so once per plugged-in controller, with the rule that fixes it (#64). Every 5 s at most */
static int g_s2_blocked;
static void switch2_usb_check(void){
  static time_t last; static char seen[64][16]; static int nseen;
  time_t now=time(NULL); if(last && now-last<5) return; last=now;
  DIR* d=opendir("/sys/bus/usb/devices"); if(!d) return;
  int blocked=0; struct dirent* e;
  while((e=readdir(d))){
    if(e->d_name[0]=='.' || strchr(e->d_name,':')) continue;   /* devices only, not their interfaces */
    char p[300], v[16]={0}, pid[16]={0}, bus[16]={0}, dev[16]={0}; FILE* fp;
#define RD(name, buf) snprintf(p,sizeof p,"/sys/bus/usb/devices/%s/" name,e->d_name); \
    if((fp=fopen(p,"r"))){ if(!fgets(buf,sizeof buf,fp)) buf[0]=0; fclose(fp); } buf[strcspn(buf,"\n")]=0;
    RD("idVendor", v) if(strcmp(v,"057e")) continue;
    RD("idProduct", pid)
    if(strcmp(pid,"2066") && strcmp(pid,"2067") && strcmp(pid,"2068") && strcmp(pid,"2069") && strcmp(pid,"2073")) continue;
    RD("busnum", bus) RD("devnum", dev)
#undef RD
    snprintf(p,sizeof p,"/dev/bus/usb/%03d/%03d",atoi(bus),atoi(dev));
    if(access(p,R_OK|W_OK)==0) continue;
    blocked=1;
    char key[16]; snprintf(key,sizeof key,"%s:%s",bus,dev); int i;
    for(i=0;i<nseen;i++) if(!strcmp(seen[i],key)) break;
    if(i<nseen) continue;
    if(nseen<64) strcpy(seen[nseen++],key);
    LOG("input: a Switch 2 controller (057e:%s) is plugged in, but %s is not writable for this user, so SDL3 cannot start it "
        "over USB and it stays unlisted. To allow it, add this line as /etc/udev/rules.d/70-switch2-controllers.rules and "
        "plug it in again:\n  SUBSYSTEM==\"usb\", ATTRS{idVendor}==\"057e\", ATTRS{idProduct}==\"20[6-7][0-9]\", TAG+=\"uaccess\"\n",pid,p);
  }
  closedir(d); g_s2_blocked=blocked; }
int sdl3_switch2_blocked(void){ return g_s2_blocked; }
#else
int sdl3_switch2_blocked(void){ return 0; }
#endif
int sdl3_pad_ids(unsigned* ids, int max){
  if(g_pads!=1) return 0;
#ifndef _WIN32
  switch2_usb_check();
#endif
  int n=0; unsigned* l=s_GetGamepads(&n); if(!l) return 0;
  if(n>max) n=max; memcpy(ids,l,sizeof(unsigned)*(size_t)n); s_free(l); return n; }
/* #139: a Switch 2 Pro Controller that reaches SDL through the system's driver (Linux evdev, not SDL's own Switch 2
   driver) under a mapping that is not one of the above (another driver version or device name: SDL guesses from the
   key codes) gets its face buttons by letter, not by position. That driver's codes run A, B, X, Y in that order
   (BTN_SOUTH < BTN_EAST < BTN_NORTH < BTN_WEST), so a position-correct mapping has a above b and x above y, and the
   guessed one has them the other way round. sdl3_button then swaps them back. SDL's own driver, Xbox, PlayStation and
   Switch 1 pads are never touched. SWR_TEST_S2_SYSDRIVER=1 (tests) treats SDL virtual pads as the system's driver */
enum { FIX_AB=1, FIX_XY=2 };
static struct { SdlPad* g; int fix, refs; } g_fix[16];   /* SDL hands out the same pointer to every opener */
static int map_target(const char* m, const char* key){   /* ",a:b5" -> 5; -1 when absent or not a button */
  const char* p=strstr(m,key); if(!p) return -1; p+=strlen(key);
  return *p=='b' && p[1]>='0' && p[1]<='9'? atoi(p+1) : -1; }
static unsigned hex_le16(const char* s){   /* 4 hex digits, little-endian byte order (GUID fields) */
  char t[5]={s[2],s[3],s[0],s[1],0}; return (unsigned)strtoul(t,NULL,16); }
int sdl3_face_fix_for_mapping(const char* m, int sys_driver, int sys_virtual){
  if(!m || strlen(m)<33 || m[32]!=',') return 0;
  for(int i=0;i<32;i++) if(!strchr("0123456789abcdefABCDEF",m[i])) return 0;
  char sg[3]={m[28],m[29],0};
  unsigned vid=hex_le16(m+8), pid=hex_le16(m+16), sig=(unsigned)strtoul(sg,NULL,16);
  if(vid!=0x057E || pid!=0x2069) return 0;
  if(!((sys_driver && sig==0) || (sys_virtual && sig=='v'))) return 0;   /* GUID driver byte: 0 = the system's (evdev) */
  int a=map_target(m,",a:"), b=map_target(m,",b:"), x=map_target(m,",x:"), y=map_target(m,",y:"), f=0;
  if(a>=0 && b>=0 && a<b) f|=FIX_AB;
  if(x>=0 && y>=0 && x<y) f|=FIX_XY;
  return f; }
SdlPad* sdl3_open(unsigned id){
  SdlPad* g= g_pads==1? (SdlPad*)s_OpenGamepad(id) : NULL;
  if(!g) return NULL;
  int fix=0; char* m= s_GetGamepadMapping? s_GetGamepadMapping(g) : NULL;
  if(m){
    static int sysv=-1; if(sysv<0){ const char* e=getenv("SWR_TEST_S2_SYSDRIVER"); sysv= e && *e=='1'; }
#ifdef _WIN32
    fix=sdl3_face_fix_for_mapping(m,0,sysv);   /* Windows: a Switch 2 pad comes through SDL's own driver or not at all */
#else
    fix=sdl3_face_fix_for_mapping(m,1,sysv);
#endif
    if(s2_fix_off()) fix=0;
    unsigned short pv=s_GetGamepadProduct(g);
    if(s_GetGamepadVendor(g)==0x057E && pv>=0x2066 && pv<=0x2073)   /* Switch 2 pads: which way SDL reads them */
      LOG("input: Switch 2 controller %s (SDL GUID %.32s, a:b%d b:b%d x:b%d y:b%d)%s\n",
          s_GetGamepadName(g)? s_GetGamepadName(g) : "?",m,map_target(m,",a:"),map_target(m,",b:"),map_target(m,",x:"),
          map_target(m,",y:"),fix==3? ": A/B and X/Y came by letter, set back to positions" : fix==1? ": A/B came by letter, "
          "set back to positions" : fix==2? ": X/Y came by letter, set back to positions" : "");
    s_free(m); }
  int slot=-1; for(int i=0;i<16;i++) if(g_fix[i].g==g){ slot=i; break; }
  if(slot<0) for(int i=0;i<16;i++) if(!g_fix[i].g){ slot=i; g_fix[i].refs=0; break; }
  if(slot>=0){ g_fix[slot].g=g; g_fix[slot].fix=fix; g_fix[slot].refs++; }
  return g; }
void sdl3_close(SdlPad* g){
  int more=0; for(int i=0;i<16;i++) if(g && g_fix[i].g==g){ if(--g_fix[i].refs<=0){ g_fix[i].g=NULL; g_fix[i].fix=0; g_fix[i].refs=0; } else more=1; }
  if(g && !more && !rumble_ren_closing(g)) return;   /* RenHDrum's thread still uses it: rumble_ren_pads closes it */
  if(g && g_pads==1) s_CloseGamepad(g); }
int sdl3_connected(SdlPad* g){ return g && s_GamepadConnected(g); }
unsigned sdl3_id(SdlPad* g){ return g? s_GetGamepadID(g) : 0; }
const char* sdl3_name(SdlPad* g){ return g? s_GetGamepadName(g) : NULL; }
const char* sdl3_name_id(unsigned id){ return g_pads==1? s_GetGamepadNameForID(id) : NULL; }
int sdl3_button(SdlPad* g, int b){
  if(!g) return 0;
  if(b<4) for(int i=0;i<16;i++) if(g_fix[i].g==g){   /* #139: south 0, east 1, west 2, north 3 */
    if((g_fix[i].fix&FIX_AB) && b<2) b^=1;
    if((g_fix[i].fix&FIX_XY) && b>=2) b^=1;
    break; }
  return s_GetGamepadButton(g,b); }
int sdl3_axis(SdlPad* g, int a){ return g? s_GetGamepadAxis(g,a) : 0; }
int sdl3_via_steam(SdlPad* g){ static unsigned long long (*h)(void*); static int looked; if(!looked){ looked=1; *(void**)&h=sdl3_sym("SDL_GetGamepadSteamHandle"); } return g && h && h(g)!=0; }
int sdl3_wireless(SdlPad* g){ static int (*c)(void*); static int looked; if(!looked){ looked=1; *(void**)&c=sdl3_sym("SDL_GetGamepadConnectionState"); } int s= g && c? c(g) : 0; return s==2? 1 : s==1? 0 : -1; }   /* SDL_JoystickConnectionState: 1 wired, 2 wireless */
const char* sdl3_path(SdlPad* g){ static const char* (*p)(void*); static int looked; if(!looked){ looked=1; *(void**)&p=sdl3_sym("SDL_GetGamepadPath"); } return g && p? p(g) : NULL; }
int sdl3_rumble(SdlPad* g, unsigned short lo, unsigned short hi, unsigned ms){ return g && s_RumbleGamepad(g,lo,hi,ms); }

static int type2(int t3, unsigned short vid, unsigned short pid){
  if(vid==0x057E && (pid==0x2066 || pid==0x2067 || pid==0x2068 || pid==0x2069 || pid==0x2073)) return 100;   /* Switch 2 */
  switch(t3){   /* SDL_GamepadType -> SDL_GameControllerType */
    case 2: return 1;  case 3: return 2;  case 4: return 3;  case 5: return 4;  case 6: return 7;   /* Xbox 360 / One, PS3, PS4, PS5 */
    case 7: return 5;  case 8: return 11; case 9: return 12; case 10: return 13;                    /* Switch Pro, Joy-Con L / R / pair */
    case 11: return 100;                                                                             /* GameCube */
    default: break; }                                                                                /* unknown, standard, Steam */
  /* SDL left the kind open (virtual test pads, some mappings): by maker / model */
  if(vid==0x045E) return 2;
  if(vid==0x054C) return pid==0x0CE6 || pid==0x0DF2? 7 : pid==0x0268? 3 : 4;
  if(vid==0x057E) return pid==0x2006? 11 : pid==0x2007? 12 : 5;
  return 0; }
int sdl3_type(SdlPad* g){ return g? type2(s_GetGamepadType(g),s_GetGamepadVendor(g),s_GetGamepadProduct(g)) : 0; }
int sdl3_type_id(unsigned id){ return g_pads==1? type2(s_GetGamepadTypeForID(id),s_GetGamepadVendorForID(id),s_GetGamepadProductForID(id)) : 0; }
int sdl3_family(int t){ return t==4||t==3? 2 : t==7? 3 : t==5||t==11||t==12||t==13||t==100? 4 : 1; }

unsigned sdl3_paddles(SdlPad* g){
  unsigned r=0; if(!g) return 0;
  for(int i=0;i<4;i++) if(s_GetGamepadButton(g,16+i)) r|=1u<<i;   /* SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1.. */
  return r; }
int sdl3_has_gyro(SdlPad* g){
  static bool (*has)(void*, int); static int looked;
  if(!looked){ looked=1; *(void**)&has=sdl3_sym("SDL_GamepadHasSensor"); }
  return g && has && (has(g,2) || has(g,4) || has(g,6)); }   /* SDL_SENSOR_GYRO, _GYRO_L, _GYRO_R */
unsigned sdl3_paddles_present(SdlPad* g){
  unsigned r=0; if(!g) return 0;
  for(int i=0;i<4;i++) if(s_GamepadHasButton(g,16+i)) r|=1u<<i;
  return r; }
unsigned long long sdl3_paddle_positions(unsigned paddles){
  extern int g_opt_paddle[4]; unsigned long long b=0;
  for(int i=0;i<4;i++) if((paddles>>i&1) && g_opt_paddle[i]>=0 && g_opt_paddle[i]<16) b|=1ull<<g_opt_paddle[i];
  return b; }

/* ---------------------------------------------------------------- player 1's controller
   controller_index N picks the Nth pad of the list, once: from then on it is that controller, not the place. A Bluetooth
   dropout takes it off the list and it comes back at the end, under a new SDL id. It is known again by its serial where
   SDL has one, else as a pad of the same vendor / product that wasn't there before (several of those: in the order they had).
   Kept for this session only; a new number picks by place again */
static struct { int index, known, at, nother, place; unsigned id, model, other[8]; char ser[64]; } g_p1={0,0,-1,0,0,0,0,{0},{0}};   /* other: the equal pads next to it, the first `place` of them before it */
static PMutex g_p1_lk; static Sdl3Player1 g_p1_pub; static volatile int g_p1_ver=1;
static int p1_has(const unsigned* l, int n, unsigned id){ for(int i=0;i<n;i++) if(l[i]==id) return 1; return 0; }
static unsigned p1_model(SdlPad* g){ return (unsigned)s_GetGamepadVendor(g)<<16|s_GetGamepadProduct(g); }
static volatile int g_ds_seen; int sdl3_dualsense(void){ return g_ds_seen; }
int sdl3_player1(SdlPad* const* g, int n){
  { static SdlPad* had[8]; static int hn=-1, age; int m= n<8? n : 8;   /* for the HD rumble thread: looked at when the list changed, and now and then */
    if(m!=hn || memcmp(had,g,sizeof had[0]*(size_t)m) || ++age>200){ age=0; hn=m; memcpy(had,g,sizeof had[0]*(size_t)m); int s=0;
      for(int i=0;i<m;i++) if(sdl3_type(g[i])==7) s|= sdl3_via_steam(g[i])? 2 : 1;
      g_ds_seen=s; } }
  extern int g_opt_ctrl_index; int want=g_opt_ctrl_index, at=-1; unsigned id[8]={0};
  static const char* (*serial)(void*); static const char* (*path)(void*); static int looked; static unsigned pub;
  if(!looked){ looked=1; *(void**)&serial=sdl3_sym("SDL_GetGamepadSerial"); *(void**)&path=sdl3_sym("SDL_GetGamepadPath"); }
#define SER(p) (serial && serial(p)? serial(p) : "")
#define SAME(p) (p1_model(p)==g_p1.model && (!g_p1.ser[0] || !strcmp(SER(p),g_p1.ser)))
  if(n>8) n=8;
  if(want!=g_p1.index){ g_p1.index=want; g_p1.known=0; }
  if(want>0){
    for(int i=0;i<n;i++) id[i]=sdl3_id(g[i]);
    if(!g_p1.known) at= want<=n? want-1 : -1;
    else { for(int i=0;i<n;i++) if(id[i]==g_p1.id) at=i;
      int skip=0; for(int k=0;k<g_p1.place;k++) skip+= !p1_has(id,n,g_p1.other[k]);   /* equal pads before it that dropped out too: expected back first */
      for(int i=0;i<n && at<0;i++) if(!p1_has(g_p1.other,g_p1.nother,id[i]) && SAME(g[i]) && skip--==0) at=i; } }
  if(at>=0){ int c=g_p1.at; const char* nm=sdl3_name(g[at]);
    if(!g_p1.known || c!=at) LOG("input: player 1 = controller %d (%s)%s\n",at+1,nm? nm : "?",g_p1.known && c<0? ", back" : "");
    g_p1.known=1; g_p1.id=id[at]; g_p1.model=p1_model(g[at]); snprintf(g_p1.ser,sizeof g_p1.ser,"%s",SER(g[at])); g_p1.nother=g_p1.place=0;
    for(int i=0;i<n;i++) if(i!=at && SAME(g[i])){ g_p1.other[g_p1.nother++]=id[i]; if(i<at) g_p1.place++; } }
  else if(g_p1.at>=0 && g_p1.known) LOG("input: player 1's chosen controller is away: every controller plays until it is back\n");
  g_p1.at=at;
#undef SAME
#undef SER
  { unsigned now= at>=0? id[at] : 0; if(now!=pub){ pub=now;   /* for the HD rumble thread */
      Sdl3Player1 p; memset(&p,0,sizeof p); if(now){ const char* s= path? path(g[at]) : NULL;
        p.on=1; p.type=sdl3_type(g[at]); p.model=g_p1.model; snprintf(p.path,sizeof p.path,"%s",s? s : ""); }
      pm_lock(&g_p1_lk); g_p1_pub=p; g_p1_ver++; pm_unlock(&g_p1_lk); } }
  return at; }
int sdl3_player1_away(void){ return g_p1.known && g_p1.at<0; }
int sdl3_player1_info(int have, Sdl3Player1* o){
  if(have==g_p1_ver) return have;
  pm_lock(&g_p1_lk); *o=g_p1_pub; int v=g_p1_ver; pm_unlock(&g_p1_lk); return v; }

/* ---------------------------------------------------------------- test: virtual controllers (SWR_TEST_VPAD) */
typedef struct {
  unsigned version; unsigned short type, padding, vendor_id, product_id, naxes, nbuttons, nballs, nhats, ntouchpads, nsensors, padding2[2];
  unsigned button_mask, axis_mask; const char* name; const void* touchpads; const void* sensors;
  void* userdata; void* fn[8];
} VDesc;   /* SDL_VirtualJoystickDesc, 136 bytes on 64-bit */
/* what the virtual pad's motors get: SDL's two-motor rumble, and raw reports (RenHDrum's for a Switch 2 Pro Controller) */
static volatile unsigned vp_rumble, vp_loud, vp_raw, vp_rawloud, vp_last;
static bool vp_on_rumble(void* u, unsigned short lo, unsigned short hi){ (void)u; vp_rumble++; if(lo||hi) vp_loud++; vp_last= lo||hi; return true; }
static bool vp_on_effect(void* u, const void* d, int n){ (void)u; const unsigned char* b=(const unsigned char*)d; vp_raw++;
  if(n!=64) return true;
  int on=0; for(int s=1;s<=17;s+=16) for(int k=0;k<3;k++){ const unsigned char* q=b+s+1+k*5; on|=(q[1]>>2)|(q[2]&15)|(q[3]>>6)|q[4]; }   /* each side: a counter, 3 samples of 5 bytes: low frequency 10 bits, its strength 10, high frequency 10, its strength 10 */
  if(on){ vp_rawloud++; vp_last=1; } else vp_last=0; return true; }
void sdl3_vpad_test(void){
  static const char* plan; static int init, next; static unsigned cur; static void* joy; static u64 t0;
  static unsigned (*attach)(const VDesc*); static bool (*detach)(unsigned); static void* (*jopen)(unsigned); static void (*jclose)(void*);
  static bool (*setb)(void*, int, bool);
  if(!init){ init=1; plan=getenv("SWR_TEST_VPAD"); if(!plan || g_pads!=1){ plan=NULL; return; }
    *(void**)&attach=sdl3_sym("SDL_AttachVirtualJoystick"); *(void**)&detach=sdl3_sym("SDL_DetachVirtualJoystick");
    *(void**)&jopen=sdl3_sym("SDL_OpenJoystick"); *(void**)&jclose=sdl3_sym("SDL_CloseJoystick"); *(void**)&setb=sdl3_sym("SDL_SetJoystickVirtualButton");
    if(!attach || !detach || !jopen || !jclose || !setb){ LOG("test vpad: SDL has no virtual joysticks\n"); plan=NULL; return; } t0=plat_ns(); }
  if(!plan) return;
  { static u64 said; static unsigned was; u64 now=plat_ns(); unsigned t=vp_rumble+vp_raw; if(now-said>5000000000ull && t!=was){ said=now; was=t;
      LOG("test vpad: SDL rumble %u times (%u not silent), raw reports %u (%u not silent), now %s\n",vp_rumble,vp_loud,vp_raw,vp_rawloud,vp_last? "on" : "silent"); } }
  const char* p=plan; for(int i=0;i<next && p;i++){ p=strchr(p,','); if(p) p++; }
  if(!p || !*p) return;
  double at=atof(p); if((plat_ns()-t0)/1e9<at) return;
  const char* k=strchr(p,':'); next++; if(!k) return; k++;
  if(!strncmp(k,"press=",6)){   /* hold these SDL buttons on the virtual pad */
    unsigned m=(unsigned)strtoul(k+6,NULL,16);
    if(joy){ for(int b=0;b<20;b++) setb(joy,b,(m>>b)&1); LOG("test vpad: buttons %x held\n",m); }
    return; }
  if(cur){ if(joy){ jclose(joy); joy=NULL; } detach(cur); cur=0; }
  unsigned short vid=0, pid=0;
  if(!strncmp(k,"xbox",4)){ vid=0x045e; pid=0x0b00; }        /* Xbox Elite Series 2: has paddles */
  else if(!strncmp(k,"ps4",3)){ vid=0x054c; pid=0x09cc; }
  else if(!strncmp(k,"ps5",3)){ vid=0x054c; pid=0x0ce6; }
  else if(!strncmp(k,"switch2",7)){ vid=0x057e; pid=0x2069; }
  else if(!strncmp(k,"switch",6)){ vid=0x057e; pid=0x2009; }
  if(!vid){ LOG("test vpad: unplugged\n"); return; }
  VDesc d; memset(&d,0,sizeof d); d.version=(unsigned)sizeof d; d.type=1; d.naxes=6; d.nbuttons=20; d.vendor_id=vid; d.product_id=pid;
  d.fn[2]=(void*)vp_on_rumble; d.fn[5]=(void*)vp_on_effect;
  d.button_mask=0xFFFFFu & ~(1u<<15); d.axis_mask=0x3F; d.name=k;   /* every button but misc1, the four paddles included */
  cur=attach(&d); joy= cur? jopen(cur) : NULL;
  LOG("test vpad: %.*s plugged in (SDL id %u, %s)\n",(int)strcspn(k,","),k,cur,cur? "ok" : s_GetError()); }
