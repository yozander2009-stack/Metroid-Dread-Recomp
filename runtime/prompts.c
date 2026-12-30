/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* Live button icons, [Input] live_button_icons=1 (default 0: the game's own icons, or upstream's icon packs).

   Metroid Dread draws every button prompt as a glyph of its font: the texts hold the characters U+1800..U+1841, the
   glyph table system/fonts/symbols/<lang>_glyphtable.buct maps them to records in system/fonts/<lang>_32.bfont, and
   the records point at cells of textures/system/fonts/textures/<lang>_atlas.bctex (BC3, block linear). The runtime
   redraws those cells in the game's own GPU copy of the atlas, so every prompt changes within a frame, also text the
   game laid out long before. The small text style is occ_20.bfont in every language (gui/scripts/guimanager.lc): it has
   its own small L and R (beside "1/5" on the loading screen's hints), so the button cells of a font's other sizes are
   redrawn too, and with Chinese, Japanese, Korean or Russian both atlases are. Each cell resolves in four steps:
     the console button the glyph names -> with menu_buttons=swap in a menu, A and B exchanged -> the physical position
     that controller_map binds to it (the first one) -> that position's icon in the controller's family.
   The family comes from SDL's controller type of the pad the game reads (backend_pad_family_live), never its name:
   Xbox and unknown pads get Xbox icons, DualShock and DualSense PlayStation icons, Switch pads the game's own.
   Nintendo icons are the game's own glyphs (moved to the bound position). Xbox face buttons are the game's discs with
   the letter of that position; PlayStation shapes, Xbox Menu/View and PlayStation Options/Create are drawn here, and
   LB/RB/LT/RT, L1/R1/L2/R2 use the game's shoulder tab and its own font. Colours follow the Play screen's prompts
   (dread_ui/ui.cpp draw_prompt). No icon art ships with the runtime.
   Sites this does not change: the Options > Controls drawing of the Switch (its labels are text and change), and
   videos (no button prompts in them). */
#ifndef _WIN32
#define _GNU_SOURCE   /* process_vm_readv */
#endif
#include "rt.h"
#include <math.h>
#ifndef _WIN32
#include <sys/uio.h>
#include <errno.h>
#endif

int g_opt_live_icons;   /* [Input] live_button_icons */
/* [Input] keyboard_icons (default 1, GitHub #94): while the keyboard or mouse sent input last, the same cells show the
   keys keyboard_map gives each button, as keycaps with the key's name in the game's font; a controller's input brings
   back the controller's icons (live_button_icons=1) or the game's own (=0). Nothing changes for a player who never
   touches the keyboard: the font is only read once it is used */
int g_opt_kb_icons=1;
static volatile int g_kb_last;   /* 1 = the keyboard or mouse sent input last, 0 = a controller (or nothing yet) */
void prompts_input_seen(int kb){ g_kb_last= kb!=0; }   /* the backends' video_poll */
int prompts_kb_last(void){ return g_kb_last; }   /* dread_ui/ov.cpp: hold prompts show the key */
extern char g_opt_kb_map[];
extern char g_opt_button_icons[], g_opt_pad_map[];
extern int backend_pad_family_live(void);   /* 0 none, 1 Xbox or other, 2 DualShock 4, 3 DualSense, 4 Switch */
extern int g_opt_menu_swap;
int g_menu_swap_now;   /* main.c swr_menu_buttons: A and B are exchanged now (menu_buttons=swap, a menu open) */
extern void (*g_ww_touch)(u64);

/* ------------------------------------------------------------------ the button glyphs (E1 table, text sites) */
enum { K_FACE, K_TAB, K_PM_CIRCLE, K_PM_BAR, K_STICK, K_DPAD, K_ARROW };
typedef struct { u16 ch; signed char btn; u8 kind; } PGlyph;
/* btn: the console button (Switch bit order, as controller_map: 0 A 1 B 2 X 3 Y 4 L3 5 R3 6 L 7 R 8 ZL 9 ZR 10 + 11 -
   12 left 13 up 14 right 15 down). Glyphs not listed (SL, SR, Capture, Home, stick movement and rotation, the d-pad
   as a whole, the four face buttons as a group, arrows) look the same on every controller and stay as they are */
static const PGlyph PG[]={
  {0x1800,0,K_FACE},{0x1801,1,K_FACE},{0x1802,2,K_FACE},{0x1803,3,K_FACE},{0x182A,0,K_FACE},
  {0x1804,6,K_TAB},{0x1805,7,K_TAB},{0x1806,8,K_TAB},{0x1807,9,K_TAB},{0x182E,6,K_TAB},{0x1832,7,K_TAB},{0x1837,8,K_TAB},{0x1838,9,K_TAB},
  {0x180A,11,K_PM_BAR},{0x180B,11,K_PM_CIRCLE},{0x180C,10,K_PM_BAR},{0x180D,10,K_PM_CIRCLE},
  {0x1820,4,K_STICK},{0x1824,5,K_STICK},{0x1830,4,K_STICK},{0x1834,5,K_STICK},
  {0x1819,12,K_DPAD},{0x1818,13,K_DPAD},{0x1816,14,K_DPAD},{0x181A,15,K_DPAD},
  {0x1813,12,K_ARROW},{0x1810,13,K_ARROW},{0x1812,14,K_ARROW},{0x1815,15,K_ARROW},
};
#define NPG ((int)(sizeof PG/sizeof PG[0]))
/* the game's own glyph for a position, in the cell's style where the position has one, else its natural one */
static u16 own_glyph(int pos, int kind){
  static const u16 face[4]={0x1800,0x1801,0x1802,0x1803};
  switch(pos){
    case 0: case 1: case 2: case 3: return face[pos];
    case 4: return 0x1820; case 5: return 0x1824;
    case 6: return 0x1804; case 7: return 0x1805; case 8: return 0x1806; case 9: return 0x1807;
    case 10: return kind==K_PM_BAR? 0x180C : 0x180D; case 11: return kind==K_PM_BAR? 0x180A : 0x180B;
    case 12: return kind==K_ARROW? 0x1813 : 0x1819; case 13: return kind==K_ARROW? 0x1810 : 0x1818;
    case 14: return kind==K_ARROW? 0x1812 : 0x1816; default: return kind==K_ARROW? 0x1815 : 0x181A; } }

/* ------------------------------------------------------------------ resolution (pure: test_button_prompts.py) */
enum { FAM_NINTENDO, FAM_XBOX, FAM_PS, FAM_KEY };
/* the family for the button_icons choice and the pad the game reads; last = the family of the last pad seen */
int prompts_family(const char* choice, int pad, int* last){
  if(pad) *last= pad==2||pad==3? FAM_PS : pad==4? FAM_NINTENDO : FAM_XBOX;
  if(!strcmp(choice,"xbox")) return FAM_XBOX;
  if(!strcmp(choice,"ps4") || !strcmp(choice,"ps5")) return FAM_PS;
  if(!strcmp(choice,"switch")) return FAM_NINTENDO;
  return *last;   /* auto: the pad's family; before any pad, the game's own */ }
/* controller_map as swr_pad_remap reads it: map[physical]=console, identity when empty or malformed */
void prompts_parse_map(const char* s, int map[16]){
  int m[16], ok= s && *s; const char* p=s;
  for(int i=0;i<16 && ok;i++){ char* e; long n=strtol(p,&e,10); if(e==p || n<-1 || n>15 || (i<15? *e!=',' : *e!=0)){ ok=0; break; } m[i]=(int)n; p=e+(i<15); }
  for(int i=0;i<16;i++) map[i]= ok? m[i] : i; }
/* the physical position that performs console button btn: the first one bound to it; -1 = none */
int prompts_position(int btn, const int map[16], int menu_swap){
  if(menu_swap && btn<2) btn^=1;   /* the swap turns physical A into the game's B in menus, and back */
  for(int p=0;p<16;p++) if(map[p]==btn) return p;
  return -1; }
/* keyboard_map as the backends read it (backend_win32.c / backend_linux.c keymap): 24 entries of up to two Windows key
   codes joined by '+'; key[i] = the first key of button i (0 = none), alt[i] its second one. Empty or malformed: the default keys */
static const char KB_DEF[]="88,32+90,67,86,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75";   /* = their KB_DEFAULT */
static void parse_kb(const char* s, int key[16], int alt[16]){
  for(int pass=0;pass<2;pass++){
    const char* p= pass? KB_DEF : s; if(!pass && (!p || !*p)) continue;
    int k[24]={0}, k2[24]={0}, ok=1;
    for(int i=0;i<24 && ok;i++){
      for(;;){ char* e; long v=strtol(p,&e,10); if(e==p || v<0 || v>255){ ok=0; break; }
        if(v){ if(!k[i]) k[i]=(int)v; else if(!k2[i]) k2[i]=(int)v; } p=e; if(*p=='+'){ p++; continue; } break; }
      if(ok && i<23){ if(*p!=',') ok=0; else p++; } }
    if(ok && *p) ok=0;
    if(ok){ for(int i=0;i<16;i++){ key[i]=k[i]; alt[i]=k2[i]; } return; } } }
void prompts_parse_kb(const char* s, int key[16]){ int alt[16]; parse_kb(s,key,alt); }
/* the key that does console button btn: menu_buttons=swap exchanges A and B for the keyboard too (swr_menu_buttons
   runs on the keys' bits as well) */
static int kb_key(int btn, const int key[16], int menu_swap){ if(menu_swap && btn<2) btn^=1; return btn>=0 && btn<16? key[btn] : 0; }
/* a key's name, up to 4 characters of the game's font; "" for the arrow keys (drawn as arrows) */
void prompts_key_label(int vk, char o[8]){
  o[0]=0;
  if((vk>='A' && vk<='Z') || (vk>='0' && vk<='9')){ o[0]=(char)vk; o[1]=0; return; }
  if(vk>=0x60 && vk<=0x69){ snprintf(o,8,"N%d",vk-0x60); return; }   /* numpad */
  if(vk>=0x70 && vk<=0x87){ snprintf(o,8,"F%d",vk-0x6F); return; }
  const char* n="?";
  switch(vk){
    case 1: n="LMB"; break; case 2: n="RMB"; break; case 4: n="MMB"; break; case 5: n="M4"; break; case 6: n="M5"; break;
    case 8: n="BKSP"; break; case 9: n="TAB"; break; case 12: n="CLR"; break; case 13: n="ENTR"; break;
    case 16: case 160: case 161: n="SHFT"; break; case 17: case 162: case 163: n="CTRL"; break; case 18: case 164: case 165: n="ALT"; break;
    case 19: n="PAUS"; break; case 20: n="CAPS"; break; case 27: n="ESC"; break; case 32: n="SPC"; break;
    case 33: n="PGUP"; break; case 34: n="PGDN"; break; case 35: n="END"; break; case 36: n="HOME"; break;
    case 37: case 38: case 39: case 40: n=""; break;
    case 45: n="INS"; break; case 46: n="DEL"; break;
    case 106: n="*"; break; case 107: n="+"; break; case 109: n="-"; break; case 110: n="."; break; case 111: n="/"; break;
    case 186: n=";"; break; case 187: n="="; break; case 188: n=","; break; case 189: n="-"; break; case 190: n="."; break;
    case 191: n="/"; break; case 192: n="`"; break; case 219: n="["; break; case 220: n="\\"; break; case 221: n="]"; break; case 222: n="'"; break; }
  snprintf(o,8,"%s",n); }

/* ------------------------------------------------------------------ the font, from the files the game read */
typedef struct { const u8* next_in; unsigned avail_in; unsigned long total_in; u8* next_out; unsigned avail_out; unsigned long total_out;
  const char* msg; void* state; void* zalloc; void* zfree; void* opaque; int data_type; unsigned long adler; unsigned long reserved; } PZ;
typedef struct { u16 x, y, w, h; int btn, kind; } Cell;
typedef struct {
  char atlas[1200], font[1200], table[1200];   /* host paths the game read (mods applied) */
  volatile int seen;                           /* bit 1 atlas, 2 font, 4 table */
  int state;                                   /* 0 not loaded, 1 loaded, -1 failed */
  u8* sw; u64 swn;                             /* the atlas texels as stored: BC3 blocks, block linear */
  u8* cur;                                     /* what the guest copy holds now, as stored */
  u32 w, h, bh;                                /* pixels, block height in GOBs */
  short (*gl)[7]; u32 ngl;
  u32 (*tab)[2]; u32 ntab;
  volatile u64 gva; volatile int locating; int located_said;
  volatile int reload;                         /* the language's own set arrived after another one was loaded */
  Cell* more; int nmore;                       /* the button cells of the other sizes (sizes_load) */
  int key;                                     /* what apply drew last, -1 = the atlas is the game's */
} Font;
/* [0] the language's own font; [1] occ (Latin) beside it, when that is another one: the small text style and two of the
   others stay occ in every language */
static Font FS[2]={{.key=-1},{.key=-1}};
/* the sizes a font can come in, <lang>_<size>.bfont, all in the one atlas; 32 has every button, the others a few or none */
const char* const prompts_font_size[5]={"32","20","42","52","32b"};
#define NSET 8
static struct { char pre[8]; char atlas[1200], font[1200], table[1200]; int seen; } S[NSET];   /* the font files per prefix */
static u8* rd(const char* p, size_t* n){
  FILE* f=fopen(p,"rb"); if(!f) return NULL; fseek(f,0,SEEK_END); long l=ftell(f); fseek(f,0,SEEK_SET);
  u8* d= l>0? malloc((size_t)l) : NULL; if(d && fread(d,1,(size_t)l,f)!=(size_t)l){ free(d); d=NULL; } fclose(f); *n=(size_t)l; return d; }
static size_t ends(const char* s, const char* t){ size_t a=strlen(s), b=strlen(t); return a>=b && !strcmp(s+a-b,t)? a-b : 0; }
/* the files of set s for a font */
static void use_set(Font* f, int s){
  if(s<0 || S[s].seen!=7) return;
  if(f->seen==7 && !strcmp(f->atlas,S[s].atlas) && !strcmp(f->font,S[s].font) && !strcmp(f->table,S[s].table)) return;
  if(f->state) f->reload=1;   /* prompts_tick loads this set instead */
  snprintf(f->atlas,sizeof f->atlas,"%s",S[s].atlas); snprintf(f->font,sizeof f->font,"%s",S[s].font);
  snprintf(f->table,sizeof f->table,"%s",S[s].table); f->seen=7; }
/* svc_fs.c romfs_read: a file the game reads. Only <lang>_atlas.bctex, <lang>_32.bfont and <lang>_glyphtable.buct are
   kept, of the language the game reads last and of occ */
void prompts_note_file(const char* path){
  size_t k;
  if(g_opt_live_icons && (strstr(path,"texturetext_") || strstr(path,"nxcontrols"))){   /* E1: a button picture in use */
    static char said[16][64]; static int n; const char* b=strrchr(path,'/'); b= b? b+1 : path; int seen=0;
    for(int i=0;i<n;i++) if(!strncmp(said[i],b,63)) seen=1;
    if(!seen && n<16){ snprintf(said[n++],64,"%s",b); LOG("button icons: the game reads %s, a button picture the icons do not redraw\n",b); } }
  int bit= (k=ends(path,"_atlas.bctex")) && strstr(path,"fonts")? 1 : (k=ends(path,"_32.bfont"))? 2 : (k=ends(path,"_glyphtable.buct"))? 4 : 0;
  if(!bit) return;
  /* the three files of one language: every language also reads occ_ (Latin), and the order is not fixed, so a set is
     kept per prefix (occ, chc, cht, jpn, kor, rus) and the language's own set wins over occ (#97: Chinese prompts come
     from chc_32.bfont and chc_atlas.bctex; mixing the sets drew the icons into the wrong cells) */
  const char* b=path+k; while(b>path && b[-1]!='/' && b[-1]!='\\') b--;
  char pre[8]; size_t pl=(size_t)(path+k-b); if(pl>=sizeof pre) return; memcpy(pre,b,pl); pre[pl]=0;
  int s=-1; for(int i=0;i<NSET && s<0;i++) if(!strcmp(S[i].pre,pre)) s=i;
  for(int i=0;i<NSET && s<0;i++) if(!S[i].pre[0]) s=i;
  if(s<0 || !pre[0]) return;
  snprintf(S[s].pre,sizeof S[s].pre,"%s",pre);
  snprintf(bit==1? S[s].atlas : bit==2? S[s].font : S[s].table,1200,"%s",path); S[s].seen|=bit;
  int want=-1, occ=-1; for(int i=0;i<NSET;i++) if(!strcmp(S[i].pre,"occ")) occ=i; else if(S[i].pre[0] && (S[i].seen&1)) want=i;
  if(want<0){ use_set(&FS[0],occ); return; }
  if(S[want].seen==7){ use_set(&FS[0],want); use_set(&FS[1],occ); } }
static u32 ld32(const u8* p){ u32 v; memcpy(&v,p,4); return v; }
/* zlib, loaded at run time (zlib1.dll on Windows, the system's libz.so.1 elsewhere) */
static void* zsym(const char* name){
  static void* z; static int tried;
  if(!tried){ tried=1; z=plat_dl_open(
#ifdef _WIN32
      "zlib1.dll"
#else
      "libz.so.1"
#endif
      ); }
  return z? plat_dl_sym(z,name) : NULL; }
/* a .bctex: "MTXT", 4 bytes, then the gzip of an XTX: the texture info block (NvBH type 2: size, alignment, width,
   height, depth, target, format, mips, slice, 17 mip offsets, block height log2) and the data block (type 3) */
typedef struct { u8* x; size_t n; u32 w, h, fmt, bh; size_t d; u64 dn; } Xtx;
static u64 bl_off_at(u32 bx, u32 by, u32 w, u32 bhg);
static int xtx_read(const u8* mt, size_t an, Xtx* t){
  memset(t,0,sizeof *t);
  if(!mt || an<16 || memcmp(mt,"MTXT",4)) return 0;
  int (*init)(PZ*,int,const char*,int)=(int(*)(PZ*,int,const char*,int))zsym("inflateInit2_");
  int (*inf)(PZ*,int)=(int(*)(PZ*,int))zsym("inflate"); int (*end)(PZ*)=(int(*)(PZ*))zsym("inflateEnd");
  if(!init || !inf || !end) return 0;
  size_t cap=40u<<20; u8* x=malloc(cap); if(!x) return 0;
  PZ s; memset(&s,0,sizeof s); s.next_in=mt+8; s.avail_in=(unsigned)(an-8); s.next_out=x; s.avail_out=(unsigned)cap;
  if(init(&s,31,"1.2.11",(int)sizeof s)!=0){ free(x); return 0; }
  int r=inf(&s,4); size_t got=s.total_out; end(&s); if(r!=1){ free(x); return 0; }
  t->x=x; t->n=got;
  for(size_t i=0;i+0x24<=got;i++) if(!memcmp(x+i,"HBvN",4)){ u64 ds,doff; u32 ty; memcpy(&ds,x+i+8,8); memcpy(&doff,x+i+16,8); memcpy(&ty,x+i+24,4);
      if(doff>got || ds>got || i+doff+ds>got || !(doff+ds)) break;
      if(ty==2 && ds>=0x78){ const u8* b=x+i+doff; u32 lg=ld32(b+0x6C); t->w=ld32(b+12); t->h=ld32(b+16); t->fmt=ld32(b+28); t->bh= lg<=5? 1u<<lg : 0; }
      if(ty==3){ t->d=i+doff; t->dn=ds; }
      i+=doff+ds-1; }
  if(t->fmt!=0x44 || !t->dn || !t->bh || t->w<4 || t->h<4 || t->w>16384 || t->h>16384 || (u64)(t->w/4)*(t->h/4)*16>t->dn){ free(x); t->x=NULL; return 0; }   /* BC3, every atlas of 2.1.0 */
  /* every block must lie in the data: a damaged or odd file (a mod's) is refused here, once, not at each read */
  for(u32 by=0;by<t->h/4;by++) for(u32 bx=0;bx<t->w/4;bx++) if(bl_off_at(bx,by,t->w,t->bh)+16>t->dn){ free(x); t->x=NULL; return 0; }
  return 1; }
static int font_load(Font* f){
  if(f->state) return f->state>0;
  f->state=-1;
  size_t an=0, fn=0, tn=0; u8* mt=rd(f->atlas,&an); u8* fnt=rd(f->font,&fn); u8* tb=rd(f->table,&tn); Xtx t={0};
  if(!mt || !fnt || !tb || an<16 || memcmp(mt,"MTXT",4) || fn<0x60 || memcmp(fnt,"MFNT",4) || tn<24 || memcmp(tb,"MUCT",4)) goto out;
  { u32 n=ld32(fnt+0x20), go=ld32(fnt+0x28); if(go+(u64)n*14>fn) goto out;
    f->gl=malloc((size_t)n*14); memcpy(f->gl,fnt+go,(size_t)n*14); f->ngl=n; }
  { u32 n=ld32(tb+8), to=ld32(tb+16); if(to+(u64)n*8>tn) goto out;
    f->tab=malloc((size_t)n*8); for(u32 i=0;i<n;i++){ f->tab[i][0]=ld32(tb+to+i*8)&0xFFFF; f->tab[i][1]=ld32(tb+to+i*8+4); } f->ntab=n; }
  if(!xtx_read(mt,an,&t)) goto out;
  f->w=t.w; f->h=t.h; f->bh=t.bh; f->sw=malloc(t.dn); if(!f->sw) goto out; memcpy(f->sw,t.x+t.d,t.dn); f->swn=t.dn;
  /* a glyph outside the atlas (a font of a mod, negative positions) counts as empty: its cell is never read or written */
  for(u32 i=0;i<f->ngl;i++){ short* r=f->gl[i];
    if(r[0]<0 || r[1]<0 || r[2]<=0 || r[3]<=0 || r[0]+r[2]>(int)(f->w&~3u) || r[1]+r[3]>(int)(f->h&~3u)) r[0]=r[1]=r[2]=r[3]=0; }
  f->cur=malloc(f->swn); if(!f->cur) goto out; memcpy(f->cur,f->sw,f->swn);
  f->state=1; LOG("button icons: %s, %ux%u BC3, %u glyphs\n",f->atlas+ (strstr(f->atlas,"textures/")? strstr(f->atlas,"textures/")-f->atlas : 0),f->w,f->h,f->ngl);
out:
  if(f->state<0) LOG("button icons: the game's font could not be read (%s): the icons stay the game's\n",f->atlas);
  free(mt); free(fnt); free(tb); free(t.x); return f->state>0; }
static int glyph_of(const Font* f, u16 ch){ for(u32 i=0;i<f->ntab;i++) if(f->tab[i][0]==ch) return f->tab[i][1]<f->ngl? (int)f->tab[i][1] : -1; return -1; }

/* ------------------------------------------------------------------ BC3 and block linear */
static u64 bl_off_at(u32 bx, u32 by, u32 w, u32 bhg){   /* byte offset of block (bx,by): 16-byte blocks, GOBs of 64x8 bytes */
  u64 X=(u64)bx*16, Y=by, bh=bhg, wg=((u64)(w/4)*16+63)/64;
  return (Y/(8*bh))*512*bh*wg + (X/64)*512*bh + (Y%(8*bh)/8)*512 + ((X%64)/32)*256 + ((Y%8)/2)*64 + ((X%32)/16)*32 + (Y%2)*16 + (X%16); }
static u64 bl_off(const Font* f, u32 bx, u32 by){ return bl_off_at(bx,by,f->w,f->bh); }
static void bc3_decode(const u8* b, u8 px[16][4]){
  int a0=b[0], a1=b[1]; u64 ab=0; for(int k=0;k<6;k++) ab|=(u64)b[2+k]<<(8*k);
  u16 c0=(u16)(b[8]|b[9]<<8), c1=(u16)(b[10]|b[11]<<8); u32 cb=(u32)b[12]|(u32)b[13]<<8|(u32)b[14]<<16|(u32)b[15]<<24;
  int r0=(c0>>11)*255/31, g0=((c0>>5)&63)*255/63, b0=(c0&31)*255/31, r1=(c1>>11)*255/31, g1=((c1>>5)&63)*255/63, b1=(c1&31)*255/31;
  for(int i=0;i<16;i++){ int ai=(int)((ab>>(3*i))&7), a;
    if(a0>a1) a= ai==0? a0 : ai==1? a1 : ((8-ai)*a0+(ai-1)*a1)/7; else a= ai==0? a0 : ai==1? a1 : ai==6? 0 : ai==7? 255 : ((6-ai)*a0+(ai-1)*a1)/5;
    int ci=(int)((cb>>(2*i))&3), w0= ci==0? 3 : ci==1? 0 : ci==2? 2 : 1;
    px[i][0]=(u8)((r0*w0+r1*(3-w0))/3); px[i][1]=(u8)((g0*w0+g1*(3-w0))/3); px[i][2]=(u8)((b0*w0+b1*(3-w0))/3); px[i][3]=(u8)a; } }
static u16 to565(const int c[3]){ return (u16)(((c[0]*31+127)/255)<<11 | ((c[1]*63+127)/255)<<5 | ((c[2]*31+127)/255)); }
static void from565(u16 v, int c[3]){ c[0]=(v>>11)*255/31; c[1]=((v>>5)&63)*255/63; c[2]=(v&31)*255/31; }
void prompts_bc3_encode(const u8 px[16][4], u8* o){
  /* alpha: 8 levels between the block's extremes */
  int amin=255, amax=0; for(int i=0;i<16;i++){ if(px[i][3]<amin) amin=px[i][3]; if(px[i][3]>amax) amax=px[i][3]; }
  memset(o,0,16); o[0]=(u8)amax; o[1]=(u8)amin; u64 ab=0;
  if(amax>amin) for(int i=0;i<16;i++){ int best=0, bd=1<<30;
      for(int k=0;k<8;k++){ int v= k==0? amax : k==1? amin : ((8-k)*amax+(k-1)*amin)/7, d=abs(v-px[i][3]); if(d<bd){ bd=d; best=k; } }
      ab|=(u64)best<<(3*i); }
  for(int k=0;k<6;k++) o[2+k]=(u8)(ab>>(8*k));
  /* colour: the two extremes along luminance of the visible pixels, four colours */
  int lo=-1, hi=-1, llo=1<<30, lhi=-1;
  for(int i=0;i<16;i++){ if(!px[i][3]) continue; int l=px[i][0]*2+px[i][1]*5+px[i][2]; if(l<llo){ llo=l; lo=i; } if(l>lhi){ lhi=l; hi=i; } }
  if(lo<0){ lo=hi=0; }
  int ch[3]={px[hi][0],px[hi][1],px[hi][2]}, cl[3]={px[lo][0],px[lo][1],px[lo][2]};
  u16 c0=to565(ch), c1=to565(cl); u32 cb=0;
  if(c0<c1){ u16 t=c0; c0=c1; c1=t; }
  if(c0==c1){ if(c0) c1=(u16)(c0-1); else c0=1; }   /* c0>c1 keeps the four-colour mode */
  int p[4][3]; from565(c0,p[0]); from565(c1,p[1]); for(int k=0;k<3;k++){ p[2][k]=(2*p[0][k]+p[1][k])/3; p[3][k]=(p[0][k]+2*p[1][k])/3; }
  for(int i=0;i<16;i++){ int best=0, bd=1<<30;
    for(int k=0;k<4;k++){ int d=0; for(int c=0;c<3;c++){ int e=p[k][c]-px[i][c]; d+=e*e; } if(d<bd){ bd=d; best=k; } }
    cb|=(u32)best<<(2*i); }
  o[8]=(u8)c0; o[9]=(u8)(c0>>8); o[10]=(u8)c1; o[11]=(u8)(c1>>8); o[12]=(u8)cb; o[13]=(u8)(cb>>8); o[14]=(u8)(cb>>16); o[15]=(u8)(cb>>24); }

/* ------------------------------------------------------------------ images (straight RGBA, 0..1) */
typedef struct { int w, h; float* p; } Img;
static Img img_new(int w, int h){ Img m={w,h,calloc((size_t)w*h*4,sizeof(float))}; return m; }
static float* px_at(Img* m, int x, int y){ return m->p+((size_t)y*m->w+x)*4; }
/* a glyph cell of the original atlas */
static Img glyph_img(const Font* f, u16 ch, int* ok){
  int g=glyph_of(f,ch); Img m={0,0,NULL}; *ok=0; if(g<0) return m;
  const short* r=f->gl[g]; int x0=r[0], y0=r[1], w=r[2], h=r[3]; if(w<=0 || h<=0 || x0+w>(int)f->w || y0+h>(int)f->h) return m;
  m=img_new(w,h); *ok=1;
  for(int y=0;y<h;y++) for(int x=0;x<w;x++){ int X=x0+x, Y=y0+y; u8 b[16][4]; bc3_decode(f->sw+bl_off(f,(u32)X/4,(u32)Y/4),b);
    const u8* t=b[(Y&3)*4+(X&3)]; float* d=px_at(&m,x,y); for(int k=0;k<4;k++) d[k]=t[k]/255.0f; }
  return m; }
/* src scaled into dst (bilinear on premultiplied colour), keeping its aspect, centred */
static void blit_fit(Img* d, const Img* s){
  float k=(float)d->w/s->w; if((float)d->h/s->h<k) k=(float)d->h/s->h;
  float ox=(d->w-s->w*k)/2, oy=(d->h-s->h*k)/2;
  for(int y=0;y<d->h;y++) for(int x=0;x<d->w;x++){ float sx=(x+0.5f-ox)/k-0.5f, sy=(y+0.5f-oy)/k-0.5f; float acc[4]={0,0,0,0};
    int x0=(int)floorf(sx), y0=(int)floorf(sy); float fx=sx-x0, fy=sy-y0;
    for(int j=0;j<2;j++) for(int i=0;i<2;i++){ int X=x0+i, Y=y0+j; if(X<0||Y<0||X>=s->w||Y>=s->h) continue;
      float wgt=(i? fx : 1-fx)*(j? fy : 1-fy); const float* q=s->p+((size_t)Y*s->w+X)*4;
      for(int c=0;c<3;c++) acc[c]+=q[c]*q[3]*wgt;
      acc[3]+=q[3]*wgt; }
    float* o=px_at(d,x,y); if(acc[3]>0){ for(int c=0;c<3;c++) o[c]=acc[c]/acc[3]; } o[3]=acc[3]; } }
static float clampf(float v){ return v<0? 0 : v>1? 1 : v; }
/* paint colour col with coverage cov over a pixel, inside the shape's own alpha */
static void paint(float* o, const float col[3], float cov){ for(int c=0;c<3;c++) o[c]+= (col[c]-o[c])*cov; if(o[3]<cov) o[3]=cov; }
static float seg_d(float px, float py, float ax, float ay, float bx, float by){
  float vx=bx-ax, vy=by-ay, wx=px-ax, wy=py-ay, l=vx*vx+vy*vy, t= l>0? (wx*vx+wy*vy)/l : 0; t= t<0? 0 : t>1? 1 : t;
  float dx=wx-vx*t, dy=wy-vy*t; return sqrtf(dx*dx+dy*dy); }
/* shapes in the cell's unit square (0..1 on its short side, centred): segments and rings, width in units */
typedef struct { float ax, ay, bx, by; } Seg;
static void draw_segs(Img* m, const Seg* s, int n, float width, const float col[3], float cx, float cy, float u){
  for(int y=0;y<m->h;y++) for(int x=0;x<m->w;x++){ float X=(x+0.5f-cx)/u, Y=(y+0.5f-cy)/u, d=1e9f;
    for(int i=0;i<n;i++){ float e=seg_d(X,Y,s[i].ax,s[i].ay,s[i].bx,s[i].by); if(e<d) d=e; }
    float cov=clampf((width/2-d)*u+0.5f); if(cov>0) paint(px_at(m,x,y),col,cov); } }
static void draw_ring(Img* m, float r, float width, const float col[3], float cx, float cy, float u){
  for(int y=0;y<m->h;y++) for(int x=0;x<m->w;x++){ float X=(x+0.5f-cx)/u, Y=(y+0.5f-cy)/u, d=fabsf(sqrtf(X*X+Y*Y)-r);
    float cov=clampf((width/2-d)*u+0.5f); if(cov>0) paint(px_at(m,x,y),col,cov); } }

static const float C_WHITE[3]={1,1,1}, C_FILL[3]={20/255.f,26/255.f,40/255.f}, C_LIGHT[3]={225/255.f,232/255.f,242/255.f}, C_RING[3]={200/255.f,210/255.f,225/255.f};
/* the Play screen's colours (ui.cpp draw_prompt): Xbox B A Y X by Switch position east south north west; PlayStation
   circle cross triangle square */
static const float XC[4][3]={{230/255.f,70/255.f,70/255.f},{110/255.f,200/255.f,80/255.f},{240/255.f,200/255.f,60/255.f},{70/255.f,140/255.f,240/255.f}};
static const float PC[4][3]={{240/255.f,90/255.f,90/255.f},{110/255.f,160/255.f,240/255.f},{80/255.f,210/255.f,170/255.f},{230/255.f,120/255.f,200/255.f}};

/* the game's glyph recoloured: its white body becomes fill, its dark marks become mark */
static void recolour(Img* m, const float fill[3], const float mark[3]){
  for(int i=0;i<m->w*m->h;i++){ float* q=m->p+(size_t)i*4; float l=(q[0]*2+q[1]*5+q[2])/8; float t=clampf((l-0.25f)/0.5f);   /* 1 body, 0 mark */
    for(int c=0;c<3;c++) q[c]=mark[c]+(fill[c]-mark[c])*t; } }
/* text in the game's own font (its regular glyphs), centred in the box (units of pixels), colour col */
static void draw_text(const Font* f, Img* m, const char* s, float bx, float by, float bw, float bh, const float col[3]){
  int n=(int)strlen(s); Img g[4]; int ok[4]; float tw=0, th=0;
  for(int i=0;i<n && i<4;i++){ g[i]=glyph_img(f,(u16)(unsigned char)s[i],&ok[i]); if(ok[i]){ tw+=g[i].w; if(g[i].h>th) th=g[i].h; } }
  float k= th>0? bh/th : 1; if(tw*k>bw) k=bw/tw;
  float x=bx+(bw-tw*k)/2;
  for(int i=0;i<n && i<4;i++){ if(!ok[i]) continue;
    for(int y=0;y<m->h;y++) for(int xx=0;xx<m->w;xx++){ float sx=(xx+0.5f-x)/k, sy=(y+0.5f-(by+(bh-th*k)/2))/k;
      if(sx<0 || sy<0 || sx>=g[i].w || sy>=g[i].h) continue;
      float a=g[i].p[((size_t)(int)sy*g[i].w+(int)sx)*4+3]; if(a>0) paint(px_at(m,xx,y),col,a); }
    x+=g[i].w*k; free(g[i].p); } }

/* the icon for physical position pos in a family, drawn into the w x h cell of kind */
static Img icon(const Font* f, int fam, int pos, int kind, int w, int h){
  Img out=img_new(w,h); int ok=0;
  if(fam==FAM_NINTENDO || (pos>=4 && pos<6) || pos>=12){   /* the game's own glyph; sticks and d-pad look alike everywhere */
    Img g=glyph_img(f,own_glyph(pos,kind),&ok); if(ok){ blit_fit(&out,&g); free(g.p); } return out; }
  if(pos<4){   /* face: the game's disc, dark, with the family's mark */
    static const u16 xl[4]={0x1801,0x1800,0x1803,0x1802};   /* the Xbox letter at east south north west: B A Y X */
    Img g=glyph_img(f,fam==FAM_XBOX? xl[pos] : 0x1800,&ok); if(!ok) return out;
    if(fam==FAM_XBOX) recolour(&g,C_FILL,XC[pos]); else recolour(&g,C_FILL,C_FILL);
    float u=(g.w<g.h? g.w : g.h)/2.0f, cx=g.w/2.0f, cy=g.h/2.0f;
    draw_ring(&g,0.86f,0.08f,fam==FAM_XBOX? XC[pos] : C_RING,cx,cy,u);
    if(fam==FAM_PS){ const float* c=PC[pos]; float s=0.42f, wd=0.13f;
      if(pos==0) draw_ring(&g,s,wd,c,cx,cy,u);
      else if(pos==1){ Seg x[2]={{-s,-s,s,s},{-s,s,s,-s}}; draw_segs(&g,x,2,wd,c,cx,cy,u); }
      else if(pos==2){ Seg t[3]={{0,-s,s,s*0.75f},{s,s*0.75f,-s,s*0.75f},{-s,s*0.75f,0,-s}}; draw_segs(&g,t,3,wd,c,cx,cy,u); }
      else { float q=s*0.8f; Seg r[4]={{-q,-q,q,-q},{q,-q,q,q},{q,q,-q,q},{-q,q,-q,-q}}; draw_segs(&g,r,4,wd,c,cx,cy,u); } }
    blit_fit(&out,&g); free(g.p); return out; }
  if(pos<10){   /* shoulders: the game's tab, dark, with the family's label in the game's font */
    static const char* XB[4]={"LB","RB","LT","RT"}; static const char* PS[4]={"L1","R1","L2","R2"};
    Img g=glyph_img(f,0x1806,&ok); if(!ok) return out;   /* the ZL tab: room for two letters */
    recolour(&g,C_FILL,C_FILL); draw_text(f,&g,fam==FAM_XBOX? XB[pos-6] : PS[pos-6],g.w*0.12f,g.h*0.22f,g.w*0.76f,g.h*0.5f,C_LIGHT);
    blit_fit(&out,&g); free(g.p); return out; }
  { /* + and -: Xbox Menu and View, PlayStation Options and Create; a disc for the circle glyphs, bare for the bar ones */
    int disc= kind!=K_PM_BAR; Img g;
    if(disc){ g=glyph_img(f,0x180D,&ok); if(!ok) return out; recolour(&g,C_FILL,C_FILL); draw_ring(&g,0.86f,0.08f,C_RING,g.w/2.0f,g.h/2.0f,(g.w<g.h? g.w : g.h)/2.0f); }
    else { g=img_new(w,h); }
    const float* c= disc? C_LIGHT : C_WHITE;
    float u=(g.w<g.h? g.w : g.h)/2.0f, cx=g.w/2.0f, cy=g.h/2.0f, s= disc? 0.42f : 0.7f, wd= disc? 0.11f : 0.17f;
    if(pos==10){   /* three bars: Menu and Options */
      Seg b[3]={{-s,-s*0.6f,s,-s*0.6f},{-s,0,s,0},{-s,s*0.6f,s,s*0.6f}}; draw_segs(&g,b,3,wd,c,cx,cy,u); }
    else if(fam==FAM_XBOX){   /* View: two overlapping squares */
      float q=s*0.55f, o=s*0.35f; Seg r[8]={{-q-o,-q-o,q-o,-q-o},{q-o,-q-o,q-o,q-o},{q-o,q-o,-q-o,q-o},{-q-o,q-o,-q-o,-q-o},
        {-q+o,-q+o,q+o,-q+o},{q+o,-q+o,q+o,q+o},{q+o,q+o,-q+o,q+o},{-q+o,q+o,-q+o,-q+o}}; draw_segs(&g,r,8,wd*0.8f,c,cx,cy,u); }
    else { Seg r[3]={{-s*0.6f,s*0.6f,-s*0.25f,-s*0.7f},{0,s*0.6f,0,-s*0.8f},{s*0.6f,s*0.6f,s*0.25f,-s*0.7f}}; draw_segs(&g,r,3,wd,c,cx,cy,u); }   /* Create: three rays */
    blit_fit(&out,&g); free(g.p); return out; } }

/* a keycap for key vk in a w x h cell: a dark rounded key with a light rim (the face icons' colours), its name in the
   game's font, or an arrow for the arrow keys; wider for longer names, as far as the cell allows */
static Img keycap(const Font* f, int vk, int w, int h){
  Img m=img_new(w,h); char lab[8]; prompts_key_label(vk,lab); int arrow= vk>=37 && vk<=40, n=(int)strlen(lab);
  float kh=h*0.9f, kw= arrow || n<=1? kh : kh*(n==2? 1.3f : n==3? 1.65f : 2.0f); if(kw>w*0.98f) kw=w*0.98f;
  float cx=w/2.0f, cy=h/2.0f, r=kh*0.24f, bw=kh*0.08f; if(r>kw/2) r=kw/2;
  for(int y=0;y<h;y++) for(int x=0;x<w;x++){   /* signed distance to the rounded rectangle, < 0 inside */
    float dx=fabsf(x+0.5f-cx)-(kw/2-r), dy=fabsf(y+0.5f-cy)-(kh/2-r), ox=dx>0? dx : 0, oy=dy>0? dy : 0;
    float d=sqrtf(ox*ox+oy*oy)+(dx>dy? (dx<0? dx : 0) : (dy<0? dy : 0))-r;
    float in=clampf(0.5f-d); if(in>0) paint(px_at(&m,x,y),C_FILL,in);
    float rim=clampf(bw/2-fabsf(d+bw/2)+0.5f); if(rim>0) paint(px_at(&m,x,y),C_RING,rim*in); }
  if(arrow){   /* left up right down */
    float u=kh/2, s=0.42f, hd=0.26f; Seg a[3]={{-s,0,s,0},{-s,0,-s+hd,-hd},{-s,0,-s+hd,hd}};
    for(int i=0;i<3;i++){ float* q=&a[i].ax; for(int j=0;j<2;j++){ float X=q[j*2], Y=q[j*2+1];   /* rotate the left arrow */
        if(vk==38){ q[j*2]=Y; q[j*2+1]=X; } else if(vk==39){ q[j*2]=-X; q[j*2+1]=Y; } else if(vk==40){ q[j*2]=Y; q[j*2+1]=-X; } } }
    draw_segs(&m,a,3,0.13f,C_LIGHT,cx,cy,u); }
  else draw_text(f,&m,lab,cx-kw/2+kw*0.14f,cy-kh/2+kh*0.2f,kw*0.72f,kh*0.6f,C_LIGHT);
  return m; }

/* ------------------------------------------------------------------ the guest copy of the atlas */
/* reads guest memory that may be unmapped meanwhile without faulting */
static int safe_read(const u8* p, u8* d, size_t n){
#ifdef _WIN32
  SIZE_T got=0; return ReadProcessMemory(GetCurrentProcess(),p,d,n,&got) && got==n? 0 : -1;
#else
  static int no_vm;   /* process_vm_readv refused (a sandbox's seccomp filter, an old kernel): through a pipe instead */
  if(!no_vm){ struct iovec l={d,n}, r={(void*)p,n}; ssize_t got=process_vm_readv(getpid(),&l,1,&r,1,0);
    if(got==(ssize_t)n) return 0;
    if(got>=0 || (errno!=ENOSYS && errno!=EPERM)) return -1;
    no_vm=1; LOG("button icons: process_vm_readv: %s; guest memory is read through a pipe\n",strerror(errno)); }
  /* write() from memory that isn't mapped fails with EFAULT instead of a fault. A pipe of its own for each call: the
     main thread checks one font while the other is being located */
  int fd[2], bad=0; if(pipe(fd)) return -1;
  while(n && !bad){ size_t k= n<4096? n : 4096; ssize_t w=write(fd[1],p,k);
    if(w>0){ size_t got=0; while(got<(size_t)w){ ssize_t r=read(fd[0],d+got,(size_t)w-got); if(r<=0) break; got+=(size_t)r; } if(got<(size_t)w) bad=1; }
    if(w!=(ssize_t)k) bad=1;
    p+=k; d+=k; n-=k; }
  close(fd[0]); close(fd[1]); return bad? -1 : 0;
#endif
}
static int verify_at(const Font* f, u64 gva, const u8* want){   /* 64 blocks spread over the atlas, and every button cell's first */
  u32 bw=f->w/4, bhn=f->h/4; u8 b[16];
  for(int i=0;i<64;i++){ u32 bx=(u32)((i*37u+5)%bw), by=(u32)((i*53u+3)%bhn); u64 o=bl_off(f,bx,by);
    if(safe_read(GP(gva+o),b,16) || memcmp(b,want+o,16)) return 0; }
  return 1; }
static void locate_thread(void* arg){ Font* f=arg;
  plat_thread_low_priority();
  extern int mem_block_get(int,u64*,u64*);
  /* a key block: the middle of the A glyph, unique in the atlas */
  int g=glyph_of(f,0x1800); u64 ko=0;
  if(g>=0){ const short* r=f->gl[g]; ko=bl_off(f,(u32)(r[0]+r[2]/2)/4,(u32)(r[1]+r[3]/2)/4); }
  u64 k8; memcpy(&k8,f->sw+ko,8);
  size_t cap=1u<<20; u8* buf=malloc(cap+16);
  for(int tries=0;tries<90 && buf;tries++){
    u64 a, s; for(int bi=0; mem_block_get(bi,&a,&s) && !f->gva; bi++){
      for(u64 c=0;c<s && !f->gva;c+=cap){ size_t n= s-c<cap? (size_t)(s-c) : cap; if(safe_read(GP(a+c),buf,n)) continue;
        for(size_t i=0;i+16<=n;i+=16){ u64 v; memcpy(&v,buf+i,8); if(v!=k8 || memcmp(buf+i,f->sw+ko,16)) continue;
          u64 hit=a+c+i; if(hit<ko || ((hit-ko)&511)) continue;
          if(verify_at(f,hit-ko,f->sw)){ f->gva=hit-ko; break; } } } }
    if(f->gva) break;
    plat_sleep_ns(2000000000ull); }
  free(buf);
  if(f->gva) LOG("button icons: the font atlas is at guest 0x%llx\n",(unsigned long long)f->gva);
  else LOG("button icons: the font atlas was not found in guest memory: the icons stay the game's\n");
  f->locating=0; }

/* ------------------------------------------------------------------ applying */
static void write_block(Font* f, u64 o, const u8* b){
  if(!memcmp(f->cur+o,b,16)) return;
  memcpy(GP(f->gva+o),b,16); memcpy(f->cur+o,b,16);
  if(g_ww_touch) g_ww_touch(f->gva+o); }
/* the cell with img (NULL = the original) merged into its blocks; pixels outside the cell keep the atlas' own */
static void put_cell(Font* f, const Cell* c, const Img* m){
  for(u32 by=c->y/4; by<=(u32)(c->y+c->h-1)/4; by++) for(u32 bx=c->x/4; bx<=(u32)(c->x+c->w-1)/4; bx++){
    u64 o=bl_off(f,bx,by); int inside= bx*4>=c->x && by*4>=c->y && bx*4+4<=(u32)c->x+c->w && by*4+4<=(u32)c->y+c->h;
    if(!m){ write_block(f,o,f->sw+o); continue; }
    u8 px[16][4]; if(!inside) bc3_decode(f->sw+o,px);
    for(int i=0;i<16;i++){ int X=(int)bx*4+(i&3), Y=(int)by*4+(i>>2);
      if(X<c->x || Y<c->y || X>=c->x+c->w || Y>=c->y+c->h) continue;
      const float* q=m->p+((size_t)(Y-c->y)*m->w+(X-c->x))*4; for(int k=0;k<4;k++) px[i][k]=(u8)(clampf(q[k])*255.0f+0.5f); }
    u8 b[16]; prompts_bc3_encode((const u8(*)[4])px,b); write_block(f,o,b); } }
static int g_last_family=FAM_NINTENDO;
/* the button cells of the font's other sizes. A glyph without an advance is the size's missing-glyph box (occ_20 has
   those for all but its small L and R) and stays. The cell is cut to the glyph's outline: the new icon is drawn as small */
extern const char* romfs_host(const char* path);   /* svc_fs.c */
static void sizes_load(Font* f){
  const char* b=f->font+strlen(f->font); while(b>f->font && b[-1]!='/' && b[-1]!='\\') b--;
  int pl=(int)ends(b,"_32.bfont"); if(!pl) return;
  for(int z=1;z<5;z++){ char p[64]; snprintf(p,sizeof p,"system/fonts/%.*s_%s.bfont",pl,b,prompts_font_size[z]);
    const char* host=romfs_host(p); size_t n=0; u8* d= host? rd(host,&n) : NULL; if(!d) continue;
    u32 cnt= n<0x60 || memcmp(d,"MFNT",4)? 0 : ld32(d+0x20), at= cnt? ld32(d+0x28) : 0; if(at+(u64)cnt*14>n) cnt=0;
    for(int i=0;i<NPG;i++){ int g=glyph_of(f,PG[i].ch); if(g<0 || (u32)g>=cnt) continue;
      short r[7]; memcpy(r,d+at+(size_t)g*14,14); if(!r[6]) continue;
      if(r[0]<0 || r[1]<0 || r[2]<=0 || r[3]<=0 || r[0]+r[2]>(int)(f->w&~3u) || r[1]+r[3]>(int)(f->h&~3u)) continue;
      int seen=0, x0=r[2], y0=r[3], x1=-1, y1=-1;   /* a cell shared with the 32 size is drawn once, with that size */
      for(int j=0;j<NPG && !seen;j++){ int q=glyph_of(f,PG[j].ch); seen= q>=0 && !memcmp(f->gl[q],r,8); }
      for(int y=0;y<r[3];y++) for(int x=0;x<r[2];x++){ int X=r[0]+x, Y=r[1]+y; u8 px[16][4]; bc3_decode(f->sw+bl_off(f,(u32)X/4,(u32)Y/4),px);
        if(px[(Y&3)*4+(X&3)][3]){ if(x<x0) x0=x; if(x>x1) x1=x; if(y<y0) y0=y; if(y>y1) y1=y; } }
      if(seen || x1<0) continue;
      Cell c={(u16)(r[0]+x0),(u16)(r[1]+y0),(u16)(x1-x0+1),(u16)(y1-y0+1),PG[i].btn,PG[i].kind};
      for(int j=0;j<f->nmore && !seen;j++) seen= f->more[j].x==c.x && f->more[j].y==c.y;
      Cell* m= seen? NULL : realloc(f->more,(size_t)(f->nmore+1)*sizeof *m); if(m){ f->more=m; m[f->nmore++]=c; } }
    free(d); }
  if(f->nmore) LOG("button icons: %d more button cells in the font's other sizes\n",f->nmore); }
/* what apply drew last, for the runtime's own prompts (prompts_icon_rgba); the generation counts the changes */
static struct { volatile int on, fam, swap; int map[16], kb[16]; volatile unsigned gen; } A;
/* an icon drawn at twice the size of the cell, averaged down: its label stays readable in small text */
static Img halve(Img m){ Img o=img_new(m.w/2,m.h/2);
  for(int y=0;y<o.h;y++) for(int x=0;x<o.w;x++){ float s[4]={0,0,0,0}, *d=px_at(&o,x,y);
    for(int i=0;i<4;i++){ const float* q=px_at(&m,x*2+(i&1),y*2+(i>>1)); for(int k=0;k<3;k++) s[k]+=q[k]*q[3]; s[3]+=q[3]; }
    if(s[3]>0) for(int k=0;k<3;k++) d[k]=s[k]/s[3];
    d[3]=s[3]/4; }
  free(m.p); return o; }
static void draw_cell(Font* f, const Cell* c, int small, int on, int fam, const int map[16], const int kb[16], int swap){
  int z= small? 2 : 1;
  if(on && fam==FAM_KEY){ int vk=kb_key(c->btn,kb,swap); if(!vk){ put_cell(f,c,NULL); return; }   /* no key: the game's own */
    Img m=keycap(f,vk,c->w*z,c->h*z); if(small) m=halve(m); put_cell(f,c,&m); free(m.p); return; }
  int pos= on? prompts_position(c->btn,map,swap) : c->btn;
  /* as the game draws it: off, unbound, or the button's own place in the Nintendo set or on a stick or the d-pad */
  if(!on || pos<0 || (pos==c->btn && (fam==FAM_NINTENDO || (pos>=4 && pos<6) || pos>=12))){ put_cell(f,c,NULL); return; }
  Img m=icon(f,fam,pos,c->kind,c->w*z,c->h*z); if(small) m=halve(m); put_cell(f,c,&m); free(m.p); }
static void apply(Font* f, int on, int fam, const int map[16], const int kb[16], int swap){
  if(f==&FS[0]){ A.fam=fam; A.swap=swap; memcpy(A.map,map,sizeof A.map); memcpy(A.kb,kb,sizeof A.kb); A.on=on; A.gen++; }
  for(int i=0;i<NPG;i++){ int g=glyph_of(f,PG[i].ch); if(g<0) continue; const short* r=f->gl[g]; if(r[2]<=0 || r[3]<=0) continue;
    Cell c={(u16)r[0],(u16)r[1],(u16)r[2],(u16)r[3],PG[i].btn,PG[i].kind}; draw_cell(f,&c,0,on,fam,map,kb,swap); }
  for(int i=0;i<f->nmore;i++) draw_cell(f,&f->more[i],1,on,fam,map,kb,swap); }
/* #41: an icon pack and a fan translation (lang_packs.h) both replace occ_atlas.bctex. svc_fs.c lang_pack_apply keeps the
   translation's atlas (its accented letters) and has this copy in the icon pack's button glyphs (U+1800..U+18FF, the
   rectangles of occ_32.bfont and of the small L and R in occ_20.bfont): a block wholly inside a button glyph is copied
   as it is; one a glyph covers only in part is copied whole when its other pixels decode exactly the same in both (the
   glyphs' transparent margins), else merged pixel by pixel and encoded again. Both packs re-encode the whole atlas, so
   blocks can't be compared with the game's own. font, icon_font: the font files in the order of prompts_font_size, NULL
   = none; icon_font, icon_table: the ones the icon pack goes with (the same unless the translation brings its own font):
   a button glyph that is not at the same place in both can't be copied. out gets the result ("MTXT" header + gzip),
   reused while the input files and out itself are as out.key records them (the inputs' hash, then the result's). Returns
   the file's size, 0 on failure (the translation's atlas stays, and the runtime draws the icons: pack_auto) */
char g_icon_pack_merged[1200];   /* that file, once in use: it carries the pack's icons */
static u64 fnv(u64 h, const u8* p, size_t n){ for(size_t i=0;i<n;i++){ h^=p[i]; h*=1099511628211ull; } return h; }
/* glyph codes and rectangles (x, y, w, h) of a font's button glyphs, U+1800..U+18FF; the number, -1 = damaged files.
   drawn: without the missing-glyph boxes (no advance), which every size but 32 has for most of them */
static int btn_rects(const u8* fnt, size_t fnn, const u8* tb, size_t tn, int drawn, short r[256][4]){
  memset(r,0,256*4*sizeof(short)); int k=0;
  if(!fnt || !tb || fnn<0x60 || memcmp(fnt,"MFNT",4) || tn<24 || memcmp(tb,"MUCT",4)) return -1;
  u32 n=ld32(fnt+0x20), go=ld32(fnt+0x28), cnt=ld32(tb+8), to=ld32(tb+16);
  if(go+(u64)n*14>fnn || to+(u64)cnt*8>tn) return -1;
  for(u32 i=0;i<cnt;i++){ u32 cp=ld32(tb+to+i*8)&0xFFFF, g=ld32(tb+to+i*8+4); if(cp<0x1800 || cp>0x18FF || g>=n) continue;
    short q[7]; memcpy(q,fnt+go+(size_t)g*14,14); if(q[2]<=0 || q[3]<=0 || (drawn && !q[6])) continue; memcpy(r[cp-0x1800],q,8); k++; }
  return k; }
u64 prompts_merge_atlas(const char* base, const char* icons, const char* const font[5], const char* table, const char* const icon_font[5], const char* icon_table, const char* out){
  size_t bn=0, in=0, fnn[5]={0}, tn=0; u8* b=rd(base,&bn); u8* ic=rd(icons,&in); u8* fnt[5]={0}; u8* tb=rd(table,&tn);
  static short rc[5][256][4]; for(int z=0;z<5;z++) if(font[z]) fnt[z]=rd(font[z],&fnn[z]);
  u8* mask=NULL; u8* gz=NULL; Xtx xb={0}, xi={0}; u64 size=0; const char* why="a file could not be read";
  char key[40], kp[1300], rec[80]; FILE* f;
  if(!b || !ic || !fnt[0] || !tb) goto out;
  why="the font files are damaged";
  for(int z=0;z<5;z++) if(font[z] && btn_rects(fnt[z],fnn[z],tb,tn,z>0,rc[z])<0) goto out;
  for(int z=0;z<5;z++) if((font[z] || icon_font[z]) && (!font[z] || !icon_font[z] || strcmp(font[z],icon_font[z]) || strcmp(table,icon_table))){
    static short ri[256][4]; size_t fn2=0, tn2=0; u8* f2= icon_font[z]? rd(icon_font[z],&fn2) : NULL; u8* t2=rd(icon_table,&tn2);
    int ni=btn_rects(f2,fn2,t2,tn2,z>0,ri); free(f2); free(t2);
    why="the translation's font has them in other places"; if(ni<0 || memcmp(rc[z],ri,sizeof ri)) goto out; }
  { u64 h=fnv(1469598103934665603ull,(const u8*)"merge 2",7); h=fnv(h,b,bn); h=fnv(h,ic,in); h=fnv(h,tb,tn);
    for(int z=0;z<5;z++) if(fnt[z]) h=fnv(h,fnt[z],fnn[z]);
    snprintf(key,sizeof key,"%016llx",(unsigned long long)h); snprintf(kp,sizeof kp,"%s.key",out); }
  if((f=fopen(kp,"rb"))){ char k[80]={0}; size_t got=fread(k,1,sizeof k-1,f); fclose(f); k[got]=0;
    size_t on=0; u8* od= !strncmp(k,key,16) && k[16]==' '? rd(out,&on) : NULL;
    if(od && on>16){ snprintf(rec,sizeof rec,"%s %016llx",key,(unsigned long long)fnv(1469598103934665603ull,od,on));
      if(!strcmp(k,rec)) size=on; }
    free(od);
    if(size){ LOG("button icons: the translation's font with the icon pack's button glyphs (%s)\n",out); goto out; } }
  why="the atlases could not be unpacked";
  if(!xtx_read(b,bn,&xb) || !xtx_read(ic,in,&xi)) goto out;
  why="the two atlases differ in size or layout";
  if(xb.w!=xi.w || xb.h!=xi.h || xb.bh!=xi.bh || xb.dn!=xi.dn) goto out;
  u32 W=xb.w, H=xb.h, ng=0, nfull=0, nwhole=0, nmerge=0;
  why="out of memory"; mask=calloc((size_t)W*H,1); if(!mask) goto out;
  for(int z=0;z<5;z++) if(font[z]) for(int i=0;i<256;i++){ const short* r=rc[z][i]; if(r[2]<=0) continue; ng++;
      for(int y=r[1]; y<r[1]+r[3]; y++) for(int x=r[0]; x<r[0]+r[2]; x++) if(x>=0 && y>=0 && (u32)x<W && (u32)y<H) mask[(size_t)y*W+x]=1; }
  why="the font has no button glyphs"; if(!ng) goto out;
  { u8* db=xb.x+xb.d; const u8* di=xi.x+xi.d;
    for(u32 by=0;by<H/4;by++) for(u32 bx=0;bx<W/4;bx++){
      int k=0; for(int i=0;i<16;i++) k+=mask[(size_t)(by*4+(i>>2))*W+bx*4+(i&3)];
      if(!k) continue;
      u64 o=bl_off_at(bx,by,W,xb.bh); if(o+16>xb.dn) continue;
      if(k==16){ memcpy(db+o,di+o,16); nfull++; continue; }
      u8 pb[16][4], pi[16][4]; bc3_decode(db+o,pb); bc3_decode(di+o,pi); int same=1;
      for(int i=0;i<16 && same;i++) if(!mask[(size_t)(by*4+(i>>2))*W+bx*4+(i&3)] && memcmp(pb[i],pi[i],4)) same=0;
      if(same){ memcpy(db+o,di+o,16); nwhole++; continue; }
      for(int i=0;i<16;i++) if(mask[(size_t)(by*4+(i>>2))*W+bx*4+(i&3)]) memcpy(pb[i],pi[i],4);
      prompts_bc3_encode((const u8(*)[4])pb,db+o); nmerge++; } }
  { why="zlib could not pack it";
    int (*init)(PZ*,int,int,int,int,int,const char*,int)=(int(*)(PZ*,int,int,int,int,int,const char*,int))zsym("deflateInit2_");
    int (*def)(PZ*,int)=(int(*)(PZ*,int))zsym("deflate"); int (*end)(PZ*)=(int(*)(PZ*))zsym("deflateEnd");
    if(!init || !def || !end) goto out;
    size_t cap=xb.n+xb.n/8+4096; gz=malloc(cap+8); if(!gz) goto out; memcpy(gz,b,8);   /* the translation's MTXT header */
    PZ s; memset(&s,0,sizeof s); s.next_in=xb.x; s.avail_in=(unsigned)xb.n; s.next_out=gz+8; s.avail_out=(unsigned)cap;
    if(init(&s,9,8,31,8,0,"1.2.11",(int)sizeof s)!=0) goto out;   /* gzip, as the game's own files */
    int r=def(&s,4); size_t got=s.total_out; end(&s); if(r!=1) goto out;
    char tmp[1300]; snprintf(tmp,sizeof tmp,"%s.tmp",out); why="the file could not be written";
    FILE* w=fopen(tmp,"wb"); if(!w) goto out;
    int ok= fwrite(gz,1,got+8,w)==got+8; ok= fclose(w)==0 && ok;
    remove(kp); remove(out); if(!ok || rename(tmp,out)){ remove(tmp); goto out; }   /* no key: never reused half done */
    snprintf(rec,sizeof rec,"%s %016llx",key,(unsigned long long)fnv(1469598103934665603ull,gz,got+8));
    if((w=fopen(kp,"wb"))){ fputs(rec,w); fclose(w); }
    size=got+8; }
  LOG("button icons: the translation's font with the icon pack's button glyphs: %u glyphs, %u blocks copied, %u copied whole, %u merged (%s)\n",ng,nfull,nwhole,nmerge,out);
out:
  if(!size) LOG("button icons: the icon pack's buttons could not be added to the translation's font (%s): the runtime draws them\n",why);
  free(b); free(ic); for(int z=0;z<5;z++) free(fnt[z]); free(tb); free(mask); free(gz); free(xb.x); free(xi.x);
  return size; }
/* An icon pack (svc_fs.c icon_pack_apply) replaces occ_atlas.bctex only. When the game draws its prompts from another
   atlas (Chinese, Japanese, Korean, Russian: GitHub #97) or from a translation's occ_atlas (#41),
   the pack's icons never show, so the runtime draws that pack's family into the atlas in use (a translation's: unless
   prompts_merge_atlas could add the pack's own glyphs) */
char g_icon_pack_choice[8];   /* "xbox", "ps4", "ps5": the pack applied at start; "" = none */
char g_icon_pack_dir[64];     /* its mod folder */
static int pack_auto(const Font* f){
  if(g_opt_live_icons || !g_icon_pack_choice[0] || f->seen!=7 || strstr(f->atlas,g_icon_pack_dir) || !strcmp(f->atlas,g_icon_pack_merged)) return 0;
  static int said; if(!said){ said=1; const char* b=strrchr(f->atlas,'/'); b= b? b+1 : f->atlas;
    const char* m=strstr(f->atlas,"mods/"); char mod[80]=""; if(m){ m+=5; size_t l=strcspn(m,"/\\"); if(l<60) snprintf(mod,sizeof mod," (mod %.*s)",(int)l,m); }
    LOG("button icons: the game draws its prompts from %s%s, not from the icon pack: the runtime draws the %s icons\n",b,mod,g_icon_pack_choice); }
  return 1; }
/* the family of the controller icons the game shows now (0 Nintendo, 1 Xbox, 2 PlayStation), for the in-game menu's
   prompts (dread_ui/ov.cpp): live icons follow button_icons and the pad, else the icon pack applied at start, else the
   game's own. Any thread (reads only) */
int prompts_game_family(void){
  if(g_opt_live_icons){ int last=g_last_family; return prompts_family(g_opt_button_icons,backend_pad_family_live(),&last); }
  if(g_icon_pack_choice[0]){ int last=FAM_NINTENDO; return prompts_family(g_icon_pack_choice,0,&last); }
  return FAM_NINTENDO; }
/* prompts_parse_kb for the moment: while Space confirms (main.c swr_kb_space) B, Back there, shows its other key */
void prompts_kb_now(int key[16]){ extern volatile int g_kb_space_menu; int alt[16]; parse_kb(g_opt_kb_map,key,alt);
  if(g_kb_space_menu && key[1]==32 && alt[1]) key[1]=alt[1]; }
static void tick_font(Font* f){
  int map[16]; prompts_parse_map(g_opt_pad_map,map);
  /* changed game buttons (#129): the game's own icons and the packs would show the wrong buttons, so they are drawn live */
  int remapped=0; for(int i=0;i<16;i++) if(map[i]!=i) remapped=1;
  int live= g_opt_live_icons || remapped;
  /* menu_buttons=swap (#129 comment): in a menu the bottom button confirms, so the A and B cells change places. With an icon
     pack or the game's own icons (nothing else drawn live) the atlas's own glyphs move: the pack's art is by position, so
     its bottom-button picture lands on Confirm (an Xbox pack's A, not its B) */
  int swaponly= g_opt_menu_swap && !live;
  int kb= g_opt_kb_icons && g_kb_last, pk=pack_auto(f), on= live || kb || pk || swaponly;   /* keyboard keys (#94) also without live icons */
  if(f->reload && !f->locating){   /* another font set was loaded first: put its cells back, then load the language's */
    f->reload=0;
    if(f->state>0 && f->gva && f->key>=0 && verify_at(f,f->gva,f->cur)){ int z[16]={0}; apply(f,0,FAM_NINTENDO,z,z,0); }
    free(f->sw); free(f->cur); free(f->gl); free(f->tab); free(f->more); f->sw=f->cur=NULL; f->gl=NULL; f->tab=NULL; f->more=NULL; f->ngl=f->ntab=0; f->nmore=0;
    f->state=0; f->gva=0; f->located_said=0; f->key=-1; }
  if(!on && f->key<0) return;
  if(f->seen!=7) return;
  if(!f->state){ if(!on || !font_load(f)) return; sizes_load(f); }
  if(f->state<0) return;
  if(!f->gva){ if(!f->locating && on && !f->located_said){ f->located_said=1; f->locating=1; plat_thread(locate_thread,f,256*1024); } return; }
  { extern volatile int g_pad_menu_now; extern void swr_pad_menu_map(const int map[16], int out[16]);   /* main.c: a menu's A and B (remap_in_menus=0) */
    if(g_pad_menu_now){ int mm[16]; swr_pad_menu_map(map,mm); memcpy(map,mm,sizeof mm); } }
  int kbk[16]; prompts_kb_now(kbk);
  int fam=prompts_family(g_opt_button_icons,backend_pad_family_live(),&g_last_family), swap=g_opt_menu_swap && g_menu_swap_now;
  if(pk && !live){ int last=FAM_NINTENDO; fam=prompts_family(g_icon_pack_choice,0,&last); }   /* the pack's own */
  else if(swaponly) fam=FAM_NINTENDO;   /* move the atlas's own glyphs (above) */
  if(kb) fam=FAM_KEY;
  unsigned uk= on? 1u+(unsigned)fam*2u+(unsigned)swap : 0u;
  if(fam==FAM_KEY) for(int i=0;i<16;i++) uk=uk*257u+(unsigned)kbk[i]+1u; else for(int i=0;i<16;i++) uk=uk*31u+(unsigned)map[i]+1u;
  int key=(int)(uk&0x7FFFFFFFu);
  if(key==f->key) return;
  /* the game still holds the atlas where it was (it can reload its fonts) */
  if(!verify_at(f,f->gva,f->cur)){ LOG("button icons: the font atlas moved: looking for it again\n"); f->gva=0; f->located_said=0; memcpy(f->cur,f->sw,f->swn); f->key=-1; return; }
  apply(f,on,fam,map,kbk,swap);
  { static int said; if(said<8){ said++; static const char* N[4]={"Nintendo","Xbox","PlayStation","keyboard keys"};
      LOG("button icons: %s%s%s\n",!on? "the game's own" : swaponly && !pk && !kb? "the atlas's own (menu_buttons=swap)" : N[fam],swap? ", A and B swapped (menu)" : "",
          fam==FAM_KEY? (g_opt_kb_map[0]? ", keyboard_map applied" : "") : g_opt_pad_map[0]? ", controller_map applied" : ""); } }
  f->key= on? key : -1; }
/* main.c frametimer_poll, once a frame: cheap until something changes */
void prompts_tick(void){ tick_font(&FS[0]); tick_font(&FS[1]); }
unsigned prompts_generation(void){ return A.gen; }
/* the icon for console button btn as a w x h straight RGBA picture, drawn like the font's cells (a disc for + and -),
   for the prompts the runtime draws itself ("Hold - to skip", gpu_gl.c and snxvk hdr.c). 0 = draw the game's own */
int prompts_icon_rgba(int btn, int w, int h, u8* out){
  const Font* f=&FS[0]; if(!A.on || f->state<=0 || btn<0 || btn>15) return 0;
  if(A.fam==FAM_KEY){ int vk=kb_key(btn,A.kb,A.swap); if(!vk) return 0;
    Img k=keycap(f,vk,w,h); for(int i=0;i<w*h*4;i++) out[i]=(u8)(clampf(k.p[i])*255.0f+0.5f); free(k.p); return 1; }
  int map[16]; memcpy(map,A.map,sizeof map); int fam=A.fam, pos=prompts_position(btn,map,A.swap);
  if(pos<0 || (pos==btn && (fam==FAM_NINTENDO || (pos>=4 && pos<6) || pos>=12))) return 0;
  int kind= btn<4? K_FACE : btn<6? K_STICK : btn<10? K_TAB : btn<12? K_PM_CIRCLE : K_DPAD;
  Img m=icon(f,fam,pos,kind,w,h); if(!m.p) return 0;
  for(int i=0;i<w*h*4;i++) out[i]=(u8)(clampf(m.p[i])*255.0f+0.5f);
  free(m.p); return 1; }
