# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Folders of each kind of file: exercise the production code (runtime/paths.inc, included by main.c) in a small C
harness. Nothing set = every folder as before; flags, variables and --user-dir in their order; relative folders made
absolute and created; errors; --paths. No game files needed.
Run: python -B work-profiler/test_paths.py --cc /path/to/gcc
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
if os.name == 'nt':
    print('skipped: the harness is POSIX (paths.inc has its own Windows branch)'); raise SystemExit(0)

harness = r'''
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
enum { SP_GAME, SP_SAVES, SP_SETTINGS, SP_CACHE, SP_LOGS, SP_RUNTIME, SP_N };
char g_datadir[1024], g_exename[256]="Game", g_exedir[1024]="/opt/game/";
#define LOG(...) printf(__VA_ARGS__)
int plat_mkdir(const char* p){ return mkdir(p,0755); }
int plat_is_dir(const char* p){ struct stat st; return !stat(p,&st) && S_ISDIR(st.st_mode); }
#include "paths.inc"
int main(int argc, char** argv){
  int rc=paths_init(argc,argv); printf("rc %d\n",rc); if(rc) return 0;
  printf("datadir %s\n",g_datadir);
  for(int k=0;k<SP_N;k++){ const char* e=getenv(SP_ENV[k]); char b[1400];
    printf("%s set=%d dir=%s cwd=%s in=%s env=%s\n",SP_NAME[k],path_set(k),path_dir(k),path_cwd(k),path_in(b,sizeof b,k,"/legacy/","f%d.txt",k),e? e : "-"); }
  printf("kept %d %d %d %d\n",path_env_kept("SWR_SAVES_DIR=/x"),path_env_kept("SWR_USER_DIR"),path_env_kept("SWR_SAVES_DIRX=1"),path_env_kept("SWR_NO_FXAA=1"));
  printf("flag %d %d %d %d %d\n",path_flag("--saves-dir=/x"),path_flag("--user-dir=/x"),path_flag("--paths"),path_flag("--saves=/x"),path_flag("--volume=1"));
  return 0; }
'''
fails = 0
def check(name, cond, detail=''):
    global fails
    if not cond:
        fails += 1; print('FAIL', name, detail)

with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    (t / 'h.c').write_text(harness)
    exe = t / 'h'
    subprocess.run([a.cc, '-std=gnu11', '-Wall', '-Werror', '-Wno-unused-function', '-I', str(ROOT / 'runtime'),
                    '-o', str(exe), str(t / 'h.c')], check=True)
    base = {k: v for k, v in os.environ.items() if not (k.startswith('SWR_') and (k.endswith('_DIR') or k == 'SWR_USER_DIR'))}

    def run(args=(), env=None, cwd=None):
        e = dict(base); e.update(env or {})
        out = subprocess.run([str(exe), *args], env=e, cwd=cwd or t, capture_output=True, text=True)
        lines = out.stdout.splitlines()
        r = {'rc': None, 'err': out.stderr, 'out': out.stdout, 'kinds': {}}
        for l in lines:
            if l.startswith('rc '): r['rc'] = int(l[3:])
            elif l.startswith('datadir '): r['datadir'] = l[8:]
            elif l.split(' ')[0] in ('game', 'saves', 'settings', 'cache', 'logs', 'runtime') and ' set=' in l:
                k, rest = l.split(' ', 1); r['kinds'][k] = dict(x.split('=', 1) for x in rest.split(' '))
            elif l.startswith('kept '): r['kept'] = l[5:]
            elif l.startswith('flag '): r['flag'] = l[5:]
        return r

    # nothing set: where every file always was
    r = run()
    check('none rc', r['rc'] == 0, r)
    check('none datadir', r['datadir'] == '/opt/game/Game_data/', r['datadir'])
    want = {'game': '/opt/game/', 'saves': '/opt/game/Game_data/save/', 'settings': '/opt/game/', 'cache': '/opt/game/',
            'logs': '/opt/game/', 'runtime': '/opt/game/'}
    for i, (k, d) in enumerate(want.items()):
        v = r['kinds'][k]
        check('none ' + k, v['set'] == '0' and v['dir'] == d and v['cwd'] == '' and v['in'] == '/legacy/f%d.txt' % i and v['env'] == '-', v)
    check('none creates nothing', sorted(p.name for p in t.iterdir()) == ['h', 'h.c'])
    check('kept', r['kept'] == '1 1 0 0', r['kept'])
    check('flag', r['flag'] == '1 1 1 0 0', r['flag'])

    # one flag per kind, relative: absolute, created, exported
    r = run(['--saves-dir=s', '--settings-dir=c/', '--cache-dir=' + str(t / 'k'), '--logs-dir=l', '--runtime-dir=r', '--game-dir=g'])
    check('flags rc', r['rc'] == 0, r)
    for k, sub in (('saves', 's'), ('settings', 'c'), ('cache', 'k'), ('logs', 'l'), ('runtime', 'r'), ('game', 'g')):
        v = r['kinds'][k]; d = str(t / sub) + '/'
        check('flag ' + k, v['set'] == '1' and v['dir'] == d and v['cwd'] == d and v['in'].startswith(d) and v['env'] == d, v)
    check('flag datadir', r['datadir'] == str(t / 'g') + '/Game_data/', r['datadir'])
    check('flags created', all((t / s).is_dir() for s in ('s', 'c', 'k', 'l', 'r')), list(t.iterdir()))
    check('game not created', not (t / 'g').exists())

    # variables; a flag wins over its variable; a kind's variable wins over --user-dir
    r = run(['--saves-dir=' + str(t / 'fs'), '--user-dir=' + str(t / 'u')],
            {'SWR_SAVES_DIR': str(t / 'es'), 'SWR_LOGS_DIR': str(t / 'el'), 'SWR_USER_DIR': str(t / 'eu'), 'SWR_GAME_DIR': str(t / 'eg')})
    k = r['kinds']
    check('flag beats variable', k['saves']['dir'] == str(t / 'fs') + '/', k['saves'])
    check('variable beats --user-dir', k['logs']['dir'] == str(t / 'el') + '/', k['logs'])
    check('--user-dir beats SWR_USER_DIR', k['settings']['dir'] == str(t / 'u' / 'settings') + '/' and k['cache']['dir'] == str(t / 'u' / 'cache') + '/', k)
    check('game variable', k['game']['dir'] == str(t / 'eg') + '/', k['game'])
    r = run([], {'SWR_USER_DIR': str(t / 'eu')})
    k = r['kinds']
    check('SWR_USER_DIR', all(k[n]['dir'] == str(t / 'eu' / n) + '/' for n in ('saves', 'settings', 'cache', 'logs', 'runtime')), k)
    check('no game under user dir', k['game']['set'] == '0' and k['game']['dir'] == '/opt/game/', k['game'])
    r = run([], {'SWR_SAVES_DIR': ''})
    check('empty variable = unset', r['kinds']['saves']['set'] == '0', r['kinds']['saves'])

    # --paths: prints every kind and why, creates nothing
    r = run(['--paths', '--logs-dir=' + str(t / 'pl')])
    check('--paths rc', r['rc'] == -1, r)
    check('--paths lines', r['out'].count('paths: ') == 6 and 'set by --logs-dir' in r['out'] and 'default: <name>_data/save' in r['out'], r['out'])
    check('--paths creates nothing', not (t / 'pl').exists())

    # errors
    check('empty flag', run(['--saves-dir='])['rc'] == 2)
    check('empty user dir', run(['--user-dir='])['rc'] == 2)
    check('too long', run(['--logs-dir=/' + 'x' * 300])['rc'] == 2)
    ro = t / 'ro'; ro.mkdir(); ro.chmod(0o555)
    if os.geteuid() != 0:
        r = run(['--saves-dir=' + str(ro / 'sub')])
        check('cannot create', r['rc'] == 2 and 'cannot write to the saves folder' in r['err'], r)
        r = run(['--saves-dir=' + str(ro)])
        check('not writable', r['rc'] == 2, r)
    ro.chmod(0o755)

print('test_paths: %s' % ('FAIL (%d)' % fails if fails else 'all cases pass'))
raise SystemExit(1 if fails else 0)
