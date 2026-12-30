# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Linux backend: backend_linux.c is the Linux entry point, with layout-aware SDL key mapping, SDL window events,
Linux HDR display properties.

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
start = src.index('static int sdl_vk(SDL_Scancode sc, SDL_Keycode key)')
end = src.index('void backend_request_quit(void)', start)
key_code = src[start:end]
key_harness = r'''
#include <SDL3/SDL.h>
#include <stdio.h>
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

ev_code = (func_slice('static int sdl_vk(SDL_Scancode sc, SDL_Keycode key)', 'void backend_request_quit(void)')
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
  /* HDR state change refreshes the cached display and asks for a new swapchain */
  reset();
  { SDL_Event e; memset(&e,0,sizeof e); e.type=SDL_EVENT_WINDOW_HDR_STATE_CHANGED; e.window.windowID=42; push(&e); }
  sdl_poll_events(); CHECK(hdr_refreshes==1); CHECK(g_sdl_gen==2);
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
h_start = src.index('void sdl_hdr_refresh(void){')
h_end = src.index('void* backend_gl_proc(', h_start)
hdr_code = src[h_start:h_end]
hdr_harness = r'''
#include <stdio.h>
#include <math.h>
static int g_use_sdl=1; static void* g_sdl_win=(void*)1;
static int g_hdr_known, g_hdr_on, g_hdr_peak, g_hdr_sdr;
static int stub_ok=1, stub_on=0; static float stub_sw=1.0f, stub_hd=1.0f;
static int sdl3_window_hdr(void* w,int* on,float* sw,float* hd){
  (void)w; if(!stub_ok) return 0; if(on)*on=stub_on; if(sw)*sw=stub_sw; if(hd)*hd=stub_hd; return 1; }
@CODE@
static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
int main(void){
  int on,peak,sdr;
  stub_ok=1; stub_on=1; stub_sw=1.25f; stub_hd=8.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(on==1); CHECK(peak==800); CHECK(sdr==100);
  stub_sw=1.25f; stub_hd=100.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(peak==4000); CHECK(sdr==100);
  stub_sw=0.5f; stub_hd=1.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(sdr==40); CHECK(peak==0);   /* below 200 nits is not a peak */
  stub_sw=100.0f; stub_hd=8.0f; sdl_hdr_refresh();   /* invalid SDR white: neither value is taken */
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(on==1); CHECK(sdr==0); CHECK(peak==0);
  stub_ok=0; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==0); CHECK(on==0 && peak==0 && sdr==0);
  stub_ok=1; stub_on=0; stub_sw=1.0f; stub_hd=1.0f; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==1); CHECK(on==0); CHECK(sdr==80); CHECK(peak==0);
  g_use_sdl=0; sdl_hdr_refresh();
  CHECK(backend_hdr_display(&on,&peak,&sdr)==0);
  if(!fails) puts("Linux backend HDR properties: PASS");
  return fails? 1 : 0; }
'''


def run_harness(code, body, name):
    with tempfile.TemporaryDirectory() as td:
        c = Path(td) / 't.c'
        exe = Path(td) / 't.exe'
        c.write_text(code.replace('@CODE@', body), encoding='utf-8')
        subprocess.run([a.cc, '-std=gnu11', '-O1', '-w', '-I', str(ROOT / 'runtime/sdl3/include'),
                        str(c), '-o', str(exe), '-lm'], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        print((r.stdout + r.stderr).strip())
        if r.returncode:
            raise SystemExit(r.returncode)


run_harness(key_harness, key_code, 'keys')
run_harness(ev_harness, ev_code, 'events')
run_harness(hdr_harness, hdr_code, 'hdr')
