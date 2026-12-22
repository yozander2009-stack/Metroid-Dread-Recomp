# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Input reads every 4 ms at a 60 FPS cap (main.c input_read): the production code in a small C harness, with a game that
looks at the pad once per 1/60 s. Every press must reach it, however short, and none may last longer than it did with 60
reads a second. No game files. Run: python -B work-profiler/test_input_reads.py --cc /path/to/gcc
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
s = (ROOT / 'runtime/main.c').read_text(encoding='latin-1')
i = s.index('static int input_60hz(void)')
code = s[i:s.index('\nint swr_main(', i)]
harness = r'''
#include <stdio.h>
#include <stdlib.h>
typedef unsigned long long u64;
static struct { u64 buttons; } g_pad; int g_opt_fps=1;
static u64 now_ns=1000000000ull, seen;
u64 plat_ns(void){ return now_ns; }
/* a tap: like a mouse click, down for exactly one read; a held button: down from..to */
static int tap; static u64 from, to;
void video_poll(void){ g_pad.buttons= tap? 1 : now_ns>=from && now_ns<to? 1 : 0; tap=0; }
void hid_update(void){ seen=g_pad.buttons; }
''' + code + r'''
enum { FRAME=16666667 };
static int fails, ncase;
/* run 12 frames from `phase` ns before a game frame; the press starts at `at`. Returns the game frames that saw it,
   *delay = press to the first of them */
static int run(u64 at, u64 len, u64 phase, u64* delay){
  static const u64 R[4]={0,4000000,8000000,12000000};   /* one main-loop pass: its reads */
  u64 base=now_ns+100000000ull; now_ns=base; from=at||len? base+at : 0; to=from+len; int n=0, tapped=0; *delay=0;
  u64 g=base+phase;
  for(int f=0;f<12;f++) for(int k=0;k<4;k++){ u64 t=base+(u64)f*FRAME+R[k];
    while(g<t){ if(seen&1){ if(!n++) *delay=g-from; } g+=FRAME; }
    now_ns=t; if(!len && !tapped && t>=base+at){ tapped=1; tap=1; } input_read(); }
  return n; }
int main(void){
  u64 d, worst=0;
  for(u64 at=1000000;at<2*FRAME;at+=700000) for(u64 ph=300000;ph<FRAME;ph+=900000){
    int n=run(at,0,ph,&d); ncase++; if(n<1 || n>2){ printf("FAIL a tap at %llu, phase %llu: seen in %d frames\n",at,ph,n); fails++; }
    n=run(at,5000000,ph,&d); ncase++; if(n<1 || n>2){ printf("FAIL a 5 ms press at %llu, phase %llu: seen in %d frames\n",at,ph,n); fails++; }
    n=run(at,50000000,ph,&d); ncase++; if(n<2 || n>4){ printf("FAIL a 50 ms press at %llu, phase %llu: seen in %d frames\n",at,ph,n); fails++; }
    if(d>worst) worst=d; }
  if(worst>FRAME+4700000){ printf("FAIL slowest press: %.1f ms\n",worst/1e6); fails++; }   /* a game frame + one read */
  g_opt_fps=120; { now_ns+=100000000ull; from=to=0; input_read(); tap=1; now_ns+=4000000; input_read(); now_ns+=4000000; input_read(); ncase++; if(seen){ printf("FAIL above 60: a tap is not lengthened\n"); fails++; } }
  if(fails) return 1;
  printf("Input reads: %d cases PASS (every tap seen by a 60 FPS game, none held too long; slowest press %.1f ms)\n",ncase,worst/1e6);
  return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w').write(harness)
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
