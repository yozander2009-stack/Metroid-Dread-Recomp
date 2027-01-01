# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Several controllers on Linux: exercise the production code (backend_linux.c, from its SDL3 part to the window part) with
stand-in controllers. Checked: every pad plays with controller_index 0, only the chosen one otherwise, the others keep
their order when one is unplugged, the chosen one is player 1 again after a dropout (sdl3.c sdl3_player1) and every pad
plays until then, a pad plugged in later is found within a second, rumble and gyro follow, and the Steam
Deck's own controls work alone, next to another pad, and aren't doubled by Steam Input's virtual pad. No game files.
Run: python -B work-profiler/test_linux_pads.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--src', type=Path, default=ROOT / 'runtime')   # another version of the two files
a = ap.parse_args()
s = (a.src / 'backend_linux.c').read_text(encoding='utf-8')
i = s.index('#include "gyro.h"') + len('#include "gyro.h"')
code = s[i:s.index('/* ---------------------------------------------------------------- window */', i)]
sd = (a.src / 'sdl3.c').read_text(encoding='utf-8'); sh = (a.src / 'sdl3.h').read_text(encoding='utf-8')
i = sd.find("/* ---------------------------------------------------------------- player 1's controller")   # sdl3_player1, shared by both systems
player1 = '' if i < 0 else [l for l in sh.split('\n') if '} Sdl3Player1;' in l][0] + '\n' + sd[i:sd.index('/* ---------------------------------------------------------------- test: virtual', i)]
i = s.index('swr_autofreeze_poll(g_focus_fz,') + len('swr_autofreeze_poll(g_focus_fz,')
here = s[i:s.index(',pressed', i)]   # what the freeze on controller loss is told
harness = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int32_t i32; typedef uint64_t u64;
#define LOG(...) (void)0
typedef struct SdlPad { unsigned id, model; int plugged, open, btn, ax[6], rum, gyro, type; const char* ser; } SdlPad;
static SdlPad P[4]; static int order[4], n_order;   /* SDL's list */
static u64 g_now=5000000000ull; static u64 plat_ns(void){ return g_now; } static void plat_sleep_ns(u64 n){ (void)n; }
static int sdl3_pads_init(void){ return 1; } static void sdl3_vpad_test(void){} static void sdl3_update(void){}
static int sdl3_pad_ids(unsigned* ids, int max){ int n=0; for(int i=0;i<n_order && n<max;i++) ids[n++]=P[order[i]].id; return n; }
static SdlPad* byid(unsigned id){ for(int i=0;i<4;i++) if(P[i].id==id) return P+i; return NULL; }
static SdlPad* sdl3_open(unsigned id){ SdlPad* g=byid(id); if(g) g->open++; return g; } static void sdl3_close(SdlPad* g){ g->open--; }
static int sdl3_connected(SdlPad* g){ return g->plugged; } static unsigned sdl3_id(SdlPad* g){ return g->id; } static const char* sdl3_name(SdlPad* g){ (void)g; return "pad"; }
static int sdl3_button(SdlPad* g, int b){ return g->btn>>b&1; } static int sdl3_axis(SdlPad* g, int x){ return g->ax[x]; }
static int sdl3_rumble(SdlPad* g, unsigned short lo, unsigned short hi, unsigned ms){ (void)hi;(void)ms; if(!g->open) printf("FAIL: rumble to a closed pad\n"),exit(1); g->rum=lo; return 1; }
static int sdl3_type(SdlPad* g){ return g->type; } static int sdl3_type_id(unsigned id){ return byid(id)->type; }
static int sdl3_family(int t){ return t==4? 2 : t==7? 3 : t==5? 4 : 1; }
static unsigned sdl3_paddles(SdlPad* g){ (void)g; return 0; } static unsigned sdl3_paddles_present(SdlPad* g){ (void)g; return 0; } static unsigned long long sdl3_paddle_positions(unsigned p){ (void)p; return 0; }
static unsigned short ven(void* g){ return (unsigned short)(((SdlPad*)g)->model>>16); } static unsigned short pro(void* g){ return (unsigned short)((SdlPad*)g)->model; }
static const char* sern(void* g){ return ((SdlPad*)g)->ser; } typedef int PMutex; static void pm_lock(PMutex* m){ (void)m; } static void pm_unlock(PMutex* m){ (void)m; }
#define s_GetGamepadVendor ven
#define s_GetGamepadProduct pro
static void* sdl3_sym(const char* n){ return strstr(n,"Serial")? (void*)sern : strstr(n,"Vendor")? (void*)ven : strstr(n,"Product")? (void*)pro : NULL; }
int hd_rumble_open(void* (*s)(const char*)){ (void)s; return 0; } static int sdl3_via_steam(SdlPad* g){ (void)g; return 0; } static void rumble_pad(SdlPad* g, unsigned short lo, unsigned short hi){ if(g->type!=5) sdl3_rumble(g,lo,hi,250); } void rumble_ren_pads(SdlPad* const* g, int n, int one){ (void)g;(void)n;(void)one; } int rumble_ren_covers(SdlPad* g){ (void)g; return 0; } int rumble_ren_xbox(void){ return 0; }
static void gyro_pad_read(SdlPad* g){ g->gyro++; } static void gyro_pad_closed(void* g){ ((SdlPad*)g)->gyro=-1; }
static float g_lo; void hid_rumble_get(float* a, float* b){ *a=g_lo; *b=0; }
float stick_dz_out(float m, float dz){ return m>dz? m : 0; }   /* svc_hid.c; test_stick_zones.py */
volatile int g_rumble_mute; int g_opt_deadzone=8000, g_opt_deadzone_r=-1, g_opt_ctrl_index;
@PLAYER1@
@CODE@
static int here(void){ return @HERE@; }
static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
static u64 b; static i32 lx, ly, rx, ry;
static void poll(void){ g_now+=4000000; b=0; lx=ly=rx=ry=0; for(int i=0;i<4;i++) if(P[i].open) P[i].gyro=0; pad_poll(&b,&lx,&ly,&rx,&ry); }
static void second(void){ for(int i=0;i<251;i++) poll(); }
static void plug(int i, unsigned id, unsigned model, int type){ memset(&P[i],0,sizeof P[i]); P[i].id=id; P[i].model=model; P[i].type=type; P[i].plugged=1; order[n_order++]=i; }
static void unplug(int i){ P[i].plugged=0; int k=0; while(order[k]!=i) k++; n_order--; for(;k<n_order;k++) order[k]=order[k+1]; }
/* the chosen pad drops out and comes back: pad i holds button i, so `who` = the pads that play */
static unsigned next_id=100; static int who(void){ return (int)(b&2? 1 : 0)|(b&1? 2 : 0)|(b&8? 4 : 0); }
static void on(int i, unsigned model, const char* ser){ plug(i,next_id++,model,4); P[i].btn=1<<i; P[i].ser=ser; }
static void none(void){ while(n_order) unplug(order[0]); g_opt_ctrl_index=0; second(); }
#define WHO(w,h) do{ if(who()!=(w) || here()!=(h)){ fails++; printf("FAIL line %d: pads %x play, not %x; player 1 has a pad: %d, not %d\n",__LINE__,who(),w,here(),h); } }while(0)
#define DS4 0x054C09CCu
#define XB 0x045E0B13u
#define PRO 0x057E2009u
static void reconnects(void){
  none(); on(0,DS4,NULL); on(1,XB,NULL); second(); g_opt_ctrl_index=1; poll(); WHO(1,1);
  unplug(0); poll(); WHO(2,0); second(); WHO(2,0); on(0,DS4,NULL); second(); WHO(1,1);             /* two kinds, first chosen */
  g_opt_ctrl_index=2; poll(); WHO(1,1); g_opt_ctrl_index=1; poll(); WHO(2,1);                       /* a new choice: by place again */
  none(); on(0,DS4,NULL); on(1,XB,NULL); on(2,PRO,NULL); second(); g_opt_ctrl_index=2; poll(); WHO(2,1);
  unplug(1); second(); WHO(5,0); on(1,XB,NULL); second(); WHO(2,1); unplug(0); second(); WHO(2,1); on(0,DS4,NULL); second(); WHO(2,1);
  unplug(1); on(3,XB,NULL); P[3].btn=1<<1; second(); WHO(2,1);                                                     /* gone and back between two looks */
  /* equal pads without a serial: the one that stayed isn't taken for the chosen one */
  for(int c=0;c<2;c++){ none(); on(0,PRO,NULL); on(1,PRO,NULL); second(); g_opt_ctrl_index=c+1; poll(); WHO(1<<c,1);
    unplug(c); second(); WHO(2>>c,0); on(c,PRO,NULL); second(); WHO(1<<c,1);
    int f=order[0], l=order[1]; unplug(0); unplug(1); second(); WHO(0,0); on(f,PRO,NULL); second(); if(f!=c) WHO(1<<f,0); on(l,PRO,NULL); second(); WHO(1<<c,1); }   /* both, back in their order */
  /* with serials: back in any order, a third equal pad isn't taken for it */
  none(); on(0,PRO,"a"); on(1,PRO,"b"); second(); g_opt_ctrl_index=1; poll(); WHO(1,1); unplug(0); unplug(1); second(); on(1,PRO,"b"); on(2,PRO,"c"); second(); WHO(6,0); on(0,PRO,"a"); second(); WHO(1,1);
  /* too few pads: every pad plays and is player 1's; the choice is made when that many are there */
  none(); on(0,XB,NULL); second(); g_opt_ctrl_index=2; poll(); WHO(1,1); on(1,XB,NULL); second(); WHO(2,1);
  none(); }
int main(void){
  sdl_load(); poll(); CHECK(!b && !backend_pad_family_live() && !backend_pad_family());
  /* the Steam Deck's own controls and nothing else: as before, whatever controller_index says */
  plug(0,1,0x28DE1205,0); second(); P[0].btn=1<<1; poll(); CHECK(b==1 && P[0].gyro==1); g_opt_ctrl_index=2; poll(); CHECK(b==1); CHECK(backend_pad_family_live()==1 && backend_pad_family()==1); g_opt_ctrl_index=0;
  g_lo=0.5f; poll(); CHECK(P[0].rum>0); g_lo=0; poll(); CHECK(P[0].rum==0);
  /* a DualShock 4 as well: found within a second, both play, the last one used names the buttons */
  plug(1,7,0x054C09CC,4); second(); P[0].btn=0; P[1].btn=1<<0; P[1].ax[0]=30000; poll(); CHECK(b==2 && lx>20000); CHECK(backend_pad_family_live()==2);
  P[0].btn=1<<1; poll(); CHECK(b==3); g_lo=0.5f; poll(); CHECK(P[0].rum>0 && P[1].rum>0); g_lo=0; poll();
  g_opt_ctrl_index=2; poll(); CHECK(b==2 && P[0].gyro==0 && P[1].gyro==1); CHECK(backend_pad_family()==2); g_lo=0.5f; poll(); CHECK(P[0].rum==0 && P[1].rum>0); g_lo=0; poll();
  g_opt_ctrl_index=1; poll(); CHECK(b==1);
  /* a Switch Pro as the third (HD rumble has it), then the Deck pad goes: the rest keep their order */
  plug(2,9,0x057E2009,5); second(); g_opt_ctrl_index=3; P[2].btn=1<<3; poll(); CHECK(b==4); g_lo=0.5f; poll(); CHECK(P[2].rum==0); g_lo=0; poll();
  g_opt_ctrl_index=0; poll(); CHECK(b==7); unplug(0); poll(); CHECK(b==6 && P[0].open==0 && P[0].gyro==-1);
  g_opt_ctrl_index=1; poll(); CHECK(b==2); g_opt_ctrl_index=2; poll(); CHECK(b==4); g_opt_ctrl_index=0;
  /* the pad used last is unplugged */
  P[1].btn=0; P[1].ax[0]=0; poll(); CHECK(backend_pad_family_live()==4); unplug(2); poll(); CHECK(!b && backend_pad_family_live()==2);
  /* Steam Input shows the Deck's controls as its virtual pad and SDL lists both: read once, unless chosen by number */
  unplug(1); poll(); plug(0,11,0x28DE1205,0); plug(3,12,0x28DE11FF,1); second(); P[0].btn=1<<1; P[3].btn=1<<0; poll(); CHECK(b==2 && P[0].gyro==1); g_opt_ctrl_index=1; poll(); CHECK(b==1); g_opt_ctrl_index=0;
  CHECK(P[0].open==1 && P[1].open==0 && P[2].open==0 && P[3].open==1);
  g_lo=0.5f; poll(); rumble_stop_all(); CHECK(P[0].rum==0 && P[3].rum==0);
  reconnects();
  printf(fails? "%d checks failed\n" : "all checks passed\n",fails); return fails!=0; }
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'p.c'; exe = Path(tmp) / 'p.exe'; c.write_text(harness.replace('@CODE@', code).replace('@PLAYER1@', player1).replace('@HERE@', here), encoding='utf-8')
    env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    subprocess.run([a.cc, '-O1', '-Wall', '-Wextra', '-Wno-misleading-indentation', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-format-extra-args', str(c), '-o', str(exe), '-lm'], check=True, env=env)
    raise SystemExit(subprocess.run([str(exe)], env=env).returncode)
