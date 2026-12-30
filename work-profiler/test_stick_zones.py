# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The right stick's own dead zone and sensitivity: exercise the production code (backend_linux.c stick_dz, svc_hid.c
stick_post and hid_ini) in a small C harness. No game files, window or controller needed.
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
a = ap.parse_args()

def cut(path, start, end):
    s = (ROOT / path).read_text(encoding='latin-1')
    i = s.index(start)
    return s[i:s.index(end, i)]

dz = cut('runtime/backend_linux.c', 'static void stick_dz(', '\n/* unplugged pads out')
hid = cut('runtime/svc_hid.c', 'int g_opt_stick_sens=100', '/* [Input] dpad_movement')
def controls_block(s):
    """svc_hid.c's controller-option code (the button names, the toggle and repeat handlers, hid_ini), whichever of
    them this tree has, with stand-ins for what the rest of the runtime provides"""
    starts = [s.find(m) for m in ('/* [Input] game buttons by name', '/* ini keys of the controls above') if s.find(m) >= 0]
    i = min(starts); code = s[i:s.index('\n/* test only', i)]
    pre = ''
    for name, decl in (('g_opt_deadzone_r', 'int g_opt_deadzone_r=-1;'), ('g_opt_stick_sens_r', 'int g_opt_stick_sens_r=-1;')):
        if name in code and decl.split('=')[0] not in code: pre += decl + '\n'
    return pre + code
ini = '\n'.join(l for l in controls_block((ROOT / 'runtime/svc_hid.c').read_text(encoding='latin-1')).split('\n')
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
''' + hid + ini + dz + r'''
static int fails, ncase;
static void expect(const char* what, int x, int y, int ex, int ey){ ncase++;
  if(x!=ex || y!=ey){ printf("FAIL %s: got %d,%d want %d,%d\n",what,x,y,ex,ey); fails++; } }
/* the backend's dead zone, then hid_update's sensitivity, as the game gets the stick */
static void stick(int right, int x, int y, int* ox, int* oy){ i32 a=x, b=y; stick_dz(&a,&b,right); stick_post(&a,&b,!right); *ox=a; *oy=b; }
int main(void){
  int x, y;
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
  printf("Stick zones: %d cases PASS (defaults, right dead zone, right sensitivity, empty = same as left, clamps)\n", ncase);
  return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w').write(harness)
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe, '-lm'], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
