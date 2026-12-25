# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Faster start at a station (fast_station_start in runtime/animspeed.c): the production file with made-up game memory. The
game's limit is written only with the option on, put back when it goes off, and a value set by something else is kept.
No game files.
Run: python -B work-profiler/test_station_start.py --cc /path/to/gcc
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
#include "animspeed.c"
int g_opt_skip_rides; void ride_event(int e, u64 c){ (void)e; (void)c; }
u8* g_mem; int g_verbose; void* g_code_mod;
void logf_(int l, const char* f, ...){ (void)l; (void)f; } u64 plat_ns(void){ return 0; } u64 swr_unfrozen_ns(void){ return 0; } void* plat_dl_sym(void* h, const char* n){ (void)h; (void)n; return NULL; }
static int fails; static void ok(int c, const char* w){ printf("%s %s\n",c?"ok  ":"FAIL",w); if(!c) fails++; }
#define T 0x9E00000ull
static f32 get(void){ f32 v; memcpy(&v,GP(T+36),4); return v; } static void set(f32 v){ memcpy(GP(T+36),&v,4); }
int main(void){ g_mem=calloc(1,0x9F00000); u64 t=T;
  ok(animspeed_ini("fast_station_start","1")==1,"the ini key is known"); station_start_frame(); ok(1,"before the game made its settings: nothing");
  memcpy(GP(STATION_TUNABLES),&t,8); animspeed_ini("fast_station_start","0"); station_start_frame(); ok(get()==0.0f,"option off: the game's value stays");
  animspeed_ini("fast_station_start","1"); station_start_frame(); station_start_frame(); ok(get()==0.5f,"option on: 0.5 s");
  set(0.0f); station_start_frame(); ok(get()==0.5f,"the game loads its value again: 0.5 s again");
  animspeed_ini("fast_station_start","0"); station_start_frame(); ok(get()==0.0f,"off again: the game's value is back");
  set(3.0f); station_start_frame(); ok(get()==3.0f,"off: another value is kept");
  animspeed_ini("fast_station_start","1"); station_start_frame(); ok(get()==0.5f,"on: a longer limit is shortened"); animspeed_ini("fast_station_start","0"); station_start_frame(); ok(get()==3.0f,"and put back");
  set(0.2f); animspeed_ini("fast_station_start","1"); station_start_frame(); ok(get()==0.2f,"a shorter limit is kept");
  printf("%s\n",fails? "FAILED" : "all passed"); return fails!=0; }
'''

with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
    src = Path(t) / 'harness.c'
    src.write_text(harness)
    exe = Path(t) / ('t.exe' if os.name == 'nt' else 't')
    subprocess.run([a.cc, '-O2', '-w', '-D_GNU_SOURCE', '-I', str(ROOT / 'runtime'), str(src), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([str(exe)]).returncode)
