# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Button prompt sites: docs/button-prompts.md is complete.

Without game files: when runtime/prompts.c exists, checks that the table and the glyphs prompts.c redraws agree.
With --romfs (your own 2.1.0 RomFS): fails when the game's files have a button site docs/button-prompts.md does
not list: a button character in any text or glyph table, a GUI script that names a button texture or a text sprite,
a button texture, or a video folder.

Run: python work-profiler/test_button_prompts.py [--romfs path/to/romfs]
"""
from pathlib import Path
import argparse
import glob
import os
import re
import struct
import sys

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--romfs', default='')
a = ap.parse_args()
src = (ROOT / 'runtime/prompts.c').read_text() if (ROOT / 'runtime/prompts.c').exists() else None
doc = (ROOT / 'docs/button-prompts.md').read_text()
fail = []


# ---------------------------------------------------------------- the table and the code agree
rows = {int(m.group(1), 16): m.group(2).strip() for m in re.finditer(r'^\| U\+([0-9A-F]{4}) \|[^|]*\|([^|]*)\|$', doc, re.M)}
if src is not None:   # runtime/prompts.c (the live icons) lists the glyphs it redraws
    code = {int(m.group(1), 16) for m in re.finditer(r'\{0x(18[0-9A-F]{2}),\d+,K_\w+\}', src)}
    redrawn = {c for c, how in rows.items() if how.startswith('redrawn')}
    for c in sorted(code - redrawn):
        fail.append('prompts.c redraws U+%04X, docs/button-prompts.md does not say so' % c)
    for c in sorted(redrawn - code):
        fail.append('docs/button-prompts.md says U+%04X is redrawn, prompts.c does not list it' % c)

# ---------------------------------------------------------------- the game's files
if a.romfs:
    R = a.romfs
    chars = set()

    def btxt(path):
        d = open(path, 'rb').read(); i = 8
        while i < len(d):
            j = d.index(b'\0', i); i = j + 1; e = i
            while d[e:e + 2] != b'\0\0':
                e += 2
            yield d[i:e].decode('utf-16-le', 'replace'); i = e + 2
    texts = sorted(glob.glob(R + '/system/localization/*.txt'))
    if not texts:
        fail.append('no texts in %s/system/localization' % R)
    sprites = set()
    for f in texts:
        for v in btxt(f):
            chars |= {ord(ch) for ch in v if 0x1800 <= ord(ch) <= 0x18FF}
            sprites |= set(re.findall(r'\{Sprites:[^}]*\}', v))
    for f in glob.glob(R + '/system/fonts/symbols/*_glyphtable.buct'):
        d = open(f, 'rb').read(); n, off = struct.unpack_from('<I', d, 8)[0], struct.unpack_from('<I', d, 16)[0]
        chars |= {struct.unpack_from('<I', d, off + 8 * i)[0] & 0xFFFF for i in range(n)} & set(range(0x1800, 0x1900))
    for c in sorted(chars - set(rows)):
        fail.append('U+%04X: a button character in the game, not in docs/button-prompts.md' % c)
    for s in sorted(sprites):
        if '`%s`' % s not in doc:
            fail.append('text sprite %s: not in docs/button-prompts.md' % s)
    textures = {os.path.basename(p) for p in glob.glob(R + '/textures/gui/textures/*.bctex')
                if re.match(r'(texturetext_|nxcontrols)', os.path.basename(p))}
    for t in sorted(textures):
        if t not in doc and not (t.startswith('texturetext_') and 'texturetext_*.bctex' in doc):
            fail.append('button texture %s: not in docs/button-prompts.md' % t)
    for f in sorted(glob.glob(R + '/gui/scripts/**/*', recursive=True)):
        if not os.path.isfile(f):
            continue
        b = open(f, 'rb').read()
        for name in set(re.findall(rb'(texturetext_\w+|nxcontrols)', b)):
            n = name.decode()
            if n + '.bctex' in doc or (n == 'nxcontrols' and os.path.basename(f) in doc):
                continue
            fail.append('%s names %s: not in docs/button-prompts.md' % (os.path.basename(f), n))
    if glob.glob(R + '/system/video/*') and 'system/video/**/*.webm' not in doc:
        fail.append('videos: system/video is not in docs/button-prompts.md')
    print('romfs: %d button characters, %d text sprites, %d button textures checked' % (len(chars), len(sprites), len(textures)))

if fail:
    print('FAIL\n' + '\n'.join(fail)); sys.exit(1)
print('ok')
