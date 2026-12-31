# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Signed updates, with throw-away keys and the RFC 8032 test vectors (never the project's own key):
(1) dread/sign_update.py and runtime/ed25519/ed25519_verify.h agree: RFC vectors, random messages, changed bytes, other keys;
(2) the key tool: never into a repository, never over a key, never printed; .sig files; make_release.py stops without the key;
(3) the updaters (fe_update.cpp on Windows, fe_update_linux.cpp) against a server on 127.0.0.1: without a public key as
before, with one only a rightly signed list is used, and nothing is downloaded or replaced otherwise.
Run: python -B work-profiler/test_update_sign.py --cxx /path/to/g++
"""
import argparse, contextlib, hashlib, io, os, random, re, shutil, subprocess, sys, tempfile, threading, zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'dread'))
import make_release, sign_update as su

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
a = ap.parse_args()
WIN = os.name == 'nt'
ENV = dict(os.environ, PATH=str(Path(a.cxx).parent) + os.pathsep + os.environ['PATH'])
for k in ('SWR_UPDATE_KEY', 'SWR_UPDATE_URL', 'SWR_FE_TEST'): ENV.pop(k, None); os.environ.pop(k, None)
fails = 0


def check(name, cond, detail=''):
    global fails
    print('ok  ' if cond else 'FAIL', name, *([] if cond else [detail]))
    fails += not cond


def stops(fn, *x):
    """fn's SystemExit text, or None when it went through; and what it printed"""
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        try: fn(*x); e = None
        except SystemExit as err: e = str(err.code)
    return e, out.getvalue()


def cxx(src, exe, *flags):
    subprocess.run([a.cxx, '-O1', '-w', '-std=gnu++17', *flags, '-o', str(exe), str(src),
                    *(['-static', '-lwinhttp', '-lbcrypt'] if WIN else ['-lpthread'])], check=True, env=ENV)


# RFC 8032, 7.1: private key, public key, message, signature
RFC = [('9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60', 'd75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a', '',
        'e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b'),
       ('4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb', '3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c', '72',
        '92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00'),
       ('c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7', 'fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025', 'af82',
        '6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a'),
       ('833fe62409237b9d62ec77587520911e9a759cec1d19755b7da901b96dca3d42', 'ec172b93ad5e563bf4932c70e1245034c35467ef2efd4d64ebf819683467e2bf', hashlib.sha512(b'abc').hexdigest(),
        'dc2a4459e7369633a52b1bf277839a00201009a3efbf3ecb69bea2186c26b58909351fc9ac90b3ecfdfbc7c66431e0303dca179c138ac17ad9bef1177331a704')]


def test_verify(t):
    h = bytes.fromhex; rnd = random.Random(8032); cases = []   # (public key, signature, message, right?)
    for i, (sk, pk, msg, sig) in enumerate(RFC):
        check('RFC 8032 vector %d: public key and signature' % (i + 1), su.public_key(h(sk)).hex() == pk and su.sign(h(sk), h(msg)).hex() == sig)
        cases.append((h(pk), h(sig), h(msg), True))
    # every length around SHA-512's block edges (64 bytes of R and key come first), then a list as long as a real one
    for n in list(range(40, 70)) + [111, 112, 127, 128, 175, 176, 177, 191, 192, 193] + [rnd.randrange(3000) for _ in range(30)] + [420000]:
        sk, m = rnd.randbytes(32), rnd.randbytes(n); pk, sig = su.public_key(sk), su.sign(sk, m)
        cases.append((pk, sig, m, True))
        def flip(b): i = rnd.randrange(len(b) * 8); return b[:i // 8] + bytes([b[i // 8] ^ 1 << i % 8]) + b[i // 8 + 1:]
        cases += [(pk, flip(sig), m, False), (pk, sig, flip(m), False), (pk, sig, m + b'\r', False), (pk, sig, m[:-1], False),
                  (su.public_key(rnd.randbytes(32)), sig, m, False), (flip(pk), sig, m, False)]
        s = int.from_bytes(sig[32:], 'little') + su.L   # the same signature in its other, forbidden form
        if s < 1 << 256: cases.append((pk, sig[:32] + s.to_bytes(32, 'little'), m, False))
    cases += [(b'\2' + bytes(31), bytes(64), b'x', False), (b'\xff' * 32, b'\xff' * 64, b'x', False)]   # y = 2 is no point of the curve
    src = t / 'v.cpp'; src.write_text(r'''#include "dread_ui/fe_sign.h"
#include <cstdio>
#include <vector>
int main(int, char** v) { FILE* f = fopen(v[1], "rb"); unsigned n; unsigned char k[32], s[64];
  while (fread(&n, 4, 1, f) == 1) { std::vector<unsigned char> m(n + 1); fread(k, 1, 32, f); fread(s, 1, 64, f); if (n) fread(m.data(), 1, n, f); putchar('0' + ed25519_verify(s, m.data(), n, k)); }
  return 0; }''')
    (t / 'cases').write_bytes(b''.join(len(m).to_bytes(4, 'little') + pk + sig + m for pk, sig, m, _ in cases))
    exe = t / 'v.exe'; cxx(src, exe, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error', '-I', str(ROOT / 'runtime'))   # traps on any undefined arithmetic
    got = subprocess.run([str(exe), str(t / 'cases')], env=ENV, capture_output=True, text=True).stdout
    want = ''.join('01'[ok] for *_, ok in cases)
    check('C check: %d right signatures taken, %d wrong ones refused' % (want.count('1'), want.count('0')), got == want, [i for i, (x, y) in enumerate(zip(got, want)) if x != y][:9] or len(got))
    check('Python check agrees', ''.join('01'[su.verify(pk, m, sig)] for pk, sig, m, _ in cases) == want)


def fe_sign_with(keys):
    text = (ROOT / 'runtime/dread_ui/fe_sign.h').read_text(encoding='utf-8')
    text, n = re.subn(r'UPDATE_KEYS\[2\]\[65\] = \{[^}]*\}', 'UPDATE_KEYS[2][65] = {"%s", "%s"}' % (tuple(keys) + ('', ''))[:2], text); assert n == 1
    return text


def test_tool(t):
    k1, k2, fs = t / 'keys/one.key', t / 'keys/two.key', t / 'fe_sign.h'
    e, out = stops(su.keygen, str(k1)); seed = su.read_key(str(k1)); pub = su.public_key(seed).hex()
    check('keygen: the public key is printed, the private one is not', e is None and pub in out and seed.hex() not in out, (e, out))
    before = k1.read_bytes(); e, _ = stops(su.keygen, str(k1))
    check('keygen: an existing key is never overwritten', e and 'never overwritten' in e and k1.read_bytes() == before, e)
    for d in (ROOT / 'work-profiler/x.key', ROOT / 'none/x.key'):
        e, _ = stops(su.keygen, str(d)); check('keygen: refused in %s' % d.parent.name, e and 'outside the repository' in e and not d.parent.joinpath('x.key').exists() and not (ROOT / 'none').exists(), e)
    (t / 'other/.git').mkdir(parents=True); e, _ = stops(su.keygen, str(t / 'other/sub/x.key')); check('keygen: refused in any other repository', e and not (t / 'other/sub').exists(), e)
    if not WIN: check('keygen: only the owner can read it', k1.stat().st_mode & 0o77 == 0)
    stops(su.keygen, str(k2)); pub2 = su.public_key(su.read_key(str(k2))).hex()
    f = t / 'update.txt'; f.write_bytes(b'version 1.0.0\n'); real = su.FE_SIGN; su.FE_SIGN = str(fs)
    try:
        fs.write_text(fe_sign_with([pub]), encoding='utf-8')
        verify = lambda: subprocess.run([sys.executable, '-B', '-c', 'import sys; sys.path.insert(0, sys.argv[1]); import sign_update as s; s.FE_SIGN = sys.argv[2]; sys.exit(s.main(["verify", sys.argv[3]]))', str(ROOT / 'dread'), str(fs), str(f)], capture_output=True).returncode
        e, out = stops(su.main, ['sign', str(f), '--key', str(k1)]); check('sign, verify', e is None and verify() == 0, e)
        f.write_bytes(b'version 1.0.0\r\n'); check('verify: line ends changed: wrong', verify() == 1)
        e, _ = stops(su.main, ['sign', str(f), '--key', str(k2)]); check('sign: a key the updaters don\'t know is refused', e and 'UPDATE_KEYS' in e, e)
        fs.write_text(fe_sign_with([pub, pub2]), encoding='utf-8')
        stops(su.main, ['sign', str(f), '--key', str(k1), '--key', str(k2)]); check('sign: with two keys, one line each', len((t / 'update.txt.sig').read_text().split()) == 2 and su.check_file(str(f), [pub, pub2]) == [pub, pub2])
        fs.write_text(fe_sign_with([pub2]), encoding='utf-8'); f.with_name('update.txt.sig').unlink()
        e, _ = stops(su.main, ['sign', str(f), '--key', str(k1), '--key', str(k2)]); check('sign: with a key being given up beside the new one', e is None and su.check_file(str(f), [pub, pub2]) == [pub, pub2], e)
        # make_release.py update: on a small made-up release folder
        rel = t / 'out/Metroid Dread'; (rel / 'recompiler').mkdir(parents=True); (rel / 'recompiler/a.py').write_text('1'); exe = rel / 'Metroid Dread.exe'; sig = t / 'out/update.txt.sig'
        make = lambda: stops(make_release.update_files, str(t / 'out'), '1.2.3')[0]
        fs.write_text(fe_sign_with([]), encoding='utf-8'); exe.write_bytes(b'exe'); e = make(); check('make_release: no public key: as before, no .sig', e is None and (t / 'out/update.txt').is_file() and not sig.exists(), e)
        fs.write_text(fe_sign_with([pub]), encoding='utf-8'); os.environ['SWR_UPDATE_KEY'] = str(k1)
        e = make(); check('make_release: an EXE without the public key stops it', e and 'build it again' in e and not sig.exists(), e)
        exe.write_bytes(b'exe ' + pub.encode()); os.environ['SWR_UPDATE_KEY'] = str(t / 'none.key')
        e = make(); check('make_release: without the private key it stops', e and 'could not be read' in e and not sig.exists(), e)
        os.environ['SWR_UPDATE_KEY'] = str(k2); e = make(); check('make_release: with another key it stops', e and 'UPDATE_KEYS' in e and not sig.exists(), e)
        os.environ['SWR_UPDATE_KEY'] = str(k1); e = make(); check('make_release: signed', e is None and su.check_file(str(t / 'out/update.txt'), [pub]) == [pub] and not (rel / 'update.txt.sig').exists(), e)
        os.environ['SWR_UPDATE_KEY'] = str(t / 'none.key'); e, _ = stops(make_release.release, str(t / 'out2'), str(exe), '1.2.3')
        check('make_release: a whole release stops before anything is packed', e and not (t / 'out2').exists(), e)
        fs.write_text(fe_sign_with(['12ab']), encoding='utf-8'); e = make(); check('a wrong public key in the source is an error, not "no key"', e and 'not a public key' in e, e)
    finally: su.FE_SIGN = real; os.environ.pop('SWR_UPDATE_KEY', None)


HARNESS = r'''#include "dread_ui/@SRC@"
#include <sys/stat.h>
#ifdef _WIN32
#define SEP "\\"
#define NAP(ms) Sleep(ms)
#else
#define SEP "/"
#define NAP(ms) usleep((ms) * 1000)
#endif
namespace fe { Paths P;
std::string join(const std::string& x, const std::string& y) { return y.empty() ? x : x + SEP + y; }
bool file_exists(const std::string& p) { struct stat s; return stat(p.c_str(), &s) == 0 && S_ISREG(s.st_mode); }
long long file_size(const std::string& p) { struct stat s; return stat(p.c_str(), &s) == 0 ? (long long)s.st_size : -1; }
#ifdef _WIN32
bool make_dirs(const std::string& p) { for (size_t i = 3; i <= p.size(); i++) if (i == p.size() || p[i] == '\\') CreateDirectoryA(p.substr(0, i).c_str(), nullptr); return true; }
std::string utf8(const std::wstring& w) { return std::string(w.begin(), w.end()); } std::wstring wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }
#else
bool make_dirs(const std::string& p) { for (size_t i = 1; i <= p.size(); i++) if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0755); return true; }
#endif
std::string now_stamp() { return "now"; }
bool zip_extract(const std::string& z, const std::string& d, std::string*) { make_dirs(d); return !system(("%SystemRoot%\\System32\\tar.exe -xf \"" + z + "\" -C \"" + d + "\"").c_str()); }
std::string read_text(const std::string& p) { FILE* f = fopen(p.c_str(), "rb"); if (!f) return ""; std::string s; int c; while ((c = fgetc(f)) != EOF) s += (char)c; fclose(f); return s; }
bool write_text(const std::string& p, const std::string& s) { FILE* f = fopen(p.c_str(), "wb"); if (!f) return false; fwrite(s.data(), 1, s.size(), f); fclose(f); return true; } }
int main(int, char** v) { using namespace fe; P.exedir = v[1]; P.exename = "Game"; UpStage a;
  update_check_async(); while ((a = update_state().stage) == UP_CHECKING) NAP(10);
  update_install_async(); while (update_state().stage == UP_DOWNLOADING) NAP(10);
  UpdateState u = update_state(); printf("%d|%d|%s|%s", a, u.stage, u.latest.c_str(), u.error.c_str()); return 0; }
'''
STAGE = {'current': '2', 'available': '3', 'installed': '5', 'error': '7'}   # fe.h UpStage


def updater(t, name, keys, shim=False):
    """the updater built with these public keys: a copy of its folder with only UPDATE_KEYS changed"""
    d = t / name; ui = d / 'dread_ui'; ui.mkdir(parents=True); shutil.copytree(ROOT / 'runtime/ed25519', d / 'ed25519')
    src = 'fe_update.cpp' if WIN and not shim else 'fe_update_linux.cpp'; pre = []
    shutil.copy(ROOT / 'runtime/lang_packs.h', d); shutil.copy(ROOT / 'runtime/dread_ui/fe.h', ui); (ui / 'fe_sign.h').write_text(fe_sign_with(keys), encoding='utf-8')
    text = (ROOT / 'runtime/dread_ui' / src).read_text(encoding='utf-8')
    if shim:   # the Linux file on Windows: POSIX stand-ins (as in test_linux_undo.py), and curl reads the served folder
        from_ = 'static int run(const std::vector<std::string>& argv, std::string* out) {'; assert text.count(from_) == 1
        text = text.replace(from_, r'''static int run(const std::vector<std::string>& argv, std::string* out) {
    std::string u = argv.back(), n = u.substr(u.find_last_of('/') + 1), p = std::string(getenv("SERVED")) + "/" + n;
    FILE* l = fopen((std::string(getenv("SERVED")) + "/requests").c_str(), "ab"); fprintf(l, "%s\n", n.c_str()); fclose(l);
    if (argv[0] != "curl" || !file_exists(p)) return 22; if (out) *out = read_text(p); return 0; }
static int run_real(const std::vector<std::string>& argv, std::string* out) {''')
        undo = (ROOT / 'work-profiler/test_linux_undo.py').read_text(encoding='utf-8'); stubs = re.search(r"SHIM = r'''(.*?)'''", undo, re.S).group(1)
        (d / 'shim/sys').mkdir(parents=True); (d / 'shim/sys/wait.h').write_text(''); (d / 'shim/shim.h').write_text(stubs); pre = ['-I', str(d / 'shim'), '-include', str(d / 'shim/shim.h')]
    (ui / src).write_text(text, encoding='utf-8'); (d / 'h.cpp').write_text(HARNESS.replace('@SRC@', src)); exe = d / 'h.exe'
    cxx(d / 'h.cpp', exe, *pre, '-I', str(d)); return exe


def test_updater(t, shim=False):
    print('-- %s' % ('fe_update.cpp' if WIN and not shim else 'fe_update_linux.cpp'))
    served = t / 'served'; served.mkdir(); lst = 'update.txt' if WIN and not shim else 'update-linux.txt'; asked = []; broken = set()

    class H(BaseHTTPRequestHandler):
        def do_GET(self):
            n = self.path.lstrip('/'); asked.append(n); f = served / n
            if n in broken: self.send_error(500); return
            if not f.is_file(): self.send_error(404); return
            d = f.read_bytes(); self.send_response(200); self.send_header('Content-Length', str(len(d))); self.end_headers(); self.wfile.write(d)
        def log_message(self, *x): pass
    srv = ThreadingHTTPServer(('127.0.0.1', 0), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
    old, new, other = b'\1' * 32, b'\2' * 32, b'\3' * 32; pub = lambda s: su.public_key(s).hex()
    new_file = b'new file\n'
    if lst == 'update.txt':
        with zipfile.ZipFile(served / 'update-1.2.0.zip', 'w') as z: z.writestr('a.txt', new_file)
        pkg = served / 'update-1.2.0.zip'
    else: pkg = served / 'Game-x86_64.AppImage'; pkg.write_bytes(new_file)
    sha = lambda b: hashlib.sha256(b).hexdigest()

    def manifest(version):
        m = '# made up\nversion %s\ntag v%s\nupdater 1\npackage %s %s %d\n' % (version, version, pkg.name, sha(pkg.read_bytes()), pkg.stat().st_size)
        return (m + ('file %s %d a.txt\n' % (sha(new_file), len(new_file)) if lst == 'update.txt' else 'recompiler x\n')).encode()

    def run(exe, data, sig):
        g = Path(tempfile.mkdtemp(dir=t)); (g / 'update.txt').write_text('version 1.1.0\n'); (g / 'a.txt').write_text('old'); (g / 'Game.AppImage').write_text('old'); (served / lst).write_bytes(data)
        (served / 'requests').unlink(missing_ok=True); (served / (lst + '.sig')).unlink(missing_ok=True); asked.clear()
        if sig is not None: (served / (lst + '.sig')).write_bytes(sig)
        r = subprocess.run([str(exe), str(g)], env=dict(ENV, SWR_UPDATE_URL='http://127.0.0.1:%d' % srv.server_port, SERVED=str(served), APPIMAGE=str(g / 'Game.AppImage').replace('\\', '/')), capture_output=True, text=True, timeout=60).stdout.split('|')
        same = sorted(p.name for p in g.iterdir()) == ['Game.AppImage', 'a.txt', 'update.txt'] and (g / 'a.txt').read_text() == 'old' and (g / 'Game.AppImage').read_text() == 'old' and (g / 'update.txt').read_text() == 'version 1.1.0\n'
        req = (served / 'requests').read_text().split() if (served / 'requests').exists() else list(asked)
        return r, same, req
    line = lambda s, d: (su.sign(s, d).hex() + '\n').encode()
    m = manifest('1.2.0'); wrong = "This update isn't signed correctly"
    exe = updater(t, 'none', [], shim); r, _, req = run(exe, m, None)
    check('no public key: offered as before, no .sig asked for', r[0] == STAGE['available'] and lst + '.sig' not in req, (r, req))
    exe = updater(t, 'one', [pub(old)], shim)
    r, same, req = run(exe, m, line(old, m)); check('signed: offered', r[0] == STAGE['available'] and r[2] == '1.2.0', r)
    if not shim: check('signed: installed', r[1] == STAGE['installed'] and not same, r)
    changed = manifest('1.3.0')
    for name, data, sig in (('no .sig', m, None), ('empty .sig', m, b''), ('another list\'s signature', changed, line(old, m)), ('one byte more', m + b'\n', line(old, m)),
                            ('line ends changed', m.replace(b'\n', b'\r\n'), line(old, m)), ('another key', m, line(other, m)), ('cut short', m, line(old, m)[:-3]),
                            ('a web page instead', m, b'<html>\n' * 40), ('unreadable list, unsigned', b'x', None)):
        r, same, req = run(exe, data, sig)
        check('refused: %s' % name, r[0] == r[1] == STAGE['error'] and r[3] == wrong and same and req == [lst, lst + '.sig'], (r, same, req))
    r, _, _ = run(exe, m, b'# note\r\n\r\n' + line(other, m).strip() + b' \r\n' + line(old, m)); check('several lines, one good: offered', r[0] == STAGE['available'], r)
    o = manifest('1.0.0'); r, same, _ = run(exe, o, line(old, o)); check('an older signed release is not offered', r[0] == r[1] == STAGE['current'] and same, r)
    if lst != 'update.txt':
        w = m.replace(b'.AppImage', b'.zip'); r, same, _ = run(exe, w, line(old, w)); check('a signed list for Windows is refused on Linux', r[0] == STAGE['error'] and same, r)
    if not shim:
        broken.add(lst + '.sig'); r, same, _ = run(exe, m, line(old, m)); broken.clear(); check('the server fails on the .sig: an error, nothing changed', r[0] == STAGE['error'] and same, r)
    both = updater(t, 'both', [pub(old), pub(new)], shim); r, _, _ = run(both, m, line(new, m)); check('key change: the second key counts too', r[0] == STAGE['available'], r)
    gone = updater(t, 'gone', ['', pub(new)], shim); r, same, _ = run(gone, m, line(old, m)); check('key change: a removed key no longer counts', r[3] == wrong and same, r)
    r, _, _ = run(gone, m, line(old, m) + line(new, m)); check('key change: a release signed with both', r[0] == STAGE['available'], r)
    bad = updater(t, 'bad', ['12ab'], shim); r, same, _ = run(bad, m, line(old, m)); check('a mistyped public key refuses every update', r[3] == wrong and same, r)
    srv.shutdown()


with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as td:
    for i, (fn, x) in enumerate([(test_verify, ()), (test_tool, ()), (test_updater, ())] + ([(test_updater, (True,))] if WIN else [])):
        d = Path(td).resolve() / str(i); d.mkdir(); fn(d, *x)
print('%d FAILED' % fails if fails else 'PASS'); raise SystemExit(bool(fails))
