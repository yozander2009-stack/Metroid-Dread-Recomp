"""Sign the update lists of a release (Ed25519, RFC 8032): update.txt and update-linux.txt.

  sign_update.py keygen [KEYFILE]          make the key pair, once: the private key goes into KEYFILE, the public one is printed
  sign_update.py sign FILE... [--key KEYFILE]...     write FILE.sig
  sign_update.py verify FILE... [--pub HEX]          check FILE.sig against the public keys in runtime/dread_ui/fe_sign.h

KEYFILE is ~/.metroid-dread-recomp/update.key, or the SWR_UPDATE_KEY variable names it (more than one, separated as in PATH:
each adds its line to the .sig). It must be outside the repository, is never overwritten and never printed. Whoever has it
can sign updates; without it no installed copy takes an update any more: keep a copy somewhere safe and offline.
docs/UPDATER.md (Signed updates) has the whole procedure. Python's standard library only.
"""
import hashlib, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FE_SIGN = os.path.join(ROOT, 'runtime', 'dread_ui', 'fe_sign.h')   # UPDATE_KEYS: what the updaters check against
DEFAULT_KEY = os.path.join(os.path.expanduser('~'), '.metroid-dread-recomp', 'update.key')

# ---------------------------------------------------------------- Ed25519 (RFC 8032, 5.1), extended coordinates
P = 2**255 - 19
L = 2**252 + 27742317777372353535851937790883648493
D = -121665 * pow(121666, P - 2, P) % P
SQRT_M1 = pow(2, (P - 1) // 4, P)


def _add(p, q):
    a = (p[1] - p[0]) * (q[1] - q[0]) % P; b = (p[1] + p[0]) * (q[1] + q[0]) % P
    c = 2 * p[3] * q[3] * D % P; d = 2 * p[2] * q[2] % P
    e, f, g, h = b - a, d - c, d + c, b + a
    return e * f % P, g * h % P, f * g % P, e * h % P


def _mul(s, p):
    q = (0, 1, 1, 0)
    while s:
        if s & 1: q = _add(q, p)
        p = _add(p, p); s >>= 1
    return q


def _x(y, sign):
    if y >= P: return None
    x2 = (y * y - 1) * pow(D * y * y + 1, P - 2, P) % P
    if not x2: return None if sign else 0
    x = pow(x2, (P + 3) // 8, P)
    if (x * x - x2) % P: x = x * SQRT_M1 % P
    if (x * x - x2) % P: return None
    return P - x if x & 1 != sign else x


_GY = 4 * pow(5, P - 2, P) % P
_GX = _x(_GY, 0)
G = (_GX, _GY, 1, _GX * _GY % P)


def _pack(p):
    zi = pow(p[2], P - 2, P); x = p[0] * zi % P; y = p[1] * zi % P
    return (y | (x & 1) << 255).to_bytes(32, 'little')


def _unpack(b):
    y = int.from_bytes(b, 'little'); sign = y >> 255; y &= (1 << 255) - 1
    x = _x(y, sign)
    return None if x is None else (x, y, 1, x * y % P)


def _h(*parts): return int.from_bytes(hashlib.sha512(b''.join(parts)).digest(), 'little') % L


def _expand(seed):
    h = hashlib.sha512(seed).digest(); a = int.from_bytes(h[:32], 'little')
    return (a & ((1 << 254) - 8)) | (1 << 254), h[32:]


def public_key(seed): return _pack(_mul(_expand(seed)[0], G))


def sign(seed, msg):
    a, prefix = _expand(seed); pub = _pack(_mul(a, G))
    r = _h(prefix, msg); rs = _pack(_mul(r, G))
    return rs + ((r + _h(rs, pub, msg) * a) % L).to_bytes(32, 'little')


def verify(pub, msg, sig):
    if len(pub) != 32 or len(sig) != 64: return False
    a = _unpack(pub); r = _unpack(sig[:32]); s = int.from_bytes(sig[32:], 'little')
    if a is None or r is None or s >= L: return False
    p, q = _mul(s, G), _add(r, _mul(_h(sig[:32], pub, msg), a))
    return (p[0] * q[2] - q[0] * p[2]) % P == 0 and (p[1] * q[2] - q[1] * p[2]) % P == 0


# ---------------------------------------------------------------- keys
def update_keys(path=None):
    """the public keys the updaters are built with (empty list: updates aren't signed)"""
    path = path or FE_SIGN
    m = re.search(r'UPDATE_KEYS\[2\]\[65\]\s*=\s*\{\s*"([^"]*)"\s*,\s*"([^"]*)"\s*\}', open(path, encoding='utf-8').read())
    if not m: raise SystemExit('UPDATE_KEYS was not found in ' + path)
    keys = [k for k in m.groups() if k]
    for k in keys:
        if not re.fullmatch(r'[0-9a-f]{64}', k) or _unpack(bytes.fromhex(k)) is None:
            raise SystemExit('UPDATE_KEYS in %s holds something that is not a public key (64 lower-case hex digits)' % path)
    return keys


def key_files(given=()):
    env = [p for p in os.environ.get('SWR_UPDATE_KEY', '').split(os.pathsep) if p]
    return list(given) or env or [DEFAULT_KEY]


def read_key(path):
    try:
        with open(path, encoding='ascii') as f: lines = [l.strip() for l in f if l.strip() and not l.startswith('#')]
    except (OSError, UnicodeDecodeError) as e:
        raise SystemExit('the private key could not be read: %s\n(sign_update.py keygen makes one; SWR_UPDATE_KEY or --key names the file)' % (e if isinstance(e, OSError) else path))
    if len(lines) != 1 or not re.fullmatch(r'[0-9a-f]{64}', lines[0]):
        raise SystemExit('%s is not a private key made by sign_update.py keygen' % path)
    return bytes.fromhex(lines[0])


def keygen(path):
    path = os.path.realpath(path); d = path
    while os.path.dirname(d) != d:   # in this repository, or in any other: one "git add" away from being published
        d = os.path.dirname(d)
        if os.path.exists(os.path.join(d, '.git')) or os.path.normcase(d) == os.path.normcase(os.path.realpath(ROOT)):
            raise SystemExit('the private key must be outside the repository (%s): choose another folder' % d)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    seed = os.urandom(32); pub = public_key(seed).hex()
    try:
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)   # O_EXCL: a key that exists is never replaced
    except FileExistsError:
        raise SystemExit('%s exists: a key is never overwritten. Nothing was changed.' % path)
    with os.fdopen(fd, 'w', encoding='ascii', newline='\n') as f:
        f.write('# Metroid Dread Recomp: PRIVATE update signing key. Never share it or put it in a repository.\n# public key: %s\n%s\n' % (pub, seed.hex()))
    print('Private key written to %s\nKeep a copy somewhere safe and offline: without it no installed copy takes an update any more.\n' % path)
    print('Public key, for a free slot of UPDATE_KEYS in runtime/dread_ui/fe_sign.h:\n  %s' % pub)


# ---------------------------------------------------------------- files: <list>.sig, one line of hex per key
def sign_file(path, seeds):
    with open(path, 'rb') as f: data = f.read()   # exactly the bytes players download
    sigs = [sign(s, data) for s in seeds]
    if not all(verify(public_key(s), data, g) for s, g in zip(seeds, sigs)): raise SystemExit('signing failed: the new signature does not verify')
    with open(path + '.sig', 'w', encoding='ascii', newline='\n') as f: f.write(''.join(g.hex() + '\n' for g in sigs))


def check_file(path, keys):
    """the keys (hex) whose signature is in PATH.sig"""
    with open(path, 'rb') as f: data = f.read()
    try:
        with open(path + '.sig', encoding='ascii') as f: lines = [l.strip() for l in f if l.strip() and not l.startswith('#')]
    except (OSError, UnicodeDecodeError): return []
    sigs = [bytes.fromhex(l) for l in lines if re.fullmatch(r'[0-9a-fA-F]{128}', l)]
    return [k for k in keys if any(verify(bytes.fromhex(k), data, s) for s in sigs)]


def release_keys(keys, given=()):
    """the private keys a release is signed with; stops when none belongs to UPDATE_KEYS. Another one beside it is a key
    being given up: older copies still check with it"""
    files = key_files(given); seeds = [read_key(p) for p in files]; known = [public_key(s).hex() in keys for s in seeds]
    if not any(known):
        raise SystemExit('the public half of %s is not in UPDATE_KEYS (runtime/dread_ui/fe_sign.h): copies of this version would refuse its updates' % ', '.join(files))
    for p, k in zip(files, known):
        if not k: print('Note: %s is no longer in UPDATE_KEYS; signing with it too, for the older copies that still know it.' % p)
    return seeds


def main(argv):
    cmd, args = argv[0] if argv else '', argv[1:]; files, keys, pubs = [], [], []
    while args:
        a = args.pop(0)
        if a in ('--key', '--pub') and args: (keys if a == '--key' else pubs).append(args.pop(0))
        elif a.startswith('-'): raise SystemExit('unknown argument: %s' % a)
        else: files.append(a)
    if cmd == 'keygen' and len(files) <= 1 and not keys and not pubs:
        keygen(files[0] if files else key_files()[0])
    elif cmd == 'sign' and files and not pubs:
        known = update_keys()
        seeds = release_keys(known, keys) if known else [read_key(p) for p in key_files(keys)]
        if not known: print('Note: no public key is set in runtime/dread_ui/fe_sign.h yet, so nothing checks this signature.')
        for f in files: sign_file(f, seeds); print('%s.sig (%d signature%s)' % (f, len(seeds), 's' * (len(seeds) > 1)))
    elif cmd == 'verify' and files and not keys:
        known = pubs or update_keys(); bad = 0
        if not known: raise SystemExit('no public key is set in runtime/dread_ui/fe_sign.h: updates are not signed (or give --pub HEX)')
        if not all(re.fullmatch(r'[0-9a-f]{64}', k) for k in known): raise SystemExit('--pub takes 64 lower-case hex digits')
        for f in files:
            ok = check_file(f, known); bad += not ok
            print('%s: %s' % (f, 'signed by %s' % ', '.join(k[:16] + '...' for k in ok) if ok else 'NOT signed correctly'))
        return 1 if bad else 0
    else: raise SystemExit(__doc__)
    return 0


if __name__ == '__main__':
    raise SystemExit(main(sys.argv[1:]))
