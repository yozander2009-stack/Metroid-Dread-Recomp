/* Crash-safe saves and automatic save backups; part of svc_fs.c.
   The game writes its save files over the old ones and then asks for a commit. On a console nothing of an uncommitted save
   survives; on a PC folder, a crash halfway left files of two saves, or half a file.

   Undo log: before a save file is changed for the first time since the last commit, its old content goes into
   <mount>.undo/<number>.log (next to the mount, the game lists the mount itself), and those of the other files in its folder: a
   log has a whole slot. The commit adds the size and hash of each
   changed file, a helper thread then flushes the files to disk and deletes the log. The next start finds
     no log                       nothing was going on
     a log without a commit       the save was interrupted: the old contents are put back
     a log with a commit          the files are checked against it; if they differ (power cut) the old contents are put back
   The game commits a slot and its settings one after the other, so a log says nothing about files that only an older one names.
   Before anything is put back, the files that are there go to <mount>.unfinished-<time>: parts of a save, only named in the log
   file. When somebody else may have changed the files since (sg_foreign), or a log is damaged, the files stay and the old contents
   go to <mount>.interrupted-<time>: the launcher lists these and puts them back (only a whole slot gets that name). Nothing is ever lost, and newer files are never
   replaced by older ones on a guess. A save the game gives up (a file could not be written) is undone the same way before the game
   opens or changes anything again.
   The game's thread waits for no disk: a process that ends keeps what it wrote, only the helper's flush is for power cuts.
   No commit for 3 s after the last change: the files are complete, and count as committed. */
#include <time.h>
#if defined(_WIN32)
#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#endif
void rm_rf(const char*, int keep); int file_replace(const char* from, const char* to);   /* svc_fs.c, main.c */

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
static i64 sg_time(const char* p){   /* the last change in seconds, by the clock of the disk or server it is on. 0 = no such file */
#if defined(_WIN32)
  WIN32_FILE_ATTRIBUTE_DATA a; if(!GetFileAttributesExA(p,GetFileExInfoStandard,&a)) return 0;
  return (i64)((((u64)a.ftLastWriteTime.dwHighDateTime<<32)|a.ftLastWriteTime.dwLowDateTime)/10000000);
#else
  struct stat s; return stat(p,&s)? 0 : (i64)s.st_mtime;
#endif
}
static int sg_gone(const char* p){ errno=0; return !remove(p) || errno==ENOENT; }

/* one record of a log: the header, the file's name below the mount, then for SG_OLD its content */
enum { SG_OLD=1, SG_NEW, SG_HAS, SG_NONE, SG_END };   /* before the save: content, no such file; after it: size and hash, no such file; complete (size = how many) */
#define SG_MAGIC 0x32475353u
typedef struct { u32 magic, kind; u64 size, hash; i64 was, at; u32 rl, whole; } SgRec;   /* whole: all other files of its folder are in the log before it; was: the file's last change; at: the log's, before this record */
typedef struct SaveGuard {
  char root[1024], dir[1040]; u32 lo, done, n, settled;   /* settled: the logs up to here were dealt with at the start or before a change, nothing in them is needed; logs lo..n; those up to done belong to complete saves, the helper deletes them */
  FILE* log; u64 len, synced;
  int open, hold, writing, idle;   /* log n takes a save that is going on; the last save broke off, its files go back before anything else is opened (2: a read tried that already); writes running now; half seconds since the last change */
  char** ent; int nent, cap;   /* the files in the open log */
} SaveGuard;
static SaveGuard* g_sg[8]; static int g_nsg; static PMutex g_sgm; static PCond g_sgc; static int g_bk;   /* g_bk: 1 = the saves are read for the backup, changes wait */
static int g_bk_due; static u64 g_bk_touch;   /* something in the save folder changed since the last backup, and when */
static void bk_touch(void){ if(!g_bk_due) pc_signal(&g_sgc); g_bk_due=1; g_bk_touch=plat_ns(); }   /* g_sgm held */

static void sg_log(SaveGuard* g, u32 n, char* p, size_t m){ snprintf(p,m,"%s/%08u.log",g->dir,n); }
static void sg_file(SaveGuard* g, const char* rel, char* p, size_t m){ snprintf(p,m,"%s/%s",g->root,rel); }

static int sg_put(SaveGuard* g, u32 kind, const char* rel, const u8* d, u64 n, u64 hash, int whole){   /* 0 or errno: then the log is as before */
  char f[1700], lg[1100]; sg_file(g,rel,f,sizeof f); sg_log(g,g->n,lg,sizeof lg);
  SgRec r={SG_MAGIC,kind,n,hash,sg_time(f),sg_time(lg),(u32)strlen(rel),(u32)whole}; u64 k= kind==SG_OLD? n : 0; errno=0;
  if(fwrite(&r,1,sizeof r,g->log)==sizeof r && fwrite(rel,1,r.rl,g->log)==r.rl && fwrite(d,1,k,g->log)==k && !fflush(g->log)){ g->len+=sizeof r+r.rl+k; return 0; }
  int e=errno? errno : EIO; clearerr(g->log); fs_resize(g->log,g->len); fseek(g->log,(long)g->len,SEEK_SET); return e; }
static void sg_close(SaveGuard* g){   /* the open save is over */
  if(g->log){ fclose(g->log); g->log=NULL; } for(int i=0;i<g->nent;i++) free(g->ent[i]); g->nent=0; g->open=0; }
/* deletes the logs up to n, oldest first: a log must never outlive a later one, its files would look damaged at the next start */
static int sg_drop(SaveGuard* g, u32 n){ char p[1100]; for(;g->lo<=n;g->lo++){ sg_log(g,g->lo,p,sizeof p); if(!sg_gone(p)) return -1; } return 0; }

static int sg_recover(SaveGuard* g, int last);
static int sg_samedir(const char* a, const char* b){ const char *x=strrchr(a,'/'), *y=strrchr(b,'/'); size_t n= x? (size_t)(x-a) : 0; return n==(y? (size_t)(y-b) : 0) && !memcmp(a,b,n); }
/* a file as it is now into the open log. 0 or errno: then the log is as before */
static int sg_add(SaveGuard* g, const char* rel, int isnew, const u8* d, u64 n, int whole){
  if(g->nent==g->cap){ int c=g->cap? g->cap*2 : 16; char** t=realloc(g->ent,c*sizeof *t); if(!t) return ENOMEM; g->ent=t; g->cap=c; }
  char* name=malloc(strlen(rel)+1); if(!name) return ENOMEM; int e=sg_put(g,isnew? SG_NEW : SG_OLD,rel,d,n,sg_hash(d,n),whole);
  if(e){ free(name); return e; } strcpy(name,rel); g->ent[g->nent++]=name; return 0; }
/* the first file of a folder that is changed: the others in it go into the log first. whole: 1 = all of them. 0 or errno */
static int sg_near(SaveGuard* g, const char* rel, int* whole){
  *whole=0; for(int i=0;i<g->nent;i++) if(sg_samedir(g->ent[i],rel)) return 0;
  char dn[1024], a[2100], r[1600]; snprintf(dn,sizeof dn,"%s",rel); char* s=strrchr(dn,'/'); if(s) *s=0; else dn[0]=0;
  PDir d; int e=0; snprintf(a,sizeof a,"%s%s%s",g->root,s? "/" : "",dn); if(plat_dir_open(&d,a)) return 0;
  *whole=1; while(!e && plat_dir_next(&d)){ size_t k=strlen(d.name); u8* o; u64 n; snprintf(r,sizeof r,"%s%s%s",dn,s? "/" : "",d.name);
    if(d.is_dir || (k>5 && !strcmp(d.name+k-5,".undo")) || !strcmp(r,rel)) continue;
    sg_file(g,r,a,sizeof a); int x= strlen(r)<1024? sg_read(a,&o,&n) : EFBIG; if(x){ if(x!=ENOENT) *whole=0; continue; }   /* held by another program: no reason to refuse the save */
    e=sg_add(g,r,0,o,n,0); free(o); }
  plat_dir_close(&d); return e; }
/* before a change to host (a file below the mount): 0, or the result for the game, which must then leave the file alone */
static int sg_touch(SaveGuard* g, const char* host){
  if(!g || strlen(host)<=strlen(g->root)+1) return 0;
  const char* rel=host+strlen(g->root)+1; char p[1100]; int rc=0,e,whole; u8* d=NULL; u64 n=0;
  pm_lock(&g_sgm); while(g_bk) pc_wait(&g_sgc,&g_sgm,100000000);
  g->idle=0; bk_touch(); if(g->hold){ rc=FS_HOST; goto out; }   /* given up since sg_ready: no undo here, the game may have the file open */
  for(int i=0;i<g->nent;i++) if(!strcmp(g->ent[i],rel)) goto out;
  e=sg_read(host,&d,&n); int isnew= e==ENOENT; if(e && !isnew){ if(!plat_is_dir(host)){ rc=fs_fail("read",host,e); g->hold=g->open; } goto out; }
  if(!g->open){ sg_log(g,g->n+1,p,sizeof p); errno=0; g->log=fopen(p,"wb+");
    if(!g->log){ e=errno? errno : EIO;   /* no log possible (rights, ...): the save itself still goes on */
      if(fs_full(e) || sg_drop(g,g->n)) rc=fs_fail("saved safely",host,e);
      else { static int said; if(!said){ said=1; LOG("saves: no copy of the old save can be kept in %s (%s): an interrupted save can't be undone\n",g->dir,strerror(e)); } }
      goto out; }
    g->n++; g->len=g->synced=0; g->open=1; }
  e=sg_near(g,rel,&whole); if(!e) e=sg_add(g,rel,isnew,d,n,whole);
  if(!e) pc_signal(&g_sgc);
  else { rc=fs_fail("saved safely",host,e); if(g->nent) g->hold=1; else { sg_close(g); sg_log(g,g->n,p,sizeof p); sg_gone(p); } }   /* the old save stays whole */
out: pm_unlock(&g_sgm); free(d); return rc; }
/* the same for all files below a folder; to: also their names below that one (a rename) */
static int sg_touch_tree(SaveGuard* g, const char* host, const char* to){
  if(!g) return 0; int rc=0;
  if(!plat_is_dir(host)){ if(!sg_time(host)) return 0;   /* nothing there, nothing changes */
    rc=sg_touch(g,host); return rc || !to? rc : sg_touch(g,to); }
  PDir d; if(plat_dir_open(&d,host)) return 0;
  while(!rc && plat_dir_next(&d)){ char a[1700], b[1700]; snprintf(a,sizeof a,"%s/%s",host,d.name); if(to) snprintf(b,sizeof b,"%s/%s",to,d.name);
    rc=sg_touch_tree(g,a,to? b : NULL); }
  plat_dir_close(&d); return rc; }
/* the game gives this save up (a file could not be made, opened or written whole): files of two saves must not count as complete */
static void sg_hold(SaveGuard* g){ if(!g) return; pm_lock(&g_sgm); if(g->open) g->hold=1; pm_unlock(&g_sgm); }
/* before the game looks at, opens or changes anything: a save that broke off is undone first, while none of its files is open (an
   undo under an open file fails on Windows; elsewhere the game would go on writing to the file that was replaced). A read tries
   once and then goes on with what is there. 0, or the result for the game */
static int sg_ready(SaveGuard* g, int write){
  if(!g) return 0; int e=0; pm_lock(&g_sgm);
  if(g->hold && (write || g->hold==1)){ while(g_bk) pc_wait(&g_sgc,&g_sgm,100000000); e=sg_recover(g,write); if(e && !write) g->hold=2; }
  pm_unlock(&g_sgm); return e && write? fs_fail("saved safely",g->root,e) : 0; }
/* around a write: sg_touch, and no automatic commit in the middle of it */
static int sg_begin(SaveGuard* g, const char* host){ int r=sg_touch(g,host); if(g && !r){ pm_lock(&g_sgm); g->writing++; pm_unlock(&g_sgm); } return r; }
static void sg_end(SaveGuard* g){ if(!g) return; pm_lock(&g_sgm); g->idle=0; g->writing--; bk_touch(); pm_unlock(&g_sgm); }

static int sg_commit_locked(SaveGuard* g){
  if(!g->open) return 0;
  if(g->hold) return FS_HOST;
  char p[1700]; int e=0; u64 at=g->len;
  for(int i=0;i<g->nent && !e;i++){ u8* d; u64 n; sg_file(g,g->ent[i],p,sizeof p); e=sg_read(p,&d,&n);
    if(e==ENOENT) e=sg_put(g,SG_NONE,g->ent[i],NULL,0,0,0); else if(!e){ e=sg_put(g,SG_HAS,g->ent[i],NULL,n,sg_hash(d,n),0); free(d); } }
  if(!e) e=sg_put(g,SG_END,"",NULL,(u64)g->nent,0,0);
  if(e){   /* the log can't take it (disk full): the files to the disk now, then an empty log says the same */
    int bad=0; for(int i=0;i<g->nent && !bad;i++){ sg_file(g,g->ent[i],p,sizeof p); bad=sg_sync(p); }
    if(bad || fs_resize(g->log,0)){ clearerr(g->log); fs_resize(g->log,at); g->len=at; fseek(g->log,(long)at,SEEK_SET); return fs_fail("committed",g->root,e); } }
  sg_close(g); g->done=g->n; pc_signal(&g_sgc); return 0; }
static int sg_commit(SaveGuard* g){ if(!g) return 0; pm_lock(&g_sgm); int r=sg_commit_locked(g); pm_unlock(&g_sgm); return r; }

/* ---- reading a log */
typedef struct { u32 kind, whole; u64 size, hash; i64 was, at; const u8* data; char rel[1024]; } SgItem;
typedef struct { u8* raw; SgItem* it; int n, committed, bad; } SgLog;   /* committed: SG_END is there; bad: a part of it is damaged */
static int sg_load(const char* p, SgLog* l){   /* 0 or errno: it can't be read now */
  memset(l,0,sizeof *l); u64 n,at=0; int e=sg_read(p,&l->raw,&n); if(e) return e;
  while(at+sizeof(SgRec)<=n){ SgRec r; memcpy(&r,l->raw+at,sizeof r); at+=sizeof r; u64 k= r.kind==SG_OLD? r.size : 0;
    if(r.magic!=SG_MAGIC || r.kind<SG_OLD || r.kind>SG_END || r.rl>=1024 || r.rl>n-at || k>n-at-r.rl){ l->bad|= r.magic!=SG_MAGIC; break; }   /* cut off while it was written: its file was not touched yet. Another magic: damaged */
    if(r.kind==SG_END){ int c=0; for(int i=0;i<l->n;i++) c+= l->it[i].kind>=SG_HAS; l->committed= (u64)c==r.size; break; }
    SgItem* t=realloc(l->it,(l->n+1)*sizeof *t); if(!t){ l->bad=1; break; } l->it=t; t+=l->n;
    t->kind=r.kind; t->whole=r.whole; t->size=r.size; t->hash=r.hash; t->was=r.was; t->at=r.at; memcpy(t->rel,l->raw+at,r.rl); t->rel[r.rl]=0; at+=r.rl; t->data=l->raw+at; at+=k;
    if(path_escapes(t->rel) || (r.kind==SG_OLD && sg_hash(t->data,k)!=r.hash)) l->bad=1; else l->n++; }
  return 0; }
static void sg_unload(SgLog* l){ free(l->raw); free(l->it); }
static int sg_is(SaveGuard* g, const SgItem* t, int* no){   /* the file is as this record says. no: errno when it can't be read now */
  char p[1700]; u8* d; u64 n; sg_file(g,t->rel,p,sizeof p); int e=sg_read(p,&d,&n); if(e && e!=ENOENT && no) *no=e; if(e) return e==ENOENT && (t->kind==SG_NEW || t->kind==SG_NONE);
  int r= (t->kind==SG_OLD || t->kind==SG_HAS) && n==t->size && sg_hash(d,n)==t->hash; free(d); return r; }

/* 1 = a file of this log may have been written by somebody else since (an older version of the game, the player, a sync tool):
   it is neither the old nor the saved one, and its time is not the one it had before the save, nor within the save. All times
   are the save folder's own, so a wrong PC clock or a file system with steps of 2 s changes nothing; restored or copied files are "maybe" */
static int sg_foreign(SaveGuard* g, const SgLog* l){
  i64 from=l->it[0].at-2, to=l->it[l->n-1].at+30;   /* the last file is written after its record: up to 30 s for a disk that has to wake up or a slow server. Not more: another version of the game must not get to its first save in that time */
  for(int i=0;i<l->n;i++){ const SgItem* t=&l->it[i]; if(t->kind>SG_NEW || sg_is(g,t,NULL)) continue;
    int saved=0; for(int k=0;k<l->n && !saved;k++) saved= l->it[k].kind>=SG_HAS && !strcmp(l->it[k].rel,t->rel) && sg_is(g,&l->it[k],NULL);
    char p[1700]; sg_file(g,t->rel,p,sizeof p); i64 m=sg_time(p);
    if(!saved && m && (m<from || m>to) && (m<t->was-2 || m>t->was+2)) return 1; }
  return 0; }

static void sg_parent(const char* p){ char t[1700]; snprintf(t,sizeof t,"%s",p); char* s=strrchr(t,'/'); if(s){ *s=0; mkdirs(t); } }
static int sg_copy(const char* p, const u8* d, u64 n){   /* a new file, on the disk and read back. 0 or errno */
  u8* b=NULL; u64 m; sg_parent(p); int e=sg_write(p,d,n); if(!e && (sg_sync(p) || sg_read(p,&b,&m) || m!=n || memcmp(b,d,n))) e=EIO; free(b); return e; }
/* the log has every file of the folders it is about, as they were before the save */
static int sg_whole(const SgLog* l){ if(l->bad) return 0;
  for(int i=0;i<l->n;i++){ int k=0; while(k<l->n && !(l->it[k].whole && sg_samedir(l->it[k].rel,l->it[i].rel))) k++; if(k==l->n) return 0; } return 1; }
/* the files of a log into a new folder: with old their contents from the log (dir=<mount>.interrupted-<time>), else as they are now
   (.unfinished-: often only a part of a save, so never offered to the player as one). 0 or errno: then there is no folder. dir is
   "" when there was nothing to keep */
static int sg_aside(SaveGuard* g, const SgLog* l, int old, char* dir, size_t m){
  char stamp[32], q[2200]; time_t t=time(NULL); struct tm* tm=localtime(&t); if(!tm || !strftime(stamp,sizeof stamp,"%Y%m%d-%H%M%S",tm)) strcpy(stamp,"0");
  snprintf(dir,m,"%s.unfinished-%s",g->root,stamp); for(int k=2;plat_is_dir(dir);k++) snprintf(dir,m,"%s.unfinished-%s-%d",g->root,stamp,k);
  int e=0, some=0;
  for(int i=0;i<l->n && !e;i++){ const SgItem* f=&l->it[i]; const u8* d=f->data; u64 n=f->size; u8* own=NULL; if(f->kind>SG_NEW || (old && f->kind==SG_NEW)) continue;
    if(!old){ sg_file(g,f->rel,q,sizeof q); e=sg_read(q,&own,&n); if(e==ENOENT){ e=0; continue; } d=own; }
    snprintf(q,sizeof q,"%s/%s",dir,f->rel); if(!e) e=sg_copy(q,d,n); some=1; free(own); }
  if(e) rm_rf(dir,0); if(e || !some){ dir[0]=0; return e; }
  if(old && sg_whole(l)){   /* the name the launcher looks for only now: what it offers is complete */
    snprintf(q,sizeof q,"%s.interrupted-%s",g->root,stamp); for(int k=2;plat_is_dir(q);k++) snprintf(q,sizeof q,"%s.interrupted-%s-%d",g->root,stamp,k);
    for(int k=0;k<20;k++){ if(!rename(dir,q)){ snprintf(dir,m,"%s",q); break; } plat_sleep_ns(50000000); } }
  return 0; }
static void sg_spare(SaveGuard* g, char* p, size_t m){ u32 k=1; do snprintf(p,m,"%s/%08u.old",g->dir,k++); while(sg_time(p)); }   /* no longer than a log's own name */
/* the old contents of a log aside. last: where no folder can be made (a path too long, no rights) the log itself (p) stays as the
   copy, under another name: a save must not be refused for good because of it */
static int sg_keep(SaveGuard* g, const SgLog* l, const char* p, int last, char* dir, size_t m){
  int e=sg_aside(g,l,1,dir,m); if(!e || !last || fs_full(e)) return e;
  sg_spare(g,dir,m);
  if(file_replace(p,dir)) return 0; dir[0]=0; return e; }
/* puts the files of a log back as they were, each in one step, after a copy of what is there went to aside. 0 or errno */
static int sg_undo(SaveGuard* g, const SgLog* l, char* aside, size_t m){
  char p[1700], q[1710]; int put=0, e=sg_aside(g,l,0,aside,m); if(e){ WARN("saves: the last save was interrupted, but its files can't be kept aside (%s): nothing was changed\n",strerror(e)); return e; }
  for(int i=l->n;i-->0 && !e;){ const SgItem* f=&l->it[i]; if(f->kind>SG_NEW || sg_is(g,f,NULL)) continue; sg_file(g,f->rel,p,sizeof p); snprintf(q,sizeof q,"%s.undo",p);
    if(f->kind==SG_OLD) e=sg_copy(q,f->data,f->size);
    for(int k=0;!e && !(f->kind==SG_NEW? sg_gone(p) : file_replace(q,p));k++){ if(k==20) e=EACCES; else plat_sleep_ns(50000000); }   /* a virus scanner or a sync tool has it for a moment */
    if(!e){ put=1; continue; }
    if(f->kind==SG_OLD) sg_gone(q); if(!put){ rm_rf(aside,0); aside[0]=0; }   /* nothing changed: no copy for each try */
    WARN("saves: %s can't be put back (%s)%s%s\n",p,strerror(e),put? ". The interrupted files are in " : "",aside); }
  return e; }

static int sg_num(const char* s, u32* n){ for(int i=0;i<8;i++) if(s[i]<'0'||s[i]>'9') return 0; if(strcmp(s+8,".log")) return 0; *n=(u32)strtoul(s,NULL,10); return 1; }
static int sg_has(const SgLog* v, int n, const char* rel){ for(int i=0;i<n;i++) for(int k=0;k<v[i].n;k++) if(!strcmp(v[i].it[k].rel,rel)) return 1; return 0; }
/* the logs that are there, newest first: a save that broke off is undone. In doubt the files stay as they are, and the old ones
   from the log go aside. A file that a newer log has settled is no business of an older one. 0 = settled. Else errno: g->hold
   stays set, and the next change tries again with last=1: what can't be put back then goes aside too (but on a full disk the game
   is told, it can try again), and a log that still can't be read is left alone, until a newer save is complete */
static int sg_recover(SaveGuard* g, int last){
  sg_close(g); PDir d; u32 lo=0,hi=0,n; if(!plat_dir_open(&d,g->dir)){ while(plat_dir_next(&d)) if(!d.is_dir && sg_num(d.name,&n) && n){ if(!lo || n<lo) lo=n; if(n>hi) hi=n; } plat_dir_close(&d); }
  if(hi>g->n) g->n=hi; g->lo= lo? lo : g->n+1; g->hold=0;
  SgLog* ok=NULL; int nok=0, doubt=0, rc=0, stop=0; u32 top=0;   /* ok: the logs whose files are settled; top: the newest one in doubt */
  for(u32 k=hi;k>=lo && k && !rc;k--){ char p[1100], aside[1100]=""; sg_log(g,k,p,sizeof p); SgLog l; int e=sg_load(p,&l);
    for(int t=0;last && e && e!=ENOENT && t<20;t++){ plat_sleep_ns(50000000); e=sg_load(p,&l); }   /* another program has it for a moment */
    if(e==ENOENT) continue;
    if(e){ stop=1; if(!last) rc=e; break; }
    if(!l.n && !l.committed){ doubt=1; sg_unload(&l); continue; }   /* empty, or damaged from its start on: the older logs may not know the newest files */
    int good=l.committed, differ=l.bad, over=0, own=0;
    for(int i=0;i<l.n;i++){ const SgItem* t=&l.it[i]; if(sg_has(ok,nok,t->rel)){ over=1; continue; } own=1; if(t->kind>=SG_HAS) good&=sg_is(g,t,&e); else differ|=!sg_is(g,t,NULL); }
    good|=!own;   /* complete, or all its files have been saved again since */
    if(!good && e){ if(!last){ sg_unload(&l); rc=e; break; } doubt=1; e=0; }   /* a file of a complete save can't be read: it may well be right */
    if(!good && (differ|=over)){
      doubt|= l.bad || over || sg_foreign(g,&l);
      if(!doubt){ e=sg_undo(g,&l,aside,sizeof aside); if(!e) WARN("saves: the last save was interrupted: the files from before it are back, the interrupted ones are in %s\n",aside); doubt= e && last && !fs_full(e); }
      if(doubt){ e=sg_keep(g,&l,p,last,aside,sizeof aside); if(!e) WARN("saves: the last save was interrupted, but its files were changed since or can't be put back: they stay as they are. The ones from before that save: %s\n",aside[0]? aside : "none"); }
      if(e){ sg_unload(&l); rc=e; break; } }
    if(good || (differ && doubt)){ SgLog* v=realloc(ok,(nok+1)*sizeof *v); if(!v){ sg_unload(&l); rc=ENOMEM; break; }
      ok=v; free(l.raw); l.raw=NULL; ok[nok++]=l; if(!good && !top) top=k; continue; }
    sg_unload(&l); sg_gone(p); }
  while(nok) sg_unload(&ok[--nok]); free(ok);
  if(rc) g->hold=1; else if(!stop){ if(top) sg_drop(g,top); g->done=g->settled=g->n; }
  return rc; }

/* the helper's round: the open log to the disk; for each committed one the files, then the log goes */
static void sg_work(SaveGuard* g){
  char p[1100], q[1700], old[1100]; pm_lock(&g_sgm); u32 lo=g->lo, end=g->done+1; u64 len=g->open && g->len!=g->synced? g->len : 0; u32 cur=g->n; pm_unlock(&g_sgm);
  if(len){ sg_log(g,cur,p,sizeof p); if(!sg_sync(p)){ pm_lock(&g_sgm); if(g->n==cur) g->synced=len; pm_unlock(&g_sgm); } }
  for(u32 k=lo;k<end;k++){ sg_log(g,k,p,sizeof p); if(sg_sync(p)) return; }   /* all logs first: after a power cut no file may be newer than what the logs on the disk know */
  for(;lo<end;lo++){ sg_log(g,lo,p,sizeof p); SgLog l; int e=sg_load(p,&l);
    for(int i=0;i<l.n;i++) if(l.it[i].kind==SG_HAS){ sg_file(g,l.it[i].rel,q,sizeof q); if(sg_sync(q)) LOG("saves: %s could not be flushed to the disk\n",q); }
    pm_lock(&g_sgm); int df=0, look= !e && !l.committed && lo>g->settled; pm_unlock(&g_sgm);
    for(int i=0;look && i<l.n;i++) df|= l.it[i].kind==SG_OLD && !sg_is(g,&l.it[i],NULL);   /* a save that broke off, and its log could not be read then */
    if(df){ sg_spare(g,old,sizeof old); if(!file_replace(p,old)) e=EACCES;   /* first the log out of the way: else a folder for each try */
      else { if(!sg_aside(g,&l,1,q,sizeof q)) sg_gone(old); else snprintf(q,sizeof q,"%s",old); WARN("saves: an interrupted save could not be checked before the next one. The files from before it: %s\n",q); } }
    sg_unload(&l); if(e && e!=ENOENT) break;
    pm_lock(&g_sgm); int ok= g->lo>lo || sg_gone(p); if(ok && g->lo==lo) g->lo++; pm_unlock(&g_sgm);
    if(!ok) break; } }

/* ---- automatic backups: the save folder as it is when the game starts, before anything is written; then after a save,
   at most one in g_opt_savebackup_minutes; and when the game ends. Only when it differs from the last backup. The launcher
   lists and restores them (dread_ui/fe_saves.inc): <save-backups>/auto-<time>-<install>, the last g_opt_savebackup_keep of
   this install. All of it on the helper thread; the game's own writes only wait while the few files are read */
int g_opt_savebackup=1, g_opt_savebackup_keep=10, g_opt_savebackup_minutes=30;   /* the .ini, live */
#define BK_MAX 200   /* backups of one install that are looked at */
typedef struct { char* rel; u8* d; u64 n; } BkFile;
typedef struct { BkFile* f; int n; u64 sum, bytes; i64 newest; } BkTree;   /* newest: the last change of a file; sum: over names and contents */
static int bk_skip(const char* n){ size_t l=strlen(n); return (l>5 && !strcmp(n+l-5,".undo")) || strstr(n,".interrupted-") || strstr(n,".unfinished-"); }   /* this file's own */
/* every file of a folder; keep: also their contents, in memory. base: length of the top folder's name. 0 or errno */
static int bk_read(BkTree* t, const char* dir, size_t base, int keep){
  PDir d; if(plat_dir_open(&d,dir)) return errno? errno : EIO; int e=0;
  while(!e && plat_dir_next(&d)){ if(bk_skip(d.name)) continue; char s[1600]; snprintf(s,sizeof s,"%s/%s",dir,d.name);
    if(d.is_dir){ e=bk_read(t,s,base,keep); continue; }
    if((t->bytes+=d.size)>(64ull<<20)){ e=EFBIG; break; }
    u8* b; u64 n; e=sg_read(s,&b,&n); if(e) break; { i64 w=sg_time(s); if(w>t->newest) t->newest=w; }
    t->sum+=sg_hash((const u8*)s+base,strlen(s)-base)*31+sg_hash(b,n); if(!keep){ free(b); continue; }
    BkFile* f=realloc(t->f,(t->n+1)*sizeof *f); if(f) t->f=f; char* rel= f? malloc(strlen(s+base)+1) : NULL; if(!rel){ free(b); e=ENOMEM; break; }
    strcpy(rel,s+base); f+=t->n++; f->rel=rel; f->d=b; f->n=n; }
  plat_dir_close(&d); return e; }
static int bk_dir(char* p, size_t n){
  static const char* const TESTS[]={"SWR_TEST_SCRIPT","SWR_TEST_SCRIPT_MS","SWR_TEST_EXIT_FRAME","SWR_TEST_EXIT_MS","SWR_TEST_LAUNCHER","SWR_FE_TEST","SWR_NO_FATAL_BOX",NULL};   /* test runs: none among the player's */
  const char* o=getenv("SWR_SAVE_BACKUPS");   /* tests: another folder, 0 = none */
  if(o && o[0]){ snprintf(p,n,"%s",o); return strcmp(o,"0")!=0; }
  for(int i=0;TESTS[i];i++) if(getenv(TESTS[i])) return 0;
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
/* the last failure, for the launcher (fe_saves.inc) and the in-game menu: one of these texts in a file next to the log; none = gone again */
#define BK_T(s) s   /* shown to the player: marks it for lang_tool.py */
static const char* g_bk_err; static char g_bk_last[24];
static void bk_result(const char* err){
  static int known; if(known && err==g_bk_err) return; known=1; g_bk_err=err;
  char p[1100]; path_in(p,sizeof p,SP_LOGS,g_exedir,"save-backup-error.txt"); if(!err){ sg_gone(p); return; }
  FILE* f=fopen(p,"wb"); if(f){ fwrite(err,1,strlen(err),f); fclose(f); } }
const char* save_backup_status(const char** last){ *last=g_bk_last; return g_bk_err; }   /* last: the time of this run's newest one, or "" */
static int save_backup(BkTree* t, const char* when){   /* -1 = failed */
  static char have[BK_MAX][32]; char dir[1100], src[1024], part[1200], p[2300], tag[16]; if(!bk_dir(dir,sizeof dir)) return 0;
  snprintf(src,sizeof src,"%s",path_dir(SP_SAVES)); size_t l=strlen(src); while(l>1 && (src[l-1]=='/' || src[l-1]=='\\')) src[--l]=0;
  snprintf(tag,sizeof tag,"%06x",(unsigned)(sg_hash((const u8*)src,l)&0xFFFFFF));
  int e=bk_read(t,src,l,1); bk_done();
  if(e && e!=ENOENT){ LOG("saves: no automatic backup of %s: %s\n",src,e==EFBIG? "it is larger than 64 MB" : strerror(e));
    bk_result(e==EFBIG? BK_T("The save folder is too large to back up (over 64 MB).") : BK_T("A save file could not be read.")); return -1; }
  if(e || !t->bytes) return 0;
  BkTree c={0}; time_t now=time(NULL); int n=bk_list(dir,tag,have,BK_MAX);
  static u64 sum, bytes; static char lastp[2300];   /* the last one of this run: by its name it need not be the newest (the clock) */
  if(lastp[0]? sum==t->sum && bytes==t->bytes && plat_is_dir(lastp) : n && (snprintf(p,sizeof p,"%s/%s",dir,have[n-1]), !bk_read(&c,p,strlen(p),0)) && c.sum==t->sum && c.bytes==t->bytes){ bk_result(NULL); return 0; }   /* nothing new since the last one */
  /* made under another name, read back, then renamed: a backup in the list is complete */
  char stamp[32]; struct tm* tm=localtime(&now); if(!tm || !strftime(stamp,sizeof stamp,"%Y%m%d-%H%M%S",tm)) return 0;
  mkdirs(dir); snprintf(part,sizeof part,"%s/part-%s",dir,tag); rm_rf(part,0); e=0;
  for(int i=0;i<t->n && !e;i++){ snprintf(p,sizeof p,"%s%s",part,t->f[i].rel); sg_parent(p); e=sg_write(p,t->f[i].d,t->f[i].n); }
  memset(&c,0,sizeof c); if(!e) e=bk_read(&c,part,strlen(part),0); if(!e && (c.sum!=t->sum || c.bytes!=t->bytes)) e=EIO;
  snprintf(p,sizeof p,"%s/auto-%s-%s",dir,stamp,tag); errno=0;
  if(!e) for(int k=0;rename(part,p);k++){ if(k==20){ e=errno? errno : EIO; break; } plat_sleep_ns(100000000); }   /* a virus scanner can hold a new folder for a moment */
  if(e){ LOG("saves: the automatic backup in %s failed (%s)\n",dir,strerror(e)); rm_rf(part,0);
    bk_result(fs_full(e)? BK_T("The disk with the backups folder is full.") : BK_T("The backups folder could not be written.")); return -1; }
  LOG("saves: automatic backup (%s) %s\n",when,p); bk_result(NULL);
  sum=t->sum; bytes=t->bytes; snprintf(lastp,sizeof lastp,"%s",p); memcpy(g_bk_last,stamp,15);
  const char* fresh=lastp+strlen(lastp)-27; int keep=g_opt_savebackup_keep; if(keep<1) keep=1; if(keep>BK_MAX-10) keep=BK_MAX-10;
  n=bk_list(dir,tag,have,BK_MAX); char lim[32]=":"; time_t late=now+2*86400; tm=localtime(&late); int wrong= t->newest>c.newest+2*86400;   /* wrong: the clock is behind now, not before */
  if(!tm || !strftime(lim,sizeof lim,"%Y%m%d-%H%M%S",tm)) wrong=1;
  int left=n; for(int i=0;left>keep && i<n;){ int k= !wrong && strncmp(have[n-1]+5,lim,15)>0? --n : i++; if(!strcmp(have[k],fresh)) continue;   /* those dated days ahead (the clock was wrong) go first; the one just made stays */
    snprintf(p,sizeof p,"%s/%s",dir,have[k]); rm_rf(p,0); left--; }
  return 0; }
static u64 g_bk_ns; static int g_bk_end;   /* the last try; the end of the game: 1 asked for, 2 running, 3 over */
static int bk_run(const char* when){   /* g_bk is set: reads, lets the game go on, then writes */
  BkTree t={0}; int r= g_opt_savebackup? save_backup(&t,when) : 0; bk_done(); for(int i=0;i<t.n;i++){ free(t.f[i].rel); free(t.f[i].d); } free(t.f); g_bk_ns=plat_ns(); return r; }
/* g_sgm held. ns until a backup is due, 0 = now, -1 = nothing to back up. Never in the middle of a save, nor while the files of one that broke off are still mixed (hold) */
static i64 bk_wait(void){
  if(!g_bk_due || !g_opt_savebackup) return -1;
  for(int i=0;i<g_nsg;i++) if(g_sg[i]->open || g_sg[i]->writing || g_sg[i]->hold) return 500000000ll;
  u64 now=plat_ns(), at=g_bk_touch+2000000000ull, m=(u64)(g_opt_savebackup_minutes>0? g_opt_savebackup_minutes : 1)*60000000000ull;   /* 2 s of quiet: a save is several files, and where no log can be kept nothing marks its end */
  if(g_bk_end) at=g_bk_touch+300000000ull; else if(at<g_bk_ns+m) at=g_bk_ns+m;
  i64 w= now>=at? 0 : (i64)(at-now); return w>20000000000ll? 20000000000ll : w; }   /* looks again now and then: the setting can change */
/* the game ends: a last backup when something was saved since the one before. A few seconds at most (a backup that did not get
   ready is left out: the next start makes it) */
void save_backup_finish(void){
  if(!g_nsg) return; pm_lock(&g_sgm);
  if(!g_bk_end && g_bk_due && g_opt_savebackup){ u64 t0=plat_ns(); g_bk_end=1; pc_broadcast(&g_sgc);
    while(g_bk_end!=3 && plat_ns()-t0<(g_bk_end==1? 2000000000ull : 8000000000ull)) pc_wait(&g_sgc,&g_sgm,50000000);
    if(g_bk_end!=3) LOG("saves: no backup at the end of the game: %s\n",g_bk_end==1? "a save is not finished" : "it takes too long"); }
  pm_unlock(&g_sgm); }

static void sg_thread(void* a){ (void)a;
  pm_lock(&g_sgm); int hold=g_sg[0]->hold; pm_unlock(&g_sgm);   /* an interrupted save could not be undone yet: its files are of two saves */
  if(hold) bk_done(); if(hold || bk_run("game start")){ pm_lock(&g_sgm); g_bk_due=1; pm_unlock(&g_sgm); }   /* tried again later */
  for(;;){ pm_lock(&g_sgm); int n=g_nsg; pm_unlock(&g_sgm);
    for(int i=0;i<n;i++) sg_work(g_sg[i]);
    pm_lock(&g_sgm); int busy=0; for(int i=0;i<g_nsg;i++) busy|= g_sg[i]->open || g_sg[i]->lo<=g_sg[i]->done;
    i64 bw=bk_wait();
    if(!bw){ int end=g_bk_end; g_bk=1; g_bk_due=0; if(end) g_bk_end=2; pm_unlock(&g_sgm); int bad=bk_run(end? "game end" : "saved") && !end; pm_lock(&g_sgm);
      if(bad) g_bk_due=1; if(end){ g_bk_end=3; pc_broadcast(&g_sgc); } pm_unlock(&g_sgm); continue; }
    if(g_bk_end==1){ busy=1; if(bw<0) g_bk_end=3; }
    int late=pc_wait(&g_sgc,&g_sgm,g_bk_end==1? 50000000ll : busy && (bw<0 || bw>500000000ll)? 500000000ll : bw);
    for(int i=0;late && busy && g_bk_end!=1 && i<g_nsg;i++) if(g_sg[i]->open && !g_sg[i]->writing && ++g_sg[i]->idle>=6 && !g_sg[i]->hold) sg_commit_locked(g_sg[i]);
    pm_unlock(&g_sgm); } }

/* a save mount: undoes an interrupted save, once per start. NULL = no protection (no memory, too many mounts) */
static SaveGuard* sg_open(const char* root){
  SaveGuard* g=NULL; pm_lock(&g_sgm); while(g_bk) pc_wait(&g_sgc,&g_sgm,100000000);
  for(int i=0;i<g_nsg && !g;i++) if(!strcmp(g_sg[i]->root,root)) g=g_sg[i];
  if(!g && g_nsg<8 && (g=calloc(1,sizeof *g))){ snprintf(g->root,sizeof g->root,"%s",root); snprintf(g->dir,sizeof g->dir,"%s.undo",root); mkdirs(g->dir);
    sg_recover(g,0); g_sg[g_nsg++]=g; if(g_nsg==1) g_bk=!plat_thread(sg_thread,NULL,256*1024); else pc_signal(&g_sgc); }
  pm_unlock(&g_sgm); return g; }
static void sg_init(void){ pm_init(&g_fsm); pm_init(&g_sgm); pc_init(&g_sgc); }
