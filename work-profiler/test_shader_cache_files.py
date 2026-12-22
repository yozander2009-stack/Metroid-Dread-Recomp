# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""shader_cache files (runtime/gpu_gl.c): names per translator version, old files, bad records, the writer at exit.

Extracts the production functions and runs them on synthetic files in a temporary folder:
an update from 0.7.0 (old names in place), records behind an old one, a torn tail, a good file, a new graphics driver.
Run: python work-profiler/test_shader_cache_files.py --cc /path/to/gcc
No game files or graphics context are needed.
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
source = (ROOT / 'runtime/gpu_gl.c').read_text(encoding='utf-8')


def cut(first, last):
    s = source.index(first)
    return source[s:source.index(last, s)]


translated = cut('#define TR_VERSION', 'static char* sh_post(')
tidy = cut('/* ---- old files in shader_cache.', 'static void pack_add(u64 key, Sh* vs, Sh* fs);')
pack = cut('static const char* pack_path(void)', 'typedef struct { GLuint p, a, b; u64 key; } WarmJob;')
warm = cut('static void warm_load(void){', 'static WJob* wlo[16]')
head = r'''
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define mkdir(p,m) _mkdir(p)
#endif
typedef uint64_t u64; typedef uint32_t u32; typedef uint8_t u8; typedef int32_t i32; typedef unsigned GLuint; typedef int GLint;
typedef struct { int unsupported; u32 mask[6]; } ShaderInfo;
typedef struct Sh { char* src; int stage; } Sh;
enum { ST_VS, ST_FS }; enum { SP_CACHE };
static char logged[65536];
#define LOG(...) snprintf(logged+strlen(logged),sizeof logged-strlen(logged),__VA_ARGS__)
static const char* path_cwd(int k){ (void)k; return ""; }
static u64 plat_ns(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (u64)t.tv_sec*1000000000ull+t.tv_nsec; }
static void plat_sleep_ns(u64 n){ usleep((unsigned)(n/1000)); }
static void plat_diag_role(const char* s){ (void)s; } static void plat_thread_low_priority(void){}
typedef struct { void (*f)(void*); void* a; } Th; static void* th_run(void* p){ Th t=*(Th*)p; free(p); t.f(t.a); return NULL; }
static int plat_thread(void (*f)(void*), void* arg, size_t st){ (void)st; pthread_t t; Th* h=malloc(sizeof *h); h->f=f; h->a=arg; return pthread_create(&t,NULL,th_run,h); }
typedef pthread_mutex_t PMutex; static void pm_init(PMutex* m){ pthread_mutex_init(m,NULL); } static void pm_lock(PMutex* m){ pthread_mutex_lock(m); } static void pm_unlock(PMutex* m){ pthread_mutex_unlock(m); }
typedef struct { DIR* h; char dir[512], name[512]; int is_dir; u64 size; } PDir;
static int plat_dir_open(PDir* d, const char* p){ snprintf(d->dir,sizeof d->dir,"%s",p); d->h=opendir(p); return d->h? 0 : 1; }
static int plat_dir_next(PDir* d){ struct dirent* e=readdir(d->h); if(!e) return 0; snprintf(d->name,sizeof d->name,"%s",e->d_name);
  char p[1100]; struct stat s; snprintf(p,sizeof p,"%s/%s",d->dir,d->name); if(stat(p,&s)) s.st_size=0; d->is_dir=S_ISDIR(s.st_mode); d->size=s.st_size; return 1; }
static void plat_dir_close(PDir* d){ closedir(d->h); }
static u64 fast_hash(const u8* p, u64 n, int m){ (void)m; u64 h=1469598103934665603ull; while(n--){ h^=*p++; h*=1099511628211ull; } return h; }
static int sh_cb_read(u32 i, u32 o, u32* v){ (void)i; *v=o; return 1; }
int g_glsl_version=440,g_glsl_es,g_vs_layer_ext=1,g_rs_binding=83;
#define GL_RENDERER 1
static const char* gpu="AMD Radeon RX 6700 XT (radeonsi, navi22, Mesa 26.1)"; static const u8* glGetString(int n){ (void)n; return (const u8*)gpu; }
static int g_pcache=1; static char g_pc_tag[64]="aaaaaaaa"; static void pcache_init(void){}
static volatile int g_worker; static int g_pb_shown; void (*g_backend_status)(const char*);
static void pb_screen(const char* t, float f){ (void)t; (void)f; }
static u32 warm_stage_count; static u64 warmed[64];
static void warm_stage_put(u64 k, GLuint p, GLint u){ (void)p; (void)u; warmed[warm_stage_count++]=k; }
static GLuint binary_load(const char* p, int sep){ (void)sep; FILE* f=fopen(p,"rb"); if(!f) return 0; fclose(f); return 7; }
static GLint glGetUniformLocation(GLuint p, const char* n){ (void)p; (void)n; return 0; }
static void aw_write(const char* path, const void* d, size_t n, int append); static void aw_drain(void);
'''
body = r'''
static int there(const char* n){ char p[300]; struct stat s; snprintf(p,sizeof p,"shader_cache/%s",n); return !stat(p,&s); }
static long size_of(const char* p){ struct stat s; return stat(p,&s)? -1 : (long)s.st_size; }
static void put(const char* n, const void* d, size_t l, const char* mode){ char p[300]; snprintf(p,sizeof p,"shader_cache/%s",n); FILE* f=fopen(p,mode); assert(f); fwrite(d,1,l,f); fclose(f); }
/* what a restart of the game forgets */
static void restart(void){ aw_drain(); memset(translated,0,sizeof translated); translated_count=0; free(pk_keys); pk_keys=NULL; pk_n=pk_cap=0; warm_stage_count=0; wq_n=0; logged[0]=0; }
static void add(int i){ char src[64]; snprintf(src,sizeof src,"void main(){ /* %d */ }",i); ShaderInfo si; memset(&si,0,sizeof si); si.mask[0]=i; trans_ndep=i%3; trans_overflow=0;
  for(u32 k=0;k<trans_ndep;k++) trans_dep[k]=(TransDep){k,k*4,k*4}; translated_save(1000+i,&si,src); Sh s={src,ST_FS}; pack_add_sh(5000+i,&s); }
static void expect(int n){ for(int i=0;i<n;i++){ Translated* t=translated_get(1000+i); char src[64]; snprintf(src,sizeof src,"void main(){ /* %d */ }",i); assert(t && !strcmp(t->src,src) && (int)t->si.mask[0]==i); assert(pk_has(5000+i)); } }
int main(void){
  mkdir("shader_cache",0755); char T[64], P[64]; snprintf(T,sizeof T,"translated_v%x.bin",TR_VERSION); snprintf(P,sizeof P,"shader_pack_v%x.bin",TR_VERSION);
  char tp[80], pp[80]; snprintf(tp,sizeof tp,"shader_cache/%s",T); snprintf(pp,sizeof pp,"shader_cache/%s",P);
  assert(!strcmp(translated_path(),tp) && !strcmp(pack_path(),pp));
  /* 1: the first start after an update: the old version's files go, other files stay */
  const char* oldf[]={"translated_v5175.bin","translated_v5174.bin","shader_pack_v3.bin","shader_pack_v4.bin","prebuilt_aaaaaaaa.txt","prebuilt_aaaaaaaa_5175.txt"};
  /* another driver or the PC's other card: nobody knows yet, so they stay until this card gets another driver (5) */
  const char* other[]={"bbbbbbbb_s0123456789abcdef.bin","bbbbbbbb_0123456789abcdef.bin","prebuilt_bbbbbbbb_ffff.txt"};
  const char* keepf[]={"aaaaaaaa_s0123456789abcdef.bin","aaaaaaaa_0123456789abcdef.bin","translated_vffff.bin","translated_v5175.bin.bak","my translated_v5175.bin","notes.txt","bbbbbbbb_s0123456789abcdeg.bin","shader_pack_v44.bin","bbbbbbbb_s0123456789abcdef.bin2"};
  u32 old[5]={0x544c4753,0x5175,sizeof(ShaderInfo),4,0};
  for(size_t i=0;i<sizeof oldf/sizeof *oldf;i++) put(oldf[i],old,sizeof old,"wb");
  for(size_t i=0;i<sizeof keepf/sizeof *keepf;i++) put(keepf[i],old,sizeof old,"wb");
  for(size_t i=0;i<3;i++) put(other[i],old,sizeof old,"wb");
  mkdir("shader_cache/shader_pack_v2.bin",0755);
  warm_load();
  for(size_t i=0;i<sizeof oldf/sizeof *oldf;i++) if(there(oldf[i])){ printf("left behind: %s\n",oldf[i]); return 1; }
  for(size_t i=0;i<sizeof keepf/sizeof *keepf;i++) if(!there(keepf[i])){ printf("wrongly removed: %s\n",keepf[i]); return 1; }
  for(size_t i=0;i<3;i++) assert(there(other[i]));
  assert(there("shader_pack_v2.bin") && there("gl_driver.txt") && translated_count==0);
  /* 2: a good file, written and drained as at exit */
  for(int i=0;i<40;i++) add(i);
  aw_drain(); long tgood=size_of(tp), pgood=size_of(pp); assert(tgood>0 && pgood>0);
  restart(); warm_load(); assert(translated_count==40); expect(40); assert(size_of(tp)==tgood && size_of(pp)==pgood && !strstr(logged,"bad record"));
  /* 3: a torn last record is cut and what is added behind it is read again */
  FILE* f=fopen(tp,"rb"); u8 part[50]; assert(fread(part,1,50,f)==50); fclose(f); put(T,part,50,"ab");
  f=fopen(pp,"rb"); assert(fread(part,1,30,f)==30); fclose(f); put(P,part,30,"ab");
  restart(); warm_load(); assert(translated_count==40 && size_of(tp)==tgood && size_of(pp)==pgood && strstr(logged,"cut there"));
  add(40); restart(); warm_load(); assert(translated_count==41); expect(41); assert(!strstr(logged,"bad record"));
  /* 4: an old version's record first (what 0x5176/0x5177 builds left under the old name): emptied, then good again */
  put(T,old,sizeof old,"wb"); put(T,"abcdefghijklmnop",16,"ab"); restart(); warm_load(); assert(translated_count==0 && size_of(tp)==0);
  add(0); restart(); warm_load(); assert(translated_count==1);
  /* 5: Mesa update (same GPU, another tag): the old driver's binaries go. Then the PC's other GPU: both stay */
  strcpy(g_pc_tag,"cccccccc"); gpu="AMD Radeon RX 6700 XT (radeonsi, navi22, Mesa 26.2)"; put("cccccccc_s0123456789abcdef.bin",old,8,"wb"); put("prebuilt_aaaaaaaa_5177.txt",old,8,"wb");
  restart(); warm_load(); assert(!there("aaaaaaaa_s0123456789abcdef.bin") && !there("aaaaaaaa_0123456789abcdef.bin") && !there("prebuilt_aaaaaaaa_5177.txt") && there("cccccccc_s0123456789abcdef.bin"));
  for(size_t i=0;i<3;i++) assert(!there(other[i]));
  strcpy(g_pc_tag,"dddddddd"); gpu="Intel(R) Iris(R) Xe Graphics"; restart(); warm_load(); put("dddddddd_s0123456789abcdef.bin",old,8,"wb"); assert(there("cccccccc_s0123456789abcdef.bin"));
  strcpy(g_pc_tag,"cccccccc"); gpu="AMD Radeon RX 6700 XT (radeonsi, navi22, Mesa 26.2)"; restart(); warm_load(); assert(there("cccccccc_s0123456789abcdef.bin") && there("dddddddd_s0123456789abcdef.bin"));
  puts("shader cache files: PASS"); return 0; }
'''
with tempfile.TemporaryDirectory() as t:
    c = Path(t) / 't.c'
    exe = Path(t) / 't.exe'
    c.write_text(head + translated + tidy + pack + '\ntypedef struct WJob { int x; } WJob;\n' + warm + body, encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-g', '-w', '-o', str(exe), str(c), '-lpthread'], check=True)
    r = subprocess.run([str(exe)], cwd=t, capture_output=True, text=True)
    print((r.stdout + r.stderr).strip())
    raise SystemExit(r.returncode)
