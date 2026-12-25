# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Faster map before a ride (runtime/travelmap.c): the production file in a small C harness that plays the game's sequence at
60 pictures a second, with the game's timers and its "Transport_Destination" animation: elevator (twice, the second time
from where the animation was), teleporter, option off, a timer the game set to something else, and a map the player opened
himself. No game files.
Run: python -B work-profiler/test_travel_map.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()

harness = r'''
#include "travelmap.c"
u8* g_mem; int g_verbose; void* g_code_mod; static f32 (*volatile cb)(int,u64); static u64 clock_ns;
void logf_(int l, const char* f, ...){ (void)l; va_list v; va_start(v,f); vprintf(f,v); va_end(v); }
u64 plat_ns(void){ return clock_ns; } void* plat_dl_sym(void* h, const char* n){ (void)h; return !strcmp(n,"swr_travel_cb")? (void*)&cb : NULL; }
static int fails; static void ok(int c, const char* w){ printf("%s %s\n",c?"ok  ":"FAIL",w); if(!c) fails++; }
#define W4(a,v) gw32(a,(u32)(v))
#define W8(a,v) do{ u64 v_=(v); memcpy(GP(a),&v_,8); }while(0)
#define WF(a,v) do{ f32 v_=(v); memcpy(GP(a),&v_,4); }while(0)
static f32 RF(u64 a){ f32 v; memcpy(&v,GP(a),4); return v; }
static f32 call(int step, u64 o){ return cb? cb(step,o) : 1.0f; }
#define DT (1.0f/60.0f)
enum { MENU=0x100000, MAP=0x110000, SEQ=0x120000, BOX=0x140000, DEST=0x141000, OTHER=0x142000, LIST=0x200000 };
static void obj(u64 o, const char* name, int box){ strcpy((char*)GP(o+0x700),name); W8(o+0x610,o+0x700); W8(o+32,o+0x600); W8(o+48,o+0x500); W8(o+0x500,o+0x800); W4(o+0x800,120);
  W4(o+0x508,0); W8(o,o+0x900); W8(o+0x900+488,box? 0x91DEC84ull : 0x91D36E8ull); W8(o+464,box? LIST : 0x33); }
#define FRAME(o) gr32((o)+0x508)
static void tick(u64 o){ if(*GP(o+0x511)) return; u32 f=FRAME(o)+1; W4(o+0x508,f>=120? 0 : f); }
static f32 title;
static f32 elevator(void){ int n=0; title=0; WF(MENU+2224,0.5f); call(0,MENU);
  for(f32 t=RF(MENU+2224)+0.4f;t>0;t-=DT) n++;
  call(2,BOX); W4(MAP+1428,1); WF(MAP+1432,2.0f);
  for(;n<1000;n++){ call(3,MAP); tick(DEST); tick(OTHER); f32 t=RF(MAP+1432)-DT; WF(MAP+1432,t);
    if(t<=0){ if(gr32(MAP+1428)==2){ W4(MAP+1428,3); WF(MAP+1432,-1.0f); break; } title=n*DT; W4(MAP+1428,2); WF(MAP+1432,1.0f); } }
  call(3,MAP); return n*DT; }
static f32 teleporter(f32* dest){ int n=0; WF(MENU+2224,0.5f); call(1,MENU); W4(SEQ+260,1);
  for(f32 t=RF(MENU+2224)+0.4f;t>0;t-=DT) n++;
  for(f32 t=3.7f;t>0 && n<1000;n++){ t-=DT*call(4,MAP); call(5,SEQ); }
  *dest=n*DT; W4(SEQ+260,2); WF(SEQ+256,2.0f);
  for(;n<1000;n++){ call(5,SEQ); f32 t=RF(SEQ+256)-DT; WF(SEQ+256,t); if(t<=0) break; }
  W4(SEQ+260,3); call(5,SEQ); return n*DT; }
static int near_(f32 a, f32 b){ return a>b-0.06f && a<b+0.06f; }
int main(void){ g_mem=calloc(1,8<<20); f32 d, t;
  obj(BOX,"Transport_Destination",1); obj(DEST,"Transport_Destination",0); obj(OTHER,"Default_LAB",0); W8(LIST,DEST); W8(LIST+8,LIST+16); W8(LIST+16,OTHER);
  travelmap_poll(); g_code_mod=(void*)1; travelmap_poll(); ok(!cb,"option off: the game patch's pointer stays NULL");
  t=elevator(); printf("     %.2f s\n",t); ok(near_(t,3.9f),"option off: the elevator's map takes the game's time"); t=teleporter(&d); printf("     %.2f s\n",t); ok(near_(t,6.6f),"option off: the teleporter's too");
  g_opt_fast_travel_map=1; travelmap_poll(); ok(cb!=NULL,"option on, live: the pointer is set");
  for(int i=0;i<2;i++){ u32 other=FRAME(OTHER); t=elevator(); printf("     %.2f s, title at %.2f s, pulse frame %u, other object %u -> %u\n",t,title,FRAME(DEST),other,FRAME(OTHER));
    ok(near_(t,1.30f),"elevator: the question comes early"); ok(FRAME(DEST)>=104 && FRAME(DEST)<110,"the destination's pulse is just over"); ok(FRAME(OTHER)==(other+FRAME(DEST)-60)%120,"other objects play on as they were"); }
  t=teleporter(&d); printf("     %.2f s, destination's map at %.2f s\n",t,d); ok(near_(t,3.3f),"teleporter: the question comes early");
  WF(MENU+2224,0.7f); call(0,MENU); W4(MAP+1428,1); WF(MAP+1432,1.5f); call(3,MAP); ok(RF(MENU+2224)==0.7f && RF(MAP+1432)==1.5f,"values that are not the game's own stay");
  W4(MAP+1428,3); call(3,MAP);   /* the question */
  W4(MAP+1428,1); WF(MAP+1432,2.0f); call(3,MAP); W4(SEQ+260,2); WF(SEQ+256,2.0f); call(5,SEQ); W4(DEST+0x508,7); call(2,BOX);
  ok(RF(MAP+1432)==2.0f && RF(SEQ+256)==2.0f && FRAME(DEST)==7 && call(4,MAP)==1.0f,"a map no station opened is untouched");
  g_opt_fast_travel_map=0; t=elevator(); ok(near_(t,3.9f),"turned off while playing: the game's time again");
  printf("%s\n",fails? "FAILED" : "all passed"); return fails!=0; }
'''

with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
    src = Path(t) / 'harness.c'
    src.write_text(harness)
    exe = Path(t) / ('t.exe' if os.name == 'nt' else 't')
    subprocess.run([a.cc, '-O2', '-w', '-D_GNU_SOURCE', '-I', str(ROOT / 'runtime'), str(src), '-o', str(exe)], check=True)
    env = {k: v for k, v in os.environ.items() if k != 'SWR_TRACE_ANIMSPEED'}
    sys.exit(subprocess.run([str(exe)], env=env).returncode)
