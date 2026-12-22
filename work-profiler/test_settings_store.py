# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The settings file (main.c ini_load, ini_write, ini_poll, settings_save_now): the production code in a small C harness.
Every key of a large .ini survives a start, a failed write (disk full, locked file) keeps the old file and is tried again,
a file that is there but can't be read is never replaced by the defaults (its values come in once it can be read), and a
change made just before quitting is saved. No game files, and only a temporary folder is written.
Run: python -B work-profiler/test_settings_store.py --cc /path/to/gcc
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
s = (ROOT / 'runtime/main.c').read_text(encoding='latin-1')
def part(b, e): i = s.index(b); return s[i:s.index(e, i)] + '\n'
code = (part('/* legacy (spanish) key names', 'static void env_switch(const char* name, int on);')
        + 'static char applied[64]; static void ini_apply(const char* k, const char* v){ if(!strcmp(k,"other_7")) snprintf(applied,sizeof applied,"%s",v); }\nstatic void cli_apply(void){}\n'
        + part('void ini_load(const char* path){', '/* --key=value for every key of the tables above')
        + part('/* the new file takes the old one', 'static void env_switch(const char* name, int on){')
        + part('/* before a restart from the in-game menu', 'static void settings_drain(void){'))
harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif
typedef unsigned long long u64; typedef long long i64; typedef unsigned u32; typedef struct { int l; } PMutex;
static int nwarn; static char warned[4096], logged[4096];
#define LOG(...) ((void)snprintf(logged,sizeof logged,__VA_ARGS__))
#define WARN(...) (nwarn++,(void)snprintf(warned,sizeof warned,__VA_ARGS__))
#define MEDIA_TURNS 1
void pm_init(PMutex* m){ (void)m; } void pm_lock(PMutex* m){ (void)m; } void pm_unlock(PMutex* m){ (void)m; }
static u64 now_ns=1; u64 plat_ns(void){ return now_ns; }
static int full; static int t_ferror(FILE* f){ return full? 1 : ferror(f); }
#undef ferror
#define ferror(f) t_ferror(f)
static int deny; static FILE* t_fopen(const char* p, const char* m){ if(deny && *m=='r'){ errno=EACCES; return NULL; } return fopen(p,m); }   /* no permission to read */
#define fopen(p,m) t_fopen(p,m)
''' + code + r'''
#undef ferror
#undef fopen
static int fails, ncase;
static void expect(const char* what, long got, long want){ ncase++; if(got!=want){ printf("FAIL %s: got %ld want %ld\n",what,got,want); fails++; } }
static int has(const char* path, const char* line){ FILE* f=fopen(path,"r"); if(!f) return -1; char l[2048]; int n=0; while(fgets(l,sizeof l,f)){ l[strcspn(l,"\r\n")]=0; if(!strcmp(l,line)) n++; } fclose(f); return n; }
static int exists(const char* p){ struct stat st; return !stat(p,&st); }
int main(int argc, char** argv){
  const char* p=argv[1]; char tmp[2048]; snprintf(tmp,sizeof tmp,"%s.tmp",p);
  g_setq_init=1;
  int known=0; FILE* f=fopen(p,"w"); for(int s=0;INI_SECS[s].title;s++) for(const IniOpt* o=INI_SECS[s].o;o->key;o++){ known++; fprintf(f,"%s=v%d\n",o->key,known); }
  for(int i=0;i<140;i++) fprintf(f,"other_%d=%d\n",i,i*7);
  fclose(f);
  ini_open(p);
  expect("no key dropped, no warning",nwarn,0);
  int k=0, miss=0; char l[300];
  for(int s=0;INI_SECS[s].title;s++) for(const IniOpt* o=INI_SECS[s].o;o->key;o++){ k++; snprintf(l,sizeof l,"%s=v%d",o->key,k); if(has(p,l)!=1) miss++; }
  for(int i=0;i<140;i++){ snprintf(l,sizeof l,"other_%d=%d",i,i*7); if(has(p,l)!=1) miss++; }
  expect("every known and unknown key written back once",miss,0);
  /* a full disk */
  full=1; ini_set("volume_x","1"); ini_poll();
  expect("full disk: the old file is kept",has(p,"other_5=35"),1); expect("full disk: not in it",has(p,"volume_x=1"),0);
  expect("full disk: no .tmp left",exists(tmp),0); expect("full disk: one warning",nwarn,1); expect("full disk: still to be saved",g_ini_dirty,1);
  now_ns+=1000000000ull; full=0; ini_poll(); expect("not tried again after 1 s",has(p,"volume_x=1"),0);
  now_ns+=10000000000ull; ini_poll(); expect("saved after 10 s",has(p,"volume_x=1"),1); expect("nothing left to save",g_ini_dirty,0);
#ifdef _WIN32
  { HANDLE h=CreateFileA(p,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL);   /* another program holds it open */
    ini_set("volume_x","2"); ini_poll(); expect("locked: the old file is kept",has(p,"volume_x=1"),1); expect("locked: no .tmp left",exists(tmp),0); expect("locked: one more warning",nwarn,2);
    logged[0]=0; settings_save_now(); expect("locked at exit: no success logged",logged[0]!=0,0); expect("locked at exit: the old file is kept",has(p,"volume_x=1"),1);
    CloseHandle(h); g_ini_dirty=1; settings_save_now(); expect("unlocked: saved at exit",has(p,"volume_x=2"),1); expect("unlocked: and said so",strstr(logged,"saved")!=NULL,1); }
#endif
  /* quit right after a change in the menu: still in the queue */
  settings_queue("other_5","36"); settings_save_now(); expect("queued change saved at exit",has(p,"other_5=36"),1); expect("the old value is gone",has(p,"other_5=35"),0);
  { u64 m=g_ini_mtime; remove(p); settings_save_now(); expect("nothing changed: nothing written",exists(p),0); (void)m; }
  /* there but unreadable: at the start, on later writes, at exit, on a reload */
  { FILE* g=fopen(p,"w"); fprintf(g,"other_7=player\nvolume_x=5\ndocked=1\n"); fclose(g); }
  int w0=nwarn; deny=1; g_ini_n=0; g_ini_dirty=0; ini_open(p);
  expect("unreadable at the start: not replaced",has(p,"other_7=player"),1); expect("unreadable: no defaults in it",has(p,"[Display]"),0); expect("unreadable: said once",nwarn-w0,1);
  expect("unreadable: the defaults are used",strcmp(ini_get("docked","0"),"0"),0);
  now_ns+=20000000000ull; ini_set("volume_x","6"); for(int i=0;i<5;i++) ini_poll(); logged[0]=0; settings_save_now();
  expect("unreadable: not replaced by a later write",has(p,"volume_x=5"),1); expect("unreadable: no success logged",logged[0]!=0,0); expect("unreadable: no more warnings",nwarn-w0,1);
  deny=0; now_ns+=20000000000ull; ini_poll();
  expect("readable again: the player's values are in use",strcmp(applied,"player")||strcmp(ini_get("docked","0"),"1"),0); expect("readable again: they stay in the file",has(p,"other_7=player")==1 && has(p,"docked=1")==1,1);
  expect("readable again: the change made meanwhile wins",has(p,"volume_x=6"),1); expect("readable again: nothing left to save",g_ini_dirty,0);
  { FILE* g=fopen(p,"a"); fprintf(g,"other_8=edited\n"); fclose(g); g_ini_mtime=1; }
  deny=1; ini_poll(); expect("edited but held by the editor: not touched",has(p,"other_8=edited"),1); expect("the settings in use stay",strcmp(ini_get("other_7",""),"player"),0);
  deny=0; ini_poll(); expect("then read",strcmp(ini_get("other_8",""),"edited"),0);
#ifdef _WIN32
  { HANDLE h=CreateFileA(p,GENERIC_READ,0,NULL,OPEN_EXISTING,0,NULL); g_ini_n=0; ini_open(p); ini_set("volume_x","7"); ini_poll(); CloseHandle(h);   /* a real lock */
    expect("held open by another program at the start: not replaced",has(p,"other_8=edited"),1); now_ns+=20000000000ull; ini_poll(); expect("then merged",has(p,"other_8=edited")==1 && has(p,"volume_x=7")==1,1); }
#endif
  remove(p); g_ini_n=0; ini_open(p); expect("no file: written with the defaults",has(p,"[Display]"),1);
  /* past the limit */
  int w=nwarn; for(int i=0;i<600;i++){ snprintf(l,sizeof l,"many_%d",i); ini_store(l,"1"); } expect("past the limit: one warning",nwarn-w,1); expect("the store is full, not past its end",g_ini_n,INI_MAXK);
  if(fails) return 1;
  printf("Settings store: %d cases PASS (%d known keys + 140 others, full disk, %sunreadable file, exit, limit %d)\n",ncase,known,
#ifdef _WIN32
         "locked file, ",
#else
         "",
#endif
         INI_MAXK);
  return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w').write(harness)
    for defs in ([], ['-DSWR_RELEASE']):
        subprocess.run([a.cc, '-O1', '-w', *defs, c, '-o', exe], check=True)
        r = subprocess.run([exe, os.path.join(d, 'test.ini')]).returncode
        if r: raise SystemExit(r)
