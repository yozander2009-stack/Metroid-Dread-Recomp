/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Discord Rich Presence ([Graphics] discord_presence, off by default): Discord shows the area, the boss being fought
   and the time played.

   No Discord SDK: the desktop Discord app listens on a local IPC endpoint (Windows: the named pipe
   \\.\pipe\discord-ipc-N; Linux: the Unix socket $XDG_RUNTIME_DIR/discord-ipc-N, also inside the Flatpak and Snap
   folders, N = 0..9). Each message is {u32 opcode, u32 length} little-endian + JSON: 0 handshake {"v":1,"client_id"},
   1 frame (commands, Discord's replies), 2 close, 3 ping, 4 pong. After the handshake Discord answers READY, then
   SET_ACTIVITY sets what friends see. A thread here does all of it: it starts the first time the setting is on,
   looks for Discord every 10 s, sends only when the text changes (at most once per 4 s: Discord allows 5 updates per
   20 s), and clears the activity and disconnects when the setting goes off. With the setting off, or no Discord
   running, nothing is sent anywhere.

   What it shows. Area: speedrun.c's game events (Scenario.SetCurrentScenario, s010_cave = Artaria, ...;
   s2xx_bossrush_* = Boss Rush). They are followed with the setting off too, so turning it on during play shows the right
   area and start time at once. Boss: the boss music that is playing (audio.c tells streams s_boss_* apart by their
   ADPCM coefficients; discord_boss_heard), so it covers every boss and mini-boss fight, also in Boss Rush, and ends
   when the music does. Time: from the moment a save was loaded or a new game started.
   The application ID ([Graphics] discord_app_id) names the game in Discord: the owner's Discord application. */
#include "rt.h"
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <errno.h>
#endif

/* the game's own Discord application (made by the project owner); PLACEHOLDER until it exists: with it empty and no
   discord_app_id in the .ini, nothing is sent */
#define DISCORD_APP_DEFAULT "1583895277096669257"
int g_opt_discord=0;                 /* discord_presence */
char g_opt_discord_app[32]=DISCORD_APP_DEFAULT;   /* discord_app_id: Discord application ID (digits); empty in the .ini = this default */
const char* discord_default_app(void){ return DISCORD_APP_DEFAULT; }
char g_opt_discord_image[64]="logo"; /* discord_image: art asset key of that application, or an https URL */

/* ------------------------------------------------------------------ what to show (any thread) */
static PMutex g_lk; static volatile int g_lk_ok;
static char g_area[48];              /* scenario id, e.g. s010_cave; empty = not in a game yet */
static volatile int g_boss; static volatile u64 g_boss_ns;   /* last boss music heard (index into BOSSES) and when */
static time_t g_start;               /* Unix time a game was started or loaded from the menu, 0 = the process start */
static volatile int g_loading;       /* a save or new game was started from the menu, the scenario isn't there yet */
static volatile u64 g_died_ns;       /* Samus died (until the reload is back in the game, or 30 s without a load) */
static volatile int g_reloaded;      /* the reload after that death started */
static time_t g_proc_start;
static volatile int g_in_game;       /* a scenario is loaded (main.c swr_in_scenario, read on the main thread) */
/* in a game, also while the game reloads after a death */
static int in_game(void){
  if(g_in_game) return 1;
  u64 d=g_died_ns; return d && (g_reloaded || plat_ns()-d<30000000000ull); }
static int g_trace=-1;               /* SWR_TRACE_DISCORD=1: log each frame sent and received */

static void lk_init(void){ if(!g_lk_ok){ pm_init(&g_lk); g_lk_ok=1; } }

static const struct { const char* id; const char* name; } AREAS[]={
  {"s010_cave","Artaria"},{"s020_magma","Cataris"},{"s030_baselab","Dairon"},{"s040_aqua","Burenia"},{"s050_forest","Ghavoran"},
  {"s060_quarantine","Elun"},{"s070_basesanc","Ferenia"},{"s080_shipyard","Hanubia"},{"s090_skybase","Itorash"},{NULL,NULL}};
/* boss music: stream file name (sounds/streams/<key>...) -> name; longer keys first where one starts another */
static const struct { const char* key; const char* name; } BOSSES[]={
  {NULL,NULL},
  {"s_boss_scorpius","Corpius"},{"s_boss_kraid","Kraid"},{"s_boss_cooldown-x","Experiment No. Z-57"},
  {"s_boss_mid_hydrogiga","Drogyga"},{"s_boss_mid_chozorobotsoldier","Chozo Soldier"},{"s_boss_mid_chozowarrior-x","Chozo Warrior"},
  {"s_boss_mid_supergoliath-x","Golzuna"},{"s_boss_mid_superquetzoa-x","Escue"},{"s_boss_commander_x","Raven Beak X"},
  {"s_boss_commander","Raven Beak"}};
#define NBOSS ((int)(sizeof BOSSES/sizeof BOSSES[0]))

/* audio.c: the boss a stream file belongs to (its name without folder), 0 = none */
int discord_boss_of_stream(const char* file){
  for(int i=1;i<NBOSS;i++){ size_t k=strlen(BOSSES[i].key); if(!strncmp(file,BOSSES[i].key,k)) return i; }
  return 0; }
/* audio.c asks whether to tell boss music apart (builds its coefficient table then) */
int discord_wants_audio(void){ return g_opt_discord && g_opt_discord_app[0]; }
/* audio.c, once per audio frame while discord_wants_audio: the boss whose music plays (0 = none) */
void discord_boss_heard(int boss){ if(boss>0 && boss<NBOSS){ g_boss=boss; g_boss_ns=plat_ns(); } }

/* speedrun.c game_event (main thread): "newgame", "load", "area" s010_cave, "boss" (a boss died), "death", ... */
void discord_game_event(const char* kind, const char* name){
  if(!kind) return;
  lk_init(); pm_lock(&g_lk);
  /* from the menu: the play time starts. In a game (reload after a death, a checkpoint) it goes on */
  /* a load soon after a death is the game's reload: not a new session, the area stays */
  if(!strcmp(kind,"death")){ g_died_ns=plat_ns(); g_reloaded=0; }
  else if(!strcmp(kind,"newgame") || !strcmp(kind,"load")){
    if(g_died_ns && plat_ns()-g_died_ns<30000000000ull) g_reloaded=1;
    else { g_died_ns=0; if(!g_in_game){ g_start=time(NULL); g_loading=1; } } }
  else if(!strcmp(kind,"area")) snprintf(g_area,sizeof g_area,"%s",name? name : "");
  pm_unlock(&g_lk);
  if(!strcmp(kind,"boss") || !strcmp(kind,"death")) g_boss_ns=0; }

/* JSON string body, escaped */
static void jcat(char* d, size_t n, const char* s){
  size_t l=strlen(d);
  for(; *s && l+7<n; s++){ unsigned char c=(unsigned char)*s;
    if(c=='"' || c=='\\'){ d[l++]='\\'; d[l++]=(char)c; }
    else if(c<32){ l+=(size_t)snprintf(d+l,n-l,"\\u%04x",c); }
    else d[l++]=(char)c; }
  d[l]=0; }
/* the activity object for the current state (no nonce, no pid: compared with the last one sent) */
static void build_activity(char* out, size_t n){
  char area[48]; time_t st; pm_lock(&g_lk); snprintf(area,sizeof area,"%s",g_area); st=g_start; pm_unlock(&g_lk);
  int boss= g_boss_ns && plat_ns()-g_boss_ns<3000000000ull? g_boss : 0;   /* the music stopped 3 s ago: the fight is over */
  const char* details=NULL; char state[96]="";
  int in=in_game();
  if(!in && g_loading){ details="Loading"; boss=0; }
  else if(!in){ details="Main menu"; boss=0; st=0; }   /* the menu counts from the start of the program */
  else if(!strncmp(area,"s2",2) && strstr(area,"bossrush")) details="Boss Rush";
  else { for(int i=0;AREAS[i].id;i++) if(!strcmp(area,AREAS[i].id)){ details=AREAS[i].name; break; } }   /* none: game code without the script patch */
  if(!st) st=g_proc_start;
  if(boss) snprintf(state,sizeof state,"Fighting %s",BOSSES[boss].name);
  snprintf(out,n,"{");
  if(details){ strncat(out,"\"details\":\"",n-strlen(out)-1); jcat(out,n,details); strncat(out,"\",",n-strlen(out)-1); }
  if(state[0]){ strncat(out,"\"state\":\"",n-strlen(out)-1); jcat(out,n,state); strncat(out,"\",",n-strlen(out)-1); }
  size_t l=strlen(out); snprintf(out+l,n-l,"\"timestamps\":{\"start\":%lld},\"assets\":{",(long long)st);
  if(g_opt_discord_image[0]){ strncat(out,"\"large_image\":\"",n-strlen(out)-1); jcat(out,n,g_opt_discord_image); strncat(out,"\",",n-strlen(out)-1); }
  strncat(out,"\"large_text\":\"Metroid Dread (PC)\"}}",n-strlen(out)-1); }

/* ------------------------------------------------------------------ the IPC connection */
#ifdef _WIN32
typedef HANDLE Conn; static const Conn C_BAD=INVALID_HANDLE_VALUE;
static Conn c_open(char* where, size_t wn){
  for(int i=0;i<10;i++){ char p[64]; snprintf(p,sizeof p,"\\\\.\\pipe\\discord-ipc-%d",i);
    HANDLE h=CreateFileA(p,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,0,NULL);
    if(h!=INVALID_HANDLE_VALUE){ snprintf(where,wn,"%s",p); return h; } }
  return C_BAD; }
static int c_write(Conn c, const void* b, size_t n){ DWORD w=0; return WriteFile(c,b,(DWORD)n,&w,NULL) && w==n; }
static long c_avail(Conn c){ DWORD a=0; if(!PeekNamedPipe(c,NULL,0,NULL,&a,NULL)) return -1; return (long)a; }   /* -1 = closed */
static int c_read(Conn c, void* b, size_t n){ size_t got=0; while(got<n){ DWORD r=0; if(!ReadFile(c,(char*)b+got,(DWORD)(n-got),&r,NULL) || !r) return 0; got+=r; } return 1; }
static void c_close(Conn c){ CloseHandle(c); }
static long c_pid(void){ return (long)GetCurrentProcessId(); }
#else
typedef int Conn; static const Conn C_BAD=-1;
static Conn c_open(char* where, size_t wn){
  const char* envs[]={"XDG_RUNTIME_DIR","TMPDIR","TMP","TEMP"};
  const char* subs[]={"","app/com.discordapp.Discord/","snap.discord/","app/com.discordapp.DiscordCanary/",".flatpak/dev.vencord.Vesktop/xdg-run/"};
  for(int e=0;e<5;e++){ const char* base= e<4? getenv(envs[e]) : "/tmp"; if(!base || !base[0]) continue;
    for(int s=0;s<(int)(sizeof subs/sizeof subs[0]);s++) for(int i=0;i<10;i++){
      struct sockaddr_un a; memset(&a,0,sizeof a); a.sun_family=AF_UNIX;
      int k=snprintf(a.sun_path,sizeof a.sun_path,"%s%s%sdiscord-ipc-%d",base,base[strlen(base)-1]=='/'? "" : "/",subs[s],i);
      if(k<=0 || k>=(int)sizeof a.sun_path || access(a.sun_path,F_OK)) continue;
      int fd=socket(AF_UNIX,SOCK_STREAM,0); if(fd<0) return C_BAD;
      if(connect(fd,(struct sockaddr*)&a,sizeof a)==0){ snprintf(where,wn,"%s",a.sun_path); return fd; }
      close(fd); } }
  return C_BAD; }
static int c_write(Conn c, const void* b, size_t n){ size_t o=0; while(o<n){ ssize_t k=send(c,(const char*)b+o,n-o,MSG_NOSIGNAL); if(k<=0){ if(k<0 && errno==EINTR) continue; return 0; } o+=(size_t)k; } return 1; }
static long c_avail(Conn c){ char x; ssize_t k=recv(c,&x,1,MSG_PEEK|MSG_DONTWAIT); if(k>0) return 1; if(k==0) return -1; return (errno==EAGAIN || errno==EWOULDBLOCK || errno==EINTR)? 0 : -1; }
static int c_read(Conn c, void* b, size_t n){ size_t o=0; while(o<n){ ssize_t k=recv(c,(char*)b+o,n-o,0); if(k<=0){ if(k<0 && errno==EINTR) continue; return 0; } o+=(size_t)k; } return 1; }
static void c_close(Conn c){ close(c); }
static long c_pid(void){ return (long)getpid(); }
#endif

static int send_frame(Conn c, u32 op, const char* json){
  size_t n=strlen(json); u8 h[8]; for(int i=0;i<4;i++){ h[i]=(u8)(op>>(8*i)); h[4+i]=(u8)((u32)n>>(8*i)); }
  if(g_trace>0) LOG("discord: send op %u %s\n",op,json);
  return c_write(c,h,8) && c_write(c,json,n); }
/* one frame from Discord: opcode, JSON in buf (cut to its size); 0 = connection gone */
static int recv_frame(Conn c, u32* op, char* buf, size_t bn){
  u8 h[8]; if(!c_read(c,h,8)) return 0;
  u32 o=(u32)h[0]|(u32)h[1]<<8|(u32)h[2]<<16|(u32)h[3]<<24, n=(u32)h[4]|(u32)h[5]<<8|(u32)h[6]<<16|(u32)h[7]<<24;
  if(n>1u<<20) return 0;
  size_t keep= n<bn-1? n : bn-1; if(!c_read(c,buf,keep)) return 0; buf[keep]=0;
  for(size_t left=n-keep; left; ){ char sk[256]; size_t k= left<sizeof sk? left : sizeof sk; if(!c_read(c,sk,k)) return 0; left-=k; }
  *op=o; if(g_trace>0) LOG("discord: got op %u %s\n",o,buf); return 1; }

static volatile int g_thread;
static void discord_thread(void* arg){
  (void)arg; Conn c=C_BAD; int ready=0, said=0, refused=0; u64 next_try=0, last_send=0, nonce=0;
  char last[1024]="", pend[1024]="", act[1024], msg[1400], buf[2048], where[160]=""; u64 pend_ns=0;
  for(;;){
    int on=discord_wants_audio(); u64 now=plat_ns();
    if(!on){
      if(c!=C_BAD){ if(ready){ snprintf(msg,sizeof msg,"{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%ld},\"nonce\":\"%llu\"}",c_pid(),(unsigned long long)++nonce); send_frame(c,1,msg); }
        c_close(c); c=C_BAD; ready=0; last[0]=0; LOG("discord: presence off, disconnected\n"); }
      said=0; plat_sleep_ns(250000000); continue; }
    if(c==C_BAD){
      if(now<next_try){ plat_sleep_ns(250000000); continue; }
      c=c_open(where,sizeof where);
      if(c==C_BAD){ if(!said){ said=1; LOG("discord: Discord is not running (no discord-ipc endpoint); looking again every 10 s\n"); } next_try=now+10000000000ull; continue; }
      snprintf(msg,sizeof msg,"{\"v\":1,\"client_id\":\"");
      jcat(msg,sizeof msg,g_opt_discord_app); strncat(msg,"\"}",sizeof msg-strlen(msg)-1);
      if(!send_frame(c,0,msg)){ c_close(c); c=C_BAD; next_try=now+10000000000ull; continue; }
      ready=0; last[0]=0; u64 t0=plat_ns();
      while(!ready && c!=C_BAD && plat_ns()-t0<10000000000ull){
        long a=c_avail(c); if(a<0) break; if(!a){ plat_sleep_ns(50000000); continue; }
        u32 op; if(!recv_frame(c,&op,buf,sizeof buf)) break;
        if(op==1 && strstr(buf,"\"READY\"")) ready=1;
        else if(op==2){ if(!refused) LOG("discord: Discord refused the connection (check discord_app_id): %.200s; trying again every 60 s\n",buf); refused=2; break; } }
      if(!ready){ c_close(c); c=C_BAD;
        if(refused==2){ refused=1; next_try=plat_ns()+60000000000ull; continue; }
        if(!said) LOG("discord: no answer from Discord on %s; trying again in 30 s\n",where);
        said=1; next_try=plat_ns()+30000000000ull; continue; }
      said=0; refused=0; LOG("discord: connected to Discord (%s)\n",where); }
    /* Discord's messages: pings, replies to SET_ACTIVITY, close */
    for(;;){ long a=c_avail(c); if(a==0) break;
      u32 op; if(a<0 || !recv_frame(c,&op,buf,sizeof buf)){ LOG("discord: connection to Discord lost\n"); c_close(c); c=C_BAD; ready=0; next_try=plat_ns()+5000000000ull; break; }
      if(op==3){ send_frame(c,4,buf); }
      else if(op==2){ LOG("discord: Discord closed the connection: %.200s\n",buf); c_close(c); c=C_BAD; ready=0; next_try=plat_ns()+30000000000ull; break; }
      else if(op==1 && strstr(buf,"\"evt\":\"ERROR\"")) LOG("discord: Discord reports an error: %.300s\n",buf); }
    if(c==C_BAD) continue;
    build_activity(act,sizeof act);
    if(strcmp(act,pend)){ snprintf(pend,sizeof pend,"%s",act); pend_ns=now; }   /* sent once it has held for 1 s: a load passes through short states */
    if(strcmp(pend,last) && (!last[0] || now-pend_ns>=1000000000ull) && (!last_send || now-last_send>=4000000000ull)){
      snprintf(msg,sizeof msg,"{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%ld,\"activity\":%s},\"nonce\":\"%llu\"}",c_pid(),pend,(unsigned long long)++nonce);
      if(!send_frame(c,1,msg)){ LOG("discord: connection to Discord lost\n"); c_close(c); c=C_BAD; ready=0; next_try=now+5000000000ull; continue; }
      snprintf(last,sizeof last,"%s",pend); last_send=now; }
    plat_sleep_ns(250000000); } }

/* main.c vi_show_buffer, once per present: starts the thread the first time the setting is on. What to show is followed
   from the first frame on, also with the setting off (discord_game_event comes from speedrun.c either way) */
int swr_in_scenario(void);                                      /* main.c */
void discord_frame(void){
  KThread* t=kthread_cur(); if(!t || !t->is_main) return;   /* the loading thread presents too */
  if(!g_proc_start) g_proc_start=time(NULL);
  g_in_game=swr_in_scenario();
  if(g_in_game){ g_loading=0; if(g_reloaded){ g_reloaded=0; g_died_ns=0; } }
  if(!g_opt_discord || g_thread) return;
  if(!g_opt_discord_app[0]){ static int said; if(!said){ said=1; LOG("discord: discord_presence is on but discord_app_id is empty: nothing is sent\n"); } return; }
  if(g_trace<0) g_trace= getenv("SWR_TRACE_DISCORD")!=NULL;
  lk_init(); g_thread=1;
  if(plat_thread(discord_thread,NULL,256*1024)){ WARN("discord: no thread: presence is off\n"); } }
