"""Every GUI composition of the game is classed for window shapes other than 16:9.

The compositions are the romfs gui/scripts/*.bmscp files listed in dread/romfs_v210.manifest; the classes are in
dread/gui_screens.tsv. Fails when a composition has no row, a row names no composition, a row is repeated, or a
class is unknown. No game files are needed.
Run: python work-profiler/test_gui_screens.py
"""
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
CLASSES = {'hud', 'menu', 'content', 'fullscreen'}


def compositions():
    names = set()
    for line in (ROOT / 'dread/romfs_v210.manifest').read_text().splitlines():
        path = line.split('\t')[0]
        if path.startswith('gui/scripts/') and path.endswith('.bmscp'):
            names.add(path[len('gui/scripts/'):-len('.bmscp')])
    return names


def table():
    rows = {}
    errors = []
    for n, line in enumerate((ROOT / 'dread/gui_screens.tsv').read_text().splitlines(), 1):
        if not line.strip() or line.startswith('#'):
            continue
        cols = line.split('\t')
        if len(cols) != 3 or not all(c.strip() for c in cols):
            errors.append('line %d: want 3 tab-separated columns: %r' % (n, line))
            continue
        name, cls, _ = cols
        if name in rows:
            errors.append('line %d: %s is listed twice' % (n, name))
        if cls not in CLASSES:
            errors.append('line %d: %s has unknown class %r (known: %s)' % (n, name, cls, ', '.join(sorted(CLASSES))))
        rows[name] = cls
    return rows, errors


def main():
    want = compositions()
    rows, errors = table()
    errors += ['%s has no row in dread/gui_screens.tsv' % c for c in sorted(want - set(rows))]
    errors += ['%s is not a composition in romfs_v210.manifest' % c for c in sorted(set(rows) - want)]
    if not want:
        errors.append('no gui/scripts/*.bmscp in romfs_v210.manifest')
    for e in errors:
        print('FAIL', e)
    print('%d compositions, %d classed, %d failures' % (len(want), len(rows), len(errors)))
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
