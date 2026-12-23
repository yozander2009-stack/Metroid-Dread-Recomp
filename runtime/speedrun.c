/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Speedrun support ([Gameplay] speedrun_timer, off by default): a run timer on screen and automatic splits in LiveSplit.

   Events. The game's engine runs its Lua scripts by name through one function, F_8005790(name, format, ...)
   ("CurrentScenario.OnBossDeath", "CurrentScenario.OnSubAreaChange", ...). A game patch (code_000.c in setup's
   dread_v210_patches.json) hands each call's name, format and first argument registers to swr_script_cb when the
   runtime sets it. The calls arrive on the game's main thread, in the middle of its frame: script_cb only copies them
   into a small queue, speedrun_frame (main.c, the end of the main thread's present) reads them. With the timer and
   everything else that uses the events off, note_cb passes on only the few that say where the player is (new game,
   save loaded, area, death), so a feature turned on during play knows it at once.

   Time. Real time runs from the start to the last split. "Without loads" stops while the game loads: whenever the
   game's main loop runs no frame because another thread draws a loading screen (elevators, trains, the first
   load), or a main-loop frame takes longer than 100 ms (loads behind a black screen). Both are measured on the
   main thread at the end of each of its presents (the same point as the companion hook's chk_frame).

   LiveSplit. LiveSplit's own TCP server (right-click > Control > Start TCP Server, port 16834) takes plain text
   commands. A thread here connects to 127.0.0.1:<livesplit_port> and sends reset/starttimer at the start, split at
   each split, and keeps LiveSplit's game time equal to "without loads" (pausegametime, setgametime). Nothing is
   read back; LiveSplit keeps the comparisons. No connection = nothing sent (retried every 3 s). */
#include "rt.h"
#include "companion.h"
#ifdef _WIN32
#include <winsock2.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <errno.h>
#endif

int g_opt_sr=0;              /* speedrun_timer: 0 off, 1 real time, 2 without loads, 3 both */
int g_opt_sr_start=0;        /* speedrun_start: 0 new game, 1 any save loaded (practice) */
int g_opt_sr_splits=1;       /* speedrun_splits: 0 bosses, 1 + upgrades, 2 + areas, 3 + every room */
int g_opt_livesplit=0;       /* livesplit: send splits to LiveSplit's TCP server */
int g_opt_ls_port=16834;     /* livesplit_port */

extern int g_frames;
static int g_trace=-1;       /* SWR_TRACE_SCRIPT=1: log every script call (name, format, string arguments) */

/* ------------------------------------------------------------------ script calls from the game patch */
typedef void (*ScriptCb)(const u8*, u64, u64, const u64*);
static ScriptCb* g_cb_slot;           /* the code DLL's swr_script_cb; NULL = game code without the patch */
typedef struct { char name[64]; char fmt[12]; char s[3][64]; u64 x[3]; } SEv;
#define SEV_N 64
static SEv g_ev[SEV_N]; static int g_ev_n, g_ev_lost; static PMutex g_ev_lock; static int g_ev_lock_ok;
static void gstr(char* d, size_t n, u64 a){
  d[0]=0; if(!a || a>=AS_SIZE-64) return;
  MemBlock b; mem_query(a,&b); if(!(b.perm&PERM_R) || a<b.addr) return;
  u64 lim=b.addr+b.size-a; size_t i=0; const char* p=(const char*)GP(a);
  for(; i+1<n && i<lim && p[i]; i++) d[i]= (p[i]>=32 && p[i]<127)? p[i] : '?';
  d[i]=0; }
/* called by the game, on its thread, for every script call while the timer (or anything else that uses them) is on */
static void script_cb(const u8* M, u64 name, u64 fmt, const u64* x){
  (void)M;
  SEv e; gstr(e.name,sizeof e.name,name); gstr(e.fmt,sizeof e.fmt,fmt);
  for(int i=0;i<3;i++){ e.x[i]=x[i]; e.s[i][0]=0; if(e.fmt[i]=='s') gstr(e.s[i],sizeof e.s[i],x[i]); }
  pm_lock(&g_ev_lock); if(g_ev_n<SEV_N) g_ev[g_ev_n++]=e; else g_ev_lost++; pm_unlock(&g_ev_lock); }
/* the same with the timer, LiveSplit, Discord and companion modules off: every other call costs a short comparison */
static void note_cb(const u8* M, u64 name, u64 fmt, const u64* x){
  if(!name || name>=AS_SIZE-64) return;
  const char* n=(const char*)GP(name);   /* the game runs the function by this name: it is there */
  if(strncmp(n,"Scenario.SetCurrentScenario",28) && strncmp(n,"Scenario.OnLoadGameFromSaveData",32) &&
     strncmp(n,"Init.CreateAndInitNewGame",26) && strncmp(n,"CurrentScenario.OnPlayerDead",29)) return;   /* with the closing 0: the whole name */
  script_cb(M,name,fmt,x); }

/* ------------------------------------------------------------------ LiveSplit TCP client */
static PMutex g_ls_lock; static char g_ls_q[8192]; static size_t g_ls_qn; static volatile int g_ls_up, g_ls_thread;
static void ls_send(const char* fmt, ...){
  if(!g_opt_livesplit) return;
  char l[256]; va_list a; va_start(a,fmt); int n=vsnprintf(l,sizeof l-2,fmt,a); va_end(a); if(n<0) return; if(n>(int)sizeof l-3) n=(int)sizeof l-3;
  l[n++]='\r'; l[n++]='\n';
  pm_lock(&g_ls_lock); if(g_ls_up && g_ls_qn+(size_t)n<=sizeof g_ls_q){ memcpy(g_ls_q+g_ls_qn,l,(size_t)n); g_ls_qn+=(size_t)n; } pm_unlock(&g_ls_lock); }
#ifdef _WIN32
typedef int (WSAAPI *WSU)(WORD,LPWSADATA); typedef SOCKET (WSAAPI *SOK)(int,int,int); typedef int (WSAAPI *CON)(SOCKET,const struct sockaddr*,int);
typedef int (WSAAPI *SND)(SOCKET,const char*,int,int); typedef int (WSAAPI *CLS)(SOCKET); typedef int (WSAAPI *SSO)(SOCKET,int,int,const char*,int);
static WSU p_startup; static SOK p_socket; static CON p_connect; static SND p_send; static CLS p_close; static SSO p_setsockopt;
typedef SOCKET LsSock; static const LsSock LS_BAD=INVALID_SOCKET;
static int ls_net_init(void){ HMODULE w=LoadLibraryA("ws2_32.dll"); if(!w) return 0;   /* loaded only when LiveSplit is used */
  p_startup=(WSU)(void*)GetProcAddress(w,"WSAStartup"); p_socket=(SOK)(void*)GetProcAddress(w,"socket"); p_connect=(CON)(void*)GetProcAddress(w,"connect");
  p_send=(SND)(void*)GetProcAddress(w,"send"); p_close=(CLS)(void*)GetProcAddress(w,"closesocket"); p_setsockopt=(SSO)(void*)GetProcAddress(w,"setsockopt");
  if(!p_startup || !p_socket || !p_connect || !p_send || !p_close || !p_setsockopt) return 0;
  WSADATA d; return p_startup(MAKEWORD(2,2),&d)==0; }
#define LS_SOCKET p_socket
#define LS_CONNECT p_connect
#define LS_SEND(s,b,n) p_send(s,b,(int)(n),0)
#define LS_CLOSE p_close
#define LS_SETOPT(s,l,o,v,n) p_setsockopt(s,l,o,(const char*)(v),n)
#else
typedef int LsSock; static const LsSock LS_BAD=-1;
static int ls_net_init(void){ return 1; }
#define LS_SOCKET socket
#define LS_CONNECT connect
#define LS_SEND(s,b,n) send(s,b,n,MSG_NOSIGNAL)
#define LS_CLOSE close
#define LS_SETOPT(s,l,o,v,n) setsockopt(s,l,o,v,n)
#endif
static void ls_thread(void* arg){
  (void)arg;
  if(!ls_net_init()){ WARN("livesplit: no sockets on this system: nothing is sent\n"); return; }
  LsSock s=LS_BAD; int said=0; char out[8192];
  for(;;){
    if(!g_opt_livesplit){ if(s!=LS_BAD){ LS_CLOSE(s); s=LS_BAD; g_ls_up=0; LOG("livesplit: off\n"); } said=0; plat_sleep_ns(200000000); continue; }
    if(s==LS_BAD){
      s=LS_SOCKET(AF_INET,SOCK_STREAM,IPPROTO_TCP);
      struct sockaddr_in a; memset(&a,0,sizeof a); a.sin_family=AF_INET;
      { u8* pp=(u8*)&a.sin_port; pp[0]=(u8)(g_opt_ls_port>>8); pp[1]=(u8)g_opt_ls_port;   /* network byte order, without ws2_32's htons */
        u8* ip=(u8*)&a.sin_addr; ip[0]=127; ip[1]=0; ip[2]=0; ip[3]=1; }
      if(s==LS_BAD || LS_CONNECT(s,(struct sockaddr*)&a,sizeof a)!=0){
        if(s!=LS_BAD){ LS_CLOSE(s); s=LS_BAD; }
        if(!said){ said=1; LOG("livesplit: nothing listens on 127.0.0.1:%d (LiveSplit: right-click > Control > Start TCP Server); trying every 3 s\n",g_opt_ls_port); }
        plat_sleep_ns(3000000000ll); continue; }
      int one=1; LS_SETOPT(s,IPPROTO_TCP,TCP_NODELAY,&one,sizeof one);
      said=0; pm_lock(&g_ls_lock); g_ls_qn=0; g_ls_up=1; pm_unlock(&g_ls_lock);
      LOG("livesplit: connected to 127.0.0.1:%d\n",g_opt_ls_port); }
    size_t n=0; pm_lock(&g_ls_lock); if(g_ls_qn){ n=g_ls_qn; memcpy(out,g_ls_q,n); g_ls_qn=0; } pm_unlock(&g_ls_lock);
    for(size_t o=0;o<n;){ int k=(int)LS_SEND(s,out+o,n-o); if(k<=0){ LOG("livesplit: connection lost\n"); LS_CLOSE(s); s=LS_BAD; g_ls_up=0; break; } o+=(size_t)k; }
    plat_sleep_ns(5000000); } }

/* ------------------------------------------------------------------ the run */
enum { R_IDLE, R_RUN, R_DONE };
static int g_run=R_IDLE;
static u64 g_t0, g_tend, g_game_ns, g_last, g_last_ls;   /* start, end (plat_ns), time without loads, last main frame, last game-time sync */
static u64 g_lastf=(u64)-1;
static int g_nsplit;
static char g_area[48], g_room[64];
static int g_scen_prev=-1;
static int g_full;           /* something uses the events (else only the area and new games are followed: no runs, no splits) */
static int g_new_area, g_new_room;   /* a run just started: the first area and room are where it starts, not a split (g_area still has the last run's) */
static u64 game_obj(void){ u64 g=*(volatile u64*)GP(0x9CBF088ull); u64 o= (g && g<(1ull<<40))? *(volatile u64*)GP(g) : 0; return o<(1ull<<40)? o : 0; }
static void fmt_time(char* d, size_t n, u64 ns){
  u64 cs=ns/10000000ull; unsigned h=(unsigned)(cs/360000), m=(unsigned)(cs/6000%60), s=(unsigned)(cs/100%60), c=(unsigned)(cs%100);
  snprintf(d,n,"%u:%02u:%02u.%02u",h,m,s,c); }
static void run_start(const char* why){
  if(!g_full) return;
  g_new_area=g_new_room=1;
  g_run=R_RUN; g_t0=plat_ns(); g_tend=0; g_game_ns=0; g_last=g_t0; g_nsplit=0; g_last_ls=g_t0;
  LOG("speedrun: run started (%s) at frame %d\n",why,g_frames);
  ls_send("reset"); ls_send("starttimer"); ls_send("pausegametime"); ls_send("setgametime 0"); }
static void run_split(const char* what, int final){
  if(g_run!=R_RUN || !g_full) return;
  u64 now=plat_ns(); char rt[32], gt[32]; fmt_time(rt,sizeof rt,now-g_t0); fmt_time(gt,sizeof gt,g_game_ns);
  g_nsplit++;
  LOG("speedrun: split %d%s: %s (real %s, without loads %s, frame %d)\n",g_nsplit,final? " (end)" : "",what,rt,gt,g_frames);
  ls_send("setgametime %s",gt); ls_send("split");
  if(final){ g_run=R_DONE; g_tend=now; } }

/* the time on screen, for the overlay: real and without loads, ns; state 0 idle, 1 running, 2 finished */
int speedrun_times(u64* real, u64* game){
  if(g_run==R_IDLE){ *real=*game=0; return 0; }
  u64 now= g_run==R_DONE? g_tend : plat_ns(); *real=now-g_t0;
  u64 g=g_game_ns; if(g_run==R_RUN && g_last && now>g_last && now-g_last<100000000ull) g+=now-g_last;   /* the frame in progress */
  *game=g; return g_run==R_RUN? 1 : 2; }

/* ------------------------------------------------------------------ on screen (main.c fps_overlay_rects) */
/* Seven-segment lines under the FPS counter, as rectangles both renderers clear (gpu_gl.c gpu_gl_fps_overlay,
   snxvk hdr.c). Colour codes in r[4]: 0 back, 1 yellow (FPS), 2 white (real time), 3 green (finished), 4 grey (not
   started), 5 light blue (without loads). y0: where the first line goes (below the FPS counter when it shows) */
int speedrun_overlay_lines(void){ return g_opt_sr==3? 2 : g_opt_sr? 1 : 0; }
/* seven-segment glyph of a character: digits, '-' and the capitals the overlays use (perf_overlay.c); 0 = blank */
static u8 seg_glyph(char c){
  static const u8 digit[10]={0x3F,0x06,0x5B,0x4F,0x66,0x6D,0x7D,0x07,0x7F,0x6F};
  if(c>='0' && c<='9') return digit[c-'0'];
  switch(c){ case '-': return 0x40; case 'A': return 0x77; case 'C': return 0x39; case 'E': return 0x79; case 'F': return 0x71;
    case 'G': return 0x3D; case 'H': return 0x76; case 'L': return 0x38; case 'P': return 0x73; case 'S': return 0x6D; case 'U': return 0x3E; }
  return 0; }
/* width of a line of text without its background box */
int overlay_seg_width(const char* s, float k){
  int dw=(int)(14*k+0.5f), t=(int)(3*k+0.5f), gap=(int)(6*k+0.5f); if(t<2) t=2;
  int total=0; for(const char* p=s;*p;p++) total+= (*p==':' || *p=='.')? t+gap : dw+gap;
  return total-gap; }
int overlay_seg_line(const char* s, int x0, int y0, float k, int col, int (*r)[5], int max){
  int dh=(int)(26*k+0.5f), dw=(int)(14*k+0.5f), t=(int)(3*k+0.5f), gap=(int)(6*k+0.5f), pad=(int)(8*k+0.5f);
  if(t<2) t=2;
  int total=0; for(const char* p=s;*p;p++) total+= (*p==':' || *p=='.')? t+gap : dw+gap;
  total-=gap; int n=0, half=dh/2;
  if(n<max){ r[n][0]=x0-pad; r[n][1]=y0-pad; r[n][2]=total+2*pad; r[n][3]=dh+2*pad; r[n][4]=0; n++; }
  int x=x0;
  for(const char* p=s;*p;p++){
    if(*p==':' || *p=='.'){
      if(*p==':' && n<max){ r[n][0]=x; r[n][1]=y0+dh/4; r[n][2]=t; r[n][3]=t; r[n][4]=col; n++; }
      if(n<max){ r[n][0]=x; r[n][1]= *p==':'? y0+dh*3/4-t : y0+dh-t; r[n][2]=t; r[n][3]=t; r[n][4]=col; n++; }
      x+=t+gap; continue; }
    u8 g=seg_glyph(*p);
    const int seg[7][4]={{x,y0,dw,t},{x+dw-t,y0,t,half+t/2},{x+dw-t,y0+half-t/2,t,dh-half+t/2},{x,y0+dh-t,dw,t},{x,y0+half-t/2,t,dh-half+t/2},{x,y0,t,half+t/2},{x,y0+half-t/2,dw,t}};
    for(int q=0;q<7 && n<max;q++) if(g>>q&1){ r[n][0]=seg[q][0]; r[n][1]=seg[q][1]; r[n][2]=seg[q][2]; r[n][3]=seg[q][3]; r[n][4]=col; n++; }
    x+=dw+gap; }
  return n; }
static void short_time(char* d, size_t n, u64 ns){
  u64 cs=ns/10000000ull; unsigned h=(unsigned)(cs/360000), m=(unsigned)(cs/6000%60), s=(unsigned)(cs/100%60), c=(unsigned)(cs%100);
  if(h) snprintf(d,n,"%u:%02u:%02u.%02u",h,m,s,c); else snprintf(d,n,"%u:%02u.%02u",m,s,c); }
int speedrun_overlay_rects(int W, int H, int below_fps, int (*r)[5], int max){
  (void)W; if(!g_opt_sr || max<=0) return 0;
  float k=(float)H/1080.f; if(k<0.5f) k=0.5f;
  int x0=(int)(16*k+0.5f), y=(int)(16*k+0.5f), step=(int)(52*k+0.5f);
  y+=step*below_fps;   /* lines above: the FPS counter or the performance overlay */
  u64 rt, gt; int st=speedrun_times(&rt,&gt);
  int n=0; char s[32];
  if(g_opt_sr&1){ short_time(s,sizeof s,rt); n+=overlay_seg_line(s,x0,y,k,st==2? 3 : st? 2 : 4,r+n,max-n); y+=step; }
  if(g_opt_sr&2){ short_time(s,sizeof s,gt); n+=overlay_seg_line(s,x0,y,k,st==2? 3 : st? 5 : 4,r+n,max-n); }
  return n; }

/* ------------------------------------------------------------------ game events
   The script calls that matter, by name (MEASURED in traces unless marked):
     Init.CreateAndInitNewGame (iss)      a new file is made (difficulty chosen): the start of a run
     Scenario.OnLoadGameFromSaveData ()   a save (or the checkpoint after a death) is loaded
     Scenario.SetCurrentScenario (s)      area, e.g. s010_cave (Artaria); s2xx_bossrush_* = a Boss Rush fight
     CurrentScenario.OnSubAreaChange (ssssb) old room, old setup, new room, new setup: room, e.g. collision_camera_002
     CurrentScenario.OnBossDeath (s)      a boss or mini-boss died; its spawn point, e.g. SP_RCW_001_chozorobotsoldier
     CurrentScenario.OnEmmy<Area>Dead     an E.M.M.I. died (INFERRED: names from the game's code, not reached in tests)
     CurrentScenario.OnPickedUp           an item was picked up (INFERRED: name from the game's code, not reached)
     CurrentScenario.OnPlayerDead (s)     Samus died
   The run ends at the death of Raven Beak X, the boss whose spawn name has "chozocommanderx" (INFERRED). */
static int has_ci(const char* h, const char* n){
  for(; *h; h++){ const char* a=h; const char* b=n; while(*a && *b && (*a|32)==(*b|32)){ a++; b++; } if(!*b) return 1; } return 0; }
static void cpy(char* d, size_t n, const char* s){ snprintf(d,n,"%s",s? s : ""); }

/* read-only state for the companion hook (companion.h chk_game_state): written on the main thread only */
#define GEV_N 32
static struct chk_game_event g_gev[GEV_N];
static char g_gev_kind[GEV_N][16], g_gev_name[GEV_N][64];
static struct chk_game_state g_gst;
static u32 g_gev_seq;
/* Other in-process consumers: game_event_listen(fn) keeps every script call coming and calls fn(kind, name) on the main
   thread for every game event, with the same kinds and names as the companion ring (newgame load area room item boss
   emmi death). chk_game_state() gives the current area, room and timer.
   Up to 8 listeners; returns 0 when full. Discord Rich Presence is called by game_event itself, also while it is off. */
typedef void (*GameEventFn)(const char* kind, const char* name);
static GameEventFn g_listen[8]; static int g_nlisten;
int game_event_listen(GameEventFn fn){
  for(int i=0;i<g_nlisten;i++) if(g_listen[i]==fn) return 1;
  if(!fn || g_nlisten>=8) return 0;
  g_listen[g_nlisten++]=fn; return 1; }
static void game_event(const char* kind, const char* name){
  u32 i=g_gev_seq%GEV_N; g_gev_seq++;
  cpy(g_gev_kind[i],sizeof g_gev_kind[i],kind); cpy(g_gev_name[i],sizeof g_gev_name[i],name);
  g_gev[i].seq=g_gev_seq; g_gev[i].frame=(u64)(unsigned)g_frames; g_gev[i].kind=g_gev_kind[i]; g_gev[i].name=g_gev_name[i];
  if(g_trace) LOG("speedrun: event %u %s %s\n",g_gev_seq,kind,name? name : "");
  { extern void discord_game_event(const char*,const char*); discord_game_event(kind,name? name : ""); }   /* discord.c, also with its setting off */
  for(int k=0;k<g_nlisten;k++) g_listen[k](kind,name? name : ""); }
const struct chk_game_state* chk_game_state(void){
  struct chk_game_state* g=&g_gst; u64 rt, gt; int st=speedrun_times(&rt,&gt);
  g->struct_size=sizeof *g; g->area=g_area; g->room=g_room; g->run=(u32)st; g->splits=(u32)g_nsplit; g->real_ns=rt; g->game_ns=gt;
  g->event_seq=g_gev_seq; g->event_count= g_gev_seq<GEV_N? g_gev_seq : GEV_N; g->events=g_gev; g->event_ring=GEV_N;
  return g; }

static void split_if(int level, const char* what){ if(g_opt_sr_splits>=level) run_split(what,0); }
static void handle(const SEv* e){
  if(g_trace) LOG("script: %s (%s) %s %s %s | %llx %llx\n",e->name,e->fmt,e->s[0],e->s[1],e->s[2],(unsigned long long)e->x[0],(unsigned long long)e->x[1]);
  const char* n=e->name; char w[160];
  if(!strcmp(n,"Init.CreateAndInitNewGame")){ game_event("newgame",e->s[1]); run_start("new game"); return; }
  if(!strcmp(n,"Scenario.OnLoadGameFromSaveData")){ game_event("load",""); if(g_opt_sr_start==1) run_start("save loaded"); return; }
  if(!strcmp(n,"Scenario.SetCurrentScenario")){
    if(g_opt_sr_start==1 && !strncmp(e->s[0],"s2",2)){ g_area[0]=0; run_start("boss rush fight"); }   /* s201_bossrush_scorpius ... */
    if(!e->s[0][0]) return;
    int first=g_new_area || !g_area[0]; g_new_area=0; if(!strcmp(e->s[0],g_area)) return;
    cpy(g_area,sizeof g_area,e->s[0]); g_room[0]=0; game_event("area",g_area);
    if(!first){ snprintf(w,sizeof w,"area %s",g_area); split_if(2,w); }
    return; }
  if(!strcmp(n,"CurrentScenario.OnSubAreaChange")){
    const char* to=e->s[2]; if(!to[0] || !strcmp(to,"GLOBAL")) return;
    int moved=e->s[0][0]!=0 && !g_new_room; g_new_room=0;   /* an empty old room: the area was just loaded */
    if(!strcmp(to,g_room)) return;
    cpy(g_room,sizeof g_room,to); game_event("room",g_room);
    if(moved){ snprintf(w,sizeof w,"room %s",g_room); split_if(3,w); }
    return; }
  if(!strcmp(n,"CurrentScenario.OnBossDeath")){
    game_event("boss",e->s[0]); snprintf(w,sizeof w,"boss %s",e->s[0]);
    if(has_ci(e->s[0],"chozocommanderx")) run_split(w,1); else split_if(0,w);
    return; }
  if(!strncmp(n,"CurrentScenario.OnEmmy",22) && strlen(n)>26 && !strcmp(n+strlen(n)-4,"Dead")){
    game_event("emmi",n+22); snprintf(w,sizeof w,"E.M.M.I. %s",n+22); split_if(0,w); return; }
  if(!strcmp(n,"CurrentScenario.OnPickedUp")){
    game_event("item",e->s[0]); snprintf(w,sizeof w,"item %s",e->s[0]); split_if(1,w); return; }
  if(!strcmp(n,"CurrentScenario.OnPlayerDead")){ game_event("death",e->s[0]); return; }
}

/* main.c vi_show_buffer, after the pacing wait, on the main thread only (as companion_frame) */
void speedrun_frame(void){
  if(g_trace<0) g_trace= getenv("SWR_TRACE_SCRIPT")!=NULL;
  extern int companion_active(void), g_opt_discord;
  KThread* t=kthread_cur(); if(!t || !t->is_main) return;
  if(!g_ev_lock_ok){ g_ev_lock_ok=1; pm_init(&g_ev_lock); pm_init(&g_ls_lock); }
  g_full= g_opt_sr || g_opt_livesplit || g_trace || g_nlisten || g_opt_discord || companion_active();
  { static int tried, said; if(!tried){ tried=1; extern void* g_code_mod;
      g_cb_slot= g_code_mod? (ScriptCb*)plat_dl_sym(g_code_mod,"swr_script_cb") : NULL; }
    if(!g_cb_slot && g_full && !said){ said=1; LOG("speedrun: this game code was made before the speedrun patch: splits come with its next rebuild (PLAY on the Play screen); the timer still runs\n"); } }
  { ScriptCb cb= g_full? script_cb : note_cb; if(g_cb_slot && *g_cb_slot!=cb) *g_cb_slot=cb; }
  if(g_opt_livesplit && !g_ls_thread){ g_ls_thread=1; plat_thread(ls_thread,NULL,256*1024); }
  if(g_full){
    u64 now=plat_ns(), fr=(u64)(unsigned)g_frames;
    u64 psl= g_lastf==(u64)-1? 1 : fr-g_lastf; g_lastf=fr;
    if(g_run==R_RUN){ u64 dt=now-g_last;
      if(psl<=1 && dt<100000000ull) g_game_ns+=dt;   /* else: a loading screen (another thread presented) or a load behind a black screen */
      if(now-g_last_ls>500000000ull){ g_last_ls=now; char gt[32]; fmt_time(gt,sizeof gt,g_game_ns); ls_send("setgametime %s",gt); } }
    g_last=now; }
  SEv ev[SEV_N]; int n=0, lost=0;
  pm_lock(&g_ev_lock); n=g_ev_n; memcpy(ev,g_ev,(size_t)n*sizeof *ev); g_ev_n=0; lost=g_ev_lost; g_ev_lost=0; pm_unlock(&g_ev_lock);
  if(lost) LOG("speedrun: %d script calls not seen (queue full)\n",lost);
  for(int i=0;i<n;i++) handle(&ev[i]);
}
