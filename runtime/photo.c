/* Photo mode and HUD options (#129 follow-up).

   Photo mode: one key (photo_key, F9) or controller button (photo_button) starts it while the game is being played (not
   in a menu); the in-game menu has a button for it too. The game holds still (its time scale, game object
   [[GOT 0x9CBF088]] +1700, the one its frame timer F_8085CB8 multiplies each step by, is kept at 1e-4: the game goes on
   drawing frames, so the free camera can move, but a minute of photo mode is 6 ms of game time). The free camera
   (code_014.c swr_freecam, cheats.c freecam_tick) moves the view; the game gets no buttons. In photo mode:
     left stick: move the camera   right stick: turn it   ZR / ZL: forward / back   hold R: faster, hold L: slower
     A: screenshot (PNG at the render resolution, <data>/screenshots/)   Y: HUD on/off   X: camera back to the start
     B, the photo key or button again: leave (the camera, the HUD and the game's time come back)
   The keyboard drives the same buttons through keyboard_map; Esc leaves.
   Held for Adjust HDR (photo_hold, the in-game menu's HDR panel): the same hold of the game's time, but the camera stays
   where the game has it (no stick moves it: the menu has the controls), the HUD shows (its brightness is one of the
   settings) and there is no controls bar; closing the panel or the menu lets the game go on. In a game menu or on a
   loading screen, where photo mode can't start, and in a cutscene (its clock is the music's: it would run on, muted) the
   panel opens without the hold.

   HUD: the game draws its HUD (and its menus) with the programs in romfs system/shd/shader_hud_nx.bshdat, the minimap
   with pp_minimap_nx and mp_vcminimaproom. A draw whose fragment program is one of them is skipped (gpu_gl.c
   r3d_draw_gl, snxvk render.c) while photo mode hides the HUD or while [Graphics] hud=0 and the game is not in a menu
   (swr_game_menu: title, file select, pause, map, dialogs). Programs are compared by their bytes once per shader object
   (the renderers keep the answer). One HUD program also copies the finished scene into the picture (1600x900 into
   1600x900 docked): a draw whose texture has the target's size is kept (swr_hud_copy), or the picture would freeze.
   The HUD's own layer (1280x720 docked) and its copy onto the picture are skipped. Test switches: SWR_HUD_MASK=bits
   (which programs to skip), SWR_HUD_TRACE=1 (the textures and targets of HUD-program draws).
   HUD size is not offered: the game places each HUD element itself (no single scale to change). */
#include "rt.h"
#include <time.h>
#include <math.h>

int g_opt_photo_mode;          /* [Gameplay] photo_mode: the key and button start photo mode (the menu's button always does) */
int g_opt_photo_key=120;       /* [Input] photo_key: a Windows key code, 120 = F9; 0 = none */
char g_opt_photo_button[16]="l3_r3";   /* [Input] photo_button: none | home | minus_plus | l3_r3 */
char g_photo_menu_sc[16]="home", g_photo_fz[16]="none";   /* menu_shortcut, freeze_button (main.c ini_apply): the same buttons do those instead */
int g_opt_hud=1;               /* [Graphics] hud: 0 = no HUD while playing (menus still show) */
volatile int g_hud_hide;       /* the renderers: skip HUD draws now */
volatile int g_photo_on;       /* photo mode is on */
static volatile int g_photo_req;   /* asked from another thread (key, menu): photo_tick acts on it */
static volatile int g_hold_req;    /* photo_hold: 1 hold the game for Adjust HDR, 2 let it go */
static volatile int g_hold;        /* photo mode is on for Adjust HDR (photo_hold): no camera, HUD shown */
static int g_hold_fz;              /* the game was frozen (#129) when Adjust HDR held it: frozen again when the hold ends */
static int g_photo_hud;        /* the HUD shown in photo mode (Y) */
static float g_saved_scale=1.0f;
volatile f32 g_photo_cam[7];   /* the photo controls this frame for cheats.c freecam_tick: lx ly rx ry fly reset, speed (R 1, L -1, 0 normal) */
static char g_flash[200]; static u64 g_flash_until;
/* texts with a number or a name in them are translated before they are put together; the others as they are drawn
   (ov.cpp sets it: ui::T. NULL in builds without the menu, which draw none of these) */
const char* (*g_ui_tr)(const char* en);
static const char* tr(const char* en){ return g_ui_tr? g_ui_tr(en) : en; }
static volatile u64 g_bar_t;   /* the controls show for 4 s after entering or a button */
/* FOV (D-pad up / down): the game patch in code_017.c (F_821CEE0) takes swr_photo_fov, a horizontal field of view in
   degrees, on the renderer's calls; 0 = the game's own (swr_game_hfov). Game code from before it has neither: no FOV */
static float g_fov;            /* 0 = the game's */
static volatile int g_fov_dir; /* D-pad up - down, from the last input poll */
static volatile f32 *g_fov_p, *g_hfov_p;
static volatile u32* g_pscale_p;   /* code_000.c swr_photo_scale: float bits the main loop uses instead of the game's scale, 0 = off */
static void fov_syms(void){ static int tried; if(tried) return; tried=1; extern void* g_code_mod;
  if(g_code_mod){ g_fov_p=(volatile f32*)plat_dl_sym(g_code_mod,"swr_photo_fov"); g_hfov_p=(volatile f32*)plat_dl_sym(g_code_mod,"swr_game_hfov"); }
  if(!g_fov_p || !g_hfov_p) g_fov_p=g_hfov_p=NULL;
  LOG("photo mode: FOV control %s\n",g_fov_p? "on" : "off (older game code)");
  /* the main loop's time scale (code_000.c F_8005D40): exact at any frame rate. Older game code: photo_frame alone */
  if(g_code_mod) g_pscale_p=(volatile u32*)plat_dl_sym(g_code_mod,"swr_photo_scale");
  LOG("photo mode: time hold %s\n",g_pscale_p? "in the main loop" : "per picture (older game code)"); }
/* bigger screenshots ([Graphics] photo_scale, D-pad left / right): 1, 2 or 4 times the render resolution. The resolution
   goes up for the shot (the game is held still and keeps drawing), the picture is taken once the renderer runs at the new
   size, then it comes back. The renderer may hold less than asked (its GPU limit): the file names the real size */
int g_opt_photo_scale=1;   /* [Graphics] photo_scale (Gameplay page) */
static volatile int g_shot_req;          /* A pressed (input thread): photo_tick takes it */
static int g_shot_k, g_shot_t, g_shot_same, g_shot_dyn; static float g_shot_resf, g_shot_from, g_shot_last;
static volatile int g_shot_busy;         /* the capture thread runs */

/* ---- the HUD's programs */
typedef struct { u32 len; u8* code; } HudProg;
static HudProg* g_hp; static int g_nhp; static int g_hp_state;   /* 0 not read, 1 read, -1 none */
extern int shader_program_check(const u8* code, u32 max_bytes, u32* out_len, int* type);
static int g_hcap;
static void hud_file(const char* name){
  extern char g_romfs_dir_override[1024]; char p[1300];
  if(g_romfs_dir_override[0]) snprintf(p,sizeof p,"%s/system/shd/%s",g_romfs_dir_override,name);
  else snprintf(p,sizeof p,"%sromfs/system/shd/%s",g_datadir,name);
  FILE* f=fopen(p,"rb"); if(!f){ LOG("hud: %s not found\n",p); return; }
  fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET); u8* b= n>0? malloc((size_t)n) : NULL;
  if(!b || fread(b,1,(size_t)n,f)!=(size_t)n){ fclose(f); free(b); return; } fclose(f);
  int n0=g_nhp;
  for(size_t o=0;o+128<=(size_t)n;o+=4){ u32 w0; memcpy(&w0,b+o,4); if(((w0>>5)&31)!=3 || ((w0&31)!=1 && (w0&31)!=2)) continue;
    u32 avail= (size_t)n-o>0x10000? 0x10000 : (u32)((size_t)n-o), len=0; int ty=0;
    if(!shader_program_check(b+o,avail,&len,&ty) || ty!=5 || len<0x60 || len>0x10000) continue;   /* fragment programs */
    if(g_nhp>=g_hcap){ g_hcap= g_hcap? g_hcap*2 : 32; g_hp=realloc(g_hp,g_hcap*sizeof *g_hp); }
    g_hp[g_nhp].len=len; g_hp[g_nhp].code=malloc(len); memcpy(g_hp[g_nhp].code,b+o,len); g_nhp++; o+=len-4; }
  free(b); LOG("hud: %s: programs %d-%d\n",name,n0,g_nhp-1); }
static void hud_load(void){
  g_hp_state=-1;
  hud_file("shader_hud_nx.bshdat"); hud_file("pp_minimap_nx.bshdat"); hud_file("mp_vcminimaproom.bshdat");
  g_hp_state= g_nhp? 1 : -1; }
/* 1 = this fragment program (avail bytes read from its guest address) is one of the HUD's. Once per shader object
   (the renderers keep the answer) */
int swr_hud_code(const u8* code, u32 avail){
  if(!g_hp_state) hud_load();
  if(g_hp_state<0 || !code) return 0;
  static int mask=-1, seen; if(mask<0){ const char* e=getenv("SWR_HUD_MASK"); mask= e&&*e? (int)strtol(e,0,0) : 0x7fffffff; }   /* test: which programs */
  for(int i=0;i<g_nhp;i++) if(g_hp[i].len<=avail && !memcmp(code,g_hp[i].code,g_hp[i].len)){
    if(i<31 && !(seen&(1<<i))){ seen|=1<<i; LOG("hud: program %d (%u bytes) in use\n",i,g_hp[i].len); }
    return (mask>>(i<31? i : 30))&1; }
  return 0; }

/* which HUD program this is, -1 none (mirror mode; SWR_TRACE_SCENEDRAWS) */
int swr_hud_index(const u8* code, u32 avail){
  if(!g_hp_state) hud_load();
  if(g_hp_state<0 || !code) return -1;
  for(int i=0;i<g_nhp;i++) if(g_hp[i].len<=avail && !memcmp(code,g_hp[i].code,g_hp[i].len)) return i;
  return -1; }

/* 1 = a draw with a HUD program that copies the picture into the target instead (the game's last copy of the scene
   shares a program with the HUD panels): its texture has the target's size. r = the 3D engine's
   registers, tic = the header of one of the draw's fragment textures */
int swr_hud_copy(const u32* r, const u32* tic){
  u64 w=(tic[4]&0xFFFF)+1, h=(tic[5]&0xFFFF)+1, rw=r[0x202], rh=r[0x203];
  { static int tr=-1, n; if(tr<0) tr=getenv("SWR_HUD_TRACE")!=NULL;
    static u64 seen[64]; u64 k=(w<<48)^(h<<32)^(rw<<16)^rh^((u64)(tic[0]&0x7FFFF)<<40); int f=0; for(int q=0;q<n;q++) if(seen[q]==k) f=1;
    if(tr && !f && n<64){ seen[n++]=k; LOG("hud trace: tex %llux%llu fmt %x addr %x%08x | rt0 %llux%llu fmt %x addr %x%08x | rt count %u\n",(unsigned long long)w,(unsigned long long)h,
      tic[0]&0x7FFFF,tic[2]&0xFFFF,tic[1],(unsigned long long)rw,(unsigned long long)rh,r[0x204],r[0x200],r[0x201],r[0x487]&15); } }
  return rw && w==rw && h==rh; }   /* the HUD layer (1280x720 docked) is not: its copy onto the picture is skipped too */

/* ---- screenshot: the renderer's capture (PPM of the shown picture at the render resolution) to PNG */
typedef struct { char ppm[1200], png[1200]; } ShotJob;
static void put32(u8* p, u32 v){ p[0]=(u8)(v>>24); p[1]=(u8)(v>>16); p[2]=(u8)(v>>8); p[3]=(u8)v; }
static u32 crc32b(u32 c, const u8* d, size_t n){ static u32 t[256]; static int init;
  if(!init){ for(u32 i=0;i<256;i++){ u32 x=i; for(int k=0;k<8;k++) x= (x&1)? 0xEDB88320u^(x>>1) : x>>1; t[i]=x; } init=1; }
  c=~c; for(size_t i=0;i<n;i++) c=t[(c^d[i])&255]^(c>>8); return ~c; }
static void chunk(FILE* f, const char* ty, const u8* d, u32 n){ u8 h[8]; put32(h,n); memcpy(h+4,ty,4); fwrite(h,1,8,f); if(n) fwrite(d,1,n,f);
  u32 c=crc32b(0,(const u8*)ty,4); c=crc32b(c,d,n); u8 cc[4]; put32(cc,c); fwrite(cc,1,4,f); }
static void* zlib_sym(const char* n){ static void* z; static int tried;
  if(!tried){ tried=1; z=plat_dl_open(
#ifdef _WIN32
    "zlib1.dll"
#else
    "libz.so.1"
#endif
    ); }
  return z? plat_dl_sym(z,n) : NULL; }
static void shot_thread(void* a){
  ShotJob* j=(ShotJob*)a; FILE* f=fopen(j->ppm,"rb"); int w=0,h=0,mx=0; u8* raw=NULL; size_t rn=0;
  if(f && fscanf(f,"P6 %d %d %d",&w,&h,&mx)==3 && w>0 && h>0 && w<=16384 && h<=16384 && mx==255){ fgetc(f);
    size_t row=(size_t)w*3+1; rn=row*h; raw=malloc(rn);
    if(raw) for(int y=0;y<h;y++){ raw[(size_t)y*row]=0; if(fread(raw+(size_t)y*row+1,1,(size_t)w*3,f)!=(size_t)w*3){ free(raw); raw=NULL; break; } } }
  if(f) fclose(f);
  remove(j->ppm);
  if(!raw){ WARN("photo mode: the screenshot could not be read back\n"); snprintf(g_flash,sizeof g_flash,"The screenshot failed"); g_flash_until=plat_ns()+3000000000ull; free(j); return; }
  /* Sub filter rows (smaller with deflate), then zlib's compress2 if it is there, else stored blocks */
  for(int y=0;y<h;y++){ u8* r=raw+(size_t)y*((size_t)w*3+1); r[0]=1; for(int x=w-1;x>0;x--){ for(int c=0;c<3;c++) r[1+x*3+c]=(u8)(r[1+x*3+c]-r[1+(x-1)*3+c]); } }
  int (*c2)(u8*,unsigned long*,const u8*,unsigned long,int)=(int(*)(u8*,unsigned long*,const u8*,unsigned long,int))zlib_sym("compress2");
  unsigned long (*bound)(unsigned long)=(unsigned long(*)(unsigned long))zlib_sym("compressBound");
  u8* z=NULL; unsigned long zn=0;
  if(c2 && bound){ zn=bound((unsigned long)rn); z=malloc(zn); if(z && c2(z,&zn,raw,(unsigned long)rn,6)!=0){ free(z); z=NULL; } }
  if(!z){ size_t nb=(rn+65534)/65535; z=malloc(2+rn+nb*5+4); size_t o=0; u32 A=1,B=0;
    if(z){ z[o++]=0x78; z[o++]=0x01;
      for(size_t i=0;i<rn;i+=65535){ size_t n=rn-i; if(n>65535) n=65535; z[o++]= (i+n>=rn)? 1 : 0; z[o++]=(u8)n; z[o++]=(u8)(n>>8); z[o++]=(u8)~n; z[o++]=(u8)(~n>>8);
        memcpy(z+o,raw+i,n); o+=n; for(size_t k=0;k<n;k++){ A=(A+raw[i+k])%65521u; B=(B+A)%65521u; } }
      put32(z+o,(B<<16)|A); o+=4; zn=(unsigned long)o; } }
  free(raw);
  FILE* g= z? fopen(j->png,"wb") : NULL;
  if(g){ static const u8 sig[8]={0x89,'P','N','G',13,10,26,10}; fwrite(sig,1,8,g);
    u8 ih[13]; put32(ih,(u32)w); put32(ih+4,(u32)h); ih[8]=8; ih[9]=2; ih[10]=ih[11]=ih[12]=0; chunk(g,"IHDR",ih,13);
    chunk(g,"IDAT",z,(u32)zn); chunk(g,"IEND",NULL,0); fclose(g);
    LOG("photo mode: screenshot %s (%dx%d)\n",j->png,w,h);
    const char* b=strrchr(j->png,'/'); snprintf(g_flash,sizeof g_flash,tr("Saved %s (%dx%d)"),b? b+1 : j->png,w,h); }
  else { WARN("photo mode: could not write %s\n",j->png); snprintf(g_flash,sizeof g_flash,"The screenshot could not be saved"); }
  g_flash_until=plat_ns()+3000000000ull;
  free(z); free(j); }
static void screenshot(void){
  extern u64 gpu_gl_screenshot(const char* path);
  ShotJob* j=calloc(1,sizeof *j); if(!j) return;
  char dir[1100]; snprintf(dir,sizeof dir,"%sscreenshots",g_datadir); plat_mkdir(dir);
  time_t tt=time(NULL); struct tm* tm=localtime(&tt); static int seq;
  char stem[1200]; snprintf(stem,sizeof stem,"%s/Metroid Dread %04d-%02d-%02d %02d-%02d-%02d-%d",dir,tm->tm_year+1900,tm->tm_mon+1,tm->tm_mday,
                            tm->tm_hour,tm->tm_min,tm->tm_sec,++seq);
  snprintf(j->ppm,sizeof j->ppm,"%s",stem); gpu_gl_screenshot(j->ppm);   /* writes <stem>.ppm */
  snprintf(j->ppm,sizeof j->ppm,"%s.ppm",stem); snprintf(j->png,sizeof j->png,"%s.png",stem);
  if(plat_thread(shot_thread,j,1u<<20)) shot_thread(j); }
/* the capture of a bigger shot off the frontend loop (it waits for the renderer to read the picture back) */
static void capture_thread(void* a){ (void)a; screenshot(); g_shot_busy=0; }
float photo_fov(void){ if(!g_fov_p) return -1.0f; return g_fov>0? g_fov : *g_hfov_p; }   /* the bar: -1 = no FOV control */
int photo_scale(void){ return g_opt_photo_scale; }
static void scale_step(int d){
  static const int K[3]={1,2,4}; int i=0; while(i<2 && K[i]!=g_opt_photo_scale) i++;
  i+=d; if(i<0) i=0; if(i>2) i=2; if(K[i]==g_opt_photo_scale) return;
  g_opt_photo_scale=K[i]; char v[4]; snprintf(v,sizeof v,"%d",K[i]); extern void ini_set(const char*,const char*); ini_set("photo_scale",v);
  LOG("photo mode: screenshots at %dx\n",K[i]); }
/* the resolution back after a bigger shot (or when photo mode is left during one) */
static int g_dyn_back;   /* ticks until dynamic resolution is on again: the fixed resolution first brings the scale back down */
static void shot_restore(void){ extern float g_opt_resf;
  if(!g_shot_k) return; g_opt_resf=g_shot_resf; g_shot_k=0; if(g_shot_dyn) g_dyn_back=10;
  LOG("photo mode: resolution x%.2f again\n",g_shot_resf); }
static void shot_tick(void){
  extern float g_opt_resf; extern int g_opt_resdyn; extern float gpu_render_scale(void);
  if(g_shot_req){ g_shot_req=0;
    if(!g_shot_k && !g_shot_busy){
      if(g_opt_photo_scale<=1){ g_shot_busy=1; if(plat_thread(capture_thread,NULL,1u<<20)) capture_thread(NULL); }
      else { g_shot_resf=g_opt_resf; g_shot_dyn=g_opt_resdyn || g_dyn_back>0; g_dyn_back=0; g_shot_from=gpu_render_scale(); g_shot_last=g_shot_from;
        float want=g_shot_from*(float)g_opt_photo_scale; if(want>9.6f) want=9.6f;
        g_opt_resdyn=0; g_opt_resf=want; g_shot_k=g_opt_photo_scale; g_shot_t=g_shot_same=0;
        snprintf(g_flash,sizeof g_flash,tr("Taking a %dx screenshot..."),g_shot_k); g_flash_until=plat_ns()+10000000000ull;
        LOG("photo mode: %dx screenshot: resolution x%.2f -> x%.2f\n",g_shot_k,g_shot_from,want); } } }
  if(g_dyn_back>0 && !--g_dyn_back){ g_opt_resdyn=1; g_shot_dyn=0; }
  if(!g_shot_k || g_shot_busy) return;
  if(g_shot_t<0){ shot_restore(); return; }   /* the capture is done */
  g_shot_t++; float s=gpu_render_scale();
  if(s==g_shot_last) g_shot_same++; else g_shot_same=0; g_shot_last=s;
  /* at the new size for 6 ticks (a few frames drawn at it), or the renderer holds no more than before, or 3 s */
  if((s!=g_shot_from && g_shot_same>=6) || (s==g_shot_from && g_shot_t>=30) || g_shot_t>180){
    LOG("photo mode: capturing at x%.2f after %d ticks\n",s,g_shot_t);
    g_shot_t=-1; g_shot_busy=1; if(plat_thread(capture_thread,NULL,1u<<20)) capture_thread(NULL); } }

/* ---- the game's time scale */
static u64 game_obj(void){ u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0; return o<(1ull<<40)? o : 0; }
static void set_scale(float s){ u64 o=game_obj(); if(o){ u32 v; memcpy(&v,&s,4); *(volatile u32*)GP(o+1700)=v; } }
static float get_scale(void){ u64 o=game_obj(); float s=1.0f; if(o){ u32 v=*(volatile u32*)GP(o+1700); memcpy(&s,&v,4); } return s; }

void photo_toggle(const char* by){ g_photo_req=1; LOG("photo mode: %s asked (%s)\n",g_photo_on? "leave" : "start",by? by : "?"); }
int photo_active(void){ return g_photo_on && !g_hold; }   /* photo mode as the player started it (not Adjust HDR's hold) */
void photo_hold(int on){ g_hold_req= on? 1 : 2; if(on) LOG("photo mode: Adjust HDR asked for the hold\n"); }   /* its end is logged where it ends (photo_tick) */
const char* photo_flash(void){ return g_flash_until && plat_ns()<g_flash_until? g_flash : NULL; }
int photo_hud_shown(void){ return g_photo_hud; }
int photo_bar(void){ return g_photo_on && !g_hold && plat_ns()-g_bar_t<4000000000ull; }

/* each picture the game shows (main.c vi_show_buffer, the game's thread): the game writes its time scale back every
   frame, so above 60 FPS photo_tick's 60 Hz write alone left most frames at normal speed. A leave() in between: its
   restore wins (g_photo_on is cleared first) */
void photo_frame(void){
  if(!g_photo_on) return;
  { static int tr=-1; static u32 n, reset, f0; static float fv; static u64 t0;   /* test: SWR_PHOTO_TRACE=1, once a second */
    if(tr<0) tr=getenv("SWR_PHOTO_TRACE")!=NULL;
    if(tr){ float s=get_scale(); u64 g=*(volatile u64*)GP(0x9CBF0E8ull); u64 t= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0;
      u32 fr= (t && t<(1ull<<40))? *(volatile u32*)GP(t+44) : 0; u64 now=plat_ns();
      n++; if(s!=1e-4f){ reset++; fv=s; }
      if(!t0){ t0=now; f0=fr; }
      else if(now-t0>=1000000000ull){ LOG("photo trace: %u pictures, %u game frames, scale found reset %u times (last %.4f)\n",n,fr-f0,reset,fv);
        { extern void* g_code_mod; static volatile f32 *o, *r; if(!o && g_code_mod){ o=(volatile f32*)plat_dl_sym(g_code_mod,"swr_cam_off"); r=(volatile f32*)plat_dl_sym(g_code_mod,"swr_cam_turn"); }
          if(o && r) LOG("photo trace: camera moved %.1f %.1f %.1f, turned %.3f %.3f, flown %.3f\n",o[0],o[1],o[2],r[0],r[1],r[2]); }
        t0=now; f0=fr; n=reset=0; } } }
  set_scale(1e-4f);
  if(!g_photo_on) set_scale(g_saved_scale>0.0f? g_saved_scale : 1.0f); }

static void leave(void){
  int fz=g_hold && g_hold_fz; g_hold_fz=0;
  g_photo_on=0; g_hold=0; if(g_pscale_p) *g_pscale_p=0; set_scale(g_saved_scale>0.0f? g_saved_scale : 1.0f); g_photo_hud=0;
  shot_restore(); g_fov=0; g_fov_dir=0; if(g_fov_p) *g_fov_p=0;
  for(int i=0;i<7;i++) g_photo_cam[i]=0;
  LOG("photo mode: off (time scale %.3f again)\n",g_saved_scale);
  if(fz){ extern volatile int g_freeze_req; extern void swr_freeze_toggle(const char*); if(!g_freeze_req) swr_freeze_toggle("Adjust HDR closed: frozen again"); } }

/* the backends, every input poll: b = the buttons (pad bits, keyboard included), the sticks. 1 = photo mode has them (the
   game gets none) */
static u64 g_prev_b, g_after;   /* g_after: buttons held when photo mode was left by a button: kept from the game until released */
int photo_input(u64 b, int lx, int ly, int rx, int ry){
  if(!g_photo_on && g_after){ if(b&g_after){ g_after&=b; g_prev_b=b; return 1; } g_after=0; }
  /* the start/leave button (with photo_mode on, or leaving) */
  const char* pb=g_opt_photo_button; u64 pr=b&~g_prev_b; int hit=0;
  if(!strcmp(pb,g_photo_menu_sc) || !strcmp(pb,g_photo_fz)) pb="none";
  if(!strcmp(pb,"home")) hit= (pr>>30)&1;
  else if(!strcmp(pb,"minus_plus")) hit= (b&0xC00)==0xC00 && (pr&0xC00);
  else if(!strcmp(pb,"l3_r3")) hit= (b&0x30)==0x30 && (pr&0x30);
  if(hit && (g_opt_photo_mode || g_photo_on)){ photo_toggle("controller"); if(g_photo_on) g_after=b; }
  if(!g_photo_on){ g_prev_b=b; return hit && g_opt_photo_mode; }
  if(g_hold){ g_prev_b=b; return 1; }   /* Adjust HDR: the menu has the controls (it is open), the game gets none */
  if(pr&0xFFFF) g_bar_t=plat_ns();
  if((pr&2) && !hit){ photo_toggle("B"); g_after=b; }                     /* B leaves */
  if(pr&1) g_shot_req=1;                                     /* A: photo_tick takes the shot */
  g_fov_dir=(int)((b>>13)&1)-(int)((b>>15)&1);               /* D-pad up / down: FOV */
  if(pr&(1ull<<14)) scale_step(1); if(pr&(1ull<<12)) scale_step(-1);   /* D-pad right / left: screenshot size */
  if(pr&8){ g_photo_hud=!g_photo_hud; LOG("photo mode: HUD %s\n",g_photo_hud? "shown" : "hidden"); }   /* Y */
  g_photo_cam[0]=(f32)lx/32767.f; g_photo_cam[1]=(f32)ly/32767.f; g_photo_cam[2]=(f32)rx/32767.f; g_photo_cam[3]=(f32)ry/32767.f;
  g_photo_cam[4]=((b&0x200)? 1.f : 0.f)-((b&0x100)? 1.f : 0.f);   /* ZR forward, ZL back */
  g_photo_cam[6]=((b&0x80)? 1.f : 0.f)-((b&0x40)? 1.f : 0.f);     /* hold R: faster, L: slower */
  if(pr&4){ g_photo_cam[5]=1.f; g_fov=0; }                   /* X: the camera and the FOV back (freecam_tick clears it) */
  g_prev_b=b; return 1; }

/* the frontend loop, 60 times a second */
static void start(int hold){
  { extern int swr_in_cutscene(void); if(hold && swr_in_cutscene()){ LOG("photo mode: no hold for Adjust HDR in a cutscene\n"); return; } }
  extern int swr_game_menu(void), swr_loading_screen(void); extern volatile int g_freeze_req;
  if(!game_obj() || swr_game_menu() || swr_loading_screen()){ LOG("photo mode: not while the game shows a menu or a loading screen\n");
    if(!hold){ snprintf(g_flash,sizeof g_flash,"Photo mode works while playing, not in a menu or a loading screen"); g_flash_until=plat_ns()+2500000000ull; }
    return; }
  g_hold_fz= hold && g_freeze_req;   /* Adjust HDR: the player's freeze comes back when the panel closes (leave) */
  if(g_freeze_req){ extern void swr_freeze_toggle(const char*); swr_freeze_toggle("photo mode"); }
  float s=get_scale(); g_saved_scale= (s>0.0f && s<=4.0f)? s : 1.0f; g_photo_hud=hold; if(!hold) g_photo_cam[5]=1.f; g_bar_t=plat_ns(); g_fov=0; fov_syms();
  g_hold=hold; g_photo_on=1;
  if(g_pscale_p){ float h=1e-4f; u32 v; memcpy(&v,&h,4); *g_pscale_p=v; }
  LOG("photo mode: on%s (the game's time scale was %.3f, FOV %.1f)\n",hold? " for Adjust HDR" : "",s,g_hfov_p? *g_hfov_p : 0.0f); }
void photo_tick(void){
  if(g_photo_req){ g_photo_req=0;
    if(g_photo_on) leave();
    else start(0); }
  if(g_hold_req){ int r=__atomic_exchange_n(&g_hold_req,0,__ATOMIC_ACQ_REL);   /* taken and cleared at once: photo_hold (the GPU thread) may ask again meanwhile */
    if(r==1 && !g_photo_on) start(1);
    else if(r==2 && g_hold){ LOG("photo mode: Adjust HDR ended the hold\n"); leave(); } }
  if(g_photo_on){ set_scale(1e-4f);   /* kept: hit pauses and slow motion write it too */
    if(g_fov_p){ int d=g_fov_dir;
      if(d){ if(g_fov<=0) g_fov= (*g_hfov_p>1.0f && *g_hfov_p<179.0f)? *g_hfov_p : 60.0f;   /* from the game's own */
        g_fov+=(float)d*40.0f/60.0f; if(g_fov<20.0f) g_fov=20.0f; if(g_fov>110.0f) g_fov=110.0f; }   /* 40 degrees a second */
      *g_fov_p=g_fov; } }
  shot_tick();
  extern int swr_game_menu(void);
  g_hud_hide= g_photo_on? !g_photo_hud : (!g_opt_hud && !swr_game_menu()); }
