"""Setup's safety, offline and without game files (dread/dread_setup.py, dread/plugin_hooks.py): made-up mods, a made-up
RomFS and a stand-in translator and compiler.
Run: python -B work-profiler/test_setup_safety.py [--cc /path/to/gcc.exe] [--cc /path/to/clang.exe]
--cc (each compiler setup may use; default $CC, or gcc when it is on PATH) also compiles and links in a folder Windows'
code page can't spell.
"""
import argparse, contextlib, hashlib, io, json, os, shutil, subprocess, sys, tempfile, time, types
from collections import namedtuple
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from dread import dread_setup as ds, plugin_hooks as ph

ap = argparse.ArgumentParser(); ap.add_argument('--cc', action='append')
CCS = ap.parse_args().cc or [c for c in [shutil.which(os.environ.get('CC') or 'gcc')] if c]

fails = 0


def check(name, cond, detail=''):
    global fails
    print((('ok    ' if cond else 'FAIL  ') + name + ('' if cond or not detail else ': %s' % (detail,))).encode('ascii', 'replace').decode())
    fails += not cond


def quiet(fn, *a, **k):
    """(result, exception, what it printed)"""
    o = io.StringIO()
    with contextlib.redirect_stdout(o):
        try:
            r, e = fn(*a, **k), None
        except (ds.Fail, ph.HookError, SystemExit) as x:
            r, e = None, x
    return r, e, o.getvalue()


def write(p, data):
    p.parent.mkdir(parents=True, exist_ok=True)
    p.write_bytes(data)


HOOK = b'{"hooks": [{"name": "frame", "kind": "label", "at": "0x8006A60"}]}'


def test_mods(t):
    data = t / 'data'
    mj = lambda n: data / 'mods' / n / 'mod.json'

    def one(raw):
        write(mj('Broken'), raw)
        said = []
        r, e, _ = quiet(ph.collect, str(data), said.append)
        mj('Broken').unlink()
        return r, str(e) if e else '', said
    write(mj('Good'), HOOK)
    good = ph.collect(str(data))
    check('mods: a good mod.json', good == [{'mod': 'Good', 'name': 'frame', 'kind': 'label', 'at': 0x8006A60}], good)
    r, e, said = one(b'\xef\xbb\xbf{"title": "x"}')
    check('mods: BOM, no hooks', r == good and not said, (e, said))
    r, e, said = one(b'\xef\xbb\xbf' + HOOK)
    check('mods: BOM with hooks', r and len(r) == 2, e)
    for what, raw in (('comma', b'{"title": "x",}'), ('list', b'[1, 2]'), ('text', b'"x"'), ('empty', b''), ('not UTF-8', b'{"title": "\xe9"}'),
                      ('deep', b'[' * 200000)):
        r, e, said = one(raw)
        check('mods: broken without hooks (%s): a warning only' % what, r == good and len(said) == 1 and '"Broken"' in said[0], (e, said))
    for what, raw in (('comma', HOOK[:-1] + b',}'), ('root is a list', b'[' + HOOK + b']'), ('hooks is an object', b'{"hooks": {"a": 1}}'),
                      ('hook is text', b'{"hooks": ["0x8006A60"]}'), ('hook is null', b'{"hooks": [null]}'), ('no name', b'{"hooks": [{"at": "0x1"}]}'),
                      ('kind is a list', b'{"hooks": [{"name": "a", "kind": [], "at": "0x1"}]}'), ('at is infinite', b'{"hooks": [{"name": "a", "at": 1e999}]}'),
                      ('at is an object', b'{"hooks": [{"name": "a", "at": {}}]}')):
        r, e, said = one(raw)
        check('mods: broken with hooks (%s): named' % what, r is None and '"Broken"' in e, (r, e))


def test_weave(t):
    build = t / 'weave'
    a, b, m = build / 'code_000.c', build / 'code_001.c', build / 'module.c'
    write(a, b'#include "cpu.h"\r\nvoid F(CPU* c){\r\nL_8006A60:\r\n return; }\r\n'); write(b, b'#include "cpu.h"\n'); write(m, b'x\n')
    old = [p.read_bytes() for p in (a, b, m)]
    files = [str(p) for p in (m, a, b)]
    ok = {'mod': 'A', 'name': 'x', 'kind': 'label', 'at': 0x8006A60}
    _, e, _ = quiet(ph.apply, str(build), files, [ok, {'mod': 'B', 'name': 'y', 'kind': 'label', 'at': 0x9999}], ds.log)
    check('weave: a wrong hook names its mod', isinstance(e, ph.HookError) and '"B"' in str(e), e)
    check('weave: and writes nothing', [p.read_bytes() for p in (a, b, m)] == old)
    _, e, _ = quiet(ph.apply, str(build), files, [ok], ds.log)
    check('weave: a right one is woven', e is None and b'SWR_HOOK(0)' in a.read_bytes() and b'\r\n' in a.read_bytes() and b'"A/x"' in m.read_bytes()
          and b.read_bytes() == old[1], e)
    # a hook in a function that setup's own patches change is woven and named in the log; one next to it is only woven
    fn = '#include "cpu.h"\nvoid F_10(CPU* RESTRICT c, u64 e);\nvoid F_10(CPU* RESTRICT c, u64 e){\nL_10:\nL_14:\n a;\n}\nstatic int helper;\nvoid F_20(CPU* RESTRICT c, u64 e){\nL_20:\n b;\n}\n'
    want = fn.replace(' a;\n}\n', ' a2;\n a3;\n}\nint added;\n')
    for f in (a, m): f.unlink()
    write(a, fn.encode()); write(m, b'x\n')
    sha = lambda s: ds.hashlib.sha256(s.encode()).hexdigest()
    pj = t / 'patches.json'; first = fn.split('\n').index(' a;')
    write(pj, ds.json.dumps({'format': 2, 'files': {'code_000.c': {'pristine': sha(fn), 'result': sha(want), 'hunks': [[first, first + 1, [' a2;', ' a3;']], [first + 2, first + 2, ['int added;']]]}}}).encode())
    real, ds.PATCHES = ds.PATCHES, str(pj)
    try:
        got, e, _ = quiet(ds.apply_patches, str(build)); again, e2, _ = quiet(ds.apply_patches, str(build))
    finally:
        ds.PATCHES = real
    check('patches: the functions they change, applied now or before', got == again == {0x10} and a.read_text() == want, (got, again, e, e2))
    said = []
    ph.apply(str(build), files, [{'mod': 'A', 'name': 'x', 'kind': 'label', 'at': 0x14}, {'mod': 'A', 'name': 'y', 'kind': 'label', 'at': 0x20}], said.append, got)
    check('weave: a hook in a patched function is named', len(said) == 2 and 'A/x in F_10' in said[1] and 'A/y' not in said[1] and a.read_text().count('SWR_HOOK(') == 3, said)


FILES = {'system/files.toc': b'toc', 'packs/a.pkg': b'a' * 5000, 'packs/b.pkg': b'b' * 7000}
OLD_B = b'old version'


def romfs(folder, files):
    for n, d in files.items():
        write(folder / n, d)
    return folder


def content(folder):
    return {p.relative_to(folder).as_posix(): p.read_bytes() for p in folder.rglob('*') if p.is_file() and p.name != '.romfs_ok'}


@contextlib.contextmanager
def patched(obj, **k):
    old = {n: getattr(obj, n) for n in k}
    for n, v in k.items():
        setattr(obj, n, v)
    try:
        yield
    finally:
        for n, v in old.items():
            setattr(obj, n, v)


def no_links_from(*folders):
    """os.link of a drive without hard links (exFAT) for these folders"""
    real = os.link

    def link(s, d, **k):
        if any(Path(s).is_relative_to(f) for f in folders):
            raise OSError(1, 'no hard links here')
        return real(s, d, **k)
    return patched(os, link=link)


def assemble(base, upd, dst, *verify):
    return quiet(ds.assemble_romfs, str(base) if base else None, str(upd) if upd else None, str(dst), 0, 1, *verify)


def test_romfs(t):
    man = t / 'manifest'
    man.write_text(''.join('%s\t%d\t%s\n' % (n, len(d), hashlib.sha1(d).hexdigest()) for n, d in FILES.items()), encoding='utf-8')
    with patched(ds, MANIFEST=str(man)):
        for links in (True, False):
            kind = 'links' if links else 'copies'
            d = t / kind
            cm = contextlib.nullcontext() if links else no_links_from(d)
            with cm:
                # the dump lies in the installed folder already, and an update folder is chosen
                dst = romfs(d / 'own', {**FILES, 'packs/b.pkg': OLD_B}); upd = romfs(d / 'upd', {'packs/b.pkg': FILES['packs/b.pkg']})
                _, e, _ = assemble(dst, upd, dst)
                check('romfs %s: a dump in the installed folder stays whole' % kind, e is None and content(dst) == FILES, e)
                check('romfs %s: the update folder is untouched' % kind, content(upd) == {'packs/b.pkg': FILES['packs/b.pkg']})
                # a normal first setup, then the same again without its marker (every file is a link to its source by then)
                base = romfs(d / 'base', FILES); out = d / 'out'
                for n in ('first', 'again'):
                    _, e, said = assemble(base, None, out)
                    check('romfs %s: %s' % (kind, n), e is None and content(out) == FILES and content(base) == FILES, e)
                    check('romfs %s: %s, linked or not' % (kind, n), (out / 'packs/a.pkg').samefile(base / 'packs/a.pkg') == links)
                    (out / '.romfs_ok').unlink()
                # a .part left by a stopped setup that is a link to the player's file must not be written into
                (out / 'packs/a.pkg').unlink()
                mine = romfs(d / 'mine', {'a.pkg': b'the player\'s'}) / 'a.pkg'
        # that one on a drive which has links now and copies next time
        part = t / 'copies/out/packs/a.pkg.part'; os.link(t / 'copies/mine/a.pkg', part)
        with no_links_from(t / 'copies'):
            _, e, _ = assemble(t / 'copies/base', None, t / 'copies/out')
        check('romfs: a leftover .part link is not written through', e is None and mine.read_bytes() == b'the player\'s' and not part.exists()
              and content(t / 'copies/out') == FILES, e)
        # a damaged file replaces nothing
        bad = romfs(t / 'bad', {**FILES, 'packs/a.pkg': b'x' * 5000}); dst = romfs(t / 'bad_out', FILES)
        _, e, _ = assemble(bad, None, dst)
        check('romfs: a damaged source file replaces nothing', isinstance(e, ds.Fail) and content(dst) == FILES, e)


def test_verify(t):
    man = t / 'manifest3'
    man.write_text(''.join('%s\t%d\t%s\n' % (n, len(d), hashlib.sha1(d).hexdigest()) for n, d in FILES.items()), encoding='utf-8')
    with patched(ds, MANIFEST=str(man)):
        dump = romfs(t / 'v/dump', FILES); inst = t / 'v/inst'
        with no_links_from(dump):
            assemble(dump, None, inst)
        write(inst / 'packs/a.pkg', b'A' * 5000)   # the right size, the wrong content
        _, e, said = assemble(inst, None, inst)
        check('verify: without it only sizes are compared', e is None and 'verified earlier' in said, said)
        _, e, said = assemble(inst, None, inst, True)
        check('verify: a damaged installed file is named', isinstance(e, ds.Fail) and 'packs/a.pkg' in str(e) and 'b.pkg' not in str(e)
              and not (inst / '.romfs_ok').exists(), e)
        (inst / 'system/files.toc').unlink()
        _, e, _ = assemble(inst, None, inst, True)
        check('verify: a missing one too', '2 of 3' in str(e) and 'files.toc' in str(e), e)
        with no_links_from(dump):
            _, e, _ = assemble(dump, None, inst, True)
        check('verify: the dump puts them right', e is None and content(inst) == FILES, e)
        _, e, said = assemble(inst, None, inst, True)
        check('verify: a good one passes, read in full', e is None and (inst / '.romfs_ok').exists() and 'verified earlier' not in said, said)


def nso(bid):
    return b'NSO0' + bytes(0x3C) + bytes.fromhex(bid) + bytes(0x100)


def test_exefs(t):
    good = {n: nso(b) for n, b in ds.MODULE_IDS.items()}
    npdm = b'META' + bytes(12) + b'ACI0' + bytes(12) + ds.TITLE_ID.to_bytes(8, 'little')

    def pick(change, upd=None):
        for d, files in (('base', {**good, 'main.npdm': npdm, **change}), ('upd', upd)):
            shutil.rmtree(t / 'x' / d, ignore_errors=True)
            for n, b in (files or {}).items():
                if b is not None:
                    write(t / 'x' / d / 'exefs' / n, b)
        r, e, _ = quiet(ds.pick_exefs, str(t / 'x/base'), str(t / 'x/upd') if upd else '')
        return r, str(e or '')
    check('exefs: complete', pick({})[0] == str(t / 'x/base/exefs'), pick({}))
    check('exefs: other files in the folder are no matter', pick({'game.xci': b'x', 'readme.txt': b'x'})[0])
    r, e = pick({'sdk': None}); check('exefs: no sdk', 'sdk is missing' in e, e)
    r, e = pick({'rtld': None, 'subsdk0': None}); check('exefs: two missing', 'rtld and subsdk0 are missing' in e, e)
    r, e = pick({'sdk': nso('AB' * 20)}); check('exefs: sdk of another version', 'The file sdk' in e and 'ABABABAB' in e, e)
    r, e = pick({'rtld': b'junk'}); check('exefs: a damaged rtld', 'The file rtld' in e and 'damaged' in e, e)
    r, e = pick({'subsdk9': nso('CD' * 20)}); check('exefs: a mod\'s module', 'subsdk9' in e and 'mod' in e, e)
    r, e = pick({'main': nso('EF' * 20), 'sdk': None}); check('exefs: the base game is still called that', 'not version 2.1.0' in e, e)
    r, e = pick({}, {**good, 'main.npdm': npdm, 'sdk': None})
    check('exefs: an incomplete update, a complete game folder: that one', r == str(t / 'x/base/exefs'), e)


def test_jobs(t):
    def jobs(cc, cores, mb):
        with patched(ds, memory_mb=lambda: mb), patched(os, cpu_count=lambda: cores):
            return quiet(ds.compile_jobs, cc)[0]
    check('jobs: this PC\'s memory is known', ds.memory_mb() > 1000, ds.memory_mb())
    check('jobs: GCC by memory', [jobs('gcc.exe', c, m) for c, m in ((24, 8192), (24, 4096), (4, 8192), (24, 32768), (24, 1000), (24, 0))]
          == [13, 4, 4, 24, 2, 24])
    check('jobs: Clang one per thread', jobs('clang.exe', 24, 4096) == 24)


def test_key(t):
    """object names: the compiler's version counts; objects of the bundled Clang 23.1.4, made before it did, stay good"""
    write(t / 'k/rt/cpu.h', b''); write(t / 'k/rt/cpu_helpers.c', b''); write(t / 'k/a.c', b'x')

    def run_cc(cmd, cc, cwd):
        write(Path(cwd) / cmd[-1], b'o')

    def name(cc, full, short):
        out = {'-dumpfullversion': full, '-dumpversion': short, '-dumpmachine': 'x86_64'}
        sr = types.SimpleNamespace(RT=str(t / 'k/rt'), run_cc=run_cc)
        with patched(subprocess, run=lambda cmd, **k: types.SimpleNamespace(stdout=out[cmd[1]], returncode=0)), patched(ds, WIN=True):
            old = sys.modules.get('switchrecomp'); sys.modules['switchrecomp'] = sr
            try:
                return os.path.basename(quiet(ds.compile_all, [str(t / 'k/a.c')], str(t / cc), str(t / 'k'), 1, 0, 1)[0][0])
            finally:
                sys.modules.pop('switchrecomp') if old is None else sys.modules.update(switchrecomp=old)
    check('key: Clang 23.1.4 as before', name('clang.exe', '', '23.1.4') == name('clang.exe', '', ''))
    check('key: another Clang is another key', name('clang.exe', '', '24.1.0') != name('clang.exe', '', ''))
    check('key: GCC as before', name('gcc.exe', '14.2.0', '14') != name('gcc.exe', '15.1.0', '15') and name('gcc.exe', '14.2.0', '14') == name('gcc.exe', '14.2.0', '9'))


def test_folder_name(t):
    """the real compile_all and link in a folder outside Windows' code page, with the compilers given"""
    import switchrecomp
    if not CCS or not ds.WIN:
        print('skip  folder name: Windows only, with --cc')
    for i, cc in enumerate(CCS if ds.WIN else []):
        b = t / 'ゲーム Ж' / str(i) / 'Metroid Dread_build'; tmp = t / 'ゲーム Ж/tmp'; tmp.mkdir(parents=True, exist_ok=True)
        files = [b / 'code_000.c', b / 'code_001.c']
        write(files[0], b'#include <stdio.h>\nint g(void); __declspec(dllexport) int f(void) { return g(); }\n'); write(files[1], b'int g(void) { return 7; }\n')
        new = b.parent / 'Metroid Dread_code.dll.new'
        with patched(os, environ={**os.environ, 'TMP': str(tmp), 'TEMP': str(tmp)}):
            def go():
                if ds.cc_name(cc) == 'GCC':
                    ds.plain_temp()
                objs = ds.compile_all([str(f) for f in files], cc, str(b), 2, 0, 1)
                if ds.cc_name(cc) == 'GCC' and not ds.ansi(str(new)):
                    ds.link_beside(objs, cc, str(b), str(new))
                else:
                    switchrecomp.link_module(objs, cc, str(new), True, ds.log)
            _, e, said = quiet(go)
        check('folder name: %s compiles and links there' % ds.cc_name(cc), e is None and new.is_file(), e)
        check('folder name: %s leaves nothing else' % ds.cc_name(cc), len(list(b.iterdir())) == 6 and not list(tmp.iterdir()), list(b.iterdir()))


def test_space(t):
    man = t / 'manifest2'; big = 3 * 2**30
    base, upd, dst = romfs(t / 's/base', {'a': b'a', 'c': b'c'}), romfs(t / 's/upd', {'b': b'b'}), t / 's/out'
    # the manifest says 3 GB a file: the space is asked for before any file is read, the made-up files then don't match
    man.write_text(''.join('%s\t%d\t%s\n' % (n, big, '0' * 40) for n in 'abc'), encoding='utf-8')
    Usage = namedtuple('Usage', 'total used free')

    def run(free, *nolink):
        with patched(ds, MANIFEST=str(man)), patched(ds.shutil, disk_usage=lambda p: Usage(0, 0, int(free * 2**30))), no_links_from(*nolink):
            return str(assemble(base, upd, dst)[1])
    short = 'Not enough free space'
    check('space: all linked needs no room for copies', short not in run(1.5))
    check('space: base copied (6 GB), update linked', short in run(6.9, base) and '7.0 GB needed' in run(6.9, base) and short not in run(7.1, base), run(6.9, base))
    check('space: update copied (3 GB), base linked', '4.0 GB needed' in run(3.9, upd) and short not in run(4.1, upd), run(3.9, upd))
    check('space: both copied', '10.0 GB needed' in run(9.9, base, upd) and short not in run(10.1, base, upd))
    check('space: no test link left', sorted(p.name for p in dst.iterdir()) == [], list(dst.iterdir()))
    f = t / 's/ro/x'; write(f, b'x'); os.chmod(f, 0o444); mode = f.stat().st_mode
    check('space: a read-only file is tried too and stays read-only', ds.can_link(str(f), str(dst)) and f.stat().st_mode == mode and not list(dst.iterdir()))
    os.chmod(f, 0o644)
    r, e, _ = quiet(lambda: patched_space(0.9)); check('space: 0.9 GB stops a rebuild', isinstance(e, ds.Fail))
    r, e, _ = quiet(lambda: patched_space(1.5)); check('space: 1.5 GB is enough for one', e is None, e)


def patched_space(free):
    with patched(ds.shutil, disk_usage=lambda p: namedtuple('U', 'free')(int(free * 2**30))):
        ds.check_space('.', ds.CODE_SPACE)


def test_rebuild(t):
    """main() with a stand-in translator and compiler: what is regenerated, recompiled and marked as done"""
    here, out = t / 'rec', t / 'inst'
    for n in ('a64.py', 'nxloader.py', 'switchrecomp.py', 'codegen.py', 'metroid_perf.py', 'runtime/cpu.h', 'runtime/cpu_helpers.c', 'linux/lx_compat.h',
              'gcc/Library/bin/gcc.exe'):
        write(here / n, n.encode())
    write(here / 'patches.json', b'{"format": 2, "files": {}}'); write(here / 'randovania.py', b'')
    data = out / 'Metroid Dread_data'; build = out / 'Metroid Dread_build'
    write(data / 'exefs/main', b'NSO0' + bytes(0x200)); write(data / 'exefs/main.npdm', b'META')
    calls = {'gen': 0, 'cc': []}
    version = {'code_002.c': b'#include "cpu.h"\n2\n'}

    def gen_module(prog, mods, npdm, bdir, name, n, say):
        calls['gen'] += 1
        src = {'module.c': b'm\n', 'code_000.c': b'#include "cpu.h"\n\nL_8006A60:\n', 'code_001.c': b'#include "cpu.h"\n1\n', **version}
        for f, d in src.items():
            write(Path(bdir) / f, d)
        return [os.path.join(bdir, f) for f in src]

    def run_cc(cmd, cc, cwd):
        src = cmd[cmd.index('-c') + 1]
        calls['cc'].append(src); write(Path(cwd) / cmd[-1], (Path(cwd) / src).read_bytes()); return None

    def link_module(objs, cc, dll, win, log):
        with open(dll, 'wb') as f:
            f.write(b''.join(open(o, 'rb').read() for o in objs)); f.truncate(50 * 2**20 + 1)
    fake = {'switchrecomp': types.SimpleNamespace(RT=str(here / 'runtime'), gen_module=gen_module, run_cc=run_cc, link_module=link_module),
            'nxloader': types.SimpleNamespace(load_program=lambda d: ([], None, None)),
            'codegen': types.SimpleNamespace(Program=lambda m, h: types.SimpleNamespace(analyze=lambda say: None)),
            'dread.randovania': types.SimpleNamespace(apply=lambda *a: None)}
    import dread

    def setup(*more):
        calls['cc'].clear(); calls['gen'] = 0; time.sleep(0.02)
        with patched(sys, argv=['dread_setup.py', '--out', str(out), '--base', str(data), '--jobs', '2', *more]):
            _, e, said = quiet(ds.main)
        return 0 if e is None else e.code, said
    old = {n: sys.modules.get(n) for n in fake}; sys.modules.update(fake)
    dread.randovania = fake['dread.randovania']   # "from dread import" looks here first
    env = {'CC': sys.executable}
    try:
        with patched(ds, HERE=str(here), PATCHES=str(here / 'patches.json'), RANDOVANIA=str(here / 'randovania.py'), LX_COMPAT=str(here / 'linux/lx_compat.h'),
                     pick_exefs=lambda b, u: str(data / 'exefs'), romfs_in=lambda f: str(data), assemble_romfs=lambda *a: calls.update(verify=a[-1])), \
                patched(os, environ={**os.environ, **env}):
            rc, said = setup()
            check('rebuild: first', rc == 0 and calls['gen'] == 1 and len(calls['cc']) == 4, said)
            rc, said = setup()
            check('rebuild: nothing changed: kept', rc == 0 and calls['gen'] == 0 and not calls['cc'], (calls, said[-300:]))
            for n in ('a64.py', 'nxloader.py', 'switchrecomp.py'):
                write(here / n, b'# a comment')
                rc, said = setup()
                check('rebuild: %s changed: translated again, no file compiled' % n, rc == 0 and calls['gen'] == 1 and not calls['cc'], calls)
            write(here / 'a64.py', b'# a fix'); version['code_002.c'] += b'fixed\n'
            rc, said = setup()
            check('rebuild: a fix that changes one file compiles that one', rc == 0 and calls['cc'] == ['code_002.c'], calls)
            mod = data / 'mods/Bad/mod.json'
            write(mod, b'{"hooks": [{"name": "x", "at": "0x8006A60"}, {"name": "y", "at": "0x9999"}]}')
            rc, said = setup()
            check('rebuild: a wrong hook stops it, naming the mod', rc == 2 and '"Bad"' in said, said[-300:])
            check('rebuild: and the code is not marked as done', not (build / '.generated').exists() and b'SWR_HOOK' not in (build / 'code_000.c').read_bytes())
            mod.unlink()
            rc, said = setup()
            check('rebuild: the mod removed: works again, nothing compiled', rc == 0 and calls['gen'] == 1 and not calls['cc'], (calls, said[-300:]))
            write(mod, b'{"title": "x",}')
            rc, said = setup()
            check('rebuild: a broken mod.json without hooks: goes on', rc == 0 and 'Warning: the mod "Bad"' in said and calls['gen'] == 0, said[-300:])
            mod.unlink()
            record = build / '.objects'; dll = next(out.glob('*_code.*'))
            obj = lambda n: next(build.glob(n + '.*.o'))
            code = lambda: dll.read_bytes()[:300].rstrip(b'\0')
            record.unlink()
            rc, said = setup()
            check('objects: an install without the record compiles nothing', rc == 0 and not calls['cc'] and len(record.read_text().splitlines()) == 4, calls)
            # the clock was 5 hours ahead when this object was made; then an update changes its C file
            for forget in (False, True):
                late = time.time() + 5 * 3600; os.utime(obj('code_002'), (late, late))
                if forget:
                    record.unlink()
                write(here / 'a64.py', b'# fix %d' % forget); version['code_002.c'] += b'again\n'
                rc, said = setup()
                check('objects: a changed file is compiled whatever the clock was%s' % (', no record yet' if forget else ''),
                      rc == 0 and calls['cc'] == ['code_002.c'] and code().count(b'again') == 1 + forget, (calls, code()))
            # an older version put back by Undo compiled an object without noting it
            write(obj('code_001'), b'old'); early = time.time() - 9e6; os.utime(obj('code_001'), (early, early))
            rc, said = setup()
            check('objects: one the record does not know as it is goes by its date', rc == 0 and calls['cc'] == ['code_001.c'], calls)
            write(record, b'junk\n\xff\xfe x y z\n')
            rc, said = setup()
            check('objects: a damaged record is no matter', rc == 0 and not calls['cc'], calls)

            write(build / 'code_000.c', b'damaged'); stray = build / 'code_009.0123456789.o'; write(stray, b'x')
            rc, said = setup('--verify')
            check('verify: all code is made again', rc == 0 and calls['gen'] == 1 and len(calls['cc']) == 4 and calls['verify'] is True and not stray.exists()
                  and b'damaged' not in code(), calls)
            rc, said = setup()
            check('verify: only when asked', rc == 0 and not calls['cc'] and calls['verify'] is False, calls)

            # a virus scanner holds a new file for a moment
            real = os.replace; held = {}

            def busy(s, d, n=2):
                held[d] = held.get(d, 0) + 1
                if held[d] <= n:
                    raise PermissionError(13, 'Permission denied')
                return real(s, d)
            write(here / 'a64.py', b'# fix 3'); version['code_002.c'] += b'more\n'
            with patched(os, replace=busy):
                rc, said = setup()
            check('in use: held for a moment: goes on', rc == 0 and calls['cc'] == ['code_002.c'] and held[str(dll)] == 3 and b'more' in code(), said[-300:])
            old_dll = dll.read_bytes()
            with patched(os, replace=lambda s, d: busy(s, d, 10**6) if d == str(dll) else real(s, d)):
                rc, said = setup()
            check('in use: held for good: says so, the old code stays', rc == 2 and 'close it' in said and dll.read_bytes() == old_dll, said[-300:])
            write(here / 'a64.py', b'# fix 4'); os.chmod(dll, 0o444)
            if not os.access(dll, os.W_OK):   # root on Linux writes anyway
                rc, said = setup()
                check('in use: said before translating and compiling', rc == 2 and 'close it' in said and not calls['gen'] and not calls['cc'], (calls, said[-300:]))
            os.chmod(dll, 0o644)
    finally:
        del dread.randovania
        for n, m in old.items():
            if m is None:
                sys.modules.pop(n, None)
            else:
                sys.modules[n] = m


with tempfile.TemporaryDirectory() as td:
    for fn in (test_mods, test_weave, test_romfs, test_verify, test_exefs, test_space, test_jobs, test_key, test_rebuild, test_folder_name):
        fn(Path(td))
print('%d failed' % fails if fails else 'PASS')
raise SystemExit(fails != 0)
