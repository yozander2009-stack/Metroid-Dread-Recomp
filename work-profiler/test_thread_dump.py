# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The guest kernel's thread list, waits and thread dump: the production runtime/kernel.c in a small C harness, with a
memory map that still calls a block mapped after its pages are gone (what a dump of running threads can meet).
A new thread is always listed, a handle closed during a wait frees its object once and only after the wait, and the dump
of a stack that is no longer there goes on. No game files. Run: python -B work-profiler/test_thread_dump.py --cc /path/to/gcc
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
harness = r'''
#include "kernel.c"
#ifdef _WIN32
#include <process.h>
#else
#include <sys/mman.h>
#include <time.h>
#endif
/* ---- what kernel.c needs from the rest of the runtime */
u8* g_mem; __thread void* tls_thread; __thread FILE* g_log_redirect; int g_verbose, g_frames, g_opt_media_turns, g_opt_fast_load; volatile int g_pace_fps;
int fastload_end(void){ return 0; }
u64 g_code_lo, g_code_hi, g_heap_size, g_heap_max; const SwrModule* g_mod; GuestFn* g_disp; GuestFn swr_interp_entry; const RtAPI g_rtapi; char g_ipc_ring[32][80]; u32 g_ipc_ring_n;
void save_backup_finish(void){} void backend_test_guest_start(void){} void launcher_on_exit(void){} void gpu_gl_rec_finish(void){} void log_flush(void){} void plat_prof_mark_main(void){} void plat_diag_guest(struct KThread* t){ (void)t; }
int swr_scenario_seen(void){ return 0; } u64 g_t0_ns(void){ return 0; } void swr_fpcr_apply(CPU* c){ (void)c; } void ipc_handle(KThread* t, u32 h, u64 m){ (void)t; (void)h; (void)m; }
u32 session_new(SvcObj* o){ (void)o; return 0; } SvcObj* svc_open(const char* n){ (void)n; return NULL; } void plat_thread_exit(void){} int plat_thread(PThreadFn f, void* x, size_t s){ (void)f; (void)x; (void)s; return 0; }
u64 mem_find_free(u64 a, u64 b, u64 c, u64 d){ (void)a; (void)b; (void)c; (void)d; return 0; } u64 mem_heap_set(u64 s){ (void)s; return 0; }
int mem_map(u64 a, u64 s, u32 b, u32 c){ (void)a; (void)s; (void)b; (void)c; return 0; } int mem_unmap(u64 a, u64 s){ (void)a; (void)s; return 0; }
int mem_set_state(u64 a, u64 s, u32 b, u32 c){ (void)a; (void)s; (void)b; (void)c; return 0; } int mem_set_attr(u64 a, u64 s, u32 b, u32 c){ (void)a; (void)s; (void)b; (void)c; return 0; }
void fatal(const char* f, ...){ printf("fatal: %s\n",f); exit(3); }
static char lg[1<<21]; static size_t lgn;
void logf_(int lv, const char* f, ...){ (void)lv; va_list ap; va_start(ap,f); int n=vsnprintf(lg+lgn,sizeof lg-lgn,f,ap); va_end(ap); if(n>0 && lgn+(size_t)n<sizeof lg) lgn+=(size_t)n; }
#ifdef _WIN32
void pm_init(PMutex* m){ InitializeSRWLock(&m->l); } void pm_lock(PMutex* m){ AcquireSRWLockExclusive(&m->l); } void pm_unlock(PMutex* m){ ReleaseSRWLockExclusive(&m->l); }
void pc_init(PCond* c){ InitializeConditionVariable(&c->c); } void pc_signal(PCond* c){ WakeConditionVariable(&c->c); } void pc_broadcast(PCond* c){ WakeAllConditionVariable(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ return !SleepConditionVariableSRW(&c->c,&m->l,ns<0? INFINITE : (DWORD)(ns/1000000+1),0); }
u64 plat_ns(void){ return GetTickCount64()*1000000ull; } void plat_sleep_ns(i64 ns){ Sleep((DWORD)(ns/1000000)); } void plat_yield(void){ SwitchToThread(); }
static u8* reserve(u64 n){ return VirtualAlloc(NULL,n,MEM_RESERVE,PAGE_NOACCESS); }
static void commit(u64 a){ VirtualAlloc(GP(a),4096,MEM_COMMIT,PAGE_READWRITE); } static void drop(u64 a){ VirtualFree(GP(a),4096,MEM_DECOMMIT); }
typedef HANDLE Th; static unsigned __stdcall run(void* f){ ((void(*)(void))f)(); return 0; }
static Th start(void (*f)(void)){ return (Th)_beginthreadex(NULL,0,run,f,0,NULL); } static void join(Th t){ WaitForSingleObject(t,INFINITE); }
#else
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); } void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); } void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
void pc_init(PCond* c){ pthread_cond_init(&c->c,NULL); } void pc_signal(PCond* c){ pthread_cond_signal(&c->c); } void pc_broadcast(PCond* c){ pthread_cond_broadcast(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ if(ns<0) return pthread_cond_wait(&c->c,&m->l)!=0; struct timespec t; clock_gettime(CLOCK_REALTIME,&t); u64 e=(u64)t.tv_nsec+(u64)ns; t.tv_sec+=(time_t)(e/1000000000ull); t.tv_nsec=(long)(e%1000000000ull); return pthread_cond_timedwait(&c->c,&m->l,&t)!=0; }
u64 plat_ns(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (u64)t.tv_sec*1000000000ull+(u64)t.tv_nsec; }
void plat_sleep_ns(i64 ns){ struct timespec t={(time_t)(ns/1000000000),(long)(ns%1000000000)}; nanosleep(&t,NULL); } void plat_yield(void){}
static u8* reserve(u64 n){ return mmap(NULL,n,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE,-1,0); }
static void commit(u64 a){ mprotect(GP(a),4096,PROT_READ|PROT_WRITE); } static void drop(u64 a){ mprotect(GP(a),4096,PROT_NONE); }
typedef pthread_t Th; static void* run(void* f){ ((void(*)(void))f)(); return NULL; }
static Th start(void (*f)(void)){ pthread_t t; pthread_create(&t,NULL,run,f); return t; } static void join(Th t){ pthread_join(t,NULL); }
#endif
#define BLK 0x10000000ull   /* one block, 1 MB, always "mapped" for mem_query */
u64 kmem_alloc(u64 s, u32 a, u32 b){ (void)s; (void)a; (void)b; return BLK; }
void mem_query(u64 a, MemBlock* b){ memset(b,0,sizeof *b); if(a>=BLK && a<BLK+0x100000){ b->addr=BLK; b->size=0x100000; b->state=MS_NORMAL; b->perm=PERM_RW; } else { b->addr=a&~4095ull; b->size=4096; } }

static int fails, ncase;
static void expect(const char* what, long long got, long long want){ ncase++; if(got!=want){ printf("FAIL %s: got %lld want %lld\n",what,got,want); fails++; } }
static int listed(KThread* t){ int n=0; for(int i=0;i<g_nthreads;i++) n+= g_threads[i]==t; return n; }
/* a waitable object that counts its destruction instead of being freed */
static KEvent ev[3]; static volatile int destroyed[3]; static void ev_gone(KObj* o){ destroyed[(KEvent*)o-ev]++; }
static u32 hnd[3]; static KThread* wt; static u32 wn; static i64 wtime; static volatile u32 wres, widx;
static void waiter(void){ tls_thread=wt; u32 idx=99; u32 r=svc_wait_sync(wt,BLK+0x100,wn,wtime,&idx); widx=idx; wres=r; }
/* start a wait on n handles, and return once it sleeps */
static Th begin(u32 n, i64 timeout, int same){
  for(int i=0;i<3;i++){ memset(&ev[i],0,sizeof ev[i]); ev[i].o.type=KO_EVENT; ev[i].o.is_signaled=ev_sig; ev[i].o.destroy=ev_gone; ev[i].o.name="test"; destroyed[i]=0; hnd[i]=h_new(&ev[i].o); }
  for(u32 i=0;i<n;i++) gw32(BLK+0x100+i*4,hnd[same? 0 : i]);
  wn=n; wtime=timeout; wres=~0u; Th t=start(waiter);
  for(int k=0;k<2000;k++){ pm_lock(&g_klock); int on=ev[0].o.nwait>0; pm_unlock(&g_klock); if(on) break; plat_sleep_ns(1000000); }
  return t; }

int main(void){
  setvbuf(stdout,NULL,_IONBF,0);
  pm_init(&g_klock); pm_init(&g_arb_lk); g_mem=reserve(0x20000000ull); commit(BLK); commit(BLK+0x1000);

  /* the list */
  static KThread* all[600]; int miss=0;
  for(int i=0;i<600;i++){ all[i]=kthread_create(0x1000,0,0,44,0); all[i]->state=1; if(listed(all[i])!=1) miss++; if(i>=20) all[i-10]->state=2; }   /* the first 10 and the last 10 stay alive */
  expect("every new thread is listed once",miss,0);
  expect("the count stays at the table's size",g_nthreads,256);
  miss=0; for(int i=0;i<10;i++) miss+= listed(all[i])!=1; for(int i=590;i<600;i++) miss+= listed(all[i])!=1;
  expect("live threads keep their slot",miss,0);
  { KThread* c=kthread_create(0,0,0,44,0); expect("created, not started: listed",listed(c),1);
    for(int i=0;i<300;i++) kthread_create(0,0,0,44,0)->state=2;
    expect("created, not started: its slot is not taken",listed(c),1); }
  for(int i=0;i<256;i++) g_threads[i]->state=1;
  { KThread* c=kthread_create(0,0,0,44,0); expect("256 live threads: not listed, no crash",listed(c),0); }

  /* waits */
  wt=kthread_create(0,0,0,30,1); Th t;
  t=begin(1,-1,0); h_close(hnd[0]); expect("closed during a wait: still there",destroyed[0],0); expect("closed during a wait: still waiting",wres,~0u);
  kevent_signal(&ev[0]); join(t); expect("signalled after the close: result",wres,0); expect("signalled after the close: gone once",destroyed[0],1);
  t=begin(2,-1,0); h_close(hnd[1]); kevent_signal(&ev[1]); join(t); expect("second object: index",widx,1); expect("second object: gone once",destroyed[1],1);
  expect("second object: the open one stays",destroyed[0],0); expect("second object: only the handle's reference is left",ev[0].o.refs,1);
  t=begin(1,50000000,0); h_close(hnd[0]); join(t); expect("time over: result",wres,R_TIMEOUT); expect("time over: gone once",destroyed[0],1); expect("time over: no waiter left",ev[0].o.nwait,0);
  t=begin(1,-1,0); h_close(hnd[0]); pm_lock(&g_klock); wt->cancel=1; wake(wt,0); pm_unlock(&g_klock); join(t); expect("cancelled: result",wres,R_CANCELLED); expect("cancelled: gone once",destroyed[0],1);
  t=begin(3,-1,1); h_close(hnd[0]); kevent_signal(&ev[0]); join(t); expect("the same handle three times: gone once",destroyed[0],1);
  begin(1,0,0); plat_sleep_ns(50000000); expect("no wait at all: result",wres,R_TIMEOUT); expect("no wait at all: references",ev[0].o.refs,1);

  /* the dump: a stack whose second frame is on a page that is gone, though the map still shows it */
  for(int i=0;i<g_nthreads;i++) g_threads[i]->state=2;
  KThread* d=g_threads[0]; d->state=1; d->cpu.x[29]=BLK+0x1000; strcpy(d->name,"dumped"); g_main=d;
  gw64(BLK+0x1000,BLK+0x5000); gw64(BLK+0x1008,0xABCD10);
  d->wait_kind=4; d->wait_addr=BLK+0x9004;   /* the word it waits on is gone too */
  size_t n=0; char* m=kernel_dump_threads_mem("second 15, frames 900\n",&n);
  expect("dump in memory: made",m!=NULL,1);
  if(m){ m=realloc(m,n+1); m[n]=0;
    expect("dump: the first line",!strncmp(m,"second 15, frames 900\n---- game thread state ----\n",50),1);
    expect("dump: the frame that is there",strstr(m,"stack: abcd10 0\n")!=NULL,1);
    expect("dump: complete",n>41 && !strcmp(m+n-1,"\n") && strstr(m,"last IPCs:")!=NULL,1);
    expect("dump: nothing in the log",lgn,0);
    kernel_dump_threads(); lg[lgn]=0;
    expect("dump to the log: the same text",!strcmp(lg,m+22),1); free(m); }
  gw32(BLK+0x1ffc,0x11223344); g_peek.page1=0;
  expect("a word across two pages, the second gone",(long long)peek(BLK+0x1ffc,8),0);
  expect("past the end of memory",(long long)peek(AS_SIZE-4,8),0);
  g_peek.page1=0; drop(BLK+0x1000); expect("a page that is gone",(long long)peek(BLK+0x1008,8),0);
  if(!fails) printf("Threads, waits and dump: %d cases PASS\n",ncase);
  return fails!=0; }
'''
cc = Path(a.cc)
env = dict(os.environ)
if cc.parent != Path('.'): env['PATH'] = str(cc.parent) + os.pathsep + env['PATH']
with tempfile.TemporaryDirectory(prefix='mdr-threads-') as d:
    src = Path(d) / 'harness.c'
    exe = Path(d) / ('harness.exe' if os.name == 'nt' else 'harness')
    src.write_text(harness, encoding='latin-1')
    subprocess.run([a.cc, '-O2', '-w', '-fno-strict-aliasing', '-I', str(ROOT / 'runtime'), str(src), '-o', str(exe),
                    *(['-static'] if os.name == 'nt' else ['-lpthread', '-lm'])], check=True, env=env)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    print(r.stdout, end='')
    if r.returncode: raise SystemExit('exit code 0x%x' % (r.returncode & 0xffffffff))
