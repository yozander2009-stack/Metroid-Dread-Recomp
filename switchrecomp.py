#!/usr/bin/env python3
# SwitchRecomp - Copyright 2026 MZ Labs
# Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
# any copy or derived work must keep the credit to SwitchRecomp by MZ Labs.
"""
SwitchRecomp: static recompiler for Switch games, AArch64 -> C -> native.

The game code is translated to C ahead of time (plus a fallback interpreter built from the same
instruction templates). The runtime provides HLE kernel/services and a GL renderer for the GPU.

Usage:
  python switchrecomp.py GAME_FOLDER                   (with exefs/ and romfs/ extracted from your own copy)
  python switchrecomp.py game.nro                      (homebrew)
  python switchrecomp.py FOLDER -o Game --cc gcc -O 2 --jobs 8

Output (next to the executable):
  Game.exe             runtime (Windows) or Game (Linux)
  Game_code.dll/.so    the game code already translated to native
  Game_data/           exefs + romfs + save data
  Game.ini             options

LEGAL: does not include or download games, keys or firmware. Use your own copy.
"""
import argparse, os, sys, shutil, subprocess, time, hashlib, filecmp, re, struct, threading
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import nxloader, codegen, metroid_perf

RT = os.path.join(HERE, 'runtime')
RUNTIME_SRC = ['plat', 'mem', 'kernel', 'ipc', 'svc_core', 'svc_hid', 'svc_fs', 'svc_vi', 'nvdrv', 'gpu', 'gpu_engines', 'plugin/plugin',
               'gpu_3d', 'loader', 'main', 'audio', 'svc_launcher', 'cheats', 'rumble_hd', 'rumble_ren', 'sdl3', 'gyro', 'amiibo', 'prompts', 'companion', 'photo', 'rdv_remote', 'practice', 'speedrun', 'discord', 'achievements', 'perf_overlay', 'animspeed', 'suitcolor', 'roomfade', 'fastload', 'travelmap', 'rideskip']
ABI = 1
# portable compilers next to us: tcc\, the GCC package (gcc\), w64devkit
CC_DIRS = [os.path.join(HERE, *d) for d in (('tcc',), ('tools', 'tcc'), ('gcc', 'bin'), ('gcc', 'Library', 'bin'),
                                             ('w64devkit', 'bin'))]


def find_cc(pref=None, target_win=False):
    exe = '.exe' if sys.platform.startswith('win') else ''

    def look(c):
        p = shutil.which(c) or (c if os.path.isfile(c) else None)
        for d in CC_DIRS:
            if p: break
            q = os.path.join(d, c + exe)
            if os.path.isfile(q): p = q
        return p
    if pref:
        # an explicit --cc must not silently turn into another compiler
        return look(pref)
    if target_win:
        # windows: prefer the bundled tcc\, builds in seconds
        cands = (['tcc'] if exe else []) + ['x86_64-w64-mingw32-gcc', 'gcc', 'clang', 'tcc']
    else:
        cands = ['gcc', 'clang', 'cc', 'tcc']
    for c in cands:
        p = look(c)
        if p: return p
    return None


def is_tcc(cc): return 'tcc' in os.path.basename(cc).lower()


def tcc_b(cc):
    # bundled tcc keeps include\ and lib\ next to the exe
    d = os.path.dirname(os.path.abspath(cc))
    return ['-B', d] if os.path.isdir(os.path.join(d, 'include')) else []


def cc_env(cc):
    # a portable gcc runs cc1/as/ld from its own folder and needs its DLLs on PATH
    d = os.path.dirname(os.path.abspath(cc))
    return dict(os.environ, PATH=d + os.pathsep + os.environ.get('PATH', ''))


def run_cc(cmd, cc, **kw):
    # compilers print in the console code page: never let a decode error hide the real message
    try:
        r = subprocess.run(cmd, capture_output=True, text=True, errors='replace', env=cc_env(cc), **kw)
    except OSError as e:
        # GitHub #57: Windows would not start the bundled compiler although the file is there (antivirus quarantine or
        # a blocked program are the usual causes). Say what failed instead of a bare WinError
        return ('could not start the compiler %s (%s). If an antivirus removed or blocked a file in this folder, '
                'restore it or allow the game folder, then run setup again.' % (cmd[0], e))
    return (r.stderr or r.stdout or 'exit code %d' % r.returncode) if r.returncode else None


# ======================================================================= codegen
def write_if_changed(p, text):
    # don't touch unchanged files so make-style reuse of the .o works
    try:
        with open(p, 'r', encoding='utf-8') as fi:
            if fi.read() == text: return False
    except (OSError, UnicodeDecodeError):
        pass
    with open(p, 'w', encoding='utf-8') as fo: fo.write(text)
    return True


def gen_module(prog, mods, npdm, outdir, title, chunk_instrs, say):
    funcs = prog.funcs
    order = sorted(funcs)
    # split by instruction count
    chunks = []; cur = []; n = 0
    for a in order:
        f = funcs[a]; cur.append(f); n += len(f.addrs)
        if n >= chunk_instrs: chunks.append(cur); cur = []; n = 0
    if cur: chunks.append(cur)
    files = []
    t0 = time.time()
    for ci, ch in enumerate(chunks):
        text = '\n'.join(codegen.emit_function(prog, f, funcs) for f in ch)
        text = metroid_perf.apply(text, mods, say)
        # only prototype what this chunk references
        refs = set(re.findall(r'\bF_[0-9A-F]+\b', text))
        protos = ''.join('void %s(CPU* RESTRICT c, u64 e);\n' % r for r in sorted(refs))
        p = os.path.join(outdir, 'code_%03d.c' % ci)
        write_if_changed(p, '#include "cpu.h"\n' + ('#include <stdlib.h>\n' if 'getenv(' in text else '') + protos + text + '\n')
        files.append(p)
        if ci % 20 == 0 or ci == len(chunks) - 1:
            say('  C generated: %d/%d chunks (%.0fs)' % (ci + 1, len(chunks), time.time() - t0))
    # main module: tables + interpreter
    ents = []
    for a in order:
        f = funcs[a]
        for l in sorted(f.leaders): ents.append((l, f.name))
    names = sorted({f.name for f in funcs.values()})
    idx = {n: i for i, n in enumerate(names)}
    L = ['#include "cpu.h"', '#include "cpu_helpers.c"']
    L += ['void %s(CPU* RESTRICT c, u64 e);' % n for n in names]
    L.append(codegen.gen_interp(step_mode=False))
    L.append('GuestFn swr_interp_entry;')
    L.append('static const GuestFn FNS[%d]={%s};' % (max(1, len(names)), ','.join(names) or '0'))
    L.append('static const u32 ENT_OFF[%d]={%s};' % (max(1, len(ents)), ','.join('%d' % (a - nxloader.CODE_BASE) for a, _ in ents) or '0'))
    L.append('static const u32 ENT_FN[%d]={%s};' % (max(1, len(ents)), ','.join(str(idx[n]) for _, n in ents) or '0'))
    L.append('static u64 ENT_ADDR[%d]; static GuestFn ENT_PTR[%d];' % (max(1, len(ents)), max(1, len(ents))))
    L.append('typedef struct SwrModInfo { const char* name; u64 base, size; u8 build_id[32]; u32 text_off, text_size, ro_off, ro_size, data_off, data_size, bss_size; u32 is_nro; } SwrModInfo;')
    mi = []
    for m in mods:
        bid = (m.build_id + b'\0' * 32)[:32]
        mi.append('{"%s",0x%XULL,0x%XULL,{%s},%d,%d,%d,%d,%d,%d,%d,%d}' % (
            m.name, m.base, m.size, ','.join(str(b) for b in bid), m.text[0], m.text[1], m.ro[0], m.ro[1], m.data[0], m.data[1],
            m.bss, 1 if getattr(m, 'nro', False) else 0))
    L.append('static const SwrModInfo MODS[%d]={%s};' % (len(mods), ','.join(mi)))
    lo = min(m.base + m.text[0] for m in mods); hi = max(m.base + m.text[0] + m.text[1] for m in mods)
    np_ = nxloader.parse_npdm(npdm)
    L.append('''typedef struct SwrModule { u32 abi; u32 nmods; const SwrModInfo* mods; u32 nentries; const u64* entry_addr; const GuestFn* entry_fn;
  GuestFn interp; u64 code_lo, code_hi; const char* title; u64 title_id; u32 main_stack, main_prio, main_core;
  void (*init)(const RtAPI* rt); u64 (*step)(CPU* c, u32 w, u64 pc); } SwrModule;''')
    L.append('static const RtAPI* g_rt;')
    L.append('static void mod_init(const RtAPI* rt){ g_rt=rt; }')
    L.append('static SwrModule MOD;')
    L.append('SWR_EXPORT const SwrModule* swr_module(void){')
    L.append(' for(u32 i=0;i<%d;i++){ ENT_ADDR[i]=0x%XULL+ENT_OFF[i]; ENT_PTR[i]=FNS[ENT_FN[i]]; }' % (len(ents), nxloader.CODE_BASE))
    L.append(' swr_interp_entry=swr_interp;')
    L.append(' MOD.abi=%d; MOD.nmods=%d; MOD.mods=MODS; MOD.nentries=%d; MOD.entry_addr=ENT_ADDR; MOD.entry_fn=ENT_PTR; MOD.interp=swr_interp;' % (ABI, len(mods), len(ents)))
    L.append(' MOD.code_lo=0x%XULL; MOD.code_hi=0x%XULL; MOD.title="%s"; MOD.title_id=0x%XULL;' % (lo, hi, title.replace('"', ''), np_['title_id']))
    L.append(' MOD.main_stack=%d; MOD.main_prio=%d; MOD.main_core=%d; MOD.init=mod_init; return &MOD; }' % (np_['stack'], np_['prio'], np_['core']))
    p = os.path.join(outdir, 'module.c')
    write_if_changed(p, '\n'.join(L) + '\n')
    files.insert(0, p)
    say('C code: %d files, %.1f MB, %d entries' % (len(files), sum(os.path.getsize(x) for x in files) / 1e6, len(ents)))
    return files


def compile_all(files, cc, opt, outdir, target_win, jobs, say, extra_flags=()):
    objs = []
    base = [cc]
    if is_tcc(cc):
        flags = ['-w', '-I', RT] + tcc_b(cc)
    else:
        flags = ['-O' + opt, '-fno-strict-aliasing', '-fwrapv', '-w', '-I', RT, '-foptimize-sibling-calls', '-fno-semantic-interposition']
        if not target_win: flags += ['-fPIC', '-fvisibility=hidden']
        flags += list(extra_flags)
    t0 = time.time()
    done = [0]; lock = threading.Lock()

    # object names are keyed on compiler + flags + cpu.h, so tcc and gcc objects never mix
    with open(os.path.join(RT, 'cpu.h'), 'rb') as f1, open(os.path.join(RT, 'cpu_helpers.c'), 'rb') as f2:
        key = '|'.join(base + flags) + '|' + f1.read().decode('latin1') + '|' + f2.read().decode('latin1')
    try:
        key = key.encode('latin1')
    except UnicodeEncodeError:      # compiler path outside latin-1, e.g. a Cyrillic or CJK user name
        key = key.encode('utf-8')
    sig = hashlib.sha1(key).hexdigest()[:10]

    def one(src):
        obj = os.path.splitext(src)[0] + '.' + sig + '.o'
        err = None
        if not (os.path.exists(obj) and os.path.getmtime(obj) >= os.path.getmtime(src)):
            # write to a temp name: a build that is cancelled or crashes must not leave a
            # truncated .o that looks newer than its .c and gets reused next time
            tmp = obj + '.tmp'
            err = run_cc(base + flags + ['-c', src, '-o', tmp], cc)
            if err is None: os.replace(tmp, obj)
            elif os.path.exists(tmp): os.remove(tmp)
        with lock:
            done[0] += 1; n = done[0]
        if n % 10 == 0 or n == len(files):
            say('  compiled %d/%d (%.0fs)' % (n, len(files), time.time() - t0))
        return obj, err
    with ThreadPoolExecutor(max_workers=jobs) as ex:
        for obj, err in ex.map(one, files):
            if err:
                ex.shutdown(cancel_futures=True)   # don't keep compiling the rest
                raise SystemExit('Compilation failed:\n' + err[-4000:])
            objs.append(obj)
    return objs


def link_module(objs, cc, out, target_win, say):
    # big games have hundreds of objects and windows caps command lines at ~32K, so use an @rsp file
    # (gcc and tcc both take it) with short relative names
    bdir = os.path.dirname(os.path.abspath(objs[0])) if objs else '.'
    names = [os.path.relpath(os.path.abspath(o), bdir).replace('\\', '/') for o in objs]
    rsp = os.path.join(bdir, 'objects.rsp')
    with open(rsp, 'w') as fo:
        fo.write('\n'.join('"%s"' % n for n in names) + '\n')
    out = os.path.abspath(out)
    if os.path.isfile(cc): cc = os.path.abspath(cc)
    if is_tcc(cc):
        cmd = [cc, '-shared', '-o', out] + tcc_b(cc) + ['@objects.rsp']
    else:
        cmd = [cc, '-shared', '-o', out, '@objects.rsp']
        if not target_win: cmd += ['-lm', '-ldl']   # -ldl: the Linux game code dlopens libz (linux/lx_compat.h)
        else: cmd += ['-static-libgcc']
    err = run_cc(cmd, cc, cwd=bdir)
    if err: raise SystemExit('Linking failed:\n' + err[-4000:])
    if is_tcc(cc):
        # tcc also writes an export list next to the dll that nothing uses
        d = os.path.splitext(out)[0] + '.def'
        if os.path.isfile(d): os.remove(d)
        if not target_win: elf_stack_not_exec(out)


def elf_stack_not_exec(path):
    """tcc 0.9.27 writes no PT_GNU_STACK, so the loader takes the library for one that needs an executable
    stack, and glibc 2.41 and later refuse to dlopen it. Appends a copy of the program headers plus a
    read/write PT_GNU_STACK at the end of the file and points the ELF header there: glibc copies program
    headers that no segment maps."""
    with open(path, 'r+b') as f:
        h = f.read(64)
        if h[:4] != b'\x7fELF' or h[4] != 2: return
        phoff, = struct.unpack_from('<Q', h, 32)
        phentsize, phnum = struct.unpack_from('<HH', h, 54)
        f.seek(phoff)
        ph = f.read(phentsize * phnum)
        types = [struct.unpack_from('<I', ph, i * phentsize)[0] for i in range(phnum)]
        # already there, or a PT_PHDR that would point at the old copy
        if 0x6474e551 in types or 6 in types: return
        end = f.seek(0, 2)
        pad = -end % 8
        f.write(bytes(1) * pad + ph + struct.pack('<IIQQQQQQ', 0x6474e551, 6, 0, 0, 0, 0, 0, 16))
        f.seek(32)
        f.write(struct.pack('<Q', end + pad))
        f.seek(56)
        f.write(struct.pack('<H', phnum + 1))


def runtime_path(target_win, backend):
    if os.environ.get('SWR_RUNTIME_OUT'): return os.path.abspath(os.environ['SWR_RUNTIME_OUT'])   # test builds beside bin's
    if not target_win and backend in ('linux', 'x11'):
        return os.path.join(HERE, 'bin', 'runtime_linux')
    return os.path.join(HERE, 'bin', 'runtime_%s_%s%s' % ('win64' if target_win else 'linux', backend,
                                                           '.exe' if target_win else ''))


def crt_has(cc, sym):
    """True if the compiler's UCRT import library defines sym (newer mingw-w64 has __intrinsic_setjmpex itself)."""
    lib = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(cc))), 'x86_64-w64-mingw32', 'lib', 'libucrt.a')
    try:
        with open(lib, 'rb') as f: return sym in f.read()
    except OSError:
        return False


def build_runtime(cc, out, target_win, backend, say, opt='2'):
    if backend == 'x11' and not target_win: backend = 'linux'   # old name of the Linux backend (backend_linux.c)
    if is_tcc(cc):
        # bcn and SPIRV-Cross are C++
        raise SystemExit('TCC cannot build the runtime: build it once with GCC (--build-runtime --cc gcc), '
                         'or use the prebuilt one from the release (%s).' % os.path.relpath(runtime_path(target_win, backend), HERE))
    gl = backend != 'headless'
    extra = ['gpu_gl', 'gl_load', 'shader', 'astc', 'glq', 'glq_gen', 'dlss_gl', 'reshade_gl'] if gl else ['gpu_nogl']
    gles = backend in ('x11es', 'android')
    if gles: extra += ['overlay']
    srcs = [os.path.join(RT, s + '.c') for s in RUNTIME_SRC + extra] + [os.path.join(RT, 'backend_%s.c' % backend), os.path.join(RT, 'entry.c')]
    if gles or gl: srcs += [os.path.join(RT, 'bcn', 'bcn.cpp'), os.path.join(RT, 'bcn', 'bcdec.cpp')]
    # LSFG (uses the user's Lossless.dll), desktop GL only
    spvc = None
    # SWR_RELEASE=1 (the public Metroid Dread release): no frame generation. DLSS code stays in (NVIDIA's DLL is fetched by the player)
    release = bool(os.environ.get('SWR_RELEASE'))
    if gl and backend in ('win32', 'linux') and not release:
        spvc = os.path.join(RT, 'spvc', 'win' if target_win else 'lin', 'libspvc.a')
        if os.path.isfile(spvc): srcs += [os.path.join(RT, 'lsfg.c'), os.path.join(RT, 'lsfg_spvc.cpp')]
        else: spvc = None
    if gl and not spvc: srcs += [os.path.join(RT, 'lsfg_stub.c')]
    if target_win and backend == 'win32': srcs += [os.path.join(RT, 'rec_win32.c')]   # F7 recorder, Media Foundation
    if target_win and backend == 'win32' and os.path.isfile(os.path.join(RT, 'app.rc')):   # the EXE's icon (runtime/app.ico), manifest (app.manifest: UTF-8 paths) and version info
        ver = os.environ.get('SWR_VERSION', '')   # a release's X.Y.Z (build.bat release X.Y.Z sets it); without it "development build"
        if ver and not re.fullmatch(r'(0|[1-9]\d{0,3})(\.(0|[1-9]\d{0,3})){2,3}', ver): raise SystemExit('SWR_VERSION=%s: write it as X.Y.Z' % ver)
        vdef = ['-DSWR_VER_NUM=' + ','.join((ver.split('.') + ['0'])[:4]), '-DSWR_VER_STR=' + ver] if ver else []
        wr = os.path.join(os.path.dirname(cc) if os.path.dirname(cc) else '', 'windres.exe')
        if not os.path.isfile(wr): wr = shutil.which('windres') or shutil.which('x86_64-w64-mingw32-windres') or ''
        res = os.path.join(HERE, 'bin', 'app_res.o')
        os.makedirs(os.path.dirname(res), exist_ok=True)
        r = subprocess.run([wr, '-i', os.path.join(RT, 'app.rc'), '-o', res, '-O', 'coff', '--include-dir', RT] + vdef, capture_output=True, text=True, errors='replace') if wr else None
        if r and r.returncode == 0: srcs += [res]
        else:   # without it the game can't start from a folder whose name needs another code page
            why = 'windres %s: the EXE has no icon, no version and no UTF-8 manifest' % (('failed (%s)' % (r.stderr or '').strip()[-300:]) if r else 'was not found')
            if release: raise SystemExit(why)
            say('WARNING: ' + why)
    vp = os.path.join(RT, 'vp9', 'win' if target_win else 'lin')   # libvpx (VP9 .webm videos); optional
    vp9 = os.path.isfile(os.path.join(vp, 'libvpx.a')) and backend in ('win32', 'linux', 'headless')
    srcs += [os.path.join(RT, 'host1x.c'), os.path.join(RT, 'snxvk_glue.c')]
    ren = backend in ('win32', 'linux')   # HD rumble through RenHDrum (runtime/renhdrum), its library loaded at run time
    if ren: srcs += [os.path.join(RT, 'renhdrum', 'renhdrum_recomp_bridge.c')]
    # Metroid Dread front end + in-game menu (Dear ImGui, runtime/dread_ui); prebuilt by work-profiler/build_imgui.py
    imgui = os.path.join(RT, 'imgui', 'libimgui.a')
    frontend = os.path.isfile(imgui) and target_win and backend == 'win32' and not os.environ.get('SWR_NO_FRONTEND')
    if frontend: srcs += [os.path.join(RT, 'dread_ui', f) for f in ('ui.cpp', 'fe.cpp', 'fe_sys.cpp', 'fe_steam.cpp', 'fe_update.cpp', 'fe_mods.cpp', 'fe_store.cpp', 'ov.cpp', 'osk.cpp')]
    # Linux (X11): the in-game menu from ImGui's sources (runtime/imgui/src, copied there by build_imgui.py), no Play screen
    overlay = not frontend and backend == 'linux' and os.path.isfile(os.path.join(RT, 'imgui', 'src', 'imgui.cpp')) and not os.environ.get('SWR_NO_FRONTEND')
    # and the Play screen / setup in its own X11 window (fe.cpp + fe_sys_linux.cpp); SWR_NO_LINUX_FRONTEND=1 leaves it out
    lx_frontend = overlay and not os.environ.get('SWR_NO_LINUX_FRONTEND')
    if overlay: srcs += [os.path.join(RT, 'dread_ui', f) for f in ('ui.cpp', 'ov.cpp', 'osk.cpp') + (('fe.cpp', 'fe_sys_linux.cpp', 'fe_steam.cpp', 'fe_update_linux.cpp', 'fe_mods.cpp', 'fe_store.cpp') if lx_frontend else ('stub_fe.c',))] + [os.path.join(RT, 'imgui', 'src', f) for f in ('imgui.cpp', 'imgui_draw.cpp', 'imgui_tables.cpp', 'imgui_widgets.cpp', 'imgui_impl_opengl3.cpp')]
    elif gl and not frontend: srcs += [os.path.join(RT, 'dread_ui', 'stub.c')]
    # renderer=vulkan_native: ScarletNX's GPU front end + Vulkan renderer (GPL-3.0), prebuilt by work-profiler/build_snxvk.py
    snxvk = os.path.join(RT, 'snxvk', 'libsnxvk_new.a')   # ScarletNX main 112db409 (work-profiler/build_snxvk2.py)
    if os.environ.get('SWR_SNXVK_LIB'): snxvk = os.path.join(RT, 'snxvk', os.environ['SWR_SNXVK_LIB'])   # e.g. libsnxvk_new.a (re-vendor tests)
    if backend in ('linux', 'x11'): snxvk = os.path.join(RT, 'snxvk', 'libsnxvk_new_nodlss_linux.a')   # Linux: always without DLSS
    snxvk = snxvk if os.path.isfile(snxvk) and (backend in ('linux', 'x11') or (target_win and backend == 'win32')) and not os.environ.get('SWR_NO_SNXVK') else None
    cmd = [cc, '-O' + opt, '-w', '-ffile-prefix-map=%s=.' % HERE, '-fno-strict-aliasing', '-Wl,-S', '-I', RT, '-I', os.path.join(RT, 'sdl3', 'include'), '-I', os.path.join(RT, 'bcn'), '-I', os.path.join(RT, 'spvc'), '-I', os.path.join(RT, 'vp9', 'include'), '-I', os.path.join(RT, 'snxvk', 'deps', 'Vulkan-Headers-1.4.365', 'include')] + srcs + ['-o', out]
    if vp9: cmd += ['-DSWR_HAVE_VP9']
    if ren: cmd += ['-DSWR_HAVE_RENHDRUM']
    if release: cmd += ['-DSWR_RELEASE']
    if target_win: cmd += ['-Wl,--insert-timestamp']   # the build date in the EXE's header (else 1970); SOURCE_DATE_EPOCH sets a fixed one
    if os.environ.get('SWR_RUNTIME_DEFS'): cmd += os.environ['SWR_RUNTIME_DEFS'].split()   # e.g. -DSWR_NO_SKIPCUT for a test build
    if snxvk: cmd += ['-DSWR_HAVE_SNXVK', snxvk]
    if snxvk:   # libsnxvk_<tag>[_nodlss].a is built from src_<tag>: its renderer entries through swr_settings.c's accessors -> snxvk_glue.c's V2
        tag = os.path.basename(snxvk)[len('libsnxvk_'):].split('.')[0].replace('_nodlss', '').replace('_linux', '')
        acc = os.path.join(RT, 'snxvk', 'src_' + tag, 'nx', 'gpu', 'vk', 'swr_settings.c')
        if os.path.isfile(acc) and 'swr_r_start' in open(acc, encoding='utf-8', errors='replace').read(): cmd += ['-DSWR_SNXVK_V2']
    # IM_ASSERT off, as in libimgui.a (work-profiler/build_imgui.py): a failed ImGui check must never show players a CRT dialog
    if frontend: cmd += ['-DSWR_HAVE_FRONTEND', '-DIMGUI_DISABLE_OBSOLETE_FUNCTIONS', '-DIM_ASSERT(_EXPR)=((void)0)', '-I', os.path.join(RT, 'imgui'), imgui]
    if overlay: cmd += ['-DSWR_HAVE_OVERLAY', '-DIMGUI_DISABLE_OBSOLETE_FUNCTIONS', '-DIM_ASSERT(_EXPR)=((void)0)', '-I', os.path.join(RT, 'imgui')]
    if overlay and lx_frontend: cmd += ['-DSWR_HAVE_FRONTEND']
    if spvc: cmd += [spvc]
    if vp9:
        cmd += [os.path.join(vp, 'libvpx.a')]
        if target_win:   # libvpx was built against another CRT's setjmp entries: alias the ones this CRT lacks
            if not crt_has(cc, b'__intrinsic_setjmpex'): cmd += ['-Wl,--defsym,__intrinsic_setjmpex=_setjmpex']
            if not crt_has(cc, b'\x00_setjmp\x00'): cmd += ['-Wl,--defsym,_setjmp=__intrinsic_setjmpex']   # same (jmp_buf, frame) entry on x64
    if spvc or snxvk or frontend or overlay:
        # static on Linux too, so the runtime doesn't depend on the libstdc++ version of the distro
        cmd += ['-lstdc++'] if target_win else ['-Wl,-Bstatic', '-lstdc++', '-Wl,-Bdynamic', '-static-libgcc']
    if target_win:
        cmd += ['-static', '-lgdi32', '-lwinmm', '-luser32', '-lopengl32', '-lcomdlg32', '-lshell32', '-mwindows' if backend == 'win32' else '-mconsole']
        # Media Foundation (rec_win32.c) is loaded at run time: N/KN editions of Windows have no mfplat.dll
        if backend == 'win32': cmd += ['-lmfuuid', '-lole32']
        if frontend: cmd += ['-ld3d11', '-ldxgi', '-ld3dcompiler', '-ldwmapi', '-luuid', '-loleaut32', '-lurlmon', '-lwinhttp', '-lbcrypt']
    else:
        cmd += ['-lpthread', '-ldl', '-lm', '-rdynamic']
        if backend in ('linux', 'x11'): cmd += ['-lX11', '-lGL']
        if backend == 'x11es': cmd += ['-lX11', '-lEGL']
    err = run_cc(cmd, cc)
    if err: raise SystemExit('Runtime build failed:\n' + err[-4000:])
    if release and target_win:   # players' EXE without the symbol table (3 MB); the same build with it stays next to it, to read crash reports' offsets with nm
        full = os.path.splitext(out)[0] + '.symbols.exe'; shutil.copyfile(out, full)
        which = shutil.which(cc) or cc
        strip = next((p for n in ('strip', 'x86_64-w64-mingw32-strip') for p in [os.path.join(os.path.dirname(which), n + ('.exe' if os.name == 'nt' else ''))] if os.path.isfile(p)), None) or shutil.which('x86_64-w64-mingw32-strip')
        if not strip: raise SystemExit('Runtime build: strip was not found next to %s' % which)
        r = subprocess.run([strip, '-s', out], capture_output=True, text=True)
        if r.returncode: raise SystemExit('Runtime build: strip failed: ' + (r.stderr or '').strip()[-500:])


def sync_tree(src, dst):
    """copy the files that are new or changed (size or time); copy2 keeps the time for the next check"""
    copied = 0
    for root, dirs, names in os.walk(src):
        droot = os.path.join(dst, os.path.relpath(root, src))
        os.makedirs(droot, exist_ok=True)
        for n in names:
            s = os.path.join(root, n); d = os.path.join(droot, n)
            ss = os.stat(s)
            try:
                ds = os.stat(d)
                if ds.st_size == ss.st_size and abs(ds.st_mtime - ss.st_mtime) < 2: continue
            except OSError:
                pass
            shutil.copy2(s, d); copied += 1
    return copied


def copy_data(mods, npdm, romfs, entry, datadir, say):
    ex = os.path.join(datadir, 'exefs'); os.makedirs(ex, exist_ok=True)
    if os.path.isfile(entry) and entry.lower().endswith('.nro'):
        shutil.copyfile(entry, os.path.join(ex, 'main.nro'))
        if isinstance(romfs, (bytes, bytearray)):
            with open(os.path.join(datadir, 'romfs.bin'), 'wb') as fo: fo.write(romfs)
        # icon and title for the launcher
        for which, name in ((0, 'icon.jpg'), (1, 'control.nacp')):
            blob = nxloader.nro_asset(mods[0], which)
            if blob: open(os.path.join(datadir, name), 'wb').write(blob)
        return
    # compare contents, not sizes: after a game update main.npdm (and sometimes an NSO) keeps its
    # size, and the runtime refuses an NSO whose build id differs from the recompiled one
    src = nxloader.find_exefs(entry)
    for n in os.listdir(src):
        s = os.path.join(src, n); d = os.path.join(ex, n)
        if os.path.isfile(s) and not (os.path.isfile(d) and filecmp.cmp(s, d, shallow=False)):
            shutil.copyfile(s, d)
    # icon and title for the launcher, if the dump has the control data (control/ or next to exefs/)
    root = os.path.dirname(os.path.normpath(src))
    for d in (root, os.path.join(root, 'control')):
        for name in ('control.nacp', 'icon_AmericanEnglish.dat', 'icon.jpg', 'icon.png'):
            s = os.path.join(d, name)
            if os.path.isfile(s): shutil.copyfile(s, os.path.join(datadir, name))
    if isinstance(romfs, str):
        dst = os.path.join(datadir, 'romfs')
        if os.path.abspath(romfs) != os.path.abspath(dst):
            first = not os.path.exists(dst)
            if first: say('Copying romfs (may take a while)...')
            n = sync_tree(romfs, dst)
            if n and not first: say('romfs: %d changed files copied' % n)


def check_writable(*paths):
    # a running game locks its exe and dll: say so before spending minutes compiling
    for p in paths:
        if os.path.exists(p):
            try:
                with open(p, 'ab'): pass
            except OSError:
                raise SystemExit('%s is in use. Close the game and try again.' % p)


INI = """; %(title)s - SwitchRecomp settings
; This file is rewritten (organized, with every option explained) the first time the game starts.
[Display]
language=1
"""


def main():
    ap = argparse.ArgumentParser(description='Recompiles a Switch game into a native executable.')
    ap.add_argument('input', nargs='?', help='game folder (exefs/ + romfs/) or .nro file')
    ap.add_argument('-o', '--out', help='output name (no extension)')
    ap.add_argument('--outdir', help='output folder')
    ap.add_argument('--cc', help='C compiler (gcc, clang, tcc, x86_64-w64-mingw32-gcc)')
    ap.add_argument('-O', default='2', help='optimization level (0-3)')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--chunk', type=int, default=30000, help='instructions per C file')
    ap.add_argument('--target', choices=['auto', 'win64', 'linux'], default='auto')
    ap.add_argument('--backend', choices=['auto', 'win32', 'linux', 'x11', 'x11es', 'headless', 'android'], default='auto')
    ap.add_argument('--native', action='store_true', help='optimize for THIS processor (-march=native)')
    ap.add_argument('--no-build', action='store_true', help='only generate the C code and copy the game data')
    ap.add_argument('--keep-c', action='store_true', help=argparse.SUPPRESS)   # the C is always kept, for rebuilds
    ap.add_argument('--interp-only', action='store_true', help='(diagnostics) no recompilation, everything interpreted')
    ap.add_argument('--runtime', help='use an already built runtime (.exe) instead of building it')
    ap.add_argument('--build-runtime', action='store_true', help='build the runtime (bin/runtime_<target>) with GCC and exit')
    ap.add_argument('-q', '--quiet', action='store_true')
    a = ap.parse_args()
    say = (lambda m: None) if a.quiet else (lambda m: print(m, flush=True))
    target_win = a.target == 'win64' or (a.target == 'auto' and sys.platform.startswith('win'))
    backend = a.backend if a.backend != 'auto' else ('win32' if target_win else 'linux')
    if a.backend == 'x11' and target_win:
        ap.error('--backend x11 is the old Linux name; use --backend win32 for Windows')
    if backend == 'x11' and not target_win: backend = 'linux'   # old name of the Linux backend (backend_linux.c)
    if a.build_runtime:
        cc = find_cc(a.cc, target_win)
        if not cc: raise SystemExit('C compiler not found: %s' % (a.cc or 'gcc'))
        out = runtime_path(target_win, backend)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        check_writable(out)
        say('Compiling the runtime (%s) with %s...' % (backend, os.path.basename(cc)))
        build_runtime(cc, out, target_win, backend, say, a.O)
        say('Done: %s' % out)
        return
    if not a.input: ap.error('the game folder or .nro file is required')
    # check the compiler first, not after minutes of translation
    cc = None
    if not a.no_build:
        cc = find_cc(a.cc, target_win)
        if not cc: raise SystemExit('C compiler not found: %s' % a.cc if a.cc else 'No C compiler found (gcc, clang or tcc).')
    say('SwitchRecomp - use your own copy of the game. No games or keys included.')
    try:
        mods, npdm, romfs = nxloader.load_program(a.input)
    except (ValueError, OSError) as e:
        raise SystemExit('Cannot load the game: %s' % e)
    for m in mods:
        say('  %-8s %010X  code %.1f MB  .eh_frame functions %d' % (m.name, m.base, m.text[1] / 1048576.0, len(m.fde)))
    info = nxloader.parse_npdm(npdm)
    # a folder name is used as is ("Game v1.0" must not lose ".0"), a file loses its extension
    src_name = os.path.basename(os.path.normpath(a.input))
    if os.path.isfile(a.input): src_name = os.path.splitext(src_name)[0]
    title = a.out or (info['name'] if info['name'] not in ('Application', '') else None) or src_name
    title = ''.join(ch for ch in title if ch.isalnum() or ch in '-_ ').strip() or 'Game'
    outdir = os.path.abspath(a.outdir or os.getcwd())
    os.makedirs(outdir, exist_ok=True)
    base = os.path.join(outdir, title)
    exe = base + ('.exe' if target_win else '')
    modout = base + ('_code.dll' if target_win else '_code.so')
    if not a.no_build: check_writable(exe, modout)
    hints = []
    hp = base + '.hints'
    if os.path.exists(hp):
        with open(hp) as fi:
            for ln in fi:
                try: hints.append(int(ln.strip(), 16))
                except ValueError: pass
        say('Previous execution hints: %d' % len(hints))
    prog = codegen.Program(mods, hints)
    if a.interp_only:
        prog.funcs = {}; prog.extra_entries = set()
    else:
        say('Analyzing the code...')
        prog.analyze(say)
    build = base + '_build'
    os.makedirs(build, exist_ok=True)
    say('Translating ARM64 to C...')
    files = gen_module(prog, mods, npdm, build, title, a.chunk, say)
    datadir = base + '_data'
    copy_data(mods, npdm, romfs, a.input, datadir, say)
    if not os.path.exists(base + '.ini'):
        with open(base + '.ini', 'w', encoding='utf-8') as fo: fo.write(INI % {'title': title})
    if a.no_build: return
    say('Compiling with %s (-O%s, %d at a time)...' % (os.path.basename(cc), a.O, a.jobs))
    extra = []
    if a.native and not is_tcc(cc): extra.append('-march=native')
    if os.environ.get('SWR_CFLAGS') and not is_tcc(cc): extra += os.environ['SWR_CFLAGS'].split()   # e.g. -march for someone else's cpu
    objs = compile_all(files, cc, a.O, build, target_win, a.jobs, say, extra)
    say('Linking %s ...' % os.path.basename(modout))
    link_module(objs, cc, modout, target_win, say)
    if a.runtime:
        shutil.copyfile(a.runtime, exe)
    else:
        pre = runtime_path(target_win, backend)
        if os.path.exists(pre):
            shutil.copyfile(pre, exe)
        else:
            say('Compiling the runtime (%s)...' % backend)
            build_runtime(cc, exe, target_win, backend, say)
    if not target_win: os.chmod(exe, 0o755)
    say('Done: %s' % exe)


if __name__ == '__main__':
    main()
