/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Where each kind of file lives (included by main.c). Every folder the runtime and the Play screen use comes from here.
     game      <name>_code.so / .dll and <name>_data/ (exefs, romfs, mods, fonts, amiibo, setup.ok); setup writes there
     saves     what the game's save service writes, in its own layout (user/, device/, system/, randovania/<seed>/...),
               and the SD card (sdmc/); a saves folder set also gets achievements.txt and .bak (else in <name>_data)
     settings  <name>.ini, cheats/ (cheat files and enabled.txt), launcher_played.txt
     cache     shader_cache/ (OpenGL), vulkan_native/ (Native Vulkan), <name>.hints
     logs      <name>.log and .previous.log, threads.txt, performance.txt, profile.txt, setup.log, captures/, reports/
     runtime   <name>.lock
   A kind moves only when it is set. For each kind the first of these wins: the flag --<kind>-dir=DIR, the variable
   SWR_<KIND>_DIR, the flag --user-dir=DIR (DIR/<kind>), the variable SWR_USER_DIR; the game files have no place under
   --user-dir. With nothing set, every file stays where it always was: next to the program, in <name>_data (saves:
   <name>_data/save, cheats: <name>_data/cheats), or in the working folder (shader_cache/, captures/, performance.txt).
   --paths prints the folders and why, and exits; the log starts with the same lines. A folder that is set is made
   absolute, created at start (not the game folder) and passed on to the programs the game starts (a restart, setup) in
   SWR_<KIND>_DIR */
#include <stdarg.h>
static const char* const SP_NAME[SP_N]={"game","saves","settings","cache","logs","runtime"};
static const char* const SP_ENV[SP_N]={"SWR_GAME_DIR","SWR_SAVES_DIR","SWR_SETTINGS_DIR","SWR_CACHE_DIR","SWR_LOGS_DIR","SWR_RUNTIME_DIR"};
static char g_sp[SP_N][1024];      /* the folder set for this kind, absolute, ending in a separator; "" = not set */
static char g_sp_from[SP_N][32];   /* where it was set: "--saves-dir", "SWR_USER_DIR"... */
static char g_sp_saves[1100];      /* the saves' own default: <name>_data/save/ */

int path_set(int k){ return k>=0 && k<SP_N && g_sp[k][0]; }
/* the kind's folder, ending in a separator: the one set, else where its main files always were */
const char* path_dir(int k){
  if(path_set(k)) return g_sp[k];
  if(k==SP_SAVES){ snprintf(g_sp_saves,sizeof g_sp_saves,"%ssave/",g_datadir); return g_sp_saves; }
  return g_exedir; }
/* for files that were always relative to the working folder: "" (the working folder) unless the kind is set */
const char* path_cwd(int k){ return path_set(k)? g_sp[k] : ""; }
/* the kind's folder if set, else `legacy` (the folder this file always used), then the name. Returns out */
char* path_in(char* out, size_t n, int k, const char* legacy, const char* fmt, ...){
  int m=snprintf(out,n,"%s",path_set(k)? g_sp[k] : legacy? legacy : ""); if(m<0 || (size_t)m>=n) return out;
  va_list ap; va_start(ap,fmt); vsnprintf(out+m,n-(size_t)m,fmt,ap); va_end(ap); return out; }
int path_mkdir(int k, const char* rel){ char p[1300]; snprintf(p,sizeof p,"%s%s",path_cwd(k),rel); return plat_mkdir(p); }
/* the Play screen keeps these when it clears the SWR_* switches before the game starts (fe.cpp apply_env) */
int path_env_kept(const char* name){
  for(int k=0;k<SP_N;k++){ size_t l=strlen(SP_ENV[k]); if(!strncmp(name,SP_ENV[k],l) && (!name[l] || name[l]=='=')) return 1; }
  if(!strncmp(name,"SWR_SAVE_BACKUPS=",17) || !strcmp(name,"SWR_SAVE_BACKUPS")) return 1;   /* save_guard.inc: tests keep out of the player's backups */
  return !strncmp(name,"SWR_USER_DIR",12) && (!name[12] || name[12]=='='); }

static int path_sep(char c){
#ifdef _WIN32
  return c=='/' || c=='\\';
#else
  return c=='/';
#endif
}
/* absolute, with one separator at the end; 0 = too long */
static int path_abs(const char* in, char* out, size_t n){
  char t[1024]; size_t li=strlen(in); if(li>=sizeof t) return 0;
#ifdef _WIN32
  DWORD r=GetFullPathNameA(in,sizeof t,t,NULL); if(!r || r>=sizeof t) return 0;
#else
  if(in[0]=='/') memcpy(t,in,li+1);
  else { char cwd[1024]; if(!getcwd(cwd,sizeof cwd)) return 0; size_t lc=strlen(cwd); if(lc+1+li>=sizeof t) return 0;
    memcpy(t,cwd,lc); t[lc]='/'; memcpy(t+lc+1,in,li+1); }
#endif
  size_t l=strlen(t); while(l>1 && path_sep(t[l-1])) t[--l]=0;
  if(l+2>n || l>200) return 0;   /* room for the names the callers add (a screenshot's path is at most 255 bytes) */
  memcpy(out,t,l);
#ifdef _WIN32
  out[l]='\\';
#else
  out[l]='/';
#endif
  out[l+1]=0; return 1; }
static int path_mkdirs(const char* d){
  char t[1024]; snprintf(t,sizeof t,"%s",d);
  for(char* q=t+1;*q;q++) if(path_sep(*q)){ char c=*q; *q=0; if(!plat_is_dir(t)) plat_mkdir(t); *q=c; }
  return plat_is_dir(t); }
static int path_writable(const char* d){
#ifdef _WIN32
  (void)d; return 1;
#else
  return access(d,W_OK|X_OK)==0;
#endif
}
static void path_setenv(const char* k, const char* v){
#ifdef _WIN32
  SetEnvironmentVariableA(k,v); { char b[1100]; snprintf(b,sizeof b,"%s=%s",k,v); _putenv(b); }
#else
  setenv(k,v,1);
#endif
}
/* the folder as the program sees it: absolute where it exists */
static const char* path_shown(const char* d, char* b, size_t n){
  const char* in= *d? d : ".";
#ifdef _WIN32
  DWORD r=GetFullPathNameA(in,(DWORD)n,b,NULL); if(r && r<n) return b;
#else
  char t[4096]; if(realpath(in,t)){ size_t l=strlen(t); if(l+2<=n){ memcpy(b,t,l); if(l>1) b[l++]='/'; b[l]=0; return b; } }
  else if(in[0]!='/' && n>2 && getcwd(t,sizeof t)){   /* not there yet: from the working folder */
    const char* r= (in[0]=='.' && in[1]=='/')? in+2 : in; size_t lc=strlen(t), lr=strlen(r);
    if(lc+1+lr<n){ memcpy(b,t,lc); b[lc]='/'; memcpy(b+lc+1,r,lr+1); return b; } }
#endif
  return d; }
static void paths_lines(void (*out)(const char*)){
  static const char* const DEF[SP_N]={"default: the program's folder","default: <name>_data/save",
    "default: the program's folder (cheats/ in <name>_data)","default: the program's folder (shader_cache/ in the working folder)",
    "default: the program's folder (captures/ and performance.txt in the working folder)","default: the program's folder"};
  for(int k=0;k<SP_N;k++){ char b[1300], s[4300];
    snprintf(s,sizeof s,"paths: %-8s %s  (%s%s)\n",SP_NAME[k],path_shown(path_dir(k),b,sizeof b),path_set(k)? "set by " : "",path_set(k)? g_sp_from[k] : DEF[k]);
    out(s); } }
static void paths_print_line(const char* s){ fputs(s,stdout); }
static void paths_log_line(const char* s){ LOG("%s",s); }
void paths_log(void){ paths_lines(paths_log_line); }

/* --<kind>-dir=, --user-dir= and --paths: not settings (cli_parse and backend_ini skip them) */
int path_flag(const char* arg){
  if(!strcmp(arg,"--paths")) return 1;
  if(!strncmp(arg,"--user-dir=",11)) return 1;
  for(int k=0;k<SP_N;k++){ size_t l=strlen(SP_NAME[k]); if(!strncmp(arg,"--",2) && !strncmp(arg+2,SP_NAME[k],l) && !strncmp(arg+2+l,"-dir=",5)) return 1; }
  return 0; }

/* after split_path, before anything is read or written. 0 = go on, -1 = done (--paths), else the exit code */
int paths_init(int argc, char** argv){
  const char* flag[SP_N]={0}; const char* user=NULL; int print=0;
  for(int i=1;i<argc;i++){ const char* a=argv[i];
    if(!strcmp(a,"--paths")) print=1;
    else if(!strncmp(a,"--user-dir=",11)){ user=a+11; if(!*user){ fprintf(stderr,"%s: --user-dir needs a folder\n",g_exename); return 2; } }
    else for(int k=0;k<SP_N;k++){ size_t l=strlen(SP_NAME[k]); if(!strncmp(a,"--",2) && !strncmp(a+2,SP_NAME[k],l) && !strncmp(a+2+l,"-dir=",5)) flag[k]=a+2+l+5; } }
  const char* uenv=getenv("SWR_USER_DIR");
  for(int k=0;k<SP_N;k++){ const char* v=NULL; char from[32]="", tmp[1100];
    const char* e=getenv(SP_ENV[k]);
    if(flag[k]){ if(!*flag[k]){ fprintf(stderr,"%s: --%s-dir needs a folder\n",g_exename,SP_NAME[k]); return 2; } v=flag[k]; snprintf(from,sizeof from,"--%s-dir",SP_NAME[k]); }
    else if(e && *e){ v=e; snprintf(from,sizeof from,"%s",SP_ENV[k]); }
    else if(k!=SP_GAME && user){ snprintf(tmp,sizeof tmp,"%s/%s",user,SP_NAME[k]); v=tmp; snprintf(from,sizeof from,"--user-dir"); }
    else if(k!=SP_GAME && uenv && *uenv){ snprintf(tmp,sizeof tmp,"%s/%s",uenv,SP_NAME[k]); v=tmp; snprintf(from,sizeof from,"SWR_USER_DIR"); }
    if(!v) continue;
    if(!path_abs(v,g_sp[k],sizeof g_sp[k])){ fprintf(stderr,"%s: %s: the folder name is too long (200 bytes at most): %s\n",g_exename,from,v); return 2; }
    snprintf(g_sp_from[k],sizeof g_sp_from[k],"%s",from); }
  path_in(g_datadir,sizeof g_datadir,SP_GAME,g_exedir,"%s_data/",g_exename);
  if(print){ paths_lines(paths_print_line); fflush(stdout); return -1; }
  for(int k=0;k<SP_N;k++){ if(!path_set(k)) continue;
    if(k!=SP_GAME && (!path_mkdirs(g_sp[k]) || !path_writable(g_sp[k]))){
      fprintf(stderr,"%s: cannot write to the %s folder %s (%s)\n",g_exename,SP_NAME[k],g_sp[k],g_sp_from[k]); return 2; }
    path_setenv(SP_ENV[k],g_sp[k]); }   /* a restart or setup started from here finds the same folders */
  return 0; }
