# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Practice tools without a Randovania seed (#175): the generated Lua hook runs with swr_randovania_enabled off, and the
runtime never turns that flag on for it. The flag also selects the seed's instruction patches, one of which takes the
Phantom Cloak out of Corpius's reward; that reward is built by a static constructor, so "off a moment later" is too late.
Run: python work-profiler/test_practice_no_seed.py --cc gcc
"""
from pathlib import Path
import argparse
import os
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'dread')]
import randovania as r

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()

DECL = 'void %s(CPU* RESTRICT c, u64 e){\n%s\n}'
C = '''
#include <stdio.h>
typedef unsigned long long u64; typedef unsigned char u8;
#define RESTRICT
typedef struct { u64 x[32], pc; } CPU;
unsigned swr_randovania_enabled; void (*swr_randovania_lua)(CPU*,u64); static int hook, reward;
static void on_lua(CPU* c, u64 L){ (void)c; hook+= L==7; }
''' + r.wrap_function('F_1', DECL % ('F_1', ' (void)c; (void)e; reward=1;'), DECL % ('F_1', ' (void)c; (void)e; reward=2;')) + '\n' \
    + r.wrap_lua_open('F_2', DECL % ('F_2', ' (void)e; c->pc=c->x[30];'), 100) + '''
int main(void){
  CPU c={0}; int bad=0;
#define T(what,x) do{ if(!(x)){ printf("FAIL: %s\\n",what); bad++; } }while(0)
  c.x[0]=7; c.x[30]=5; F_2(&c,100); T("no hook set: nothing runs",hook==0);
  swr_randovania_lua=on_lua;
  F_1(&c,0); T("practice tools alone: the game's own reward",reward==1);
  F_2(&c,100); T("practice tools alone: the Lua hook runs",hook==1);
  swr_randovania_enabled=1;
  F_1(&c,0); T("seed: the seed's reward",reward==2);
  F_2(&c,100); T("seed: the Lua hook runs",hook==2);
  return bad; }
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = Path(d) / 't.c', Path(d) / 't.exe'
    src.write_text(C)
    subprocess.run([a.cc, '-O1', '-w', str(src), '-o', str(exe)], check=True)
    bad = subprocess.run([str(exe)]).returncode

rt = (ROOT / 'runtime' / 'rdv_remote.c').read_text(encoding='utf-8')
if re.search(r'\*\s*enabled\s*=\s*1', rt):
    print('FAIL: rdv_remote.c turns the seed flag on'); bad += 1
if r.LUA_ALONE not in rt:
    print('FAIL: rdv_remote.c does not ask for game code whose hook runs without a seed'); bad += 1
print('practice tools without a seed:', 'FAILED' if bad else 'OK')
sys.exit(bool(bad))
