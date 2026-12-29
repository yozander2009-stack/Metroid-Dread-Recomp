"""Metroid Dread first-run setup, started by the game EXE (dread_ui/fe_sys.cpp setup_start).

Checks the player's own game files (v2.1.0 only), assembles the RomFS (base + update layered, then every file checked
against the 2.1.0 manifest), translates the ExeFS to C with SwitchRecomp, applies the verified Dread patches, compiles
with the bundled Clang (else GCC) and links Metroid Dread_code.dll next to the EXE.

Output protocol on stdout (one line each): '@@P <percent> <stage>|<detail>' progress, '@@E <message>' failure,
'@@W game' or '@@W update' just before it when the folder chosen for that is at fault,
'@@D' done; everything else is log. Every stage leaves a marker so a stopped or failed setup continues where it was.

Usage: dread_setup.py --out DIR --name "Metroid Dread" --base DIR [--update DIR] [--verify]
--verify ("Check game files and rebuild"): nothing done earlier is taken over: every RomFS file is read and compared, all
code is translated and compiled again.

On Linux (linux/setup_game.sh) the same steps give Metroid Dread_code.so, compiled with the system's gcc and with
linux/lx_compat.h force-included, so the patched (Windows) sources compile unchanged.
"""
import argparse, hashlib, json, os, shutil, stat, struct, subprocess, sys, threading, time
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
if not os.path.isfile(os.path.join(HERE, 'switchrecomp.py')):
    HERE = os.path.dirname(HERE)   # run from the repository's dread/, not from the release's recompiler folder
sys.path.insert(0, HERE)
WIN = sys.platform.startswith('win')
LX_COMPAT = os.path.join(HERE, 'linux', 'lx_compat.h')
TITLE_ID = 0x010093801237C000
BUILD_ID = '646761F643AFEBB379EDD5E6A5151AF2CEF93DC1'
VERSION = '2.1.0'
# the ExeFS's code modules and their build IDs (metroid_perf.py checks sdk and subsdk0 too; rtld: docs/companion-hook.md)
MODULE_IDS = {'main': BUILD_ID, 'rtld': '6F8B1226CC8CD958021D6BFD226EBF23F892AB9B', 'sdk': '2D369D9999E3E10E665106F840FFFF9BDAA0BB8E',
              'subsdk0': '507F19D1240D09D00992248E8A0FD77EBD784EB4'}
PATCHES = os.path.join(HERE, 'dread', 'dread_v210_patches.json')
RANDOVANIA = os.path.join(HERE, 'dread', 'randovania.py')
MANIFEST = os.path.join(HERE, 'dread', 'romfs_v210.manifest')
SETUP_FORMAT = 1


def hooked_mods(data):
    """mods whose mod.json declares guest hooks (dread/plugin_hooks.py), sorted, and their mod.json paths. The front end
    lists them the same way (a mod.json with "hooks" in it: fe.cpp hooked_mods_now) and rebuilds when the list changes
    (or when their hook points change: setup.ok "hooks", plugin_hooks.fingerprint)"""
    names, paths = [], []
    root = os.path.join(data, 'mods')
    if os.path.isdir(root):
        for n in sorted(os.listdir(root)):
            mj = os.path.join(root, n, 'mod.json')
            try:
                if os.path.isfile(mj) and b'"hooks"' in open(mj, 'rb').read():
                    names.append(n); paths.append(mj)
            except OSError:
                pass
    return names, paths


def recompiler_inputs(extra=()):
    """every file of the recompiler the game code is made from (not the compilers or Python), relative to HERE with '/',
    and its SHA-256. The front end compares them with what is installed now (fe.cpp code_patches_stale). extra: more
    files, stored relative to HERE too (mods' mod.json are not inputs: only their hook points count, setup.ok "hooks")"""
    rels = [n for n in os.listdir(HERE) if n.endswith('.py')]
    d = os.path.join(HERE, 'dread')
    if os.path.isdir(d):
        rels += ['dread/' + n for n in os.listdir(d) if n.endswith(('.py', '.json', '.manifest'))]
    rels += ['runtime/cpu.h', 'runtime/cpu_helpers.c', 'linux/lx_compat.h']
    rels += [os.path.relpath(p, HERE).replace(os.sep, '/') for p in extra]
    out = {}
    for r in sorted(rels):
        p = os.path.join(HERE, *r.split('/'))
        if os.path.isfile(p):
            with open(p, 'rb') as f:
                out[r] = hashlib.sha256(f.read()).hexdigest()
    return out


def P(pct, stage, detail=''):
    print('@@P %.1f %s|%s' % (pct, stage, detail), flush=True)


def log(s):
    print(s, flush=True)


class Fail(Exception):
    def __init__(self, msg, folder=None):   # folder: 'game' or 'update' when choosing another one can fix it
        super().__init__(msg)
        self.folder = folder


def again(fn, *a):
    """fn(*a), tried for 3 seconds: a virus scanner holds a file it has just seen written for a moment (Windows)"""
    end = time.time() + 3
    while True:
        try:
            return fn(*a)
        except PermissionError:
            if time.time() > end:
                raise
            time.sleep(0.2)


def in_use(path, e):
    return Fail('%s is in use or can\'t be written (%s). If the game is running, close it. Then try again.' % (path, e.strerror or e))


def check_free(path):
    """a running game locks its code (Windows): said before the minutes of compiling, not after them"""
    if os.path.exists(path):
        try:
            again(lambda: open(path, 'ab').close())
        except OSError as e:
            raise in_use(path, e)


def file_sha1(path):
    h = hashlib.sha1()
    with open(path, 'rb') as f:
        for blk in iter(lambda: f.read(1 << 20), b''):
            h.update(blk)
    return h.hexdigest()


# ------------------------------------------------------------------ ExeFS
def nso_build_id(path):
    with open(path, 'rb') as f:
        h = f.read(0x60)
    if len(h) < 0x60 or h[:4] != b'NSO0':
        return None
    return h[0x40:0x54].hex().upper()


def npdm_program_id(path):
    with open(path, 'rb') as f:
        d = f.read()
    if d[:4] != b'META':
        return None
    i = d.find(b'ACI0')
    return struct.unpack_from('<Q', d, i + 0x10)[0] if i >= 0 else None


def _is_exefs(c):
    return os.path.isfile(os.path.join(c, 'main')) and os.path.isfile(os.path.join(c, 'main.npdm'))


def _is_romfs(c):
    return os.path.isdir(os.path.join(c, 'system')) or os.path.isdir(os.path.join(c, 'packs')) or os.path.isfile(os.path.join(c, 'config.ini'))


def _below(folder, test, depth=3):
    """folders up to `depth` levels below `folder` (breadth first, so the shallowest wins) that pass `test`.
    Emulator dumps nest the files (dump/<title id>/romfs, a folder per title, ...)."""
    level = [folder]
    for _ in range(depth):
        nxt = []
        for d in level:
            try:
                subs = sorted(e.path for e in os.scandir(d) if e.is_dir())
            except OSError:
                continue
            for c in subs:
                if test(c):
                    return c
            nxt += subs
        level = nxt[:400]
    return None


def exefs_in(folder):
    """the ExeFS inside a chosen folder: the folder itself, its exefs/ (any case), or one a few levels down"""
    if not folder:
        return None
    for c in (folder, os.path.join(folder, 'exefs'), os.path.join(folder, 'ExeFS')):
        if _is_exefs(c):
            return c
    return _below(folder, _is_exefs)


def romfs_in(folder):
    if not folder:
        return None
    for c in (os.path.join(folder, 'romfs'), os.path.join(folder, 'RomFS'), folder):
        if _is_romfs(c):
            return c
    return (_below(folder, lambda c: os.path.basename(c).lower() == 'romfs' and _is_romfs(c))
            or _below(folder, _is_romfs))


def exefs_problem(ex):
    """what is wrong with the code modules in an ExeFS folder, None when it is the 2.1.0 one. Any difference shifts the
    addresses of the modules after it, and the game fixes then don't fit the translated code"""
    have = {n.lower(): os.path.join(ex, n) for n in os.listdir(ex) if os.path.isfile(os.path.join(ex, n))}
    missing = [m for m in MODULE_IDS if m not in have]
    if missing:
        return ('The ExeFS in %s is incomplete: %s missing. A complete one has main, main.npdm, rtld, sdk and subsdk0. Extract the '
                'whole ExeFS again.' % (ex, ' and '.join(missing) + (' is' if len(missing) == 1 else ' are')))
    for m, want in MODULE_IDS.items():
        bid = nso_build_id(have[m])
        if bid != want:
            return ('The file %s in %s is not the one of version %s (%s). Extract the ExeFS again from your copy with the 2.1.0 update '
                    'applied, all files together.' % (m, ex, VERSION, 'build ID %s...' % bid[:16] if bid else 'it is damaged or not a code file'))
    extra = sorted(n for n in have if n in EXEFS_FILES and n != 'main.npdm' and n not in MODULE_IDS)
    if extra:
        return ('The ExeFS in %s has a file version %s doesn\'t have (%s), most likely from a mod. Remove it from that folder, or '
                'extract the ExeFS again without mods.' % (ex, VERSION, ', '.join(extra)))
    return None


def pick_exefs(base, update):
    cands = [(update, 'update'), (base, 'game folder')] if update else [(base, 'game folder')]
    seen = []; problem = None; at = None
    for folder, what in cands:
        ex = exefs_in(folder)
        if not ex:
            continue
        pid = npdm_program_id(os.path.join(ex, 'main.npdm'))
        bid = nso_build_id(os.path.join(ex, 'main'))
        log('ExeFS in the %s: %s (program %s, build %s)' % (what, ex, ('%016X' % pid) if pid else '?', bid or 'not an NSO'))
        if pid is not None and pid != TITLE_ID:
            raise Fail('The %s is not Metroid Dread: its program ID is %016X (Metroid Dread is 010093801237C000). '
                       'This build compiles Metroid Dread only.' % (what, pid), 'update' if what == 'update' else 'game')
        if bid == BUILD_ID:
            p = exefs_problem(ex)
            if not p:
                return ex
            if not problem:
                problem, at = p, 'update' if what == 'update' else 'game'
            continue
        seen.append((what, bid))
    if problem:
        raise Fail(problem, at)
    if not seen:
        raise Fail('No ExeFS found (the files main and main.npdm, looked for up to 3 folders deep). A RomFS dump alone is not '
                   'enough: the game code is in the ExeFS, which is extracted separately. Extract both the ExeFS and the RomFS of '
                   'your copy with the 2.1.0 update applied, then choose the folder that holds them.', 'game')
    what, bid = seen[0]
    raise Fail('The %s has Metroid Dread, but not version %s (its main has build ID %s). '
               'Most likely this is the base game: also choose the extracted 2.1.0 update as "Update folder", or extract the game '
               'with the update applied, which gives the 2.1.0 ExeFS.'
               % (what, VERSION, (bid or 'unknown')[:16] + '...'), 'game')


EXEFS_FILES = {'main', 'main.npdm', 'rtld', 'sdk'} | {'subsdk%d' % i for i in range(10)}


def copy_exefs(exefs, dst):
    """only the ExeFS's own files: the folder can be shared with the RomFS and other dumps (a roms folder with
    .xci / .nsp files of several GB), which must not be copied"""
    n = 0
    for name in os.listdir(exefs):
        s = os.path.join(exefs, name)
        if name.lower() in EXEFS_FILES and os.path.isfile(s):
            shutil.copyfile(s, os.path.join(dst, name.lower()))
            n += 1
    log('ExeFS: %d files copied (%s)' % (n, ', '.join(sorted(f for f in os.listdir(dst)))))


# ------------------------------------------------------------------ RomFS
def load_manifest():
    rows = []
    with open(MANIFEST, 'r', encoding='utf-8') as f:
        for ln in f:
            if ln.startswith('#') or not ln.strip():
                continue
            p, s, h = ln.rstrip('\n').split('\t')
            rows.append((p, int(s), h))
    return rows


def same_file(a, b):
    try:
        return os.path.samefile(a, b)
    except OSError:   # one of them doesn't exist
        return False


def toc_problem(dst, rows):
    """#86: the game parses system/files.toc first at boot, and an unreadable or damaged copy crashes it. A RomFS
    checked earlier is otherwise only checked by size: read this one file (1.4 MB) every time. None when it is fine"""
    want = [h for p, s, h in rows if p == 'system/files.toc']
    if not want:
        return None
    try:
        with open(os.path.join(dst, 'system', 'files.toc'), 'rb') as f:
            data = f.read()
    except OSError as e:
        return "can't be read (%s)" % (e.strerror or e)
    if hashlib.sha1(data).hexdigest() != want[0]:
        return 'is damaged (it differs from the %s file list)' % VERSION
    return None


CODE_SPACE = 2**30   # generated C 401 MB, objects 200-240 MB, the game code twice while linking 345 MB (MEASURED)


def check_space(folder, need):
    free = shutil.disk_usage(folder).free
    if free < need:
        raise Fail('Not enough free space on the drive of %s: %.1f GB free, about %.1f GB needed.' % (folder, free / 2**30, need / 2**30))


def can_link(src, dst):
    """whether src's drive gives hard links in the folder dst, tried with a real one: the same drive letter is not
    enough (exFAT and FAT32 have none, a folder can be another drive)"""
    t = os.path.join(dst, '.link_test')
    try:
        if os.path.lexists(t):
            os.remove(t)
        os.link(src, t)
    except OSError:
        return False
    try:
        os.remove(t)
    except OSError:   # Windows: a read-only file; the attribute is the player's file's too, so it is put back
        mode = os.stat(src).st_mode
        os.chmod(t, stat.S_IWRITE | stat.S_IREAD)
        os.remove(t)
        os.chmod(src, mode)
    return True


def own_copy(path, size):
    """a file of an earlier, stopped setup that a new copy only replaces (a link's space isn't freed)"""
    try:
        st = os.stat(path)
    except OSError:
        return False
    return st.st_size == size and st.st_nlink == 1


def some_of(bad):
    """a few names for the message; all of them go into the log"""
    for p in bad:
        log('  bad: %s' % p)
    return ', '.join(bad[:3]) + (' and %d more, all named in the log' % (len(bad) - 3) if len(bad) > 3 else '')


def verify_installed(rows, dst, pct0, pct1):
    """--verify: the files of an installed RomFS that are missing, unreadable or not the 2.1.0 ones, read in full"""
    total = sum(s for p, s, h in rows) or 1
    done = 0; bad = []; last = 0
    for p, s, h in rows:
        f = os.path.join(dst, p.replace('/', os.sep))
        try:
            if os.path.getsize(f) != s or file_sha1(f) != h:
                bad.append(p)
        except OSError:
            bad.append(p)
        done += s
        now = time.time()
        if now - last > 0.25:
            last = now
            P(pct0 + (pct1 - pct0) * done / total, 'Game data', '%.1f of %.1f GB checked' % (done / 2**30, total / 2**30))
    return bad


def assemble_romfs(base_romfs, upd_romfs, dst, pct0, pct1, verify=False):
    rows = load_manifest()
    mhash = hashlib.sha1(open(MANIFEST, 'rb').read()).hexdigest()
    marker = os.path.join(dst, '.romfs_ok')
    if verify and os.path.isfile(marker):
        os.remove(marker)   # read every file, whatever an earlier setup found
    if os.path.isfile(marker) and open(marker).read().strip() == mhash:
        missing = [p for p, s, h in rows if os.path.getsize(os.path.join(dst, p)) != s] if all(os.path.isfile(os.path.join(dst, p)) for p, s, h in rows) else ['x']
        toc = None if missing else toc_problem(dst, rows)
        if not missing and not toc:
            log('RomFS already in place and verified earlier: kept')
            P(pct1, 'Game data', 'already verified')
            return
        if toc:
            log('RomFS: system/files.toc %s: checking the RomFS again' % toc)
    if base_romfs and not upd_romfs and os.path.isdir(dst) and os.path.samefile(base_romfs, dst):
        # a rebuild after an update (the front end passes the game's own _data folder): check in place, never copy a
        # file onto itself
        log('RomFS: checking the installed files in place')
        bad = verify_installed(rows, dst, pct0, pct1) if verify else [p for p, s, h in rows if not os.path.isfile(os.path.join(dst, p)) or os.path.getsize(os.path.join(dst, p)) != s]
        if bad:
            raise Fail('%d of %d installed RomFS files are missing, damaged or changed: %s. Run setup again with the folder of your own '
                       'copy of the game: it puts them right.' % (len(bad), len(rows), some_of(bad)), 'game')
        toc = toc_problem(dst, rows)
        if toc:
            raise Fail('The installed RomFS file system/files.toc %s, so the game would crash at start. Copy the RomFS of your '
                       'own copy of the game again and run setup with that folder. If the folder came from another drive or '
                       'PC, check that your user account may read it (on Windows: the folder\'s Properties > Security).' % toc, 'game')
        with open(marker, 'w') as f:
            f.write(mhash)
        P(pct1, 'Game data', 'checked')
        return
    # choose a source for every file: the update's when it has it, else the base game's
    src = {}; missing = []; from_update = set()
    for p, s, h in rows:
        rel = p.replace('/', os.sep)
        u = os.path.join(upd_romfs, rel) if upd_romfs else None
        b = os.path.join(base_romfs, rel) if base_romfs else None
        if u and os.path.isfile(u):
            src[p] = u; from_update.add(p)
        elif b and os.path.isfile(b):
            src[p] = b
        else:
            missing.append(p)
    if missing:
        hint = ''
        if upd_romfs and not base_romfs:
            hint = ' An update RomFS on its own only has the changed files: also choose the base game folder.'
        elif base_romfs and not upd_romfs:
            hint = (' Files only the 2.1.0 update adds are missing: choose the extracted update as "Update folder", or extract a RomFS with the '
                    'update applied (an emulator\'s "Extract RomFS" with the update installed does this).')
        raise Fail('The RomFS is incomplete: %d of %d files of version %s are missing (for example %s).%s'
                   % (len(missing), len(rows), VERSION, ', '.join(missing[:3]), hint), 'game')
    if upd_romfs:
        log('RomFS: %d files from the update, %d from the base game' % (len(from_update), len(rows) - len(from_update)))
    total = sum(s for p, s, h in rows) or 1
    os.makedirs(dst, exist_ok=True)
    # linked or copied, for the update's files and the base game's: they can be on different drives
    links = {up: can_link(src[one], dst) for up, one in {(p in from_update): p for p in src}.items()}
    ncopy = sum(not links[p in from_update] for p in src)
    copies = [s for p, s, h in rows if not links[p in from_update] and not own_copy(os.path.join(dst, p.replace('/', os.sep)), s)]
    log('RomFS: hard-linking %d and copying %d files (%.2f GB, %.2f GB of it new copies) into %s, checking each against the %s file list'
        % (len(rows) - ncopy, ncopy, total / 2**30, sum(copies) / 2**30, dst, VERSION))
    if copies:
        check_space(dst, sum(copies) + CODE_SPACE)
    done = 0; bad = []; t0 = time.time(); last = 0
    for p, s, h in rows:
        s_path = src[p]; d_path = os.path.join(dst, p.replace('/', os.sep))
        link = links[p in from_update]
        if os.path.getsize(s_path) != s:
            bad.append(p); continue
        sh = hashlib.sha1()
        os.makedirs(os.path.dirname(d_path), exist_ok=True)
        here = same_file(s_path, d_path)   # the chosen file is the installed one (or already linked): only checked
        tmp = d_path + '.part'
        if not here and os.path.lexists(tmp):
            os.remove(tmp)   # left by a stopped setup; it can be a link to the player's file, so never written into
        if link or here:
            with open(s_path, 'rb') as f:
                for blk in iter(lambda: f.read(1 << 20), b''):
                    sh.update(blk)
            if sh.hexdigest() == h and not here:
                try:
                    os.link(s_path, tmp)
                except OSError:
                    shutil.copyfile(s_path, tmp)
                again(os.replace, tmp, d_path)
        else:
            with open(s_path, 'rb') as f, open(tmp, 'wb') as o:
                for blk in iter(lambda: f.read(1 << 20), b''):
                    sh.update(blk); o.write(blk)
            if sh.hexdigest() == h:
                again(os.replace, tmp, d_path)
            else:
                os.remove(tmp)
        if sh.hexdigest() != h:
            bad.append(p)
        done += s
        now = time.time()
        if now - last > 0.25:
            last = now
            P(pct0 + (pct1 - pct0) * done / total, 'Game data', '%.1f of %.1f GB checked' % (done / 2**30, total / 2**30))
    if bad:
        raise Fail('%d RomFS files are not the %s versions: %s. The RomFS may be modified, damaged, from another version, '
                   'or an update RomFS extracted without its base game (an unmerged patch). Extract it again with the update merged '
                   '(an emulator\'s "Extract RomFS" with the update installed does this).' % (len(bad), VERSION, some_of(bad)), 'game')
    with open(marker, 'w') as f:
        f.write(mhash)
    log('RomFS: all %d files match version %s (%.0f s)' % (len(rows), VERSION, time.time() - t0))


# ------------------------------------------------------------------ code
def apply_patches(build):
    """dread_v210_patches.json, format 2 (dread/make_patches.py): per generated file the SHA-256 of the codegen output it
    expects and of the result, and hunks [first_line, end_line, lines] replacing those lines. No generated code is stored:
    the codegen output is deterministic for the verified 2.1.0 ExeFS, and the hashes check it before and after.
    Returns the guest functions the patches change (addresses), for plugin_hooks.apply"""
    with open(PATCHES, 'r', encoding='utf-8') as f:
        patches = json.load(f)
    if patches.get('format') != 2:
        raise Fail('dread_v210_patches.json is not in the expected format (2).')
    n = 0
    changed = set()
    from dread import plugin_hooks

    def note(text, hunks):   # the hunks' lines in the patched text
        at = [0]
        for line in text.split('\n'):
            at.append(at[-1] + len(line) + 1)
        off, spans = 0, []
        for first, end, add in sorted(hunks, key=lambda h: h[0]):
            a = first + off
            spans.append((at[a], at[min(a + max(len(add), 1), len(at) - 1)]))
            off += len(add) - (end - first)
        changed.update(plugin_hooks.functions(text, spans))

    for name, spec in patches['files'].items():
        path = os.path.join(build, name)
        raw = open(path, 'rb').read().decode('latin-1')
        crlf = '\r\n' in raw
        text = raw.replace('\r\n', '\n')
        have = hashlib.sha256(text.encode('latin-1')).hexdigest()
        if have == spec['result']:
            note(text, spec['hunks'])
            continue   # already applied (a resumed setup)
        if have != spec['pristine']:
            raise Fail('The generated code does not match the verified %s build (%s). Delete the folder "%s" and run setup again.'
                       % (VERSION, name, build))
        lines = text.split('\n')
        for first, end, add in sorted(spec['hunks'], key=lambda h: h[0], reverse=True):
            lines[first:end] = add
            n += 1
        text = '\n'.join(lines)
        if hashlib.sha256(text.encode('latin-1')).hexdigest() != spec['result']:
            raise Fail('Patching %s did not give the verified %s result.' % (name, VERSION))
        note(text, spec['hunks'])
        if crlf:
            text = text.replace('\n', '\r\n')
        with open(path, 'wb') as f:
            f.write(text.encode('latin-1'))
    log('Applied %d verified Metroid Dread %s patches (memcpy, texture rows, zlib, 60 FPS scenes, vector growth)' % (n, VERSION))
    return changed


def main():
    # #89: the Play screen reads this output as UTF-8; Windows' default console code page also stopped setup with an
    # exception on a folder name it can't spell
    for st in (sys.stdout, sys.stderr):
        try: st.reconfigure(encoding='utf-8', errors='replace')
        except (AttributeError, ValueError): pass
    ap = argparse.ArgumentParser()

    ap.add_argument('--out', required=True); ap.add_argument('--name', default='Metroid Dread')
    ap.add_argument('--base', required=True); ap.add_argument('--update', default='')
    ap.add_argument('--jobs', type=int); ap.add_argument('--verify', action='store_true')
    a = ap.parse_args()
    out, name = os.path.abspath(a.out), a.name
    data = os.path.join(out, name + '_data'); build = os.path.join(out, name + '_build')
    dll = os.path.join(out, name + ('_code.dll' if WIN else '_code.so'))
    log('Metroid Dread setup (format %d) - SwitchRecomp by MZ Labs; use only your own copy of the game.' % SETUP_FORMAT)
    log('Game folder: %s' % a.base)
    if a.update:
        log('Update folder: %s' % a.update)
    try:
        P(0.5, 'Checking game files', 'ExeFS')
        if not os.path.isdir(a.base):
            raise Fail('The game folder does not exist: %s' % a.base, 'game')
        if a.update and not os.path.isdir(a.update):
            raise Fail('The update folder does not exist: %s' % a.update, 'update')
        exefs = pick_exefs(a.base, a.update)
        base_romfs = romfs_in(a.base)
        upd_romfs = romfs_in(a.update) if a.update else None
        if upd_romfs and base_romfs and os.path.samefile(upd_romfs, base_romfs):
            upd_romfs = None
        if not base_romfs and not upd_romfs:
            raise Fail('No RomFS found. The game folder should contain a "romfs" folder (with system, packs, textures...).', 'game')
        log('RomFS: base %s, update %s' % (base_romfs or '-', upd_romfs or '-'))
        check_space(out, CODE_SPACE)   # assemble_romfs asks for more when RomFS files have to be copied
        check_free(dll)
        P(2, 'Checking game files', 'Metroid Dread %s' % VERSION)

        assemble_romfs(base_romfs, upd_romfs, os.path.join(data, 'romfs'), 2, 22, a.verify)

        ex_dst = os.path.join(data, 'exefs'); os.makedirs(ex_dst, exist_ok=True)
        if os.path.samefile(exefs, ex_dst):
            log('ExeFS: the installed copy is used (rebuild)')
        else:
            copy_exefs(exefs, ex_dst)
            p = exefs_problem(ex_dst)   # a module left there earlier would be translated too
            if p:
                raise Fail(p)
        P(23, 'Translating the game code', 'loading')

        import switchrecomp, nxloader, codegen   # the SwitchRecomp translator, bundled next to this script
        from dread import plugin_hooks
        try:
            hooks = plugin_hooks.collect(data, log)
        except plugin_hooks.HookError as e:
            raise Fail(str(e))
        gen_marker = os.path.join(build, '.generated')
        if a.verify and os.path.isdir(build):
            for f in os.listdir(build):
                if f == '.generated' or f.endswith('.o'):
                    os.remove(os.path.join(build, f))
        made_from = objects_made_from(build)   # before the C files change
        gen_key = hashlib.sha1(open(os.path.join(ex_dst, 'main'), 'rb').read()[:0x100] + open(PATCHES, 'rb').read()
                               + open(os.path.join(HERE, 'codegen.py'), 'rb').read() + open(os.path.join(HERE, 'metroid_perf.py'), 'rb').read()
                               + open(RANDOVANIA, 'rb').read()
                               # the rest of the translator: decoder, loader, module writer
                               + b''.join(open(os.path.join(HERE, n), 'rb').read() for n in ('a64.py', 'nxloader.py', 'switchrecomp.py'))
                               # hooks only when a mod has some: without, the key (and the code) stay as before plugins
                               + ((open(plugin_hooks.__file__, 'rb').read() + plugin_hooks.key(hooks)) if hooks else b'')).hexdigest()
        if os.path.isfile(gen_marker) and open(gen_marker).read().strip() == gen_key:
            log('Generated code already in place: kept')
            files = sorted(os.path.join(build, f) for f in os.listdir(build) if f.startswith('code_') and f.endswith('.c'))
            files.insert(0, os.path.join(build, 'module.c'))
        else:
            # regenerating (new patches or translator after an update): remember each file's content, so a file that
            # comes out the same keeps its date and its compiled object is reused; only changed files are compiled (this
            # version goes by the content, an older one that Undo puts back by the date)
            before = {}
            if os.path.isfile(gen_marker):
                os.remove(gen_marker)   # half-changed code must not count as done if this stops before the end
            if os.path.isdir(build):
                for f in os.listdir(build):
                    if f.endswith('.c'):
                        fp = os.path.join(build, f)
                        before[f] = (hashlib.sha1(open(fp, 'rb').read()).hexdigest(), os.stat(fp).st_mtime_ns)

            def keep_dates():
                kept = 0
                for f, (h, mt) in before.items():
                    fp = os.path.join(build, f)
                    if os.path.isfile(fp) and hashlib.sha1(open(fp, 'rb').read()).hexdigest() == h:
                        os.utime(fp, ns=(mt, mt)); kept += 1
                return kept
            mods, npdm, _ = nxloader.load_program(data)
            for m in mods:
                log('  %-8s %010X  code %.1f MB' % (m.name, m.base, m.text[1] / 1048576.0))
            prog = codegen.Program(mods, [])   # no hints: the verified build was generated without them
            state = {'p': 23.0}

            def say(msg):
                log(msg)
                if 'C generated:' in msg:
                    try:
                        k, n = msg.split('C generated:')[1].split('chunks')[0].strip().split('/')
                        state['p'] = 26 + 4 * int(k) / int(n)
                    except ValueError:
                        pass
                    P(state['p'], 'Translating the game code', msg.strip())
                elif msg.startswith('Functions'):
                    P(25.5, 'Translating the game code', msg.strip())
            P(23.5, 'Translating the game code', 'analysing 7 million instructions')
            prog.analyze(say)
            os.makedirs(build, exist_ok=True)
            files = switchrecomp.gen_module(prog, mods, npdm, build, name, 30000, say)
            P(30, 'Applying Metroid Dread fixes', '')
            patched = apply_patches(build)
            from dread import randovania
            randovania.apply(prog, build, files)
            try:
                plugin_hooks.apply(build, files, hooks, log, patched)
            except plugin_hooks.HookError as e:
                keep_dates()   # no hook was written: the next try, without the mod, reuses the compiled objects
                raise Fail(str(e))
            kept = keep_dates()
            if before:
                log('Regenerated: %d of %d files unchanged (their compiled objects are reused)' % (kept, len(files)))
            with open(gen_marker, 'w') as f:
                f.write(gen_key)
        # Clang when it is bundled (recompiler/clang: llvm-mingw on Windows, an LLVM build on Linux), else GCC. MEASURED
        # 2026-11-07: the game code from Clang ran ~6% faster in effect-heavy scenes on the PC, no slower on the Steam
        # Deck, and compiled about 2x (Deck) to 4x (PC, per core) faster. SWR_SETUP_GCC=1 = GCC even when Clang is there
        use_gcc = os.environ.get('SWR_SETUP_GCC') == '1'
        if WIN:
            cl = os.path.join(HERE, 'clang', 'bin', 'clang.exe')
            cc = cl if os.path.isfile(cl) and not use_gcc else None
            if cc:   # a compiler package an update stopped half way (a DLL missing): GCC builds instead
                try:
                    ok = subprocess.run([cl, '--version'], capture_output=True, timeout=60,
                                        creationflags=0x08000000).returncode == 0   # CREATE_NO_WINDOW
                except Exception:
                    ok = False
                if not ok:
                    log('The bundled Clang does not start: compiling with GCC instead.')
                    cc = None
            if not cc:
                cc = os.path.join(HERE, 'gcc', 'Library', 'bin', 'gcc.exe')   # always the bundled one, never a gcc on PATH
                cc = cc if os.path.isfile(cc) else None
            if not cc:
                raise Fail('The bundled compiler is missing (recompiler\\clang or recompiler\\gcc). Extract the release again.')
        else:
            # $CC, else the Clang or GCC bundled next to this script (the AppImage's recompiler/), else the system's
            cc = shutil.which(os.environ['CC']) if os.environ.get('CC') else None
            cl = os.path.join(HERE, 'clang', 'bin', 'clang')
            if not cc and not use_gcc and os.path.isfile(cl):
                # it needs libstdc++ from GCC 12 or newer on the system: when it can't start, the bundled GCC builds
                try:
                    ok = subprocess.run([cl, '--version'], capture_output=True, timeout=60).returncode == 0
                except Exception:
                    ok = False
                if ok: cc = cl
                else: log('The bundled Clang does not run on this system: compiling with GCC instead.')
            for n in ('gcc', 'x86_64-buildroot-linux-gnu-gcc'):
                if not cc and os.path.isfile(os.path.join(HERE, 'gcc', 'bin', n)):
                    cc = os.path.join(HERE, 'gcc', 'bin', n)
            cc = cc or shutil.which('gcc')
            if not cc:
                raise Fail('gcc not found. Install it first (bash linux/install_deps.sh).')
            if not os.path.isfile(LX_COMPAT):
                raise Fail('linux/lx_compat.h is missing next to the recompiler.')
        log('Compiler: %s (%s)' % (cc_name(cc), cc))
        P(31, 'Compiling the game with ' + cc_name(cc), '0 of %d files' % len(files))
        jobs = a.jobs or compile_jobs(cc)
        if WIN and cc_name(cc) == 'GCC':
            plain_temp()
        objs = compile_all(files, cc, build, jobs, 31, 96, made_from)
        P(96, 'Linking', os.path.basename(dll))
        check_free(dll)
        # linked to a new file, then put in place in one step: a setup stopped while linking (power, Task Manager) leaves
        # the previous game code whole, never half a DLL
        new = dll + '.new'
        if os.path.exists(new): os.remove(new)
        if WIN and cc_name(cc) == 'GCC' and not ansi(new):
            link_beside(objs, cc, build, new)
        else:
            switchrecomp.link_module(objs, cc, new, WIN, log)
        if not os.path.isfile(new) or os.path.getsize(new) < 50 * 2**20:
            raise Fail('Linking produced no usable game code.')
        try:
            again(os.replace, new, dll)
        except PermissionError as e:
            raise in_use(dll, e)
        ok = {'game': 'Metroid Dread', 'title_id': '%016X' % TITLE_ID, 'version': VERSION, 'build_id': BUILD_ID,
              'format': SETUP_FORMAT, 'date': time.strftime('%Y-%m-%d %H:%M:%S'),
              'dll_sha256': hashlib.sha256(open(dll, 'rb').read()).hexdigest(), 'dll_size': os.path.getsize(dll),
              # the front end rebuilds when the recompiler's patches differ (a newer package unpacked by hand)
              'patches_sha256': hashlib.sha256(open(PATCHES, 'rb').read()).hexdigest(),
              # and when any file the game code is made from differs (fe_update*.cpp code_stale): an update, a package
              # unpacked over this one, an update stopped half way. Missing in setup.ok files of 0.6.0 and older
              'inputs': recompiler_inputs(),
              # plugin mods with guest hooks woven into this code (fe.cpp hooked_mods_now)
              'hooked_mods': ','.join(hooked_mods(data)[0]),
              # and the hook points themselves (only these: a mod's other mod.json changes need no rebuild)
              'hooks': plugin_hooks.fingerprint(hooks)}
        tmp = os.path.join(data, 'setup.ok.tmp')
        with open(tmp, 'w') as f:
            json.dump(ok, f, indent=1)
        again(os.replace, tmp, os.path.join(data, 'setup.ok'))
        P(100, 'Done', '')
        log('Setup complete.')
        print('@@D', flush=True)
    except Fail as e:
        if e.folder:
            print('@@W ' + e.folder, flush=True)
        print('@@E ' + str(e), flush=True); sys.exit(2)
    except SystemExit as e:   # switchrecomp reports compiler and linker errors this way
        if e.code not in (None, 0):
            msg = str(e.code)
            log(msg)
            first = msg.strip().splitlines()[0] if msg.strip() else 'unknown error'
            print('@@E ' + ('The compiler stopped: %s (full message in the log)' % first[:300]), flush=True)
            sys.exit(3)
        raise
    except Exception as e:
        import traceback; traceback.print_exc(file=sys.stdout)
        print('@@E Unexpected error: %s' % e, flush=True); sys.exit(4)


def cc_name(cc):
    """'Clang' or 'GCC', for the progress line and the log"""
    return 'Clang' if 'clang' in os.path.basename(cc).lower() else 'GCC'


def ansi(path):
    """whether Windows' system code page can spell a path. The bundled GCC's assembler and linker can't write to one it
    can't, given in full (MEASURED with 14.2 and 16.2); a plain name in the current folder works, and Clang takes any"""
    try:
        path.encode('mbcs')
        return True
    except UnicodeEncodeError:
        return False


def plain_temp():
    """GCC's temporary files, when the user name in TEMP is such a name: its short form (USER~1), else Windows' own Temp"""
    import ctypes
    for k in ('TMPDIR', 'TMP', 'TEMP'):
        v = os.environ.get(k)
        if v and not ansi(v):
            b = ctypes.create_unicode_buffer(1024)
            n = ctypes.windll.kernel32.GetShortPathNameW(v, b, len(b))
            os.environ[k] = b.value if 0 < n < len(b) and ansi(b.value) else os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'Temp')
            log('Temporary files of the compiler: %s' % os.environ[k])


def link_beside(objs, cc, build, new):
    """switchrecomp.link_module for a folder GCC can't write to by its full name: linked in the build folder under a plain
    name, then moved"""
    import switchrecomp
    with open(os.path.join(build, 'objects.rsp'), 'w') as f:
        f.write(''.join('"%s"\n' % os.path.basename(o) for o in objs))
    err = switchrecomp.run_cc([cc, '-shared', '-o', 'code.new', '@objects.rsp', '-static-libgcc'], cc, cwd=build)
    if err:
        raise SystemExit('Linking failed:\n' + err[-4000:])
    again(os.replace, os.path.join(build, 'code.new'), new)


def memory_mb():
    """the PC's memory in MB, 0 when unknown"""
    try:
        if not WIN:
            return os.sysconf('SC_PAGE_SIZE') * os.sysconf('SC_PHYS_PAGES') >> 20
        import ctypes
        m = (ctypes.c_ulonglong * 8)()   # MEMORYSTATUSEX: dwLength and dwMemoryLoad, then ullTotalPhys
        ctypes.cast(m, ctypes.POINTER(ctypes.c_uint32))[0] = 64
        return m[1] >> 20 if ctypes.windll.kernel32.GlobalMemoryStatusEx(m) else 0
    except Exception:
        return 0


def compile_jobs(cc):
    """files compiled at once: one per CPU thread. GCC takes up to 480 MB for one (Clang 146 MB, MEASURED), so a PC with
    many threads and little memory would run out of it"""
    jobs = os.cpu_count() or 4; mb = memory_mb()
    if cc_name(cc) == 'GCC' and mb:
        most = max(2, (mb - 2048) // 450)
        if jobs > most:
            log('Compiling %d files at once instead of %d (%d MB of memory)' % (most, jobs, mb))
            jobs = most
    return jobs


RECORD = '.objects'   # in the build folder: "<object> <SHA-1 of the C file it was made from> <its size> <its date>" per line


def objects_made_from(build):
    """{object: SHA-1 of its C file}. Dates alone could keep an old object after the PC's clock was changed. Read before
    the C files are written anew. An object the record doesn't know as it is now (made by an older version of this
    script, which kept none) is taken over by its date once"""
    if not os.path.isdir(build):
        return {}
    known = {}; lines = []; out = {}; sha = {}
    try:
        with open(os.path.join(build, RECORD), encoding='ascii', errors='replace') as f:
            for ln in f:
                w = ln.split()
                if len(w) == 4:
                    known[w[0]] = w[1:]
    except OSError:
        pass
    for n in sorted(os.listdir(build)):
        if not n.endswith('.o'):
            continue
        st = os.stat(os.path.join(build, n)); c = os.path.join(build, n.split('.')[0] + '.c')
        h, *now = known.get(n, (None,))
        if now != [str(st.st_size), str(st.st_mtime_ns)]:
            if not os.path.isfile(c) or st.st_mtime < os.path.getmtime(c):
                continue
            if c not in sha:
                sha[c] = file_sha1(c)
            h = sha[c]
        out[n] = h; lines.append('%s %s %d %d\n' % (n, h, st.st_size, st.st_mtime_ns))
    try:
        with open(os.path.join(build, RECORD + '.tmp'), 'w') as f:
            f.writelines(lines)
        again(os.replace, os.path.join(build, RECORD + '.tmp'), os.path.join(build, RECORD))
    except OSError as e:   # without it the next setup goes by the dates again
        log('Could not write %s: %s' % (RECORD, e))
    return out


def compile_all(files, cc, build, jobs, p0, p1, made_from=None):
    """switchrecomp.compile_all with a progress line per file (same flags; objects are reused across setups)"""
    import switchrecomp, subprocess
    if made_from is None:
        made_from = objects_made_from(build)
    cc = os.path.abspath(cc)   # it runs in the build folder
    flags = ['-O2', '-fno-strict-aliasing', '-fwrapv', '-w', '-I', switchrecomp.RT, '-foptimize-sibling-calls', '-fno-semantic-interposition']
    if not WIN:
        flags += ['-fPIC', '-fvisibility=hidden', '-include', LX_COMPAT]
        if os.environ.get('SWR_CFLAGS'):
            flags += os.environ['SWR_CFLAGS'].split()   # e.g. -march=native, or -march=znver2 for a Steam Deck
    # The objects' key: the compiler by what it is (version, target), the flags with this install's own folders taken
    # out, and the contents of the headers they name. With paths in it, an AppImage (mounted at a new /tmp/.mount_*
    # folder each run) or a moved install recompiled the whole game at every rebuild (~25 min on a Steam Deck)
    def ident(args):
        try: return subprocess.run([cc] + args, capture_output=True, text=True, timeout=30).stdout.strip()
        except Exception: return cc
    ver = ident(['-dumpfullversion']) or ident(['-dumpversion'])   # Clang only knows the second
    if ver == '23.1.4' and cc_name(cc) == 'Clang':
        ver = ''   # the first bundled Clang's objects were made without a version in the key: they stay good
    cc_id = '%s %s %s' % (os.path.basename(cc), ver, ident(['-dumpmachine']))
    roots = sorted({switchrecomp.RT} | ({os.path.dirname(LX_COMPAT)} if not WIN else set()), key=len, reverse=True)
    def stable(f):
        for r in roots: f = f.replace(r, '<R>')
        return f
    with open(os.path.join(switchrecomp.RT, 'cpu.h'), 'rb') as f1, open(os.path.join(switchrecomp.RT, 'cpu_helpers.c'), 'rb') as f2:
        key = '|'.join([cc_id] + [stable(f) for f in flags]) + '|' + f1.read().decode('latin1') + '|' + f2.read().decode('latin1')
    if not WIN:
        with open(LX_COMPAT, 'rb') as f3: key += '|' + f3.read().decode('latin1')
    sig = hashlib.sha1(key.encode('utf-8', 'replace')).hexdigest()[:10]
    # biggest first: a big file started last would leave every other core idle at the end
    order = sorted(files, key=lambda s: -os.path.getsize(s))
    sizes = {s: os.path.getsize(s) for s in files}; total = sum(sizes.values()) or 1
    lock = threading.Lock(); st = {'n': 0, 'bytes': 0, 'reused': 0}; t0 = time.time()
    errors = []

    def one(src):
        if errors:
            return None
        obj = os.path.splitext(src)[0] + '.' + sig + '.o'
        o = os.path.basename(obj); h = file_sha1(src)
        if made_from.get(o) == h and os.path.exists(obj):
            with lock:
                st['reused'] += 1
        else:
            tmp = obj + '.tmp'
            # names without the folder: see ansi()
            err = switchrecomp.run_cc([cc] + flags + ['-c', os.path.basename(src), '-o', o + '.tmp'], cc, cwd=build)
            if err is None:
                try:
                    again(os.replace, tmp, obj)
                except OSError as e:
                    err = 'could not put %s in place (%s)' % (obj, e.strerror or e)
            if err is None:
                try:
                    st_o = os.stat(obj)
                    with lock, open(os.path.join(build, RECORD), 'a') as f:
                        f.write('%s %s %d %d\n' % (o, h, st_o.st_size, st_o.st_mtime_ns))
                except OSError:
                    pass   # not in the record: its date decides next time
            else:
                if os.path.exists(tmp):
                    os.remove(tmp)
                errors.append((src, err)); return None
        with lock:
            st['n'] += 1; st['bytes'] += sizes[src]
            n = st['n']
            P(p0 + (p1 - p0) * st['bytes'] / total, 'Compiling the game with ' + cc_name(cc),
              '%d of %d files%s' % (n, len(files), (', %d reused from before' % st['reused']) if st['reused'] else ''))
            log('  compiled %s (%d/%d, %.0f s)' % (os.path.basename(src), n, len(files), time.time() - t0))
        return obj
    with ThreadPoolExecutor(max_workers=jobs) as ex:
        list(ex.map(one, order))
    if errors:
        src, err = errors[0]
        raise SystemExit('Compilation of %s failed:\n%s' % (os.path.basename(src), err[-3000:]))
    return [os.path.splitext(s)[0] + '.' + sig + '.o' for s in files]


if __name__ == '__main__':
    main()
