/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* Randovania's game connection (auto-tracker, multiworld, chat messages). On a console a game module (Exlaunch) adds
   the Lua library RemoteLua and a TCP server on port 6969; Randovania connects to it when the player picks
   "Dread > Ryujinx". This is a new implementation of the same protocol (written from its public description, no code
   taken from that module):
   - the game patch dread/randovania.py (revision 5) calls swr_randovania_lua right after the game opens its Lua
     libraries (F_90B3D50), before system/scripts/init.lc runs: GameVersion, RemoteLua, OdrDebug, OdrPickups, OdrMap,
     OdrSound and a small debug table are made there by a Lua chunk (RL_LUA) that gets seven host functions;
   - the host functions live at guest addresses past the end of main (no module or code there), so the game calls them
     like any Lua C function through its dispatch table;
   - a thread serves 127.0.0.1:6969 (and [::1]:6969). Lua sent by Randovania runs on the game thread inside
     RemoteLua.Update (scheduled with Game.AddGUISF like the console's), with the game's own loadstring and pcall.
   Only a seed whose Lua calls RemoteLua.Init (Randovania's "enable remote Lua", set for the auto-tracker and
   multiworld) opens the port. Packets: one type byte, little-endian lengths: 1 handshake (reply 01 RR), 3 Lua
   (reply 03 RR SS len24 data), 4 keep-alive, 2 / 5-8 game events, 9 malformed. A client that sends nothing for 10 s
   is dropped, except while its Lua waits for the game thread (loading screens).
   A new connection counts only once its first packet is a handshake: until then it waits in g_pend, runs nothing and
   leaves the connected client alone. Any program on this PC can reach the port, a web page in a browser too; what a
   browser sends first (HTTP, TLS) never starts with a 01 byte, so it is closed there. */
#include "rt.h"
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <unistd.h>
#include <errno.h>
#endif

/* the game's Lua 5.1 API (decomp data/library_symbols.csv) */
#define G_LUA_TOINTEGER  0x90A6A70ull
#define G_LUA_TOBOOLEAN  0x90A6BC0ull
#define G_LUA_TOLSTRING  0x90A6CF0ull
#define G_LUA_PUSHNIL    0x90A75B0ull
#define G_LUA_PUSHLSTR   0x90A7620ull
#define G_LUA_PUSHCCLOS  0x90A7840ull
#define G_LUA_PUSHBOOL   0x90A7920ull
#define G_LUA_SETTOP     0x90A5A50ull
#define G_LUA_PCALL      0x90A8A80ull
#define G_LUAL_LOADBUF   0x90AA7A0ull

#define RL_PORT 6969
#define RL_MAX_CODE (1u<<20)     /* larger Lua is refused with a MALFORMED packet */
#define RL_PIECE 2048            /* Lua handed to the game in pieces this big (guest stack) */
#define RL_EVQ_MAX (1u<<20)

#define G_LUA_GETTOP     0x90A5A40ull
#define G_LUA_TONUMBER   0x90A6920ull   /* lua_Number is a float in this game */

/* other game functions (offsets from main: the console module's 2.1.0 list) */
#define M_CALL_LUA        0x000790ull   /* CallFunctionWithArguments(name, fmt, ...) */
#define M_HASH_STRING     0x0003D4ull   /* CStrId from a C string: (out, str, true) */
#define M_CRC64           0x001570ull   /* (str, len) */
#define M_ATTACH_MATFX    0x1457FCull   /* (effect, renderModel, matchMaterials) */
#define M_DETACH_MATFX    0x14580Cull   /* (effect, renderModel) */
#define M_GET_GUN_NAME    0x8407FCull   /* CStrId* (gun) */
#define M_PLAY_FX         0xD7C828ull   /* (actor, &fxName, 0) */
#define M_MAP_MANAGER     0xE8D8B0ull   /* mapManager () */
#define M_ADD_MAP_TUTO    0xEA6314ull   /* (mapManager, type) */
#define M_GROW_ICONS      0xB48944ull   /* (iconTable, capacity) */
#define M_BB_SECTION      0x10472E0ull  /* section (blackboard, &sectionId) */
#define M_BB_GET_V3       0x395D3Cull   /* bool (section, key, out) */
#define M_BB_SET_PROP     0x332C80ull   /* (section, key, &typedValue) */
#define M_BB_PROP_KEY     0xAE9A10ull   /* (outKey, prop, prefix) */
#define M_PAUSE_CHANNELS  0x108464ull   /* (soundManager, pause, &mask) */
/* GOT slots */
#define S_GAME            0x1CBA088ull
#define S_STRING_POOL     0x1CBA068ull
#define S_KEY_PREFIX      0x1CBA090ull
#define S_PROP_PLAYER_POS 0x1D09DC8ull
#define S_SOUND_MANAGER   0x1CBAFD0ull
static const u64 S_SPIN_FX[3]={0x1CF6E40ull,0x1CF6E38ull,0x1CF6E48ull};   /* wide, plasma, wave */

enum { N_RET, N_INIT, N_POLL, N_REPLY, N_CONN, N_SEND, N_FLAG, N_ODR, N_SNDCB, N_COUNT };
static u64 g_slot[N_COUNT];       /* guest addresses of the host functions */
static int g_ready;
static u64 g_main;                /* main's base */
static u64 g_scratch;             /* a guest page for the spin attack's vanilla beam names */
#define M(o) (g_main+(o))

/* ---- calls into the game ---- */
static int gcall(CPU* c, u64 fn){   /* 1 = returned; 0 = a Lua error unwound past us: return at once */
  /* a recompiled function can also end by handing the dispatcher its next address (an indirect tail call): keep
     dispatching until it comes back to the sentinel. A stack pointer above ours means a longjmp went past us */
  u64 lr=c->x[30], sp=c->x[31]; c->x[30]=g_slot[N_RET]; swr_lookup(c,fn)(c,fn);
  while(c->pc!=g_slot[N_RET]){ if(!c->pc || c->x[31]>sp) return 0; u64 p=c->pc; swr_lookup(c,p)(c,p); }
  c->x[30]=lr; return 1; }
/* a hook runs the game's own function: the same, to its own return address (1 = it returned there) */
static int ocall(CPU* c, GuestFn f, u64 e){
  u64 lr=c->x[30], sp=c->x[31]; f(c,e);
  while(c->pc!=lr || c->x[31]!=sp){ if(!c->pc || c->x[31]>sp) return 0; u64 p=c->pc; swr_lookup(c,p)(c,p); }
  return 1; }
static void native_ret(CPU* c, int nres){ c->x[0]=(u64)nres; c->pc=c->x[30]; }
static void ret_stub(CPU* c, u64 e){ (void)e; c->pc=g_slot[N_RET]; }

/* scratch below the guest stack pointer; the callee's frames go below it */
static u64 stack_take(CPU* c, u64 n){ c->x[31]=(c->x[31]-n)&~(u64)15; return c->x[31]; }

static int lua_str(CPU* c, u64 L, int idx, u64* s, u64* len){
  u64 sp=c->x[31], lp=stack_take(c,16); *(u64*)GP(lp)=0;
  c->x[0]=L; c->x[1]=(u64)(i64)idx; c->x[2]=lp;
  int ok=gcall(c,G_LUA_TOLSTRING); c->x[31]=sp; if(!ok) return -1;
  *s=c->x[0]; *len= *s? *(u64*)GP(lp) : 0; return *s!=0; }

/* ---- shared with the network thread ---- */
static PMutex g_lk;
static int g_started;             /* RemoteLua.Init ran */
static volatile int g_state;      /* 0 not started, 1 waiting for Randovania, 2 connected, 3 port in use */
static int g_interest;            /* handshake byte: bit0 logs, bit1 game events */
static u32 g_gen;                 /* client generation */
static u8* g_req; static u32 g_req_len, g_req_gen; static int g_req_on;   /* Lua waiting for the game thread */
static u32 g_run_gen;             /* g_req_gen of the Lua the game thread took last */
static u8* g_rep; static u32 g_rep_len; static int g_rep_ok, g_rep_on;     /* its reply, for the network thread */
static u8* g_evq; static u32 g_evq_len;                                     /* game events to send */
static int g_log_lua, g_item_popups=1;
static u64 g_conn_ns; static char g_peer[64];

int rdv_remote_state(void){ return g_state; }
int rdv_remote_item_popups(void){ return g_item_popups; }

static void evq_add(u8 type, const u8* p, u32 n){
  pm_lock(&g_lk);
  int want= g_state==2 && (type==2? (g_interest&1) : (g_interest&2));
  if(want && g_evq_len+5+n<=RL_EVQ_MAX){
    u8* q=realloc(g_evq,g_evq_len+5+n);
    if(q){ g_evq=q; q+=g_evq_len; q[0]=type; q[1]=(u8)n; q[2]=(u8)(n>>8); q[3]=(u8)(n>>16); q[4]=(u8)(n>>24); memcpy(q+5,p,n); g_evq_len+=5+n; } }
  pm_unlock(&g_lk); }

/* ---- host functions called from the game's Lua (x0 = lua_State) ---- */
static void net_start(void);
static void n_init(CPU* c, u64 e){ (void)e;
  if(!g_started){ g_started=1; LOG("randovania: game connection on, waiting for Randovania (Dread > Ryujinx) on port %d\n",RL_PORT); net_start(); }
  native_ret(c,0); }

static void n_poll(CPU* c, u64 e){ (void)e;   /* Poll(i) -> piece i of the waiting Lua, or nil */
  u64 L=c->x[0]; c->x[1]=1; if(!gcall(c,G_LUA_TOINTEGER)) return; i64 i=(i64)c->x[0];
  u8 piece[RL_PIECE]; u32 n=0; int have=0;
  pm_lock(&g_lk);
  if(g_req_on && i==0) g_run_gen=g_req_gen;
  if(g_req_on && i>=0 && g_run_gen==g_req_gen){ u64 off=(u64)i*RL_PIECE; if(off<g_req_len || (off==0 && g_req_len==0)){ have=1; n=(u32)((g_req_len-off)<RL_PIECE? g_req_len-off : RL_PIECE); memcpy(piece,g_req+off,n); } }
  pm_unlock(&g_lk);
  if(!have){ c->x[0]=L; if(!gcall(c,G_LUA_PUSHNIL)) return; native_ret(c,1); return; }
  u64 sp=c->x[31], b=stack_take(c,RL_PIECE+16); memcpy(GP(b),piece,n);
  c->x[0]=L; c->x[1]=b; c->x[2]=n; int ok=gcall(c,G_LUA_PUSHLSTR); c->x[31]=sp; if(!ok) return;
  native_ret(c,1); }

static void n_reply(CPU* c, u64 e){ (void)e;  /* Reply(ok, text) */
  u64 L=c->x[0]; c->x[1]=1; if(!gcall(c,G_LUA_TOBOOLEAN)) return; int okv=(int)(u32)c->x[0];
  u64 s=0, len=0; int r=lua_str(c,L,2,&s,&len); if(r<0) return;
  if(len>0xFFFFFF) len=0xFFFFFF;   /* the reply length has three bytes */
  pm_lock(&g_lk);
  if(g_req_on && g_run_gen==g_req_gen){   /* else the client that sent this Lua is gone and a new one's waits: not its reply */
    u8* q=malloc(len? len : 1);
    if(q){ if(len) memcpy(q,GP(s),len); free(g_rep); g_rep=q; g_rep_len=(u32)len; g_rep_ok=okv; g_rep_on=1; }
    g_req_on=0; }
  pm_unlock(&g_lk);
  native_ret(c,0); }

static void n_conn(CPU* c, u64 e){ (void)e;
  c->x[1]= g_state==2; if(!gcall(c,G_LUA_PUSHBOOL)) return; native_ret(c,1); }

static void n_send(CPU* c, u64 e){ (void)e;   /* Send(type, text) */
  u64 L=c->x[0]; c->x[1]=1; if(!gcall(c,G_LUA_TOINTEGER)) return; i64 t=(i64)c->x[0];
  u64 s=0, len=0; int r=lua_str(c,L,2,&s,&len); if(r<0) return;
  if(r>0 && (t==2 || (t>=5 && t<=8)) && len<RL_EVQ_MAX) evq_add((u8)t,GP(s),(u32)len);
  native_ret(c,0); }

static void n_flag(CPU* c, u64 e){ (void)e;   /* Flag(which, on): 1 Lua logging, 2 item popups, 3 connection shown */
  u64 L=c->x[0]; c->x[1]=1; if(!gcall(c,G_LUA_TOINTEGER)) return; i64 w=(i64)c->x[0];
  c->x[0]=L; c->x[1]=2; if(!gcall(c,G_LUA_TOBOOLEAN)) return; int on=(int)(u32)c->x[0];
  if(w==1) g_log_lua=on;
  else if(w==2){ if(g_item_popups!=on) LOG("randovania: item pickup messages %s\n",on? "shown" : "as short popups"); g_item_popups=on; }
  native_ret(c,0); }

static int lua_int(CPU* c, u64 L, int idx, i64* v){ c->x[0]=L; c->x[1]=(u64)(i64)idx; if(!gcall(c,G_LUA_TOINTEGER)) return 0; *v=(i64)c->x[0]; return 1; }
static int lua_num(CPU* c, u64 L, int idx, float* v){ c->x[0]=L; c->x[1]=(u64)(i64)idx; if(!gcall(c,G_LUA_TONUMBER)) return 0; *v=c->v[0].f[0]; return 1; }
static int lua_bool(CPU* c, u64 L, int idx, int* v){ c->x[0]=L; c->x[1]=(u64)(i64)idx; if(!gcall(c,G_LUA_TOBOOLEAN)) return 0; *v=(int)(u32)c->x[0]; return 1; }

/* guest strings for a call, below the stack pointer; the caller restores sp */
static u64 stack_str(CPU* c, const char* s){ size_t n=strlen(s)+1; u64 a=stack_take(c,n); memcpy(GP(a),s,n); return a; }

/* Odr(which, ...): 1 OdrMap.MarkMapTutoDone(type), 2 OdrMap.MarkAreaVisited(scenario, has, x, y, z),
   3 OdrSound.PauseChannel(channel, pause). The Lua side checks the arguments. Returns a boolean. */
static void n_odr(CPU* c, u64 e){ (void)e;
  u64 L=c->x[0], sp=c->x[31]; i64 w=0; int done=0;
  if(!lua_int(c,L,1,&w)) return;
  if(w==1){ i64 type=0; if(!lua_int(c,L,2,&type)) return;
    if(!gcall(c,M(M_MAP_MANAGER))) return;
    u64 mm=c->x[0];
    if(mm){ c->x[0]=mm; c->x[1]=(u64)(u32)type; if(!gcall(c,M(M_ADD_MAP_TUTO))) return; done=1; } }
  else if(w==2){ u64 s=0, len=0; int has=0; float p[3]={0,0,0};
    if(lua_str(c,L,2,&s,&len)<=0 || !lua_bool(c,L,3,&has)) return;
    for(int k=0;k<3;k++) if(!lua_num(c,L,4+k,&p[k])) return;
    u64 gs=gr64(M(S_GAME)), game= gs? gr64(gs) : 0, prop=gr64(M(S_PROP_PLAYER_POS));
    if(game && prop && !*(u8*)GP(game+0xA50)){   /* the game skips Blackboard writes while +0xA50 is set */
      u64 b=stack_take(c,64), id=b, old=b+16, pos=b+32, tv=b+48;
      gw64(id,0); memset(GP(old),0,16); memset(GP(pos),0,16); memcpy(GP(pos),p,12);
      c->x[0]=id; c->x[1]=s; c->x[2]=1; if(!gcall(c,M(M_HASH_STRING))){ c->x[31]=sp; return; }
      c->x[0]=game+0x968; c->x[1]=id; if(!gcall(c,M(M_BB_SECTION))){ c->x[31]=sp; return; }
      u64 sec=c->x[0];
      if(sec){
        u64 ps=gr64(M(S_STRING_POOL)), pool= ps? gr64(ps) : 0, key=prop+0x10;
        if(pool && gr64(key)==pool+0x10){   /* the key is built on first use */
          c->x[0]=key; c->x[1]=prop; c->x[2]=gr64(M(S_KEY_PREFIX)); if(!gcall(c,M(M_BB_PROP_KEY))){ c->x[31]=sp; return; } }
        int need=has;
        if(!need){ c->x[0]=sec; c->x[1]=key; c->x[2]=old; if(!gcall(c,M(M_BB_GET_V3))){ c->x[31]=sp; return; } need=!(u8)c->x[0]; }
        if(need){ gw64(tv,gr64(prop+0x30)); gw64(tv+8,pos);
          c->x[0]=sec; c->x[1]=key; c->x[2]=tv; if(!gcall(c,M(M_BB_SET_PROP))){ c->x[31]=sp; return; } }
        done=1; }
      c->x[31]=sp; } }
  else if(w==3){ i64 ch=0; int pause=0; if(!lua_int(c,L,2,&ch) || !lua_bool(c,L,3,&pause)) return;
    u64 ms=gr64(M(S_SOUND_MANAGER)), mgr= ms? gr64(ms) : 0;
    if(mgr && ch>=0 && ch<8){ u64 m=stack_take(c,16); gw32(m,1u<<ch);
      c->x[0]=mgr; c->x[1]=pause? 1 : 0; c->x[2]=m; int ok=gcall(c,M(M_PAUSE_CHANNELS)); c->x[31]=sp; if(!ok) return; done=1; } }
  c->x[0]=L; c->x[1]=(u64)done; if(!gcall(c,G_LUA_PUSHBOOL)) return; native_ret(c,1); }

/* ---- the console module's gameplay fixes (dread/randovania.py calls them in place of the game function; game thread) ---- */
static int g_trace;   /* SWR_TRACE_RANDOVANIA=1: each game fix's first use goes to the log (tests) */
static void fix_seen(int k){ static u8 seen[16]; if(g_trace && k<16 && !seen[k]){ seen[k]=1; LOG("randovania: game fix %d used\n",k); } }
static int g_next_async, g_hook_sound;   /* a pickup whose message becomes a short popup */
static u64 g_sound_cb;                   /* that pickup sound's own "finished" callback */

static int call_lua(CPU* c, const char* fn, const char* fmt, u64 a, u64 b){   /* CallFunctionWithArguments; 0 = a Lua error unwound */
  u64 sp=c->x[31], n=stack_str(c,fn), f=stack_str(c,fmt);
  c->x[0]=n; c->x[1]=f; c->x[2]=a; c->x[3]=b; int ok=gcall(c,M(M_CALL_LUA)); c->x[31]=sp; return ok; }

/* the pickup sound ended: its own callback, then the area music again half a second later */
static void n_sndcb(CPU* c, u64 e){ (void)e;
  u64 cb=g_sound_cb; g_sound_cb=0;
  if(cb && !gcall(c,cb)) return;
  u64 sp=c->x[31], fn=stack_str(c,"Game.PlayCurrentEnvironmentMusic"), none=stack_str(c,"");
  c->v[0].d[0]=0; c->v[0].d[1]=0; c->v[0].df[0]=0.5;   /* a float vararg is passed as a double */
  call_lua(c,"Game.AddGUISF","fss",fn,none); c->x[31]=sp;
  c->pc=c->x[30]; }

/* 0: bombs reach a demolition block by another path that skips its damage check: check it here (life +0x240, hit +0xB4) */
static void h_demolition(CPU* c, GuestFn f, u64 e){ fix_seen(0);
  u64 life=c->x[0], hit=c->x[1];
  if(life && hit && !(gr32(life+0x240)&gr32(hit+0xB4))){ c->x[0]=0; c->pc=c->x[30]; return; }
  f(c,e); }

/* 1: with global teleport the table of areas with teleporters can move while the game walks it: make room first */
static void h_teleporters(CPU* c, GuestFn f, u64 e){ fix_seen(1);
  u64 a[8]; V128 v[8]; memcpy(a,c->x,sizeof a); memcpy(v,c->v,sizeof v);   /* the game function's arguments */
  if(!gcall(c,M(M_MAP_MANAGER))) return;
  u64 mm=c->x[0];
  if(mm){ u64 t=mm+0xD642A0; if(gr32(t+0x14)<10){ c->x[0]=t; c->x[1]=10; if(!gcall(c,M(M_GROW_ICONS))) return; } }
  memcpy(c->x,a,sizeof a); memcpy(c->v,v,sizeof v); f(c,e); }

/* 2: a suit change rebuilds Samus's model, but material effects keep drawing the old one: move them over */
static u64 model_data(u64 rm){ u64 n= rm? gr64(rm+0x128) : 0; return n? gr64(n+0x78) : 0; }
static int effect_uses(u64 fx, u64 md){
  if(*(u8*)GP(fx+0xB)!=4) return 0;   /* material effect */
  u64 r=gr64(fx+0x128); if(!r) return 0;
  u64 m=gr64(r+0x90); u32 n=gr32(r+0x98);
  for(u32 i=0;i<n;i++) if(gr64(m+16ull*i)==md) return 1;
  return 0; }
static void h_suit(CPU* c, GuestFn f, u64 e){ fix_seen(2);
  u64 up=c->x[0], entry=c->x[1], lr=c->x[30];
  u64 actor=gr64(up+0x30), fxc= actor? gr64(actor+0x280) : 0, rm=gr64(up+0x50), md=model_data(rm);
  u32 n= fxc? gr32(fxc+0x60) : 0;
  if(!n || !md){ f(c,e); return; }
  u64 list=gr64(fxc+0x50), *det=malloc(8ull*n); u32 nd=0;
  if(!det){ f(c,e); return; }
  for(u32 i=0;i<n;i++){ u64 fx=gr64(list+32ull*i); if(!fx || !effect_uses(fx,md)) continue;
    c->x[0]=fx; c->x[1]=rm; if(!gcall(c,M(M_DETACH_MATFX))){ free(det); return; } det[nd++]=fx; }
  c->x[0]=up; c->x[1]=entry; c->x[30]=lr;
  if(!ocall(c,f,e)){ free(det); return; }
  u64 res=c->x[0]; rm=gr64(up+0x50); md=model_data(rm);
  if(md && (gr32(md+0x34)==0 || gr64(md+0x38)))   /* its parts are there to draw */
    for(u32 k=0;k<nd;k++){ c->x[0]=det[k]; c->x[1]=rm; c->x[2]=1; if(!gcall(c,M(M_ATTACH_MATFX))){ free(det); return; } }
  free(det); c->x[0]=res; c->pc=lr; }

/* 3-6: with Randovania's "item popups off" the pickup message becomes a short popup at the top, as for multiworld items */
static void h_collect(CPU* c, GuestFn f, u64 e){ fix_seen(3); if(!g_item_popups) g_next_async=1; f(c,e); }
static void h_pickup_sound(CPU* c, GuestFn f, u64 e){ fix_seen(4); if(g_next_async) g_hook_sound=1; f(c,e); }
static void h_pickup_message(CPU* c, GuestFn f, u64 e){ fix_seen(5);
  if(!g_next_async){ f(c,e); return; }
  g_next_async=0;
  u64 msg=c->x[1], info=c->x[2], lr=c->x[30];
  u64 inst= msg? gr64(msg) : 0, text= inst? gr64(inst+0x10) : 0;
  if(text){ if(!call_lua(c,"Scenario.QueueAsyncPopup","s",text,0)) return; }
  if(info){ u64 fn=gr64(info+8);   /* the "popup closed" callback, which finishes the pickup */
    if(fn){ c->x[0]=gr64(info); c->v[0].d[0]=c->v[0].d[1]=0; c->v[1].d[0]=c->v[1].d[1]=0;
      c->v[2].d[0]=c->v[2].d[1]=0; c->v[2].f[0]=1.0f; c->v[3].d[0]=c->v[3].d[1]=0; c->v[3].f[0]=1.0f;
      if(!gcall(c,fn)) return; } }
  c->pc=lr; }
static void h_sound_cb(CPU* c, GuestFn f, u64 e){ fix_seen(6);
  if(g_hook_sound){ g_hook_sound=0; g_sound_cb=c->x[6]; c->x[6]=g_slot[N_SNDCB]; }
  f(c,e); }

/* 7-8: the split beams Randovania adds need the vanilla beam's spin-jump effect, and its name to stop it */
static const char* const SPLIT_BEAM[7]={"SoloWideBeam","SoloPlasmaBeam","WidePlasmaBeam","SoloWaveBeam","WideWaveBeam","PlasmaWaveBeam","AllBeams"};
static const int SPLIT_VANILLA[7]={0,1,1,2,2,2,2};
static const char* const VANILLA_BEAM[3]={"WideBeam","PlasmaBeam","WaveBeam"};
static u64 g_split_hash[7]; static int g_split_ready;
static int vanilla_beam(CPU* c, u64 name){   /* -1: not a split beam */
  if(!g_split_ready){ u64 sp=c->x[31];
    for(int k=0;k<7;k++){ u64 s=stack_str(c,SPLIT_BEAM[k]); c->x[0]=s; c->x[1]=strlen(SPLIT_BEAM[k]);
      if(!gcall(c,M(M_CRC64))){ c->x[31]=sp; return -2; } g_split_hash[k]=c->x[0]; c->x[31]=sp; }
    g_split_ready=1; }
  u64 inst= name? gr64(name) : 0; if(!inst) return -1;
  u64 h=gr64(inst+0x30);   /* CStringInstance: the string's hash */
  for(int k=0;k<7;k++) if(g_split_hash[k]==h) return SPLIT_VANILLA[k];
  return -1; }
static void h_spin_start(CPU* c, GuestFn f, u64 e){ fix_seen(7);
  u64 gun=c->x[0], lr=c->x[30]; if(!ocall(c,f,e)) return;
  u64 res=c->x[0], actor=gr64(gun+0x30);
  if(actor){ c->x[0]=gun; if(!gcall(c,M(M_GET_GUN_NAME))) return;
    int b=vanilla_beam(c,c->x[0]); if(b==-2) return;
    if(b>=0){ c->x[0]=actor; c->x[1]=gr64(M(S_SPIN_FX[b])); c->x[2]=0; if(!gcall(c,M(M_PLAY_FX))) return; } }
  c->x[0]=res; c->pc=lr; }
static void h_spin_name(CPU* c, GuestFn f, u64 e){ fix_seen(8);
  u64 lr=c->x[30]; if(!ocall(c,f,e)) return;
  u64 name=c->x[0]; int b=vanilla_beam(c,name); if(b==-2) return;
  if(b>=0 && g_scratch){ u64 id=g_scratch+16ull*b, str=g_scratch+64+32ull*b;
    if(!gr64(id)){ c->x[0]=id; c->x[1]=str; c->x[2]=1; if(!gcall(c,M(M_HASH_STRING))) return; }
    name=id; }
  c->x[0]=name; c->pc=lr; }

/* 9: Game.LogWarn does nothing in the game; with Randovania's debug logging on it goes to the log */
static void h_logwarn(CPU* c, GuestFn f, u64 e){ fix_seen(9);
  if(!g_log_lua){ f(c,e); return; }
  u64 L=c->x[0]; if(!gcall(c,G_LUA_GETTOP)) return;
  if((i64)(i32)c->x[0]>=2){ i64 k=0; u64 s=0, len=0; if(!lua_int(c,L,1,&k)) return; int r=lua_str(c,L,2,&s,&len); if(r<0) return;
    LOG("randovania: [LogWarn/%d] %.*s\n",(int)k,(int)(len>300? 300 : len),r? (const char*)GP(s) : ""); }
  native_ret(c,0); }

typedef void (*RdvHook)(CPU*,GuestFn,u64);
static const RdvHook HOOKS[]={h_demolition,h_teleporters,h_suit,h_collect,h_pickup_sound,h_pickup_message,h_sound_cb,
  h_spin_start,h_spin_name,h_logwarn};
#define N_HOOKS ((int)(sizeof HOOKS/sizeof HOOKS[0]))

/* RemoteLua as a Lua chunk. Arguments: the seven host functions. loadstring / pcall / tostring / table.concat are taken
   now, before the game's scripts run. Update always reschedules itself (a Lua error in Randovania's code must not
   stop the connection), and shows "Randovania connected" once per connection in game. */
static const char RL_LUA[] =
"local Init,Poll,Reply,Connected,Send,Flag,Odr=...\n"
"local tostring,loadstring,pcall,concat,type,floor=tostring,loadstring,pcall,table.concat,type,math.floor\n"
"GameVersion='2.1.0'\n"
"if type(debug)~='table' then debug={traceback=function(m) if m==nil then return '' end return tostring(m) end,\n"
"  getinfo=function() return {} end,sethook=function() end,gethook=function() end} end\n"
"local RL={Version=1,BufferSize=4096}\n"
"RemoteLua=RL\n"
"local started,shown=false,false\n"
"local function step()\n"
"  local p=Poll(0)\n"
"  if p~=nil then\n"
"    local t,i={p},1\n"
"    while true do local q=Poll(i) if q==nil then break end i=i+1 t[i]=q end\n"
"    local f,err=loadstring(concat(t),'remote lua')\n"
"    if f==nil then Reply(false,'error parsing buffer: '..tostring(err))\n"
"    else local ok,r=pcall(f) Reply(ok,tostring(r)) end\n"
"  end\n"
"  local up=Connected()\n"
"  if not up then shown=false\n"
"  elseif not shown and Scenario~=nil and Scenario.CurrentScenarioID~=nil and type(Scenario.QueueAsyncPopup)=='function' then\n"
"    shown=true pcall(Scenario.QueueAsyncPopup,'Randovania connected',4.0) end\n"
"end\n"
"function RL.Init() if started then return end started=true Init() Game.AddGUISF(0,'RemoteLua.Update','') end\n"
"function RL.Update() local ok,err=pcall(step) if not ok then pcall(Send,2,'RemoteLua.Update: '..tostring(err)) end\n"
"  Game.AddGUISF(0,'RemoteLua.Update','') end\n"
"function RL.SendLog(s) Send(2,s) end\n"
"function RL.SendInventory(s) Send(5,s) end\n"
"function RL.SendIndices(s) Send(6,s) end\n"
"function RL.SendReceivedPickups(s) Send(7,s) end\n"
"function RL.SendNewGameState(s) Send(8,s) end\n"
"function RL.Connected() return Connected() end\n"
"OdrDebug={SetLoggingEnabled=function(b) Flag(1,b) end}\n"
"OdrPickups={SetItemPopupsEnabled=function(b) Flag(2,b) end}\n"
"OdrMap={MarkMapTutoDone=function(t)\n"
"  if type(t)~='number' then error('bad argument #1 to MarkMapTutoDone (number expected)',2) end return Odr(1,floor(t)) end,\n"
"  MarkAreaVisited=function(s,x,y,z)\n"
"    if type(s)~='string' then return false end\n"
"    local has=type(x)=='number' and type(y)=='number' and type(z)=='number'\n"
"    if not has and x~=nil then return false end\n"
"    return Odr(2,s,has,x or 0,y or 0,z or 0) end}\n"
"OdrSound={PauseChannel=function(ch,p)\n"
"  if type(ch)~='number' or ch<0 or ch>=8 then error('Channel must be between 0 and 7, got '..tostring(ch),2) end\n"
"  return Odr(3,floor(ch),p) end}\n";

/* ---- the Lua bridge core, shared with practice.c (practice tools) ----
   The game patch's swr_randovania_lua is called after the game opens its Lua libraries; each user (Randovania's
   connection, the practice tools) adds its chunk here. Host functions get guest addresses from one block past the end
   of main (rdv_slot). swr_randovania_enabled is the seed's alone (loader.c) and never set here: it also selects the seed's
   instruction patches (dread/randovania.py CODE_PATCHES), one of which takes the Phantom Cloak out of Corpius's reward.
   0.8.0 set it for the practice tools, and Corpius then gave no cloak (#175) */
#define SLOT_MAX 32
static u64 g_slot_base; static int g_slot_n, g_core;
static void (*g_lua_cb[4])(CPU*,u64); static int g_nlua;
static void lua_open_hook(CPU* c, u64 L){ for(int i=0;i<g_nlua;i++) g_lua_cb[i](c,L); }   /* each keeps pc, x0 and sp */
int rdv_gcall(CPU* c, u64 fn){ return gcall(c,fn); }
void rdv_native_ret(CPU* c, int nres){ native_ret(c,nres); }
u64 rdv_stack_take(CPU* c, u64 n){ return stack_take(c,n); }
int rdv_lua_tostr(CPU* c, u64 L, int idx, u64* s, u64* len){ return lua_str(c,L,idx,s,len); }
u64 rdv_main_base(void){ return g_main; }
static int core_init(const char* who){
  if(g_core) return g_core>0;
  g_core=-1;
  extern void* g_code_mod;
  void (**hook)(CPU*,u64)=(void(**)(CPU*,u64))plat_dl_sym(g_code_mod,"swr_randovania_lua");
  unsigned* enabled=(unsigned*)plat_dl_sym(g_code_mod,"swr_randovania_enabled");
  if(!hook || !enabled || (!*enabled && !plat_dl_sym(g_code_mod,"swr_randovania_lua_alone"))){ WARN("%s: this game code is from an older version: rebuild the game code (Advanced > Check game files and rebuild)\n",who); return 0; }
  const SwrModInfo* m=NULL; u64 next=g_code_hi;
  for(u32 i=0;i<g_mod->nmods;i++) if(!strcmp(g_mod->mods[i].name,"main")) m=&g_mod->mods[i];
  if(!m) return 0;
  g_main=m->base;
  /* the host functions need guest addresses in the code range that no module uses: the first free space
     after a module, from main on. In Dread the modules sit back to back: main (with its 1.6 GB of static data) ends 4 KB
     before subsdk0, and nothing runs or lives in that page, so its start serves */
  u64 base=0, from=m->base;
  for(int tries=0; tries<16 && !base; tries++){
    const SwrModInfo* a=NULL;
    for(u32 i=0;i<g_mod->nmods;i++){ const SwrModInfo* x=&g_mod->mods[i]; if(x->base>=from && (!a || x->base<a->base)) a=x; }
    if(!a) break;
    u64 cand=(a->base+a->size+0xFFF)&~(u64)0xFFF; next=g_code_hi;
    for(u32 i=0;i<g_mod->nmods;i++){ u64 b=g_mod->mods[i].base; if(b>a->base && b<next) next=b; }
    if(cand>=g_code_lo && cand+4*SLOT_MAX<=next) base=cand;
    from=a->base+1; }
  if(!base){ WARN("%s: no room for the game connection's functions (code 0x%llx-0x%llx)\n",who,(unsigned long long)g_code_lo,(unsigned long long)g_code_hi);
    for(u32 i=0;i<g_mod->nmods;i++) LOG("%s:   module %s 0x%llx size 0x%llx\n",who,g_mod->mods[i].name,(unsigned long long)g_mod->mods[i].base,(unsigned long long)g_mod->mods[i].size);
    return 0; }
  for(int k=0;k<SLOT_MAX;k++) if(g_disp[(base+4*k-g_code_lo)/4]){ WARN("%s: the game connection's addresses are taken\n",who); return 0; }
  g_slot_base=base; g_slot[N_RET]=base; g_disp[(base-g_code_lo)/4]=ret_stub; g_slot_n=1;
  *hook=lua_open_hook; g_core=1;
  if(g_trace) LOG("%s: game connection functions at 0x%llx\n",who,(unsigned long long)base);
  return 1; }
u64 rdv_slot(GuestFn f){   /* a host function's guest address; 0 = none left */
  if(g_core<=0 || g_slot_n>=SLOT_MAX) return 0;
  u64 a=g_slot_base+4ull*g_slot_n++; g_disp[(a-g_code_lo)/4]=f; return a; }
int rdv_lua_core(const char* who, void (*cb)(CPU*,u64)){   /* 1 = cb runs when the game's Lua libraries are open */
  if(!core_init(who)) return 0;
  for(int i=0;i<g_nlua;i++) if(g_lua_cb[i]==cb) return 1;
  if(g_nlua>=4) return 0;
  g_lua_cb[g_nlua++]=cb; return 1; }
/* loads a chunk, calls it with nf host functions as arguments; keeps the caller's pc, x0 and sp. 1 = ran */
int rdv_lua_chunk(CPU* c, u64 L, const char* src, size_t n, const char* name, const u64* fns, int nf, const char* who){
  u64 ret=c->pc, res=c->x[0], sp=c->x[31], nl=strlen(name), b=stack_take(c,n+nl+32), nm=b+n+1; int ran=0;
  memcpy(GP(b),src,n); memcpy(GP(nm),name,nl+1);
  c->x[0]=L; c->x[1]=b; c->x[2]=n; c->x[3]=nm;
  if(!gcall(c,G_LUAL_LOADBUF)){ c->x[31]=sp; return 0; }
  if((u32)c->x[0]){ WARN("%s: the Lua chunk did not load (%u)\n",who,(u32)c->x[0]); goto pop; }
  for(int k=0;k<nf;k++){ c->x[0]=L; c->x[1]=fns[k]; c->x[2]=0; if(!gcall(c,G_LUA_PUSHCCLOS)){ c->x[31]=sp; return 0; } }
  c->x[0]=L; c->x[1]=(u64)nf; c->x[2]=0; c->x[3]=0;
  if(!gcall(c,G_LUA_PCALL)){ c->x[31]=sp; return 0; }
  if((u32)c->x[0]){ u64 s=0, len=0; lua_str(c,L,-1,&s,&len);
    WARN("%s: the Lua chunk failed: %.*s\n",who,(int)(len>200? 200 : len),s? (const char*)GP(s) : "?"); goto pop; }
  ran=1; c->x[31]=sp; c->x[0]=res; c->pc=ret; return 1;
pop:
  c->x[0]=L; c->x[1]=(u64)(i64)-2; if(!gcall(c,G_LUA_SETTOP)){ c->x[31]=sp; return 0; }
  c->x[31]=sp; c->x[0]=res; c->pc=ret; return ran; }

/* game patch: after the game's own Lua libraries are open, before init.lc */
static void rdv_lua_register(CPU* c, u64 L){   /* runs after the game function returned: keep its result */
  if(!g_ready) return;
  u64 fns[N_ODR-N_INIT+1]; for(int k=N_INIT;k<=N_ODR;k++) fns[k-N_INIT]=g_slot[k];
  if(rdv_lua_chunk(c,L,RL_LUA,sizeof RL_LUA-1,"=randovania",fns,N_ODR-N_INIT+1,"randovania"))
    LOG("randovania: RemoteLua ready for the seed's scripts\n"); }

/* loader_enable_randovania: a supported seed is on */
void rdv_remote_enable(void){
  extern void* g_code_mod;
  RdvHook* table=(RdvHook*)plat_dl_sym(g_code_mod,"swr_randovania_hook");
  const unsigned* count=(const unsigned*)plat_dl_sym(g_code_mod,"swr_randovania_hook_count");
  { const char* t=getenv("SWR_TRACE_RANDOVANIA"); if(t && *t=='1') g_trace=1; }
  if(!table || !count || *count!=N_HOOKS || !rdv_lua_core("randovania",rdv_lua_register)){
    WARN("randovania: this game code is from an older version: rebuild the game code (Advanced > Check game files and rebuild) for the auto-tracker, multiworld and the seed's gameplay fixes\n"); return; }
  static const GuestFn fns[N_COUNT]={ret_stub,n_init,n_poll,n_reply,n_conn,n_send,n_flag,n_odr,n_sndcb};
  for(int k=1;k<N_COUNT;k++) if(!(g_slot[k]=rdv_slot(fns[k]))){ WARN("randovania: no room for the game connection's functions\n"); return; }
  g_scratch=kmem_alloc(0x1000,MS_NORMAL,PERM_RW);   /* 3 CStrIds, then their names */
  memset(GP(g_scratch),0,0x1000);
  for(int b=0;b<3;b++) memcpy(GP(g_scratch+64+32ull*b),VANILLA_BEAM[b],strlen(VANILLA_BEAM[b])+1);
  pm_init(&g_lk); g_ready=1;
  for(int k=0;k<N_HOOKS;k++) table[k]=HOOKS[k];
  LOG("randovania: %d gameplay fixes of the console module on\n",N_HOOKS); }

/* ---- network thread ---- */
#ifdef _WIN32
typedef SOCKET RSock;
#ifndef POLLIN   /* WSAPoll's types when the headers target Windows XP */
typedef struct { SOCKET fd; SHORT events, revents; } WSAPOLLFD;
#define POLLERR 0x0001
#define POLLHUP 0x0002
#define POLLIN  0x0300
#endif
#define RS_BAD INVALID_SOCKET
typedef int (WSAAPI *F_startup)(WORD,LPWSADATA); typedef SOCKET (WSAAPI *F_socket)(int,int,int);
typedef int (WSAAPI *F_bind)(SOCKET,const struct sockaddr*,int); typedef int (WSAAPI *F_listen)(SOCKET,int);
typedef SOCKET (WSAAPI *F_accept)(SOCKET,struct sockaddr*,int*); typedef int (WSAAPI *F_recv)(SOCKET,char*,int,int);
typedef int (WSAAPI *F_send)(SOCKET,const char*,int,int); typedef int (WSAAPI *F_close)(SOCKET);
typedef int (WSAAPI *F_sso)(SOCKET,int,int,const char*,int); typedef int (WSAAPI *F_poll)(WSAPOLLFD*,ULONG,INT);
static F_startup p_startup; static F_socket p_socket; static F_bind p_bind; static F_listen p_listen; static F_accept p_accept;
static F_recv p_recv; static F_send p_send; static F_close p_close; static F_sso p_sso; static F_poll p_poll;
typedef WSAPOLLFD RPoll;
static int net_init(void){ HMODULE w=LoadLibraryA("ws2_32.dll"); if(!w) return 0;   /* only loaded for a seed that connects */
#define GPA(v,t,n) v=(t)(void*)GetProcAddress(w,n)
  GPA(p_startup,F_startup,"WSAStartup"); GPA(p_socket,F_socket,"socket"); GPA(p_bind,F_bind,"bind"); GPA(p_listen,F_listen,"listen");
  GPA(p_accept,F_accept,"accept"); GPA(p_recv,F_recv,"recv"); GPA(p_send,F_send,"send"); GPA(p_close,F_close,"closesocket");
  GPA(p_sso,F_sso,"setsockopt"); GPA(p_poll,F_poll,"WSAPoll");
#undef GPA
  if(!p_startup || !p_socket || !p_bind || !p_listen || !p_accept || !p_recv || !p_send || !p_close || !p_sso || !p_poll) return 0;
  WSADATA d; return p_startup(MAKEWORD(2,2),&d)==0; }
#define S_SEND_FLAGS 0
#else
typedef int RSock;
#define RS_BAD (-1)
#define p_socket socket
#define p_bind bind
#define p_listen listen
#define p_accept accept
#define p_recv recv
#define p_send send
#define p_close close
#define p_sso setsockopt
#define p_poll poll
typedef struct pollfd RPoll;
static int net_init(void){ return 1; }
#define S_SEND_FLAGS MSG_NOSIGNAL
#endif

static RSock g_ls[2]={RS_BAD,RS_BAD};
static RSock g_cl=RS_BAD;
#define RL_PEND 4
static struct { RSock s; u64 until; int v6, got; u8 b[2]; } g_pend[RL_PEND];   /* accepted, no handshake yet (got: bytes of it in b) */

static RSock listen_on(int v6){
  RSock s=p_socket(v6? AF_INET6 : AF_INET,SOCK_STREAM,IPPROTO_TCP); if(s==RS_BAD) return RS_BAD;
  int one=1;
#ifndef _WIN32
  p_sso(s,SOL_SOCKET,SO_REUSEADDR,(const char*)&one,sizeof one);
#endif
  int r;
  if(v6){ struct sockaddr_in6 a; memset(&a,0,sizeof a); a.sin6_family=AF_INET6; ((u8*)&a.sin6_addr)[15]=1;   /* ::1 */
    p_sso(s,IPPROTO_IPV6,IPV6_V6ONLY,(const char*)&one,sizeof one);
    ((u8*)&a.sin6_port)[0]=(u8)(RL_PORT>>8); ((u8*)&a.sin6_port)[1]=(u8)RL_PORT; r=p_bind(s,(struct sockaddr*)&a,sizeof a); }
  else { struct sockaddr_in a; memset(&a,0,sizeof a); a.sin_family=AF_INET;   /* 127.0.0.1 only: never reachable from other PCs */
    u8* ip=(u8*)&a.sin_addr; ip[0]=127; ip[3]=1;
    ((u8*)&a.sin_port)[0]=(u8)(RL_PORT>>8); ((u8*)&a.sin_port)[1]=(u8)RL_PORT; r=p_bind(s,(struct sockaddr*)&a,sizeof a); }
  if(r!=0 || p_listen(s,1)!=0){ p_close(s); return RS_BAD; }
  return s; }

static int send_all(RSock s, const u8* p, u32 n){
  while(n){ int k=p_send(s,(const char*)p,(int)(n>65536? 65536 : n),S_SEND_FLAGS); if(k<=0) return 0; p+=k; n-=(u32)k; }
  return 1; }

static void drop_client(const char* why){
  if(g_cl==RS_BAD) return;
  p_close(g_cl); g_cl=RS_BAD;
  pm_lock(&g_lk); g_state=1; g_interest=0; g_gen++; g_req_on=0; g_rep_on=0; g_evq_len=0; pm_unlock(&g_lk);
  LOG("randovania: Randovania disconnected (%s), %.0f s connected; waiting for it to connect again\n",why,(double)(plat_ns()-g_conn_ns)/1e9); }

static void pend_close(int i, const char* why){
  static int logged; if(g_pend[i].s==RS_BAD) return;
  p_close(g_pend[i].s); g_pend[i].s=RS_BAD;
  if(g_trace || logged<5){ logged++; LOG("randovania: a connection that isn't Randovania's was closed (%s)\n",why); } }

static void net_thread(void* arg){ (void)arg;
  for(int i=0;i<RL_PEND;i++) g_pend[i].s=RS_BAD;
  if(!net_init()){ WARN("randovania: no network functions on this system: Randovania can't connect\n"); return; }
  u8* rx=NULL; u32 rxn=0, rxcap=0; u8 rr=0; int waiting=0, hs=0; u64 alive=0, next_bind=0; int warned_busy=0;
  for(;;){
    u64 now=plat_ns();
    if(g_ls[0]==RS_BAD && now>=next_bind){
      g_ls[0]=listen_on(0); if(g_ls[1]==RS_BAD) g_ls[1]=listen_on(1);
      if(g_ls[0]==RS_BAD){ next_bind=now+2000000000ull; if(g_state!=2) g_state=3;
        if(!warned_busy){ warned_busy=1; WARN("randovania: port %d is in use by another program (Ryujinx or another copy of the game?); trying again every 2 s\n",RL_PORT); } }
      else { if(g_state!=2) g_state=1; if(warned_busy) LOG("randovania: port %d is free now, waiting for Randovania\n",RL_PORT); warned_busy=0; } }
    RPoll fd[3+RL_PEND]; int nf=0, il[2]={-1,-1}, ic=-1, ip[RL_PEND];
    for(int k=0;k<2;k++) if(g_ls[k]!=RS_BAD){ il[k]=nf; fd[nf].fd=g_ls[k]; fd[nf].events=POLLIN; fd[nf].revents=0; nf++; }
    if(g_cl!=RS_BAD && !waiting){ ic=nf; fd[nf].fd=g_cl; fd[nf].events=POLLIN; fd[nf].revents=0; nf++; }
    for(int i=0;i<RL_PEND;i++){ ip[i]=-1; if(g_pend[i].s!=RS_BAD){ ip[i]=nf; fd[nf].fd=g_pend[i].s; fd[nf].events=POLLIN; fd[nf].revents=0; nf++; } }
    if(nf) p_poll(fd,(unsigned)nf,5); else plat_sleep_ns(5000000);
    for(int k=0;k<2;k++) if(il[k]>=0 && (fd[il[k]].revents&POLLIN)){
      RSock s=p_accept(g_ls[k],NULL,NULL); if(s==RS_BAD) continue;
      int one=1; p_sso(s,IPPROTO_TCP,TCP_NODELAY,(const char*)&one,sizeof one);
      int f=0; for(int i=0;i<RL_PEND;i++){ if(g_pend[i].s==RS_BAD){ f=i; break; } if(g_pend[i].until<g_pend[f].until) f=i; }
      if(g_pend[f].s!=RS_BAD) pend_close(f,"too many of them");   /* the oldest makes room */
      g_pend[f].s=s; g_pend[f].until=plat_ns()+10000000000ull; g_pend[f].v6=k; g_pend[f].got=0; ip[f]=-1; }
    /* the handshake 01 II makes a waiting connection the client; only these two bytes are read here */
    for(int i=0;i<RL_PEND;i++) if(g_pend[i].s!=RS_BAD){
      if(ip[i]<0 || !(fd[ip[i]].revents&(POLLIN|POLLHUP|POLLERR))){ if(plat_ns()>g_pend[i].until) pend_close(i,"no handshake for 10 s"); continue; }
      int k=p_recv(g_pend[i].s,(char*)g_pend[i].b+g_pend[i].got,2-g_pend[i].got,0);
      if(k<=0){ pend_close(i,"it closed before the handshake"); continue; }
      g_pend[i].got+=k;
      if(g_pend[i].b[0]!=1){ pend_close(i,"no handshake"); continue; }
      if(g_pend[i].got<2) continue;
      if(!rx){ rx=malloc(131072); if(!rx){ pend_close(i,"out of memory"); continue; } rxcap=131072; }
      if(g_cl!=RS_BAD) drop_client("a new connection replaced it");
      g_cl=g_pend[i].s; g_pend[i].s=RS_BAD; rx[0]=1; rx[1]=g_pend[i].b[1]; rxn=2; rr=0; waiting=0; hs=0;
      pm_lock(&g_lk); g_state=2; g_gen++; pm_unlock(&g_lk); alive=plat_ns()+10000000000ull; g_conn_ns=plat_ns();
      snprintf(g_peer,sizeof g_peer,"%s",g_pend[i].v6? "[::1]" : "127.0.0.1");
      ic=-1; }
    if(ic>=0 && (fd[ic].revents&(POLLIN|POLLHUP|POLLERR))){
      if(rxcap-rxn<65536){ u32 nc=rxcap? rxcap*2 : 131072; if(nc>RL_MAX_CODE+65536) nc=RL_MAX_CODE+65536; if(nc>rxcap){ u8* q=realloc(rx,nc); if(q){ rx=q; rxcap=nc; } } }
      int k= rxcap>rxn? p_recv(g_cl,(char*)rx+rxn,(int)(rxcap-rxn),0) : 0;
      if(k<=0) drop_client(k==0? "it closed the connection" : "connection error");
      else rxn+=(u32)k; }
    /* packets */
    while(g_cl!=RS_BAD && !waiting && rxn){
      u8 t=rx[0]; u32 used=0;
      if(t==1){ if(rxn<2) break; used=2;
        pm_lock(&g_lk); g_interest=rx[1]; pm_unlock(&g_lk);
        u8 h[2]={1,rr++}; if(!send_all(g_cl,h,2)){ drop_client("send failed"); break; }
        if(!hs){ hs=1; LOG("randovania: Randovania connected from %s\n",g_peer); } }
      else if(t==3){ if(rxn<5) break; u32 n=(u32)rx[1]|((u32)rx[2]<<8)|((u32)rx[3]<<16)|((u32)rx[4]<<24);
        if(n>RL_MAX_CODE){ u8 m[10]={9,3}; u32 got=rxn-5; memcpy(m+2,&got,4); memcpy(m+6,&n,4); send_all(g_cl,m,10);
          drop_client("Lua too large"); break; }
        if(rxn<5+n) break;
        used=5+n;
        pm_lock(&g_lk); free(g_req); g_req=malloc(n? n : 1); if(g_req){ memcpy(g_req,rx+5,n); g_req_len=n; g_req_on=1; g_req_gen=g_gen; waiting=1; } pm_unlock(&g_lk);
        if(!waiting){ drop_client("out of memory"); break; } }
      else if(t==4){ used=1; alive=plat_ns()+10000000000ull; }
      else { drop_client("it sent something Randovania doesn't"); break; }   /* Randovania sends 1, 3 and 4 only */
      memmove(rx,rx+used,rxn-used); rxn-=used; }
    if(g_cl==RS_BAD){ waiting=0; continue; }
    /* the game thread's reply, then game events */
    u8* rep=NULL; u32 rl=0; int rok=0; u8* ev=NULL; u32 evn=0;
    pm_lock(&g_lk);
    if(waiting && g_rep_on){ rep=g_rep; rl=g_rep_len; rok=g_rep_ok; g_rep=NULL; g_rep_on=0; }
    if(g_evq_len){ ev=g_evq; evn=g_evq_len; g_evq=NULL; g_evq_len=0; }
    pm_unlock(&g_lk);
    if(rep){ u8 h[6]={3,rr++,(u8)(rok? 1 : 0),(u8)rl,(u8)(rl>>8),(u8)(rl>>16)};
      int ok=send_all(g_cl,h,6) && (!rl || send_all(g_cl,rep,rl)); free(rep); waiting=0; alive=plat_ns()+10000000000ull;
      if(!ok){ drop_client("send failed"); free(ev); continue; } }
    if(ev){ int ok=send_all(g_cl,ev,evn); free(ev); if(!ok){ drop_client("send failed"); continue; } }
    if(!waiting && plat_ns()>alive) drop_client("nothing received for 10 s"); }
}

static void net_start(void){ plat_thread(net_thread,NULL,256*1024); }
