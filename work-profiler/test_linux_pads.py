# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Several controllers on Linux: exercise the production code (backend_x11.c, from its SDL3 part to the window part) with
stand-in controllers. Checked: every pad plays with controller_index 0, only the chosen one otherwise, the others keep
their order when one is unplugged, a pad plugged in later is found within a second, rumble and gyro follow, and the Steam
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
a = ap.parse_args()
s = (ROOT / 'runtime/backend_x11.c').read_text(encoding='utf-8')
i = s.index('#include "gyro.h"') + len('#include "gyro.h"')
code = s[i:s.index('/* ---------------------------------------------------------------- window */', i)]
harness = r'''
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef int32_t i32; typedef uint64_t u64;
#define LOG(...) (void)0
typedef struct SdlPad { unsigned id, model; int plugged, open, btn, ax[6], rum, gyro, type; } SdlPad;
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
static void* sdl3_sym(const char* n){ return strstr(n,"Vendor")? (void*)ven : strstr(n,"Product")? (void*)pro : NULL; }
int hd_rumble_open(void* (*s)(const char*)){ (void)s; return 0; } int hd_rumble_covers(int t, const char* n){ (void)n; return t==5; }
static void gyro_pad_read(SdlPad* g){ g->gyro++; } static void gyro_pad_closed(void* g){ ((SdlPad*)g)->gyro=-1; }
static float g_lo; void hid_rumble_get(float* a, float* b){ *a=g_lo; *b=0; }
volatile int g_rumble_mute; int g_opt_deadzone=8000, g_opt_deadzone_r=-1, g_opt_ctrl_index;
@CODE@
static int fails;
#define CHECK(c) do{ if(!(c)){ fails++; printf("FAIL line %d: %s\n",__LINE__,#c); } }while(0)
static u64 b; static i32 lx, ly, rx, ry;
static void poll(void){ g_now+=4000000; b=0; lx=ly=rx=ry=0; for(int i=0;i<4;i++) if(P[i].open) P[i].gyro=0; pad_poll(&b,&lx,&ly,&rx,&ry); }
static void second(void){ for(int i=0;i<251;i++) poll(); }
static void plug(int i, unsigned id, unsigned model, int type){ memset(&P[i],0,sizeof P[i]); P[i].id=id; P[i].model=model; P[i].type=type; P[i].plugged=1; order[n_order++]=i; }
static void unplug(int i){ P[i].plugged=0; int k=0; while(order[k]!=i) k++; n_order--; for(;k<n_order;k++) order[k]=order[k+1]; }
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
  printf(fails? "%d checks failed\n" : "all checks passed\n",fails); return fails!=0; }
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'p.c'; exe = Path(tmp) / 'p.exe'; c.write_text(harness.replace('@CODE@', code), encoding='utf-8')
    env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    subprocess.run([a.cc, '-O1', '-Wall', '-Wextra', '-Wno-misleading-indentation', '-Wno-unused-function', '-Wno-format-extra-args', str(c), '-o', str(exe), '-lm'], check=True, env=env)
    raise SystemExit(subprocess.run([str(exe)], env=env).returncode)
