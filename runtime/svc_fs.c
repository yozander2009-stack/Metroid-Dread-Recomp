/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* fs: RomFS (built on the fly from an extracted romfs/ folder, or a romfs.bin), plus save data
   and SD card mapped to normal folders. */
#include "rt.h"
#include <ctype.h>
#include <errno.h>
#include "randovania_patch.h"
#include "lang_packs.h"

#define FS_NOTFOUND RC(2,1)
#define FS_EXISTS   RC(2,2)

/* ============================================================ RomFS virtual */
typedef struct { char* path; u64 off, size; int logged, failed; } RFile;
static char g_romdir[1100]; static size_t g_romdir_len;
extern char g_exedir[];
/* a file's name for the log: without the RomFS folder; files from elsewhere (mods, suit colours) without the game's folder */
static const char* rom_rel(const char* p){ size_t e=strlen(g_exedir);
  if(!strncmp(p,g_romdir,g_romdir_len)) return p+g_romdir_len;
  if(e && !strncmp(p,g_exedir,e)) return p+e;
  const char *a=strrchr(p,'/'), *b=strrchr(p,'\\'); if(!a || (b && b>a)) a=b; return a? a+1 : p; }
static const char* g_cfg_host;   /* the config.ini the game reads (mods applied); rfiles' path is the same pointer (aidebug_cfg) */
static RFile* rfiles; static int nrfiles, caprfiles;
static u8* rmeta; static u64 rmeta_size;        /* header + tables sit at the start of the image */
static u64 rdata_off, rtotal;
static FILE* rraw;                               /* plain romfs.bin */
#define NOPEN 48
typedef struct {const char*path;FILE*f;u64 last;PMutex io;u32 refs;int reload;} ROpen;
static ROpen openf[NOPEN];static u64 openclk;static PCond open_available;
volatile u64 g_fs_read_ns,g_fs_lock_ns,g_fs_open_ns,g_fs_read_calls,g_fs_read_bytes;


/* romfs.bin in chunks (Android, stored uncompressed in the apk) */
static struct { int fd; u64 base, len; } rch[64]; static int nrch;
char g_romfs_dir_override[1024];

int romfs_add_chunk(int fd, u64 base, u64 len){ if(nrch>=64) return -1; rch[nrch].fd=fd; rch[nrch].base=base; rch[nrch].len=len; nrch++; return 0; }
#if !defined(_WIN32)
#include <unistd.h>

static int chunk_read(u64 off, u8* d, u64 size){
  for(int i=0;i<nrch && size;i++){ if(off>=rch[i].len){ off-=rch[i].len; continue; }
    u64 n=rch[i].len-off; if(n>size) n=size; u64 got=0;
    while(got<n){ ssize_t r=pread(rch[i].fd,d+got,n-got,(off_t)(rch[i].base+off+got)); if(r<=0) return -1; got+=(u64)r; }
    d+=n; size-=n; off=0; }
  if(size) memset(d,0,size); return 0; }
#else
static int chunk_read(u64 off, u8* d, u64 size){ (void)off; memset(d,0,size); return -1; }
#endif
static PMutex g_romlock;

typedef struct DNode { char* name; int parent; int first_child, next_sib, first_file; u32 off; } DNode;
typedef struct FNode { char* name; int parent, next_sib; u32 off; u64 size; char* host; u64 img; } FNode;   /* img: its place in the image */
static DNode* dn; static int ndn, capdn; static FNode* fn; static int nfn, capfn;

static int add_dir(const char* name, int parent){ if(ndn==capdn){ capdn=capdn?capdn*2:256; dn=realloc(dn,sizeof(DNode)*capdn); }
  DNode* d=&dn[ndn]; d->name=strdup(name); d->parent=parent; d->first_child=-1; d->next_sib=-1; d->first_file=-1; return ndn++; }

static int add_file(const char* name, int parent, u64 size, const char* host){ if(nfn==capfn){ capfn=capfn?capfn*2:1024; fn=realloc(fn,sizeof(FNode)*capfn); }
  FNode* f=&fn[nfn]; f->name=strdup(name); f->parent=parent; f->next_sib=-1; f->size=size; f->host=strdup(host); return nfn++; }

static int cmpname(const void* a, const void* b){ return strcmp(*(char* const*)a,*(char* const*)b); }

static void scan(const char* host, int di){
  PDir d; if(plat_dir_open(&d,host)) return;
  char** names=NULL; int* isdir=NULL; u64* sizes=NULL; int n=0, cap=0;
  while(plat_dir_next(&d)){ if(n==cap){ cap=cap?cap*2:64; names=realloc(names,sizeof(char*)*cap); isdir=realloc(isdir,sizeof(int)*cap); sizes=realloc(sizes,8*cap); }
    names[n]=strdup(d.name); isdir[n]=d.is_dir; sizes[n]=d.size; n++; }
  plat_dir_close(&d);
  /* dirs first, then alphabetical, so the layout is stable */
  for(int pass=0;pass<2;pass++){
    int lastd=-1, lastf=-1;
    char** idx=malloc(sizeof(char*)*(n?n:1)); int m=0;
    for(int i=0;i<n;i++) if(isdir[i]==(pass==0)) idx[m++]=names[i];
    qsort(idx,m,sizeof(char*),cmpname);
    for(int k=0;k<m;k++){ int i=0; while(names[i]!=idx[k]) i++;
      char p[2048]; snprintf(p,sizeof p,"%s/%s",host,names[i]);
      if(pass==0){ int c=add_dir(names[i],di); if(lastd<0) dn[di].first_child=c; else dn[lastd].next_sib=c; lastd=c; scan(p,c); }
      else { int f=add_file(names[i],di,sizes[i],p); if(lastf<0) dn[di].first_file=f; else fn[lastf].next_sib=f; lastf=f; } }
    free(idx);
  }
  for(int i=0;i<n;i++) free(names[i]); free(names); free(isdir); free(sizes);
}

static u32 rhash(u32 parent, const char* s){ u32 h=parent^123456789u; for(;*s;s++){ h=(h>>5)|(h<<27); h^=(u8)*s; } return h; }

static u32 hcount(u32 n){ if(n<3) return 3; if(n<19) return n|1; u32 c=n; while(!(c%2)||!(c%3)||!(c%5)||!(c%7)||!(c%11)||!(c%13)||!(c%17)) c++; return c; }

static int rf_cmp(const void* a, const void* b){ const RFile* x=a,*y=b; return x->off<y->off? -1 : x->off>y->off; }

/* LayeredFS-style mods: <data>/mods/<name>/romfs/... replaces or adds RomFS files (texture packs,
   model/text/sound replacements). Load order: <data>/mods/load_order.txt, one mod folder per line,
   first line = lowest priority, lines starting with '#' or '-' are disabled. Without that file every
   mod folder is applied in alphabetical order. */
static int ci_eq(const char* a, const char* b){ for(;*a && tolower((u8)*a)==tolower((u8)*b);a++,b++){} return !*a && !*b; }
/* the exact name first, then the same name in another case: mods made on Windows (#134) may write Textures/ for textures/,
   which Windows' file system matches and Linux' does not */
static int find_child_dir(int di, const char* name){
  for(int c=dn[di].first_child;c>=0;c=dn[c].next_sib) if(!strcmp(dn[c].name,name)) return c;
  for(int c=dn[di].first_child;c>=0;c=dn[c].next_sib) if(ci_eq(dn[c].name,name)) return c;
  return -1; }
static int find_file_in(int di, const char* name){
  for(int f=dn[di].first_file;f>=0;f=fn[f].next_sib) if(!strcmp(fn[f].name,name)) return f;
  for(int f=dn[di].first_file;f>=0;f=fn[f].next_sib) if(ci_eq(fn[f].name,name)) return f;
  return -1; }
/* a mod's romfs folder, romfs/ or RomFS/ etc. (the Switch layout's name; Windows matches any case, Linux didn't: #134) */
static int mod_romfs(const char* root, const char* name, char* p, size_t n){
  if(snprintf(p,n,"%s/%s/romfs",root,name)>=(int)n) return 0;
  if(plat_is_dir(p)) return 1;
  char m[1400]; if(snprintf(m,sizeof m,"%s/%s",root,name)>=(int)sizeof m) return 0;
  PDir d; if(plat_dir_open(&d,m)) return 0;
  int ok=0; while(!ok && plat_dir_next(&d)) if(d.is_dir && ci_eq(d.name,"romfs")) ok= snprintf(p,n,"%s/%s",m,d.name)<(int)n;
  plat_dir_close(&d); return ok; }
static int g_mod_replaced, g_mod_added;
char g_mods_on[600];   /* the applied mods' names, "; " between them: main.c names them in a crash message (#147) */
/* #145: the game's language loader (fn_710119cb44 in dread-decomp) reads a system/localization/*.txt after its 8-byte
   header as entries of a name (bytes up to a 0, at most 512 read) and a text (2-byte units up to a 0, at most 4096
   read). A name with no 0 among its first 512 bytes gets no block from the 512-byte string heap, and the game then
   copies the name through a null block and crashes (strcpy in StringPool_Insert). A text editor that saves the file's
   zero bytes as spaces makes such a file. What is wrong with a mod's file (NULL = the game can read it), *at = where */
static const char* btxt_damage(const char* path, u64* at){
  FILE* f=fopen(path,"rb"); if(!f) return NULL;
  u8* b=NULL; long n=-1;
  if(!fseek(f,0,SEEK_END) && (n=ftell(f))>=0 && !fseek(f,0,SEEK_SET) && (b=malloc((size_t)n+1)) && fread(b,1,(size_t)n,f)!=(size_t)n) n=-1;
  fclose(f);
  const char* why=NULL; u64 p=8, N= n>0? (u64)n : 0; *at=0;
  if(!b || n<0){ free(b); return NULL; }   /* can't read it here: left to the game's own read */
  if(N<8) why="it is shorter than the 8-byte header";
  else while(p<N){ u64 k=p;
    while(k<N && k-p<512 && b[k]) k++;
    if(k>=N){ why="it ends inside a text's name"; break; }
    if(k-p>=512){ why="a text's name has no end within 512 bytes"; break; }
    u64 v=k+1, u=0;
    while(v+1<N && u<4096 && (b[v] | b[v+1])){ v+=2; u++; }
    if(v+1>=N){ why="it ends inside a text"; p=k+1; break; }
    if(u>=4096){ why="a text has no end within 4096 characters"; p=k+1; break; }
    p=v+2; }
  if(why) *at=p;
  free(b); return why; }
/* fopen and FindFirstFile stop at 259 characters: a longer path would be listed and then read as zeros */
static int path_too_long(const char* p, int dir){
#ifdef _WIN32
  int n=0; for(const char* s=p;*s;s++) n+= ((u8)*s&0xC0)!=0x80? ((u8)*s>=0xF0? 2 : 1) : 0;   /* UTF-16 units */
  if(n<(dir? 257 : 260)) return 0;
  static int said; if(said++<8) WARN("mods: this path is too long for Windows, so the game keeps its own %s. Give the mod a shorter folder name: %s\n",dir? "files" : "file",p);
  return 1;
#else
  (void)p; (void)dir; return 0;
#endif
}
static void overlay_scan(const char* host, int di){
  PDir d; if(path_too_long(host,1) || plat_dir_open(&d,host)) return;
  while(plat_dir_next(&d)){
    if(!strcmp(d.name,".") || !strcmp(d.name,"..")) continue;
    char p[2048]; snprintf(p,sizeof p,"%s/%s",host,d.name);
    if(d.is_dir){ char nm[512]; snprintf(nm,sizeof nm,"%s",d.name);
      int c=find_child_dir(di,nm); if(c<0){ c=add_dir(nm,di); dn[c].next_sib=dn[di].first_child; dn[di].first_child=c; }
      overlay_scan(p,c); }
    else if(path_too_long(p,0)) continue;
    else { int f=find_file_in(di,d.name);
      if(f>=0){ size_t nl=strlen(d.name); u32 gw=0,gh=0,mw=0,mh=0; extern int vp9_webm_size(const char*,u32*,u32*); extern void vp9_substitute(const char*,const char*);
        const char* bad=NULL; u64 at=0; int pd=dn[di].parent;
        if(nl>4 && !strcmp(d.name+nl-4,".txt") && di>0 && !strcmp(dn[di].name,"localization") && pd>0 && !dn[pd].parent
           && !strcmp(dn[pd].name,"system") && (bad=btxt_damage(p,&at))){
          /* #145: a damaged text file crashes the game at start: it keeps its own (English etc.) text instead */
          WARN("mods: %s can't be read by the game (%s, at byte %llu; a text editor that saves its zero bytes as spaces "
               "does this): the game's own file is used. Download the mod again.\n",p,bad,(unsigned long long)at); }
        else if(nl>5 && !strcmp(d.name+nl-5,".webm") && vp9_webm_size(fn[f].host,&gw,&gh) && vp9_webm_size(p,&mw,&mh) && (gw!=mw || gh!=mh)){
          /* a video of another size: the game's decoder only takes its own size, so the game keeps its file and the
             runtime shows the mod's in its place (#31) */
          vp9_substitute(fn[f].host,p); g_mod_replaced++;
          LOG("mods: %s is %ux%u, the game's is %ux%u: shown scaled to %ux%u\n",d.name,mw,mh,gw,gh,gw,gh); }
        else { free(fn[f].host); fn[f].host=strdup(p); fn[f].size=d.size; g_mod_replaced++; } }
      else { f=add_file(d.name,di,d.size,p); fn[f].next_sib=dn[di].first_file; dn[di].first_file=f; g_mod_added++; } } }
  plat_dir_close(&d); }
static char g_rando_running[256];   /* the seed this start applied ("" = none) */
/* The importer retains the complete supported IPS as proof of the requested
   compatibility mode. Recheck it at launch because mods can be edited manually. */
static void randovania_mod(const char* root, const char* name){
  static int active;
  char path[1600];
  if(snprintf(path,sizeof path,"%s/%s/%s",root,name,SWR_RANDOVANIA_MARKER)>=(int)sizeof path)
    fatal("The Randovania mod path is too long.");
  errno=0; FILE* f=fopen(path,"rb");
  if(!f){ if(errno!=ENOENT) fatal("Cannot read mod metadata: %s",path); return; }
  unsigned char bytes[SWR_RANDOVANIA_IPS_SIZE+1];
  size_t size=fread(bytes,1,sizeof bytes,f); int failed=ferror(f); fclose(f);
  if(failed || !swr_randovania_validate_ips(bytes,size))
    fatal("Randovania mod '%s' has an unsupported or incomplete executable patch. Import the seed again.",name);
  if(active) fatal("Enable only one Randovania seed at a time in Mods & Texture Packs.");
  extern void loader_enable_randovania(void); extern int loader_randovania_replacements(const char*);
  loader_enable_randovania(); active=1; snprintf(g_rando_running,sizeof g_rando_running,"%s",name);
  /* Exlaunch's two RomFS features. replacements.json (Randovania's Export Game output): the listed files are read
     loose instead of from their .pkg (loader.c). RDVHASH (separate save slots) is not needed: every seed already
     keeps its saves in save/randovania/<seed>. */
  if(snprintf(path,sizeof path,"%s/%s/romfs/%s",root,name,SWR_RANDOVANIA_REPLACEMENTS)>=(int)sizeof path)
    fatal("The Randovania mod path is too long.");
  loader_randovania_replacements(path);
  if(snprintf(path,sizeof path,"%s/%s/romfs/RDVHASH",root,name)<(int)sizeof path){
    FILE* h=fopen(path,"rb"); if(h){ fclose(h); LOG("mods: %s has separate save slots (RDVHASH): its saves are in save/randovania/%s\n",name,name); } }
  LOG("mods: %s selected for Randovania compatibility\n",name);
}

/* Seed choice for the Play screen's Mods page and the in-game menu: a mod folder with randovania.ips is a seed and
   load_order.txt switches at most one on. The game applies it when it starts, so a change made while playing takes a
   restart (rando_restart in svc_launcher.c starts the game again). */
static char g_rando_names[32][256]; static int g_rando_n;
static int rando_seed_at(const char* root, const char* name){
  char p[1600]; if(snprintf(p,sizeof p,"%s/%s/%s",root,name,SWR_RANDOVANIA_MARKER)>=(int)sizeof p) return 0;
  FILE* f=fopen(p,"rb"); if(!f) return 0; fclose(f); return 1; }
static int rando_cmp(const void* a, const void* b){ return strcmp((const char*)a,(const char*)b); }
static int rando_find(const char* name){ for(int i=0;i<g_rando_n;i++) if(!strcmp(g_rando_names[i],name)) return i; return -1; }
static void rando_root(char* root, size_t n){ extern char g_datadir[]; snprintf(root,n,"%smods",g_datadir); }
int rando_scan(void){
  char root[1200]; rando_root(root,sizeof root); g_rando_n=0;
  PDir d; if(plat_dir_open(&d,root)) return 0;
  while(plat_dir_next(&d)) if(d.is_dir && strcmp(d.name,".") && strcmp(d.name,"..") && g_rando_n<32 && strlen(d.name)<256 && rando_seed_at(root,d.name))
    snprintf(g_rando_names[g_rando_n++],256,"%s",d.name);
  plat_dir_close(&d); qsort(g_rando_names,g_rando_n,256,rando_cmp); return g_rando_n; }
const char* rando_name(int i){ return i>=0 && i<g_rando_n? g_rando_names[i] : ""; }
const char* rando_running(void){ return g_rando_running; }
static void rando_trim(char* s){ size_t n=strlen(s); while(n && (s[n-1]=='\n'||s[n-1]=='\r'||s[n-1]==' '||s[n-1]=='\t')) s[--n]=0; }
/* the seed load_order.txt switches on ("" = none); without load_order.txt every mod folder is on */
const char* rando_chosen(void){
  static char r[256]; char root[1200], lo[1300], line[600]; rando_root(root,sizeof root); snprintf(lo,sizeof lo,"%s/load_order.txt",root); r[0]=0;
  FILE* f=fopen(lo,"r"); if(!f){ if(g_rando_n) snprintf(r,sizeof r,"%s",g_rando_names[0]); return r; }
  while(fgets(line,sizeof line,f)){ char* s=line; while(*s==' '||*s=='\t') s++; rando_trim(s);
    if(*s && *s!='#' && *s!='-' && rando_find(s)>=0){ snprintf(r,sizeof r,"%s",s); break; } }
  fclose(f); return r; }
static void rando_put(char** b, size_t* n, size_t* cap, const char* s){
  size_t l=strlen(s); if(*n+l+3>*cap){ *cap=(*n+l+3)*2; *b=realloc(*b,*cap); } memcpy(*b+*n,s,l); *n+=l;
#ifdef _WIN32
  (*b)[(*n)++]='\r';
#endif
  (*b)[(*n)++]='\n'; (*b)[*n]=0; }
/* switches the named seed on ("" = none) and every other seed off; other mods' lines stay as they are */
int rando_choose(const char* want){
  char root[1200], lo[1300], tmp[1320], line[600], buf[600]; rando_root(root,sizeof root); rando_scan();
  snprintf(lo,sizeof lo,"%s/load_order.txt",root); snprintf(tmp,sizeof tmp,"%s.tmp",lo);
  char* out=NULL; size_t n=0, cap=0; int seen[32]={0};
  FILE* f=fopen(lo,"r");
  if(f){ while(fgets(line,sizeof line,f)){ char* s=line; while(*s==' '||*s=='\t') s++; rando_trim(s);
      const char* name= *s=='-'? s+1 : s; int i= *s && *s!='#'? rando_find(name) : -1;
      if(i>=0){ seen[i]=1; snprintf(buf,sizeof buf,"%s%s",strcmp(name,want)? "-" : "",name); rando_put(&out,&n,&cap,buf); }
      else rando_put(&out,&n,&cap,s); }
    fclose(f); }
  else if(errno!=ENOENT){ WARN("mods: %s can't be read right now: the seed choice was not changed\n",lo); return -1; }
  else {   /* no list yet: every folder was on; list them, seeds as chosen */
    rando_put(&out,&n,&cap,"# Mod load order: first line = lowest priority. '-' disables a mod.");
    PDir d; char (*names)[256]=NULL; int k=0;
    if(!plat_dir_open(&d,root)){ while(plat_dir_next(&d)) if(d.is_dir && strcmp(d.name,".") && strcmp(d.name,"..") && strlen(d.name)<256){ names=realloc(names,(size_t)(k+1)*256); snprintf(names[k++],256,"%s",d.name); }
      plat_dir_close(&d); }
    if(k) qsort(names,k,256,rando_cmp);
    for(int j=0;j<k;j++){ int i=rando_find(names[j]); if(i>=0){ seen[i]=1; snprintf(buf,sizeof buf,"%s%s",strcmp(names[j],want)? "-" : "",names[j]); rando_put(&out,&n,&cap,buf); } else rando_put(&out,&n,&cap,names[j]); }
    free(names); }
  for(int i=0;i<g_rando_n;i++) if(!seen[i]){ snprintf(buf,sizeof buf,"%s%s",strcmp(g_rando_names[i],want)? "-" : "",g_rando_names[i]); rando_put(&out,&n,&cap,buf); }
  FILE* w=fopen(tmp,"wb"); int ok= w!=NULL;
  if(w){ ok= fwrite(out? out : "",1,n,w)==n; ok= fclose(w)==0 && ok; }
  free(out);
  extern int file_replace(const char*, const char*);   /* main.c */
  if(ok) ok= file_replace(tmp,lo);
  if(!ok){ remove(tmp); WARN("mods: could not write %s\n",lo); return -1; }
  LOG("mods: Randovania seed for the next start: %s\n",*want? want : "none");
  return 0; }

static void romfs_apply_mod(const char* root, const char* name){
  char p[1400];
  if(!mod_romfs(root,name,p,sizeof p)){   /* #147: say so; a folder of ExeFS patches (.ips, .pchtxt) has no romfs folder */
    char m[1400]; if(snprintf(m,sizeof m,"%s/%s",root,name)<(int)sizeof m && plat_is_dir(m))
      LOG("mods: %s has no romfs folder: nothing from it is used (ExeFS code patches such as .ips or .pchtxt don't apply to the recompiled game)\n",name);
    return; }
  { char a[1500], m[1500];   /* a seed imported as a plain mod by an older version (randovania_patch.h) */
    if(snprintf(a,sizeof a,"%s/" SWR_RANDOVANIA_ACTORS,p)<(int)sizeof a && plat_is_dir(a)
       && snprintf(m,sizeof m,"%s/%s/%s",root,name,SWR_RANDOVANIA_MARKER)<(int)sizeof m){
      FILE* f=fopen(m,"rb");
      if(f) fclose(f);
      else if(swr_randovania_write_marker(m)) LOG("mods: %s holds a Randovania seed: switched to seed mode\n",name); } }
  randovania_mod(root,name);
  int r0=g_mod_replaced, a0=g_mod_added; overlay_scan(p,0);
  LOG("mods: %s (%d files replaced, %d added)\n",name,g_mod_replaced-r0,g_mod_added-a0);
  { char e[1400]; if(snprintf(e,sizeof e,"%s/%s/exefs",root,name)<(int)sizeof e && plat_is_dir(e))
      LOG("mods: %s also has an exefs folder: not used (its code patches don't apply to the recompiled game)\n",name); }
  size_t L=strlen(g_mods_on); if(L+strlen(name)+3<sizeof g_mods_on) snprintf(g_mods_on+L,sizeof g_mods_on-L,"%s%s",L? "; " : "",name); }
/* Button-icon packs (Controls > Button icons): mod folders with these names are applied by [Input] button_icons, not
   by load_order.txt, and last, so they win. auto asks the backend which controller is connected (backend_pad_family:
   1 Xbox and everything else, Steam Deck included; 2 DualShock 4; 3 DualSense; 4 Switch controllers; 0 none) */
static const char* const ICON_PACK[]={"Switch to XBOX Layout","Switch to PS4 Layout","Switch to PS5 Layout"};
/* which pack a mod folder is (0 Xbox, 1 PS4, 2 PS5, -1 none): its letters and digits, lower case, start with the pack's
   name's. A download added by hand keeps its archive's name, such as switch_to_ps4_layout_v1 (#134: the Linux Play
   screen's GET only opens the download page), and is the same pack (dread_ui/fe.cpp icon_pack_family: same rule) */
static int icon_pack_family(const char* name){
  static const char* const KEY[]={"switchtoxboxlayout","switchtops4layout","switchtops5layout"};
  char k[64]; size_t j=0; for(const char* s=name;*s && j<sizeof k-1;s++) if(isalnum((u8)*s)) k[j++]=(char)tolower((u8)*s); k[j]=0;
  for(int i=0;i<3;i++) if(!strncmp(k,KEY[i],strlen(KEY[i]))) return i;
  return -1; }
static int icon_pack(const char* name){ return icon_pack_family(name)>=0; }
/* the folder of pack fam: its own name, else the first one (alphabetical) of that pack by another name */
static int icon_pack_dir(const char* root, int fam, char* out, size_t n){
  char p[1400]; if(mod_romfs(root,ICON_PACK[fam],p,sizeof p)){ snprintf(out,n,"%s",ICON_PACK[fam]); return 1; }
  PDir d; if(plat_dir_open(&d,root)) return 0;
  char best[256]=""; while(plat_dir_next(&d))
    if(d.is_dir && strlen(d.name)<sizeof best && icon_pack_family(d.name)==fam && (!best[0] || strcmp(d.name,best)<0) && mod_romfs(root,d.name,p,sizeof p))
      snprintf(best,sizeof best,"%s",d.name);
  plat_dir_close(&d);
  if(!best[0]) return 0;
  snprintf(out,n,"%s",best); return 1; }
/* A fan translation (lang_packs.h: Portuguese, GitHub issue #15; Arabic, #154) replaces the English text, pictures with
   text and the font atlas (accented or other letters), so it applies only with its own language (the game is given
   English, svc_core.c game_lang), and after the icon packs, whose atlas would drop its letters otherwise */
static int lang_pack(const char* name){ return lang_pack_named(name)!=NULL; }
/* the file node of a RomFS path, -1 = none */
static int romfs_node(const char* path){
  int di=0; char part[256];
  for(;;){ const char* e=strchr(path,'/'); size_t l= e? (size_t)(e-path) : strlen(path); if(!l || l>=sizeof part) return -1;
    memcpy(part,path,l); part[l]=0;
    if(!e) return find_file_in(di,part);
    if((di=find_child_dir(di,part))<0) return -1;
    path=e+1; } }
/* prompts.c: the host file the game gets for a RomFS path (mods applied), NULL = none */
const char* romfs_host(const char* path){ int i= nfn? romfs_node(path) : -1; return i<0? NULL : fn[i].host; }
static void lang_pack_apply(const char* root){
  extern int g_opt_lang; const LangPack* k=lang_pack_of(g_opt_lang); if(!k) return;
  char p[1400];
  if(!mod_romfs(root,k->folder,p,sizeof p)){ LOG("language: %.*s, but the translation is not installed: English text\n",(int)strcspn(k->name," ,"),k->name); return; }
  /* #41: the translation's font atlas replaces an icon pack's; the pack's button glyphs are copied into it */
  extern char g_icon_pack_dir[64], g_icon_pack_merged[1200]; char icons[2048]="";
  int at=romfs_node("textures/system/fonts/textures/occ_atlas.bctex");
  if(at>=0 && g_icon_pack_dir[0] && strstr(fn[at].host,g_icon_pack_dir)) snprintf(icons,sizeof icons,"%s",fn[at].host);
  /* the font the icon pack was made for: a translation with a font of its own may have its button glyphs elsewhere */
  extern const char* const prompts_font_size[5]; int fo[5], tb=romfs_node("system/fonts/symbols/occ_glyphtable.buct");
  char* font[5]={0}; const char* own[5]={0}; char table[2048]="";
  for(int z=0;z<5;z++){ char q[64]; snprintf(q,sizeof q,"system/fonts/occ_%s.bfont",prompts_font_size[z]); fo[z]=romfs_node(q); if(fo[z]>=0) font[z]=strdup(fn[fo[z]].host); }
  if(tb>=0) snprintf(table,sizeof table,"%s",fn[tb].host);
  LOG("language: %s\n",k->name); romfs_apply_mod(root,k->folder);
  for(int z=0;z<5;z++) if(fo[z]>=0) own[z]=fn[fo[z]].host;
  if(icons[0] && strcmp(fn[at].host,icons) && own[0] && tb>=0){
    extern u64 prompts_merge_atlas(const char*, const char*, const char* const[5], const char*, const char* const[5], const char*, const char*);
    /* the cache folder, else next to the EXE (not the working folder); "fonts" in the path: prompts_note_file */
    char out[1300]; path_in(out,sizeof out,SP_CACHE,g_exedir,"merged_fonts"); plat_mkdir(out);
    path_in(out,sizeof out,SP_CACHE,g_exedir,"merged_fonts/occ_atlas.bctex");
    u64 n=prompts_merge_atlas(fn[at].host,icons,own,fn[tb].host,(const char* const*)font,table,out);
    if(n){ free(fn[at].host); fn[at].host=strdup(out); fn[at].size=n; snprintf(g_icon_pack_merged,sizeof g_icon_pack_merged,"%s",out); } }
  for(int z=0;z<5;z++) free(font[z]); }
static void icon_pack_apply(const char* root){
  extern int g_opt_live_icons; if(g_opt_live_icons){ LOG("button icons: drawn by the runtime (live_button_icons=1): no icon pack\n"); return; }
  { extern char g_opt_pad_map[]; extern void prompts_parse_map(const char*, int[16]); int m[16], id=1;   /* #129: changed game buttons are
      drawn live (prompts.c) from the game's own atlas: a pack's atlas would give them the pack's letters */
    prompts_parse_map(g_opt_pad_map,m); for(int i=0;i<16;i++) if(m[i]!=i) id=0;
    if(!id){ LOG("button icons: drawn by the runtime (controller_map changes the buttons): no icon pack\n"); return; } }
  extern char g_opt_button_icons[]; extern int backend_pad_family(void);
  const char* want=g_opt_button_icons; int fam=-1;
  if(!strcmp(want,"auto")){ fam=backend_pad_family(); want= fam==1? "xbox" : fam==2? "ps4" : fam==3? "ps5" : "switch"; }
  int order[3]={-1,-1,-1};   /* the pack for the choice, then a PlayStation stand-in */
  if(!strcmp(want,"xbox")) order[0]=0;
  else if(!strcmp(want,"ps4")){ order[0]=1; order[1]=2; }
  else if(!strcmp(want,"ps5")){ order[0]=2; order[1]=1; }
  for(int i=0;i<3 && order[i]>=0;i++){ char dir[256];
    if(icon_pack_dir(root,order[i],dir,sizeof dir)){ LOG("button icons: %s%s -> %s\n",g_opt_button_icons,fam>=0? (fam==1? " (Xbox / other controller)" : fam==2? " (DualShock 4)" : fam==3? " (DualSense)" : fam==4? " (Switch controller)" : " (no controller)") : "",dir);
      romfs_apply_mod(root,dir);
      /* prompts.c draws this family itself where the game's font atlas is not the pack's (#97 Chinese, #41 a translation's) */
      extern char g_icon_pack_choice[8], g_icon_pack_dir[64];
      snprintf(g_icon_pack_choice,8,"%s",want); snprintf(g_icon_pack_dir,64,"%s",dir); return; } }
  LOG("button icons: %s%s -> the game's own%s\n",g_opt_button_icons,fam==0? " (no controller)" : fam==4? " (Switch controller)" : "",strcmp(want,"switch")? " (that icon pack is not installed)" : ""); }
static void romfs_apply_mods(void){
  extern char g_datadir[]; char root[1200]; snprintf(root,sizeof root,"%smods",g_datadir);
  if(!plat_is_dir(root)) return;
  char lo[1300]; snprintf(lo,sizeof lo,"%s/load_order.txt",root);
  FILE* f=fopen(lo,"r");
  if(f){ char line[600];
    while(fgets(line,sizeof line,f)){ char* s=line; while(*s==' '||*s=='\t') s++; size_t n=strlen(s); while(n && (s[n-1]=='\n'||s[n-1]=='\r'||s[n-1]==' ')) s[--n]=0;
      if(!*s || *s=='#' || *s=='-' || icon_pack(s) || lang_pack(s)) continue; romfs_apply_mod(root,s); }
    fclose(f); icon_pack_apply(root); lang_pack_apply(root); return; }
  PDir d; if(plat_dir_open(&d,root)) return;
  char** names=NULL; int n=0, cap=0;
  while(plat_dir_next(&d)) if(d.is_dir && strcmp(d.name,".") && strcmp(d.name,"..")){ if(n==cap){ cap=cap?cap*2:16; names=realloc(names,sizeof(char*)*cap); } names[n++]=strdup(d.name); }
  plat_dir_close(&d);
  qsort(names,n,sizeof(char*),cmpname);
  for(int i=0;i<n;i++){ if(!icon_pack(names[i]) && !lang_pack(names[i])) romfs_apply_mod(root,names[i]); free(names[i]); }
  free(names); icon_pack_apply(root); lang_pack_apply(root); }

/* #86: a RomFS file that can't be read reaches the game as zeros (romfs_read). The first one it parses at boot,
   system/files.toc (u32 count, then 12-byte entries), then crashes it: count 0 makes F_808A688 index entry -1. When
   that file can't be opened, can't be read or starts with zeros, say so and why instead of crashing, with how many
   other files are affected (one damaged file, or the whole folder: permissions, a broken copy). Dread's RomFS only */
static void romfs_check(void){
  int t=-1;
  for(int i=0;i<nfn;i++){ int p=fn[i].parent;
    if(p>0 && !dn[p].parent && !strcmp(dn[p].name,"system") && !strcmp(fn[i].name,"files.toc")){ t=i; break; } }
  if(t<0) return;
  char why[256]=""; u32 count=0; errno=0;
  FILE* f=fopen(fn[t].host,"rb");
  if(!f) snprintf(why,sizeof why,"can't be opened (%s)",strerror(errno));
  else { size_t got=fread(&count,1,4,f);
    if(got!=4) snprintf(why,sizeof why,"can't be read (%s)",ferror(f)? strerror(errno) : "it is too short");
    else if(!count) snprintf(why,sizeof why,"is damaged (it starts with zeros)");
    fclose(f); }
  if(!getenv("SWR_TEST_ROMFS_CHECK") && !why[0]) return;   /* test: the count below on a good RomFS */
  int closed=0, zero=0, files=0;
  for(int i=0;i<nfn;i++){ if(!fn[i].size) continue; files++;
    FILE* g=fopen(fn[i].host,"rb"); if(!g){ closed++; continue; }
    u8 h[16]; size_t n=fread(h,1,sizeof h,g); fclose(g);
    int z=1; for(size_t k=0;k<n;k++) if(h[k]){ z=0; break; }
    if(!n || z) zero++; }
  LOG("romfs: check of system/files.toc: %s; of %d files %d can't be opened, %d can't be read or start with zeros\n",
      why[0]? why : "fine",files,closed,zero);
  if(!why[0]) return;
  char shown[1024]; snprintf(shown,sizeof shown,"%s",fn[t].host? fn[t].host : "");
#if defined(_WIN32)
  for(char* s=shown;*s;s++) if(*s=='/') *s='\\';   /* one kind of slash in the message */
#endif
  fatal("The game's data can't be used: the RomFS file system/files.toc %s.\n\n"
        "%d of the %d RomFS files can't be opened, %d can't be read or start with zeros.\n\n"
        "File: %.900s\n\n"
        "Copy the RomFS of your own copy of the game into the game's romfs folder again, then on the Play screen use "
        "Advanced > Check game files and rebuild. If the folder came from another drive or PC, check that your "
        "user account may read it (on Windows: the folder's Properties > Security).",
        why,closed,files,zero,shown);
}

/* suitcolor.c: a RomFS file's host file (NULL = none; *is_mod: a mod's), and pointing it at another file */
const char* romfs_host_of(const char* path, int* is_mod){
  int f=romfs_node(path); if(f<0 || !fn[f].host) return NULL;
  extern char g_datadir[]; char mods[1200]; snprintf(mods,sizeof mods,"%smods",g_datadir);
  *is_mod= !strncmp(fn[f].host,mods,strlen(mods));
  return fn[f].host; }
void romfs_redirect(const char* path, const char* host, u64 size){
  int f=romfs_node(path); if(f<0) return;
  free(fn[f].host); fn[f].host=strdup(host); fn[f].size=size; }
static void read_ahead(void* arg);
static void romfs_build(const char* dir){
  add_dir("",0); dn[0].parent=0; snprintf(g_romdir,sizeof g_romdir,"%s",dir); g_romdir_len=strlen(g_romdir);
  scan(dir,0);
  romfs_apply_mods();
  { extern void suit_apply(void); suit_apply(); }   /* [Graphics] suit_*: recoloured suit textures, after the mods */
  /* table offsets */
  u32 doff=0; for(int i=0;i<ndn;i++){ dn[i].off=doff; doff+=0x18+((strlen(dn[i].name)+3)&~3u); }
  u32 foff=0; for(int i=0;i<nfn;i++){ fn[i].off=foff; foff+=0x20+((strlen(fn[i].name)+3)&~3u); }
  u32 dhc=hcount(ndn), fhc=hcount(nfn);
  u64 hdr=0x50, dht=hdr, dmt=dht+dhc*4, fht=dmt+doff, fmt=fht+fhc*4, end=fmt+foff;
  rdata_off=(end+0x1FF)&~0x1FFull;
  rmeta_size=rdata_off; rmeta=calloc(1,rmeta_size);
  u64 H[10]={0x50,dht,dhc*4ull,dmt,doff,fht,fhc*4ull,fmt,foff,rdata_off}; memcpy(rmeta,H,0x50);
  u32* dh=(u32*)(rmeta+dht); for(u32 i=0;i<dhc;i++) dh[i]=0xFFFFFFFFu;
  u32* fh=(u32*)(rmeta+fht); for(u32 i=0;i<fhc;i++) fh[i]=0xFFFFFFFFu;
  u64 data=0;
  rfiles=calloc(nfn?nfn:1,sizeof(RFile));
  for(int i=0;i<nfn;i++){ fn[i].size=fn[i].size; data=(data+0xF)&~0xFull;
    /* an empty file has the same offset as the next one: listing it would make romfs_read find it
       instead and read the real file back as padding (zeros). it is never read anyway */
    fn[i].img=rdata_off+data;
    if(fn[i].size){ rfiles[nrfiles].path=fn[i].host; rfiles[nrfiles].off=rdata_off+data; rfiles[nrfiles].size=fn[i].size; nrfiles++; }
    u8* e=rmeta+fmt+fn[i].off; u32 w[2]={dn[fn[i].parent].off, fn[i].next_sib>=0? fn[fn[i].next_sib].off : 0xFFFFFFFFu};
    memcpy(e,w,8); memcpy(e+8,&data,8); memcpy(e+16,&fn[i].size,8);
    u32 h=rhash(dn[fn[i].parent].off,fn[i].name)%fhc; u32 nl=(u32)strlen(fn[i].name);
    memcpy(e+0x18,&fh[h],4); fh[h]=fn[i].off; memcpy(e+0x1C,&nl,4); memcpy(e+0x20,fn[i].name,nl);
    data+=fn[i].size; }
  for(int i=0;i<ndn;i++){ u8* e=rmeta+dmt+dn[i].off;
    u32 w[4]={dn[dn[i].parent].off, dn[i].next_sib>=0? dn[dn[i].next_sib].off : 0xFFFFFFFFu, dn[i].first_child>=0? dn[dn[i].first_child].off : 0xFFFFFFFFu,
      dn[i].first_file>=0? fn[dn[i].first_file].off : 0xFFFFFFFFu};
    memcpy(e,w,16); u32 h=rhash(i? dn[dn[i].parent].off : 0,dn[i].name)%dhc; u32 nl=(u32)strlen(dn[i].name);
    memcpy(e+16,&dh[h],4); dh[h]=dn[i].off; memcpy(e+20,&nl,4); memcpy(e+24,dn[i].name,nl); }
  rtotal=rdata_off+data;
  qsort(rfiles,nrfiles,sizeof(RFile),rf_cmp);
  LOG("RomFS: %d folders, %d files, %.1f MB\n",ndn,nfn,(double)rtotal/1048576.0);
  { int c=romfs_node("config.ini"); g_cfg_host= c>=0? fn[c].host : NULL; }
  romfs_check();
  { const char* e=getenv("SWR_NO_READ_AHEAD"); if(!(e && *e=='1')) plat_thread(read_ahead,NULL,256*1024); }
}

/* The small files the game's main thread reads in the middle of play - the videos of the hologram screens, ability
   demos, visor, Game Over and loading screens (up to 3 MB each) and the menus' scripts, about 80 MB in all - are read
   once in the background after the game has started, so they are in the operating system's file cache when a video
   starts or a menu opens. MEASURED: a file that wasn't there yet held the main thread for 12 ms in the frame that
   starts the video. Nothing is kept here and the game reads its files as before. SWR_NO_READ_AHEAD=1 (tests) = off */
static void read_ahead(void* arg){ (void)arg; plat_diag_role("read-ahead"); plat_thread_low_priority();
  u64 last=0; int quiet=0;   /* not while the game loads: two seconds with less than 4 MB each half second */
  while(quiet<4){ plat_sleep_ns(500000000); u64 n=__atomic_load_n(&g_fs_read_bytes,__ATOMIC_RELAXED); quiet= n && n-last<(4u<<20)? quiet+1 : 0; last=n; }
  enum { STEP=256<<10 }; u8* b=malloc(STEP); if(!b) return;
  u64 t0=plat_ns(), bytes=0; int files=0;
  for(int i=0;i<nrfiles;i++){ const char* p=rfiles[i].path; size_t l=strlen(p);
    if(!strstr(p,"/gui/scripts/") && !(rfiles[i].size<=(3u<<20) && l>5 && !strcmp(p+l-5,".webm") && strstr(p,"/system/video/"))) continue;
    FILE* f=fopen(p,"rb"); if(!f) continue;
    size_t n; while((n=fread(b,1,STEP,f))>0){ bytes+=n; plat_sleep_ns(1000000); }
    fclose(f); files++; }
  free(b);
  LOG("RomFS: %d small videos and menu files read ahead (%.1f MB, %.1f s)\n",files,(double)bytes/1048576.0,(double)(plat_ns()-t0)/1e9); }

void romfs_init(void){
  pm_init(&g_romlock); { extern void fastload_init(void); fastload_init(); }
  pc_init(&open_available);for(int i=0;i<NOPEN;i++)pm_init(&openf[i].io);
  char p[1200];
  if(nrch){ rtotal=0; for(int i=0;i<nrch;i++) rtotal+=rch[i].len; LOG("RomFS: inside the APK, %d parts (%.1f MB)\n",nrch,(double)rtotal/1048576.0); return; }
  {const char*test_rom=getenv("SWR_TEST_ROMFS");if(test_rom&&*test_rom&&strlen(test_rom)<sizeof g_romfs_dir_override)strcpy(g_romfs_dir_override,test_rom);}
  if(g_romfs_dir_override[0] && plat_is_dir(g_romfs_dir_override)){ LOG("RomFS: %s\n",g_romfs_dir_override); romfs_build(g_romfs_dir_override); return; }
  snprintf(p,sizeof p,"%sromfs.bin",g_datadir); rraw=fopen(p,"rb");
  if(rraw){ rtotal=plat_file_size(p); LOG("RomFS: image %s (%.1f MB)\n",p,(double)rtotal/1048576.0); return; }
  snprintf(p,sizeof p,"%sromfs",g_datadir);
  if(plat_is_dir(p)){ romfs_build(p); return; }
  LOG("RomFS: none (folder %s)\n",p);
  char q[1200]; snprintf(q,sizeof q,"%sexefs/main.nro",g_datadir);
  if(!plat_file_size(q)){
    char m[1600]; snprintf(m,sizeof m,"The game's romfs is missing (the data: models, textures, sound).\n\n"
      "Extract the RomFS of your own copy of the game (with the update applied) and copy the folder to:\n%s\n\nThe game will close when it tries to read its data.",p);
#if defined(_WIN32)
    extern void win_fatal_box(const char*); win_fatal_box(m);
#elif !defined(__ANDROID__)
    plat_message(m,1,1);
#endif
    LOG("%s\n",m); }
}

u64 romfs_size(void){ return rtotal; }
/* the RomFS's files in folder (as "/system/shd/") by their game path, place in the image and size, mods applied: the
   native Vulkan renderer's shader pass (snxvk_glue.c romfs_files). -1 without a file table (romfs.bin, APK), 1 when
   each said stop, else 0 */
int romfs_list(const char* folder, int (*each)(void* ctx, const char* name, u64 off, u64 size), void* ctx){
  if(!nfn) return -1;
  size_t fl=strlen(folder);
  for(int i=0;i<nfn;i++){ if(!fn[i].size) continue;
    char nm[1024]; size_t at=sizeof nm-1; nm[at]=0;   /* built from the end: file, then each parent folder */
    int ok=1; const char* parts[64]; int np=0; parts[np++]=fn[i].name;
    for(int d=fn[i].parent; d>0 && ok; d=dn[d].parent){ if(np==64) ok=0; else parts[np++]=dn[d].name; }
    for(int k=0;k<np && ok;k++){ size_t l=strlen(parts[k]); if(l+1>at) { ok=0; break; } at-=l; memcpy(nm+at,parts[k],l); nm[--at]='/'; }
    if(!ok || strncmp(nm+at,folder,fl)) continue;
    if(each(ctx,nm+at,fn[i].img,fn[i].size)) return 1; }
  return 0; }

/* cache of open host files */
/* Reserve the cache entry under its short metadata lock, then perform
   open/read operations under that file's lock. Independent asset reads no
   longer queue behind an unrelated filesystem operation. */
static ROpen* rf_acquire(const char*path){
  u64 start=plat_ns();pm_lock(&g_romlock);int selected=-1;
  for(;;){int lru=-1;for(int i=0;i<NOPEN;i++){
    if(openf[i].path==path){selected=i;break;}
    if(!openf[i].refs&&(lru<0||openf[i].last<openf[lru].last))lru=i;
  }
  if(selected>=0)break;
  if(lru>=0){selected=lru;openf[selected].path=path;openf[selected].reload=1;break;}
  pc_wait(&open_available,&g_romlock,1000000);
  }
  ROpen*r=&openf[selected];r->refs++;r->last=++openclk;pm_unlock(&g_romlock);pm_lock(&r->io);
  __atomic_add_fetch(&g_fs_lock_ns,plat_ns()-start,__ATOMIC_RELAXED);
  if(r->reload){u64 begin=plat_ns();if(r->f)fclose(r->f);r->f=fopen(path,"rb");r->reload=0;
    __atomic_add_fetch(&g_fs_open_ns,plat_ns()-begin,__ATOMIC_RELAXED);}
  return r;
}
static void rf_release(ROpen*r){pm_unlock(&r->io);pm_lock(&g_romlock);r->refs--;pc_signal(&open_available);pm_unlock(&g_romlock);}

/* Built-in cheats (cheats.c): the HUD's missile and power-bomb counters print U+00AA (used in none of the game's texts nor
   the Portuguese fan translation) while infinite missiles / power bombs is on, and every glyph table maps it to its own
   infinity glyph (U+221E) as the game reads the table (system/fonts/symbols/*_glyphtable.buct: "MUCT", count at +8,
   entries {u16 code point, u16 0xFFFF, u32 glyph} from +24) */
static void glyph_inf(const char* path, u64 foff, u8* d, u64 n){
  size_t L=strlen(path); if(L<16 || strcmp(path+L-16,"_glyphtable.buct")) return;
  FILE* f=fopen(path,"rb"); if(!f) return; u8* t=malloc(65536); size_t got= t? fread(t,1,65536,f) : 0; fclose(f);
  u32 cnt=0, inf=0; u64 field=0; int have=0;
  if(got>=24 && !memcmp(t,"MUCT",4)){ memcpy(&cnt,t+8,4);
    if(24+(u64)cnt*8<=got) for(u32 i=0;i<cnt;i++){ u16 cp; memcpy(&cp,t+24+(u64)i*8,2);
      if(cp==0x221E){ memcpy(&inf,t+24+(u64)i*8+4,4); have|=1; } else if(cp==0xAA){ field=24+(u64)i*8+4; have|=2; } } }
  free(t);
  if(have==3) for(int k=0;k<4;k++){ u64 at=field+k; if(at>=foff && at<foff+n) d[at-foff]=((u8*)&inf)[k]; } }

/* The game's own debug display (GameBanana mod 337709 does the same with an edited config.ini): RomFS config.ini
   [AIManager] holds CAIManager::CTunableAIManager's bShowBossLifebar, bShowEnemyLife, bShowEnemyDamage and
   bShowPlayerDamage, all "= false". [Graphics] show_boss_health / show_enemy_health / show_damage_dealt /
   show_damage_taken (g_opt_aidebug bits 1 2 4 8) turn them on as the game reads the file: "key = false" becomes
   "key = true" and the comment line above it gains one space, so the file keeps its size. A config.ini from a mod is
   patched the same way; keys it lacks stay off */
int g_opt_aidebug;
static void aidebug_cfg(const RFile* rf, u64 foff, u8* d, u64 n){
  static const char* const K[4]={"bShowBossLifebar","bShowEnemyLife","bShowEnemyDamage","bShowPlayerDamage"};
  static char* buf; static u64 bsz; static int bwant=-1;   /* the patched file, made once per choice */
  int want=g_opt_aidebug&15; if(!want || rf->path!=g_cfg_host || rf->size>(8u<<20)) return;
  pm_lock(&g_romlock);
  if(bwant!=want){ free(buf); buf=NULL; bwant=want; bsz=rf->size;
    char* t=malloc(bsz+1); FILE* f= t? fopen(rf->path,"rb") : NULL; size_t got= f? fread(t,1,bsz,f) : 0; if(f) fclose(f);
    int done=0, already=0;
    if(t && got==bsz){ t[bsz]=0;
      char* sec=strstr(t,"\n[AIManager]"); char* end= sec? strstr(sec+1,"\n[") : NULL; if(!end) end=t+bsz;
      for(int k=0;k<4 && sec;k++) if(want>>k&1){ size_t kl=strlen(K[k]);
        for(char* p=sec; (p=strstr(p+1,K[k]))!=NULL && p<end; ){
          if(p[-1]!='\n') continue;
          char* v=p+kl; if(!strncmp(v," = true",7)){ already|=1<<k; break; }
          if(strncmp(v," = false",8)) continue;
          char* cs=p-1; while(cs>t && cs[-1]!='\n') cs--;   /* the line above: a comment pays the byte false -> true frees */
          if(cs==p-1 || *cs!=';') break;
          memmove(cs+2,cs+1,(size_t)(v+3-(cs+1))); cs[1]=' '; memcpy(v+4,"true",4);
          done|=1<<k; break; } } }
    if(done) buf=t; else free(t);
    LOG("debug display: config.ini [AIManager]%s%s%s%s turned on%s%s\n",done&1? " bShowBossLifebar":"",done&2? " bShowEnemyLife":"",
        done&4? " bShowEnemyDamage":"",done&8? " bShowPlayerDamage":"",(want&~done&~already)? " (some keys were not found: this config.ini comes from a mod?)":"",
        already? " (some were on already)":""); }
  if(buf) for(u64 i=0;i<n;i++){ u64 at=foff+i; if(at<bsz) d[i]=(u8)buf[at]; }
  pm_unlock(&g_romlock); }

int romfs_read(u64 off, void* dst, u64 size){
  u8* d=dst;u64 begin=plat_ns(),requested=size;const char*last_path=NULL;
  if(nrch) return chunk_read(off,d,size);
  if(rraw){ pm_lock(&g_romlock); int r=plat_pread(rraw,d,size,off); pm_unlock(&g_romlock); return r<0? -1 : 0; }
  if(off<rmeta_size){ u64 n=rmeta_size-off; if(n>size) n=size; memcpy(d,rmeta+off,n); d+=n; off+=n; size-=n; }
  while(size){
    int lo=0, hi=nrfiles-1, k=-1;
    while(lo<=hi){ int m=(lo+hi)/2; if(rfiles[m].off<=off){ k=m; lo=m+1; } else hi=m-1; }
    if(k<0){ memset(d,0,size); break; }
    RFile* f=&rfiles[k];
    if(off>=f->off+f->size){ /* inter-file padding */
      u64 nx= k+1<nrfiles? rfiles[k+1].off : rtotal; u64 n=nx>off? nx-off : size; if(n>size) n=size; if(!n) n=size; memset(d,0,n); d+=n; off+=n; size-=n; continue; }
    u64 n=f->off+f->size-off; if(n>size) n=size;
    { extern void vp9_note_file(const char* path); vp9_note_file(f->path); }   /* VP9 video: which .webm is the game reading */
    if(!__atomic_exchange_n(&f->logged,1,__ATOMIC_RELAXED)){ LOGV("romfs: %s (%.1f KB)\n",rom_rel(f->path),(double)f->size/1024.0); }
    if(off==f->off){ extern void fastload_package(const char*); fastload_package(f->path); }   /* fast loading (fastload.c): an area's package */
    last_path=f->path;ROpen*file=rf_acquire(f->path);
    if(!file->f || plat_pread(file->f,d,n,off-f->off)<(int)n){memset(d,0,n);
      if(!__atomic_exchange_n(&f->failed,1,__ATOMIC_RELAXED))   /* the game gets zeros: say which file (#86) */
        LOG("romfs: %s can't be %s: the game got zeros in its place\n",rom_rel(f->path),file->f? "read" : "opened");}
    rf_release(file);
    glyph_inf(f->path,off-f->off,d,n);   /* the infinity sign for the infinite-ammo HUD */
    aidebug_cfg(f,off-f->off,d,n);   /* the game's debug health and damage display */
    { extern void prompts_note_file(const char*); prompts_note_file(f->path); }   /* live button icons (prompts.c) */
    d+=n; off+=n; size-=n;
  }
  u64 elapsed=plat_ns()-begin;__atomic_add_fetch(&g_fs_read_ns,elapsed,__ATOMIC_RELAXED);
  __atomic_add_fetch(&g_fs_read_calls,1,__ATOMIC_RELAXED);__atomic_add_fetch(&g_fs_read_bytes,requested,__ATOMIC_RELAXED);
  if(elapsed>10000000ull){KThread*thread=kthread_cur();LOG("io: romfs read %.2f ms, %llu bytes, thread %llu, %s\n",elapsed/1e6,(unsigned long long)requested,(unsigned long long)(thread?thread->id:0),last_path?rom_rel(last_path):"metadata");}
  return 0;
}

/* ============================================================ IStorage (RomFS) */
static int romstorage(SvcObj* o, IpcCtx* c){
  switch(c->cmd){
    case 0: { u64 off=in64(c,0), sz=in64(c,8), a, bs; buf_out(c,0,&a,&bs); if(sz>bs) sz=bs;
      if(off>rtotal) return RC(2,6001); if(off+sz>rtotal) sz=rtotal-off;
      romfs_read(off,GP(a),sz); return 0; }
    case 4: out64(c,rtotal); return 0;
    case 1: case 2: case 3: return RC(2,6300);
    case 5: { u8 z[0x40]; memset(z,0,sizeof z); outbytes(c,z,0x40); return 0; }
  }
  return stub_ok(o,c); }

/* ============================================================ PC folders as IFileSystem */
struct SaveGuard;   /* save_guard.inc: save folders only, else NULL */
typedef struct { char root[1024]; struct SaveGuard* sg; } FsData;
typedef struct { FILE* f; char path[1100]; u32 mode; struct SaveGuard* sg; } FileData;
typedef struct { PDir d; int ok; u32 filter; char path[1100]; int done; } DirData;

static void read_path(IpcCtx* c, int idx, char* out, u32 max){
  u64 a,s; if(!buf_xs(c,idx,&a,&s) || !a){ buf_in(c,idx,&a,&s); }
  u32 n=0; if(a){ const char* p=(const char*)GP(a); while(n<max-1 && n<0x300 && p[n]){ out[n]=p[n]; n++; } } out[n]=0; }

static void host_path(FsData* fs, const char* p, char* out, size_t max){
  while(*p=='/') p++;
  snprintf(out,max,"%s/%s",fs->root,p);
  size_t l=strlen(out); while(l>0 && (out[l-1]=='/')) out[--l]=0;
  for(char* q=out;*q;q++) if(*q=='\\') *q='/';
}

static void mkdirs(const char* path){ char t[1100]; strncpy(t,path,1099); t[1099]=0; for(char* p=t+1;*p;p++){ if(*p=='/'){ *p=0; plat_mkdir(t); *p='/'; } } plat_mkdir(t); }

/* Horizon rejects paths that climb out of the mount. So do we: otherwise a game bug like
   DeleteDirectoryRecursively("/../..") would delete files outside the save folder */
static int path_escapes(const char* p){
  for(const char* q=p;*q;){ while(*q=='/'||*q=='\\') q++; const char* e=q; while(*e && *e!='/' && *e!='\\') e++;
    if((e-q==2 && q[0]=='.' && q[1]=='.') || memchr(q,':',(size_t)(e-q))) return 1;
    q=e; }
  return 0; }

static void copy_tree(const char* src, const char* dst){
  PDir d; if(plat_dir_open(&d,src)) return; mkdirs(dst);
  while(plat_dir_next(&d)){ char s[1600], t[1600]; snprintf(s,sizeof s,"%s/%s",src,d.name); snprintf(t,sizeof t,"%s/%s",dst,d.name);
    if(d.is_dir){ copy_tree(s,t); continue; }
    FILE* fi=fopen(s,"rb"); if(!fi) continue; FILE* fo=fopen(t,"wb"); if(!fo){ fclose(fi); continue; }
    static char buf[1<<16]; size_t n; while((n=fread(buf,1,sizeof buf,fi))>0) fwrite(buf,1,n,fo);
    fclose(fi); fclose(fo); }
  plat_dir_close(&d); }

#include "save_guard.inc"

/* a file command's result: e = 0 or errno */
static int file_done(FileData* f, int e, const char* what){ if(!e) return 0; sg_hold(f->sg); clearerr(f->f); return fs_fail(what,f->path,e); }

static int file_disp(SvcObj* o, IpcCtx* c){
  FileData* f=o->data;
  if(!f->f && c->cmd<=4) return FS_HOST;
  switch(c->cmd){
    case 0: { u64 off=in64(c,8), sz=in64(c,16), a, bs; buf_out(c,0,&a,&bs); if(sz>bs) sz=bs;
      fseek(f->f,(long)off,SEEK_SET); u64 n=fread(GP(a),1,sz,f->f); out64(c,n); return 0; }
    case 1: { u64 off=in64(c,8), sz=in64(c,16), a, bs; buf_in(c,0,&a,&bs); if(sz>bs) sz=bs;
      int r=sg_begin(f->sg,f->path); if(r) return r;
      errno=0; int e=0; if(fseek(f->f,(long)off,SEEK_SET) || fwrite(GP(a),1,sz,f->f)!=sz || ((f->sg || (in32(c,0)&1)) && fflush(f->f))) e=errno? errno : EIO;
      sg_end(f->sg); return file_done(f,e,"written"); }
    case 2: { errno=0; int e=0; if((f->mode&2) && fflush(f->f)) e=errno? errno : EIO; return file_done(f,e,"written"); }
    case 3: { u64 n=in64(c,0); int r=sg_begin(f->sg,f->path); if(r) return r;
      errno=0; r=fs_resize(f->f,n); sg_end(f->sg); return file_done(f,r,"resized"); }
    case 4: { fflush(f->f); fseek(f->f,0,SEEK_END); out64(c,(u64)ftell(f->f)); return 0; }
    case 5: { u8 z[0x40]; memset(z,0,sizeof z); outbytes(c,z,0x40); return 0; }
  }
  return stub_ok(o,c); }

static void file_destroy(SvcObj* o){ FileData* f=o->data; if(f->f) fclose(f->f); }

static int dir_disp(SvcObj* o, IpcCtx* c){
  DirData* d=o->data;
  switch(c->cmd){
    case 0: { u64 a,s; buf_out(c,0,&a,&s); u64 n=0, max=s/0x310;
      while(n<max && d->ok && !d->done){
        if(!plat_dir_next(&d->d)){ d->done=1; break; }
        if(d->d.is_dir && !(d->filter&1)) continue; if(!d->d.is_dir && !(d->filter&2)) continue;
        u8* e=GP(a+n*0x310); memset(e,0,0x310); strncpy((char*)e,d->d.name,0x300); e[0x304]=d->d.is_dir? 0 : 1; u64 sz=d->d.is_dir? 0 : d->d.size; memcpy(e+0x308,&sz,8); n++; }
      out64(c,n); return 0; }
    case 1: { PDir t; u64 n=0; if(!plat_dir_open(&t,d->path)){ while(plat_dir_next(&t)){ if(t.is_dir? (d->filter&1) : (d->filter&2)) n++; } plat_dir_close(&t); } out64(c,n); return 0; }
  }
  return stub_ok(o,c); }

static void dir_destroy(SvcObj* o){ DirData* d=o->data; if(d->ok) plat_dir_close(&d->d); }

static int fs_disp(SvcObj* o, IpcCtx* c){
  FsData* fs=o->data; char p[0x301], hp[1100], p2[0x301], hp2[1100];
  if(c->cmd<=15 && c->cmd!=10){ read_path(c,0,p,sizeof p); if(path_escapes(p)) return FS_NOTFOUND; }
  if(c->cmd==5 || c->cmd==6){ read_path(c,1,p2,sizeof p2); if(path_escapes(p2)) return FS_NOTFOUND; }
  if(c->cmd<10 || c->cmd==13){ int look= c->cmd==2 || c->cmd==7 || c->cmd==9 || (c->cmd==8 && !(in32(c,0)&2)), r=sg_ready(fs->sg,!look); if(r) return r; }
  switch(c->cmd){
    case 0: { read_path(c,0,p,sizeof p); host_path(fs,p,hp,sizeof hp); u64 sz=in64(c,8);
      errno=0; FILE* t=fopen(hp,"rb"); if(t){ fclose(t); return FS_EXISTS; }
      if(errno!=ENOENT){ int e=errno; if(plat_is_dir(hp)) return FS_EXISTS; sg_hold(fs->sg); return fs_fail("created",hp,e); }   /* it is there but can't be read: "wb" would empty it */
      { int r=sg_begin(fs->sg,hp); if(r) return r; }
      errno=0; t=fopen(hp,"wb"); if(!t){ int e=errno; sg_end(fs->sg); if(e==ENOENT) return FS_NOTFOUND; sg_hold(fs->sg); return fs_fail("created",hp,e); }
      { int e=sz? fs_resize(t,sz) : 0; errno=0; if(fclose(t) && !e) e=errno? errno : EIO;
        sg_end(fs->sg); if(e){ remove(hp); sg_hold(fs->sg); return fs_fail("created",hp,e); } }   /* not half a file */
      return 0; }
    case 1: { read_path(c,0,p,sizeof p); host_path(fs,p,hp,sizeof hp); int r=sg_touch(fs->sg,hp); if(r) return r; return remove(hp)? FS_NOTFOUND : 0; }
    case 2: read_path(c,0,p,sizeof p); host_path(fs,p,hp,sizeof hp); if(plat_is_dir(hp)) return FS_EXISTS; return plat_mkdir(hp)? FS_NOTFOUND : 0;
    case 3: case 4: case 13: { read_path(c,0,p,sizeof p); host_path(fs,p,hp,sizeof hp);
      /* simple recursive delete */
      int r=sg_touch_tree(fs->sg,hp,NULL); if(r) return r; rm_rf(hp,c->cmd==13); return 0; }
    case 5: case 6: { read_path(c,0,p,sizeof p); read_path(c,1,p2,sizeof p2); host_path(fs,p,hp,sizeof hp); host_path(fs,p2,hp2,sizeof hp2);
      int r=sg_touch_tree(fs->sg,hp,hp2); if(r) return r; return rename(hp,hp2)? FS_NOTFOUND : 0; }
    case 7: { read_path(c,0,p,sizeof p); host_path(fs,p,hp,sizeof hp);
      if(plat_is_dir(hp) || !strcmp(p,"/") || !p[0]){ out32(c,0); return 0; }
      FILE* t=fopen(hp,"rb"); if(!t) return FS_NOTFOUND; fclose(t); out32(c,1); return 0; }
    case 8: { read_path(c,0,p,sizeof p); host_path(fs,p,hp,sizeof hp); u32 mode=in32(c,0);
      errno=0; FILE* t=fopen(hp,(mode&2)? "rb+" : "rb"); if(!t){ int e=errno; if(e==ENOENT || plat_is_dir(hp)) return FS_NOTFOUND; if(mode&2) sg_hold(fs->sg); return fs_fail("opened",hp,e); }
      { /* diagnostic, opt-in: SWR_TRACE_FS=path logs plat_ns and each file opened through IFileSystem */
        static int checked; static FILE* tr; if(!checked){ const char* e=getenv("SWR_TRACE_FS"); checked=1; if(e && e[0]){ tr=fopen(e,"w"); if(tr) fprintf(tr,"ns,mode,path\n"); } }
        if(tr){ fprintf(tr,"%llu,%u,%s\n",(unsigned long long)plat_ns(),mode,p); fflush(tr); } }
      SvcObj* f=svcobj_new("IFile",file_disp,sizeof(FileData)); FileData* fd=f->data; fd->f=t; fd->mode=mode; fd->sg=fs->sg; strcpy(fd->path,hp); f->destroy=file_destroy;
      out_obj(c,f); return 0; }
    case 9: { read_path(c,0,p,sizeof p); host_path(fs,p,hp,sizeof hp);
      if(!plat_is_dir(hp)) return FS_NOTFOUND;
      SvcObj* d=svcobj_new("IDirectory",dir_disp,sizeof(DirData)); DirData* dd=d->data; dd->filter=in32(c,0); if(!dd->filter) dd->filter=3; strcpy(dd->path,hp);
      dd->ok=!plat_dir_open(&dd->d,hp); d->destroy=dir_destroy; out_obj(c,d); return 0; }
    case 10: return sg_commit(fs->sg);
    case 11: out64(c,4ull<<30); return 0;
    case 12: out64(c,8ull<<30); return 0;
    case 14: { u8 z[0x20]; memset(z,0,sizeof z); outbytes(c,z,0x20); return 0; }
    case 15: return 0;
    case 16: out64(c,0); return 0;
  }
  return stub_ok(o,c); }

SvcObj* hostfs_new(const char* root){
  SvcObj* o=svcobj_new("IFileSystem",fs_disp,sizeof(FsData)); FsData* d=o->data; strncpy(d->root,root,1023);
  size_t l=strlen(d->root); while(l && (d->root[l-1]=='/'||d->root[l-1]=='\\')) d->root[--l]=0;
  mkdirs(d->root); return o; }

#if defined(_WIN32)
void rm_rf(const char* p, int keep){ PDir d; if(!plat_dir_open(&d,p)){ while(plat_dir_next(&d)){ char q[1600]; snprintf(q,sizeof q,"%s/%s",p,d.name); if(d.is_dir) rm_rf(q,0); else remove(q); } plat_dir_close(&d); } if(!keep) RemoveDirectoryA(p); }
#else
#include <unistd.h>

void rm_rf(const char* p, int keep){ PDir d; if(!plat_dir_open(&d,p)){ while(plat_dir_next(&d)){ char q[1600]; snprintf(q,sizeof q,"%s/%s",p,d.name); if(d.is_dir) rm_rf(q,0); else remove(q); } plat_dir_close(&d); } if(!keep) rmdir(p); }
#endif

static int savereader(SvcObj* o, IpcCtx* c){ (void)o; if(c->cmd==0){ out64(c,0); return 0; } return 0; }
/* system archives (NgWord, fonts...) aren't available, hand out an empty but valid RomFS */
static u8 g_emptyrom[0x200];

static void emptyrom_init(void){ static int done; if(done) return; done=1; u8* b=g_emptyrom;
  u64 H[10]={0x50, 0x50,4, 0x54,0x18, 0x6C,4, 0x70,0, 0x200}; memcpy(b,H,0x50);
  u32 dh=0; memcpy(b+0x50,&dh,4);
  u32 root[6]={0,0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu,0xFFFFFFFFu,0}; memcpy(b+0x54,root,0x18);
  u32 fh=0xFFFFFFFFu; memcpy(b+0x6C,&fh,4); }

static int emptystorage(SvcObj* o, IpcCtx* c){ (void)o;
  switch(c->cmd){
    case 0: { u64 off=in64(c,0), sz=in64(c,8), a, bs; buf_out(c,0,&a,&bs); if(sz>bs) sz=bs; u8* d=GP(a);
      for(u64 i=0;i<sz;i++) d[i]= off+i<sizeof g_emptyrom? g_emptyrom[off+i] : 0; return 0; }
    case 4: out64(c,sizeof g_emptyrom); return 0;
    case 5: { u8 z[0x40]; memset(z,0,sizeof z); outbytes(c,z,0x40); return 0; }
  }
  return RC(2,6300); }

static int fsp_disp(SvcObj* o, IpcCtx* c){
  char p[1200];
  switch(c->cmd){
    case 1: return 0;
    case 18: path_in(p,sizeof p,SP_SAVES,g_datadir,"sdmc"); out_obj(c,hostfs_new(p)); return 0;   /* the SD card goes with the saves */
    case 51: case 52: case 53: {
      /* in: u8 space, pad[7], then attr = { u64 program_id, uid[16], u64 system_save_id, u8 type, u8 rank, u16 index } */
      u8 type=in8(c,8+0x20);
      /* System 0, Account 1, Bcat 2, Device 3, Temporary 4, Cache 5, SystemBcat 6 */
      const char* kind= type==1? "user" : (type==2||type==6)? "bcat" : type==3? "device" : type==5? "cache" : type==0? "system" : "temp";
      snprintf(p,sizeof p,"%s%s",path_dir(SP_SAVES),kind);   /* <name>_data/save/<kind>, or the saves folder set (paths.inc) */
      /* a Randovania seed plays on its own saves (save/randovania/<seed>/user), so the normal game's files and other seeds'
         are never loaded into it or overwritten by it */
      if(type==1 && g_rando_running[0]){ snprintf(p,sizeof p,"%srandovania/%s/%s",path_dir(SP_SAVES),g_rando_running,kind);
        static int said; if(!said){ said=1; LOG("fs: Randovania seed %s: saves in save/randovania/%s\n",g_rando_running,g_rando_running); } }
      /* older builds read the type from the wrong offset and kept every save in save/system:
         the first time an account or device save is opened, start it from a copy of that folder */
      if((type==1 || type==3) && !plat_is_dir(p)){ char old[1200]; snprintf(old,sizeof old,"%ssystem",path_dir(SP_SAVES));
        if(plat_is_dir(old)){ LOG("fs: copying %s to %s (save folders are now separated by type)\n",old,p); copy_tree(old,p); } }
      SvcObj* h=hostfs_new(p); if(type==1 || type==3){ FsData* d=h->data; d->sg=sg_open(d->root); }
      out_obj(c,h); return 0; }
    case 22: case 23: case 25: case 26: case 27: case 28: case 32: case 33: case 34: case 35: case 36: case 37: return 0;
    case 60: case 61: case 62: out_obj(c,svcobj_new("ISaveDataInfoReader",savereader,0)); return 0;
    case 200: { if(!rtotal) { WARN("fs: the game requests the RomFS but there is none (put the romfs folder in %s)\n",g_datadir); }
      out_obj(c,svcobj_new("IStorage(romfs)",romstorage,0)); return 0; }
    case 202: { u64 id=in64(c,8); emptyrom_init(); LOG("fs: system data %016llx (not available on PC: provided empty)\n",(unsigned long long)id);
      out_obj(c,svcobj_new("IStorage(system)",emptystorage,0)); return 0; }
    case 203: return RC(2,1001);
    case 400: out_obj(c,svc_generic("IDeviceOperator")); return 0;
    case 500: out_obj(c,svc_generic("IEventNotifier")); return 0;
    case 1003: case 1004: case 1006: case 1007: case 1008: case 1011: case 1012: case 1013: return 0;
    case 1005: out32(c,0); return 0;
    case 1009: out_obj(c,svc_generic("IFileSystemProxyAccessLog")); return 0;
    case 620: case 630: case 631: case 632: case 800: return 0;
    case 8: case 11: case 17: case 19: case 31: return RC(2,1001);
    case 2: case 7: return RC(2,1001);
  }
  return stub_ok(o,c); }

static SvcObj* new_fsp(void){ return svcobj_new("fsp-srv",fsp_disp,0); }

static int fsppr_disp(SvcObj* o, IpcCtx* c){ (void)o; (void)c; return 0; }

static SvcObj* new_fsppr(void){ return svcobj_new("fsp-pr",fsppr_disp,0); }

void svc_fs_init(void){
  sg_init();
  svc_register("fsp-srv",new_fsp); svc_register("fsp-pr",new_fsppr); svc_register("fsp-ldr",new_fsppr);
}
