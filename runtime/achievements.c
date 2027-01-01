/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* Achievements ([Gameplay] achievements, achievement_popups; both on by default): the port's own list (achievements.def).

   Conditions. The game keeps its progress in "blackboards": named sections of named values, what its save files hold.
   ach_frame (main thread, the end of the main loop's present, as speedrun_frame) reads them, never writes them, and
   looks at one achievement per frame; the same check serves a save that was just loaded and live play. A pass over the
   whole list takes under a second at 60 FPS. After a load the first full pass is "earlier" progress: granted without a
   pop-up each, with one message that says how many.
     game object = [[main+0x1CBA088]]: +0x968 the game's progress, +0x820 the save file's settings
     user data   = [main+0x1D47308]:   +688 -> the player's
     blackboard:  +0x08 sections (pointers), +0x10 their ids, +0x18 count
     section:     +0x20 values (24 bytes: value or pointer to it, type, flags, 1 = by reference), +0x28 ids, +0x30 count
     id:          +0x10 text, +0x18 length
   (names and layouts from the dread-decomp project, MIT; Dread 2.1.0)

   What doesn't earn achievements, until the game is restarted: a cheat that was on (the free camera is fine), damage
   taken at 50%, the practice tools. What becomes true meanwhile is written down for that save file ("skip"), so loading
   the save later doesn't grant it after all. Save files made with New Game+ and Randovania seeds never earn any.

   New game over a finished file (#178): the game copies that file's "GameCompleted" into the new one, to keep the extras
   unlocked. settle() tells such a file ("skip carried <save>") from one that was finished itself; its own finish is seen by
   the player's count of finished games ("skip finished <save>").

   Progress: <name>_data/achievements.txt (or in the saves folder that was set), one line each; the game's own saves are not touched. It is written to a new
   file that then replaces the old one, which stays as achievements.bak; reading takes every line it understands from
   both, so a damaged file loses at most its last line. Lines it doesn't know (a newer version's) are kept.

   Another service (for example a launcher's achievements): ach_announce is the one place every unlock goes through. */
#include "rt.h"
#include "companion.h"
#include <math.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

enum { AC_EMMI, AC_BOSS, AC_POWER, AC_ITEM, AC_CLEAR, AC_SKILL };
typedef struct { const char* id; int cat, points, hidden; const char* event; const char* title; const char* desc; const char* arg; const char* cond; } AchDef;
static const AchDef DEF[]={
#define ACH(id,cat,points,hidden,event,title,desc,arg,cond) {id,AC_##cat,points,hidden,event,title,desc,arg,cond},
#include "achievements.def"
#undef ACH
};
#define NA ((int)(sizeof DEF/sizeof *DEF))
#define NA_MAX 128
typedef char ach_too_many[NA<=NA_MAX? 1 : -1];

int g_opt_ach=1;           /* achievements: track progress */
int g_opt_ach_popups=1;    /* achievement_popups */
extern int g_frames; extern u64 g_heap_size;

/* what the UI threads read too: under g_lk */
static PMutex g_lk; static volatile int g_lk_ok;
typedef struct { long long when; int early; char save[40]; } Got;
static Got g_got[NA_MAX];                       /* when != 0: earned */
static float g_cur[NA_MAX], g_goal[NA_MAX];     /* progress of the loaded save, goal 0 = none to show */
static int g_block;                             /* AB_*: why nothing is earned now */
typedef struct { int idx, n; } Toast;           /* idx >= 0: that achievement; -1: n were earned earlier; -2: n taken back */
#define NT 16
static Toast g_toast[NT]; static int g_nt;
enum { AB_NONE, AB_CHEATS, AB_DAMAGE, AB_PRACTICE, AB_NGPLUS, AB_RANDO };

/* ---------------------------------------------------------------- the progress file */
typedef struct { char id[24]; char save[40]; } Mark;   /* skip: id in that save; id "*": the whole save (New Game+); "carried", "finished": settle() */
static Mark* g_mark; static int g_nmark, g_cmark;
static char g_flawless[24][32]; static int g_nflawless;   /* bosses defeated without losing energy */
static char** g_keep; static int g_nkeep;               /* lines of a newer version */
static int g_loaded; static volatile int g_dirty, g_writer, g_twice;   /* under g_lk: to write, a writer runs, write the older copy anew too */
static volatile int g_failed;
static int def_find(const char* id){ for(int i=0;i<NA;i++) if(!strcmp(DEF[i].id,id)) return i; return -1; }
static int marked(const char* id, const char* save){ for(int i=0;i<g_nmark;i++) if(!strcmp(g_mark[i].id,id) && !strcmp(g_mark[i].save,save)) return 1; return 0; }
static int any_mark(const char* id){ for(int i=0;i<g_nmark;i++) if(!strcmp(g_mark[i].id,id)) return 1; return 0; }
static int mark_add(const char* id, const char* save){
  if(!save[0] || strlen(id)>=sizeof g_mark->id || strlen(save)>=sizeof g_mark->save || marked(id,save) || g_nmark>=20000) return 0;
  if(g_nmark==g_cmark){ int c=g_cmark? g_cmark*2 : 64; Mark* m=(Mark*)realloc(g_mark,(size_t)c*sizeof *m); if(!m) return 0; g_mark=m; g_cmark=c; }
  strcpy(g_mark[g_nmark].id,id); strcpy(g_mark[g_nmark].save,save); g_nmark++; return 1; }
static int flawless_add(const char* boss){
  for(int i=0;i<g_nflawless;i++) if(!strcmp(g_flawless[i],boss)) return 0;
  if(g_nflawless>=24 || strlen(boss)>=sizeof *g_flawless) return 0;
  strcpy(g_flawless[g_nflawless++],boss); return 1; }
static void ach_path(char* d, size_t n, const char* ext){ extern char g_datadir[]; path_in(d,n,SP_SAVES,g_datadir,"achievements.%s",ext); }
static int clean_word(const char* s){ if(!*s) return 0; for(;*s;s++) if((unsigned char)*s<=' ' || (unsigned char)*s>=127) return 0; return 1; }
static int file_read(const char* path){
  FILE* f=fopen(path,"rb"); if(!f) return -1;
  char l[256]; int n=0, bad=0;
  while(fgets(l,sizeof l,f)){
    size_t k=strlen(l); if(!k || l[k-1]!='\n'){ bad++; if(k==sizeof l-1){ int c; while((c=fgetc(f))!=EOF && c!='\n'){} } continue; }   /* cut off or too long */
    while(k && (l[k-1]=='\n' || l[k-1]=='\r' || l[k-1]==' ')) l[--k]=0;
    if(!k || l[0]=='#') continue;
    char a[64]="", b[64]="", c[64]=""; long long t=0; int text=1; for(size_t i=0;i<k;i++) if((unsigned char)l[i]<32 || (unsigned char)l[i]>=127) text=0;
    if(!text){ bad++; continue; }
    if(sscanf(l,"got %63s %lld %63s %63s",a,&t,b,c)==4 && t>0 && strlen(c)<40 && (!strcmp(b,"live") || !strcmp(b,"earlier"))){
      int i=def_find(a); n++;
      if(i>=0){ if(!g_got[i].when){ g_got[i].when=t; g_got[i].early=b[0]=='e'; snprintf(g_got[i].save,sizeof g_got[i].save,"%.39s",c); } continue; } }
    else if(sscanf(l,"skip %63s %63s",a,b)==2 && clean_word(a) && strlen(a)<24 && strlen(b)<40){ mark_add(a,b); n++; continue; }
    else if(sscanf(l,"flawless %63s",a)==1){ flawless_add(a); n++; continue; }
    else if(!strncmp(l,"got ",4) || !strncmp(l,"skip ",5)){ bad++; continue; }
    int dup=0; for(int i=0;i<g_nkeep;i++) if(!strcmp(g_keep[i],l)) dup=1;
    if(!dup && g_nkeep<500){ char** q=(char**)realloc(g_keep,(size_t)(g_nkeep+1)*sizeof *q); char* s=(char*)malloc(k+1); if(q) g_keep=q; if(q && s){ memcpy(s,l,k+1); g_keep[g_nkeep++]=s; } else free(s); } }
  fclose(f); if(bad) LOG("achievements: %d lines of %s could not be read and are left out\n",bad,path);
  return n; }
static void lk_init(void){ if(!g_lk_ok){ pm_init(&g_lk); g_lk_ok=1; } }
void ach_load(void){   /* once, before other threads use it: the Play screen (fe.cpp) or services (main.c) */
  if(g_loaded) return; g_loaded=1; lk_init();
  char p[1300], b[1300]; ach_path(p,sizeof p,"txt"); ach_path(b,sizeof b,"bak");
  int a=file_read(p), c=file_read(b), got=0; for(int i=0;i<NA;i++) got+=g_got[i].when!=0;
  if(a>=0 || c>=0) LOG("achievements: %d of %d earned%s\n",got,NA,a<0? " (from achievements.bak)" : ""); }
/* a thread of its own: a single write can take seconds on a busy disk, and unlocks happen mid-game */
static int to_disk(FILE* f){
#ifdef _WIN32
  return !_commit(_fileno(f));
#else
  return !fsync(fileno(f));
#endif
  }
static void writer(void* arg){
  extern int file_replace(const char* from, const char* to);   /* main.c */
  (void)arg; char p[1300], b[1300], t[1300]; ach_path(p,sizeof p,"txt"); ach_path(b,sizeof b,"bak"); ach_path(t,sizeof t,"new");
  for(;;){
    pm_lock(&g_lk); if(!g_dirty && g_twice){ g_twice=0; g_dirty=1; }   /* what was taken back must not return from achievements.bak */
    if(!g_dirty){ g_writer=0; pm_unlock(&g_lk); return; } g_dirty=0;
    size_t cap=4096+(size_t)NA*160+(size_t)g_nmark*80+(size_t)g_nkeep*260, n=0; char* o=(char*)malloc(cap);
    if(o){
      n+=(size_t)snprintf(o+n,cap-n,"# Achievements earned in this copy of the game. Not part of the game's save files; delete this file and achievements.bak to start over.\n");
      for(int i=0;i<NA;i++) if(g_got[i].when) n+=(size_t)snprintf(o+n,cap-n,"got %s %lld %s %s\n",DEF[i].id,g_got[i].when,g_got[i].early? "earlier" : "live",g_got[i].save[0]? g_got[i].save : "-");
      for(int i=0;i<g_nflawless;i++) n+=(size_t)snprintf(o+n,cap-n,"flawless %s\n",g_flawless[i]);
      for(int i=0;i<g_nmark;i++) n+=(size_t)snprintf(o+n,cap-n,"skip %s %s\n",g_mark[i].id,g_mark[i].save);
      for(int i=0;i<g_nkeep;i++) n+=(size_t)snprintf(o+n,cap-n,"%s\n",g_keep[i]); }
    pm_unlock(&g_lk);
    FILE* f= o? fopen(t,"wb") : NULL; int ok=0;
    if(f){ ok=fwrite(o,1,n,f)==n && !fflush(f) && to_disk(f); if(fclose(f)) ok=0; }
    free(o);
    if(!ok) WARN("achievements: can't write %s\n",t);
    else { file_replace(p,b); ok=file_replace(t,p); if(!ok) WARN("achievements: can't replace %s\n",p); }   /* each in one step: one of the two files is always whole */
    g_failed=!ok; } }
static void save_soon(void){   /* not under g_lk */
  pm_lock(&g_lk); g_dirty=1; int start=!g_writer; if(start) g_writer=1; pm_unlock(&g_lk);
  if(start && plat_thread(writer,NULL,256*1024)){ pm_lock(&g_lk); g_writer=0; pm_unlock(&g_lk); } }
void ach_exit(void){ if(g_failed && !g_writer){ g_failed=0; save_soon(); }   /* one more try */
  for(int i=0;i<200 && (g_writer || g_dirty);i++){ if(g_dirty && !g_writer) save_soon(); plat_sleep_ns(10000000); } }   /* normal exits: the last write finishes */

/* ---------------------------------------------------------------- every unlock */
/* The one place an unlock is announced; earlier = found in a loaded save. An adapter for another achievement service
   goes here: DEF[i].event is the name to send, `earlier` says it isn't happening now. */
static void ach_announce(int i, int earlier){
  char t[120]; snprintf(t,sizeof t,DEF[i].title,DEF[i].arg? DEF[i].arg : "");   /* the area's name where the title has a place for it */
  LOG("achievements: %s \"%s\" (%s, %d points) at frame %d\n",earlier? "earlier progress:" : "earned:",t,DEF[i].id,DEF[i].points,g_frames);
  if(!earlier && g_opt_ach_popups){ pm_lock(&g_lk); if(g_nt<NT){ g_toast[g_nt].idx=i; g_toast[g_nt++].n=1; } pm_unlock(&g_lk); } }
static void unlock(int i, int earlier, const char* save){
  if(i<0 || g_got[i].when) return;
  pm_lock(&g_lk); long long t=(long long)time(NULL); g_got[i].when= t>0? t : 1; g_got[i].early=earlier; snprintf(g_got[i].save,sizeof g_got[i].save,"%s",save); pm_unlock(&g_lk);
  ach_announce(i,earlier); save_soon(); }

/* ---------------------------------------------------------------- the game's blackboards, read-only */
#define MAINB 0x8005000ull   /* where main is loaded */
static int gptr(u64 a){ return ((a>=MAINB && a<0x80000000ull) || (a>=HEAP_BASE && a<HEAP_BASE+g_heap_size)) && !(a&7); }   /* in main or the heap */
static u64 gp(u64 a){ return gptr(a)? *(volatile u64*)GP(a) : 0; }
static u32 gu(u64 a){ return *(volatile u32*)GP(a); }
static int gtext(u64 a, u32 n){ return gptr(a&~7ull) && gptr((a+n)&~7ull); }
static int id_is(u64 e, const char* s, u32 n){ if(!gptr(e) || gu(e+0x18)!=n) return 0; u64 t=gp(e+0x10); return gtext(t,n) && !memcmp(GP(t),s,n); }
static u64 bb_section(u64 bb, const char* s, u32 n){
  if(!bb) return 0; u64 sec=gp(bb+8), ids=gp(bb+0x10); u32 k=gu(bb+0x18);
  if(!gptr(sec) || !gptr(ids) || k>256) return 0;
  for(u32 i=0;i<k;i++) if(id_is(gp(ids+8*i),s,n)){ u64 r=gp(sec+8*i); return gptr(r)? r : 0; }
  return 0; }
static u64 sec_value(u64 sec, const char* s, u32 n, int big){   /* guest address of the value; big: a type over 8 bytes, always held by pointer */
  u64 v=gp(sec+0x20), ids=gp(sec+0x28); u32 k=gu(sec+0x30);
  if(!gptr(v) || !gptr(ids) || k>20000) return 0;
  for(u32 i=0;i<k;i++) if(id_is(gp(ids+8*i),s,n)){ u64 a=v+24*i; if(!gp(a+8)) return 0; if(big || gu(a+20)==1){ a=gp(a); return gtext(a,4)? a : 0; } return a; }
  return 0; }
static u64 game_obj(void){ u64 g=gp(gp(MAINB+0x1CBA088)); return gptr(g)? g : 0; }
static u64 store(char c){
  if(c=='u'){ u64 o=gp(MAINB+0x1D47308); u64 b= gptr(o)? gp(o+688) : 0; return gptr(b)? b : 0; }
  u64 g=game_obj(); return g? g+(c=='p'? 0x820 : 0x968) : 0; }
static int save_id(char* d, size_t n){   /* the save file's own id (made with each new file) */
  d[0]=0; u64 b=store('p'), s=b? bb_section(b,"GAME",4) : 0, v=s? sec_value(s,"SaveDataID",10,1) : 0; if(!v) return 0;
  u64 t=gp(v); u32 k=gu(v+8); if(k<8 || k>=n || !gtext(t,k)) return 0;
  memcpy(d,GP(t),k); d[k]=0; for(u32 i=0;i<k;i++) if((u8)d[i]<=32 || (u8)d[i]>=127){ d[0]=0; return 0; } return 1; }

/* ---------------------------------------------------------------- conditions (achievements.def has the format) */
static float val_of(u64 a, char type){ if(type=='b') return *(volatile u8*)GP(a)? 1.0f : 0.0f; if(type=='i') return (float)(int)gu(a); float f; u32 u=gu(a); memcpy(&f,&u,4); return f; }
static int g_fin;   /* the loaded file's "GameCompleted": 0 not looked at, 1 its own, 2 from the file that was there before */
/* one term: 1 true, 0 false; cur / goal for the list's progress */
static int term(const char* p, const char* e, float* cur, float* goal){
  const char* bar=(const char*)memchr(p,'|',(size_t)(e-p)); if(!bar) return 0;
  const char* op=e; while(op>bar && op[-1]!=' ') op--;   /* the last word: type and test */
  if(op<=bar+1) return 0; const char* prop=bar+1; u32 pn=(u32)(op-1-prop);
  u64 bb=store(p[0]), s=bb? bb_section(bb,p+2,(u32)(bar-p-2)) : 0; if(!s) return 0;
  u64 v=sec_value(s,prop,pn,0); char ty=op[0]; const char* c=op+1;
  int ge=*c=='>', le=*c=='<'; if(ge || le) c++; if(*c=='=') c++; float want=(float)atof(c);
  float x= v? val_of(v,ty) : 0;
  if(pn==13 && !memcmp(prop,"TotalPlayTime",13)){ u64 g=game_obj(); float now= g? val_of(g+0x730,'f') : 0; if(now>x) x=now; }   /* the save's is as old as the last save; the running one is in the game object */
  if(pn==13 && !memcmp(prop,"GameCompleted",13) && g_fin!=1) x=0;
  if(ge){ *cur=x; *goal=want; return x>=want; }
  return le? x<=want : x==want; }
static int holds(const char* cond, float* cur, float* goal){
  const char* p=cond; *goal=0; *cur=0; int all=1;
  while(*p){
    const char* e=p; while(*e && strncmp(e," & ",3) && strncmp(e," or ",4)) e++;
    if(all){ float c=0, g=0; all=term(p,e,&c,&g); if(g>1){ *cur=c; *goal=g; } }
    int last=!*e, alt=!last && e[1]=='o';
    if(last || alt){ if(all) return 1; all=1; }
    p= last? e : e+(alt? 4 : 3); }
  if(strstr(cond," & ")) *goal=0;   /* a number of one part says nothing about the whole */
  return 0; }

/* ---------------------------------------------------------------- game events and the frame */
static volatile int g_practiced; void ach_practice_used(void){ g_practiced=1; }   /* practice.c: an action was started */
static int g_assisted;   /* cheats_assist() seen on while playing: 1 a cheat, 2 less damage */
static char g_area[48]; static char g_not[NA_MAX];   /* seen as not done yet since this save was loaded: what happens from here on counts, whatever was skipped before */
static int g_quiet, g_next, g_pass_n, g_early_n, g_ng, g_rush, g_new;
static char g_save[40];                /* the loaded save file's id */
void ach_ngplus(int on){ g_ng=on; }   /* practice.c: a new file is made, with every upgrade or not */
static float g_energy=-1; static int g_hurt;   /* Samus's energy last frame; lost some since she came into this room */
static int is_story(const char* a){ return a[0]=='s' && a[1]=='0'; }   /* s010_cave .. s090_skybase, not Boss Rush's s2xx_ */
static void block_set(int why){ if(g_block!=why){ pm_lock(&g_lk); g_block=why; pm_unlock(&g_lk);
    static const char* const W[]={"on","off: cheats","off: damage taken 50%","off: practice tools","off: a New Game+ save file","off: a Randovania seed"}; LOG("achievements: earning %s\n",W[why]); } }
static const struct { const char* part; const char* name; } FLAWLESS[]={ {"scorpius","corpius"}, {"kraid","kraid"}, {"hydrogiga","drogyga"}, {"cooldown","z57"},
  {"corex_core_x_superquetzoa","escue"}, {"superquetzoa",NULL}, {"supergoliath_corex","golzuna"}, {"supergoliath",NULL},   /* the Core-X each leaves is the end */
  {"chozorobotsoldier","soldier"},
  {"phase2_chozowarriorxelite","elite"}, {"phase2_chozowarriorx","warrior"},   /* two phases, two spawn points: the second is the end */
  {"commanderx",NULL}, {"chozocommander","ravenbeak"} };   /* the X version is only the last moment after the fight */
static int has_ci(const char* h, const char* n){ for(;*h;h++){ const char* a=h; const char* b=n; while(*a && *b && (*a|32)==(*b|32)){ a++; b++; } if(!*b) return 1; } return 0; }
static int g_tr;    /* SWR_TRACE_ACH */
static u64 g_busy;   /* the last moment that wasn't normal play: no area, a load, a cutscene */
static void ach_event(const char* kind, const char* name){
  if(!strcmp(kind,"load") || !strcmp(kind,"newgame") || !strcmp(kind,"area")) g_busy=plat_ns();
  if(!strcmp(kind,"load")){ g_fin=g_new=0; g_quiet=1; g_next=0; g_pass_n=0; memset(g_not,0,sizeof g_not); g_save[0]=0; g_energy=-1; g_hurt=0; return; }
  if(!strcmp(kind,"newgame")){ g_fin=0; g_new=1; memset(g_not,0,sizeof g_not); g_quiet=0; g_next=0; g_save[0]=0; g_energy=-1; g_hurt=0; return; }
  if(!strcmp(kind,"area")){ snprintf(g_area,sizeof g_area,"%s",name); g_energy=-1; g_hurt=0; if(!is_story(name)) g_rush=1; return; }
  if(!strcmp(kind,"room")){ g_energy=-1; g_hurt=0; return; }
  if(!strcmp(kind,"death")){ g_energy=-1; g_hurt=0; return; }   /* the next try, also in the same room */
  if(g_tr && !strcmp(kind,"boss")) LOG("achtrace: boss %s, energy %.1f hurt %d block %d\n",name,g_energy,g_hurt,g_block);
  if(!strcmp(kind,"boss") && g_opt_ach && !g_block){
    if(has_ci(name,"chozocommanderx") && is_story(g_area)) unlock(def_find("boss_ravenbeak"),0,g_save);
    if(!g_hurt && g_energy>0) for(size_t i=0;i<sizeof FLAWLESS/sizeof *FLAWLESS;i++) if(has_ci(name,FLAWLESS[i].part)){
      if(!FLAWLESS[i].name) break;
      pm_lock(&g_lk); int nw=flawless_add(FLAWLESS[i].name); pm_unlock(&g_lk);
      if(nw){ LOG("achievements: %s defeated without losing energy (%d different)\n",FLAWLESS[i].name,g_nflawless); save_soon(); }
      unlock(def_find("flawless"),0,g_save); if(g_nflawless>=3) unlock(def_find("flawless_3"),0,g_save); break; } } }
static float samus_energy(u64 g){ u64 p=gp(gp(g+10680)+16), l= gptr(p)? gp(p+448) : 0; return gptr(l)? val_of(l+84,'f') : -1; }
int game_event_listen(void (*fn)(const char* kind, const char* name));   /* speedrun.c */
int swr_in_scenario(void);                                              /* main.c */
#define DONE "p/SETTINGS|GameCompleted b=1"
#define LIMITED DONE " & g/GAME|TotalPlayTime f>=1"   /* how the conditions with a limit start (clear_8h .. clear_light) */
static u64 prop(char st, const char* sec, const char* name){ u64 b=store(st), s=b? bb_section(b,sec,(u32)strlen(sec)) : 0; return s? sec_value(s,name,(u32)strlen(name),0) : 0; }
static int flag(char st, const char* sec, const char* name){ u64 v=prop(st,sec,name); return v && val_of(v,'b')!=0; }
static int finishes(void){ u64 b=store('u'), v; if(!b || !bb_section(b,"USER_DATA",9)) return -1; v=prop('u',"USER_DATA","GameCompletedAmount"); return v? (int)gu(v) : 0; }   /* by this player, any file */
static int mode_done(int d){ static const char* const M[]={"NormalModeCompleted","HardModeCompleted","ExpertModeCompleted"}; return d<0 || d>2? -1 : flag('u',"USER_DATA",M[d]); }
/* whose "GameCompleted" is it? Once per load or new game, in normal play. A new game's and that of a file that never was in
   Hanubia or Itorash, the last two areas, is the finished file's that was there before. What 0.8.0 and 0.8.1 gave for such
   a file is taken back: only what says how the game was finished, and only what is recorded for this file. */
static void settle(void){
  if(!flag('p',"SETTINGS","GameCompleted")){ g_fin=1; return; }
  u64 g=store('g'), v=prop('p',"SETTINGS","Difficulty"); int end=bb_section(g,"s080_shipyard",13) || bb_section(g,"s090_skybase",12), own=marked("finished",g_save);
  int other= end && finishes()>0 && mode_done(v? (int)gu(v) : 0)==0;   /* this player finished games, none in this file's mode */
  if(own || (end && !g_new && !other && !marked("carried",g_save))){ g_fin=1; return; }
  g_fin=2; if(!strcmp(g_save,"noid")) return;
  int nw, n=0; pm_lock(&g_lk); nw=mark_add("carried",g_save);
  for(int i=0;i<NA;i++) if(g_got[i].when && !strcmp(g_got[i].save,g_save) && strstr(DEF[i].cond,DONE) && strcmp(DEF[i].cond,DONE)){
    if(end && g_got[i].early) continue;   /* could be from a finished file copied here */
    if(!any_mark(DEF[i].id) && ((!strcmp(DEF[i].id,"clear_dread") && mode_done(2)==1) || (!strcmp(DEF[i].id,"clear_hard") && (mode_done(1)==1 || mode_done(2)==1)))) continue;   /* true for an earlier file */
    LOG("achievements: %s taken back: this save file isn't finished\n",DEF[i].id); g_got[i].when=0; g_got[i].early=0; g_got[i].save[0]=0; n++; }
  if(n){ g_twice=1; if(g_opt_ach_popups && g_nt<NT){ g_toast[g_nt].idx=-2; g_toast[g_nt++].n=n; } }
  pm_unlock(&g_lk); if(nw){ LOG("achievements: new game over a finished file: its own finish counts, not the one before\n"); } if(nw || n) save_soon(); }
/* the player's count of finished games went up: the file being played is finished itself. Also while achievements are off */
static void finish_watch(void){
  static int last; static char was[40]; char id[40]; int n=finishes(); save_id(id,sizeof id);
  if(n>last && id[0] && !strcmp(id,was)){ ach_load();   /* the same file as a moment ago: not the count being read from disk at the start */
    pm_lock(&g_lk); int nw=mark_add("finished",id); pm_unlock(&g_lk); if(nw) save_soon(); if(!strcmp(id,g_save)) g_fin=1; }
  strcpy(was,n<0? "" : id); last=n; }
static void one(int i, int early){
  char st=DEF[i].cond[0]; const char* save= st=='u'? "player" : g_save;
  float cur, goal; int ok=holds(DEF[i].cond,&cur,&goal);
  if(st!='u' && (cur!=g_cur[i] || goal!=g_goal[i])){ pm_lock(&g_lk); g_cur[i]=cur; g_goal[i]=goal; pm_unlock(&g_lk); }
  if(!ok && g_fin==2 && !strcmp(DEF[i].cond,DONE) && !any_mark(DEF[i].id) && !any_mark("*")) ok=early=1;   /* the game was finished, in the file before this one */
  if(!ok){ if(g_quiet) return;
    /* finished, but too slow or with too much: written down, since the save loaded later has the time and items from before the end */
    float c, z; if(!strncmp(DEF[i].cond,LIMITED,sizeof LIMITED-1) && holds(LIMITED,&c,&z)){ pm_lock(&g_lk); int nw=mark_add(DEF[i].id,save); pm_unlock(&g_lk); if(nw) save_soon(); return; }
    g_not[i]=1; return; }
  if(g_got[i].when || (marked(DEF[i].id,save) && (g_block || !g_not[i]))) return;
  if(g_block>=AB_NGPLUS) return;
  if(g_block && !early){ pm_lock(&g_lk); int nw=mark_add(DEF[i].id,save); pm_unlock(&g_lk);
    if(nw){ LOG("achievements: %s not earned (%s)\n",DEF[i].id,g_block==AB_PRACTICE? "practice tools" : "cheats"); save_soon(); } return; }
  if(early && g_quiet) g_early_n++;
  unlock(i,early,save); }
/* a cutscene plays (the player main.c cutscene_skippable_now reads: 2 playing, 6 skipping). The game changes what Samus has
   for some: in the opening she wears the Varia Suit */
/* the way Samus faces, for the start of a gyro aim (gyro.c): 1 right, -1 left, 0 neither (towards the camera) or unknown. Her
   movement component's view direction, x (dread-decomp: CCharClassRotateToViewDirEvent) */
int swr_samus_facing(void){ u64 g=game_obj(), p= g? gp(gp(g+10680)+16) : 0, m= gptr(p)? gp(p+0x1F0) : 0;
  float x= gptr(m)? val_of(m+0x58,'f') : 0; return x>0.3f? 1 : x<-0.3f? -1 : 0; }
static int in_cutscene(void){ u64 p=gp(gp(MAINB+0x1CBA0F0)), pl= gptr(p)? gp(p+88) : 0; if(!gptr(pl)) return 0; u32 s=gu(pl+1200); return s==2 || s==6; }
static void ach_trace(void);
void ach_frame(void){   /* main.c vi_show_buffer */
  KThread* t=kthread_cur(); if(!t || !t->is_main) return;   /* the loading thread presents too */
  { extern int cheats_assist(void); int a=cheats_assist(); if(a && swr_in_scenario()) g_assisted|=a; }
  if((g_frames&31)==0) finish_watch();
  static int st, was;
  if(!g_opt_ach){ was=0; g_hurt=1; g_energy=-1;   /* a fight that was only partly watched isn't one without damage */
    if(g_ng && swr_in_scenario()){ char id[40]; if(save_id(id,sizeof id)){ g_ng=0; ach_load(); pm_lock(&g_lk); int nw=mark_add("*",id); pm_unlock(&g_lk); if(nw) save_soon(); } }
    return; }
  if(!was){ was=1;   /* the start, or switched on during play: speedrun.c doesn't repeat where the player is */
    if(!st){ st=1; g_tr=getenv("SWR_TRACE_ACH")!=NULL; ach_load(); if(!game_event_listen(ach_event)) LOG("achievements: no room for another game-event listener\n"); }
    ach_event("load",""); const struct chk_game_state* s=chk_game_state(); if(s && s->area && s->area[0]) ach_event("area",s->area);
    g_hurt=swr_in_scenario(); }
  if(g_tr) ach_trace();
  /* what stops earning, for the rest of this start of the game */
  { extern const char* rando_running(void);
    int ng= g_save[0] && marked("*",g_save);
    block_set(rando_running()[0]? AB_RANDO : ng? AB_NGPLUS : (g_assisted&1)? AB_CHEATS : g_practiced? AB_PRACTICE : g_assisted? AB_DAMAGE : AB_NONE); }
  u64 g=game_obj(); if(!g) return;
  if(g_rush || (g_frames&31)==0){   /* Boss Rush results: the player's data, no save file loaded */
    if(!g_rush){ for(int i=0;i<NA;i++) if(DEF[i].cond[0]=='u') one(i,1); }   /* from an earlier start of the game */
    else for(int i=g_frames%NA, k=0;k<4;k++) if(DEF[(i+k)%NA].cond[0]=='u') one((i+k)%NA,0); }
  int in=swr_in_scenario();
  if(in){ float e=samus_energy(g); if(e>=0){ if(g_energy>=0 && e<g_energy-0.01f){ if(g_tr) LOG("achtrace: energy %.1f -> %.1f at frame %d, cutscene %d, %.2f s after one\n",g_energy,e,g_frames,in_cutscene(),(plat_ns()-g_busy)/1e9); g_hurt=1; } g_energy=e; } }
  u64 now=plat_ns(); if(!in || in_cutscene()) g_busy=now;
  if(!is_story(g_area)) return;
  if(!in){   /* the end of the game: the file is marked finished on the way out to the title */
    if(!g_save[0] || g_quiet || (g_frames&15)) return;
    char id[40]; if(!save_id(id,sizeof id) || strcmp(id,g_save)) return; }
  else if(!g_save[0]){ if(!save_id(g_save,sizeof g_save)){ static int said; if(!said && g_quiet==0 && g_frames>3000){ said=1; LOG("achievements: this save file has no id\n"); } snprintf(g_save,sizeof g_save,"noid"); }
    if(g_ng){ g_ng=0; pm_lock(&g_lk); int nw=mark_add("*",g_save); pm_unlock(&g_lk); if(nw) save_soon(); } return; }
  if(in && now-g_busy<3000000000ull) return;   /* normal play for 3 seconds: after a load, a cutscene */
  if(!g_fin){ settle(); return; }
  /* one achievement per frame */
  for(int k=0;k<NA;k++){ int i=g_next; g_next=(g_next+1)%NA; char c=DEF[i].cond[0];
    if(g_next==0) g_pass_n++;
    if((c=='g' || c=='p') && !g_got[i].when && (in || !strstr(DEF[i].cond,"PLAYER_INVENTORY"))){ one(i,g_quiet); break; }
    if(g_next==0) break; }
  if(g_quiet && g_pass_n>=2){ g_quiet=0;   /* two passes: the first may have started before the save was all in */
    if(g_early_n){ LOG("achievements: %d earned earlier in this save file\n",g_early_n); int n=g_early_n; g_early_n=0; if(g_opt_ach_popups){ pm_lock(&g_lk); if(g_nt<NT){ g_toast[g_nt].idx=-1; g_toast[g_nt++].n=n; } pm_unlock(&g_lk); } } } }

/* ---------------------------------------------------------------- for the UI (fe.cpp, ov.cpp), any thread */
#include "achievements.h"
int ach_count(void){ return NA; }
int ach_get(int i, AchView* v){
  if(i<0 || i>=NA) return 0; lk_init(); pm_lock(&g_lk);
  v->id=DEF[i].id; v->cat=DEF[i].cat; v->points=DEF[i].points; v->hidden=DEF[i].hidden; v->title=DEF[i].title; v->desc=DEF[i].desc; v->arg=DEF[i].arg;
  v->when=g_got[i].when; v->early=g_got[i].early; v->cur=g_cur[i]; v->goal=g_goal[i]; pm_unlock(&g_lk); return 1; }
int ach_block(void){ return g_opt_ach? g_block : 0; }
int ach_toast_take(int* idx, int* n){ if(!g_nt) return 0; pm_lock(&g_lk); int r=g_nt>0; if(r){ *idx=g_toast[0].idx; *n=g_toast[0].n; g_nt--; memmove(g_toast,g_toast+1,(size_t)g_nt*sizeof *g_toast); } pm_unlock(&g_lk); return r; }
int ach_toast_waiting(void){ return g_nt; }

/* tests: SWR_TRACE_ACH=1 logs what the conditions read each 10 s; SWR_TEST_ACH_TOAST=frame shows a pop-up without earning anything */
static void ach_trace(void){
  static u64 last; u64 now=plat_ns();
  { static int f=-2; if(f==-2){ const char* s=getenv("SWR_TEST_ACH_TOAST"); f=s? atoi(s) : -1; }
    if(f>=0 && g_frames>=f){ f=-1; pm_lock(&g_lk); g_toast[0].idx=8; g_toast[0].n=1; g_toast[1].idx=-1; g_toast[1].n=12; g_nt=2; pm_unlock(&g_lk); LOG("achievements: test pop-up at frame %d\n",g_frames); } }
  if(now-last<10000000000ull) return; last=now;
  char id[40]; save_id(id,sizeof id); float c,g; u64 o=game_obj();
  LOG("achtrace: frame %d area %s in %d save %s (%s) quiet %d block %d energy %.1f hurt %d cutscene %d\n",g_frames,g_area,swr_in_scenario(),g_save,id,g_quiet,g_block,o? samus_energy(o) : -1.0f,g_hurt,in_cutscene());
  for(const char* s="gpu";*s;s++){ u64 b=store(*s); char l[900]; int n=0; l[0]=0;
    if(b){ u64 ids=gp(b+0x10); u32 k=gu(b+0x18); for(u32 i=0;gptr(ids) && i<k && i<40 && n<800;i++){ u64 e=gp(ids+8*i), x=gptr(e)? gp(e+0x10) : 0; if(x) n+=snprintf(l+n,sizeof l-(size_t)n," %.40s",(const char*)GP(x)); } }
    LOG("achtrace: %c %llx:%s\n",*s,(unsigned long long)b,l); }
  { char l[2000]; int n=0; l[0]=0; for(int i=0;i<NA && n<1900;i++) if(DEF[i].cond[0]){ int h=holds(DEF[i].cond,&c,&g); if(h || g>0) n+=snprintf(l+n,sizeof l-(size_t)n," %s%s",DEF[i].id,h? "" : "?"); if(g>0) n+=snprintf(l+n,sizeof l-(size_t)n,"(%g/%g)",c,g); } LOG("achtrace: true now:%s\n",l); } }
