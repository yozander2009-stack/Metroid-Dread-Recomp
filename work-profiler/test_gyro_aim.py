# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Gyro aim (runtime/gyro.c, gyro_math.h) with a turning controller, no game files: an aim started with L alone glides from
the first moment, as after a push of the stick (#177), and the directions, L held again, the stick and mirror mode.
Run: python -B work-profiler/test_gyro_aim.py --cc /path/to/gcc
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
src = (ROOT / 'runtime' / 'gyro.c').read_text(encoding='utf-8').replace('\r\n', '\n')
body = src[src.index('static int g_trace=-1;'):]   # gyro_reset and gyro_apply
harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gyro_math.h"
typedef unsigned long long u64; typedef int i32;
#define LOG(...) printf(__VA_ARGS__)
int g_opt_gyro_aim=1, g_opt_gyro_sens=100, g_opt_gyro_inv_x, g_opt_gyro_inv_y;
static float g_rate[2], g_best; static int g_have, facing, mirror; static u64 ns=1;
u64 plat_ns(void){ return ns; } int swr_samus_facing(void){ return facing; } int swr_mirror_input(void){ return mirror; }
static int gyro_test(float* p, float* y){ (void)p; (void)y; return 0; }
''' + body + r'''
static int fails, n, ox, oy;
#define CK(c,...) do{ n++; if(!(c)){ fails++; printf("FAIL line %d: ",__LINE__); printf(__VA_ARGS__); printf("\n"); } }while(0)
/* one 4 ms poll: up and right in degrees per second, the buttons and the stick */
static void poll(float up, float right, int l, int lx, int ly){
  ns+=4000000ull; g_have=1; g_rate[0]=up/57.2957795f; g_rate[1]=-right/57.2957795f;
  u64 b= l? 1ull<<6 : 0; ox=lx; oy=ly; gyro_apply(&b,&ox,&oy,0); }
static float ang(void){ return ox||oy? atan2f((float)oy,(float)ox)*57.2957795f : 999; }   /* 0 right, 90 up; 999 no aim */
static void rest(void){ poll(0,0,0,0,0); }
/* turn by up / right degrees in 1 degree a poll with L held; the largest jump of the aim between two polls, once it aims */
static float turn(float up, float right){
  float big=0, was=ang(); int k=(int)ceilf(sqrtf(up*up+right*right)-1e-3f);
  for(int i=0;i<k;i++){ poll(up/k*250,right/k*250,1,0,0); float a=ang();
    if(was<900){ float d= a>900? 999 : fabsf(a-was); if(d>180 && d<900) d=360-d; if(d>big) big=d; } was=a; }
  return big; }
int main(void){
  /* only up or only down, facing right and left: the aim leaves the side Samus faces and glides */
  for(int f=-1;f<=1;f+=2) for(int s=-1;s<=1;s+=2){
    facing=f; rest(); turn(4.0f*s,0); CK(ang()>900,"4 degrees aim already"); rest();
    float want= f>0? 0 : 180, j=turn(7.0f*s,0), a=fabsf(ang()); CK(fabsf(a-want)<25 && a!=want,"7 degrees %s: %.1f",s>0?"up":"down",ang());
    float j2=turn(23.0f*s,0); a=fabsf(ang()); CK((f>0? a>45 && a<89 : a<135 && a>91) && (ang()>0)==(s>0),"30 degrees: %.1f",ang());
    CK(j<4 && j2<4,"the aim jumped %.1f / %.1f degrees",j,j2); }
  /* a small wobble to the other side is still a turn straight up */
  facing=1; rest(); turn(8,-2); CK(ang()>0 && ang()<30,"wobble: %.1f",ang());
  /* only left or right: that way at once, whatever side she faces */
  for(int f=-1;f<=1;f++) for(int s=-1;s<=1;s+=2){ facing=f; rest(); turn(0,6.0f*s); CK(fabsf(ang())==(s>0? 0 : 180),"sideways facing %d: %.1f",f,ang()); }
  /* diagonals land in their quarter */
  for(int f=-1;f<=1;f+=2) for(int u=-1;u<=1;u+=2) for(int r=-1;r<=1;r+=2){ facing=f; rest(); float j=turn(14.0f*u,14.0f*r), x=(float)ox*r, y=(float)oy*u;
    CK(x>0 && y>0 && j<5,"diagonal %d %d facing %d: %.1f, jump %.1f",u,r,f,ang(),j); }
  /* the same glide as after a push of the stick */
  facing=1; rest(); turn(20,0); float a=ang(); rest(); poll(0,0,1,32767,0); turn(20,0); CK(fabsf(a-ang())<0.5f,"stick %.1f, L alone %.1f",ang(),a);
  /* the stick aims while pushed, and the gyro goes on from there */
  rest(); poll(100,0,1,0,-32767); CK(ox==0 && oy==-32767,"the stick's aim changed"); turn(0,10); CK(ang()<-45 && ang()>-89,"after the stick: %.1f",ang());
  /* L let go and held again starts anew */
  facing=1; rest(); turn(30,0); facing=-1; rest(); CK(ang()>900,"aims without L"); turn(3,0); CK(ang()>900,"kept the old aim"); turn(4,0); CK(ang()>150,"held again facing left: %.1f",ang());
  /* unknown side: as before, straight up. Mirror mode: the other way round on the screen */
  facing=0; rest(); turn(8,0); CK(fabsf(ang()-90)<0.1f,"unknown side: %.1f",ang());
  facing=1; mirror=1; rest(); turn(8,0); CK(ang()>150,"mirror: %.1f",ang()); mirror=0;
  /* off: nothing */
  g_opt_gyro_aim=0; rest(); turn(20,20); CK(ang()>900,"off, but aims");
  if(fails) printf("%d of %d checks FAILED\n",fails,n); else printf("gyro aim: all %d checks passed\n",n);
  return fails!=0; }
'''
with tempfile.TemporaryDirectory() as t:
    c, e = Path(t) / 'g.c', Path(t) / 'g.exe'
    c.write_text(harness, encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-Wall', '-I', str(ROOT / 'runtime'), str(c), '-o', str(e), '-lm'], check=True)
    raise SystemExit(subprocess.run([str(e)]).returncode)
