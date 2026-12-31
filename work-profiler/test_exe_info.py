# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The EXE's Properties (runtime/app.rc) and make_release.py's check of them: the version given to the build is the one in the
file, a release stops when it is another one or missing, and the manifest asks for no administrator rights, keeps UTF-8 and sets
no DPI mode (backend_win32.c does). Compiles the real app.rc where there is a windres; no game files.
Run: python -B work-profiler/test_exe_info.py [--cc C:/path/to/gcc.exe]"""
import argparse, os, shutil, subprocess, sys, tempfile
from pathlib import Path
from xml.etree import ElementTree

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'dread'))
import make_release as mr

ap = argparse.ArgumentParser(); ap.add_argument('--cc', default=os.environ.get('CC', 'gcc')); a = ap.parse_args()
bad = 0


def t(what, ok, more=''):
    global bad
    print('ok  ' if ok else 'FAIL', what, '' if ok else more); bad += not ok


def stops(exe, v):
    try: mr.check_version(str(exe), v)
    except SystemExit as e: return str(e)
    return ''


m = ElementTree.fromstring((ROOT / 'runtime/app.manifest').read_bytes())
tags = {e.tag.rsplit('}', 1)[-1]: e for e in m.iter() if isinstance(e.tag, str)}
lvl = tags.get('requestedExecutionLevel')
t('manifest: asInvoker', lvl is not None and lvl.get('level') == 'asInvoker' and lvl.get('uiAccess') == 'false')
t('manifest: UTF-8', 'activeCodePage' in tags and tags['activeCodePage'].text == 'UTF-8')
t('manifest: no DPI setting', not [k for k in tags if 'dpi' in k.lower()])
cc = shutil.which(a.cc) or a.cc
wr = os.path.join(os.path.dirname(cc), 'windres.exe') if os.name == 'nt' else shutil.which('x86_64-w64-mingw32-windres')
if not wr or not os.path.isfile(wr): print('no windres: app.rc not compiled'); raise SystemExit(bad > 0)
if os.name == 'nt': os.environ['PATH'] = os.path.dirname(wr) + os.pathsep + os.environ['PATH']
with tempfile.TemporaryDirectory() as td:
    def res(name, *defs):
        o = os.path.join(td, name); subprocess.check_call([wr, '-i', str(ROOT / 'runtime/app.rc'), '-o', o, '-O', 'coff', '--include-dir', str(ROOT / 'runtime'), *defs]); return o
    r = res('a.o', '-DSWR_VER_NUM=0,8,10,0', '-DSWR_VER_STR=0.8.10'); d = open(r, 'rb').read(); u = lambda s: s.encode('utf-16-le')
    t('version from the build', mr.exe_version(r) == '0.8.10', mr.exe_version(r)); t('version text', d.count(u('0.8.10\0')) == 2)
    t('names', all(u(s + '\0') in d for s in ('Metroid Dread Recomp', 'Metroid Dread Recomp project', 'Metroid Dread Recomp (unofficial PC recompilation)')))
    t('the same version passes', stops(r, '0.8.10') == ''); t('an older EXE stops the release', 'build it with SWR_VERSION=0.8.11' in stops(r, '0.8.11'), stops(r, '0.8.11'))
    r = res('b.o'); d = open(r, 'rb').read(); t('without a version: development build', u('development build\0') in d and '0.0.0' in stops(r, '0.8.10'), stops(r, '0.8.10'))
    p = os.path.join(td, 'c'); open(p, 'wb').write(b'MZ' + bytes(200)); t('no version info stops the release', '(none)' in stops(p, '0.8.10'))
raise SystemExit(bad > 0)
