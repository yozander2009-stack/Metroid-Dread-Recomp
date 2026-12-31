"""Moves the Linux (AppImage) installation of Metroid Dread to another folder or drive (issues #137, #142).

The AppImage installs the game in one folder (AppRun: METROID_DREAD_HOME, else the folder named in
~/.config/MetroidDreadRecomp/game-folder, else ~/.local/share/MetroidDreadRecomp). The Play / setup screen
(dread_ui/fe.cpp) runs this script with the AppImage's own Python:

  move_install.py check SRC PICKED [--keep NAME] [--skip FILE]
      says where the game would go and whether that can work, as one line:
      @@I <mode> <bytes> <free> <dest>   mode: move (same drive: renamed), copy (another drive), use (PICKED already
                                       holds an installation: nothing is moved)
      @@E <message>                    it can't (not writable, programs can't run there, not enough space...)
  move_install.py move SRC DEST CONF [--keep NAME] [--skip FILE]
      moves it with progress (@@P lines, read like dread_setup.py's), then names DEST in CONF and prints @@D.
  move_install.py use DEST CONF
      only names DEST in CONF (an installation that is already there).

Nothing is deleted before the copy is complete and checked: every file's size, and the content of every file up to
4 MB (saves, settings, cheats). Until CONF is written the game keeps running from SRC; a stopped move is continued by
running it again (files already copied are kept). --keep NAME leaves a top-level entry of SRC where it is (the save
backups in the default folder), --skip FILE a file (the AppImage itself, when it sits in the game folder).
"""
import hashlib
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import time

PROGRAM = 'Metroid Dread'          # the program AppRun puts in the game folder
DATA = PROGRAM + '_data'
DEFAULT_NAME = 'MetroidDreadRecomp'
MARK = '.moving'                   # in DEST while a move is not finished
CHECK_LIMIT = 4 << 20              # files up to this size are compared byte for byte after copying
SPARE = 256 << 20                  # free space left over after a copy


class Fail(Exception):
    pass


def P(pct, stage, detail=''):
    print('@@P %.1f %s|%s' % (pct, stage, detail), flush=True)


def log(s):
    print(s, flush=True)


def gb(n):
    return '%.1f GB' % (n / 2**30)


def is_install(d):
    # RecompLauncher's setup leaves <DATA>/setup.ok beside the AppImage: that folder is no installation
    return os.path.isfile(os.path.join(d, DATA, 'exefs', 'main')) or os.path.isfile(os.path.join(d, PROGRAM))


def inside(a, b):
    """a is b or inside b"""
    a, b = os.path.realpath(a), os.path.realpath(b)
    return a == b or a.startswith(b.rstrip('/') + '/')


def nearest(p):
    p = os.path.abspath(p)
    while not os.path.exists(p):
        p = os.path.dirname(p)
    return p


def entries(src, keep, skip):
    """(relative path, is dir, size) of everything to move, parents first"""
    out = []
    for root, dirs, files in os.walk(src):
        rel_root = os.path.relpath(root, src)
        if rel_root == '.':
            dirs[:] = [d for d in dirs if d not in keep]
            files = [f for f in files if f not in keep]
        dirs.sort(); files.sort()
        for d in list(dirs):
            full = os.path.join(root, d)
            rel = os.path.normpath(os.path.join(rel_root, d))
            if os.path.islink(full):
                out.append((rel, False, 0)); dirs.remove(d)   # a link: moved as a link, never followed
            else:
                out.append((rel, True, 0))
        for f in files:
            full = os.path.join(root, f)
            if any(os.path.realpath(full) == os.path.realpath(s) for s in skip if os.path.exists(s)):
                continue
            rel = os.path.normpath(os.path.join(rel_root, f))
            out.append((rel, False, 0 if os.path.islink(full) else os.lstat(full).st_size))
    return out


def programs_run(folder):
    """None when a program in folder can run, else why not"""
    try:
        if os.statvfs(folder).f_flag & getattr(os, 'ST_NOEXEC', 8):
            return 'the drive is mounted with "noexec"'
    except OSError:
        pass
    fd, path = tempfile.mkstemp(prefix='.mdr-exec-test-', suffix='.sh', dir=folder)
    try:
        with os.fdopen(fd, 'w') as f:
            f.write('#!/bin/sh\nexit 0\n')
        try:
            os.chmod(path, 0o755)
        except OSError:                                 # FAT: no permissions to set (then starting it tells)
            pass
        try:
            r = subprocess.run([path], stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=20)
        except OSError as e:
            return 'programs on it can\'t be started (%s)' % (e.strerror or e)
        if r.returncode != 0:
            return 'programs on it can\'t be started (exit code %d)' % r.returncode
    finally:
        try: os.remove(path)
        except OSError: pass
    return None


def same_drive(src, dest):
    """True when the entries of src can be renamed into dest (tried with a test file: btrfs subvolumes, bind mounts
    and the like give different answers than comparing devices)"""
    probe_dir = nearest(dest)
    fd, t = tempfile.mkstemp(prefix='.mdr-move-test-', dir=src)
    os.close(fd)
    to = os.path.join(probe_dir, os.path.basename(t))
    try:
        os.rename(t, to)
    except OSError:                                     # EXDEV, or a drive that refuses it: copied instead
        os.remove(t)
        return False
    os.remove(to)
    return True


def can_rename(src, dest, skip):
    # a skipped file deeper than the top level would leave with its folder if that were renamed: copied then
    nested = any(inside(x, src) and os.path.dirname(os.path.realpath(x)) != os.path.realpath(src) for x in skip if os.path.exists(x))
    return not nested and same_drive(src, dest)


def destination(src, picked):
    """where the game goes for a picked folder, and whether an installation is already there"""
    picked = os.path.abspath(os.path.expanduser(picked))
    if not os.path.isdir(picked):
        raise Fail('The folder %s does not exist.' % picked)
    if is_install(picked) and not os.path.exists(os.path.join(picked, MARK)):
        dest = picked
    elif not os.listdir(picked) or os.path.exists(os.path.join(picked, MARK)):
        dest = picked                                   # an empty folder, or a move that was stopped
    else:
        dest = os.path.join(picked, DEFAULT_NAME)       # a drive or a folder with other things in it: a folder of its own
        if os.path.exists(dest) and not os.path.isdir(dest):
            raise Fail('%s exists and is not a folder.' % dest)
    if os.path.realpath(dest) == os.path.realpath(src):
        raise Fail('The game is already installed in %s.' % dest)
    if inside(dest, src):
        raise Fail('Pick a folder outside the current game folder (%s).' % src)
    if inside(src, dest):
        raise Fail('Pick a folder that does not contain the current game folder (%s).' % src)
    if os.path.isdir(dest) and os.listdir(dest) and not is_install(dest) and not os.path.exists(os.path.join(dest, MARK)):
        raise Fail('%s already has other files in it. Pick an empty folder, or a drive or folder to put a "%s" folder in.' % (dest, DEFAULT_NAME))
    return dest, is_install(dest) and not os.path.exists(os.path.join(dest, MARK))


def check(src, picked, keep, skip):
    dest, existing = destination(src, picked)
    if existing:
        if not os.access(dest, os.W_OK | os.X_OK):
            raise Fail('You can\'t write to %s (it belongs to another user).' % dest)
        return 'use', 0, shutil.disk_usage(dest).free, dest
    base = nearest(dest)
    if not os.access(base, os.W_OK | os.X_OK):
        raise Fail('You can\'t write to %s (it belongs to another user, or the drive is read-only). Pick a folder you '
                   'own, for example one in your home folder on that drive, or change the folder\'s owner.' % base)
    why = programs_run(base)
    if why:
        raise Fail('The game can\'t run from %s: %s. Pick another drive, or mount this one so programs can run from it '
                   '(drives formatted FAT32 can\'t hold the game; ext4, btrfs, NTFS or exFAT can).' % (base, why))
    total = sum(s for _, _, s in entries(src, keep, skip))
    free = shutil.disk_usage(base).free
    if can_rename(src, dest, skip):
        return 'move', total, free, dest
    if free < total + SPARE:
        raise Fail('Not enough free space on the drive of %s: %s free, %s needed.' % (base, gb(free), gb(total + SPARE)))
    return 'copy', total, free, dest


def write_conf(conf, dest):
    os.makedirs(os.path.dirname(conf), exist_ok=True)
    tmp = conf + '.tmp'
    with open(tmp, 'w') as f:
        f.write(dest + '\n')
    os.replace(tmp, conf)
    log('The game folder is now %s (remembered in %s)' % (dest, conf))


def file_hash(p):
    h = hashlib.sha256()
    with open(p, 'rb') as f:
        for blk in iter(lambda: f.read(1 << 20), b''):
            h.update(blk)
    return h.hexdigest()


def live(rel):
    # the game's own log and lock and the setup log are written while the move runs (the move logs into
    # setup.log): copied, but not compared
    return os.sep not in rel and rel.endswith(('.log', '.lock'))


def copy_one(s, d, on_bytes):
    st = os.lstat(s)
    if stat.S_ISLNK(st.st_mode):
        if os.path.lexists(d):
            os.remove(d)
        try:
            os.symlink(os.readlink(s), d)
        except OSError:                                 # a drive without links (exFAT): the file it points to
            if os.path.isfile(s):
                shutil.copyfile(s, d)
        return
    try:
        dt = os.stat(d)
        if dt.st_size == st.st_size and abs(dt.st_mtime - st.st_mtime) < 2.5:   # copied by a move that was stopped
            on_bytes(st.st_size); return
    except OSError:
        pass
    part = d + '.part'
    with open(s, 'rb') as f, open(part, 'wb') as o:
        for blk in iter(lambda: f.read(4 << 20), b''):
            o.write(blk); on_bytes(len(blk))
        o.flush(); os.fsync(o.fileno())
    try: os.chmod(part, stat.S_IMODE(st.st_mode))
    except OSError: pass                                # exFAT / NTFS without permissions
    os.replace(part, d)
    try: os.utime(d, ns=(st.st_atime_ns, st.st_mtime_ns))   # setup reuses compiled objects by their dates
    except OSError: pass


def move(src, dest, conf, keep, skip):
    t0 = time.time()
    if os.path.realpath(dest) == os.path.realpath(src) or inside(dest, src) or inside(src, dest):
        raise Fail('The new folder must be outside the current one.')
    items = entries(src, keep, skip)
    total = sum(s for _, _, s in items) or 1
    os.makedirs(dest, exist_ok=True)
    open(os.path.join(dest, MARK), 'w').close()
    log('Moving the game from %s to %s (%s, %d files)' % (src, dest, gb(total), sum(1 for _, isdir, _ in items if not isdir)))
    P(1, 'Moving the game', '')
    if can_rename(src, dest, skip):
        # the same drive: each top-level entry renamed, nothing copied
        top = {r.split(os.sep)[0] for r, _, _ in items}
        names = sorted(n for n in os.listdir(src) if n in top)
        moved = []
        for i, n in enumerate(names):
            s, d = os.path.join(src, n), os.path.join(dest, n)
            try:
                if os.path.lexists(d):   # left by a move that was stopped: kept, it can be the only copy of the saves
                    os.rename(d, '%s.old-%d' % (d, time.time_ns()))
                os.rename(s, d)
            except OSError:
                for m in reversed(moved):               # all of it back, so the game stays whole in its old folder
                    os.rename(os.path.join(dest, m), os.path.join(src, m))
                raise
            moved.append(n)
            P(1 + 98 * (i + 1) / max(1, len(names)), 'Moving the game', n)
        log('Moved by renaming %d entries (same drive)' % len(names))
    else:
        done = [0]; last = [0.0]

        def on_bytes(n):
            done[0] += n
            now = time.time()
            if now - last[0] > 0.25:
                last[0] = now
                P(1 + 88 * done[0] / total, 'Copying the game', '%s of %s' % (gb(done[0]), gb(total)))
        for rel, isdir, _ in items:
            s, d = os.path.join(src, rel), os.path.join(dest, rel)
            if isdir:
                os.makedirs(d, exist_ok=True)
            else:
                copy_one(s, d, on_bytes)
        # checked before anything is deleted
        P(90, 'Checking the copy', '')
        bad = []
        for k, (rel, isdir, size) in enumerate(items):
            if isdir:
                continue
            s, d = os.path.join(src, rel), os.path.join(dest, rel)
            if live(rel):
                if not os.path.isfile(d):
                    bad.append(rel)
                continue
            if os.path.islink(s):
                if not os.path.lexists(d):
                    bad.append(rel)
                continue
            if not os.path.isfile(d) or os.path.getsize(d) != size or (size <= CHECK_LIMIT and file_hash(s) != file_hash(d)):
                bad.append(rel)
            if k % 200 == 0:
                P(90 + 5 * k / max(1, len(items)), 'Checking the copy', '')
        if bad:
            raise Fail('%d files did not copy correctly (for example %s). Nothing was deleted: the game still runs from %s.'
                       % (len(bad), ', '.join(bad[:3]), src))
        log('Copy checked: %d files' % sum(1 for _, isdir, _ in items if not isdir))
    os.remove(os.path.join(dest, MARK))
    write_conf(conf, dest)
    # the old copy goes only now, entry by entry (what --keep / --skip named stays)
    P(96, 'Removing the old copy', '')
    left = 0
    for rel, isdir, _ in reversed(items):
        p = os.path.join(src, rel)
        try:
            if isdir and not os.path.islink(p):
                if os.path.isdir(p):
                    os.rmdir(p)
            elif os.path.lexists(p):
                os.remove(p)
        except OSError:
            left += 1
    try:
        os.rmdir(src)
    except OSError:
        pass
    if left:
        log('%d old entries could not be removed from %s' % (left, src))
    log('Done in %.0f s' % (time.time() - t0))
    P(100, 'Done', dest)
    print('@@D', flush=True)


def main():
    a = sys.argv[1:]
    keep, skip, pos = set(), [], []
    i = 0
    while i < len(a):
        if a[i] == '--keep' and i + 1 < len(a):
            keep.add(a[i + 1]); i += 2
        elif a[i] == '--skip' and i + 1 < len(a):
            skip.append(a[i + 1]); i += 2
        else:
            pos.append(a[i]); i += 1
    try:
        if len(pos) == 3 and pos[0] == 'check':
            src = os.path.abspath(pos[1])
            mode, size, free, dest = check(src, pos[2], keep, skip)
            print('@@I %s %d %d %s' % (mode, size, free, dest), flush=True)
        elif len(pos) == 4 and pos[0] == 'move':
            move(os.path.abspath(pos[1]), os.path.abspath(pos[2]), pos[3], keep, skip)
        elif len(pos) == 3 and pos[0] == 'use':
            if not is_install(pos[1]):
                raise Fail('%s has no Metroid Dread installation.' % pos[1])
            write_conf(pos[2], os.path.abspath(pos[1]))
            print('@@D', flush=True)
        else:
            print(__doc__, file=sys.stderr)
            return 2
    except Fail as e:
        print('@@E %s' % e, flush=True)
        return 1
    except OSError as e:
        print('@@E %s: %s' % (e.filename or 'move', e.strerror or e), flush=True)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
