# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""redist\\zlib1.dll (x64), the zlib next to the game on Windows: zlib's official source, unchanged, compiled with llvm-mingw's
Clang and with zlib's own export list and version info (win32/zlib.def, win32/zlib1.rc). The same source and compiler give the
same file.

  python work-profiler\\build_zlib.py zlib-1.4.tar.gz [--clang DIR] [--out redist\\zlib1.dll]

Source: https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz (SHA-256 below; the script downloads nothing).
--clang: llvm-mingw (UCRT, x86_64), default SWR_RELEASE_CLANG or clang\\ in the repository root.
For a new version change SHA256 and DATE, dread/make_release.py's ZLIB_TXT and docs/BUILD-windows.md."""
import argparse, hashlib, io, os, struct, subprocess, sys, tarfile, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SHA256 = '02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584'   # zlib-1.4.tar.gz
DATE = '1793750400'   # 4 Nov 2026, zlib 1.4's release: the date in the DLL's header
SRC = 'adler32 compress crc32 deflate gzclose gzlib gzread gzwrite infback inffast inflate inftrees trees uncompr zutil'.split()
# what the game code (dread_v210_patches.json) and the runtime (fastload, gpu_gl, photo, prompts, suitcolor) load by name
USED = 'inflateInit2_ inflate inflateEnd zlibVersion deflateInit2_ deflate deflateEnd deflateBound compress2 compressBound'.split()


def pe(path):
    """(imported DLLs, exported names) of an x64 PE file"""
    b = open(path, 'rb').read(); p = struct.unpack_from('<I', b, 60)[0]; op = p + 24
    n, so = struct.unpack_from('<H', b, p + 6)[0], op + struct.unpack_from('<H', b, p + 20)[0]
    sec = [struct.unpack_from('<IIII', b, so + 40 * i + 8) for i in range(n)]
    off = lambda r: next(rp + r - va for vs, va, rs, rp in sec if va <= r < va + max(vs, rs))
    u4 = lambda o: struct.unpack_from('<I', b, o)[0]
    name = lambda r: b[off(r):b.index(b'\0', off(r))].decode()
    imp, q = [], off(u4(op + 120))
    while u4(q + 12): imp.append(name(u4(q + 12))); q += 20
    e = off(u4(op + 112)); t = off(u4(e + 32))
    return imp, {name(u4(t + 4 * i)) for i in range(u4(e + 24))}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('source'); ap.add_argument('--clang', default=os.environ.get('SWR_RELEASE_CLANG', os.path.join(ROOT, 'clang')))
    ap.add_argument('--out', default=os.path.join(ROOT, 'redist', 'zlib1.dll')); a = ap.parse_args()
    data = open(a.source, 'rb').read(); got = hashlib.sha256(data).hexdigest()
    if got != SHA256: raise SystemExit('%s: SHA-256 %s, expected %s' % (a.source, got, SHA256))
    tool = lambda n: os.path.join(os.path.abspath(a.clang), 'bin', 'x86_64-w64-mingw32-' + n + '.exe')
    if not os.path.isfile(tool('clang')): raise SystemExit('no llvm-mingw in ' + a.clang)
    env = dict(os.environ, SOURCE_DATE_EPOCH=DATE); out = os.path.abspath(a.out); os.makedirs(os.path.dirname(out), exist_ok=True)
    with tempfile.TemporaryDirectory() as td:
        run = lambda *c: subprocess.run(c, cwd=td, env=env, check=True)
        with tarfile.open(fileobj=io.BytesIO(data)) as t:   # only plain files of its top folder, by name
            for m in t.getmembers():
                p = m.name.split('/')[1:]
                if m.isreg() and (len(p) == 1 or p[:-1] == ['win32']) and p[-1].endswith(('.c', '.h', '.rc', '.def')):
                    f = os.path.join(td, *p); os.makedirs(os.path.dirname(f), exist_ok=True); open(f, 'wb').write(t.extractfile(m).read())
        run(tool('windres'), '-O', 'coff', '-i', 'win32/zlib1.rc', '-o', 'zlib1rc.o')
        for s in SRC: run(tool('clang'), '-O3', '-Wall', '-c', s + '.c', '-o', s + '.o')
        run(tool('clang'), '-shared', '-s', '-o', 'zlib1.dll', *[s + '.o' for s in SRC], 'zlib1rc.o', 'win32/zlib.def')
        d = open(os.path.join(td, 'zlib1.dll'), 'rb').read(); imp, exp = pe(os.path.join(td, 'zlib1.dll'))
        other = [i for i in imp if i.lower() != 'kernel32.dll' and not i.lower().startswith('api-ms-win-crt-')]
        if other: raise SystemExit('needs DLLs Windows 10 does not have: ' + ', '.join(other))
        if set(USED) - exp: raise SystemExit('not exported: ' + ', '.join(set(USED) - exp))
        open(out, 'wb').write(d)
    print('%s: %d bytes, SHA-256 %s\nneeds %s; %d exports' % (out, len(d), hashlib.sha256(d).hexdigest(), ', '.join(sorted(imp)), len(exp)))


if __name__ == '__main__': main()
