# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Auto-repeat: exercise the production code (svc_hid.c buttons_parse, auto_repeat and hid_ini) in a small C harness,
with the clock (plat_ns) and the menu checks (ov_is_open, swr_game_menu) under the test's control. No game files.
Run: python -B work-profiler/test_auto_repeat.py --cc /path/to/gcc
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
def controls_block(s):
    """svc_hid.c's controller-option code (the button names, the toggle and repeat handlers, hid_ini), whichever of
    them this tree has, with stand-ins for what the rest of the runtime provides"""
    starts = [s.find(m) for m in ('/* [Input] game buttons by name', '/* ini keys of the controls above') if s.find(m) >= 0]
    i = min(starts); code = s[i:s.index('\n/* test only', i)]
    pre = ''
    for name, decl in (('g_opt_deadzone_r', 'int g_opt_deadzone_r=-1;'), ('g_opt_stick_sens_r', 'int g_opt_stick_sens_r=-1;')):
        if name in code and decl.split('=')[0] not in code: pre += decl + '\n'
    return pre + code
code = controls_block((ROOT / 'runtime/svc_hid.c').read_text(encoding='latin-1'))
harness = r'''
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned long long u64;
#define LOG(...) ((void)0)
static int menu, overlay; static u64 now_ns;
int swr_game_menu(void){ return menu; }
int ov_is_open(void){ return overlay; }
u64 plat_ns(void){ return now_ns; }
''' + code + r'''
static int fails, ncase;
static void expect(const char* what, long got, long want){ ncase++; if(got!=want){ printf("FAIL %s: got %ld want %ld\n",what,got,want); fails++; } }
enum { A=1, Y=8, L=0x40 };
/* hold `held` for ms milliseconds, polling every millisecond; count the presses the game sees */
static int presses(u64 held, u64 bit, int ms){ int n=0, was=0; for(int t=0;t<ms;t++){ int on=(auto_repeat(held)&bit)!=0; if(on && !was) n++; was=on; now_ns+=1000000ull; } return n; }
int main(void){
  expect("off: a held button stays down", presses(Y,Y,1000), 1);
  auto_repeat(0);
  hid_ini("auto_repeat_buttons","y");
  expect("10 a second by default", presses(Y,Y,1000), 10);
  auto_repeat(0);
  expect("starts with a press", (long)(auto_repeat(Y)&Y), Y);
  now_ns+=49000000ull; expect("down for half a period", (long)(auto_repeat(Y)&Y), Y);
  now_ns+=2000000ull; expect("then up", (long)(auto_repeat(Y)&Y), 0);
  auto_repeat(0);
  expect("other buttons stay held", presses(Y|A,A,1000), 1);
  auto_repeat(0);
  expect("released: up", (long)auto_repeat(0), 0);
  hid_ini("auto_repeat_rate","15"); expect("15 a second", presses(Y,Y,1000), 15); auto_repeat(0);
  hid_ini("auto_repeat_rate","1"); expect("the rate clamps at 2", presses(Y,Y,1000), 2); auto_repeat(0);
  hid_ini("auto_repeat_rate","99"); expect("the rate clamps at 15", presses(Y,Y,1000), 15); auto_repeat(0);
  hid_ini("auto_repeat_rate","10");
  menu=1; expect("stops in the game's menu: held as is", presses(Y,Y,1000), 1); auto_repeat(0); menu=0;
  overlay=1; expect("stops in the F1 menu", presses(Y,Y,1000), 1); auto_repeat(0); overlay=0;
  hid_ini("auto_repeat_buttons","y,l"); expect("two buttons", presses(Y|L,L,1000), 10); auto_repeat(0);
  hid_ini("auto_repeat_buttons",""); expect("empty again: held", presses(Y,Y,1000), 1);
  if(hid_ini("rumble","50")){ printf("FAIL hid_ini took a key that is not its own\n"); fails++; }
  if(fails) return 1;
  printf("Auto-repeat: %d cases PASS (rate, phase, menus stop it, clamps, lists)\n", ncase);
  return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w').write(harness)
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
