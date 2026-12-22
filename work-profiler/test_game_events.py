# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The game's own events (runtime/speedrun.c, runtime/discord.c): both files as they are, fed with script calls.

A second run in one session starts without an area or room split; later areas and rooms still split; a reload after a
death is no split. With the timer and Discord off, only the calls that say where the player is are passed on, so
Discord turned on during play shows the right area and start time at once.
Run: python work-profiler/test_game_events.py --cc gcc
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

DISCORD = r'''
#include "discord.c"
void t_activity(char* o, size_t n){ build_activity(o,n); }
long long t_start(void){ return (long long)g_start; }
long long t_proc(void){ return (long long)g_proc_start; }
void t_shift(long long s){ g_start-=(time_t)s; g_proc_start-=(time_t)s; }
'''
MAIN = r'''
#include "speedrun.c"
#include <assert.h>
#include <stdarg.h>
/* ---- the runtime around it */
static u8 mem[65536]; u8* g_mem=mem; int g_frames=1; void* g_code_mod=(void*)1; int companion_on;
static ScriptCb slot; static KThread me; static u64 now=1000000000ull; static int threads, in_game_;
static char logs[65536];
u64 plat_ns(void){ return now; }
void plat_sleep_ns(i64 n){ (void)n; }
int plat_thread(void (*f)(void*), void* p, size_t s){ (void)f; (void)p; (void)s; threads++; return 0; }
void* plat_dl_sym(void* h, const char* n){ (void)h; return !strcmp(n,"swr_script_cb")? (void*)&slot : NULL; }
void pm_init(PMutex* m){ (void)m; } void pm_lock(PMutex* m){ (void)m; } void pm_unlock(PMutex* m){ (void)m; }
KThread* kthread_cur(void){ me.is_main=1; return &me; }
void mem_query(u64 a, MemBlock* b){ (void)a; memset(b,0,sizeof *b); b->size=sizeof mem; b->perm=PERM_R; }
int companion_active(void){ return companion_on; }
int swr_in_scenario(void){ return in_game_; }
void logf_(int l, const char* f, ...){ (void)l; size_t n=strlen(logs); va_list v; va_start(v,f); vsnprintf(logs+n,sizeof logs-n,f,v); va_end(v); }
extern int g_opt_discord; extern char g_opt_discord_app[]; void discord_frame(void);
void t_activity(char*,size_t); long long t_start(void), t_proc(void); void t_shift(long long);
/* ---- a script call as the game makes it, and a frame */
static void call(const char* name, const char* s0, const char* s2){
  if(!slot) return;
  strcpy((char*)mem+256,name); strcpy((char*)mem+512,"sss"); strcpy((char*)mem+768,s0); strcpy((char*)mem+1024,""); strcpy((char*)mem+1280,s2);
  u64 x[3]={768,1024,1280}; slot(mem,256,512,x); }
static void frame(void){ g_frames++; now+=16666667ull; speedrun_frame(); discord_frame(); }
static int splits(void){ return g_nsplit; }
static int shows(const char* t){ char b[1024]; t_activity(b,sizeof b); return strstr(b,t)!=NULL; }
static void newgame(const char* area){ in_game_=0; frame(); call("Init.CreateAndInitNewGame","",""); call("Scenario.SetCurrentScenario",area,""); frame(); in_game_=1; frame(); }
static void load(const char* area){ in_game_=0; frame(); call("Scenario.OnLoadGameFromSaveData","",""); call("Scenario.SetCurrentScenario",area,""); frame(); in_game_=1; frame(); }
static void area(const char* to){ call("Scenario.SetCurrentScenario",to,""); frame(); }
static void room(const char* from, const char* to){ call("CurrentScenario.OnSubAreaChange",from,to); frame(); }
int main(void){
  strcpy(g_opt_discord_app,"1"); g_opt_sr_splits=3;
  /* everything off: the area and the start are followed, no run, no other call kept, nothing sent or logged */
  frame(); assert(slot==note_cb); assert(shows("Main menu"));
  newgame("s010_cave"); assert(!strcmp(g_area,"s010_cave") && g_run!=R_RUN && !threads);
  call("CurrentScenario.OnSubAreaChange","a","b"); call("CurrentScenario.OnBossDeath","scorpius",""); call("Scenario.OnLoadGameFromSaveDataX","","");
  call("Scenario.SetCurrentScenarioX","s020_magma",""); assert(g_ev_n==0); frame(); assert(!strcmp(g_area,"s010_cave") && !logs[0]);
  /* Discord turned on during play */
  long long st=t_start(); assert(st>0); t_shift(600);
  g_opt_discord=1; frame(); assert(threads==1 && slot==script_cb && t_start()==st-600);
  assert(shows("Artaria") && !shows("Main menu")); { char t[64]; snprintf(t,sizeof t,"\"start\":%lld",st-600); assert(shows(t)); }
  call("CurrentScenario.OnPlayerDead","Samus",""); frame(); load("s010_cave"); assert(t_start()==st-600 && shows("Artaria"));
  in_game_=0; frame(); assert(shows("Main menu") && !shows("Artaria"));
  g_opt_discord=0; frame(); assert(slot==note_cb);
  /* off again: another save loaded from the menu, then on: that save's area and start */
  now+=60000000000ull; load("s050_forest"); assert(t_start()>st-600); g_opt_discord=1; frame(); assert(shows("Ghavoran")); g_opt_discord=0; frame();
  /* the timer: first run */
  g_opt_sr=1; frame(); newgame("s010_cave"); assert(g_run==R_RUN && splits()==0);
  room("","collision_camera_000"); assert(splits()==0); room("collision_camera_000","collision_camera_001"); assert(splits()==1);
  area("s020_magma"); assert(splits()==2); room("","collision_camera_010"); assert(splits()==2); room("collision_camera_010","collision_camera_011"); assert(splits()==3);
  area("s020_magma"); assert(splits()==3);
  /* a death and its reload: the same area, no split, the run goes on */
  call("CurrentScenario.OnPlayerDead","Samus",""); frame(); load("s020_magma"); room("","collision_camera_010"); assert(splits()==3 && g_run==R_RUN);
  area("s010_cave"); assert(splits()==4); room("","collision_camera_002");
  /* second run in one session, from another area and with the last run's room still named */
  area("s030_baselab"); room("","collision_camera_020");
  newgame("s010_cave"); assert(splits()==0); room("collision_camera_020","collision_camera_000"); assert(splits()==0);
  room("collision_camera_000","collision_camera_001"); assert(splits()==1); area("s020_magma"); assert(splits()==2);
  /* third run, starting in the area and room the last one ended in: its next area still splits */
  room("","collision_camera_010"); newgame("s020_magma"); room("","collision_camera_010"); assert(splits()==0); area("s030_baselab"); assert(splits()==1);
  /* any save loaded starts a run (practice): the load's own area is where it starts */
  g_opt_sr_start=1; load("s050_forest"); assert(g_run==R_RUN && splits()==0); room("x","y"); assert(splits()==0); room("y","z"); assert(splits()==1); area("s060_quarantine"); assert(splits()==2);
  /* boss rush: each fight is its own run */
  area("s201_bossrush_scorpius"); assert(splits()==0); area("s202_bossrush_kraid"); assert(splits()==0);
  /* a companion module alone keeps every call coming */
  g_opt_sr=0; frame(); assert(slot==note_cb); companion_on=1; frame(); assert(slot==script_cb);
  puts("game events: runs, splits and Discord's area as expected"); return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / 'm.c').write_text(MAIN, encoding='utf-8'); (d / 'd.c').write_text(DISCORD, encoding='utf-8')
    x = d / 't.exe'
    subprocess.run([a.cc, '-O1', '-w', '-I', str(ROOT / 'runtime'), str(d / 'm.c'), str(d / 'd.c'), '-o', str(x)]
                   + ([] if os.name == 'nt' else ['-lpthread', '-ldl']), check=True)
    sys.exit(subprocess.run([str(x)], cwd=d, timeout=60).returncode)
