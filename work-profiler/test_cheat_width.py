# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Cheat opcodes with a bad width (runtime/cheats.c): the cheat interpreter itself, without game files.

Every width a cheat file can name (0..15) through every opcode that reads or writes memory: only 1, 2, 4 and 8 bytes
reach it, nothing is written past the value, and the opcode C0 comparison still works.

Run: python work-profiler/test_cheat_width.py --cc gcc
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
src = (ROOT / 'runtime/cheats.c').read_text(encoding='utf-8')


def cut(start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


harness = r"""
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
typedef struct { u64 addr, size; u32 state, perm; } MemBlock;
enum { MS_FREE=0, MS_INACCESSIBLE=0x10, MS_CODEDATA=0x07FEBD04, PERM_R=1, PERM_W=2 };
static u8 mem[4096]; static int widest;
#define GP(a) (mem+(a))
static void mem_query(u64 a, MemBlock* b){ (void)a; b->addr=0; b->size=sizeof mem; b->state=5; b->perm=3; }
static void* t_memcpy(void* d, const void* s, size_t n){ if((int)n>widest) widest=(int)n; assert(n<=8); return memcpy(d,s,n); }
#define memcpy t_memcpy
#define TRACE(c,...) do{ (void)(c); }while(0)
#define CH_OPS 64
typedef struct { char name[64]; u32 op[CH_OPS], n; int traced; } Cheat;
static volatile u64 g_cheat_keys;
static u64 base_of(u32 m){ (void)m; return 0; }
static u64 g_text_lo=1, g_text_hi=0;
static int code_write(Cheat* c, u64 a, u32 w, u64 v){ (void)c; (void)a; (void)w; (void)v; return 0; }
@CORE@
#undef memcpy
static Cheat C;
static void go(const u32* p, u32 n){ memset(&C,0,sizeof C); for(u32 i=0;i<n;i++) C.op[i]=p[i]; C.n=n; run(&C); }
int main(void){
  for(u32 w=0;w<16;w++){
    int ok= w==1||w==2||w==4||w==8;
    u64 v=0x1122334455667788ull; memset(mem,0x5A,sizeof mem);
    assert(rd(64,w,&v)==ok && (ok || v==0x1122334455667788ull));
    memset(mem,0,sizeof mem); assert(wr(&C,64,w,~0ull)==ok);
    for(int i=0;i<128;i++) assert(mem[i]==(ok && i>=64 && i<64+(int)w? 0xFF : 0));
    /* C0: every operand form, then a 4-byte write when the comparison is met */
    for(u32 x=0;x<8;x++){ u32 p[16], n=0;
      p[n++]=0xC0000000u|w<<20|5u<<16|x<<8; if(x==0||x==2||x==4) p[n++]=0; if(x==4 && w==8) p[n++]=0;
      p[n++]=0x04000000; p[n++]=512; p[n++]=0x99; p[n++]=0x20000000;
      memset(mem,0,sizeof mem); go(p,n); assert(mem[512]==(ok && x<=5? 0x99 : 0)); }
    /* 1 (compare), 5 (load), 6 (store by register), A (store a register), 0 (store) */
    { u32 a[]={0x10050000u|w<<24,64,0,0}, b[]={0x50000000u|w<<24,64}, c[]={0x60000000u|w<<24,0,1}, d[]={0xA0000000u|w<<24}, e[]={w<<24,64,1,0};
      go(a,w==8? 4 : 3); go(b,2); go(c,3); go(d,1); go(e,w==8? 4 : 3); } }
  assert(widest==8);
  puts("cheat widths: all 16 through every opcode, only 1, 2, 4 and 8 reach memory"); return 0; }
""".replace('@CORE@', cut('static int width_ok(', "/* a write into main's code") + cut('static int wr(', '/* what a cheat can do here'))
with tempfile.TemporaryDirectory() as d:
    c, x = Path(d) / 't.c', Path(d) / 't.exe'
    c.write_text(harness, encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-w', str(c), '-o', str(x)], check=True)
    sys.exit(subprocess.run([str(x)]).returncode)
