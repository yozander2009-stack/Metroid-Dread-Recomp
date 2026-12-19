/* SPDX-License-Identifier: Apache-2.0
   Copyright 2026 Simon W. Jackson

   Companion hook, layer 0, runtime side (draft 0). The contract is companion.h; docs/companion-hook.md describes the
   hook and the socket module that uses it. Here: the weak empty chk_frame, the loader for one module in
   <data root>/companion/, chk_runtime_info, the bounded chk_guest_read, and companion_frame(), which main.c calls at
   the end of each present (vi_show_buffer, after the pacing wait).

   Why there, and only on the main thread: Metroid Dread's main guest thread presents every play and menu frame at the
   end of its main-loop iteration, after its update. Another thread presents the loading screens while the main
   thread loads, so presents by other threads get no call.

   Draft 0 loads modules on Linux only: the module resolves chk_runtime_info and chk_guest_read from the runtime,
   which Linux builds link with -rdynamic, and chk_guest_read copies with process_vm_readv. */
#define _GNU_SOURCE 1
#include "rt.h"
#include "companion.h"

#if defined(__linux__)
#include <dlfcn.h>
#include <errno.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

#ifndef SWR_RUNTIME_VERSION
#define SWR_RUNTIME_VERSION "unknown"   /* without an installed release's update.txt; a build may set it */
#endif

extern int g_frames;

/* ---- weak empty defaults: a module linked into the runtime replaces them; without one they do nothing */
#if defined(__GNUC__) && !defined(_WIN32)
static void chk_frame_none(const struct chk_frame_info* info){ (void)info; }
static int chk_module_load_none(const struct chk_runtime_info* info){ (void)info; return 0; }
void chk_frame(const struct chk_frame_info* info) __attribute__((weak, alias("chk_frame_none")));
int chk_module_load(const struct chk_runtime_info* info) __attribute__((weak, alias("chk_module_load_none")));
#endif

typedef void (*ChkFrameFn)(const struct chk_frame_info*);
typedef int (*ChkLoadFn)(const struct chk_runtime_info*);
static ChkFrameFn g_chk_frame;   /* NULL: no module, companion_frame returns at once */
static struct chk_runtime_info g_chk_info;
static struct chk_module_base g_chk_mods[16];
static u64 g_chk_last_frame=(u64)-1;

const struct chk_runtime_info* chk_runtime_info(void){ return &g_chk_info; }

int chk_guest_read(uint64_t addr, void* buf, size_t n){
  if(!buf || n>CHK_READ_MAX) return CHK_ERR_ARGS;
  if(!n) return CHK_OK;
  if(addr>=AS_SIZE || n>AS_SIZE-addr) return CHK_ERR_UNMAPPED;
  /* every byte must be in guest memory the runtime has mapped readable (the block list behind svcQueryMemory) */
  for(u64 a=addr, end=addr+n; a<end;){ MemBlock b; mem_query(a,&b);
    if(b.state==MS_FREE || b.state==MS_INACCESSIBLE || !(b.perm&PERM_R) || b.addr+b.size<=a) return CHK_ERR_UNMAPPED;
    a=b.addr+b.size; }
#if defined(__linux__)
  /* the game can unmap between the check and the copy: process_vm_readv on our own process returns EFAULT for a page
     that is gone, where memcpy would crash. A short count means part of the range went away */
  struct iovec local={buf,n}, remote={(void*)GP(addr),n};
  ssize_t got=process_vm_readv(getpid(),&local,1,&remote,1,0);
  if(got==(ssize_t)n) return CHK_OK;
  if(got>=0 || errno==EFAULT) return CHK_ERR_UNMAPPED;
  { static int said; if(!said){ said=1; WARN("companion: process_vm_readv failed (errno %d): guest reads are off\n",errno); } }
  return CHK_ERR_PLATFORM;
#else
  return CHK_ERR_PLATFORM;
#endif
}

static void info_fill(void){
  struct chk_runtime_info* r=&g_chk_info; memset(r,0,sizeof *r);
  r->struct_size=sizeof *r; r->abi_version=CHK_ABI_VERSION;
  r->runtime_name="SwitchRecomp"; r->runtime_version=SWR_RUNTIME_VERSION;
  r->game_title= g_mod && g_mod->title? g_mod->title : "";
  r->title_id=g_title_id; r->guest_base=(uint64_t)(uintptr_t)g_mem; r->guest_size=AS_SIZE;
  u32 n=0;
  for(u32 i=0; g_mod && i<g_mod->nmods && n<16; i++){ const SwrModInfo* m=&g_mod->mods[i]; struct chk_module_base* o=&g_chk_mods[n++];
    o->name=m->name; o->base=m->base; o->size=m->size; memcpy(o->build_id,m->build_id,32);
    if(!strcmp(m->name,"main")) memcpy(r->build_id,m->build_id,32); }
  r->module_count=n; r->modules=g_chk_mods; }

/* Start-up, after the game's modules are mapped and before the game starts. Loads one module from
   <data root>/companion/ only when that folder exists: no folder, no load, no log line. */
void companion_init(void){
  info_fill();
#if defined(__GNUC__) && !defined(_WIN32)
  if(chk_frame!=chk_frame_none){   /* a module linked into the runtime */
    if(chk_module_load!=chk_module_load_none && chk_module_load(&g_chk_info)){ LOG("companion: the linked module refused to load\n"); return; }
    g_chk_frame=chk_frame; LOG("companion: linked module active (ABI %d)\n",CHK_ABI_VERSION); return; }
#endif
  char dir[1100]; snprintf(dir,sizeof dir,"%scompanion",g_datadir);
  if(!plat_is_dir(dir)) return;
  { /* the installed release's version: the "version" line of update.txt beside the program (fe_update.cpp) */
    static char ver[64]; char p[1100]; snprintf(p,sizeof p,"%supdate.txt",g_exedir); FILE* f=fopen(p,"r");
    if(f){ char l[256]; while(fgets(l,sizeof l,f)) if(!strncmp(l,"version ",8)){ size_t n=strcspn(l+8,"\r\n"); if(n && n<sizeof ver){ memcpy(ver,l+8,n); ver[n]=0; g_chk_info.runtime_version=ver; } break; }
      fclose(f); } }
#if defined(__linux__)
  char found[8][512]; int nf=0; PDir d;
  if(!plat_dir_open(&d,dir)){
    while(plat_dir_next(&d)){ size_t l=strlen(d.name);
      if(!d.is_dir && l>3 && !strcmp(d.name+l-3,".so")){ if(nf<8) snprintf(found[nf],sizeof found[nf],"%s",d.name); nf++; } }
    plat_dir_close(&d); }
  if(nf==0){ LOG("companion: %s/ has no module (*.so): none loaded\n",dir); return; }
  if(nf>1){ LOG("companion: %s/ has %d modules (*.so), it takes one: none loaded\n",dir,nf); return; }
  char path[1700]; snprintf(path,sizeof path,"%s/%s",dir,found[0]);
  void* h=dlopen(path,RTLD_NOW|RTLD_LOCAL);
  if(!h){ LOG("companion: cannot load %s: %s\n",path,dlerror()); return; }
  ChkFrameFn f=(ChkFrameFn)dlsym(h,"chk_frame"); ChkLoadFn ld=(ChkLoadFn)dlsym(h,"chk_module_load");
  if(!f){ LOG("companion: %s has no chk_frame: not loaded\n",path); dlclose(h); return; }
  if(ld){ int rc=ld(&g_chk_info); if(rc){ LOG("companion: %s refused to load (chk_module_load returned %d)\n",path,rc); dlclose(h); return; } }
  g_chk_frame=f;
  LOG("companion: loaded %s (ABI %d)\n",path,CHK_ABI_VERSION);
#else
  LOG("companion: %s/ exists, but this build loads companion modules on Linux only\n",dir);
#endif
}

/* 1 while a module is loaded: speedrun.c then keeps the game events coming (chk_game_state) */
int companion_active(void){ return g_chk_frame!=0; }

/* main.c, vi_show_buffer, after the pacing wait: once per present, on the presenting thread */
void companion_frame(void){
  if(!g_chk_frame) return;
  KThread* t=kthread_cur(); if(!t || !t->is_main) return;
  u64 fr=(u64)(unsigned)g_frames;
  struct chk_frame_info i; i.struct_size=sizeof i; i.paused=0; i.frame=fr; i.time_ns=plat_ns();
  i.presents_since_last= g_chk_last_frame==(u64)-1? 0 : fr-g_chk_last_frame;
  g_chk_last_frame=fr;
  /* SWR_COMPANION_STATS=1: the time of each chk_frame call, logged as median and max per 1,000 calls */
  static int stats=-1; if(stats<0) stats= getenv("SWR_COMPANION_STATS")!=NULL;
  if(!stats){ g_chk_frame(&i); return; }
  static u32 ns[1000]; static int n;
  u64 t0=plat_ns(); g_chk_frame(&i); u64 d=plat_ns()-t0; ns[n++]= d>0xFFFFFFFFull? 0xFFFFFFFFu : (u32)d;
  if(n==1000){ n=0; u32 v[1000]; memcpy(v,ns,sizeof v);
    for(int a=1;a<1000;a++){ u32 x=v[a]; int b=a; while(b && v[b-1]>x){ v[b]=v[b-1]; b--; } v[b]=x; }
    LOG("companion: chk_frame over 1000 frames (to frame %llu): median %.1f us, max %.1f us\n",(unsigned long long)fr,(v[499]+v[500])/2e3,v[999]/1e3); } }
