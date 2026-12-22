# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Add to Steam: runs the production code (dread_ui/fe_steam.cpp, steam_vdf_add) on made-up shortcut lists. An existing
list keeps every entry and its previous version in .bak; one that can't be opened, read, parsed or copied aside stays as
it is and nothing is written. Steam itself is never touched.
Run: python -B work-profiler/test_steam_shortcut.py --cxx /path/to/g++
"""
import argparse
import os
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
a = ap.parse_args()
WIN = os.name == 'nt'
harness = r'''
#include "dread_ui/fe_steam.cpp"
int main(int, char** argv) {
#ifdef _WIN32
    HANDLE h = argv[2] ? CreateFileA(argv[1], GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr) : nullptr;   // another program holds the list
#endif
    std::string m; int r = fe::steam_vdf_add(argv[1], "Metroid Dread", "/g/Metroid Dread", "/g", m, ""); printf("%d|%s\n", r, m.c_str()); return 0; }
'''
fails = 0
def check(name, cond, detail=''):
    global fails
    print('ok  ' if cond else 'FAIL', name, '' if cond else detail)
    fails += not cond

entry = b'\x000\0\x02appid\0' + struct.pack('<I', 7) + b'\x01AppName\0Other\0\x01Exe\0"C:\\other.exe"\0\x07big\0' + struct.pack('<Q', 9) + b'\x00tags\0\x010\0fav\0\x08\x08'
good = b'\0shortcuts\0' + entry + b'\x08\x08'
with tempfile.TemporaryDirectory() as t:
    t = Path(t); (t / 'h.cpp').write_text(harness); exe = t / 'h.exe'
    env = dict(os.environ, PATH=str(Path(a.cxx).parent) + os.pathsep + os.environ['PATH'])
    subprocess.run([a.cxx, '-O0', '-w', '-std=gnu++17', '-I', str(ROOT / 'runtime'), '-o', str(exe), str(t / 'h.cpp'), *(['-static', '-lshell32', '-ladvapi32'] if WIN else [])], check=True, env=env)
    d = t / 'config'; d.mkdir(); vdf = d / 'shortcuts.vdf'; bak = d / 'shortcuts.vdf.bak'
    def run(*x): return subprocess.run([str(exe), str(vdf), *x], env=env, capture_output=True, text=True).stdout.strip().split('|')
    def files(): return sorted(p.name for p in d.iterdir())
    r = run(); check('no list yet: a new one', r[0] == '1' and files() == ['shortcuts.vdf'] and b'Metroid Dread' in vdf.read_bytes(), r)
    vdf.write_bytes(good); r = run(); out = vdf.read_bytes()
    check('an entry is added, the others stay', r[0] == '1' and out.startswith(good[:-2]) and out.endswith(b'\x08\x08') and bak.read_bytes() == good, r)
    r = run(); check('already there', r[0] == '0' and vdf.read_bytes() == out, r)
    bak.unlink()
    for name, data in {'cut short': good[:-9], 'an unknown type': b'\0shortcuts\0\x05x\0\x08\x08', 'text': b'"shortcuts" { }', 'more after its end': good + b'\0more\0\x08',
                       '"shortcuts" is not a list': b'\x01shortcuts\0x\0\x08'}.items():
        vdf.write_bytes(data); r = run(); check(f'refused: {name}', r[0] == '-1' and vdf.read_bytes() == data and files() == ['shortcuts.vdf'], r)
    vdf.write_bytes(good); bak.mkdir(); r = run(); check('no copy of the old list: nothing changed', r[0] == '-1' and vdf.read_bytes() == good and files() == ['shortcuts.vdf', 'shortcuts.vdf.bak'], r); bak.rmdir()
    if WIN: r = run('locked'); check('held by another program', r[0] == '-1' and 'could not be read' in r[1] and vdf.read_bytes() == good and files() == ['shortcuts.vdf'], r)
    elif os.geteuid():
        vdf.chmod(0); r = run(); vdf.chmod(0o644); check('no permission', r[0] == '-1' and 'could not be read' in r[1] and vdf.read_bytes() == good and files() == ['shortcuts.vdf'], r)
    vdf.unlink(); vdf.mkdir(); r = run(); check('a folder of that name', r[0] == '-1' and vdf.is_dir() and files() == ['shortcuts.vdf'], r)
print('PASS' if not fails else f'{fails} FAILED'); raise SystemExit(bool(fails))
