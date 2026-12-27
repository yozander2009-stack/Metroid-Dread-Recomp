# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""dynamic_vertex_input_on.txt (runtime/snxvk_glue.c): only for the GPU and driver that wrote it.

Extracts the production functions: written after an early device loss, kept on the same GPU and driver, dropped on
another driver, another GPU, in the old format, and after a loss with it on. gpu_lost.txt, next to it: five starts with
a marker per draw after a lost device, on the same GPU and driver only.
Run: python work-profiler/test_dyn_vi_file.py --cc /path/to/gcc
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = parser.parse_args()
source = (ROOT / 'runtime/snxvk_glue.c').read_text(encoding='utf-8')
s = source.index('static void dyn_vi_path(')
functions = source[s:source.index('void snxvk_gpu_init(void){ if', s)]
head = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t u32;
static char g_cachedir[1024]="";
#define LOG(...) printf(__VA_ARGS__)
#define NAME "dynamic_vertex_input_on.txt"
static int there(void){ FILE* f=fopen(NAME,"rb"); if(f) fclose(f); return f!=NULL; }
'''
body = r'''
int main(void){
  enum { AMD=0x1002, IGPU=0x13c0, D1=0x00800154, D2=0x00800160 };
  assert(!snxvk_dyn_vi_file(AMD,IGPU,D1));                                   /* no file: automatic */
  snxvk_dyn_vi_failed(AMD,IGPU,D1); assert(there());
  assert(snxvk_dyn_vi_file(AMD,IGPU,D1) && snxvk_dyn_vi_file(AMD,IGPU,D1) && there());   /* same GPU and driver: every start */
  assert(!snxvk_dyn_vi_file(AMD,IGPU,D2) && !there());                       /* a driver update */
  snxvk_dyn_vi_failed(AMD,IGPU,D1); assert(!snxvk_dyn_vi_file(AMD,0x73df,D1) && !there());   /* another card */
  FILE* f=fopen(NAME,"wb"); fputs("Native Vulkan lost the GPU device without dynamic vertex input: it is used from the next start on.\n",f); fclose(f);
  assert(!snxvk_dyn_vi_file(AMD,IGPU,D1) && !there());                       /* the file of 0.7.0 and older */
  f=fopen(NAME,"wb"); fclose(f); assert(!snxvk_dyn_vi_file(AMD,IGPU,D1) && !there());   /* empty */
  snxvk_dyn_vi_failed(AMD,IGPU,D1); snxvk_dyn_vi_undo(); assert(!there() && !snxvk_dyn_vi_file(AMD,IGPU,D1));
  assert(!snxvk_lost_starts(AMD,IGPU,D1));                                   /* gpu_lost.txt: none yet */
  snxvk_lost_write(AMD,IGPU,D1);
  for(int i=0;i<5;i++) assert(snxvk_lost_starts(AMD,IGPU,D1));               /* five starts, then it is gone */
  assert(!snxvk_lost_starts(AMD,IGPU,D1) && !(f=fopen("gpu_lost.txt","rb")));
  snxvk_lost_write(AMD,IGPU,D1); assert(!snxvk_lost_starts(AMD,IGPU,D2) && !snxvk_lost_starts(AMD,IGPU,D1));   /* a driver update removes it */
  snxvk_lost_write(AMD,IGPU,D1); assert(!snxvk_lost_starts(AMD,0x73df,D1) && !snxvk_lost_starts(AMD,IGPU,D1));   /* another card too */
  f=fopen("gpu_lost.txt","wb"); fputs("x",f); fclose(f); assert(!snxvk_lost_starts(AMD,IGPU,D1));   /* not readable */
  puts("dynamic vertex input and lost device files: PASS"); return 0; }
'''
with tempfile.TemporaryDirectory() as t:
    c = Path(t) / 't.c'
    exe = Path(t) / 't.exe'
    c.write_text(head + functions + body, encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-w', '-o', str(exe), str(c)], check=True)
    r = subprocess.run([str(exe)], cwd=t, capture_output=True, text=True)
    print((r.stdout + r.stderr).strip())
    raise SystemExit(r.returncode)
