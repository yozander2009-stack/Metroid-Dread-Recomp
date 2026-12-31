# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Fast loading's texture read-ahead (runtime/fastload.c): the production file in a small C harness that plays the game's
part on made-up texture files, and compares every texture it hands over with the contents. Also: a missing and a damaged
file, names cut by a read step, a texture asked for before it is ready, other packages, the option off, two loads in a row,
the end of a load while the threads still work, and a PC with few cores or little memory. No game files. Needs zlib1.dll (Windows) or libz.so.1 (Linux) on the PATH.
Run: python -B work-profiler/test_fast_loading.py --cc /path/to/gcc
"""
import argparse
import gzip
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--zlib', help='the zlib1.dll to test (Windows), else the one on the PATH')
a = ap.parse_args()

harness = r'''
#include "fastload.c"
#include <time.h>
int g_verbose, g_opt_fast_load=1; void* g_code_mod=(void*)1; static char root[600]; static int logs; static char lastlog[500];
void logf_(int l, const char* f, ...){ (void)l; va_list v; va_start(v,f); vsnprintf(lastlog,sizeof lastlog,f,v); va_end(v); logs++; printf("  log: %s",lastlog); }
void plat_diag_role(const char* s){ (void)s; } void plat_thread_low_priority(void){} static int cpus=12; static u64 ram=8ull<<30; int plat_ncpu(void){ return cpus; } u64 plat_mem_free(void){ return ram; }
typedef struct { PThreadFn f; void* a; } TA;
#ifdef _WIN32
void pm_init(PMutex* m){ InitializeSRWLock(&m->l); } void pm_lock(PMutex* m){ AcquireSRWLockExclusive(&m->l); } void pm_unlock(PMutex* m){ ReleaseSRWLockExclusive(&m->l); }
void pc_init(PCond* c){ InitializeConditionVariable(&c->c); } void pc_signal(PCond* c){ WakeConditionVariable(&c->c); } void pc_broadcast(PCond* c){ WakeAllConditionVariable(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ return !SleepConditionVariableSRW(&c->c,&m->l,(DWORD)(ns/1000000),0); }
static volatile LONG threads; static unsigned __stdcall ts(void* p){ TA t=*(TA*)p; free(p); t.f(t.a); InterlockedDecrement(&threads); return 0; }
int plat_thread(PThreadFn f, void* a, size_t s){ TA* t=malloc(sizeof *t); t->f=f; t->a=a; InterlockedIncrement(&threads); uintptr_t h=_beginthreadex(NULL,(unsigned)s,ts,t,0,NULL); CloseHandle((HANDLE)h); return 0; }
u64 plat_ns(void){ return GetTickCount64()*1000000ull; } void plat_sleep_ns(i64 n){ Sleep((DWORD)(n/1000000)); }
void* plat_dl_open(const char* p){ return LoadLibraryA(p); }
static void* sym(void* h, const char* n){ return (void*)GetProcAddress((HMODULE)h,n); }
#else
#include <dlfcn.h>
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); } void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); } void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
void pc_init(PCond* c){ pthread_cond_init(&c->c,NULL); } void pc_signal(PCond* c){ pthread_cond_signal(&c->c); } void pc_broadcast(PCond* c){ pthread_cond_broadcast(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ struct timespec t; clock_gettime(CLOCK_REALTIME,&t); t.tv_nsec+=ns%1000000000; t.tv_sec+=ns/1000000000+t.tv_nsec/1000000000; t.tv_nsec%=1000000000; return pthread_cond_timedwait(&c->c,&m->l,&t)!=0; }
static volatile int threads; static void* ts(void* p){ TA t=*(TA*)p; free(p); t.f(t.a); __sync_fetch_and_sub(&threads,1); return NULL; }
int plat_thread(PThreadFn f, void* a, size_t s){ (void)s; TA* t=malloc(sizeof *t); t->f=f; t->a=a; __sync_fetch_and_add(&threads,1); pthread_t h; pthread_create(&h,NULL,ts,t); pthread_detach(h); return 0; }
u64 plat_ns(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (u64)t.tv_sec*1000000000ull+t.tv_nsec; } void plat_sleep_ns(i64 n){ usleep(n/1000); }
void* plat_dl_open(const char* p){ return dlopen(p,RTLD_NOW); }
static void* sym(void* h, const char* n){ return dlsym(h,n); }
#endif
static int (*volatile cb)(const u8*,u64,u8*,u64);   /* the game patch's pointer */
void* plat_dl_sym(void* h, const char* n){ return h==(void*)1? !strcmp(n,"swr_gunzip_cb")? (void*)&cb : NULL : sym(h,n); }
/* the RomFS: files.txt has every path; a changed file comes from mod/, as a mod's would */
static char* names[4000]; static int nn;
const char* romfs_host(const char* p){ for(int i=0;i<nn;i++) if(!strcmp(names[i],p)){ static char slot[64][900]; static volatile int at; static PMutex m; static int mi; if(!mi){ mi=1; pm_init(&m); }
      pm_lock(&m); char* s=slot[at=(at+1)%64]; pm_unlock(&m); snprintf(s,900,"%s/mod/%s",root,p); FILE* f=fopen(s,"rb"); if(f){ fclose(f); return s; } snprintf(s,900,"%s/romfs/%s",root,p); return s; }
  return NULL; }
int romfs_list(const char* folder, int (*each)(void*,const char*,u64,u64), void* ctx){ size_t l=strlen(folder); char q[900];
  for(int i=0;i<nn;i++){ snprintf(q,sizeof q,"/%s",names[i]); if(!strncmp(q,folder,l) && each(ctx,q,0,1)) return 1; } return 0; }
static u8* slurp(const char* p, size_t* n){ FILE* f=fopen(p,"rb"); if(!f) return NULL; fseek(f,0,SEEK_END); *n=(size_t)ftell(f); rewind(f); u8* b=malloc(*n+1); *n=fread(b,1,*n,f); fclose(f); return b; }
static int fails; static void ok(int c, const char* w){ printf("%s %s\n",c?"ok  ":"FAIL",w); if(!c) fails++; }
/* the game asks for each texture of the area: how many came ready; every one that did must be right */
static int ask(const char* area, int* wrong){ char p[900], pre[80]; int got=0; snprintf(pre,sizeof pre,"textures/%s/",area);
  for(int i=0;i<nn;i++){ if(strncmp(names[i],pre,strlen(pre))) continue;
    size_t n,w; u8* f=slurp(romfs_host(names[i]),&n); if(!f || n<34){ free(f); continue; }
    snprintf(p,sizeof p,"%s/want/%s",root,names[i]); u8* want=slurp(p,&w); if(!want){ w=0; }
    u32 raw; memcpy(&raw,f+n-4,4); u8* d=malloc((size_t)raw+16); memset(d,0xCC,(size_t)raw+16);
    int r= cb? cb(f+8,n-8,d,raw) : 0;
    if(r){ got++; if(w!=raw || memcmp(d,want,raw)) ++*wrong; } else for(u32 k=0;k<raw;k++) if(d[k]!=0xCC){ ++*wrong; break; }
    for(int k=0;k<16;k++) if(d[raw+k]!=0xCC){ ++*wrong; break; }
    free(f); free(want); free(d); }
  return got; }
static void pkg(const char* n){ char p[900]; snprintf(p,sizeof p,"%s/romfs/packs/maps/%s",root,n);
#ifdef _WIN32
  for(char* c=p;*c;c++) if(*c=='/') *c='\\';   /* host paths come with either */
#endif
  fastload_package(p); }
static void idle(void){ for(int i=0;i<500 && threads;i++) plat_sleep_ns(10000000); }
int main(int c, char** v){ (void)c; snprintf(root,sizeof root,"%s",v[1]); char l[900]; snprintf(l,sizeof l,"%s/files.txt",root); FILE* f=fopen(l,"r");
  while(fgets(l,sizeof l,f)){ l[strcspn(l,"\r\n")]=0; names[nn++]=strdup(l); } fclose(f); int good=atoi(v[2]), wrong=0, g;
  fastload_init();
  pkg("s001_one/subareas/x.pkg"); pkg("s001_one/other.pkg"); ok(!g_load && !cb,"other packages start nothing");
  g_opt_fast_load=0; pkg("s001_one/s001_one.pkg"); ok(!g_load && !cb && !fastload_end(),"nothing with the option off"); g_opt_fast_load=1;
  pkg("s001_one/s001_one.pkg"); ok(g_load && cb,"an area's package starts the read-ahead");
  g=ask("s001_one",&wrong); ok(!wrong,"asked at once: every texture handed over is right"); printf("  %d of %d were ready or waited for\n",g,good);
  Load* same_one=g_load; pkg("s001_one/s001_one.pkg"); ok(g_load==same_one,"the same package read again doesn't start again");
  ok(fastload_end()==1 && !g_load,"the end of the load"); ok(fastload_end()==0,"ends once"); idle(); ok(!threads,"its threads have ended");
  pkg("s001_one/s001_one.pkg"); for(int i=0;i<500;i++){ pm_lock(&g_load->m); int d=g_load->built && g_load->next>=g_load->n; pm_unlock(&g_load->m); if(d) break; plat_sleep_ns(10000000); } plat_sleep_ns(300000000);
  wrong=0; g=ask("s001_one",&wrong); ok(g==good && !wrong,"after a while: every good texture is ready, the damaged and the missing one are the game's"); if(g!=good) printf("  %d of %d\n",g,good);
  ok(g_load->held==0,"nothing is held after that"); wrong=0; ok(ask("s001_one",&wrong)==0 && !wrong,"a second request goes to the game");
  g_opt_fast_load=0; ok(fastload_end()==1,"turned off during a load: it still ends"); g_opt_fast_load=1; idle();
  pkg("s001_one/s001_one.pkg"); pkg("s002_two/s002_two.pkg"); ok(g_load && !strcmp(g_load->area,"s002_two"),"a new area replaces the old one"); idle();
  wrong=0; ok(ask("s002_two",&wrong)>0 && !wrong,"and its textures are right"); fastload_end();
  for(int i=0;i<200;i++){ pkg("s001_one/s001_one.pkg"); if(i%3==0) plat_sleep_ns(1000000); if(i%2) ask("s002_two",&wrong); fastload_end(); } idle();
  ok(!threads && !g_load && !wrong,"200 loads ended early");
  cpus=2; pkg("s001_one/s001_one.pkg"); ok(!g_load,"nothing on a CPU with 2 threads"); ok(fastload_end()==1,"but the load's last wait is still the short one"); cpus=4; ram=200ull<<20; pkg("s001_one/s001_one.pkg"); ok(!g_load,"nothing with 200 MB of memory left");
  ram=600ull<<20; pkg("s001_one/s001_one.pkg"); ok(g_load && g_load->cap==150ull<<20,"a quarter of the free memory at most");
  pm_lock(&g_load->m); g_load->cap=3u<<20; pm_unlock(&g_load->m); plat_sleep_ns(300000000); int all=0; wrong=0;
  for(int i=0;i<4;i++){ all+=ask("s001_one",&wrong); plat_sleep_ns(100000000); }
  ok(!wrong && all>0,"little memory: what is handed over is right"); printf("  %d of %d\n",all,good); fastload_end(); idle(); ok(!threads,"and its threads end");
  printf("%s\n",fails? "FAILED" : "all passed"); return fails!=0; }
'''

def bctex(data):
    return b'MTXT\1\0\12\0' + gzip.compress(data, 6)


with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
    T = Path(t)
    rnd = random.Random(5)
    files = []

    def put(base, name, data, listed=True):
        p = T / base / name
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data)
        if listed:
            files.append(name)

    good = 0
    for area, count in (('s001_one', 240), ('s002_two', 30)):
        refs = [[], []]
        for i in range(count):
            name = 'textures/%s/set%d/tex_%03d-a.bctex' % (area, i % 7, i)
            data = struct.pack('<I', i) + area.encode() + rnd.randbytes(1000) * rnd.randrange(1, 400)
            packed = bctex(data)
            if i == 5:   # damaged: right header and trailer, wrong contents
                packed = packed[:300] + bytes([packed[300] ^ 0x55]) + packed[301:]
            put('romfs', name, packed)
            put('want', name, data, False)
            if i == 9:   # a mod's file
                data = b'mod' + data
                put('mod', name, bctex(data), False)
                put('want', name, data, False)
            good += area == 's001_one' and i != 5
            short = name[9:] if i % 2 else name
            refs[i % 3 == 0].append((short.upper().replace('.BCTEX', '.bctex') if i % 5 == 0 else short).encode())
        refs[0] += [refs[0][0], b'%s/set0/not_there.bctex' % area.encode(), b'.bctex', b'a.bctex']
        # names in the first package lie across the 4 MB read steps
        blob = b''.join(b'\0\x81' + r + b'\0' for r in refs[0])
        first = b'\xff' * ((4 << 20) - 57 - 32) + blob
        put('romfs', 'packs/maps/%s/%s.pkg' % (area, area), first)
        put('romfs', 'packs/maps/%s/subareas/sub_a.pkg' % area, b''.join(b'\3' + r + b'\0' for r in refs[1]))
    (T / 'files.txt').write_text('\n'.join(files) + '\n')
    src = T / 'harness.c'
    src.write_text(harness)
    exe = T / ('t.exe' if os.name == 'nt' else 't')
    cmd = [a.cc, '-O1', '-g', '-Wall', '-Wno-unused-function', '-I', str(ROOT / 'runtime'), str(src), '-o', str(exe)]
    if os.name != 'nt':
        cmd += ['-lpthread', '-ldl']
    subprocess.run(cmd, check=True)
    if a.zlib: shutil.copy2(a.zlib, T / 'zlib1.dll')   # next to the program, as in the game's folder
    sys.exit(subprocess.run([str(exe), str(T).replace('\\', '/'), str(good)]).returncode)
