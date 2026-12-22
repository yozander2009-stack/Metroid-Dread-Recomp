# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Linux updates, Undo: runs the production code (dread_ui/fe_update_linux.cpp, update_rollback) on a made-up backup folder,
also after the AppImage was renamed since the update. On Windows the few POSIX calls it doesn't use here are stubs, so
the Linux file is compiled there too. No network, no game files.
Run: python -B work-profiler/test_linux_undo.py --cxx /path/to/g++
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
a = ap.parse_args()
WIN = os.name == 'nt'
SHIM = r'''
#include <windows.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
static int pipe(int*) { return -1; } static pid_t fork() { return -1; } static int setsid() { return 0; }
static int waitpid(pid_t, int*, int) { return -1; }
#define WIFEXITED(x) 1
#define WEXITSTATUS(x) (x)
static int posix_rename(const char* f, const char* t) { return MoveFileExA(f, t, MOVEFILE_REPLACE_EXISTING) ? 0 : -1; }
#define rename posix_rename
'''
harness = r'''
#include "dread_ui/fe_update_linux.cpp"
#include <sys/stat.h>
namespace fe { Paths P;
std::string join(const std::string& x, const std::string& y) { return x + "/" + y; }
bool file_exists(const std::string& p) { struct stat s; return stat(p.c_str(), &s) == 0 && S_ISREG(s.st_mode); }
long long file_size(const std::string& p) { struct stat s; return stat(p.c_str(), &s) == 0 ? (long long)s.st_size : -1; }
bool make_dirs(const std::string&) { return true; } std::string now_stamp() { return "now"; }
std::string read_text(const std::string& p) { FILE* f = fopen(p.c_str(), "rb"); if (!f) return ""; std::string s; int c; while ((c = fgetc(f)) != EOF) s += (char)c; fclose(f); return s; }
bool write_text(const std::string& p, const std::string& s) { FILE* f = fopen(p.c_str(), "wb"); if (!f) return false; fwrite(s.data(), 1, s.size(), f); fclose(f); return true; } }
int main(int, char** argv) { fe::P.exedir = "game"; std::string m; bool b, r; int ok = fe::update_rollback(&m, &b, &r); printf("%d|%d|%s\n", ok, r, m.c_str()); return 0; }
'''
fails = 0
def check(name, cond, detail=''):
    global fails
    print('ok  ' if cond else 'FAIL', name, '' if cond else detail)
    fails += not cond

with tempfile.TemporaryDirectory() as t:
    t = Path(t); (t / 'h.cpp').write_text(harness); exe = t / 'h.exe'; pre = []
    env = dict(os.environ, PATH=str(Path(a.cxx).parent) + os.pathsep + os.environ['PATH'])
    if WIN:
        (t / 'shim/sys').mkdir(parents=True); (t / 'shim/sys/wait.h').write_text(''); (t / 'shim/shim.h').write_text(SHIM)
        pre = ['-I', str(t / 'shim'), '-include', str(t / 'shim/shim.h'), '-static']
    subprocess.run([a.cxx, '-O0', '-w', '-std=gnu++17', *pre, '-I', str(ROOT / 'runtime'), '-o', str(exe), str(t / 'h.cpp'), *([] if WIN else ['-lpthread'])], check=True, env=env)
    def case(now, kept='Old.AppImage', notes=True):
        w = Path(tempfile.mkdtemp(dir=t)); b = w / 'game/update_backup/0.6.1-20261221'; b.mkdir(parents=True)
        (w / now).write_bytes(b'new' * 100)
        if kept: (b / kept).write_bytes(b'old' * 200)
        (b / 'appimage_path').write_text('Old.AppImage'); (w / 'game/update.txt').write_text('version 0.7.0\n')
        if notes: (b / 'update.txt').write_text('version 0.6.1\n')
        r = subprocess.run([str(exe)], cwd=w, env=dict(env, APPIMAGE='./' + now), capture_output=True, text=True).stdout.strip().split('|')
        return r, (w / now).read_bytes(), sorted(p.name for p in w.iterdir()), (w / 'game/update_backup/undone-now').is_dir()
    for now in ('Old.AppImage', 'Renamed since.appimage'):
        r, data, names, moved = case(now)
        check(f'Undo with {now}', r[:2] == ['1', '1'] and '0.6.1' in r[2] and data == b'old' * 200 and names == [now, 'game'] and moved, r)
    r, data, names, moved = case('Old.AppImage', kept=None)
    check('the kept version is gone: said so, nothing changed', r[0] == '0' and 'missing' in r[2] and data == b'new' * 100 and not moved, r)
print('PASS' if not fails else f'{fails} FAILED'); raise SystemExit(bool(fails))
