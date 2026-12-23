# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Saves (svc_fs.c IFile/IFileSystem, save_guard.inc): the production code in a small C harness on made-up save files,
driven with the same calls as the game's save routine (create, open, write with flush, set size, close, commit).
The process is ended at every single file operation of a save, and of the start after it: the next start must find either
all files of the old save or all of the new one. Also a full disk at every operation, files that shrink and grow, a save that
is never committed, damage after the commit (power cut), a folder where no log can be kept, and the automatic backups.
And saves that somebody else changed after an interruption (an older version of the game, a copy by hand, a sync tool), logs that
can't be read or are damaged, a save the game gives up in the middle of a session (undone before the game opens a file again: on
Windows also with files that can be replaced while they are open, as on Linux), and a write that takes seconds.
No game files; only a temporary folder is written, never real saves or the launcher's backup folder.
Run: python -B work-profiler/test_save_safety.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
WIN = os.name == 'nt'
fs = (ROOT / 'runtime/svc_fs.c').read_text(encoding='latin-1')
plat = (ROOT / 'runtime/plat.c').read_text(encoding='latin-1')


def part(s, b, e, start=0):
    i = s.index(b, start)
    return s[i:s.index(e, i)] + '\n'


posix = plat.index('int plat_mkdir(const char* p){ return mkdir(')
dirs = (part(plat, 'int plat_mkdir(const char* p){ return CreateDirectoryA', 'int plat_pread(') if WIN
        else part(plat, 'int plat_mkdir(const char* p){ return mkdir(', 'int plat_pread(', posix))

harness = r'''
#include "rt.h"
#include <ctype.h>
#include <errno.h>
#ifndef _WIN32
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <time.h>
#else
#include <io.h>
#endif
static u8 mem[8<<20]; u8* g_mem=mem;
char g_datadir[1024]; int g_verbose=1; static char saves[1024];
static char logs_[1024]; const char* path_dir(int k){ return k==SP_LOGS? logs_ : saves; }
char g_exedir[1024]; char* path_in(char* o, size_t n, int k, const char* l, const char* f, ...){ (void)k; (void)l; snprintf(o,n,"%s%s",logs_,f); return o; }
static int speed=1;   /* the clock of the backups runs so many times faster */
void logf_(int l, const char* f, ...){ (void)l; va_list v; va_start(v,f); vprintf(f,v); va_end(v); fflush(stdout); }
#ifdef _WIN32
void pm_init(PMutex* m){ InitializeSRWLock(&m->l); } void pm_lock(PMutex* m){ AcquireSRWLockExclusive(&m->l); } void pm_unlock(PMutex* m){ ReleaseSRWLockExclusive(&m->l); }
void pc_init(PCond* c){ InitializeConditionVariable(&c->c); } void pc_signal(PCond* c){ WakeConditionVariable(&c->c); } void pc_broadcast(PCond* c){ WakeAllConditionVariable(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ return !SleepConditionVariableSRW(&c->c,&m->l,ns<0? INFINITE : (DWORD)(ns/1000000/speed),0); }
void plat_sleep_ns(i64 ns){ Sleep((DWORD)(ns/1000000)); }
static DWORD WINAPI th(void* f){ ((PThreadFn)f)(NULL); return 0; }
static void start(PThreadFn f){ CloseHandle(CreateThread(NULL,0,th,(void*)f,0,NULL)); }
static void die(int c){ TerminateProcess(GetCurrentProcess(),c); }
#else
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); } void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); } void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
void pc_init(PCond* c){ pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a,CLOCK_MONOTONIC); pthread_cond_init(&c->c,&a); } void pc_signal(PCond* c){ pthread_cond_signal(&c->c); } void pc_broadcast(PCond* c){ pthread_cond_broadcast(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ if(ns<0) return pthread_cond_wait(&c->c,&m->l); ns/=speed; struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); t.tv_nsec+=ns%1000000000; t.tv_sec+=ns/1000000000+t.tv_nsec/1000000000; t.tv_nsec%=1000000000; return pthread_cond_timedwait(&c->c,&m->l,&t)==ETIMEDOUT; }
void plat_sleep_ns(i64 ns){ usleep(ns/1000); }
static void* th(void* f){ ((PThreadFn)f)(NULL); return NULL; }
static void start(PThreadFn f){ pthread_t t; pthread_create(&t,NULL,th,(void*)f); pthread_detach(t); }
static void die(int c){ _exit(c); }
#endif
static int helper; int plat_thread(PThreadFn f, void* a, size_t s){ (void)a; (void)s; if(helper) start(f); return 0; }
u64 plat_ns(void){
#ifdef _WIN32
  LARGE_INTEGER c,f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (u64)((double)c.QuadPart/f.QuadPart*1e9*speed);
#else
  struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return ((u64)t.tv_sec*1000000000ull+t.tv_nsec)*speed;
#endif
}
SvcObj* svcobj_new(const char* n, int (*d)(SvcObj*,IpcCtx*), size_t z){ SvcObj* o=calloc(1,sizeof *o); o->name=n; o->dispatch=d; o->data=calloc(1,z+1); return o; }
int stub_ok(SvcObj* o, IpcCtx* c){ (void)o; (void)c; return 0; }
static SvcObj* made; void out_obj(IpcCtx* c, SvcObj* o){ (void)c; made=o; }
static u64 bn; int buf_in(IpcCtx* c, int i, u64* a, u64* s){ (void)c; (void)i; *a=1<<20; *s=bn; return 1; }
int buf_out(IpcCtx* c, int i, u64* a, u64* s){ return buf_in(c,i,a,s); }
int buf_xs(IpcCtx* c, int i, u64* a, u64* s){ (void)c; *a=(u64)(i+1)*4096; *s=0x301; return 1; }
''' + dirs + r'''
/* every operation on a file that can leave something behind is counted: the process ends in the die_at-th (a write halfway
   through its data), or fails with a full disk from the full_at-th on (full_n of them) */
static int ops, die_at, full_at, full_n; static int armed;
static int op(void){ if(!armed) return 0; ops++; if(ops==die_at) return 1; return full_at && ops>=full_at && ops<full_at+full_n? 2 : 0; }
/* unread: files with this in their name are held by another program (unreadn: only for that many reads); norw: the n-th file opened for a change is; bkslow: ms for each file of a backup */
static const char* unread; static int unreadn=-1, norw, bkslow, lockren, busy;   /* lockren: the first n replaces fail; busy: common.bmssv can't be opened the first n times */
#ifdef _WIN32   /* POSIX=1: an open file can be replaced, and whoever has it open goes on with the old one */
#include <fcntl.h>
static int posix;
static FILE* p_fopen(const char* p, const char* m){ if(!posix) return fopen(p,m); int ro= m[0]=='r' && !strchr(m,'+');
  HANDLE h=CreateFileA(p,ro? GENERIC_READ : GENERIC_READ|GENERIC_WRITE,7,NULL,m[0]=='w'? CREATE_ALWAYS : OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
  if(h==INVALID_HANDLE_VALUE){ DWORD e=GetLastError(); errno= e==2 || e==3? ENOENT : EACCES; return NULL; }
  return _fdopen(_open_osfhandle((intptr_t)h,_O_BINARY|(ro? _O_RDONLY : _O_RDWR)),m); }
static int p_replace(const char* f, const char* t){ if(!posix) return MoveFileExA(f,t,MOVEFILE_REPLACE_EXISTING)!=0;
  struct { DWORD flags; HANDLE root; DWORD len; WCHAR name[1200]; } r={3}; WCHAR w[1200]; MultiByteToWideChar(CP_ACP,0,t,-1,w,1200); r.len=GetFullPathNameW(w,1200,r.name,NULL)*2;
  HANDLE h=CreateFileA(f,DELETE|SYNCHRONIZE,7,NULL,OPEN_EXISTING,0,NULL); if(h==INVALID_HANDLE_VALUE) return 0;
  int ok=SetFileInformationByHandle(h,(FILE_INFO_BY_HANDLE_CLASS)22,&r,sizeof r)!=0; CloseHandle(h); return ok; }   /* FileRenameInfoEx */
#else
#define p_fopen fopen
#define p_replace(f,t) (rename(f,t)==0)
#endif
static FILE* t_fopen(const char* p, const char* m){ if((unread && strstr(p,unread) && (unreadn<0 || (!strcmp(m,"rb") && unreadn && unreadn--))) || (armed && norw && !strcmp(m,"rb+") && !--norw) || (busy && strstr(p,"common.bmssv") && busy--)){ errno=EACCES; return NULL; }
  if(bkslow && m[0]=='w' && strstr(p,"part-")) plat_sleep_ns(bkslow*1000000ll);
  int r=strchr(m,'w')||strchr(m,'+')? op() : 0; if(r==1){ if(m[0]=='w') fclose(p_fopen(p,m)); die(99); } if(r==2 && m[0]=='w'){ errno=ENOSPC; return NULL; } return p_fopen(p,m); }
static int slow; static void* gbuf(void);   /* slow: the game's n-th write stops halfway for 4.5 s, then the process ends */
static size_t t_fwrite(const void* d, size_t z, size_t n, FILE* f){ if(!n) return 0; int r=op(); if(slow && d==gbuf() && !--slow){ fwrite(d,z,n/2,f); fflush(f); plat_sleep_ns(4500000000ll); die(99); } if(r){ size_t k=fwrite(d,z,n/2,f); fflush(f); if(r==1) die(99); errno=ENOSPC; return k; } return fwrite(d,z,n,f); }
static int t_remove(const char* p){ if(op()==1) die(99); return remove(p); }
static int t_resize(int fd, i64 n){ int r=op(); if(r==1) die(99);
#ifdef _WIN32
  return r? ENOSPC : _chsize_s(fd,n);
#else
  if(r){ errno=ENOSPC; return -1; } return ftruncate(fd,n);
#endif
}
int file_replace(const char* f, const char* t){ int r=op(); if(r==1) die(99); if(r || (lockren && lockren--)) return 0; return p_replace(f,t); }
static int trace;   /* names each file that is flushed to the disk */
#ifdef _WIN32
static HANDLE t_create(const char* p, DWORD a, DWORD s, void* q, DWORD c, DWORD f, HANDLE t){ if(trace) printf("sync %s\n",p); return CreateFileA(p,a,s,q,c,f,t); }
#undef CreateFileA
#define CreateFileA t_create
#else
static int t_open(const char* p, int m){ if(trace) printf("sync %s\n",p); return open(p,m); }
#define open t_open
#endif
#define fopen t_fopen
#define fwrite t_fwrite
#define remove t_remove
#ifdef _WIN32
#undef _chsize_s
#define _chsize_s t_resize
#else
#define ftruncate t_resize
#endif
#define FS_NOTFOUND RC(2,1)
#define FS_EXISTS   RC(2,2)
''' + part(fs, '/* ============================================================ PC folders as IFileSystem */', 'static int savereader(') + r'''
#undef fopen
#undef fwrite
#undef remove
static void* gbuf(void){ return GP(1<<20); }
static long now_ms(void){
#ifdef _WIN32
  return (long)GetTickCount();
#else
  struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return t.tv_sec*1000l+t.tv_nsec/1000000;
#endif
}
static SvcObj* mount;
static int call(SvcObj* o, u32 cmd, const char* p, const char* p2, const u64* in, int n){ IpcCtx c; memset(&c,0,sizeof c); c.cmd=cmd; c.raw=(const u8*)in; c.raw_size=n*8;
  if(p) strcpy((char*)GP(4096),p); if(p2) strcpy((char*)GP(8192),p2); return o->dispatch(o,&c); }
/* the game's save routine (0x7108033EC8): any result but 0 and "exists already" ends it */
static int save_file(const char* p, int gen, u64 size, int commit){
  u64 z[3]={0,size,0}; int r=call(mount,0,p,NULL,z,2); if(r && r!=FS_EXISTS) return r;
  u64 m=6; r=call(mount,8,p,NULL,&m,1); if(r) return r; SvcObj* f=made;
  memset(GP(1<<20),'a'+gen,size); bn=size; u64 w[3]={1,0,size}; r=call(f,1,NULL,NULL,w,3); if(!r) r=call(f,3,NULL,NULL,&size,1);
  f->destroy(f); if(r) return r;
  return commit? call(mount,10,NULL,NULL,z,0) : 0; }
static const char* prof="/profile0";
static int save(int gen, int commit){   /* sizes differ, so files grow and shrink */
  static const char* N[3]={"pkprfl","common","samus"}; u64 z=0; char f[64];
  call(mount,2,prof,NULL,&z,1);
  for(int i=0;i<3;i++){ sprintf(f,"%s/%s.bmssv",prof,N[i]); int r=save_file(f,gen,(u64)(((gen+i)%2)? 9000 : 3000)+i*100,0); if(r) return r; }
  return commit? call(mount,10,NULL,NULL,&z,0) : 0; }
/* the game loads a slot: the generation of its files, 0 = none, -1 = of different saves */
static int load(void){ static const char* N[3]={"pkprfl","common","samus"}; int g=0; for(int i=0;i<3;i++){ char f[64]; sprintf(f,"%s/%s.bmssv",prof,N[i]); u64 m=1, z[3]={0,0,100}; int k=0;
  if(!call(mount,8,f,NULL,&m,1)){ SvcObj* o=made; bn=100; call(o,0,NULL,NULL,z,3); o->destroy(o); k=*(u8*)gbuf()-'a'; } if(i && k!=g) return -1; g=k; } return g; }
static int num(const char* e){ const char* v=getenv(e); return v? atoi(v) : 0; }
int main(int argc, char** argv){   /* folder, then: s<gen> save and commit, u<gen> save without a commit, w<ms> wait, h the helper's work, d delete, D delete a slot that is not there, r rename, l load (prints the generation);
   p<gen> save slot 1, x<gen> save userdata, e the game ends (save_backup_finish), B prints the backup status, F<n> the n-th operation from here fails with a full disk, N<n> the n-th opening for a change fails, T time since the start */
  snprintf(saves,sizeof saves,"%s/",argv[1]); char root[1100]; snprintf(root,sizeof root,"%suser",saves);
  die_at=num("DIE"); full_at=num("FULL"); full_n=num("FULLN"); helper=num("HELPER"); int at=num("AT"), rc=0;
  unread=getenv("UNREAD"); if(getenv("UNREADN")) unreadn=num("UNREADN"); bkslow=num("BKSLOW"); slow=num("SLOW"); trace=num("TRACE"); lockren=num("LOCKREN"); busy=num("BUSY");
#ifdef _WIN32
  posix=num("POSIX");
#endif
  long t0=now_ms(); snprintf(logs_,sizeof logs_,"%s/../",argv[1]); if(getenv("LOGS")) snprintf(logs_,sizeof logs_,"%s/",getenv("LOGS"));
  if(getenv("SPEED")) speed=num("SPEED"); if(getenv("KEEP")) g_opt_savebackup_keep=num("KEEP"); if(getenv("MINUTES")) g_opt_savebackup_minutes=num("MINUTES"); if(getenv("OFF")) g_opt_savebackup=0;
  sg_init(); if(!at) armed=1;
  mount=hostfs_new(root); { FsData* d=mount->data; d->sg=sg_open(d->root); } if(!helper) g_bk=0;
  for(int i=2;i<argc;i++){ armed= at==i-1 || (armed && !at); int v=atoi(argv[i]+1), r=0; u64 z=0; SaveGuard* g=((FsData*)mount->data)->sg;
    switch(argv[i][0]){ case 'p': prof="/profile1"; r=save(v,1); prof="/profile0"; break; case 'x': r=save_file("/userdata.bmssv",v,500,1); break;
      case 'F': full_at=ops+v; full_n=1; break; case 'N': norw=v; break; case 'e': save_backup_finish(); break; case 'B': { const char* l; const char* x=save_backup_status(&l); printf("status=%s|%s\n",x? x : "",l); break; } case 'T': printf("ms=%ld\n",now_ms()-t0); break; case 's': r=save(v,1); break; case 'u': r=save(v,0); break; case 'h': sg_work(g); break; case 'd': r=call(mount,4,"/profile0",NULL,&z,1); break;
      case 'r': r=call(mount,6,"/profile0","/profile1",&z,1); break; case 'l': printf("load=%d\n",load()); break;
      case 'D': r=call(mount,4,"/profile2",NULL,&z,1); break; case 'c': r=call(mount,10,NULL,NULL,&z,0); break; case 'w': plat_sleep_ns(v*1000000ll); break; }
    printf("%s=%d\n",argv[i],r); if(r) rc=r; }
  armed=0; printf("ops=%d\n",ops); fflush(stdout); die(rc? 7 : 0); return 0; }
'''
fails = 0
cases = 0


def expect(what, ok, more=''):
    global fails, cases
    cases += 1
    if not ok:
        fails += 1
        print('FAIL', what, more)


def files(d):
    d = Path(d)
    return {p.relative_to(d).as_posix(): p.read_bytes() for p in d.rglob('*') if p.is_file()} if d.is_dir() else {}


def gen(saves, prof='profile0'):
    """The generation of the save in this folder: a number, '-' for none, None for a mix or a damaged file."""
    f = {k: v for k, v in files(saves / 'user').items()}
    if not f: return '-'
    if set(f) != {'%s/%s.bmssv' % (prof, n) for n in ('pkprfl', 'common', 'samus')}: return None
    g = {v[:1] for v in f.values()}
    if len(g) != 1: return None
    n = g.pop()[0] - 97
    for i, k in enumerate(('pkprfl', 'common', 'samus')):
        if f['%s/%s.bmssv' % (prof, k)] != bytes([97 + n]) * ((9000 if (n + i) % 2 else 3000) + i * 100): return None
    return n


def aside(saves): return sorted(saves.glob('user.interrupted-*'))      # the files from before a save, in doubt: offered in the launcher
def undone(saves): return sorted(saves.glob('user.unfinished-*'))      # what a save that was undone left: never offered


def restored(saves):
    """The generation of the slot after each folder the launcher offers was put over the saves, as merge_interrupted (fe_saves.inc) does."""
    v = []
    for x in aside(saves):
        y = saves / 'look'; shutil.copytree(saves / 'user/profile0', y / 'user/profile0'); shutil.copytree(x / 'profile0', y / 'user/profile0', dirs_exist_ok=True); v.append(gen(y)); shutil.rmtree(y)
    return v


def logs(saves): return sorted((saves / 'user.undo').glob('*')) if (saves / 'user.undo').is_dir() else []


with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    (td / 't.c').write_text(harness, encoding='latin-1', newline='\n')
    exe = td / ('t.exe' if WIN else 't')
    env0 = dict(os.environ, SWR_SAVE_BACKUPS='0', LOGS=str(td))
    cc = shutil.which(a.cc) or a.cc
    env0['PATH'] = os.path.dirname(cc) + os.pathsep + env0['PATH']
    subprocess.check_call([cc, '-O1', '-w', '-D_GNU_SOURCE', '-I' + str(ROOT / 'runtime'), str(td / 't.c'), '-o', str(exe)] + ([] if WIN else ['-lpthread']), env=env0)

    def run(d, *cmd, **env):
        r = subprocess.run([str(exe), str(d)] + list(cmd), env=dict(env0, **{k: str(v) for k, v in env.items()}), capture_output=True, text=True, timeout=60)
        r.ops = int(r.stdout.rsplit('ops=', 1)[1]) if 'ops=' in r.stdout else -1
        return r

    base = td / 'base'
    r = run(base, 's1', 'h')
    expect('first save', r.returncode == 0 and gen(base) == 1 and not logs(base), (r.returncode, r.stdout, r.stderr))
    n = [0]

    def fresh(src=base):
        n[0] += 1
        d = td / ('c%d' % n[0])
        if src: shutil.copytree(src, d)
        else: d.mkdir()
        return d

    # normal save, shrink and grow (sizes are checked by gen), several in a row
    d = fresh(); r = run(d, 's2', 's3', 's2', 'h')
    expect('three saves in one session', r.returncode == 0 and gen(d) == 2 and not logs(d) and not aside(d) and not undone(d), r.stdout)
    d = fresh(); run(d, 's2'); expect('committed, the helper never ran', gen(d) == 2 and logs(d)); run(d, 'h')
    expect('... next start keeps it', gen(d) == 2 and not logs(d) and not aside(d))
    # the process ends at each operation: of a save over an old one, of the first save, of a delete, of a second save in the session
    for what, src, cmd, at, ok in (('save', base, ['s2'], 1, (1, 2)), ('first save', None, ['s1'], 1, ('-', 1)), ('delete', base, ['d', 'c'], 0, (1, '-')),
                                   ('second save', base, ['s2', 's3'], 2, (2, 3)), ('second save after the helper', base, ['s2', 'h', 's3', 'h'], 0, (1, 2, 3)), ('rename', base, ['r', 'c'], 0, (1,))):
        total = run(fresh(src), *cmd, AT=at).ops
        seen = set()
        for k in range(1, total + 1):
            d = fresh(src); r = run(d, *cmd, AT=at, DIE=k)
            expect('%s: ended at %d' % (what, k), r.returncode == 99, r.returncode)
            before = files(d / 'user'); had = files(d); r2 = run(d, 'h'); g = gen(d)
            if what == 'rename' and g is None: g = gen(d, 'profile1')
            seen.add(g)
            expect('%s ended at step %d of %d: old or new save' % (what, k, total), g in ok, '%s %s' % (g, r.stdout + r2.stdout))
            now = set(files(d).values())
            expect('%s step %d: nothing the player had is lost' % (what, k), all(v in now for v in before.values()), '')
            expect('%s step %d: undone once, and no part of a save is offered' % (what, k), not logs(d) and len(undone(d)) <= 1 and (what == 'rename' or not aside(d)))
            f = files(d); run(d, 'h'); expect('%s step %d: the next start changes nothing' % (what, k), files(d) == f)
            shutil.rmtree(d)
        print('%s: ended at each of %d operations, outcomes %s' % (what, total, sorted(map(str, seen))))
    # the start that puts the old save back is ended at each operation too
    d0 = fresh(); run(d0, 's2', AT=1, DIE=run(fresh(), 's2', AT=1).ops - 5); r = run(fresh(d0), 'h'); total = r.ops
    expect('an interrupted save to undo', gen(d0) != 1 and total > 3, total)
    for k in range(1, total + 1):
        d = fresh(d0); had = set(files(d / 'user').values()); r = run(d, 'h', DIE=k); run(d, 'h')
        expect('putting back, ended at step %d of %d' % (k, total), gen(d) == 1 and had <= set(files(d).values()), gen(d)); shutil.rmtree(d)
    print('putting the old save back: ended at each of %d operations' % total)
    # a full disk: from each operation on, or for one operation
    for many in (1, 99999):
        total = run(fresh(), 's2', AT=1).ops
        told = 0
        for k in range(1, total + 1):
            d = fresh(); r = run(d, 's2', AT=1, FULL=k, FULLN=many); good = r.returncode == 0; told += not good; run(d, 'h'); g = gen(d)
            expect('disk full at %d (%d): the game is told, or the save is there' % (k, many), g == 2 if good else g == 1, '%s %s' % (g, r.stdout)); shutil.rmtree(d)
        expect('a full disk is reported', told > 3, told)
        print('disk full at each of %d operations (%s): %d times reported to the game, the rest was saved' % (total, 'once' if many == 1 else 'from then on', told))
    r = run(fresh(), 's2', AT=1, FULL=1, FULLN=99999); expect('result code: not enough space', 's2=%d' % (2 | 30 << 9) in r.stdout, r.stdout)
    d = fresh(); r = run(d, 's2', 's3', 'h', AT=1, FULL=6, FULLN=1); expect('a good save after a failed one', 's3=0' in r.stdout and gen(d) == 3, r.stdout)
    # no commit: a session that goes on for a few seconds keeps its files, one that ends at once goes back to the last save
    d = fresh(); run(d, 'u2'); run(d, 'h'); a1 = undone(d)
    expect('no commit, ended at once: the last save is back, the new files are kept', gen(d) == 1 and len(a1) == 1 and len(files(a1[0])) == 3 and not aside(d))
    d = fresh(); run(d, 'u2', 'w4500', HELPER=1); g = gen(d); run(d, 'h'); expect('no commit, the game ran on: the new files stay', g == 2 and gen(d) == 2 and not aside(d), g)
    d = fresh(); run(d, 'u2', 'w1000', 'c', 'w300', HELPER=1); expect('commit a second later', gen(d) == 2 and not logs(d))
    # power cut after the commit: a file is damaged, or empty
    for data in (b'', b'x' * 3100):
        d = fresh(); run(d, 's2'); p = d / 'user/profile0/common.bmssv'; p.write_bytes(data); run(d, 'h')
        expect('damaged after the commit: the save before it is back', gen(d) == 1 and len(undone(d)) == 1 and not aside(d))
    d = fresh(); run(d, 's2', 's3'); (d / 'user/profile0/common.bmssv').write_bytes(b''); run(d, 'h'); expect('the same with two saves waiting', gen(d) == 2, gen(d))
    # saves replaced by hand between two sessions are left alone
    d = fresh(); run(d, 's2', 'h'); shutil.copytree(base / 'user', d / 'user', dirs_exist_ok=True); run(d, 'h'); expect('saves replaced by hand stay', gen(d) == 1 and not aside(d))
    # no log possible: saving still works
    d = fresh(); shutil.rmtree(d / 'user.undo'); (d / 'user.undo').write_text('x'); r = run(d, 's2', 'h'); expect('no undo folder: still saves', r.returncode == 0 and gen(d) == 2, r.stdout)
    # an interrupted save that can't be put back now, and a newer one that is complete: the newer one stays
    d = fresh(d0); r = run(d, 's3', LOCKREN=63); g = gen(d)
    if r.returncode == 0 and "can't be put back" in r.stdout: run(d, 'h'); expect('a newer save is never undone by an old log', g == 3 and gen(d) == 3 and len(aside(d)) == 1 and len(undone(d)) <= 1, r.stdout)
    else: expect('put back impossible', False, r.stdout)

    # ---- saves that somebody else changed while a log was left
    def write(d, g):   # a whole save by another program
        for i, x in enumerate(('pkprfl', 'common', 'samus')): (d / 'user/profile0' / (x + '.bmssv')).write_bytes(bytes([97 + g]) * ((9000 if (g + i) % 2 else 3000) + i * 100))
    def stamp(d, t):
        for p in (d / 'user').rglob('*.bmssv'): os.utime(p, (t, t))
    def shift(d, f, logs_only=False):   # every time in the save folder, also those in the logs, through f
        for p in list((d / 'user.undo').glob('*.log')) + ([] if logs_only else list((d / 'user').rglob('*.bmssv'))):
            t = f(p.stat().st_mtime); b = bytearray(p.read_bytes()); i = 0
            while p.suffix == '.log' and i + 48 <= len(b) and b[i:i + 4] == b'SSG2':
                kind, size, hsh, was, at, rl = struct.unpack_from('<IQQqqI', b, i + 4)
                struct.pack_into('<qq', b, i + 24, int(f(was)) if was else 0, int(f(at))); i += 48 + rl + (size if kind == 1 else 0)
            if p.suffix == '.log': p.write_bytes(b)
            os.utime(p, (t, t))
    def kept(d, g):   # a whole save of this generation is in one of the folders next to the saves
        for x in aside(d):
            y = d / 'look'; shutil.copytree(x, y / 'user'); r = gen(y); shutil.rmtree(y)
            if r == g: return True
        return False
    hour = 3600; total = run(fresh(), 's2', AT=1).ops
    for k in range(1, total + 1):
        d = fresh(); run(d, 's2', AT=1, DIE=k); logged = [x for x in logs(d) if x.stat().st_size > 9000]; write(d, 7); stamp(d, time.time() + hour); r = run(d, 'h')
        expect('killed at step %d, then an older version saved: its save stays' % k, gen(d) == 7 and not logs(d) and (not logged or aside(d) or undone(d)) and set(restored(d)) <= {1}, '%s %s %s' % (gen(d), restored(d), r.stdout))
        f = files(d); run(d, 'h'); expect('... and the next start changes nothing', files(d) == f)
    d = fresh(); run(d, 's2'); write(d, 7); stamp(d, time.time() + hour); run(d, 'h')
    expect('the helper never finished, then an older version saved: its save stays, the save before is kept', gen(d) == 7 and kept(d, 1) and not logs(d), gen(d))
    d = fresh(); run(d, 's2'); write(d, 0); stamp(d, 1.7e9); run(d, 'h'); expect('a backup copied over the saves by hand, with its old times, stays', gen(d) == 0 and kept(d, 1), gen(d))
    d = fresh(); shift(d, lambda t: t - 9 * hour); run(d, 's2'); write(d, 5); stamp(d, time.time() - hour); run(d, 'h')
    expect('a sync tool brought a save from between the two: it stays', gen(d) == 5 and kept(d, 1), gen(d))
    d = fresh(); run(d, 's2'); shift(d, lambda t: t + 5e8); write(d, 7); stamp(d, time.time() + hour); run(d, 'h'); expect('the PC clock was years ahead during the save, then an older version saved: its save stays', gen(d) == 7, gen(d))
    d = fresh(d0); shift(d, lambda t: t - 7 * 24 * hour, True); stamp(d, time.time()); had = files(d / 'user'); run(d, 'h')
    expect('the folder was copied without its times: the files stay, the save before is kept', files(d / 'user') == had and aside(d), aside(d))
    # ... and the ones nobody changed are still undone: a week later, on a file system with steps of 2 s, with the clock years ahead
    for what, f in (('a week later', lambda t: t - 7 * 24 * hour), ('times in steps of 2 s', lambda t: -(-t // 2) * 2), ('steps of 2 s, rounded down', lambda t: t // 2 * 2), ('the clock was wrong', lambda t: t + 5e8)):
        d = fresh(d0); shift(d, f); d1 = fresh(d); run(d, 'h'); expect('undone, ' + what, gen(d) == 1 and not logs(d), gen(d))
        d = fresh(); run(d, 's2'); (d / 'user/profile0/common.bmssv').write_bytes(b''); shift(d, f); run(d, 'h'); expect('power cut, ' + what, gen(d) == 1, gen(d))
        for k in range(1, run(fresh(d1), 'h').ops + 1) if what == 'a week later' else ():
            d = fresh(d1); run(d, 'h', DIE=k); run(d, 'h'); expect('undoing a week later, ended at step %d' % k, gen(d) == 1 and not logs(d), gen(d))
    # a write that took long (a disk that wakes up, a slow server) is still this save's; a start later somebody else can have saved
    for sec, g in ((20, 1), (45, None)):
        d = fresh(); run(d, 's2', AT=1, DIE=total - 5); p = max((d / 'user/profile0').glob('*'), key=lambda p: p.stat().st_mtime_ns); t = time.time() + sec; os.utime(p, (t, t)); had = files(d / 'user'); run(d, 'h')
        expect('the last write ended %d s after its record' % sec, gen(d) == 1 and not aside(d) if g else files(d / 'user') == had and aside(d), gen(d))
    # ---- a slot and the settings are committed one after the other: the newer log says nothing about the slot
    def slot(d, g, x):   # slot 0 is this generation, userdata.bmssv that one
        f = files(d / 'user'); y = td / 'slot'; shutil.rmtree(y, ignore_errors=True); shutil.copytree(d / 'user/profile0', y / 'user/profile0'); return gen(y) == g and f.get('userdata.bmssv') == bytes([97 + x]) * 500
    two = fresh(); run(two, 'x1', 'h')
    for data in (b'', b'x' * 3100):
        d = fresh(two); run(d, 's2', 'x2'); (d / 'user/profile0/common.bmssv').write_bytes(data); run(d, 'h')
        expect('power cut after the slot and userdata: the slot is the save before, userdata stays', slot(d, 1, 2) and len(undone(d)) == 1 and not aside(d) and not logs(d), files(d).keys())
        d = fresh(two); run(d, 's2', 'x2'); (d / 'user/profile0/common.bmssv').write_bytes(data); (d / 'user/userdata.bmssv').write_bytes(data); run(d, 'h'); expect('... both damaged', slot(d, 1, 1) and not aside(d) and not logs(d))
    d = fresh(two); run(d, 's2', 's3', 'x2'); f = files(d / 'user'); run(d, 'h'); expect('... nothing damaged: nothing changes', files(d / 'user') == f and not aside(d) and not undone(d) and not logs(d))
    d = fresh(two); run(d, 's2', 'x2'); (d / 'user/profile0/common.bmssv').write_bytes(b''); logs(d)[-1].write_bytes(b''); run(d, 'h'); expect('... and userdata\'s log is empty: the files stay, the slot from before is kept', (d / 'user/profile0/common.bmssv').read_bytes() == b'' and kept(d, 1) and not logs(d))
    d = fresh(two); run(d, 's2', 'p2', 'x2'); logs(d)[-1].write_bytes(b''); q = [d / 'user' / x / 'common.bmssv' for x in ('profile0', 'profile1')]; [x.write_bytes(b'') for x in q]; run(d, 'h'); expect('... and the other slot too: what each log has is kept', kept(d, 1) and not logs(d), aside(d))
    d = fresh(two); run(d, 's2', 'x2'); write(d, 7); stamp(d, time.time() + hour); run(d, 'h'); expect('... an older version saved the slot after that: its save stays', slot(d, 7, 2) and kept(d, 1) and not logs(d))
    for k in range(1, 5):
        d = fresh(two); run(d, 's2'); run(d, BUSY=k); run(d, 'h'); expect('a saved file that can\'t be read the first %d times is not taken for a damaged one' % k, slot(d, 2, 1) and not logs(d) and not aside(d), files(d).keys())
    for k in range(1, total + 1):   # the files of the broken-off save are held, the next save is complete: what is offered is a whole slot
        d = fresh(); run(d, 's2', AT=1, DIE=k); r = run(d, 's3', 'h', LOCKREN=63); expect('killed at step %d, put back impossible, saved again: only a whole slot is offered' % k, gen(d) == 3 and set(restored(d)) <= {1}, '%s %s %s' % (gen(d), restored(d), r.stdout)); shutil.rmtree(d)
    # what is offered is a whole slot too when the files came from elsewhere with older times, or lost their times, and when the start that keeps it is ended
    for k in range(1, total + 1):
        d0k = fresh(); run(d0k, 's2', AT=1, DIE=k); mixed = gen(d0k) not in (1, 2)
        d = fresh(d0k); write(d, 0); stamp(d, time.time() - 24 * hour); run(d, 'h'); expect('killed at step %d, then an older copy put there by hand: it stays, only a whole slot is offered' % k, gen(d) == 0 and set(restored(d)) <= {1}, restored(d)); shutil.rmtree(d)
        d = fresh(d0k); stamp(d, time.time() + 2 * hour); run(d, 'h'); expect('killed at step %d, then the folder lost its times: a mix is never left without the whole slot from before' % k, set(restored(d)) == {1} if mixed and gen(d) != 1 else set(restored(d)) <= {1}, '%s %s' % (gen(d), restored(d))); shutil.rmtree(d)
        if k in (total - 12, total - 4):
            write(d0k, 7); stamp(d0k, time.time() + hour)
            for j in range(1, run(fresh(d0k), 'h').ops + 1): d = fresh(d0k); run(d, 'h', DIE=j); run(d, 'h'); expect('... keeping it ended at step %d' % j, gen(d) == 7 and set(restored(d)) == {1}, restored(d)); shutil.rmtree(d)
        shutil.rmtree(d0k)
    if WIN:   # another program reads the log: it can't be deleted for a while
        for foreign in (0, 1):
            d = fresh(); run(d, 's2', AT=1, DIE=total - 4)
            if foreign: write(d, 7); stamp(d, time.time() + hour)
            with open(logs(d)[0], 'rb'): r = run(d, 'l', *([] if foreign else ['s3']), 'w2500', HELPER=1)
            expect('the log is open elsewhere: the old files are kept once at most', len(aside(d)) == foreign and len(undone(d)) == 1 - foreign and gen(d) == (7 if foreign else 3), (aside(d), undone(d), r.stdout))
    # ---- logs that say nothing
    d = fresh(); run(d, 's2', 's3'); run(d, UNREAD='00000002.log'); expect('the newest log is held by another program: the good save stays', gen(d) == 3, gen(d))
    run(d, 'h'); expect('... and at the next start', gen(d) == 3 and not logs(d) and not aside(d), gen(d))
    d = fresh(d0); run(d, 'h', UNREAD='.log'); expect('the log of an interrupted save is held: it is not thrown away', len(logs(d)) == 1); run(d, 'h'); expect('... and undone at the next start', gen(d) == 1, gen(d))
    d = fresh(d0); r = run(d, 's4', 'h', UNREAD='00000001.log'); run(d, 'h'); expect('... or left behind by a newer save', gen(d) == 4 and not logs(d), r.stdout)
    for data in (lambda b: bytes(len(b)), lambda b: b'', lambda b: b[:20]):
        d = fresh(); run(d, 's2', 's3'); p = logs(d)[-1]; p.write_bytes(data(p.read_bytes())); run(d, 'h'); expect('the newest log is damaged (power cut): the good save stays, the one before is kept', gen(d) == 3 and kept(d, 1) and not logs(d), gen(d))
    d = fresh(); run(d, 's2'); p = logs(d)[0]; b = p.read_bytes(); p.write_bytes(b.replace(b'b' * 100, b'b' * 99 + b'x', 1)); q = d / 'user/profile0/common.bmssv'; q.write_bytes(b'x' * 50); had = files(d / 'user')
    run(d, 'h'); expect('an old content in the log is damaged: the files stay, the good ones are kept', files(d / 'user') == had and not aside(d) and len(undone(d)) == 1 and len(files(undone(d)[0])) == 2, (aside(d), undone(d)))
    d = fresh(); run(d, 's2'); run(d, 'u3'); p = logs(d)[-1]; b = p.read_bytes(); p.write_bytes(b[:len(b) * 2 // 3] + bytes(len(b) - len(b) * 2 // 3)); had = files(d / 'user')
    run(d, 'h'); expect('the end of the log is zeros (power cut): the files stay, what the log has is kept', files(d / 'user') == had and undone(d) and set(restored(d)) <= {1} and not logs(d), aside(d))
    r = run(fresh(), 's2', 's3', 'h', TRACE=1); v = [x.endswith('.log') for x in r.stdout.splitlines() if x.startswith('sync ')]
    expect('the logs reach the disk before any save file', v[:2] == [True, True] and v == sorted(v, reverse=True) and not all(v), r.stdout)
    # ---- a save given up in the middle of a session: the other slot and the settings after it are saved, this slot is the old one
    def after(what, d, r):
        f = files(d / 'user'); one = td / 'one'; shutil.rmtree(one, ignore_errors=True)
        for x in ('profile0', 'profile1'): shutil.copytree(d / 'user' / x, one / x / 'user' / x)
        g = gen(one / 'profile0'), gen(one / 'profile1', 'profile1')
        expect(what, g[0] in (1, 2) and (g[0] == 1 or 's2=0' in r.stdout) and g[1] == 5 and f.get('userdata.bmssv') == b'f' * 500 and not logs(d) and all('%s=0' % x in r.stdout for x in ('p5', 'x5')), '%s %s' % (g, r.stdout))
    modes = ({}, {'POSIX': 1}) if WIN else ({},)
    for px in modes:
        for cmd in ['F%d' % k for k in range(1, total + 1)] + ['N1', 'N2', 'N3']:
            d = fresh(); r = run(d, cmd, 's2', 'p5', 'x5', **px); run(d, 'h', **px); after('slot 0 failed (%s), then slot 1 and userdata were saved' % cmd, d, r)
            # the same slot again, on top of a save or of nothing: whole at once and after the next start, whatever the game loads in between, and also when the game ends in the middle of it
            for src in (base, None):
                d = fresh(src); r = run(d, cmd, 's2', 'l', 's3', 'l', **px); g = gen(d); run(d, 'h', **px); l = [x[5:] for x in r.stdout.splitlines() if x.startswith('load=')]
                expect('saved again after a failure (%s, %s, %s)' % (cmd, px, 'over a save' if src else 'the first save'), g == gen(d) == 3 and 's3=0' in r.stdout and not logs(d) and not aside(d) and l == ['2' if 's2=0' in r.stdout else '1' if src else '0', '3'], '%s %s' % (g, r.stdout))
                shutil.rmtree(d)
    n3 = run(fresh(), 'N3', 's2', 's3').ops
    for px in modes:
        for k in range(12, n3 + 1):
            d = fresh(); run(d, 'N3', 's2', 's3', DIE=k, **px); run(d, 'h', **px); expect('saved again after a failure, ended at step %d of %d' % (k, n3), gen(d) in (1, 3) and not aside(d), gen(d)); shutil.rmtree(d)
    # the log of the given-up or interrupted save can't be read for a moment, and another slot or the settings are saved then
    def gen1(d): y = d / 'one'; shutil.copytree(d / 'user/profile0', y / 'user/profile0'); r = gen(y); shutil.rmtree(y); return r
    def whole1(d): have = set(files(d).values()); return all(x in have for x in files(base).values())
    for k in range(1, total + 1):
        for t in (1, 3, 40):
            d = fresh(); run(d, 'p1', 'h'); r = run(d, 'F%d' % k, 's2', 'p5', 'x5', 'h', UNREAD='.log', UNREADN=t); run(d, 'h')
            if 's2=0' not in r.stdout: expect('given up at step %d, its log held for %d reads: the old slot is there or kept' % (k, t), whole1(d) and (gen1(d) == 1 or set(restored(d)) <= {1}) and 'p5=0' in r.stdout, r.stdout)
            shutil.rmtree(d)
        d = fresh(); run(d, 's2', AT=1, DIE=k); r = run(d, 'l', 'x2', 'h', UNREAD='00000001.log' if (d / 'user.undo/00000001.log').exists() else '.log', UNREADN=40); run(d, 'h')
        expect('killed at step %d, its log held, then userdata saved: the old slot is there or kept' % k, whole1(d) and 'x2=0' in r.stdout, '%s %s' % (sorted(x.name for x in d.iterdir()), r.stdout)); shutil.rmtree(d)
    d = fresh(); r = run(d, 'D', 's2', 'h'); expect('a slot that is not there is deleted, then a save', r.returncode == 0 and gen(d) == 2 and not logs(d), r.stdout)
    d = fresh(); run(d, 'D', 'c', 's2'); run(d, 'h'); expect('... and the next start has nothing to do', gen(d) == 2 and not logs(d) and not aside(d) and not undone(d))
    # putting it back: another program has a file for a moment, or the disk is full just then
    d = fresh(); r = run(d, 'N3', 's2', 'p5', LOCKREN=3); shutil.copytree(d / 'user/profile0', d / 'one/user/profile0'); expect('a file held for a moment: the save is still undone', 'p5=0' in r.stdout and gen(d / 'one') == 1 and not aside(d), r.stdout)
    full = 0
    for k in range(1, 30):
        d = fresh(); r = run(d, 'N3', 's2', 'F%d' % k, 'p5', 'p6'); run(d, 'h'); full += 'p5=%d' % (2 | 30 << 9) in r.stdout; shutil.copytree(d / 'user/profile0', d / 'one/user/profile0')
        expect('disk full at step %d of putting it back and the next save: the game is told, and the save is still undone' % k, 'p6=0' in r.stdout and gen(d / 'one') == 1 and not aside(d), r.stdout); shutil.rmtree(d)
    expect('... and the game was told', full > 5, full)
    d = fresh(); r = run(d, 'N2', 's2', 'x5'); run(d, 'h'); shutil.copytree(d / 'user/profile0', d / 'one/user/profile0'); expect('files of two saves are never committed together', 'x5=0' in r.stdout and gen(d / 'one') == 1, r.stdout)
    r = run(fresh(), 'N2', 's2', 'c'); expect('a commit right after a failure is refused', 'c=0' not in r.stdout, r.stdout)
    d = fresh(); r = run(d, 's2', 'x5', UNREAD='common.bmssv'); run(d, 'h'); shutil.copytree(d / 'user/profile0', d / 'one/user/profile0'); expect('a save file held by another program: the save is given up as a whole', gen(d / 'one') == 1, r.stdout)
    d = fresh(); r = run(d, 's2', SLOW=2, HELPER=1); run(d, 'h'); expect('a write that takes longer than the automatic commit: undone whole', r.returncode == 99 and gen(d) == 1, gen(d))

    if WIN:   # no folder can be made for the kept files (the path is too long): the log stays as the copy, and saving goes on
        d = td / ('y' * (225 - len(str(td)) - 6)); d.mkdir(); run(d, 's1', 'h'); run(d, 's2', DIE=14); r = run(d, 'l', 's3', 'h'); r2 = run(d, 's4', 'h')
        expect('a path too long for the kept files does not end saving', 's3=0' in r.stdout and 's4=0' in r2.stdout and gen(d) == 4, r.stdout + r2.stdout)
        l = [x.name for x in logs(d)]; expect('... the log is kept as the copy', len(l) == 1 and l[0].endswith('.old'), l)
        for g in (5, 7): run(d, 's%d' % g, DIE=14); r = run(d, 'l', 's%d' % (g + 1), 'h'); expect('... and after the next interruption', 's%d=0' % (g + 1) in r.stdout and gen(d) == g + 1, r.stdout)
    # automatic backups
    b = td / 'bk'; d = fresh()
    def bk(): return sorted(p.name for p in b.iterdir()) if b.is_dir() else []
    for x in ('user.interrupted-20990101-000000', 'user.unfinished-20990101-000000', 'user.undo'): (d / x).mkdir(exist_ok=True); (d / x / 'x').write_text('not a save')
    r = run(d, 's2', 'w500', HELPER=1, SWR_SAVE_BACKUPS=b); v = bk()
    expect('a backup of the saves as they were before the first write', len(v) == 1 and v[0].startswith('auto-') and gen(d) == 2 and files(b / v[0]) == files(base), v)
    for x in aside(d) + undone(d) + [d / 'user.undo/x']: shutil.rmtree(x) if x.is_dir() else x.unlink()
    run(d, 'w500', HELPER=1, SWR_SAVE_BACKUPS=b, OFF=1); expect('none when they are turned off', bk() == v)
    def tag_of(d): p = td / 'bkt'; shutil.rmtree(p, ignore_errors=True); run(d, 'w900', HELPER=1, SWR_SAVE_BACKUPS=p); return next(p.iterdir()).name[21:]
    def old(name, h): t = time.strftime('%Y%m%d-%H%M%S', time.localtime(time.time() - h * 3600)); m = 'auto-' + t + name[20:]; (b / name).rename(b / m); return m
    m = old(v[0], 7); run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b); v = bk(); expect('a new one hours later, when the saves changed', len(v) == 2 and files(b / v[1]) == files(d), v)
    m = old(v[1], 6.5); run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b); expect('none when nothing changed', len(bk()) == 2, bk())
    tag = m[21:]
    for h in (100, 90, 80, 70): shutil.copytree(b / m, b / ('auto-' + time.strftime('%Y%m%d-%H%M%S', time.localtime(time.time() - h * 3600)) + '-' + tag))
    (b / 'auto-20200101-000000-abcdef').mkdir(); (b / 'auto-20200101-000000-abcdef/x').write_text('another install'); (b / 'Metroid-Dread-saves-20200101-000000.zip').write_text('by hand')
    run(d, 's4', 'w300', HELPER=1); run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b, KEEP=5); v = [x for x in bk() if x.endswith(tag)]
    expect('the last five are kept', len(v) == 5 and files(b / v[-1]) == files(d), bk())
    for y in (1, 2, 3, 4, 5): shutil.copytree(b / v[0], b / ('auto-20990%d01-120000-%s' % (y, tag)))
    time.sleep(1.1); run(d, 's5', 'h'); run(d, 'w1500', HELPER=1, SWR_SAVE_BACKUPS=b, KEEP=5); v = [x for x in bk() if x.endswith(tag)]   # the clock was years ahead for a while: the new backup stays
    expect('backups dated in the future go first', len(v) == 5 and files(b / v[-1]) == files(d), v)
    # the clock is some hours behind now, or years (an empty clock battery): the good backups stay
    for what, back in (('3 hours', 3 * 3600), ('10 years', 3650 * 86400)):
        t = time.time() + back; b4 = td / ('bk4%d' % back); d = fresh(); stamp(d, t)
        names = ['auto-%s-%s' % (time.strftime('%Y%m%d-%H%M%S', time.localtime(t - i * 90000)), tag_of(d)) for i in range(5)]
        for x in names: shutil.copytree(b / v[-1], b4 / x)
        run(d, 'w1500', HELPER=1, SWR_SAVE_BACKUPS=b4, KEEP=5); expect('the clock is %s behind: the newest backups stay, and the one just made' % what, set(names[:4]) <= {p.name for p in b4.iterdir()} and len(list(b4.iterdir())) == 5 and any(files(p) == files(d) for p in b4.iterdir()), sorted(p.name for p in b4.iterdir()))
    expect('other backups are left alone', 'auto-20200101-000000-abcdef' in bk() and 'Metroid-Dread-saves-20200101-000000.zip' in bk() and not [x for x in bk() if x.startswith('part-')], bk())
    b3 = td / 'bk3'; d = fresh(); r = run(d, 's2', 'T', 'w3500', HELPER=1, SWR_SAVE_BACKUPS=b3, BKSLOW=900); v = sorted(b3.iterdir())
    expect('a slow backup folder does not hold the game up', int(r.stdout.split('ms=')[1].split()[0]) < 900 and len(v) == 1 and files(v[0]) == files(base), r.stdout)
    home = dict(APPDATA=td / 'home', XDG_DATA_HOME=td / 'home', SWR_SAVE_BACKUPS='', HELPER=1); real = td / 'home/MetroidDreadRecomp/save-backups'
    for x in ('SWR_TEST_SCRIPT', 'SWR_TEST_SCRIPT_MS', 'SWR_TEST_EXIT_FRAME', 'SWR_TEST_EXIT_MS', 'SWR_TEST_LAUNCHER', 'SWR_FE_TEST', 'SWR_NO_FATAL_BOX'):
        run(base, 'w200', **home, **{x: '1'}); expect('a test run (%s) writes no backup' % x, not real.exists()); shutil.rmtree(real, ignore_errors=True)
    run(base, 'w300', **home); expect('a player\'s run does', real.is_dir() and len(list(real.iterdir())) == 1)
    # during play and at the end of the game
    def held(p): return [gen(x) for x in sorted(p.iterdir())] if p.is_dir() else []
    err = td / 'save-backup-error.txt'
    b5 = td / 'bk5'; d = fresh(); r = run(d, 'w300', 's2', 'w200', 'e', 'T', HELPER=1, SWR_SAVE_BACKUPS=b5); expect('one at the start, one at the end', held(b5) == [1, 2] or held(b5) == [1], held(b5))
    b5 = td / 'bk5b'; d = fresh(); r = run(d, 'w1200', 's2', 'w1200', 'e', 'T', 'B', HELPER=1, SWR_SAVE_BACKUPS=b5); expect('one at the start, one at the end with what was saved', held(b5) == [1, 2] and 'status=|2' in r.stdout, (held(b5), r.stdout))
    ms = int(r.stdout.split('ms=')[1].split()[0]); expect('the end does not wait long', ms < 4000, ms)
    r = run(d, 'w600', 'T', 'e', 'T', HELPER=1, SWR_SAVE_BACKUPS=b5); t = [int(x.split()[0]) for x in r.stdout.split('ms=')[1:]]; expect('nothing saved: no backup, no wait', held(b5) == [1, 2] and t[1] - t[0] < 50, (held(b5), t))
    r = run(d, 'u3', 'T', 'e', 'T', HELPER=1, SWR_SAVE_BACKUPS=b5); expect('a save that is still open at the end is left out', held(b5) == [1, 2] and 'not finished' in r.stdout, (held(b5), r.stdout))
    b6 = td / 'bk6'; d = fresh(); r = run(d, 'w1200', 's2', 'w400', 's3', 'w400', 's4', 'w2500', HELPER=1, SWR_SAVE_BACKUPS=b6, SPEED=60, MINUTES=2); expect('during play: one for each interval, with the newest save', held(b6)[0] == 1 and held(b6)[-1] == 4 and len(held(b6)) in (3, 4), (held(b6), r.stdout))
    b7 = td / 'bk7'; d = fresh(); r = run(d, 'w1200', *sum((['s%d' % (2 + i % 8), 'w2100'] for i in range(6)), []), HELPER=1, SWR_SAVE_BACKUPS=b7, SPEED=60, MINUTES=1, KEEP=3); expect('only the last three are kept', held(b7) == [5, 6, 7], held(b7))
    b8 = td / 'bk8'; d = fresh(); r = run(d, 'w1200', 's2', 'w2500', HELPER=1, SWR_SAVE_BACKUPS=b8, SPEED=60, MINUTES=60); expect('not before the interval is over', held(b8) == [1], held(b8))
    # a backup that fails: the game goes on, the reason is kept for the launcher, and it goes away with the next good one
    b9 = td / 'bk9'; b9.write_text('a file where the folder should be'); d = fresh(); r = run(d, 'w900', 's2', 'e', 'B', HELPER=1, SWR_SAVE_BACKUPS=b9); expect('the backups folder can not be made: the save works, the reason is kept', r.returncode == 0 and gen(d) == 2 and 'status=The backups folder could not be written.' in r.stdout and err.read_text() == 'The backups folder could not be written.', r.stdout)
    b9.unlink(); run(d, 'w900', HELPER=1, SWR_SAVE_BACKUPS=b9); expect('gone after a good one', held(b9) == [2] and not err.exists(), held(b9))
    d = fresh(); b10 = td / 'bk10'; r = run(d, 'w900', 'B', HELPER=1, SWR_SAVE_BACKUPS=b10, FULL=1, FULLN=99999); expect('disk full: no half backup, the reason is kept', held(b10) == [] and 'is full' in r.stdout and 'is full' in err.read_text() if err.exists() else 'is full' in r.stdout, r.stdout)
    r = run(d, 'w900', 'B', HELPER=1, SWR_SAVE_BACKUPS=b10, UNREAD='samus'); expect('a save another program holds: said', 'could not be read' in r.stdout and held(b10) == [], r.stdout); err.unlink(missing_ok=True)
    d = fresh(); b11 = td / 'bk11'; run(d, 's2', DIE=14); r = run(d, 'w900', 'e', HELPER=1, SWR_SAVE_BACKUPS=b11, UNREAD='samus'); x = held(b11); expect('an interrupted save that can not be undone yet is not backed up', x == [], (x, r.stdout)); run(d, 'w900', HELPER=1, SWR_SAVE_BACKUPS=b11); expect('it is once it was undone', held(b11) == [gen(d)] and gen(d) in (1, 2), held(b11))
    d = fresh(); b12 = td / 'bk12'; shutil.rmtree(d / 'user.undo', ignore_errors=True); (d / 'user.undo').write_text('no folder'); r = run(d, 'w1200', 's2', 'w2500', 'B', HELPER=1, SWR_SAVE_BACKUPS=b12, SPEED=60, MINUTES=1); expect('where no log can be kept a save is backed up too', held(b12) == [1, 2], (held(b12), r.stdout)); err.unlink(missing_ok=True)
    d = td / 'none'; d.mkdir(); b2 = td / 'bk2'; run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b2); expect('no saves, no backup', not b2.exists())
print('%d checks, %d failed' % (cases, fails))
raise SystemExit(1 if fails else 0)
