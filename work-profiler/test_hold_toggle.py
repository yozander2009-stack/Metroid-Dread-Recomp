# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Hold-to-toggle: exercise the production code (svc_hid.c buttons_parse, hold_toggle and hid_ini) in a small C
harness, with the menu checks (ov_is_open, swr_game_menu) under the test's control. No game files needed.
Run: python -B work-profiler/test_hold_toggle.py --cc /path/to/gcc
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
static int menu, overlay;
int swr_game_menu(void){ return menu; }
int ov_is_open(void){ return overlay; }
u64 plat_ns(void){ return 0; }
''' + code + r'''
static int fails, ncase;
static void expect(const char* what, u64 got, u64 want){ ncase++; if(got!=want){ printf("FAIL %s: got %llx want %llx\n",what,got,want); fails++; } }
enum { A=1, B=2, Y=8, L=0x40, ZR=0x200, PLUS=0x400, UP=0x2000 };
int main(void){
  expect("parse", buttons_parse("l, ZR ,bogus,y"), L|ZR|Y);
  expect("parse empty", buttons_parse(""), 0);
  expect("parse plus is not a choice", buttons_parse("plus,minus"), 0);
  /* empty list: the buttons as pressed */
  expect("off: press", hold_toggle(L|A), L|A); expect("off: release", hold_toggle(0), 0);
  hid_ini("toggle_buttons","l");
  expect("press latches", hold_toggle(L), L);
  expect("release keeps it", hold_toggle(0), L);
  expect("other buttons pass", hold_toggle(B|UP), L|B|UP);
  expect("held across polls", hold_toggle(0), L);
  expect("the second press lets go", hold_toggle(L), 0);
  expect("released after the second press", hold_toggle(0), 0);
  expect("third press latches", hold_toggle(L), L); hold_toggle(0);
  menu=1; expect("the game's menu lets go", hold_toggle(0), 0);
  expect("in a menu the button passes through as pressed", hold_toggle(L), L);
  expect("and lets go when released", hold_toggle(0), 0);
  expect("other buttons pass in a menu", hold_toggle(PLUS), PLUS);
  menu=0; expect("after the menu: still up", hold_toggle(0), 0);
  hold_toggle(L); hold_toggle(0);
  overlay=1; expect("the F1 menu lets go", hold_toggle(0), 0);
  hold_toggle(L); overlay=0; expect("L held while the menu closes does not latch", hold_toggle(L), 0); hold_toggle(0);
  hid_ini("toggle_buttons","l"); hold_toggle(0); hold_toggle(L); hold_toggle(0);
  hid_ini("toggle_buttons","zr"); expect("a button taken off the list lets go", hold_toggle(0), 0);
  hid_ini("toggle_buttons",""); expect("empty again: as pressed", hold_toggle(ZR), ZR);
  if(hid_ini("mouse_buttons","y")){ printf("FAIL hid_ini took a key that is not its own\n"); fails++; }
  if(fails) return 1;
  printf("Hold-to-toggle: %d cases PASS (parse, latch, release, menus let go, list changes)\n", ncase);
  return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w').write(harness)
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
