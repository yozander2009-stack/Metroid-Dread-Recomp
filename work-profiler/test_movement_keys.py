# Copyright 2027 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The keyboard's movement keys against the settings that share the left stick with them (#179), in the production code of
both backends (backend_win32.c and backend_linux.c mouse_apply) and svc_hid.c. Checked: stick sensitivity and the
snap-back filter leave keys alone and still work for a real stick; mouse aim, held or switched on, does nothing to the
keys in the game's menus and until the mouse has moved; a key pressed while the mouse aims takes over, the mouse takes it
back; a toggled aim ends in a menu and when its setting goes off. No game files, window or controller needed.
Run: python -B work-profiler/test_movement_keys.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--src', type=Path, default=ROOT / 'runtime')   # another version of the sources
a = ap.parse_args()
read = lambda f: (a.src / f).read_text(encoding='latin-1').replace('\r\n', '\n')
def cut(s, start, end):
    i = s.index(start); return s[i:s.index(end, i)]
hid = read('svc_hid.c')
start = '/* Dread wants almost full tilt'   # the stick curves (#180)
post = cut(hid, start if start in hid else 'int g_opt_stick_sens=100', '/* [Input] dpad_movement')
if 'sticks_post' not in post: post += 'int g_stick_full; static void sticks_post(i32* a, i32* b, i32* c, i32* d){ stick_post(a,b,1); stick_post(c,d,0); }\n'   # before #179
COMMON = r'''
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int i32; typedef unsigned u32; typedef unsigned char u8; typedef unsigned long long u64; typedef int LONG;
#define LOG(...) ((void)0)
static u64 g_now=1000000000ull; u64 plat_ns(void){ return g_now; }
int g_opt_mouse_aim=1, g_opt_mouse_sens=100, g_opt_mouse_toggle, g_frames; static int t_menu; int swr_game_menu(void){ return t_menu; }
static int g_mb_bit[5]={3,6,1,8,9}; static void mouse_map(void){} static int kb_mouse_mask(void){ return 0; } int mouse_aim_button(void){ return 2; }   /* the right button aims (L, bit 6) */
static int t_free;   /* the pointer was let out of the window */
'''
WIN = r'''static volatile LONG g_mdx, g_mdy, g_mbtn, g_mtap, g_aim_on; static LONG InterlockedExchange(volatile LONG* p, LONG v){ LONG o=*p; *p=v; return o; }
#define ClipCursor(r) (t_free=1)
'''
LIN = r'''static double g_mdx, g_mdy; static int g_mbtn, g_mtap, g_aim_on, g_use_sdl=1; static void* dpy; static void sdl_capture(int on){ if(!on) t_free=1; }
#define CurrentTime 0
#define XUngrabPointer(d,t) (t_free=1)
'''
MAIN = r'''
static int fails, n;
#define CHECK(c,...) do{ n++; if(!(c)){ fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } }while(0)
static i32 lx, ly; static u64 b;
static void poll(int x, int y, int mx, int my){ g_now+=30000000; lx=x*32767; ly=y*32767; b=0; g_mdx=mx; g_mdy=my; mouse_apply(&b,&lx,&ly); }
#define IS(x,y,l,what) CHECK(lx==(x)*32767 && ly==(y)*32767 && !(b&64)==!(l),"%s: stick %d,%d, L %d",what,lx,ly,(b&64)!=0)
static void hold(int down){ if(g_opt_mouse_toggle){ if(down) g_aim_on=1; else g_aim_on=0; } else g_mbtn= down? 2 : 0; }   /* as the backends' mouse button code */
int main(void){
  for(g_opt_mouse_toggle=0;g_opt_mouse_toggle<2;g_opt_mouse_toggle++){ const char* w= g_opt_mouse_toggle? "aim switched on" : "aim held";
    t_menu=0; hold(0); poll(0,0,0,0); poll(0,-1,0,0); IS(0,-1,0,"no aim: S");
    hold(1); poll(0,0,0,0); IS(0,0,1,w); poll(0,-1,0,0); IS(0,-1,1,"aim, the mouse at rest: S"); poll(1,0,0,0); IS(1,0,1,"aim, the mouse at rest: D"); poll(0,0,0,0); IS(0,0,1,"aim: keys let go");
    poll(0,0,0,-200); IS(0,1,1,"the mouse aims up"); poll(0,0,0,0); IS(0,1,1,"and stays there"); poll(0,-1,0,0); IS(0,-1,1,"S pressed while the mouse aims"); poll(0,-1,0,0); IS(0,-1,1,"S held");
    poll(0,-1,0,-200); IS(0,1,1,"the mouse moves again, S still held"); poll(0,-1,0,0); IS(0,1,1,"S still held, the mouse aims"); hold(0); poll(0,-1,0,0); IS(0,-1,0,"aim ends, S held");
    poll(1,0,0,0); hold(1); poll(1,0,0,-200); IS(0,1,1,"running, then aiming up");
    /* the game's menus */
    t_menu=1; t_free=0; poll(0,-1,0,0); CHECK(lx==0 && ly==-32767,"%s, menu opened: S gives %d,%d",w,lx,ly); CHECK(!(b&64)==!!g_opt_mouse_toggle,"%s, menu: L %d",w,(b&64)!=0);
    if(g_opt_mouse_toggle) CHECK(!g_aim_on && t_free,"a toggled aim ends in a menu"); poll(0,1,30,-200); CHECK(lx==0 && ly==32767,"%s, menu, mouse moved: W gives %d,%d",w,lx,ly); hold(0); }
  /* switched on, then the setting goes off: nothing comes back later */
  t_menu=0; g_opt_mouse_toggle=1; g_aim_on=1; poll(0,0,0,0); IS(0,0,1,"switched on"); t_free=0; g_opt_mouse_toggle=0; poll(0,-1,0,0); IS(0,-1,0,"the toggle setting off"); CHECK(t_free,"the pointer is free"); g_opt_mouse_toggle=1; poll(0,-1,0,0); IS(0,-1,0,"and on again");
  g_aim_on=1; poll(0,0,0,0); g_opt_mouse_aim=0; poll(0,-1,0,0); IS(0,-1,0,"mouse aim off"); g_opt_mouse_aim=1; poll(0,-1,0,0); IS(0,-1,0,"and on again");
  /* stick settings: a real stick changes (test_stick_zones.py), keys always all the way */
  for(int s=25;s<=300;s+=25) for(int snap=0;snap<2;snap++){ g_opt_stick_sens=s; g_opt_stick_sens_r=s; g_opt_snapback=snap; g_stick_full=3; g_now+=1000000000ull;
    for(int i=0;i<4;i++){ i32 x=0, y= i&1? 32767 : -32767, p=32767, q=0, y0=y; g_now+=20000000; sticks_post(&x,&y,&p,&q); CHECK(!x && y==y0 && p==32767 && !q,"sensitivity %d, snap-back %d: keys give %d,%d and %d,%d",s,snap,x,y,p,q); }
    g_stick_full=0; g_opt_snapback=0; i32 x=10000, y=0, p=0, q=10000; sticks_post(&x,&y,&p,&q); int want=10000*s/100; CHECK(x==q && (s<100? x>want && x<10000 : x==want),"sensitivity %d: a stick at 10000 gives %d and %d",s,x,q); }
  g_opt_stick_sens=45; g_opt_stick_sens_r=45; g_stick_full=1; { i32 x=16000, y=0, p=16000, q=0; sticks_post(&x,&y,&p,&q); CHECK(x==16000 && p<12000,"the left stick by keys, the right one real: %d, %d",x,p); }
  if(!fails) printf("Movement keys, %s: %d checks PASS (stick sensitivity, snap-back, mouse aim held and switched on, menus)\n",SYS,n); return fails? 1 : 0; }
'''
bad = 0
for name, f, pre in (('Windows', 'backend_win32.c', WIN), ('Linux', 'backend_linux.c', LIN)):
    s = read(f)
    aim = cut(s, '/* a tap shorter than a game frame', '  was=aiming; }') + '  was=aiming; }\n'
    mt = 'static void mouse_test(%s* dx, %s* dy, %s* btn){ (void)dx;(void)dy;(void)btn; }\n' % (('LONG',) * 3 if name == 'Windows' else ('double', 'double', 'int'))
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
        Path(c).write_text('#define SYS "%s"\n' % name + COMMON + pre + mt + aim + post + MAIN, encoding='latin-1')
        env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
        subprocess.run([a.cc, '-O1', '-w', c, '-o', exe, '-lm'], check=True, env=env)
        bad |= subprocess.run([exe], env=env).returncode
raise SystemExit(bad)
