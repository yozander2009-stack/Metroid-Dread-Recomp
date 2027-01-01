# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Stick dead zone and sensitivity, the right stick's own included: exercise the production code (stick_dz of both backends,
svc_hid.c stick_dz_out, stick_post and hid_ini) in a small C harness. Every setting the sliders allow: a full push must stay
what it is at the defaults (Dread crouches only near full tilt, #180), a low sensitivity must still be finer on the way, and
the defaults must give exactly what they always gave. No game files, window or controller needed.
Run: python -B work-profiler/test_stick_zones.py --cc /path/to/gcc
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

def cut(path, start, end):
    s = (a.src / path).read_text(encoding='latin-1').replace('\r\n', '\n')
    i = s.index(start)
    return s[i:s.index(end, i)]

dzs = {'Linux': cut('backend_linux.c', 'static void stick_dz(', '\n/* unplugged pads out'), 'Windows': cut('backend_win32.c', 'static void stick_dz(', '\n/* returns 1 when SDL')}
curves = '/* Dread wants almost full tilt'
svc = (a.src / 'svc_hid.c').read_text(encoding='latin-1')
hid = cut('svc_hid.c', curves if curves in svc else 'int g_opt_stick_sens=100', '/* [Input] dpad_movement')
def controls_block(s):
    """svc_hid.c's controller-option code (the button names, the toggle and repeat handlers, hid_ini), whichever of
    them this tree has, with stand-ins for what the rest of the runtime provides"""
    starts = [s.find(m) for m in ('/* [Input] game buttons by name', '/* ini keys of the controls above') if s.find(m) >= 0]
    i = min(starts); code = s[i:s.index('\n/* test only', i)]
    pre = ''
    for name, decl in (('g_opt_deadzone_r', 'int g_opt_deadzone_r=-1;'), ('g_opt_stick_sens_r', 'int g_opt_stick_sens_r=-1;')):
        if name in code and decl.split('=')[0] not in code: pre += decl + '\n'
    return pre + code
ini = '\n'.join(l for l in controls_block(svc).split('\n')
                if not l.startswith(('int g_opt_deadzone_r=-1;', 'int g_opt_stick_sens_r=-1;')))   # stick_post's block has them
harness = r'''
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef int int32_t; typedef int i32; typedef unsigned long long u64;
u64 plat_ns(void){ return 0; }
int swr_game_menu(void){ return 0; }
int ov_is_open(void){ return 0; }
#define LOG(...) ((void)0)
int g_opt_deadzone=7000;
''' + hid + ini + '@DZ@' + r'''
static int fails, ncase;
static void expect(const char* what, int x, int y, int ex, int ey){ ncase++;
  if(x!=ex || y!=ey){ printf("FAIL %s: got %d,%d want %d,%d\n",what,x,y,ex,ey); fails++; } }
/* the backend's dead zone, then hid_update's sensitivity, as the game gets the stick */
static void stick(int right, int x, int y, int* ox, int* oy){ i32 a=x, b=y; stick_dz(&a,&b,right); stick_post(&a,&b,!right); *ox=a; *oy=b; }
/* what the defaults gave before #180, to the last digit */
static void plain(i32* x, i32* y){ float dzv=7000.0f, fx=(float)*x, fy=(float)*y, m=sqrtf(fx*fx+fy*fy);
  if(m<=dzv || m<1.0f){ *x=*y=0; return; }
  float out=(m-dzv)/(32767.0f-dzv); if(out>1.0f) out=1.0f;
  float k=out*32767.0f/m; *x=(i32)lrintf(fx*k); *y=(i32)lrintf(fy*k); }
static double len(int x, int y){ return sqrt((double)x*x+(double)y*y); }
static void check(int ok, const char* what, int dz, int sens, int px, int py, int x, int y){ ncase++; if(!ok && fails++<20) printf("FAIL %s: dead zone %d, sensitivity %d, stick %d,%d gives %d,%d\n",what,dz,sens,px,py,x,y); }
/* every setting of the sliders (ui.cpp), pushed down, up, sideways and slanted: a push of 80% or more gives at least what it
   gives at the defaults, full is full; on the way there the output only grows, in the stick's own direction */
static void sweep(int right){
  static const int dir[][2]={{0,-32767},{0,32767},{32767,0},{-32767,0},{5690,-32269},{-11207,-30791},{23170,-23170}};
  for(int dz=0;dz<=20000;dz+=500) for(int sens=25;sens<=300;sens+=5){ g_opt_deadzone=dz; g_opt_stick_sens=sens;
    for(unsigned d=0;d<sizeof dir/sizeof dir[0];d++){ double last=-1;
      for(int p=0;p<=100;p++){ int px=dir[d][0]*p/100, py=dir[d][1]*p/100, x, y; i32 ex=px, ey=py; plain(&ex,&ey); stick(right,px,py,&x,&y); double o=len(x,y), e=len(ex,ey);
        check(o>=last-1.5,"weaker when pushed further",dz,sens,px,py,x,y); last=o;
        if(p>80) check(o>=e-1.5,"a full push is weaker than at the defaults",dz,sens,px,py,x,y);
        if(p==100) check(o>=32765,"full is not full",dz,sens,px,py,x,y);
        if(o>100) check(fabs((double)x*py-(double)y*px)<=2*len(px,py)+2*o && (double)x*px+(double)y*py>0,"another direction",dz,sens,px,py,x,y);
        if(len(px,py)<=dz) check(!x && !y,"inside the dead zone",dz,sens,px,py,x,y);
        if(dz==7000 && sens==100) check(x==ex && y==ey,"the defaults changed",dz,sens,px,py,x,y);
        if(sens==100 && dz>7000) check(o<=e+1.5,"a larger dead zone is stronger than the default",dz,sens,px,py,x,y);
        /* finer: half way out a low sensitivity takes off at least half of what the plain scale did */
        if(sens<100 && dz==7000 && p==50) check(o<=e*(1-(100-sens)/200.0)+1.5,"low sensitivity is not finer",dz,sens,px,py,x,y);
        if(sens>100 && dz==7000) check(fabs(o-(e*sens/100>32767? 32767 : e*sens/100))<=3,"high sensitivity",dz,sens,px,py,x,y); } } }
  g_opt_deadzone=7000; g_opt_stick_sens=100; }
int main(void){
  int x, y;
  sweep(0); sweep(1);
  /* defaults: both sticks the same, as before */
  stick(0,0,12000,&x,&y); expect("left, defaults",x,y,0,6358);
  stick(1,12000,0,&x,&y); expect("right follows left, defaults",x,y,6358,0);
  stick(1,5000,0,&x,&y); expect("inside the dead zone",x,y,0,0);
  /* the right stick's own dead zone */
  hid_ini("stick_deadzone_right","13000"); stick(1,12000,0,&x,&y); expect("right dead zone 13000",x,y,0,0);
  stick(0,0,12000,&x,&y); expect("left unchanged by it",x,y,0,6358);
  hid_ini("stick_deadzone_right","3000"); stick(1,12000,0,&x,&y); expect("right dead zone 3000",x,y,9907,0);
  hid_ini("stick_deadzone_right","0"); stick(1,100,0,&x,&y); expect("right dead zone 0",x,y,100,0);
  /* the right stick's own sensitivity */
  hid_ini("stick_deadzone_right","3000"); hid_ini("stick_sensitivity_right","200"); stick(1,12000,0,&x,&y); expect("right sensitivity 200",x,y,19814,0);
  stick(1,30000,0,&x,&y); expect("full tilt stays at the edge",x,y,32767,0);
  /* empty = the same as the left stick again */
  hid_ini("stick_deadzone_right",""); hid_ini("stick_sensitivity_right","");
  g_opt_stick_sens=150; stick(1,12000,0,&x,&y); expect("empty follows left (sensitivity 150)",x,y,9537,0);
  stick(0,0,12000,&x,&y); expect("left sensitivity 150",x,y,0,9537);
  /* clamps */
  hid_ini("stick_sensitivity_right","5"); if(g_opt_stick_sens_r!=25){ printf("FAIL sensitivity clamp low %d\n",g_opt_stick_sens_r); fails++; }
  hid_ini("stick_sensitivity_right","900"); if(g_opt_stick_sens_r!=300){ printf("FAIL sensitivity clamp high %d\n",g_opt_stick_sens_r); fails++; }
  hid_ini("stick_deadzone_right","-5"); if(g_opt_deadzone_r!=0){ printf("FAIL dead zone clamp low %d\n",g_opt_deadzone_r); fails++; }
  hid_ini("stick_deadzone_right","99999"); if(g_opt_deadzone_r!=30000){ printf("FAIL dead zone clamp high %d\n",g_opt_deadzone_r); fails++; }
  if(hid_ini("stick_deadzone","1")){ printf("FAIL hid_ini took a key that is not its own\n"); fails++; }
  if(fails) return 1;
  printf("Stick zones, @SYS@: %d cases PASS (a full push at every setting, defaults, right dead zone, right sensitivity, empty = same as left, clamps)\n", ncase);
  return 0; }
'''
bad = 0
with tempfile.TemporaryDirectory() as d:
    for name, dz in dzs.items():
        c = os.path.join(d, name + '.c'); exe = os.path.join(d, name + ('.exe' if os.name == 'nt' else ''))
        open(c, 'w', encoding='latin-1').write(harness.replace('@DZ@', dz).replace('@SYS@', name))
        subprocess.run([a.cc, '-O1', '-w', c, '-o', exe, '-lm'], check=True)
        bad |= subprocess.run([exe]).returncode
raise SystemExit(bad)
