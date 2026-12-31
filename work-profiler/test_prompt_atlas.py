# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Damaged or odd fonts of a mod (runtime/prompts.c): the font loader itself, on made-up files, without game files.

A glyph outside the atlas (negative position, no size, past an edge) counts as empty and is never read or written; an
atlas whose blocks don't all lie in its data, or with nonsense in its header, is refused instead of read past its end.

Then the whole of runtime/prompts.c on made-up fonts in made-up guest memory: the small L and R (U+182E, U+1832) the game
draws from occ_20.bfont in every language, their cells in the live icons and in the merge of an icon pack with a fan
translation, and the cells that must stay as they are.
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
static Font F;
int main(int argc, char** argv){
  (void)argc; int want=atoi(argv[4]);
  snprintf(F.atlas,sizeof F.atlas,"%s",argv[1]); snprintf(F.font,sizeof F.font,"%s",argv[2]); snprintf(F.table,sizeof F.table,"%s",argv[3]);
  assert(font_load(&F)==want); if(!want) return 0;
  for(u32 by=0;by<F.h/4;by++) for(u32 bx=0;bx<F.w/4;bx++) assert(bl_off(&F,bx,by)+16<=F.swn);
  for(int i=0;i<atoi(argv[5]);i++){ int ok; Img m=glyph_img(&F,(u16)('A'+i),&ok); assert(ok==(argv[6][i]=='1')); free(m.p);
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


# ---------------------------------------------------------------- every font size, and occ beside the language's own set
RT = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#endif
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64;
#define LOG(...) ((void)0)
extern u8 g_mem[]; 
#define GP(a) (g_mem+(a))
void* plat_dl_open(const char*); void* plat_dl_sym(void*, const char*);
void plat_thread_low_priority(void); void plat_sleep_ns(u64); void plat_thread(void (*)(void*), void*, size_t);
"""
WHOLE = r"""
#include "prompts.c"
#include <assert.h>
enum { AT=0x20000, SZ=256*128 };
u8 g_mem[0x40000]; volatile int g_kb_space_menu; char g_opt_kb_map[8], g_opt_button_icons[8]="xbox", g_opt_pad_map[80]; int g_opt_menu_swap;
void (*g_ww_touch)(u64); volatile int g_pad_menu_now;
void swr_pad_menu_map(const int m[16], int o[16]){ memcpy(o,m,16*sizeof(int)); }
int backend_pad_family_live(void){ return 0; }
void plat_thread_low_priority(void){} void plat_sleep_ns(u64 n){ (void)n; }
void plat_thread(void (*f)(void*), void* a, size_t n){ (void)n; f(a); }
int mem_block_get(int i, u64* a, u64* s){ *a=0; *s=sizeof g_mem; return i==0; }
static int z_init(PZ* s, int w, const char* v, int n){ (void)s; (void)w; (void)v; (void)n; return 0; }
static int z_dinit(PZ* s, int a, int b, int c, int d, int e, const char* v, int n){ (void)s; (void)a; (void)b; (void)c; (void)d; (void)e; (void)v; (void)n; return 0; }
static int z_copy(PZ* s, int f){ (void)f; memcpy(s->next_out,s->next_in,s->avail_in); s->total_out=s->avail_in; return 1; }
static int z_end(PZ* s){ (void)s; return 0; }
void* plat_dl_open(const char* n){ (void)n; return g_mem; }
void* plat_dl_sym(void* z, const char* n){ (void)z; return !strcmp(n,"inflateInit2_")? (void*)z_init : !strcmp(n,"deflateInit2_")? (void*)z_dinit : strstr(n,"End")? (void*)z_end : (void*)z_copy; }
/* the made-up RomFS: <dir>/romfs/..., occ_atlas.bctex from <dir>/<pack> when one is applied */
static char dir[900], pack[64];
const char* romfs_host(const char* p){ static char b[1200]; snprintf(b,sizeof b,"%s/romfs/%s",dir,p); FILE* f=fopen(b,"rb"); if(!f) return NULL; fclose(f); return b; }
static void note(const char* pre){ char p[1200]; const char* o= pack[0] && !strcmp(pre,"occ")? pack : "romfs";
  snprintf(p,sizeof p,"%s/romfs/system/fonts/%s_32.bfont",dir,pre); prompts_note_file(p);
  snprintf(p,sizeof p,"%s/romfs/system/fonts/%s_20.bfont",dir,pre); prompts_note_file(p);
  snprintf(p,sizeof p,"%s/romfs/system/fonts/symbols/%s_glyphtable.buct",dir,pre); prompts_note_file(p);
  snprintf(p,sizeof p,"%s/%s/textures/system/fonts/textures/%s_atlas.bctex",dir,o,pre); prompts_note_file(p); }
static u8 was[2][SZ];
static void place(int slot, const char* path){ size_t n; u8* b=rd(path,&n); Xtx t; assert(xtx_read(b,n,&t) && t.dn==SZ); memcpy(g_mem+slot*AT+4096,t.x+t.d,SZ); memcpy(was[slot],t.x+t.d,SZ); free(b); free(t.x); }
/* blocks of the cell (x, y, w, h: multiples of 4) that differ from the picture the game loaded */
static int changed(int slot, int x, int y, int w, int h){ int n=0;
  for(int by=y/4;by<(y+h)/4;by++) for(int bx=x/4;bx<(x+w)/4;bx++){ u64 o=bl_off_at((u32)bx,(u32)by,256,4); n+=memcmp(g_mem+slot*AT+4096+o,was[slot]+o,16)!=0; }
  return n; }
static void ticks(void){ for(int i=0;i<8;i++) prompts_tick(); }
#define CELL(i) (i)%6*40,(i)/6*40,36,36
#define BIG 1      /* L, U+1804, of the 32 size */
#define SMALL 8    /* L, U+182E, of occ_20 */
#define NONE 9     /* A, U+1800, of occ_20: its missing-glyph box, no advance */
#define LETTER 10
static void live(void){   /* English, live icons, on and off again */
  note("occ"); ticks(); assert(!changed(0,0,0,256,128));   /* nothing asks for icons */
  g_opt_live_icons=1; ticks();
  assert(changed(0,CELL(BIG))); assert(changed(0,CELL(SMALL))); assert(!changed(0,CELL(NONE))); assert(!changed(0,CELL(LETTER)));
  { u8 px[16][4]; int seen=0;   /* inside the small L's own outline: the margin around it stays clear */
    for(int y=0;y<36;y++) for(int x=0;x<36;x++){ int X=SMALL%6*40+x, Y=SMALL/6*40+y; bc3_decode(g_mem+4096+bl_off_at((u32)X/4,(u32)Y/4,256,4),px);
      int a=px[(Y&3)*4+(X&3)][3]; if(x<8 || y<8 || x>=28 || y>=28) assert(!a); else seen+=a>128; }
    assert(seen>40); }
  g_opt_live_icons=0; ticks(); assert(!changed(0,0,0,256,128)); }
static void own(void){   /* a language with fonts of its own: its atlas and occ's, whichever the game reads first */
  note("occ"); g_opt_live_icons=1; ticks(); note("chc"); ticks();
  assert(changed(1,CELL(BIG))); assert(!changed(1,CELL(LETTER))); assert(changed(0,CELL(SMALL))); assert(changed(0,CELL(BIG)));
  g_opt_live_icons=0; ticks(); assert(!changed(0,0,0,256,128) && !changed(1,0,0,256,128));
  g_kb_last=1; ticks(); assert(changed(1,CELL(BIG)) && changed(0,CELL(SMALL)));
  g_kb_last=0; ticks(); assert(!changed(0,0,0,256,128) && !changed(1,0,0,256,128)); }
static void own_pack(void){   /* the same with an icon pack: occ is the pack's own, the language's is drawn */
  strcpy(pack,"PACK"); strcpy(g_icon_pack_dir,"PACK"); strcpy(g_icon_pack_choice,"ps4"); note("chc"); note("occ"); ticks();
  assert(changed(1,CELL(BIG))); assert(!changed(0,0,0,256,128)); }
static void en_pack(void){ strcpy(pack,"PACK"); strcpy(g_icon_pack_dir,"PACK"); strcpy(g_icon_pack_choice,"ps4"); note("occ"); ticks(); assert(!changed(0,0,0,256,128)); }
static void merge(void){
  char f[2][3][1200], b[1200], ic[1200], tb[1200], out[1200], kp[1300]; const char *own[5]={0}, *moved[5]={0};
  snprintf(f[0][0],1200,"%s/romfs/system/fonts/occ_32.bfont",dir); snprintf(f[0][1],1200,"%s/romfs/system/fonts/occ_20.bfont",dir);
  snprintf(f[1][1],1200,"%s/moved_20.bfont",dir); snprintf(tb,1200,"%s/romfs/system/fonts/symbols/occ_glyphtable.buct",dir);
  snprintf(b,1200,"%s/romfs/textures/system/fonts/textures/occ_atlas.bctex",dir); snprintf(ic,1200,"%s/PACK/textures/system/fonts/textures/occ_atlas.bctex",dir);
  snprintf(out,1200,"%s/merged.bctex",dir); snprintf(kp,1300,"%s.key",out);
  own[0]=moved[0]=f[0][0]; own[1]=f[0][1]; moved[1]=f[1][1];
  assert(!prompts_merge_atlas(b,ic,moved,tb,own,tb,out));   /* the small L elsewhere in the translation's font */
  { size_t n[4]; u8* d[4]={rd(b,&n[0]),rd(ic,&n[1]),rd(own[0],&n[2]),rd(tb,&n[3])}; u64 h=fnv(1469598103934665603ull,(const u8*)"merge 1",7);
    for(int i=0;i<4;i++) h=fnv(h,d[i],n[i]);   /* a file merged before the small sizes were: not reused */
    FILE* w=fopen(out,"wb"); fwrite(d[0],1,n[0],w); fclose(w); w=fopen(kp,"wb");
    fprintf(w,"%016llx %016llx",(unsigned long long)h,(unsigned long long)fnv(1469598103934665603ull,d[0],n[0])); fclose(w); }
  for(int pass=0;pass<2;pass++){ assert(prompts_merge_atlas(b,ic,own,tb,own,tb,out));   /* made, then reused */
    place(1,ic); place(0,b); size_t n; u8* m=rd(out,&n); Xtx t; assert(xtx_read(m,n,&t)); memcpy(g_mem+4096,t.x+t.d,SZ); memcpy(g_mem+AT+4096,t.x+t.d,SZ); free(m); free(t.x);
    assert(!changed(1,CELL(BIG)) && !changed(1,CELL(SMALL)));                                                     /* the pack's */
    assert(changed(0,CELL(BIG)) && changed(0,CELL(SMALL)) && !changed(0,CELL(NONE)) && !changed(0,CELL(LETTER))); } } /* the translation's */
int main(int argc, char** argv){
  (void)argc; snprintf(dir,sizeof dir,"%s",argv[1]); char p[1200]; const char* c=argv[2]; int pk=strstr(c,"pack")!=NULL;
  snprintf(p,sizeof p,"%s/%s/textures/system/fonts/textures/occ_atlas.bctex",dir,pk? "PACK" : "romfs"); place(0,p);
  snprintf(p,sizeof p,"%s/romfs/textures/system/fonts/textures/chc_atlas.bctex",dir); place(1,p);
  if(!strcmp(c,"live")) live(); else if(!strcmp(c,"own")) own(); else if(!strcmp(c,"own_pack")) own_pack(); else if(!strcmp(c,"en_pack")) en_pack(); else merge();
  return 0; }
"""
# glyph index -> character: the letters come first, as in the game's tables, and chc_20 ends before the buttons
CH = [ord('L'), ord('B'), 0x1800, 0x1804, 0x1806, 0x180D, 0x182E]
def cell(i): return (i % 6 * 40, i // 6 * 40, 36, 36)
def mfnt(recs):
    f = bytearray(0x60); f[:4] = b'MFNT'; struct.pack_into('<I', f, 0x20, len(recs)); struct.pack_into('<I', f, 0x28, 0x60)
    return bytes(f) + b''.join(struct.pack('<7h', *r) for r in recs)
LET = [cell(10) + (0, 20, 20), cell(11) + (0, 20, 20)]
F32 = mfnt(LET + [cell(i) + (-1, 32, 34) for i in range(5)])
def f20(small): return mfnt(LET + [cell(9) + (0, 0, 0)] * 4 + [cell(small) + (-1, 28, 34)])
def picture(seed):
    """noise in every block (the runtime finds the atlas by its blocks); the small L: a 20x20 square in a clear cell"""
    x = seed; o = bytearray()
    while len(o) < FULL: x = (x * 1103515245 + 12345) & 0x7FFFFFFF; o += struct.pack('<H', x >> 12 & 0xFFFF)
    gob = lambda bx, by: (by // 32) * 512 * 4 * 16 + (bx // 4) * 512 * 4 + (by % 32 // 8) * 512 + (bx % 4 // 2) * 256 + (by % 8 // 2) * 64 + (bx % 2) * 32 + (by % 2) * 16
    x0, y0 = cell(8)[0] // 4, cell(8)[1] // 4
    for j in range(9):
        for i in range(9):
            a = b'\xff\xff' if 2 <= i < 7 and 2 <= j < 7 else b'\0\0'; at = gob(x0 + i, y0 + j)
            o[at:at + 16] = a + bytes(6) + struct.pack('<HHI', 0xFFFF, 0, 0 if seed == 1 else 0x55555555)
    a = bytearray(atlas(256, 128, 2, FULL)); a[-FULL:] = o; return bytes(a)
with tempfile.TemporaryDirectory() as d:
    d = Path(d); B, X = d / 'b', d / 'b' / 't.exe'; B.mkdir()
    (B / 'rt.h').write_text(RT); (B / 't.c').write_text(WHOLE); (B / 'prompts.c').write_text(src, encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-w', str(B / 't.c'), '-o', str(X), '-lm'], check=True)
    T = 'textures/system/fonts/textures/'; S = 'system/fonts/'
    files = {'romfs/' + T + 'occ_atlas.bctex': picture(1), 'PACK/' + T + 'occ_atlas.bctex': picture(2), 'romfs/' + T + 'chc_atlas.bctex': picture(3),
             'romfs/' + S + 'occ_32.bfont': F32, 'romfs/' + S + 'occ_20.bfont': f20(8), 'moved_20.bfont': f20(7), 'romfs/' + S + 'chc_32.bfont': F32,
             'romfs/' + S + 'chc_20.bfont': mfnt(LET)}   # no buttons at all, as the game's
    for l in ('occ', 'chc'):
        files['romfs/' + S + 'symbols/%s_glyphtable.buct' % l] = b'MUCT' + bytes(4) + struct.pack('<III', len(CH), 0, 24) + bytes(4) + b''.join(struct.pack('<II', c, i) for i, c in enumerate(CH))
    for n, data in files.items(): (d / n).parent.mkdir(parents=True, exist_ok=True); (d / n).write_bytes(data)
    names = ['live', 'own', 'own_pack', 'en_pack', 'merge']
    for name in names:
        r = subprocess.run([str(X), d.as_posix(), name], capture_output=True, text=True, timeout=60)
        if r.returncode: bad = 1; print('FAIL: font sizes, %s: %s' % (name, r.stderr.strip()[-300:]))
if bad: sys.exit(1)
print('font sizes: %s, all as expected' % ', '.join(names))
