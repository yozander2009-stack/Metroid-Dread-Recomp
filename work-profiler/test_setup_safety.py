"""Setup's safety, offline and without game files (dread/dread_setup.py, dread/plugin_hooks.py): made-up mods, a made-up
RomFS and a stand-in translator and compiler.
Run: python -B work-profiler/test_setup_safety.py
"""
import contextlib, hashlib, io, json, os, sys, tempfile, time, types
from collections import namedtuple
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from dread import dread_setup as ds, plugin_hooks as ph

fails = 0


def check(name, cond, detail=''):
    global fails
    print(('ok    ' if cond else 'FAIL  ') + name + ('' if cond or not detail else ': %s' % (detail,)))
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


def assemble(base, upd, dst):
    return quiet(ds.assemble_romfs, str(base) if base else None, str(upd) if upd else None, str(dst), 0, 1)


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

    def run_cc(cmd, cc):
        calls['cc'].append(os.path.basename(cmd[cmd.index('-c') + 1])); write(Path(cmd[-1]), b'o'); return None

    def link_module(objs, cc, dll, win, log):
        with open(dll, 'wb') as f:
            f.write(b''.join(open(o, 'rb').read() for o in objs)); f.truncate(50 * 2**20 + 1)
    fake = {'switchrecomp': types.SimpleNamespace(RT=str(here / 'runtime'), gen_module=gen_module, run_cc=run_cc, link_module=link_module, check_writable=lambda p: None),
            'nxloader': types.SimpleNamespace(load_program=lambda d: ([], None, None)),
            'codegen': types.SimpleNamespace(Program=lambda m, h: types.SimpleNamespace(analyze=lambda say: None)),
            'dread.randovania': types.SimpleNamespace(apply=lambda *a: None)}
    import dread

    def setup():
        calls['cc'].clear(); calls['gen'] = 0; time.sleep(0.02)
        with patched(sys, argv=['dread_setup.py', '--out', str(out), '--base', str(data), '--jobs', '2']):
            _, e, said = quiet(ds.main)
        return 0 if e is None else e.code, said
    old = {n: sys.modules.get(n) for n in fake}; sys.modules.update(fake)
    dread.randovania = fake['dread.randovania']   # "from dread import" looks here first
    env = {'CC': sys.executable}
    try:
        with patched(ds, HERE=str(here), PATCHES=str(here / 'patches.json'), RANDOVANIA=str(here / 'randovania.py'), LX_COMPAT=str(here / 'linux/lx_compat.h'),
                     pick_exefs=lambda b, u: str(data / 'exefs'), romfs_in=lambda f: str(data), assemble_romfs=lambda *a: None), \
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
    finally:
        del dread.randovania
        for n, m in old.items():
            if m is None:
                sys.modules.pop(n, None)
            else:
                sys.modules[n] = m


with tempfile.TemporaryDirectory() as td:
    for fn in (test_mods, test_weave, test_romfs, test_space, test_rebuild):
        fn(Path(td))
print('%d failed' % fails if fails else 'PASS')
raise SystemExit(fails != 0)
