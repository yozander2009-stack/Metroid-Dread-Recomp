# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""SDL video dynamic loader (runtime/sdl3.c): window, Vulkan surface, OpenGL contexts, events, HDR and display info, fallbacks.

Extracts the production video block from runtime/sdl3.c and compiles it against the vendored SDL3 headers with stub SDL
functions: no SDL3 library is needed. Checks the wrappers' flags/calls, that every function pointer matches the SDL3
header signature, the surface handle conversion, OpenGL windows and context sharing calls, HDR/display properties, event
polling, quit/re-init, hint ordering and clearing, all failure paths and that a missing video symbol disables SDL video
(or a missing GL symbol only OpenGL) without touching the library handle.
Also checks the vendored headers' version and switchrecomp.py's include path, and syntax-checks the whole sdl3.c.
Run: python3 work-profiler/test_sdl3_video_loader.py [--cc gcc]
"""
from pathlib import Path
import argparse
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()

headers = ROOT / 'runtime/sdl3/include/SDL3'
version = (headers / 'SDL_version.h').read_text(encoding='utf-8')
assert all(re.search(r'#define\s+SDL_%s_VERSION\s+%s\b' % (k, v), version) for k, v in (('MAJOR', 3), ('MINOR', 4), ('MICRO', 22))), \
    'vendored SDL3 headers are not 3.4.22'
assert (ROOT / 'runtime/sdl3/LICENSE-SDL3.txt').is_file(), 'SDL3 licence missing'
sc = (ROOT / 'switchrecomp.py').read_text(encoding='utf-8')
assert '-I' in sc and "os.path.join(RT, 'sdl3', 'include')" in sc, 'switchrecomp.py lacks the SDL3 include path'

# the whole loader compiles against the vendored headers (switchrecomp.py adds that include path)
subprocess.run([a.cc, '-std=gnu11', '-fsyntax-only', '-w', '-I', str(ROOT / 'runtime'),
                '-I', str(ROOT / 'runtime/sdl3/include'), str(ROOT / 'runtime/sdl3.c')], check=True)

sd = (ROOT / 'runtime/sdl3.c').read_text(encoding='utf-8')
start = sd.index('/* ---------------------------------------------------------------- SDL video')
end = sd.index('int sdl3_pads_ok(void)', start)
video = sd[start:end]

harness = r'''
#include "sdl3.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static char g_where[64] = "stub";
#define LOG(...) ((void)0)
static int t_load_calls, t_load_ok = 1;
int sdl3_load(void){ t_load_calls++; return t_load_ok; }
static const char* t_error_fn(void){ return "stub error"; }
static const char* (*s_GetError)(void) = t_error_fn;
static char t_hint_name[64], t_hint_val[64]; static int t_hint_calls, t_hint_reset_calls, t_seq, t_hint_seq, t_init_seq;
static int t_scale_hint, t_osk_hint;   /* the other two hints of sdl3_video_init: pixels on scaled Wayland desktops, no Steam keyboard */
static bool t_set_hint(const char* n, const char* v){
  if(!strcmp(n,"SDL_VIDEO_WAYLAND_SCALE_TO_DISPLAY")){ t_scale_hint=!strcmp(v,"1"); return true; }
  if(!strcmp(n,"SDL_ENABLE_SCREEN_KEYBOARD")){ t_osk_hint=!strcmp(v,"0"); return true; }
  t_hint_calls++; t_hint_seq=++t_seq;
  snprintf(t_hint_name,sizeof t_hint_name,"%s",n); snprintf(t_hint_val,sizeof t_hint_val,"%s",v); return true; }
static bool (*s_SetHint)(const char*, const char*) = t_set_hint;

static int init_calls, quit_calls, destroyed, shown, fullscreen = -1, relmouse = -1, grab = -1, vk_destroyed, vk_created;
static int cursor_show_calls, cursor_hide_calls, warp_calls, text_start_calls, text_stop_calls, setter_ok = 1;
static int title_calls, pos_calls, minsize_calls, resizable_calls, pos_x, pos_y, min_w, min_h, resizable_last = -1;
static float warp_x, warp_y;
static SDL_WindowFlags created_flags; static int created_w, created_h, create_calls; static char created_title[64];
static SDL_Window* t_window(void){ return (SDL_Window*)(uintptr_t)0x51; }
static SDL_Window* t_create_ret;
static int t_init_ok = 1; static SDL_InitFlags t_was_video; static const char* t_cur_driver = "wayland";
static bool stub_init_sub(SDL_InitFlags flags){ if(flags == SDL_INIT_VIDEO){ t_init_seq=++t_seq; if(t_init_ok){ init_calls++; return true; } return false; } return true; }
static void stub_quit_sub(SDL_InitFlags flags){ if(flags == SDL_INIT_VIDEO) quit_calls++; }
static SDL_InitFlags stub_was_init(SDL_InitFlags flags){ (void)flags; return t_was_video; }
static bool stub_reset_hint(const char* n){ if(!strcmp(n,SDL_HINT_VIDEO_DRIVER)) t_hint_reset_calls++; return true; }
static bool stub_metadata(const char* n, const char* v, const char* id){
  (void)n; snprintf(t_hint_name,sizeof t_hint_name,"%s",v? v : ""); snprintf(t_hint_val,sizeof t_hint_val,"%s",id? id : ""); return setter_ok; }
static const char* stub_driver(void){ return t_cur_driver; }
static SDL_Window* stub_create(const char* title, int w, int h, SDL_WindowFlags f){
  create_calls++; snprintf(created_title,sizeof created_title,"%s",title); created_w=w; created_h=h; created_flags=f; return t_create_ret; }
static void stub_destroy(SDL_Window* w){ (void)w; destroyed++; }
static bool stub_size(SDL_Window* w, int* x, int* y){ if(w != t_window()) return false; *x=1920; *y=1080; return true; }
static SDL_WindowID stub_id(SDL_Window* w){ return w == t_window()? 42u : 0u; }
static bool stub_show(SDL_Window* w){ (void)w; if(setter_ok) shown++; return setter_ok; }
static bool stub_title(SDL_Window* w, const char* t){ (void)w; if(setter_ok){ title_calls++; snprintf(created_title,sizeof created_title,"%s",t); } return setter_ok; }
static bool stub_pos(SDL_Window* w, int x, int y){ (void)w; if(setter_ok){ pos_calls++; pos_x=x; pos_y=y; } return setter_ok; }
static bool stub_minsize(SDL_Window* w, int x, int y){ (void)w; if(setter_ok){ minsize_calls++; min_w=x; min_h=y; } return setter_ok; }
static bool stub_resizable(SDL_Window* w, bool on){ (void)w; if(setter_ok){ resizable_calls++; resizable_last=on?1:0; } return setter_ok; }
static bool stub_fs(SDL_Window* w, bool on){ (void)w; if(setter_ok) fullscreen=on?1:0; return setter_ok; }
static bool stub_rel(SDL_Window* w, bool on){ (void)w; if(setter_ok) relmouse=on?1:0; return setter_ok; }
static bool stub_grab(SDL_Window* w, bool on){ (void)w; if(setter_ok) grab=on?1:0; return setter_ok; }
static bool stub_show_cursor(void){ if(setter_ok) cursor_show_calls++; return setter_ok; }
static bool stub_hide_cursor(void){ if(setter_ok) cursor_hide_calls++; return setter_ok; }
static void stub_warp(SDL_Window* w, float x, float y){ (void)w; warp_calls++; warp_x=x; warp_y=y; }
static bool stub_start_text(SDL_Window* w){ (void)w; if(setter_ok) text_start_calls++; return setter_ok; }
static bool stub_stop_text(SDL_Window* w){ (void)w; if(setter_ok) text_stop_calls++; return setter_ok; }
static int t_props_ok = 1, t_hdr_on = 1, t_display_hdr = 1; static float t_sdr_white = 2.5f, t_headroom = 10.0f;
static SDL_PropertiesID stub_props(SDL_Window* w){ return (w == t_window() && t_props_ok)? 7u : 0u; }
static bool stub_boolprop(SDL_PropertiesID p, const char* n, bool def){
  if(p == 7u && !strcmp(n,SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN)) return t_hdr_on != 0;
  if(p == 9u && !strcmp(n,SDL_PROP_DISPLAY_HDR_ENABLED_BOOLEAN)) return t_display_hdr != 0; return def; }
static float stub_floatprop(SDL_PropertiesID p, const char* n, float def){ if(p != 7u) return def;
  if(!strcmp(n,SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT)) return t_sdr_white;
  if(!strcmp(n,SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT)) return t_headroom; return def; }
static SDL_DisplayMode t_mode;
static SDL_DisplayID stub_disp_for_win(SDL_Window* w){ return w == t_window()? 77u : 0u; }
static SDL_PropertiesID stub_disp_props(SDL_DisplayID d){ return d == 77u? 9u : 0u; }
static bool stub_disp_bounds(SDL_DisplayID d, SDL_Rect* r){ if(d != 77u) return false; r->x=1; r->y=2; r->w=1920; r->h=1080; return true; }
static const SDL_DisplayMode* stub_disp_mode(SDL_DisplayID d){ return d == 77u? &t_mode : NULL; }
static const char* stub_disp_name(SDL_DisplayID d){ return d == 77u? "Test Display" : NULL; }
static char const* const t_exts[] = {"VK_KHR_surface", "VK_KHR_wayland_surface"};
static char const* const* stub_vkext(Uint32* count){ *count=2; return t_exts; }
static bool stub_vkcreate(SDL_Window* w, VkInstance i, const struct VkAllocationCallbacks* a, VkSurfaceKHR* s){
  (void)i; (void)a; if(w != t_window()) return false; vk_created++; *s=(VkSurfaceKHR)0x1234u; return true; }
static void stub_vkdestroy(VkInstance i, VkSurfaceKHR s, const struct VkAllocationCallbacks* a){
  (void)i; (void)a; if((unsigned long long)s == 0x1234ull) vk_destroyed++; }
static int polls;
static bool stub_poll(SDL_Event* e){ if(polls++ == 0){ memset(e,0,sizeof *e); e->type=SDL_EVENT_QUIT; return true; } return false; }

/* SDL_GL_* stubs */
static int gl_attr_calls, gl_last_attr, gl_last_val, gl_create_calls, gl_make_calls, gl_release_calls, gl_swap_calls;
static int gl_interval_calls, gl_interval, gl_destroy_calls;
static SDL_Window* gl_make_win; static SDL_GLContext gl_make_ctx;
static bool gl_set_ok = 1, gl_create_ok = 1;
static bool stub_gl_set_attr(SDL_GLAttr a, int v){ gl_attr_calls++; gl_last_attr=(int)a; gl_last_val=v; return gl_set_ok; }
static SDL_GLContext stub_gl_create(SDL_Window* w){ if(!w || !gl_create_ok) return NULL; gl_create_calls++; return (SDL_GLContext)(uintptr_t)(0xC0 + gl_create_calls); }
static bool stub_gl_make(SDL_Window* w, SDL_GLContext c){
  if(!w && !c){ gl_release_calls++; return gl_set_ok; }
  if(!w || !c) return false;
  gl_make_calls++; gl_make_win=w; gl_make_ctx=c; return gl_set_ok; }
static bool stub_gl_swap(SDL_Window* w){ if(!w) return false; gl_swap_calls++; return gl_set_ok; }
static bool stub_gl_interval(int i){ gl_interval_calls++; gl_interval=i; return gl_set_ok; }
static SDL_FunctionPointer stub_gl_proc(const char* n){ return (n && !strcmp(n,"glProbe")) ? (SDL_FunctionPointer)(uintptr_t)0x7777 : NULL; }
static bool stub_gl_destroy(SDL_GLContext c){ if(!c || !gl_set_ok) return false; gl_destroy_calls++; return true; }

static const char* t_fail_name;
void* sdl3_sym(const char* n){
  if(t_fail_name && !strcmp(n,t_fail_name)) return NULL;
  if(!strcmp(n,"SDL_InitSubSystem")) return (void*)stub_init_sub;
  if(!strcmp(n,"SDL_QuitSubSystem")) return (void*)stub_quit_sub;
  if(!strcmp(n,"SDL_WasInit")) return (void*)stub_was_init;
  if(!strcmp(n,"SDL_ResetHint")) return (void*)stub_reset_hint;
  if(!strcmp(n,"SDL_SetAppMetadata")) return (void*)stub_metadata;
  if(!strcmp(n,"SDL_GetCurrentVideoDriver")) return (void*)stub_driver;
  if(!strcmp(n,"SDL_CreateWindow")) return (void*)stub_create;
  if(!strcmp(n,"SDL_DestroyWindow")) return (void*)stub_destroy;
  if(!strcmp(n,"SDL_GetWindowSizeInPixels")) return (void*)stub_size;
  if(!strcmp(n,"SDL_GetWindowID")) return (void*)stub_id;
  if(!strcmp(n,"SDL_ShowWindow")) return (void*)stub_show;
  if(!strcmp(n,"SDL_SetWindowTitle")) return (void*)stub_title;
  if(!strcmp(n,"SDL_SetWindowPosition")) return (void*)stub_pos;
  if(!strcmp(n,"SDL_SetWindowMinimumSize")) return (void*)stub_minsize;
  if(!strcmp(n,"SDL_SetWindowResizable")) return (void*)stub_resizable;
  if(!strcmp(n,"SDL_SetWindowFullscreen")) return (void*)stub_fs;
  if(!strcmp(n,"SDL_SetWindowRelativeMouseMode")) return (void*)stub_rel;
  if(!strcmp(n,"SDL_SetWindowMouseGrab")) return (void*)stub_grab;
  if(!strcmp(n,"SDL_ShowCursor")) return (void*)stub_show_cursor;
  if(!strcmp(n,"SDL_HideCursor")) return (void*)stub_hide_cursor;
  if(!strcmp(n,"SDL_WarpMouseInWindow")) return (void*)stub_warp;
  if(!strcmp(n,"SDL_StartTextInput")) return (void*)stub_start_text;
  if(!strcmp(n,"SDL_StopTextInput")) return (void*)stub_stop_text;
  if(!strcmp(n,"SDL_GetWindowProperties")) return (void*)stub_props;
  if(!strcmp(n,"SDL_GetBooleanProperty")) return (void*)stub_boolprop;
  if(!strcmp(n,"SDL_GetFloatProperty")) return (void*)stub_floatprop;
  if(!strcmp(n,"SDL_GetDisplayForWindow")) return (void*)stub_disp_for_win;
  if(!strcmp(n,"SDL_GetDisplayProperties")) return (void*)stub_disp_props;
  if(!strcmp(n,"SDL_GetDisplayBounds")) return (void*)stub_disp_bounds;
  if(!strcmp(n,"SDL_GetCurrentDisplayMode")) return (void*)stub_disp_mode;
  if(!strcmp(n,"SDL_GetDisplayName")) return (void*)stub_disp_name;
  if(!strcmp(n,"SDL_Vulkan_GetInstanceExtensions")) return (void*)stub_vkext;
  if(!strcmp(n,"SDL_Vulkan_CreateSurface")) return (void*)stub_vkcreate;
  if(!strcmp(n,"SDL_Vulkan_DestroySurface")) return (void*)stub_vkdestroy;
  if(!strcmp(n,"SDL_PollEvent")) return (void*)stub_poll;
  if(!strcmp(n,"SDL_GL_SetAttribute")) return (void*)stub_gl_set_attr;
  if(!strcmp(n,"SDL_GL_CreateContext")) return (void*)stub_gl_create;
  if(!strcmp(n,"SDL_GL_MakeCurrent")) return (void*)stub_gl_make;
  if(!strcmp(n,"SDL_GL_SwapWindow")) return (void*)stub_gl_swap;
  if(!strcmp(n,"SDL_GL_SetSwapInterval")) return (void*)stub_gl_interval;
  if(!strcmp(n,"SDL_GL_GetProcAddress")) return (void*)stub_gl_proc;
  if(!strcmp(n,"SDL_GL_DestroyContext")) return (void*)stub_gl_destroy;
  return NULL;
}

@VIDEO@

/* every resolved function pointer has the signature of the SDL3 declaration in the vendored headers */
#define SIG_CHECK(ptr, fn) _Static_assert(__builtin_types_compatible_p(__typeof__(ptr), __typeof__(&fn)), #ptr " != " #fn)
SIG_CHECK(v_InitSubSystem, SDL_InitSubSystem); SIG_CHECK(v_QuitSubSystem, SDL_QuitSubSystem);
SIG_CHECK(v_WasInit, SDL_WasInit); SIG_CHECK(v_ResetHint, SDL_ResetHint); SIG_CHECK(v_SetAppMetadata, SDL_SetAppMetadata);
SIG_CHECK(v_GetCurrentVideoDriver, SDL_GetCurrentVideoDriver); SIG_CHECK(v_CreateWindow, SDL_CreateWindow);
SIG_CHECK(v_DestroyWindow, SDL_DestroyWindow); SIG_CHECK(v_GetWindowSizeInPixels, SDL_GetWindowSizeInPixels);
SIG_CHECK(v_GetWindowID, SDL_GetWindowID); SIG_CHECK(v_ShowWindow, SDL_ShowWindow); SIG_CHECK(v_SetWindowTitle, SDL_SetWindowTitle);
SIG_CHECK(v_SetWindowPosition, SDL_SetWindowPosition); SIG_CHECK(v_SetWindowMinimumSize, SDL_SetWindowMinimumSize);
SIG_CHECK(v_SetWindowResizable, SDL_SetWindowResizable); SIG_CHECK(v_SetWindowFullscreen, SDL_SetWindowFullscreen);
SIG_CHECK(v_SetWindowRelativeMouseMode, SDL_SetWindowRelativeMouseMode); SIG_CHECK(v_SetWindowMouseGrab, SDL_SetWindowMouseGrab);
SIG_CHECK(v_ShowCursor, SDL_ShowCursor); SIG_CHECK(v_HideCursor, SDL_HideCursor); SIG_CHECK(v_WarpMouseInWindow, SDL_WarpMouseInWindow);
SIG_CHECK(v_StartTextInput, SDL_StartTextInput); SIG_CHECK(v_StopTextInput, SDL_StopTextInput);
SIG_CHECK(v_GetWindowProperties, SDL_GetWindowProperties); SIG_CHECK(v_GetBooleanProperty, SDL_GetBooleanProperty);
SIG_CHECK(v_GetFloatProperty, SDL_GetFloatProperty); SIG_CHECK(v_GetDisplayForWindow, SDL_GetDisplayForWindow);
SIG_CHECK(v_GetDisplayProperties, SDL_GetDisplayProperties); SIG_CHECK(v_GetDisplayBounds, SDL_GetDisplayBounds);
SIG_CHECK(v_GetCurrentDisplayMode, SDL_GetCurrentDisplayMode); SIG_CHECK(v_GetDisplayName, SDL_GetDisplayName);
SIG_CHECK(v_Vulkan_GetInstanceExtensions, SDL_Vulkan_GetInstanceExtensions); SIG_CHECK(v_Vulkan_CreateSurface, SDL_Vulkan_CreateSurface);
SIG_CHECK(v_Vulkan_DestroySurface, SDL_Vulkan_DestroySurface); SIG_CHECK(v_PollEvent, SDL_PollEvent);
SIG_CHECK(v_GL_SetAttribute, SDL_GL_SetAttribute); SIG_CHECK(v_GL_CreateContext, SDL_GL_CreateContext);
SIG_CHECK(v_GL_MakeCurrent, SDL_GL_MakeCurrent); SIG_CHECK(v_GL_SwapWindow, SDL_GL_SwapWindow);
SIG_CHECK(v_GL_SetSwapInterval, SDL_GL_SetSwapInterval); SIG_CHECK(v_GL_GetProcAddress, SDL_GL_GetProcAddress);
SIG_CHECK(v_GL_DestroyContext, SDL_GL_DestroyContext);

static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
int main(void){
  unsigned long long surface = 0; const char* const* e = NULL; SDL_Event ev;
  t_mode.refresh_rate_numerator=60000; t_mode.refresh_rate_denominator=1001; t_mode.refresh_rate=59.94f;
  /* before video init: everything is safely off */
  CHECK(!sdl3_video_ok() && sdl3_video_driver() == NULL);
  { int on=1; float sw=9, hd=9; CHECK(!sdl3_window_hdr(NULL,&on,&sw,&hd) && on==0 && sw==1.0f && hd==1.0f); }
  CHECK(!sdl3_window_create("x",1,1,1,0,1,1)); CHECK(!sdl3_vk_extensions(&e));
  CHECK(!sdl3_vk_surface(t_window(),(void*)0x99,&surface)); CHECK(!sdl3_poll_event(&ev));
  CHECK(!sdl3_window_show(NULL) && !sdl3_cursor_show(1) && !sdl3_text_input(NULL,1));
  CHECK(!sdl3_gl_load() && !sdl3_gl_create_context(NULL) && !sdl3_gl_make_current(NULL,NULL));
  CHECK(!sdl3_gl_swap_window(NULL) && !sdl3_gl_set_swap_interval(1) && sdl3_gl_get_proc_address("glProbe") == NULL);
  CHECK(!sdl3_gl_destroy_context((void*)1));
  int x=0,y=0,w=0,h=0;
  CHECK(!sdl3_display_bounds(NULL,&x,&y,&w,&h) && sdl3_display_refresh(NULL)==0.0 && sdl3_display_name(NULL)==NULL);
  CHECK(!sdl3_app_metadata("A","1","a"));

  /* successful init: hint goes in before SDL_InitSubSystem(VIDEO); repeat init is a no-op */
  t_create_ret = t_window();
  CHECK(sdl3_video_init("wayland,x11"));
  CHECK(t_load_calls == 1 && init_calls == 1 && t_hint_calls == 1 && t_hint_seq > 0 && t_init_seq > t_hint_seq);
  CHECK(t_scale_hint && t_osk_hint);
  CHECK(!strcmp(t_hint_name, "SDL_VIDEO_DRIVER") && !strcmp(t_hint_val, "wayland,x11"));
  CHECK(sdl3_video_ok() && !strcmp(sdl3_video_driver(), "wayland"));
  int hc = t_hint_calls, ic = init_calls;
  CHECK(sdl3_video_init("x11") && t_hint_calls == hc && init_calls == ic);
  /* Vulkan extensions before a Vulkan window: refused, not passed to SDL */
  CHECK(!sdl3_vk_extensions(&e));
  CHECK(sdl3_app_metadata("Metroid Dread", "1.0", "metroid-dread") && !strcmp(t_hint_name,"1.0") && !strcmp(t_hint_val,"metroid-dread"));

  /* a resizable Vulkan hidden window */
  void* win = sdl3_window_create("Test", 640, 360, 1, 0, 1, 1);
  CHECK(win == (void*)t_window());
  CHECK(!strcmp(created_title, "Test") && created_w == 640 && created_h == 360);
  CHECK((created_flags & SDL_WINDOW_VULKAN) && (created_flags & SDL_WINDOW_HIDDEN) && (created_flags & SDL_WINDOW_RESIZABLE));
  /* a non-resizable, non-GL, non-Vulkan window has neither flag and doesn't replace the Vulkan window */
  t_create_ret = (SDL_Window*)(uintptr_t)0x52;
  void* win2 = sdl3_window_create("Other", 10, 10, 0, 0, 0, 0);
  CHECK(win2 == (void*)0x52u && !(created_flags & SDL_WINDOW_VULKAN) && !(created_flags & SDL_WINDOW_OPENGL) && !(created_flags & SDL_WINDOW_HIDDEN) && !(created_flags & SDL_WINDOW_RESIZABLE));
  sdl3_window_destroy(win2);
  /* an OpenGL window has SDL_WINDOW_OPENGL and not Vulkan */
  t_create_ret = (SDL_Window*)(uintptr_t)0x53;
  void* win3 = sdl3_window_create("GL", 320, 240, 0, 1, 1, 1);
  CHECK(win3 == (void*)0x53u && (created_flags & SDL_WINDOW_OPENGL) && !(created_flags & SDL_WINDOW_VULKAN) && (created_flags & SDL_WINDOW_HIDDEN) && (created_flags & SDL_WINDOW_RESIZABLE));
  sdl3_window_destroy(win3);
  t_create_ret = t_window();
  CHECK(!sdl3_vk_surface(win2, (void*)0x99, &surface));   /* not the Vulkan window */
  t_create_ret = t_window();
  int ww=0, wh=0; CHECK(sdl3_window_size(win, &ww, &wh) && ww == 1920 && wh == 1080);
  CHECK(sdl3_window_id(win) == 42);
  CHECK(sdl3_vk_extensions(&e) == 2 && e == t_exts);
  CHECK(sdl3_vk_surface(win, (void*)(uintptr_t)0x99, &surface) && surface == 0x1234ull && vk_created == 1);
  sdl3_vk_destroy_surface((void*)(uintptr_t)0x99, surface); CHECK(vk_destroyed == 1);

  /* window / mouse / text setters (return values and calls) */
  CHECK(sdl3_window_show(win)); CHECK(shown == 1);
  CHECK(sdl3_window_set_title(win, "New")); CHECK(title_calls == 1 && !strcmp(created_title, "New"));
  CHECK(sdl3_window_set_position(win, 100, 200)); CHECK(pos_calls == 1 && pos_x == 100 && pos_y == 200);
  CHECK(sdl3_window_set_min_size(win, 320, 240)); CHECK(minsize_calls == 1 && min_w == 320 && min_h == 240);
  CHECK(sdl3_window_set_resizable(win, 0)); CHECK(resizable_calls == 1 && resizable_last == 0);
  CHECK(sdl3_window_set_fullscreen(win, 1)); CHECK(fullscreen == 1);
  CHECK(sdl3_window_set_fullscreen(win, 0)); CHECK(fullscreen == 0);
  CHECK(sdl3_window_relative_mouse(win, 1)); CHECK(relmouse == 1);
  CHECK(sdl3_window_relative_mouse(win, 0)); CHECK(relmouse == 0);
  CHECK(sdl3_window_mouse_grab(win, 1)); CHECK(grab == 1);
  CHECK(sdl3_window_mouse_grab(win, 0)); CHECK(grab == 0);
  CHECK(sdl3_cursor_show(0)); CHECK(cursor_hide_calls == 1);
  CHECK(sdl3_cursor_show(1)); CHECK(cursor_show_calls == 1);
  sdl3_mouse_warp(win, 12.5f, 34.5f); CHECK(warp_calls == 1 && warp_x == 12.5f && warp_y == 34.5f);
  CHECK(sdl3_text_input(win, 1)); CHECK(text_start_calls == 1);
  CHECK(sdl3_text_input(win, 0)); CHECK(text_stop_calls == 1);
  setter_ok = 0;
  CHECK(!sdl3_window_show(win) && !sdl3_window_set_title(win, "x") && !sdl3_window_set_fullscreen(win, 1));
  CHECK(!sdl3_window_relative_mouse(win, 1) && !sdl3_window_mouse_grab(win, 1));
  CHECK(!sdl3_cursor_show(1) && !sdl3_text_input(win, 1) && !sdl3_app_metadata("a","b","c"));
  setter_ok = 1;

  /* OpenGL contexts: attributes, context create/make current/release, swap, interval, proc lookup and destroy */
  CHECK(sdl3_gl_load() && sdl3_gl_load());
  CHECK(sdl3_gl_set_attribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4) && gl_attr_calls == 1 && gl_last_attr == (int)SDL_GL_CONTEXT_MAJOR_VERSION && gl_last_val == 4);
  CHECK(sdl3_gl_set_attribute(SDL_GL_SHARE_WITH_CURRENT_CONTEXT, 1) && gl_attr_calls == 2 && gl_last_attr == (int)SDL_GL_SHARE_WITH_CURRENT_CONTEXT && gl_last_val == 1);
  void* gctx = sdl3_gl_create_context(win);
  CHECK(gctx != NULL && gl_create_calls == 1);
  CHECK(sdl3_gl_make_current(win, gctx) && gl_make_calls == 1 && gl_make_win == win && gl_make_ctx == (SDL_GLContext)gctx);
  CHECK(sdl3_gl_make_current(NULL, NULL) && gl_release_calls == 1);
  CHECK(!sdl3_gl_make_current(NULL, gctx) && !sdl3_gl_make_current(win, NULL));
  CHECK(sdl3_gl_swap_window(win) && gl_swap_calls == 1);
  CHECK(sdl3_gl_set_swap_interval(1) && gl_interval_calls == 1 && gl_interval == 1);
  CHECK(sdl3_gl_get_proc_address("glProbe") == (void*)(uintptr_t)0x7777 && sdl3_gl_get_proc_address("nope") == NULL);
  gl_set_ok = 0;
  CHECK(!sdl3_gl_set_attribute(SDL_GL_DEPTH_SIZE, 24) && !sdl3_gl_make_current(win, gctx) && !sdl3_gl_make_current(NULL, NULL));
  CHECK(!sdl3_gl_swap_window(win) && !sdl3_gl_set_swap_interval(0) && !sdl3_gl_destroy_context(gctx));
  gl_set_ok = 1;
  gl_create_ok = 0; CHECK(!sdl3_gl_create_context(win)); gl_create_ok = 1;
  CHECK(sdl3_gl_destroy_context(gctx) && gl_destroy_calls == 1);

  /* display geometry, HDR and refresh */
  CHECK(sdl3_display_bounds(win, &x, &y, &w, &h) && x == 1 && y == 2 && w == 1920 && h == 1080);
  CHECK(sdl3_window_display_hdr(win) == 1);
  CHECK(sdl3_display_refresh(win) > 59.9 && sdl3_display_refresh(win) < 60.0);
  CHECK(!strcmp(sdl3_display_name(win), "Test Display"));
  int on=0; float sw=0, hd=0;
  CHECK(sdl3_window_hdr(win, &on, &sw, &hd) && on == 1 && sw == 2.5f && hd == 10.0f);
  t_props_ok = 0; on=9; sw=9; hd=9;
  CHECK(!sdl3_window_hdr(win, &on, &sw, &hd) && on == 0 && sw == 1.0f && hd == 1.0f);
  t_props_ok = 1;
  SDL_Event ev2; CHECK(sdl3_poll_event(&ev2) && ev2.type == SDL_EVENT_QUIT && !sdl3_poll_event(&ev2));

  /* error text without a loaded SDL library */
  s_GetError = NULL; CHECK(!strcmp(sdl3_error(), "SDL3 not loaded")); s_GetError = t_error_fn;

  /* destroy the Vulkan window: its extensions go away; quit clears the hint */
  sdl3_window_destroy(win); CHECK(destroyed == 3); CHECK(!sdl3_vk_extensions(&e));
  sdl3_video_quit(); CHECK(quit_calls == 1 && t_hint_reset_calls == 1 && !sdl3_video_ok());
  CHECK(!sdl3_window_show(win) && !sdl3_window_size(win, &ww, &wh) && sdl3_window_id(win) == 0);

  /* a missing GL symbol disables OpenGL only; the failure is sticky until quit and video still starts */
  t_fail_name = "SDL_GL_SwapWindow";
  CHECK(sdl3_video_init("wayland,x11") && sdl3_video_ok());
  CHECK(!sdl3_gl_load() && !sdl3_gl_load());
  CHECK(!sdl3_gl_create_context(win) && !sdl3_gl_swap_window(win) && !sdl3_gl_set_swap_interval(1));
  sdl3_video_quit(); t_fail_name = NULL;
  CHECK(sdl3_video_init("wayland,x11") && sdl3_gl_load());
  sdl3_video_quit();

  /* sticky failure when SDL3 or SDL video cannot load, cleared by quit */
  t_load_ok = 0; t_load_calls = 0; hc = t_hint_calls;
  CHECK(!sdl3_video_init("wayland,x11"));
  CHECK(t_load_calls == 1 && t_hint_calls == hc);
  CHECK(!sdl3_video_init("wayland,x11") && t_load_calls == 1);
  sdl3_video_quit(); t_load_ok = 1;
  t_init_ok = 0; hc = t_hint_calls; int rc = t_hint_reset_calls;
  CHECK(!sdl3_video_init("wayland,x11"));
  CHECK(t_hint_calls == hc + 1 && t_hint_reset_calls == rc + 1 && !sdl3_video_ok());
  sdl3_video_quit(); t_init_ok = 1;
  CHECK(t_hint_reset_calls == rc + 1);

  /* video already started elsewhere: the hint is not set, the driver mismatch is logged */
  t_was_video = SDL_INIT_VIDEO; t_cur_driver = "x11"; hc = t_hint_calls;
  CHECK(sdl3_video_init("wayland,x11"));
  CHECK(t_hint_calls == hc && !strcmp(sdl3_video_driver(), "x11"));
  sdl3_video_quit(); t_was_video = 0; t_cur_driver = "wayland";
  /* no hint when no drivers are asked for */
  hc = t_hint_calls;
  CHECK(sdl3_video_init(NULL) && t_hint_calls == hc);
  sdl3_video_quit();

  if(!fails) puts("SDL video loader: PASS");
  return fails? 1 : 0; }
'''

harness = harness.replace('@VIDEO@', video)
with tempfile.TemporaryDirectory() as td:
    c = Path(td) / 't.c'
    exe = Path(td) / 't.exe'
    c.write_text(harness, encoding='utf-8')
    subprocess.run([a.cc, '-std=gnu11', '-O1', '-w', '-I', str(ROOT / 'runtime'),
                    '-I', str(ROOT / 'runtime/sdl3/include'), str(c), '-o', str(exe)], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True)
    print((r.stdout + r.stderr).strip())
    raise SystemExit(r.returncode)
