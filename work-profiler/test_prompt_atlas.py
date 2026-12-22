# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Damaged or odd fonts of a mod (runtime/prompts.c): the font loader itself, on made-up files, without game files.

A glyph outside the atlas (negative position, no size, past an edge) counts as empty and is never read or written; an
atlas whose blocks don't all lie in its data, or with nonsense in its header, is refused instead of read past its end.
Run: python work-profiler/test_prompt_atlas.py --cc gcc
"""
from pathlib import Path
import argparse
import os
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
src = (ROOT / 'runtime/prompts.c').read_text(encoding='utf-8')


def cut(start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define LOG(...) ((void)0)
@STRUCTS@
@RD@
static u32 ld32(const u8* p){ u32 v; memcpy(&v,p,4); return v; }
/* zlib's place: the test files are stored, not compressed */
static int z_init(PZ* s, int w, const char* v, int n){ (void)s; (void)w; (void)v; (void)n; return 0; }
static int z_inf(PZ* s, int f){ (void)f; memcpy(s->next_out,s->next_in,s->avail_in); s->total_out=s->avail_in; return 1; }
static int z_end(PZ* s){ (void)s; return 0; }
static void* zsym(const char* n){ return !strcmp(n,"inflateInit2_")? (void*)z_init : !strcmp(n,"inflate")? (void*)z_inf : (void*)z_end; }
@LOAD@
@IMG@
int main(int argc, char** argv){
  (void)argc; int want=atoi(argv[4]);
  snprintf(F.atlas,sizeof F.atlas,"%s",argv[1]); snprintf(F.font,sizeof F.font,"%s",argv[2]); snprintf(F.table,sizeof F.table,"%s",argv[3]);
  assert(font_load()==want); if(!want) return 0;
  for(u32 by=0;by<F.h/4;by++) for(u32 bx=0;bx<F.w/4;bx++) assert(bl_off(bx,by)+16<=F.swn);
  for(int i=0;i<atoi(argv[5]);i++){ int ok; Img m=glyph_img((u16)('A'+i),&ok); assert(ok==(argv[6][i]=='1')); free(m.p);
    const short* r=F.gl[i]; if(!ok) assert(!r[2] && !r[3]); }   /* empty: apply() leaves it alone too */
  return 0; }
'''.replace('@STRUCTS@', cut('typedef struct { const u8* next_in', '#define NSET')) \
   .replace('@RD@', cut('static u8* rd(', 'static size_t ends(')) \
   .replace('@LOAD@', cut('typedef struct { u8* x; size_t n;', 'static u16 to565(')) \
   .replace('@IMG@', cut('typedef struct { int w, h; float* p; } Img;', '/* src scaled into dst'))


def atlas(w, h, lg, size, fmt=0x44, head=None):
    info = bytearray(0x78)
    struct.pack_into('<5I', info, 0, size & 0xFFFFFFFF, 0, 512, w, h)
    struct.pack_into('<I', info, 28, fmt)
    struct.pack_into('<I', info, 0x6C, lg)
    def block(ty, data, off=0x24): return struct.pack('<4sIQQI', b'HBvN', 0x24, len(data), off, ty) + bytes(8) + data
    x = head if head is not None else block(2, bytes(info)) + block(3, bytes(range(256)) * (size // 256))
    return b'MTXT' + bytes(4) + x


GL = [((8, 8, 32, 32), '1'), ((-4, 8, 32, 32), '0'), ((8, -32, 32, 32), '0'), ((240, 8, 32, 32), '0'), ((8, 100, 32, 32), '0'),
      ((8, 8, 0, 32), '0'), ((8, 8, 32, -5), '0'), ((32767, 32767, 32767, 32767), '0'), ((-32768, -32768, 32767, 32767), '0'),
      ((224, 96, 32, 32), '1')]
font = bytearray(0x60); font[:4] = b'MFNT'; struct.pack_into('<I', font, 0x20, len(GL)); struct.pack_into('<I', font, 0x28, 0x60)
for g, _ in GL: font += struct.pack('<7h', *g, 0, 0, 0)
table = b'MUCT' + bytes(4) + struct.pack('<III', len(GL), 0, 24) + bytes(4)
for i in range(len(GL)): table += struct.pack('<II', ord('A') + i, i)
FULL = 256 * 128
CASES = [('whole', atlas(256, 128, 2, FULL), 1),
         # 4 GOBs = 32 rows of blocks (128 lines) at a time: a lower atlas still needs the whole group's data
         ('odd height, padded', atlas(256, 100, 2, FULL), 1),
         ('odd height, data cut at w x h', atlas(256, 72, 2, 256 * 72 // 256 * 256), 0),
         ('block height over the data', atlas(256, 128, 4, FULL), 0),
         ('block height nonsense', atlas(256, 128, 40, FULL), 0),
         ('huge size', atlas(0x40000000, 0x40000000, 2, FULL), 0),
         ('no size', atlas(0, 0, 2, FULL), 0),
         ('not BC3', atlas(256, 128, 2, FULL, 0x42), 0),
         ('empty header block', atlas(0, 0, 0, 0, head=struct.pack('<4sIQQI', b'HBvN', 0, 0, 0, 2) + bytes(64)), 0),
         ('offset past the end', atlas(0, 0, 0, 0, head=struct.pack('<4sIQQI', b'HBvN', 0, 2**64 - 8, 16, 2) + bytes(256)), 0)]
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    c, x = d / 't.c', d / 't.exe'
    c.write_text(harness, encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-w', str(c), '-o', str(x), '-lm'], check=True)
    (d / 'f').write_bytes(font); (d / 't').write_bytes(table)
    bad = 0
    for name, data, want in CASES:
        (d / 'a').write_bytes(data)
        n, ok = (len(GL), ''.join(o for _, o in GL)) if name == 'whole' else (1, '1')
        r = subprocess.run([str(x), str(d / 'a'), str(d / 'f'), str(d / 't'), str(want), str(n), ok], timeout=60)
        if r.returncode: bad = 1; print('FAIL:', name)
if bad: sys.exit(1)
print('font atlas: %d glyphs, %d atlases, all as expected' % (len(GL), len(CASES)))
