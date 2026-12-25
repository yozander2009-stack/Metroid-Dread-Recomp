/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* fast_loading, area loads: the area's textures are read and unpacked ahead of the game, on several cores.

   The game loads an area on its main thread, one texture file after another: open, read, unpack the gzip
   (nn::util::DecompressGzip, F_81459A0), make the texture. An area has about 300 to 1100 of them.

   svc_fs.c tells us when the game opens an area's package (packs/maps/<area>/<area>.pkg). One thread then looks for texture
   names in that package and its subareas' packages, and a few others read and unpack those files (the ones the game gets,
   mods applied). A game patch (code_010.c, dread_v210_patches.json) asks fastload_gunzip() before the game unpacks: a
   texture that is ready is copied, one that is being unpacked is waited for, and anything else is left to the game's own
   code. A texture is recognised by its packed size, CRC-32 and unpacked size (the gzip's own trailer), not by its name.
   kernel.c calls fastload_end() at the end of the load, which frees everything.

   Small PCs: a third of the CPU's threads work on it (2 to 8, below normal priority on Windows; none at all with fewer than
   4), and what waits unpacked is at most a quarter of the free memory and never more than MEM_CAP; past that they wait
   until the game has taken some. zlib is loaded at run time, as in prompts.c; without it, or without the folder of files
   (romfs.bin, APK), the game loads as before. Off: the patch's pointer stays NULL. */
#include "rt.h"

#define NFILES 8192
#define NKEYS  16384              /* a power of two above NFILES */
#define NNAMES (NFILES*2)
#define MEM_CAP (640ull<<20)      /* the largest area (Artaria) needs 580 MB when all of it is ready before the game asks */
#define MEM_MIN (64ull<<20)       /* less than this: not worth it */
#define MAX_RAW (256u<<20)

typedef struct { u32 n, crc, raw; } Key;   /* packed size, CRC-32 and size of the contents */
enum { E_NEW, E_BUSY, E_READY, E_DONE };
typedef struct { char* path; Key k; u8* data; int st, left; } Ent;   /* left: the game stopped waiting for it and unpacks it itself */
typedef struct Load {
  PMutex m; PCond cv; int refs, dead, built;
  char area[64];
  Ent e[NFILES]; int n, next, names[NNAMES], key[NKEYS];
  Key used[NFILES]; int nused;      /* unpacked by the game before we came to them */
  u64 held, cap; int taken, waited; u64 raw;
} Load;
static PMutex g_m; static Load* g_load; static int g_ready;   /* g_m: g_load */
static volatile int g_area;       /* an area's package was opened since the last load ended */

extern int g_opt_fast_load;
int fastload_on(void){ static int env=-1; if(env<0){ const char* e=getenv("SWR_FAST_LOADING"); env= e&&e[0]? e[0]=='1' : -2; }
  return env==-2? g_opt_fast_load : env; }

/* ------------------------------------------------------------ zlib */
typedef struct { const u8* next_in; unsigned avail_in; unsigned long total_in; u8* next_out; unsigned avail_out; unsigned long total_out;
  const char* msg; void* state; void* zalloc; void* zfree; void* opaque; int data_type; unsigned long adler, reserved; } ZS;
static int (*z_init)(ZS*,int,const char*,int); static int (*z_inf)(ZS*,int); static int (*z_end)(ZS*);
static int zlib_load(void){ static int tried; if(!tried){ tried=1; void* z=plat_dl_open(
#ifdef _WIN32
      "zlib1.dll"
#else
      "libz.so.1"
#endif
      );
    if(z){ z_inf=(int(*)(ZS*,int))plat_dl_sym(z,"inflate"); z_end=(int(*)(ZS*))plat_dl_sym(z,"inflateEnd"); z_init=(int(*)(ZS*,int,const char*,int))plat_dl_sym(z,"inflateInit2_"); }
    if(!z_init || !z_inf || !z_end){ z_init=NULL; LOG("fast loading: zlib was not found, textures load as before\n"); } }
  return z_init!=NULL; }
static int unpack(const u8* s, size_t n, u8* d, u32 raw){
  ZS z; memset(&z,0,sizeof z); z.next_in=s; z.avail_in=(unsigned)n; z.next_out=d; z.avail_out=raw;
  if(z_init(&z,31,"1.2.11",(int)sizeof z)) return 0;
  int r=z_inf(&z,4); int ok= r==1 && z.total_out==raw; z_end(&z); return ok; }   /* 4 = Z_FINISH, 1 = Z_STREAM_END: size and CRC are right */

/* ------------------------------------------------------------ one load */
static u32 hash_name(const char* s){ u32 h=2166136261u; while(*s) h=(h^(u8)*s++)*16777619u; return h; }
static u32 hash_key(Key k){ return (k.crc^k.n*2654435761u^k.raw)%NKEYS; }
static int same(Key a, Key b){ return a.n==b.n && a.crc==b.crc && a.raw==b.raw; }
static void unref(Load* x){   /* called with x->m held; the last one frees */
  int r=--x->refs; pm_unlock(&x->m); if(r) return;
  for(int i=0;i<x->n;i++){ free(x->e[i].path); free(x->e[i].data); }
  free(x); }
/* takes the running load away (only `only`, if given) and lets its threads end */
static int drop(Load* only){
  pm_lock(&g_m); Load* x=g_load; if(only && x!=only) x=NULL; if(x) g_load=NULL; pm_unlock(&g_m); if(!x) return 0;
  pm_lock(&x->m); x->dead=1; pc_broadcast(&x->cv);
  LOG("fast loading: %s: %d of %d textures were ready ahead (%.0f MB, %d waited for)\n",x->area,x->taken,x->n,(double)x->raw/1048576.0,x->waited);
  unref(x); return 1; }

/* a texture name found in a package, "textures/" added when it isn't there (package names leave it out) */
static void add_name(Load* x, const char* s, int l){
  char q[256], p[320]; if(l<8 || l>240) return;
  for(int i=0;i<l;i++) q[i]= s[i]>='A' && s[i]<='Z'? s[i]+32 : s[i];
  q[l]=0; snprintf(p,sizeof p,"%s%s",strncmp(q,"textures/",9)? "textures/" : "",q);
  u32 h=hash_name(p)%NNAMES;   /* names[] is this thread's own; the paths it points to stay */
  while(x->names[h]){ if(!strcmp(x->e[x->names[h]-1].path,p)) return; h=(h+1)%NNAMES; }
  pm_lock(&x->m);
  if(x->n<NFILES && !x->dead){ char* d=strdup(p); if(d){ x->e[x->n].path=d; x->names[h]=++x->n; pc_signal(&x->cv); } }
  pm_unlock(&x->m); }
static int name_char(u8 c){ return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'||c=='/'||c=='-'||c=='.'; }
static int is_dead(Load* x){ pm_lock(&x->m); int d=x->dead; pm_unlock(&x->m); return d; }
static void scan_package(Load* x, const char* host){
  enum { STEP=4<<20, KEEP=256 }; FILE* f=fopen(host,"rb"); if(!f) return;
  u8* b=malloc(STEP+KEEP); size_t have=0, r;   /* KEEP bytes stay for a name cut by the end of a step */
  while(b && !is_dead(x) && (r=fread(b+have,1,STEP,f))>0){
    size_t end=have+r; u8* p=b+(have>5? have-5 : 0);
    while((size_t)(b+end-p)>=6 && (p=memchr(p,'.',(size_t)(b+end-p)-5))!=NULL){
      if(memcmp(p,".bctex",6)){ p++; continue; }
      u8* s=p; while(s>b && name_char(s[-1]) && p-s<240) s--;
      p+=6; add_name(x,(char*)s,(int)(p-s)); }
    have= end<KEEP? end : KEEP; memmove(b,b+end-have,have); }
  free(b); fclose(f); }
int romfs_list(const char* folder, int (*each)(void* ctx, const char* name, u64 off, u64 size), void* ctx);
const char* romfs_host(const char* path);
static int each_package(void* ctx, const char* name, u64 off, u64 size){ Load* x=ctx; (void)off; (void)size;
  size_t l=strlen(name); const char* h= l>4 && !strcmp(name+l-4,".pkg")? romfs_host(name+1) : NULL;
  if(h) scan_package(x,h);
  return is_dead(x); }
static void finder(void* arg){ Load* x=arg; plat_diag_role("fast loading"); plat_thread_low_priority();
  char p[200]; snprintf(p,sizeof p,"/packs/maps/%s/",x->area); romfs_list(p,each_package,x);
  pm_lock(&x->m); x->built=1; pc_broadcast(&x->cv);
  /* a load that never ends the usual way doesn't keep its memory */
  u64 t0=plat_ns(); while(!x->dead && plat_ns()-t0<60000000000ull) pc_wait(&x->cv,&x->m,1000000000);
  int late=!x->dead; pm_unlock(&x->m);
  if(late) drop(x);
  pm_lock(&x->m); unref(x); }
static void unpacker(void* arg){ Load* x=arg; u8* buf=NULL; size_t cap=0; plat_diag_role("fast loading"); plat_thread_low_priority();
  pm_lock(&x->m);
  for(;;){
    while(!x->dead && x->next>=x->n && !x->built) pc_wait(&x->cv,&x->m,100000000);
    if(x->dead || x->next>=x->n) break;
    int i=x->next++; Ent* e=&x->e[i]; pm_unlock(&x->m);
    const char* host=romfs_host(e->path); FILE* f= host? fopen(host,"rb") : NULL; size_t n=0;
    if(f){ fseek(f,0,SEEK_END); long l=ftell(f); fseek(f,0,SEEK_SET);
      if(l>26 && (u32)l<MAX_RAW){ if((size_t)l>cap){ free(buf); cap=(size_t)l*3/2; buf=malloc(cap); if(!buf) cap=0; } if(buf) n=fread(buf,1,(size_t)l,f); }
      fclose(f); }
    /* a .bctex: "MTXT", 4 bytes, then the gzip the game unpacks; its last 8 bytes: CRC-32 and size of the contents */
    Key k={0,0,0}; int ok= n>26 && !memcmp(buf,"MTXT",4) && buf[8]==0x1f && buf[9]==0x8b;
    if(ok){ k.n=(u32)n-8; memcpy(&k.crc,buf+n-8,4); memcpy(&k.raw,buf+n-4,4); if(!k.raw || k.raw>MAX_RAW) ok=0; }
    pm_lock(&x->m);
    if(ok) while(!x->dead && x->held && x->held+k.raw>x->cap) pc_wait(&x->cv,&x->m,100000000);   /* full: until the game takes some */
    if(ok){ for(int j=0;j<x->nused && ok;j++) if(same(x->used[j],k)) ok=0; }
    if(!ok || x->dead || k.raw>x->cap){ e->st=E_DONE; continue; }
    e->k=k; e->st=E_BUSY; u32 h=hash_key(k); while(x->key[h]) h=(h+1)%NKEYS; x->key[h]=i+1; x->held+=k.raw;
    pm_unlock(&x->m);
    u8* d=malloc(k.raw); if(d && !unpack(buf+8,n-8,d,k.raw)){ free(d); d=NULL; }
    pm_lock(&x->m); if(e->left){ free(d); d=NULL; }
    e->data=d; e->st= d? E_READY : E_DONE; if(!d) x->held-=k.raw;
    pc_broadcast(&x->cv); }
  pm_unlock(&x->m); free(buf); pm_lock(&x->m); unref(x); }

/* ------------------------------------------------------------ the game's side */
/* game patch (code_010.c), nn::util::DecompressGzip(packed size n, packed s, unpacked size cap, out d): 1 = d is filled */
static int fastload_gunzip(const u8* s, u64 n, u8* d, u64 cap){
  if(n<26 || n>MAX_RAW || s[0]!=0x1f || s[1]!=0x8b || !fastload_on()) return 0;
  Key k; k.n=(u32)n; memcpy(&k.crc,s+n-8,4); memcpy(&k.raw,s+n-4,4); if(!k.raw || k.raw>cap) return 0;
  pm_lock(&g_m); Load* x=g_load; if(x){ pm_lock(&x->m); x->refs++; } pm_unlock(&g_m); if(!x) return 0;
  int r=0; Ent* e=NULL;
  for(u32 h=hash_key(k); x->key[h]; h=(h+1)%NKEYS){ Ent* q=&x->e[x->key[h]-1]; if(same(q->k,k) && q->st!=E_DONE){ e=q; break; } }
  if(e && e->st==E_BUSY){ x->waited++; u64 t0=plat_ns(); while(e->st==E_BUSY && plat_ns()-t0<1000000000ull) pc_wait(&x->cv,&x->m,20000000);   /* every finished texture wakes it: by the clock */
    if(e->st==E_BUSY) e->left=1; }
  if(e && e->st==E_READY){ u8* p=e->data; e->data=NULL; e->st=E_DONE; x->held-=k.raw; x->taken++; x->raw+=k.raw; pc_broadcast(&x->cv); pm_unlock(&x->m);
    memcpy(d,p,k.raw); free(p); pm_lock(&x->m); r=1; }
  else if(!e && x->nused<NFILES) x->used[x->nused++]=k;
  unref(x); return r; }

void fastload_init(void){ pm_init(&g_m); g_ready=1; }
/* svc_fs.c, the game reads the start of a package: an area's own one starts the read-ahead */
void fastload_package(const char* host){
  if(!g_ready || !fastload_on()) return;
  size_t l=strlen(host); if(l<5 || strcmp(host+l-4,".pkg")) return;
  char p[1200]; if(l>=sizeof p) return; for(size_t i=0;i<=l;i++) p[i]= host[i]=='\\'? '/' : host[i];
  char* name=strrchr(p,'/'); if(!name) return; *name++=0; p[l-4]=0;             /* .../packs/maps/<area> , <area> */
  char* dir=strrchr(p,'/'); if(!dir || strcmp(dir+1,name) || strlen(name)>=64) return;
  *dir=0; size_t dl=strlen(p); if(dl<10 || strcmp(p+dl-10,"packs/maps")) return;
  g_area=1;
  pm_lock(&g_m); int same_load= g_load && !strcmp(g_load->area,name); pm_unlock(&g_m); if(same_load) return;
  static int (*volatile* s_cb)(const u8*,u64,u8*,u64); static int tried; extern void* g_code_mod;
  if(!tried && g_code_mod){ tried=1; s_cb=(int(*volatile*)(const u8*,u64,u8*,u64))plat_dl_sym(g_code_mod,"swr_gunzip_cb");
    if(!s_cb) LOG("fast loading: this game code was made before the texture read-ahead: it comes with its next rebuild (PLAY on the Play screen)\n"); }
  drop(NULL); int cpus=plat_ncpu(); u64 cap=plat_mem_free()/4; if(cap>MEM_CAP) cap=MEM_CAP;
  if(!s_cb || cpus<4 || cap<MEM_MIN || !zlib_load()) return;
  Load* x=calloc(1,sizeof *x); if(!x) return;
  pm_init(&x->m); pc_init(&x->cv); x->cap=cap; snprintf(x->area,sizeof x->area,"%s",name);
  int n=cpus/3; if(n<2) n=2; if(n>8) n=8;
  x->refs=2; if(plat_thread(finder,x,256*1024)){ free(x); return; }   /* ours and the finder's */
  for(int i=0;i<n;i++){ pm_lock(&x->m); x->refs++; pm_unlock(&x->m); if(plat_thread(unpacker,x,256*1024)){ pm_lock(&x->m); x->refs--; pm_unlock(&x->m); } }
  *s_cb=fastload_gunzip;
  pm_lock(&g_m); g_load=x; pm_unlock(&g_m); }
/* kernel.c, the fixed wait at the end of an area load: 1 = an area was being loaded with fast_loading on, also where the
   textures weren't read ahead (few cores, little memory, no zlib) */
int fastload_end(void){ int a=g_area; g_area=0; if(g_ready) drop(NULL); return a; }
