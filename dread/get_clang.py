"""The compiler of a Windows install, recompiler\\clang: checked before every setup, and fetched when it isn't there or
is damaged (installs that only had GCC, 0.5.0 and older; files a virus scanner took away). dread_setup.py uses it, so it
also works when an older EXE starts this version's setup right after an update.

The release's update.txt, next to the EXE, names the package and every file in it:
  extra <clang-x.y.z.zip> <sha256> <size>
  xfile <sha256> <size> recompiler/clang/...
The package is downloaded with WinHTTP (HTTPS only; the bundled Python has no SSL), a stopped download is continued,
every file is checked, and only a complete new folder replaces the old one."""
import ctypes, hashlib, os, shutil, subprocess, time, zipfile

REPO = 'https://github.com/yozander2009-stack/Metroid-Dread-Recomp/releases'
PREFIX = 'recompiler/clang/'
TRIES = 3


class Unavailable(Exception):
    """no usable compiler; str() says why and what the player can do"""


class NetError(Exception):
    pass


class Package:
    """what update.txt says about the compiler"""
    def __init__(self, text):
        self.version = self.tag = self.name = self.sha = ''
        self.size = 0; self.files = []   # (sha256, size, path below recompiler/clang/)
        for ln in text.splitlines():
            k, _, v = ln.partition(' ')
            if k == 'version': self.version = v
            elif k == 'tag': self.tag = v
            elif k == 'extra':
                w = v.split(' ')
                if len(w) == 3 and w[2].isdigit(): self.name, self.sha, self.size = w[0], w[1], int(w[2])
            elif k == 'xfile':
                w = v.split(' ', 2)
                if len(w) == 3 and w[1].isdigit() and w[2].startswith(PREFIX):
                    self.files.append((w[0], int(w[1]), w[2][len(PREFIX):]))
        bad = [p for h, s, p in self.files if len(h) != 64 or not p or '..' in p or ':' in p or '\\' in p or p[0] == '/']
        self.ok = bool(self.tag and self.files and len(self.sha) == 64 and self.size) and not bad and '/' not in self.name and '\\' not in self.name


def package(root):
    try:
        with open(os.path.join(root, 'update.txt'), encoding='utf-8', errors='replace') as f:
            return Package(f.read())
    except OSError:
        return Package('')


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for b in iter(lambda: f.read(1 << 20), b''):
            h.update(b)
    return h.hexdigest()


def wrong_files(folder, files, full):
    """the files that are missing or of another size; full: or with other contents (300 MB read)"""
    out = []
    for h, s, p in files:
        f = os.path.join(folder, *p.split('/'))
        try:
            if os.path.getsize(f) != s or (full and sha256(f) != h):
                out.append(p)
        except OSError:
            out.append(p)
    return out


def start_problem(exe):
    """None when the compiler starts, else what happened"""
    if not os.path.isfile(exe):
        return 'clang.exe is missing'
    try:
        r = subprocess.run([exe, '--version'], capture_output=True, timeout=120, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
    except (OSError, subprocess.SubprocessError) as e:
        return str(e)
    return None if r.returncode == 0 else 'exit code 0x%08X' % (r.returncode & 0xFFFFFFFF)


# ------------------------------------------------------------------ download
def http_file(url, path, size, progress):
    """url into path, going on after what is already there. WinHTTP: Windows' certificates and proxy settings, as in the
    Play screen's updater (fe_update.cpp http_get)"""
    local = url.startswith('http://127.0.0.1:')   # tests: a local server
    if not local and not url.startswith('https://'):
        raise NetError('refusing a non-HTTPS address')
    host, _, obj = url.split('://', 1)[1].partition('/')
    host, _, port = host.partition(':')
    V, W, D = ctypes.c_void_p, ctypes.c_wchar_p, ctypes.c_uint32
    lib = ctypes.WinDLL('winhttp', use_last_error=True)

    def fn(name, res, *args):
        f = getattr(lib, name); f.restype = res; f.argtypes = args
        return f
    close = fn('WinHttpCloseHandle', ctypes.c_int, V)
    opened = []

    def handle(h):
        if not h:
            raise NetError('error %d' % ctypes.get_last_error())
        opened.append(h)
        return h
    have = os.path.getsize(path) if os.path.isfile(path) else 0
    if have >= size:
        have = 0
    try:
        w_open = fn('WinHttpOpen', V, W, D, W, W, D); agent = 'MetroidDreadRecomp-setup'
        s = handle(w_open(agent, 4, None, None, 0) or w_open(agent, 0, None, None, 0))   # automatic proxy, else the default one
        fn('WinHttpSetTimeouts', ctypes.c_int, V, *[ctypes.c_int] * 4)(s, 10000, 10000, 15000, 30000)
        c = handle(fn('WinHttpConnect', V, V, W, ctypes.c_uint16, D)(s, host, int(port or 443), 0))
        r = handle(fn('WinHttpOpenRequest', V, V, W, W, W, W, V, D)(c, 'GET', '/' + obj, None, None, None, 0 if local else 0x00800000))
        head = 'Range: bytes=%d-\r\n' % have if have else None
        if not fn('WinHttpSendRequest', ctypes.c_int, V, W, D, V, D, D, ctypes.c_size_t)(r, head, 0xFFFFFFFF if head else 0, None, 0, 0, 0) \
                or not fn('WinHttpReceiveResponse', ctypes.c_int, V, V)(r, None):
            raise NetError('no connection, error %d' % ctypes.get_last_error())
        code, n = D(0), D(4)
        fn('WinHttpQueryHeaders', ctypes.c_int, V, D, W, V, V, V)(r, 19 | 0x20000000, None, ctypes.byref(code), ctypes.byref(n), None)
        if code.value not in (200, 206):
            raise NetError('the server answered %d' % code.value)
        if code.value == 200:
            have = 0   # the whole file again
        read = fn('WinHttpReadData', ctypes.c_int, V, V, D, V); buf = ctypes.create_string_buffer(1 << 18)
        with open(path, 'ab' if have else 'wb') as f:
            while True:
                if not read(r, buf, len(buf), ctypes.byref(n)):
                    raise NetError('the download was interrupted, error %d' % ctypes.get_last_error())
                if not n.value:
                    break
                f.write(memoryview(buf)[:n.value]); have += n.value
                progress(have / size)
        if have < size:
            raise NetError('the download was interrupted')
    finally:
        for h in reversed(opened):
            close(h)


def fetch(root, here, pkg, progress, log):
    """recompiler\\clang from the release's compiler package. What is downloaded stays in recompiler\\clang.tmp until the
    folder is in place, so a stopped setup goes on there"""
    tmp = os.path.join(here, 'clang.tmp'); zp = os.path.join(tmp, pkg.name); new = os.path.join(tmp, 'clang'); dst = os.path.join(here, 'clang')
    os.makedirs(tmp, exist_ok=True)
    for n in os.listdir(tmp):   # of a stopped try: only its download is good for something
        p = os.path.join(tmp, n)
        if os.path.isdir(p): shutil.rmtree(p)
        elif n != pkg.name: os.remove(p)
    need = pkg.size + sum(s for h, s, p in pkg.files) + (64 << 20)
    free = shutil.disk_usage(here).free + (os.path.getsize(zp) if os.path.isfile(zp) else 0)
    if os.environ.get('SWR_FE_TEST') and os.environ.get('SWR_TEST_FREE_MB'):   # tests: a nearly full disk
        free = int(os.environ['SWR_TEST_FREE_MB']) << 20
    if free < need:
        raise Unavailable('Not enough free space for the compiler on the drive of %s: %d MB needed, %d MB free. Make room, then try '
                          'again.' % (root, need >> 20, free >> 20))
    base = os.environ.get('SWR_UPDATE_URL', '')   # tests, as in fe_update.cpp
    url = '%s/%s' % (base, pkg.name) if base else '%s/download/%s/%s' % (REPO, pkg.tag, pkg.name)
    log('Compiler: fetching %s (%.0f MB)' % (url, pkg.size / 2**20))
    for t in range(TRIES):
        try:
            if not (os.path.isfile(zp) and os.path.getsize(zp) == pkg.size):
                http_file(url, zp, pkg.size, lambda x: progress('Downloading the compiler', '%.0f of %.0f MB' % (x * pkg.size / 2**20, pkg.size / 2**20)))
            if os.path.getsize(zp) == pkg.size and sha256(zp) == pkg.sha:
                break
            os.remove(zp)
            raise NetError('the download is damaged')
        except NetError as e:
            log('Compiler: try %d of %d: %s' % (t + 1, TRIES, e))
            if t == TRIES - 1:
                raise Unavailable('The compiler could not be downloaded (%s). Setup needs it once. Check the internet connection, then try '
                                  'again: it goes on where it stopped. Without internet on this PC, extract %s over this folder; '
                                  'saves and settings stay.' % (e, full_package(pkg)))
            time.sleep(2)
    try:
        with zipfile.ZipFile(zp) as z:
            for i, (h, s, p) in enumerate(pkg.files):
                f = os.path.join(new, *p.split('/')); os.makedirs(os.path.dirname(f), exist_ok=True); sh = hashlib.sha256()
                with z.open(PREFIX + p) as a, open(f, 'wb') as b:
                    for blk in iter(lambda: a.read(1 << 20), b''):
                        sh.update(blk); b.write(blk)
                if sh.hexdigest() != h:
                    raise Unavailable('The compiler package does not match its file list (%s). Get the newest version of this program from '
                                      '%s.' % (p, REPO))
                if not i % 50: progress('Unpacking the compiler', '%d of %d files' % (i, len(pkg.files)))
    except (zipfile.BadZipFile, KeyError) as e:
        raise Unavailable('The compiler package can\'t be read (%s). Get the newest version of this program from %s.' % (e, REPO))
    old = os.path.join(tmp, 'old')
    if os.path.lexists(dst): patient(os.rename, dst, old)
    try:
        patient(os.rename, new, dst)
    except OSError:
        if os.path.lexists(old): os.rename(old, dst)
        raise
    shutil.rmtree(tmp, ignore_errors=True)
    log('Compiler: %s is in place (%d files)' % (pkg.name, len(pkg.files)))


def patient(fn, *a):
    """a virus scanner looks into files it has just seen written, and Windows renames no folder with an open file"""
    for t in range(50):
        try:
            return fn(*a)
        except PermissionError:
            if t == 49: raise
            time.sleep(0.2)


def full_package(pkg):
    return 'MetroidDread-PC-v%s-Windows-x64.zip (%s)' % (pkg.version, REPO)


def ensure(here, verify, progress, log):
    """the path of a clang.exe that starts, fetched if needed. here: the recompiler folder; verify: every file's contents
    checked, not only its size"""
    root = os.path.dirname(here); dst = os.path.join(here, 'clang'); exe = os.path.join(dst, 'bin', 'clang.exe')
    pkg = package(root)
    wrong = wrong_files(dst, pkg.files, verify) if pkg.ok else []
    why = None if wrong else start_problem(exe)
    if not wrong and not why:
        return exe
    if pkg.ok and not wrong and not verify:   # there by size, but it doesn't start: look closer
        wrong = wrong_files(dst, pkg.files, True)
    log('Compiler: %s' % ('%d of %d files are missing or damaged (%s)' % (len(wrong), len(pkg.files), ', '.join(wrong[:3])) if wrong else 'does not start: %s' % why))
    if not pkg.ok:
        raise Unavailable('The compiler (recompiler\\clang) is missing or damaged, and update.txt next to the EXE doesn\'t say where to get '
                          'it. Extract the newest release (%s) over this folder; saves and settings stay.' % REPO)
    if wrong:
        try:
            fetch(root, here, pkg, progress, log)
        except OSError as e:
            raise Unavailable('The compiler could not be put into %s: %s. Close programs that use this folder and check the free space, '
                              'then try again.' % (dst, e.strerror or e))
        gone = wrong_files(dst, pkg.files, False); why = '%s is gone again' % gone[0] if gone else start_problem(exe)
        if not why:
            return exe
    raise Unavailable('The compiler (recompiler\\clang) is complete, but it can\'t be used: %s. An antivirus program is the usual reason: '
                      'allow the folder %s in it, then try again. If files are missing afterwards, extract %s over this folder; '
                      'saves and settings stay.' % (why, dst, full_package(pkg)))


def remove_gcc(here, log):
    """the GCC older versions compiled with (recompiler\\gcc, 300 MB): called after Clang has built the game. Only that
    folder, and only when it is the one a release put there: a folder of its own, not a link to somewhere else"""
    gcc = os.path.join(here, 'gcc'); old = os.path.join(here, 'gcc.old')   # renamed first: a removal that stops is finished by the next setup
    try:
        if os.path.isfile(os.path.join(gcc, 'Library', 'bin', 'gcc.exe')):
            if os.lstat(gcc).st_file_attributes & 0x400:   # a junction or symbolic link
                log('recompiler\\gcc is a link to another folder: left alone')
                return
            if os.path.isdir(old): shutil.rmtree(old)
            patient(os.rename, gcc, old)
        if os.path.isdir(old) and not os.lstat(old).st_file_attributes & 0x400:
            shutil.rmtree(old)
            log('The old compiler (recompiler\\gcc) was removed: Clang has built the game')
    except OSError as e:
        log('The old compiler (recompiler\\gcc) could not be removed completely: %s' % e)
