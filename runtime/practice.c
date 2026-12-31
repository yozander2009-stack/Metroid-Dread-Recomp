/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* Practice tools ([Gameplay] practice_tools, off by default; the F1 menu's PRACTICE tab).
   Everything goes through the game's own Lua functions on its own thread, the same way the game's development menus
   (gui/scripts/msemenu*.lc in the RomFS) and Randovania's connection do it. Nothing here writes positions or game memory:
   - warps and boss fights: Scenario.FadeOutAndLoad(level, scenario, start point), the game's scenario load with its fade;
     the start points are the game's checkpoints and save stations (names from the area packages);
   - back to the last save / checkpoint: Game.LoadGame('savedatacache' | 'checkpoint') as the in-game debug menu does;
     Refused while Samus is dead (like everything but the unlock): on the Game Over screen that load fades to black and
     never starts, and Game.LoadGame loads the room behind a Game Over screen that stays (both MEASURED). CONTINUE first;
   - items: Samus's INVENTORY:SetItemAmount(item, n, true), then PL_REINIT: Game.ReinitPlayerFromBlackboard() unlocks (or locks) what
     the item gives - without it the Phantom Cloak was in the inventory and R3 did nothing until a reload (#175, MEASURED) - and
     guicallbacks.OnPlayerReinit() redraws the HUD (the debug menu's toggles);
   - map: Game.ScanVisitDiscoverEverything();
   - save: Game.SaveGame('savedata', ..., start point, true), the call the game's scripts use, refused in Boss Rush rooms;
   - New Game+: while the option is on, Init.CreateNewGameData gets every upgrade in Init.tNewGameInventory (init.lc) for
     the file it makes, then the table is put back;
   - Hard / Dread mode: Game.GetDifficultyModesUnlocked / SetDifficultyModesUnlocked.
   The bridge: rdv_remote.c's Lua core runs a small chunk (PR_LUA) when the game opens its Lua libraries. It schedules
   SwrPractice.U<n> with Game.AddGUISF every frame (as Randovania's RemoteLua.Update); each run takes the commands the
   menu queued (practice_do) and hands back their results. The first schedule happens from the game's own next call of
   Game.AddSF / AddPSF / GetPlayer (a scenario script running), and again whenever the loop went quiet for 1.5 s. */
#include "rt.h"

#define G_LUA_TOBOOLEAN  0x90A6BC0ull
#define G_LUA_TOINTEGER  0x90A6A70ull
#define G_LUA_PUSHNIL    0x90A75B0ull
#define G_LUA_PUSHLSTR   0x90A7620ull
#define G_LUA_PUSHBOOL   0x90A7920ull

int rdv_gcall(CPU* c, u64 fn); void rdv_native_ret(CPU* c, int nres); u64 rdv_stack_take(CPU* c, u64 n);
int rdv_lua_tostr(CPU* c, u64 L, int idx, u64* s, u64* len); u64 rdv_slot(GuestFn f);
int rdv_lua_core(const char* who, void (*cb)(CPU*,u64));
int rdv_lua_chunk(CPU* c, u64 L, const char* src, size_t n, const char* name, const u64* fns, int nf, const char* who);

int g_opt_practice=0;      /* practice_tools: the bridge is set up at start (restart to change) */
int g_opt_ngplus=0;        /* new_game_plus: a new file starts with every upgrade */

/* ---------------------------------------------------------------- tables */
typedef struct { const char* id; const char* name; } PArea;
static const PArea AREAS[]={{"s010_cave","Artaria"},{"s020_magma","Cataris"},{"s030_baselab","Dairon"},{"s040_aqua","Burenia"},
  {"s050_forest","Ghavoran"},{"s060_quarantine","Elun"},{"s070_basesanc","Ferenia"},{"s080_shipyard","Hanubia"},{"s090_skybase","Itorash"}};
#define NAREAS ((int)(sizeof AREAS/sizeof *AREAS))
/* start points per area: the area's start, its save stations, then the game's checkpoints (SP_Checkpoint_<name>) */
static const char* const WARP_SP[NAREAS][32]={
  {"StartPoint0","PRP_CV_SaveStation001","PRP_CV_SaveStation002","PRP_CV_SaveStation003","PRP_CV_SaveStation004",
   "AccessPoint_002","AccessPoint_1B","AccessPoint_2B","CURoom","CentralUnit","ChainReaction","ChargeBeam","ChozoWarriorCave","Cooldown",
   "Dead_ChozoWarriorX","EmmyCave","EmmyCavePhase2","Grapple","MagnetGlove","OpticalCamo","Post_ChainReaction","Pre_ChozoWarriorX",
   "ProtoEmmy","Scorpius","ScrewAttack","ThermalDevice","VariaSuit","WaterValve",NULL},
  {"StartPoint0","savestation_000","savestation_001","CentralUnit","CooldownX","Dead_CooldownX","Dead_Kraid","EmmyMagma","EmmyMagmaPhase2",
   "Kraid","MorphBall","PistonLeft","PistonRight","WideBeam",NULL},
  {"StartPoint0","savestation_000","savestation_001","AfterAqua","AfterDiffusion","AfterProfessor","Blackout","Blackout2","Bomb","CentralUnit",
   "EmmyBaseLab","EmmyLabPhase2","SpeedBooster",NULL},
  {"StartPoint0","savestation_000","savestation_001","savestation_002","Cooldown","Dead_2RCW","Demolition","DoorProfessor","GhostDash",
   "GhostDashObtained","GravitySuit","Hydrogiga","Hydrogiga_Dead","Trench","TwoChozoRobots_Aqua",NULL},
  {"StartPoint0","savestation_000","CentralUnit","ChozoRobotForest","ChozoWarriorForest","Dead_ChozoRobotSoldier","Dead_ChozoWarriorX",
   "DoubleJump","EmmyForest","EmmyForestPhase2","IceMissiles","LineBomb","Sonar","SonarObtained","SuperGoliath","SuperMissiles",NULL},
  {"StartPoint0","ChozoWarriorX","Dead_ChozoWarriorX","PlasmaBeam","ProfessorX",NULL},
  {"StartPoint0","savestation_000","savestation_001","CentralUnit","ChozoRobotSanc","Dead_2ChozoRobots","Dead_ChozoRobotSoldier","EmmySanc",
   "EmmySancPhase2","EmmySancPhase2_CURoom","MultiLockOn","Professor","SpaceJump","SuperQuetzoa","TwoChozoRobots","WaveBeam",NULL},
  {"StartPoint0","CommanderX","Dead_CWX_Elite","Dead_ChozoWarriorX","EliteChozoWarriorX","Endgame","Escape","PowerBomb","StrongReaction",NULL},
  {"StartPoint0","savestation_000","Commander","CommanderX",NULL}};

/* the game's own Boss Rush fights (start point ST_BossRush in each) */
static const char* const BOSSES[][2]={{"s201_bossrush_scorpius","Corpius"},{"s202_bossrush_kraid","Kraid"},
  {"s203_bossrush_cu_artaria","Artaria Central Unit"},{"s204_bossrush_drogyga","Drogyga"},{"s205_bossrush_strong_rcs","Robotic Chozo soldiers"},
  {"s206_bossrush_escue","Escue"},{"s207_bossrush_cooldownx","Experiment No. Z-57"},{"s208_bossrush_strong_rcs_x2","Two robotic Chozo soldiers"},
  {"s209_bossrush_golzuna","Golzuna"},{"s210_bossrush_elite_cwx","Elite Chozo warrior X"},{"s211_bossrush_cu_ferenia","Ferenia Central Unit"},
  {"s212_bossrush_commander","Raven Beak"}};
#define NBOSSES ((int)(sizeof BOSSES/sizeof *BOSSES))

/* upgrades (the debug menu's item names) */
static const char* const ITEMS[][2]={
  {"ITEM_WEAPON_CHARGE_BEAM","Charge Beam"},{"ITEM_WEAPON_WIDE_BEAM","Wide Beam"},{"ITEM_WEAPON_PLASMA_BEAM","Plasma Beam"},
  {"ITEM_WEAPON_WAVE_BEAM","Wave Beam"},{"ITEM_WEAPON_DIFFUSION_BEAM","Diffusion Beam"},{"ITEM_WEAPON_GRAPPLE_BEAM","Grapple Beam"},
  {"ITEM_WEAPON_SUPER_MISSILE","Super Missile"},{"ITEM_WEAPON_ICE_MISSILE","Ice Missile"},{"ITEM_MULTILOCKON","Storm Missile"},
  {"ITEM_WEAPON_BOMB","Bomb"},{"ITEM_WEAPON_LINE_BOMB","Cross Bomb"},{"ITEM_WEAPON_POWER_BOMB","Power Bomb"},
  {"ITEM_MORPH_BALL","Morph Ball"},{"ITEM_SPRING_BALL","Spring Ball"},{"ITEM_MAGNET_GLOVE","Spider Magnet"},{"ITEM_FLOOR_SLIDE","Slide"},
  {"ITEM_DOUBLE_JUMP","Spin Boost"},{"ITEM_SPACE_JUMP","Space Jump"},{"ITEM_SCREW_ATTACK","Screw Attack"},{"ITEM_SPEED_BOOSTER","Speed Booster"},
  {"ITEM_OPTIC_CAMOUFLAGE","Phantom Cloak"},{"ITEM_SONAR","Pulse Radar"},{"ITEM_GHOST_AURA","Flash Shift"},
  {"ITEM_VARIA_SUIT","Varia Suit"},{"ITEM_GRAVITY_SUIT","Gravity Suit"}};
#define NITEMS ((int)(sizeof ITEMS/sizeof *ITEMS))

int practice_area_count(void){ return NAREAS; }
const char* practice_area_name(int a){ return a>=0 && a<NAREAS? AREAS[a].name : ""; }
int practice_warp_count(int a){ int n=0; if(a>=0 && a<NAREAS) while(n<32 && WARP_SP[a][n]) n++; return n; }
/* "SP_Checkpoint_ChargeBeam" -> "Charge Beam"; "Dead_Kraid" -> "Kraid (after the fight)"; save stations numbered */
const char* practice_warp_label(int a, int i){
  static char b[96]; if(i<0 || i>=practice_warp_count(a)) return "";
  const char* s=WARP_SP[a][i];
  if(!strcmp(s,"StartPoint0")) return "Area start";
  if(!strncmp(s,"PRP_CV_SaveStation",18)){ snprintf(b,sizeof b,"Save station %d",atoi(s+18)); return b; }
  if(!strncmp(s,"savestation_",12)){ snprintf(b,sizeof b,"Save station %d",atoi(s+12)+1); return b; }
  int dead=!strncmp(s,"Dead_",5); if(dead) s+=5;
  size_t n=0; for(const char* p=s; *p && n+3<sizeof b; p++){
    if(*p=='_'){ b[n++]=' '; continue; }
    if(n && p>s && ((*p>='A' && *p<='Z' && p[-1]>='a' && p[-1]<='z') || (*p>='0' && *p<='9' && !(p[-1]>='0' && p[-1]<='9')))) b[n++]=' ';
    b[n++]=*p; }
  b[n]=0; if(dead && n+24<sizeof b) strcat(b," (after the fight)");
  return b; }
static void warp_sp(int a, int i, char* d, size_t n){
  const char* s=WARP_SP[a][i];
  /* a save station's start point is its platform (Artaria: the weight plate) */
  if(!strncmp(s,"PRP_",4)) snprintf(d,n,"%s_WeightPlate",s);
  else if(!strncmp(s,"savestation_",12)) snprintf(d,n,"%s_platform",s);
  else if(!strcmp(s,"StartPoint0")) snprintf(d,n,"%s",s);
  else snprintf(d,n,"SP_Checkpoint_%s",s); }
int practice_boss_count(void){ return NBOSSES; }
const char* practice_boss_name(int i){ return i>=0 && i<NBOSSES? BOSSES[i][1] : ""; }
int practice_item_count(void){ return NITEMS; }
const char* practice_item_name(int i){ return i>=0 && i<NITEMS? ITEMS[i][1] : ""; }

/* ---------------------------------------------------------------- command queue (menu thread -> game thread) */
#define PQ_N 16
#define PQ_MAX 4096
typedef struct { char* lua; int kind; } PCmd;   /* kind 0: an action (result shown), 1: the readout */
static PMutex g_lk;   /* pm_init in practice_init */
static PCmd g_q[PQ_N]; static int g_qn;
static int g_cur=-1;                     /* kind of the command the game thread is running */
static char g_status[256], g_readout[512];
static int g_readout_pending; static u64 g_readout_ns;
static volatile u64 g_beat_ns;           /* the loop's last run (plat_ns) */
static int g_ready;                      /* the chunk ran */
static volatile int g_dead;              /* Samus is dead (Game Over screen), from the loop */
static void lk(void){ pm_lock(&g_lk); }
static void ul(void){ pm_unlock(&g_lk); }

int practice_state(void){   /* 0 off, 1 waiting for the game (title screen, loading), 2 ready */
  if(!g_opt_practice || !g_ready) return 0;
  u64 b=g_beat_ns; return b && plat_ns()-b<1500000000ull? 2 : 1; }
int practice_dead(void){ return g_dead && practice_state()==2; }   /* the tools wait for CONTINUE */
static int queue(const char* lua, int kind){
  size_t n=strlen(lua); if(n>=PQ_MAX) return 0;
  lk(); int ok=0;
  if(g_qn<PQ_N){ char* s=malloc(n+1); if(s){ memcpy(s,lua,n+1); g_q[g_qn].lua=s; g_q[g_qn].kind=kind; g_qn++; ok=1; } }
  ul(); return ok; }
void practice_status(char* d, int n){ lk(); snprintf(d,(size_t)n,"%s",g_status); ul(); }
void practice_readout(char* d, int n){ lk(); snprintf(d,(size_t)n,"%s",g_readout); ul(); }

/* Lua helpers shared by the commands */
#define PL_PLAYER "local p=Game.GetPlayer() if p==nil then return 'Samus is not in the game yet' end\n"
#define PL_ALIVE  "if SwrPractice.Dead() then return 'Not on the Game Over screen: choose CONTINUE first' end\n"
#define PL_REINIT "pcall(Game.ReinitPlayerFromBlackboard) pcall(guicallbacks.OnPlayerReinit) "
#define PL_STORY  "local sc=Game.GetScenarioID() if type(sc)=='string' and sc:sub(1,2)=='s2' then return 'Not in a Boss Rush room' end\n"
static const char PL_READ[]=
  "local p=Game.GetPlayer() if p==nil then return '' end\n"
  "local t={} local ok,v=pcall(function() return p.vPos end)\n"
  "t[1]=tostring(Game.GetScenarioID())\n"
  "if ok and v~=nil then t[2]=tostring(math.floor(v.x)) t[3]=tostring(math.floor(v.y)) else t[2]='?' t[3]='?' end\n"
  "local l=p.LIFE t[4]=tostring(math.floor(l and l.fCurrentLife or 0)) t[5]=tostring(math.floor(l and l.fMaxLife or 0))\n"
  "local n=Game.GetPlayerName()\n"
  "t[6]=tostring(math.floor(Game.GetItemAmount(n,'ITEM_WEAPON_MISSILE_CURRENT') or 0)) t[7]=tostring(math.floor(Game.GetItemAmount(n,'ITEM_WEAPON_MISSILE_MAX') or 0))\n"
  "local sec=Game.GetPlayerBlackboardSectionName() t[8]=tostring(Blackboard.GetProp(sec,'StartPoint'))\n"
  "local m={} for i,k in ipairs(SwrPractice.items) do m[i]=(Game.GetItemAmount(n,k) or 0)>0 and '1' or '0' end t[9]=table.concat(m)\n"
  "return table.concat(t,'|')\n";

enum { PA_WARP, PA_BOSS, PA_ITEM, PA_ALL_ITEMS, PA_MAP, PA_SAVE, PA_LOAD_SAVE, PA_LOAD_CHECKPOINT, PA_UNLOCK, PA_METSUIT };
/* a = area / boss / item index, b = warp index / on */
int practice_do(int what, int a, int b){
  if(practice_state()<1) return 0;
  char L[PQ_MAX], sp[96];
  switch(what){
  case PA_WARP:
    if(a<0 || a>=NAREAS || b<0 || b>=practice_warp_count(a)) return 0;
    warp_sp(a,b,sp,sizeof sp);
    snprintf(L,sizeof L,PL_PLAYER PL_ALIVE "SwrPractice.Load('%s','%s') return 'Going to %s, %s'",AREAS[a].id,sp,AREAS[a].name,practice_warp_label(a,b)); break;
  case PA_BOSS:
    if(a<0 || a>=NBOSSES) return 0;
    snprintf(L,sizeof L,PL_PLAYER PL_ALIVE "SwrPractice.Load('%s','ST_BossRush') return 'Fight: %s'",BOSSES[a][0],BOSSES[a][1]); break;
  case PA_ITEM:
    if(a<0 || a>=NITEMS) return 0;
    snprintf(L,sizeof L,PL_PLAYER PL_ALIVE "p.INVENTORY:SetItemAmount('%s',%d,true) " PL_REINIT "return '%s %s'",
             ITEMS[a][0],b? 1 : 0,ITEMS[a][1],b? "on" : "off"); break;
  case PA_ALL_ITEMS:
    snprintf(L,sizeof L,PL_PLAYER PL_ALIVE "for k,v in pairs(SwrPractice.all) do p.INVENTORY:SetItemAmount(k,v,true) end\n"
             PL_REINIT "return 'Every upgrade on'"); break;
  case PA_MAP: snprintf(L,sizeof L,PL_PLAYER PL_ALIVE "Game.ScanVisitDiscoverEverything() return 'Map revealed'"); break;
  case PA_SAVE:
    snprintf(L,sizeof L,PL_PLAYER PL_ALIVE PL_STORY "local sec=Game.GetPlayerBlackboardSectionName() local st=Blackboard.GetProp(sec,'StartPoint')\n"
             "if type(st)~='string' or st=='' then st='StartPoint0' end Game.SaveGame('savedata','SwrPractice',st,true) return 'Saved: you start at '..st"); break;
  case PA_LOAD_SAVE: snprintf(L,sizeof L,PL_ALIVE "Game.LoadGame('savedatacache') return 'Back to the last save'"); break;
  case PA_LOAD_CHECKPOINT: snprintf(L,sizeof L,PL_ALIVE "Game.LoadGame('checkpoint') return 'Back to the last checkpoint'"); break;
  case PA_UNLOCK:
    snprintf(L,sizeof L,"local t=Game.GetDifficultyModesUnlocked() if type(t)~='table' then return 'No difficulty settings' end\n"
             "local s={} for k,v in pairs(t) do if type(k)=='string' and (k:find('Hard') or k:find('Expert') or k:find('Dread')) then t[k]=true s[#s+1]=k end end\n"
             "Game.SetDifficultyModesUnlocked(t) return 'Unlocked: '..table.concat(s,', ')"); break;
  case PA_METSUIT:
    snprintf(L,sizeof L,PL_PLAYER PL_ALIVE "return SwrPractice.Suit(%d)",b? 1 : 0); break;
  case 99: { const char* s=getenv("SWR_TEST_PRACTICE_CODE"); if(!s) return 0; snprintf(L,sizeof L,"%s",s); break; }   /* tests only */
  default: return 0; }
  if(what!=PA_UNLOCK && what!=PA_LOAD_SAVE && what!=PA_LOAD_CHECKPOINT && what!=99){ extern void ach_practice_used(void); ach_practice_used(); }   /* achievements.c: none until a restart */
  return queue(L,0); }

/* the menu asks for the readout while the PRACTICE tab is open */
void practice_want_readout(void){
  if(practice_state()<2) return;
  u64 now=plat_ns(); int q=0;
  lk(); if(!g_readout_pending && now-g_readout_ns>250000000ull){ g_readout_pending=1; g_readout_ns=now; q=1; } ul();
  if(q && !queue(PL_READ,1)){ lk(); g_readout_pending=0; ul(); } }

/* ---------------------------------------------------------------- host functions (game thread, x0 = lua_State) */
static void h_poll(CPU* c, u64 e){ (void)e;
  u64 L=c->x[0]; PCmd m={0};
  lk(); if(g_qn){ m=g_q[0]; memmove(g_q,g_q+1,(size_t)(g_qn-1)*sizeof *g_q); g_qn--; g_cur=m.kind; } ul();
  if(!m.lua){ c->x[0]=L; if(!rdv_gcall(c,G_LUA_PUSHNIL)) return; rdv_native_ret(c,1); return; }
  size_t n=strlen(m.lua); u64 sp=c->x[31], b=rdv_stack_take(c,n+16); memcpy(GP(b),m.lua,n); free(m.lua);
  c->x[0]=L; c->x[1]=b; c->x[2]=n; int ok=rdv_gcall(c,G_LUA_PUSHLSTR); c->x[31]=sp; if(!ok) return;
  rdv_native_ret(c,1); }
static void h_reply(CPU* c, u64 e){ (void)e;   /* Reply(ok, text) */
  u64 L=c->x[0]; c->x[1]=1; if(!rdv_gcall(c,G_LUA_TOBOOLEAN)) return; int okv=(int)(u32)c->x[0];
  u64 s=0, len=0; int r=rdv_lua_tostr(c,L,2,&s,&len); if(r<0) return;
  char t[512]; size_t n= r>0? (len<sizeof t-1? len : sizeof t-1) : 0; if(n) memcpy(t,GP(s),n); t[n]=0;
  lk();
  if(g_cur==1){ if(okv) snprintf(g_readout,sizeof g_readout,"%s",t); g_readout_pending=0; }
  else { snprintf(g_status,sizeof g_status,"%s%s",okv? "" : "Did not work: ",t); LOG("practice: %s%s\n",okv? "" : "failed: ",t); }
  g_cur=-1; ul();
  rdv_native_ret(c,0); }
static void h_beat(CPU* c, u64 e){ (void)e;   /* Beat(Samus is dead) */
  c->x[1]=1; if(!rdv_gcall(c,G_LUA_TOBOOLEAN)) return;
  g_dead=(u32)c->x[0]!=0; g_beat_ns=plat_ns(); rdv_native_ret(c,0); }
static void h_stale(CPU* c, u64 e){ (void)e;   /* true once per quiet spell: the caller schedules a new loop */
  u64 now=plat_ns(), b=g_beat_ns; int st= !b || now-b>1500000000ull;
  if(st){ g_beat_ns=now; static int said; if(!said || b){ said=1; LOG("practice: %s the game connection loop\n",b? "restarting" : "starting"); } }
  c->x[1]=(u64)st; if(!rdv_gcall(c,G_LUA_PUSHBOOL)) return; rdv_native_ret(c,1); }
static void h_flag(CPU* c, u64 e){ (void)e;   /* Flag(1): New Game+ (every upgrade on a new file) */
  u64 L=c->x[0]; c->x[1]=1; if(!rdv_gcall(c,G_LUA_TOINTEGER)) return; i64 w=(i64)c->x[0];
  int on= w==1 && g_opt_ngplus; if(w==1){ extern void ach_ngplus(int on); ach_ngplus(on); }
  if(on) LOG("practice: New Game+: the new file starts with every upgrade\n");
  c->x[0]=L; c->x[1]=(u64)on; if(!rdv_gcall(c,G_LUA_PUSHBOOL)) return; rdv_native_ret(c,1); }

/* The chunk. Arguments: the five host functions. SwrPractice.Load is the game's own fade-out-and-load (Scenario module) */
static const char PR_LUA[]=
"local Poll,Reply,Beat,Stale,Flag=...\n"
"local tostring,loadstring,pcall,type,pairs,rawset,rawget,setmetatable,getmetatable,select,unpack=tostring,loadstring,pcall,type,pairs,rawset,rawget,setmetatable,getmetatable,select,unpack\n"
"local P={n=0} SwrPractice=P\n"
"P.items={ITEMS}\n"
"P.all={ITEM_MAX_LIFE=799,ITEM_CURRENT_LIFE=799,ITEM_MAX_SPECIAL_ENERGY=1000,ITEM_CURRENT_SPECIAL_ENERGY=1000,\n"
"  ITEM_WEAPON_MISSILE_MAX=150,ITEM_WEAPON_MISSILE_CURRENT=150,ITEM_WEAPON_POWER_BOMB_MAX=10,ITEM_WEAPON_POWER_BOMB_CURRENT=10,ITEM_SPECIAL_ENERGY=1}\n"
"for _,k in pairs(P.items) do P.all[k]=1 end\n"
"local addgui\n"
"function P.Dead() local p=Game.GetPlayer() return p~=nil and p.LIFE~=nil and p.LIFE.fCurrentLife<=0 end\n"
"local function step() Beat(P.dead==true) P.dead=P.Dead()\n"
"  if P.fadein~=nil and Game.GetScenarioID()==P.fadein and Game.GetPlayer()~=nil then P.fadein=nil pcall(Scenario.FadeIn) end\n"
"  if P.lock and Scenario~=nil and not Scenario.bWaitingForScenarioChange and Game.GetPlayer()~=nil then P.Lock(false) end\n"
"  for i=1,8 do local s=Poll() if s==nil then break end\n"
"    local f,err=loadstring(s,'practice')\n"
"    if f==nil then Reply(false,tostring(err)) else local ok,r=pcall(f) Reply(ok,tostring(r)) end end end\n"
"local function start()\n"
"  P.dead=false P.n=P.n+1 local name='U'..P.n P.cur=name\n"
"  P[name]=function() local ok,err=pcall(step) if not ok then pcall(Reply,false,tostring(err)) end\n"
"    if P.cur==name then addgui(0,'SwrPractice.'..name,'') end end\n"
"  addgui(0,'SwrPractice.'..name,'') end\n"
"local function chk() if Stale() then pcall(start) end end\n"
   /* energy locked from GO until the new area is in: dying in the 1.4 s before the load made an arrival checkpoint with 0 energy (MEASURED) */
"function P.Lock(on) P.lock=on local p=Game.GetPlayer() if p~=nil and p.LIFE~=nil then pcall(function() p.LIFE.bCurrentLifeLocked=on end) end end\n"
"function P.Load(sc,st)\n"
"  P.Lock(true)\n"
"  if st=='ST_BossRush' then P.fadein=sc end\n"   /* a Boss Rush room waits for the Boss Rush menu's fade-in */
"  if Scenario~=nil and type(Scenario.FadeOutAndLoad)=='function' then Scenario.FadeOutAndLoad('c10_samus',sc,st) else Game.LoadScenario('c10_samus',sc,st,'',1.0) end end\n"
"function P.Suit(on)\n"
"  local p=Game.GetPlayer() if p==nil then return 'Samus is not in the game yet' end\n"
"  local n=Game.GetPlayerName()\n"
"  if on==1 and (Game.GetItemAmount(n,'ITEM_HYPER_SUIT') or 0)==0 then local k={}\n"   /* the suit takes the beams and missiles: keep them */
"    for i in pairs(P.all) do if i~='ITEM_CURRENT_LIFE' and i~='ITEM_MAX_LIFE' then k[i]=Game.GetItemAmount(n,i) or 0 end end P.keep=k end\n"
"  p.INVENTORY:SetItemAmount('ITEM_HYPER_SUIT',on,true) p.INVENTORY:SetItemAmount('ITEM_WEAPON_HYPER_BEAM',on,true)\n"
"  if on==0 and P.keep~=nil then for i,v in pairs(P.keep) do p.INVENTORY:SetItemAmount(i,v,true) end P.keep=nil end\n"
"  local a='Default' if on==1 then a='Hyper' elseif (Game.GetItemAmount(Game.GetPlayerName(),'ITEM_GRAVITY_SUIT') or 0)>0 then a='Gravity'\n"
"  elseif (Game.GetItemAmount(Game.GetPlayerName(),'ITEM_VARIA_SUIT') or 0)>0 then a='Varia' end\n"
"  if on==1 and p.LIFE~=nil then pcall(function() p.LIFE:StopLifeAlarmSFX() end) end\n"
"  p.MODELUPDATER.sModelAlias=a p.MODELUPDATER:ForceUpdate() pcall(guicallbacks.OnPlayerReinit)\n"
"  return on==1 and 'Metroid Suit on' or 'Metroid Suit off' end\n"
"local function wrapgame(G)\n"
"  if type(G)~='table' or P.wrapped or type(G.AddGUISF)~='function' then return end\n"
"  P.wrapped=true addgui=G.AddGUISF\n"
"  for _,k in pairs({'AddSF','AddPSF','GetPlayer'}) do local o=G[k] if type(o)=='function' then G[k]=function(...) chk() return o(...) end end end end\n"
"local function wrapinit(I)\n"
"  local o=rawget(I,'CreateNewGameData') if type(o)~='function' then return end\n"
"  rawset(I,'CreateNewGameData',function(...)\n"
"    local t,keep=rawget(I,'tNewGameInventory'),nil\n"
"    if type(t)=='table' and Flag(1) then keep={} for k,v in pairs(t) do keep[k]=v end for k,v in pairs(P.all) do t[k]=v end end\n"
"    local r={pcall(o,...)}\n"
"    if keep then for k in pairs(P.all) do t[k]=nil end for k,v in pairs(keep) do t[k]=v end end\n"
"    if not r[1] then error(r[2],0) end return select(2,unpack(r)) end) end\n"
"if type(Game)=='table' then wrapgame(Game) end\n"
"if type(Init)=='table' then wrapinit(Init) end\n"
"if getmetatable(_G)==nil and (not P.wrapped or type(Init)~='table') then\n"
"  local gm={} gm.__newindex=function(t,k,v) rawset(t,k,v)\n"
"    if not P.wrapped then local g=rawget(t,'Game') if g~=nil then wrapgame(g) end end\n"
"    if k=='Init' and type(v)=='table' and getmetatable(v)==nil then\n"
"      setmetatable(v,{__newindex=function(t2,k2,v2) rawset(t2,k2,v2) if k2=='CreateNewGameData' then setmetatable(t2,nil) wrapinit(t2) end end}) end\n"
"    if P.wrapped and rawget(t,'Init')~=nil then setmetatable(t,nil) end end\n"
"  setmetatable(_G,gm) end\n";

static u64 g_fns[5];
static void practice_register(CPU* c, u64 L){
  static char* src; static size_t n;
  if(!src){   /* PR_LUA with the item list in place of {ITEMS} */
    char items[2048]; size_t k=0; items[0]=0;
    for(int i=0;i<NITEMS;i++) k+=(size_t)snprintf(items+k,sizeof items-k,"%s'%s'",i? "," : "",ITEMS[i][0]);
    const char* at=strstr(PR_LUA,"{ITEMS}"); size_t a=(size_t)(at-PR_LUA), rest=sizeof PR_LUA-1-a-7, tot=a+k+2+rest;
    src=malloc(tot+1); if(!src) return;
    memcpy(src,PR_LUA,a); src[a]='{'; memcpy(src+a+1,items,k); src[a+1+k]='}'; memcpy(src+a+2+k,at+7,rest); src[tot]=0; n=tot; }
  if(rdv_lua_chunk(c,L,src,n,"=practice",g_fns,5,"practice")){ g_ready=1; LOG("practice: tools ready (F1 menu, PRACTICE)\n"); } }

/* load / area events (speedrun.c's script hook): the Metroid Suit cheat puts the suit on again after them */
static volatile int g_epoch;
int practice_epoch(void){ return g_epoch; }
static volatile u64 g_death_ns;          /* the last CurrentScenario.OnPlayerDead (tests: actions timed from it) */
static void on_event(const char* kind, const char* name){
  if(!strcmp(kind,"load") || !strcmp(kind,"area")) g_epoch++;
  if(!strcmp(kind,"death")) g_death_ns=plat_ns();
  if(getenv("SWR_TEST_PRACTICE")) LOG("practice: game event %s %s\n",kind,name); }

/* main.c, after the game code is loaded and before the game starts: practice_tools=1 */
void practice_init(void){
  pm_init(&g_lk);
  if(!g_opt_practice) return;
  static const GuestFn F[5]={h_poll,h_reply,h_beat,h_stale,h_flag};
  if(!rdv_lua_core("practice",practice_register)){ g_opt_practice=0; return; }
  for(int k=0;k<5;k++) if(!(g_fns[k]=rdv_slot(F[k]))){ WARN("practice: no room for the host functions\n"); g_opt_practice=0; return; }
  { extern int game_event_listen(void (*)(const char*,const char*)); game_event_listen(on_event); }
  LOG("practice: practice tools on (New Game+ %s)\n",g_opt_ngplus? "on" : "off"); }
const char* practice_area_id(int a){ return a>=0 && a<NAREAS? AREAS[a].id : ""; }

/* Tests only. SWR_TEST_PRACTICE="T:action:a:b;..." queues practice_do(action, a, b) T seconds after the start (actions as
   in practice_do's enum: 0 warp, 1 boss, 2 item, 3 every upgrade, 4 map, 5 save, 6 last save, 7 last checkpoint, 8 unlock,
   9 Metroid Suit); "dT:..." counts the seconds from Samus's last death instead. SWR_TEST_PRACTICE_READOUT=1 logs the readout
   every 2 s. Called from cheats_tick (main thread) */
void practice_tick(void){
  if(!g_opt_practice) return;
  static int init; static const char* plan; static u64 t0, next_ro;
  if(!init){ init=1; plan=getenv("SWR_TEST_PRACTICE"); t0=plat_ns(); }
  u64 now=plat_ns();
  { static int ro=-1; if(ro<0){ const char* e=getenv("SWR_TEST_PRACTICE_READOUT"); ro= e && *e=='1'; }
    if(ro && now>=next_ro){ next_ro=now+2000000000ull; practice_want_readout();
      char r[512]; practice_readout(r,sizeof r); if(r[0]) LOG("practice: readout %s\n",r); } }
  while(plan && *plan){
    double t=0; int w=0, a=0, b=0; u64 from=t0;
    if(*plan=='d'){ from=g_death_ns; if(!from) break; }
    if(sscanf(plan+(*plan=='d'),"%lf:%d:%d:%d",&t,&w,&a,&b)<2){ plan=NULL; break; }
    if(now<from || (double)(now-from)/1e9<t) break;
    if(practice_state()<2) break;   /* waits for the loop */
    int ok=practice_do(w,a,b); LOG("practice: test action %d %d %d at %.1f s%s\n",w,a,b,(double)(now-t0)/1e9,ok? "" : " (refused)");
    const char* n=strchr(plan,';'); plan= n? n+1 : NULL; }
}
