/* Crash-safe saves and automatic save backups; part of svc_fs.c.
   The game writes its save files over the old ones and then asks for a commit. On a console nothing of an uncommitted save
   survives; on a PC folder, a crash halfway left files of two saves, or half a file.

   Undo log: before a save file is changed for the first time since the last commit, its old content goes into
   <mount>.undo/<number>.log (next to the mount, the game lists the mount itself). The commit adds the size and hash of each
   changed file, a helper thread then flushes the files to disk and deletes the log. The next start finds
     no log                       nothing was going on
     a log without a commit       the save was interrupted: the old contents are put back
     a log with a commit          the files are checked against it; if they differ (power cut) the old contents are put back
   Before anything is put back, the files that are there go to <mount>.interrupted-<time>, so nothing is ever lost.
   The game's thread waits for no disk: a process that ends keeps what it wrote, only the helper's flush is for power cuts.
   No commit for 3 s after the last change: the files are complete, and count as committed. */
#include <time.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <fcntl.h>
#endif

#define FS_FULL  RC(2,30)   /* not enough space */
#define FS_HOST  RC(2,7)    /* target locked: any other host error. The SDK gives results below 1000 back to the game */
static int fs_full(int e){
#if defined(EDQUOT)
  if(e==EDQUOT) return 1;
#endif
  return e==ENOSPC; }
static PMutex g_fsm;
/* the result for a host error, logged once per file */
static int fs_fail(const char* what, const char* path, int e){
  static u32 said[64]; static int nsaid;
  u32 h=2166136261u; for(const char* p=path;*p;p++) h=(h^(u8)*p)*16777619u;
  pm_lock(&g_fsm); int seen=0; for(int i=0;i<nsaid;i++) seen|= said[i]==h; if(!seen && nsaid<64) said[nsaid++]=h; else seen=1; pm_unlock(&g_fsm);
  if(!seen) LOG("fs: %s can't be %s (%s): the game gets the error\n",path,what,strerror(e));
  return fs_full(e)? FS_FULL : FS_HOST; }

/* sets the length of an open file, new bytes are zeros. 0 or errno */
static int fs_resize(FILE* f, u64 n){
  if(fflush(f)) return errno? errno : EIO;
#if defined(_WIN32)
  { int e=_chsize_s(_fileno(f),(i64)n); if(e) return e; }
#else
  if(ftruncate(fileno(f),(off_t)n)) return errno;
#endif
  fseek(f,0,SEEK_SET); return 0; }

static u64 sg_hash(const u8* d, u64 n){ u64 h=14695981039346656037ull; for(u64 i=0;i<n;i++) h=(h^d[i])*1099511628211ull; return h; }
/* a whole file into memory (at least 1 byte is allocated). 0 or errno */
static int sg_read(const char* p, u8** d, u64* n){
  *d=NULL; *n=0; errno=0; FILE* f=fopen(p,"rb"); if(!f) return errno? errno : EIO;
  fseek(f,0,SEEK_END); long l=ftell(f); fseek(f,0,SEEK_SET);
  if(l<0 || l>(256l<<20)){ fclose(f); return EFBIG; }
  *d=malloc((size_t)l+1); if(!*d){ fclose(f); return ENOMEM; }
  size_t k=fread(*d,1,(size_t)l,f); fclose(f); if(k!=(size_t)l){ free(*d); *d=NULL; return EIO; }
  *n=(u64)l; return 0; }
static int sg_write(const char* p, const u8* d, u64 n){   /* 0 or errno */
  errno=0; FILE* f=fopen(p,"wb"); if(!f) return errno? errno : EIO;
  int e=0; if(fwrite(d,1,n,f)!=n || fflush(f)) e=errno? errno : EIO; if(fclose(f) && !e) e=errno? errno : EIO; return e; }
static int sg_sync(const char* p){   /* the file's data on the disk itself. 0 = done, or there is no such file */
#if defined(_WIN32)
  HANDLE h=CreateFileA(p,GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL);
  if(h==INVALID_HANDLE_VALUE){ DWORD e=GetLastError(); return e==ERROR_FILE_NOT_FOUND || e==ERROR_PATH_NOT_FOUND? 0 : -1; }
  BOOL ok=FlushFileBuffers(h); CloseHandle(h); return ok? 0 : -1;
#else
  int h=open(p,O_RDONLY); if(h<0) return errno==ENOENT? 0 : -1;
  int r=fsync(h); close(h); return r;
#endif
}
static int sg_gone(const char* p){ errno=0; return !remove(p) || errno==ENOENT; }

/* one record of a log: the header, the file's name below the mount, then for SG_OLD its content */
enum { SG_OLD=1, SG_NEW, SG_HAS, SG_NONE, SG_END };   /* before the save: content, no such file; after it: size and hash, no such file; complete (size = how many) */
#define SG_MAGIC 0x31475353u
typedef struct { u32 magic, kind; u64 size, hash; u32 rl, pad; } SgRec;
typedef struct { char* rel; int failed; } SgEnt;
typedef struct SaveGuard {
  char root[1024], dir[1040]; u32 lo, n, keep;   /* logs lo..n; n is the open one while open is set. keep: up to here they could not be undone at the start, and stay until a newer save is committed */
  FILE* log; u64 len, synced;
  int open, bare, hold, idle;   /* a save is going on; without a log; a file of it could not be written, so only the game's own commit ends it; half seconds since its last change */
  SgEnt* ent; int nent, cap;
} SaveGuard;
static SaveGuard* g_sg[8]; static int g_nsg; static PMutex g_sgm; static PCond g_sgc; static int g_bk;   /* g_bk: 1 = the backup is being made, saves wait */

static void sg_log(SaveGuard* g, u32 n, char* p, size_t m){ snprintf(p,m,"%s/%08u.log",g->dir,n); }
static void sg_file(SaveGuard* g, const char* rel, char* p, size_t m){ snprintf(p,m,"%s/%s",g->root,rel); }

static int sg_put(SaveGuard* g, u32 kind, const char* rel, const u8* d, u64 n, u64 hash){   /* 0 or errno: then the log is as before */
  SgRec r={SG_MAGIC,kind,n,hash,(u32)strlen(rel),0}; u64 k= kind==SG_OLD? n : 0; errno=0;
  if(fwrite(&r,1,sizeof r,g->log)==sizeof r && fwrite(rel,1,r.rl,g->log)==r.rl && fwrite(d,1,k,g->log)==k && !fflush(g->log)){ g->len+=sizeof r+r.rl+k; return 0; }
  int e=errno? errno : EIO; clearerr(g->log); fs_resize(g->log,g->len); fseek(g->log,(long)g->len,SEEK_SET); return e; }
static void sg_close(SaveGuard* g){   /* the open save is over */
  if(g->log){ fclose(g->log); g->log=NULL; } for(int i=0;i<g->nent;i++) free(g->ent[i].rel); g->nent=0; g->open=g->bare=g->hold=0; }
/* deletes all logs, oldest first: a log must never outlive a later one, its files would look damaged at the next start */
static int sg_drop(SaveGuard* g){ char p[1100]; for(;g->lo<=g->n;g->lo++){ sg_log(g,g->lo,p,sizeof p); if(!sg_gone(p)) return -1; } return 0; }

/* before a change to host (a file below the mount): 0, or the result for the game, which must then leave the file alone */
static int sg_touch(SaveGuard* g, const char* host){
  if(!g || strlen(host)<=strlen(g->root)+1) return 0;
  const char* rel=host+strlen(g->root)+1; char p[1100]; int rc=0,e=0; u8* d=NULL; u64 n=0;
  pm_lock(&g_sgm); while(g_bk) pc_wait(&g_sgc,&g_sgm,100000000);
  g->idle=0; if(g->bare){ if(sg_drop(g)) rc=fs_fail("saved safely",host,EACCES); goto out; }
  for(int i=0;i<g->nent;i++) if(!strcmp(g->ent[i].rel,rel)) goto out;
  e=sg_read(host,&d,&n); int isnew= e==ENOENT; if(isnew) e=0;
  if(!e && !g->open){ g->n++; sg_log(g,g->n,p,sizeof p); g->len=g->synced=0; g->open=1; errno=0; g->log=fopen(p,"wb+"); if(!g->log) e=errno? errno : EIO; }
  if(!e && g->nent==g->cap){ int c=g->cap? g->cap*2 : 16; SgEnt* t=realloc(g->ent,c*sizeof *t); if(t){ g->ent=t; g->cap=c; } else e=ENOMEM; }
  char* name=e? NULL : malloc(strlen(rel)+1); if(!e && !name) e=ENOMEM;
  if(!e) e=sg_put(g,isnew? SG_NEW : SG_OLD,rel,d,n,sg_hash(d,n));
  if(!e){ strcpy(name,rel); g->ent[g->nent].failed=0; g->ent[g->nent++].rel=name; pc_signal(&g_sgc); }
  else { free(name);
    if(fs_full(e)){ rc=fs_fail("saved safely",host,e); if(g->open && !g->nent){ sg_close(g); sg_log(g,g->n,p,sizeof p); sg_gone(p); } else g->hold=1; }   /* the old save stays whole */
    else { if(g->log){ fclose(g->log); g->log=NULL; } g->open=g->bare=1;   /* no log possible (rights, ...): the save itself still goes on */
      if(sg_drop(g)) rc=fs_fail("saved safely",host,e);
      else { static int said; if(!said){ said=1; LOG("saves: no copy of the old save can be kept in %s (%s): an interrupted save can't be undone\n",g->dir,strerror(e)); } } } }
out: pm_unlock(&g_sgm); free(d); return rc; }
/* the same for all files below a folder; to: also their names below that one (a rename) */
static int sg_touch_tree(SaveGuard* g, const char* host, const char* to){
  if(!g) return 0; int rc=0;
  if(!plat_is_dir(host)){ rc=sg_touch(g,host); return rc || !to? rc : sg_touch(g,to); }
  PDir d; if(plat_dir_open(&d,host)) return 0;
  while(!rc && plat_dir_next(&d)){ char a[1700], b[1700]; snprintf(a,sizeof a,"%s/%s",host,d.name); if(to) snprintf(b,sizeof b,"%s/%s",to,d.name);
    rc=sg_touch_tree(g,a,to? b : NULL); }
  plat_dir_close(&d); return rc; }
/* how a change went: a save with a file that could not be written whole is not committed */
static void sg_result(SaveGuard* g, const char* host, int failed){
  if(!g || strlen(host)<=strlen(g->root)+1) return;
  pm_lock(&g_sgm); g->idle=0; for(int i=0;i<g->nent;i++) if(!strcmp(g->ent[i].rel,host+strlen(g->root)+1)) g->ent[i].failed=failed; pm_unlock(&g_sgm); }
/* the game gives this save up (a file could not be made or opened): files of two saves must not count as complete */
static void sg_hold(SaveGuard* g){ if(!g) return; pm_lock(&g_sgm); if(g->open) g->hold=1; pm_unlock(&g_sgm); }

static int sg_commit_locked(SaveGuard* g){
  if(!g->open) return 0;
  if(g->bare){ if(sg_drop(g)) return FS_HOST; sg_close(g); return 0; }
  for(int i=0;i<g->nent;i++) if(g->ent[i].failed) return FS_HOST;
  char p[1700]; int e=0; u64 at=g->len;
  for(int i=0;i<g->nent && !e;i++){ u8* d; u64 n; sg_file(g,g->ent[i].rel,p,sizeof p); e=sg_read(p,&d,&n);
    if(e==ENOENT) e=sg_put(g,SG_NONE,g->ent[i].rel,NULL,0,0); else if(!e){ e=sg_put(g,SG_HAS,g->ent[i].rel,NULL,n,sg_hash(d,n)); free(d); } }
  if(!e) e=sg_put(g,SG_END,"",NULL,(u64)g->nent,0);
  if(!e){ sg_close(g); pc_signal(&g_sgc); return 0; }
  /* the log can't take it (disk full): to the disk now, then the log can go */
  int bad=0; for(int i=0;i<g->nent;i++){ sg_file(g,g->ent[i].rel,p,sizeof p); bad|=sg_sync(p); }
  if(!bad){ sg_close(g); if(!sg_drop(g)) return 0; g->open=g->bare=1; return fs_fail("committed",g->root,e); }
  g->len=at; clearerr(g->log); fs_resize(g->log,at); fseek(g->log,(long)at,SEEK_SET); return fs_fail("committed",g->root,e); }
static int sg_commit(SaveGuard* g){ if(!g) return 0; pm_lock(&g_sgm); int r=sg_commit_locked(g); pm_unlock(&g_sgm); return r; }

/* ---- reading a log */
typedef struct { u32 kind; u64 size, hash; const u8* data; char rel[1024]; } SgItem;
typedef struct { u8* raw; SgItem* it; int n, committed, bad; } SgLog;   /* committed: SG_END is there; bad: an old content is damaged */
static int sg_load(const char* p, SgLog* l){
  memset(l,0,sizeof *l); u64 n,at=0; if(sg_read(p,&l->raw,&n)) return -1;
  while(at+sizeof(SgRec)<=n && !l->committed){ SgRec r; memcpy(&r,l->raw+at,sizeof r); at+=sizeof r; u64 k= r.kind==SG_OLD? r.size : 0;
    if(r.magic!=SG_MAGIC || r.kind<SG_OLD || r.kind>SG_END || r.rl>=1024 || r.rl>n-at || k>n-at-r.rl) break;   /* cut off while it was written: its file was not touched yet */
    if(r.kind==SG_END){ int c=0; for(int i=0;i<l->n;i++) c+= l->it[i].kind==SG_HAS || l->it[i].kind==SG_NONE; l->committed= (u64)c==r.size; break; }
    SgItem* t=realloc(l->it,(l->n+1)*sizeof *t); if(!t){ l->bad=1; break; } l->it=t; t+=l->n++;
    t->kind=r.kind; t->size=r.size; t->hash=r.hash; memcpy(t->rel,l->raw+at,r.rl); t->rel[r.rl]=0; at+=r.rl; t->data=l->raw+at; at+=k;
    if(path_escapes(t->rel)){ l->bad=1; break; }
    if(r.kind==SG_OLD && sg_hash(t->data,k)!=r.hash) l->bad=1; }
  return 0; }
static void sg_unload(SgLog* l){ free(l->raw); free(l->it); }
static int sg_is(SaveGuard* g, const SgItem* t){   /* the file is as this record says */
  char p[1700]; u8* d; u64 n; sg_file(g,t->rel,p,sizeof p); int e=sg_read(p,&d,&n); if(e) return e==ENOENT && (t->kind==SG_NEW || t->kind==SG_NONE);
  int r= (t->kind==SG_OLD || t->kind==SG_HAS) && n==t->size && sg_hash(d,n)==t->hash; free(d); return r; }
static void sg_parent(const char* p){ char t[1700]; snprintf(t,sizeof t,"%s",p); char* s=strrchr(t,'/'); if(s){ *s=0; mkdirs(t); } }

/* puts the files of log n back as they were. 0 = done, -1 = not now (the log stays, tried again at the next start) */
static int sg_undo(SaveGuard* g, SgLog* l){
  int differ=0; for(int i=0;i<l->n;i++) if(l->it[i].kind<=SG_NEW) differ|= !sg_is(g,&l->it[i]);
  if(!differ) return 0;
  if(l->bad){ WARN("saves: the last save was interrupted and its copy of the old files is damaged: the files stay as they are\n"); return 0; }
  char stamp[32], aside[1100], p[1700], q[1700]; time_t t=time(NULL); struct tm* tm=localtime(&t); if(!tm || !strftime(stamp,sizeof stamp,"%Y%m%d-%H%M%S",tm)) strcpy(stamp,"0");
  snprintf(aside,sizeof aside,"%s.interrupted-%s",g->root,stamp); for(int k=2;plat_is_dir(aside) && k<100;k++) snprintf(aside,sizeof aside,"%s.interrupted-%s-%d",g->root,stamp,k);
  for(int i=0;i<l->n;i++){ if(l->it[i].kind>SG_NEW) continue; u8 *d,*b=NULL; u64 n,m=0; sg_file(g,l->it[i].rel,p,sizeof p); int e=sg_read(p,&d,&n); if(e==ENOENT) continue;
    if(!e){ snprintf(q,sizeof q,"%s/%s",aside,l->it[i].rel); sg_parent(q); e=sg_write(q,d,n); if(!e && (sg_sync(q) || sg_read(q,&b,&m) || m!=n || memcmp(b,d,n))) e=EIO; free(b); free(d); }
    if(e){ WARN("saves: the last save was interrupted, but %s can't be kept aside (%s): nothing was changed\n",p,strerror(e)); return -1; } }
  for(int i=l->n;i-->0;){ if(l->it[i].kind>SG_NEW) continue; sg_file(g,l->it[i].rel,p,sizeof p); int e=0;
    if(l->it[i].kind==SG_NEW) e=sg_gone(p)? 0 : EACCES; else { sg_parent(p); e=sg_write(p,l->it[i].data,l->it[i].size); if(!e && sg_sync(p)) e=EIO; }
    if(e){ WARN("saves: %s can't be put back (%s): tried again at the next start. The interrupted files are in %s\n",p,strerror(e),aside); return -1; } }
  WARN("saves: the last save was interrupted: the files from before it are back, the interrupted ones are in %s\n",aside); return 0; }

static int sg_num(const char* s, u32* n){ for(int i=0;i<8;i++) if(s[i]<'0'||s[i]>'9') return 0; if(strcmp(s+8,".log")) return 0; *n=(u32)strtoul(s,NULL,10); return 1; }
static void sg_recover(SaveGuard* g){
  PDir d; u32 lo=0,hi=0,n; if(!plat_dir_open(&d,g->dir)){ while(plat_dir_next(&d)) if(!d.is_dir && sg_num(d.name,&n) && n){ if(!lo || n<lo) lo=n; if(n>hi) hi=n; } plat_dir_close(&d); }
  g->n=hi; g->lo= lo? lo : 1; if(!hi) return;
  for(u32 k=hi;k>=lo && k;k--){ char p[1100]; sg_log(g,k,p,sizeof p); SgLog l; if(sg_load(p,&l)){ sg_unload(&l); continue; }
    int good=l.committed; for(int i=0;good && i<l.n;i++) if(l.it[i].kind>=SG_HAS && !sg_is(g,&l.it[i])) good=0;
    if(good){ sg_unload(&l); return; }   /* complete, and so is everything before it: the helper deletes the logs */
    int r=sg_undo(g,&l); sg_unload(&l);
    if(r || !sg_gone(p)){ g->keep=hi; return; } } }

/* the helper's round: the open log to the disk; for each committed one the files, then the log goes */
static void sg_work(SaveGuard* g){
  char p[1100], q[1700]; pm_lock(&g_sgm); u32 lo=g->lo, end=g->open? g->n : g->n+1; u64 len=g->open && !g->bare && g->len!=g->synced? g->len : 0; u32 cur=g->n; pm_unlock(&g_sgm);
  if(len){ sg_log(g,cur,p,sizeof p); if(!sg_sync(p)){ pm_lock(&g_sgm); if(g->n==cur) g->synced=len; pm_unlock(&g_sgm); } }
  if(g->keep>=end-1) return;   /* set once, before the helper starts */
  for(;lo<end;lo++){ sg_log(g,lo,p,sizeof p); SgLog l;
    if(!sg_load(p,&l)) for(int i=0;i<l.n;i++) if(l.it[i].kind==SG_HAS){ sg_file(g,l.it[i].rel,q,sizeof q); if(sg_sync(q)) LOG("saves: %s could not be flushed to the disk\n",q); }
    sg_unload(&l); pm_lock(&g_sgm); int ok= g->lo>lo || sg_gone(p); if(ok && g->lo==lo) g->lo++; pm_unlock(&g_sgm);
    if(!ok) break; } }

/* ---- automatic backups: the save folder as it is when the game starts, before anything is written. The launcher lists
   and restores them (dread_ui/fe_saves.inc): <save-backups>/auto-<time>-<install>, the last 5 of this install */
#define BK_KEEP 5
#define BK_EVERY (6*3600)
static int bk_skip(const char* n){ size_t l=strlen(n); return (l>5 && !strcmp(n+l-5,".undo")) || strstr(n,".interrupted-")!=NULL; }   /* this file's own */
/* every file of a folder: names and contents into sum, sizes into bytes, and with to a copy there. 0 or errno */
static int bk_tree(const char* dir, const char* to, size_t base, u64* sum, u64* bytes){
  PDir d; if(plat_dir_open(&d,dir)) return errno? errno : EIO; int e=0; if(to) mkdirs(to);
  while(!e && plat_dir_next(&d)){ if(bk_skip(d.name)) continue; char s[1600], t[1600]=""; snprintf(s,sizeof s,"%s/%s",dir,d.name); if(to) snprintf(t,sizeof t,"%s/%s",to,d.name);
    if(d.is_dir){ e=bk_tree(s,to? t : NULL,base,sum,bytes); continue; }
    if((*bytes+=d.size)>(64ull<<20)){ e=EFBIG; break; }
    u8* b; u64 n; e=sg_read(s,&b,&n); if(e) break;
    *sum+=sg_hash((const u8*)s+base,strlen(s)-base)*31+sg_hash(b,n); if(to) e=sg_write(t,b,n); free(b); }
  plat_dir_close(&d); return e; }
static int bk_dir(char* p, size_t n){
  const char* o=getenv("SWR_SAVE_BACKUPS");   /* tests: another folder, 0 = none */
  if(o && o[0]){ snprintf(p,n,"%s",o); return strcmp(o,"0")!=0; }
  if(getenv("SWR_TEST_SCRIPT") || getenv("SWR_TEST_SCRIPT_MS") || getenv("SWR_TEST_EXIT_FRAME") || getenv("SWR_TEST_EXIT_MS")) return 0;
#if defined(_WIN32)
  const char* h=getenv("APPDATA"); if(!h || !h[0]) return 0; snprintf(p,n,"%s/MetroidDreadRecomp/save-backups",h);
#elif defined(__ANDROID__)
  snprintf(p,n,"%ssave-backups",g_datadir);
#else
  const char* x=getenv("XDG_DATA_HOME"); const char* h=getenv("HOME");
  if(x && x[0]) snprintf(p,n,"%s/MetroidDreadRecomp/save-backups",x); else if(h && h[0]) snprintf(p,n,"%s/.local/share/MetroidDreadRecomp/save-backups",h); else return 0;
#endif
  return 1; }
/* this install's backups in dir, oldest first */
static int bk_list(const char* dir, const char* tag, char (*v)[32], int max){
  PDir d; int n=0; if(plat_dir_open(&d,dir)) return 0;
  while(n<max && plat_dir_next(&d)){ const char* s=d.name; if(!d.is_dir || strlen(s)!=5+15+1+6 || strncmp(s,"auto-",5) || s[13]!='-' || s[20]!='-' || strcmp(s+21,tag)) continue;
    int ok=1; for(int i=5;i<20;i++) if(i!=13 && (s[i]<'0'||s[i]>'9')) ok=0; if(!ok) continue;
    int k=n++; while(k && strcmp(v[k-1],s)>0){ strcpy(v[k],v[k-1]); k--; } strcpy(v[k],s); }
  plat_dir_close(&d); return n; }
static void bk_done(void){ pm_lock(&g_sgm); g_bk=0; pc_broadcast(&g_sgc); pm_unlock(&g_sgm); }   /* the saves are read: the game may write */
static void save_backup(void){
  extern void rm_rf(const char*, int keep);
  char dir[1100], src[1024], part[1200], p[1200], tag[16], have[64][32]; if(!bk_dir(dir,sizeof dir)) return;
  snprintf(src,sizeof src,"%s",path_dir(SP_SAVES)); size_t l=strlen(src); while(l>1 && (src[l-1]=='/' || src[l-1]=='\\')) src[--l]=0;
  snprintf(tag,sizeof tag,"%06x",(unsigned)(sg_hash((const u8*)src,l)&0xFFFFFF));
  u64 sum=0,bytes=0,s2=0,b2=0; int e=bk_tree(src,NULL,l,&sum,&bytes);
  if(e==EFBIG) LOG("saves: no automatic backup, %s is larger than 64 MB\n",src);
  if(e || !bytes) return;
  time_t now=time(NULL); int n=bk_list(dir,tag,have,64);
  if(n){ struct tm t; memset(&t,0,sizeof t); sscanf(have[n-1]+5,"%4d%2d%2d-%2d%2d%2d",&t.tm_year,&t.tm_mon,&t.tm_mday,&t.tm_hour,&t.tm_min,&t.tm_sec); t.tm_year-=1900; t.tm_mon--; t.tm_isdst=-1;
    double age=difftime(now,mktime(&t)); if(age>=0 && age<BK_EVERY) return;
    snprintf(p,sizeof p,"%s/%s",dir,have[n-1]); if(!bk_tree(p,NULL,strlen(p),&s2,&b2) && s2==sum && b2==bytes) return; }   /* nothing new since the last one */
  /* made under another name, read back, then renamed: a backup in the list is complete */
  char stamp[32]; struct tm* tm=localtime(&now); if(!tm || !strftime(stamp,sizeof stamp,"%Y%m%d-%H%M%S",tm)) return;
  mkdirs(dir); snprintf(part,sizeof part,"%s/part-%s",dir,tag); rm_rf(part,0); snprintf(p,sizeof p,"%s/auto-%s-%s",dir,stamp,tag);
  errno=0; s2=b2=0; e=bk_tree(src,part,l,&s2,&b2); bk_done(); if(!e){ s2=b2=0; e=bk_tree(part,NULL,strlen(part),&s2,&b2); } if(!e && (s2!=sum || b2!=bytes)) e=EIO;
  if(!e) for(int k=0;rename(part,p);k++){ if(k==20){ e=errno? errno : EIO; break; } plat_sleep_ns(100000000); }   /* a virus scanner can hold a new folder for a moment */
  if(e){ LOG("saves: the automatic backup in %s failed (%s)\n",dir,strerror(e)); rm_rf(part,0); return; }
  LOG("saves: automatic backup %s\n",p);
  n=bk_list(dir,tag,have,64); for(int i=0;i+BK_KEEP<n;i++){ snprintf(p,sizeof p,"%s/%s",dir,have[i]); rm_rf(p,0); } }

static void sg_thread(void* a){ (void)a;
  save_backup(); bk_done();
  for(;;){ pm_lock(&g_sgm); int n=g_nsg; pm_unlock(&g_sgm);
    for(int i=0;i<n;i++) sg_work(g_sg[i]);
    pm_lock(&g_sgm); int busy=0; for(int i=0;i<g_nsg;i++) busy|= g_sg[i]->open || g_sg[i]->lo<=g_sg[i]->n;
    int late=pc_wait(&g_sgc,&g_sgm,busy? 500000000ll : -1);
    for(int i=0;late && i<g_nsg;i++) if(g_sg[i]->open && ++g_sg[i]->idle>=6 && !g_sg[i]->hold) sg_commit_locked(g_sg[i]);
    pm_unlock(&g_sgm); } }

/* a save mount: undoes an interrupted save, once per start. NULL = no protection (no memory, too many mounts) */
static SaveGuard* sg_open(const char* root){
  SaveGuard* g=NULL; pm_lock(&g_sgm);
  for(int i=0;i<g_nsg && !g;i++) if(!strcmp(g_sg[i]->root,root)) g=g_sg[i];
  if(!g && g_nsg<8 && (g=calloc(1,sizeof *g))){ snprintf(g->root,sizeof g->root,"%s",root); snprintf(g->dir,sizeof g->dir,"%s.undo",root); mkdirs(g->dir);
    sg_recover(g); g_sg[g_nsg++]=g; if(g_nsg==1) g_bk=!plat_thread(sg_thread,NULL,256*1024); else pc_signal(&g_sgc); }
  pm_unlock(&g_sgm); return g; }
static void sg_init(void){ pm_init(&g_fsm); pm_init(&g_sgm); pc_init(&g_sgc); }
