# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The guest clock (main.c guest_ns) while fast forward, slow motion, the freeze and F7's smooth-recording clock change
its rate from another thread: the production code in a small C harness with plat_ns under the test's control. The rate
changes at the worst moment (between a reader's entry and its lock), then a short stress run with real threads.
No game files. Run: python -B work-profiler/test_game_clock.py --cc /path/to/gcc [--source other/main.c]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--source', default=str(ROOT / 'runtime/main.c'))
a = ap.parse_args()
s = Path(a.source).read_text(encoding='latin-1')
code = s[s.index('volatile int g_vt_on'):s.index('/* vsync ticks on guest time */')]
harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
typedef unsigned long long u64; typedef long long i64; typedef unsigned u32;
#define LOG(...) ((void)0)
typedef struct { pthread_mutex_t l; } PMutex;
static struct { u64 buttons; } g_pad; int g_opt_ff, g_opt_ff_speed=3, g_opt_ff_hold, g_opt_game_speed=100; static u64 g_t0; static int g_frames;
void backend_ff_status(int a, int b){ (void)a; (void)b; }
double animspeed_poll(void){ return 1.0; }   /* no fast ride */
void travelmap_poll(void){}
void rideskip_poll(void){}
u64 gpu_busy_ns(void){ return 0; }
static u64 now_ns=1000000000ull; static int real;
#include <time.h>
u64 plat_ns(void){ if(!real) return now_ns; struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (u64)t.tv_sec*1000000000ull+t.tv_nsec; }
/* the other thread's move, made just before this lock is taken */
static void (*between)(void);
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); }
void pm_lock(PMutex* m){ if(between){ void (*f)(void)=between; between=NULL; now_ns+=500; f(); now_ns+=100; } pthread_mutex_lock(&m->l); }
void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
''' + code + r'''
static int fails, ncase; static u64 last;
/* the clock must stay within `slack` ns of where it was plus what can have passed, and never step back */
static void step(const char* what, u64 slack){ ncase++; u64 v=guest_ns();
  if(v<last || v-last>slack){ printf("FAIL %s: %llu -> %llu\n",what,last,v); fails++; } last=v; }
static void freeze_on(void){ swr_clock_freeze(1); } static void freeze_off(void){ swr_clock_freeze(0); }
static void speed(int pct){ g_opt_game_speed=pct; ff_poll(); }
static void slow(void){ speed(50); } static void normal(void){ speed(100); }
static void ff_on(void){ g_opt_ff=1; g_ff_presses++; ff_poll(); }
static void rec_on(void){ vt_set(1); } static void rec_frame(void){ vt_frame(); }
static volatile int stop;
static void* reader(void* p){ int* bad=p; u64 l=guest_ns(); while(!stop){ u64 v=guest_ns(); if(v<l || v-l>5000000000ull){ *bad=1; break; } l=v; } return NULL; }
int main(void){
#ifdef NEW_CODE
  pm_init(&g_ff_m);
#endif
  last=guest_ns(); step("steady",0);
  now_ns+=1000000; step("real time",1000000);
  freeze_on(); last=guest_ns(); now_ns+=5000000000ull; step("frozen: stands still",0);
  between=freeze_off; step("unfrozen during a read",600);
  between=freeze_on; step("frozen during a read",600); freeze_off();
  between=slow; step("slow motion on during a read",600);
  now_ns+=1000000; step("half speed",500000);
  between=normal; step("slow motion off during a read",600);
  between=ff_on; step("fast forward on during a read",2000);
  now_ns+=1000000; step("three times as fast",3000000);
  { u64 r=now_ns-g_t0; between=freeze_on; step("freeze over fast forward",2000); swr_clock_freeze(0); now_ns+=1000000; step("back to three times",3010000); (void)r; }
  now_ns+=600000000000ull; guest_ns(); last=guest_ns();   /* ten minutes of it: 20 minutes ahead of real time */
  vt_set(1); now_ns+=16000000; { u64 v0=last; step("F7 after a fast forward",16001000); if(last==v0){ printf("FAIL F7 after a fast forward: the clock stands still\n"); fails++; } }
  between=rec_frame; step("F7: the rate changes during a read",2000);
  between=rec_on; step("F7: again during a read",2000);
  now_ns+=1000000; step("F7: goes on",1001000);
  vt_set(0); step("F7 off: goes on from there",2000); now_ns+=1000000; { u64 v0=last; step("F7 off: three times as fast again",3000001); if(last-v0<2999000){ printf("FAIL F7 off: fast forward is lost\n"); fails++; } }
  freeze_on(); last=guest_ns(); now_ns+=1000000; step("F7 off: a freeze holds the clock",0); freeze_off();
  vt_set(1); now_ns+=1000000; step("F7 a second time",1001000); vt_set(0); vt_set(0); step("F7 off twice",2000);
  { u64 u0=swr_unfrozen_ns(); now_ns+=1000; freeze_on(); freeze_on(); now_ns+=70000000000ull; ncase++; u64 u1=swr_unfrozen_ns(); freeze_off(); freeze_off(); now_ns+=1000; u64 u2=swr_unfrozen_ns();
    if(u1-u0!=1000 || u2-u0!=2000){ printf("FAIL time without the freezes: %llu %llu\n",u1-u0,u2-u0); fails++; } }
  /* threads: the rate changes while three threads read */
  g_vt_mi=0; g_vt_max=0; g_ff_off=0; g_ff_r0=0; g_ff_s=1.0; g_ff_used=0; g_t0=0; real=1; g_t0=plat_ns();
  static int bad[3]; pthread_t t[3]; for(int i=0;i<3;i++) pthread_create(&t[i],NULL,reader,&bad[i]);
  u64 end=plat_ns()+400000000ull; long n=0; while(plat_ns()<end){ swr_clock_freeze(n&1); n++; } stop=1;
  for(int i=0;i<3;i++){ pthread_join(t[i],NULL); if(bad[i]){ printf("FAIL threads: the clock jumped (reader %d)\n",i); fails++; } } ncase++;
  if(fails) return 1;
  printf("Game clock: %d cases PASS (worst-moment rate changes, F7 after a fast forward, %ld changes against 3 readers)\n",ncase,n);
  return 0; }
'''
if 'pm_init(&g_ff_m); mi=1' not in code: harness = '#define NEW_CODE 1\n' + harness
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w').write(harness)
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe, '-lpthread'], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
