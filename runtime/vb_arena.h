/* Included by gpu_gl.c: what keeps the first frame of a new room from waiting on the driver. A room's first frame makes
   ~800 vertex/index buffers and ~500 texture uploads.

   1. GL names (any driver): glGen* gives names back, so it waits until the GL thread has worked off everything queued
      before it. The pools hand out 1024 at a time; the next 1024 are asked for ahead, in the queue, without waiting.
   2. Intel's OpenGL driver for Windows: glBufferData costs ~45 us and glCompressedTexSubImage2D from plain memory ~100 us
      a call, however small. Vertices and indices go into a few large buffers that stay mapped (a copy in memory, no
      driver call; a range whose contents change moves to a GL buffer of its own), and texture levels are unpacked into
      a mapped pixel buffer the GPU copies from (under 10 us a call).
      SWR_NO_VB_ARENA=1 / SWR_NO_TEX_STAGE=1 = the old ways, SWR_VB_ARENA=1 / SWR_TEX_STAGE=1 = with any driver (tests) */
typedef struct { NamePool* p; NameGenerator gen; } NameAsk;
static void e_names(void* a){ NameAsk* q=(NameAsk*)a; q->gen(1024,q->p->next); __atomic_store_n(&q->p->asked,2,__ATOMIC_RELEASE); }
static void names_ahead(void){
  NameAsk k[5]={{&tex_names,p_glGenTextures},{&buffer_names,p_glGenBuffers},{&fbo_names,p_glGenFramebuffers},{&vao_names,p_glGenVertexArrays},{&sampler_names,p_glGenSamplers}};
  if(!glq_active()) return;
  for(int i=0;i<5;i++) if(k[i].p->used && k[i].p->left<1024 && !k[i].p->asked){ k[i].p->asked=1;
    NameAsk* q=(NameAsk*)glq_alloc(sizeof *q,0,e_names); *q=k[i]; glq_commit(); } }

/* a buffer that stays mapped for writing. state: 0 none, 1 asked for, 2 ready, 3 failed */
typedef struct { GLuint id; u8* p; u32 size, head, live; GLsync f; volatile int state; } MapBuf;
static PFNGLBUFFERSTORAGEPROC mb_bs; static PFNGLMAPBUFFERRANGEPROC mb_mbr;
static void e_map_new(void* a){   /* on the GL thread */
  MapBuf* b=*(MapBuf**)a; GLbitfield fl=GL_MAP_WRITE_BIT|GL_MAP_PERSISTENT_BIT|GL_MAP_COHERENT_BIT;
  glBindBuffer(GL_COPY_WRITE_BUFFER,b->id); mb_bs(GL_COPY_WRITE_BUFFER,(GLsizeiptr)b->size,NULL,fl);
  b->p=(u8*)mb_mbr(GL_COPY_WRITE_BUFFER,0,(GLsizeiptr)b->size,fl); glBindBuffer(GL_COPY_WRITE_BUFFER,0);
  __atomic_store_n(&b->state,b->p? 2 : 3,__ATOMIC_RELEASE); }
static void map_new(MapBuf* b, u32 size){ glGenBuffers(1,&b->id); b->size=size; b->head=b->live=0; b->state=1;
  MapBuf** q=(MapBuf**)glq_alloc(sizeof *q,0,e_map_new); *q=b; glq_commit(); }
static int map_ready(MapBuf* b){ return __atomic_load_n(&b->state,__ATOMIC_ACQUIRE)==2; }
static int map_idle(MapBuf* b){   /* the GPU is past everything queued before the fence (never waits) */
  if(!b->f) return 1; GLenum r=p_cws(b->f,0,0); if(r!=GL_ALREADY_SIGNALED && r!=GL_CONDITION_SATISFIED) return 0; p_ds(b->f); b->f=0; return 1; }

#define VA_BLK (16u<<20)
#define VA_MAX 12
static MapBuf g_va[VA_MAX]; static int g_va_cur=-1, g_va_on;
#define TS_SEG (8u<<20)
#define TS_N 4
static MapBuf g_ts; static struct { GLsync f; u32 head; } g_tss[TS_N]; static u32 g_ts_cur; static int g_ts_on;
static int va_put(const u8* src, u64 len, u32* off){   /* returns the block, -1 = no room (then a GL buffer of its own) */
  if(!g_va_on || len>VA_BLK/8) return -1;
  u32 n=(u32)len, need=(n+16+63)&~63u; MapBuf* b= g_va_cur>=0? &g_va[g_va_cur] : NULL;
  if(!b || b->head+need>VA_BLK){ int i=0; for(;i<VA_MAX;i++) if(i!=g_va_cur && map_ready(&g_va[i]) && !g_va[i].head) break;
    if(i==VA_MAX){ static int said; if(!said++) LOG("gpu: no empty vertex block ready: what comes until the next one is ready goes to buffers of its own\n"); return -1; }
    g_va_cur=i; b=&g_va[i]; }
  *off=b->head; memcpy(b->p+b->head,src,n); b->head+=need; b->live++; return g_va_cur; }
static void va_drop(int k){ g_va[k].live--; }

/* 3. glTexStorage2D asks Windows for memory: 0.2-0.5 ms a texture on Intel, up to 7. Dread's compressed textures come in few
   sizes (40 of a room's 56 are 512x512 in three formats), so spare ones are kept ready: one is made a frame, as many of a
   size as have been needed so far (SP_KEEP at most, SP_MEM in all). SWR_NO_TEX_SPARES=1 = off, SWR_TEX_SPARES=1 = with any driver */
#define SP_CLS 64
#define SP_KEEP 24
#define SP_MEM (32u<<20)
static struct { GLenum f; u32 w, h, l, bytes, made, n; GLuint id[SP_KEEP]; } g_sp[SP_CLS]; static int g_sp_n, g_sp_on; static u32 g_sp_mem;
static GLuint spare_take(GLenum f, u32 w, u32 h, u32 l){
  if(!g_sp_on) return 0; int i=0; while(i<g_sp_n && !(g_sp[i].f==f && g_sp[i].w==w && g_sp[i].h==h && g_sp[i].l==l)) i++;
  if(i==SP_CLS) return 0;
  if(i==g_sp_n){ g_sp_n++; g_sp[i].f=f; g_sp[i].w=w; g_sp[i].h=h; g_sp[i].l=l;
    u32 bb= f==GL_COMPRESSED_RGB_S3TC_DXT1_EXT || f==GL_COMPRESSED_RGBA_S3TC_DXT1_EXT || f==0x8C4C || f==0x8C4D || f==GL_COMPRESSED_RED_RGTC1 || f==GL_COMPRESSED_SIGNED_RED_RGTC1? 8 : 16;
    for(u32 k=0;k<l;k++){ u32 a=w>>k, b=h>>k; g_sp[i].bytes+=(((a? a : 1)+3)/4)*(((b? b : 1)+3)/4)*bb; } }
  g_sp[i].made++; if(!g_sp[i].n)return 0;
  g_sp_mem-=g_sp[i].bytes; return g_sp[i].id[--g_sp[i].n]; }
static void spare_step(void){   /* one a frame, for the size that is needed most and has the fewest ready */
  if(!g_sp_on) return; int best=-1; double bs=0;
  for(int i=0;i<g_sp_n;i++){ u32 want=g_sp[i].made<SP_KEEP? g_sp[i].made : SP_KEEP; if(g_sp[i].n>=want || g_sp[i].bytes<4096 || g_sp_mem+g_sp[i].bytes>SP_MEM) continue;
    double s=(double)g_sp[i].made/(g_sp[i].n+1); if(s>bs){ bs=s; best=i; } }
  if(best<0) return;
  GLuint id; glGenTextures(1,&id); mb_reset(); glBindTexture(GL_TEXTURE_2D,id);
  glTexStorage2D(GL_TEXTURE_2D,(GLsizei)g_sp[best].l,g_sp[best].f,(GLsizei)g_sp[best].w,(GLsizei)g_sp[best].h);
  g_sp[best].id[g_sp[best].n++]=id; g_sp_mem+=g_sp[best].bytes; }

/* room for one texture level; the upload that reads it has to be queued before the next call. NULL = none now */
static u8* stage_get(u64 n, GLuint* id, u64* off){
  if(!g_ts_on || n>TS_SEG || !n || !map_ready(&g_ts)) return NULL;
  u32 need=((u32)n+63)&~63u;
  if(g_tss[g_ts_cur].head+need>TS_SEG){ u32 k=(g_ts_cur+1)%TS_N;
    if(g_tss[k].f){ GLenum r=p_cws(g_tss[k].f,0,0); if(r!=GL_ALREADY_SIGNALED && r!=GL_CONDITION_SATISFIED)return NULL; p_ds(g_tss[k].f); g_tss[k].f=0; }
    if(!(g_tss[g_ts_cur].f=p_fs(GL_SYNC_GPU_COMMANDS_COMPLETE,0))){ g_ts_on=0; return NULL; }
    g_ts_cur=k; g_tss[k].head=0; }
  *id=g_ts.id; *off=(u64)g_ts_cur*TS_SEG+g_tss[g_ts_cur].head; g_tss[g_ts_cur].head+=need; return g_ts.p+*off; }

static void map_step(void){   /* once a frame */
  static int init; if(!init){ init=1; int intel=0;
#ifdef _WIN32
    intel=g_gl_intel;   /* Mesa on Intel hardware: not measured, keeps the plain calls */
#endif
    if(!g_gles && glq_active() && p_fs && p_cws && p_ds){
      mb_bs=(PFNGLBUFFERSTORAGEPROC)backend_gl_proc("glBufferStorage"); mb_mbr=(PFNGLMAPBUFFERRANGEPROC)backend_gl_proc("glMapBufferRange");
      if(mb_bs && mb_mbr){ g_va_on= !getenv("SWR_NO_VB_ARENA") && (intel || getenv("SWR_VB_ARENA")); g_ts_on= !getenv("SWR_NO_TEX_STAGE") && (intel || getenv("SWR_TEX_STAGE")); }
      g_sp_on= !getenv("SWR_NO_TEX_SPARES") && (intel || getenv("SWR_TEX_SPARES")); }
    if(g_ts_on) map_new(&g_ts,TS_SEG*TS_N); }
  spare_step();
  if(!g_va_on) return;
  int spare=0;   /* an empty block in reserve once the current one is half full */
  for(int i=0;i<VA_MAX;i++){ MapBuf* b=&g_va[i]; if(i==g_va_cur || !b->state) continue; if(b->state==1){ spare=1; continue; } if(!map_ready(b)) continue;
    if(b->head && !b->live){ if(!b->f) b->f=p_fs(GL_SYNC_GPU_COMMANDS_COMPLETE,0); else if(map_idle(b)) b->head=0; }   /* nothing uses it any more: empty once the GPU is past it */
    if(!b->head) spare=1; }
  if(spare || (g_va_cur>=0 && g_va[g_va_cur].head<VA_BLK/2)) return;
  for(int i=0;i<VA_MAX;i++) if(!g_va[i].state){ map_new(&g_va[i],VA_BLK); return; } }
