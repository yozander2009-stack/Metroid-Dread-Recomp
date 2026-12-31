# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Linux backend: backend_linux.c is the Linux entry point, with layout-aware SDL key mapping, SDL window events,
Linux HDR display properties, SDL OpenGL lifecycle and present handoff.

Compiles the production SDL key/event/HDR helpers against the vendored SDL3 headers (no SDL library needed) and runs
them: key mapping on AZERTY/QWERTZ, focus loss, key press state, plugin HUD keyboard routing, fullscreen/wheel events,
UTF-8 text input, and the Linux HDR bounds. Also checks switchrecomp.py's Linux backend default/output path.
Run: python3 work-profiler/test_linux_backend.py [--cc gcc]
"""
from pathlib import Path
import argparse
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()

src = (ROOT / 'runtime/backend_linux.c').read_text(encoding='utf-8')
assert 'int backend_hdr_display(int* on, int* peak, int* sdr)' in src, 'Linux HDR display query is not in backend_linux.c'
assert 'sdl3_video_init("wayland,x11")' in src, 'backend_linux.c does not make the SDL Wayland/X11 window'
assert 'sdl3_vk_extensions' in src and 'sdl3_vk_surface' in src and 'sdl3_poll_event' in src
assert 'sdl3_gl_create_context' in src and 'sdl3_gl_make_current' in src and 'backend_gl_worker_current' in src
assert 'sdl_window_open(1,0)' in src and 'sdl_window_open(0,1)' in src
assert 'sdl_gl_probe_threads' in src and 'sdl_gl_context_version' in src and 'backend_present_wait' in src
assert 'sdl_on_main_thread' in src and 'sdl_gl_swap_interval_apply' in src
assert 'backend_x11.c' not in src
assert 'sdl3_display_mode_size' in src and 'g_sdl_size_evt' in src, 'SDL window settle does not wait for the size'
assert 'sdl3_text_input(sw,1)' not in src, 'SDL text input must follow the menu/plugin text fields'
assert 'SDL_KMOD_ALT))' not in src and 'SDL_KMOD_LALT' in src, 'AltGr+Enter must not toggle fullscreen'
assert 'SDL_MOUSEWHEEL_FLIPPED' in src

sys.path.insert(0, str(ROOT))
import switchrecomp
assert switchrecomp.runtime_path(False, 'linux').endswith(os.path.join('bin', 'runtime_linux'))
assert switchrecomp.runtime_path(False, 'x11').endswith(os.path.join('bin', 'runtime_linux'))   # old alias
sc = (ROOT / 'switchrecomp.py').read_text(encoding='utf-8')
assert "backend = 'linux'" in sc and "('win32' if target_win else 'linux')" in sc
setup = (ROOT / 'linux/setup_and_build_runtime.sh').read_text(encoding='utf-8')
assert '--backend linux' in setup
# 1. Layout-aware key mapping (sdl_vk / ovk_from_sdl)
start = src.index('static int sdl_char_vk(SDL_Keycode key)')
end = src.index('void backend_request_quit(void)', start)
key_code = src[start:end]
key_harness = r'''
#include <SDL3/SDL.h>
#include <stdio.h>
static unsigned sdl3_shift_key(int sc){ return sc==SDL_SCANCODE_NONUSHASH? '\'' : sc==SDL_SCANCODE_MINUS? '?' : sc==SDL_SCANCODE_PERIOD? '/' : 0; }   /* German #, sharp s; French : */
@CODE@
static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
#define VK(K) sdl_vk(K, 0)
int main(void){
  CHECK(VK(SDL_SCANCODE_A)==0x41); CHECK(VK(SDL_SCANCODE_Z)==0x5A);
  CHECK(VK(SDL_SCANCODE_1)==0x31); CHECK(VK(SDL_SCANCODE_0)==0x30);
  CHECK(VK(SDL_SCANCODE_KP_DECIMAL)==0x6E);
  /* layout-aware letters/digits: AZERTY physical Q is A, physical A is Q; QWERTZ physical Y is Z */
  CHECK(sdl_vk(SDL_SCANCODE_Q, SDLK_A)==0x41); CHECK(sdl_vk(SDL_SCANCODE_A, SDLK_Q)==0x51);
  CHECK(sdl_vk(SDL_SCANCODE_Y, SDLK_Z)==0x5A); CHECK(sdl_vk(SDL_SCANCODE_Z, SDLK_Y)==0x59);
  CHECK(sdl_vk(SDL_SCANCODE_A, SDLK_A)==0x41); CHECK(sdl_vk(SDL_SCANCODE_1, SDLK_1)==0x31);
  CHECK(sdl_vk(SDL_SCANCODE_1, SDLK_AMPERSAND)==0x31);   /* non-letter keycode: fall back to the scancode */
  /* punctuation by the layout's symbol, as x11_vk.h: AZERTY comma on the US M, semicolon on the US comma, M on the US semicolon */
  CHECK(sdl_vk(SDL_SCANCODE_M, SDLK_COMMA)==0xBC); CHECK(sdl_vk(SDL_SCANCODE_COMMA, SDLK_SEMICOLON)==0xBA); CHECK(sdl_vk(SDL_SCANCODE_SEMICOLON, SDLK_M)==0x4D);
  CHECK(sdl_vk(SDL_SCANCODE_Q, SDLK_APOSTROPHE)==0xDE); CHECK(sdl_vk(SDL_SCANCODE_Z, SDLK_SEMICOLON)==0xBA);   /* Dvorak */
  CHECK(sdl_vk(SDL_SCANCODE_MINUS, 0xDF)==0); CHECK(sdl_vk(SDL_SCANCODE_SLASH, SDLK_MINUS)==0xBD);   /* German sharp s is no minus */
  CHECK(sdl_vk(SDL_SCANCODE_NONUSHASH, '#')==0xDE); CHECK(sdl_vk(SDL_SCANCODE_PERIOD, ':')==0xBF);   /* by their Shift symbol, as x11_key_sym */
  CHECK(sdl_vk(SDL_SCANCODE_A, 0x444)==0x41);   /* Cyrillic: the key's place */
  CHECK(sdl_vk(SDL_SCANCODE_NONUSBACKSLASH, SDLK_LESS)==0xE2); CHECK(VK(SDL_SCANCODE_NONUSBACKSLASH)==0xE2);
  CHECK(VK(SDL_SCANCODE_F1)==0x70); CHECK(VK(SDL_SCANCODE_F12)==0x7B); CHECK(VK(SDL_SCANCODE_F13)==0x7C); CHECK(VK(SDL_SCANCODE_F24)==0x87);
  CHECK(VK(SDL_SCANCODE_RETURN)==13); CHECK(VK(SDL_SCANCODE_KP_ENTER)==13); CHECK(VK(SDL_SCANCODE_ESCAPE)==27);
  CHECK(VK(SDL_SCANCODE_BACKSPACE)==8); CHECK(VK(SDL_SCANCODE_TAB)==9); CHECK(VK(SDL_SCANCODE_SPACE)==32);
  CHECK(VK(SDL_SCANCODE_LEFT)==0x25); CHECK(VK(SDL_SCANCODE_UP)==0x26); CHECK(VK(SDL_SCANCODE_RIGHT)==0x27); CHECK(VK(SDL_SCANCODE_DOWN)==0x28);
  CHECK(VK(SDL_SCANCODE_HOME)==0x24); CHECK(VK(SDL_SCANCODE_END)==0x23); CHECK(VK(SDL_SCANCODE_PAGEUP)==0x21); CHECK(VK(SDL_SCANCODE_PAGEDOWN)==0x22);
  CHECK(VK(SDL_SCANCODE_INSERT)==0x2D); CHECK(VK(SDL_SCANCODE_DELETE)==0x2E);
  CHECK(VK(SDL_SCANCODE_LSHIFT)==0x10); CHECK(VK(SDL_SCANCODE_RSHIFT)==0x10); CHECK(VK(SDL_SCANCODE_LCTRL)==0x11); CHECK(VK(SDL_SCANCODE_RCTRL)==0x11);
  CHECK(VK(SDL_SCANCODE_LALT)==0x12); CHECK(VK(SDL_SCANCODE_RALT)==0x12); CHECK(VK(SDL_SCANCODE_LGUI)==0x5B); CHECK(VK(SDL_SCANCODE_RGUI)==0x5C);
  CHECK(VK(SDL_SCANCODE_KP_0)==0x60); CHECK(VK(SDL_SCANCODE_KP_1)==0x61); CHECK(VK(SDL_SCANCODE_KP_9)==0x69);
  CHECK(VK(SDL_SCANCODE_KP_PERIOD)==0x6E); CHECK(VK(SDL_SCANCODE_KP_DIVIDE)==0x6F); CHECK(VK(SDL_SCANCODE_KP_MULTIPLY)==0x6A);
  CHECK(VK(SDL_SCANCODE_KP_PLUS)==0x6B); CHECK(VK(SDL_SCANCODE_KP_MINUS)==0x6D);
  CHECK(VK(SDL_SCANCODE_MINUS)==0xBD); CHECK(VK(SDL_SCANCODE_EQUALS)==0xBB); CHECK(VK(SDL_SCANCODE_LEFTBRACKET)==0xDB);
  CHECK(VK(SDL_SCANCODE_RIGHTBRACKET)==0xDD); CHECK(VK(SDL_SCANCODE_BACKSLASH)==0xDC); CHECK(VK(SDL_SCANCODE_SEMICOLON)==0xBA);
  CHECK(VK(SDL_SCANCODE_APOSTROPHE)==0xDE); CHECK(VK(SDL_SCANCODE_GRAVE)==0xC0); CHECK(VK(SDL_SCANCODE_COMMA)==0xBC);
  CHECK(VK(SDL_SCANCODE_PERIOD)==0xBE); CHECK(VK(SDL_SCANCODE_SLASH)==0xBF);
  CHECK(VK(SDL_SCANCODE_CAPSLOCK)==0x14); CHECK(VK(SDL_SCANCODE_NUMLOCKCLEAR)==0x90); CHECK(VK(SDL_SCANCODE_SCROLLLOCK)==0x91);
  CHECK(VK(SDL_SCANCODE_PRINTSCREEN)==0x2C); CHECK(VK(SDL_SCANCODE_PAUSE)==0x13);
  CHECK(VK(SDL_SCANCODE_MUTE)==0xAD); CHECK(VK(SDL_SCANCODE_VOLUMEUP)==0xAF); CHECK(VK(SDL_SCANCODE_VOLUMEDOWN)==0xAE);
  CHECK(VK(SDL_SCANCODE_APPLICATION)==0x5D); CHECK(VK(SDL_SCANCODE_UNKNOWN)==0);
  CHECK(ovk_from_sdl(SDLK_UP)==1); CHECK(ovk_from_sdl(SDLK_DOWN)==2); CHECK(ovk_from_sdl(SDLK_LEFT)==3); CHECK(ovk_from_sdl(SDLK_RIGHT)==4);
  CHECK(ovk_from_sdl(SDLK_RETURN)==5); CHECK(ovk_from_sdl(SDLK_KP_ENTER)==5); CHECK(ovk_from_sdl(SDLK_ESCAPE)==6);
  CHECK(ovk_from_sdl(SDLK_TAB)==7); CHECK(ovk_from_sdl(SDLK_PAGEUP)==8); CHECK(ovk_from_sdl(SDLK_PAGEDOWN)==9);
  CHECK(ovk_from_sdl(SDLK_SPACE)==10); CHECK(ovk_from_sdl(SDLK_HOME)==11); CHECK(ovk_from_sdl(SDLK_END)==12);
  CHECK(ovk_from_sdl(SDLK_BACKSPACE)==13); CHECK(ovk_from_sdl(SDLK_DELETE)==14); CHECK(ovk_from_sdl((SDL_Keycode)'a')==0);
  if(!fails) puts("Linux backend SDL key mapping: PASS");
  return fails? 1 : 0; }
'''

# 2. SDL event handling: focus loss, key press flag, plugin HUD routing, fullscreen/wheel/HDR events, UTF-8
def func_slice(a, b):
    i = src.index(a); j = src.index(b, i)
    return src[i:j]

ev_code = (func_slice('static int sdl_char_vk(SDL_Keycode key)', 'void backend_request_quit(void)')
           + func_slice('static void sdl_key_down(const SDL_KeyboardEvent* e)', 'static void sdl_key_up(')
           + func_slice('static void sdl_key_up(const SDL_KeyboardEvent* e)', 'static void ov_text_utf8(')
           + func_slice('static void ov_text_utf8(const char* t)', 'static void sdl_poll_events(void)')
           + func_slice('static void sdl_poll_events(void){', '/* focus events in the log'))
ev_harness = r'''
#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
typedef unsigned long long u64; typedef unsigned int u32; typedef int i32;
#define LOG(...) ((void)0)
#define SP_LOGS 0
static const char* path_cwd(int p){ (void)p; return ""; }
static void path_mkdir(int p,const char* s){ (void)p;(void)s; }
static __thread FILE* g_log_redirect;
static void kernel_dump_threads(void){}
static void gpu_gl_dump_rts(void){}
static int g_use_sdl=1, g_sdl_id=42, g_ww=1280, g_wh=720, g_fullscreen=0, g_focus=1, g_focus_fz=1;
static void* g_sdl_win=(void*)1;
static volatile int g_sdl_size_evt; static volatile u32 g_sdl_gen=1;
static int g_mbtn=0, g_mtap=0, g_aim_on=0, g_mlast=0, g_quit=0, g_kbm_press=0;
static double g_mdx=0, g_mdy=0;
static u64 keys_held=0, g_kb_mtap=0, g_once[8];
static int g_shot_req=0; volatile int g_shot8_req=0; int g_opt_fps=60, g_opt_freeze_key=0, g_opt_photo_key=0, g_opt_photo_mode=0;
static char g_title[256];
volatile int g_ff_key_held=0; volatile int g_ff_presses=0;
static int stub_ov_cursor=0, ov_key_calls=0, ov_key_last=0, ov_key_down=0, ov_toggle_calls=0, ov_char_calls=0;
static int cap_calls=0, cap_last=-1, mouse_calls=0, hdr_refreshes=0, fade_dummy;
static int fullscreen_calls=0;
static void sdl_capture(int on){ cap_calls++; cap_last=on; }
static void sdl_hdr_refresh(void){ hdr_refreshes++; }
static int backend_hdr_display(int* on,int* peak,int* sdr){ if(on)*on=1; if(peak)*peak=800; if(sdr)*sdr=100; return 1; }
int ov_wants_cursor(void){ return stub_ov_cursor; }
void ov_input_toggle(void){ ov_toggle_calls++; }
void ov_input_key(int ovk,int down){ ov_key_calls++; ov_key_last=ovk; ov_key_down=down; }
void ov_input_char(unsigned c){ (void)c; ov_char_calls++; }
void ov_input_mouse(float x,float y){ (void)x;(void)y; }
void ov_input_button(int b,int down){ (void)b;(void)down; }
void ov_input_wheel(float dy){ fade_dummy=(int)(dy*100); }
void ov_escape(void){}
void swr_freeze_toggle(const char* why){ (void)why; }
int photo_active(void){ return 0; }
void photo_toggle(const char* why){ (void)why; }
static void fullscreen_key(void){ fullscreen_calls++; }
static void set_title(const char* t){ snprintf(g_title,sizeof g_title,"%s",t); }
static void mouse_button(unsigned bt,int down){ (void)bt;(void)down; mouse_calls++; }
static u64 keymap_vk(int vk){ if(vk>='A'&&vk<='Z') return 1ull<<(vk-'A'); if(vk>='0'&&vk<='9') return 1ull<<(26+vk-'0'); return 0; }
static long once_held[8];
static int key_once_i(long k,int down){
  int i; for(i=0;i<8;i++) if(once_held[i]==k) break;
  if(!down){ if(i<8) once_held[i]=0; return 0; }
  if(i<8) return 0; for(i=0;i<8;i++) if(!once_held[i]){ once_held[i]=k; break; } return 1; }
static SDL_Event eq[64]; static int eq_n, eq_i;
static void push(const SDL_Event* e){ if(eq_n<64) eq[eq_n++]=*e; }
static unsigned sdl3_shift_key(int sc){ (void)sc; return 0; }
static int sdl3_poll_event(void* e){ if(eq_i>=eq_n) return 0; *(SDL_Event*)e=eq[eq_i++]; return 1; }
static int sdl3_window_size(void* w,int* ww,int* hh){ (void)w; if(ww)*ww=1280; if(hh)*hh=720; return 1; }
@CODE@
static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
static void reset(void){
  eq_n=eq_i=0; memset(once_held,0,sizeof once_held); memset(g_once,0,sizeof g_once);
  g_focus=1; g_focus_fz=1; keys_held=0; g_kbm_press=0; g_use_sdl=1; g_sdl_win=(void*)1; g_sdl_id=42;
  ov_key_calls=ov_toggle_calls=cap_calls=mouse_calls=hdr_refreshes=fullscreen_calls=0; cap_last=-1;
  g_sdl_gen=1; g_fullscreen=0; stub_ov_cursor=0; g_quit=0;
}
int main(void){
  /* focus loss latches the auto-freeze and clears the held keys */
  reset(); keys_held=0x1234ull;
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_WINDOW_FOCUS_LOST; e.window.windowID=42; push(&e); }
  sdl_poll_events();
  CHECK(g_focus==0); CHECK(g_focus_fz==0); CHECK(keys_held==0); CHECK(cap_calls>0 && cap_last==0);
  /* key down sets g_kbm_press (auto-freeze unpause) and the key map */
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_KEY_DOWN; e.key.windowID=42; e.key.scancode=SDL_SCANCODE_A; e.key.key=SDLK_A; push(&e); }
  sdl_poll_events();
  CHECK(g_kbm_press==1); CHECK(keys_held==1ull);
  /* plugin HUD text field active: keys go to the overlay and never to the game */
  reset(); stub_ov_cursor=1;
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_KEY_DOWN; e.key.windowID=42; e.key.scancode=SDL_SCANCODE_BACKSPACE; e.key.key=SDLK_BACKSPACE; push(&e); }
  sdl_poll_events();
  CHECK(ov_key_calls==1 && ov_key_last==13 && ov_key_down==1); CHECK(keys_held==0);
  reset(); stub_ov_cursor=1;
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_KEY_UP; e.key.windowID=42; e.key.scancode=SDL_SCANCODE_BACKSPACE; e.key.key=SDLK_BACKSPACE; push(&e); }
  sdl_poll_events();
  CHECK(ov_key_calls==1 && ov_key_last==13 && ov_key_down==0);
  /* fullscreen state follows window events; F11 then leaves instead of entering again */
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_WINDOW_ENTER_FULLSCREEN; e.window.windowID=42; push(&e);
    memset(&e,0,sizeof e); e.type=SDL_EVENT_WINDOW_LEAVE_FULLSCREEN; e.window.windowID=42; push(&e); }
  sdl_poll_events(); CHECK(g_fullscreen==0);
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_WINDOW_ENTER_FULLSCREEN; e.window.windowID=42; push(&e); }
  sdl_poll_events(); CHECK(g_fullscreen==1);
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_KEY_DOWN; e.key.windowID=42; e.key.scancode=SDL_SCANCODE_F11; e.key.key=SDLK_F11; push(&e); }
  sdl_poll_events(); CHECK(fullscreen_calls==1);
  /* Fullscreen toggling only on left Alt+Enter (not AltGr) */
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_KEY_DOWN; e.key.windowID=42; e.key.scancode=SDL_SCANCODE_RETURN; e.key.key=SDLK_RETURN; e.key.mod=SDL_KMOD_RALT|SDL_KMOD_MODE; push(&e); }
  sdl_poll_events(); CHECK(fullscreen_calls==0);
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_KEY_DOWN; e.key.windowID=42; e.key.scancode=SDL_SCANCODE_RETURN; e.key.key=SDLK_RETURN; e.key.mod=SDL_KMOD_LALT; push(&e); }
  sdl_poll_events(); CHECK(fullscreen_calls==1);
  /* wheel direction honours SDL_MOUSEWHEEL_FLIPPED */
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_MOUSE_WHEEL; e.wheel.windowID=42; e.wheel.y=2; e.wheel.direction=SDL_MOUSEWHEEL_FLIPPED; push(&e); }
  sdl_poll_events(); CHECK(fade_dummy==-200);
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_MOUSE_WHEEL; e.wheel.windowID=42; e.wheel.y=2; e.wheel.direction=SDL_MOUSEWHEEL_NORMAL; push(&e); }
  sdl_poll_events(); CHECK(fade_dummy==200);
  /* HDR state change refreshes the cached display; sdl_hdr_check decides about a new swapchain */
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_WINDOW_HDR_STATE_CHANGED; e.window.windowID=42; push(&e); }
  sdl_poll_events(); CHECK(hdr_refreshes==1); CHECK(g_sdl_gen==1);
  /* UTF-8 text: valid sequences pass, overlong/surrogate/truncated sequences are dropped */
  { int n=0, vals[8]; reset();
    const char* good="\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";
    /* use a local collector through ov_input_char is a counter only: check counts with separate calls */
    ov_text_utf8(good); CHECK(ov_char_calls==3);
    ov_char_calls=0; ov_text_utf8("\xC0\xAF"); CHECK(ov_char_calls==0);
    ov_char_calls=0; ov_text_utf8("\xED\xA0\x80"); CHECK(ov_char_calls==0);
    ov_char_calls=0; ov_text_utf8("\xF4\x90\x80\x80"); CHECK(ov_char_calls==0);
    ov_char_calls=0; ov_text_utf8("\xC3"); CHECK(ov_char_calls==0);
    ov_char_calls=0; ov_text_utf8("\x80"); CHECK(ov_char_calls==0);
    (void)n;(void)vals; }
  if(!fails) puts("Linux backend SDL events/HDR state: PASS");
  return fails? 1 : 0; }
'''

# 3. Linux HDR property conversion and bounds
h_start = src.index('static float g_hdr_white')
h_end = src.index('/* The GL thread swaps itself, its context', h_start)
hdr_code = src[h_start:h_end]
hdr_harness = r'''
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <stdlib.h>
#define LOG(...) ((void)0)
typedef unsigned long long u64;
static int g_use_sdl=1; static void* g_sdl_win=(void*)1;
static int g_hdr_known, g_hdr_on, g_hdr_peak, g_hdr_sdr;
static int stub_ok=1, stub_on=0; static float stub_sw=1.0f, stub_hd=1.0f; static const char* stub_drv="wayland";
static const char* sdl3_video_driver(void){ return stub_drv; }
static int sdl3_window_hdr(void* w,int* on,float* sw,float* hd){
  (void)w; if(!stub_ok) return 0; if(on)*on=stub_on; if(sw)*sw=stub_sw; if(hd)*hd=stub_hd; return 1; }
@CODE@
static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
int main(void){
  int on,peak,sdr;
  stub_ok=1; stub_on=1; stub_sw=1.25f; stub_hd=8.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(on==1); CHECK(peak==1624); CHECK(sdr==203);   /* the surface's own nits: reference white 203 */
  stub_sw=1.25f; stub_hd=100.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(peak==4000); CHECK(sdr==203);
  stub_sw=0.5f; stub_hd=1.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(sdr==203); CHECK(peak==0);   /* no headroom told: the peak is unknown */
  stub_hd=NAN; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(on==1); CHECK(sdr==203); CHECK(peak==0);
  stub_ok=0; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==0); CHECK(on==0 && peak==0 && sdr==0);
  stub_ok=1; stub_on=0; stub_sw=1.0f; stub_hd=1.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(on==0); CHECK(sdr==0); CHECK(peak==0);
  stub_drv="x11"; sdl_hdr_refresh();   /* SDL's X11 driver can't tell: the swapchain formats decide */
  CHECK(backend_hdr_display(&on,&peak,&sdr)==0);
  stub_drv="wayland";
  /* a new swapchain: at once for HDR on or off, for a new peak once it has settled, never for each step of a fade */
  { const u64 ms=1000000ull; u64 t=1000*ms; int n=0;
    stub_on=0; sdl_hdr_refresh(); CHECK(sdl_hdr_check(t,1)==0);
    for(int i=0;i<100;i++) n+=sdl_hdr_check(t+=16*ms,0); CHECK(n==0);
    stub_on=1; stub_hd=2.0f; sdl_hdr_refresh(); CHECK(sdl_hdr_check(t+=16*ms,0)==1);
    for(int i=0;i<300;i++){ stub_hd+=0.004f; sdl_hdr_refresh(); n+=sdl_hdr_check(t+=16*ms,0); } CHECK(n==0);
    for(int i=0;i<100;i++) n+=sdl_hdr_check(t+=16*ms,0); CHECK(n==1);
    stub_hd*=1.02f; sdl_hdr_refresh(); for(int i=0;i<100;i++) n+=sdl_hdr_check(t+=16*ms,0); CHECK(n==1);
    stub_on=0; stub_hd=1.0f; sdl_hdr_refresh(); CHECK(sdl_hdr_check(t+=16*ms,0)==1); CHECK(sdl_hdr_check(t+=16*ms,0)==0); }
  g_use_sdl=0; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==0);
  if(!fails) puts("Linux backend HDR properties: PASS");
  return fails? 1 : 0; }
'''



# 4. SDL OpenGL lifecycle, fallback ordering and main-thread present handoff (slices of backend_linux.c)
def gl_slice(a, b):
    i = src.index(a)
    j = src.index(b, i)
    return src[i:j]

gl_code = '\n'.join([
    gl_slice('static int sdl_on_main_thread(void)', '/* GPU thread */'),
    gl_slice('int backend_gl_create(void){', '/* the window side of renderer=vulkan_native'),
    gl_slice('/* The GL thread swaps itself, its context', '/* fullscreen from another thread'),
    gl_slice('int backend_gl_worker_current(void){', 'void backend_window_size(int* w, int* h)'),
])
gl_harness = r"""
#include <SDL3/SDL.h>
#include <GL/glx.h>
#include <pthread.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
typedef long long i64; typedef unsigned long long u64; typedef unsigned int u32;
#define LOG(...) ((void)0)
#define WARN(...) ((void)0)
typedef struct { pthread_mutex_t l; } PMutex;
typedef struct { pthread_cond_t c; } PCond;
static void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); }
static void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); }
static void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
static void pc_init(PCond* c){ pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a,CLOCK_MONOTONIC); pthread_cond_init(&c->c,&a); }
static void pc_broadcast(PCond* c){ pthread_cond_broadcast(&c->c); }
static int pc_wait(PCond* c, PMutex* m, i64 ns){
  if(ns<0){ pthread_cond_wait(&c->c,&m->l); return 0; }
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts);
  u64 t=(u64)ts.tv_sec*1000000000ull+(u64)ts.tv_nsec+(u64)ns;
  ts.tv_sec=(time_t)(t/1000000000ull); ts.tv_nsec=(long)(t%1000000000ull);
  return pthread_cond_timedwait(&c->c,&m->l,&ts)==ETIMEDOUT; }
static u64 plat_ns(void){ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return (u64)ts.tv_sec*1000000000ull+(u64)ts.tv_nsec; }
static void plat_sleep_ns(i64 ns){ struct timespec ts={ (time_t)(ns/1000000000ll), (long)(ns%1000000000ll) }; nanosleep(&ts,NULL); }

/* production state (backend_linux.c) */
static int g_use_sdl; static void* g_sdl_win; static unsigned g_sdl_id; static int g_sdl_rel;
static void* g_sdl_gl_win2, *g_sdl_gl_ctx, *g_sdl_gl_wctx;
static int g_sdl_gl_major, g_sdl_gl_minor;
static volatile int g_sdl_swap_iv, g_sdl_swap_iv_applied=-2;
static PMutex g_sdl_pres_m; static PCond g_sdl_pres_cv; static int g_sdl_pres_init;
static int g_sdl_pres_req, g_sdl_pres_done;
static pthread_t g_sdl_main_thread; static int g_sdl_main_thread_ok;
static volatile int g_ww=1280, g_wh=720; static int g_fullscreen=0, g_want_fs=1;
static char g_title[256]; static int g_sdl_text; static volatile u32 g_sdl_gen=1;
static int g_hdr_known; volatile double g_disp_hz;
static u64 g_start; int g_opt_vsync; int g_snxvk_want;
static Display* dpy; static Window win; static GLXContext ctx, wctx; static GLXFBConfig wfc;
static int xerr_ignore(Display* d,XErrorEvent* e){ (void)d;(void)e; return 0; }

/* event log: production calls and stub effects */
static char evlog[512]; static int evn;
static void ev(char c){ if(evn<511) evlog[evn++]=c; evlog[evn]=0; }
static void reset_ev(void){ evn=0; evlog[0]=0; }
static int ev_pos(char c){ for(int i=0;i<evn;i++) if(evlog[i]==c) return i; return -1; }

static pthread_t t_main;
static __thread void* tls_ctx; static __thread void* tls_win;
typedef struct { void* h; void* win; int req_maj, req_min, share, act_maj, act_min, act_prof; } CRec;
static CRec crec[32]; static int crec_n;
static int attr_major=0, attr_minor=0, attr_profile=0, attr_share=0, attr_calls=0;
static int gl_load_calls=0, gl_load_ok=1;
static int window_create_calls=0, window_destroy_calls=0, window_show_calls=0;
static int window_last_vulkan=0, window_last_opengl=0, window_last_hidden=0, window_worker_created=0;
static void* last_created_window=NULL; static char last_window_title[128];
static int create_fail_worker_window=0, cfg_window_fail=0;
static int ctx_create_calls=0, ctx_destroy_calls=0;
static int cfg_fail_attr_value=-1, cfg_fail_share_reset=0;
static int cfg_fail_create_all=0, cfg_fail_create_major=-1, cfg_fail_create_minor=-1, cfg_fail_worker_create=0;
static int cfg_report_override_left=0, cfg_report_major=0, cfg_report_minor=0, cfg_report_profile=0;
static int cfg_fail_nonmain_main=0, cfg_fail_nonmain_worker=0, cfg_fail_main_main=0, cfg_fail_main_worker=0;
static int cfg_fail_release_nonmain=0, cfg_fail_release_all=0;
static int make_calls=0, release_calls=0, swap_calls=0, swap_interval_calls=0, last_swap_interval=0;
static void* last_make_win=NULL; static void* last_make_ctx=NULL;
static pthread_t last_swap_thread; static void* last_swap_window=NULL;
static int nonmain_main_ok=0, nonmain_worker_ok=0, main_main_ok=0, main_worker_ok=0;
static int cfg_swap_ok=1, cfg_interval_ok=1; static void* cfg_proc_ret=NULL;
static int cfg_video_init_ok=1, cfg_snxvk_start=0;
static int sdl_video_quit_calls=0, x11_init_calls=0, gpu_start_calls=0, sdl_load_calls=0;

const char* sdl3_error(void){ return "stub error"; }
int sdl3_video_init(const char* d){ (void)d; ev('v'); return cfg_video_init_ok; }
int sdl3_app_metadata(const char* a,const char* b,const char* c){ (void)a;(void)b;(void)c; ev('a'); return 1; }
void sdl3_video_quit(void){ ev('q'); sdl_video_quit_calls++; }
int sdl3_gl_load(void){ gl_load_calls++; if(gl_load_ok) ev('L'); return gl_load_ok; }
int sdl3_gl_set_attribute(int attr,int val){
  attr_calls++;
  if(attr==cfg_fail_attr_value) return 0;
  if(attr==SDL_GL_SHARE_WITH_CURRENT_CONTEXT && val==0 && cfg_fail_share_reset && g_sdl_gl_win2) return 0;
  if(attr==SDL_GL_CONTEXT_MAJOR_VERSION) attr_major=val;
  else if(attr==SDL_GL_CONTEXT_MINOR_VERSION) attr_minor=val;
  else if(attr==SDL_GL_CONTEXT_PROFILE_MASK) attr_profile=val;
  else if(attr==SDL_GL_SHARE_WITH_CURRENT_CONTEXT) attr_share=val;
  return 1; }
static CRec* find_rec(void* h){ for(int i=0;i<crec_n;i++) if(crec[i].h==h) return &crec[i]; return NULL; }
void* sdl3_gl_create_context(void* window){
  ctx_create_calls++;
  if(cfg_fail_create_all) return NULL;
  if(attr_major==cfg_fail_create_major && attr_minor==cfg_fail_create_minor) return NULL;
  if(cfg_fail_worker_create && attr_share) return NULL;
  if(crec_n>=32) return NULL;
  void* h=(void*)(uintptr_t)(0x1000+crec_n);
  CRec* r=&crec[crec_n++]; memset(r,0,sizeof *r);
  r->h=h; r->win=window; r->req_maj=attr_major; r->req_min=attr_minor; r->share=attr_share;
  r->act_maj=attr_major; r->act_min=attr_minor; r->act_prof=GL_CONTEXT_CORE_PROFILE_BIT;
  if(cfg_report_override_left>0){ r->act_maj=cfg_report_major; r->act_min=cfg_report_minor; r->act_prof=cfg_report_profile; cfg_report_override_left--; }
  tls_ctx=h; tls_win=window;
  return h; }
static void stub_glGetIntegerv(unsigned pname,int* out){
  int v=0; CRec* r=find_rec(tls_ctx);
  if(r){ if(pname==(unsigned)GL_MAJOR_VERSION) v=r->act_maj; else if(pname==(unsigned)GL_MINOR_VERSION) v=r->act_min; else if(pname==(unsigned)GL_CONTEXT_PROFILE_MASK) v=r->act_prof; }
  if(out) *out=v; }
#define glGetIntegerv stub_glGetIntegerv
static int clear_calls;
#define glViewport(x,y,w,h) ((void)0)
#define glClearColor(r,g,b,a) ((void)0)
#define glClear(m) (clear_calls++)
int sdl3_gl_make_current(void* window,void* context){
  int is_main=pthread_equal(pthread_self(),t_main);
  if(!window && !context){
    if(cfg_fail_release_all || (!is_main && cfg_fail_release_nonmain)) return 0;
    tls_ctx=NULL; tls_win=NULL; release_calls++;
    if(g_sdl_gl_ctx) ev(is_main? 'R' : 'r');
    return 1; }
  if(!window || !context) return 0;
  if(context==g_sdl_gl_ctx){
    if(!is_main && cfg_fail_nonmain_main) return 0;
    if(is_main && cfg_fail_main_main) return 0;
  } else if(context==g_sdl_gl_wctx){
    if(!is_main && cfg_fail_nonmain_worker) return 0;
    if(is_main && cfg_fail_main_worker) return 0;
  }
  tls_ctx=context; tls_win=window; make_calls++; last_make_win=window; last_make_ctx=context;
  if(context==g_sdl_gl_ctx){ if(is_main) main_main_ok++; else nonmain_main_ok++; ev(is_main? 'M' : 'm'); }
  else if(context==g_sdl_gl_wctx){ if(is_main) main_worker_ok++; else nonmain_worker_ok++; ev(is_main? 'W' : 'w'); }
  return 1; }
int sdl3_gl_swap_window(void* window){ swap_calls++; last_swap_thread=pthread_self(); last_swap_window=window; ev('S'); return cfg_swap_ok; }
int sdl3_gl_set_swap_interval(int interval){ swap_interval_calls++; last_swap_interval=interval; ev('V'); return cfg_interval_ok; }
void* sdl3_gl_get_proc_address(const char* name){ (void)name; return cfg_proc_ret; }
int sdl3_gl_destroy_context(void* context){
  ctx_destroy_calls++; ev('C'); CRec* r=find_rec(context); if(r) r->h=NULL;
  if(tls_ctx==context) tls_ctx=NULL; return 1; }
void* sdl3_window_create(const char* title,int w,int h,int vulkan,int opengl,int hidden,int resizable){
  (void)w;(void)h;(void)resizable; window_create_calls++;
  if(cfg_window_fail) return NULL;
  int worker= title && strstr(title,"shader worker");
  if(worker && create_fail_worker_window) return NULL;
  if(worker) window_worker_created++;
  snprintf(last_window_title,sizeof last_window_title,"%s",title? title : "");
  window_last_vulkan=vulkan; window_last_opengl=opengl; window_last_hidden=hidden;
  last_created_window=(void*)(uintptr_t)(worker? 0x2222 : 0x1111); ev('W');
  return last_created_window; }
void sdl3_window_destroy(void* window){ window_destroy_calls++; ev('D'); if(tls_win==window){ tls_ctx=NULL; tls_win=NULL; } if(g_sdl_win==window) g_sdl_win=NULL; }
int sdl3_window_size(void* window,int* w,int* h){ (void)window; if(w)*w=1280; if(h)*h=720; return 1; }
unsigned sdl3_window_id(void* window){ return (unsigned)(uintptr_t)window; }
int sdl3_window_show(void* window){ (void)window; window_show_calls++; return 1; }
int sdl3_window_set_fullscreen(void* window,int on){ (void)window;(void)on; return 1; }
double sdl3_display_refresh(void* window){ (void)window; return 60.0; }
const char* sdl3_video_driver(void){ return "wayland"; }
const char* sdl3_display_name(void* window){ (void)window; return "Test Display"; }
void sdl_hdr_refresh(void){} int sdl_hdr_check(u64 now,int first){ (void)now;(void)first; return 0; }
/* production statics outside the sliced blocks */
static void sdl_load(void){ sdl_load_calls++; ev('l'); }
static void x11_window_init(void){ x11_init_calls++; ev('x'); }
static void idle_inhibit(unsigned long w){ (void)w; ev('i'); }
int snxvk_start(void){ ev('k'); return cfg_snxvk_start; }
void gpu_gl_start(void){ gpu_start_calls++; ev('g'); }
void fatal(const char* m){ (void)m; }

@CODE@

static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
static void reset_stub(void){
  attr_major=attr_minor=attr_profile=attr_share=0; attr_calls=0; gl_load_calls=0; gl_load_ok=1;
  window_create_calls=window_destroy_calls=window_show_calls=0; window_last_vulkan=window_last_opengl=window_last_hidden=0; window_worker_created=0;
  last_created_window=NULL; last_window_title[0]=0; create_fail_worker_window=0; cfg_window_fail=0;
  ctx_create_calls=ctx_destroy_calls=0; crec_n=0; memset(crec,0,sizeof crec);
  cfg_fail_attr_value=-1; cfg_fail_share_reset=0; cfg_fail_create_all=0; cfg_fail_create_major=cfg_fail_create_minor=-1; cfg_fail_worker_create=0;
  cfg_report_override_left=0; cfg_report_major=cfg_report_minor=cfg_report_profile=0;
  cfg_fail_nonmain_main=cfg_fail_nonmain_worker=cfg_fail_main_main=cfg_fail_main_worker=0;
  cfg_fail_release_nonmain=cfg_fail_release_all=0;
  make_calls=release_calls=swap_calls=swap_interval_calls=0; last_swap_interval=0;
  last_make_win=last_make_ctx=NULL; last_swap_thread=0; last_swap_window=NULL;
  nonmain_main_ok=nonmain_worker_ok=main_main_ok=main_worker_ok=0;
  cfg_swap_ok=1; cfg_interval_ok=1; cfg_proc_ret=NULL;
  cfg_video_init_ok=1; cfg_snxvk_start=0; sdl_video_quit_calls=x11_init_calls=gpu_start_calls=sdl_load_calls=0;
  tls_ctx=NULL; tls_win=NULL; reset_ev(); }
static void reset_state(void){
  g_use_sdl=0; g_sdl_win=NULL; g_sdl_rel=0; g_sdl_id=0; g_sdl_text=0; g_fullscreen=0; g_want_fs=1;
  g_sdl_gl_win2=g_sdl_gl_ctx=g_sdl_gl_wctx=NULL; g_sdl_gl_major=g_sdl_gl_minor=0;
  g_sdl_swap_iv=0; g_sdl_swap_iv_applied=-2; g_sdl_pres_req=g_sdl_pres_done=0;
  g_ww=1280; g_wh=720; g_title[0]=0; g_snxvk_want=0; g_opt_vsync=0; }
static void* swap_thread_fn(void* a){ (void)a; backend_gl_swap(); return NULL; }

int main(void){
  t_main=pthread_self(); reset_state(); reset_stub();

  /* sdl_window_open: version retry 4.6..4.3, validation rejects non-core, shared worker context, thread preflight */
  reset_state(); reset_stub();
  cfg_fail_create_major=4; cfg_fail_create_minor=6;
  cfg_report_override_left=1; cfg_report_major=4; cfg_report_minor=2; cfg_report_profile=SDL_GL_CONTEXT_PROFILE_COMPATIBILITY;
  strcpy(g_title,"Test");
  CHECK(sdl_window_open(0,1));
  CHECK(g_use_sdl==1 && g_sdl_win==(void*)0x1111 && g_sdl_gl_ctx && g_sdl_gl_wctx && g_sdl_gl_win2==(void*)0x2222);
  CHECK(g_sdl_gl_major==4 && g_sdl_gl_minor==4);
  CHECK(window_create_calls==2 && window_worker_created==1 && window_show_calls==1 && g_fullscreen==1);
  CHECK(window_last_opengl==1 && window_last_vulkan==0);
  CHECK(!strcmp(last_window_title,"Metroid Dread shader worker"));
  CHECK(ctx_create_calls==4 && ctx_destroy_calls==1);
  CHECK(attr_major==4 && attr_minor==4 && attr_profile==SDL_GL_CONTEXT_PROFILE_CORE && attr_share==0);
  CHECK(nonmain_main_ok>=1 && nonmain_worker_ok>=1);   /* preflight thread made both contexts current */
  CHECK(tls_ctx==NULL && g_sdl_pres_init==1);
  CHECK(clear_calls==1 && swap_calls==1 && last_swap_window==g_sdl_win);   /* one black picture, so that Wayland shows the window */

  /* backend_gl_create: GL thread adopts the main context; swap interval is applied later on the main thread */
  reset_ev(); g_opt_vsync=1;
  CHECK(backend_gl_create());
  CHECK(g_sdl_swap_iv==1 && swap_interval_calls==0);
  CHECK(last_make_win==g_sdl_win && last_make_ctx==g_sdl_gl_ctx && tls_ctx==g_sdl_gl_ctx);
  sdl3_gl_make_current(NULL,NULL);

  /* backend_gl_worker_current: the shared worker context/window */
  reset_ev();
  CHECK(backend_gl_worker_current());
  CHECK(last_make_win==g_sdl_gl_win2 && last_make_ctx==g_sdl_gl_wctx && main_worker_ok==1);
  { void* saved=g_sdl_gl_wctx; g_sdl_gl_wctx=NULL; int mc=make_calls;
    CHECK(!backend_gl_worker_current() && make_calls==mc); g_sdl_gl_wctx=saved; }
  sdl3_gl_make_current(NULL,NULL);

  /* a present: the GL thread applies the swap interval and swaps, its context stays current */
  reset_stub(); g_sdl_main_swap=0; g_sdl_swap_iv=1; g_sdl_swap_iv_applied=-2; reset_ev();
  { pthread_t t2; CHECK(pthread_create(&t2,NULL,swap_thread_fn,NULL)==0); pthread_join(t2,NULL); }
  CHECK(strcmp(evlog,"VS")==0 && swap_calls==1 && !pthread_equal(last_swap_thread,t_main) && last_swap_window==g_sdl_win);
  CHECK(last_swap_interval==1 && g_sdl_swap_iv_applied==1 && make_calls==0 && release_calls==0);

  /* SWR_SDL_MAIN_SWAP=1, present handoff: GL thread releases, main makes current, applies swap interval, swaps, releases; GL thread re-adopts */
  reset_stub(); g_sdl_main_swap=1; g_sdl_swap_iv=1; g_sdl_swap_iv_applied=-2; reset_ev();
  pthread_t th; CHECK(pthread_create(&th,NULL,swap_thread_fn,NULL)==0);
  backend_present_wait(500000000ll);
  pthread_join(th,NULL);
  CHECK(strcmp(evlog,"rMVSRm")==0);
  CHECK(swap_calls==1 && pthread_equal(last_swap_thread,t_main) && last_swap_window==g_sdl_win);
  CHECK(swap_interval_calls==1 && last_swap_interval==1 && g_sdl_swap_iv_applied==1);

  /* explicit pump path, with the interval already applied */
  reset_ev(); int sc0=swap_calls;
  CHECK(pthread_create(&th,NULL,swap_thread_fn,NULL)==0);
  for(;;){ pm_lock(&g_sdl_pres_m); int pending=g_sdl_pres_req>g_sdl_pres_done; pm_unlock(&g_sdl_pres_m); if(pending) break; plat_sleep_ns(100000); }
  backend_present_pump();
  pthread_join(th,NULL);
  CHECK(strcmp(evlog,"rMSRm")==0);
  CHECK(swap_calls==sc0+1 && pthread_equal(last_swap_thread,t_main));

  /* no pending present: pump does nothing, wait sleeps out its timeout */
  reset_ev(); sc0=swap_calls; backend_present_pump(); CHECK(swap_calls==sc0 && evn==0);
  { u64 t0=plat_ns(); backend_present_wait(10000000ll); u64 dt=plat_ns()-t0; CHECK(dt>=5000000ull); }
  CHECK(swap_calls==sc0);

  /* main thread cannot make the context current: present is skipped, the GL thread still wakes */
  reset_ev(); sc0=swap_calls; cfg_fail_main_main=1;
  CHECK(pthread_create(&th,NULL,swap_thread_fn,NULL)==0);
  backend_present_wait(500000000ll);
  pthread_join(th,NULL);
  CHECK(swap_calls==sc0 && strcmp(evlog,"rm")==0);
  cfg_fail_main_main=0;

  /* GL thread cannot release its context: the present is skipped, not swapped from the GL thread */
  reset_ev(); sc0=swap_calls; cfg_fail_release_nonmain=1;
  CHECK(pthread_create(&th,NULL,swap_thread_fn,NULL)==0);
  pthread_join(th,NULL);
  CHECK(swap_calls==sc0 && evn==0);
  cfg_fail_release_nonmain=0;

  /* vsync target is only recorded on the GL thread, never applied there */
  reset_ev(); swap_interval_calls=0; g_use_sdl=1; g_sdl_swap_iv=0; g_sdl_swap_iv_applied=0;
  backend_gl_vsync(1);
  CHECK(g_sdl_swap_iv==1 && swap_interval_calls==0);

  /* setup failure paths clean up in order and fall back to X11/GLX */
  reset_state(); reset_stub(); cfg_fail_attr_value=SDL_GL_DEPTH_SIZE; strcpy(g_title,"Test");
  CHECK(!sdl_window_open(0,1));
  CHECK(window_create_calls==0 && g_use_sdl==0 && g_sdl_win==NULL && g_sdl_gl_ctx==NULL);

  reset_state(); reset_stub(); cfg_fail_create_all=1; strcpy(g_title,"Test");
  CHECK(!sdl_window_open(0,1));
  CHECK(ctx_create_calls==4 && attr_major==4 && attr_minor==3);
  CHECK(window_create_calls==1 && window_destroy_calls==1 && g_use_sdl==0 && g_sdl_win==NULL);
  CHECK(strcmp(evlog,"LWD")==0);

  reset_state(); reset_stub(); create_fail_worker_window=1; strcpy(g_title,"Test");
  CHECK(!sdl_window_open(0,1));
  CHECK(window_create_calls==2 && window_destroy_calls==1 && ctx_create_calls==1 && ctx_destroy_calls==1);
  CHECK(g_use_sdl==0 && g_sdl_win==NULL && g_sdl_gl_ctx==NULL && g_sdl_gl_win2==NULL);
  CHECK(ev_pos('C')>=0 && ev_pos('C')<ev_pos('D'));

  reset_state(); reset_stub(); cfg_fail_worker_create=1; strcpy(g_title,"Test");
  CHECK(!sdl_window_open(0,1));
  CHECK(window_create_calls==2 && window_destroy_calls==2 && ctx_destroy_calls==1);
  CHECK(g_use_sdl==0 && g_sdl_win==NULL && g_sdl_gl_ctx==NULL && g_sdl_gl_win2==NULL && g_sdl_gl_wctx==NULL);
  CHECK(ev_pos('C')>=0 && ev_pos('C')<ev_pos('D'));

  reset_state(); reset_stub(); cfg_fail_share_reset=1; strcpy(g_title,"Test");
  CHECK(!sdl_window_open(0,1));
  CHECK(window_destroy_calls==2 && ctx_destroy_calls==2 && g_use_sdl==0 && g_sdl_win==NULL);
  { int fc=ev_pos('C'), fd=ev_pos('D'); CHECK(fc>=0 && fd>=0 && fc<fd); }

  reset_state(); reset_stub(); cfg_fail_nonmain_main=1; strcpy(g_title,"Test");
  CHECK(!sdl_window_open(0,1));
  CHECK(window_destroy_calls==2 && ctx_destroy_calls==2 && g_use_sdl==0 && g_sdl_win==NULL);

  reset_state(); reset_stub(); cfg_fail_nonmain_worker=1; strcpy(g_title,"Test");
  CHECK(!sdl_window_open(0,1));
  CHECK(nonmain_main_ok==1 && window_destroy_calls==2 && ctx_destroy_calls==2 && g_use_sdl==0 && g_sdl_win==NULL);

  /* Vulkan window path does not touch OpenGL */
  reset_state(); reset_stub(); strcpy(g_title,"Test");
  CHECK(sdl_window_open(1,0));
  CHECK(g_use_sdl==1 && g_sdl_win!=NULL && g_sdl_gl_ctx==NULL);
  CHECK(window_create_calls==1 && window_last_vulkan==1 && window_last_opengl==0 && window_show_calls==1);
  CHECK(gl_load_calls==0 && make_calls==0);
  sdl_window_close(); CHECK(g_use_sdl==0 && g_sdl_win==NULL && window_destroy_calls==1);

  /* video_init fallback ordering */
  reset_state(); reset_stub(); cfg_video_init_ok=0; unsetenv("SWR_NO_SDL_WINDOW");
  video_init("Test");
  CHECK(strcmp(evlog,"vxlg")==0 && x11_init_calls==1 && gpu_start_calls==1 && sdl_video_quit_calls==0 && g_use_sdl==0);

  reset_state(); reset_stub(); cfg_fail_create_all=1;
  video_init("Test");
  CHECK(ev_pos('v')==0 && ev_pos('a')==1 && ev_pos('W')>1 && ev_pos('D')>ev_pos('W'));
  CHECK(ev_pos('D')<ev_pos('q') && ev_pos('q')<ev_pos('x') && ev_pos('x')<ev_pos('l') && ev_pos('l')<ev_pos('g'));
  CHECK(sdl_video_quit_calls==1 && x11_init_calls==1 && gpu_start_calls==1 && sdl_load_calls==1);
  CHECK(window_create_calls==1 && window_destroy_calls==1 && window_show_calls==0 && g_use_sdl==0 && g_sdl_win==NULL);

  reset_state(); reset_stub(); setenv("SWR_NO_SDL_WINDOW","1",1);
  video_init("Test");
  unsetenv("SWR_NO_SDL_WINDOW");
  CHECK(strcmp(evlog,"xlg")==0 && x11_init_calls==1 && gpu_start_calls==1 && sdl_video_quit_calls==0);

  reset_state(); reset_stub(); g_snxvk_want=1; cfg_snxvk_start=1;
  video_init("Test");
  CHECK(ev_pos('v')>=0 && ev_pos('k')>ev_pos('a') && gpu_start_calls==0 && x11_init_calls==0 && sdl_video_quit_calls==0);
  CHECK(g_use_sdl==1 && g_sdl_win!=NULL && g_sdl_gl_ctx==NULL && gl_load_calls==0 && window_create_calls==1 && window_last_vulkan==1);

  reset_state(); reset_stub(); g_snxvk_want=1; cfg_snxvk_start=0;
  video_init("Test");
  CHECK(x11_init_calls==0 && gpu_start_calls==1 && sdl_load_calls==2);
  CHECK(window_create_calls==3 && window_destroy_calls==1 && g_use_sdl==1 && g_sdl_win!=NULL && g_sdl_gl_ctx!=NULL && g_sdl_gl_win2!=NULL);
  CHECK(ev_pos('k')>=0 && ev_pos('D')>ev_pos('k') && ev_pos('L')>ev_pos('D'));

  reset_state(); reset_stub(); g_snxvk_want=1; cfg_video_init_ok=0; cfg_snxvk_start=1;
  video_init("Test");
  CHECK(strcmp(evlog,"vxlk")==0 && x11_init_calls==1 && gpu_start_calls==0 && sdl_video_quit_calls==0);

  if(!fails) puts("Linux backend SDL OpenGL lifecycle: PASS");
  return fails? 1 : 0; }
"""

def run_harness(code, body, name, libs=()):
    with tempfile.TemporaryDirectory() as td:
        c = Path(td) / 't.c'
        exe = Path(td) / 't.exe'
        c.write_text(code.replace('@CODE@', body), encoding='utf-8')
        subprocess.run([a.cc, '-std=gnu11', '-O1', '-w', '-I', str(ROOT / 'runtime/sdl3/include'),
                        str(c), '-o', str(exe), '-lm', *libs, '-pthread'], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print((r.stdout + r.stderr).strip())
        if r.returncode:
            raise SystemExit(r.returncode)


run_harness(key_harness, key_code, 'keys')
run_harness(ev_harness, ev_code, 'events')
run_harness(hdr_harness, hdr_code, 'hdr')
run_harness(gl_harness, gl_code, 'gl', ['-lGL', '-lX11'])
