# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Save backups: runs the production code (dread_ui/fe_sys.cpp or fe_sys_linux.cpp, with fe_saves.inc) in a small harness
on made-up save folders. Back up and restore round trip, damaged and foreign zips refused, automatic copies, order of the
list, a full disk or a locked folder at every step leaves the saves as they were, a file that can't be read is named,
the system's language. No game files needed; never touches real saves.
Run: python -B work-profiler/test_save_restore.py --cxx /path/to/g++
"""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
a = ap.parse_args()
WIN = os.name == 'nt'

harness = r'''
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <io.h>
#else
#include <unistd.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
static int g_calls, g_fail, g_fail2;   // the n-th rename or flush to disk that fails (from n to g_fail2)
static bool hit() { g_calls++; return g_fail && g_calls >= g_fail && g_calls <= g_fail2; }
static bool g_syncfail;
#ifdef _WIN32
static BOOL t_move(const wchar_t* f, const wchar_t* t, DWORD fl) { if (wcsstr(f, L".tmp")) return MoveFileExW(f, t, fl); if (hit()) return FALSE; return MoveFileExW(f, t, fl); }
#define MoveFileExW t_move
#define _commit(x) (g_syncfail ? -1 : _commit(x))
static int t_sh(SHFILEOPSTRUCTW* o);          // no test files in the Recycle Bin
#define SHFileOperationW t_sh
#define Sleep(x) ((void)0)
#include "dread_ui/fe_sys.cpp"
#undef MoveFileExW
static void del(const std::wstring& p) { WIN32_FIND_DATAW d; HANDLE h = FindFirstFileW((p + L"\\*").c_str(), &d);
    if (h != INVALID_HANDLE_VALUE) { do { std::wstring n = d.cFileName; if (n == L"." || n == L"..") continue; if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) del(p + L"\\" + n); else DeleteFileW((p + L"\\" + n).c_str()); } while (FindNextFileW(h, &d)); FindClose(h); }
    RemoveDirectoryW(p.c_str()); }
static int t_sh(SHFILEOPSTRUCTW* o) { del(o->pFrom); return 0; }
#else
static int t_rename(const char* f, const char* t) { if (strstr(f, ".tmp")) return rename(f, t); if (hit()) return -1; return rename(f, t); }
#define rename t_rename
#define fsync(x) (g_syncfail ? -1 : fsync(x))
#include "dread_ui/fe_sys_linux.cpp"
#endif
struct SwrModule { int x; }; static SwrModule g_m;
extern "C" { void nosym() { abort(); } const SwrModule* g_mod; int path_set(int) { return 0; } const char* path_dir(int) { return ""; } int path_env_kept(const char*) { return 0; } }
namespace fe { int mod_import_code(const std::string&, const std::string&, std::string*) { return -1; } int icon_pack_family(const char*) { return -1; } std::string sha256_file(const std::string&) { return ""; } }
int main(int argc, char** argv) {
    using namespace fe; std::string root, c = argv[1], arg = argc > 2 ? argv[2] : "", e, o; bool ok = false;
#ifdef _WIN32
    { wchar_t w[1024]; GetCurrentDirectoryW(1024, w); root = utf8(w); }   // the working folder: argv is in the PC's code page
#else
    { char b[4096]; root = getcwd(b, sizeof b); }
#endif
    arg = join(root, arg);
    P.saves = join(join(root, "Game_data"), "save") + (WIN_SEP); P.appdata = join(root, "appdata");
    if (const char* v = getenv("T_FAIL")) sscanf(v, "%d-%d", &g_fail, &g_fail2);
    g_syncfail = getenv("T_SYNC") != nullptr; if (getenv("T_RUNNING")) g_mod = &g_m;
    if (c == "backup") ok = backup_saves(&o, &e);
    else if (c == "restore") ok = restore_backup(arg, &e);
    else if (c == "list") { for (auto& b : backups_list()) printf("%s %lld %d\n", b.name.c_str(), b.bytes, b.path == join(backups_dir(), b.name)); return 0; }
    else if (c == "locale") { printf("%s\n", system_locale().c_str()); return 0; }
    else if (c == "init") { P.init("wrong", "Game"); printf("%s\n", P.exedir.c_str()); return 0; }
    printf("%s|%s|%s\n", ok ? "ok" : "failed", o.c_str(), e.c_str()); return 0; }
'''
fails = 0
def check(name, cond, detail=''):
    global fails
    print('ok  ' if cond else 'FAIL', name, '' if cond else detail)
    fails += not cond

def tree(p):
    return {f.relative_to(p).as_posix(): f.read_bytes() for f in p.rglob('*') if f.is_file()} if p.is_dir() else None

def fill(p, files):
    for n, d in files.items():
        (p / n).parent.mkdir(parents=True, exist_ok=True); (p / n).write_bytes(d)

with tempfile.TemporaryDirectory() as t:
    t = Path(t); src = t / 'h.cpp'; exe = t / ('h.exe' if WIN else 'h')
    src.write_text(harness.replace('WIN_SEP', '"\\\\"' if WIN else '"/"'))
    inc = ['-I', str(ROOT / 'runtime'), '-I', str(ROOT / 'runtime/snxvk/deps/Vulkan-Headers-1.4.365/include')]
    cenv = dict(os.environ, PATH=str(Path(a.cxx).parent) + os.pathsep + os.environ['PATH'])
    syms = ['logf_'] + ['sdl3_' + s for s in 'axis button close connected has_gyro id load name name_id open pad_ids paddles paddles_present pads_init pads_quit pump rumble update vpad_test'.split()]
    libs = ['-static', '-lole32', '-lshell32', '-lurlmon', '-luuid', '-ldxgi'] if WIN else ['-ldl', '-lpthread']
    subprocess.run([a.cxx, '-O0', '-w', '-std=gnu++17', *inc, '-o', str(exe), str(src), *(f'-Wl,--defsym,{s}=nosym' for s in syms), *libs], check=True, env=cenv)

    root = t / 'Spiel \u00e9'; saves = root / 'Game_data/save'; bk = root / 'appdata/save-backups'
    def run(cmd, arg='', **env):
        e = {k: v for k, v in os.environ.items() if k not in ('LANGUAGE', 'LC_ALL', 'LC_MESSAGES')}; e.update(env)
        r = subprocess.run([str(exe), cmd, str(arg)], env=e, cwd=root, capture_output=True)
        return r.stdout.decode('utf-8', 'replace').strip()
    A = {'user/profile0/common.bmssv': b'A' * 5000, 'user/profile0/pkprfl.bmssv': b'\0PK\5\6x', 'user/empty.bin': b'', 'device/x/y.bin': os.urandom(300000)}
    # B also has the undo log of an unfinished save (save_guard.inc): it must go away with the files it belongs to
    B = {'user.undo/00000001.log': b'log', 'user/profile0/common.bmssv': b'B' * 3997, 'user/profile1/common.bmssv': b'C' * 10}
    def reset():
        import shutil
        if root.exists(): shutil.rmtree(root)
        root.mkdir(parents=True); fill(saves, A)
    def rel(p): return os.path.relpath(p, root)
    def leftovers(): return [p.name for p in saves.parent.iterdir() if p.name != 'save']

    reset(); r = run('backup').split('|'); z1 = root / r[1]
    check('backup', r[0] == 'ok' and z1.is_file(), r)
    with zipfile.ZipFile(z1) as z:
        check('the zip opens anywhere', z.testzip() is None and {n[5:]: z.read(n) for n in z.namelist()} == A)
    r2 = run('backup').split('|'); check('two backups in one second keep both', r2[0] == 'ok' and r2[1] != r[1] and len(list(bk.iterdir())) == 2, r2)

    # restore: exact content, the replaced saves kept as a backup, nothing left next to the saves
    import shutil
    shutil.rmtree(saves); fill(saves, B); before = set(bk.iterdir())
    r = run('restore', rel(z1)); new = set(bk.iterdir()) - before
    check('restore', r.startswith('ok') and tree(saves) == A, r)
    check('the replaced saves are in a new backup', len(new) == 1 and run('restore', rel(next(iter(new)))).startswith('ok') and tree(saves) == B)
    check('no folders left behind', not leftovers(), leftovers())
    shutil.rmtree(saves); check('restore without a save folder', run('restore', rel(z1)).startswith('ok') and tree(saves) == A)

    # every failure leaves the saves as they were
    shutil.rmtree(saves); fill(saves, B); good = z1.read_bytes()
    def refused(name, path, says='', want=B, **env):
        r = run('restore', path, **env); check(name, r.startswith('failed') and says in r and tree(saves) == want and not leftovers(), (r, leftovers()))
    def bad(name, data):
        p = root / 'bad.zip'; p.write_bytes(data); refused(name, 'bad.zip', 'damaged')
    bad('one changed byte', good.replace(b'A' * 100, b'A' * 99 + b'B', 1)); bad('cut off', good[:-30]); bad('cut in the middle', good[:len(good) // 2]); bad('not a zip', b'hello' * 20); bad('empty file', b'')
    i = good.rfind(b'PK\1\2'); bad('wrong size in the index', good[:i + 24] + struct.pack('<I', 7) + good[i + 28:])
    bad('offset past the end', good[:i + 42] + struct.pack('<I', 0xFFFFFFF0) + good[i + 46:])
    def zipped(name, names, m=zipfile.ZIP_STORED):
        with zipfile.ZipFile(root / 'bad.zip', 'w', m) as z:
            for n in names: z.writestr(n, b'x' * 50)
        refused(name, 'bad.zip', 'damaged')
    zipped('names that leave the folder', ['save/user/a', 'save/../../evil']); zipped('absolute name', ['save//evil']); zipped('drive in a name', ['save/C:evil'])
    zipped("another program's zip", ['user/a']); zipped('compressed zip', ['save/user/a'], zipfile.ZIP_DEFLATED)
    with zipfile.ZipFile(root / 'bad.zip', 'w') as z: z.writestr('save/', b'')
    refused('no files in it', 'bad.zip', 'empty'); refused('missing backup', 'nothere.zip', 'damaged')
    refused('the game is running', rel(z1), 'running', T_RUNNING='1')
    refused('full disk while unpacking', rel(z1), 'disk full', T_SYNC='1')
    n = 15 if WIN else 1   # Windows tries each rename 15 times
    refused('the save folder is locked', rel(z1), 'in use', T_FAIL=f'1-{n}')
    refused('the second rename fails: undone', rel(z1), 'not be put in place', T_FAIL=f'2-{n + 1}')
    r = run('restore', rel(z1), T_FAIL='2-99'); left = leftovers()
    check('the undo fails too: the message says where the saves are', r.startswith('failed') and any(x in r and '.before-' in x and tree(saves.parent / x) == B for x in left), (r, left))
    reset(); run('backup'); z1 = next(bk.iterdir())

    # automatic copies (save_guard.inc): folders named auto-<time>-<install>; zips work too
    fill(bk / 'auto-20990101-000000-0a1b2c', B); shutil.copy(z1, bk / 'auto-20200101-000000.zip'); (bk / 'notes.txt').write_text('x'); (bk / 'other').mkdir()
    l = [x.split() for x in run('list').splitlines()]
    check('list, newest first', [x[0] for x in l] == ['auto-20990101-000000-0a1b2c', z1.name, 'auto-20200101-000000.zip'] and all(x[2] == '1' for x in l) and int(l[0][1]) == 4010, l)
    check('restore an automatic copy (folder)', run('restore', rel(bk / 'auto-20990101-000000-0a1b2c')).startswith('ok') and tree(saves) == B)
    check('restore an automatic copy (zip)', run('restore', rel(bk / 'auto-20200101-000000.zip')).startswith('ok') and tree(saves) == A)

    # a file that cannot be read fails the backup, by name
    if WIN:
        import ctypes
        from ctypes import wintypes
        k = ctypes.WinDLL('kernel32', use_last_error=True); k.CreateFileW.restype = wintypes.HANDLE
        k.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID, wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]; k.CloseHandle.argtypes = [wintypes.HANDLE]
        h = k.CreateFileW(str(saves / 'user/profile0/common.bmssv'), 0x80000000, 0, None, 3, 0, None)
        count = len(list(bk.iterdir())); r = run('backup'); r3 = run('restore', rel(z1)); k.CloseHandle(h)
        check('a locked save fails the backup and is named', r.startswith('failed') and 'common.bmssv' in r and len(list(bk.iterdir())) == count, r)
        check('and stops a restore', r3.startswith('failed') and 'common.bmssv' in r3 and tree(saves) == A, r3)
        loc = run('locale'); check('system language: ' + loc, len(loc) >= 2 and '_' not in loc)
        got = run('init'); check('program folder from the EXE itself', got.rstrip('\\') == str(t), got)
    else:
        if os.geteuid():
            f = saves / 'user/profile0/common.bmssv'; f.chmod(0); r = run('backup'); f.chmod(0o644); check('an unreadable save fails the backup and is named', r.startswith('failed') and 'common.bmssv' in r, r)
        for env, want in (({'LANG': 'pt_BR.UTF-8'}, 'pt-BR'), ({'LANG': 'C.UTF-8'}, ''), ({'LANG': 'en_US.UTF-8', 'LC_ALL': 'de_DE@euro'}, 'de-DE'), ({'LANG': 'en_US.UTF-8', 'LANGUAGE': 'fr_FR:en'}, 'fr-FR'), ({'LANG': ''}, '')):
            check(f'system language {env}', run('locale', **env) == want)

print('PASS' if not fails else f'{fails} FAILED')
raise SystemExit(bool(fails))
