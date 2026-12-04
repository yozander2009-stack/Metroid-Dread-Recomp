# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Live button icons (runtime/prompts.c, live_button_icons=1): the production functions, without game files.

Compiles the controller-family choice and the BC3 block encoder from runtime/prompts.c and checks them.
Run: python work-profiler/test_live_button_icons.py --cc gcc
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
src = (ROOT / 'runtime/prompts.c').read_text()


def cut(start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
enum { K_FACE, K_TAB, K_PM_CIRCLE, K_PM_BAR, K_STICK, K_DPAD, K_ARROW };
''' + cut('/* ------------------------------------------------------------------ resolution', '/* ------------------------------------------------------------------ the font') \
    + cut('static void bc3_decode(', '/* ------------------------------------------------------------------ images') + r'''
int main(void){
  int last=FAM_NINTENDO;
  /* family: SDL's types through backend_pad_family's codes; before any pad, the game's own */
  assert(prompts_family("auto",0,&last)==FAM_NINTENDO);
  assert(prompts_family("auto",1,&last)==FAM_XBOX);
  assert(prompts_family("auto",0,&last)==FAM_XBOX);      /* a pad unplugged: the last one's */
  assert(prompts_family("auto",2,&last)==FAM_PS && prompts_family("auto",3,&last)==FAM_PS);
  assert(prompts_family("auto",4,&last)==FAM_NINTENDO);
  assert(prompts_family("xbox",4,&last)==FAM_XBOX && prompts_family("ps4",1,&last)==FAM_PS && prompts_family("ps5",0,&last)==FAM_PS);
  assert(prompts_family("switch",1,&last)==FAM_NINTENDO);
  /* BC3: a block of the encoder decodes close to its input, and transparent stays transparent */
  unsigned seed=7; int worst=0;
  for(int n=0;n<2000;n++){ u8 px[16][4], out[16], back[16][4];
    for(int i=0;i<16;i++){ seed=seed*1103515245u+12345u; int on=(seed>>8)&1; int g=(seed>>12)&255;
      px[i][0]=(u8)g; px[i][1]=(u8)g; px[i][2]=(u8)g; px[i][3]= on? 255 : 0; }
    prompts_bc3_encode((const u8(*)[4])px,out); bc3_decode(out,back);
    for(int i=0;i<16;i++){ assert(back[i][3]==px[i][3]); if(px[i][3]){ int e=abs(back[i][0]-px[i][0]); if(e>worst) worst=e; } } }
  assert(worst<=128);   /* two endpoints for 16 grey levels: the encoder keeps the block's range */
  { u8 px[16][4], out[16], back[16][4]; for(int i=0;i<16;i++){ px[i][0]=230; px[i][1]=70; px[i][2]=70; px[i][3]=(u8)(i*17); }
    prompts_bc3_encode((const u8(*)[4])px,out); bc3_decode(out,back);
    for(int i=0;i<16;i++){ assert(abs(back[i][3]-px[i][3])<=19); assert(abs(back[i][0]-230)<=8 && abs(back[i][1]-70)<=8); } }
  puts("live button icons: family and BC3 ok"); return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't')
    open(c, 'w').write(harness)
    r = subprocess.run([a.cc, '-O1', '-w', c, '-o', exe], capture_output=True, text=True)
    if r.returncode:
        print('FAIL: compile\n' + r.stderr[-3000:]); sys.exit(1)
    r = subprocess.run([exe], capture_output=True, text=True)
    print(r.stdout.strip())
    if r.returncode:
        print('FAIL\n' + r.stderr[-2000:]); sys.exit(1)
print('ok')
