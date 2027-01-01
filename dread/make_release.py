"""Build the Metroid Dread release.

  make_release.py release OUT_DIR --version X.Y.Z [--exe PATH]   -> OUT_DIR\\Metroid Dread\\ (the game EXE + recompiler + licences) and a .zip
  make_release.py update  OUT_DIR --version X.Y.Z                -> remakes update.txt and the update zips of that release folder
Both write update.txt.sig too once runtime/dread_ui/fe_sign.h holds a public key, and stop without the private key
(dread/sign_update.py; docs/UPDATER.md, Signed updates).

The release EXE is built with SWR_RELEASE=1 (no frame generation; DLSS code in, NVIDIA's DLL fetched by the player from NVIDIA):
python\\python.exe switchrecomp.py --build-runtime --cc gcc with SWR_RELEASE=1 and SWR_VERSION=X.Y.Z set, after work-profiler\\build_imgui.py and
work-profiler\\build_snxvk2.py.
Nothing from Nintendo is copied: setup compiles the player's own files on their PC.
"""
import os, sys, shutil, struct, zipfile, hashlib, fnmatch, time, subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, 'dread'))
import sign_update
TRIPLE = 'x86_64-w64-mingw32'
# llvm-mingw (github.com/mstorsjo/llvm-mingw, UCRT x86_64): setup compiles the game with it
CLANG = os.environ.get('SWR_RELEASE_CLANG', os.path.join(ROOT, 'clang'))
RECOMPILER_PY = ['switchrecomp.py', 'codegen.py', 'a64.py', 'nxloader.py', 'metroid_perf.py']


def cp(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True); shutil.copy2(src, dst)


def cptree(src, dst, ignore=None):
    shutil.copytree(src, dst, dirs_exist_ok=True, ignore=ignore)


def clang_major():
    d = os.path.join(CLANG, 'lib', 'clang')
    v = [x for x in os.listdir(d) if x.isdigit()] if os.path.isdir(d) else []
    if len(v) != 1: raise SystemExit('Expected one Clang version in ' + d + ' (set SWR_RELEASE_CLANG)')
    return v[0]


def slim_clang(dst):
    """llvm-mingw for x86_64 C only: the compiler, lld, the C headers and import libraries, compiler-rt builtins (the
    full package, 736 MB, has three more targets, C++ headers, lldb, clangd ...)"""
    v = clang_major(); b = os.path.join(CLANG, 'bin')
    for f in ('clang.exe', 'clang-%s.exe' % v, 'clang-target-wrapper.exe', 'ld.lld.exe', 'libLLVM-%s.dll' % v,
              'libclang-cpp.dll', 'libc++.dll', 'libunwind.dll', 'x86_64-w64-windows-gnu.cfg', 'mingw32-common.cfg'):
        if os.path.isfile(os.path.join(b, f)): cp(os.path.join(b, f), os.path.join(dst, 'bin', f))
    cptree(os.path.join(CLANG, 'include'), os.path.join(dst, 'include'), ignore=shutil.ignore_patterns('c++'))
    cptree(os.path.join(CLANG, TRIPLE, 'lib'), os.path.join(dst, TRIPLE, 'lib'))
    cptree(os.path.join(CLANG, 'lib', 'clang', v, 'include'), os.path.join(dst, 'lib', 'clang', v, 'include'))
    rt = os.path.join('lib', 'clang', v, 'lib', 'windows', 'libclang_rt.builtins-x86_64.a')
    cp(os.path.join(CLANG, rt), os.path.join(dst, rt))
    cp(os.path.join(CLANG, 'LICENSE.TXT'), os.path.join(dst, 'LICENSE.TXT'))


SNX_DEPS = 'runtime/snxvk/deps/'   # libraries built into the Native Vulkan renderer
LICENSES = [   # linux/env.sh copy_licenses is the Linux list
    ('LICENSE.txt', 'SwitchRecomp-Apache-2.0.txt'), ('NOTICE.txt', 'SwitchRecomp-NOTICE.txt'),
    ('runtime/snxvk/LICENSE', 'ScarletNX-GPL-3.0.txt'), ('runtime/snxvk/NOTICE', 'ScarletNX-NOTICE.txt'),
    ('runtime/imgui/LICENSE.txt', 'DearImGui-MIT.txt'), ('runtime/vp9/LICENSE-libvpx.txt', 'libvpx-BSD.txt'),
    ('runtime/bcn/LICENSE_texture2ddecoder.txt', 'texture2ddecoder.txt'),
    ('python/LICENSE_PYTHON.txt', 'Python-PSF.txt'), ('runtime/xegtao/LICENSE.txt', 'XeGTAO-MIT.txt'), ('runtime/ryujinx-reverb/LICENSE.txt', 'Ryujinx-reverb-MIT.txt'),
    ('runtime/fsr/LICENSE-FSR1.txt', 'AMD-FSR1-MIT.txt'), ('runtime/fsr/ffx-sdk-1.1.4/LICENSE.txt', 'AMD-FidelityFX-SDK-MIT.txt'),
    ('runtime/bcn/LICENSE_fp16.txt', 'FP16-MIT.txt'),
    (SNX_DEPS + 'volk-vulkan-sdk-1.4.363.0/LICENSE.md', 'volk-MIT.txt'), (SNX_DEPS + 'VulkanMemoryAllocator-3.4.0/LICENSE.txt', 'VulkanMemoryAllocator-MIT.txt'),
    (SNX_DEPS + 'xxHash-0.8.3/LICENSE', 'xxHash-BSD.txt'),
    ('runtime/renodx/LICENSE.txt', 'RenoDX-MIT.txt'),
    ('runtime/renhdrum/LICENSE-MIT', 'RenHDrum-MIT.txt'), ('runtime/renhdrum/LICENSE-APACHE', 'RenHDrum-Apache-2.0.txt'),
    ('runtime/renhdrum/NOTICE', 'RenHDrum-NOTICE.txt'), ('runtime/renhdrum/LICENSE-opus.txt', 'libopus-BSD.txt'),
]
ZLIB_TXT = """zlib (zlib1.dll) and SDL3 (SDL3.dll) are under the zlib licence:

This software is provided 'as-is', without any express or implied warranty. In no event will the authors be held
liable for any damages arising from the use of this software. Permission is granted to anyone to use this software for
any purpose, including commercial applications, and to alter it and redistribute it freely, subject to the following
restrictions:
1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software. If
   you use this software in a product, an acknowledgment in the product documentation would be appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.

zlib 1.4: Copyright (C) 1995-2026 Jean-loup Gailly and Mark Adler.  SDL3: Copyright (C) 1997-2026 Sam Lantinga.
This SDL3 is an altered version: SDL 3.4.22 with RenHDrum's three patches for HD rumble on Switch Pro and Switch 2 Pro
Controllers (runtime/sdl3/patches in the source repository).
libusb-1.0.dll (libusb 1.0.30, used by SDL3 for Switch 2 controllers over USB) is under the LGPL 2.1
(libusb-LGPL-2.1.txt); its source is libusb-1.0.30.tar.bz2 in this folder.
"""
MINGW_TXT = """recompiler\\clang is llvm-mingw (https://github.com/mstorsjo/llvm-mingw): Clang, LLD and compiler-rt of the LLVM project, under
the Apache License 2.0 with LLVM exceptions (LLVM-mingw-Apache-2.0-with-LLVM-exception.txt), and the headers and import
libraries of MinGW-w64 (https://www.mingw-w64.org), under the ZPL / public domain / MIT-style terms listed in its headers.
"""

README = """METROID DREAD - recompiled for PC
=================================

This is not the game. It turns YOUR OWN copy of Metroid Dread (version 2.1.0) into a native Windows game:
setup compiles it on your PC. No Nintendo files, keys or firmware are included.

1. Dump Metroid Dread and its 2.1.0 update from your own Switch and extract them, with the update applied, into a
   folder with "exefs" and "romfs" inside (an emulator's "Extract RomFS" / "Extract ExeFS" with the update installed
   gives this too). This program does not dump or decrypt anything itself.
2. Start "Metroid Dread.exe". The first time it asks for that folder (and, if you extracted the update separately,
   the update folder), checks every file against the 2.1.0 file list and compiles the game with the bundled Clang.
   That takes a few minutes and about 7 GB of space next to the EXE (less when your game files are on the same drive).
3. Then it opens to the Play screen. Settings, controller set-up, mods and save backups are all there.
   In the game, F1 (or the Home / Guide button) opens the menu; most settings change right away.

Controllers: Xbox controllers work as they are; SDL3.dll (included) adds Switch 2 (USB), Switch Pro, Joy-Con,
DualShock 4, DualSense and 8BitDo over USB or Bluetooth, and renhdrum.dll (included) the HD rumble. Keyboard: arrows = D-pad, WASD = stick, X = A, Space or Z = B, C/V = X/Y, Enter = +, Backspace = -.

Made by yozander2009-stack (project lead) with Claude by Anthropic (AI pair programmer).
Credits: SwitchRecomp by MZ Labs (recompiler and runtime); ScarletNX (native Vulkan renderer); Open Dread Rando
(Randovania seed support: its 2.1.0 executable patch definitions, GPL-3.0); theboy181 (60 FPS cutscenes,
21:9); Three-Dola (RenHDrum: HD rumble); Krydar, Nova77, xSeRosiSx (button-icon mods, downloaded on request; art: Xelu's FREE Controller Prompts); program icon: Metroid icon created by Smashicons - Flaticon (https://www.flaticon.com/free-icons/metroid); Intel XeGTAO (ambient occlusion); AMD FidelityFX Super Resolution (FSR 1 and the FSR 3 upscaler); RenoDX (HDR colour grading, roll-off and hue correction); Dear ImGui; SDL3; libusb; zlib; libvpx; Clang / LLVM; MinGW-w64; Python. Licences are in the licenses folder; the EXE is
GPL-3.0 (it contains the ScarletNX renderer) and its source is published with this release.
Metroid Dread is (c) Nintendo. This project is not affiliated with or endorsed by Nintendo.
"""


ZLIB_VERSION = '1.4'   # work-profiler/build_zlib.py, ZLIB_TXT
RENHDRUM_SHA = '4961f1d3d03e64c74fbb0905c4b96c677b0744475defee9678a7007993885bfc'   # renhdrum.dll 0.9.1, see runtime/renhdrum/README.txt


def redist(name):
    """a DLL the game ships beside it: redist\\ (a clone's), else games\\ (the development folder's)"""
    for d in ('redist', 'games'):
        p = os.path.join(ROOT, d, name)
        if os.path.isfile(p): return p
    raise SystemExit('%s not found: put it in %s. zlib1.dll: work-profiler/build_zlib.py; SDL3.dll, libusb-1.0.dll, '
                     'libusb-1.0.30.tar.bz2: see runtime/sdl3/README.txt; renhdrum.dll: see runtime/renhdrum/README.txt' % (name, os.path.join(ROOT, 'redist')))


MANIFEST_UPDATER = 1   # see update_files


def player_file(r):
    """a path (with '/') the installed game writes itself: never part of a release or an update
    (fe_update.cpp player_file skips the same ones when it installs)"""
    low = r.lower()
    top = low.split('/')[0]
    return (low.endswith(('.ini', '.log', '.hints')) or top.endswith(('_data', '_build')) or low.endswith('_code.dll')
            or top in ('update_backup', 'update_tmp', 'shader_cache', 'captures', 'reports', 'save', 'mods', 'cheats')
            or low in ('update_journal.txt', 'performance.txt', 'threads.txt', 'console.txt', 'presents.csv'))


def signing_keys(exe):
    """[] while fe_sign.h holds no public key: updates aren't signed. Else the private keys, checked before a release is
    made: its EXE must know the public keys, and installed copies would refuse its update without a signature"""
    known = sign_update.update_keys()
    if not known: return []
    data = open(exe, 'rb').read()
    if not all(k.encode() in data for k in known):
        raise SystemExit('%s was built before the public key was put into runtime/dread_ui/fe_sign.h: build it again' % exe)
    return sign_update.release_keys(known)


def update_files(out, version):
    """update-<version>.zip and update.txt for the release in OUT/Metroid Dread (also: make_release.py update)"""
    seeds = signing_keys(os.path.join(out, 'Metroid Dread', 'Metroid Dread.exe'))
    dst = os.path.join(out, 'Metroid Dread')
    # in-place updates (runtime/dread_ui/fe_update.cpp): every file the release owns except the bundled compiler and
    # Python, in update-<version>.zip, and update.txt listing each with SHA-256 and size. The installed copy keeps
    # update.txt as the record of what is installed. Publish update.txt and the update zip as release assets too
    own = []
    for dp, dn, fn in os.walk(dst):
        rel_dir = os.path.relpath(dp, dst).replace(os.sep, '/')
        if rel_dir.startswith(('recompiler/clang', 'recompiler/python')):   # not updated in place
            continue
        for n in fn:
            if rel_dir == '.' and n == 'update.txt': continue   # the manifest itself
            r = n if rel_dir == '.' else rel_dir + '/' + n
            # what the game or a player writes (settings, logs, saves, game code, shader caches): in an update it would
            # replace every player's own. A release folder the game ran in is not a release
            if player_file(r):
                raise SystemExit('%s is in %s: the game ran in this folder. Make the release in a new folder.' % (r, dst))
            own.append(r)
    own.sort()
    pkg = 'update-%s.zip' % version
    pz = os.path.join(out, pkg)
    with zipfile.ZipFile(pz, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for r in own:
            zf.write(os.path.join(dst, r.replace('/', os.sep)), r)
    def sha(f):
        with open(f, 'rb') as h:
            return hashlib.sha256(h.read()).hexdigest()
    # docs/UPDATER.md: the line formats are frozen (updaters of 0.5.9 and later read them); 'updater N' is the lowest
    # updater level that can install this release (UPDATER_LEVEL in fe_update.cpp). Raise it only for a release that
    # plain file replacement can no longer install: older updaters skip the line and would install it anyway
    lines = ['# Metroid Dread PC update manifest (make_release.py)', 'version %s' % version, 'tag v%s' % version,
             'updater %d' % MANIFEST_UPDATER,
             'package %s %s %d' % (pkg, sha(pz), os.path.getsize(pz))]
    for r in own:
        f = os.path.join(dst, r.replace('/', os.sep))
        lines.append('file %s %d %s' % (sha(f), os.path.getsize(f), r))
    # the bundled Clang as a package of its own (extra / xfile lines): setup (dread/get_clang.py) checks recompiler\clang
    # against them and fetches the package when it isn't there or is damaged, as in installs from before 0.5.9, which
    # compiled with GCC. Updates themselves stay small. Publish clang-<version>.zip as a release asset with every release
    cl = os.path.join(dst, 'recompiler', 'clang')
    xs = []
    for dp, dn, fn in os.walk(cl):
        for n in fn:
            xs.append(os.path.relpath(os.path.join(dp, n), dst).replace(os.sep, '/'))
    xs.sort()
    xpkg = 'clang-%s.zip' % version
    xz = os.path.join(out, xpkg)
    with zipfile.ZipFile(xz, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for r in xs:
            zf.write(os.path.join(dst, r.replace('/', os.sep)), r)
    lines.append('extra %s %s %d' % (xpkg, sha(xz), os.path.getsize(xz)))
    for r in xs:
        f = os.path.join(dst, r.replace('/', os.sep))
        lines.append('xfile %s %d %s' % (sha(f), os.path.getsize(f), r))
    print('compiler: %s (%.1f MB, %d files)' % (xz, os.path.getsize(xz) / 2**20, len(xs)))
    text = '\n'.join(lines) + '\n'
    # updaters of 0.5.9 to 0.6.0 refuse a manifest over 1 MiB ("update information too large"): they could never update
    if len(text.encode()) > 900 * 1024:
        raise SystemExit('update.txt is %d KB: over the 900 KB limit that keeps 0.5.9-0.6.0 updaters working' % (len(text.encode()) >> 10))
    for f in (os.path.join(dst, 'update.txt'), os.path.join(out, 'update.txt')):
        with open(f, 'w', newline='\n') as h:
            h.write(text)
    if seeds:   # the release asset update.txt.sig, over exactly these bytes
        up = os.path.join(out, 'update.txt')
        sign_update.sign_file(up, seeds)
        if not sign_update.check_file(up, sign_update.update_keys()): raise SystemExit('update.txt is not signed correctly')
        print('signed: %s.sig (publish it with update.txt)' % up)
    print('update: %s (%.1f MB, %d files) + update.txt' % (pz, os.path.getsize(pz) / 2**20, len(own)))


def exe_version(exe):
    """'X.Y.Z' (or W.X.Y.Z) from the EXE's version info (runtime/app.rc), None without one"""
    d = open(exe, 'rb').read(); i = d.find('VS_VERSION_INFO'.encode('utf-16-le')); i = d.find(b'\xbd\x04\xef\xfe', i, i + 64) if i >= 0 else -1
    if i < 0: return None
    v = struct.unpack_from('<8H', d, i + 8); f, p = (v[1], v[0], v[3], v[2]), (v[5], v[4], v[7], v[6])
    return '.'.join(map(str, f if f[3] else f[:3])) if f == p else 'file %d.%d.%d.%d, product %d.%d.%d.%d' % (f + p)


def check_version(exe, version):
    """the number in the EXE's Properties is the release's: a new release can't ship with an old one"""
    v = exe_version(exe)
    if v != version:
        raise SystemExit('%s says version %s, not %s: build it with SWR_VERSION=%s set' % (exe, v or '(none)', version, version))


def release(out, exe, version):
    dst = os.path.join(out, 'Metroid Dread')
    if os.path.exists(dst):
        raise SystemExit('%s exists: choose a new folder' % dst)
    signing_keys(exe)   # a release that can't be signed stops here, not after everything is packed
    if b' deflate %s Copyright ' % ZLIB_VERSION.encode() not in open(redist('zlib1.dll'), 'rb').read():   # an older copy, one of them reported by a virus scanner
        raise SystemExit('%s is not zlib %s: make it with work-profiler/build_zlib.py' % (redist('zlib1.dll'), ZLIB_VERSION))
    if hashlib.sha256(open(redist('renhdrum.dll'), 'rb').read()).hexdigest() != RENHDRUM_SHA:
        raise SystemExit('%s is not the RenHDrum release runtime/renhdrum/README.txt names' % redist('renhdrum.dll'))
    if b'SDL_HDRumbleSetNoQueueBluetooth\0' not in open(redist('SDL3.dll'), 'rb').read():   # without them a Switch 2 Pro Controller gets no HD rumble
        raise SystemExit('%s was built without the patches in runtime/sdl3/patches (runtime/sdl3/README.txt)' % redist('SDL3.dll'))
    os.makedirs(dst)
    cp(exe, os.path.join(dst, 'Metroid Dread.exe'))
    for f in ('zlib1.dll', 'SDL3.dll', 'libusb-1.0.dll', 'renhdrum.dll'):
        cp(redist(f), os.path.join(dst, f))
    # Native Vulkan's pipeline list (shader hashes and pipeline state, no game code): its pipelines built at start
    # (and the vertex layouts its pipelines need where the GPU has no dynamic vertex input, as on AMD's driver)
    for f in ('pipeline_recipes_shipped.bin', 'pipeline_recipes_layouts.bin'):
        cp(os.path.join(ROOT, 'dread', f), os.path.join(dst, 'vulkan_native', f))
    rc = os.path.join(dst, 'recompiler')
    for f in RECOMPILER_PY:
        cp(os.path.join(ROOT, f), os.path.join(rc, f))
    cp(os.path.join(ROOT, 'dread', 'dread_setup.py'), os.path.join(rc, 'dread_setup.py'))
    for f in ('dread_v210_patches.json', 'romfs_v210.manifest', 'randovania.py', 'plugin_hooks.py', 'get_clang.py'):
        cp(os.path.join(ROOT, 'dread', f), os.path.join(rc, 'dread', f))
    for f in ('cpu.h', 'cpu_helpers.c', os.path.join('plugin', 'swr_plugin.h')):   # swr_plugin.h + cpu.h: what a code mod builds against
        cp(os.path.join(ROOT, 'runtime', f), os.path.join(rc, 'runtime', f))
    # venv: its small .exe starters aren't used, and virus scanners report one of them
    cptree(os.path.join(ROOT, 'python'), os.path.join(rc, 'python'), ignore=shutil.ignore_patterns('__pycache__', 'venv'))
    slim_clang(os.path.join(rc, 'clang'))
    lic = os.path.join(dst, 'licenses')
    for s, d in LICENSES:
        cp(os.path.join(ROOT, s), os.path.join(lic, d))
    open(os.path.join(lic, 'zlib-and-SDL3.txt'), 'w').write(ZLIB_TXT)
    cp(os.path.join(ROOT, 'runtime', 'sdl3', 'LICENSE-libusb.txt'), os.path.join(lic, 'libusb-LGPL-2.1.txt'))
    cp(redist('libusb-1.0.30.tar.bz2'), os.path.join(lic, 'libusb-1.0.30.tar.bz2'))   # LGPL: its source with it
    open(os.path.join(lic, 'MinGW-w64.txt'), 'w').write(MINGW_TXT)
    cp(os.path.join(CLANG, 'LICENSE.TXT'), os.path.join(lic, 'LLVM-mingw-Apache-2.0-with-LLVM-exception.txt'))
    open(os.path.join(lic, 'theboy181-patches.txt'), 'w').write(
        'The 60 FPS cutscene and 21:9 patches are ports of theboy181\'s Metroid Dread v2.1.0 patches\n'
        '(https://github.com/theboy181/switch-ptchtxt-mods); 21:9 commissioned by Nikorasu081.\n')
    open(os.path.join(dst, 'README.txt'), 'w', newline='\r\n').write(README)
    # RecompLauncher (recomplauncher.com): how it starts the game, its settings and where the saves are; next to the EXE
    cp(os.path.join(ROOT, 'dread', 'recomplauncher.json'), os.path.join(dst, 'recomplauncher.json'))
    update_files(out, version)
    # one zip to download (RecompLauncher picks a release file by "Windows" and "x64" in its name)
    z = os.path.join(out, 'MetroidDread-PC-v%s-Windows-x64.zip' % version)
    with zipfile.ZipFile(z, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as zf:
        for dp, dn, fn in os.walk(dst):
            for n in fn:
                p = os.path.join(dp, n); zf.write(p, os.path.relpath(p, out))
    size = sum(os.path.getsize(os.path.join(dp, n)) for dp, dn, fn in os.walk(dst) for n in fn)
    print('release: %s (%.0f MB), zip %s (%.0f MB)' % (dst, size / 2**20, z, os.path.getsize(z) / 2**20))


def snx_keep(s2=None):
    """the renderer files the build reads (runtime/snxvk/src_new): the sources build_snxvk2.py compiles, everything they
    #include (C and GLSL), the generator inputs and tools, our shader sources. For re-vendoring (runtime/snxvk/README.txt):
    upstream ScarletNX's other parts (its game-dump extractor, GUI, recompiler) are not built here and stay out of this
    repository"""
    import re
    s2 = s2 or os.path.join(ROOT, 'runtime', 'snxvk', 'src_new'); nx = os.path.join(s2, 'nx')
    b = open(os.path.join(ROOT, 'work-profiler', 'build_snxvk2.py'), encoding='utf-8').read()
    src = ''.join(re.findall(r"'([^']*)'", re.search(r"SRC = \((.*?)\)\.split\(\)", b, re.S).group(1))).split()
    for extra in re.findall(r"SRC \+= \[(.*?)\]", b, re.S):   # ScarletNX main 112db409's (common/ among them)
        src += re.findall(r"'([^']+)'", extra)
    src += ['gpu/vk/dlss.c', 'gpu/vk/vma.cpp', 'gpu/shader/maxwell_opcodes.def', 'runtime/settings.txt']
    src += re.findall(r"\('([^']+\.comp)'", b)
    todo = [os.path.join(nx, f) for f in src]
    for d in (os.path.join(nx, 'gpu', 'vk', 'shaders'), os.path.join(s2, 'tools')):
        for dp, dn, fn in os.walk(d): todo += [os.path.join(dp, n) for n in fn]
    keep = set()
    while todo:
        f = os.path.normpath(todo.pop())
        if f in keep or not os.path.isfile(f): continue
        keep.add(f)
        if f.endswith(('.c', '.h', '.cpp', '.comp', '.glsl', '.vert', '.frag', '.inc')):
            for inc in re.findall(r'#include "([^"]+)"', open(f, encoding='utf-8', errors='replace').read()):
                for base in (s2, nx, os.path.dirname(f)):
                    q = os.path.normpath(os.path.join(base, inc))
                    if os.path.isfile(q): todo.append(q); break
    return keep


if __name__ == '__main__':
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    if sys.argv[1] == 'release':
        exe = os.path.join(ROOT, 'bin', 'runtime_win64_win32.exe'); version = None
        args = sys.argv[3:]
        while args:   # --exe PATH or --exe=PATH (the spaced form was ignored before, which packaged bin\'s EXE)
            a = args.pop(0)
            if a == '--exe' and args: exe = args.pop(0)
            elif a.startswith('--exe='): exe = a[6:]
            elif a == '--version' and args: version = args.pop(0)
            elif a.startswith('--version='): version = a[10:]
            else: raise SystemExit('unknown argument: %s' % a)
        # the release EXE has the Play screen and no frame generation (SWR_RELEASE=1 with the front end)
        data = open(exe, 'rb').read()
        if b'RECOMPILED FOR PC' not in data or b'Lossless.dll' in data:
            raise SystemExit('%s is not a release build: build it with SWR_RELEASE=1 (and the front end)' % exe)
        if not version or not all(p.isdigit() for p in version.split('.')):
            raise SystemExit('--version X.Y.Z is required (it names the zips and the update manifest, e.g. --version 0.2.2)')
        check_version(exe, version)
        release(os.path.abspath(sys.argv[2]), exe, version)
    elif sys.argv[1] == 'update':   # remake the update files for an existing release folder: update OUT_DIR --version X.Y.Z
        args = sys.argv[3:]; version = args[1] if len(args) == 2 and args[0] == '--version' else (args[0][10:] if args and args[0].startswith('--version=') else None)
        if not version or not all(p.isdigit() for p in version.split('.')):
            raise SystemExit('usage: make_release.py update OUT_DIR --version X.Y.Z')
        check_version(os.path.join(os.path.abspath(sys.argv[2]), 'Metroid Dread', 'Metroid Dread.exe'), version)
        update_files(os.path.abspath(sys.argv[2]), version)
    else:
        raise SystemExit(__doc__)
