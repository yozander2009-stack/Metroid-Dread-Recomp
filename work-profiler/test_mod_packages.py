# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Mod packages: runs the production importer and updater (dread_ui/fe_mods.cpp with fe_sys.cpp or fe_sys_linux.cpp) and the
store's installer (fe_store.cpp) on made-up mods. The question before program code goes in: a first install, a folder that
can't be read whole, an update that adds a plugin (not one that only replaces it). Names that would leave the mod's
folder (backslashes on Linux, ".." anywhere). Adding a RomFS mod: the unpack folder next to mods, a new version replaces
the old one whole, a failed copy or Recycle Bin leaves it as it was, names, the import buttons' thread and its question.
A settings file that can't be read is not written over. No game files, no network, no dialog.
Run: python -B work-profiler/test_mod_packages.py --cxx /path/to/g++
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
a = ap.parse_args()
WIN = os.name == 'nt'

COMMON = r'''
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#else
#include <unistd.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
'''
MODS = COMMON + r'''
#ifdef _WIN32
static int t_sh(SHFILEOPSTRUCTW* o) {   // nothing goes to the real Recycle Bin: T_BIN is the test's, without it the bin fails
    const wchar_t* b = _wgetenv(L"T_BIN"); static int n; return b && MoveFileW(o->pFrom, (std::wstring(b) + L"\\" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(n++)).c_str()) ? 0 : 1; }
#define SHFileOperationW t_sh
static BOOL t_copy(const wchar_t* f, const wchar_t* t, BOOL x) { if (getenv("T_FULL") && wcsstr(f, L"zz.pkg")) { SetLastError(ERROR_DISK_FULL); return FALSE; } return CopyFileW(f, t, x); }
#define CopyFileW t_copy
#define ask_yes_no sys_ask_yes_no
#include "dread_ui/fe_sys.cpp"
#undef ask_yes_no
namespace fe { bool ask_yes_no(const std::string&, const std::string& q); }
#else
#define ask_yes_no sys_ask_yes_no
#include "dread_ui/fe_sys_linux.cpp"
#undef ask_yes_no
namespace fe { bool ask_yes_no(const std::string&, const std::string& q); }
#endif
#include "dread_ui/fe_mods.cpp"
#ifndef _WIN32
namespace fe { void fe_x11_screen(int*, int*, int*) {} std::string fe_x11_gpu(int*, bool*) { return ""; } }   // fe.cpp
#endif
static int g_asked; static bool g_yes; static std::string g_q; static std::thread::id g_main = std::this_thread::get_id();
struct SwrModule { int x; };
extern "C" { void nosym() { abort(); } const SwrModule* g_mod; int path_set(int) { return 0; } const char* path_dir(int) { return ""; } int path_env_kept(const char*) { return 0; } }
namespace fe {
bool ask_yes_no(const std::string&, const std::string& q) { g_asked++; g_q = q; if (std::this_thread::get_id() != g_main) g_q = "NOT THE SCREEN THREAD " + q; return g_yes; }
std::string installed_version() { return "0"; } std::string sha256_file(const std::string&) { return ""; } int icon_pack_family(const char*) { return -1; }
bool http_fetch(const std::string& url, std::string*, const std::string& path, std::string*) { return write_text(path, read_text(url)); }
}
int main(int argc, char** argv) {   // import SRC NAME YES | folder SRC NAME | zip FILE | button KIND PATH YES | leave PATH YES | pt PATH | name PATH | remove MOD | report MOD | ini FILE | update MOD ZIP YES
    using namespace fe; std::string c = argv[1], err; int r = 0; g_yes = !strcmp(argv[argc - 1], "yes");
    P.data = getenv("T_DATA");
    if (c == "import") r = mod_import_code(argv[2], argv[3], &err);
    else if (c == "folder") r = mod_import_folder(argv[2], argv[3], &err);
    else if (c == "zip") r = mod_import_zip(argv[2], &err);
    else if (c == "pt") r = pt_pack_import(argv[2], &err);
    else if (c == "name") err = import_name(argv[2]);
    else if (c == "remove") r = mod_remove(argv[2]);
    else if (c == "report") { std::string url; P.logs = P.exedir = P.data; r = mod_bug_report(mod_info(argv[2]), "", &g_q, &url, &err); }
    else if (c == "ini") { IniFile f; r = f.load(argv[2]); f.set("A", "b", "2"); err = std::string(f.unreadable ? "unreadable" : "readable") + (f.save() ? " saved" : " not saved"); }
    else if (c == "button") {   // as fe.cpp does it: a tick per frame; a second import meanwhile is refused
        bool started = import_start(atoi(argv[2]), argv[3]), twice = import_start(IM_ZIP, "x.zip"); ImportState im; int frames = 0;
        do { im = import_tick(); if (im.stage == 1) frames++; std::this_thread::sleep_for(std::chrono::milliseconds(1)); } while (im.stage == 1);
        r = im.ok; err = im.error + (started && !twice && im.stage == 2 && frames && !import_busy() && !import_tick().stage ? "" : " BAD STATE"); }
    else if (c == "leave") {   // the window closes while the question waits: answered No, nobody is asked
        import_start(IM_FOLDER, argv[2]); int busy = 0; while (!import_leave()) { busy++; std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
        ImportState im = import_tick(); r = im.ok; err = im.error; }
    else {
        { std::lock_guard<std::mutex> l(g_mu); g_up[argv[2]].asset_url = argv[3]; g_up[argv[2]].pub.stage = MU_AVAILABLE; }
        mod_update_install(argv[2]); ModUpdate u;
        for (int i = 0; i < 2000; i++) { u = mod_update_state(argv[2]); if (u.stage == MU_INSTALLED || u.stage == MU_ERROR) break; std::this_thread::sleep_for(std::chrono::milliseconds(5)); }
        r = u.stage == MU_INSTALLED; err = u.error;
    }
    for (auto& ch : g_q) if (ch == '\n') ch = '/';
    for (auto& ch : err) if (ch == '\n') ch = '/';
    printf("%d|%d|%s|%s\n", r, g_asked, err.c_str(), g_q.c_str()); return 0; }
'''
STORE = COMMON + r'''
#include "dread_ui/fe_store.cpp"
static std::string g_got;
namespace fe {
Paths P; const IconPack ICON_PACKS[3] = {{"a", "", "", ""}, {"b", "", "", ""}, {"c", "", "", ""}};
std::string join(const std::string& x, const std::string& y) { return x + "/" + y; }
bool file_exists(const std::string& p) { return fs::is_regular_file(p); } bool dir_exists(const std::string& p) { return fs::is_directory(p); }
long long file_size(const std::string&) { return 1; } bool make_dirs(const std::string& p) { std::error_code e; fs::create_directories(p, e); return !e; }
std::string read_text(const std::string&) { return ""; } bool write_text(const std::string&, const std::string&) { return true; }
std::string now_stamp() { return "t"; } std::string mods_dir() { return "mods"; } std::vector<Mod> mods_list() { return {}; } void mods_write(const std::vector<Mod>&) {}
bool recycle(const std::string&) { return true; } bool json_parse(const std::string&, Json&) { return false; } int mod_import_code(const std::string&, const std::string&, std::string*) { return -1; }
bool image_decode(const std::string&, int*, int*, std::vector<unsigned char>*) { return false; } std::string md5_file(const std::string&) { return std::string(32, 'a'); }
bool http_fetch(const std::string&, std::string*, const std::string&, std::string*) { return true; }
bool archive_extract(const std::string&, const std::string& d, std::string*) { return make_dirs(d + "/good/romfs"); }
bool mod_import_folder(const std::string& s, const std::string&, std::string*) { g_got = s; return true; } bool import_busy() { return false; }
}
int main(int, char** argv) {
    using namespace fe; StoreMod m; m.id = 1; m.name = "m"; StoreFile f; f.id = 2; f.size = 1; f.name = "x.zip"; f.md5 = std::string(32, 'a'); f.how = SH_ROMFS; f.variants = {argv[1]};
    install_thread(m, f, 0); printf("%d|%s\n", store_install_state().stage, g_got.empty() ? "" : "imported"); return 0; }
'''
fails = 0
def check(name, cond, detail=''):
    global fails
    print('ok  ' if cond else 'FAIL', name, '' if cond else detail)
    fails += not cond

def fill(p, files):
    for n, d in files.items():
        f = p / n; f.parent.mkdir(parents=True, exist_ok=True); f.write_bytes(d)

def package(path, files):
    with zipfile.ZipFile(path, 'w') as z:
        for n, d in files.items():
            i = zipfile.ZipInfo('x'); i.filename = n; z.writestr(i, d)   # names as given, backslashes too

with tempfile.TemporaryDirectory() as t:
    t = Path(t).resolve(); env = dict(os.environ, PATH=str(Path(a.cxx).parent) + os.pathsep + os.environ['PATH']); env.pop('SWR_FE_TEST', None)
    inc = ['-I', str(ROOT / 'runtime'), '-I', str(ROOT / 'runtime/snxvk/deps/Vulkan-Headers-1.4.365/include')]
    syms = ['logf_'] + ['sdl3_' + s for s in 'axis button close connected has_gyro id load name name_id open pad_ids paddles paddles_present pads_init pads_quit pump rumble update vpad_test'.split()]
    libs = ['-static', '-lole32', '-lshell32', '-lurlmon', '-luuid', '-ldxgi'] if WIN else ['-ldl', '-lpthread']
    def build(name, text, extra=()):
        (t / (name + '.cpp')).write_text(text)
        subprocess.run([a.cxx, '-O0', '-w', '-std=gnu++17', *inc, '-o', str(t / (name + '.exe')), str(t / (name + '.cpp')), *extra, *libs], check=True, env=env)
        return str(t / (name + '.exe'))
    exe = build('mods', MODS, [f'-Wl,--defsym,{s}=nosym' for s in syms]); store = build('store', STORE)
    w = t / 'w'; mods = w / 'Game_data/mods'; mods.mkdir(parents=True)
    tmp = t / 'tmp'; tmp.mkdir(); env.update(T_DATA=str(w / 'Game_data'), TEMP=str(tmp), TMP=str(tmp), TMPDIR=str(tmp))
    def run(*args, exe=exe):
        r = subprocess.run([exe, *map(str, args)], cwd=w, env=env, capture_output=True)
        return (r.stdout.decode('utf-8', 'replace').strip() or f'exit {r.returncode}').split('|')
    if not WIN:   # the desktop's trash, as T_BIN on Windows
        (t / 'bin').mkdir(); (t / 'bin/gio').write_text('#!/bin/sh\n[ -n "$T_BIN" ] || exit 1\nexec mv -- "$3" "$T_BIN/$$"\n'); (t / 'bin/gio').chmod(0o755)
        env['PATH'] = str(t / 'bin') + os.pathsep + env['PATH']
    J = b'{"title":"Coop","folder":"coop"}'

    src = w / 'src'; fill(src, {'mod.json': J, 'plugin/coop.dll': b'1', 'plugin/coop.so': b'1', 'romfs/a.txt': b'a'})
    r = run('import', src, 'n', 'no'); check('first install asks, No installs nothing', r[:2] == ['0', '1'] and 'plugin/coop.dll' in r[3] and not (mods / 'coop').exists(), r)
    r = run('import', src, 'n', 'yes'); check('Yes installs', r[:2] == ['1', '1'] and (mods / 'coop/plugin/coop.dll').is_file(), r)
    plain = w / 'plain'; fill(plain, {'mod.json': b'{"folder":"plain"}', 'romfs/a.txt': b'a'})
    r = run('import', plain, 'n', 'no'); check('a mod without program code is not asked about', r[:2] == ['1', '0'], r)

    # a folder that can't be read whole: a path past Windows' 260 characters, a folder without permission on Linux
    deep = w / 'deep'; fill(deep, {'mod.json': b'{"folder":"deep"}'}); inner = deep / 'romfs'
    if WIN:
        lp = '\\\\?\\' + str(inner)
        for i in range(4): os.makedirs(lp, exist_ok=True); lp += '\\' + 'd' * 80
        os.makedirs(lp); open(lp + '\\hidden.dll', 'wb').close()
    else: inner.mkdir(); os.chmod(inner, 0)
    if WIN or os.geteuid():
        r = run('import', deep, 'n', 'no'); check("can't check: asks, No installs nothing", r[:2] == ['0', '1'] and 'could not be checked' in r[2] and 'could not be checked' in r[3] and not (mods / 'deep').exists(), r)
    if WIN: shutil.rmtree('\\\\?\\' + str(deep))
    else: os.chmod(inner, 0o755)

    # updates
    def upd(files, yes):
        package(w / 'p.zip', files); return run('update', 'coop', 'p.zip', yes)
    r = upd({'mod.json': J, 'plugin/coop.dll': b'2', 'plugin/coop.so': b'2'}, 'no')
    check('an update of the same plugin goes in without a question', r[:2] == ['1', '0'] and (mods / 'coop/plugin/coop.dll').read_bytes() == b'2' and not (mods / 'coop/romfs/a.txt').exists(), r)
    new = {'mod.json': J, 'plugin/coop.dll': b'3', 'plugin/coop.so': b'3', 'plugin/more.dll': b'3'}
    r = upd(new, 'no'); check('an update that adds program code asks, No changes nothing', r[:2] == ['0', '1'] and 'more.dll' in r[3] and 'coop.dll' not in r[3] and (mods / 'coop/plugin/coop.dll').read_bytes() == b'2', r)
    r = upd(new, 'yes'); check('Yes updates', r[:2] == ['1', '1'] and (mods / 'coop/plugin/more.dll').read_bytes() == b'3', r)
    check('nothing left in the temp folder', not list(tmp.glob('dreadmod-*')), list(tmp.iterdir()))

    # an update keeps the settings of each plugin, and the bug report packs them
    fill(mods / 'coop', {'settings.ini': b'mine', 'settings-coop.ini': b'mine2'})
    r = upd({**new, 'settings.ini': b'theirs', 'settings-coop.ini': b'theirs'}, 'yes')
    check('an update keeps settings.ini and settings-*.ini', r[0] == '1' and (mods / 'coop/settings.ini').read_bytes() == b'mine' and (mods / 'coop/settings-coop.ini').read_bytes() == b'mine2', r)
    r = run('report', 'coop'); names = zipfile.ZipFile(r[3]).namelist() if r[0] == '1' else []
    check('the bug report holds them', 'mod/settings.ini' in names and 'mod/settings-coop.ini' in names, [r, names])

    # names that leave the mod's folder
    fill(w, {'Game_data/keep.txt': b'k'})
    with open(mods / 'coop/.mod_files', 'ab') as f: f.write(b'../../keep.txt\nplugin/../../../keep.txt\n')
    r = upd(new, 'yes'); check("a list of installed files can't remove files outside the mod", r[0] == '1' and (w / 'Game_data/keep.txt').is_file(), r)
    fill(w / 'data', {'romfs/packs/x.pkg': b'x'})
    for n in ('..', '..\\..\\x'):
        r = run('folder', w / 'data', n); check(f'a mod named {n} is refused', r[0] == '0' and "can't be used" in r[2] and not (w / 'Game_data/romfs').exists(), r)
    r = run('folder', w / 'data', 'fine'); check('a RomFS mod goes in', r[0] == '1' and (mods / 'fine/romfs/packs/x.pkg').is_file(), r)
    if not WIN:
        bad = w / 'bad'; fill(bad, {'evil': b'E', 'in/romfs/packs/x.pkg': b'x', 'in/romfs/..\\..\\evil': b'E'})
        r = run('folder', bad / 'in', 'bad'); check('a RomFS mod with a backslash in a name is refused', r[0] == '0' and 'backslash' in r[2] and not (mods / 'bad').exists() and not (mods / 'evil').exists(), r)
        fill(bad / 'in', {'mod.json': b'{"folder":"bad"}'})
        r = run('import', bad / 'in', 'n', 'yes'); check('a mod.json mod too', r[0] == '0' and 'backslash' in r[2], r)
        package(w / 'p.zip', {**new, '..\\..\\evil': b'E'}); r = run('update', 'coop', 'p.zip', 'yes'); check('an update too', r[0] == '0' and 'backslash' in r[2], r)

    # a RomFS mod: its unpack folder, a new version over the old one, what fails leaves the old one
    data = w / 'Game_data'; bin_ = t / 'recycled'; bin_.mkdir(); env['T_BIN'] = str(bin_)
    left = lambda: [p.name for p in data.iterdir() if 'import-' in p.name] + [p.name for p in tmp.iterdir()] + [str(p) for p in mods.glob('*/romfs.new')]
    fill(data, {'mod-import-20200101-000000/x/y.txt': b'y', 'randovania-import-1/romfs/z.txt': b'z'}); os.chmod(data / 'mod-import-20200101-000000/x/y.txt', 0o444)
    package(w / 'Skin.zip', {'Pack/RomFS/textures/a.bctex': b'1', 'Pack/RomFS/textures/old.bctex': b'1', 'Pack/readme.txt': b'r'})
    r = run('zip', 'Skin.zip'); skin = mods / 'Skin/romfs/textures'
    check('a zip goes in, its folder is called RomFS', r[0] == '1' and sorted(p.name for p in skin.iterdir()) == ['a.bctex', 'old.bctex'], r)
    check('no unpack folder is left, a stopped import\'s neither', not left() and not list(bin_.iterdir()), [left(), list(bin_.iterdir())])
    package(w / 'Skin.zip', {'romfs/textures/a.bctex': b'2', 'romfs/textures/zz.pkg': b'2'})
    r = run('zip', 'Skin.zip'); check('a new version replaces the old one whole', r[0] == '1' and sorted(p.name for p in skin.iterdir()) == ['a.bctex', 'zz.pkg'] and (skin / 'a.bctex').read_bytes() == b'2' and not left(), [r, left()])
    old = [p.name for p in bin_.rglob('*') if p.is_file()]; check('the old one is in the Recycle Bin, nothing else', sorted(old) == ['a.bctex', 'old.bctex'], old)
    v3 = w / 'v3'; fill(v3, {'romfs/textures/a.bctex': b'3', 'romfs/textures/zz.pkg': b'3'}); same = lambda: (skin / 'a.bctex').read_bytes() == b'2' and (skin / 'zz.pkg').read_bytes() == b'2'
    if WIN: env['T_FULL'] = '1'
    else: os.chmod(v3 / 'romfs/textures/zz.pkg', 0)
    if WIN or os.geteuid():
        r = run('folder', v3, 'Skin'); check('a copy that fails leaves the old version', r[0] == '0' and 'cannot copy' in r[2] and same() and not left(), [r, left()])
        r = run('folder', v3, 'NewSkin'); check('and no new mod', r[0] == '0' and not (mods / 'NewSkin').exists() and not left(), r)
    if WIN: del env['T_FULL']; del env['T_BIN']
    else: os.chmod(v3 / 'romfs/textures/zz.pkg', 0o644)
    if WIN:
        r = run('folder', v3, 'Skin'); check('so does a Recycle Bin that fails', r[0] == '0' and 'Recycle Bin' in r[2] and same() and not left(), [r, left()])
        r = run('remove', 'Skin'); check('a mod that could not be removed is reported', r[0] == '0' and same(), r)
        env['T_BIN'] = str(bin_)
    r = run('folder', mods / 'Skin', 'Skin'); check('a mod added from the mods folder onto itself stays', r[0] == '1' and same() and not left(), [r, left()])
    fill(mods, {'loose/textures/a.bctex': b'l'}); r = run('folder', mods / 'loose', 'loose'); check('a folder is never copied into itself', r[0] == '0' and 'mods folder' in r[2] and (mods / 'loose/textures/a.bctex').is_file() and not left(), r)
    r = run('remove', 'Skin'); check('a removed mod is gone from the list too', r[0] == '1' and not (mods / 'Skin').exists() and 'Skin' not in (mods / 'load_order.txt').read_text(), r)
    for path, name in ((w / 'My Mod/romfs', 'My Mod'), (w / 'My Mod/RomFS/', 'My Mod'), (w / 'My Mod', 'My Mod'), ('C:\\romfs' if WIN else '/romfs', 'romfs')):
        r = run('name', path); check(f'the folder {path} is the mod {name}', r[2] == name, r)
    r = run('folder', v3, ''); check('a mod without a name is refused', r[0] == '0' and not (mods / 'romfs').exists(), r)

    # the import buttons: on their own thread, the question on the screen's
    fill(w / 'My Mod', {'romfs/textures/a.bctex': b'm'})
    r = run('button', 0, w / 'My Mod/romfs'); check('the button adds a folder, named after its parent', r == ['1', '0', '', ''] and (mods / 'My Mod/romfs/textures/a.bctex').is_file(), r)
    r = run('button', 1, w / 'Skin.zip'); check('and a zip', r == ['1', '0', '', ''] and skin.is_dir(), r)
    r = run('button', 1, w / 'none.zip'); check('a zip that is not there', r[0] == '0' and r[2] == 'The zip could not be extracted.' and not left(), r)
    r = run('button', 2, w / 'My Mod'); check('the seed button refuses other mods', r[0] == '0' and 'No Randovania seed' in r[2], r)
    code = w / 'code'; fill(code, {'mod.json': b'{"title":"Code","folder":"code"}', 'plugin/code.dll': b'1', 'plugin/code.so': b'1'})
    r = run('button', 0, code, 'no'); check('program code: No installs nothing', r[:2] == ['0', '1'] and r[2] == 'Not installed: this mod contains program code.' and r[3].startswith('"Code"') and not (mods / 'code').exists(), r)
    r = run('leave', code, 'yes'); check('closing the window answers No', r[:2] == ['0', '0'] and not (mods / 'code').exists(), r)
    r = run('button', 0, code, 'yes'); check('Yes installs it', r[:2] == ['1', '1'] and r[2] == '' and r[3].startswith('"Code"') and (mods / 'code/plugin/code.dll').is_file(), r)

    # the Portuguese translation: checked before it replaces anything
    pt = 'Portuguese (Brazil) - JumpmanClub Brasil'; txt = mods / pt / 'romfs/system/localization/us_english.txt'
    package(w / 'pt.zip', {'/'.join(['n' * 40] * 6) + '/romfs/system/localization/us_english.txt': b'pt'})
    r = run('pt', w / 'pt.zip'); check('the translation goes in from deep folders', r[0] == '1' and txt.read_bytes() == b'pt' and not left(), [r, left()])
    r = run('pt', w / 'Skin.zip'); check('another mod is refused and the translation stays', r[0] == '0' and "isn't the Metroid Dread translation" in r[2] and txt.read_bytes() == b'pt' and not left(), r)

    # a settings file that can't be read is not a missing one, and is not written over
    ini = w / 'g.ini'; r = run('ini', ini); check('no settings file yet: made', r[:3] == ['0', '0', 'readable saved'] and ini.is_file(), r)
    r = run('ini', ini); check('a settings file is read and saved', r[:3] == ['1', '0', 'readable saved'], r)
    before = ini.read_bytes()
    if WIN:
        import msvcrt
        with open(ini, 'r+b') as f: msvcrt.locking(f.fileno(), msvcrt.LK_NBLCK, 4096); r = run('ini', ini); f.seek(0); msvcrt.locking(f.fileno(), msvcrt.LK_UNLCK, 4096)
    else: os.chmod(ini, 0); r = run('ini', ini); os.chmod(ini, 0o644)
    if WIN or os.geteuid(): check('one that is locked: not written over', r[:3] == ['0', '0', 'unreadable not saved'] and ini.read_bytes() == before, r)

    # the store: a version's folder comes from the archive's own list
    (w / 'mods').mkdir()
    check('store: a folder in the archive', run('good', exe=store) == ['2', 'imported'], run('good', exe=store))
    for v in ('..', '../..', 'good/../..'): r = run(v, exe=store); check(f'store: {v} is refused', r == ['3', ''], r)
print('PASS' if not fails else f'{fails} FAILED'); raise SystemExit(bool(fails))
