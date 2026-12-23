/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* NSO/NRO loading. The code segment has to match what we recompiled byte for byte. */
#include "rt.h"
#include "aspect_window.h"

u64 g_code_lo, g_code_hi;

static int lz4_dec(const u8* src, u32 slen, u8* dst, u32 dlen){
  u32 i=0, o=0;
  while(i<slen){
    u8 tok=src[i++]; u32 l=tok>>4;
    if(l==15){ u8 b; do{ b=src[i++]; l+=b; }while(b==255); }
    if(o+l>dlen || i+l>slen) return -1; memcpy(dst+o,src+i,l); i+=l; o+=l;
    if(i>=slen) break;
    u32 off=src[i]|(src[i+1]<<8); i+=2; u32 m=tok&15;
    if(m==15){ u8 b; do{ b=src[i++]; m+=b; }while(b==255); }
    m+=4; if(off>o || o+m>dlen) return -1;
    for(u32 k=0;k<m;k++){ dst[o]=dst[o-off]; o++; }
  }
  return (int)o; }

static u8* read_all(const char* path, u64* size){
  FILE* f=fopen(path,"rb"); if(!f) return NULL; fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
  u8* b=malloc(n>0?n:1); if(fread(b,1,n,f)!=(size_t)n){ fclose(f); free(b); return NULL; } fclose(f); *size=(u64)n; return b; }

/* ini ultrawide=1 (or SWR_ULTRAWIDE=1): theboy181's "21:9" patch for Metroid Dread v2.1.0
   (github.com/theboy181/switch-ptchtxt-mods, commissioned by Nikorasu081): the game's base render size in main's data,
   main+0x1A1BE18, the docked render size 1600x900 -> 1680x720, so it draws a 21:9 picture. Only applied to that exact main (build id) and
   only over the expected original bytes.
   ultrawide=2 (ini aspect=16:10, SWR_ULTRAWIDE=2) uses the same spot for a 16:10 picture: 1440x900, the docked height, which
   scales exactly to 1280x800 (Steam Deck) and 1920x1200.
   ultrawide=4 (aspect=32:9): 2560x720, super-ultrawide (5120x1440, 3840x1080) at the 21:9 patch's height (#27)
   ultrawide=3 (aspect=window): the same spot sized from the window's drawable at start, dread_aspect_window below */
int g_opt_ultrawide;
int g_aspect_window;   /* aspect=window in use: the presenters cover the window (aspect_window.h aw_letterbox) */
static int g_preset;   /* 16:10, 21:9 or 32:9: GUI pieces keep their shape too */
static u8* g_aw_base;   /* aspect=window: main+0x1A1BE18, the base render size, once it is known to hold the game's own */
static void dread_ultrawide(const SwrModInfo* mi){
  static const u8 id[20]={0x64,0x67,0x61,0xF6,0x43,0xAF,0xEB,0xB3,0x79,0xED,0xD5,0xE6,0xA5,0x15,0x1A,0xF2,0xCE,0xF9,0x3D,0xC1};
  static const u8 orig[6]={0x40,0x06,0x00,0x00,0x84,0x03}, uw[6]={0x90,0x06,0x00,0x00,0xD0,0x02},   /* 1600x900 -> 1680x720 (low halves of two u32s) */
                  w1610[6]={0xA0,0x05,0x00,0x00,0x84,0x03},                                         /* 1600x900 -> 1440x900 */
                  w329[6]={0x00,0x0A,0x00,0x00,0xD0,0x02};                                          /* 1600x900 -> 2560x720 */
  const char* e=getenv("SWR_ULTRAWIDE"); int on= e? e[0]-'0' : g_opt_ultrawide;
  if(on!=1 && on!=2 && on!=3 && on!=4) return;
  const u8* wide= on==4? w329 : on==2? w1610 : uw;
  if(!on || strcmp(mi->name,"main") || memcmp(mi->build_id,id,20)) return;
  u64 off=0x1A1BE18ull; if(off+6>mi->size) return;
  u8* p=GP(mi->base+off);
  if(on==3){ if(memcmp(p,orig,6)) WARN("aspect: unexpected bytes at main+%llx: window shape not applied\n",(unsigned long long)off); else g_aw_base=p; return; }
  g_preset=1;
  if(!memcmp(p,wide,6)) return;
  if(memcmp(p,orig,6)){ WARN("ultrawide: unexpected bytes at main+%llx (%02x %02x %02x %02x %02x %02x): not applied\n",(unsigned long long)off,p[0],p[1],p[2],p[3],p[4],p[5]); return; }
  memcpy(p,wide,6);
  if(on==4) LOG("aspect: 32:9 patch applied (2560x720 base; at theboy181's 21:9 mod location)\n");
  else if(on==2) LOG("aspect: 16:10 patch applied (1440x900 base; at theboy181's 21:9 mod location)\n");
  else LOG("ultrawide: 21:9 patch applied (1680x720 base; theboy181's 21:9 mod)\n"); }

/* aspect=window: the base render size from the window's drawable, after the window manager has sized the window and
   before the game's first thread reads it (main.c, before kernel_run_main). The game reads it through its getters
   (F_8137970 width, F_8137980 height) and makes its display buffers and render targets from it. Its targets are made
   once, so a later window size needs a restart. Docked mode only, as the presets: started handheld the game renders
   1280 pixels wide in the window's shape (a soft picture on wide windows), and that path is not checked at every shape */
static void gui_shape_on(void){ extern void* g_code_mod; volatile int* gs= g_code_mod? (volatile int*)plat_dl_sym(g_code_mod,"swr_gui_shape") : NULL;   /* game patch code_096.c */
  if(gs){ *gs=1; LOG("aspect: GUI pieces keep their 16:9 shape at the picture's edges\n"); } }
void dread_aspect_window(void){
  if(g_preset) gui_shape_on();   /* 16:10, 21:9, 32:9: their size is set already */
  if(!g_aw_base) return;
  if(!g_opt_docked){ LOG("aspect: window needs docked mode (docked=1); base stays\n"); return; }
  int ww=0, wh=0; backend_window_settle(); backend_window_size(&ww,&wh);
  u32 bw, bh, w, h; memcpy(&bw,g_aw_base,4); memcpy(&bh,g_aw_base+4,4); g_aspect_window=1;
  if(!aspect_window_size(ww>0? (u32)ww : 0,wh>0? (u32)wh : 0,bw,bh,&w,&h) || (w==bw && h==bh)){ LOG("aspect: window %dx%d, base stays %ux%u\n",ww,wh,bw,bh); return; }
  memcpy(g_aw_base,&w,4); memcpy(g_aw_base+4,&h,4);
  LOG("aspect: window %dx%d, base %ux%u (was %ux%u)%s\n",ww,wh,w,h,bw,bh,(w==AW_MAX || h==AW_MAX)? ", scaled: past the texture limit" : "");
  gui_shape_on();
  { extern void snxvk_res_recap(void); snxvk_res_recap(); } }   /* Native Vulkan capped its resolution before this base was written */

/* aspect=window: the base render size the game has now, what dread_aspect_window wrote (the game's own 1600x900 before
   it runs, or when the window has the base's shape). 0 = aspect=window is not in use. swr_res_cap (gpu_gl.c) limits the
   resolution scale from it */
int dread_aspect_window_base(u32* w, u32* h){ if(!g_aw_base) return 0; memcpy(w,g_aw_base,4); memcpy(h,g_aw_base+4,4); return *w && *h; }

static int load_one(const SwrModInfo* mi){
  char p[1200]; u64 fsz=0; u8* f=NULL;
  const char* dirs[]={"exefs/",""};
  for(int k=0;k<2 && !f;k++){ snprintf(p,sizeof p,"%s%s%s",g_datadir,dirs[k],mi->name); f=read_all(p,&fsz);
    if(!f && mi->is_nro){ snprintf(p,sizeof p,"%s%s%s.nro",g_datadir,dirs[k],mi->name); f=read_all(p,&fsz); } }
  if(!f){ WARN("Cannot find module %s in %sexefs/\n",mi->name,g_datadir); return -1; }
  u64 size=mi->size;
  /* main is 1.8 GB (code + the game's big static memory pools). Windows refuses a commit that would pass what it can
     promise (RAM + page file) and, with a page file it manages, grows the page file meanwhile: such requests can be
     denied while it grows, so try again for a few seconds before giving up (#136) */
  int mr=mem_map(mi->base,size,MS_CODE,PERM_RW);
  for(int t=0;mr==-2 && t<12;t++){
    char why[400]; plat_mem_report(why,sizeof why);
    if(!t) WARN("memory: no room for %s (%.0f MB): %s. Trying again\n",mi->name,(double)size/1048576.0,why);
    plat_sleep_ns(500000000); mr=mem_map(mi->base,size,MS_CODE,PERM_RW); }
  if(mr==-2){ char why[400]; plat_mem_report(why,sizeof why); free(f);
    WARN("memory: no room for %s (%.0f MB) at %llx: %s\n",mi->name,(double)size/1048576.0,(unsigned long long)mi->base,why);
#ifdef _WIN32
    fatal("Windows could not give the game the %.0f MB of memory it needs to start.\n\n%s.\n\n"
          "Close other programs and start the game again. If it keeps happening: let Windows manage the page file size "
          "(Settings > System > About > Advanced system settings > Performance Settings > Advanced > Virtual memory), "
          "and keep a few GB free on the drive that holds the page file.",(double)size/1048576.0,why);
#else
    fatal("The system could not give the game the %.0f MB of memory it needs to start (%s). Close other programs and start the game again.",(double)size/1048576.0,why);
#endif
  }
  if(mr){ WARN("could not map %s at %llx: the game's address range is already in use\n",mi->name,(unsigned long long)mi->base); free(f); return -1; }
  u8* dst=GP(mi->base);
  if(!memcmp(f,"NSO0",4)){
    u32 flags; memcpy(&flags,f+0xC,4); u32 seg[3][3]; for(int i=0;i<3;i++) memcpy(seg[i],f+0x10+i*0x10,12); u32 fs[3]; memcpy(fs,f+0x60,12);
    if(memcmp(f+0x40,mi->build_id,32)){ WARN("WARNING: module %s is not the one that was recompiled (different build id).\n",mi->name); free(f); return -2; }
    for(int i=0;i<3;i++){
      if(flags&(1u<<i)){ if(lz4_dec(f+seg[i][0],fs[i],dst+seg[i][1],seg[i][2])!=(int)seg[i][2]){ WARN("LZ4 failed in %s\n",mi->name); free(f); return -1; } }
      else memcpy(dst+seg[i][1],f+seg[i][0],seg[i][2]); }
  } else if(fsz>0x60 && !memcmp(f+0x10,"NRO0",4)){
    if(memcmp(f+0x40,mi->build_id,32)){ WARN("WARNING: module %s is not the one that was recompiled (different build id).\n",mi->name); free(f); return -2; }
    u32 isz; memcpy(&isz,f+0x18,4); u64 n= isz<fsz? isz : fsz; if(n>size) n=size;   /* never past the mapping */
    memcpy(dst,f,n);
  } else { WARN("%s: unknown format\n",p); free(f); return -1; }
  free(f);
  dread_ultrawide(mi);
  /* .text RX, .rodata R, .data/.bss RW */
  u64 t0=mi->base+mi->text_off, r0=mi->base+mi->ro_off, d0=mi->base+mi->data_off;
  mem_set_state(t0,((mi->text_size+0xFFF)&~0xFFFu),MS_CODE,PERM_RX);
  mem_set_state(r0,((mi->ro_size+0xFFF)&~0xFFFu),MS_CODE,PERM_R);
  mem_set_state(d0,size-(d0-mi->base),MS_CODEDATA,PERM_RW);
  LOG("module %-8s at %010llx (%.1f MB)\n",mi->name,(unsigned long long)mi->base,(double)size/1048576.0);
  return 0; }

/* The functions are recompiled during setup. Only enable them after a mod's
   complete, supported Randovania IPS has been checked by the filesystem layer.
   Patching guest instructions alone would not change native compiled calls. */
void loader_enable_randovania(void){
  static const u8 id[20]={0x64,0x67,0x61,0xF6,0x43,0xAF,0xEB,0xB3,0x79,0xED,0xD5,0xE6,0xA5,0x15,0x1A,0xF2,0xCE,0xF9,0x3D,0xC1};
  const SwrModInfo* main=NULL;
  for(u32 i=0;i<g_mod->nmods;i++) if(!strcmp(g_mod->mods[i].name,"main")) main=&g_mod->mods[i];
  if(!main || memcmp(main->build_id,id,sizeof id))
    fatal("Randovania requires the supported Metroid Dread 2.1.0 executable.");
  extern void* g_code_mod;
  unsigned* enabled=(unsigned*)plat_dl_sym(g_code_mod,"swr_randovania_enabled");
  if(!enabled) fatal("Randovania needs rebuilt game code. Use Check game files and rebuild, then start again.");
  const u64 off=0x15D9780;
  const char original[]="IsInSTEAM_PC_FINAL_RETAIL";
  const char sentinel[]="HasRandomizerPatches";
  if(off+sizeof original>main->size || memcmp(GP(main->base+off),original,sizeof original))
    fatal("Randovania: the version sentinel does not match the verified 2.1.0 executable.");
  memcpy(GP(main->base+off),sentinel,sizeof sentinel);
  *enabled=1;
  { extern void rdv_remote_enable(void); rdv_remote_enable(); }   /* Randovania's game connection (rdv_remote.c) */
  LOG("Randovania: enabled 2.1.0 compatibility (Corpius, Aeion, controller input, door capacity, version sentinel)\n");
}

/* Randovania's Export Game output: romfs/replacements.json lists the files the seed changed and keeps loose.
   Exlaunch's depackager (open-dread-rando-exlaunch, ForceRomfs on CFilePathStrId's constructor) makes the game
   read each listed path as "rom:/<path>" instead of from its .pkg. The recompiled constructor asks
   swr_randovania_path (dread/randovania.py) for the same redirect. Entries: a path string ("rom:/" is added), or
   an object {"path": "rom:/target"} used as given; a later entry for the same path wins, as in Exlaunch. */
typedef struct { char* key; u64 target; int seen; } RandoPath;
static RandoPath* g_rp; static u32 g_rp_mask, g_rp_n;
static u64 rp_hash(const char* s, size_t n){ u64 h=1469598103934665603ull; for(size_t i=0;i<n;i++){ h^=(u8)s[i]; h*=1099511628211ull; } return h; }
static u64 rando_path(u64 guest){
  if(!guest) return 0;
  const char* s=(const char*)GP(guest); size_t n=0;
  while(n<1024 && s[n]) n++;
  if(n==0 || n>=1024) return 0;
  for(u32 i=(u32)rp_hash(s,n)&g_rp_mask;g_rp[i].key;i=(i+1)&g_rp_mask)
    if(!strcmp(g_rp[i].key,s)){
      if(!g_rp[i].seen){ g_rp[i].seen=1; LOG("Randovania: %s read from the seed (%s)\n",s,(const char*)GP(g_rp[i].target)); }
      return g_rp[i].target; }
  return 0; }
static const char* rj_ws(const char* p){ while(*p==' '||*p=='\t'||*p=='\r'||*p=='\n'||*p==',') p++; return p; }
/* A JSON string at p (after its opening quote); the text goes to out (host memory). */
static const char* rj_str(const char* p, char* out, size_t cap){
  size_t n=0;
  for(;*p && *p!='"';p++){
    char ch=*p;
    if(ch=='\\'){ p++; ch= *p=='n'? '\n' : *p=='t'? '\t' : *p; if(!*p || *p=='u') return NULL; }
    if(n+1>=cap) return NULL;
    out[n++]=ch; }
  if(*p!='"') return NULL;
  out[n]=0; return p+1; }
int loader_randovania_replacements(const char* json_path){
  FILE* f=fopen(json_path,"rb"); if(!f) return 0;
  fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET);
  if(sz<=0 || sz>(64<<20)){ fclose(f); fatal("Randovania: %s is empty or too large.",json_path); }
  char* j=(char*)malloc((size_t)sz+1); size_t got=fread(j,1,(size_t)sz,f); fclose(f); j[got]=0;
  enum { MAXP=1024 };
  char* keys=NULL; char* vals=NULL; size_t kn=0, vn=0, kcap=0, vcap=0; u32 count=0;
  const char* p=strstr(j,"\"replacements\"");
  if(p) p=strchr(p+14,'[');
  if(!p) fatal("Randovania: %s has no \"replacements\" list.",json_path);
  p=rj_ws(p+1);
  char key[MAXP], val[MAXP+8];
  while(*p && *p!=']'){
    if(*p=='"'){ p=rj_str(p+1,key,MAXP); if(p){ snprintf(val,sizeof val,"rom:/%s",key); } }
    else if(*p=='{'){
      p=rj_ws(p+1);
      if(*p=='"') p=rj_str(p+1,key,MAXP); else p=NULL;
      if(p){ p=rj_ws(p); if(*p==':') p=rj_ws(p+1); else p=NULL; }
      if(p && *p=='"') p=rj_str(p+1,val,sizeof val); else p=NULL;
      if(p){ p=rj_ws(p); if(*p=='}') p++; else p=NULL; } }
    else p=NULL;
    if(!p) fatal("Randovania: %s is not a list of file paths.",json_path);
    size_t kl=strlen(key)+1, vl=strlen(val)+1;
    if(kn+kl>kcap){ kcap=(kcap+kl)*2; keys=(char*)realloc(keys,kcap); }
    if(vn+vl>vcap){ vcap=(vcap+vl)*2; vals=(char*)realloc(vals,vcap); }
    memcpy(keys+kn,key,kl); kn+=kl; memcpy(vals+vn,val,vl); vn+=vl; count++;
    p=rj_ws(p); }
  free(j);
  if(!count){ free(keys); free(vals); return 0; }
  /* The targets are read by the game: one guest block holds every "rom:/" string. */
  u64 guest=kmem_alloc(vn,MS_NORMAL,PERM_R);
  memcpy(GP(guest),vals,vn);
  u32 cap=4; while(cap<count*2) cap<<=1;
  g_rp=(RandoPath*)calloc(cap,sizeof *g_rp); g_rp_mask=cap-1; g_rp_n=0;
  const char* k=keys; u64 v=guest;
  for(u32 e=0;e<count;e++){
    size_t kl=strlen(k);
    u32 i=(u32)rp_hash(k,kl)&g_rp_mask;
    while(g_rp[i].key && strcmp(g_rp[i].key,k)) i=(i+1)&g_rp_mask;
    if(!g_rp[i].key){ g_rp[i].key=(char*)k; g_rp_n++; }
    g_rp[i].target=v;   /* later entries win */
    v+=strlen((const char*)GP(v))+1; k+=kl+1; }
  free(vals);   /* keys stay: the table points into them */
  extern void* g_code_mod;
  u64 (**hook)(u64)=(u64(**)(u64))plat_dl_sym(g_code_mod,"swr_randovania_path");
  if(!hook) fatal("This Randovania seed needs rebuilt game code. Use Check game files and rebuild, then start again.");
  *hook=rando_path;
  LOG("Randovania: %u files read loose from the seed's RomFS (replacements.json)\n",g_rp_n);
  return (int)g_rp_n; }

int loader_load(void){
  for(u32 i=0;i<g_mod->nmods;i++) if(load_one(&g_mod->mods[i])) return -1;
  return 0; }
