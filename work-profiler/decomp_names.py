"""Game-function names for Metroid Dread 2.1.0 logs, from the dread-decomp project.

The map (decomp_names.tsv.gz next to this file) holds only function addresses, sizes and names from
dread-decomp's data/functions/main_*.csv and data/names.csv: no decompiled code.
dread-decomp: https://github.com/var-flotsam/dread-decomp, MIT License, Copyright (c) 2026 var-flotsam
(full text in decomp_names-LICENSE.txt).

Address map: a game address X in our logs (F_X in the generated code) is decomp 0x7100000000 + (X - 0x8005000).
The main module is loaded at 0x8005000 (rtld sits before it at 0x8000000).

Usage:
  decomp_names.py FILE...            print each file with game addresses annotated, e.g. "8173ae4 [fn_710016eae4+0]"
  decomp_names.py -                  same for standard input
  decomp_names.py lookup ADDR...     one line per address (accepts 8173ae4, 0x8173ae4, F_8173AE4, 0x710016eae4)
  decomp_names.py build DECOMP_DIR   rebuild the map from a dread-decomp checkout

Annotated: crash logs ("game function X", "pc=X lr=X", backtrace "#n X", SVC "lr=X"), profile.txt "game functions"
lines, ring.csv "G:label" frames and F_X names; any hex number inside the main module counts.
"""
import bisect, csv, glob, gzip, os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
MAP = os.path.join(HERE, 'decomp_names.tsv.gz')
DECOMP_BASE = 0x7100000000
GUEST_BASE = 0x8005000
HEADER = ('# Metroid Dread 2.1.0 main: function start (game address), size, decomp name (empty = unnamed).\n'
          '# From dread-decomp (https://github.com/var-flotsam/dread-decomp), MIT License, Copyright (c) 2026 var-flotsam.\n'
          '# Names, addresses and sizes only; see decomp_names-LICENSE.txt.\n')


def build(decomp):
    names = {}
    for f in sorted(glob.glob(os.path.join(decomp, 'data', 'functions', 'main_*.csv'))):
        with open(f, encoding='utf-8', newline='') as fh:
            for r in csv.DictReader(fh):
                a = int(r['address'], 16)
                n = r['name'] if r['name_source'] != 'unknown' else ''
                names[a] = [int(r['size']), n]
    with open(os.path.join(decomp, 'data', 'names.csv'), encoding='utf-8', newline='') as fh:
        for r in csv.DictReader(fh):          # inferred names override the auto fn_ name
            a = int(r['address'], 16)
            if a in names and r['name']:
                names[a][1] = r['name']
    if not names:
        sys.exit('no functions found under ' + decomp)
    lines = [HEADER] + ['%x\t%x\t%s\n' % (a - DECOMP_BASE + GUEST_BASE, names[a][0], names[a][1]) for a in sorted(names)]
    with open(MAP, 'wb') as raw, gzip.GzipFile(filename='', mode='wb', fileobj=raw, mtime=0) as out:   # same bytes every build
        out.write(''.join(lines).encode('utf-8'))
    print('%d functions, %d named -> %s' % (len(names), sum(1 for v in names.values() if v[1]), MAP))


class Names:
    def __init__(self, path=MAP):
        self.start, self.size, self.name = [], [], []
        with gzip.open(path, 'rt', encoding='utf-8') as fh:
            for line in fh:
                if line[0] == '#':
                    continue
                a, s, n = line.rstrip('\n').split('\t')
                self.start.append(int(a, 16)); self.size.append(int(s, 16)); self.name.append(n)
        self.lo, self.hi = self.start[0], self.start[-1] + self.size[-1]

    def find(self, x):
        """game address -> (function start, name) or None. Unnamed functions get the decomp's fn_ name."""
        if not (self.lo <= x < self.hi):
            return None
        i = bisect.bisect_right(self.start, x) - 1
        if i < 0 or x >= self.start[i] + max(self.size[i], 4):
            return None
        f = self.start[i]
        return f, self.name[i] or 'fn_%x' % (f - GUEST_BASE + DECOMP_BASE)

    def label(self, x):
        r = self.find(x)
        if not r:
            return None
        f, n = r
        return '%s+%x' % (n, x - f)


def parse_addr(t):
    t = t.strip()
    if t[:2] in ('F_', 'f_'):
        t = t[2:]
    x = int(t, 16)
    if x >= DECOMP_BASE:
        x = x - DECOMP_BASE + GUEST_BASE
    return x


# main ends below 0x10000000, so its addresses print as 7 hex digits; 8-digit words (instruction dumps) are left alone
TOKEN = re.compile(r'(?<![0-9A-Za-z_])(F_[0-9A-Fa-f]{7}|(?:0x)?[0-9a-f]{7})(?![0-9A-Za-z_])')


def annotate(text, nm):
    def rep(m):
        t = m.group(1)
        lab = nm.label(parse_addr(t))
        return '%s [%s]' % (t, lab) if lab else t
    return TOKEN.sub(rep, text)


def main(argv):
    if not argv:
        print(__doc__); return 2
    if argv[0] == 'build':
        build(argv[1]); return 0
    nm = Names()
    if argv[0] == 'lookup':
        for t in argv[1:]:
            x = parse_addr(t)
            print('%s\t%s' % (t, nm.label(x) or '(not in the main module)'))
        return 0
    for f in argv:
        fh = sys.stdin if f == '-' else open(f, encoding='utf-8', errors='replace')
        for line in fh:
            sys.stdout.write(annotate(line, nm))
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
