"""The particle buffer pool's bounds check (dread_v210_patches.json, code_011.c, L_8174F1C): runs the game's own take
(F_8174D48) and give-back (F_8173AE4) functions, cut out of a build folder's code_011.c, on a small made-up pool. When every
buffer is taken an effect must be skipped, its other buffer given back exactly once, and nothing read past the list.
Needs game code made by setup, so it is no part of the repository's own tests.
Run: python -B work-profiler/test_particle_pool.py --cc /path/to/gcc --code ".../Metroid Dread_build/code_011.c"
"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--code', required=True)
a = ap.parse_args()
text = Path(a.code).read_bytes().decode('latin-1').replace('\r\n', '\n')


def cut(name):
    return re.search(r'(?m)^void %s\(CPU\* RESTRICT c, u64 e\)\{.*?^\}\n' % name, text, re.S).group()


harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include "cpu.h"
#undef CALLDYN
#define CALLDYN(t) do{ (void)(t); c->pc=c->x[30]; }while(0)   /* the effect's geometry writer: nothing to do here */
static int swr_particle_pool=4;
#define STUB(n) static void n(CPU* c, u64 e){ c->pc=c->x[30]; }
STUB(F_8166D70) STUB(F_81672F0) STUB(F_8166E60) STUB(F_8166E10) STUB(F_819FB0C)
''' + cut('F_8174D48') + cut('F_8173AE4') + r'''
#define GOT 164409344ull
enum { N=4, BASE=0x100000, LIST=BASE+0x1000, PEND=BASE+0x2000, ENT=BASE+0x3000, OBJ=BASE+0x10000 };
static u8* M; static CPU cpu; static int bad;
#define CHECK(x) do{ if(!(x)){ printf("FAIL line %d: %s\n",__LINE__,#x); bad=1; } }while(0)
static u64 cell(int k){ return BASE+0x100+k*16; }
enum { C_IDX,C_STAGE,C_SUM,C_MAX,C_IB,C_COUNT,C_FRAME,C_NPEND,C_STAGES };
static u64 obj(int i){ return OBJ+i*0x1000; }
static void init(void){
  static const struct{ int off,c; } g[]={{1928,C_IDX},{1944,C_STAGE},{1952,C_SUM},{1960,C_MAX},{1976,C_IB},{2000,C_COUNT},{2008,C_FRAME},{2016,C_NPEND},{1920,C_STAGES}};
  memset(M+BASE,0,0x40000);
  for(int i=0;i<9;i++) WR64(GOT+g[i].off,cell(g[i].c));
  WR64(GOT+1992,LIST); WR64(GOT+2024,PEND);
  WR64(cell(C_IB),0x1111); WR64(cell(C_STAGES),BASE+0x800); WR64(BASE+0x800,0x5000); WR64(BASE+0x808,0x6000); WR32(cell(C_FRAME),1);
  for(int i=0;i<N;i++){ WR64(LIST+i*8,ENT+i*16); WR64(ENT+i*16,0x9000+i); WR32(ENT+i*16+8,0xFFFFFFFF); }
  WR64(LIST+N*8,0);   /* past the list: taking it would write through address 8 */
  for(int i=0;i<8;i++){ WR32(obj(i)+912,3); WR8(obj(i)+1083,1); WR64(obj(i)+568,obj(i)+0x800); }
}
static void call(void (*f)(CPU*,u64),u64 e,u64 x0){ memset(&cpu,0,sizeof cpu); cpu.mem=M; cpu.x[31]=BASE+0x3F000; cpu.x[0]=x0; cpu.x[30]=0x1234; cpu.x[19]=77; cpu.x[28]=88;
  f(&cpu,e); CHECK(cpu.pc==0x1234); CHECK(cpu.x[31]==BASE+0x3F000); if(e==135744840){ CHECK(cpu.x[19]==77); CHECK(cpu.x[28]==88); } }
#define take(i) call(F_8174D48,135744840,obj(i))
#define frame() call(F_8173AE4,135740132,0)
static int owned(void){ int n=0; for(int i=0;i<8;i++) n+=(RD64(obj(i)+928)!=0)+(RD64(obj(i)+936)!=0); return n; }
static void whole(void){   /* every buffer is in the list once; the taken ones are those the effects hold */
  int seen[N]={0}; for(int i=0;i<N;i++){ u64 e=RD64(LIST+i*8); int k=(int)((e-ENT)/16); CHECK(e>=ENT && k<N && !seen[k]); if(k<N) seen[k]=1; }
  CHECK(RD32(cell(C_COUNT))==(u32)owned()); }
static int empty(int i){ return !RD64(obj(i)+928) && !RD64(obj(i)+936) && !RD64(obj(i)+544) && !RD64(obj(i)+552); }
int main(void){
  M=(u8*)calloc(1,0x9D00000); if(!M) return 2;
  for(int first=0;first<2;first++){   /* both halves of the double buffer */
    init(); WR32(cell(C_IDX),first);
    for(int i=0;i<3;i++) take(i);                      /* frame 1: three effects take one buffer each */
    CHECK(owned()==3); CHECK(RD64(obj(0)+552)!=0); whole();
    frame(); take(0);                                  /* frame 2: the fourth and last one */
    CHECK(owned()==4); CHECK(RD64(obj(0)+552)!=0); whole();
    u64 st=RD64(cell(C_STAGE));
    take(1);                                           /* none left: skipped; the buffer it held goes to the pending list */
    CHECK(empty(1)); CHECK(RD32(cell(C_NPEND))==1); CHECK(RD32(cell(C_COUNT))==4); CHECK(RD64(cell(C_STAGE))==st);
    take(1); CHECK(RD32(cell(C_NPEND))==1);             /* asked again in the same frame: nothing given back twice */
    take(5); CHECK(empty(5)); CHECK(RD32(cell(C_NPEND))==1);   /* an effect that never had one */
    frame(); whole(); CHECK(owned()==3);
    take(5); CHECK(RD64(obj(5)+552)!=0); CHECK(owned()==4); whole();   /* next frame there is one again */
    for(int f=0;f<200;f++){ frame(); for(int i=0;i<8;i++) take((i+f)&7); }   /* eight effects on four buffers for a while */
    frame(); whole();
    for(int i=0;i<8;i++){ WR32(obj(i)+912,0); take(i); CHECK(empty(i)); }
    frame(); whole(); CHECK(RD32(cell(C_COUNT))==0);   /* none lost */
  }
  puts(bad? "FAILED" : "PASS: full pool skipped, nothing lost, nothing given back twice"); return bad; }
'''
with tempfile.TemporaryDirectory() as td:
    src, exe = Path(td) / 't.c', Path(td) / 't.exe'
    src.write_text(harness)
    env = dict(os.environ, PATH=str(Path(a.cc).resolve().parent) + os.pathsep + os.environ['PATH'])
    subprocess.run([a.cc, '-O1', '-w', '-fno-strict-aliasing', '-fwrapv', '-I', str(ROOT / 'runtime'), str(src),
                    str(ROOT / 'runtime' / 'cpu_helpers.c'), '-o', str(exe)], check=True, env=env)
    r = subprocess.run([str(exe)], env=env, timeout=60)
    if r.returncode not in (0, 1):
        print('FAILED: crashed (%#x)' % (r.returncode & 0xFFFFFFFF))
    raise SystemExit(r.returncode != 0)
