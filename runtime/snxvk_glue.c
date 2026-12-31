/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* renderer=vulkan_native (experimental): the adapter between our runtime and ScarletNX's GPU front end + Vulkan
   renderer (runtime/snxvk, GPL-3.0, built into libsnxvk.a with every symbol renamed snxv_*). When the library isn't
   linked (no SWR_HAVE_SNXVK) this file only holds the "off" answers, and renderer=vulkan_native falls back to OpenGL.

   With it on, our nvdrv hands GPFIFO submissions to snxv_gpu_submit instead of our gpu.c, the vi present goes to the
   Vulkan renderer, mapping and memory changes are reported to its caches, and guest memory is reserved with
   MEM_WRITE_WATCH (its caches see CPU writes through GetWriteWatch). Our own GPU front end then simply gets no work. */
#include "rt.h"
#include "gpu.h"

int g_snxvk_want;   /* renderer=vulkan_native in the .ini (backend_ini) */
int g_snxvk_on;     /* the Vulkan renderer started: submissions and presents go to it */
int snxvk_dlss_mode;   /* ini dlss: 0 off, 1 DLAA (2-4 of old .ini files: DLAA too). Upscaling is upscaler=dlss (g_opt_upscaler 3) */

#if defined(SWR_HAVE_SNXVK)
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <errno.h>
#include <sched.h>
#include <unistd.h>
#include <sys/syscall.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

/* ---- what the ScarletNX objects call that our runtime doesn't have under that name */
char g_cachedir[1024];
char g_shipdir[1024];   /* the pipeline lists that come with the program (pipeline_recipes_shipped.bin, _layouts.bin) */
int g_opt_headless;
int snxvk_opt_vsync=1;      /* their g_opt_vsync: FIFO presentation (ours means "force vsync" for GL) */

#ifdef _WIN32
int pm_trylock(PMutex* m){ return TryAcquireSRWLockExclusive(&m->l)? 1 : 0; }
#else
int pm_trylock(PMutex* m){ return pthread_mutex_trylock(&m->l)==0? 1 : 0; }
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif

typedef struct { const u8* data; u64 size; int borrowed; } PFileMap;
int plat_file_map(PFileMap* m, const char* path){
  memset(m,0,sizeof *m); FILE* f=fopen(path,"rb"); if(!f) return -1;
  _fseeki64(f,0,SEEK_END); i64 n=_ftelli64(f); _fseeki64(f,0,SEEK_SET);
  if(n<0){ fclose(f); return -1; }
  if(n){ u8* p=malloc((size_t)n); if(!p || fread(p,1,(size_t)n,f)!=(size_t)n){ free(p); fclose(f); return -1; } m->data=p; m->size=(u64)n; }
  fclose(f); return 0; }
void plat_file_unmap(PFileMap* m){ if(!m->borrowed) free((void*)m->data); memset(m,0,sizeof *m); }
#ifdef _WIN32
int plat_replace_file(const char* tmp, const char* dst){ return MoveFileExA(tmp,dst,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)? 0 : -1; }

extern int g_ww_ok;
int plat_ww_scan(u8* p, u64 size, void (*cb)(u8* p, u64 size)){
  PVOID a[1024]; if(!g_ww_ok) return -1;
  for(u64 it=0, max=size/(4096ull*1024)+2; it<max; it++){
    ULONG_PTR n=1024; ULONG gran=0;
    if(GetWriteWatch(WRITE_WATCH_FLAG_RESET,p,(SIZE_T)size,a,&n,&gran)) return -1;
    for(ULONG_PTR i=0;i<n;i++) cb((u8*)a[i],gran);
    if(n<1024) return 0; }
  return 1; }
#else
int plat_replace_file(const char* tmp, const char* dst){ return rename(tmp,dst); }
#endif


/* no on-screen controls or menu overlay here: an empty list, and a 1x1 clear atlas so the renderer's upload is valid */
static const u32 g_atlas_px[1]={0};
const u32* ui_atlas(int* w, int* h, u32* version){ *w=1; *h=1; *version=1; return g_atlas_px; }
void ui_atlas_done(void){}
static PMutex g_ui_lk; static int g_ui_lk_init;
void ui_lock(void){ if(!g_ui_lk_init){ pm_init(&g_ui_lk); g_ui_lk_init=1; } pm_lock(&g_ui_lk); }
void ui_unlock(void){ pm_unlock(&g_ui_lk); }
void overlay_draw(void* l, int sw, int sh){ (void)l; (void)sw; (void)sh; }
void vpad_draw(void* l, const int safe[4]){ (void)l; (void)safe; }


/* ---- ScarletNX main b5f4f14f2bfc asks these of its own runtime. Ours has no GPU-owned memory traps, no shipped-shader
   pass (its loader and RomFS readers), no NVN trace, no launcher overlay and no FFmpeg NVDEC, so those answer "none" */
typedef struct { u64 base, end, heap, heap_size, alias, alias_size, stack, stack_size, kern, kern_end; } SnxMemLayout;
SnxMemLayout g_layout={AS_BASE,AS_SIZE,HEAP_BASE,HEAP_SIZE,ALIAS_BASE,ALIAS_SIZE,STACK_BASE,STACK_SIZE,KERN_BASE,KERN_END};
int g_own_any;
int own_init(const void* hooks){ (void)hooks; return -1; }   /* no traps: the renderer lands GPU writes instead (owned.c) */
int own_begin(u64 a, u64 n, void* r, u64 o){ (void)a; (void)n; (void)r; (void)o; return -1; }
void own_drop(u64 a, u64 n){ (void)a; (void)n; }
int own_hash(u64 a, u64 n, u64* h){ (void)a; (void)n; (void)h; return -1; }
void own_acquire(u64 a, u64 n){ (void)a; (void)n; }
u32 own_stage(u64 a, u64 n, u8* dst, void* out, u32 max){ (void)a; (void)n; (void)dst; (void)out; (void)max; return 0; }
u64 own_landings(void){ return 0; }
/* syncpoint increments made under the renderer's lock: ScarletNX defers their wake-ups because its kernel lock can wait
   on a memory trap answered under that lock; ours can't, so they wake at once */
void syncpt_add_quiet(u32 id, u32 n){ extern void syncpt_incr(u32); while(n--) syncpt_incr(id); }
void syncpt_events(void){}
u64 kernel_find_symbol_exact(const char* name){ (void)name; return 0; }
void loader_segments(void* each, void* ctx){ (void)each; (void)ctx; }
/* the shipped-shader pass's RomFS readers (shipped_pass.c, prepare_shaders on): Metroid Dread keeps every shader in
   system/shd/*.bshdat (the OpenGL pre-build reads the same), so only that folder is listed, not the 5 GB of packs */
int romfs_files(int (*each)(void*,const char*,u64,u64), void* ctx){
  extern int romfs_list(const char*, int (*)(void*,const char*,u64,u64), void*); return romfs_list("/system/shd/",each,ctx); }
int romfs_peek(u64 off, void* dst, u64 n){ return romfs_read(off,dst,n)? -1 : 0; }
int overlay_display_percent(void){ return 100; }
void prepare_screen_draw(void* l, int sw, int sh, const int safe[4], int pct){ (void)l; (void)sw; (void)sh; (void)safe; (void)pct; }
int prepare_screen_shown(void){ return 0; }
void vpad_showcase_draw(void* l, const int safe[4], int fps){ (void)l; (void)safe; (void)fps; }
int vpad_showcase_fps(u32 presents, u64 now){ (void)presents; (void)now; return 0; }
u64 unattended_ms(void){ return 0; }
int vic_gpu_aligned(const void* j){ (void)j; return 0; }   /* their VIC path: our host1x composes video itself */
void vic_gpu_params(const void* j, void* p, const u32 in_base[16], u32 oc_base){ (void)j; (void)p; (void)in_base; (void)oc_base; }
void* vk_nvdec_hw_device(void){ return NULL; }
int vk_nvdec_write(const void* p){ (void)p; return 0; }
#ifdef _WIN32
int plat_cpus(int* ids, int max){ int n=(int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS); if(n>max) n=max; for(int i=0;i<n;i++) ids[i]=i; return n; }
const char* plat_dl_error(void){ static char b[64]; snprintf(b,sizeof b,"error %lu",(unsigned long)GetLastError()); return b; }
int plat_setenv(const char* name, const char* value){ char b[600]; snprintf(b,sizeof b,"%s=%s",name,value? value : ""); SetEnvironmentVariableA(name,value); return _putenv(b); }
u32 plat_tid(void){ return (u32)GetCurrentThreadId(); }
#else
int plat_cpus(int* ids, int max){ int n=(int)sysconf(_SC_NPROCESSORS_ONLN); if(n<1) n=1; if(n>max) n=max; for(int i=0;i<n;i++) ids[i]=i; return n; }
const char* plat_dl_error(void){ const char* e=dlerror(); return e? e : "unknown"; }
int plat_setenv(const char* name, const char* value){ return setenv(name,value? value : "",1); }
u32 plat_tid(void){ return (u32)syscall(SYS_gettid); }
#endif
#ifdef SWR_SNXVK_V2
const char* snx_build_commit(void){ return "112db409"; }
const char* snx_build_info(void){ return "ScarletNX renderer 112db409 in the SwitchRecomp runtime"; }
/* ScarletNX main 112db409 asks these too: no HUD/stats overlay, no save states, no profiler lock names, the guest's
   address space as the old fixed 128 GiB (AS_SIZE), no GPU-owned memory traps (own_init says none) */
u64 g_as_size=0x2000000000ull;
void* backend_vk_driver(void){ return NULL; }   /* the system's Vulkan loader serves */
void hud_draw(void* l, const int safe[4], int scale){ (void)l; (void)safe; (void)scale; }
void stats_draw(void* l, const int safe[4], int scale, u64 now){ (void)l; (void)safe; (void)scale; (void)now; }
void stats_frame(u64 now){ (void)now; }
void overlay_place(int sw, int sh, int* x, int* y, int* scale){ (void)sw; (void)sh; *x=0; *y=0; *scale=1; }
u32 own_lookup(u64 a, u64 n, void* out, u32 max){ (void)a; (void)n; (void)out; (void)max; return 0; }
int own_traps(void){ return 0; }
void pm_lock_announce(PMutex* m, const char* name){ (void)m; (void)name; }
#ifdef _WIN32
void snx_path_native(char* p){ for(; p && *p; p++) if(*p=='/') *p='\\'; }
#else
void snx_path_native(char* p){ (void)p; }
#endif
void* state_fn_find(const char* name){ (void)name; return NULL; }
const char* state_fn_name(void* fn){ (void)fn; return NULL; }
const u8* ui_image_get(u32* version){ if(version) *version=0; return NULL; }
#else
const char* snx_build_commit(void){ return "b5f4f14f2bfc"; }
const char* snx_build_info(void){ return "ScarletNX renderer b5f4f14f2bfc in the SwitchRecomp runtime"; }
#endif
#ifdef _WIN32
char* snx_executable(const char* argv0){ (void)argv0; char b[1300]; snprintf(b,sizeof b,"%s%s.exe",g_exedir,g_exename); return _strdup(b); }
#else
char* snx_executable(const char* argv0){ (void)argv0; char b[1300]; snprintf(b,sizeof b,"%s%s",g_exedir,g_exename); return strdup(b); }
#endif
char* snx_format(const char* fmt, ...){ va_list a; va_start(a,fmt); int n=vsnprintf(NULL,0,fmt,a); va_end(a); if(n<0) return NULL;
  char* p=malloc((size_t)n+1); if(!p) return NULL; va_start(a,fmt); vsnprintf(p,(size_t)n+1,fmt,a); va_end(a); return p; }
#ifndef _WIN32
char* snx_os_error(char* out, size_t size){ snprintf(out,size,"%s",strerror(errno)); return out; }
#else
char* snx_os_error(char* out, size_t size){ DWORD e=GetLastError(); if(!FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM|FORMAT_MESSAGE_IGNORE_INSERTS,NULL,e,0,out,(DWORD)size,NULL)) snprintf(out,size,"error %lu",(unsigned long)e);
  size_t n=strlen(out); while(n && (out[n-1]=='\r'||out[n-1]=='\n'||out[n-1]=='.')) out[--n]=0; return out; }
#endif
/* ---- the ScarletNX side, renamed */
#ifdef SWR_SNXVK_V2   /* the renderer's entries through swr_settings.c's accessors: no mirror of its Renderer struct */
extern int snxv_swr_r_start(void);
extern void snxv_swr_r_present(u64 a, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt, const i32 crop[4], u32 transform);
extern u64 snxv_swr_r_screenshot(const char* path);
extern void snxv_swr_r_save(int at_exit);
#define SNXR_START() snxv_swr_r_start()
#define SNXR_PRESENT snxv_swr_r_present
#define SNXR_SCREENSHOT(p) snxv_swr_r_screenshot(p)
#define SNXR_SAVE(x) snxv_swr_r_save(x)
#else
typedef struct {   /* mirror of their Renderer (gpu/renderer.h, ScarletNX main b5f4f14f2bfc), same order */
  const char* name; int (*start)(void); void (*mem_may_have_changed)(void);
  void* clear; void* draw; void* method_barrier; void* draw_texture; void* blit; void* vic_compose;
  void* nvdec_write; void* nvdec_hw_device; void* dma_copy; void* blit_mem;
  void (*rt_flush)(u64); void (*rt_reload)(u64); void* dispatch; void* cs_mem_need; void* mem_pending; void* gfx_mem_need;
  void* before_syncwait; void* stream_incr; void* release_write; void* release_need; void* release_read; void* release_value;
  void* render_predicate; void* render_predicate_drop;
  void* samples_reset; void* samples_enable; void* samples_report; void* stream_end; void* release_retire; void* report_stall;
  void (*present_buffer)(u64 cpu_addr, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt, const i32 crop[4], u32 transform);
  u64 (*screenshot)(const char* path); void (*refresh)(void); void (*save)(int at_exit); int (*release_window)(void);
  void* prepare;
} SnxRenderer;
extern const SnxRenderer snxv_vk_renderer;
#define SNXR_START() snxv_vk_renderer.start()
#define SNXR_PRESENT snxv_vk_renderer.present_buffer
#define SNXR_SCREENSHOT(p) (snxv_vk_renderer.screenshot? snxv_vk_renderer.screenshot(p) : 0)
#define SNXR_SAVE(x) do{ if(snxv_vk_renderer.save) snxv_vk_renderer.save(x); }while(0)
#endif
extern void snxv_gpu_init(void);
extern void snxv_gpu_submit(const void* entries, u32 n, u32 channel, u32 incs, u32 wait_id, u32 wait_val, u32 expect);
extern void snxv_gpu_kick(void);
extern void snxv_gpu_channel_close(u32 channel);
extern void snxv_gpu_release_retire(u32 channel);
extern void snxv_gpu_mem_written(u64 gva, u64 size);
extern void snxv_gpu_mem_changed(u64 cpu_addr, u64 len);
extern void (*snxv_g_gpu_mapping_begin)(u64 gva, u64 size, int full);
extern void (*snxv_g_gpu_mapping_end)(void);
extern int snxv_g_renderer_up;

/* before mem_init: their caches need write tracking on guest memory */
void snxvk_ini(const char* v){
  static int set_ww;   /* SWR_WW set here: a later renderer= line that isn't vulkan_native takes it back (the OpenGL
                          path with write tracking on spent ~85% of its thread in GetWriteWatch: 19 FPS) */
  g_snxvk_want= !strcmp(v,"vulkan_native");
  if(g_snxvk_want){ if(!getenv("SWR_WW")){ plat_setenv("SWR_WW","1"); set_ww=1; } }
#ifdef _WIN32
  else if(set_ww){ _putenv("SWR_WW="); set_ww=0; } }
#else
  else if(set_ww){ unsetenv("SWR_WW"); set_ww=0; } }
#endif

/* [Graphics] vk_dynamic_vertex_input = auto (default) | 0 | 1: device.c reads it as SWR_VK_DYN_VI when Vulkan starts
   (set there, after the Play screen, which drops SWR_* variables) */
static char g_dyn_vi[8];
void snxvk_ini_dyn_vi(const char* v){ snprintf(g_dyn_vi,sizeof g_dyn_vi,"%s",v? v : ""); }
/* [Graphics] vk_vertex_capture = auto (default) | 0 | 1: the vertices FSR 3's motion vectors and ray-traced AO take from the
   game's draws; dlss.c vk_rtao_probe reads it as SWR_VK_VERTEX_CAPTURE. Auto: off on RX 9000 with AMD's Windows driver (#170).
   2 (a test for players, #165): the vertex shaders are made as for captures, but nothing is captured: does the GPU stop
   because of the shaders' mode alone? */
static char g_vcap[8];
void snxvk_ini_vertex_capture(const char* v){ snprintf(g_vcap,sizeof g_vcap,"%s",v? v : ""); }
/* [Graphics] vk_recording_thread = 1 (default) | 0: the frame's commands made on the GPU thread itself, and vk_gpu_markers =
   1 (default) | 0: no AMD buffer markers / NVIDIA checkpoints. Both for tests of a driver crash (#131, #45), restart */
static int g_ini_rec=1, g_ini_markers=1;
void snxvk_ini_switch(const char* k, const char* v){ int on= atoi(v)!=0; if(!strcmp(k,"vk_recording_thread")) g_ini_rec=on; else g_ini_markers=on; }

/* dynamic_vertex_input_on.txt: this GPU with this driver needs dynamic vertex input on although auto leaves it off
   (AMD). Its first line names both: on another card or driver it can mean a black picture (#68), so it is dropped there;
   the file of older versions, without that line, too */
static void dyn_vi_path(char* p, size_t n){ snprintf(p,n,"%sdynamic_vertex_input_on.txt",g_cachedir); }
/* device.c, auto, once the GPU is known: 1 = use it */
int snxvk_dyn_vi_file(u32 vendor, u32 device, u32 driver){
  char p[1100], l[160]=""; dyn_vi_path(p,sizeof p); FILE* f=fopen(p,"rb"); if(!f) return 0;
  if(!fgets(l,sizeof l,f)) l[0]=0;
  fclose(f);
  unsigned v=0, d=0, r=0;
  if(sscanf(l,"vendor=%x device=%x driver=%x",&v,&d,&r)==3 && v==vendor && d==device && r==driver){
    LOG("vulkan_native: dynamic vertex input on (this GPU lost the device without it: %s)\n",p); return 1; }
  int gone= remove(p)==0;
  LOG("vulkan_native: %s is from another GPU or driver version: %s\n",p,gone? "removed, dynamic vertex input stays automatic" : "ignored (it could not be removed)"); return 0; }
/* device.c: the device was lost early with dynamic vertex input left off by auto (AMD): the next start uses it.
   Called on the way to fatal(): only a small file write */
void snxvk_dyn_vi_failed(u32 vendor, u32 device, u32 driver){
  char p[1100]; dyn_vi_path(p,sizeof p); FILE* f=fopen(p,"wb");
  if(f){ fprintf(f,"vendor=%04x device=%04x driver=%08x\n",vendor,device,driver);
    fputs("Native Vulkan lost the GPU device without dynamic vertex input: it is used from the next start on, with this GPU and driver version.\n",f); fclose(f); }
  LOG("vulkan_native: the device was lost without dynamic vertex input: the next start uses it (%s)\n",p); }
/* device.c: lost early with it on because of that file: it didn't help, back to automatic */
void snxvk_dyn_vi_undo(void){ char p[1100]; dyn_vi_path(p,sizeof p); int gone= remove(p)==0;
  LOG("vulkan_native: the device was lost with dynamic vertex input on too: %s %s\n",p,gone? "removed, the next start chooses by itself" : "could not be removed"); }

/* gpu_lost.txt: this GPU with this driver lost the device: the next starts put a GPU marker before every draw, so that
   another loss names the draw (device.c vk_ck_report). The first line counts the starts left; another GPU or driver
   version, or the last start, removes the file */
enum { LOST_STARTS=5 };
static void lost_path(char* p, size_t n){ snprintf(p,n,"%sgpu_lost.txt",g_cachedir); }
static int lost_put(const char* p, u32 vendor, u32 device, u32 driver, int left){
  FILE* f=fopen(p,"wb"); if(!f) return 0;
  fprintf(f,"vendor=%04x device=%04x driver=%08x starts=%d\n",vendor,device,driver,left);
  fputs("Native Vulkan lost the GPU device: that many more starts mark every draw, so the log of another loss names it.\n",f);
  return fclose(f)==0; }
/* device.c, the markers' start: 1 = mark every draw */
int snxvk_lost_starts(u32 vendor, u32 device, u32 driver){
  char p[1100], l[160]=""; lost_path(p,sizeof p); FILE* f=fopen(p,"rb"); if(!f) return 0;
  if(!fgets(l,sizeof l,f)) l[0]=0;
  fclose(f);
  unsigned v=0, d=0, r=0; int left=0;
  if(sscanf(l,"vendor=%x device=%x driver=%x starts=%d",&v,&d,&r,&left)!=4 || v!=vendor || d!=device || r!=driver || left<=0){ remove(p); return 0; }
  if(left==1 || !lost_put(p,vendor,device,driver,left-1)) remove(p);
  LOG("vulkan_native: the GPU device was lost lately: every draw gets a marker (this start and %d more)\n",left-1); return 1; }
/* device.c, on the way to fatal(): only a small file write */
void snxvk_lost_write(u32 vendor, u32 device, u32 driver){ char p[1100]; lost_path(p,sizeof p); lost_put(p,vendor,device,driver,LOST_STARTS); }

void snxvk_gpu_init(void){ if(g_snxvk_want) snxv_gpu_init(); }

/* tests: SWR_VK_TEST_LOST=N[:gpu|rec|release|guest]: the device is taken as lost at submission N, by that kind of thread, in the
   first SWR_VK_TEST_LOST_STARTS (1) starts, counted in vulkan_native/test_lost.txt: the start after it then goes on */
extern int snxv_g_vk_test_lost; extern void snxv_vk_test_lost(int where, u64 n); extern u64 snxv_vk_last_submit(void);
static u64 g_tl_at; static int g_tl_n; static volatile int g_tl_fired;
static void test_lost_init(void){
  const char* e=getenv("SWR_VK_TEST_LOST"); if(!e) return;
  static const char* const W[]={"gpu","rec","release","guest"}; const char* w=strchr(e,':'); int where=1;
  for(int i=0;w && i<4;i++) if(!strcmp(w+1,W[i])) where=i+1;
  char p[1100]; snprintf(p,sizeof p,"%stest_lost.txt",g_cachedir); FILE* f=fopen(p,"rb"); if(f){ if(fscanf(f,"%d",&g_tl_n)!=1) g_tl_n=0; fclose(f); }
  const char* s=getenv("SWR_VK_TEST_LOST_STARTS"); if(g_tl_n>=(s? atoi(s) : 1)){ LOG("vulkan_native: TEST: no made-up loss in this start (%d before)\n",g_tl_n); return; }
  g_tl_at=strtoull(e,NULL,10); snxv_g_vk_test_lost=where; }
int snxvk_test_lost_now(u64 n){
  if(n<g_tl_at || g_tl_fired) return 0;
  g_tl_fired=1; char p[1100]; snprintf(p,sizeof p,"%stest_lost.txt",g_cachedir); FILE* f=fopen(p,"wb"); if(f){ fprintf(f,"%d\n",g_tl_n+1); fclose(f); }
  return 1; }

/* Vulkan can't start: OpenGL instead, but not without a word where that means AMD's OpenGL driver, which crashes for many
   players: backend_vk_failed asks there, and ends the game unless the player wants OpenGL this time */
static int use_opengl(const char* why){
  extern int g_ww_ok;
#ifdef _WIN32
  { extern int backend_vk_failed(const char* why); if(!backend_vk_failed(why)) return 0; }
#endif
  WARN("vulkan_native: %s: using OpenGL\n",why);
  /* the guest memory was set up with write tracking for Vulkan; OpenGL would scan it on every submit (measured 19 FPS,
     GPU thread 98% busy) - it runs without, as when OpenGL is chosen */
  g_ww_ok=0; return 0; }
/* the start itself: tried again for some seconds when this copy was started again after a lost device (the driver may still
   be resetting), and shortly where OpenGL would be AMD's */
static int vk_try_start(void){
  extern int g_again, snxv_vk_init_undo(void); u64 lim= g_again==2? 10000000000ull : 0, t0=plat_ns();
#ifdef _WIN32
  { extern int backend_gpu_amd(void); if(!lim && backend_gpu_amd()) lim=3000000000ull; }
#endif
  for(int n=1;;n++){
    if(SNXR_START()){ if(n>1) LOG("vulkan_native: started at try %d, after %.1f s\n",n,(plat_ns()-t0)/1e9); return 1; }
    if(plat_ns()-t0>=lim || !snxv_vk_init_undo()) return 0;
    if(n==1) WARN("vulkan_native: Vulkan could not start: trying again for %d s\n",(int)(lim/1000000000ull));
    plat_sleep_ns(500000000); } }

/* the window is up (backend_win32): start Vulkan; 0 = it can't, the caller falls back to OpenGL */
int snxvk_start(void){
  if(!g_snxvk_want) return 0;
  extern int g_ww_ok;
  if(!g_ww_ok) return use_opengl("guest memory has no write tracking");
  path_in(g_cachedir,sizeof g_cachedir,SP_CACHE,g_exedir,"vulkan_native/"); plat_mkdir(g_cachedir);   /* paths.inc */
  snprintf(g_shipdir,sizeof g_shipdir,"%svulkan_native/",g_exedir);   /* the program's own lists stay next to it */
  { extern int g_opt_vsync; snxvk_opt_vsync=g_opt_vsync; }
  if((g_dyn_vi[0]=='0' || g_dyn_vi[0]=='1') && !getenv("SWR_VK_DYN_VI")) plat_setenv("SWR_VK_DYN_VI",g_dyn_vi[0]=='1'? "1" : "0");   /* else auto: device.c, with snxvk_dyn_vi_file */
  if(g_vcap[0]>='0' && g_vcap[0]<='2' && !getenv("SWR_VK_VERTEX_CAPTURE")){ char v[2]={g_vcap[0],0}; plat_setenv("SWR_VK_VERTEX_CAPTURE",v); }
  { /* our .ini into their g_settings (swr_settings.c). Their recording thread records the frame's commands. HDR
       output's present pass goes through the thread's ring like FXAA's (hdr.c), and NVIDIA's DLSS calls too (dlss.c
       vk_rec_call), so it stays on with them */
    extern void snxv_swr_settings_set(float resolution, int shadows, int vsync, int anisotropy, int recording_thread);
    extern float g_opt_resf; extern int g_opt_shadows, g_opt_aniso;
    extern int reshade_vk_layer_installed(void);   /* TAA and AO go through the thread's ring (dlss.c); ReShade's layer keeps it off */
    int rs= reshade_vk_layer_installed();
    int rec= !rs &&   /* ray-traced AO turns it off too, once the device says it runs (record.c) */
      !getenv("SWR_SNXVK_NO_RECORD_THREAD") && g_ini_rec;
    snxv_swr_settings_set(g_opt_resf,g_opt_shadows,snxvk_opt_vsync,g_opt_aniso,rec);
    { extern void snxv_swr_settings_quality(int,int); extern int g_opt_shadow_res, g_opt_bloom_hq; snxv_swr_settings_quality(g_opt_shadow_res,g_opt_bloom_hq); }
    LOG("vulkan_native: command recording thread %s\n",rec? "on" : !g_ini_rec? "off (vk_recording_thread=0)" : rs? "off (ReShade's Vulkan layer is installed: the depth copy records directly)" : "off");
    if(!g_ini_markers && !getenv("SWR_VK_NO_MARKERS")){ plat_setenv("SWR_VK_NO_MARKERS","1"); LOG("vulkan_native: GPU markers off (vk_gpu_markers=0)\n"); }   /* device.c reads it */
    /* prebuild_shaders: the game's shaders translated in the background at start, and the pipeline recipes made from
       them (pipeline.c rc_merge); SWR_VK_NO_PREPARE=1 = off (tests) */
    { extern void snxv_swr_settings_prepare(int); extern int g_opt_prebuild;
      int prep= g_opt_prebuild && !getenv("SWR_VK_NO_PREPARE"); snxv_swr_settings_prepare(prep);
      if(prep) LOG("vulkan_native: the game's shaders are translated in the background, then the pipeline recipes made\n"); } }   /* FIFO only with forced_vsync=1, like the GL path: otherwise mailbox, paced by snxvk_present (FIFO at 144/240 FPS on a 239 Hz screen lost frames to vblank waits) */
  test_lost_init();
  if(!vk_try_start()) return use_opengl("the Vulkan 1.3 renderer could not start (see above)");
  g_snxvk_on=1;
  { extern int g_rt_supported; extern int snxv_vk_rtao_supported(void); g_rt_supported=snxv_vk_rtao_supported(); }   /* the F1 menu's ray-traced AO row */
  LOG("renderer: native Vulkan (ScarletNX renderer; shaders translated to SPIR-V)\n");
#if defined(SWR_SNXVK_V2) && defined(__linux__) && !defined(__ANDROID__)
  { extern void snxv_swr_r_refresh(void); snxv_swr_r_refresh(); }   /* a black picture at once: a Wayland window is not on screen before its first one, seconds later */
#endif
  return 1; }

void snxvk_submit(const void* entries, u32 n, u32 channel, u32 host_incs, u32 wait_id, u32 wait_val, u32 promised){
  if(snxv_g_vk_test_lost==4) snxv_vk_test_lost(4,snxv_vk_last_submit());
  snxv_gpu_submit(entries,n,channel,host_incs,wait_id,wait_val,promised); }
void snxvk_kick(void){ if(g_snxvk_on) snxv_gpu_kick(); }
void snxvk_channel_close(u32 id){ if(g_snxvk_on){ snxv_gpu_release_retire(id); snxv_gpu_channel_close(id); } }
/* GPU page table changes, for caches of what gmmu_translate returns (maxwell3d.c phys_dirty_since): gen moves at the
   start and end of every change, busy is nonzero while one runs */
#ifndef _WIN32
#define LONG64 long long
#define LONG int
#define InterlockedIncrement(p) __sync_add_and_fetch(p,1)
#define InterlockedIncrement64(p) __sync_add_and_fetch(p,1)
#define InterlockedDecrement(p) __sync_sub_and_fetch(p,1)
#endif
volatile LONG64 snxvk_gmmu_gen; volatile LONG snxvk_gmmu_busy;
void snxvk_map_begin(u64 gva, u64 size){ InterlockedIncrement(&snxvk_gmmu_busy); InterlockedIncrement64(&snxvk_gmmu_gen); if(g_snxvk_on && snxv_g_gpu_mapping_begin) snxv_g_gpu_mapping_begin(gva,size,0); }
void snxvk_map_end(u64 gva, u64 size){ InterlockedIncrement64(&snxvk_gmmu_gen); InterlockedDecrement(&snxvk_gmmu_busy); if(!g_snxvk_on) return; snxv_gpu_mem_written(gva,size); if(snxv_g_gpu_mapping_end) snxv_g_gpu_mapping_end(); }
void snxvk_cpu_map_begin(u64 addr, u64 size){ if(g_snxvk_on && snxv_g_gpu_mapping_begin) snxv_g_gpu_mapping_begin(addr,size,1); }
void snxvk_cpu_map_end(u64 addr, u64 size, int changed){ if(!g_snxvk_on) return; if(snxv_g_gpu_mapping_end) snxv_g_gpu_mapping_end(); if(changed) snxv_gpu_mem_changed(addr,size); }
/* frame pacing, as our GL presentation thread does it (glq.c e_swap): the present waits for its deadline, so images
   reach the swapchain on an even cadence instead of whenever the game thread finishes (measured 12-20 ms spread
   without it, against 16.7 ms on GL). A frame more than half a period late starts a new cadence. vi_show_buffer's own
   limiter is skipped while this runs (it slept after the present, which left the present itself uneven) */
static void wait_deadline(u64 deadline){
  u64 now=plat_ns(); if(now>=deadline) return;
  if(deadline-now>500000ull) plat_sleep_ns((i64)(deadline-now-500000ull));
  while(plat_ns()<deadline) __builtin_ia32_pause(); }
/* performance.txt for native Vulkan, as gpu_gl.c's for OpenGL (players' reports carry it). The present only counts; the text
   is made on the frontend loop every 5 seconds and written on the log's thread (plat_awrite) */
static volatile u64 g_vp_n, g_vp_max, g_vp_slow_n; static volatile u32 g_vp_slow[16];   /* presents; slowest frame of the interval; frames over 50 ms and the last 16 of them, ms */
static void vp_count(u64 t){ static u64 last; u64 d= last? t-last : 0; last=t; g_vp_n++;
  if(d>g_vp_max) g_vp_max=d;
  if(d>50000000ull){ g_vp_slow[g_vp_slow_n&15]=(u32)(d/1000000); g_vp_slow_n++; } }
static void vp_report(void){
  static u64 t_start, l_now, l_n, l_slow, l_cpu, lc[6]; u64 now=plat_ns(); if(l_now && now-l_now<5000000000ull) return;
  extern void snxv_swr_vk_counts(u64*), snxv_swr_vk_gpu_text(char*,size_t); extern int plat_thread_cpu_text(char* out, int cap, u64 now, int prime);   /* rt.h */
  extern float snxvk_render_scale(void); extern int g_opt_fps;
  static char b[16384]; int o=0; u64 c[6]; snxv_swr_vk_counts(c); u64 n=g_vp_n, slow=g_vp_slow_n, mx=g_vp_max, cpu=plat_process_cpu_ns(); g_vp_max=0;
  char path[1200]; snprintf(path,sizeof path,"%sperformance.txt",path_cwd(SP_LOGS)); int first= !l_now;
  if(first){ extern int plat_ncpu(void); char g[400]; snxv_swr_vk_gpu_text(g,sizeof g); t_start=now;
    o=snprintf(b,sizeof b,"SwitchRecomp - performance (each line = last few seconds). CPU: %d logical processors. Renderer: Native Vulkan. GPU: %s\n"
      " sec |  FPS | slowest frame ms | frames over 50 ms | process CPU (logical-core equivalents) | draws/frame | pipelines made (ms waited for) | shaders translated (ms) | ms in GPU waits\n",plat_ncpu(),g); }
  else { double dt=(double)(now-l_now); u64 fr=n-l_n, sl=slow-l_slow;
    o=snprintf(b,sizeof b,"%4llu | %4.1f | %5.0f | %3llu | %.3f core equivalents | %6llu | %4llu (%llu) | %4llu (%llu) | %llu\n      frame cap: active fps_limit=%d, resolution %.2fx, presents=%llu in %.3f seconds\n",
      (unsigned long long)((now-t_start)/1000000000ull),fr*1e9/dt,mx/1e6,(unsigned long long)sl,(cpu-l_cpu)/dt,(unsigned long long)(fr? (c[4]-lc[4])/fr : 0),
      (unsigned long long)(c[0]-lc[0]),(unsigned long long)(c[1]-lc[1]),(unsigned long long)(c[2]-lc[2]),(unsigned long long)(c[3]-lc[3]),(unsigned long long)(c[5]-lc[5]),
      g_opt_fps,snxvk_render_scale(),(unsigned long long)fr,dt/1e9);
    if(sl){ u64 k= sl>16? 16 : sl; o+=snprintf(b+o,sizeof b-o,"      slow frames (ms):"); for(u64 i=slow-k;i<slow;i++) o+=snprintf(b+o,sizeof b-o," %u",g_vp_slow[i&15]); o+=snprintf(b+o,sizeof b-o,"\n"); } }
  o+=plat_thread_cpu_text(b+o,(int)sizeof b-o,now,first);
  plat_awrite(path,b,(size_t)o,!first);
  l_now=now; l_n=n; l_slow=slow; l_cpu=cpu; memcpy(lc,c,sizeof lc); }
int snxvk_pacing(void){ extern int g_opt_fps; static int off=-1; if(off<0) off=getenv("SWR_SNXVK_NO_PACING")!=NULL;
  return g_snxvk_on && !off && (g_opt_fps==1 || (g_opt_fps>=30 && g_opt_fps<=240)); }   /* 30 and 40: battery caps (#39) */
void snxvk_present(u64 a, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt){
  { extern int g_opt_vsync; extern void snxv_swr_settings_vsync(int); static int was=-1;   /* forced_vsync applies live: renderer.c show makes a new swapchain */
    if(was!=g_opt_vsync){ was=g_opt_vsync; snxvk_opt_vsync=was; snxv_swr_settings_vsync(was); } }
  /* the game's crop from QueueBuffer (svc_vi.c): handheld Dread draws 1280x720 into a 1600x900 buffer. Passing none
     showed the whole buffer, the picture in the top-left 80% of the screen (2026-10-29) */
  extern volatile i32 g_vi_crop[4]; i32 crop[4]; for(int i=0;i<4;i++) crop[i]=g_vi_crop[i];
  static u64 st_n, st_wait, st_pres, st_gap, last_out;   /* SWR_SNXVK_TRACE: averages every 600 presents */
  u64 t_in=plat_ns(), t_w=t_in;
  if(snxvk_pacing()){ extern volatile int g_pace_fps; static u64 deadline; int pf=g_pace_fps;   /* g_opt_fps, or 60 during slow motion */
    extern u64 pace_period_ns(int); u64 per= pace_period_ns(pf);   /* 30: cinematics (main.c pace_update); 60: the screen's exact rate */
    u64 next=deadline+per; if(deadline) wait_deadline(next);
    u64 now=plat_ns(); t_w=now; deadline= deadline && (i64)(now-next)<(i64)(per/2)? next : now; }
  { static u64 last_in; u64 t0=plat_ns(); SNXR_PRESENT(a,w,h,pitch,layout,bhl,fmt,crop,0); u64 t1=plat_ns(); vp_count(t1);
    { static FILE* pf; static int pc; static u64 pn, pl;   /* SWR_TRACE_PRESENTS: as glq.c's, the time between present calls */
      if(!pc){ pc=1; const char* e=getenv("SWR_TRACE_PRESENTS"); if(e && *e){ pf=fopen(e,"w"); if(pf) fprintf(pf,"swap_index,interval_ms,guest_present_count,completed_ns\n"); } }
      if(pf){ extern int g_frames; fprintf(pf,"%llu,%.3f,%d,%llu\n",(unsigned long long)pn++,pl? (t1-pl)/1e6 : 0.0,g_frames,(unsigned long long)t1); pl=t1; if(pn%600==0) fflush(pf); } }
    static int tr=-1; if(tr<0) tr=getenv("SWR_SNXVK_TRACE")!=NULL;
    if(t1-t0>250000000ull) LOG("vulkan_native: present_buffer took %.0f ms\n",(t1-t0)/1e6);
    if(tr && last_in && (t0-last_in>30000000ull || t1-t0>12000000ull)) LOG("vulkan_native: slow frame: game arrived %.1f ms after the last present, present took %.1f ms\n",(t0-last_in)/1e6,(t1-t0)/1e6);
    if(tr && last_out){ st_n++; st_wait+=t_w-t_in; st_pres+=t1-t0; st_gap+=t_in-last_out;
      if(st_n==600){ LOG("vulkan_native: per frame: game work %.2f ms, deadline wait %.2f ms, present call %.2f ms\n",st_gap/6e8,st_wait/6e8,st_pres/6e8); st_n=st_wait=st_pres=st_gap=0; } }
    last_out=t1; last_in=t1; } }
u64 snxvk_screenshot(const char* path){ return g_snxvk_on? SNXR_SCREENSHOT(path) : 0; }
/* F8 (backend_win32.c, backend_linux.c) and F7, which only the OpenGL path answered (gpu_gl.c): the frame is read back and
   its PNG written on a thread of their own */
static volatile int g_vk_shot_busy;
static void vk_shot_thread(void* a){ (void)a; extern u8* snxv_swr_vk_shot(u32*,u32*); extern void shot8_png(u8*,int,int);
  u32 w=0, h=0; u8* px=snxv_swr_vk_shot(&w,&h);
  if(px) shot8_png(px,(int)w,(int)h); else WARN("F8 screenshot: no picture to save\n");
  g_vk_shot_busy=0; }
static void vk_hotkeys(void){
  extern volatile int g_shot8_req; if(!g_snxvk_on) return;
  if(g_shot8_req && !g_vk_shot_busy){ g_shot8_req=0; g_vk_shot_busy=1; if(plat_thread(vk_shot_thread,NULL,4u<<20)) g_vk_shot_busy=0; }
#ifdef _WIN32
  extern volatile int g_rec_toggle;
  if(g_rec_toggle){ g_rec_toggle=0; extern void ov_notice(const char*,float); LOG("F7: video recording needs renderer=opengl\n"); ov_notice("Video recording (F7) needs the OpenGL renderer",5); }
#endif
}
int snxvk_hdr_on(void){ extern int snxv_g_vk_sc_hdr; return g_snxvk_on && snxv_g_vk_sc_hdr!=0; }   /* hdr.c g_vk_sc_hdr: the swapchain is an HDR one */
float snxvk_render_scale(void){ extern float snxv_g_vk_scale; return snxv_g_vk_scale; }   /* surface.c g_vk_scale */
void snxvk_tick(int tick){   /* frontend loop, 60 Hz */
  vk_hotkeys();
  if(!g_snxvk_on) return;
  vp_report();
  if(tick%300==0) SNXR_SAVE(0); }   /* it writes after a quiet stretch */
void snxvk_exit(void){ if(g_snxvk_on) SNXR_SAVE(1); }
/* aspect=window wrote the game's base render size after the renderer started (loader.c): its resolution cap again */
extern void snxv_swr_vk_res_recap(void);
void snxvk_res_recap(void){ if(g_snxvk_on) snxv_swr_vk_res_recap(); }
void snxvk_crash_note(void){ extern void snxv_vk_rec_crash_note(void), snxv_vk_features_log(void); if(g_snxvk_on){ snxv_vk_features_log(); snxv_vk_rec_crash_note(); } }   /* main.c crash_report: what was on, and the recording thread's last Vulkan calls (#131) */
/* main.c watchdog_thread: what the GPU thread waits for and how many submissions the GPU has finished (gpu.c) */
void snxvk_stall_note(void){ extern void snxv_gpu_report_stall(void); if(g_snxvk_on) snxv_gpu_report_stall(); }

#else   /* built without the library: the option is ignored */
void snxvk_ini_dyn_vi(const char* v){ (void)v; }
void snxvk_ini_vertex_capture(const char* v){ (void)v; }
void snxvk_ini_switch(const char* k, const char* v){ (void)k; (void)v; }
void snxvk_ini(const char* v){ if(!strcmp(v,"vulkan_native")) WARN("renderer=vulkan_native: this build has no native Vulkan renderer (runtime/snxvk/libsnxvk.a): using OpenGL\n"); }
void snxvk_gpu_init(void){}
void snxvk_res_recap(void){}
int snxvk_start(void){ return 0; }
void snxvk_submit(const void* e, u32 n, u32 c, u32 i, u32 wi, u32 wv, u32 p){ (void)e;(void)n;(void)c;(void)i;(void)wi;(void)wv;(void)p; }
void snxvk_kick(void){}
void snxvk_channel_close(u32 id){ (void)id; }
void snxvk_map_begin(u64 g, u64 s){ (void)g;(void)s; }
void snxvk_map_end(u64 g, u64 s){ (void)g;(void)s; }
void snxvk_cpu_map_begin(u64 a, u64 s){ (void)a;(void)s; }
void snxvk_cpu_map_end(u64 a, u64 s, int c){ (void)a;(void)s;(void)c; }
void snxvk_present(u64 a, u32 w, u32 h, u32 p, u32 l, u32 b, u32 f){ (void)a;(void)w;(void)h;(void)p;(void)l;(void)b;(void)f; }
int snxvk_pacing(void){ return 0; }
u64 snxvk_screenshot(const char* p){ (void)p; return 0; }
int snxvk_hdr_on(void){ return 0; }
float snxvk_render_scale(void){ return 1.0f; }
void snxvk_tick(int t){ (void)t; }
void snxvk_exit(void){}
void snxvk_crash_note(void){}
void snxvk_stall_note(void){}
#endif

/* ---- also without the library: OpenGL shows HDR through vk_present.inc */
#if defined(_WIN32)
#include <windows.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#endif
/* HDR output (snxvk hdr.c): what the window's display does, looked up again at every swapchain creation (the window
   may have moved to another display, or Windows HDR been switched): *on = Windows HDR ("Use HDR") is on for it,
   *peak = its peak brightness in nits (DXGI, Windows 10 1803+), *sdr = Windows' "SDR content brightness" for it in nits
   (what other SDR programs show white at). 0 = unknown. Returns 0 when nothing could be read (then the swapchain
   formats decide). dxgi.dll is loaded here, so the EXE doesn't import it */
#if !defined(_WIN32)
#if !defined(__linux__) || defined(__ANDROID__)
int backend_hdr_display(int* on, int* peak, int* sdr){ *on=*peak=*sdr=0; return 0; }   /* backend_linux.c has the Linux one */
#endif
#else
#if !defined(__TINYC__)
#define COBJMACROS
#include <dxgi1_6.h>
#endif
typedef struct { UINT32 type, size; LUID adapter; UINT32 id; } HdrDcHead;          /* DISPLAYCONFIG_DEVICE_INFO_HEADER */
typedef struct { HdrDcHead h; UINT32 flags; UINT32 enc; UINT32 bpc; } HdrDcColor;  /* ..._GET_ADVANCED_COLOR_INFO (9) */
typedef struct { HdrDcHead h; ULONG white; } HdrDcWhite;                             /* ..._GET_SDR_WHITE_LEVEL (11) */
typedef struct { HdrDcHead h; WCHAR gdi[32]; } HdrDcSource;                          /* ..._GET_SOURCE_NAME (1) */
/* Windows' own view of the monitor: advanced colour on, SDR white level (1000 = 80 nits) */
static int hdr_displayconfig(HMONITOR mon, int* on, int* sdr){
  MONITORINFOEXW mi; mi.cbSize=sizeof mi; if(!mon || !GetMonitorInfoW(mon,(MONITORINFO*)&mi)) return 0;
  HMODULE u=GetModuleHandleA("user32.dll"); if(!u) return 0;
  typedef LONG (WINAPI *GB)(UINT32,UINT32*,UINT32*); typedef LONG (WINAPI *QD)(UINT32,UINT32*,void*,UINT32*,void*,void*);
  typedef LONG (WINAPI *GI)(void*);
  GB gb=(GB)(void*)GetProcAddress(u,"GetDisplayConfigBufferSizes"); QD qd=(QD)(void*)GetProcAddress(u,"QueryDisplayConfig");
  GI gi=(GI)(void*)GetProcAddress(u,"DisplayConfigGetDeviceInfo"); if(!gb || !qd || !gi) return 0;
  UINT32 np=0, nm=0; if(gb(2 /* QDC_ONLY_ACTIVE_PATHS */,&np,&nm) || !np) return 0;
  /* DISPLAYCONFIG_PATH_INFO is 72 bytes, DISPLAYCONFIG_MODE_INFO 64: sourceInfo {LUID adapter, UINT32 id, ...} at 0,
     targetInfo {LUID adapter, UINT32 id, ...} at 20 */
  unsigned char* pa=calloc(np,72); unsigned char* mo=calloc(nm?nm:1,64); int found=0;
  if(pa && mo && !qd(2,&np,pa,&nm,mo,NULL)){
    for(UINT32 i=0;i<np && !found;i++){
      unsigned char* p=pa+72*i;
      HdrDcSource sn; memset(&sn,0,sizeof sn); sn.h.type=1; sn.h.size=sizeof sn; memcpy(&sn.h.adapter,p,8); memcpy(&sn.h.id,p+8,4);
      if(gi(&sn) || wcscmp(sn.gdi,mi.szDevice)) continue;
      found=1;
      HdrDcColor ac; memset(&ac,0,sizeof ac); ac.h.type=9; ac.h.size=sizeof ac; memcpy(&ac.h.adapter,p+20,8); memcpy(&ac.h.id,p+28,4);
      if(!gi(&ac)) *on= (ac.flags>>1)&1;   /* bit 0 supported, bit 1 enabled */
      HdrDcWhite wl; memset(&wl,0,sizeof wl); wl.h.type=11; wl.h.size=sizeof wl; memcpy(&wl.h.adapter,p+20,8); memcpy(&wl.h.id,p+28,4);
      if(!gi(&wl) && wl.white>=500 && wl.white<=20000) *sdr=(int)(wl.white*80/1000);
    }
  }
  free(pa); free(mo); return found; }
int backend_hdr_display(int* on, int* peak, int* sdr){
  *on=*peak=*sdr=0; int got=0;
  extern void* backend_window_monitor(void); HMONITOR want=(HMONITOR)backend_window_monitor();
#if !defined(__TINYC__)
  static const GUID iid_f1={0x770aae78,0xf26f,0x4dba,{0xa8,0x29,0x25,0x3c,0x83,0xd1,0xb3,0x87}};
  static const GUID iid_o6={0x068346e8,0xaaec,0x4b84,{0xad,0xd7,0x13,0x7f,0x51,0x3f,0x77,0xa1}};
  HMODULE m=LoadLibraryA("dxgi.dll");
  typedef HRESULT (WINAPI *CF)(REFIID,void**); CF cf= m? (CF)(void*)GetProcAddress(m,"CreateDXGIFactory1") : NULL;
  IDXGIFactory1* f=NULL;
  if(cf && SUCCEEDED(cf(&iid_f1,(void**)&f)) && f){
    IDXGIAdapter1* a; float best=0; int hdr=-1;
    for(UINT i=0; IDXGIFactory1_EnumAdapters1(f,i,&a)==S_OK; i++){
      IDXGIOutput* o;
      for(UINT j=0; IDXGIAdapter1_EnumOutputs(a,j,&o)==S_OK; j++){
        IDXGIOutput6* o6=NULL;
        if(SUCCEEDED(IDXGIOutput_QueryInterface(o,&iid_o6,(void**)&o6))){ DXGI_OUTPUT_DESC1 d;
          if(SUCCEEDED(IDXGIOutput6_GetDesc1(o6,&d)) && (!want || d.Monitor==want)){
            if(d.MaxLuminance>best) best=d.MaxLuminance;
            if(hdr<1) hdr= d.ColorSpace==DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020; }
          IDXGIOutput6_Release(o6); }
        IDXGIOutput_Release(o); }
      IDXGIAdapter1_Release(a); }
    IDXGIFactory1_Release(f);
    *peak=(int)(best+0.5f); if(hdr>=0){ *on=hdr; got=1; }
  }
#endif
  int on2=0; if(hdr_displayconfig(want,&on2,sdr)){ if(!got) *on=on2; got=1; }
  return got; }
#endif
