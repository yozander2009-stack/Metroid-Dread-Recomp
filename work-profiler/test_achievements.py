#!/usr/bin/env python3
"""Offline test of the achievements (runtime/achievements.c): the real code against made-up save data in a stand-in for
the game's memory. New game, one condition of each kind, what blocks earning, past progress, the progress file and its
copy when damaged; and that docs/achievements.md lists what achievements.def has and each has its own picture.

Run: python work-profiler/test_achievements.py --cc gcc
"""
import argparse, os, re, subprocess, sys, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parent.parent
ap = argparse.ArgumentParser(); ap.add_argument('--cc', default=os.environ.get('CC', 'gcc')); a = ap.parse_args()
SRC = r'''
#include "achievements.c"
#include <stdarg.h>
u8* g_mem; u64 g_heap_size=0; char g_datadir[1024]=""; int g_frames; int g_opt_ngplus; static KThread T; static int in=1, assist; static const char* rando="";
void logf_(int l,const char* f,...){ (void)l; va_list a; va_start(a,f); printf("  | "); vprintf(f,a); va_end(a); }
static int held, twice; void pm_init(PMutex*m){(void)m;} void pm_lock(PMutex*m){(void)m; if(held++) twice=1;} void pm_unlock(PMutex*m){(void)m; held--;}
static int deny; int file_replace(const char*f,const char*t){ if(deny) return 0; remove(t); return rename(f,t)==0; }
static struct chk_game_state GS; const struct chk_game_state* chk_game_state(void){ return &GS; }
int plat_thread(PThreadFn fn,void*a,size_t s){ (void)s; fn(a); return 0; } u64 plat_ns(void){ return g_frames*16666667ull; } void plat_sleep_ns(i64 n){(void)n;}
KThread* kthread_cur(void){ return &T; } int swr_in_scenario(void){ return in; } int cheats_assist(void){ return assist; } const char* rando_running(void){ return rando; }
char* path_in(char*o,size_t n,int k,const char*b,const char*f,...){ (void)k;(void)b; va_list a; va_start(a,f); vsnprintf(o,(size_t)n,f,a); va_end(a); return o; }
static void (*L)(const char*,const char*); int game_event_listen(void(*fn)(const char*,const char*)){ L=fn; return 1; }
/* guest memory made from a dump */
static u64 top=0x20000000; static u64 al(u64 n){ u64 a=top; top+=(n+15)&~15ull; memset(GP(a),0,n); return a; }
static void w8(u64 a,u64 v){ memcpy(GP(a),&v,8); } static void w4(u64 a,u32 v){ memcpy(GP(a),&v,4); }
static u64 str(const char*s){ u64 a=al(strlen(s)+1); strcpy((char*)GP(a),s); return a; } static u64 mkid(const char*s){ u64 e=al(0x40); w8(e+0x10,str(s)); w4(e+0x18,(u32)strlen(s)); return e; }
static u64 G,U,E,LIFE; typedef struct{ char s[80]; u64 sec; int n; } Sec;
static void setf(u64 a,float f){ memcpy(GP(a),&f,4); }
static u64 bbs(char c){ return c=='u'? U : G+(c=='p'? 0x820 : 0x968); }
static void put(char st,const char*sn,const char*q,char ty,const char*v){
  u64 b=bbs(st), sp=gp(b+8), ip=gp(b+0x10); if(!sp){ sp=al(8*64); ip=al(8*64); w8(b+8,sp); w8(b+0x10,ip); } u32 n=gu(b+0x18); u64 s=0;
  for(u32 i=0;i<n;i++) if(id_is(gp(ip+8*i),sn,(u32)strlen(sn))) s=gp(sp+8*i);
  if(!s){ s=al(0x40); w8(s+0x20,al(24*6000)); w8(s+0x28,al(8*6000)); w8(sp+8*n,s); w8(ip+8*n,mkid(sn)); w4(b+0x18,n+1); }
  u32 k=gu(s+0x30), i; for(i=0;i<k;i++) if(id_is(gp(gp(s+0x28)+8*i),q,(u32)strlen(q))) break;
  u64 a=gp(s+0x20)+24*i; if(i==k){ w8(gp(s+0x28)+8*i,mkid(q)); w4(s+0x30,k+1); } w8(a+8,0x1000);
  int ref=(i%3)==0; u64 d=a; if(ref){ d=al(8); w8(a,d); w4(a+20,1); } else w4(a+20,0);
  if(ty=='b') *(u8*)GP(d)=(u8)atoi(v); else if(ty=='i') w4(d,(u32)atoll(v)); else if(ty=='f') setf(d,(float)atof(v));
  else { u64 o=al(0x30); w8(o,str(v)); w4(o+8,(u32)strlen(v)); w8(a,o); w4(a+20,0); } }
static void load(const char*f){  char l[4096]; u64 t0=top; (void)t0; FILE*h=fopen(f,"rb"); if(!h){ printf("no %s\n",f); exit(1); }
  memset(GP(G),0,0x2A00); w8(G+10680,E); if(U) memset(GP(U),0,0xf0);
  while(fgets(l,sizeof l,h)){ char*p[5]={0}; int n=0; l[strcspn(l,"\r\n")]=0; char*q=l; while(n<5){ p[n++]=q; q=strchr(q,'\t'); if(!q) break; *q++=0; } if(n==5) put(p[0][0],p[1],p[2],p[3][0],p[4]); } fclose(h); }
static void frames(int n){ while(n--){ g_frames++; ach_frame(); } }
static int got(void){ int n=0; for(int i=0;i<NA;i++) n+=g_got[i].when!=0; return n; }
static void toasts(void){ int i,n; while(ach_toast_take(&i,&n)) printf("  POPUP %s %d\n",i<0? "earlier" : DEF[i].id,n); }
static int fails; static void ck(const char*w,int c){ if(!c) fails++; printf("%s %s\n",c? "PASS" : "**FAIL**",w); }
static void reset(void){ memset(g_got,0,sizeof g_got); g_nmark=g_nflawless=0; g_practiced=0; assist=0; g_nt=0; remove("achievements.txt"); remove("achievements.bak"); }
static int has(const char*id){ return g_got[def_find(id)].when!=0; }
int main(int c,char**v){ setvbuf(stdout,0,_IONBF,0);
  g_mem=(u8*)calloc(1,1ull<<30)   /* touched only where used */; T.is_main=1; if(!g_mem) return 1;
  G=al(0x2A00); u64 slot=al(8); w8(MAINB+0x1CBA088,slot); w8(slot,G); u64 uo=al(0x300); w8(MAINB+0x1D47308,uo); U=al(0xf0); w8(uo+688,U); E=al(0x20); u64 en=al(0x200); w8(E+16,en); LIFE=al(0x60); w8(en+448,LIFE); setf(LIFE+84,99); w8(G+10680,E);
  remove("achievements.txt"); remove("achievements.bak"); frames(1);
  int pts=0; for(int i=0;i<NA;i++) pts+=DEF[i].points; printf("%d achievements, %d points\n",NA,pts);
  (void)c; (void)v; ck("49 achievements, 950 points",NA==49 && pts==950);
  extern int live(void); live(); printf("%s\n",fails? "FAILED" : "ALL PASS"); return fails; }
void t_unblock(void){ g_assisted=0; g_practiced=0; }
void carried(void);
/* #178: a new file made over a finished one: the game copies "GameCompleted" into it, with the new file's own id */
#define TIMED (has("clear_hard") + has("clear_dread") + has("clear_8h") + has("clear_4h") + has("clear_3h") + has("clear_light"))
static void finishes_are(const char*n){ put('u',"USER_DATA","GameCompletedAmount",'i',n); put('u',"USER_DATA",n[0]=='1'? "NormalModeCompleted" : "HardModeCompleted",'b',"1"); }   /* the first in normal mode, the next in hard mode */
static void hanubia(void){ put('g',"s080_shipyard","NumTanksPickedUp",'i',"0"); }
static void finish(void){ hanubia(); put('p',"SETTINGS","GameCompleted",'b',"1"); finishes_are("2"); frames(40); in=0; frames(16*2*NA); in=1; }
static void over(const char*id){ load("new.txt"); finishes_are("1"); put('p',"GAME","SaveDataID",'s',id); put('p',"SETTINGS","GameCompleted",'b',"1"); setf(G+0x730,0); put('g',"GAME","TotalPlayTime",'f',"0"); }
static void restart(void){ memset(g_got,0,sizeof g_got); g_nmark=g_nflawless=0; g_loaded=0; ach_load(); }
void carried(void){
  reset(); t_unblock(); over("over-file-1"); L("newgame",""); L("area","s010_cave"); setf(G+0x730,30); frames(600);
  ck("new game over a finished file: no clear of its own",TIMED==0); ck("the clear before it counts, without a pop-up",has("clear") && has("boss_ravenbeak") && g_got[def_find("clear")].early && !g_nt);
  setf(G+0x730,9000); frames(300); L("load",""); L("area","s010_cave"); frames(300); ck("loaded later: still none",TIMED==0);
  restart(); L("load",""); L("area","s080_shipyard"); hanubia(); frames(300); ck("after a restart, near its end: still none",TIMED==0 && has("clear"));
  finish(); ck("finished itself: hard, 8 h, 4 h, 3 h, few items",TIMED==5 && !has("clear_dread") && !g_got[def_find("clear_3h")].early);
  load("new.txt"); finishes_are("2"); put('p',"GAME","SaveDataID",'s',"over-file-1"); put('p',"SETTINGS","GameCompleted",'b',"1"); L("load",""); L("area","s010_cave"); frames(300); ck("its save from before the end is put back: nothing taken away",TIMED==5);
  reset(); over("over-file-2"); L("newgame",""); L("area","s010_cave"); frames(600); setf(G+0x730,15000); finish(); ck("finished itself in 4 h 10: not 4 h",has("clear_hard") && has("clear_8h") && !has("clear_4h") && !has("clear_3h"));
  setf(G+0x730,14000); L("load",""); L("area","s080_shipyard"); frames(300); ck("nor by its save from before the end",!has("clear_4h"));
  /* the player's count is read from disk after the save file's settings: not a finish */
  reset(); in=0; L("load",""); over("over-file-b"); put('u',"USER_DATA","GameCompletedAmount",'i',"0"); put('p',"GAME","SaveDataID",'s',"no"); frames(64); put('p',"GAME","SaveDataID",'s',"over-file-b"); finishes_are("1"); frames(64); in=1; L("newgame",""); L("area","s010_cave"); frames(600); ck("count read at the start: not a finish",TIMED==0 && marked("carried","over-file-b") && !marked("finished","over-file-b"));
  /* an empty slot: no mark, a normal file */
  reset(); load("new.txt"); finishes_are("1"); L("newgame",""); L("area","s010_cave"); frames(600); ck("new game in an empty slot: nothing",got()==0); setf(G+0x730,9000); finish(); ck("and its finish counts",TIMED==5 && !g_got[def_find("clear")].early);
  /* given wrongly by 0.8.0 and 0.8.1: taken back when that file is loaded, the rest stays; also from the older copy */
  reset(); g_got[def_find("clear_8h")].when=5; strcpy(g_got[def_find("clear_8h")].save,"before-it"); { static const char*const W[]={"clear_hard","clear_4h","clear_3h","clear_light","clear","boss_ravenbeak","power_varia"}; for(int i=0;i<7;i++){ int k=def_find(W[i]); g_got[k].when=6; strcpy(g_got[k].save,"over-file-3"); } } save_soon(); save_soon();
  over("over-file-3"); setf(G+0x730,1900); L("load",""); L("area","s010_cave"); frames(300); ck("wrong ones taken back",has("clear_8h") && has("clear") && has("power_varia") && TIMED==1); ck("with one message",g_nt==1 && g_toast[0].idx==-2 && g_toast[0].n==4); toasts();
  restart(); ck("not back after a restart",has("clear_8h") && has("clear") && TIMED==1);
  /* the same, first loaded with this rule when it is near its end: no hard game was finished by this player, so they are wrong */
  reset(); { static const char*const W[]={"clear_hard","clear_3h"}; for(int i=0;i<2;i++){ int k=def_find(W[i]); g_got[k].when=6; strcpy(g_got[k].save,"over-file-8"); } } over("over-file-8"); hanubia(); setf(G+0x730,9000); L("load",""); L("area","s080_shipyard"); frames(300); ck("near its end: taken back too",TIMED==0 && has("clear")); toasts();
  finish(); ck("then it is finished itself",TIMED==5);
  /* a hard game was finished before the new one: that stays true */
  reset(); { static const char*const W[]={"clear_hard","clear_4h"}; for(int i=0;i<2;i++){ int k=def_find(W[i]); g_got[k].when=6; strcpy(g_got[k].save,"over-file-9"); } } over("over-file-9"); finishes_are("2"); setf(G+0x730,900); L("load",""); L("area","s010_cave"); frames(300); ck("finished in hard mode earlier: that one is kept",TIMED==1 && has("clear_hard")); toasts();
  /* a finished save file of somebody else's, or from a console without the player's data, was found as past progress: kept */
  reset(); g_got[def_find("clear_hard")].when=6; g_got[def_find("clear_hard")].early=1; strcpy(g_got[def_find("clear_hard")].save,"over-file-a"); over("over-file-a"); hanubia(); setf(G+0x730,9000); L("load",""); L("area","s080_shipyard"); frames(300); ck("copied finished file: what was found before is kept",has("clear_hard")); toasts();
  /* the same entries, but that file was finished after all: nothing is taken */
  reset(); g_got[def_find("clear_3h")].when=6; strcpy(g_got[def_find("clear_3h")].save,"over-file-4"); over("over-file-4"); finishes_are("2"); setf(G+0x730,9000); put('g',"s090_skybase","NumTanksPickedUp",'i',"0"); L("load",""); L("area","s090_skybase"); frames(300); ck("finished file from before this rule: kept, and the rest found",TIMED==5 && g_got[def_find("clear_hard")].early); toasts();
  /* finished with cheats, or a New Game+ file, then a new game over it: no clear from that either */
  reset(); mark_add("clear","cheated-1"); over("over-file-5"); L("newgame",""); L("area","s010_cave"); frames(600); ck("over a file finished with cheats: nothing",!has("clear") && TIMED==0);
  reset(); mark_add("*","ngplus-1"); over("over-file-6"); L("newgame",""); L("area","s010_cave"); frames(600); ck("over a New Game+ file: nothing",!has("clear") && TIMED==0);
  /* finished while achievements were off */
  reset(); over("over-file-7"); L("newgame",""); L("area","s010_cave"); frames(600); g_opt_ach=0; frames(40); finish(); g_opt_ach=1; setf(G+0x730,9000); L("load",""); L("area","s080_shipyard"); frames(300); ck("finished while it was off: found when loaded",TIMED==5); toasts();
  reset(); setf(G+0x730,0); }
int live(void){
  /* a made-up new file: nothing at first, then one thing at a time */
  FILE*f=fopen("new.txt","wb"); fprintf(f,"p\tGAME\tSaveDataID\ts\tnew-file-1\np\tSETTINGS\tDifficulty\ti\t1\ng\tGAME\tCompletion\ti\t0\ng\tGAME\tTotalPlayTime\tf\t100\ng\tPLAYER_INVENTORY\tITEM_VARIA_SUIT\tf\t0\ng\ts010_cave\tNumTanksPickedUp\ti\t0\ng\ts010_cave\tNumTanksPickedUpMax\ti\t29\n"); fclose(f);
  f=fopen("done.txt","wb"); fprintf(f,"p\tGAME\tSaveDataID\ts\tdone-file-1\np\tSETTINGS\tDifficulty\ti\t1\np\tSETTINGS\tGameCompleted\tb\t1\ng\tGAME\tCompletion\ti\t100\ng\tGAME\tTotalPlayTime\tf\t30000\ng\tPLAYER_INVENTORY\tITEM_VARIA_SUIT\tf\t1\ng\ts090_skybase\tNumTanksPickedUp\ti\t0\n"); fclose(f);
  reset(); load("done.txt"); L("load",""); L("area","s010_cave"); frames(300); ck("a finished save: past progress, no pop-up each",has("clear") && has("power_varia") && g_nt==1 && g_toast[0].idx==-1); toasts();
  /* the opening: the game gives Samus the Varia Suit for a cutscene and takes it back */
  reset(); load("new.txt"); L("newgame",""); L("area","s010_cave"); { u64 p=al(8), m=al(0x100), pl=al(0x500); w8(MAINB+0x1CBA0F0,p); w8(p,m); w8(m+88,pl); frames(20); w4(pl+1200,2); put('g',"PLAYER_INVENTORY","ITEM_VARIA_SUIT",'f',"1"); frames(2000); ck("an ability only for a cutscene",got()==0);
    put('g',"PLAYER_INVENTORY","ITEM_VARIA_SUIT",'f',"0"); w4(pl+1200,0); frames(300); ck("nor after it",got()==0); }
  reset(); load("new.txt"); L("newgame",""); L("area","s010_cave"); frames(300); toasts(); ck("new game: nothing",got()==0);
  put('g',"PLAYER_INVENTORY","ITEM_VARIA_SUIT",'f',"1"); frames(NA+2); toasts(); ck("ability",got()==1 && has("power_varia"));
  put('g',"s010_cave","NumTanksPickedUp",'i',"28"); frames(NA+2); AchView av; ach_get(def_find("items_artaria"),&av); ck("progress 28/29",av.cur==28 && av.goal==29 && got()==1);
  put('g',"s010_cave","NumTanksPickedUp",'i',"29"); frames(NA+2); ck("area complete",has("items_artaria"));
  put('g',"MINIMAP","MINIMAP:EmmyDead[s010_cave]",'b',"1"); frames(NA+2); ck("E.M.M.I.",has("emmi_artaria"));
  /* boss: only when both marks are there */
  put('g',"s010_cave","SG_Scorpius:SPAWNGROUP:NumDeaths",'i',"1"); put('g',"s010_cave","SG_Scorpius:SPAWNGROUP:Enabled",'b',"1"); frames(NA+2); ck("boss half marked: no",!has("boss_corpius"));
  put('g',"s010_cave","SG_Scorpius:SPAWNGROUP:Enabled",'b',"0"); frames(NA+2); ck("boss",has("boss_corpius"));
  /* Escue and Golzuna: the Core-X they leave is the end */
  L("room","x"); frames(3); L("boss","SP_SuperQuetzoa_superquetzoa"); L("boss","SP_SuperGoliath_supergoliath"); ck("before the Core-X: not yet",!has("flawless") && !g_nflawless);
  setf(LIFE+84,98); frames(2); L("boss","SP_SuperQuetzoa_CoreX_core_x_superquetzoa"); ck("hurt by the Core-X: no",!has("flawless") && !g_nflawless); setf(LIFE+84,99);
  L("room","y"); frames(3); L("boss","SP_SuperQuetzoa_CoreX_core_x_superquetzoa"); L("boss","SP_SuperGoliath_CoreX_core_x"); ck("after the Core-X: both",has("flawless") && g_nflawless==2);
  g_nflawless=0; g_got[def_find("flawless")].when=0;
  /* flawless */
  L("room","a"); frames(3); setf(LIFE+84,90); frames(2); L("boss","SP_kraid"); ck("hurt: not flawless",!has("flawless"));
  L("room","b"); frames(3); setf(LIFE+84,99); frames(2); L("boss","SP_scorpius_1"); ck("flawless",has("flawless") && g_nflawless==1);
  L("boss","SP_scorpius_1"); L("room","c"); frames(2); L("boss","SP_hydrogiga"); ck("two different",!has("flawless_3")); L("boss","SP_CooldownX"); ck("three different",has("flawless_3"));
  L("boss","SP_ChozoWarriorX_chozowarrior"); L("boss","SP_ChozoCommander_X_chozocommanderx"); L("boss","SP_Somebody"); ck("first phase, the X after the last fight, others: ignored",g_nflawless==3);
  L("boss","SP_RCW_001_chozorobotsoldier"); L("boss","SP_ChozoWarriorX_Phase2_chozowarriorx"); L("boss","SP_CWX_Phase2_chozowarriorxnormal"); L("boss","SP_CWX_Elite_Phase2_chozowarriorxelite"); L("boss","SP_ChozoCommander_chozocommander"); ck("the other bosses",g_nflawless==7 && !strcmp(g_flawless[5],"elite")); g_nflawless=3; save_soon(); save_soon();   /* the copy too */
  L("room","r1"); frames(3); setf(LIFE+84,50); frames(2); ck("hurt",g_hurt); setf(LIFE+84,0); frames(2); L("death","Samus"); frames(2); setf(LIFE+84,99); frames(3); ck("a new try after a death in the same room",!g_hurt);
  /* cheats: skipped for this save, not for another; not granted by a later load */
  assist=1; frames(2); ck("blocked",ach_block()==1); int n=got(); put('g',"MINIMAP","MINIMAP:EmmyDead[s020_magma]",'b',"1"); frames(NA+2); ck("cheats: nothing",got()==n && g_nmark==1);
  L("room","d"); frames(2); L("boss","SP_SuperQuetzoa_CoreX_core_x_superquetzoa"); ck("cheats: no flawless",g_nflawless==3);
  assist=0; frames(2); ck("still blocked after cheats go off",ach_block()==1);
  /* the next start of the game */
  Got k[NA_MAX]; memcpy(k,g_got,sizeof k); int nm=g_nmark; memset(g_got,0,sizeof g_got); g_nmark=g_nflawless=0; g_loaded=0; ach_load(); ck("file read back",!memcmp(k,g_got,sizeof k) && g_nmark==nm && g_nflawless==3);
  L("load",""); L("area","s010_cave"); frames(300); ck("later load doesn't grant it",!has("emmi_cataris"));
  put('p',"GAME","SaveDataID",'s',"other-file"); L("load",""); L("area","s010_cave"); frames(300); ck("the same in another save file counts (still in the blocked session: earlier)",has("emmi_cataris"));
  reset(); t_unblock(); load("new.txt"); L("load",""); L("area","s010_cave"); frames(300); assist=1; put('g',"MINIMAP","MINIMAP:EmmyDead[s010_cave]",'b',"1"); frames(300); ck("cheated",!has("emmi_artaria"));
  t_unblock(); assist=0; load("new.txt"); L("load",""); L("area","s010_cave"); frames(300); ck("an older save of it loaded without cheats",!has("emmi_artaria")); put('g',"MINIMAP","MINIMAP:EmmyDead[s010_cave]",'b',"1"); frames(300); ck("done again without cheats: earned",has("emmi_artaria")); toasts();
  /* the area's maximum counts up while it loads: no unlock from it */
  put('g',"s020_magma","NumTanksPickedUp",'i',"5"); put('g',"s020_magma","NumTanksPickedUpMax",'i',"5"); frames(300); ck("area max still counting",!has("items_cataris"));
  put('g',"GAME","NumTanksPickedUp",'i',"61"); frames(300); ck("61 of 123",!has("items_half")); put('g',"GAME","NumTanksPickedUp",'i',"62"); frames(300); ck("62 of 123",has("items_half")); toasts();
  setf(G+0x730,14500); /* finish: hard, on the way out (no scenario) */
  toasts(); reset(); { extern void t_unblock(void); t_unblock(); } load("new.txt"); L("load",""); L("area","s010_cave"); frames(300); n=got(); in=0; put('p',"SETTINGS","GameCompleted",'b',"1"); put('g',"GAME","TotalPlayTime",'f',"15000"); frames(16*2*NA); in=1; toasts();
  ck("clear, hard, 8 h; not dread, not 4 h",has("clear") && has("clear_hard") && has("clear_8h") && !has("clear_dread") && !has("clear_4h") && has("boss_ravenbeak") && has("clear_light")); reset(); load("new.txt"); setf(G+0x730,14500); L("load",""); L("area","s010_cave"); frames(300); put('p',"SETTINGS","GameCompleted",'b',"1"); frames(300); ck("running time 14500 s, saved 100 s: 8 h, not 4 h",has("clear_8h") && !has("clear_4h")); toasts();
  /* rando, ng+ */
  reset(); rando="Dread-X"; load("done.txt"); L("load",""); L("area","s010_cave"); frames(300); ck("randovania: nothing but the player's own",ach_block()==5 && !has("clear") && !has("power_varia")); rando=""; frames(1);
  g_opt_ngplus=1; load("new.txt"); L("newgame",""); L("area","s010_cave"); frames(300); ck("new game+ set but not applied: a normal file",ach_block()==0 && !marked("*","new-file-1"));
  load("new.txt"); L("newgame",""); ach_ngplus(1); L("area","s010_cave"); put('g',"PLAYER_INVENTORY","ITEM_VARIA_SUIT",'f',"1"); frames(300); g_opt_ngplus=0; ck("new game+",ach_block()==4 && !has("power_varia"));
  L("load",""); L("area","s010_cave"); frames(300); ck("new game+ file loaded later",ach_block()==4 && !has("power_varia"));
  /* damaged file: main cut off / garbage, bak good */
  reset(); g_got[0].when=5; g_got[3].when=6; save_soon(); g_got[7].when=7; save_soon(); f=fopen("achievements.txt","rb+"); fseek(f,0,2); long z=ftell(f); fclose(f); 
  f=fopen("achievements.txt","wb"); for(int i=0;i<z;i++) fputc(i*37&255,f); fputs("\ngot emmi_first 5 live\ngot nope 9 live x\nfuture thing 1\n",f); fclose(f);
  memset(g_got,0,sizeof g_got); g_loaded=0; g_nkeep=0; ach_load(); ck("damaged file: the older copy is used",g_got[0].when==5 && g_got[3].when==6 && !g_got[7].when); ck("newer version's lines kept",g_nkeep==2); save_soon(); { char b[4000]; f=fopen("achievements.txt","rb"); size_t r=fread(b,1,3999,f); b[r]=0; fclose(f); ck("and written back",strstr(b,"future thing 1") && strstr(b,"got nope 9 live x")); }
  carried();
  g_opt_ach=0; n=got(); load("done.txt"); L("load",""); frames(300); ck("off: nothing",got()==n); g_opt_ach=1;

  /* the setting goes on during play: past progress, no events needed; bosses don't count while it is off */
  reset(); t_unblock(); load("done.txt"); L("load",""); L("area","s010_cave"); g_opt_ach=0; frames(5); setf(LIFE+84,99); g_hurt=0; g_energy=99; L("boss","SP_kraid"); L("boss","SP_chozocommanderx"); ck("off: no boss",got()==0 && g_nflawless==0);
  g_area[0]=0; GS.area="s010_cave"; g_opt_ach=1; frames(2); ck("switched on in the middle of a fight: not without damage",g_hurt==1); frames(300); ck("switched on during play: earlier progress",has("clear") && has("power_varia") && g_got[def_find("clear")].early && g_nt==1);
  reset(); assist=1; g_opt_ach=0; frames(3); assist=0; g_opt_ach=1; frames(3); ck("a cheat used while it was off still blocks",ach_block()==1); t_unblock();
  reset(); g_opt_ach=0; load("new.txt"); L("newgame",""); ach_ngplus(1); frames(3); ck("new game+ while off: written down",marked("*","new-file-1") && !g_ng); g_opt_ach=1; g_nmark=0;
  /* the reason shown: cheats before practice tools; 50% damage */
  reset(); t_unblock(); load("new.txt"); L("load",""); L("area","s010_cave"); frames(300); assist=2; frames(2); put('g',"PLAYER_INVENTORY","ITEM_VARIA_SUIT",'f',"1"); frames(NA+2); ck("50% damage",ach_block()==2 && got()==0);
  assist=0; ach_practice_used(); frames(NA+2); ck("practice tools",ach_block()==3 && got()==0); assist=1; frames(2); ck("cheat and practice tools: cheat",ach_block()==1); assist=0; t_unblock();
  /* finished too late, then the save from before the end is loaded */
  reset(); setf(G+0x730,0); load("new.txt"); L("load",""); L("area","s010_cave"); put('g',"GAME","TotalPlayTime",'f',"14000"); setf(G+0x730,14500); frames(300);
  in=0; hanubia(); put('p',"SETTINGS","GameCompleted",'b',"1"); frames(16*2*NA); in=1; ck("4 h missed",has("clear") && has("clear_8h") && !has("clear_4h"));
  setf(G+0x730,14000); L("load",""); L("area","s010_cave"); frames(300); ck("4 h not given by the save from before the end",!has("clear_4h")); setf(G+0x730,0);
  /* Boss Rush: the player's own data */
  reset(); t_unblock(); L("area","s201_bossrush_scorpius"); put('u',"MINIMAP","BossRushCompleted",'b',"1"); frames(NA+2); ck("boss rush",has("rush_boss") && !has("rush_dread")); g_rush=0;
  /* the disk: a failed write is tried again at the end, the old file stays */
  reset(); g_got[0].when=5; save_soon(); g_got[1].when=6; deny=1; save_soon(); ck("failed: noted",g_failed && !g_writer && !g_dirty); deny=0; memset(g_got,0,sizeof g_got); g_loaded=0; ach_load(); ck("failed: the old file is whole",g_got[0].when==5 && !g_got[1].when);
  g_got[1].when=6; g_failed=1; ach_exit(); memset(g_got,0,sizeof g_got); g_loaded=0; ach_load(); ck("one more try at the end",g_got[1].when==6 && !g_failed);
  ck("no lock taken twice",!twice && !held);
  reset(); return 0; }
'''
defs = re.findall(r'^ACH\("(\w+)", (\w+), (\d+), (\d), "([^"]+)", "([^"]*)", "([^"]*)", "([^"]*)"', (ROOT / 'runtime' / 'achievements.def').read_text(encoding='utf-8'), re.M)
ids = [d[0] for d in defs]; events = [d[4] for d in defs]; doc = (ROOT / 'docs' / 'achievements.md').read_text(encoding='utf-8')
bad = []
if len(set(ids)) != len(ids) or len(set(events)) != len(events): bad.append('an id or event name is there twice')
bad += ['row not in docs/achievements.md: ' + d[0] for d in defs if '| %s | %s | %s | `%s` |' % (d[5].replace('%s', d[7]), d[6].replace('%s', d[7]), d[2], d[0]) not in doc]
bad += ['in docs/achievements.md only: ' + i for i in re.findall(r'\| `(\w+)` \|', doc) if i not in ids]
icons = dict(re.findall(r'^\{"(\w*)", "([^"]*)"\}', (ROOT / 'runtime' / 'dread_ui' / 'ach_icons.inc').read_text(encoding='utf-8'), re.M))
bad += ['no picture of its own: ' + i for i in ids + [''] if i not in icons or list(icons.values()).count(icons[i]) != 1]
bad += ['picture without an achievement: ' + i for i in icons if i and i not in ids]
for i, d in icons.items():
    for c in d.split(';'):
        k, *v = c.split(); k = k.lower(); n = len([float(x) for x in v])
        if not (n % 2 == 0 and 4 <= n <= 80 if k in 'lpf' else n == {'c': 3, 'o': 3, 'a': 5, 'h': 5}.get(k)): bad.append('picture %s: %s' % (i, c))
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
    c = os.path.join(t, 't.c'); exe = os.path.join(t, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w', encoding='utf-8').write(SRC)
    subprocess.run([a.cc, '-O1', '-w', '-I', str(ROOT / 'runtime'), '-o', exe, c] + ([] if os.name == 'nt' else ['-lm', '-lpthread']), check=True)
    r = subprocess.run([exe], cwd=t, capture_output=True, text=True, errors='replace', timeout=120)
n = r.stdout.count('PASS ') ; fail = [l for l in r.stdout.splitlines() if 'FAIL' in l] + bad
if r.returncode or fail or 'ALL PASS' not in r.stdout: print(r.stdout[-3000:], r.stderr[-1000:]); print('\n'.join(fail)); sys.exit('achievements: FAILED')
print('achievements: %d in the list, all in the docs, each with its own picture; %d checks PASS' % (len(ids), n))
