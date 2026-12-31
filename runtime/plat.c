/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
#define _GNU_SOURCE

/* platform glue: threads, timers, VM, files. win32 + posix */
#include "rt.h"
#include <time.h>

__thread void* tls_thread;
int g_verbose = 1;
static FILE* g_logf;
static PMutex g_logm; static int g_logm_ok;

/* The log is written by a thread of its own. A write to the file can take seconds (MEASURED 2026-10-22, native Vulkan
   soak: single writes of 0.4-2.3 s, and the renderer logs on the present path, so each was a frozen frame). The game's
   threads only copy the line into g_lq under g_logm; log_drain writes it out under g_logw. Level 0 (crashes, fatal)
   drains at once, as does log_flush (every normal exit calls it before fflush(NULL)). Records: a u32 header (bit 31:
   to stderr too, bits 16-30: the timestamp prefix's length, bits 0-15: the record's length) and the text */
#define LQ_CAP (1u<<20)
static char *g_lq, *g_lq_out; static u32 g_lq_n; static u64 g_lq_dropped; static int g_lq_on;
static PMutex g_logw; static PCond g_lq_cv;

/* the log a run left when it didn't end normally (a crash, a driver that closed the program, a power cut): kept as
   <name>.crash.log until the next such run, because the log before last is overwritten at every start and players often
   start the game again before they report (#149). Normal ends write "Exit." last; a start that never got to the game
   (the Play screen only) has no "module main" line and is not kept */
static void log_keep_crashed(const char* p, const char* n){
  FILE* f=fopen(p,"rb"); if(!f) return; static char b[65537]; size_t k=fread(b,1,65536,f); b[k]=0;
  int game=0; for(size_t i=0;i<k && !game;i+=strlen(b+i)+1) game= strstr(b+i,"] module main ")!=NULL;
  fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f, sz>400? sz-400 : 0,SEEK_SET); k=fread(b,1,400,f); b[k]=0; for(size_t i=0;i<k;i++) if(!b[i]) b[i]=' ';
  if(!game || strstr(b,"] Exit.") || strstr(b,"program shutdown")){ fclose(f); return; }
  char q[1220]; path_in(q,sizeof q,SP_LOGS,g_exedir,"%s.crash.log",n); FILE* o=fopen(q,"wb"); if(!o){ fclose(f); return; }
  fseek(f,0,SEEK_SET); long left= sz>(8<<20)? 8<<20 : sz;   /* a very long log: its first 4 MB and last 4 MB */
  if(sz>left){ for(long d=0;d<(4<<20) && (k=fread(b,1,65536,f))>0;d+=(long)k) fwrite(b,1,k,o); fprintf(o,"\n[... %ld bytes left out ...]\n",sz-left); fseek(f,sz-(4<<20),SEEK_SET); }
  while((k=fread(b,1,65536,f))>0) fwrite(b,1,k,o);
  fclose(o); fclose(f); }
static void plat_mem_line(char* b, size_t n);
static void log_emit(const char* q, u32 n){
  for(u32 at=0; at+4<=n;){ u32 h; memcpy(&h,q+at,4); at+=4; u32 L=h&0xFFFF, pre=(h>>16)&0x7FFF;
    if(!g_logf){ char p[1200], q[1220]; const char* n=g_exename[0]?g_exename:"switchrecomp";
      /* keep the last run's log (a crash report needs it; the player restarts the game to send it) */
      path_in(p,sizeof p,SP_LOGS,g_exedir,"%s.log",n); path_in(q,sizeof q,SP_LOGS,g_exedir,"%s.previous.log",n); log_keep_crashed(p,n); remove(q); rename(p,q);
      g_logf=fopen(p,"w"); }
    if(g_logf) fwrite(q+at,1,L,g_logf);
    if(h>>31){ fwrite(q+at+pre,1,L-pre,stderr);
#if defined(__ANDROID__)
      { extern void android_log(const char*); char b[2100]; u32 k=L-pre<sizeof b-1? L-pre : (u32)sizeof b-1; memcpy(b,q+at+pre,k); b[k]=0; android_log(b); }
#endif
    }
    at+=L; }
  if(g_logf) fflush(g_logf); }
static void log_drain(void){
  pm_lock(&g_logw);
  pm_lock(&g_logm); char* q=g_lq; u32 n=g_lq_n; u64 dropped=g_lq_dropped; g_lq=g_lq_out; g_lq_out=q; g_lq_n=0; g_lq_dropped=0; pm_unlock(&g_logm);
  u64 t0=plat_ns();
  if(n) log_emit(q,n);
  if(dropped && g_logf){ fprintf(g_logf,"[log: %llu lines dropped, the queue was full]\n",(unsigned long long)dropped); fflush(g_logf); }
  u64 dt=plat_ns()-t0;
  pm_unlock(&g_logw);
  if(dt>250000000ull) logf_(2,"log: a write to the log took %.0f ms (on the log's own thread, not the game's)\n",dt/1e6); }
/* plat_awrite: whole buffers for other files (performance.txt), written by the log's thread in the order they came.
   Not written by log_drain, so a warning's drain on a game thread never waits for them */
typedef struct AwJob { struct AwJob* next; size_t n; int append; char* path; char data[]; } AwJob;
static AwJob *g_aw, *g_aw_last; static size_t g_aw_bytes; static PMutex g_aww;   /* the list: g_logm; the writing: g_aww */
static void aw_write(const char* path, const void* data, size_t n, int append){
  FILE* f=fopen(path,append? "ab" : "wb"); if(!f) return; if(n) fwrite(data,1,n,f); fclose(f); }
static void aw_drain(void){
  pm_lock(&g_aww);
  for(;;){ pm_lock(&g_logm); AwJob* j=g_aw; g_aw=g_aw_last=NULL; g_aw_bytes=0; pm_unlock(&g_logm); if(!j) break;
    while(j){ AwJob* next=j->next; aw_write(j->path,j->data,j->n,j->append); free(j); j=next; } }
  pm_unlock(&g_aww); }
void plat_awrite(const char* path, const void* data, size_t n, int append){
  if(!path || !path[0]) return;
  if(!g_lq_on){ aw_write(path,data,n,append); return; }
  size_t pl=strlen(path)+1; AwJob* j=malloc(sizeof *j+n+pl); if(!j) return;
  j->next=NULL; j->n=n; j->append=append; j->path=j->data+n; if(n) memcpy(j->data,data,n); memcpy(j->path,path,pl);
  pm_lock(&g_logm);
  if(g_aw_bytes+n>(16u<<20)){ pm_unlock(&g_logm); free(j); return; }   /* the disk hasn't answered for a long time */
  if(g_aw_last) g_aw_last->next=j; else g_aw=j; g_aw_last=j; g_aw_bytes+=n; pc_signal(&g_lq_cv);
  pm_unlock(&g_logm); }
void log_flush(void){ if(g_logm_ok){ log_drain(); aw_drain(); } }
/* "memory:" in the log every 2 minutes (and at once when the PC has almost none left), from the log's own thread: a
   player's log then shows a leak as a rising line, and what came before a kill by the system, which leaves no line of its own */
static void mem_log(void){
  static u64 next, low; u64 now=plat_ns(); if(!next) next=now+30000000000ull;
  static u64 chk; int due= now>=next; if(!due && now<chk) return;
  chk=now+5000000000ull; u64 av=plat_mem_free(); int lo= av && av<(400ull<<20) && now>=low; if(!due && !lo) return;
  if(lo) low=now+60000000000ull;
  if(due) next=now+120000000000ull;
  char b[320]; plat_mem_line(b,sizeof b);
  extern void kernel_counts(int*,int*); extern void nv_counts(u64*,int*); int hs, ths, gm; u64 va; kernel_counts(&hs,&ths); nv_counts(&va,&gm);
  logf_(2,"memory: %s, %llu MB of memory free on the PC%s; the game: %d handles, %d threads so far, %d GPU mappings, %llu MB of GPU addresses used\n",
    b,(unsigned long long)(av>>20),lo? " (almost none)" : "",hs,ths,gm,(unsigned long long)(va>>20)); }
static void log_thread(void* a){ (void)a;
  for(;;){ pm_lock(&g_logm); while(!g_lq_n && !g_aw) pc_wait(&g_lq_cv,&g_logm,100000000); pm_unlock(&g_logm); log_drain(); aw_drain(); mem_log(); } }

__thread FILE* g_log_redirect;   /* redirect for the threads.txt dumps so they don't end up in the log; per thread, so other threads keep logging normally */
void logf_(int lvl, const char* fmt, ...){
  if(!g_logm_ok){ pm_init(&g_logm); pm_init(&g_logw); pm_init(&g_aww); pc_init(&g_lq_cv); g_lq=malloc(LQ_CAP); g_lq_out=malloc(LQ_CAP); g_logm_ok=1;
    if(g_lq && g_lq_out && plat_thread(log_thread,NULL,256*1024)==0) g_lq_on=1; }
  char buf[2048]; va_list ap; va_start(ap,fmt); vsnprintf(buf,sizeof buf,fmt,ap); va_end(ap);
  { FILE* rf=g_log_redirect; if(rf){ fputs(buf,rf); return; } }
  static u64 t0; u64 now=plat_ns(); if(!t0) t0=now;
  char tb[24]; snprintf(tb,sizeof tb,"[%7.2f] ",(double)(now-t0)/1e9);
  u32 L=(u32)strlen(buf);
  pm_lock(&g_logm);
  static int bol=1; u32 pre=bol? (u32)strlen(tb) : 0, need=4+pre+L;
  if(!g_lq || !g_lq_out) {}
  else if(g_lq_n+need>LQ_CAP) g_lq_dropped++;
  else { u32 h=(pre+L)|(pre<<16)|((lvl<=1 || g_verbose>=2)? 0x80000000u : 0); int was_empty=!g_lq_n;
    memcpy(g_lq+g_lq_n,&h,4); memcpy(g_lq+g_lq_n+4,tb,pre); memcpy(g_lq+g_lq_n+4+pre,buf,L); g_lq_n+=need;
    if(was_empty) pc_signal(&g_lq_cv); }
  bol= L && buf[L-1]=='\n';
  pm_unlock(&g_logm);
  if(lvl<=0 || !g_lq_on) log_drain();   /* a crash or fatal error: the process ends next */
}

volatile int g_fatal_up;   /* the message below is on screen: main.c's 15 s watchdog stays quiet (#147) */
/* One thread reports the end of the game: the first that comes to fatal(), crash_report() or snxvk's vk_device_lost(); it may
   come again (the last two end in fatal()). Any other waits here for good: a lost GPU device is found by several threads,
   and a second report could end the program while the first one's message is still on screen. Should the first never get to
   its message (stuck in a driver), the next one takes over after 15 s. A waiting window thread still answers its window, which the
   message box needs */
static volatile long long g_fatal_owner;
void fatal_own(void){
#ifdef _WIN32
  long long me=(long long)GetCurrentThreadId();
#else
  long long me=(long long)(size_t)pthread_self();
#endif
  long long seen=0; u64 since=plat_ns();
  for(;;){
#ifdef _WIN32
    long long o=InterlockedCompareExchange64(&g_fatal_owner,me,0);
#else
    long long o=__sync_val_compare_and_swap(&g_fatal_owner,0,me);
#endif
    if(!o || o==me) return;
    if(o!=seen){ seen=o; since=plat_ns(); }
    if(!g_fatal_up && plat_ns()-since>15000000000ull){
#ifdef _WIN32
      if(InterlockedCompareExchange64(&g_fatal_owner,me,o)==o) return;
#else
      if(__sync_bool_compare_and_swap(&g_fatal_owner,o,me)) return;
#endif
    }
#ifdef _WIN32
    { MSG m; MsgWaitForMultipleObjects(0,NULL,FALSE,50,QS_ALLINPUT); for(int i=0;i<100 && PeekMessageA(&m,NULL,0,0,PM_REMOVE);i++){ TranslateMessage(&m); DispatchMessageA(&m); } }
#else
    plat_sleep_ns(50000000);
#endif
  } }
void fatal(const char* fmt, ...){
  char buf[4096]; va_list ap; va_start(ap,fmt); vsnprintf(buf,sizeof buf,fmt,ap); va_end(ap);
  fatal_own();
  logf_(0,"FATAL: %s\n",buf);
  { extern int g_opt_volume; g_opt_volume=0; g_fatal_up=1; }   /* the game's other threads run on behind the message: silent */
  { extern void rumble_stop_all(void); rumble_stop_all(); }   /* before the message box: the pad keeps its last rumble (#93) */
#if defined(_WIN32)
  { extern void win_fatal_box(const char*); win_fatal_box(buf); }
#else
  alarm(0);   /* the crash handler's limit: the message may stay up as long as the player likes */
#endif
#if !defined(_WIN32) && !defined(__ANDROID__)
  { extern int crash_offer(const char** text), crash_test_answer(void), crash_quiet(void), g_crash_restart_wanted; const char* again=NULL; int offer=crash_offer(&again), ta=crash_test_answer();
    if(ta) g_crash_restart_wanted= offer && ta==2;
    else if(!crash_quiet()){
      char m[4700]; snprintf(m,sizeof m,"%s\n\nDetails are in %s.log%s%s",buf,g_exename,offer? "\n\n" : "",offer? again : "");
      if(offer) g_crash_restart_wanted=plat_ask(m,"Start again","Close"); else plat_message(m,1,1); } }
#endif
#if defined(__ANDROID__)
  { extern void overlay_message(const char*); extern void gpu_gl_present_cpu(const u32*,int,int,int); char m[600]; snprintf(m,sizeof m,"Error: %.500s\n(see %s.log)",buf,g_exename); overlay_message(m);
    static u32 black[64*36]; for(int i=0;i<150;i++){ gpu_gl_present_cpu(black,64,36,64*4); plat_sleep_ns(200000000); } }
#endif
  log_flush(); fflush(NULL);
  { extern void amd_test_report(void); amd_test_report(); }   /* AMD test mode: the report (main.c) */
  { extern void crash_report_launch(void); crash_report_launch(); }   /* the player chose to report it (win_fatal_box) */
  { extern int g_crash_restart_wanted; extern void crash_start_again(void); if(g_crash_restart_wanted) crash_start_again(); }   /* or to start again */
#if defined(_WIN32)
  { extern int g_crash_offer; if(g_crash_offer) TerminateProcess(GetCurrentProcess(),1); }   /* no driver code at the exit: it may wait for the stuck GPU, and the new copy for this one */
#endif
  _exit(1);
}

#if defined(_WIN32)
/* ------------------------------------------------------------------ Windows */
#include <process.h>
#include <io.h>        /* _get_osfhandle */
#include "thread_diag.inc"
void pm_init(PMutex* m){ InitializeSRWLock(&m->l); }
/* the file name of the module (EXE or DLL) holding pc, and pc's offset in it: the crash report names a graphics
   driver or system DLL that crashed. 0 when no module holds it */
int plat_module_of(const void* pc, char* name, int n, u64* off){
  HMODULE m=NULL; char p[1024];   /* UTF-8 (app.manifest): up to 3 bytes a character */
  if(!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)pc,&m) || !m) return 0;
  if(!GetModuleFileNameA(m,p,sizeof p)) return 0;
  const char* s=strrchr(p,'\\'); snprintf(name,n,"%s",s? s+1 : p); *off=(u64)(uintptr_t)pc-(u64)(uintptr_t)m; return 1; }

void pm_lock(PMutex* m){ td_wait_begin(1,(u64)(uintptr_t)m,0,(u64)(uintptr_t)__builtin_return_address(0)); AcquireSRWLockExclusive(&m->l); td_wait_end(); }

void pm_unlock(PMutex* m){ ReleaseSRWLockExclusive(&m->l); }

void pc_init(PCond* c){ InitializeConditionVariable(&c->c); }

void pc_signal(PCond* c){ WakeConditionVariable(&c->c); }

void pc_broadcast(PCond* c){ WakeAllConditionVariable(&c->c); }

int pc_wait(PCond* c, PMutex* m, i64 ns){
  DWORD ms= ns<0? INFINITE : (DWORD)((ns+999999)/1000000);
  td_wait_begin(2,(u64)(uintptr_t)c,ns,(u64)(uintptr_t)__builtin_return_address(0));
  BOOL ok=SleepConditionVariableSRW(&c->c,&m->l,ms,0);DWORD error=ok?0:GetLastError();td_wait_end();
  return !ok&&error==ERROR_TIMEOUT?1:0; }
typedef struct { PThreadFn fn; void* arg; } TArg;

static __thread HANDLE t_tmr;   /* plat_sleep_ns's timer; closed with its thread (each video starts about 20) */
static void tmr_close(void){ if(t_tmr){ CloseHandle(t_tmr); t_tmr=NULL; } }

/* 64 KB kept free at the bottom of each thread's stack: on a stack overflow the crash handler (veh_fatal) still has
   room to write its line to the log */
static unsigned __stdcall tstart(void* p){ TArg a=*(TArg*)p; free(p); { ULONG g=64*1024; SetThreadStackGuarantee(&g); } plat_diag_role("runtime"); a.fn(a.arg); tmr_close(); return 0; }

int plat_thread(PThreadFn fn, void* arg, size_t stack){
  TArg* a=malloc(sizeof *a); a->fn=fn; a->arg=arg;
  uintptr_t h=_beginthreadex(NULL,(unsigned)stack,tstart,a,STACK_SIZE_PARAM_IS_A_RESERVATION,NULL);
  if(!h) return -1;
  { extern void plat_prof_add_thread(HANDLE); plat_prof_add_thread((HANDLE)h); }
  CloseHandle((HANDLE)h); return 0; }

void plat_thread_exit(void){ tmr_close(); _endthreadex(0); }
static LONG g_hires;

void plat_sleep_ns(i64 ns){
  if(!g_hires){ typedef UINT (WINAPI*TBP)(UINT); HMODULE w=LoadLibraryA("winmm.dll"); if(w){ TBP f=(TBP)GetProcAddress(w,"timeBeginPeriod"); if(f) f(1);} g_hires=1; }
  if(ns<=0){ SwitchToThread(); return; }
  td_wait_begin(3,0,ns,(u64)(uintptr_t)__builtin_return_address(0));
  /* use the high-res waitable timer when the OS has it */
  if(!t_tmr){ t_tmr=CreateWaitableTimerExW(NULL,NULL,0x00000002/*HIGH_RESOLUTION*/,TIMER_ALL_ACCESS); if(!t_tmr) t_tmr=CreateWaitableTimerW(NULL,TRUE,NULL); }
  if(t_tmr){ LARGE_INTEGER due; due.QuadPart=-(ns/100); if(!due.QuadPart) due.QuadPart=-1; SetWaitableTimer(t_tmr,&due,0,NULL,NULL,FALSE); WaitForSingleObject(t_tmr,INFINITE); }
  else Sleep((DWORD)(ns/1000000)); td_wait_end(); }

void plat_yield(void){ SwitchToThread(); }

void plat_thread_low_priority(void){ SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL); }

void plat_thread_high_priority(void){ SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_ABOVE_NORMAL); }

u64 plat_thread_cpu_ns(void){ FILETIME c,e,k,u; if(!GetThreadTimes(GetCurrentThread(),&c,&e,&k,&u)) return 0; return ((((u64)k.dwHighDateTime<<32)|k.dwLowDateTime)+(((u64)u.dwHighDateTime<<32)|u.dwLowDateTime))*100; }

u64 plat_process_cpu_ns(void){ FILETIME c,e,k,u; if(!GetProcessTimes(GetCurrentProcess(),&c,&e,&k,&u)) return 0; return ((((u64)k.dwHighDateTime<<32)|k.dwLowDateTime)+(((u64)u.dwHighDateTime<<32)|u.dwLowDateTime))*100; }

/* ---- guest clock, integer fast path (perf patch 2a) -------------------------
   The old form recomputed (double)t*1e9/(double)f on every call; `f` is a
   mutable static written under a branch so the divide could not be hoisted.
   vdivsd is ~13-14 cycle latency and poorly pipelined, and this is the hottest
   callee in the program (every guest MRS CNTVCT_EL0 and svcGetSystemTick).
   Replaced with a precomputed multiply-shift. The shift is the largest value
   <=48 whose multiplier still fits in 63 bits, so the result is EXACT for any
   frequency where the ratio is dyadic-representable -- including the 10 MHz
   every supported Windows build reports -- and bounded far below 1 ns else.
   Verified against the exact rational floor(q*19200000/f) over 6M samples in
   two uptime bands: worst deviation 1 tick (52.083 ns), zero non-monotonic
   steps, i.e. no worse than the double path it replaces.
   SWR_NO_FAST_CLOCK=1 restores the original arithmetic. */
#if defined(__SIZEOF_INT128__) && !defined(__TINYC__)
static u64 g_ns_mul; static int g_ns_sh;
static u64 g_tk_mul; static int g_tk_sh;
static int g_clock_slow;

static void clock_init(void){
  LARGE_INTEGER f; QueryPerformanceFrequency(&f);
  u64 freq=(u64)f.QuadPart; if(!freq) freq=10000000ull;
  int sh=48;
  while(sh>0 && ((unsigned __int128)1000000000u<<sh)/freq > 0x7FFFFFFFFFFFFFFFull) sh--;
  g_ns_sh=sh; g_ns_mul=(u64)(((unsigned __int128)1000000000u<<sh)/freq);
  sh=48;
  while(sh>0 && ((unsigned __int128)19200000u<<sh)/freq > 0x7FFFFFFFFFFFFFFFull) sh--;
  g_tk_sh=sh; g_tk_mul=(u64)(((unsigned __int128)19200000u<<sh)/freq);
  g_clock_slow= getenv("SWR_NO_FAST_CLOCK")? 1 : 0;
  LOG("clock: QPC %llu Hz, ns scale %llu>>%d, tick scale %llu>>%d%s\n",
      (unsigned long long)freq,(unsigned long long)g_ns_mul,g_ns_sh,
      (unsigned long long)g_tk_mul,g_tk_sh, g_clock_slow? " (fast path disabled)" : "");
}

u64 plat_ns(void){
  LARGE_INTEGER t;
  if(UNLIKELY(!g_ns_mul)) clock_init();
  QueryPerformanceCounter(&t);
  if(UNLIKELY(g_clock_slow)){
    static LARGE_INTEGER f; if(!f.QuadPart) QueryPerformanceFrequency(&f);
    return (u64)((double)t.QuadPart*1e9/(double)f.QuadPart); }
  return (u64)(((unsigned __int128)(u64)t.QuadPart * g_ns_mul) >> g_ns_sh); }

/* Raw 19.2 MHz counter straight off QPC, skipping the nanosecond round trip.
   Only used while the virtual clock is inactive (the normal case). */
u64 plat_ticks_raw(void){
  LARGE_INTEGER t;
  if(UNLIKELY(!g_tk_mul)) clock_init();
  QueryPerformanceCounter(&t);
  return (u64)(((unsigned __int128)(u64)t.QuadPart * g_tk_mul) >> g_tk_sh); }
#else
/* TCC has no __int128: keep exactly today's arithmetic. */
u64 plat_ns(void){ static LARGE_INTEGER f; LARGE_INTEGER t; if(!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
  return (u64)((double)t.QuadPart*1e9/(double)f.QuadPart); }
u64 plat_ticks_raw(void){ return plat_ns()*192ull/10000ull; }
#endif

i64 plat_unix_time(void){ return (i64)time(NULL); }

/* UTC offset in seconds, DST included */
i64 plat_tz_offset(void){ TIME_ZONE_INFORMATION z; DWORD r=GetTimeZoneInformation(&z); if(r==TIME_ZONE_ID_INVALID) return 0;
  long b=z.Bias+(r==TIME_ZONE_ID_DAYLIGHT? z.DaylightBias : r==TIME_ZONE_ID_STANDARD? z.StandardBias : 0); return -(i64)b*60; }
int g_ww_ok;   /* MEM_WRITE_WATCH: Windows tracks written pages, so unchanged buffers don't need a reread */
u8* plat_vm_reserve(u64 size){ void* p=!getenv("SWR_WW")? NULL : VirtualAlloc(NULL,size,MEM_RESERVE|MEM_WRITE_WATCH,PAGE_NOACCESS);
  if(p){ g_ww_ok=1; return (u8*)p; } return (u8*)VirtualAlloc(NULL,size,MEM_RESERVE,PAGE_NOACCESS); }

int plat_ww_collect(u8* base, u64 size, void (*cb)(u64)){
  static PVOID a[16384]; if(!g_ww_ok) return -1;
  for(int it=0;it<64;it++){ ULONG_PTR n=16384; ULONG gran=0;
    if(GetWriteWatch(WRITE_WATCH_FLAG_RESET,base,(SIZE_T)size,a,&n,&gran)) return -1;
    for(ULONG_PTR i=0;i<n;i++) cb((u64)((u8*)a[i]-base));
    if(n<16384) break; }
  return 0; }

static DWORD g_vm_err;   /* the last refused commit's Windows error (plat_mem_report) */
int plat_vm_commit(u8* p, u64 size){ if(VirtualAlloc(p,size,MEM_COMMIT,PAGE_READWRITE)) return 0; g_vm_err=GetLastError(); return -1; }

/* Why a commit was refused, for the log and the error message (#136): the Windows error, the memory Windows can still
   promise to programs (RAM + page file: the "commit" limit every VirtualAlloc counts against) and a memory limit the
   program that started the game set on it (a job object), if any. Local layouts: the job structs are not in every
   compiler's headers */
void plat_mem_report(char* b, int n){
  char e[200]; DWORD err=g_vm_err;
  if(!err || !FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,NULL,err,0,e,sizeof e,NULL)) snprintf(e,sizeof e,"unknown");
  for(size_t l=strlen(e); l && (e[l-1]=='\r' || e[l-1]=='\n' || e[l-1]=='.' || e[l-1]==' '); ) e[--l]=0;
  MEMORYSTATUSEX m; memset(&m,0,sizeof m); m.dwLength=sizeof m; GlobalMemoryStatusEx(&m);
  char job[160]=""; {
    typedef struct { LARGE_INTEGER pu, ju; DWORD flags; SIZE_T minws, maxws; DWORD procs; ULONG_PTR aff; DWORD prio, sched;
                     ULONGLONG io[6]; SIZE_T proc_mem, job_mem, peak_proc, peak_job; } JobLim;   /* JOBOBJECT_EXTENDED_LIMIT_INFORMATION */
    typedef BOOL (WINAPI *QJ)(HANDLE,int,void*,DWORD,DWORD*);
    QJ q=(QJ)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"),"QueryInformationJobObject");
    JobLim j; memset(&j,0,sizeof j);
    if(q && q(NULL,9,&j,sizeof j,NULL)){   /* 9 = JobObjectExtendedLimitInformation; NULL = this process's job */
      if(j.flags&0x100) snprintf(job,sizeof job,"; the program that started the game limits it to %llu MB",(unsigned long long)(j.proc_mem>>20));
      else if(j.flags&0x200) snprintf(job,sizeof job,"; the program that started the game limits its processes to %llu MB",(unsigned long long)(j.job_mem>>20)); } }
  snprintf(b,n,"Windows error %lu: %s; memory Windows can still give programs: %llu of %llu MB (RAM and page file), RAM free: %llu of %llu MB%s",
    (unsigned long)err,e,(unsigned long long)(m.ullAvailPageFile>>20),(unsigned long long)(m.ullTotalPageFile>>20),
    (unsigned long long)(m.ullAvailPhys>>20),(unsigned long long)(m.ullTotalPhys>>20),job); }

/* A zeroed block that only counts against the commit limit where it is touched (the dispatch table, #136): reserved,
   then the first access to a 64 KB step commits it (zeros) and the access runs again. One such block per process */
static u8 *g_lazy_lo, *g_lazy_hi;
static LONG WINAPI veh_lazy(EXCEPTION_POINTERS* e){
  if(e->ExceptionRecord->ExceptionCode==EXCEPTION_ACCESS_VIOLATION && e->ExceptionRecord->NumberParameters>=2){
    u8* a=(u8*)e->ExceptionRecord->ExceptionInformation[1];
    if(a>=g_lazy_lo && a<g_lazy_hi){ u8* s=g_lazy_lo+((size_t)(a-g_lazy_lo)&~(size_t)0xFFFF); u8* z=s+0x10000; if(z>g_lazy_hi) z=g_lazy_hi;
      if(VirtualAlloc(s,(SIZE_T)(z-s),MEM_COMMIT,PAGE_READWRITE)) return EXCEPTION_CONTINUE_EXECUTION; } }
  return EXCEPTION_CONTINUE_SEARCH; }
void* plat_lazy_zeroed(u64 size){
  u8* p=(u8*)VirtualAlloc(NULL,(SIZE_T)size,MEM_RESERVE,PAGE_READWRITE); if(!p){ g_vm_err=GetLastError(); return NULL; }
  g_lazy_lo=p; g_lazy_hi=p+((size+0xFFF)&~(u64)0xFFF); AddVectoredExceptionHandler(1,veh_lazy); return p; }

void plat_vm_decommit(u8* p, u64 size){ if(size) VirtualFree(p,size,MEM_DECOMMIT); }   /* size 0 at the base would decommit the whole reservation */
void* plat_dl_open(const char* path){ return (void*)LoadLibraryA(path); }

void* plat_dl_sym(void* h, const char* n){ return (void*)GetProcAddress((HMODULE)h,n); }

int plat_mkdir(const char* p){ return CreateDirectoryA(p,NULL)? 0 : -1; }

int plat_is_dir(const char* p){ DWORD a=GetFileAttributesA(p); return a!=INVALID_FILE_ATTRIBUTES && (a&FILE_ATTRIBUTE_DIRECTORY); }

/* The W functions: a long name takes more than FindNextFileA's MAX_PATH bytes in UTF-8 (app.manifest), and it then fails
   with ERROR_MORE_DATA, which ended the listing at that file. 0 = the name doesn't fit in d->name: skipped by the caller */
static int dir_entry(PDir* d, const WIN32_FIND_DATAW* fd){
  d->is_dir=(fd->dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0; d->size=((u64)fd->nFileSizeHigh<<32)|fd->nFileSizeLow;
  if(WideCharToMultiByte(CP_ACP,0,fd->cFileName,-1,d->name,sizeof d->name,NULL,NULL)) return 1;
  d->name[0]=0; LOG("files: a name longer than %d bytes was left out of a folder's list\n",(int)sizeof d->name-1); return 0; }
int plat_dir_open(PDir* d, const char* path){ char p[1100]; snprintf(p,sizeof p,"%s\\*",path); WCHAR w[1100]; if(!MultiByteToWideChar(CP_ACP,0,p,-1,w,1100)) return -1;
  WIN32_FIND_DATAW fd; HANDLE h=FindFirstFileW(w,&fd); if(h==INVALID_HANDLE_VALUE) return -1; d->h=h; d->first=dir_entry(d,&fd); return 0; }

int plat_dir_next(PDir* d){
  for(;;){
    if(d->first){ d->first=0; }
    else { WIN32_FIND_DATAW fd; if(!FindNextFileW((HANDLE)d->h,&fd)) return 0; if(!dir_entry(d,&fd)) continue; }
    if(strcmp(d->name,".") && strcmp(d->name,"..")) return 1; } }

void plat_dir_close(PDir* d){ FindClose((HANDLE)d->h); }

u64 plat_file_size(const char* p){ WIN32_FILE_ATTRIBUTE_DATA a; if(!GetFileAttributesExA(p,GetFileExInfoStandard,&a)) return 0; return ((u64)a.nFileSizeHigh<<32)|a.nFileSizeLow; }

int plat_pread(FILE* f, void* buf, u64 size, u64 off){
  HANDLE h=(HANDLE)_get_osfhandle(_fileno(f)); OVERLAPPED ov; memset(&ov,0,sizeof ov); ov.Offset=(DWORD)off; ov.OffsetHigh=(DWORD)(off>>32);
  DWORD got=0; if(!ReadFile(h,buf,(DWORD)size,&got,&ov)) return -1; return (int)got; }

int plat_ncpu(void){ SYSTEM_INFO si; GetSystemInfo(&si); return (int)si.dwNumberOfProcessors; }
static void plat_mem_line(char* b, size_t n){   /* this process's memory and handles, for mem_log */
  typedef struct { DWORD cb, faults; SIZE_T peak_ws, ws, a, p, c, d, pagefile, peak_pagefile, priv; } PMCX;
  typedef BOOL (WINAPI* GPMI)(HANDLE,PMCX*,DWORD); static GPMI f; if(!f) f=(GPMI)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"),"K32GetProcessMemoryInfo");
  PMCX m; memset(&m,0,sizeof m); m.cb=sizeof m; if(f) f(GetCurrentProcess(),&m,sizeof m); DWORD h=0; GetProcessHandleCount(GetCurrentProcess(),&h);
  snprintf(b,n,"%llu MB in RAM, %llu MB private, %lu handles",(unsigned long long)(m.ws>>20),(unsigned long long)(m.priv>>20),(unsigned long)h); }
u64 plat_mem_free(void){ MEMORYSTATUSEX m; memset(&m,0,sizeof m); m.dwLength=sizeof m; if(!GlobalMemoryStatusEx(&m)) return 0;
  return m.ullAvailPhys<m.ullAvailPageFile? m.ullAvailPhys : m.ullAvailPageFile; }

void plat_battery(int* pct, int* chg){ SYSTEM_POWER_STATUS s; *pct=100; *chg=1;
  if(!GetSystemPowerStatus(&s) || (s.BatteryFlag&128) || s.BatteryLifePercent>100) return;
  *pct=s.BatteryLifePercent; *chg= s.ACLineStatus==1; }

/* a crash inside a system DLL (memcpy in msvcrt, the video driver) says nothing by itself: log the
   return addresses into the runtime found on the stack, they name the code that called it */
static void log_runtime_callers(CONTEXT* c){
  extern char __ImageBase; u64 b=(u64)(size_t)&__ImageBase;
  IMAGE_NT_HEADERS* nt=(IMAGE_NT_HEADERS*)(b+(u64)((IMAGE_DOS_HEADER*)b)->e_lfanew); u64 end=b+nt->OptionalHeader.SizeOfImage;
  if(c->Rip>=b && c->Rip<end) return;
  u64* sp=(u64*)(size_t)c->Rsp; u64* top=(u64*)((NT_TIB*)NtCurrentTeb())->StackBase;
  int n=0; for(; sp<top && n<8; sp++) if(*sp>b+0x1000 && *sp<end){ if(!n) logf_(0,"  called from the runtime at"); logf_(0," +%llx",(unsigned long long)(*sp-b)); n++; }
  if(n) logf_(0," (exe offsets)\n"); }

/* the rest of what a crash in someone else's DLL needs (crash_report calls it last, once everything else is in the log):
   the registers, the bytes at the crash, the calls that led there and the
   modules other programs put into the process (overlays, recorders, capture tools and the graphics driver's own) */
static CONTEXT g_crash_ctx; static volatile LONG g_crash_have; static ULONG_PTR g_crash_kind; static volatile DWORD g_crash_walk;
static int mem_readable(const void* p, size_t n){ MEMORY_BASIC_INFORMATION m; if(!VirtualQuery(p,&m,sizeof m) || m.State!=MEM_COMMIT || (m.Protect&(PAGE_NOACCESS|PAGE_GUARD))) return 0;
  return (const char*)p+n<=(const char*)m.BaseAddress+m.RegionSize; }
/* on a thread of its own: walking a damaged stack may crash again, which then ends only this thread (crash_filter) */
static DWORD WINAPI crash_walk(LPVOID a){ CONTEXT c=*(CONTEXT*)a; g_crash_walk=GetCurrentThreadId();
  for(int i=0;i<28 && c.Rip;i++){ char mn[260]; u64 off=0;
    if(plat_module_of((void*)c.Rip,mn,sizeof mn,&off)) logf_(0,"  call %2d: %s +%llx\n",i,mn,(unsigned long long)off); else logf_(0,"  call %2d: %llx (no module)\n",i,(unsigned long long)c.Rip);
    DWORD64 base=0; PRUNTIME_FUNCTION f=RtlLookupFunctionEntry(c.Rip,&base,NULL);
    if(f){ void* hd=NULL; DWORD64 fr=0; RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,c.Rip,f,&c,&hd,&fr,NULL); }
    else { if(!mem_readable((void*)c.Rsp,8)) break; c.Rip=*(DWORD64*)c.Rsp; c.Rsp+=8; } }   /* a function without unwind data: a leaf */
  return 0; }
/* The AMD test only (issue #12, dread_ui/fe_amdtest.inc says so to the player): crash-memory.txt beside the log. A crash in the
   driver can only be read with its code at hand, and that driver is on no PC here: the driver's own code around each call that
   led there, and what the stack and the registers' memory held. No text gets in: a value is written only as a place in a
   module, a small number, or "pointer"; anything else is a dot */
static CONTEXT g_mem_ctx;
static void mem_class(FILE* f, u64 v){ char m[260]; u64 off=0; u32 lo=(u32)v, hi=(u32)(v>>32);
  #define SMALL_(x) ((x)<0x10000u || (x)>=0xFFFF0000u)
  if(v>0x10000 && plat_module_of((void*)v,m,sizeof m,&off)) fprintf(f," %s+%llx",m,(unsigned long long)off);
  else if(SMALL_(lo) && SMALL_(hi)) fprintf(f," %x:%x",hi,lo);
  else if(v>0x10000 && v<0x7FFFFFFFFFFFull && mem_readable((void*)v,8)) fputs(" pointer",f);
  else fprintf(f," %c:%c",SMALL_(hi)? 's' : '.',SMALL_(lo)? 's' : '.');
  #undef SMALL_
}
static void mem_block(FILE* f, const char* name, u64 at, int n){ fprintf(f,"\n[%s]\n",name); for(int i=0;i<n;i++){ u64 a=at+(u64)i*8; if(!mem_readable((void*)a,8)){ fputs(" (not readable)",f); break; }
    if(!(i&3)) fprintf(f,"\n +%03x",i*8); mem_class(f,*(u64*)a); } fputc('\n',f); }
static DWORD WINAPI crash_mem(LPVOID a){ (void)a; CONTEXT c=g_mem_ctx; g_crash_walk=GetCurrentThreadId(); char p[1200]; path_in(p,sizeof p,SP_LOGS,g_exedir,"crash-memory.txt"); FILE* f=fopen(p,"w"); if(!f) return 0;
  fputs("Memory around the crash: the graphics driver's own code, and what its stack held. Values are names of places in program files or small numbers; everything else is left out (a dot).\n",f);
  int nf=0; for(int i=0;i<28 && c.Rip && nf<10;i++){ char m[260]; u64 off=0; DWORD64 base=0; PRUNTIME_FUNCTION fn=RtlLookupFunctionEntry(c.Rip,&base,NULL);
    if(plat_module_of((void*)c.Rip,m,sizeof m,&off) && (!_strnicmp(m,"ati",3) || getenv("SWR_TEST_GL_CRASH"))){ nf++;
      u64 lo=c.Rip-(fn? 768 : 96), hi=c.Rip+(fn? 256 : 64); if(fn){ if(lo<base+fn->BeginAddress) lo=base+fn->BeginAddress; if(hi>base+fn->EndAddress) hi=base+fn->EndAddress; }
      fprintf(f,"\n[code %d: %s +%llx, from -%llx]\n",i,m,(unsigned long long)off,(unsigned long long)(c.Rip-lo));
      for(u64 q=lo;q<hi && mem_readable((void*)q,1);q++) fprintf(f,"%02x%s",*(u8*)q,((q-lo)&31)==31? "\n" : ""); fputc('\n',f); }
    if(fn){ void* hd=NULL; DWORD64 fr=0; RtlVirtualUnwind(UNW_FLAG_NHANDLER,base,c.Rip,fn,&c,&hd,&fr,NULL); }
    else { if(!mem_readable((void*)c.Rsp,8)) break; c.Rip=*(DWORD64*)c.Rsp; c.Rsp+=8; } }
  c=g_mem_ctx; fflush(f); mem_block(f,"stack",c.Rsp,320); fflush(f);
  const struct { const char* n; u64 v; } R[]={{"rax",c.Rax},{"rbx",c.Rbx},{"rcx",c.Rcx},{"rdx",c.Rdx},{"rsi",c.Rsi},{"rdi",c.Rdi},{"rbp",c.Rbp},{"r8",c.R8},{"r10",c.R10},{"r12",c.R12},{"r13",c.R13},{"r14",c.R14},{"r15",c.R15}};
  for(size_t i=0;i<sizeof R/sizeof *R;i++) if(R[i].v>0x10000 && mem_readable((void*)R[i].v,8)){ char m[260]; u64 off; if(!plat_module_of((void*)R[i].v,m,sizeof m,&off)) mem_block(f,R[i].n,R[i].v,64); }
  fclose(f); return 0; }
void plat_crash_details(void){
  if(!g_crash_have) return; CONTEXT c=g_crash_ctx; g_crash_have=0;
  { /* who started this thread: "in atio6axx.dll" = a thread of AMD's driver, so what our threads were doing is only a hint */
    typedef LONG (WINAPI*QIT)(HANDLE,int,void*,ULONG,ULONG*); QIT q=(QIT)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"),"NtQueryInformationThread"); void* sa=NULL; char mn[260]; u64 off=0;
    if(q && q(GetCurrentThread(),9 /* ThreadQuerySetWin32StartAddress */,&sa,sizeof sa,NULL)>=0 && plat_module_of(sa,mn,sizeof mn,&off)) logf_(0,"  the thread started in %s (+%llx)\n",mn,(unsigned long long)off); }
  logf_(0,"  access: %s\n",g_crash_kind==0? "read" : g_crash_kind==1? "write" : g_crash_kind==8? "execute" : "?");
  logf_(0,"  rax=%llx rbx=%llx rcx=%llx rdx=%llx rsi=%llx rdi=%llx rbp=%llx rsp=%llx\n",c.Rax,c.Rbx,c.Rcx,c.Rdx,c.Rsi,c.Rdi,c.Rbp,c.Rsp);
  logf_(0,"  r8=%llx r9=%llx r10=%llx r11=%llx r12=%llx r13=%llx r14=%llx r15=%llx\n",c.R8,c.R9,c.R10,c.R11,c.R12,c.R13,c.R14,c.R15);
  if(mem_readable((void*)c.Rip,16)){ const u8* p=(const u8*)c.Rip; char b[60]; int k=0; for(int i=0;i<16;i++) k+=snprintf(b+k,sizeof b-(size_t)k," %02x",p[i]); logf_(0,"  code at the crash:%s\n",b); }
  { HMODULE m[512]; DWORD need=0; typedef BOOL (WINAPI*EPM)(HANDLE,HMODULE*,DWORD,LPDWORD);
    EPM epm=(EPM)GetProcAddress(GetModuleHandleA("kernel32.dll"),"K32EnumProcessModules"); char sys[MAX_PATH], l[1800]; UINT sn=GetSystemDirectoryA(sys,sizeof sys); int k=0; l[0]=0;
    if(epm && epm(GetCurrentProcess(),m,sizeof m,&need)){ int n=(int)(need/sizeof *m); if(n>512) n=512;
      for(int i=0;i<n;i++){ char p[1024]; DWORD pn=GetModuleFileNameA(m[i],p,sizeof p);   /* UTF-8 (app.manifest) */ if(!pn || pn>=sizeof p) continue; char* s=strrchr(p,'\\'); if(!s || m[i]==GetModuleHandleA(NULL)) continue;
        if((UINT)(s-p)==sn && !_strnicmp(p,sys,sn)) continue;   /* directly in System32: Windows' own */
        if(k<(int)sizeof l-80) k+=snprintf(l+k,sizeof l-(size_t)k," %.60s",s+1); } }   /* names only: a path can hold the user's name */
    if(k) logf_(0,"  modules from outside Windows' system folder:%s\n",l); }
  HANDLE h=CreateThread(NULL,0,crash_walk,&g_crash_ctx,0,NULL); if(h){ WaitForSingleObject(h,3000); CloseHandle(h); }
  if(getenv("SWR_AMD_RUN")){ g_mem_ctx=c; h=CreateThread(NULL,0,crash_mem,NULL,0,NULL); if(h){ WaitForSingleObject(h,5000); CloseHandle(h); } } }

extern void crash_freeze(void);   /* glq.c */
static LONG WINAPI crash_filter(EXCEPTION_POINTERS* e){
  crash_freeze();
  if(g_crash_walk && GetCurrentThreadId()==g_crash_walk){ logf_(0,"  (the rest of the stack can't be read)\n"); ExitThread(0); }
  if(!InterlockedExchange(&g_crash_have,1)){ g_crash_ctx=*e->ContextRecord; g_crash_kind=e->ExceptionRecord->ExceptionInformation[0]; }
  extern void crash_report(void* host_pc, void* fault_addr, int sig);
  log_runtime_callers(e->ContextRecord);
  crash_report((void*)e->ContextRecord->Rip,(void*)e->ExceptionRecord->ExceptionInformation[1],(int)e->ExceptionRecord->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER; }

static LONG WINAPI veh_fatal(EXCEPTION_POINTERS* e){
  DWORD c=e->ExceptionRecord->ExceptionCode;
  { /* SWR_VEH_AV_LOG=1 (tests): first-chance access violations named, for a crash another handler ends without ours
       (a video driver's own filter) */
    static int on=-1; static volatile LONG n; if(on<0) on=getenv("SWR_VEH_AV_LOG")!=NULL;
    if(on && c==EXCEPTION_ACCESS_VIOLATION && InterlockedIncrement(&n)<=64){ char m[260]; u64 off=0;
      if(!plat_module_of((void*)e->ContextRecord->Rip,m,sizeof m,&off)) snprintf(m,sizeof m,"?");
      logf_(0,"first-chance access violation in %s +%llx, address %p, thread %lu\n",m,(unsigned long long)off,
            (void*)e->ExceptionRecord->ExceptionInformation[1],(unsigned long)GetCurrentThreadId());
      log_runtime_callers(e->ContextRecord); log_flush(); } }
  if(c==EXCEPTION_STACK_OVERFLOW || c==0xC0000409 /* STACK_BUFFER_OVERRUN / fastfail */ || c==0xC0000374 /* heap corruption */){
    static volatile LONG once; if(!InterlockedExchange(&once,1)){ logf_(0,"\n*** Shutdown: exception %08lx at %p (stack/heap) ***\n",(unsigned long)c,(void*)e->ContextRecord->Rip); } }
  return EXCEPTION_CONTINUE_SEARCH; }
#include <signal.h>

static void on_abort(int s){ logf_(0,"\n*** Shutdown: abort() (signal %d), probably the video driver or out of memory ***\n",s); }

static void on_exit_log(void){ logf_(0,"program shutdown\n"); }

static void inv_param(const wchar_t* e, const wchar_t* f, const wchar_t* fi, unsigned l, uintptr_t r){ (void)e;(void)f;(void)fi;(void)l;(void)r; logf_(0,"warning: invalid parameter in the C library\n"); }

void plat_install_crash_handler(void){ SetUnhandledExceptionFilter(crash_filter);
  AddVectoredExceptionHandler(0,veh_fatal); signal(SIGABRT,on_abort); atexit(on_exit_log); _set_invalid_parameter_handler(inv_param);
  /* keep the display/system awake while playing */
  SetThreadExecutionState(ES_CONTINUOUS|ES_SYSTEM_REQUIRED|ES_DISPLAY_REQUIRED); }
/* ------------------------------------------------------------------ sampling profiler (profile=1)
   ~1 ms tick: suspend each thread, grab rip, map it to a game function / exe offset / module.
   profile.txt gets rewritten every 10 s. */
#include "rt.h"
static HANDLE g_pth[256]; static volatile LONG g_npth;
static volatile DWORD g_prof_main_tid;
void plat_prof_mark_main(void){__atomic_store_n(&g_prof_main_tid,GetCurrentThreadId(),__ATOMIC_RELEASE);}
static volatile DWORD g_prof_gpu_tid;
void plat_prof_mark_gpu(void){__atomic_store_n(&g_prof_gpu_tid,GetCurrentThreadId(),__ATOMIC_RELEASE);}   /* snxvk gpu_thread */


void plat_prof_add_thread(HANDLE h){ HANDLE d=NULL; if(!DuplicateHandle(GetCurrentProcess(),h,GetCurrentProcess(),&d,0,FALSE,DUPLICATE_SAME_ACCESS)) return;
  LONG i=InterlockedIncrement(&g_npth)-1; if(i<256) g_pth[i]=d; else CloseHandle(d); }
typedef struct { u64 host; u32 idx; } PEnt;
static PEnt* g_pe; static u32 g_npe; static u64 g_plo, g_phi; static u32* g_pcnt;
#define PMOD 32
static struct { u64 base; char name[64]; u32 n; } g_pmod[PMOD]; static int g_npmod;
#define PEXE 65536   /* was 4096 -- too small for a 6 MB .text: once full, new windows were silently dropped */
static struct { u32 off; u32 n; } g_pexe[PEXE];
static u64 g_ptot, g_pguest, g_pexe_n, g_pexe_drop;

static int pe_cmp(const void* a, const void* b){ u64 x=((const PEnt*)a)->host, y=((const PEnt*)b)->host; return x<y? -1 : x>y; }

static void prof_note(u64 rip){
  g_ptot++;
  if(rip>=g_plo && rip<g_phi+0x4000){ u32 lo=0, hi=g_npe; while(hi-lo>1){ u32 m=(lo+hi)/2; if(g_pe[m].host<=rip) lo=m; else hi=m; } g_pcnt[lo]++; g_pguest++; return; }
  HMODULE hm=NULL; if(!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)(uintptr_t)rip,&hm) || !hm){ hm=NULL; }
  u64 base=(u64)(uintptr_t)hm;
  if(hm==GetModuleHandleA(NULL)){ u32 off=(u32)((rip-base)&~0x3Full); u32 k=(off*2654435761u)>>16; int placed=0; for(int t=0;t<PEXE;t++){ u32 s=(k+t)&(PEXE-1); if(!g_pexe[s].n || g_pexe[s].off==off){ g_pexe[s].off=off; g_pexe[s].n++; placed=1; break; } } if(!placed) g_pexe_drop++; g_pexe_n++; }
  int i; for(i=0;i<g_npmod;i++) if(g_pmod[i].base==base) break;
  if(i==g_npmod && g_npmod<PMOD){ g_pmod[i].base=base; g_pmod[i].n=0; if(!hm) strcpy(g_pmod[i].name,"(no module: generated/JIT code)"); else { char pth[1024]; GetModuleFileNameA(hm,pth,sizeof pth); const char* s=strrchr(pth,'\\'); snprintf(g_pmod[i].name,64,"%s",s? s+1 : pth); } g_npmod++; }
  if(i<g_npmod) g_pmod[i].n++; }
static const char* g_pfile="profile.txt"; static int g_pboot;

static void prof_write(void){
  FILE* f=fopen(g_pfile,"w"); if(!f) return;
  /* idle threads sit in ntdll/kernelbase/win32u, so percentages are of non-idle samples */
  u64 idle=0; for(int i=0;i<g_npmod;i++){ const char* n=g_pmod[i].name; if(!_stricmp(n,"ntdll.dll")||!_stricmp(n,"kernelbase.dll")||!_stricmp(n,"win32u.dll")||!_stricmp(n,"kernel32.dll")) idle+=g_pmod[i].n; }
  u64 act= g_ptot>idle? g_ptot-idle : 1;
  fprintf(f,"SwitchRecomp profile: %llu samples, %llu active (excluding waits). %% of active time\n\n",(unsigned long long)g_ptot,(unsigned long long)act);
  fprintf(f,"modules:\n"); for(int i=0;i<g_npmod;i++) { const char* n=g_pmod[i].name; int w=!_stricmp(n,"ntdll.dll")||!_stricmp(n,"kernelbase.dll")||!_stricmp(n,"win32u.dll")||!_stricmp(n,"kernel32.dll"); if(w) fprintf(f,"   (waits) %s: %llu samples\n",n,(unsigned long long)g_pmod[i].n); else fprintf(f,"  %6.2f%%  %s\n",100.0*g_pmod[i].n/act,n); }
  fprintf(f,"  %6.2f%%  game code (functions below)\n",100.0*g_pguest/act); fprintf(f,"\ngame functions (guest address):\n");
  u64 top[6]; int ntop=0;
  for(int r=0;r<60;r++){ u32 best=~0u, bn=0; for(u32 i=0;i<g_npe;i++) if(!(g_pcnt[i]&0x80000000u) && g_pcnt[i]>bn){ bn=g_pcnt[i]; best=i; }
    if(best==~0u || !bn || bn*2000ull<act) break; fprintf(f,"  %6.2f%%  %llx\n",100.0*bn/act,(unsigned long long)g_mod->entry_addr[g_pe[best].idx]);
    if(r<6) top[ntop++]=g_mod->entry_addr[g_pe[best].idx]; g_pcnt[best]|=0x80000000u; }
  for(u32 i=0;i<g_npe;i++) g_pcnt[i]&=0x7FFFFFFFu;
  /* raw A64 words of the top functions, for disassembling later */
  fprintf(f,"\ncode of the hottest game functions (first 96 instructions):\n");
  for(int t=0;t<ntop;t++){ fprintf(f,"  %llx:",(unsigned long long)top[t]); const u32* w=(const u32*)GP(top[t]);
    for(int k=0;k<96;k++){ if(k%16==0) fprintf(f,"\n   "); fprintf(f," %08x",w[k]); } fprintf(f,"\n"); }
  fprintf(f,"\nruntime (offset in the exe):\n");
  if(g_pexe_drop) fprintf(f,"  NOTE: %llu of %llu runtime samples were dropped (offset table full)\n",(unsigned long long)g_pexe_drop,(unsigned long long)g_pexe_n);
  for(int r=0;r<40;r++){ int best=-1; u32 bn=0; for(int s=0;s<PEXE;s++) if(g_pexe[s].n>bn && !(g_pexe[s].n&0x80000000u)){ bn=g_pexe[s].n; best=s; }
    if(best<0 || bn*2000ull<act) break; fprintf(f,"  %6.2f%%  +%x\n",100.0*bn/act,g_pexe[best].off); g_pexe[best].n|=0x80000000u; }
  for(int s=0;s<PEXE;s++) g_pexe[s].n&=0x7FFFFFFFu;
  fclose(f); }

/* SWR_PROFILE_RING=path: per-sample record of the guest main thread -- host time
   (plat_ns, same clock as SWR_TRACE_PRESENTS completed_ns), rip, and the return
   addresses found on its stack -- so samples can be joined to one specific long
   frame offline instead of read from a cumulative whole-run ranking. The stack
   is copied into a preallocated buffer while the thread is suspended (no locks,
   no allocation); filtering happens after it resumes. A stack word counts as a
   frame only if it points into the exe or the game DLL just after a call
   instruction. That is a scan, not an unwind: stale return addresses left in
   dead stack slots can still appear below the live frames. */
#define PRING_FR 24
#define PRING_STK 4096
typedef struct { u64 t, rip; u32 nfr, tid; u64 fr[PRING_FR]; } PRingEnt;
static PRingEnt* g_pring; static u32 g_pring_cap; static volatile LONG g_pring_n, g_pring_stop; static u64 g_pring_lost;
static const char* g_pring_path; static u64 g_pstk[PRING_STK]; static u32 g_pstk_n;
static u64 g_rexe_lo, g_rexe_hi, g_rdll_lo, g_rdll_hi;
static void pring_mod_range(u64 addr, u64* lo, u64* hi){ HMODULE hm=NULL;
  if(!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)(uintptr_t)addr,&hm) || !hm) return;
  u64 b=(u64)(uintptr_t)hm; IMAGE_NT_HEADERS* nt=(IMAGE_NT_HEADERS*)(b+(u64)((IMAGE_DOS_HEADER*)b)->e_lfanew);
  *lo=b; *hi=b+nt->OptionalHeader.SizeOfImage; }
static int pring_is_ret(u64 v){
  if(!((v>=g_rexe_lo+0x1008 && v<g_rexe_hi) || (v>=g_rdll_lo+0x1008 && v<g_rdll_hi))) return 0;
  const unsigned char* p=(const unsigned char*)(uintptr_t)v;
  if(p[-5]==0xE8) return 1;                                   /* call rel32 */
  static const int ks[]={2,3,4,6,7};                          /* call r/m64: FF /2 */
  for(int i=0;i<5;i++){ int k=ks[i]; if(p[-k]==0xFF && ((p[-k+1]>>3)&7)==2) return 1; }
  return 0; }
/* called with the main thread suspended: copy only */
static void pring_grab(const CONTEXT* cx){
  MEMORY_BASIC_INFORMATION mbi; g_pstk_n=0;
  if(!VirtualQuery((void*)(uintptr_t)cx->Rsp,&mbi,sizeof mbi)) return;
  u64 end=(u64)(uintptr_t)mbi.BaseAddress+mbi.RegionSize; u64 n=(end-cx->Rsp)/8; if(n>PRING_STK) n=PRING_STK;
  memcpy(g_pstk,(const void*)(uintptr_t)cx->Rsp,(size_t)n*8); g_pstk_n=(u32)n; }
/* called after resume */
static void pring_add(const CONTEXT* cx, DWORD tid){
  if(g_pring_stop) return;
  LONG i=g_pring_n; if((u32)i>=g_pring_cap){ g_pring_lost++; return; }
  PRingEnt* e=&g_pring[i]; e->t=plat_ns(); e->rip=cx->Rip; e->tid=tid; e->nfr=0;
  for(u32 k=0;k<g_pstk_n && e->nfr<PRING_FR;k++) if(pring_is_ret(g_pstk[k])) e->fr[e->nfr++]=g_pstk[k];
  InterlockedExchange(&g_pring_n,i+1); }
static void pring_name(FILE* f, u64 a){
  if(a>=g_plo && a<g_phi+0x4000 && g_npe){ u32 lo=0, hi=g_npe; while(hi-lo>1){ u32 m=(lo+hi)/2; if(g_pe[m].host<=a) lo=m; else hi=m; }
    if(g_pe[lo].host<=a){ fprintf(f,"G:%llx+%llx",(unsigned long long)g_mod->entry_addr[g_pe[lo].idx],(unsigned long long)(a-g_pe[lo].host)); return; } }
  if(a>=g_rexe_lo && a<g_rexe_hi){ fprintf(f,"X:%llx",(unsigned long long)(a-g_rexe_lo)); return; }
  HMODULE hm=NULL;
  if(GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,(LPCSTR)(uintptr_t)a,&hm) && hm){
    char pth[1024]; GetModuleFileNameA(hm,pth,sizeof pth); const char* s=strrchr(pth,'\\');
    fprintf(f,"M:%s+%llx",s? s+1 : pth,(unsigned long long)(a-(u64)(uintptr_t)hm)); return; }
  fprintf(f,"?:%llx",(unsigned long long)a); }
/* Appends samples recorded since the last flush, so a run the watchdog kills
   still leaves everything up to the last few seconds on disk. */
static volatile LONG g_pring_wr; static LONG g_pring_done;
static void pring_flush(int final){
  if(!g_pring) return;
  while(InterlockedExchange(&g_pring_wr,1)) Sleep(1);
  if(final && InterlockedExchange(&g_pring_stop,1)){ InterlockedExchange(&g_pring_wr,0); return; }
  FILE* f=fopen(g_pring_path,"a");
  if(f){ LONG n=g_pring_n;
    for(LONG i=g_pring_done;i<n;i++){ PRingEnt* e=&g_pring[i];
      fprintf(f,"%llu,%u,",(unsigned long long)e->t,e->tid); pring_name(f,e->rip); fputc(',',f);
      for(u32 k=0;k<e->nfr;k++){ if(k) fputc(';',f); pring_name(f,e->fr[k]); } fputc('\n',f); }
    g_pring_done=n;
    if(final) fprintf(f,"# end: %ld samples, %llu not recorded (ring full)\n",(long)n,(unsigned long long)g_pring_lost);
    fclose(f); }
  InterlockedExchange(&g_pring_wr,0); }
static void pring_dump(void){ pring_flush(1); }
static void pring_atexit(void){ pring_dump(); }

static unsigned __stdcall prof_thread(void* a){ (void)a;
  u64 last=GetTickCount64(); DWORD me=GetCurrentThreadId();
  u64 start=last;int main_only=getenv("SWR_PROFILE_MAIN_ONLY")!=NULL; int ring_host=getenv("SWR_PROFILE_RING_HOST")!=NULL, ring_all=getenv("SWR_PROFILE_RING_ALL")!=NULL;
  const char*delay_env=getenv("SWR_PROFILE_DELAY_MS"),*duration_env=getenv("SWR_PROFILE_DURATION_MS");
  u64 delay=delay_env?strtoull(delay_env,NULL,10):0,duration=duration_env?strtoull(duration_env,NULL,10):0;
  for(;;){ Sleep(g_pboot? 2 : 1);
    u64 elapsed=GetTickCount64()-start;
    if(elapsed<delay)continue;
    if(duration && elapsed>=delay+duration){prof_write();pring_dump();break;}
    LONG n=g_npth; if(n>256) n=256;
    for(LONG i=0;i<n;i++){ HANDLE h=g_pth[i]; if(!h || GetThreadId(h)==me) continue; if(main_only && GetThreadId(h)!=__atomic_load_n(&g_prof_main_tid,__ATOMIC_ACQUIRE))continue;
      DWORD tid=GetThreadId(h); int ring=g_pring && tid==__atomic_load_n(&g_prof_main_tid,__ATOMIC_ACQUIRE);
      if(SuspendThread(h)==(DWORD)-1) continue; CONTEXT cx; memset(&cx,0,sizeof cx); cx.ContextFlags=CONTEXT_CONTROL;
      if(GetThreadContext(h,&cx)){ if(g_pring && !ring && (ring_all || (ring_host && tid==__atomic_load_n(&g_prof_gpu_tid,__ATOMIC_ACQUIRE)))) ring=1;   /* SWR_PROFILE_RING_HOST: the native Vulkan GPU thread too */
        if(ring) pring_grab(&cx); ResumeThread(h); prof_note(cx.Rip); if(ring) pring_add(&cx,tid); } else ResumeThread(h); }
    if(g_pring && !g_pring_stop && g_pring_n-g_pring_done>=2000) pring_flush(0);
    if(GetTickCount64()-last>=(g_pboot? 5000u : 10000u)){ last=GetTickCount64(); prof_write(); }
    if(g_pboot && GetTickCount64()-start>=90000){ prof_write(); break; } }
  return 0; }

void plat_prof_start(int boot){
  if(!g_mod || !g_mod->nentries) return;
  { static char pf[1200]; snprintf(pf,sizeof pf,"%s%s",path_cwd(SP_LOGS),boot? "startup.txt" : "profile.txt"); g_pfile=pf; }
  g_pboot=boot; const char*output=getenv("SWR_PROFILE_PATH");if(output&&output[0])g_pfile=output;
  g_npe=g_mod->nentries; g_pe=malloc(sizeof(PEnt)*g_npe); g_pcnt=calloc(g_npe,4); g_plo=~0ull; g_phi=0;
  for(u32 i=0;i<g_npe;i++){ g_pe[i].host=(u64)(uintptr_t)g_mod->entry_fn[i]; g_pe[i].idx=i; if(g_pe[i].host<g_plo) g_plo=g_pe[i].host; if(g_pe[i].host>g_phi) g_phi=g_pe[i].host; }
  qsort(g_pe,g_npe,sizeof(PEnt),pe_cmp);
  { const char* rp=getenv("SWR_PROFILE_RING"); if(rp && rp[0]){ const char* mx=getenv("SWR_PROFILE_RING_MAX");
      g_pring_cap= mx? (u32)strtoul(mx,NULL,10) : 262144u; g_pring=calloc(g_pring_cap,sizeof(PRingEnt));
      if(g_pring){ extern char __ImageBase; g_pring_path=rp; g_rexe_lo=(u64)(uintptr_t)&__ImageBase;
        { IMAGE_NT_HEADERS* nt=(IMAGE_NT_HEADERS*)(g_rexe_lo+(u64)((IMAGE_DOS_HEADER*)g_rexe_lo)->e_lfanew); g_rexe_hi=g_rexe_lo+nt->OptionalHeader.SizeOfImage; }
        pring_mod_range(g_plo,&g_rdll_lo,&g_rdll_hi); atexit(pring_atexit);
        { FILE* f=fopen(rp,"w"); if(f){
            fprintf(f,"# main-thread sample ring, %u samples max; exe_base=%llx dll_base=%llx\n",g_pring_cap,(unsigned long long)g_rexe_lo,(unsigned long long)g_rdll_lo);
            fprintf(f,"# G:guest_entry+host_offset  X:exe_offset (VMA=imagebase+offset)  M:module+offset. frames = call-preceded stack words, innermost first\n");
            fprintf(f,"t_ns,tid,rip,frames\n"); fclose(f); } }
        LOG("profile: main-thread sample ring -> %s (%u samples max)\n",rp,g_pring_cap); } } }
  { HANDLE d=NULL; DuplicateHandle(GetCurrentProcess(),GetCurrentThread(),GetCurrentProcess(),&d,0,FALSE,DUPLICATE_SAME_ACCESS); plat_prof_add_thread(d); CloseHandle(d); }
  uintptr_t h=_beginthreadex(NULL,0,prof_thread,NULL,0,NULL); if(h){ SetThreadPriority((HANDLE)h,THREAD_PRIORITY_TIME_CRITICAL); CloseHandle((HANDLE)h); } }
#else
#if defined(__linux__) && !defined(__ANDROID__)
#include <dirent.h>
#include <sys/prctl.h>
/* user + system time per thread since the last report, the busiest first: /proc, read on the render thread every 5 s */
int plat_thread_cpu_text(char* out, int cap, u64 now, int prime){ int o=0;
  typedef struct { int tid; u64 u,s; char name[16]; } TC; static TC last[256]; static int nlast; static u64 tlast;
  TC cur[256], top[6]; int n=0, nt=0; memset(top,0,sizeof top); DIR* d=opendir("/proc/self/task"); if(!d) return 0;
  struct dirent* e; u64 hz=(u64)sysconf(_SC_CLK_TCK); if(!hz) hz=100; double dt=tlast? (now-tlast)/1e9 : 0;
  while((e=readdir(d)) && n<256){ int tid=atoi(e->d_name); if(tid<=0) continue; char p[64], b[512]; snprintf(p,sizeof p,"/proc/self/task/%d/stat",tid);
    FILE* s=fopen(p,"r"); if(!s) continue; size_t l=fread(b,1,sizeof b-1,s); fclose(s); b[l]=0;
    char* p0=strchr(b,'('), *c=strrchr(b,')'); if(!p0||!c) continue; TC t; memset(&t,0,sizeof t); t.tid=tid; size_t nl=(size_t)(c-p0-1); if(nl>15) nl=15; memcpy(t.name,p0+1,nl);
    unsigned long long ut=0, st=0; if(sscanf(c+2,"%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu",&ut,&st)!=2) continue; t.u=ut; t.s=st; cur[n++]=t;
    for(int i=0;i<nlast;i++) if(last[i].tid==tid){ TC x=t; x.u=t.u-last[i].u; x.s=t.s-last[i].s; u64 sum=x.u+x.s;
        for(int k=0;k<6;k++) if(sum>top[k].u+top[k].s){ for(int m=5;m>k;m--) top[m]=top[m-1]; top[k]=x; break; } break; } }
  closedir(d); (void)nt;
  if(!prime && dt>0.5 && cap>1024){ o=snprintf(out,(size_t)cap,"      threads CPU (%% of a core, user+system): ");   /* 6 threads of 15 characters: far below 1 KB */
    for(int k=0;k<6 && top[k].tid;k++) o+=snprintf(out+o,(size_t)(cap-o),"%s %d: %.0f+%.0f  ",top[k].name,top[k].tid,100.0*top[k].u/hz/dt,100.0*top[k].s/hz/dt); o+=snprintf(out+o,(size_t)(cap-o),"\n"); }
  memcpy(last,cur,sizeof(TC)*(size_t)n); nlast=n; tlast=now; return o; }
void perf_overlay_role(const char*);   /* perf_overlay.c: the frame-time graph's thread loads */
void plat_diag_role(const char*s){ prctl(PR_SET_NAME,s,0,0,0); perf_overlay_role(s); }
void plat_diag_guest(KThread*t){ plat_diag_role(t->is_main? "guest-main" : "guest"); }
#else
int plat_thread_cpu_text(char* out, int cap, u64 now, int prime){ (void)now; if(prime || cap<64) return 0; return snprintf(out,(size_t)cap,"      threads CPU: unavailable on this platform\n"); }
void plat_diag_role(const char*s){(void)s;}
void plat_diag_guest(KThread*t){(void)t;}
#endif
void plat_thread_diag_start(void){}
/* ------------------------------------------------------------------ POSIX */
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sched.h>
#include <errno.h>

void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); }

void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); }

void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }

void pc_init(PCond* c){ pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a,CLOCK_MONOTONIC); pthread_cond_init(&c->c,&a); }

void pc_signal(PCond* c){ pthread_cond_signal(&c->c); }

void pc_broadcast(PCond* c){ pthread_cond_broadcast(&c->c); }

int pc_wait(PCond* c, PMutex* m, i64 ns){
  if(ns<0){ pthread_cond_wait(&c->c,&m->l); return 0; }
  struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); u64 t=(u64)ts.tv_sec*1000000000ull+ts.tv_nsec+(u64)ns;
  ts.tv_sec=t/1000000000ull; ts.tv_nsec=t%1000000000ull;
  return pthread_cond_timedwait(&c->c,&m->l,&ts)==ETIMEDOUT; }
typedef struct { PThreadFn fn; void* arg; } TArg;

#if defined(__linux__) && !defined(__ANDROID__)
/* each thread gets its own signal stack: sigaltstack is per thread, and a thread without one that overflows its stack
   can't run the crash handler, so the process ended with nothing in the log (the Windows side: SetThreadStackGuarantee) */
static void altstack_free(void* sp){ stack_t ss; memset(&ss,0,sizeof ss); ss.ss_flags=SS_DISABLE; sigaltstack(&ss,NULL); free(sp); }
static void* tstart(void* p){ TArg a=*(TArg*)p; free(p);
  stack_t ss; memset(&ss,0,sizeof ss); ss.ss_size=65536; ss.ss_sp=malloc(ss.ss_size);
  if(ss.ss_sp && sigaltstack(&ss,NULL)){ free(ss.ss_sp); ss.ss_sp=NULL; }
  pthread_cleanup_push(altstack_free,ss.ss_sp);   /* plat_thread_exit (pthread_exit) runs it too */
  a.fn(a.arg);
  pthread_cleanup_pop(1);
  return NULL; }
#else
static void* tstart(void* p){ TArg a=*(TArg*)p; free(p); a.fn(a.arg); return NULL; }
#endif

int plat_thread(PThreadFn fn, void* arg, size_t stack){
  TArg* a=malloc(sizeof *a); a->fn=fn; a->arg=arg; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at,stack);
  pthread_attr_setdetachstate(&at,PTHREAD_CREATE_DETACHED); pthread_t t; int r=pthread_create(&t,&at,tstart,a); pthread_attr_destroy(&at); return r? -1 : 0; }

void plat_thread_exit(void){ pthread_exit(NULL); }

void plat_sleep_ns(i64 ns){ if(ns<=0){ sched_yield(); return; } struct timespec ts={ns/1000000000,ns%1000000000}; while(nanosleep(&ts,&ts)==-1 && errno==EINTR); }

void plat_yield(void){ sched_yield(); }

void plat_thread_low_priority(void){ }

void plat_thread_high_priority(void){ }

u64 plat_thread_cpu_ns(void){ struct timespec ts; clock_gettime(CLOCK_THREAD_CPUTIME_ID,&ts); return (u64)ts.tv_sec*1000000000ull+ts.tv_nsec; }

u64 plat_process_cpu_ns(void){ struct timespec ts; clock_gettime(CLOCK_PROCESS_CPUTIME_ID,&ts); return (u64)ts.tv_sec*1000000000ull+ts.tv_nsec; }

u64 plat_ns(void){ struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return (u64)ts.tv_sec*1000000000ull+ts.tv_nsec; }
/* the 19.2 MHz counter from the monotonic clock, split so the product can't overflow (main.c rt_ticks fast path) */
u64 plat_ticks_raw(void){ u64 n=plat_ns(); return n/10000ull*192ull + (n%10000ull)*192ull/10000ull; }

i64 plat_unix_time(void){ return (i64)time(NULL); }

i64 plat_tz_offset(void){ time_t t=time(NULL); struct tm lt; localtime_r(&t,&lt); return (i64)lt.tm_gmtoff; }
int g_ww_ok;

int plat_ww_collect(u8* base, u64 size, void (*cb)(u64)){ (void)base; (void)size; (void)cb; return -1; }

/* Written-page tracking for renderer=vulkan_native, Linux 6.7 and later: what MEM_WRITE_WATCH does on Windows. The
   reservation is registered with a userfaultfd in asynchronous write-protect mode, where the kernel clears the
   protection itself on a write (no handler thread), and PAGEMAP_SCAN lists the written pages and protects them again.
   Declared here: the build machine's kernel headers may be older than the kernel it runs on */
#if defined(__linux__) && !defined(__ANDROID__)
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <linux/userfaultfd.h>
#define WW_USER_MODE_ONLY 1
#define WW_FEATURES ((1ull<<13)|(1ull<<15))   /* UFFD_FEATURE_WP_UNPOPULATED, UFFD_FEATURE_WP_ASYNC */
typedef struct { u64 start, end, categories; } WwRegion;
typedef struct { u64 size, flags, start, end, walk_end, vec, vec_len, max_pages, category_inverted, category_mask, category_anyof_mask, return_mask; } WwScan;
#define WW_PAGEMAP_SCAN _IOWR('f',16,WwScan)
#define WW_MATCH_WP 1ull         /* PM_SCAN_WP_MATCHING */
#define WW_IS_WRITTEN 2ull       /* PAGE_IS_WRITTEN */
static int g_ww_pagemap=-1;
static void ww_setup(u8* p, u64 size){
  int fd=(int)syscall(SYS_userfaultfd,O_CLOEXEC|O_NONBLOCK|WW_USER_MODE_ONLY); if(fd<0){ LOG("write tracking: no userfaultfd (%s)\n",strerror(errno)); return; }
  struct uffdio_api api; memset(&api,0,sizeof api); api.api=UFFD_API; api.features=WW_FEATURES;
  if(ioctl(fd,UFFDIO_API,&api)){ LOG("write tracking: this kernel has no asynchronous write protection (Linux 6.7 or later needed)\n"); close(fd); return; }
  struct uffdio_register reg; memset(&reg,0,sizeof reg); reg.range.start=(u64)(uintptr_t)p; reg.range.len=size; reg.mode=UFFDIO_REGISTER_MODE_WP;
  if(ioctl(fd,UFFDIO_REGISTER,&reg)){ LOG("write tracking: could not register guest memory (%s)\n",strerror(errno)); close(fd); return; }
  int pm=open("/proc/self/pagemap",O_RDONLY|O_CLOEXEC); if(pm<0){ close(fd); return; }
  g_ww_pagemap=pm; g_ww_ok=1; }   /* fd stays open: closing it would end the registration */
int plat_ww_scan(u8* p, u64 size, void (*cb)(u8* p, u64 size)){
  if(g_ww_pagemap<0) return -1;
  u64 start=(u64)(uintptr_t)p&~0xFFFull, end=((u64)(uintptr_t)p+size+0xFFF)&~0xFFFull;
  while(start<end){ WwRegion r[64]; WwScan a; memset(&a,0,sizeof a); a.size=sizeof a; a.flags=WW_MATCH_WP; a.start=start; a.end=end;
    a.vec=(u64)(uintptr_t)r; a.vec_len=64; a.category_mask=WW_IS_WRITTEN; a.return_mask=WW_IS_WRITTEN;
    int n=ioctl(g_ww_pagemap,WW_PAGEMAP_SCAN,&a); if(n<0) return -1;
    for(int i=0;i<n;i++) cb((u8*)(uintptr_t)r[i].start,r[i].end-r[i].start);
    if(n<64 || !a.walk_end || a.walk_end>=end) break;   /* a full list may have stopped the walk early */
    start=a.walk_end; }
  return 0; }
#else
static void ww_setup(u8* p, u64 size){ (void)p; (void)size; }
#endif

u8* plat_vm_reserve(u64 size){ void* p=mmap(NULL,size,PROT_NONE,MAP_PRIVATE|MAP_ANONYMOUS|MAP_NORESERVE,-1,0); if(p==MAP_FAILED) return NULL;
  if(getenv("SWR_WW")) ww_setup((u8*)p,size);
  return (u8*)p; }

static int g_vm_errno;
int plat_vm_commit(u8* p, u64 size){ if(!mprotect(p,size,PROT_READ|PROT_WRITE)) return 0; g_vm_errno=errno; return -1; }
void plat_mem_report(char* b, int n){ snprintf(b,n,"error %d: %s",g_vm_errno,strerror(g_vm_errno)); }

void plat_vm_decommit(u8* p, u64 size){ madvise(p,size,MADV_DONTNEED); mprotect(p,size,PROT_NONE); }

void* plat_dl_open(const char* path){ return dlopen(path,RTLD_NOW|RTLD_LOCAL); }

void* plat_dl_sym(void* h, const char* n){ return dlsym(h,n); }

int plat_mkdir(const char* p){ return mkdir(p,0755); }

int plat_is_dir(const char* p){ struct stat s; return !stat(p,&s) && S_ISDIR(s.st_mode); }
typedef struct { DIR* d; char path[1024]; } PD_;

int plat_dir_open(PDir* d, const char* path){ PD_* p=malloc(sizeof *p); p->d=opendir(path); if(!p->d){ free(p); return -1; } strncpy(p->path,path,1023); p->path[1023]=0; d->h=p; return 0; }

int plat_dir_next(PDir* d){ PD_* p=d->h; struct dirent* e;
  while((e=readdir(p->d))){ if(!strcmp(e->d_name,".")||!strcmp(e->d_name,"..")) continue; strncpy(d->name,e->d_name,511); d->name[511]=0;
    char f[1600]; snprintf(f,sizeof f,"%s/%s",p->path,e->d_name); struct stat s; if(stat(f,&s)) continue; d->is_dir=S_ISDIR(s.st_mode); d->size=(u64)s.st_size; return 1; }
  return 0; }

void plat_dir_close(PDir* d){ PD_* p=d->h; closedir(p->d); free(p); }

u64 plat_file_size(const char* p){ struct stat s; if(stat(p,&s)) return 0; return (u64)s.st_size; }

int plat_pread(FILE* f, void* buf, u64 size, u64 off){ return (int)pread(fileno(f),buf,size,(off_t)off); }

int plat_ncpu(void){ long n=sysconf(_SC_NPROCESSORS_ONLN); return n>0? (int)n : 1; }
#if defined(__GLIBC__)
#include <malloc.h>
/* glibc keeps a heap per thread group and raises its limit for "large" blocks (up to 32 MB) as they are freed, so decoded
   pictures (1.4 MB) and texture buffers end up between small ones and leave gaps it never gives back: about 0.5 GB in an
   hour of play. A fixed limit keeps large blocks in mappings of their own, given back when freed. SWR_OLD_MALLOC=1 = glibc's own. */
__attribute__((constructor)) static void heap_setup(void){ if(getenv("SWR_OLD_MALLOC")) return;
  mallopt(M_MMAP_THRESHOLD,1<<20); mallopt(M_TRIM_THRESHOLD,4<<20); }
#endif
static void plat_mem_line(char* b, size_t n){   /* this process's memory, threads, open files and mappings (a system has a limit for each), for mem_log */
  unsigned long long rss=0,anon=0,swp=0,v; int th=0,fds=0,maps=0; char l[4096]; FILE* f=fopen("/proc/self/status","r");
  if(f){ while(fgets(l,sizeof l,f)){ if(sscanf(l,"VmRSS: %llu",&v)==1) rss=v; else if(sscanf(l,"RssAnon: %llu",&v)==1) anon=v; else if(sscanf(l,"VmSwap: %llu",&v)==1) swp=v; else sscanf(l,"Threads: %d",&th); } fclose(f); }
  DIR* d=opendir("/proc/self/fd"); if(d){ while(readdir(d)) fds++; closedir(d); fds-=3; }
  f=fopen("/proc/self/maps","r"); if(f){ size_t k; while((k=fread(l,1,sizeof l,f))>0) for(size_t i=0;i<k;i++) maps+= l[i]=='\n'; fclose(f); }
  snprintf(b,n,"%llu MB in RAM (%llu MB own), %llu MB swapped out, %d threads, %d open files, %d mappings",rss>>10,anon>>10,swp>>10,th,fds,maps);
#if defined(__GLIBC__) && __GLIBC_PREREQ(2,33)
  { struct mallinfo2 m=mallinfo2(); size_t k=strlen(b); snprintf(b+k,n-k,", heap %llu MB used + %llu MB gaps, large blocks %llu MB",(unsigned long long)(m.uordblks>>20),(unsigned long long)(m.fordblks>>20),(unsigned long long)(m.hblkhd>>20)); }
#endif
  }
u64 plat_mem_free(void){ FILE* f=fopen("/proc/meminfo","r"); if(!f) return 0; char l[160]; unsigned long long k=0;
  while(fgets(l,sizeof l,f)) if(sscanf(l,"MemAvailable: %llu kB",&k)==1) break;
  fclose(f); return (u64)k<<10; }

void plat_battery(int* pct, int* chg){ *pct=100; *chg=1;
  FILE* f=fopen("/sys/class/power_supply/BAT0/capacity","r"); if(!f) return;
  if(fscanf(f,"%d",pct)!=1 || *pct<0 || *pct>100) *pct=100; fclose(f);
  f=fopen("/sys/class/power_supply/BAT0/status","r"); if(!f) return;
  char s[32]={0}; if(fgets(s,sizeof s,f)) *chg= strncmp(s,"Discharging",11)!=0; fclose(f); }

static void sighandler(int sig, siginfo_t* si, void* uc_){
  { extern void crash_freeze(void); crash_freeze(); }   /* glq.c: the crash log's times count from here */
  extern void crash_report(void* host_pc, void* fault_addr, int sig);
  if(!g_fatal_up) alarm(30);   /* a crash inside malloc: the report would wait for its lock for ever (fatal() turns this off for its dialog) */
  void* pc=NULL;
#if defined(__x86_64__)
  #include <ucontext.h>
  ucontext_t* uc=(ucontext_t*)uc_; pc=(void*)uc->uc_mcontext.gregs[REG_RIP];
#elif defined(__aarch64__)
  #include <ucontext.h>
  ucontext_t* uc=(ucontext_t*)uc_; pc=(void*)uc->uc_mcontext.pc;
#else
  (void)uc_;
#endif
  crash_report(pc,si->si_addr,sig); _exit(1); }
#if !defined(__ANDROID__)
/* errors and the F1 help as a desktop dialog: zenity (GNOME and most desktops) or kdialog (KDE, the
   Steam Deck). Without either the text is only in the log. wait=0 leaves the dialog open while the game runs */
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;

static void reap(void* p){ int st; waitpid((pid_t)(size_t)p,&st,0); }

void plat_message(const char* text, int error, int wait){
  if(!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) return;
  char* z[]={"zenity",error? "--error" : "--info","--no-markup","--no-wrap","--title=SwitchRecomp","--text",(char*)text,NULL};
  char* k[]={"kdialog","--title","SwitchRecomp",error? "--error" : "--msgbox",(char*)text,NULL};
  pid_t pid;
  if(posix_spawnp(&pid,z[0],NULL,NULL,z,environ) && posix_spawnp(&pid,k[0],NULL,NULL,k,environ)) return;
  if(wait) reap((void*)(size_t)pid); else plat_thread(reap,(void*)(size_t)pid,1<<16); }
/* the same with two buttons: 1 = the first one. 0 also without a dialog program */
int plat_ask(const char* text, const char* yes, const char* no){
  if(!getenv("DISPLAY") && !getenv("WAYLAND_DISPLAY")) return 0;
  char zy[80], zn[80]; snprintf(zy,sizeof zy,"--ok-label=%s",yes); snprintf(zn,sizeof zn,"--cancel-label=%s",no);
  char* z[]={"zenity","--question","--no-markup","--no-wrap","--title=Metroid Dread",zy,zn,"--text",(char*)text,NULL};
  char* k[]={"kdialog","--title","Metroid Dread","--yes-label",(char*)yes,"--no-label",(char*)no,"--warningyesno",(char*)text,NULL};
  pid_t pid; int st=0;
  if(posix_spawnp(&pid,z[0],NULL,NULL,z,environ) && posix_spawnp(&pid,k[0],NULL,NULL,k,environ)) return 0;
  while(waitpid(pid,&st,0)<0) if(errno!=EINTR) return 0;
  return WIFEXITED(st) && WEXITSTATUS(st)==0; }
#endif

#if defined(__linux__) && !defined(__ANDROID__)
/* The ways the game used to end with nothing in the log (a report: 2 hours in, the log just stops): a stop request
   (SIGTERM from Steam, gamescope or a launcher, SIGINT, SIGHUP when the terminal closes), abort() in a library (a
   graphics driver, out of memory), a lost output pipe (SIGPIPE when the launcher that reads stdout/stderr goes away)
   and exit() called by a library. Now each says so, with the sender where the kernel names one */
static const char* sig_name(int s){ switch(s){ case SIGTERM: return "SIGTERM, a request to close"; case SIGINT: return "SIGINT, Ctrl+C";
  case SIGHUP: return "SIGHUP, the terminal or session closed"; case SIGQUIT: return "SIGQUIT"; default: return "?"; } }
static void sigstop(int sig, siginfo_t* si, void* uc_){ (void)uc_;
  alarm(3);   /* if logging blocks (the interrupted thread held the log lock), SIGALRM still ends the program */
  char comm[64]="unknown"; int from= si && si->si_code<=0 && si->si_pid>0;   /* si_code <= 0: sent by a process (kill) */
  if(from){ char p[48]; snprintf(p,sizeof p,"/proc/%d/comm",(int)si->si_pid); int fd=open(p,O_RDONLY|O_CLOEXEC);
    if(fd>=0){ ssize_t n=read(fd,comm,sizeof comm-1); close(fd); if(n>0){ comm[n]=0; if(comm[n-1]=='\n') comm[n-1]=0; } } }
  if(from) logf_(0,"\n*** Stopped by signal %d (%s), sent by process %d (%s) ***\n",sig,sig_name(sig),(int)si->si_pid,comm);
  else logf_(0,"\n*** Stopped by signal %d (%s) ***\n",sig,sig_name(sig));
  signal(sig,SIG_DFL); raise(sig); }
static void sigabort(int sig, siginfo_t* si, void* uc_){
  alarm(5);
  logf_(0,"\n*** abort() was called: a library gave up (a graphics driver, the C library on a damaged heap, or out of memory) ***\n");
  sighandler(sig,si,uc_); }
static void on_exit_posix(void){ if(!g_exiting) logf_(0,"\n*** The program was ended by exit() outside the game's own exit (a library: e.g. the X11 connection was lost) ***\n"); }
#endif
void plat_install_crash_handler(void){
  struct sigaction sa; memset(&sa,0,sizeof sa); sa.sa_sigaction=sighandler; sa.sa_flags=SA_SIGINFO|SA_ONSTACK;
  static char altstack[65536]; stack_t ss; ss.ss_sp=altstack; ss.ss_size=sizeof altstack; ss.ss_flags=0; sigaltstack(&ss,NULL);   /* this (main) thread's; tstart gives the others theirs */
  sigaction(SIGSEGV,&sa,NULL); sigaction(SIGBUS,&sa,NULL); sigaction(SIGILL,&sa,NULL); sigaction(SIGFPE,&sa,NULL);
#if defined(__linux__) && !defined(__ANDROID__)
  { struct sigaction st; memset(&st,0,sizeof st); st.sa_sigaction=sigstop; st.sa_flags=SA_SIGINFO|SA_ONSTACK;
    sigaction(SIGTERM,&st,NULL); sigaction(SIGINT,&st,NULL); sigaction(SIGHUP,&st,NULL); sigaction(SIGQUIT,&st,NULL);
    st.sa_sigaction=sigabort; st.sa_flags=SA_SIGINFO|SA_ONSTACK|SA_RESETHAND; sigaction(SIGABRT,&st,NULL);
    signal(SIGPIPE,SIG_IGN);   /* a closed stdout/stderr pipe: the write fails (EPIPE) and the game goes on */
    atexit(on_exit_posix); }
  { extern int backtrace(void**,int); void* w[2]; backtrace(w,2); }   /* crash_report's call list: libgcc_s loaded now */
#endif
}
#endif
#ifndef _WIN32
void plat_prof_start(int boot){ (void)boot; }
void plat_prof_mark_main(void){}
void plat_prof_mark_gpu(void){}
#endif
