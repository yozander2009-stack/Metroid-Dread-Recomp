# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Keys and mouse buttons on Windows: the production code (backend_win32.c, its window procedure and video_poll) gets the
messages Windows would send, without a window. Checked: a key, mouse button or Tab let go while the menu is open, while a
plugin's text field has the keyboard or while another window has the focus isn't held afterwards; a movement key tapped for
less than a frame moves for one at caps up to 60 and one held isn't kept longer; the player 1 pad choice, which stays with
its controller over a dropout (sdl3.c sdl3_player1). No game files.
Windows only (the Linux backend: test_linux_pads.py).
Run: python -B work-profiler/test_window_input.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--src', type=Path, default=ROOT / 'runtime')   # another version of backend_win32.c
a = ap.parse_args()
if os.name != 'nt':
    print('Windows only'); raise SystemExit(0)
sd = (a.src / 'sdl3.c').read_text(encoding='utf-8')
i = sd.find("/* ---------------------------------------------------------------- player 1's controller")   # sdl3_player1, shared by both systems
player1 = '' if i < 0 else sd[i:sd.index('/* ---------------------------------------------------------------- test: virtual', i)]
harness = r'''
#include "rt.h"
#include <math.h>
/* the player's desktop stays as it is */
static HWND t_cap; static BOOL t_clip(const RECT* r){ (void)r; return TRUE; }
#define ClipCursor(r) t_clip(r)
#define SetCapture(h) (t_cap=(h))
#define GetCapture() t_cap
#define ReleaseCapture() (t_cap=NULL, TRUE)
#define PostMessageA(...) TRUE
#define GetForegroundWindow() g_hwnd   /* the test's window counts as the one in front */
/* raw mouse input: what WM_INPUT's handle would give */
static RAWINPUT t_ri; static UINT t_raw(HRAWINPUT h, UINT c, void* o, UINT* n, UINT hs){ (void)h;(void)c;(void)hs; memcpy(o,&t_ri,sizeof t_ri); *n=sizeof t_ri; return sizeof t_ri; }
#define GetRawInputData(h,c,o,n,s) t_raw(h,c,o,n,s)
#include "backend_win32.c"
int g_verbose, g_amd_test, g_frames, g_opt_ctrl_api=1, g_opt_ctrl_index, g_opt_deadzone=7000, g_opt_deadzone_r=-1, g_opt_fps=1, g_opt_freeze_key=19, g_opt_hdr, g_opt_hdr_paper, g_opt_hdr_peak, g_opt_mouse_aim, g_opt_mouse_sens=100, g_opt_mouse_toggle, g_opt_photo_key, g_opt_photo_mode, g_opt_remap_in_menus, g_opt_vsync, g_snxvk_want;
char g_opt_kb_map[256], g_opt_mouse_buttons[256]="y,l,b,zl,zr", g_opt_pad_map[128]; const char* g_amd_test_renderer; void (*g_backend_status)(const char*); void* g_code_mod; __thread FILE* g_log_redirect; PadState g_pad;
volatile int g_ff_key_held, g_ff_presses, g_pad_menu_now, g_rumble_mute, g_shot8_req, g_quit; volatile u64 g_cheat_keys;
static u64 g_now=1000000000ull; u64 plat_ns(void){ return g_now; } void logf_(int l, const char* f, ...){ (void)l;(void)f; } void log_flush(void){} void fatal(const char* f, ...){ (void)f; abort(); }
int backend_hdr_display(int* a, int* b, int* c){ *a=*b=*c=0; return 0; } int fe_run(void* h){ (void)h; return 0; } int fe_should_show(int c, char** v, const char* a, const char* b){ (void)c;(void)v;(void)a;(void)b; return 0; } int fe_used_flip(void){ return 0; } int fe_wndproc(void* h, unsigned m, unsigned long long w, long long l, long long* r){ (void)h;(void)m;(void)w;(void)l;(void)r; return 0; }
void save_backup_finish(void){} void gpu_gl_dump_rts(void){} void gpu_gl_hdr_resolve(unsigned a, unsigned b, int w, int h, float p){ (void)a;(void)b;(void)w;(void)h;(void)p; } void gpu_gl_present_cpu(const u32* p, int w, int h, int s){ (void)p;(void)w;(void)h;(void)s; } void gpu_gl_rec_finish(void){} u64 gpu_gl_screenshot(const char* p){ (void)p; return 0; } void gpu_gl_start(void){} void kernel_dump_threads(void){}
void gyro_apply(u64* b, i32* x, i32* y, int m){ (void)b;(void)x;(void)y;(void)m; } void gyro_pad_closed(void* g){ (void)g; } void gyro_pad_read(SdlPad* g){ (void)g; }  void rumble_ren_pads(SdlPad* const* g, int n, int one){ (void)g;(void)n;(void)one; } int rumble_ren_covers(SdlPad* g){ (void)g; return 0; } int rumble_ren_xbox(void){ return 0; } int hd_rumble_open(void* (*f)(const char*)){ (void)f; return 0; } void hid_rumble_get(float* a, float* b){ *a=*b=0; }
const char* path_cwd(int k){ (void)k; return ""; } int g_crash_restart_wanted; int crash_offer(const char** t){ (void)t; return 0; } int crash_quiet(void){ return 1; } int crash_test_answer(void){ return 0; } int plat_module_of(const void* p, char* m, int n, u64* o){ (void)p;(void)m;(void)n;(void)o; return 0; } int path_mkdir(int k, const char* d){ (void)k;(void)d; return 0; } int photo_active(void){ return 0; } void swr_kb_space_rule(u64* n){ (void)n; } u64 swr_kb_space(u64 k){ return k; }  int photo_input(u64 b, int x, int y, int p, int q){ (void)b;(void)x;(void)y;(void)p;(void)q; return 0; } void photo_toggle(const char* s){ (void)s; } void* plat_dl_sym(void* m, const char* n){ (void)m;(void)n; return NULL; } int plugins_input(PadState* p){ (void)p; return 0; } void prompts_input_seen(int k){ (void)k; } void save_hints(void){} void settings_queue(const char* k, const char* v){ (void)k;(void)v; } u64 skip_hold_filter(u64 b){ return b; } void snxvk_exit(void){} void snxvk_ini(const char* v){ (void)v; } int snxvk_start(void){ return 0; } void swr_freeze_toggle(const char* s){ (void)s; } static int t_menu; int swr_game_menu(void){ return t_menu; } int g_stick_full; int swr_test_frames(void){ return g_frames; } static int t_here; int swr_autofreeze_poll(int f, int p, int d, int h){ (void)f; t_here=p;(void)d;(void)h; return 0; } u64 swr_menu_buttons(u64 b){ return b; } void swr_pad_menu_map(const int* a, int* b){ memcpy(b,a,16*sizeof *b); }
float stick_dz_out(float m, float dz){ return m>dz? m : 0; }   /* svc_hid.c; test_stick_zones.py */
/* SDL3: up to three pads, pad n holds the button n; t_ord = SDL's list */
struct SdlPad { int n; unsigned id, model; const char* ser; int on; }; static SdlPad t_pad[4]; static int t_npad, t_ord[3]; static unsigned t_next=1;
static void plug(int i, unsigned model, const char* ser){ t_pad[i]=(SdlPad){i,t_next++,model,ser,1}; t_ord[t_npad++]=i; }
static void unplug(int i){ t_pad[i].on=0; int k=0; while(t_ord[k]!=i) k++; for(t_npad--;k<t_npad;k++) t_ord[k]=t_ord[k+1]; }
static unsigned short s_GetGamepadVendor(void* g){ return (unsigned short)(((SdlPad*)g)->model>>16); } static unsigned short s_GetGamepadProduct(void* g){ return (unsigned short)((SdlPad*)g)->model; }
static const char* t_serial(void* g){ return ((SdlPad*)g)->ser; } void pm_lock(PMutex* m){ (void)m; } void pm_unlock(PMutex* m){ (void)m; }
int sdl3_axis(SdlPad* g, int k){ (void)g;(void)k; return 0; } int sdl3_button(SdlPad* g, int k){ return k==g->n; } void sdl3_close(SdlPad* g){ (void)g; } int sdl3_connected(SdlPad* g){ return g->on; } int sdl3_family(int t){ return t; } unsigned sdl3_id(SdlPad* g){ return g->id; } const char* sdl3_name(SdlPad* g){ (void)g; return "pad"; } SdlPad* sdl3_open(unsigned i){ for(int k=0;k<4;k++) if(t_pad[k].on && t_pad[k].id==i) return t_pad+k; return NULL; }
int sdl3_pad_ids(unsigned* o, int n){ int k=0; for(;k<t_npad && k<n;k++) o[k]=t_pad[t_ord[k]].id; return k; } unsigned long long sdl3_paddle_positions(unsigned p){ (void)p; return 0; } unsigned sdl3_paddles(SdlPad* g){ (void)g; return 0; } unsigned sdl3_paddles_present(SdlPad* g){ (void)g; return 0; } int sdl3_pads_init(void){ return 1; } void sdl3_pads_quit(void){} void sdl3_pump(void){} static int t_rumbled; int sdl3_rumble(SdlPad* g, unsigned short a, unsigned short b, unsigned ms){ (void)a;(void)b;(void)ms; t_rumbled|=1<<g->n; return 1; } int sdl3_via_steam(SdlPad* g){ (void)g; return 0; } void rumble_pad(SdlPad* g, unsigned short a, unsigned short b){ sdl3_rumble(g,a,b,250); } void* sdl3_sym(const char* n){ return strstr(n,"Serial")? (void*)t_serial : NULL; } int sdl3_type(SdlPad* g){ return g->n+1; } int sdl3_type_id(unsigned i){ return (int)i; } void sdl3_update(void){} void sdl3_vpad_test(void){}
@PLAYER1@
/* the menu (ov.cpp): open it takes keys and the two mouse buttons, a plugin's text field too */
static int m_open, m_field; int ov_is_open(void){ return m_open; } void ov_escape(void){} unsigned long long ov_hold_filter(unsigned long long b){ return b; } int ov_pad(unsigned long long p, int x, int y){ (void)p;(void)x;(void)y; return m_open; } void ov_pad_rs(int y){ (void)y; } int ov_wants_cursor(void){ return 0; }
int ov_wndproc(void* h, unsigned m, unsigned long long w, long long l){ (void)h;(void)w;(void)l; return (m_open || m_field) && (m==WM_KEYDOWN || m==WM_KEYUP || m==WM_SYSKEYDOWN || m==WM_SYSKEYUP || m==WM_LBUTTONDOWN || m==WM_LBUTTONUP || m==WM_RBUTTONDOWN || m==WM_RBUTTONUP); }
static int fails, n; static void ms(double t){ g_now+=(u64)(t*1e6); }
#define CHECK(c,...) do{ n++; if(!(c)){ fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } }while(0)
static void msg(UINT m, WPARAM w, LPARAM l){ wndproc((HWND)1,m,w,l); }
static void key(int k, int down){ msg(down? WM_KEYDOWN : WM_KEYUP,(WPARAM)k,0); }
static void idle(void){ for(int i=0;i<20;i++){ ms(4); video_poll(); } }
#define REST(what) do{ idle(); CHECK(!g_pad.buttons && !g_pad.lx && !g_pad.ly && !g_ff_key_held,"%s: still held: buttons %llx, stick %d,%d, Tab %d",what,(unsigned long long)g_pad.buttons,g_pad.lx,g_pad.ly,g_ff_key_held); }while(0)
/* everything down: W, A of the pad (X), Tab and both mouse buttons (y and l) */
static void hold(void){ key('W',1); key('X',1); key(VK_TAB,1); msg(WM_LBUTTONDOWN,0,0); msg(WM_RBUTTONDOWN,0,0); ms(4); video_poll();
  CHECK((g_pad.buttons&0x49)==0x49 && g_ff_key_held,"held: %llx, Tab %d",(unsigned long long)g_pad.buttons,g_ff_key_held); }
static void let_go(void){ key('W',0); key('X',0); key(VK_TAB,0); msg(WM_LBUTTONUP,0,0); msg(WM_RBUTTONUP,0,0); }
/* how long a movement key held for `held` ms moves the stick, polled every 4 ms */
static double tap(int k, double held){ REST("before a tap"); key(k,1); u64 t0=g_now, up=t0+(u64)(held*1e6), a=0, b=0; int down=1;
  for(int i=0;i<60;i++){ u64 next=t0+(u64)((i+0.5)*4e6); if(down && up<=next){ g_now=up; key(k,0); down=0; } g_now=next; video_poll(); if(g_pad.lx||g_pad.ly||g_pad.rx||g_pad.ry){ if(!a) a=g_now; b=g_now; } }
  return a? (double)(b-a)/1e6 : -1; }
static DWORD WINAPI t_xget(DWORD i, XST* s){ memset(s,0,sizeof *s); return i? 1167 : 0; }   /* an idle XInput pad in slot 0 */
static const u64 bit[3]={2,1,8};
static void look(void){ ms(1500); idle(); }
static void who(const char* what, int w, int h){ u64 want=0; for(int i=0;i<3;i++) if(w>>i&1) want|=bit[i];
  CHECK(g_pad.buttons==want && t_here==h,"%s: buttons %llx, not %llx; player 1 has a pad: %d, not %d",what,(unsigned long long)g_pad.buttons,(unsigned long long)want,t_here,h); }
static void none(void){ while(t_npad) unplug(t_ord[0]); g_opt_ctrl_index=0; look(); }
/* the chosen pad drops out and comes back at the end of the list, under a new id */
static void reconnects(void){ enum { DS4=0x054C09CC, XB=0x045E0B13, PRO=0x057E2009 };
  none(); plug(0,DS4,NULL); plug(1,XB,NULL); plug(2,PRO,NULL); look(); g_opt_ctrl_index=1; idle(); who("first of three",1,1);
  unplug(0); look(); who("it is gone: every pad",6,0); g_opt_ctrl_api=0; xget=t_xget; look(); who("gone, an XInput pad there",6,0); xget=NULL; g_opt_ctrl_api=1; plug(0,DS4,NULL); look(); who("it is back",1,1);
  g_opt_ctrl_index=2; idle(); who("a new choice: the second now",4,1); g_opt_ctrl_index=0; idle(); who("every pad",7,1);
  none(); plug(0,DS4,NULL); plug(1,XB,NULL); plug(2,PRO,NULL); look(); unplug(0); look(); g_opt_ctrl_index=1; idle(); who("the first left: the others keep their order",2,1);
  none(); plug(0,DS4,NULL); plug(1,XB,NULL); plug(2,PRO,NULL); look(); g_opt_ctrl_index=2; idle(); unplug(1); look(); who("the second of three gone",5,0); plug(1,XB,NULL); look(); who("the second back",2,1);
  unplug(1); plug(3,XB,NULL); t_pad[3].n=1; look(); who("gone and back between two looks",2,1);
  none(); plug(0,PRO,NULL); plug(1,PRO,NULL); look(); g_opt_ctrl_index=1; idle(); unplug(0); look(); who("equal pads, the first gone",2,0); plug(0,PRO,NULL); look(); who("equal pads, it is back",1,1);
  none(); plug(0,PRO,"a"); plug(1,PRO,"b"); look(); g_opt_ctrl_index=1; idle(); unplug(0); unplug(1); look(); who("both gone",0,0); plug(1,PRO,"b"); look(); who("the other one back first",2,0); plug(0,PRO,"a"); look(); who("known by its serial",1,1);
  none(); plug(0,XB,NULL); look(); g_opt_ctrl_index=2; idle(); who("one pad, the second chosen",1,1); none(); }
/* free aim (#176): the mouse's own movement, or the cursor's where a mouse gives places on the screen or nothing at all */
static void raw(int abs_, int dx, int dy){ memset(&t_ri,0,sizeof t_ri); t_ri.header.dwType=RIM_TYPEMOUSE; t_ri.data.mouse.usFlags= abs_? MOUSE_MOVE_ABSOLUTE : 0; t_ri.data.mouse.lLastX=dx; t_ri.data.mouse.lLastY=dy; msg(WM_INPUT,0,0); }
static int cx=600, cy=400; static void cur(int dx, int dy){ cx+=dx; cy+=dy; msg(WM_MOUSEMOVE,0,MAKELPARAM(cx,cy)); }
static void aim_from(const char* what, int up){ ms(4); video_poll(); CHECK(up? g_pad.ly>30000 && abs(g_pad.lx)<3000 : !g_pad.lx && !g_pad.ly,"%s: stick %d,%d",what,g_pad.lx,g_pad.ly); }
static void rmb(int down){ msg(down? WM_RBUTTONDOWN : WM_RBUTTONUP,0,0); ms(4); video_poll(); if(!down) idle(); }
static void mouse_aim(void){
  cur(0,0); rmb(1); aim_from("aiming, not moved",0); for(int i=0;i<15;i++){ raw(0,0,-10); cur(0,-10); } aim_from("raw movement",1); rmb(0);
  rmb(1); raw(0,0,-20); cur(0,-200); aim_from("the cursor's movement is not added to raw movement",0); rmb(0);
  rmb(1); for(int i=0;i<15;i++){ raw(1,30000,30000-i*10); cur(0,-10); } aim_from("a mouse that gives places on the screen",1); rmb(0);
  rmb(1); for(int i=0;i<15;i++){ raw(0,0,-10); cur(0,-10); } aim_from("raw movement again",1); rmb(0);
  rmb(1); for(int i=0;i<30;i++) cur(0,-10); aim_from("no raw input at all",1); rmb(0);
  cur(300,0); video_poll(); rmb(1); aim_from("movement before the button is held",0); rmb(0);
  m_open=1; cur(0,-300); video_poll(); m_open=0; rmb(1); aim_from("movement in the menu",0); rmb(0); raw(0,1,0); }
/* the movement keys next to mouse aim (#179; every case: test_movement_keys.py), and who pushes the sticks (svc_hid.c g_stick_full) */
static void sk(const char* what, int y, int full){ ms(4); video_poll(); CHECK(g_pad.ly==y*32767 && !g_pad.lx && g_stick_full==full,"%s: stick %d,%d, full %d",what,g_pad.lx,g_pad.ly,g_stick_full); }
static void move_keys(void){ idle();
  sk("nothing",0,0); key('S',1); sk("S",-1,1); key('I',1); sk("S and I",-1,3); key('I',0); key('S',0); idle(); sk("let go",0,0);
  msg(WM_RBUTTONDOWN,0,0); raw(0,0,-100); sk("the mouse aims",1,1); key('S',1); sk("S while it aims",-1,1); t_menu=1; sk("S in a menu, the button held",-1,1); t_menu=0; key('S',0); msg(WM_RBUTTONUP,0,0); idle();
  g_opt_mouse_toggle=1; msg(WM_RBUTTONDOWN,0,0); msg(WM_RBUTTONUP,0,0); idle(); CHECK(g_pad.buttons&64,"aim switched on"); t_menu=1; key('S',1); sk("S in a menu, aim switched on",-1,1); t_menu=0; sk("and after it",-1,1); CHECK(!(g_pad.buttons&64),"the menu ended the aim"); key('S',0); g_opt_mouse_toggle=0; idle(); }
int main(void){
  g_opt_mouse_aim=1; video_poll(); mouse_aim(); move_keys();
  hold(); let_go(); REST("let go");
  hold(); m_open=1; backend_release_keys(); video_poll(); let_go(); video_poll(); m_open=0; REST("let go in the menu");
  hold(); m_open=1; backend_release_keys(); video_poll(); m_open=0; idle(); let_go(); REST("let go after the menu");
  hold(); m_field=1; let_go(); m_field=0; REST("let go in a text field");
  hold(); msg(WM_KILLFOCUS,0,0); REST("another window");
  key('W',1); key(VK_TAB,1); m_open=1; let_go(); m_open=0; REST("the menu opened, not yet told");
  /* movement keys shorter than a frame: seen by a 60 FPS game at any moment (at least 16.7 ms), a held one ends with its release */
  for(int f=0;f<3;f++){ g_opt_fps=(int[]){1,60,30}[f]; for(double h=0.5;h<16;h+=1.5){ double t=tap("WASDIJKL"[(int)h%8],h); CHECK(t>=16.7 && t<=29,"cap %d: a %.1f ms tap moves for %.1f ms",g_opt_fps,h,t); }
    double t=tap('D',60); CHECK(t>50 && t<=60.1,"cap %d: a 60 ms press moves for %.1f ms",g_opt_fps,t); }
  g_opt_fps=240; { double t=tap('D',10); CHECK(t>0 && t<=12,"cap 240: a 10 ms tap moves for %.1f ms",t); }
  g_opt_fps=1; key('D',1); key('D',1); for(int i=0;i<10;i++){ ms(4); msg(WM_KEYDOWN,'D',1<<30); video_poll(); } CHECK(g_pad.lx==32767,"D held"); key('D',0); ms(1); video_poll(); CHECK(!g_pad.lx,"D let go while it repeats: still %d",g_pad.lx);
  /* the pad of player 1: SDL's pad n holds SDL button n-1 (b, a, y here as Switch bits 1, 0, 3) */
  sdl_ok=1; for(int np=0;np<=3;np++) for(g_opt_ctrl_index=0,np? plug(np-1,np,NULL) : (void)0,g_opt_ctrl_index=0;g_opt_ctrl_index<=4;g_opt_ctrl_index++){ ms(1500); idle(); u64 all=0; for(int i=0;i<t_npad;i++) all|=bit[i];
    u64 want= g_opt_ctrl_index>0 && g_opt_ctrl_index<=t_npad? bit[g_opt_ctrl_index-1] : all; CHECK(g_pad.buttons==want,"%d pads, player 1 = %d: %llx, not %llx",t_npad,g_opt_ctrl_index,(unsigned long long)g_pad.buttons,(unsigned long long)want); }
  reconnects();
  if(fails) return 1; printf("Window input: %d checks PASS (nothing stays held, short taps move, mouse aim with and without raw input, movement keys next to it, the player 1 pad)\n",n); return 0; }
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'w.c'; exe = Path(tmp) / 'w.exe'; c.write_text(harness.replace('@PLAYER1@', player1), encoding='utf-8')
    env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    for k in [k for k in env if k.startswith('SWR_')]: del env[k]
    subprocess.run([a.cc, '-O1', '-w', '-fno-strict-aliasing', '-I', str(a.src), '-I', str(ROOT / 'runtime'), str(c), '-o', str(exe), '-lopengl32', '-lgdi32', '-luser32', '-lwinmm', '-static'], check=True, env=env)
    raise SystemExit(subprocess.run([str(exe)], env=env).returncode)
