/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Performance overlay ([Graphics] show_fps 2 simple, 3 full; 1 = main.c's FPS counter) and input display
   ([Graphics] input_display).
   Both are plain rectangles, drawn like the FPS counter (main.c fps_overlay_rects): the OpenGL window pass
   (gpu_gl.c gpu_gl_fps_overlay) and the Native Vulkan present pass (snxvk hdr.c) clear them one by one, so they cost
   a few hundred scissored clears and nothing else. Colour codes in r[4]: main.c overlay_rgb.

   Performance overlay: one box in the top-left corner in place of the FPS counter, counted from the frames that reach
   the screen. Simple: FPS, FRAMETIME (ms per frame, the last half second) and 1% LOW. Full: FPS = the last half second; AVG / MAX / MIN = the last 5 seconds (MAX / MIN of its half-second FPS
   values); 1% LOW = the FPS of the slowest 1% of the frames of the last 5 seconds. FRAMERATE and FRAMETIME: one bar
   per frame, newest on the right, full height = 2x the cap's frame rate / frame time; frame-time bars green on time (up
   to 1.2x), yellow late, red more than 2x, the grey line is the cap's frame time. GAME / RENDER: how busy the game's
   main thread and the thread that turns its GPU commands into OpenGL or Vulkan calls are, in percent of one CPU core.

   Input display: the buttons and sticks the game sees this frame (svc_hid.c, after remapping, toggles and the
   D-pad-as-stick option), as a small controller in a bottom corner, away from Dread's HUD (top left energy, top right
   minimap). */
#include "rt.h"
#if !defined(_WIN32)
#include <time.h>
#endif

int g_opt_input_display=0;   /* 0 off, 1 bottom left, 2 bottom right */
extern volatile int g_pace_fps;
extern int g_opt_show_fps;   /* main.c: 2 simple, 3 full */

/* ---------------------------------------------------------------- thread CPU time (plat_diag_role names them) */
#if defined(_WIN32)
static volatile HANDLE g_ot[2];
static u64 ot_cpu(int i){ HANDLE h=g_ot[i]; FILETIME c,e,k,u; if(!h || !GetThreadTimes(h,&c,&e,&k,&u)) return 0;
  return ((((u64)k.dwHighDateTime<<32)|k.dwLowDateTime)+(((u64)u.dwHighDateTime<<32)|u.dwLowDateTime))*100; }
static void ot_note(int i){ if(g_ot[i]) return; HANDLE d=NULL;
  if(DuplicateHandle(GetCurrentProcess(),GetCurrentThread(),GetCurrentProcess(),&d,THREAD_QUERY_LIMITED_INFORMATION,FALSE,0)) g_ot[i]=d; }
#elif defined(__linux__)
static volatile int g_ot_ok[2]; static clockid_t g_ot_clk[2];
static u64 ot_cpu(int i){ struct timespec ts; if(!g_ot_ok[i] || clock_gettime(g_ot_clk[i],&ts)) return 0; return (u64)ts.tv_sec*1000000000ull+(u64)ts.tv_nsec; }
static void ot_note(int i){ if(g_ot_ok[i]) return; clockid_t c; if(!pthread_getcpuclockid(pthread_self(),&c)){ g_ot_clk[i]=c; g_ot_ok[i]=1; } }
#else
static u64 ot_cpu(int i){ (void)i; return 0; }
static void ot_note(int i){ (void)i; }
#endif
/* plat_diag_role: 0 = the guest's main thread, 1 = the GPU front end (OpenGL GPU-submit, Native Vulkan vk-gpu) */
void perf_overlay_role(const char* name){
  if(!name) return;
  if(!strcmp(name,"guest-main")) ot_note(0);
  else if(!strcmp(name,"GPU-submit") || !strcmp(name,"vk-gpu")) ot_note(1); }

/* ---------------------------------------------------------------- 5x7 pixel font as rectangles */
static const u8* glyph5x7(char c){
  static const u8 dig[10][7]={{14,17,19,21,25,17,14},{4,12,4,4,4,4,14},{14,17,1,2,4,8,31},{31,2,4,2,1,17,14},{2,6,10,18,31,2,2},
    {31,16,30,1,1,17,14},{6,8,16,30,17,17,14},{31,1,2,4,8,8,8},{14,17,17,14,17,17,14},{14,17,17,15,1,2,12}};
  static const u8 up[26][7]={{14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},{28,18,17,17,17,18,28},
    {31,16,16,30,16,16,31},{31,16,16,30,16,16,16},{14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
    {7,2,2,2,2,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},{17,27,21,21,17,17,17},{17,17,25,21,19,17,17},
    {14,17,17,17,17,17,14},{30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},{15,16,16,14,1,1,30},
    {31,4,4,4,4,4,4},{17,17,17,17,17,17,14},{17,17,17,17,17,10,4},{17,17,17,21,21,21,10},{17,17,10,4,10,17,17},
    {17,17,17,10,4,4,4},{31,1,2,4,8,16,31}};
  static const u8 pct[7]={24,25,2,4,8,19,3}, dot[7]={0,0,0,0,0,12,12}, dash[7]={0,0,0,31,0,0,0};
  if(c>='0' && c<='9') return dig[c-'0'];
  if(c>='A' && c<='Z') return up[c-'A'];
  return c=='%'? pct : c=='.'? dot : c=='-'? dash : NULL; }
/* text at x,y (top left) with pixel size p; each glyph is covered by a few rectangles (runs grown downwards) */
static int px_text(const char* s, int x, int y, int p, int col, int (*r)[5], int max){
  int n=0;
  for(;*s;s++,x+=6*p){ const u8* g=glyph5x7(*s); if(!g) continue;
    u8 used[7]={0};
    for(int row=0;row<7;row++) for(int c0=0;c0<5;c0++){
      u8 bit=(u8)(16>>c0); if(!(g[row]&bit) || (used[row]&bit)) continue;
      u8 m=0; int c1=c0; while(c1<5 && (g[row]&(16>>c1)) && !(used[row]&(16>>c1))){ m|=(u8)(16>>c1); c1++; }
      int r1=row+1; while(r1<7 && (g[r1]&m)==m && !(used[r1]&m)) r1++;
      for(int q=row;q<r1;q++) used[q]|=m;
      if(n<max){ r[n][0]=x+c0*p; r[n][1]=y+row*p; r[n][2]=(c1-c0)*p; r[n][3]=(r1-row)*p; r[n][4]=col; n++; } } }
  return n; }
static int px_width(const char* s, int p){ int l=(int)strlen(s); return l? l*6*p-p : 0; }

/* ---------------------------------------------------------------- performance overlay */
#define FT_N 2048                 /* frame times, us: the last 5 seconds up to ~400 FPS */
#define FG_BARS 100               /* bars per graph */
#define SAMPLES 10                /* half-second FPS values: 5 seconds */
static u32 g_ft[FT_N]; static int g_ft_head, g_ft_count; static u64 g_ft_last;
static int g_box_lines=7;         /* lines of 52 (1080p) the box takes, for the speedrun timer and the skip prompt below it */
int perf_box_lines(void){ return g_opt_show_fps>=2? g_box_lines : 0; }
static void fmt_fps(char* s, size_t n, double v){ if(v<0) snprintf(s,n,"-"); else snprintf(s,n,"%d",(int)(v>9999? 9999 : v+0.5)); }
int perf_box_rects(int W, int H, int (*r)[5], int max){
  static u64 w0, cpu0[2], half_frames; static int busy[2]={-1,-1};
  static double s_fps[SAMPLES]; static u64 s_ns[SAMPLES], s_fr[SAMPLES]; static int s_n, s_head;
  static double v_fps=-1, v_avg=-1, v_max=-1, v_min=-1, v_low=-1, v_ms=-1;
  (void)W;
  if(g_opt_show_fps<2){ g_ft_last=0; g_ft_count=g_ft_head=0; w0=0; half_frames=0; s_n=s_head=0; busy[0]=busy[1]=-1;
    v_fps=v_avg=v_max=v_min=v_low=v_ms=-1; return 0; }
  /* this call = a frame that reaches the screen */
  u64 now=plat_ns();
  if(g_ft_last){ u64 d=(now-g_ft_last)/1000u; g_ft[g_ft_head]= d>0xFFFFFFFFull? 0xFFFFFFFFu : (u32)d; g_ft_head=(g_ft_head+1)%FT_N;
    if(g_ft_count<FT_N) g_ft_count++;
    half_frames++; }
  g_ft_last=now;
  if(!w0){ w0=now; cpu0[0]=ot_cpu(0); cpu0[1]=ot_cpu(1); half_frames=0; }
  else if(now-w0>=500000000ull){ u64 dt=now-w0;
    for(int i=0;i<2;i++){ u64 c=ot_cpu(i); busy[i]= c && cpu0[i]? (int)((c-cpu0[i])*100ull/dt) : -1; if(busy[i]>999) busy[i]=999; cpu0[i]=c; }
    v_fps=half_frames*1e9/(double)dt; v_ms= half_frames? dt/1e6/(double)half_frames : -1;
    s_fps[s_head]=v_fps; s_ns[s_head]=dt; s_fr[s_head]=half_frames; s_head=(s_head+1)%SAMPLES; if(s_n<SAMPLES) s_n++;
    u64 tn=0, tf=0; v_max=-1; v_min=1e9;
    for(int i=0;i<s_n;i++){ tn+=s_ns[i]; tf+=s_fr[i]; if(s_fps[i]>v_max) v_max=s_fps[i]; if(s_fps[i]<v_min) v_min=s_fps[i]; }
    v_avg= tn? tf*1e9/(double)tn : -1;
    /* 1% low: the slowest 1% of the frames of the same 5 seconds (at most FT_N) */
    { int nf= tf<(u64)g_ft_count? (int)tf : g_ft_count, kk=nf/100; if(kk<1) kk=1; if(kk>32) kk=32;
      u32 top[32]; int tk=0;
      for(int i=0;i<nf;i++){ u32 v=g_ft[(g_ft_head-1-i+2*FT_N)%FT_N];
        if(tk<kk){ int j=tk++; while(j>0 && top[j-1]<v){ top[j]=top[j-1]; j--; } top[j]=v; }
        else if(v>top[kk-1]){ int j=kk-1; while(j>0 && top[j-1]<v){ top[j]=top[j-1]; j--; } top[j]=v; } }
      u64 sum=0; for(int i=0;i<tk;i++) sum+=top[i]; v_low= sum? tk*1e6/(double)sum : -1; }
    half_frames=0; w0=now; }
  if(max<=0) return 0;
  /* layout: pixel size p (3 at 1080p), lines of 10p */
  float k=(float)H/1080.f; if(k<0.5f) k=0.5f;
  int p=(int)(2.5f*k+0.5f); if(p<1) p=1;
  int x0=(int)(16*k+0.5f), y0=x0, pad=3*p, lh=10*p, gw=FG_BARS*p, gh=12*p, vw=px_width("9999 FPS",p);
  int pf=g_pace_fps; if(pf<=1) pf=60;
  u32 tus=(u32)(1000000/pf);
  char s[32];
  if(g_opt_show_fps<3){   /* simple: FPS, FRAMETIME, 1% LOW */
    int bw=px_width("FRAMETIME",p)+12*p+px_width("99.9 MS",p), ix=x0+pad, y=y0+pad, right=ix+bw, n=0, bh=pad+3*lh+pad-3*p;
    r[n][0]=x0; r[n][1]=y0; r[n][2]=bw+2*pad; r[n][3]=bh; r[n][4]=0; n++;
    { int step=(int)(52*k+0.5f); g_box_lines=(bh+step-1)/step; }
    n+=px_text("FPS",ix,y,p,2,r+n,max-n); fmt_fps(s,sizeof s,v_fps); n+=px_text(s,right-px_width(s,p),y,p,1,r+n,max-n); y+=lh;
    n+=px_text("FRAMETIME",ix,y,p,2,r+n,max-n);
    if(v_ms<0) snprintf(s,sizeof s,"- MS"); else snprintf(s,sizeof s,"%.1f MS",v_ms>99.9? 99.9 : v_ms);
    n+=px_text(s,right-px_width(s,p),y,p,v_ms<0? 2 : v_ms*1000<=tus*1.2? 3 : v_ms*1000<=tus*2.0? 1 : 6,r+n,max-n); y+=lh;
    n+=px_text("1% LOW",ix,y,p,2,r+n,max-n); fmt_fps(s,sizeof s,v_low); n+=px_text(s,right-px_width(s,p),y,p,1,r+n,max-n);
    return n; }
  int bw=gw+2*p+vw, ix=x0+pad, iy=y0+pad, right=ix+bw, n=0;
  int bh=pad+5*lh+2*p+2*(lh+gh+2*p)+lh+pad-p;
  r[n][0]=x0; r[n][1]=y0; r[n][2]=bw+2*pad; r[n][3]=bh; r[n][4]=0; n++;
  { int step=(int)(52*k+0.5f); g_box_lines=(bh+step-1)/step; }
  int y=iy;
  static const char* lab[5]={"FPS","AVG","MAX","MIN","1% LOW"};
  double val[5]={v_fps,v_avg,v_max,v_min,v_low};
  for(int i=0;i<5;i++){ n+=px_text(lab[i],ix,y,p,2,r+n,max-n); fmt_fps(s,sizeof s,val[i]); n+=px_text(s,right-px_width(s,p),y,p,1,r+n,max-n); y+=lh; }
  y+=2*p;
  for(int gi=0;gi<2;gi++){
    n+=px_text(gi? "FRAMETIME" : "FRAMERATE",ix,y,p,4,r+n,max-n); y+=lh;
    int cnt=g_ft_count<FG_BARS? g_ft_count : FG_BARS, px=-1, ph=-1, pc=-1;
    for(int i=0;i<cnt && n<max;i++){
      u32 us=g_ft[(g_ft_head-cnt+i+2*FT_N)%FT_N]; if(!us) us=1;
      u64 hh= gi? (u64)us*(u64)gh/(2ull*tus) : (u64)tus*(u64)gh/(2ull*us);
      int h= hh>(u64)gh? gh : (int)hh; if(h<1) h=1;
      int c= gi? (us*10u<=tus*12u? 3 : us<=tus*2u? 1 : 6) : 5, x=ix+(FG_BARS-cnt+i)*p;
      if(h==ph && c==pc && x==px){ r[n-1][2]+=p; px+=p; continue; }
      r[n][0]=x; r[n][1]=y+gh-h; r[n][2]=p; r[n][3]=h; r[n][4]=c; n++; px=x+p; ph=h; pc=c; }
    if(n<max){ r[n][0]=ix; r[n][1]=y+gh-gh/2; r[n][2]=gw; r[n][3]= p>1? p/2 : 1; r[n][4]=4; n++; }   /* the cap's target */
    if(gi){ if(v_ms<0) snprintf(s,sizeof s,"- MS"); else snprintf(s,sizeof s,"%.1f MS",v_ms>999? 999.0 : v_ms); }
    else { fmt_fps(s,sizeof s,v_fps); strcat(s," FPS"); }
    int c= gi? (v_ms<0? 2 : v_ms*1000<=tus*1.2? 3 : v_ms*1000<=tus*2.0? 1 : 6) : 5;
    n+=px_text(s,right-px_width(s,p),y+(gh-7*p)/2,p,c,r+n,max-n);
    y+=gh+2*p; }
  /* thread load */
  if(busy[0]>=0) snprintf(s,sizeof s,"GAME %d%%",busy[0]); else snprintf(s,sizeof s,"GAME -");
  n+=px_text(s,ix,y,p,2,r+n,max-n);
  if(busy[1]>=0) snprintf(s,sizeof s,"RENDER %d%%",busy[1]); else snprintf(s,sizeof s,"RENDER -");
  n+=px_text(s,right-px_width(s,p),y,p,5,r+n,max-n);
  return n; }

/* ---------------------------------------------------------------- input display */
extern volatile u64 g_hid_shown_btn; extern volatile i32 g_hid_shown_st[4];
/* layout in 1080p pixels: a Pro Controller seen from the front, 290 x 152 */
enum { ID_W=290, ID_H=152 };
static const short ID_BTN[][5]={   /* x, y, w, h, button bit (Switch npad) */
  {  0, 0, 60,14,  8 }, {  0,18, 60,10,  6 },   /* ZL, L */
  {230, 0, 60,14,  9 }, {230,18, 60,10,  7 },   /* ZR, R */
  {118,40, 18, 8, 11 }, {154,40, 18, 8, 10 },   /* -, + */
  { 89,85, 18,18, 13 }, { 89,121,18,18, 15 }, { 71,103,18,18, 12 }, {107,103,18,18, 14 },   /* D-pad up down left right */
  {243,37, 18,18,  2 }, {243,73, 18,18,  1 }, {225,55, 18,18,  3 }, {261,55, 18,18,  0 },   /* X B Y A */
};
int input_display_rects(int W, int H, int (*r)[5], int max){
  if(!g_opt_input_display || max<=0) return 0;
  float k=(float)H/1080.f; if(k<0.5f) k=0.5f;
  int m=(int)(24*k+0.5f), bw=(int)(ID_W*k+0.5f), bh=(int)(ID_H*k+0.5f);
  int ox= g_opt_input_display==2? W-m-bw : m, oy=H-m-bh;
  u64 b=g_hid_shown_btn; int n=0;
#define S(v) ((int)((v)*k+0.5f))
  { int p=S(8); r[n][0]=ox-p; r[n][1]=oy-p; r[n][2]=bw+2*p; r[n][3]=bh+2*p; r[n][4]=0; n++; }   /* black back, like the FPS counter's */
  for(unsigned i=0;i<sizeof ID_BTN/sizeof ID_BTN[0] && n<max;i++){ const short* e=ID_BTN[i];
    r[n][0]=ox+S(e[0]); r[n][1]=oy+S(e[1]); r[n][2]=S(e[2]); r[n][3]=S(e[3]); r[n][4]= b>>e[4]&1? 2 : 7; n++; }
  /* sticks: a 60 x 60 frame (light blue while the stick is pressed in) and a dot where the stick points */
  static const short ST[2][3]={{8,34,4},{184,92,5}};
  for(int s=0;s<2 && n+2<=max;s++){
    int fx=ox+S(ST[s][0]), fy=oy+S(ST[s][1]), fs=S(60), ds=S(14); if(ds<2) ds=2;
    r[n][0]=fx; r[n][1]=fy; r[n][2]=fs; r[n][3]=fs; r[n][4]= b>>ST[s][2]&1? 5 : 7; n++;
    i32 sx=g_hid_shown_st[2*s], sy=g_hid_shown_st[2*s+1];
    sx= sx<-32767? -32767 : sx>32767? 32767 : sx; sy= sy<-32767? -32767 : sy>32767? 32767 : sy;
    int span=(fs-ds)/2;
    r[n][0]=fx+span+(int)((i64)sx*span/32767); r[n][1]=fy+span-(int)((i64)sy*span/32767); r[n][2]=ds; r[n][3]=ds; r[n][4]=2; n++; }
#undef S
  return n; }
