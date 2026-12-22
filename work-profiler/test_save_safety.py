# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Saves (svc_fs.c IFile/IFileSystem, save_guard.inc): the production code in a small C harness on made-up save files,
driven with the same calls as the game's save routine (create, open, write with flush, set size, close, commit).
The process is ended at every single file operation of a save, and of the start after it: the next start must find either
all files of the old save or all of the new one. Also a full disk at every operation, files that shrink and grow, a save that
is never committed, damage after the commit (power cut), a folder where no log can be kept, and the automatic backups.
No game files; only a temporary folder is written, never real saves or the launcher's backup folder.
Run: python -B work-profiler/test_save_safety.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import shutil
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
const char* path_dir(int k){ (void)k; return saves; }
void logf_(int l, const char* f, ...){ (void)l; va_list v; va_start(v,f); vprintf(f,v); va_end(v); fflush(stdout); }
#ifdef _WIN32
void pm_init(PMutex* m){ InitializeSRWLock(&m->l); } void pm_lock(PMutex* m){ AcquireSRWLockExclusive(&m->l); } void pm_unlock(PMutex* m){ ReleaseSRWLockExclusive(&m->l); }
void pc_init(PCond* c){ InitializeConditionVariable(&c->c); } void pc_signal(PCond* c){ WakeConditionVariable(&c->c); } void pc_broadcast(PCond* c){ WakeAllConditionVariable(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ return !SleepConditionVariableSRW(&c->c,&m->l,ns<0? INFINITE : (DWORD)(ns/1000000),0); }
void plat_sleep_ns(i64 ns){ Sleep((DWORD)(ns/1000000)); }
static DWORD WINAPI th(void* f){ ((PThreadFn)f)(NULL); return 0; }
static void start(PThreadFn f){ CloseHandle(CreateThread(NULL,0,th,(void*)f,0,NULL)); }
static void die(int c){ TerminateProcess(GetCurrentProcess(),c); }
#else
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); } void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); } void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
void pc_init(PCond* c){ pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a,CLOCK_MONOTONIC); pthread_cond_init(&c->c,&a); } void pc_signal(PCond* c){ pthread_cond_signal(&c->c); } void pc_broadcast(PCond* c){ pthread_cond_broadcast(&c->c); }
int pc_wait(PCond* c, PMutex* m, i64 ns){ if(ns<0) return pthread_cond_wait(&c->c,&m->l); struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); t.tv_nsec+=ns%1000000000; t.tv_sec+=ns/1000000000+t.tv_nsec/1000000000; t.tv_nsec%=1000000000; return pthread_cond_timedwait(&c->c,&m->l,&t)==ETIMEDOUT; }
void plat_sleep_ns(i64 ns){ usleep(ns/1000); }
static void* th(void* f){ ((PThreadFn)f)(NULL); return NULL; }
static void start(PThreadFn f){ pthread_t t; pthread_create(&t,NULL,th,(void*)f); pthread_detach(t); }
static void die(int c){ _exit(c); }
#endif
static int helper; int plat_thread(PThreadFn f, void* a, size_t s){ (void)a; (void)s; if(helper) start(f); return 0; }
u64 plat_ns(void){ return 0; }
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
static FILE* t_fopen(const char* p, const char* m){ int r=strchr(m,'w')||strchr(m,'+')? op() : 0; if(r==1){ if(m[0]=='w') fclose(fopen(p,m)); die(99); } if(r==2 && m[0]=='w'){ errno=ENOSPC; return NULL; } return fopen(p,m); }
static size_t t_fwrite(const void* d, size_t z, size_t n, FILE* f){ if(!n) return 0; int r=op(); if(r){ size_t k=fwrite(d,z,n/2,f); fflush(f); if(r==1) die(99); errno=ENOSPC; return k; } return fwrite(d,z,n,f); }
static int t_remove(const char* p){ if(op()==1) die(99); return remove(p); }
static int t_resize(int fd, i64 n){ int r=op(); if(r==1) die(99);
#ifdef _WIN32
  return r? ENOSPC : _chsize_s(fd,n);
#else
  if(r){ errno=ENOSPC; return -1; } return ftruncate(fd,n);
#endif
}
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
static int save(int gen, int commit){   /* sizes differ, so files grow and shrink */
  static const char* N[3]={"/profile0/pkprfl.bmssv","/profile0/common.bmssv","/profile0/samus.bmssv"}; u64 z=0;
  call(mount,2,"/profile0",NULL,&z,1);
  for(int i=0;i<3;i++){ int r=save_file(N[i],gen,(u64)(((gen+i)%2)? 9000 : 3000)+i*100,0); if(r) return r; }
  return commit? call(mount,10,NULL,NULL,&z,0) : 0; }
static int num(const char* e){ const char* v=getenv(e); return v? atoi(v) : 0; }
int main(int argc, char** argv){   /* folder, then: s<gen> save and commit, u<gen> save without a commit, w<ms> wait, h the helper's work, d delete, r rename, m mount again */
  snprintf(saves,sizeof saves,"%s/",argv[1]); char root[1100]; snprintf(root,sizeof root,"%suser",saves);
  die_at=num("DIE"); full_at=num("FULL"); full_n=num("FULLN"); helper=num("HELPER"); int at=num("AT"), rc=0;
  sg_init(); if(!at) armed=1;
  mount=hostfs_new(root); { FsData* d=mount->data; d->sg=sg_open(d->root); } if(!helper) g_bk=0;
  for(int i=2;i<argc;i++){ armed= at==i-1 || (armed && !at); int v=atoi(argv[i]+1), r=0; u64 z=0; SaveGuard* g=((FsData*)mount->data)->sg;
    switch(argv[i][0]){ case 's': r=save(v,1); break; case 'u': r=save(v,0); break; case 'h': sg_work(g); break; case 'd': r=call(mount,4,"/profile0",NULL,&z,1); break;
      case 'r': r=call(mount,6,"/profile0","/profile1",&z,1); break; case 'c': r=call(mount,10,NULL,NULL,&z,0); break; case 'w': plat_sleep_ns(v*1000000ll); break; }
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


def aside(saves): return sorted(saves.glob('user.interrupted-*'))


def logs(saves): return sorted((saves / 'user.undo').glob('*')) if (saves / 'user.undo').is_dir() else []


with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    (td / 't.c').write_text(harness, encoding='latin-1', newline='\n')
    exe = td / ('t.exe' if WIN else 't')
    env0 = dict(os.environ, SWR_SAVE_BACKUPS='0')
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
    expect('three saves in one session', r.returncode == 0 and gen(d) == 2 and not logs(d) and not aside(d), r.stdout)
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
            expect('%s step %d: undone once' % (what, k), not logs(d))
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
    d = fresh(); run(d, 'u2'); run(d, 'h'); a1 = aside(d)
    expect('no commit, ended at once: the last save is back, the new files are kept', gen(d) == 1 and len(a1) == 1 and len(files(a1[0])) == 3)
    d = fresh(); run(d, 'u2', 'w4500', HELPER=1); g = gen(d); run(d, 'h'); expect('no commit, the game ran on: the new files stay', g == 2 and gen(d) == 2 and not aside(d), g)
    d = fresh(); run(d, 'u2', 'w1000', 'c', 'w300', HELPER=1); expect('commit a second later', gen(d) == 2 and not logs(d))
    # power cut after the commit: a file is damaged, or empty
    for data in (b'', b'x' * 3100):
        d = fresh(); run(d, 's2'); p = d / 'user/profile0/common.bmssv'; p.write_bytes(data); run(d, 'h')
        expect('damaged after the commit: the save before it is back', gen(d) == 1 and len(aside(d)) == 1)
    d = fresh(); run(d, 's2', 's3'); (d / 'user/profile0/common.bmssv').write_bytes(b''); run(d, 'h'); expect('the same with two saves waiting', gen(d) == 2, gen(d))
    # saves replaced by hand between two sessions are left alone
    d = fresh(); run(d, 's2', 'h'); shutil.copytree(base / 'user', d / 'user', dirs_exist_ok=True); run(d, 'h'); expect('saves replaced by hand stay', gen(d) == 1 and not aside(d))
    # no log possible: saving still works
    d = fresh(); shutil.rmtree(d / 'user.undo'); (d / 'user.undo').write_text('x'); r = run(d, 's2', 'h'); expect('no undo folder: still saves', r.returncode == 0 and gen(d) == 2, r.stdout)
    # an interrupted save that can't be put back now, and a newer one that is complete: the newer one stays
    d = fresh(d0); r = run(d, 's3', FULL=1, FULLN=2); g = gen(d)
    if r.returncode == 0 and 'kept aside' in r.stdout: run(d, 'h'); expect('a newer save is never undone by an old log', g == 3 and gen(d) == 3, r.stdout)
    else: expect('put back impossible', False, r.stdout)

    # automatic backups
    b = td / 'bk'; d = fresh()
    def bk(): return sorted(p.name for p in b.iterdir()) if b.is_dir() else []
    r = run(d, 's2', 'w500', HELPER=1, SWR_SAVE_BACKUPS=b); v = bk()
    expect('a backup of the saves as they were before the first write', len(v) == 1 and v[0].startswith('auto-') and gen(d) == 2 and {k: x for k, x in files(b / v[0]).items()} == files(base), v)
    run(d, 's3', 'w500', HELPER=1, SWR_SAVE_BACKUPS=b); expect('not twice in a few hours', bk() == v)
    def old(name, h): t = time.strftime('%Y%m%d-%H%M%S', time.localtime(time.time() - h * 3600)); m = 'auto-' + t + name[20:]; (b / name).rename(b / m); return m
    m = old(v[0], 7); run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b); v = bk(); expect('a new one hours later, when the saves changed', len(v) == 2 and files(b / v[1]) == files(d), v)
    m = old(v[1], 6.5); run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b); expect('none when nothing changed', len(bk()) == 2, bk())
    tag = m[21:]
    for h in (100, 90, 80, 70): shutil.copytree(b / m, b / ('auto-' + time.strftime('%Y%m%d-%H%M%S', time.localtime(time.time() - h * 3600)) + '-' + tag))
    (b / 'auto-20200101-000000-abcdef').mkdir(); (b / 'auto-20200101-000000-abcdef/x').write_text('another install'); (b / 'Metroid-Dread-saves-20200101-000000.zip').write_text('by hand')
    run(d, 's4', 'w300', HELPER=1); run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b); v = [x for x in bk() if x.endswith(tag)]
    expect('the last five are kept', len(v) == 5 and files(b / v[-1]) == files(d), bk())
    expect('other backups are left alone', 'auto-20200101-000000-abcdef' in bk() and 'Metroid-Dread-saves-20200101-000000.zip' in bk() and not [x for x in bk() if x.startswith('part-')], bk())
    d = td / 'none'; d.mkdir(); b2 = td / 'bk2'; run(d, 'w300', HELPER=1, SWR_SAVE_BACKUPS=b2); expect('no saves, no backup', not b2.exists())
print('%d checks, %d failed' % (cases, fails))
raise SystemExit(1 if fails else 0)
