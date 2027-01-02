/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* GL 4.3 renderer for the Maxwell command stream. Runs on its own thread like the real GPU: the game
   submits pushbuffers, we execute them and signal syncpoints. Textures, buffers and shaders are
   translated once and cached. */
#include "gpu.h"
#include <time.h>
#include <math.h>
#include <ctype.h>
#include "glfn.h"
#include "shader.h"
#include "aspect_window.h"
#include "fsr/fsr1_glsl.h"
#ifdef _WIN32
#include <io.h>   /* _chsize */
#include <windows.h>
#include <stdbool.h>
#include "renderdoc_app.h"
#endif

int g_gl=0;                     /* active renderer */
int gl_frontend_available;
static int g_gl_ready;
#include "glq.h"

/* GL calls in this file go through glq when it's on */
#define backend_gl_proc glq_proc
#define backend_gl_swap glq_swap
#define backend_gl_worker_current glq_worker_current

/* Object-name queries synchronously drain glq. Reserve names in batches so
   first-use texture/buffer setup can remain queued behind preceding work. */
/* a test switch asked for in a hot path: the environment is searched once (none of these changes while the game runs) */
static int env_on(int*v,const char*name){if(*v<0)*v=getenv(name)!=NULL;return *v;}
typedef void (APIENTRY*NameGenerator)(GLsizei,GLuint*);
typedef struct {GLuint ids[1024],next[1024];u32 left,used;volatile int asked;} NamePool;   /* next: the following batch, asked for ahead (vb_arena.h) */
static NamePool tex_names,buffer_names,fbo_names,vao_names,sampler_names;
static u64 name_allocations,name_batches,name_wait_ns;
static void name_pool_get(NamePool*pool,NameGenerator gen,GLsizei n,GLuint*out){
  if(n<=0){gen(n,out);return;}
  static int off=-1;if(env_on(&off,"SWR_NO_NAME_POOL")){u64 start=plat_ns();gen(n,out);name_wait_ns+=plat_ns()-start;name_batches++;name_allocations+=(u32)n;return;}
  for(GLsizei i=0;i<n;i++){if(!pool->left){u64 start=plat_ns();pool->used=1;
    if(pool->asked){while(__atomic_load_n(&pool->asked,__ATOMIC_ACQUIRE)!=2)glq_finish_all();memcpy(pool->ids,pool->next,sizeof pool->ids);pool->asked=0;}
    else gen(1024,pool->ids);name_wait_ns+=plat_ns()-start;name_batches++;pool->left=1024;}out[i]=pool->ids[--pool->left];name_allocations++;}
}
static void pooled_textures(GLsizei n,GLuint*out){name_pool_get(&tex_names,p_glGenTextures,n,out);}
static void pooled_buffers(GLsizei n,GLuint*out){name_pool_get(&buffer_names,p_glGenBuffers,n,out);}
static void pooled_fbos(GLsizei n,GLuint*out){name_pool_get(&fbo_names,p_glGenFramebuffers,n,out);}
static void pooled_vaos(GLsizei n,GLuint*out){name_pool_get(&vao_names,p_glGenVertexArrays,n,out);}
static u64 sampler_query_ns,sampler_query_calls;
static void pooled_samplers(GLsizei n,GLuint*out){static int off=-1;u64 start=plat_ns();if(env_on(&off,"SWR_NO_SAMPLER_POOL"))p_glGenSamplers(n,out);else name_pool_get(&sampler_names,p_glGenSamplers,n,out);sampler_query_ns+=plat_ns()-start;sampler_query_calls++;}
static u32 g_tex_dels;   /* textures deleted so far (fb_set) */
static void counted_tex_delete(GLsizei n,const GLuint*t){ g_tex_dels++; glDeleteTextures(n,t); }
#undef glDeleteTextures
#define glDeleteTextures counted_tex_delete
#undef glGenTextures
#undef glGenBuffers
#undef glGenFramebuffers
#undef glGenVertexArrays
#undef glGenSamplers
#define glGenTextures pooled_textures
#define glGenBuffers pooled_buffers
#define glGenFramebuffers pooled_fbos
#define glGenVertexArrays pooled_vaos
#define glGenSamplers pooled_samplers

static GLenum g_e0=GL_R11F_G11F_B10F;   /* the lit scene's R11G11B10F; SWR_GL_E0_16F (AMD test, issue #12): RGBA16F */
extern int backend_gl_create(void); extern void* backend_gl_proc(const char*); extern void backend_gl_swap(void); extern void backend_window_size(int*,int*);
u64 g_draws;
static __thread int t_gpu_thread;   /* GL context owner */
static void cs_complete(int wait); static void cs_kick_async(void); static int cs_inflight(void); static void cs_submit_done(u32 id, u32 n);
int g_diag_draws; static u64 g_gpu_busy; static u64 st_tex_ok, st_tex_null, st_tex_mismatch, st_tex_rt;

u64 gpu_busy_ns(void){ return __atomic_load_n(&g_gpu_busy,__ATOMIC_RELAXED); }
extern u32 g_submit_epoch;
static u64 st_compiling, st_cb_skip, st_cb_bytes, st_vb_hashed, st_vb_up, st_tex_up; static u64 st_noshader, st_shfail, st_noprog, st_nort, st_drawn, st_clears, st_pres_rt, st_pres_cpu, st_shaders;
extern int g_opt_res;
static float g_scale=1.0f;       /* internal res scale, 0.25..4 */
static u32 SC(u32 v){ u32 r=(u32)(v*g_scale+0.5f); return r? r : 1; }
/* Render targets of 480x270 and under (the game's glow chain, 320x180 in Dread) stay at the guest size above 1x: their
   passes take taps a fixed guest texel apart, which on a scaled target land on the wrong pixels (the plaid around sparks,
   owner's screenshots 2026-11-01). At their own size those taps are exact, and the GPU does less. SWR_SCALE_SMALL_RT=1 = old */
/* Shadow maps ([Graphics] shadow_resolution 1/2/4): Dread draws its shadows into square depth targets (512x512 and
   2048x2048, depth-only passes; SWR_TRACE_RT=1 lists them). Square targets from 512 up get the resolution scale times
   that factor, at most 8192 px. By size, so a depth target and a color target of the same size stay matched */
extern int g_opt_shadow_res, g_opt_bloom_hq;
/* FSR ([Graphics] upscaler, further down): the render targets of the 3D picture are drawn at the resolution scale times
   g_lo; 1 = off. Shadow maps go down with it, but not below their scale at resolution 1 */
int g_opt_upscaler;                /* 0 off, 1 FSR 1, 2 FSR 3, 3 DLSS (2 and 3: Native Vulkan; FSR 1 here) */
float g_opt_upscale=1.5f;          /* output size / render size: 1.3, 1.5, 1.7, 2; 1 = native, FSR 3 and DLSS only (anti-aliasing) */
static float g_lo=1.0f;
static float rt_sf_l(u32 w, u32 h, float sc, float lo){ static int old=-1; if(old<0) old=getenv("SWR_SCALE_SMALL_RT")!=NULL;
  if(!old && sc>1.0f && w<=480 && h<=270) return 1.0f;
  if(lo<1.0f && w==h && w>=512){ float m= sc<1.0f? sc : 1.0f; sc= sc*lo>m? sc*lo : m; }
  if(w==h && w>=512 && g_opt_shadow_res>1){ float m=sc*(float)g_opt_shadow_res; if(w*m>8192.0f) m=8192.0f/(float)w; return m>sc? m : sc; }
  return sc; }
static float rt_sf(u32 w, u32 h){ return rt_sf_l(w,h,g_scale,g_lo); }
static u32 SF(u32 v, u32 w, u32 h){ u32 r=(u32)(v*rt_sf(w,h)+0.5f); return r? r : 1; }
/* the same for a render target (Tex): one of the 3D picture's (lo) is at the render size */
#define TSF_(t,sc,l) ((t)->lo? (sc)*(l) : rt_sf_l((t)->w,(t)->h,sc,l))
#define TSF(t) TSF_(t,g_scale,g_lo)
#define SFT(v,t) sf_px(v,TSF(t))
static u32 sf_px(u32 v, float f){ u32 r=(u32)(v*f+0.5f); return r? r : 1; }
#define RW(t) SFT((t)->w,t)
#define RH(t) SFT((t)->h,t)
static float g_ds=1.0f;   /* the scale of what is being drawn into */
static u32 g_last_cw, g_last_ch;   /* last color target size, used to spot shadow passes */
static float fabsf_(float x){ return x<0? -x : x; }
u32 fmt_bpp_2d(u32 f);

/* ============================================================ work queue */
enum { WK_SUBMIT, WK_PRESENT_CPU, WK_PRESENT_ADDR, WK_SHOT, WK_SYNC, WK_DUMP };
typedef struct { int kind; u64* ent; u32 n, syncpt, incs; u32* px; int w,h; u64 addr; u32 fmt; PCond* done_cv; volatile int* done; char* path /* WK_SHOT: a malloc'd copy, or NULL */; u64 result; u64 sub_ns,queued_ns; } Work;
#define QN 1024
static int trace_work_enabled;
static Work q[QN]; static int qh, qt; static PMutex g_ql; static PCond g_qcv, g_qspace;
static PCond g_frame_consumed_cv;

static void q_push(Work* w){
  if(trace_work_enabled)w->queued_ns=plat_ns();
  pm_lock(&g_ql); while(((qh+1)%QN)==qt) pc_wait(&g_qspace,&g_ql,1000000); q[qh]=*w; qh=(qh+1)%QN; pc_signal(&g_qcv); pm_unlock(&g_ql); }

static int q_pop(Work* w, i64 timeout){
  pm_lock(&g_ql); if(qh==qt) pc_wait(&g_qcv,&g_ql,timeout); if(qh==qt){ pm_unlock(&g_ql); return 0; }
  *w=q[qt]; qt=(qt+1)%QN; pc_signal(&g_qspace); pm_unlock(&g_ql); return 1; }

/* ============================================================ GL helpers */
static GLuint compile(GLenum type, const char* src, char* err, int errn){
  GLuint s=glCreateShader(type); glShaderSource(s,1,&src,NULL); glCompileShader(s); GLint ok=0; glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
  if(!ok){ if(err) glGetShaderInfoLog(s,errn,NULL,err); glDeleteShader(s); return 0; } return s; }

static GLuint link2(GLuint a, GLuint b, GLuint c3){
  GLuint p=glCreateProgram(); if(a) glAttachShader(p,a); if(b) glAttachShader(p,b); if(c3) glAttachShader(p,c3); glLinkProgram(p);
  GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok); if(!ok){ char log[2048]; glGetProgramInfoLog(p,2048,NULL,log); WARN("GL link: %s\n",log); return 0; } return p; }

/* DLAA (dlss=1): vertex shaders expose gl_Position to transform feedback (buffer 0, 16 bytes a vertex), so the scene's
   depth-prepass draws can be captured and replayed for motion vectors. Only with DLAA on: the default build's shader
   text, and so its cached binaries, stay as they were (the binary cache is keyed by the text). TAA uses the camera's
   motion only (dlg_mv_pass) and needs none of this */
extern int snxvk_dlss_mode; extern int g_opt_taa; extern int g_gles;
static int taa_draw_mv(void){ static int v=-1; if(v<0) v= getenv("SWR_TAA_DRAWMV")? atoi(getenv("SWR_TAA_DRAWMV")) : 0; return v; }   /* tests: TAA with the per-draw motion too */
static char* dlg_vs_xfb(char* src){
  static const char* decl="out gl_PerVertex { invariant vec4 gl_Position; float gl_PointSize; float gl_ClipDistance[8];";
  int want= snxvk_dlss_mode>0 || (g_opt_taa!=0 && taa_draw_mv());
  if(!want || g_gles || !src) return src;
  char* d=strstr(src,decl); char* nl=strchr(src,'\n'); if(!d || !nl || nl>d) return src;
  /* the position alone, 16 bytes a vertex, through its own output written at the end of main: capturing the gl_PerVertex
     block (52 bytes with explicit offsets; NVIDIA took 44 when only gl_Position had one) made the depth prepass 1.6 ms
     slower at 2.2x (MEASURED: 240 FPS locked without TAA, 200-205 with). The block itself stays as the translator wrote it */
  static const char* ext="#extension GL_ARB_enhanced_layouts : require\nlayout(xfb_buffer=0, xfb_offset=0, xfb_stride=16) out vec4 swr_xfb_pos;\n#define main swr_vs_main\n";
  static const char* tail="\n#undef main\nvoid main(){ swr_vs_main(); swr_xfb_pos=gl_Position; }\n";
  (void)d; size_t n=strlen(src)+strlen(ext)+strlen(tail)+1; char* o=malloc(n); if(!o) return src;
  size_t a=(size_t)(nl+1-src);
  memcpy(o,src,a); o[a]=0; strcat(o,ext); strcat(o,src+a); strcat(o,tail);
  free(src); return o; }

/* rough_ssr (off by default): the shaders that add the cube map's reflection to the ambient light write that part and its
   factor to targets 6 and 7 as well (ssr/ssr_gl.inc). The reflection is the one cube sample with a roughness level; the light is
   output 4 in the G-buffer materials, 0 in the deferred pass. Off = the shader text, and so the caches, as they were */
#include "ssr/ssr.h"
extern int g_opt_ssr;
static char* sr_fs_spec(char* src){
  if(!ssr_started() || g_gles || !src || !strstr(src,"samplerCube") || (strstr(src,"out vec4 frag_color1;") && !strstr(src,"out vec4 frag_color4;"))) return src;   /* two outputs: drawn into the lit scene, never the ambient light */
  char *at=NULL, *en=NULL; int n=0;
  for(char* q=src;(q=strstr(q,"textureLod(tex"))!=NULL;q+=10){ int i=atoi(q+14); char nm[40]; snprintf(nm,sizeof nm,"samplerCube S4_tex%d;",i); if(!strstr(src,nm)) continue;
    char* e=strstr(q,");\n"); if(!e || (e-q>5 && !memcmp(e-5,", 0.0",5))) continue; at=q; en=e+1; n++; }
  char* nl=strchr(src,'\n'); if(n!=1 || !nl || at<nl) return src;
  static const char* ext="layout(location=6) out vec4 swr_s6; layout(location=7) out vec4 swr_s7; vec2 swr_spk=vec2(1.0,0.0);\nvec4 swr_spc(vec4 c){ return vec4(c.rgb*swr_spk.x+swr_spk.y,c.a); }\n#define main swr_fs_main\n";
  const char* o= strstr(src,"out vec4 frag_color4;")? "frag_color4" : "frag_color0"; char tail[600];
  snprintf(tail,sizeof tail,"\n#undef main\nvoid main(){ swr_spk=vec2(0.0); swr_fs_main(); vec3 a=%s.rgb; swr_spk=vec2(0.0,1.0); swr_fs_main(); vec3 b=%s.rgb; swr_spk=vec2(1.0,0.0); swr_fs_main(); swr_s6=vec4(max(%s.rgb-a,vec3(0.0)),1.0); swr_s7=vec4(max(b-a,vec3(0.0)),1.0); }\n",o,o,o);
  size_t L=strlen(src)+strlen(ext)+strlen(tail)+16; char* r=malloc(L); if(!r) return src; size_t h=(size_t)(nl+1-src), a=(size_t)(at-src), b=(size_t)(en-src);
  snprintf(r,L,"%.*s%s%.*sswr_spc(%.*s)%s%s",(int)h,src,ext,(int)(a-h),src+h,(int)(b-a),src+a,src+b,tail); free(src); return r; }
/* its targets and state (ssr/ssr_gl.inc) */
static struct { GLuint p[8], smp[2], vao, fbo, s[2], hist, rad, r[2], d, add, cal; GLint u[8]; u32 w, h, lv, sw, sh; u64 amb, rgh; int age, captured, ran, over, drawn, calok; float cam[32]; } g_sr;

/* ============================================================ formats */
typedef struct { GLenum ifmt, fmt, type; u8 bpp, bw, bh, compressed, depth, is_int, astc, dec; } GlFmt;
/* GLES: anything the hw can't sample gets decoded on the CPU */
int g_gles; static int g_has_astc, g_has_s3tc, g_has_rgtc, g_has_bptc;
extern int swr_bc_decode(int kind, const u8* src, u32 w, u32 h, u32* out);

static GlFmt F(GLenum i, GLenum f, GLenum t, int bpp){ GlFmt r={i,f,t,(u8)bpp,1,1,0,0,0,0,0}; r.is_int=(f==GL_RGBA_INTEGER||f==GL_RG_INTEGER||f==GL_RED_INTEGER); return r; }

static GlFmt FC(GLenum i, int bpp){ GlFmt r={i,0,0,(u8)bpp,4,4,1,0,0,0,0}; return r; }

static GlFmt FASTC(int bw, int bh){ GlFmt r={GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE,16,(u8)bw,(u8)bh,1,0,0,1,0}; return r; }

static GlFmt FD(GLenum i, GLenum f, GLenum t, int bpp){ GlFmt r={i,f,t,(u8)bpp,1,1,0,1,0,0,0}; return r; }

/* TIC: format, type of the first component, sRGB */
static GlFmt tic_format(u32 w0, int srgb){
  u32 f=w0&0x7F, ct=(w0>>7)&7;
  int flt= ct==7, sn= ct==1, ui= ct==4, si= ct==3;
  GlFmt r;
  switch(f){
    case 0x01: r= flt? F(GL_RGBA32F,GL_RGBA,GL_FLOAT,16) : ui? F(GL_RGBA32UI,GL_RGBA_INTEGER,GL_UNSIGNED_INT,16) : F(GL_RGBA32I,GL_RGBA_INTEGER,GL_INT,16); break;
    case 0x02: r= F(GL_RGB32F,GL_RGB,GL_FLOAT,12); break;
    case 0x03: r= flt? F(GL_RGBA16F,GL_RGBA,GL_HALF_FLOAT,8) : sn? F(GL_RGBA16_SNORM,GL_RGBA,GL_SHORT,8) : ui? F(GL_RGBA16UI,GL_RGBA_INTEGER,GL_UNSIGNED_SHORT,8) : si? F(GL_RGBA16I,GL_RGBA_INTEGER,GL_SHORT,8) : F(GL_RGBA16,GL_RGBA,GL_UNSIGNED_SHORT,8); break;
    case 0x04: r= flt? F(GL_RG32F,GL_RG,GL_FLOAT,8) : ui? F(GL_RG32UI,GL_RG_INTEGER,GL_UNSIGNED_INT,8) : F(GL_RG32I,GL_RG_INTEGER,GL_INT,8); break;
    case 0x07: case 0x08: r= sn? F(GL_RGBA8_SNORM,GL_RGBA,GL_BYTE,4) : ui? F(GL_RGBA8UI,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,4) : si? F(GL_RGBA8I,GL_RGBA_INTEGER,GL_BYTE,4) : F(srgb? GL_SRGB8_ALPHA8 : GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE,4); break;
    case 0x09: r= ui? F(GL_RGB10_A2UI,GL_RGBA_INTEGER,GL_UNSIGNED_INT_2_10_10_10_REV,4) : F(GL_RGB10_A2,GL_RGBA,GL_UNSIGNED_INT_2_10_10_10_REV,4); break;
    case 0x0C: r= flt? F(GL_RG16F,GL_RG,GL_HALF_FLOAT,4) : sn? F(GL_RG16_SNORM,GL_RG,GL_SHORT,4) : ui? F(GL_RG16UI,GL_RG_INTEGER,GL_UNSIGNED_SHORT,4) : si? F(GL_RG16I,GL_RG_INTEGER,GL_SHORT,4) : F(GL_RG16,GL_RG,GL_UNSIGNED_SHORT,4); break;
    case 0x0F: r= flt? F(GL_R32F,GL_RED,GL_FLOAT,4) : ui? F(GL_R32UI,GL_RED_INTEGER,GL_UNSIGNED_INT,4) : F(GL_R32I,GL_RED_INTEGER,GL_INT,4); break;
    case 0x12: r= F(GL_RGBA4,GL_RGBA,GL_UNSIGNED_SHORT_4_4_4_4_REV,2); break;
    case 0x13: case 0x14: r= F(GL_RGB5_A1,GL_RGBA,GL_UNSIGNED_SHORT_1_5_5_5_REV,2); break;
    case 0x15: r= F(GL_RGB565,GL_RGB,GL_UNSIGNED_SHORT_5_6_5_REV,2); break;
    case 0x16: r= F(GL_RGB565,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,2); break;
    case 0x18: r= sn? F(GL_RG8_SNORM,GL_RG,GL_BYTE,2) : ui? F(GL_RG8UI,GL_RG_INTEGER,GL_UNSIGNED_BYTE,2) : si? F(GL_RG8I,GL_RG_INTEGER,GL_BYTE,2) : F(GL_RG8,GL_RG,GL_UNSIGNED_BYTE,2); break;
    case 0x1B: r= flt? F(GL_R16F,GL_RED,GL_HALF_FLOAT,2) : sn? F(GL_R16_SNORM,GL_RED,GL_SHORT,2) : ui? F(GL_R16UI,GL_RED_INTEGER,GL_UNSIGNED_SHORT,2) : si? F(GL_R16I,GL_RED_INTEGER,GL_SHORT,2) : F(GL_R16,GL_RED,GL_UNSIGNED_SHORT,2); break;
    case 0x1D: case 0x1C: r= sn? F(GL_R8_SNORM,GL_RED,GL_BYTE,1) : ui? F(GL_R8UI,GL_RED_INTEGER,GL_UNSIGNED_BYTE,1) : si? F(GL_R8I,GL_RED_INTEGER,GL_BYTE,1) : F(GL_R8,GL_RED,GL_UNSIGNED_BYTE,1); break;
    case 0x20: r= F(GL_RGB9_E5,GL_RGB,GL_UNSIGNED_INT_5_9_9_9_REV,4); break;
    case 0x21: r= F(g_e0,GL_RGB,GL_UNSIGNED_INT_10F_11F_11F_REV,4); break;
    case 0x24: r= FC(srgb? 0x8C4D : 0x83F1,8); break;
    case 0x25: r= FC(srgb? 0x8C4E : 0x83F2,16); break;
    case 0x26: r= FC(srgb? 0x8C4F : 0x83F3,16); break;
    case 0x27: r= FC(sn? 0x8DBC : 0x8DBB,8); break;
    case 0x28: r= FC(sn? 0x8DBE : 0x8DBD,16); break;
    case 0x17: r= FC(srgb? 0x8E8D : 0x8E8C,16); break;
    case 0x10: r= FC(0x8E8E,16); break;
    case 0x11: r= FC(0x8E8F,16); break;
    case 0x40: r=FASTC(4,4); break; case 0x50: r=FASTC(5,4); break; case 0x41: r=FASTC(5,5); break; case 0x51: r=FASTC(6,5); break;
    case 0x42: r=FASTC(6,6); break; case 0x55: r=FASTC(8,5); break; case 0x52: r=FASTC(8,6); break; case 0x44: r=FASTC(8,8); break;
    case 0x56: r=FASTC(10,5); break; case 0x57: r=FASTC(10,6); break; case 0x53: r=FASTC(10,8); break; case 0x45: r=FASTC(10,10); break;
    case 0x54: r=FASTC(12,10); break; case 0x46: r=FASTC(12,12); break;
    case 0x29: case 0x2A: case 0x2B: r= FD(GL_DEPTH24_STENCIL8,GL_DEPTH_STENCIL,GL_UNSIGNED_INT_24_8,4); break;
    case 0x2F: r= FD(GL_DEPTH_COMPONENT32F,GL_DEPTH_COMPONENT,GL_FLOAT,4); break;
    case 0x30: r= FD(GL_DEPTH32F_STENCIL8,GL_DEPTH_STENCIL,GL_FLOAT_32_UNSIGNED_INT_24_8_REV,8); break;   /* ZF32_X24S8 */
    case 0x3A: r= FD(GL_DEPTH_COMPONENT16,GL_DEPTH_COMPONENT,GL_UNSIGNED_SHORT,2); break;
    case 0x19: r= FD(GL_DEPTH32F_STENCIL8,GL_DEPTH_STENCIL,GL_FLOAT_32_UNSIGNED_INT_24_8_REV,8); break;
    default: r= F(GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE,4); r.bpp=0; { static u32 said[4]; int k; for(k=0;k<4&&said[k]!=f+1;k++); if(k==4){ for(k=0;k<4&&said[k];k++); if(k<4){ said[k]=f+1; WARN("gpu: unsupported texture format %x (ignored)\n",f); } } } break;
  }
  if(r.astc && srgb) r.ifmt=GL_SRGB8_ALPHA8;
  if(g_gles){
    int bc= f==0x24? 2 : f==0x25? 3 : f==0x26? 4 : f==0x27? 5 : f==0x28? 6 : f==0x17? 7 : (f==0x10||f==0x11)? 8 : 0;
    int native= (bc>=2&&bc<=4&&g_has_s3tc) || ((bc==5||bc==6)&&g_has_rgtc) || (bc>=7&&g_has_bptc);
    if(bc && !native){ r.dec=(u8)bc; r.ifmt= srgb? GL_SRGB8_ALPHA8 : GL_RGBA8; r.fmt=GL_RGBA; r.type=GL_UNSIGNED_BYTE; }
    /* GLES has no REV 16-bit packed formats, expand to RGBA8 */
    if(f==0x12||f==0x13||f==0x14||f==0x15){ r.dec= f==0x12? 10 : f==0x15? 12 : 11; r.ifmt=GL_RGBA8; r.fmt=GL_RGBA; r.type=GL_UNSIGNED_BYTE; }
    /* native ASTC on Mali/Adreno, upload compressed with all mips */
    if(r.astc && g_has_astc){ static const u8 bwh[14][2]={{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
      for(int k=0;k<14;k++) if(bwh[k][0]==r.bw && bwh[k][1]==r.bh){ r.ifmt=(srgb? 0x93D0 : 0x93B0)+k; r.astc=0; break; } }
  }
  /* desktop with hw ASTC (Intel Gen9-11 etc): upload compressed too */
  static int cpu_astc=-1;
  if(!g_gles && r.astc && g_has_astc && !env_on(&cpu_astc,"SWR_ASTC_CPU")){ static const u8 bwh[14][2]={{4,4},{5,4},{5,5},{6,5},{6,6},{8,5},{8,6},{8,8},{10,5},{10,6},{10,8},{10,10},{12,10},{12,12}};
    for(int k=0;k<14;k++) if(bwh[k][0]==r.bw && bwh[k][1]==r.bh){ r.ifmt=(srgb? 0x93D0 : 0x93B0)+k; r.astc=0; break; } }
  r.is_int= (r.fmt==GL_RGBA_INTEGER||r.fmt==GL_RG_INTEGER||r.fmt==GL_RED_INTEGER);
  return r; }
/* SNORM color targets aren't required to be renderable in GL. If the driver gets them wrong (see
   gl_selftest) store them as half float; transfers still convert to/from the guest's snorm data */
static int g_snorm_fb;

static GlFmt rt_format(u32 f){
  switch(f){
    case 0xC0: return F(GL_RGBA32F,GL_RGBA,GL_FLOAT,16);
    case 0xC2: return F(GL_RGBA32UI,GL_RGBA_INTEGER,GL_UNSIGNED_INT,16);
    case 0xC6: return F(GL_RGBA16,GL_RGBA,GL_UNSIGNED_SHORT,8);
    case 0xC7: return F(g_snorm_fb? GL_RGBA16F : GL_RGBA16_SNORM,GL_RGBA,GL_SHORT,8);
    case 0xCA: case 0xCE: return F(GL_RGBA16F,GL_RGBA,GL_HALF_FLOAT,8);
    case 0xCB: return F(GL_RG32F,GL_RG,GL_FLOAT,8);
    case 0xCD: return F(GL_RG32UI,GL_RG_INTEGER,GL_UNSIGNED_INT,8);
    case 0xCF: case 0xD5: return F(GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE,4);
    case 0xD0: case 0xD6: return F(GL_SRGB8_ALPHA8,GL_RGBA,GL_UNSIGNED_BYTE,4);
    case 0xD1: return F(GL_RGB10_A2,GL_RGBA,GL_UNSIGNED_INT_2_10_10_10_REV,4);
    case 0xD7: return F(g_snorm_fb? GL_RGBA16F : GL_RGBA8_SNORM,GL_RGBA,GL_BYTE,4);
    case 0xD9: return F(GL_RGBA8UI,GL_RGBA_INTEGER,GL_UNSIGNED_BYTE,4);
    case 0xDA: return F(GL_RG16,GL_RG,GL_UNSIGNED_SHORT,4);
    case 0xDB: return F(g_snorm_fb? GL_RG16F : GL_RG16_SNORM,GL_RG,GL_SHORT,4);
    case 0xDE: return F(GL_RG16F,GL_RG,GL_HALF_FLOAT,4);
    case 0xE0: return F(g_e0,GL_RGB,GL_UNSIGNED_INT_10F_11F_11F_REV,4);
    case 0xE4: return F(GL_R32UI,GL_RED_INTEGER,GL_UNSIGNED_INT,4);
    case 0xE5: return F(GL_R32F,GL_RED,GL_FLOAT,4);
    case 0xE8: return F(GL_RGB565,GL_RGB,GL_UNSIGNED_SHORT_5_6_5,2);
    case 0xE9: return F(GL_RGB5_A1,GL_RGBA,GL_UNSIGNED_SHORT_1_5_5_5_REV,2);
    case 0xEA: return F(GL_RG8,GL_RG,GL_UNSIGNED_BYTE,2);
    case 0xEB: return F(g_snorm_fb? GL_RG16F : GL_RG8_SNORM,GL_RG,GL_BYTE,2);
    case 0xEE: return F(GL_R16,GL_RED,GL_UNSIGNED_SHORT,2);
    case 0xF1: return F(GL_R16UI,GL_RED_INTEGER,GL_UNSIGNED_SHORT,2);
    case 0xF2: return F(GL_R16F,GL_RED,GL_HALF_FLOAT,2);
    case 0xF3: return F(GL_R8,GL_RED,GL_UNSIGNED_BYTE,1);
    case 0xF6: return F(GL_R8UI,GL_RED_INTEGER,GL_UNSIGNED_BYTE,1);
    /* depth */
    case 0x0A: return FD(GL_DEPTH_COMPONENT32F,GL_DEPTH_COMPONENT,GL_FLOAT,4);
    case 0x13: return FD(GL_DEPTH_COMPONENT16,GL_DEPTH_COMPONENT,GL_UNSIGNED_SHORT,2);
    case 0x14: case 0x15: case 0x16: case 0x18: return FD(GL_DEPTH24_STENCIL8,GL_DEPTH_STENCIL,GL_UNSIGNED_INT_24_8,4);
    case 0x19: return FD(GL_DEPTH32F_STENCIL8,GL_DEPTH_STENCIL,GL_FLOAT_32_UNSIGNED_INT_24_8_REV,8);
  }
  WARN("gpu: unsupported render target format %x\n",f);
  return F(GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE,4); }

/* ============================================================ texture cache */
typedef struct Tex {
  u64 gva; u32 w, h, d, levels, target; u32 fkey; GlFmt f;
  u32 bl, bh, bd, pitch; u64 size;
  GLuint id; u64 hash; int is_rt, gpu_written; u32 frame_checked, last_used; GLint swz[4]; u64 tr_last; u32 stable, next_check; u64 video_gen; GLuint view; GLenum view_target; GLint vswz[4]; u32 wgen, crop_gen; struct Tex* crop; struct Tex* lay; struct Tex* vol; int skipclr, zero3d, shtrace, lo; GLuint up; u32 up_w, up_h, up_wgen; u64 alias; u64 shash; u32 tfull;
  GLuint pre; u32 pre_wgen, pre_w, pre_h; int pre_lv;   /* box-averaged copy for downsampling reads at a high resolution scale */
  GLuint pre1; u32 pre1_wgen; float pre1_scale;   /* the same at the guest size, for scales that are not a power of 2 */
  struct Tex* next;
} Tex;
#define TEXH 4096
static Tex* texh[TEXH]; static u32 g_frame;

static u32 hkey(u64 a){ return (u32)((a>>8)^(a>>20))&(TEXH-1); }
/* GPU thread time per category, for performance.txt */
enum { TM_SH, TM_SHREADY, TM_STATE, TM_TEX, TM_BUF, TM_DRAW, TM_SWAP, TM_CB, TM_GB, TM_N };
static u64 g_tm[TM_N], g_tmp[TM_N]; static u64 st_sh_new;
/* one call in 16 is timed, the clock being 0.7 ms of a frame of 1,900 draws (Deck, Corpius death scene) */
static u32 g_tm_n;
#define TM(k_,code_) do{ if(++g_tm_n&15){ code_; } else { u64 t_=plat_ns(); code_; g_tm[k_]+=(plat_ns()-t_)*16; } }while(0)

static int trace_cube(void){ static int v=-1; return env_on(&v,"SWR_TRACE_CUBE"); }
/* full size of a bl texture, all layers and mips */
static u64 bl_level_size(u32 w, u32 h, u32 d, const GlFmt* f, u32 bh, u32 bd, u32 level, u32* out_bh){
  u32 lw=w>>level, lh=h>>level, ld=d>>level; if(!lw) lw=1; if(!lh) lh=1; if(!ld) ld=1;
  u32 tw=(lw+f->bw-1)/f->bw, th=(lh+f->bh-1)/f->bh; u32 rowb=tw*f->bpp;
  u32 gx=(rowb+63)/64, gy=(th+7)/8;
  u32 b=bh; while(b>0 && gy<=(1u<<(b-1))) b--;
  u32 bdd=bd; while(bdd>0 && ld<=(1u<<(bdd-1))) bdd--;
  if(out_bh) *out_bh=b;
  u64 gys=((gy+(1u<<b)-1)>>b)<<b; u64 lds=((ld+(1u<<bdd)-1)>>bdd)<<bdd;
  return (u64)gx*gys*lds*512; }
extern void astc_decode_image(const u8* src, u32 w, u32 h, u32 bw, u32 bh, u8* dst);

/* hack for SMO's Cap Kingdom sea: the VS offsets the surface by (h-0.5)*k using an R16F heightmap that's
   still all zeros at this point (haven't found what writes it). zeros push the sea up into the sky, 0.5 is
   neutral. only applied while the memory really is all zero */
static void mb_reset(void);

static int tex_zero_height_fix(Tex* t){
  static int off=-1; if(off<0) off=getenv("SWR_NO_SEA_FIX")!=NULL; if(off) return 0;
  if((t->fkey&0x7FFFF)!=0x7ff9b || t->is_rt || t->target!=GL_TEXTURE_2D || t->levels<6 || t->w!=t->h || t->w<256 || (t->w&(t->w-1)) || !t->size) return 0;
  const u8* p=gmem_ptr(t->gva,t->size); if(!p) return 0;
  const u64* q=(const u64*)p; for(u64 k=0;k<t->size/8;k++) if(q[k]) return 0;
  u16* half=malloc((size_t)t->w*t->h*2); if(!half) return 0; for(u64 k=0;k<(u64)t->w*t->h;k++) half[k]=0x3800;
  glBindTexture(GL_TEXTURE_2D,t->id); glPixelStorei(GL_UNPACK_ALIGNMENT,1); glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
  for(u32 l=0;l<t->levels;l++){ u32 lw=t->w>>l, lh=t->h>>l; if(!lw) lw=1; if(!lh) lh=1; glTexSubImage2D(GL_TEXTURE_2D,l,0,0,lw,lh,GL_RED,GL_HALF_FLOAT,half); }
  free(half); mb_reset();
  { static int said; if(said<8){ said++; LOG("gpu: R16F heightmap %ux%u at %llx is all zero: filled with neutral height 0.5 (sea workaround, SWR_NO_SEA_FIX=1 disables)\n",t->w,t->h,(unsigned long long)t->gva); } }
  return 1; }

/* Render-thread scratch storage. Queued GL uploads copy client data before
   returning; direct GL uploads consume it before returning. Oversize requests
   stay temporary so a rare huge texture does not permanently retain memory. */
typedef struct {u8*data;u64 capacity;} UploadScratch;
static UploadScratch upload_linear,upload_source,upload_decoded;
static u64 upload_allocations;
static u8* upload_buffer(UploadScratch*b,u64 n){
  if(!n)n=1;
  static int off=-1;
  if(n>16ull*1024*1024 || env_on(&off,"SWR_NO_UPLOAD_SCRATCH")){upload_allocations++;return malloc((size_t)n);}
  if(n>b->capacity){u8*p=realloc(b->data,(size_t)n);upload_allocations++;if(!p)return NULL;b->data=p;b->capacity=n;}
  return b->data;
}
static void upload_release(UploadScratch*b,u8*p){if(p!=b->data)free(p);}

/* ---- parallel for (from SwitchRecomp v185): texture loads are deswizzled by row ranges over the CPU cores.
   one job per call; a thread only takes the job under the lock while it is published, and the caller waits
   for every thread that took it, so a late thread never touches the next job. ini texture_threads: 0 = auto
   (cores-1, at most 7 helpers), 1 = off (the old single-thread unpack), N = N threads. SWR_DECODE_THREADS
   overrides for tests */
typedef void (*PfFn)(void* c, u32 a, u32 b);
typedef struct { PfFn fn; void* ctx; u32 n, ch, refs; volatile u32 next; } PfJob;
static struct { PMutex lk; PCond cv, dn; PfJob* job; u32 gen; int nth, init; } g_pf;
static void pf_work(PfJob* j){ for(;;){ u32 a=__atomic_fetch_add(&j->next,j->ch,__ATOMIC_ACQ_REL); if(a>=j->n) break; u32 b=a+j->ch; if(b>j->n) b=j->n; j->fn(j->ctx,a,b); } }
static void pf_thread(void* arg){ (void)arg; u32 seen=0;
  for(;;){ pm_lock(&g_pf.lk); while(g_pf.gen==seen) pc_wait(&g_pf.cv,&g_pf.lk,1000000000ll);
    seen=g_pf.gen; PfJob* j=g_pf.job; if(!j){ pm_unlock(&g_pf.lk); continue; } j->refs++; pm_unlock(&g_pf.lk);
    pf_work(j);
    pm_lock(&g_pf.lk); if(!--j->refs) pc_broadcast(&g_pf.dn); pm_unlock(&g_pf.lk); } }
static void pf_run(PfFn fn, void* ctx, u32 n, u32 min_par){
  if(!g_pf.init){ g_pf.init=1; pm_init(&g_pf.lk); pc_init(&g_pf.cv); pc_init(&g_pf.dn);
    extern int plat_ncpu(void); extern int g_opt_tex_threads; int nc=plat_ncpu(); g_pf.nth= nc>1? nc-1 : 0; if(g_pf.nth>7) g_pf.nth=7;
    if(g_opt_tex_threads>0) g_pf.nth=g_opt_tex_threads-1;
    const char* e=getenv("SWR_DECODE_THREADS"); if(e) g_pf.nth=atoi(e)-1;
    if(g_pf.nth<0) g_pf.nth=0; if(g_pf.nth>15) g_pf.nth=15;
    int ok=0; for(int i=0;i<g_pf.nth;i++) if(!plat_thread(pf_thread,NULL,1u<<20)) ok++; g_pf.nth=ok;
    LOG("textures: %d thread(s) deswizzle texture loads\n",g_pf.nth+1); }
  if(!g_pf.nth || n<min_par){ fn(ctx,0,n); return; }
  PfJob j; j.fn=fn; j.ctx=ctx; j.n=n; j.ch=n/((u32)(g_pf.nth+1)*4); if(!j.ch) j.ch=1; j.refs=0; j.next=0;
  pm_lock(&g_pf.lk); g_pf.job=&j; g_pf.gen++; pc_broadcast(&g_pf.cv); pm_unlock(&g_pf.lk);
  pf_work(&j);
  pm_lock(&g_pf.lk); g_pf.job=NULL; while(j.refs) pc_wait(&g_pf.dn,&g_pf.lk,1000000000ll); pm_unlock(&g_pf.lk); }
typedef struct { u8* lin; const u8* src; u64 lsz; u32 rowb, th, lbh, lbd; } DsJob;
static void ds_rows(void* c, u32 a, u32 b){ DsJob* j=c; deswizzle_rows(j->lin,j->rowb,j->src,j->lsz,j->th,j->lbh,j->lbd,a,b); }

static u64 tex_stage_totals[5];
static u8* stage_get(u64 n, GLuint* id, u64* off);   /* vb_arena.h */
static GLuint spare_take(GLenum f, u32 w, u32 h, u32 l);
static int g_upload_direct=1;   /* SWR_UPLOAD_COPY=1 restores the scratch copy (A/B) */
static void tex_upload(Tex* t){ st_tex_up+=t->size; u64 upload_start=plat_ns(), upload_read_ns=0, upload_unpack_ns=0, upload_decode_ns=0, upload_driver_ns=0, upload_stage;
  if(tex_zero_height_fix(t)) return;
  { static int e=-1; if(e<0){ e=getenv("SWR_UPLOAD_COPY")!=NULL; if(e) g_upload_direct=0; } }
  const GlFmt* f=&t->f;
  u32 layers= t->target==GL_TEXTURE_3D? 1 : t->d;
  u32 depth3d= t->target==GL_TEXTURE_3D? t->d : 1;
  u64 layer_size=0; for(u32 l=0;l<t->levels;l++) layer_size+=bl_level_size(t->w,t->h,depth3d,f,t->bh,t->bd,l,NULL);
  if(t->bl && layers>1){ u64 al=512ull<<t->bh; layer_size=(layer_size+al-1)/al*al; }
  if(t->target==GL_TEXTURE_CUBE_MAP && trace_cube()) LOG("cube upload: %llx %ux%u levels %u layer size %llu bh %u bd %u\n",(unsigned long long)t->gva,t->w,t->h,t->levels,(unsigned long long)layer_size,t->bh,t->bd);
  glBindTexture(t->target,t->id);
  glPixelStorei(GL_UNPACK_ALIGNMENT,1); glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
  int was_zero3d= t->target==GL_TEXTURE_3D? t->zero3d : 0; (void)was_zero3d;
  if(t->target==GL_TEXTURE_3D) t->zero3d=1;
  for(u32 layer=0;layer<layers;layer++){
    u64 off=layer*layer_size;
    for(u32 l=0;l<t->levels;l++){
      u32 lw=t->w>>l, lh=t->h>>l, ld=depth3d>>l; if(!lw) lw=1; if(!lh) lh=1; if(!ld) ld=1;
      u32 tw=(lw+f->bw-1)/f->bw, th=(lh+f->bh-1)/f->bh; u32 rowb=tw*f->bpp; u32 lbh;
      u64 lsz= t->bl? bl_level_size(t->w,t->h,depth3d,f,t->bh,t->bd,l,&lbh) : (u64)t->pitch*th;
      u64 lin_size=(u64)rowb*th*ld; GLuint pbo=0; u64 pbo_off=0;
      u8* st= f->astc||f->dec? NULL : stage_get(lin_size,&pbo,&pbo_off);   /* unpacked straight into memory the driver reads (Intel) */
      u8* lin= st? st : upload_buffer(&upload_linear,lin_size);
      /* unpack straight from guest memory when the range is contiguous (it almost always is): this used to
         copy the whole level into a scratch buffer first, about a third of all upload time */
      u8* direct= g_upload_direct? gmem_ptr(t->gva+off,lsz) : NULL;
      u8* src= direct? direct : upload_buffer(&upload_source,lsz);
      if(!lin || !src){ if(!st) upload_release(&upload_linear,lin); if(!direct) upload_release(&upload_source,src); static int said; if(said<4){ said++; LOG("gpu: out of memory uploading texture %ux%ux%u (%llu MB): skipped\n",t->w,t->h,t->d,(unsigned long long)(lsz>>20)); } off+= t->bl? lsz : (u64)t->pitch*th; continue; }
      upload_stage=plat_ns(); if(!direct) gmem_read(t->gva+off,src,lsz); upload_read_ns+=plat_ns()-upload_stage;
      if(t->target==GL_TEXTURE_3D && t->zero3d){ for(u64 k=0;k<lsz;k++) if(src[k]){ t->zero3d=0; break; }
        if(!t->zero3d && was_zero3d){ static int said; if(said<16){ said++; LOG("gpu: 3D texture %ux%ux%u at %llx got its data in memory (frame %u)\n",t->w,t->h,t->d,(unsigned long long)t->gva,g_frame); } } }
      upload_stage=plat_ns();
      if(t->bl){ u32 lbd=t->bd; while(lbd>0 && ld<=(1u<<(lbd-1))) lbd--;   /* 3D: block depth (LUTs) */
        DsJob dj={lin,src,lsz,rowb,th,lbh,lbd}; pf_run(ds_rows,&dj,ld*th,(u32)((256u<<10)/(rowb? rowb : 1))); }   /* split when the level is 256 KB or more */
      else { for(u32 y=0;y<th;y++) memcpy(lin+(u64)y*rowb,src+(u64)y*t->pitch,rowb); }
      upload_unpack_ns+=plat_ns()-upload_stage; upload_stage=plat_ns();
      const u8* up=lin; u8* dec=NULL;
      if((f->astc||f->dec) && !(dec=upload_buffer(&upload_decoded,(u64)lw*lh*4+64))){ if(!st) upload_release(&upload_linear,lin); if(!direct) upload_release(&upload_source,src); off+= t->bl? lsz : (u64)t->pitch*th; continue; }
      if(f->astc){ astc_decode_image(lin,lw,lh,f->bw,f->bh,dec); up=dec; }
      else if(f->dec){ u32* o=(u32*)dec;
        if(f->dec<10){ swr_bc_decode(f->dec,lin,lw,lh,o); }
        else { const u16* q=(const u16*)lin; for(u32 y=0;y<lh;y++) for(u32 x=0;x<lw;x++){ u32 v=q[(size_t)y*(rowb/2)+x], rr,gg,bb,aa;
            if(f->dec==10){ rr=(v&15)*17; gg=((v>>4)&15)*17; bb=((v>>8)&15)*17; aa=((v>>12)&15)*17; }
            else if(f->dec==11){ rr=(v&31)*255/31; gg=((v>>5)&31)*255/31; bb=((v>>10)&31)*255/31; aa=(v>>15)? 255 : 0; }
            else { rr=(v&31)*255/31; gg=((v>>5)&63)*255/63; bb=((v>>11)&31)*255/31; aa=255; }
            o[(size_t)y*lw+x]=rr|(gg<<8)|(bb<<16)|(aa<<24); } }
        up=dec; }
      upload_decode_ns+=plat_ns()-upload_stage;
      { static int dmp=-1, nd; if(dmp<0) dmp=getenv("SWR_DUMP_TEX")!=NULL;
        if(dmp && l==0 && layer==0 && nd<20 && (f->astc || (!f->compressed && f->bpp==4))){ char pth[128]; snprintf(pth,sizeof pth,"tex_%02d_%llx_%ux%u.ppm",nd++,(unsigned long long)t->gva,lw,lh);
          FILE* fo=fopen(pth,"wb"); if(fo){ fprintf(fo,"P6\n%u %u\n255\n",lw,lh); for(u64 k=0;k<(u64)lw*lh;k++) fwrite(up+k*4,1,3,fo); fclose(fo); } } }
      upload_stage=plat_ns();
      if(st){ glBindBuffer(GL_PIXEL_UNPACK_BUFFER,pbo); up=(const u8*)(size_t)pbo_off; }
      if(f->compressed && !f->astc && !f->dec){
        GLsizei isz=(GLsizei)(rowb*th);
        if(t->target==GL_TEXTURE_2D) glCompressedTexSubImage2D(GL_TEXTURE_2D,l,0,0,lw,lh,f->ifmt,isz,up);
        else if(t->target==GL_TEXTURE_2D_ARRAY || t->target==GL_TEXTURE_CUBE_MAP_ARRAY) glCompressedTexSubImage3D(t->target,l,0,0,layer,lw,lh,1,f->ifmt,isz,up);
        else if(t->target==GL_TEXTURE_CUBE_MAP) glCompressedTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+layer,l,0,0,lw,lh,f->ifmt,isz,up);
        else if(t->target==GL_TEXTURE_3D) glCompressedTexSubImage3D(GL_TEXTURE_3D,l,0,0,0,lw,lh,ld,f->ifmt,isz*ld,up);
      } else {
        GLenum fm= (f->astc||f->dec)? GL_RGBA : f->fmt, ty= (f->astc||f->dec)? GL_UNSIGNED_BYTE : f->type;
        if(t->target==GL_TEXTURE_2D) glTexSubImage2D(GL_TEXTURE_2D,l,0,0,lw,lh,fm,ty,up);
        else if(t->target==GL_TEXTURE_2D_ARRAY || t->target==GL_TEXTURE_CUBE_MAP_ARRAY) glTexSubImage3D(t->target,l,0,0,layer,lw,lh,1,fm,ty,up);
        else if(t->target==GL_TEXTURE_CUBE_MAP) glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+layer,l,0,0,lw,lh,fm,ty,up);
        else if(t->target==GL_TEXTURE_3D) glTexSubImage3D(GL_TEXTURE_3D,l,0,0,0,lw,lh,ld,fm,ty,up);
        else if(t->target==GL_TEXTURE_1D) glTexSubImage2D(GL_TEXTURE_2D,l,0,0,lw,1,fm,ty,up);
      }
      if(st) glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
      upload_driver_ns+=plat_ns()-upload_stage;
      upload_release(&upload_decoded,dec); if(!st) upload_release(&upload_linear,lin); if(!direct) upload_release(&upload_source,src);
      off+= t->bl? lsz : (u64)t->pitch*th;
    }
  }
  u64 upload_total=plat_ns()-upload_start;
  tex_stage_totals[0]+=upload_total; tex_stage_totals[1]+=upload_read_ns; tex_stage_totals[2]+=upload_unpack_ns; tex_stage_totals[3]+=upload_decode_ns; tex_stage_totals[4]+=upload_driver_ns;
  if(upload_total>10000000ull) LOG("texture upload: %ux%ux%u levels=%u format=%x astc=%u decode=%u bytes=%llu total=%.2f read=%.2f unpack=%.2f decode=%.2f driver=%.2f ms\n",t->w,t->h,t->d,t->levels,t->fkey,f->astc,f->dec,(unsigned long long)t->size,upload_total/1e6,upload_read_ns/1e6,upload_unpack_ns/1e6,upload_decode_ns/1e6,upload_driver_ns/1e6);

}
static u32 g_tex_bud_frame; static i64 g_tex_bud; static u64 st_tex_chk;

static u64 fast_hash(const u8* p, u64 size, int sampled){
  const u64* q=(const u64*)p; u64 n=size/8, step= (sampled && n>8192)? 16 : 1;   /* sample one word per 128 bytes */
  u64 a=0x9E3779B97F4A7C15ull, b=0xC2B2AE3D27D4EB4Full, c=0x165667B19E3779F9ull, d=0x27D4EB2F165667C5ull; u64 i=0;
  for(; i+3*step<n; i+=4*step){ a=(a^q[i])*0x100000001B3ull; b=(b^q[i+step])*0x100000001B3ull; c=(c^q[i+2*step])*0x100000001B3ull; d=(d^q[i+3*step])*0x100000001B3ull; }
  for(; i<n; i+=step){ a=(a^q[i])*0x100000001B3ull; }
  for(u64 k=n*8;k<size;k++){ b=(b^p[k])*0x100000001B3ull; }
  return a ^ (b<<1) ^ (c<<2) ^ (d<<3) ^ size; }
static u64 sample_hash(u64 gva, u64 len); static int g_nosample;

static u64 mem_hash(u64 gva, u64 size){
  /* This is the full check, including the scheduled fallback after sample_hash.
     Sampling here too missed sparse CPU writes indefinitely (the map's reveal
     mask, issue #52). Hash every byte, also for non-contiguous guest mappings. */
  u64 h=1469598103934665603ull, piece[4096/8]; u8* p=gmem_ptr(gva,size);
  for(u64 o=0;o<size;o+=4096){
    u64 n=size-o<4096? size-o : 4096;
    if(!p) gmem_read(gva+o,piece,n);
    h=(h^fast_hash(p? p+o : (const u8*)piece,n,0))*1099511628211ull;
  }
  return h; }

/* the same value for a texture's first look, with its pages hashed on the deswizzle threads: a new room draws ~60 new
   textures (19 MB) in one frame */
typedef struct { const u8* p; u64 size; u64 h[4096]; } PageHash;
static void page_hashes(void* c, u32 a, u32 b){ PageHash* j=c; for(u32 i=a;i<b;i++){ u64 o=(u64)i*4096, n=j->size-o<4096? j->size-o : 4096; j->h[i]=fast_hash(j->p+o,n,0); } }
static u64 mem_hash_new(u64 gva, u64 size){
  static PageHash j; u32 n=(u32)((size+4095)/4096); if(size<(256u<<10) || size>4096ull*4096 || !(j.p=gmem_ptr(gva,size))) return mem_hash(gva,size);
  j.size=size; pf_run(page_hashes,&j,n,64); u64 h=1469598103934665603ull; for(u32 i=0;i<n;i++) h=(h^j.h[i])*1099511628211ull; return h; }

static u64 rt_sig(u64 gva){ u8* p=gmem_ptr(gva,4096); if(p) return fast_hash(p,4096,0); u8 b[4096]; gmem_read(gva,b,4096); return fast_hash(b,4096,0); }

static GLenum tex_target(u32 type, u32 depth){
  switch(type){ case 0: return GL_TEXTURE_2D; case 1: case 7: return depth>1? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D; case 2: return GL_TEXTURE_3D; case 3: return GL_TEXTURE_CUBE_MAP;
    case 4: case 5: return GL_TEXTURE_2D_ARRAY; case 8: return GL_TEXTURE_CUBE_MAP_ARRAY; default: return GL_TEXTURE_2D; } }
/* generation counter for the TIC -> texture mapping. Bump it on anything that can change what a TIC
   resolves to (tex created/freed, RT dropped or recreated, FBO attachments, clears, new frame).
   tex_from_tic memoizes its result while this stays the same */
static u32 g_tmap_gen=1;

static u64 tex_creation_ns,tex_creation_names_ns,tex_creation_storage_ns,tex_creation_calls;
static Tex* tex_create(u64 gva, u32 w, u32 h, u32 d, u32 levels, GLenum target, GlFmt f, u32 fkey, u32 bl, u32 bh, u32 bd, u32 pitch, int is_rt){
  u64 creation_start=plat_ns(),creation_stage; tex_creation_calls++;
  g_tmap_gen++;
  Tex* t=calloc(1,sizeof *t); t->swz[0]=GL_RED; t->swz[1]=GL_GREEN; t->swz[2]=GL_BLUE; t->swz[3]=GL_ALPHA; t->gva=gva; t->w=w; t->h=h; t->d=d; t->levels=levels; t->target=target; t->f=f; t->fkey=fkey; t->bl=bl; t->bh=bh; t->bd=bd; t->pitch=pitch; t->is_rt=is_rt;
  creation_stage=plat_ns();
  int spare= !is_rt && target==GL_TEXTURE_2D && f.compressed && (t->id=spare_take(f.ifmt,w,h,levels))!=0;   /* storage made ahead (vb_arena.h) */
  if(!spare) glGenTextures(1,&t->id);
  glBindTexture(target,t->id);
  tex_creation_names_ns+=plat_ns()-creation_stage; creation_stage=plat_ns();
  GLenum ifmt=f.ifmt; u32 sw=is_rt? SF(w,w,h) : w, sh=is_rt? SF(h,w,h) : h;
  if(spare) ;   /* has it */
  else if(target==GL_TEXTURE_2D || target==GL_TEXTURE_CUBE_MAP) glTexStorage2D(target,levels,ifmt,sw,sh);
  else if(target==GL_TEXTURE_CUBE_MAP_ARRAY) glTexStorage3D(target,levels,ifmt,sw,sh,d*6>6? d : 6);
  else glTexStorage3D(target,levels,ifmt,sw,sh,d);
  tex_creation_storage_ns+=plat_ns()-creation_stage;
  glTexParameteri(target,GL_TEXTURE_MAX_LEVEL,(GLint)levels-1);
  t->last_used=g_frame; u32 k=hkey(gva); t->next=texh[k]; texh[k]=t;
  tex_creation_ns+=plat_ns()-creation_start;
  return t; }

static Tex* tex_find_rt(u64 gva){ for(Tex* t=texh[hkey(gva)];t;t=t->next) if(t->gva==gva && t->is_rt) return t; return NULL; }

/* the game samples an RT through a smaller TIC (DRS, crops). On hw uv 1.0 is the TIC edge, not the RT
   edge, so hand out a copy of just that region */
static PFNGLCOPYIMAGESUBDATAPROC p_cis; static u64 st_rt_crop;

/* everything GL a texture owns, and itself: also a target's copies (crop, lay, vol), which can have averaged or smoothed
   copies of their own */
static void tex_gl_free(Tex* t){
  GLuint n[5]={t->id,t->view,t->pre,t->pre1,t->up};
  for(int i=0;i<5;i++) if(n[i]) glDeleteTextures(1,&n[i]);
  free(t); }
static u32 crop_px(const Tex* rt, u32 v, u32 w, u32 h){ return rt->lo? SFT(v,rt) : SF(v,w,h); }
static Tex* rt_crop(Tex* rt, u32 w, u32 h){
  static int off=-1; if(!p_cis || env_on(&off,"SWR_NO_RTCROP")) return rt;
  Tex* c=rt->crop;
  if(c && (c->w!=w || c->h!=h || c->lo!=rt->lo)){ tex_gl_free(c); c=rt->crop=NULL; }
  if(!c){ g_tmap_gen++; c=calloc(1,sizeof *c); c->gva=rt->gva; c->w=w; c->h=h; c->d=1; c->levels=1; c->target=GL_TEXTURE_2D; c->f=rt->f; c->fkey=rt->fkey; c->is_rt=1; c->lo=rt->lo; c->bl=rt->bl; c->bh=rt->bh;
    c->swz[0]=GL_RED; c->swz[1]=GL_GREEN; c->swz[2]=GL_BLUE; c->swz[3]=GL_ALPHA;
    glGenTextures(1,&c->id); glBindTexture(GL_TEXTURE_2D,c->id); glTexStorage2D(GL_TEXTURE_2D,1,rt->f.ifmt,crop_px(rt,w,w,h),crop_px(rt,h,w,h));
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0); c->crop_gen=~0u; rt->crop=c;
    static int said; if(said<10){ said++; LOG("gpu: %ux%u texture reads the %ux%u render target (%llx): only that region is used\n",w,h,rt->w,rt->h,(unsigned long long)rt->gva); } }
  if(c->crop_gen!=rt->wgen){ p_cis(rt->id,GL_TEXTURE_2D,0,0,0,0,c->id,GL_TEXTURE_2D,0,0,0,0,(GLsizei)crop_px(rt,w,w,h),(GLsizei)crop_px(rt,h,w,h),1); c->crop_gen=rt->wgen; st_rt_crop++;
    c->wgen=rt->wgen; }   /* new contents: the averaged copy made from it (rt_prefiltered) is remade, else the glow stays the first one's (GitHub issue #150) */
  c->last_used=g_frame; return c; }
/* copies into mip levels of textures we assemble from RTs. Drivers disagree here (RX 7600: levels > 0
   come back black with CopyImageSubData, NVIDIA is fine), so gl_selftest() decides at startup:
   0 = glCopyImageSubData, 1 = blit. g_mipgen_manual: glGenerateMipmap from base level > 0 is broken,
   build the levels with linear blits */
static GLuint g_rfbo, g_dfbo; static GLuint g_fbo, g_scratch_vao;
static int g_lvl_mode, g_mipgen_manual;

static void lvl_attach(GLenum fbt, GLuint tex, GLenum target, int level, int layer){
  if(target==GL_TEXTURE_2D || !tex) glFramebufferTexture2D(fbt,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,level);
  else if(target==GL_TEXTURE_CUBE_MAP) glFramebufferTexture2D(fbt,GL_COLOR_ATTACHMENT0,GL_TEXTURE_CUBE_MAP_POSITIVE_X+(GLenum)layer,tex,level);
  else glFramebufferTextureLayer(fbt,GL_COLOR_ATTACHMENT0,tex,level,layer); }

/* color blit src(target/level/layer) -> dst(level/layer); saves and restores scissor, srgb, color mask */
static void lvl_blit(GLuint src, GLenum st, int sl, int slay, GLsizei sw, GLsizei sh, GLuint dst, GLenum dtg, int dl, int dlay, GLsizei dw, GLsizei dh, GLenum filt){
  /* glGetIntegerv, not glGetBooleanv: only the former goes through the GL call queue */
  GLboolean sc=glIsEnabled(GL_SCISSOR_TEST), sr=glIsEnabled(GL_FRAMEBUFFER_SRGB); GLint cm[4]={1,1,1,1}; glGetIntegerv(GL_COLOR_WRITEMASK,cm);
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); lvl_attach(GL_READ_FRAMEBUFFER,src,st,sl,slay); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); lvl_attach(GL_DRAW_FRAMEBUFFER,dst,dtg,dl,dlay); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glBlitFramebuffer(0,0,sw,sh,0,0,dw,dh,GL_COLOR_BUFFER_BIT,filt);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0);
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); if(sc) glEnable(GL_SCISSOR_TEST); if(sr) glEnable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,cm[0]!=0,cm[1]!=0,cm[2]!=0,cm[3]!=0); }

/* read one texel of a level via the read fbo (glReadPixels is queued, glGetTextureSubImage isn't) */
static void lvl_read1(GLuint tex, GLenum target, int level, int layer, GLint x, GLint y, float* out){
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); lvl_attach(GL_READ_FRAMEBUFFER,tex,target,level,layer); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glReadPixels(x,y,1,1,GL_RGBA,GL_FLOAT,out);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); }

static void lvl_copy(GLuint src, GLuint dst, GLenum target, int level, int layer, GLsizei w, GLsizei h, int color){
  if(!g_lvl_mode || !color){ p_cis(src,GL_TEXTURE_2D,0,0,0,0,dst,target,level,0,0,target==GL_TEXTURE_2D? 0 : layer,w,h,1); return; }
  lvl_blit(src,GL_TEXTURE_2D,0,0,w,h,dst,target,level,layer,w,h,GL_NEAREST); }

/* fill levels from+1..levels-1 from level 'from' */
static void lvl_gen(GLuint tex, GLenum target, int from, int levels, u32 layers, u32 W0, u32 H0){
  if(!g_mipgen_manual){
    glBindTexture(target,tex); glTexParameteri(target,GL_TEXTURE_BASE_LEVEL,from); glTexParameteri(target,GL_TEXTURE_MAX_LEVEL,levels-1);
    glGenerateMipmap(target); glTexParameteri(target,GL_TEXTURE_BASE_LEVEL,0); return; }
  u32 nl= target==GL_TEXTURE_CUBE_MAP? 6 : target==GL_TEXTURE_2D? 1 : layers;
  for(int l=from;l+1<levels;l++){ GLsizei sw=(GLsizei)(W0>>l), sh=(GLsizei)(H0>>l), dw=(GLsizei)(W0>>(l+1)), dh=(GLsizei)(H0>>(l+1));
    if(sw<1) sw=1; if(sh<1) sh=1; if(dw<1) dw=1; if(dh<1) dh=1;
    for(u32 y=0;y<nl;y++) lvl_blit(tex,target,l,(int)y,sw,sh,tex,target,l+1,(int)y,dw,dh,GL_LINEAR); }
  glBindTexture(target,tex); glTexParameteri(target,GL_TEXTURE_MAX_LEVEL,levels-1); }
/* cubemaps / arrays drawn face by face: each face+mip is its own 2D RT at
   gva + layer*layer_size + mip_offset. gather them into a real cube texture (GPU copies, only when a
   face changed) so cube samplers get something */
static u64 st_lay_copy; static int g_fb_sig_ok; static void mb_reset(void);
/* 3D texture rendered slice by slice. In 3D block linear the slices of a block interleave per GOB:
   base + (z % block_depth) * (block_height * 512) + (z / block_depth) * block_layer_size.
   gather them into a 3D texture, copying only changed slices */
static u64 st_vol_copy;

static u64 slice3d_addr(u64 gva, u32 w, u32 h, u32 d, const GlFmt* f, u32 bh, u32 bd, u32 z){
  u32 tw=(w+f->bw-1)/f->bw, th=(h+f->bh-1)/f->bh; u32 rowb=tw*f->bpp; u32 gx=(rowb+63)/64, gy=(th+7)/8;
  u32 b=bh; while(b>0 && gy<=(1u<<(b-1))) b--;
  u32 bdd=bd; while(bdd>0 && d<=(1u<<(bdd-1))) bdd--;
  u64 gys=((u64)(gy+(1u<<b)-1)>>b)<<b;
  return gva + (u64)(z>>bdd)*gx*gys*(1ull<<bdd)*512ull + ((u64)(z&((1u<<bdd)-1))<<b)*512ull; }

static Tex* vol_from_slices(Tex* rt0, u64 gva, u32 w, u32 h, u32 d, GlFmt f, u32 bh, u32 bd){
  if(!p_cis || d<2 || d>256 || !rt0->bl) return NULL;
  Tex* sl[256]; u32 sig=2166136261u;
  static int dbg=-1; if(dbg<0) dbg=getenv("SWR_LAYDBG")!=0;
  for(u32 z=0;z<d;z++){ u64 sa=slice3d_addr(gva,w,h,d,&f,bh,bd,z); Tex* r=tex_find_rt(sa);
    if(!r || r->target!=GL_TEXTURE_2D || r->w!=w || r->h!=h || r->f.ifmt!=rt0->f.ifmt){
      if(dbg){ static int n; if(n<20){ n++; LOG("voldbg %llx %ux%ux%u bh=%u bd=%u z=%u at %llx: %s\n",(unsigned long long)gva,w,h,d,bh,bd,z,(unsigned long long)sa,r? "different rt" : "no rt"); } }
      return NULL; }
    sl[z]=r; sig=(sig^(r->wgen+z*31))*16777619u; sig=(sig^(u32)(uintptr_t)r)*16777619u; }
  Tex* c=rt0->lay;
  if(c && (c->w!=w || c->h!=h || c->d!=d || c->target!=GL_TEXTURE_3D || c->fkey!=rt0->fkey || c->pitch!=SF(w,w,h))){
    tex_gl_free(c); c=rt0->lay=NULL; g_fb_sig_ok=0; g_tmap_gen++; }
  if(!c){ g_tmap_gen++; c=calloc(1,sizeof *c); c->gva=gva; c->w=w; c->h=h; c->d=d; c->levels=1; c->target=GL_TEXTURE_3D; c->f=rt0->f; c->fkey=rt0->fkey; c->is_rt=1; c->bl=1; c->bh=bh; c->pitch=SF(w,w,h);
    c->swz[0]=GL_RED; c->swz[1]=GL_GREEN; c->swz[2]=GL_BLUE; c->swz[3]=GL_ALPHA;
    glGenTextures(1,&c->id); glBindTexture(GL_TEXTURE_3D,c->id); glTexStorage3D(GL_TEXTURE_3D,1,rt0->f.ifmt,SF(w,w,h),SF(h,w,h),d);
    glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAX_LEVEL,0); c->crop_gen=~0u; rt0->lay=c; mb_reset();
    static int said; if(said<12){ said++; LOG("gpu: 3D texture %ux%ux%u (%llx) assembled from its %u GPU-rendered slices\n",w,h,d,(unsigned long long)gva,d); } }
  if(c->crop_gen!=sig){
    for(u32 z=0;z<d;z++) p_cis(sl[z]->id,GL_TEXTURE_2D,0,0,0,0,c->id,GL_TEXTURE_3D,0,0,0,(GLint)z,(GLsizei)SF(w,w,h),(GLsizei)SF(h,w,h),1);
    c->crop_gen=sig; st_vol_copy++; }
  c->last_used=g_frame; return c; }

static int getenv_cached_nomip(void){ static int v=-1; if(v<0) v=getenv("SWR_NO_RT_MIPS")!=NULL; return v; }

static Tex* layered_from_rts(Tex* rt0, u64 gva, u32 w, u32 h, u32 d, u32 levels, GLenum target, GlFmt f, u32 fkey, u32 bl, u32 bh, u32 bd){
  if(!p_cis || levels>15 || d<1) return NULL;
  u64 loff[16], lsz=0; for(u32 l=0;l<levels;l++){ loff[l]=lsz; lsz+= bl? bl_level_size(w,h,1,&f,bh,bd,l,NULL) : 0; }
  if(!bl) return NULL;
  if(d>1){ u64 al=512ull<<bh; lsz=(lsz+al-1)/al*al; }
  Tex* c=rt0->lay;
  if(c && (c->w!=w || c->h!=h || c->d!=d || c->levels!=levels || c->target!=target || c->fkey!=rt0->fkey)){
    tex_gl_free(c); c=rt0->lay=NULL; g_fb_sig_ok=0; g_tmap_gen++; }
  u32 W0= rt0->lo? SFT(w,rt0) : SF(w,w,h), H0= rt0->lo? SFT(h,rt0) : SF(h,w,h);
  if(!c){ g_tmap_gen++; c=calloc(1,sizeof *c); c->gva=gva; c->w=w; c->h=h; c->d=d; c->levels=levels; c->target=target; c->f=rt0->f; c->fkey=rt0->fkey; c->is_rt=1; c->bl=1; c->bh=bh;
    c->swz[0]=GL_RED; c->swz[1]=GL_GREEN; c->swz[2]=GL_BLUE; c->swz[3]=GL_ALPHA;
    glGenTextures(1,&c->id); glBindTexture(target,c->id);
    if(target==GL_TEXTURE_CUBE_MAP || target==GL_TEXTURE_2D) glTexStorage2D(target,levels,rt0->f.ifmt,W0,H0); else glTexStorage3D(target,levels,rt0->f.ifmt,W0,H0,d);
    glTexParameteri(target,GL_TEXTURE_MAX_LEVEL,0); c->crop_gen=~0u; c->stable=0; rt0->lay=c; mb_reset();
    static int said; if(said<6){ said++; LOG("gpu: %s %ux%u (%u layers, %u mips) assembled from its render targets (%llx)\n",target==GL_TEXTURE_CUBE_MAP? "cubemap":target==GL_TEXTURE_2D? "mip chain":"array",w,h,d,levels,(unsigned long long)gva); } }
  /* signature: which RTs exist and their write counters */
  u32 sig=2166136261u; int maxl=-1;
  for(u32 l=0;l<levels;l++){ int all=1;
    for(u32 y=0;y<d;y++){ Tex* r=tex_find_rt(gva+(u64)y*lsz+loff[l]); u32 lw=w>>l, lh=h>>l; if(!lw) lw=1; if(!lh) lh=1;
      /* tiny mips get rendered into RTs padded to a GOB row (64 bytes), e.g. 8x4 / 8x2 for the 4x4 / 2x2 mips of an RGBA16F chain */
      u32 gobpx= rt0->f.bpp? 64u/rt0->f.bpp : 16u; if(!gobpx) gobpx=1;
      if(r && r->target==GL_TEXTURE_2D && (r->w==lw || (l>0 && r->w>=lw && (r->w<lw*2 || r->w<=gobpx))) && (r->h==lh || (l>0 && r->h>=lh && r->h<lh*2)) && r->f.ifmt==rt0->f.ifmt){ sig=(sig^(r->wgen+y*31+l*977))*16777619u; sig=(sig^(u32)(uintptr_t)r)*16777619u; } else all=0; }
    if(!all) break; maxl=(int)l; }
  static int ldbg=-1;
  if(env_on(&ldbg,"SWR_LAYDBG")){ static int n; if(n<3){ n++; LOG("laydbg gva=%llx lsz=%llx bh=%u levels=%u maxl=%d\n",(unsigned long long)gva,(unsigned long long)lsz,bh,levels,maxl);
      for(u32 l=0;l<levels;l++) for(u32 y=0;y<d;y++){ u64 a=gva+(u64)y*lsz+loff[l]; Tex* r=tex_find_rt(a); LOG("  l%u c%u %llx -> %s %ux%u\n",l,y,(unsigned long long)a,r?"rt":"-",r?r->w:0,r?r->h:0); }
      for(int k=0;k<TEXH;k++) for(Tex* r=texh[k];r;r=r->next) if(r->is_rt && r->w<=64 && r->h<=64) LOG("  RT %llx %ux%u\n",(unsigned long long)r->gva,r->w,r->h); } }
  if(maxl<0) return NULL;   /* missing faces -> normal path */
  if(c->crop_gen!=sig){
    int col=!rt0->f.depth && !rt0->f.is_int;
    for(int pass=0;pass<2;pass++){
      for(int l=0;l<=maxl;l++) for(u32 y=0;y<d;y++){ Tex* r=tex_find_rt(gva+(u64)y*lsz+loff[l]);
        u32 cw=W0>>l, ch=H0>>l; if(!cw) cw=1; if(!ch) ch=1; u32 rw=RW(r), rh=RH(r); if(rw<cw) cw=rw; if(rh<ch) ch=rh;
        lvl_copy(r->id,c->id,target,l,(int)y,(GLsizei)cw,(GLsizei)ch,col); }
      /* sanity check the first few chains: center of level 1 must match its source RT. if the driver dropped the
         copy, switch to blits for good */
      static int nchk; if(pass || g_lvl_mode || !col || maxl<1 || nchk>=6) break; nchk++;
      Tex* r1=tex_find_rt(gva+loff[1]); u32 cw=W0>>1, ch=H0>>1; u32 rw=RW(r1), rh=RH(r1); if(rw<cw) cw=rw; if(rh<ch) ch=rh; if(!cw||!ch) break;
      float a4[4]={0}, b4[4]={0}; GLint px=(GLint)cw/2, py=(GLint)ch/2;
      lvl_read1(r1->id,GL_TEXTURE_2D,0,0,px,py,a4); lvl_read1(c->id,target,1,0,px,py,b4);
      int same=1; for(int k=0;k<4;k++){ float e=a4[k]-b4[k]; if(e<0) e=-e; float m=a4[k]<0? -a4[k] : a4[k]; if(e>0.02f+0.02f*m) same=0; }
      if(same) break;
      g_lvl_mode=1; LOG("gpu: mip level copy check failed in game (%.3f %.3f %.3f -> %.3f %.3f %.3f): copies switched to blits\n",a4[0],a4[1],a4[2],b4[0],b4[1],b4[2]); }
    /* mips the game didn't render itself: generate them from the last real one. SMO samples its env cubemaps
       at LOD 5 (diffuse) and roughness*5 (spec, RGBM); with only level 0 those get the sharp image. a box chain
       isn't the game's prefilter but it's way closer than nothing */
    int topl=maxl; static int nogen=-1; if(nogen<0) nogen=getenv("SWR_NO_CUBE_MIPGEN")!=NULL;
    if(maxl<(int)levels-1 && !nogen && !rt0->f.is_int && !rt0->f.depth && (target==GL_TEXTURE_CUBE_MAP || target==GL_TEXTURE_2D_ARRAY || target==GL_TEXTURE_2D)){
      lvl_gen(c->id,target,maxl,(int)levels,d,W0,H0); topl=(int)levels-1; mb_reset();
      static int said; if(said<8){ said++; LOG("gpu: %s %ux%u at %llx: %d of %u mips rendered by the game, the rest generated\n",target==GL_TEXTURE_CUBE_MAP? "cubemap":target==GL_TEXTURE_2D? "mip chain":"array",w,h,(unsigned long long)gva,maxl+1,levels); } }
    if((int)c->stable!=topl){ glBindTexture(target,c->id); glTexParameteri(target,GL_TEXTURE_MAX_LEVEL,topl); c->stable=(u32)topl; mb_reset(); }
    c->crop_gen=sig; st_lay_copy++; }
  c->last_used=g_frame; rt0->last_used=g_frame; return c; }
/* startup driver checks for the stuff the post-processing relies on. results go to the log as
   "gpu: driver check". each test writes a known color and reads it back */
static GLuint st_prog, st_samp, st_out, st_ofbo;

static int st_near(const float* a, const float* b, int n){ for(int i=0;i<n;i++){ float d=a[i]-b[i]; if(d<0) d=-d; if(d>0.03f || a[i]!=a[i]) return 0; } return 1; }

static void st_clear_level(GLuint tex, int level, const float* c){
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,level);
  { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); } glClearBufferfv(GL_COLOR,0,c);
  glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); }

/* draw one pixel sampling tex at a fixed lod (min=max=lod, like the bloom passes) and return it */
static void st_sample(GLuint tex, float lod, float* out){
  glSamplerParameterf(st_samp,GL_TEXTURE_MIN_LOD,lod); glSamplerParameterf(st_samp,GL_TEXTURE_MAX_LOD,lod);
  glBindFramebuffer(GL_FRAMEBUFFER,st_ofbo); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); } glViewport(0,0,1,1);
  glUseProgram(st_prog); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,tex); glBindSampler(0,st_samp);
  glBindVertexArray(g_scratch_vao); glDrawArrays(GL_TRIANGLES,0,3);
  glReadBuffer(GL_COLOR_ATTACHMENT0); float px[4]={-9,-9,-9,-9}; glReadPixels(0,0,1,1,GL_RGBA,GL_FLOAT,px); memcpy(out,px,16);
  glBindSampler(0,0); glUseProgram(0); }

/* mip 1 filled from a separate RT, then sampled at lod 1 */
static int st_mip_copy(GLenum ifmt, int mode, float* got){
  static const float c0[4]={0.1f,0.1f,0.1f,1}, c1[4]={0.5f,0.25f,0.75f,1};
  GLuint dst, src; glGenTextures(1,&dst); glBindTexture(GL_TEXTURE_2D,dst); glTexStorage2D(GL_TEXTURE_2D,3,ifmt,8,8); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0);
  glGenTextures(1,&src); glBindTexture(GL_TEXTURE_2D,src); glTexStorage2D(GL_TEXTURE_2D,1,ifmt,4,4); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0);
  st_clear_level(dst,0,c0); st_clear_level(dst,1,c0); st_clear_level(src,0,c1);
  int om=g_lvl_mode; g_lvl_mode=mode; lvl_copy(src,dst,GL_TEXTURE_2D,1,0,4,4,1); g_lvl_mode=om;
  glBindTexture(GL_TEXTURE_2D,dst); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,1);
  st_sample(dst,1.0f,got); glDeleteTextures(1,&dst); glDeleteTextures(1,&src);
  return st_near(got,c1,3); }

/* draw level 1, generate 2.., sample level 2 */
static int st_mip_gen(GLenum ifmt, float* got){
  static const float c0[4]={0.1f,0.1f,0.1f,1}, c1[4]={0.5f,0.25f,0.75f,1};
  GLuint t; glGenTextures(1,&t); glBindTexture(GL_TEXTURE_2D,t); glTexStorage2D(GL_TEXTURE_2D,3,ifmt,8,8); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0);
  st_clear_level(t,0,c0); st_clear_level(t,1,c1); st_clear_level(t,2,c0);
  lvl_gen(t,GL_TEXTURE_2D,1,3,1,8,8); glBindTexture(GL_TEXTURE_2D,t); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,2);
  st_sample(t,2.0f,got); glDeleteTextures(1,&t);
  return st_near(got,c1,3); }

/* shader writes negative values to an SNORM target */
static int st_snorm(GLenum ifmt, int n, float* got){
  static const char* fs="#version 430 core\nout vec4 o; void main(){ o=vec4(-0.5,0.25,-1.0,0.75); }";
  static const char* vs="#version 430 core\nvoid main(){ vec2 p=vec2(float((gl_VertexID&1)*4-1),float((gl_VertexID>>1)*4-1)); gl_Position=vec4(p,0.0,1.0); }";
  static GLuint pr; if(!pr){ GLuint a=compile(GL_VERTEX_SHADER,vs,NULL,0), b=compile(GL_FRAGMENT_SHADER,fs,NULL,0); if(a&&b) pr=link2(a,b,0); if(!pr) return 1; }
  GLuint t, fb; glGenTextures(1,&t); glBindTexture(GL_TEXTURE_2D,t); glTexStorage2D(GL_TEXTURE_2D,1,ifmt,1,1);
  glGenFramebuffers(1,&fb); glBindFramebuffer(GL_FRAMEBUFFER,fb); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t,0);
  { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  int ok=0; got[0]=got[1]=got[2]=got[3]=-9;
  if(glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE){
    glViewport(0,0,1,1); glUseProgram(pr); glBindVertexArray(g_scratch_vao); glDrawArrays(GL_TRIANGLES,0,3);
    /* read back with a shader, glReadPixels can clamp fixed point to 0..1 */
    glUseProgram(0); glBindFramebuffer(GL_FRAMEBUFFER,0); st_sample(t,0.0f,got);
    static const float want[4]={-0.5f,0.25f,-1.0f,0.75f}; ok=st_near(got,want,n); }
  glUseProgram(0); glBindFramebuffer(GL_FRAMEBUFFER,0); glDeleteFramebuffers(1,&fb); glDeleteTextures(1,&t);
  return ok; }
int g_texoff_emul;

static void gl_selftest(void){
  /* non-constant texture offsets: NVIDIA takes them, the spec / AMD / Mesa don't */
  if(g_gles) g_texoff_emul=1;
  else { static const char* fs="#version 430 core\nlayout(binding=0) uniform sampler2D t; uniform int k; out vec4 o; void main(){ o=textureOffset(t,vec2(0.5),ivec2(bitfieldExtract(k,0,4),bitfieldExtract(k,4,4))); }";
    GLuint sh=compile(GL_FRAGMENT_SHADER,fs,NULL,0); g_texoff_emul= sh? 0 : 1; if(sh) glDeleteShader(sh);
    if(getenv("SWR_TEXOFF_EMUL")) g_texoff_emul=1;
    LOG("gpu: driver check: texture offsets from a register %s\n",g_texoff_emul? "refused by the driver: added to the coordinates instead" : "accepted"); }
  if(g_gles || !p_cis || getenv("SWR_NO_DRIVER_CHECK")) return;
  static const char* vs="#version 430 core\nvoid main(){ vec2 p=vec2(float((gl_VertexID&1)*4-1),float((gl_VertexID>>1)*4-1)); gl_Position=vec4(p,0.0,1.0); }";
  static const char* fs="#version 430 core\nlayout(binding=0) uniform sampler2D t; out vec4 o; void main(){ o=texture(t,vec2(0.5)); }";
  GLuint a=compile(GL_VERTEX_SHADER,vs,NULL,0), b=compile(GL_FRAGMENT_SHADER,fs,NULL,0); st_prog= a&&b? link2(a,b,0) : 0;
  if(!st_prog){ LOG("gpu: driver check skipped (test shader did not compile)\n"); return; }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glColorMaski(0,1,1,1,1);
  glGenSamplers(1,&st_samp); glSamplerParameteri(st_samp,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR); glSamplerParameteri(st_samp,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  glSamplerParameteri(st_samp,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glSamplerParameteri(st_samp,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
  glGenTextures(1,&st_out); glBindTexture(GL_TEXTURE_2D,st_out); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA32F,1,1);
  glGenFramebuffers(1,&st_ofbo); glBindFramebuffer(GL_FRAMEBUFFER,st_ofbo); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,st_out,0);
  static const GLenum fmts[2]={GL_R11F_G11F_B10F,GL_RGBA16F}; static const char* fnm[2]={"R11G11B10F","RGBA16F"};
  float g[4]; int force=-1; { const char* e=getenv("SWR_LEVEL_COPY"); if(e) force=atoi(e); }
  /* copies into mip levels */
  int okm[2]={1,1};
  for(int m=0;m<2;m++) for(int k=0;k<2;k++){ int ok=st_mip_copy(fmts[k],m,g); okm[m]&=ok;
    LOG("gpu: driver check: mip level copy (%s, %s): %.2f %.2f %.2f -> %s\n",m? "blit" : "CopyImageSubData",fnm[k],g[0],g[1],g[2],ok? "ok" : "WRONG"); }
  g_lvl_mode= force>=0? (force? 1 : 0) : okm[0]? 0 : okm[1]? 1 : 0;
  /* mips generated from a level above 0 */
  int okg=1; for(int k=0;k<2;k++){ int ok=st_mip_gen(fmts[k],g); okg&=ok; LOG("gpu: driver check: mip generation from level 1 (%s): %.2f %.2f %.2f -> %s\n",fnm[k],g[0],g[1],g[2],ok? "ok" : "WRONG"); }
  if(!okg){ g_mipgen_manual=1; int okg2=1; for(int k=0;k<2;k++){ int ok=st_mip_gen(fmts[k],g); okg2&=ok; LOG("gpu: driver check: mip generation with blits (%s): %.2f %.2f %.2f -> %s\n",fnm[k],g[0],g[1],g[2],ok? "ok" : "WRONG"); }
    if(!okg2) g_mipgen_manual=0; }
  if(getenv("SWR_MIPGEN_BLIT")) g_mipgen_manual=1;
  /* SNORM render targets */
  int oks=st_snorm(GL_RGBA8_SNORM,4,g); LOG("gpu: driver check: SNORM render target: %.2f %.2f %.2f %.2f -> %s\n",g[0],g[1],g[2],g[3],oks? "ok" : "WRONG");
  if(!oks){ int okf=st_snorm(GL_RGBA16F,4,g); g_snorm_fb=okf; LOG("gpu: driver check: half float instead: %.2f %.2f %.2f %.2f -> %s\n",g[0],g[1],g[2],g[3],okf? "ok" : "WRONG"); }
  if(getenv("SWR_SNORM_FLOAT")) g_snorm_fb=1;
  LOG("gpu: driver check: mip level copies by %s, mip generation %s, SNORM targets %s\n",g_lvl_mode? "blit" : "CopyImageSubData",g_mipgen_manual? "with blits" : "by the driver",g_snorm_fb? "stored as half float" : "native");
  glDeleteFramebuffers(1,&st_ofbo); glDeleteTextures(1,&st_out); glDeleteProgram(st_prog);
  glBindFramebuffer(GL_FRAMEBUFFER,0); glBindVertexArray(0); glBindTexture(GL_TEXTURE_2D,0); glUseProgram(0);
  while(glGetError()!=GL_NO_ERROR){} }
/* texture for a TIC */
static Tex* tex_from_tic_(u32* tic);
extern u64 video_write_generation(void);
extern u64 video_surface_generation(const u8*,u64);
static struct { u64 video_gen; u32 gen, frame; u32 tic[8]; Tex* t; } g_tdc[512];
extern u64 g_draws;
static u64 st_tdc_hit, st_tdc_miss;

static Tex* tex_from_tic(u32* tic){
  u32 k=(tic[1]^(tic[1]>>9)^tic[0]^(tic[2]<<7)^tic[4]^(tic[5]<<3))&511;
  static int off=-1; if(off<0) off=getenv("SWR_NO_TEX_MEMO")!=NULL;
  u64 video_gen=video_write_generation();
  if(!off && g_tdc[k].video_gen==video_gen && g_tdc[k].gen==g_tmap_gen && g_tdc[k].frame==(u32)g_frame && !memcmp(g_tdc[k].tic,tic,32)){ st_tdc_hit++; return g_tdc[k].t; }
  Tex* t=tex_from_tic_(tic); st_tdc_miss++;
  /* tex_from_tic_ may have bumped the generation itself, cache under the new one */
  g_tdc[k].video_gen=video_gen; g_tdc[k].gen=g_tmap_gen; g_tdc[k].frame=(u32)g_frame; memcpy(g_tdc[k].tic,tic,32); g_tdc[k].t=t; return t; }

static Tex* tex_from_tic_(u32* tic){
  u64 gva=((u64)(tic[2]&0xFFFF)<<32)|tic[1];
  u32 hv=(tic[2]>>21)&7; int bl= hv==3||hv==4;
  u32 w=(tic[4]&0xFFFF)+1, h=(tic[5]&0xFFFF)+1, d=((tic[5]>>16)&0x3FFF)+1; u32 type=(tic[4]>>23)&0xF;
  int srgb=(tic[4]>>22)&1; u32 levels=((tic[3]>>28)&0xF)+1;
  u32 bh=(tic[3]>>3)&7, bd=(tic[3]>>6)&7, pitch=bl? 0 : ((tic[3]&0xFFFF)<<5);
  if(type==0 || type==4) h=1;
  if(type==3){ d=6; } else if(type==8){ d=d*6; }
  GlFmt f=tic_format(tic[0],srgb);
  /* garbage TIC (bad format, null address, silly size): return null instead of trying to upload
     hundreds of MB of junk */
  if(!f.bpp || !gva || w>16384 || h>16384 || d>2048 || levels>15){ return NULL; }
  /* a pitch shorter than a row (header version 0 texture buffers keep the width's high half there)
     would make the upload copy rows past the end of what it read */
  if(!bl){ u32 rowb=((w+f.bw-1)/f.bw)*f.bpp; if(pitch<rowb) pitch=rowb; }
  { u64 est=(u64)w*h*(type==2? d : (d>0? d : 1))*(f.compressed? 1 : f.bpp); if(est>(512ull<<20)) return NULL; }
  u32 fkey=(tic[0]&0x7FFFF)|(srgb<<31);
  /* there's an RT at that address, use it */
  Tex* rt=tex_find_rt(gva);
  if(rt && rt->frame_checked!=g_frame){ rt->frame_checked=g_frame; if(rt_sig(gva)!=rt->hash){ rt->gva=~0ull; rt=NULL; g_tmap_gen++; } }
  if(rt && rt->vol && rt->w==w && rt->h==h && d<=rt->vol->d && ((type==2 && rt->vol->target==GL_TEXTURE_3D) || ((type==5 || type==1) && rt->vol->target==GL_TEXTURE_2D_ARRAY))){
    rt->vol->last_used=g_frame; return rt->vol; }
  /* 3D TIC over a 2D RT: build from slices if they're all RTs, else the data is in memory */
  if(rt && type==2 && d>1 && !f.compressed && !f.astc){ Tex* v=vol_from_slices(rt,gva,w,h,d,f,bh,bd); if(v) return v; rt=NULL; }
  else if(rt && type==2 && d>1) rt=NULL;
  if(rt && !f.compressed && !f.astc && rt->target==GL_TEXTURE_2D && rt->w==w && rt->h==h && (type==3 || type==8 || (type==5 && d>1))){
    GLenum lt= type==3? GL_TEXTURE_CUBE_MAP : type==8? GL_TEXTURE_CUBE_MAP_ARRAY : GL_TEXTURE_2D_ARRAY;
    Tex* lc=layered_from_rts(rt,gva,w,h,d,levels,lt,f,fkey,bl,bh,bd); if(lc) return lc; }
  /* mipped 2D TIC over an RT: the game renders each mip to its own RT and picks one via the sampler LOD clamp
     (SMO bloom: 160x180, 5 mips, read at lod 1..4). returning just level 0 makes every blur pass read the
     sharp image */
  if(rt && type==1 && levels>1 && d==1 && !f.compressed && !f.astc && rt->target==GL_TEXTURE_2D && rt->w==w && rt->h==h && !rt->f.depth && !getenv_cached_nomip()){
    Tex* lc=layered_from_rts(rt,gva,w,h,1,levels,GL_TEXTURE_2D,f,fkey,bl,bh,bd); if(lc) return lc; }
  if(rt && !f.compressed && !f.astc && rt->w>=w && rt->h>=h){ rt->last_used=g_frame; return (rt->w==w && rt->h==h)? rt : rt_crop(rt,w,h); }   /* smaller view -> just that region */
  GLenum target=tex_target(type,d);
  if(target==GL_TEXTURE_CUBE_MAP && d!=6) target=GL_TEXTURE_2D_ARRAY;
  if(f.astc && levels>1) levels=1;
  for(Tex* t=texh[hkey(gva)];t;t=t->next){
    if(t->gva==gva && t->w==w && t->h==h && t->d==d && t->fkey==fkey && t->target==target && !t->is_rt){
      t->last_used=g_frame;
      /* A new video revision uploads immediately. An unchanged revision does
         not prove memory unchanged: the CPU may reuse an old video allocation
         for a texture, so it must still reach the normal full checks (#52). */
      u64 vg=video_surface_generation(gmem_ptr(gva,1),t->size);
      if(vg && vg!=t->video_gen){ tex_upload(t); t->video_gen=vg; t->frame_checked=g_frame; t->stable=0; return t; }
      /* Diagnostic mode for gameplay: check CPU textures every frame without polling backoff. */
      static int coh=-1;
      if(env_on(&coh,"SWR_TEXTURE_COHERENCE_TEST")){ if(t->frame_checked!=g_frame){ t->frame_checked=g_frame; t->tfull=g_frame; u64 hh=mem_hash(gva,t->size); if(hh!=t->hash){ t->hash=hh; tex_upload(t); } } return t; }
      /* Budget limits routine checks; a full check overdue by 120 presents must
         still run, so textures drawn after a busy scene cannot starve (#52). */
      int overdue=(i32)(g_frame-t->tfull)>=120;
      if(t->frame_checked!=g_frame && ((i32)(g_frame-t->next_check)>=0 || overdue)){
        if(g_tex_bud_frame!=g_frame){ g_tex_bud_frame=g_frame; g_tex_bud=24u<<20; }
        /* long-stable: cheap sampled check every 20 frames, full check every 120 */
        if(g_nosample<0) g_nosample=getenv("SWR_NO_SAMPLE_CHECK")!=NULL;
        if(!g_nosample && t->stable>=40 && t->size>=16384 && !overdue){
          u64 sh=sample_hash(gva,t->size); t->frame_checked=g_frame;
          if(sh==t->shash){ t->next_check=g_frame+20+((u32)(gva>>9)&7); return t; }
          t->stable=0; }
        if(g_tex_bud>0 || t->stable<4 || overdue){ t->frame_checked=g_frame; t->tfull=g_frame; g_tex_bud-=(i64)(t->size>>(t->size>65536? 1 : 0)); st_tex_chk+=t->size;
          u64 hh=mem_hash(gva,t->size); if(hh!=t->hash){ t->hash=hh; tex_upload(t); t->stable=0; } else if(t->stable<100000) t->stable++;
          if(t->stable>=39 && t->size>=16384) t->shash=sample_hash(gva,t->size);
          t->next_check=g_frame+(t->stable<4? 4 : t->stable<12? 8 : 20)+((u32)(gva>>9)&3); } }
      return t; } }
  { /* debug: a texture that lives inside an RT is being read from memory */
    static int nd; if(nd<24 && g_verbose>=2){ for(int k=0;k<TEXH && nd<24;k++) for(Tex* q=texh[k];q;q=q->next){ if(!q->is_rt || q->gva==~0ull) continue;
        u64 rsz=(u64)q->w*q->h*(q->f.bpp? q->f.bpp : 4);
        if(gva>=q->gva && gva<q->gva+rsz){ nd++; LOG("gpu: texture %ux%u fmt %x at %llx falls inside render target %llx %ux%u (+%llx)%s: read from memory\n",w,h,tic[0]&0x7F,(unsigned long long)gva,
            (unsigned long long)q->gva,q->w,q->h,(unsigned long long)(gva-q->gva),gva==q->gva? " and is larger than it" : ""); break; } } } }
  Tex* t=tex_create(gva,w,h,d,levels,target,f,fkey,bl,bh,bd,pitch,0);
  u64 sz=0; u32 dd= target==GL_TEXTURE_3D? d : 1; for(u32 l=0;l<levels;l++) sz+=bl? bl_level_size(w,h,dd,&f,bh,bd,l,NULL) : (u64)pitch*((h+f.bh-1)/f.bh);
  if(target!=GL_TEXTURE_3D) sz*=d;
  t->size=sz; t->hash=mem_hash_new(gva,sz); t->frame_checked=g_frame; t->tfull=g_frame; t->last_used=g_frame;
  tex_upload(t); t->video_gen=video_surface_generation(gmem_ptr(gva,1),sz);
  return t; }

/* ============================================================ samplers */
typedef struct { u32 tsc[8]; GLuint id; } Samp;
static Samp samps[1024]; static int nsamps;

static GLenum wrap(u32 m){ switch(m){ case 0: return GL_REPEAT; case 1: return GL_MIRRORED_REPEAT; case 2: case 4: return GL_CLAMP_TO_EDGE; case 3: case 6: return GL_CLAMP_TO_BORDER;
  case 5: case 7: return g_gles? GL_MIRRORED_REPEAT : GL_MIRROR_CLAMP_TO_EDGE; } return GL_REPEAT; }
static short samp_ht[4096];

static GLuint sampler_get(const u32* tsc){
  u32 hk=2166136261u; for(int i=0;i<8;i++){ hk^=tsc[i]; hk*=16777619u; } hk&=4095;
  for(u32 j=hk;;j=(j+1)&4095){ int e=samp_ht[j]; if(!e) break; if(!memcmp(samps[e-1].tsc,tsc,32)) return samps[e-1].id; }
  GLuint s; glGenSamplers(1,&s);
  glSamplerParameteri(s,GL_TEXTURE_WRAP_S,wrap(tsc[0]&7)); glSamplerParameteri(s,GL_TEXTURE_WRAP_T,wrap((tsc[0]>>3)&7)); glSamplerParameteri(s,GL_TEXTURE_WRAP_R,wrap((tsc[0]>>6)&7));
  u32 mag=tsc[1]&3, min=(tsc[1]>>4)&3, mip=(tsc[1]>>6)&3;
  glSamplerParameteri(s,GL_TEXTURE_MAG_FILTER,mag==2? GL_LINEAR : GL_NEAREST);
  GLenum mf= min==2? (mip==3? GL_LINEAR_MIPMAP_LINEAR : mip==2? GL_LINEAR_MIPMAP_NEAREST : GL_LINEAR) : (mip==3? GL_NEAREST_MIPMAP_LINEAR : mip==2? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST);
  glSamplerParameteri(s,GL_TEXTURE_MIN_FILTER,mf);
  if((tsc[0]>>9)&1){ glSamplerParameteri(s,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE); glSamplerParameteri(s,GL_TEXTURE_COMPARE_FUNC,GL_NEVER+((tsc[0]>>10)&7)); }
  { /* anisotropy: the game's (TSC bits 20-22), raised to ini anisotropy= on trilinear samplers (floors and walls at an
       angle), never on depth-compare ones; the same rule as the native Vulkan renderer (gpu/vk/texture.c) */
    extern int g_opt_aniso; u32 aniso=(tsc[0]>>20)&7; float af= aniso? (float)(1<<aniso) : 1.0f;
    if(g_opt_aniso>1 && (float)g_opt_aniso>af && min==2 && mag==2 && mip>=2 && !((tsc[0]>>9)&1)){
      static float maxaf; if(maxaf==0){ GLint m=0; glGetIntegerv(0x84FF,&m); maxaf= m>=1? (float)m : 1.0f; }   /* GL_MAX_TEXTURE_MAX_ANISOTROPY */
      af= (float)g_opt_aniso<maxaf? (float)g_opt_aniso : maxaf; }
    if(af>1) glSamplerParameterf(s,0x84FE,af); }
  float minl=(float)(tsc[2]&0xFFF)/256.f, maxl=(float)((tsc[2]>>12)&0xFFF)/256.f; glSamplerParameterf(s,GL_TEXTURE_MIN_LOD,minl); glSamplerParameterf(s,GL_TEXTURE_MAX_LOD,maxl);
  i32 bias=(i32)((tsc[1]>>12)&0x1FFF); if(bias&0x1000) bias|=~0x1FFF; if(!g_gles) glSamplerParameterf(s,GL_TEXTURE_LOD_BIAS,(float)bias/256.f);
  float bc[4]; { u32 b4[4]; memcpy(b4,&tsc[4],16); if(b4[3]&0x80000000u){ b4[3]&=0x7FFFFFFFu; glSamplerParameteri(s,0x8A48,0x8A4A); } memcpy(bc,b4,16); } glSamplerParameterfv(s,GL_TEXTURE_BORDER_COLOR,bc);   /* tsc[7] bit 31 = skip sRGB decode */
  if(nsamps<1024){ memcpy(samps[nsamps].tsc,tsc,32); samps[nsamps].id=s; nsamps++; u32 j=hk; while(samp_ht[j]) j=(j+1)&4095; samp_ht[j]=(short)nsamps; }
  return s; }

/* ============================================================ shaders and programs */
extern int g_glsl_version;
struct WJob;
typedef struct Sh { u64 hash; u32 key2; int stage; GLuint gl; ShaderInfo si; struct Sh* next; int failed; char* src;
  GLuint sp; GLint uloc; int sps; struct WJob* sj; u32 clen; u64 qh; float lu[4]; int lu_ok; u64 skey; int xfb; int hud, hudi, spc; } Sh;   /* sp: this shader's own separable program */
static Sh* shh[1024];
/* per-address cache. shader_hash walks the whole program (~50us per stage per draw on big shaders),
   within a submit a quick hash of the same range is enough */
typedef struct { u64 gva; u32 key2, epoch; int stage; Sh* s; } ShA;
static ShA sha[4096]; static u64 st_sh_fast;
static int g_sh_bind; static u32* g_last_r3d;
static int sh_cb_read(u32 idx, u32 off, u32* out);
static void sh_dump_cbs(u64 h);
static u64 shader_hash_ns,shader_translate_ns,shader_reuse_ns,shader_uniform_ns;
static u32 g_fs_rtk, g_fs_rtm, g_fs_rts;   /* FS integer output key */
static void aw_write(const char* path, const void* d, size_t n, int append); static void aw_init(void); static void aw_drain(void);

/* common epilogue stuff: alpha test for FS, Y flip for VS */

#define TR_VERSION 0x5177u  /* bump when the GLSL output changes, invalidates caches: it is in the names of the translated file, the pack and the pre-build list */
static const char* translated_path(void){ static char p[400]; if(!p[0]) snprintf(p,sizeof p,"%sshader_cache/translated_v%x.bin",path_cwd(SP_CACHE),TR_VERSION); return p; }   /* paths.inc */
#define TRANSLATED_PATH translated_path()
typedef struct {u32 idx,off,value;} TransDep;
typedef struct Translated {u64 key;ShaderInfo si;char*src;u32 ndep;TransDep dep[128];struct Translated*next;} Translated;
static Translated* translated[512];static u32 translated_count,translated_hits;
static TransDep trans_dep[128];static u32 trans_ndep;static int trans_overflow;
static int trans_cb_read(u32 idx,u32 off,u32*out){
  int ok=sh_cb_read(idx,off,out);/* Record failed reads too: their availability can change. */
  if(!ok){trans_overflow=1;return 0;}
  if(trans_ndep<128)trans_dep[trans_ndep++]=(TransDep){idx,off,*out};else trans_overflow=1;
  return ok;
}
static void translated_put(Translated*t){u32 b=(u32)(t->key^(t->key>>32))&511;t->next=translated[b];translated[b]=t;translated_count++;}
/* A load stopped at a bad record (a write cut short by a crash or a full disk): new records are appended, so they would
   stay unreadable behind it for good. Closes f and cuts the file after its last good record */
static void cache_cut(FILE*f,const char*path,long good){
  int io=ferror(f)!=0;long end=-1;if(!io&&!fseek(f,0,SEEK_END))end=ftell(f);fclose(f);
  if(good<0||end<=good)return;   /* read to its end (or a read error: leave the file alone) */
  int ok=0;FILE*w=fopen(path,"r+b");if(w){
#ifdef _WIN32
    ok=_chsize(_fileno(w),good)==0;
#else
    ok=ftruncate(fileno(w),good)==0;
#endif
    fclose(w);}
  LOG("shaders: %s: a bad record at byte %ld of %ld; %s\n",path,good,end,ok?"cut there":"could not cut the file");
}
static void translated_load(void){
  FILE*f=fopen(TRANSLATED_PATH,"rb");if(!f)return;long good=0;
  for(;;){u32 hd[5];u64 key;good=ftell(f);if(fread(hd,sizeof hd,1,f)!=1)break;
    if(hd[0]!=0x544c4753||hd[1]!=TR_VERSION||hd[2]!=sizeof(ShaderInfo)||hd[3]>(8u<<20)||hd[4]>128||fread(&key,8,1,f)!=1)break;
    Translated*t=calloc(1,sizeof*t);t->key=key;t->ndep=hd[4];t->src=malloc((size_t)hd[3]+1);
    if(fread(&t->si,sizeof t->si,1,f)!=1||fread(t->dep,sizeof(TransDep),t->ndep,f)!=t->ndep||fread(t->src,1,hd[3],f)!=hd[3]){free(t->src);free(t);break;}
    t->src[hd[3]]=0;translated_put(t);
  }cache_cut(f,TRANSLATED_PATH,good);if(translated_count)LOG("shaders: %u translated stages loaded before starting the game\n",translated_count);
}
static u64 translated_key(u64 hash,int stage,u32 key2,const ShaderInfo*input){
  extern int g_glsl_version,g_glsl_es,g_vs_layer_ext,g_rs_binding;
  /* Defaults preserve entries written by the first Windows cache build. */
  static int np=-1; if(np<0) np=getenv("SWR_NO_PRECISE_VS")!=NULL;
  u64 config=(u32)(g_glsl_version^440)|((u64)(u32)g_glsl_es<<16)|((u64)(u32)(g_vs_layer_ext^1)<<20)|((u64)(u32)(g_rs_binding^83)<<24)|((u64)np<<56);
  u64 v[3]={hash,((u64)(u32)stage<<32)|key2,TR_VERSION};return fast_hash((const u8*)input,sizeof *input,0)^fast_hash((const u8*)v,sizeof v,0)^(config*0x9E3779B97F4A7C15ull);
}
static Translated*translated_get(u64 key){
  for(Translated*t=translated[(u32)(key^(key>>32))&511];t;t=t->next)if(t->key==key){
    int ok=1;for(u32 i=0;i<t->ndep;i++){u32 v;if(!sh_cb_read(t->dep[i].idx,t->dep[i].off,&v)||v!=t->dep[i].value){ok=0;break;}}
    if(ok){translated_hits++;return t;}
  }return NULL;
}
static void translated_save(u64 key,const ShaderInfo*si,const char*src){
  if(!src||trans_overflow)return;u32 n=(u32)strlen(src);Translated*t=calloc(1,sizeof*t);t->key=key;t->si=*si;t->src=malloc((size_t)n+1);memcpy(t->src,src,(size_t)n+1);t->ndep=trans_ndep;memcpy(t->dep,trans_dep,t->ndep*sizeof(TransDep));translated_put(t);
  u32 hd[5]={0x544c4753,TR_VERSION,sizeof(ShaderInfo),n,t->ndep};size_t bytes=sizeof hd+8+sizeof *si+t->ndep*sizeof(TransDep)+n;u8*d=malloc(bytes),*q=d;
  memcpy(q,hd,sizeof hd);q+=sizeof hd;memcpy(q,&key,8);q+=8;memcpy(q,si,sizeof *si);q+=sizeof *si;memcpy(q,t->dep,t->ndep*sizeof(TransDep));q+=t->ndep*sizeof(TransDep);memcpy(q,src,n);
  aw_write(TRANSLATED_PATH,d,bytes,1);free(d);
}

static char* sh_post(char* src, int stage){
  /* before every return: a float colour output holding a NaN becomes 0 (#46: Intel's OpenGL rasterises the Flash Shift
     trail's primitives with NaN positions that the console and NVIDIA drop; their NaN colour spread through the glow
     passes into a black block; 0 with alpha 0 adds nothing under the game's blending), then the alpha test */
  if(stage==ST_FS && src){ char* p=strstr(src,"void main(){"); if(p){ size_t pre=p-src;
      char ep[1024]; int n=sprintf(ep,"{ ");
      for(int rt=0;rt<8;rt++){ char d[40]; sprintf(d,"out vec4 frag_color%d;",rt);
        if(strstr(src,d)) n+=sprintf(ep+n,"if(any(isnan(frag_color%d))) frag_color%d = vec4(0.0); ",rt,rt); }
      int at=strstr(src,"out vec4 frag_color0;")!=NULL;
      if(at) n+=sprintf(ep+n,"if(swr_at.x!=0.0 && !swr_atest(frag_color0.w)) discard; ");
      sprintf(ep+n,"return; }");
      const char* fn=at? "uniform vec4 swr_at;\nbool swr_atest(float a){ int f=int(swr_at.y); float r=swr_at.z;\n"
        "  if(f==0) return false; if(f==1) return a<r; if(f==2) return a==r; if(f==3) return a<=r; if(f==4) return a>r; if(f==5) return a!=r; if(f==6) return a>=r; return true; }\n" : "";
      size_t nret=0; for(const char* r=p; (r=strstr(r,"return;")); r+=7) nret++;
      char* out=malloc(strlen(src)+strlen(fn)+nret*strlen(ep)+64); memcpy(out,src,pre); out[pre]=0; strcat(out,fn); char* o=out+strlen(out); const char* q2=p;
      while(*q2){ if(!strncmp(q2,"return;",7)){ o+=sprintf(o,"%s",ep); q2+=7; } else *o++=*q2++; }
      *o=0; free(src); src=out; } }
  /* Y flip */
  if(stage==ST_VS && src){ char* p=strstr(src,"void main(){"); if(p){ size_t pre=p-src; char* ns=malloc(strlen(src)+512);
      memcpy(ns,src,pre); ns[pre]=0; strcat(ns,"uniform vec4 swr_vp;\n"); strcat(ns,p); free(src); src=ns;
      /* patch every return */
      char* out=malloc(strlen(src)*3+64); char* o=out; const char* q2=src;
      while(*q2){ if(!strncmp(q2,"return;",7)){ o+=sprintf(o,"{ gl_Position.y *= swr_vp.x; if(swr_vp.y!=0.0) gl_Position.z = gl_Position.z*2.0 - gl_Position.w; return; }"); q2+=7; } else *o++=*q2++; }
      *o=0; free(src); src=out; } }
  return src; }

/* AMD's Windows OpenGL driver (GL_VENDOR "ATI Technologies Inc.") crashes in the first gameplay frames on RDNA3 and newer
   cards, on a thread of its own while ours is in SwapBuffers or, with renderer=vulkan, in the flush that hands the picture to
   Vulkan (#12 #39 #49 #55 #71 #152; no such card here, so nothing below is a confirmed fix). Two
   precautions, each on by default with that driver only and with a switch of its own for testers:
   SWR_GL_LOOP_EXIT=0|1     fragment programs with a loop: helper lanes leave it after 64 rounds, every lane after 1024
                            (16384 otherwise), so a lane that never meets its exit can't keep the GPU busy
   SWR_GL_PRESENT_COPY=0|1  the window pass draws from a copy of the finished picture: the game's own render target gets no
                            texture parameter changes right before the present (present_copy) */
static int gl_vendor_ati(void){ static int v=-1; if(v<0){ const char* s=(const char*)glGetString(GL_VENDOR); v= s && !strncmp(s,"ATI",3); } return v; }
static int amd_care(const char* env){ const char* e=getenv(env); return e? atoi(e)!=0 : !g_gles && gl_vendor_ati(); }
static char* sh_loop_exit(char* src){   /* after the translation cache, so its entries stay the same; the program cache is keyed by the text */
  static int on=-1; if(on<0) on=amd_care("SWR_GL_LOOP_EXIT");
  static const char g0[]="if(++guard_ > 16384u) ", v0[]="#version 440 core";
  char* p= on && src? strstr(src,g0) : NULL; if(!p || strncmp(src,v0,sizeof v0-1)) return src;
  GLint mj=0, mn=0; glGetIntegerv(GL_MAJOR_VERSION,&mj); glGetIntegerv(GL_MINOR_VERSION,&mn); int help= mj>4 || (mj==4 && mn>=5);   /* gl_HelperInvocation: GLSL 4.50 */
  const char* g1= help? "if(++guard_ > 1024u || (gl_HelperInvocation && guard_ > 64u)) " : "if(++guard_ > 1024u) ";
  size_t pre=(size_t)(p-src); char* o=malloc(strlen(src)+strlen(g1)+1); memcpy(o,src,pre); strcpy(o+pre,g1); strcat(o+pre,p+sizeof g0-1); if(help) o[10]='5';   /* 440 -> 450 */
  free(src); static int said; if(!said++) LOG("gpu: fragment programs with a loop: %severy lane leaves it after 1024 rounds (SWR_GL_LOOP_EXIT=0 turns this off)\n",help? "helper lanes leave it after 64 rounds, " : "");
  return o; }

/* The AMD test's other ways to write the shaders (issue #12, dread_ui/fe_amdtest.inc): each takes one thing out that all of
   ours have in common. The program cache is keyed by the text, so these binaries stay apart */
static char* sh_swap(char* s, const char* a, const char* b){   /* every a in s becomes b */
  size_t la=strlen(a), lb=strlen(b), n=0; for(const char* p=s;(p=strstr(p,a));p+=la) n++; if(!n) return s;
  char* o=malloc(strlen(s)+n*(lb>la? lb-la : 0)+1); if(!o) return s; char* q=o; const char* p=s;
  for(const char* e;(e=strstr(p,a));p=e+la){ memcpy(q,p,(size_t)(e-p)); q+=e-p; memcpy(q,b,lb); q+=lb; } strcpy(q,p); free(s); return o; }
static char* sh_amd_test(char* src, u64 h){
  static int ubo=-1, inv, uni; if(ubo<0){ inv=getenv("SWR_GL_NO_INVARIANT")!=NULL; uni=getenv("SWR_GL_NO_UNIFORMS")!=NULL; ubo=getenv("SWR_GL_SMALL_UBO")!=NULL;
    if(ubo) LOG("shaders: uniform blocks of 16 KB instead of 64 (SWR_GL_SMALL_UBO)\n");
    if(inv) LOG("shaders: no invariant or precise (SWR_GL_NO_INVARIANT)\n");
    if(uni) LOG("shaders: no plain uniforms, constants instead: no alpha test, one way up (SWR_GL_NO_UNIFORMS)\n"); }
  if(!src) return src;
  static int spare=-1, outs; if(spare<0){ outs=getenv("SWR_GL_TRIM_OUTPUTS")!=NULL; spare=getenv("SWR_GL_NO_SPARE")!=NULL;
    if(spare) LOG("shaders: no declarations nothing uses: the resolution block, clip distances (SWR_GL_NO_SPARE)\n");
    if(outs) LOG("shaders: vertex shaders e37c7231 and a4ec060f write only the output their fragment shaders read (SWR_GL_TRIM_OUTPUTS)\n"); }
  if(spare){ char* b=strstr(src,"uniform SWR_RS"); char* e= b? strchr(b,'\n') : NULL;
    if(e && !strstr(e,"swr_rs")){ while(b>src && b[-1]!='\n') b--; memmove(b,e+1,strlen(e+1)+1); }
    char* c=strstr(src,"gl_ClipDistance["); if(c && !strstr(c+1,"gl_ClipDistance[")) src=sh_swap(src," float gl_ClipDistance[8]; };"," };"); }
  if(outs && (h==0xe37c72319055e926ull || h==0xa4ec060fef8ab0d7ull)){   /* the others become plain variables; .zw of the one left were never written */
    static const char* const L[4]={"layout(location=0) out vec4 out_attr0;","layout(location=2) out vec4 out_attr2;","layout(location=3) out vec4 out_attr3;","layout(location=4) out vec4 out_attr4;"};
    for(int i=0;i<4;i++) src=sh_swap(src,L[i],L[i]+sizeof "layout(location=0) out"-1);
    src=sh_swap(src,"void main(){\n","void main(){\n  out_attr1=vec4(0.0);\n"); }
  if(ubo) src=sh_swap(src,"{ vec4 d[4096]; }","{ vec4 d[1024]; }");
  if(inv){ src=sh_swap(src,"invariant gl_Position;\n",""); src=sh_swap(src,"invariant ",""); src=sh_swap(src,"precise ",""); }
  if(uni){ src=sh_swap(src,"uniform vec4 swr_vp;","const vec4 swr_vp=vec4(1.0,0.0,0.0,0.0);"); src=sh_swap(src,"uniform vec4 swr_at;","const vec4 swr_at=vec4(0.0);"); }
  return src; }
/* SWR_GL_NO_OPT=1 (AMD test): every shader asks the driver to compile it without optimizing. A crash that goes away
   with it is the driver's optimizer's */
static char* sh_no_opt(char* src, u64 h){
  static int on=-1; if(on<0){ on=getenv("SWR_GL_NO_OPT")!=NULL; if(on) LOG("shaders: the driver is asked not to optimize them (SWR_GL_NO_OPT)\n"); }
  src=sh_amd_test(src,h);
  char* p= on && src? strchr(src,'\n') : NULL; if(!p) return src;
  static const char g[]="#pragma optimize(off)\n"; size_t pre=(size_t)(p+1-src); char* o=malloc(strlen(src)+sizeof g);
  memcpy(o,src,pre); strcpy(o+pre,g); strcat(o+pre,p+1); free(src); return o; }

static Sh* shader_get(u64 gva_code, int stage, u32 attr_int, u32 attr_sint){
  st_shaders++; g_sh_bind= stage==ST_VS? 0 : 4; g_shader_cb_read=sh_cb_read; /* BRX table is only used to mark targets, length doesn't change */
  u32 key2= stage==ST_VS? (attr_int^(attr_sint*31)) : (attr_int*0x9E3779B1u ^ attr_sint*0x85EBCA6Bu ^ g_fs_rtk);
  ShA* ca=&sha[(u32)((gva_code>>6)^(gva_code>>18)^((u64)key2*0x9E3779B1u)^((u32)stage<<11))&4095];
  if(ca->s && ca->gva==gva_code && ca->stage==stage && ca->key2==key2){
    if(ca->epoch==g_submit_epoch){ st_sh_fast++; return ca->s; }
    Sh* s=ca->s; u8* p=gmem_ptr(gva_code,s->clen); u64 q;
    if(p) q=fast_hash(p,s->clen,0); else { u8* t2=malloc(s->clen? s->clen : 1); gmem_read(gva_code,t2,s->clen); q=fast_hash(t2,s->clen,0); free(t2); }
    if(q==s->qh){ ca->epoch=g_submit_epoch; st_sh_fast++; return s; } }
  u8* code=gmem_ptr(gva_code,0x10000); u8* tmp=NULL;
  if(!code){ tmp=malloc(0x10000); gmem_read(gva_code,tmp,0x10000); code=tmp; }
  u64 hash_start=plat_ns();u32 len; u64 h=shader_hash(code,0x10000,&len);shader_hash_ns+=plat_ns()-hash_start;
  for(Sh* s=shh[h&1023];s;s=s->next) if(s->hash==h && s->stage==stage && s->key2==key2){
    ca->gva=gva_code; ca->key2=key2; ca->stage=stage; ca->epoch=g_submit_epoch; ca->s=s; free(tmp); return s; }
  Sh* s=calloc(1,sizeof *s); s->hash=h; s->stage=stage; s->key2=key2; st_sh_new++;
  s->clen=len; s->qh=fast_hash(code,len,0);
  ca->gva=gva_code; ca->key2=key2; ca->stage=stage; ca->epoch=g_submit_epoch; ca->s=s;
  if(stage==ST_FS){ s->si.tex_int_mask=attr_int; s->si.tex_sint_mask=attr_sint; s->si.rt_int_mask=g_fs_rtm; s->si.rt_sint_mask=g_fs_rts; }
  else { s->si.attr_int_mask=attr_int; s->si.attr_sint_mask=attr_sint; }
  u64 trans_start=plat_ns();u64 trans_key=translated_key(h,stage,key2,&s->si);Translated*cached=translated_get(trans_key);
  char*src=NULL;trans_ndep=0;trans_overflow=0;
  if(cached){s->si=cached->si;src=malloc(strlen(cached->src)+1);strcpy(src,cached->src);}
  else {g_shader_cb_read=trans_cb_read;src=shader_to_glsl(code,0x10000,stage,&s->si);g_shader_cb_read=sh_cb_read;}
  if(cached)shader_reuse_ns+=plat_ns()-trans_start;else shader_translate_ns+=plat_ns()-trans_start;
  /* dump shaders with indirect branches (code + cbufs) for offline analysis */
  { extern int g_opt_diag; if(g_opt_diag && src && strstr(src,"uint t_ = uint(")){ static int nb; if(nb<24){ nb++; path_mkdir(SP_LOGS,"captures"); path_mkdir(SP_LOGS,"captures/failed"); char fp[400];
      snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_%s.bin",path_cwd(SP_LOGS),(unsigned long long)h,stage==ST_VS?"vs":"fs"); FILE* f=fopen(fp,"wb"); if(f){ fwrite(code,1,0x10000,f); fclose(f); }
      sh_dump_cbs(h);
      u32* rr=g_last_r3d; if(rr){ snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_stages.txt",path_cwd(SP_LOGS),(unsigned long long)h); f=fopen(fp,"w");
        if(f){ for(int k=0;k<6;k++) fprintf(f,"slot %d: cfg=%08x offset=%08x\n",k,rr[0x800+k*0x10],rr[0x801+k*0x10]); fclose(f); } } } } }
  if(stage!=ST_FS) s->si.attr_sint_mask=attr_sint;
  if(s->si.unsupported) WARN("shader %016llx: %d untranslated instructions (first: %s)\n",(unsigned long long)h,s->si.unsupported,s->si.first_unsupported);
  if(s->si.unsupported && strstr(s->si.first_unsupported,"untracked")){ static int nd; if(nd<8){ nd++; char fp[400]; path_mkdir(SP_LOGS,"captures"); path_mkdir(SP_LOGS,"captures/failed");
      snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_%s.bin",path_cwd(SP_LOGS),(unsigned long long)h,stage==ST_VS?"vs":"fs"); aw_write(fp,code,0x10000,0);
      LOG("shader %016llx saved to %s (send it so the missing texture can be analyzed)\n",(unsigned long long)h,fp); } }
  if(!cached){src=sh_post(src,stage);translated_save(trans_key,&s->si,src);}
  GLenum ty= stage==ST_VS? GL_VERTEX_SHADER : stage==ST_FS? GL_FRAGMENT_SHADER : stage==ST_GS? GL_GEOMETRY_SHADER : stage==ST_CS? GL_COMPUTE_SHADER : stage==ST_TCS? GL_TESS_CONTROL_SHADER : GL_TESS_EVALUATION_SHADER;
  (void)ty; if(!src) s->failed=1;
  if(stage==ST_VS) src=dlg_vs_xfb(src);   /* DLAA: positions captured for motion vectors */
  else if(stage==ST_FS) src=sr_fs_spec(sh_loop_exit(src));
  src=sh_no_opt(src,h);
  { const char* rd=getenv("SWR_GLSL_REPLACE_DIR");   /* test: <dir>/shader_<hash>_<stage>.glsl replaces the translation */
    if(rd && src){ char pth[1024]; snprintf(pth,sizeof pth,"%s/shader_%016llx_%d.glsl",rd,(unsigned long long)h,stage); FILE* f=fopen(pth,"rb");
      if(f){ fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET); char* t=malloc(n+1); n=(long)fread(t,1,n,f); t[n]=0; fclose(f); free(src); src=t; LOG("shader %016llx: GLSL replaced from %s\n",(unsigned long long)h,pth); } } }
  s->src=src; src=NULL;   /* only compiled if it isn't in the disk cache */
  s->xfb= stage==ST_VS && s->src && strstr(s->src,"xfb_offset")!=NULL; s->spc= stage==ST_FS && ssr_started() && s->src && strstr(s->src,"swr_spc(")!=NULL;
  { static int dump=-1; if(dump<0){ dump=getenv("SWR_DUMP_SHADERS")!=NULL; } if(dump && s->src){ char pth[256]; snprintf(pth,sizeof pth,"shader_%016llx_%d_%06llx.glsl",(unsigned long long)h,stage,(unsigned long long)(gva_code&0xffffff)); FILE* f=fopen(pth,"w"); if(f){ fputs(s->src,f); fclose(f);} } }
  free(src); free(tmp);
  s->next=shh[h&1023]; shh[h&1023]=s; return s; }

/* deferred compile + on-disk program binaries */
static int sh_ensure(Sh* s){
  if(s->gl) return 1; if(s->failed || !s->src) return 0;
  GLenum ty= s->stage==ST_VS? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER; char err[4096]; err[0]=0;
  s->gl=compile(ty,s->src,err,sizeof err);
  if(!s->gl){ s->failed=1; WARN("shader %016llx (stage %d) failed to compile:\n%s\n",(unsigned long long)s->hash,s->stage,err); if(g_verbose>=2) WARN("---- GLSL ----\n%s\n",s->src); return 0; }
  return 1; }
static int g_pcache=-1; static char g_pc_tag[64];
static volatile u64 g_cmp_ns, g_cmp_n, g_cmp_max, g_bin_n, g_bin_ns;
static void aw_write(const char*,const void*,size_t,int);
typedef struct WarmStage { u64 key; GLuint program; GLint uloc; struct WarmStage* next; } WarmStage;
static WarmStage* warm_stages[512];static u32 warm_stage_count,warm_stage_used;
static void warm_stage_put(u64 key,GLuint program,GLint uloc){
  u32 h=(u32)(key^(key>>32))&511;WarmStage*w=malloc(sizeof *w);
  w->key=key;w->program=program;w->uloc=uloc;w->next=warm_stages[h];warm_stages[h]=w;warm_stage_count++;
}
static GLuint warm_stage_take(u64 key,GLint*uloc){
  u32 h=(u32)(key^(key>>32))&511;
  for(WarmStage*w=warm_stages[h];w;w=w->next)if(w->key==key&&w->program){GLuint p=w->program;*uloc=w->uloc;w->program=0;warm_stage_used++;return p;}
  return 0;
}
/* Shared by synchronous and background paths: metrics must count both. */
static GLuint binary_load(const char*path,int separable){
  u64 start=plat_ns();FILE*f=fopen(path,"rb");if(!f)return 0;
  u32 format=0,length=0;GLuint p=0;GLint ok=0;
  if(fread(&format,4,1,f)==1&&fread(&length,4,1,f)==1&&length&&length<(64u<<20)){
    void*bytes=malloc(length);
    if(bytes&&fread(bytes,1,length,f)==length){p=glCreateProgram();if(separable)p_glProgramParameteri(p,0x8258,GL_TRUE);
      p_glProgramBinary(p,format,bytes,(GLsizei)length);glGetProgramiv(p,GL_LINK_STATUS,&ok);if(!ok){glDeleteProgram(p);p=0;}}
    free(bytes);
  }fclose(f);
  if(ok){__atomic_add_fetch(&g_bin_n,1,__ATOMIC_RELAXED);__atomic_add_fetch(&g_bin_ns,plat_ns()-start,__ATOMIC_RELAXED);}
  else while(glGetError()!=GL_NO_ERROR){}
  return p;
}
/* Disk writes are owned by the writer thread, including program binaries. */
static int g_gl_intel;   /* Intel's OpenGL driver for Windows */
static void binary_save(GLuint p,u64 key,int separable){
  if(g_pcache<=0)return;GLint length=0;GLenum format=0;GLsizei got=0;u8*bytes=NULL;
  /* Intel's driver builds the whole binary to tell its length (over 1 ms, then again for the data): straight into 2 MB there */
  if(g_gl_intel && (bytes=malloc((2u<<20)+8))){ p_glGetProgramBinary(p,2<<20,&got,&format,bytes+8); if(got<=0){ while(glGetError()!=GL_NO_ERROR){} free(bytes); bytes=NULL; } }
  if(!bytes){ glGetProgramiv(p,GL_PROGRAM_BINARY_LENGTH,&length);if(length<=0)return;
    bytes=malloc((size_t)length+8);if(!bytes)return;
    p_glGetProgramBinary(p,length,&got,&format,bytes+8); }
  if(got>0){u32 fm=format,n=(u32)got;memcpy(bytes,&fm,4);memcpy(bytes+4,&n,4);char path[400];
    snprintf(path,sizeof path,"%sshader_cache/%s_%s%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,separable?"s":"",(unsigned long long)key);
    aw_write(path,bytes,(size_t)got+8,0);}
  free(bytes);
}



/* binary cache key is the GLSL text, so a new exe that emits the same source reuses old binaries */
static u64 src_key(Sh* s){ if(!s->skey){ u64 h= s->src? fast_hash((const u8*)s->src,strlen(s->src),0) : s->hash; s->skey=(h^((u64)(s->stage+1)<<58))|1; } return s->skey; }

static u64 prog_key(Sh* vs, Sh* fs){ return src_key(vs)*0x9E3779B97F4A7C15ull ^ src_key(fs)*0xC2B2AE3D27D4EB4Full ^ 0x5E9A0001ull; }

static u64 sh_key(Sh* s){ return src_key(s)*0x9E3779B97F4A7C15ull ^ 0x5E9A0000ull; }
static int g_par=-1;

static void pcache_init(void){
  if(g_pcache<0){ g_pcache= p_glProgramBinary && p_glGetProgramBinary && p_glProgramParameteri;
    if(getenv("SWR_GL_NO_BINARIES")){ g_pcache=0; LOG("shaders: every program compiled from its text, no stored binaries (SWR_GL_NO_BINARIES)\n"); }   /* the AMD test */
    if(g_pcache){ path_mkdir(SP_CACHE,"shader_cache");
      const char* rn=(const char*)glGetString(GL_RENDERER); const char* vv=(const char*)glGetString(GL_VERSION); u64 h=1469598103934665603ull;
      for(const char* q=rn;q&&*q;q++){ h^=(u8)*q; h*=1099511628211ull; } for(const char* q=vv;q&&*q;q++){ h^=(u8)*q; h*=1099511628211ull; }
      snprintf(g_pc_tag,sizeof g_pc_tag,"%08x",(u32)(h^(h>>32))); } } }
/* ---- old files in shader_cache. Every translator version has its own translated file, pack and pre-build list, and
   the program binaries carry the driver's tag: what an update of the game or of the graphics driver leaves behind is
   never read again (each set ~30-100 MB). Only exact names are touched */
static int hex_run(const char* s, int n){ for(int i=0;i<n;i++) if(!((s[i]>='0' && s[i]<='9') || (s[i]>='a' && s[i]<='f'))) return 0; return 1; }
static int cache_old_version(const char* n){   /* translated_v5175.bin, shader_pack_v4.bin, shader_pack_v5175.bin, prebuilt_<tag>.txt, prebuilt_<tag>_5175.txt (or _5175_ssr) */
  size_t l=strlen(n); const char* v=NULL;
  if(l==20 && !strncmp(n,"translated_v",12) && hex_run(n+12,4) && !strcmp(n+16,".bin")) v=n+12;
  else if(l==18 && !strncmp(n,"shader_pack_v",13) && n[13]>='1' && n[13]<='9' && !strcmp(n+14,".bin")) return 1;
  else if(l==21 && !strncmp(n,"shader_pack_v",13) && hex_run(n+13,4) && !strcmp(n+17,".bin")) v=n+13;
  else if(l==21 && !strncmp(n,"prebuilt_",9) && hex_run(n+9,8) && !strcmp(n+17,".txt")) return 1;
  else if(!strncmp(n,"prebuilt_",9) && hex_run(n+9,8) && n[17]=='_' && hex_run(n+18,4) && (!strcmp(n+22,".txt") || !strcmp(n+22,"_ssr.txt"))) v=n+18;
  return v && strtoul(v,NULL,16)<TR_VERSION; }
static const char* cache_tag_of(const char* n){   /* <tag>_<key>.bin, <tag>_s<key>.bin, prebuilt_<tag>_<version>.txt: where the 8 digits of the tag start, else NULL */
  size_t l=strlen(n);
  if(l==29 && hex_run(n,8) && n[8]=='_' && hex_run(n+9,16) && !strcmp(n+25,".bin")) return n;
  if(l==30 && hex_run(n,8) && n[8]=='_' && n[9]=='s' && hex_run(n+10,16) && !strcmp(n+26,".bin")) return n;
  if(!strncmp(n,"prebuilt_",9) && hex_run(n+9,8) && n[17]=='_' && hex_run(n+18,4) && (!strcmp(n+22,".txt") || !strcmp(n+22,"_ssr.txt"))) return n+9;
  return NULL; }
/* gl_driver.txt = a line "<tag> <GPU>" per driver whose binaries are kept. A new tag drops the last driver of the same
   GPU and binaries no line knows; another GPU of this PC (a laptop's two) keeps its own. Without the file (first start of
   this version) nothing is known about other drivers: their binaries stay. The GPU's name ends at " (":
   Mesa writes its versions behind that */
static void cache_tidy(void){
  if(g_pcache<=0) return;
  char dir[400], lp[420], ren[200], keep[16][9], line[260], out[4600]; int nk=1, listed=0, known=0, on=0; u32 gone=0; u64 mb=0;
  snprintf(dir,sizeof dir,"%sshader_cache",path_cwd(SP_CACHE)); snprintf(lp,sizeof lp,"%s/gl_driver.txt",dir);
  const char* rn=(const char*)glGetString(GL_RENDERER); snprintf(ren,sizeof ren,"%s",rn? rn : "?");
  { char* q=strstr(ren," ("); if(q) *q=0; for(q=ren;*q;q++) if(*q=='\n' || *q=='\r') *q=' '; }
  snprintf(keep[0],9,"%.8s",g_pc_tag);
  on=snprintf(out,sizeof out,"%s %s\n",g_pc_tag,ren);
  FILE* f=fopen(lp,"rb");
  if(f){ known=1; while(fgets(line,sizeof line,f)){ line[strcspn(line,"\r\n")]=0; if(!hex_run(line,8) || line[8]!=' ') continue;
      if(!strncmp(line,g_pc_tag,8)){ listed=1; continue; }
      if(!strcmp(line+9,ren) || nk>=16) continue;   /* this GPU with its driver from before the update */
      memcpy(keep[nk],line,8); keep[nk++][8]=0; on+=snprintf(out+on,sizeof out-on,"%s\n",line); }
    fclose(f); }
  PDir d; if(plat_dir_open(&d,dir)) return;
  while(plat_dir_next(&d)){ if(d.is_dir) continue;
    int del=cache_old_version(d.name);
    if(!del && !listed && known){ const char* t=cache_tag_of(d.name); if(t){ del=1; for(int i=0;i<nk;i++) if(!strncmp(t,keep[i],8)) del=0; } }
    if(!del) continue;
    char p[960]; snprintf(p,sizeof p,"%s/%s",dir,d.name); if(!remove(p)){ gone++; mb+=d.size; } }
  plat_dir_close(&d);
  if(!listed && (f=fopen(lp,"wb"))){ fputs(out,f); fclose(f); }
  if(gone) LOG("shaders: %u files of older versions or graphics drivers removed from the shader cache (%.1f MB)\n",gone,mb/1048576.0); }
static void pack_add(u64 key, Sh* vs, Sh* fs);
static void pack_add_sh(u64 key, Sh* s);

static int sh_start(Sh* s){ if(s->gl) return 1; if(s->failed || !s->src) return 0;
  s->gl=glCreateShader(s->stage==ST_VS? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER); const char* src=s->src; glShaderSource(s->gl,1,&src,NULL); glCompileShader(s->gl); return 1; }
static GLuint prog_finish(Sh* vs, Sh* fs, GLuint p);
static u64 prog_key(Sh* vs, Sh* fs);
static int prog_cached(Sh* vs, Sh* fs);

static GLuint prog_build(Sh* vs, Sh* fs, int* pending){
  if(!vs || !fs || vs->failed || fs->failed) return 0;
  pcache_init();
  char path[400]; u64 key=prog_key(vs,fs);
  if(g_pcache){ snprintf(path,sizeof path,"%sshader_cache/%s_%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);
    GLuint p=binary_load(path,0);if(p){pack_add(key,vs,fs);return p;} }
  if(g_par>0 && pending){ /* parallel compile: kick it off, poll on later draws */
    if(!sh_start(vs) || !sh_start(fs)) return 0;
    GLuint p=glCreateProgram(); glAttachShader(p,vs->gl); glAttachShader(p,fs->gl);
    if(g_pcache) p_glProgramParameteri(p,GL_PROGRAM_BINARY_RETRIEVABLE_HINT,GL_TRUE);
    glLinkProgram(p); *pending=1; return p; }
  if(!sh_ensure(vs) || !sh_ensure(fs)) return 0;
  GLuint p=glCreateProgram(); glAttachShader(p,vs->gl); glAttachShader(p,fs->gl);
  if(g_pcache) p_glProgramParameteri(p,GL_PROGRAM_BINARY_RETRIEVABLE_HINT,GL_TRUE);
  glLinkProgram(p); return prog_finish(vs,fs,p); }

static GLuint prog_finish(Sh* vs, Sh* fs, GLuint p){
  char path[400]; u64 key=prog_key(vs,fs); if(g_pcache) snprintf(path,sizeof path,"%sshader_cache/%s_%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);
  GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok);
  if(!ok){ Sh* ss[2]={vs,fs}; for(int k=0;k<2;k++){ GLint cok=1; glGetShaderiv(ss[k]->gl,GL_COMPILE_STATUS,&cok);
      if(!cok){ char e[4096]; glGetShaderInfoLog(ss[k]->gl,sizeof e,NULL,e); WARN("shader %016llx (stage %d) failed to compile:\n%s\n",(unsigned long long)ss[k]->hash,ss[k]->stage,e); ss[k]->failed=1; } } }
  if(!ok){ char log[2048]; glGetProgramInfoLog(p,2048,NULL,log); WARN("GL link: %s\n",log); glDeleteProgram(p);
    static int nd; if(nd<12 && vs->src && fs->src){ nd++; path_mkdir(SP_LOGS,"captures"); path_mkdir(SP_LOGS,"captures/failed"); char fp[400];
      snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_vs.glsl",path_cwd(SP_LOGS),(unsigned long long)vs->hash); FILE* f=fopen(fp,"w"); if(f){ fputs(vs->src,f); fclose(f); }
      snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_fs.glsl",path_cwd(SP_LOGS),(unsigned long long)fs->hash); f=fopen(fp,"w"); if(f){ fputs(fs->src,f); fclose(f); } }
    return 0; }
  pack_add(key,vs,fs);
  binary_save(p,key,0);
  return p; }

/* ============================================================ shader compile thread
   second shared context that compiles + links, so the GPU thread never blocks on the driver compiler.
   draws whose program isn't ready yet get skipped for a few frames */
static int prog_cached(Sh* vs, Sh* fs){ pcache_init(); if(g_pcache<=0) return 0; char path[400]; snprintf(path,sizeof path,"%sshader_cache/%s_%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)prog_key(vs,fs)); FILE* f=fopen(path,"rb"); if(!f) return 0; fclose(f); return 1; }
typedef struct WJob { const char* vs; const char* fs; char* own_vs; char* own_fs; u64 key; volatile int state; GLuint prog; int keep; int sep; GLenum stype; char log[1536]; int try_bin; char bin_path[400]; } WJob;
#define WQN 8192
typedef struct { WJob* volatile e[WQN]; volatile u32 h, t; } WRing;
static WRing wq_hi, wq_lo; static volatile int g_worker;   /* 0 not started, 1 running, -1 unavailable */
static int wr_push(WRing* r, WJob* j){ u32 t=__atomic_load_n(&r->t,__ATOMIC_RELAXED), h=__atomic_load_n(&r->h,__ATOMIC_ACQUIRE); if(t-h>=WQN) return 0;
  r->e[t%WQN]=j; __atomic_store_n(&r->t,t+1,__ATOMIC_RELEASE); return 1; }

static WJob* wr_pop(WRing* r){ u32 h=__atomic_load_n(&r->h,__ATOMIC_RELAXED), t=__atomic_load_n(&r->t,__ATOMIC_ACQUIRE); if(h==t) return NULL;
  WJob* j=r->e[h%WQN]; __atomic_store_n(&r->h,h+1,__ATOMIC_RELEASE); return j; }
extern int backend_gl_worker_current(void);

static void shader_worker(void* arg){ plat_diag_role("shader-worker");
  (void)arg; if(!backend_gl_worker_current()){ __atomic_store_n(&g_worker,-1,__ATOMIC_RELEASE); return; }
  __atomic_store_n(&g_worker,1,__ATOMIC_RELEASE);
  { extern int g_opt_cmp_low; if(g_opt_cmp_low) plat_thread_low_priority(); }   /* only use the CPU the game isn't using */
  for(;;){
    WJob* j=wr_pop(&wq_hi); int lo=0; if(!j){ j=wr_pop(&wq_lo); lo=1; }
    if(!j){ plat_sleep_ns(1000000); continue; }
    u64 tc0=plat_ns();
    if(j->try_bin){GLuint p=binary_load(j->bin_path,j->sep);if(p){glFinish();j->prog=p;__atomic_store_n(&j->state,1,__ATOMIC_RELEASE);continue;}}
    GLuint a=glCreateShader(j->sep? j->stype : GL_VERTEX_SHADER), b= j->sep? 0 : glCreateShader(GL_FRAGMENT_SHADER);
    const char* s1=j->vs; const char* s2=j->fs; glShaderSource(a,1,&s1,NULL); glCompileShader(a); if(b){ glShaderSource(b,1,&s2,NULL); glCompileShader(b); }
    GLuint p=glCreateProgram(); glAttachShader(p,a); if(b) glAttachShader(p,b);
    if(j->sep) p_glProgramParameteri(p,0x8258 /* GL_PROGRAM_SEPARABLE */,GL_TRUE);
    if(g_pcache>0) p_glProgramParameteri(p,GL_PROGRAM_BINARY_RETRIEVABLE_HINT,GL_TRUE);
    glLinkProgram(p); GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if(!ok){ GLint c=1; char e[1024]; e[0]=0; glGetShaderiv(a,GL_COMPILE_STATUS,&c); if(!c){ glGetShaderInfoLog(a,sizeof e,NULL,e); snprintf(j->log,sizeof j->log,"%s: %s",j->sep? (j->stype==GL_VERTEX_SHADER? "VS" : "FS") : "VS",e); }
      else if(b && (glGetShaderiv(b,GL_COMPILE_STATUS,&c),!c)){ glGetShaderInfoLog(b,sizeof e,NULL,e); snprintf(j->log,sizeof j->log,"FS: %s",e); } else glGetProgramInfoLog(p,sizeof j->log,NULL,j->log);
      glDeleteProgram(p); p=0; }
    else binary_save(p,j->key,j->sep);
    glDeleteShader(a); if(b) glDeleteShader(b);   /* flagged for deletion, freed together with the program */
    if(p && !j->keep){ glDeleteProgram(p); p=0; }
    glFinish();
    { u64 dt=plat_ns()-tc0; __atomic_add_fetch(&g_cmp_ns,dt,__ATOMIC_RELAXED); __atomic_add_fetch(&g_cmp_n,1,__ATOMIC_RELAXED); if(dt>g_cmp_max) g_cmp_max=dt; }
    j->prog=p; __atomic_store_n(&j->state, ok? 1 : 2, __ATOMIC_RELEASE);
    if(lo) plat_sleep_ns(2000000);   /* background work yields to the game */
  } }

static void worker_start(void){
  if(getenv("SWR_SYNC_SHADERS")){ g_worker=-1; return; }
  if(plat_thread(shader_worker,NULL,8u<<20)){ g_worker=-1; return; }
  u64 t0=plat_ns(); while(!__atomic_load_n(&g_worker,__ATOMIC_ACQUIRE) && plat_ns()-t0<2000000000ull) plat_sleep_ns(1000000);
  if(g_worker!=1) g_worker=-1;
  LOG("shaders: compiler thread %s\n",g_worker==1? "active (shaders compile in the background without freezing the game)" : "not available (shaders compile on the GPU thread)"); }
/* ============================================================ separable programs
   one program per shader stage, compiled once; draws just bind the stages instead of linking every
   vs+fs combination */
static int g_sep=-1; static GLuint g_pipe; static int g_pipe_on; static GLuint g_pipe_vs, g_pipe_fs;
typedef void (APIENTRY*PFN_UPS_)(GLuint,GLbitfield,GLuint); typedef void (APIENTRY*PFN_BPP_)(GLuint); typedef void (APIENTRY*PFN_GPP_)(GLsizei,GLuint*);
static PFN_UPS_ p_ups; static PFN_BPP_ p_bpp;

static void sh_uloc(Sh* s){u64 start=plat_ns(); s->uloc= s->sp? glGetUniformLocation(s->sp, s->stage==ST_VS? "swr_vp" : "swr_at") : -1;shader_uniform_ns+=plat_ns()-start; }

static int sh_sep_ready(Sh* s){
  if(s->sps>=2) return 1;
  if(s->sps==1){ int st=__atomic_load_n(&s->sj->state,__ATOMIC_ACQUIRE); if(!st) return 0;
    struct WJob* j=s->sj; s->sj=NULL;
    if(st==1){ s->sp=j->prog; s->sps=2; pack_add_sh(j->key,s); }
    else { s->sp=0; s->sps=3; WARN("shader %016llx (stage %d) failed to compile: %s\n",(unsigned long long)s->hash,s->stage,j->log);
      static int nd; if(nd<16 && s->src){ nd++; path_mkdir(SP_LOGS,"captures"); path_mkdir(SP_LOGS,"captures/failed"); char fp[400];
        snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_%s.glsl",path_cwd(SP_LOGS),(unsigned long long)s->hash,s->stage==ST_VS?"vs":"fs"); FILE* f=fopen(fp,"w"); if(f){ fputs(s->src,f); fclose(f); } } }
    free(j); sh_uloc(s); return 1; }
  s->sps=3; if(s->failed || !s->src) return 1;
  u64 key=sh_key(s); pcache_init();
  {GLuint p=warm_stage_take(key,&s->uloc);if(p){s->sp=p;s->sps=2;return 1;}}

  if(g_worker==1){ /* disk binary or compile, both on the compile thread */
    struct WJob* j=calloc(1,sizeof *j); j->vs=s->src; j->key=key; j->keep=1; j->sep=1; j->stype= s->stage==ST_VS? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
    if(g_pcache>0){ j->try_bin=1; snprintf(j->bin_path,sizeof j->bin_path,"%sshader_cache/%s_s%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key); }
    if(wr_push(&wq_hi,j)){ s->sj=j; s->sps=1; return 0; }
    free(j); }
  if(g_pcache>0){char path[400];snprintf(path,sizeof path,"%sshader_cache/%s_s%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);
    GLuint p=binary_load(path,1);if(p){s->sp=p;s->sps=2;sh_uloc(s);pack_add_sh(key,s);return 1;}}
  struct WJob* j=calloc(1,sizeof *j); j->vs=s->src; j->key=key; j->keep=1; j->sep=1; j->stype= s->stage==ST_VS? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
  if(g_worker==1 && wr_push(&wq_hi,j)){ s->sj=j; s->sps=1; return 0; }
  /* no compile thread, do it inline */
  u64 inline_start=plat_ns();
  GLuint a=glCreateShader(j->stype); const char* s1=s->src; glShaderSource(a,1,&s1,NULL); glCompileShader(a);
  GLuint p=glCreateProgram(); glAttachShader(p,a); p_glProgramParameteri(p,0x8258,GL_TRUE); if(g_pcache>0) p_glProgramParameteri(p,GL_PROGRAM_BINARY_RETRIEVABLE_HINT,GL_TRUE);
  glLinkProgram(p); glDeleteShader(a); GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok);
  if(!ok){ glGetProgramInfoLog(p,sizeof j->log,NULL,j->log); WARN("shader %016llx failed to compile: %s\n",(unsigned long long)s->hash,j->log); glDeleteProgram(p); p=0; }
  else binary_save(p,key,1);
  {u64 dt=plat_ns()-inline_start;__atomic_add_fetch(&g_cmp_ns,dt,__ATOMIC_RELAXED);__atomic_add_fetch(&g_cmp_n,1,__ATOMIC_RELAXED);if(dt>g_cmp_max)g_cmp_max=dt;}
  free(j); s->sp=p; s->sps= p? 2 : 3; sh_uloc(s); if(p) pack_add_sh(key,s); return 1; }

static void sep_init(void){
  g_sep=0; if(g_gles || getenv("SWR_NO_SEP") || !p_glProgramParameteri) goto out;
  p_ups=(PFN_UPS_)backend_gl_proc("glUseProgramStages"); p_bpp=(PFN_BPP_)backend_gl_proc("glBindProgramPipeline"); PFN_GPP_ gpp=(PFN_GPP_)backend_gl_proc("glGenProgramPipelines");
  if(!p_ups || !p_bpp || !gpp) goto out;
  gpp(1,&g_pipe); if(g_pipe) g_sep=1;
out: LOG("shaders: %s\n",g_sep? "one program per shader (each shader is compiled only once)" : "one program per combination"); }
typedef struct Prog { Sh* vs; Sh* fs; GLuint p; GLint vp_loc, at_loc; int pending; WJob* job; struct Prog* next; } Prog;
static Prog* progs[512];

static Prog* program_get(Sh* vs, Sh* fs){
  u32 k=(u32)((((size_t)vs)>>4)^(((size_t)fs)>>6))&511;
  for(Prog* p=progs[k];p;p=p->next) if(p->vs==vs && p->fs==fs) return p;
  Prog* p=calloc(1,sizeof *p); p->vs=vs; p->fs=fs;
  if(g_worker==1 && vs && fs && !vs->failed && !fs->failed && vs->src && fs->src && !prog_cached(vs,fs)){
    WJob* j=calloc(1,sizeof *j); j->vs=vs->src; j->fs=fs->src; j->key=prog_key(vs,fs); j->keep=1;
    if(wr_push(&wq_hi,j)){ p->job=j; p->next=progs[k]; progs[k]=p; return p; } free(j); }
  p->p=prog_build(vs,fs,&p->pending);
  if(!p->pending){ p->vp_loc= p->p? glGetUniformLocation(p->p,"swr_vp") : -1; p->at_loc= p->p? glGetUniformLocation(p->p,"swr_at") : -1; }
  p->next=progs[k]; progs[k]=p; return p; }

/* 1 = ready, 0 = driver still compiling (skip the draw) */
static int program_ready(Prog* p){
  if(p->job){ int s=__atomic_load_n(&p->job->state,__ATOMIC_ACQUIRE); if(!s) return 0;
    WJob* j=p->job; p->job=NULL;
    if(s==1){ p->p=j->prog; pack_add(j->key,p->vs,p->fs); p->vp_loc=glGetUniformLocation(p->p,"swr_vp"); p->at_loc=glGetUniformLocation(p->p,"swr_at"); }
    else { p->p=0; WARN("GL link (thread): %s\n",j->log);
      static int nd; if(nd<12){ nd++; path_mkdir(SP_LOGS,"captures"); path_mkdir(SP_LOGS,"captures/failed"); char fp[400];
        snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_vs.glsl",path_cwd(SP_LOGS),(unsigned long long)p->vs->hash); FILE* f=fopen(fp,"w"); if(f){ fputs(p->vs->src,f); fclose(f); }
        snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_fs.glsl",path_cwd(SP_LOGS),(unsigned long long)p->fs->hash); f=fopen(fp,"w"); if(f){ fputs(p->fs->src,f); fclose(f); } } }
    free(j); return 1; }
  if(!p->pending) return 1;
  GLint done=0; glGetProgramiv(p->p,0x91B1 /* GL_COMPLETION_STATUS_KHR */,&done); if(!done) return 0;
  p->pending=0; p->p=prog_finish(p->vs,p->fs,p->p);
  p->vp_loc= p->p? glGetUniformLocation(p->p,"swr_vp") : -1; p->at_loc= p->p? glGetUniformLocation(p->p,"swr_at") : -1; return 1; }

/* ============================================================ framebuffers */
static GLuint g_fbo, g_vao, g_vbuf[32], g_ibuf, g_ubuf[5][18], g_scratch_vao;
typedef struct { u64 cb[5][18]; u32 cbsize[5][18]; } CbState;
static CbState g_cb;

static void sh_dump_cbs(u64 h){ char fp[400]; FILE* f;
      for(int ci=0;ci<18;ci++){ u64 ca=g_cb.cb[g_sh_bind][ci]; if(!ca) continue; u32 csz=g_cb.cbsize[g_sh_bind][ci]; if(!csz||csz>0x10000) csz=0x10000;
        u8* cbb=malloc(csz); gmem_read(ca,cbb,csz); snprintf(fp,sizeof fp,"%scaptures/failed/%016llx_cb%d.bin",path_cwd(SP_LOGS),(unsigned long long)h,ci); f=fopen(fp,"wb"); if(f){ fwrite(cbb,1,csz,f); fclose(f); } free(cbb); }
}

static int sh_cb_read(u32 idx, u32 off, u32* out){ if(idx>=18) return 0; u64 a=g_cb.cb[g_sh_bind][idx]; u32 sz=g_cb.cbsize[g_sh_bind][idx];
  if(!a || off+4>(sz? sz : 65536)) return 0; gmem_read(a+off,out,4); return 1; }
static Tex* g_rt[8]; static Tex* g_zt; static int g_nrt;

/* RT memory signature; if the CPU or DMA overwrote it something else lives there now */
static Tex* rt_texture(u64 gva, u32 w, u32 h, u32 fmt, u32 tile, int depth){
  GlFmt f= rt_format(fmt);
  u32 fkey=fmt|(depth? 0x10000 : 0);
  for(Tex* t=texh[hkey(gva)];t;t=t->next) if(t->gva==gva && t->is_rt && t->w==w && t->h==h && t->fkey==fkey){ t->last_used=g_frame; return t; }
  /* games reuse the same memory for RTs of different size/format within a frame (SMO does every frame).
     instead of destroying the old one, park it as an alias and reuse it when that size comes back.
     recreating meant a GL sync plus a deswizzle each time */
  Tex* rv=NULL;
  for(Tex* t=texh[hkey(gva)];t;t=t->next) if(t->gva==~0ull && t->alias==gva && t->is_rt && t->w==w && t->h==h && t->fkey==fkey && !rv) rv=t;
  for(Tex* t=texh[hkey(gva)];t;t=t->next) if(t->gva==gva && t->is_rt){ t->gva=~0ull; t->alias=gva; g_tmap_gen++; }
  static int noalias=-1;
  if(rv && !env_on(&noalias,"SWR_NO_RT_ALIAS")){ rv->gva=gva; rv->alias=0; rv->last_used=g_frame; rv->hash=rt_sig(gva); rv->frame_checked=g_frame; return rv; }
  { static int tr=-1; if(tr<0) tr=getenv("SWR_TRACE_RT")!=NULL;   /* diagnostic: each new render target */
    if(tr) LOG("rt new: %ux%u fmt %x %s gva %llx frame %u\n",w,h,fmt,depth? "depth":"color",(unsigned long long)gva,g_frame); }
  Tex* t=tex_create(gva,w,h,1,1,GL_TEXTURE_2D,f,fkey,!((tile>>12)&1),(tile>>4)&15,(tile>>8)&15,0,1);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  /* seed from memory in case the CPU wrote it */
  if(!depth && !f.compressed && f.fmt==GL_RGBA && f.bpp==4){
    u64 sz=(u64)w*h*4; u8* lin=malloc(sz); u8* src=gmem_ptr(gva,sz*2);
    if(src && t->bl){ deswizzle(lin,w*4,src,w*4,h,t->bh); glBindTexture(GL_TEXTURE_2D,t->id); glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,lin); }
    free(lin); }
  t->hash=rt_sig(gva);
  return t; }

/* 3D RT (tile mode bit 16) or array (layers @0x206). drawn either in one pass with the VS picking the layer
   or slice by slice (base layer @0x208). backed by a 3D/array texture that 3D/array TICs at the same
   address then use directly (32^3 LUTs) */
static u64 st_rt_vol, st_waited; int g_draw_layered;

static Tex* rt_vol(Tex* t, u32 dep, int is3d){
  GLenum tg= is3d? GL_TEXTURE_3D : GL_TEXTURE_2D_ARRAY; Tex* v=t->vol; u32 sw=RW(t), sh=RH(t);
  if(v && (v->d!=dep || v->target!=tg || v->pitch!=sw || v->size!=sh)){ tex_gl_free(v); v=t->vol=NULL; g_fb_sig_ok=0; g_tmap_gen++; mb_reset(); }
  if(!v){ v=calloc(1,sizeof *v); v->gva=t->gva; v->w=t->w; v->h=t->h; v->d=dep; v->levels=1; v->target=tg; v->f=t->f; v->fkey=t->fkey; v->is_rt=1; v->gpu_written=1;
    v->bl=t->bl; v->bh=t->bh; v->pitch=sw; v->size=sh; v->swz[0]=GL_RED; v->swz[1]=GL_GREEN; v->swz[2]=GL_BLUE; v->swz[3]=GL_ALPHA;
    glGenTextures(1,&v->id); glBindTexture(tg,v->id); glTexStorage3D(tg,1,t->f.ifmt,sw,sh,dep);
    glTexParameteri(tg,GL_TEXTURE_MAX_LEVEL,0); glTexParameteri(tg,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(tg,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    t->vol=v; st_rt_vol++;
    static int said; if(said<8){ said++; LOG("gpu: %s render target %ux%ux%u at %llx (fmt %x)\n",is3d? "3D" : "array",t->w,t->h,dep,(unsigned long long)t->gva,t->fkey&0xFFFF); } }
  return v; }
static void fsr_targets(const u32* r, GLuint* sig, const int* lay);
/* current g_fbo attachments; skip reattaching if unchanged, every change makes the driver revalidate */
static GLuint g_fb_sig[10]; static int g_fb_lay[8]; static int g_fb_sig_ok; static u64 st_fb_skip; static int g_clear_layer=-1;
static void gp_mark_rt(void); static void gp_mark(const char* what);   /* GPU time per pass (SWR_GL_GPU_PROF=1) */

/* rough_ssr: the two extra targets, in the G-buffer draws and those into the ambient light alone, up to the lighting pass */
static void ao_tex(GLuint* t, GLenum f, u32 w, u32 h, int levels); static int g_sr_failed;
static void sr_targets(GLuint* sig, int* lay){
  Tex *a=g_rt[0], *m= g_nrt>=5 && g_nrt<=6? g_rt[4] : NULL; if(!a || !g_zt || g_sr.over || a->target!=GL_TEXTURE_2D || a->w<640) return;
  if(m && m->f.ifmt==g_e0 && a->f.ifmt==GL_RGBA8 && m->w==a->w && m->h==a->h && g_rt[1] && g_rt[1]->f.ifmt==GL_RGBA8){ g_sr.amb=m->gva; g_sr.rgh=g_rt[1]->gva; }
  else if(!(g_nrt==1 && a->gva==g_sr.amb && g_sr.s[0])) return;
  u32 w=RW(a), h=RH(a);
  if(!g_sr.s[0] || g_sr.sw!=w || g_sr.sh!=h){ if(g_nrt==1) return; for(int i=0;i<2;i++) ao_tex(&g_sr.s[i],GL_R11F_G11F_B10F,w,h,1); g_sr.sw=w; g_sr.sh=h; g_fb_sig_ok=0;
    static PFNGLCLEARTEXIMAGEPROC p_cz; if(!p_cz) p_cz=(PFNGLCLEARTEXIMAGEPROC)backend_gl_proc("glClearTexImage");   /* sr_pass clears them from the next frame on */
    if(p_cz) for(int i=0;i<2;i++) p_cz(g_sr.s[i],0,GL_RGB,GL_FLOAT,NULL); }
  for(int i=0;i<2;i++){ sig[6+i]=g_sr.s[i]; lay[6+i]=-2; } }
/* SWR_GL_FBO_PER_SET: g_fbo becomes the framebuffer that has these targets; 1 = it had them already. A texture deleted since
   (its name can come back as another one) or attachments changed elsewhere (g_fb_sig_ok=0) start over */
static u32 g_tex_dels;
static int fb_set(const GLuint* sig, const int* lay){
  static struct { GLuint fbo, sig[10]; int lay[8]; int ok; } S[96]; static int cur=-1, next; static u32 dels;
  if(dels!=g_tex_dels){ dels=g_tex_dels; for(int i=0;i<96;i++) S[i].ok=0; } else if(!g_fb_sig_ok && cur>=0) S[cur].ok=0;
  for(int i=0;i<96;i++) if(S[i].ok && !memcmp(S[i].sig,sig,sizeof S[i].sig) && !memcmp(S[i].lay,lay,sizeof S[i].lay)){ cur=i; g_fbo=S[i].fbo; glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); return 1; }
  cur=next; next=(next+1)%96; if(S[cur].fbo) glDeleteFramebuffers(1,&S[cur].fbo); glGenFramebuffers(1,&S[cur].fbo);
  memcpy(S[cur].sig,sig,sizeof S[cur].sig); memcpy(S[cur].lay,lay,sizeof S[cur].lay); S[cur].ok=1;
  g_fbo=S[cur].fbo; glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); g_fb_sig_ok=0; return 0; }
static void bind_framebuffer(GpuChannel* ch){
  u32* r=ch->r3d;
  u32 ctl=r[0x487]; u32 count=ctl&15; if(count>8) count=8;
  int n=0; g_nrt=0;
  static int per_set=-1; if(per_set<0){ per_set=getenv("SWR_GL_FBO_PER_SET")!=NULL; if(per_set) LOG("gpu: a framebuffer object per set of targets (SWR_GL_FBO_PER_SET)\n"); }   /* AMD test, issue #12 */
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo);
  GLuint sig[10]; int lay[8]; int anylay=0;
  for(u32 i=0;i<8;i++){
    Tex* t=NULL; lay[i]=-2;
    if(i<count){ u32 idx=(ctl>>(4+i*3))&7; u32* rt=&r[0x200+idx*0x10]; u64 a=((u64)rt[0]<<32)|rt[1];
      { static int dbg=-1; if(dbg<0) dbg=getenv("SWR_RTDBG")!=0; if(dbg) LOG("rtdbg %d: %llx %ux%u fmt=%x tile=%x arr=%x stride=%x base=%x\n",i,(unsigned long long)a,rt[2],rt[3],rt[4],rt[5],rt[6],rt[7],rt[8]); }
      if(a && rt[4] && rt[2] && rt[3]) t=rt_texture(a,rt[2],rt[3],rt[4],rt[5],0);
      u32 dep=rt[6]&0xFFFF; int is3d=(rt[5]>>16)&1;
      static int novol=-1;
      if(t && !t->f.depth && dep>1 && dep<=2048 && !env_on(&novol,"SWR_NO_RTVOL")){ Tex* v=rt_vol(t,dep,is3d);
        if(v){ v->wgen++; v->last_used=g_frame;
          if(g_clear_layer>=0) lay[i]=(int)(rt[8]&0xFFFF)+g_clear_layer; else lay[i]= g_draw_layered? -1 : (int)(rt[8]&0xFFFF);
          if(lay[i]>=(int)dep) lay[i]=(int)dep-1; if(lay[i]==-1) anylay=1;
          g_rt[i]=t; sig[i]=v->id; n=i+1; t->gpu_written=1; t->wgen++; continue; } } }
    g_rt[i]=t; sig[i]= t? t->id : 0;
    if(t){ n=i+1; t->gpu_written=1; t->wgen++; }
  }
  g_nrt=n;
  g_zt=NULL;
  if(r[0x54E]){ u64 za=((u64)r[0x3F8]<<32)|r[0x3F9]; u32 zw=r[0x48A], zh=r[0x48B];
    if(za && zw && zh) g_zt=rt_texture(za,zw,zh,r[0x3FA],r[0x3FB],1); }
  if(g_lo!=1.0f) fsr_targets(r,sig,lay);
  if(g_opt_ssr>0 && !g_sr_failed && ssr_started()) sr_targets(sig,lay);
  if(anylay && g_zt){ g_zt=NULL; static int said; if(!said){ said=1; LOG("gpu: layered draw with depth: drawn without depth\n"); } }
  if(g_zt) g_zt->wgen++;
  GLenum att= g_zt? (g_zt->f.fmt==GL_DEPTH_STENCIL? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT) : GL_DEPTH_STENCIL_ATTACHMENT;
  sig[8]= g_zt? g_zt->id : 0; sig[9]=att;
  if(g_fb_sig_ok && !memcmp(sig,g_fb_sig,sizeof sig) && !memcmp(lay,g_fb_lay,sizeof lay)){ st_fb_skip++; return; }
  gp_mark_rt();
  g_tmap_gen++;
  int known= per_set? fb_set(sig,lay) : 0;
  if(!known){
  GLenum bufs[8]; int nb=8;
  for(u32 i=0;i<8;i++){ if(!g_fb_sig_ok || g_fb_sig[i]!=sig[i] || g_fb_lay[i]!=lay[i]){
      if(lay[i]==-2) glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,GL_TEXTURE_2D,sig[i],0);
      else if(lay[i]==-1) glFramebufferTexture(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,sig[i],0);
      else glFramebufferTextureLayer(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,sig[i],0,lay[i]); }
    bufs[i]= sig[i]? GL_COLOR_ATTACHMENT0+i : GL_NONE; }
  { static int dbg=-1; if(dbg<0) dbg=getenv("SWR_RTDBG")!=0; if(dbg){ GLenum st=glCheckFramebufferStatus(GL_FRAMEBUFFER); LOG("rtdbg fbo %x lay %d %d layered=%d err=%x\n",st,lay[0],lay[1],g_draw_layered,glGetError()); } }
  if(per_set) while(nb>1 && bufs[nb-1]==GL_NONE) nb--;
  glDrawBuffers(nb,bufs);
  if(!g_fb_sig_ok || g_fb_sig[8]!=sig[8] || g_fb_sig[9]!=sig[9]){
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0);
    glFramebufferTexture2D(GL_FRAMEBUFFER,att,GL_TEXTURE_2D,sig[8],0); }
  if(per_set){ static u32 said; GLenum st=glCheckFramebufferStatus(GL_FRAMEBUFFER); if(st!=GL_FRAMEBUFFER_COMPLETE || said++<40) LOG("gpu: framebuffer for %d targets%s: %s (%x)\n",g_nrt,g_zt? " and depth" : "",st==GL_FRAMEBUFFER_COMPLETE? "complete" : "NOT complete",st); }
  }
  memcpy(g_fb_lay,lay,sizeof lay); memcpy(g_fb_sig,sig,sizeof sig); g_fb_sig_ok=1;
}

/* ============================================================ RT <-> memory, GPU 2D blits */
typedef struct { u32 format, linear, bh, depth, layer, pitch, width, height; u64 addr; } Surf2Dg;
static GLuint g_rfbo, g_dfbo;

static int rt_plain(Tex* t){ return t && !t->f.depth && !t->f.is_int && t->f.fmt==GL_RGBA && t->f.type==GL_UNSIGNED_BYTE && t->f.bpp==4; }
static void trace_note(const char* fmt, ...);
/* write RT contents back to guest memory for CPU-side DMA/2D */
static void state_dirty(void);

/* res scale != 1: GPU copy between the scaled RT and native size */
static GLuint rt_unscaled_copy(Tex* t, int to_real){
  GLuint tmp=0; glGenTextures(1,&tmp); glBindTexture(GL_TEXTURE_2D,tmp); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,t->w,t->h);
  if(to_real){ glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0); glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tmp,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
    glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1); state_dirty();
    glBlitFramebuffer(0,0,(GLint)RW(t),(GLint)RH(t),0,0,(GLint)t->w,(GLint)t->h,GL_COLOR_BUFFER_BIT,GL_LINEAR); }
  return tmp; }

static void rt_scaled_put(Tex* t, GLuint tmp){
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tmp,0); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1); state_dirty();
  glBlitFramebuffer(0,0,(GLint)t->w,(GLint)t->h,0,0,(GLint)RW(t),(GLint)RH(t),GL_COLOR_BUFFER_BIT,GL_LINEAR);
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); }

/* any uncompressed color RT (R16F heightmaps, RG16F flow maps...), games render these once and DMA them
   into the final texture */
static int rt_flushable(Tex* t){ return t && !t->f.depth && !t->f.compressed && t->f.bpp>0 && t->f.bpp<=16 && t->target==GL_TEXTURE_2D && !t->vol; }

void gpu_gl_rt_flush(u64 gva){
  Tex* t=tex_find_rt(gva); if(!rt_flushable(t) || (g_gles && !rt_plain(t))) return;
  { static int nlog; if(nlog<40 && !rt_plain(t)){ nlog++; LOG("rt %llx %ux%u (fkey %x) copied to memory for a DMA/2D copy\n",(unsigned long long)gva,t->w,t->h,t->fkey); } }
  u32 w=t->w, h=t->h, bp=t->f.bpp; u8* px=malloc((size_t)w*h*bp); if(!px) return;
  GLuint tmp= g_scale!=1.0f || t->lo? rt_unscaled_copy(t,1) : 0;
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tmp? tmp : t->id,0); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glPixelStorei(GL_PACK_ALIGNMENT,1); glPixelStorei(GL_PACK_ROW_LENGTH,0);
  if(rt_plain(t)) glReadPixels(0,0,(GLsizei)w,(GLsizei)h,GL_RGBA,GL_UNSIGNED_BYTE,px);
  else { glBindTexture(GL_TEXTURE_2D,tmp? tmp : t->id); glGetTexImage(GL_TEXTURE_2D,0,t->f.fmt,t->f.type,px); }
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); if(tmp) glDeleteTextures(1,&tmp); state_dirty();
  u64 sz= t->bl? bl_level_size(w,h,1,&t->f,t->bh,0,0,NULL) : (u64)w*h*bp; u8* dst=gmem_ptr(gva,sz);
  if(dst){ if(t->bl) swizzle(dst,px,w*bp,w*bp,h,t->bh); else memcpy(dst,px,(size_t)w*h*bp); }
  free(px); t->hash=rt_sig(gva); trace_note("  (rt %llx -> memory, %u bytes/px)\n",(unsigned long long)gva,bp); }

/* CPU copy changed the memory, reload the RT */
void gpu_gl_rt_reload(u64 gva){
  Tex* t=tex_find_rt(gva);
  /* DMA over an RT we can't reload (R8 video luma etc): drop the RT and read memory instead */
  if(t && !rt_plain(t)){ t->gva=~0ull; g_tmap_gen++; trace_note("  (new memory over rt %llx: rt discarded)\n",(unsigned long long)gva); return; }
  if(!rt_plain(t)) return;
  u32 w=t->w, h=t->h; u64 sz= t->bl? bl_level_size(w,h,1,&t->f,t->bh,0,0,NULL) : (u64)w*h*4; u8* src=gmem_ptr(gva,sz); if(!src) return;
  u8* lin=malloc((size_t)w*h*4); if(t->bl) deswizzle(lin,w*4,src,w*4,h,t->bh); else memcpy(lin,src,(size_t)w*h*4);
  GLuint tmp= g_scale!=1.0f || t->lo? rt_unscaled_copy(t,0) : 0;
  glBindTexture(GL_TEXTURE_2D,tmp? tmp : t->id); glPixelStorei(GL_UNPACK_ALIGNMENT,1); glPixelStorei(GL_UNPACK_ROW_LENGTH,0); glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,lin);
  if(tmp){ rt_scaled_put(t,tmp); glDeleteTextures(1,&tmp); }
  free(lin); t->hash=rt_sig(gva); t->wgen++; trace_note("  (memory -> rt %llx)\n",(unsigned long long)gva); }
/* 2D blit from an RT, done on the GPU */
static void state_dirty(void);

int r3d_blit_gl(Surf2Dg* s, Surf2Dg* d, int dx, int dy, int dw, int dh, double sx, double sy, double sdx, double sdy){ state_dirty();
  Tex* st=tex_find_rt(s->addr);
  trace_note("BLIT2D %llx(%ux%u f%x%s) -> %llx(%ux%u f%x) dst(%d,%d %dx%d) src(%.1f,%.1f step %.3f,%.3f)\n",(unsigned long long)s->addr,s->width,s->height,s->format,st?" RT":"",
    (unsigned long long)d->addr,d->width,d->height,d->format,dx,dy,dw,dh,sx,sy,sdx,sdy);
  if(!st || st->f.depth) return 0;
  u32 tile=(d->linear? 0x1000u : 0)|(d->bh<<4);
  Tex* dt=rt_texture(d->addr,d->width,d->height,d->format,tile,0); if(!dt || dt==st || dt->f.depth) return 0;
  if(st->f.is_int!=dt->f.is_int) return 0;
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,st->id,0); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,dt->id,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  float S=TSF(st), D=TSF(dt); int scaled= sdx!=1.0 || sdy!=1.0 || S!=D;
  glBlitFramebuffer((GLint)(sx*S),(GLint)(sy*S),(GLint)((sx+sdx*dw)*S),(GLint)((sy+sdy*dh)*S),(GLint)(dx*D),(GLint)(dy*D),(GLint)((dx+dw)*D),(GLint)((dy+dh)*D),GL_COLOR_BUFFER_BIT,(scaled && !st->f.is_int)? GL_LINEAR : GL_NEAREST);
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); dt->last_used=g_frame; dt->wgen++;
  return 1; }

/* ============================================================ fixed state */
static GLenum blend_factor(u32 v){
  if(v&0x4000) return v&~0x4000u;
  switch(v){ case 1: return GL_ZERO; case 2: return GL_ONE; case 3: return GL_SRC_COLOR; case 4: return GL_ONE_MINUS_SRC_COLOR; case 5: return GL_SRC_ALPHA; case 6: return GL_ONE_MINUS_SRC_ALPHA;
    case 7: return GL_DST_ALPHA; case 8: return GL_ONE_MINUS_DST_ALPHA; case 9: return GL_DST_COLOR; case 10: return GL_ONE_MINUS_DST_COLOR; case 11: return GL_SRC_ALPHA_SATURATE;
    case 14: return GL_CONSTANT_COLOR; case 15: return GL_ONE_MINUS_CONSTANT_COLOR; case 16: return GL_SRC1_COLOR; case 17: return GL_ONE_MINUS_SRC1_COLOR; case 18: return GL_SRC1_ALPHA; case 19: return GL_ONE_MINUS_SRC1_ALPHA; }
  return GL_ONE; }

static GLenum blend_eq(u32 v){ if(v>=0x8000) return v; switch(v){ case 1: return GL_FUNC_ADD; case 2: return GL_FUNC_SUBTRACT; case 3: return GL_FUNC_REVERSE_SUBTRACT; case 4: return GL_MIN; case 5: return GL_MAX; } return GL_FUNC_ADD; }

static GLenum cmp_func(u32 v){ if(v>=0x200 && v<=0x207) return v; if(v>=1 && v<=8) return GL_NEVER+(v-1); return GL_ALWAYS; }

static GLenum stencil_op(u32 v){ switch(v){ case 1: return GL_KEEP; case 2: return GL_ZERO; case 3: return GL_REPLACE; case 4: return GL_INCR; case 5: return GL_DECR; case 6: return GL_INVERT; case 7: return GL_INCR_WRAP; case 8: return GL_DECR_WRAP; case 0: return GL_ZERO; } return v; }

/* fixed-state signature: unchanged regs since the last draw -> skip ~70 GL calls
   (each call costs on Intel's driver and we do ~1000 draws a frame) */
static int g_state_ok; static u32 g_state_sig[256]; static u64 st_state_skip;
/* native 0..1 depth (GL 4.5 clip control). remapping z*2-w in the shader loses precision far away */
static PFNGLCLIPCONTROLPROC p_clip; static int g_clip_mode=-1;
static float g_dl_jx, g_dl_jy;              /* DLAA: this draw's sub-pixel jitter (0 unless a jittered scene draw) */
static float g_dl_vp[4], g_dl_dr[2], g_dl_po[3];   /* the draw's unjittered viewport, depth range, polygon offset (for the replay) */
static int g_gs_ok;

static void state_dirty(void){ g_state_ok=0; g_gs_ok=0; }
void gpu_gl_state_dirty(void){ state_dirty(); }   /* the in-game menu drew with its own GL state (dread_ui/ov.cpp) */
/* FPS counter (main.c fps_overlay_rects) onto the window's framebuffer, as scissored clears */
void gpu_gl_fps_overlay(void){
  extern int fps_overlay_rects(int,int,int(*)[5],int); int (*r)[5]; int buf[1024][5]; r=buf; int w=1,h=1; backend_window_size(&w,&h);
  int n=fps_overlay_rects(w,h,r,1024);
  extern float ride_picture(void); extern void ride_shown(int); float cov=ride_picture(); ride_shown(cov>=1.0f);   /* rideskip.c: black over the picture, under the overlays */
  if(!n && !(cov>0)) return;
  extern void overlay_rgb(int,float*);   /* FPS counter / performance overlay, speedrun timer, input display */
  /* one instanced draw of all rectangles (the performance overlay is several hundred: one scissored clear each cost
     late frames on the Deck's driver); GLES and a failed program keep the clears */
  static GLuint ov_prog, ov_vao, ov_vbo; static int ov_state;
  if(!ov_state && !g_gles){
    static const char* vs="#version 430 core\nlayout(location=0) in vec4 rc; layout(location=1) in vec4 col; uniform vec4 scr; out vec4 c;\n"
      "void main(){ vec2 k=vec2(gl_VertexID&1,gl_VertexID>>1); vec2 p=(rc.xy+k*rc.zw)/scr.xy; gl_Position=vec4(p.x*2.0-1.0,1.0-p.y*2.0,0.0,1.0); c=col; }";
    static const char* fs="#version 430 core\nin vec4 c; out vec4 o;\nvoid main(){ o=c; }";
    GLuint a=compile(GL_VERTEX_SHADER,vs,NULL,0), b=compile(GL_FRAGMENT_SHADER,fs,NULL,0); ov_prog= a&&b? link2(a,b,0) : 0;
    if(ov_prog){ glGenVertexArrays(1,&ov_vao); glGenBuffers(1,&ov_vbo); glBindVertexArray(ov_vao); glBindBuffer(GL_ARRAY_BUFFER,ov_vbo);
      glVertexAttribPointer(0,4,GL_FLOAT,GL_FALSE,32,(const void*)0); glVertexAttribPointer(1,4,GL_FLOAT,GL_FALSE,32,(const void*)16);
      glEnableVertexAttribArray(0); glEnableVertexAttribArray(1); glVertexAttribDivisor(0,1); glVertexAttribDivisor(1,1); glBindVertexArray(0); }
    ov_state= ov_prog? 1 : -1; state_dirty(); }
  static int ov_clears=-1; if(ov_clears<0) ov_clears=getenv("SWR_OVERLAY_CLEARS")!=NULL;   /* tests: SWR_OVERLAY_CLEARS=1 = the clears */
  if(ov_state>0 && !ov_clears){
    static float vb[1025][8]; float (*v)[8]=vb; int last=-1; float c[3]={0,0,0};
    if(cov>0){ v[0][0]=v[0][1]=0; v[0][2]=(float)w; v[0][3]=(float)h; v[0][4]=v[0][5]=v[0][6]=0; v[0][7]=cov; v++; }
    for(int i=0;i<n;i++){ if(r[i][4]!=last){ last=r[i][4]; overlay_rgb(last,c); }
      v[i][0]=(float)r[i][0]; v[i][1]=(float)r[i][1]; v[i][2]=(float)r[i][2]; v[i][3]=(float)r[i][3]; v[i][4]=c[0]; v[i][5]=c[1]; v[i][6]=c[2]; v[i][7]=1.0f; }
    glBindFramebuffer(GL_FRAMEBUFFER,0); glViewport(0,0,w,h); glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glDisable(GL_BLEND); glDisable(GL_RASTERIZER_DISCARD); glColorMaski(0,1,1,1,1);
    if(cov>0){ glEnable(GL_BLEND); glBlendFuncSeparatei(0,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA); glBlendEquationSeparatei(0,GL_FUNC_ADD,GL_FUNC_ADD); n++; }
    glUseProgram(ov_prog); { float sc[4]={(float)w,(float)h,0,0}; glUniform4fv(glGetUniformLocation(ov_prog,"scr"),1,sc); }
    glBindVertexArray(ov_vao); glBindBuffer(GL_ARRAY_BUFFER,ov_vbo); glBufferData(GL_ARRAY_BUFFER,(GLsizeiptr)n*32,vb,GL_STREAM_DRAW);
    glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP,0,4,n,0); glBindVertexArray(0); if(cov>0) glDisable(GL_BLEND); state_dirty(); }
  else {
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0); glEnable(GL_SCISSOR_TEST); glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    if(cov>=0.5f){ glScissor(0,0,w,h); glClearColor(0,0,0,1.0f); glClear(GL_COLOR_BUFFER_BIT); }   /* no fade here */
    for(int i=0;i<n;i++){ glScissor(r[i][0],h-r[i][1]-r[i][3],r[i][2],r[i][3]);
      { float c[3]; overlay_rgb(r[i][4],c); glClearColor(c[0],c[1],c[2],1.0f); }
      glClear(GL_COLOR_BUFFER_BIT); }
    glDisable(GL_SCISSOR_TEST); state_dirty(); }
  { /* test only: SWR_TEST_OVERLAY_SHOT=frame,frame,...:prefix writes the back buffer WITH these rectangles as
       prefix<frame>.ppm (SWR_TEST_BACKBUFFER reads it before them) */
    static int cfg; static const char* list; static char pre[512]; extern int g_frames; static int last=-1;
    if(!cfg){ cfg=1; const char* e=getenv("SWR_TEST_OVERLAY_SHOT"); const char* c=e? strchr(e,':') : NULL; if(c){ list=e; snprintf(pre,sizeof pre,"%s",c+1); } }
    if(list && g_frames!=last){ last=g_frames;
      for(const char* p=list; *p && *p!=':';){ if(atoi(p)==g_frames){ u8* px=malloc((size_t)w*h*3);
          if(px){ glReadBuffer(GL_BACK); glPixelStorei(GL_PACK_ALIGNMENT,1); glReadPixels(0,0,w,h,GL_RGB,GL_UNSIGNED_BYTE,px);
            char fn[600]; snprintf(fn,sizeof fn,"%s%d.ppm",pre,g_frames); FILE* o=fopen(fn,"wb");
            if(o){ fprintf(o,"P6\n%d %d\n255\n",w,h); for(int y=h-1;y>=0;y--) fwrite(px+(size_t)y*w*3,1,(size_t)w*3,o); fclose(o); } free(px); } }
        while(*p && *p!=',' && *p!=':') p++; if(*p==',') p++; } } } }

/* "Hold (-) to skip" in Metroid Dread's own font, top left, while main.c says a skippable cutscene plays.
   The font is read from the game's romfs at first use: textures/system/fonts/textures/occ_atlas.bctex (MTXT: gzip of an
   NVN XTX texture, BC3 2048x1024, block linear, block height 16 GOBs; uploaded as BC3 after deswizzling) and
   system/fonts/occ_32.bfont (MFNT: 14-byte glyph records x, y, w, h, x offset, y offset, advance; glyph = ASCII - 31).
   The round - button is in the same atlas at 725,144 32x32 (no glyph table entry). zlib is loaded at run time. */
typedef struct { const u8* next_in; unsigned avail_in; unsigned long total_in; u8* next_out; unsigned avail_out; unsigned long total_out;
  const char* msg; void* state; void* zalloc; void* zfree; void* opaque; int data_type; unsigned long adler; unsigned long reserved; } SkZ;
static GLuint g_sk_tex, g_sk_prog; static int g_sk_state; static short g_sk_gl[96][7]; static GLint g_sk_u_rect, g_sk_u_uv, g_sk_u_col, g_sk_u_scr;
static u8* sk_read(const char* rel, size_t* n){
  extern char g_romfs_dir_override[1024]; char p[1400];
  if(g_romfs_dir_override[0]) snprintf(p,sizeof p,"%s/%s",g_romfs_dir_override,rel); else snprintf(p,sizeof p,"%sromfs/%s",g_datadir,rel);
  FILE* f=fopen(p,"rb"); if(!f) return NULL; fseek(f,0,SEEK_END); long l=ftell(f); fseek(f,0,SEEK_SET);
  u8* d= l>0? malloc((size_t)l) : NULL; if(d && fread(d,1,(size_t)l,f)!=(size_t)l){ free(d); d=NULL; } fclose(f); *n=(size_t)l; return d; }
/* the font on the CPU, once: the atlas as linear BC3 blocks (2048x1024) and the ASCII glyph records. Shared by the
   OpenGL prompt (uploaded as BC3) and the native Vulkan one (skip_prompt_rgba, composed here and blended by snxvk hdr.c) */
static u8* g_sk_lin; static int g_sk_cpu;
static int sk_font_cpu(void){
  if(g_sk_cpu) return g_sk_cpu>0;
  g_sk_cpu=-1;
  size_t fn=0, an=0; u8* fnt=sk_read("system/fonts/occ_32.bfont",&fn); u8* mt=sk_read("textures/system/fonts/textures/occ_atlas.bctex",&an);
  u8 *xtx=NULL, *lin=NULL;
  if(!fnt || !mt || fn<0x60+96*14 || memcmp(fnt,"MFNT",4) || an<16 || memcmp(mt,"MTXT",4)) goto out;
  memcpy(g_sk_gl,fnt+0x60,sizeof g_sk_gl);
  { void* z=plat_dl_open(
#ifdef _WIN32
      "zlib1.dll"
#else
      "libz.so.1"
#endif
      ); if(!z) goto out;
    int (*init)(SkZ*,int,const char*,int)=(int(*)(SkZ*,int,const char*,int))plat_dl_sym(z,"inflateInit2_");
    int (*inf)(SkZ*,int)=(int(*)(SkZ*,int))plat_dl_sym(z,"inflate"); int (*end)(SkZ*)=(int(*)(SkZ*))plat_dl_sym(z,"inflateEnd");
    if(!init || !inf || !end) goto out;
    size_t cap=4u<<20; xtx=malloc(cap); SkZ s; memset(&s,0,sizeof s); s.next_in=mt+8; s.avail_in=(unsigned)(an-8); s.next_out=xtx; s.avail_out=(unsigned)cap;
    if(!xtx || init(&s,31,"1.2.11",(int)sizeof s)!=0) goto out;
    int r=inf(&s,4); size_t got=s.total_out; end(&s); if(r!=1) goto out;   /* Z_FINISH -> Z_STREAM_END */
    /* the image block: NvBH type 3, data at its offset */
    for(size_t i=0;i+28<=got;i++) if(!memcmp(xtx+i,"HBvN",4)){ u64 ds,doff; u32 ty; memcpy(&ds,xtx+i+8,8); memcpy(&doff,xtx+i+16,8); memcpy(&ty,xtx+i+24,4);
        if(ty==3 && ds==2048u*1024u && i+doff+ds<=got){ lin=malloc(ds); if(!lin) goto out; deswizzle(lin,8192,xtx+i+doff,8192,256,4); break; } }
    if(!lin) goto out; }
  g_sk_lin=lin; lin=NULL; g_sk_cpu=1; LOG("skip prompt: game font loaded\n");
out:
  if(g_sk_cpu<0) LOG("skip prompt: the game's font could not be loaded (romfs or zlib missing)\n");
  free(fnt); free(mt); free(xtx); free(lin); return g_sk_cpu>0; }
/* one BC3 texel of the atlas, RGBA8 */
static void sk_texel(int x, int y, u8* o){
  const u8* b=g_sk_lin+((size_t)(y>>2)*512+(size_t)(x>>2))*16; int i=(y&3)*4+(x&3);
  int a0=b[0], a1=b[1]; u64 ab=0; for(int k=0;k<6;k++) ab|=(u64)b[2+k]<<(8*k); int ai=(int)((ab>>(3*i))&7); int a;
  if(a0>a1) a= ai==0? a0 : ai==1? a1 : ((8-ai)*a0+(ai-1)*a1)/7; else a= ai==0? a0 : ai==1? a1 : ai==6? 0 : ai==7? 255 : ((6-ai)*a0+(ai-1)*a1)/5;
  u16 c0=(u16)(b[8]|b[9]<<8), c1=(u16)(b[10]|b[11]<<8); u32 cb=(u32)b[12]|(u32)b[13]<<8|(u32)b[14]<<16|(u32)b[15]<<24; int ci=(int)((cb>>(2*i))&3);
  int r0=(c0>>11)*255/31, g0=((c0>>5)&63)*255/63, b0=(c0&31)*255/31, r1=(c1>>11)*255/31, g1=((c1>>5)&63)*255/63, b1=(c1&31)*255/31;
  int w0= ci==0? 3 : ci==1? 0 : ci==2? 2 : 1;   /* BC3 colour is always the 4-colour mode */
  o[0]=(u8)((r0*w0+r1*(3-w0))/3); o[1]=(u8)((g0*w0+g1*(3-w0))/3); o[2]=(u8)((b0*w0+b1*(3-w0))/3); o[3]=(u8)a; }
/* "Hold (-) to skip" at 1080p size as premultiplied RGBA (shadow included); *tw = the text's width (the hold bar's) */
static void sk_blit(float* img, int W, int H, int sx, int sy, int w, int h, int dx, int dy, float tint, float alpha){
  for(int y=0;y<h;y++) for(int x=0;x<w;x++){ int X=dx+x, Y=dy+y; if(X<0||Y<0||X>=W||Y>=H) continue;
    u8 t[4]; sk_texel(sx+x,sy+y,t); float a=t[3]/255.0f*alpha; float* d=img+((size_t)Y*W+X)*4;
    for(int k=0;k<3;k++) d[k]=t[k]/255.0f*tint*a+d[k]*(1-a); d[3]=a+d[3]*(1-a); } }
static void sk_blit_rgba(float* img, int W, int H, const u8* px, int w, int h, int dx, int dy, float tint, float alpha){
  for(int y=0;y<h;y++) for(int x=0;x<w;x++){ int X=dx+x, Y=dy+y; if(X<0||Y<0||X>=W||Y>=H) continue;
    const u8* t=px+((size_t)y*w+x)*4; float a=t[3]/255.0f*alpha; float* d=img+((size_t)Y*W+X)*4;
    for(int k=0;k<3;k++) d[k]=t[k]/255.0f*tint*a+d[k]*(1-a); d[3]=a+d[3]*(1-a); } }
static int sk_text_cpu(float* img, int W, int H, const char* s, int x, int y){
  for(;*s;s++){ int c=(unsigned char)*s; if(c<32 || c>126) continue; const short* g=g_sk_gl[c-31];
    if(img && g[2]>0 && g[3]>0){ int gx=x+g[4], gy=y+30-g[5]; sk_blit(img,W,H,g[0],g[1],g[2],g[3],gx+2,gy+2,0,0.6f); sk_blit(img,W,H,g[0],g[1],g[2],g[3],gx,gy,1,1); }
    x+=g[6]; }
  return x; }
int skip_prompt_rgba(u8** px, int* w, int* h, int* tw){
  if(!sk_font_cpu()) return 0;
  enum { W=512, H=48 }; float* img=calloc((size_t)W*H*4,sizeof(float)); u8* out=malloc((size_t)W*H*4); if(!img || !out){ free(img); free(out); return 0; }
  int x=sk_text_cpu(img,W,H,"Hold",2,4)+8;
  { extern int prompts_icon_rgba(int,int,int,u8*); u8 ic[32*32*4];   /* live button icons: the button that now skips */
    if(prompts_icon_rgba(11,32,32,ic)){ sk_blit_rgba(img,W,H,ic,32,32,x+2,4+2-1,0,0.6f); sk_blit_rgba(img,W,H,ic,32,32,x,4-1,1,1); }
    else { sk_blit(img,W,H,725,144,32,32,x+2,4+2-1,0,0.6f); sk_blit(img,W,H,725,144,32,32,x,4-1,1,1); } }
  x=sk_text_cpu(img,W,H,"to skip",x+32+8,4);
  for(size_t i=0;i<(size_t)W*H*4;i++){ float v=img[i]*255.0f+0.5f; out[i]=(u8)(v>255? 255 : v<0? 0 : v); }
  free(img); *px=out; *w=W; *h=H; *tw=x-2; return 1; }
/* the shader preparation line ("Preparing shaders  42%") in the same image size as the prompt: native Vulkan shows it
   in the prompt's place while its pipelines are made (snxvk hdr.c) */
int prep_text_rgba(const char* s, u8** px, int* w, int* h, int* tw){
  if(!sk_font_cpu()) return 0;
  enum { W=512, H=48 }; float* img=calloc((size_t)W*H*4,sizeof(float)); u8* out=malloc((size_t)W*H*4); if(!img || !out){ free(img); free(out); return 0; }
  int x=sk_text_cpu(img,W,H,s,2,4);
  for(size_t i=0;i<(size_t)W*H*4;i++){ float v=img[i]*255.0f+0.5f; out[i]=(u8)(v>255? 255 : v<0? 0 : v); }
  free(img); *px=out; *w=W; *h=H; *tw= x-2>W-4? W-4 : x-2; return 1; }
static int skip_prompt_load(void){
  int ok=0; u8* lin=NULL;
  if(!sk_font_cpu()) goto out;
  lin=g_sk_lin;
  glGenTextures(1,&g_sk_tex); glBindTexture(GL_TEXTURE_2D,g_sk_tex);
  glTexStorage2D(GL_TEXTURE_2D,1,0x83F3,2048,1024); glCompressedTexSubImage2D(GL_TEXTURE_2D,0,0,0,2048,1024,0x83F3,2048*1024,lin);   /* COMPRESSED_RGBA_S3TC_DXT5 */
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  { static const char* vs="#version 430 core\nuniform vec4 rect; uniform vec4 uvr; uniform vec4 scr; out vec2 uv;\n"
      "void main(){ vec2 c=vec2(gl_VertexID&1,gl_VertexID>>1); uv=uvr.xy+c*uvr.zw; vec2 p=(rect.xy+c*rect.zw)/scr.xy; gl_Position=vec4(p.x*2.0-1.0,1.0-p.y*2.0,0.0,1.0); }";
    static const char* fs="#version 430 core\nin vec2 uv; uniform sampler2D t; uniform vec4 col; out vec4 o;\n"
      "void main(){ vec4 c= uv.x<0.0? vec4(1.0) : texture(t,uv); o=vec4(c.rgb*col.rgb,c.a*col.a); }";
    GLuint a=compile(GL_VERTEX_SHADER,vs,NULL,0), b=compile(GL_FRAGMENT_SHADER,fs,NULL,0); g_sk_prog= a&&b? link2(a,b,0) : 0; }
  if(!g_sk_prog) goto out;
  g_sk_u_rect=glGetUniformLocation(g_sk_prog,"rect"); g_sk_u_uv=glGetUniformLocation(g_sk_prog,"uvr");
  g_sk_u_col=glGetUniformLocation(g_sk_prog,"col"); g_sk_u_scr=glGetUniformLocation(g_sk_prog,"scr");
  ok=1;
out:
  (void)lin; return ok; }
static void sk_quad(float x, float y, float w, float h, float u, float v, float uw, float vh, float r, float g, float b, float a){
  float q[3][4]={{x,y,w,h},{u,v,uw,vh},{r,g,b,a}}; glUniform4fv(g_sk_u_rect,1,q[0]); glUniform4fv(g_sk_u_uv,1,q[1]); glUniform4fv(g_sk_u_col,1,q[2]); glDrawArrays(GL_TRIANGLE_STRIP,0,4); }
static float sk_text(const char* s, float x, float y, float k, float a, int draw){   /* y = baseline top of a 34 px line */
  for(;*s;s++){ int c=(unsigned char)*s; if(c<32 || c>126) continue; const short* g=g_sk_gl[c-31];
    if(draw && g[2]>0 && g[3]>0){ float gx=x+g[4]*k, gy=y+(30-g[5])*k;
      sk_quad(gx+2*k,gy+2*k,g[2]*k,g[3]*k,g[0]/2048.f,g[1]/1024.f,g[2]/2048.f,g[3]/1024.f,0,0,0,a*0.6f);
      sk_quad(gx,gy,g[2]*k,g[3]*k,g[0]/2048.f,g[1]/1024.f,g[2]/2048.f,g[3]/1024.f,1,1,1,a); }
    x+=g[6]*k; }
  return x; }
void gpu_gl_skip_prompt(void){
  extern volatile int g_skip_prompt; extern volatile float g_skip_hold; extern int overlay_lines(void);
  static float alpha; static u64 last; u64 now=plat_ns(); float dt= last? (float)(now-last)/1e9f : 0; last=now; if(dt>0.1f) dt=0.1f;
  float want= g_skip_prompt? 1.0f : 0.0f; alpha+= (want-alpha)*(dt*8.0f>1? 1 : dt*8.0f); if(alpha<0.01f && !want){ alpha=0; return; }
  { extern float ride_pic(void); if(!want && ride_pic()>0){ alpha=0; return; } }   /* goes with the picture (rideskip.c) */
  if(g_sk_state==0) g_sk_state= skip_prompt_load()? 1 : -1;
  if(g_sk_state<0 || g_gles) return;
  int w=1,h=1; backend_window_size(&w,&h); float k=(float)h/1080.0f; if(k<0.5f) k=0.5f;
  float x=48*k, y=(44+52*overlay_lines())*k, ts=0.95f*k;
  glBindFramebuffer(GL_FRAMEBUFFER,0); glViewport(0,0,w,h); glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
  glDisable(GL_STENCIL_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  glEnable(GL_BLEND); glBlendFuncSeparatei(0,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA); glBlendEquationSeparatei(0,GL_FUNC_ADD,GL_FUNC_ADD);
  glUseProgram(g_sk_prog); { float sc[4]={(float)w,(float)h,0,0}; glUniform4fv(g_sk_u_scr,1,sc); } glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,g_sk_tex); glBindSampler(0,0);
  glUniform1i(glGetUniformLocation(g_sk_prog,"t"),0); glBindVertexArray(g_scratch_vao);
  float ix=x, cx=sk_text("Hold",x,y,ts,alpha,1)+8*k, isz=34*k;
  { /* live button icons: the button that now skips, in its own small texture (redrawn when the icons change) */
    extern unsigned prompts_generation(void); extern int prompts_icon_rgba(int,int,int,u8*);
    static GLuint ic; static unsigned gen=~0u; static int have; unsigned g=prompts_generation();
    if(g!=gen){ gen=g; u8 px[64*64*4]; have=prompts_icon_rgba(11,64,64,px);
      if(have){ if(!ic){ glGenTextures(1,&ic); glBindTexture(GL_TEXTURE_2D,ic); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,64,64);
          glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR); }
        glBindTexture(GL_TEXTURE_2D,ic); glTexSubImage2D(GL_TEXTURE_2D,0,0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,px); } }
    if(have && ic){ glBindTexture(GL_TEXTURE_2D,ic);
      sk_quad(cx+2*k,y+2*k-1*k,isz,isz,0,0,1,1,0,0,0,alpha*0.6f); sk_quad(cx,y-1*k,isz,isz,0,0,1,1,1,1,1,alpha);
      glBindTexture(GL_TEXTURE_2D,g_sk_tex); }
    else { glBindTexture(GL_TEXTURE_2D,g_sk_tex);
      sk_quad(cx+2*k,y+2*k-1*k,isz,isz,725/2048.f,144/1024.f,32/2048.f,32/1024.f,0,0,0,alpha*0.6f);
      sk_quad(cx,y-1*k,isz,isz,725/2048.f,144/1024.f,32/2048.f,32/1024.f,1,1,1,alpha); } }
  float end=sk_text("to skip",cx+isz+8*k,y,ts,alpha,1);
  { float hold=g_skip_hold; if(hold>0){ float bw=(end-ix)*hold;   /* hold progress under the text */
      sk_quad(ix,y+42*k,end-ix,4*k,-1,0,0,0,0,0,0,alpha*0.5f); sk_quad(ix,y+42*k,bw,4*k,-1,0,0,0,1,1,1,alpha); } }
  glDisable(GL_BLEND); glUseProgram(0); state_dirty(); }

static void rs_update(void);
static void ds_update(void){ float d= g_rt[0]? TSF(g_rt[0]) : g_zt? TSF(g_zt) : g_scale;   /* depth-only: the depth target's scale (shadow maps) */ if(d!=g_ds){ g_ds=d; rs_update(); } }
static void apply_state(GpuChannel* ch){
  ds_update();
  u32* r=ch->r3d;
  { u32 sig[256]; int n=0;
#define SR(a,b) for(u32 q_=(a);q_<=(b);q_++) sig[n++]=r[q_];
    SR(0x280,0x285) SR(0x300,0x303) SR(0x35F,0x35F) SR(0x36B,0x36B) SR(0x372,0x372) SR(0x380,0x382) SR(0x3D5,0x3D7) SR(0x3E4,0x3E4)
    SR(0x4B3,0x4B3) SR(0x4B8,0x4BA) SR(0x4C3,0x4C3) SR(0x4C7,0x4CA) SR(0x4D0,0x4DF) SR(0x4E0,0x4E7) SR(0x4ED,0x4ED) SR(0x546,0x546)
    SR(0x55B,0x55B) SR(0x565,0x569) SR(0x56F,0x56F) SR(0x591,0x592) SR(0x646,0x648) SR(0x680,0x687) SR(0x780,0x7BF)
#undef SR
    sig[n++]= g_zt? 1u : 0u; memcpy(&sig[n++],&g_ds,4); memcpy(&sig[n++],&g_dl_jx,4); memcpy(&sig[n++],&g_dl_jy,4);
    if(g_state_ok && !memcmp(sig,g_state_sig,(size_t)n*4)){ st_state_skip++; return; }
    memcpy(g_state_sig,sig,(size_t)n*4); g_state_ok=1; }
  if(p_clip){ int m=r[0x35F]&1; if(m!=g_clip_mode){ p_clip(0x8CA1 /* LOWER_LEFT */, m? 0x935F /* ZERO_TO_ONE */ : 0x935E /* NEGATIVE_ONE_TO_ONE */); g_clip_mode=m; } }
  /* grouped so only what changed hits GL */
  static u32 gs[16][20]; int ok=g_gs_ok; g_gs_ok=1;
#define GRP(id_, ...) u32 k_##id_[]={__VA_ARGS__}; if(!ok || memcmp(gs[id_],k_##id_,sizeof k_##id_)) if(memcpy(gs[id_],k_##id_,sizeof k_##id_))
  u32 gsc; memcpy(&gsc,&g_ds,4);
  float vt[6]; memcpy(vt,&r[0x280],24);
  float sx=vt[0], sy=vt[1], tx=vt[3], ty=vt[4];
  u32 gjx, gjy; memcpy(&gjx,&g_dl_jx,4); memcpy(&gjy,&g_dl_jy,4);
  { GRP(0, r[0x280],r[0x281],r[0x282],r[0x283],r[0x284],r[0x285],r[0x35F],r[0x300],r[0x301],r[0x302],r[0x303],r[0x380],r[0x381],r[0x382],gsc,gjx,gjy){
    float x0=tx-fabsf_(sx), y0=ty-fabsf_(sy), w=2*fabsf_(sx), h=2*fabsf_(sy);
    if(w<1||h<1){ u32 vx=r[0x300], vy=r[0x301]; x0=(float)(vx&0xFFFF); w=(float)(vx>>16); y0=(float)(vy&0xFFFF); h=(float)(vy>>16); }
    glViewportIndexedf(0,x0*g_ds+g_dl_jx,y0*g_ds+g_dl_jy,w*g_ds,h*g_ds);
    g_dl_vp[0]=x0*g_ds; g_dl_vp[1]=y0*g_ds; g_dl_vp[2]=w*g_ds; g_dl_vp[3]=h*g_ds;
    float n, f; memcpy(&n,&r[0x302],4); memcpy(&f,&r[0x303],4);
    /* depth goes through the viewport transform (z*scale_z+translate_z) like on hw / yuzu's vk backend.
       SMO's fog pass draws at z=1 with NOTEQUAL to skip the sky, so this has to be exact */
    static int dregs=-1;
    if((vt[2]!=0.0f || vt[5]!=0.0f) && !env_on(&dregs,"SWR_DEPTH_REGS")){ float red= (r[0x35F]&1)? 0.0f : 1.0f; n=vt[5]-vt[2]*red; f=vt[5]+vt[2];
      if(fabsf_(n)<1e-6f) n=0.0f; if(fabsf_(n-1.0f)<1e-6f) n=1.0f; if(fabsf_(f)<1e-6f) f=0.0f; if(fabsf_(f-1.0f)<1e-6f) f=1.0f; }
    glDepthRangeIndexed(0,n,f); g_dl_dr[0]=n; g_dl_dr[1]=f;
    if(r[0x380]&1){ u32 xs=r[0x381], ys=r[0x382]; glEnable(GL_SCISSOR_TEST); glScissorIndexed(0,(GLint)((xs&0xFFFF)*g_ds),(GLint)((ys&0xFFFF)*g_ds),(GLsizei)(((xs>>16)-(xs&0xFFFF))*g_ds+0.5f),(GLsizei)(((ys>>16)-(ys&0xFFFF))*g_ds+0.5f)); }
    else glDisable(GL_SCISSOR_TEST); } }
  /* raster state (winding flips with the Y flip) */
  { float w=2*fabsf_(sx), h=2*fabsf_(sy); int yflip= (w<1||h<1)? 0 : (sy<0);
    GRP(1, r[0x646],r[0x647],r[0x648],r[0x36B],r[0x372],r[0x55B],r[0x56F],(u32)yflip){
    if(r[0x646]){ glEnable(GL_CULL_FACE); glCullFace(r[0x648]==0x404? GL_FRONT : r[0x648]==0x408? GL_FRONT_AND_BACK : GL_BACK); } else glDisable(GL_CULL_FACE);
    { GLenum ff= r[0x647]==0x900? GL_CW : GL_CCW; if(yflip) ff= ff==GL_CW? GL_CCW : GL_CW; glFrontFace(ff); }
    glPolygonMode(GL_FRONT_AND_BACK, r[0x36B]==0x1B01? GL_LINE : r[0x36B]==0x1B00? GL_POINT : GL_FILL);
    if(r[0x372]){ float fac, un; memcpy(&fac,&r[0x55B],4); memcpy(&un,&r[0x56F],4); glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(fac,un); g_dl_po[0]=1; g_dl_po[1]=fac; g_dl_po[2]=un; } else { glDisable(GL_POLYGON_OFFSET_FILL); g_dl_po[0]=0; } } }
  /* depth / stencil */
  { u32 z= g_zt? 1u : 0u;
    GRP(2, z,r[0x4B3],r[0x4C3],r[0x4BA],r[0x4E0],r[0x4E1],r[0x4E2],r[0x4E3],r[0x4E4],r[0x4E5],r[0x4E6],r[0x4E7],r[0x565],r[0x566],r[0x567],r[0x568],r[0x569],r[0x3D5],r[0x3D6],r[0x3D7]){
    if(r[0x4B3] && g_zt){ glEnable(GL_DEPTH_TEST); glDepthFunc(cmp_func(r[0x4C3])); } else glDisable(GL_DEPTH_TEST);
    glDepthMask(r[0x4BA] && g_zt? GL_TRUE : GL_FALSE);
    if(r[0x4E0] && g_zt){ glEnable(GL_STENCIL_TEST);
      glStencilFuncSeparate(GL_FRONT,cmp_func(r[0x4E4]),r[0x4E5],r[0x4E6]); glStencilOpSeparate(GL_FRONT,stencil_op(r[0x4E1]),stencil_op(r[0x4E2]),stencil_op(r[0x4E3])); glStencilMaskSeparate(GL_FRONT,r[0x4E7]);
      if(r[0x565]){ glStencilFuncSeparate(GL_BACK,cmp_func(r[0x569]),r[0x3D5],r[0x3D7]); glStencilOpSeparate(GL_BACK,stencil_op(r[0x566]),stencil_op(r[0x567]),stencil_op(r[0x568])); glStencilMaskSeparate(GL_BACK,r[0x3D6]); }
      else { glStencilFuncSeparate(GL_BACK,cmp_func(r[0x4E4]),r[0x4E5],r[0x4E6]); glStencilOpSeparate(GL_BACK,stencil_op(r[0x4E1]),stencil_op(r[0x4E2]),stencil_op(r[0x4E3])); glStencilMaskSeparate(GL_BACK,r[0x4E7]); } }
    else glDisable(GL_STENCIL_TEST); } }
  /* blend + color masks */
  { GRP(3, r[0x4B8]&1,r[0x4C7],r[0x4C8],r[0x4C9],r[0x4CA]){
    if(r[0x4B8]&1) glEnable(GL_FRAMEBUFFER_SRGB); else glDisable(GL_FRAMEBUFFER_SRGB);   /* framebuffer_srgb */
    float bc[4]; memcpy(bc,&r[0x4C7],16); glBlendColor(bc[0],bc[1],bc[2],bc[3]); } }
  for(int i=0;i<8;i++){
    u32 cm= r[0x3E4]? r[0x680] : r[0x680+i]; int en= r[0x4D8+i]; u32* b=&r[0x780+i*8];
    u32 k[12]={cm&0xFFFF,(u32)en,0,0,0,0,0,0,0,0,0,0};
    if(en){ k[2]=r[0x4B9]; if(r[0x4B9]){ k[3]=b[1]; k[4]=b[2]; k[5]=b[3]; k[6]=b[4]; k[7]=b[5]; k[8]=b[6]; } else { k[3]=r[0x4D0]; k[4]=r[0x4D1]; k[5]=r[0x4D2]; k[6]=r[0x4D3]; k[7]=r[0x4D4]; k[8]=r[0x4D6]; } }
    if(ok && !memcmp(gs[4+i],k,sizeof k)) continue; memcpy(gs[4+i],k,sizeof k);
    glColorMaski(i,(cm&0xF)!=0,(cm&0xF0)!=0,(cm&0xF00)!=0,(cm&0xF000)!=0);
    if(en){ glEnablei(GL_BLEND,i);
      /* hw always uses the alpha fields, separate_alpha doesn't disable them (yuzu agrees). menus' alpha masks need this */
      if(r[0x4B9]){ glBlendEquationSeparatei(i,blend_eq(b[1]),blend_eq(b[4]? b[4] : b[1]));
        glBlendFuncSeparatei(i,blend_factor(b[2]),blend_factor(b[3]),blend_factor(b[5]? b[5] : b[2]),blend_factor(b[6]? b[6] : b[3])); }
      else { glBlendEquationSeparatei(i,blend_eq(r[0x4D0]),blend_eq(r[0x4D3]? r[0x4D3] : r[0x4D0]));
        glBlendFuncSeparatei(i,blend_factor(r[0x4D1]),blend_factor(r[0x4D2]),blend_factor(r[0x4D4]? r[0x4D4] : r[0x4D1]),blend_factor(r[0x4D6]? r[0x4D6] : r[0x4D2])); } }
    else glDisablei(GL_BLEND,i);
  }
  { GRP(12, r[0x591],r[0x592],r[0x4ED],r[0x546]){
    if(r[0x591]){ glEnable(GL_PRIMITIVE_RESTART); glPrimitiveRestartIndex(r[0x592]); } else glDisable(GL_PRIMITIVE_RESTART);
    { float lw; memcpy(&lw,&r[0x4ED],4); if(lw>0 && lw<64) glLineWidth(lw); }
    { float ps; memcpy(&ps,&r[0x546],4); if(ps>0 && ps<256) glPointSize(ps); } } }
#undef GRP
}

/* ============================================================ drawing */
static u32 attr_count(u32 size){ switch(size){ case 0x01: return 4; case 0x02: return 3; case 0x03: return 4; case 0x04: return 2; case 0x05: return 3; case 0x0A: return 4; case 0x0F: return 2;
  case 0x12: return 1; case 0x13: return 3; case 0x18: return 2; case 0x1B: return 1; case 0x1D: return 1; case 0x30: return 4; case 0x31: return 3; } return 4; }

static u32 attr_bits(u32 size){ switch(size){ case 0x01: case 0x02: case 0x04: case 0x12: return 32; case 0x03: case 0x05: case 0x0F: case 0x1B: return 16; case 0x30: case 0x31: return 0; } return 8; }

static GLenum topo(u32 t){ switch(t){ case 0: return GL_POINTS; case 1: return GL_LINES; case 2: return GL_LINE_LOOP; case 3: return GL_LINE_STRIP; case 4: return GL_TRIANGLES; case 5: return GL_TRIANGLE_STRIP;
  case 6: return GL_TRIANGLE_FAN; case 10: return GL_LINES_ADJACENCY; case 11: return GL_LINE_STRIP_ADJACENCY; case 12: return GL_TRIANGLES_ADJACENCY; case 13: return GL_TRIANGLE_STRIP_ADJACENCY; case 14: return GL_PATCHES; } return GL_TRIANGLES; }

void r3d_cb_bind_gl(GpuChannel* ch, int stage, u32 v){
  u32* r=ch->r3d; u32 idx=(v>>4)&31; if(stage>4 || idx>=18) return;
  if(v&1){ g_cb.cb[stage][idx]=((u64)r[0x8E1]<<32)|r[0x8E2]; g_cb.cbsize[stage][idx]=r[0x8E0]; }
  else { g_cb.cb[stage][idx]=0; g_cb.cbsize[stage][idx]=0; } }

/* full draw capture to screenshots/draw_N/ for replaying elsewhere */
static void cap_write(const char* dir, const char* name, const void* d, size_t n){ char p[500]; snprintf(p,sizeof p,"%s/%s",dir,name); FILE* f=fopen(p,"wb"); if(f){ fwrite(d,1,n,f); fclose(f); } }

static void cap_mem(const char* dir, const char* name, u64 gva, u64 n){ if(!gva||!n) return; if(n>(1u<<20)) n=1u<<20; u8* b=malloc(n); gmem_read(gva,b,n); cap_write(dir,name,b,n); free(b); }

static void capture_draw(GpuChannel* ch, int indexed, u32 first, u32 count){
  static int ncap; if(ncap>=8) return; ncap++;
  u32* r=ch->r3d; char dir[400]; path_mkdir(SP_LOGS,"captures"); snprintf(dir,sizeof dir,"%scaptures/draw_%d",path_cwd(SP_LOGS),ncap); plat_mkdir(dir);
  cap_write(dir,"regs.bin",r,0x1000*4);
  { char info[256]; int n=snprintf(info,sizeof info,"indexed=%d first=%u count=%u\n",indexed,first,count); cap_write(dir,"draw.txt",info,(size_t)n); }
  u64 code=((u64)r[0x582]<<32)|r[0x583];
  for(int i=0;i<6;i++){ u32 cfg=r[0x800+i*0x10]; if(i!=1 && !(cfg&1)) continue; char nm[32]; snprintf(nm,sizeof nm,"shader%d.bin",i); cap_mem(dir,nm,code+r[0x801+i*0x10],0x8000);
    u8* cb=malloc(0x8000); gmem_read(code+r[0x801+i*0x10],cb,0x8000); ShaderInfo si; memset(&si,0,sizeof si); char* g=shader_to_glsl(cb,0x8000,i==1? ST_VS : i==5? ST_FS : ST_GS,&si);
    if(g){ snprintf(nm,sizeof nm,"shader%d.glsl",i); cap_write(dir,nm,g,strlen(g)); free(g); } free(cb); }
  for(int st=0;st<5;st++) for(int i=0;i<18;i++) if(g_cb.cb[st][i]){ char nm[32]; snprintf(nm,sizeof nm,"cb_%d_%d.bin",st,i); u32 sz=g_cb.cbsize[st][i]; cap_mem(dir,nm,g_cb.cb[st][i],sz? sz : 16); }
  for(int b=0;b<16;b++){ u32* va=&r[0x700+b*4]; if(!(va[0]&0x1000)) continue; u64 start=((u64)va[1]<<32)|va[2]; u64 lim=((u64)r[0x7C0+b*2]<<32)|r[0x7C1+b*2];
    char nm[32]; snprintf(nm,sizeof nm,"vb_%d.bin",b); if(lim>=start) cap_mem(dir,nm,start,lim-start+1); }
  if(indexed){ u32 fmt=r[0x5F6]; u32 isz= fmt==0? 1 : fmt==1? 2 : 4; u64 ia=((u64)r[0x5F2]<<32)|r[0x5F3]; cap_mem(dir,"ib.bin",ia,(u64)(first+count)*isz); }
  { u64 tb=((u64)r[0x55D]<<32)|r[0x55E], sb=((u64)r[0x557]<<32)|r[0x558]; cap_mem(dir,"tic.bin",tb,0x8000); cap_mem(dir,"tsc.bin",sb,0x4000); }
  LOG("gpu: draw captured in %s\n",dir);
}
/* NVN ssbo table at c0[0x110+16k]: u64 addr + u32 size, for LDG */
#ifndef GL_SHADER_STORAGE_BUFFER
#define GL_SHADER_STORAGE_BUFFER 0x90D2
#endif
static GLuint g_sbuf[3][8];
static GLuint buf_cached(GLenum target, u64 start, u64 len);

static void bind_gbufs(int stage, Sh* s){
  if(!s->si.ngbuf) return; int slot= stage==0? 0 : stage==4? 1 : 2; u64 cb0=g_cb.cb[stage][0];
  static u8* tmp; static size_t cap;
  for(int i=0;i<s->si.ngbuf && i<8;i++){
    if(!g_sbuf[slot][i]) glGenBuffers(1,&g_sbuf[slot][i]);
    u64 addr=0; u32 size=16; if(cb0){ u32 v[3]; gmem_read(cb0+s->si.gbuf_cbuf_off[i],v,12); addr=((u64)v[1]<<32)|v[0]; size=v[2]; }
    if(!size) size=16; if(size>(16u<<20)) size=16u<<20; size=(size+3)&~3u;
    { static int nc=-1; if(nc<0) nc=getenv("SWR_NO_SSBO_CACHE")!=NULL;
      if(!nc && addr && !((s->si.gbuf_wmask>>i)&1)){ GLuint id=buf_cached(GL_SHADER_STORAGE_BUFFER,addr,size); if(id){ glBindBufferBase(GL_SHADER_STORAGE_BUFFER,slot*8+i,id); continue; } } }
    if(cap<size){ tmp=realloc(tmp,size); cap=size; }
    if(addr) gmem_read(addr,tmp,size); else memset(tmp,0,size);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,g_sbuf[slot][i]); glBufferData(GL_SHADER_STORAGE_BUFFER,size,tmp,GL_STREAM_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER,slot*8+i,g_sbuf[slot][i]); } }
/* persistent ring for cbufs (GL 4.4 buffer_storage): memcpy + glBindBufferRange, no 64K realloc per update.
   fences per segment so we never overwrite something the GPU is still reading */
#define UR_SEGS 4
static GLuint g_ur; static u8* g_ur_ptr; static u8* g_ur_shadow; static u32 g_ur_size, g_ur_head, g_ur_align=256; static u64 g_ur_abs; static GLsync g_ur_f[UR_SEGS];
static PFNGLFENCESYNCPROC p_fs; static PFNGLCLIENTWAITSYNCPROC p_cws; static PFNGLDELETESYNCPROC p_ds;
static u64 st_ur_wait; static u32 g_ub_bound[64];

static void ur_init(void){
  if(g_gles || getenv("SWR_NO_UBO_RING")) return;
  PFNGLBUFFERSTORAGEPROC bs=(PFNGLBUFFERSTORAGEPROC)backend_gl_proc("glBufferStorage"); PFNGLMAPBUFFERRANGEPROC mbr=(PFNGLMAPBUFFERRANGEPROC)backend_gl_proc("glMapBufferRange");
  p_fs=(PFNGLFENCESYNCPROC)backend_gl_proc("glFenceSync"); p_cws=(PFNGLCLIENTWAITSYNCPROC)backend_gl_proc("glClientWaitSync"); p_ds=(PFNGLDELETESYNCPROC)backend_gl_proc("glDeleteSync");
  if(!bs || !mbr || !p_fs || !p_cws || !p_ds) return;
  GLint al=256; glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT,&al); if(al<16) al=16; g_ur_align=(u32)al;
  g_ur_size=32u<<20;
  GLuint b=0; glGenBuffers(1,&b); glBindBuffer(GL_UNIFORM_BUFFER,b);
  GLbitfield fl=GL_MAP_WRITE_BIT|GL_MAP_PERSISTENT_BIT|GL_MAP_COHERENT_BIT;
  bs(GL_UNIFORM_BUFFER,(GLsizeiptr)g_ur_size+65536,NULL,fl);
  u8* ptr= glGetError()==GL_NO_ERROR? (u8*)mbr(GL_UNIFORM_BUFFER,0,(GLsizeiptr)g_ur_size+65536,fl) : NULL;
  while(glGetError()!=GL_NO_ERROR){}
  if(!ptr) return;
  g_ur=b; g_ur_ptr=ptr;
  /* a CPU copy of the ring for the reuse compare: the mapped buffer is write-combined memory, and reading it back for
     memcmp took a third of the GPU-submit thread in heavy scenes (MEASURED 2026-11-06, acid fight at 240 FPS, 1311 of
     3962 samples in memcmp). SWR_NO_UR_SHADOW=1 = compare against the mapped memory as before */
  if(!getenv("SWR_NO_UR_SHADOW")) g_ur_shadow=malloc((size_t)g_ur_size+65536); }

/* Retire during setup, fence at the next draw: the current draw can use both
   sides of a boundary. Sealed spans cannot be reused after their last-use fence.
   VS+FS allocate at most 36*64 KB per draw, less than one 8 MB segment. */
static u32 g_ur_pending, g_ur_closed;
static void ur_begin_draw(void){
  for(u32 s=0;s<UR_SEGS;s++) if(g_ur_pending&(1u<<s)){
    if(g_ur_f[s]) p_ds(g_ur_f[s]);
    g_ur_f[s]=p_fs(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
    if(!g_ur_f[s]) glFinish();   /* failed fence: finish before any later overwrite */
  }
  g_ur_pending=0; }
static int ur_reusable(u32 off,u32 sz){
  u32 seg=g_ur_size/UR_SEGS;
  for(u32 s=off/seg;s<=(off+sz-1)/seg;s++) if(g_ur_closed&(1u<<s)) return 0;
  return 1; }
static void ur_wait(u32 s){
  if(g_ur_f[s]){ GLenum rr=p_cws(g_ur_f[s],GL_SYNC_FLUSH_COMMANDS_BIT,0);
    if(rr==GL_TIMEOUT_EXPIRED){ st_ur_wait++;
      do{ rr=p_cws(g_ur_f[s],GL_SYNC_FLUSH_COMMANDS_BIT,2000000000ull); }while(rr==GL_TIMEOUT_EXPIRED); }
    if(rr!=GL_ALREADY_SIGNALED && rr!=GL_CONDITION_SATISFIED){
      WARN("gpu: uniform-ring fence wait failed; finishing GPU work before reuse\n"); glFinish(); }
    p_ds(g_ur_f[s]); g_ur_f[s]=0;
  }
  g_ur_closed&=~(1u<<s); }
static u32 ur_alloc(u32 sz){
  u32 need=(sz+g_ur_align-1)/g_ur_align*g_ur_align, seg=g_ur_size/UR_SEGS;
  u32 off=g_ur_head; if(off+need>g_ur_size){ g_ur_abs+=g_ur_size-off; off=0; }
  u32 cs=(g_ur_head? g_ur_head-1 : 0)/seg;
  u32 es=(off+need-1)/seg;
  while(cs!=es){ g_ur_pending|=1u<<cs; g_ur_closed|=1u<<cs;
    cs=(cs+1)%UR_SEGS; ur_wait(cs); }
  g_ur_head=off+need; g_ur_abs+=need; return off; }
typedef struct { u64 a, gen, abs; u32 sz, epoch, off; } UrC;
static UrC urc[4096];

static void upload_cbufs_ring(int stage, Sh* s){
  extern u64 g_gw_gen; extern int gpu_mem_dirty_since(u64,u64,u64);
  int bb=(stage==0? 0 : stage==4? 1 : 2)*18;
  for(int i=0;i<18;i++){ if(!(s->si.cbuf_mask&(1u<<i))) continue;
    u64 a=g_cb.cb[stage][i]; u32 sz=g_cb.cbsize[stage][i]; if(sz>65536) sz=65536; if(!sz) sz=16;
    if(s->si.cbuf_max[i] && sz>s->si.cbuf_max[i]) sz=s->si.cbuf_max[i];   /* only the bytes the shader reads */
    UrC* e=&urc[(u32)((a>>4)^(a>>16)^(a>>28))&4095]; u32 off;
    /* same submit/address, not GPU-written, ring hasn't wrapped: reuse */
    if(a && e->a==a && e->epoch==g_submit_epoch && e->sz>=sz && g_ur_abs-e->abs<g_ur_size/2 && ur_reusable(e->off,sz) && !gpu_mem_dirty_since(e->gen,a,sz) && gmem_ptr(a,sz) && !memcmp((g_ur_shadow? g_ur_shadow : g_ur_ptr)+e->off,gmem_ptr(a,sz),sz)){ off=e->off; st_cb_skip++; }
    else { st_cb_bytes+=sz; off=ur_alloc(sz); u8* src= a? gmem_ptr(a,sz) : NULL;
      u8* dst= g_ur_shadow? g_ur_shadow+off : g_ur_ptr+off;
      if(src) memcpy(dst,src,sz); else if(a) gmem_read(a,dst,sz); else memset(dst,0,sz);
      if(g_ur_shadow) memcpy(g_ur_ptr+off,dst,sz);
      if(a){ e->a=a; e->sz=sz; e->epoch=g_submit_epoch; e->gen=g_gw_gen; e->off=off; e->abs=g_ur_abs; } }
    if(g_ub_bound[bb+i]!=off+1){ glBindBufferRange(GL_UNIFORM_BUFFER,bb+i,g_ur,off,65536); g_ub_bound[bb+i]=off+1; } } }

static void upload_cbufs(int stage, Sh* s){
  if(g_ur_ptr){ upload_cbufs_ring(stage,s); return; }
  for(int i=0;i<18;i++){ if(!(s->si.cbuf_mask&(1u<<i))) continue;
    u64 a=g_cb.cb[stage][i]; u32 sz=g_cb.cbsize[stage][i]; if(sz>65536) sz=65536; if(!sz) sz=16;
    if(s->si.cbuf_max[i] && sz>s->si.cbuf_max[i]) sz=s->si.cbuf_max[i];   /* only the bytes the shader reads */
    static u8* last[5][18]; static u32 last_sz[5][18];
    if(!last[stage][i]) last[stage][i]=calloc(1,65536);
    /* Guest CPU writes are not in gpu_mem_written. Always compare current bytes;
       address/submission identity alone does not establish unchanged contents. */
    st_cb_bytes+=sz;
    u8* src= a? gmem_ptr(a,sz) : NULL; u8 tmp_local[256]; u8* tmp=NULL;
    if(!src){ static u8 big[65536]; tmp= sz<=256? tmp_local : big; if(a) gmem_read(a,tmp,sz); else memset(tmp,0,sz); src=tmp; }
    if(last_sz[stage][i]<sz || memcmp(last[stage][i],src,sz)){      /* exact compare */
      memcpy(last[stage][i],src,sz); last_sz[stage][i]=sz;
      glBindBuffer(GL_UNIFORM_BUFFER,g_ubuf[stage][i]); glBufferData(GL_UNIFORM_BUFFER,65536,NULL,GL_STREAM_DRAW); glBufferSubData(GL_UNIFORM_BUFFER,0,sz,src); }
    glBindBufferBase(GL_UNIFORM_BUFFER,(stage==0? 0 : stage==4? 1 : 2)*18+i,g_ubuf[stage][i]); } }
/* multi-bind (GL 4.4): a stage's textures + samplers in two calls, none if nothing changed.
   other glBindTexture users (uploads, creation) use g_scratch_unit */
typedef void (APIENTRY*PFN_BT_)(GLuint,GLsizei,const GLuint*);
static PFN_BT_ p_bt, p_bs; static int g_scratch_unit=-1;
static GLuint g_tb_last[3][32], g_sb_last[3][32]; static int g_tb_n[3], g_tb_ok[3]; static u64 st_tb_skip;

static void mb_init(void){
  if(g_gles || getenv("SWR_NO_MULTIBIND")) return;
  GLint mu=0; glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,&mu); if(mu<65) return;
  p_bt=(PFN_BT_)backend_gl_proc("glBindTextures"); p_bs=(PFN_BT_)backend_gl_proc("glBindSamplers");
  if(!p_bt || !p_bs){ p_bt=p_bs=NULL; return; }
  g_scratch_unit=mu-1; glActiveTexture(GL_TEXTURE0+g_scratch_unit); }
/* sampler type mismatch (2D vs array, cube vs array): use a texture view */
static PFNGLTEXTUREVIEWPROC p_tview; static u64 st_tex_view;

static GLuint tex_view(Tex* t, GLenum want){
  if(!p_tview || !t) return 0;
  if(t->view && t->view_target==want) return t->view;
  GLenum a=t->target; u32 layers= a==GL_TEXTURE_2D? 1 : a==GL_TEXTURE_CUBE_MAP? 6 : t->d; u32 nl;
  int ok2d= a==GL_TEXTURE_2D||a==GL_TEXTURE_2D_ARRAY||a==GL_TEXTURE_CUBE_MAP||a==GL_TEXTURE_CUBE_MAP_ARRAY;
  if(!ok2d) return 0;
  if(want==GL_TEXTURE_2D) nl=1; else if(want==GL_TEXTURE_2D_ARRAY) nl=layers;
  else if(want==GL_TEXTURE_CUBE_MAP){ if(layers<6) return 0; nl=6; }
  else if(want==GL_TEXTURE_CUBE_MAP_ARRAY){ if(layers<6) return 0; nl=layers/6*6; }
  else return 0;
  if(t->f.fmt==0 && !t->f.compressed) return 0;
  if(t->view){ glDeleteTextures(1,&t->view); t->view=0; g_fb_sig_ok=0; }
  GLuint v=0; glGenTextures(1,&v); p_tview(v,want,t->id,t->f.ifmt,0,t->levels,0,nl);
  if(glGetError()!=GL_NO_ERROR){ glDeleteTextures(1,&v); return 0; }
  t->view=v; t->view_target=want; st_tex_view++;
  t->vswz[0]=GL_RED; t->vswz[1]=GL_GREEN; t->vswz[2]=GL_BLUE; t->vswz[3]=GL_ALPHA;
  return v; }

static void mb_reset(void){ g_tb_ok[0]=g_tb_ok[1]=g_tb_ok[2]=0; if(g_scratch_unit>=0) glActiveTexture(GL_TEXTURE0+g_scratch_unit); }

static int ifmt_signed(GLenum f){ return f==GL_RGBA8I||f==GL_RGBA16I||f==GL_RGBA32I||f==GL_RG8I||f==GL_RG16I||f==GL_RG32I||f==GL_R8I||f==GL_R16I||f==GL_R32I; }

/* FS key: integer textures (u/isampler) and integer RT outputs (u/ivec4) */
/* texture handle for a slot: from the texture cbuf, or for bindless from whatever bank the shader read.
   split handles (tex | sampler) are combined the same way the shader does it */
static u32 sh_tex_handle(int stage, u32 tcb, const ShTex* st){
  u32 bank=(st->bindless? st->bl_cbuf : tcb)&31; if(bank>=18) return 0;   /* 18 banks per stage */
  u64 cba=g_cb.cb[stage][bank]; u32 h= cba? gmem_r32(cba+st->cbuf_off*4) : 0;
  if(st->bindless && st->bl2){ u32 b2=st->bl2_cbuf&31; u64 c2= b2<18? g_cb.cb[stage][b2] : 0; if(c2) h|=gmem_r32(c2+st->bl2_off*4); }
  return h; }

static Sh* fs_get_keyed(GpuChannel* ch, u64 addr){
  u32* r=ch->r3d; u32 ctl=r[0x487]; u32 count=ctl&15; if(count>8) count=8; u32 rm=0, rs=0;
  for(u32 i=0;i<count;i++){ u32 idx=(ctl>>(4+i*3))&7; u32* rt=&r[0x200+idx*0x10]; if(!rt[4]) continue; GlFmt f=rt_format(rt[4]); if(f.is_int){ rm|=1u<<i; if(ifmt_signed(f.ifmt)) rs|=1u<<i; } }
  g_fs_rtk=0; g_fs_rtm=0; g_fs_rts=0;
  Sh* s0=shader_get(addr,ST_FS,0,0); if(!s0) return s0;
  u32 tm=0, ts=0; int nt=s0->si.ntex; if(nt>32) nt=32;
  if(nt){ u32 tcb=r[0x982]; u64 tic_base=((u64)r[0x55D]<<32)|r[0x55E]; u64 cba=g_cb.cb[4][tcb&31];
    for(int i=0;i<nt;i++){ ShTex* st=&s0->si.tex[i]; if(st->shadow) continue; u32 handle=sh_tex_handle(4,tcb,st); (void)cba;
      u32 tic[8]; gmem_read(tic_base+(handle&0xFFFFF)*32ull,tic,32); u32 ty=(tic[0]>>7)&7;
      Tex* t=tex_from_tic(tic); if(t? t->f.is_int : (ty==3 || ty==4)){ tm|=1u<<i; if((t && ifmt_signed(t->f.ifmt)) || (!t && ty==3)) ts|=1u<<i; } } }
  rm&=s0->si.sph[18]? 0xFF : 0; if(!tm && !rm) return s0;
  g_fs_rtm=rm; g_fs_rts=rs; g_fs_rtk=rm*0x27D4EB2Fu ^ rs*0x165667B1u ^ 0x5A5A0000u;
  Sh* s=shader_get(addr,ST_FS,tm,ts); g_fs_rtk=0; g_fs_rtm=0; g_fs_rts=0; return s; }

/* transparent 0,0,0,0 for bad TICs; an empty GL unit returns opaque black */
static GLuint null_tex(GLenum tg){
  static GLuint n2, na, nc, nca; static const u8 z[4*6]={0};
  GLuint* p= tg==GL_TEXTURE_2D? &n2 : tg==GL_TEXTURE_2D_ARRAY? &na : tg==GL_TEXTURE_CUBE_MAP? &nc : tg==GL_TEXTURE_CUBE_MAP_ARRAY? &nca : NULL;
  if(!p) return 0; if(*p) return *p;
  glGenTextures(1,p); glBindTexture(tg,*p);
  if(tg==GL_TEXTURE_2D){ glTexStorage2D(tg,1,GL_RGBA8,1,1); glTexSubImage2D(tg,0,0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,z); }
  else if(tg==GL_TEXTURE_CUBE_MAP){ glTexStorage2D(tg,1,GL_RGBA8,1,1); for(int f=0;f<6;f++) glTexSubImage2D(GL_TEXTURE_CUBE_MAP_POSITIVE_X+f,0,0,0,1,1,GL_RGBA,GL_UNSIGNED_BYTE,z); }
  else { int d= tg==GL_TEXTURE_CUBE_MAP_ARRAY? 6 : 1; glTexStorage3D(tg,1,GL_RGBA8,1,1,d); glTexSubImage3D(tg,0,0,0,0,1,1,d,GL_RGBA,GL_UNSIGNED_BYTE,z); }
  mb_reset(); return *p; }

static int getenv_cached_rtswz(void){ static int v=-1; if(v<0) v=getenv("SWR_OLD_RT_SWIZZLE")!=NULL; return v; }   /* 1 = old behaviour, ignore reorders on RTs */
/* DLAA on the OpenGL renderer ([Graphics] dlss=1, dlss_gl.c runs NGX through Vulkan). Where it runs in Dread's frame
   (measured with the native Vulkan renderer, see snxvk dlss.c): the scene is the last full-size R11G11B10F target read by
   a full-size R11G11B10F pass before the first small (<= 1/4 width) pass, i.e. the post-effects input. DLSS runs on it at
   its first read after it was drawn this frame, so post effects, bloom and the HUD get the anti-aliased image. A new
   target has to win 30 frames in a row before DLSS moves to it; 30 frames without one (menus, videos) drop it */
extern int snxvk_dlss_mode; extern int dlgl_failed(void), dlgl_waiting(void); extern void dlgl_size(u32 w, u32 h);
extern void dlgl_queue(GLuint color, GLuint depth, GLuint mv, GLenum zfmt, u32 w, u32 h, float jx, float jy, int reset);
static struct {
  u64 reads[16]; int nreads; u64 written[8]; int nwritten;
  u64 cand, cand_z, last_z, frame_best, frame_best_z; int small_seen; u32 scene_w, scene_h; Tex* last_rt0;
  u64 stable, stable_z, chosen, chosen_z; int streak, missing, done, reset, evals, evaluated;
  Tex *need, *need_z;    /* DLSS runs before the draw that first reads the scene target */
  u32 vis_w, vis_h;      /* the part of it the game reads: the picture (ReShade's depth) */
  Tex *amb; int amb_seen;   /* AO: the ambient light target (ao_point 0) */
} g_dlg;
/* DLAA: our own NGX calls; NVIDIA's nvngx_dlss.dll is not shipped: the Play screen fetches it from NVIDIA after the player
   accepts NVIDIA's licence (fe_sys.cpp dlss_get). Without it NGX reports DLSS unavailable and this stays off */
static int dlg_dlss(void){ return snxvk_dlss_mode>0 && !g_gles && !dlgl_failed(); }
/* The same scene point serves TAA ([Graphics] taa=1, when DLAA is not running) and ReShade's depth (reshade_gl.c) */
extern int reshade_gl_on(void); extern void reshade_gl_set_depth(unsigned tex);
static int g_taa_failed;
static int dlg_taa(void){ return g_opt_taa && !g_gles && !g_taa_failed && !dlg_dlss(); }
static int dlg_aa(void){ return dlg_dlss() || dlg_taa(); }       /* jitter and motion vectors */
extern int g_opt_ao; static int g_ao_failed;   /* [Graphics] ambient_occlusion 0..100 (XeGTAO, below) */
static int dlg_ao(void){ return g_opt_ao>0 && !g_gles && !g_ao_failed; }
extern int g_opt_gi; static int g_gi_failed;   /* [Graphics] ssgi 0..100 (ssgi/ssgi_gl.inc) */
static int dlg_gi(void){ return g_opt_gi>0 && !g_gles && !g_gi_failed; }
extern int g_opt_ssr;   /* [Graphics] rough_ssr 0..100: reflections on rough surfaces (ssr/ssr_gl.inc) */
static int dlg_ssr(void){ return g_opt_ssr>0 && ssr_started() && !g_gles && !g_sr_failed; }
#include "roomfade.h"
#include "drawcopies.h"
static int g_rf_failed;   /* [Display] room_blackout (roomfade.c): the scene past the room's edges fades to black */
static int dlg_rf(void){ return !g_rf_failed && !g_gles && roomfade_on(); }
static int dlg_on(void){ return dlg_aa() || dlg_ao() || dlg_gi() || dlg_ssr() || dlg_rf() || reshade_gl_on() || (snxvk_dlss_mode>0 && dlgl_waiting()); }   /* finding the scene target */
static int dlg_full_hdr(const Tex* t){ return t && t->f.ifmt==g_e0 && g_dlg.scene_w && t->w==g_dlg.scene_w && t->h==g_dlg.scene_h; }
static int dlg_written(u64 a){ for(int i=0;i<g_dlg.nwritten;i++) if(g_dlg.written[i]==a) return 1; return 0; }
static Tex* dlg_find(u64 gva, int depth){ for(Tex* t=texh[hkey(gva)];t;t=t->next) if(t->gva==gva && t->is_rt && !!t->f.depth==depth) return t; return NULL; }
/* bind_textures: a render target about to be sampled. The chosen scene target's first read this frame runs DLSS */
static u32 g_dlg_rc;   /* test trace: render-target reads this frame */
static u32 g_dlg_post, g_dlg_evrc; static int g_dlg_wasreset;   /* SWR_TRACE_TAA */
static int sp_trace(void){ static int on=-1, f0, f1; extern int g_frames; if(on<0){ const char* e=getenv("SWR_TRACE_SCENEPT"); on= e && sscanf(e,"%d-%d",&f0,&f1)==2; }
  return on && g_frames>=f0 && g_frames<=f1; }
static int sd_trace(void){ static int on=-1, f0, f1; extern int g_frames; if(on<0){ const char* e=getenv("SWR_TRACE_SCENEDRAWS"); on= e && sscanf(e,"%d-%d",&f0,&f1)==2; }   /* test: F0-F1 */
  return on && g_frames>=f0 && g_frames<=f1; }
/* where AO goes into Dread's frame (SWR_AO_POINT, tests): 0 ambient light (default), 1 the scene before the effects,
   2 the scene point after the effects (old) */
static int ao_point(void){ static int v=-1; if(v<0){ const char* e=getenv("SWR_AO_POINT"); v= !e? 0 : !strcmp(e,"opaque")? 1 : !strcmp(e,"scene")? 2 : 0; } return v; }
/* ---- HDR output with OpenGL (vk_present.inc presents an FP16 scRGB swapchain; backend_gl_hdr says so): which pixels
   are the game's 3D picture, as the native Vulkan renderer finds them (snxvk hdr.c, "SWR HDR: which pixels"): the
   presented image is copied (g_hd.pre) right after the draw that composites the float 3D picture into an 8-bit target,
   before anything else draws into it, and the final pass (screen_quad) expands only pixels the copy and the presented
   image agree on: the HUD, menus and text drawn after the composite stay at paper white. A frame without a lighting
   pass (the G-buffer read into a float target) is not expanded at all (title, file select, Game Over) */
#ifdef _WIN32
extern int backend_gl_hdr(float* paper, float* peak);   /* vk_present.inc */
#else
static int backend_gl_hdr(float* paper, float* peak){ (void)paper; (void)peak; return 0; }   /* HDR output is Windows-only */
#endif
static struct { int on, flags, lit, cap_pending, pre_ok, measure_failed; u64 cap; GLuint pre, pre_src; u32 pre_w, pre_h; GLenum pre_fmt; } g_hd;
static int hd_rgba8(GLenum f){ return f==GL_RGBA8 || f==GL_SRGB8_ALPHA8; }
static void hdg_read(Tex* t){ if(!g_hd.on) return; g_hd.flags|=2|(t->f.ifmt==g_e0? 1 : 0)|(hd_rgba8(t->f.ifmt)? 4 : 0); }
static void hdg_copy(Tex* t){   /* the presented target as composited: into g_hd.pre (same format and size) */
  u32 w=(u32)RW(t), h=(u32)RH(t);
  if(!g_hd.pre || g_hd.pre_w!=w || g_hd.pre_h!=h || g_hd.pre_fmt!=t->f.ifmt){
    if(g_hd.pre) glDeleteTextures(1,&g_hd.pre);
    glGenTextures(1,&g_hd.pre); glBindTexture(GL_TEXTURE_2D,g_hd.pre); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,(GLsizei)w,(GLsizei)h);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,0x8A48,0x8A4A);   /* TEXTURE_SRGB_DECODE = SKIP_DECODE, as the final pass reads the shown one */
    g_hd.pre_w=w; g_hd.pre_h=h; g_hd.pre_fmt=t->f.ifmt; state_dirty(); }
  glCopyImageSubData(t->id,GL_TEXTURE_2D,0,0,0,0,g_hd.pre,GL_TEXTURE_2D,0,0,0,0,(GLsizei)w,(GLsizei)h,1);
  g_hd.pre_src=t->id; g_hd.pre_ok=1; }
/* r3d_draw_gl, after the draw's textures are bound and before it is made */
static void hdg_draw(void){
  if(!g_hd.on) return;
  if(g_hd.cap_pending){ g_hd.cap_pending=0; Tex* c=tex_find_rt(g_hd.cap); if(c && c->target==GL_TEXTURE_2D) hdg_copy(c); }
  Tex* rt0= g_nrt? g_rt[0] : NULL;
  if(rt0){
    if((g_hd.flags&4) && rt0->f.ifmt==g_e0) g_hd.lit=1;   /* lighting: the G-buffer read into a float target */
    if((g_hd.flags&1) && hd_rgba8(rt0->f.ifmt) && rt0->target==GL_TEXTURE_2D){ g_hd.cap=rt0->gva; g_hd.cap_pending=1; g_hd.pre_ok=0; } }
  g_hd.flags=0; }
/* ---- FSR ([Graphics] upscaler=fsr1, upscale_quality): the 3D picture drawn smaller and upscaled by AMD FSR 1
   (runtime/fsr/fsr1.glsl) before the HUD is drawn over it, so the HUD, text, menus and videos keep the full size.
   Dread draws its 3D picture into full-size targets (the G-buffer, the HDR targets, their depth: marked lo below, at
   the resolution scale times g_lo), then composites it (bloom, tone mapping) into the presented 8-bit target in one
   draw and draws the HUD on that. With FSR that one draw goes into a small copy of the presented target (g_fsr.tmp);
   EASU enlarges it and RCAS sharpens it into the presented target itself. The picture is tone mapped and TAA has run by
   then, as EASU wants it. FXAA (antialiasing=1), if on, runs on the small picture first, and the final pass then does
   neither FXAA nor sharpening on it: RCAS takes the sharpening setting's place */
static struct { int flags, failed; Tex tmp, zfull; Tex *redir, *zcut; u64 zfrom, zgen; GLuint did; int shown; u64 pres[4]; int npres; u32 pw, ph;
  GLuint easu, rcas, up, aa, fbo, vao; GLint le, lr; u32 uw, uh, aw, ah; u64 n; } g_fsr;
static int gp_on(void); static const char* TAA_VS; static GLuint g_down_prog; static GLint g_down_xf, g_down_px; extern int g_opt_aa, g_opt_sharp;   /* below */
static const char* FSR_EASU_FS="#version 430 core\nlayout(binding=0) uniform sampler2D t; uniform vec4 v; out vec4 o;\n" FSR1_GLSL
  "void main(){ o=vec4(fsr_easu(t,floor(gl_FragCoord.xy),v.xy,1.0/vec2(textureSize(t,0))),1.0); }\n";
static const char* FSR_RCAS_FS="#version 430 core\nlayout(binding=0) uniform sampler2D t; uniform vec4 v; out vec4 o;\n" FSR1_GLSL
  "void main(){ o=vec4(fsr_rcas(t,gl_FragCoord.xy,1.0/vec2(textureSize(t,0)),v.x),1.0); }\n";
/* render size / output size for the settings now; 1 = no upscaling */
float swr_fsr_lo(void){ return g_opt_upscaler && g_opt_upscale>1.01f? 1.0f/g_opt_upscale : 1.0f; }
/* RCAS's strength (exp2(-stops), 0 = none) for the sharpening setting */
float swr_fsr_sharp(void){ static float e=-2.0f; if(e<-1.5f){ const char* q=getenv("SWR_FSR_SHARP"); e= q? (float)atof(q) : -1.0f; }
  if(e>=0.0f) return e; int k=g_opt_sharp; return k<=0? 0.35f : k>=100? 1.0f : 0.35f+0.65f*(float)k/100.0f; }
static float fsr_lo(void){ if(g_gles || !p_cis || g_fsr.failed) return 1.0f; return swr_fsr_lo(); }
static void fsr_present_note(const Tex* t){   /* the presented targets: never drawn small */
  g_fsr.pw=t->w; g_fsr.ph=t->h; for(int i=0;i<g_fsr.npres;i++) if(g_fsr.pres[i]==t->gva) return;
  g_fsr.pres[g_fsr.npres<4? g_fsr.npres++ : 3]=t->gva; }
static int fsr_shown(const Tex* t){ for(int i=0;i<g_fsr.npres;i++) if(g_fsr.pres[i]==t->gva) return 1; return 0; }
static void rt_resize(Tex* t, float osf, float nsf); static void rt_resize_end(void);
/* a depth-tested draw over the finished picture (Dread has some, func less, writing: solid things drawn on the presented
   target after a depth clear): its depth at the output's size, taken from the scene's (z) when that changed since */
static Tex* fsr_depth(Tex* z){
  Tex* t=&g_fsr.zfull; float k=g_scale; u32 w=sf_px(z->w,k), h=sf_px(z->h,k);
  if(!t->id || t->pre_w!=w || t->pre_h!=h || t->f.ifmt!=z->f.ifmt){
    if(t->id) glDeleteTextures(1,&t->id);
    memset(t,0,sizeof *t); t->w=z->w; t->h=z->h; t->d=t->levels=1; t->target=GL_TEXTURE_2D; t->f=z->f; t->fkey=z->fkey; t->is_rt=1; t->pre_w=w; t->pre_h=h;
    glGenTextures(1,&t->id); mb_reset(); glBindTexture(GL_TEXTURE_2D,t->id); glTexStorage2D(GL_TEXTURE_2D,1,z->f.ifmt,(GLsizei)w,(GLsizei)h); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0);
    g_fsr.zfrom=0; g_fb_sig_ok=0; LOG("FSR: a depth-tested draw over the finished picture: depth %ux%u of its own\n",w,h); }
  if(g_fsr.zfrom!=z->gva || g_fsr.zgen!=z->wgen){ g_fsr.zfrom=z->gva; g_fsr.zgen=z->wgen;
    int ds= z->f.fmt==GL_DEPTH_STENCIL; GLenum att= ds? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT, none=GL_NONE, c0=GL_COLOR_ATTACHMENT0;
    glDisable(GL_SCISSOR_TEST); glDepthMask(GL_TRUE); glStencilMaskSeparate(GL_FRONT_AND_BACK,0xFF);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,att,GL_TEXTURE_2D,z->id,0); glReadBuffer(GL_NONE);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,att,GL_TEXTURE_2D,t->id,0); glDrawBuffers(1,&none);
    glBlitFramebuffer(0,0,(GLint)sf_px(z->w,TSF(z)),(GLint)sf_px(z->h,TSF(z)),0,0,(GLint)w,(GLint)h,GL_DEPTH_BUFFER_BIT|(ds? GL_STENCIL_BUFFER_BIT : 0),GL_NEAREST);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER,att,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,att,GL_TEXTURE_2D,0,0);
    glReadBuffer(GL_COLOR_ATTACHMENT0); glDrawBuffers(1,&c0); glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); state_dirty(); }
  t->gva=z->gva; return t; }
/* bind_framebuffer, FSR on: the targets of a scene pass (a full-size HDR target among them, or the G-buffer's set) and
   its depth go to the render size, once; a depth of another size than the colour target is left out (most of Dread's draws
   on the presented target keep the scene's depth bound with the test off) or replaced; and the redirected composite's target */
static void fsr_targets(const u32* r, GLuint* sig, const int* lay){
  g_fsr.zcut=NULL;
  if(g_fsr.redir && g_rt[0]==g_fsr.redir){ g_rt[0]=&g_fsr.tmp; sig[0]=g_fsr.tmp.id; g_zt=NULL; return; }
  Tex* c=g_rt[0]; if(!c || !g_fsr.npres) return;
  int scene=0; if(c->w==g_fsr.pw && c->h==g_fsr.ph){ scene= g_nrt>=4; for(int i=0;i<g_nrt;i++) if(g_rt[i] && g_rt[i]->f.ifmt==g_e0) scene=1; }
  if(scene){ int ch=0;
    for(int i=0;i<=g_nrt;i++){ Tex* t= i<g_nrt? g_rt[i] : g_zt;
      if(!t || t->lo || t->w!=c->w || t->h!=c->h || t->target!=GL_TEXTURE_2D || t->vol || (i<g_nrt && lay[i]!=-2) || fsr_shown(t)) continue;
      float o=TSF(t); rt_resize(t,o,g_scale*g_lo); t->lo=1; ch=1; }
    if(ch){ rt_resize_end(); for(int i=0;i<g_nrt;i++) if(lay[i]==-2) sig[i]= g_rt[i]? g_rt[i]->id : 0; } }
  if(g_zt && TSF(g_zt)!=TSF(c)){
    Tex* z=g_zt; g_fsr.zcut=z; g_zt=NULL;   /* a clear does it apart: r3d_clear_gl */
    if((r[0x4B3]&1) && g_clear_layer<0 && !c->lo && c->w==z->w && c->h==z->h && z->target==GL_TEXTURE_2D) g_zt=fsr_depth(z); } }
static void fsr_tex(GLuint id, GLenum fmt, u32 w, u32 h){
  glBindTexture(GL_TEXTURE_2D,id); glTexStorage2D(GL_TEXTURE_2D,1,fmt,(GLsizei)w,(GLsizei)h); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D,0x8A48,0x8A4A); }   /* TEXTURE_SRGB_DECODE = SKIP_DECODE */
/* r3d_draw_gl, the draw's textures bound: 1 = this draw composites the 3D picture into the presented target, and goes
   into g_fsr.tmp instead (bind_framebuffer) */
static int fsr_composite(const u32* r){
  Tex* p= g_nrt==1? g_rt[0] : NULL;
  if(g_lo==1.0f || !(g_fsr.flags&1) || !p || p->lo || !hd_rgba8(p->f.ifmt) || p->target!=GL_TEXTURE_2D || p->w!=g_fsr.pw || p->h!=g_fsr.ph || !fsr_shown(p)) return 0;
  if((r[0x4D8]&1) || (r[0x4B3]&1)) return 0;   /* blended or depth-tested: not the composite */
  if(g_dl_vp[0]>1.0f || g_dl_vp[1]>1.0f || g_dl_vp[2]<(float)RW(p)*0.98f || g_dl_vp[3]<(float)RH(p)*0.98f) return 0;   /* the whole picture only */
  if(!g_fsr.easu){
    char err[1024]; err[0]=0; GLuint a=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err), b= a? compile(GL_FRAGMENT_SHADER,FSR_EASU_FS,err,sizeof err) : 0; g_fsr.easu= a&&b? link2(a,b,0) : 0;
    a=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err); b= a? compile(GL_FRAGMENT_SHADER,FSR_RCAS_FS,err,sizeof err) : 0; g_fsr.rcas= a&&b? link2(a,b,0) : 0;
    if(!g_fsr.easu || !g_fsr.rcas){ g_fsr.failed=1; LOG("FSR: its shaders do not compile on this driver, off: %s\n",err); return 0; }   /* the next frame goes back to full size (frame_stats) */
    g_fsr.le=glGetUniformLocation(g_fsr.easu,"v"); g_fsr.lr=glGetUniformLocation(g_fsr.rcas,"v"); glGenFramebuffers(1,&g_fsr.fbo); glGenVertexArrays(1,&g_fsr.vao); }
  Tex* t=&g_fsr.tmp; float k=g_scale*g_lo; u32 w=sf_px(p->w,k), h=sf_px(p->h,k);
  mb_reset();   /* our binds go to the scratch unit: the draw's textures stay bound */
  if(!t->id || t->pre_w!=w || t->pre_h!=h || t->f.ifmt!=p->f.ifmt){
    if(t->id) glDeleteTextures(1,&t->id);
    memset(t,0,sizeof *t); t->w=p->w; t->h=p->h; t->d=t->levels=1; t->target=GL_TEXTURE_2D; t->f=p->f; t->fkey=p->fkey; t->is_rt=1; t->lo=1; t->pre_w=w; t->pre_h=h;
    glGenTextures(1,&t->id); fsr_tex(t->id,p->f.ifmt,w,h); g_fb_sig_ok=0; }
  t->gva=p->gva; g_fsr.redir=p; return 1; }
static void fsr_quad(GLuint src, GLuint dst, u32 w, u32 h){
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,dst,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glViewportIndexedf(0,0,0,(float)w,(float)h); glBindTexture(GL_TEXTURE_2D,src); }
/* right after the composite: (FXAA,) EASU, RCAS into the presented target */
static void fsr_upscale(void){
  Tex* p=g_fsr.redir; g_fsr.redir=NULL; u32 w=RW(p), h=RH(p), sw=g_fsr.tmp.pre_w, sh=g_fsr.tmp.pre_h; float k=(float)p->w*g_scale*g_lo/(float)w, ky=(float)p->h*g_scale*g_lo/(float)h;
  if(gp_on()) gp_mark("ours: FSR 1");
  glUseProgram(0); g_pipe_on=0; glBindFramebuffer(GL_FRAMEBUFFER,g_fsr.fbo); glBindVertexArray(g_fsr.vao);
  glDisable(GL_SCISSOR_TEST); glDisablei(GL_BLEND,0); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST);
  glDisable(GL_FRAMEBUFFER_SRGB); glDisable(GL_POLYGON_OFFSET_FILL); glColorMaski(0,1,1,1,1);
  glActiveTexture(GL_TEXTURE0); glBindSampler(0,0);
  GLuint src=g_fsr.tmp.id;
  if(g_opt_aa && g_down_prog){   /* the final pass's FXAA, at 1:1 */
    if(!g_fsr.aa || g_fsr.aw!=sw || g_fsr.ah!=sh){ if(g_fsr.aa) glDeleteTextures(1,&g_fsr.aa); glGenTextures(1,&g_fsr.aa); fsr_tex(g_fsr.aa,GL_RGBA8,sw,sh); g_fsr.aw=sw; g_fsr.ah=sh; }
    fsr_quad(src,g_fsr.aa,sw,sh); glUseProgram(g_down_prog); { float x[4]={0,0,1,1}, q[4]={1.0f/(float)sw,1.0f/(float)sh,1.0f,0.0f}; glUniform4fv(g_down_xf,1,x); glUniform4fv(g_down_px,1,q); }
    glDrawArrays(GL_TRIANGLE_STRIP,0,4); src=g_fsr.aa; }
  float sharp=swr_fsr_sharp(); GLuint dst=p->id;
  if(sharp>0.0f){ if(!g_fsr.up || g_fsr.uw!=w || g_fsr.uh!=h){ if(g_fsr.up) glDeleteTextures(1,&g_fsr.up); glGenTextures(1,&g_fsr.up); fsr_tex(g_fsr.up,GL_RGBA8,w,h); g_fsr.uw=w; g_fsr.uh=h; } dst=g_fsr.up; }
  fsr_quad(src,dst,w,h); glUseProgram(g_fsr.easu); { float v[4]={k,ky,0,0}; glUniform4fv(g_fsr.le,1,v); } glDrawArrays(GL_TRIANGLES,0,3);
  if(sharp>0.0f){ fsr_quad(g_fsr.up,p->id,w,h); glUseProgram(g_fsr.rcas); { float v[4]={sharp,0,0,0}; glUniform4fv(g_fsr.lr,1,v); } glDrawArrays(GL_TRIANGLES,0,3); }
  glUseProgram(0); glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); g_rt[0]=p; p->wgen++; g_tmap_gen++; g_fb_sig_ok=0; g_fsr.did=p->id;
  if(++g_fsr.n==1) LOG("FSR 1 (OpenGL): the 3D picture %ux%u upscaled to %ux%u%s, sharpening %.2f\n",sw,sh,w,h,g_opt_aa? " after FXAA" : "",sharp);
  state_dirty(); mb_reset(); if(gp_on()) gp_mark_rt(); }
/* ---- Mirror mode ([Graphics] mirror=1, svc_hid.c g_opt_mirror): the world drawn mirrored left-right, the HUD and text as
   they are. Dread composites its finished 3D picture (bloom, tone mapping, the game's own effects: everything after the
   scene point TAA/DLAA use) into the presented 8-bit target in one draw, then draws its HUD layer, the HUD and menus over
   it (the HDR output's "which pixels", above). In a frame with a lighting pass (or one that goes on from it without:
   svc_hid.c swr_mirror_picture), that target is flipped in place right
   after the composite: at the next draw that is not another composite into it, or at the present. So TAA, DLAA, AO and
   their motion vectors see the game's own picture, and FXAA / sharpening (the final pass) the shown one. Videos, the
   title, file select and Game Over (no lighting pass) are never flipped, nor the game's menus (swr_game_menu: pause,
   map, options and dialogs have a lighting pass too, and their text would come out mirrored).
   The minimap: Dread draws it into its own target (1280x720 docked; the rooms, then pp_minimap_nx, then its icons, inside
   the draws' scissor box) and copies that onto the picture with a HUD program. In a frame whose world was flipped and
   outside the game's menus (the map screen stays as it is), the scissor box of the pp_minimap_nx draw's target is
   flipped in place at the next draw into another target, so the minimap matches the world */
extern int g_opt_mirror;
static struct { int flags, lit, done; Tex* pend; GLuint tmp[2]; u32 tw[2], th[2]; GLenum tf[2]; u64 flips, mflips;
  Tex* mm; int mx0, my0, mx1, my1; } g_mir;
static void mir_read(Tex* t){ if(g_opt_mirror) g_mir.flags|=2|(t->f.ifmt==g_e0? 1 : 0)|(hd_rgba8(t->f.ifmt)? 4 : 0); }
/* the box x0..x1, y0..y1 (host texels) of t mirrored left-right in place; k: which scratch copy (0 world, 1 minimap) */
static void mir_flip_box(Tex* t, int k, int x0, int y0, int x1, int y1){
  u32 w=(u32)RW(t), h=(u32)RH(t);
  if(x0<0) x0=0; if(y0<0) y0=0; if(x1>(int)w) x1=(int)w; if(y1>(int)h) y1=(int)h;
  if(x1<=x0 || y1<=y0) return;
  mb_reset();   /* our binds go to the scratch unit: the draw's textures stay bound */
  if(!g_mir.tmp[k] || g_mir.tw[k]!=w || g_mir.th[k]!=h || g_mir.tf[k]!=t->f.ifmt){
    if(g_mir.tmp[k]) glDeleteTextures(1,&g_mir.tmp[k]);
    glGenTextures(1,&g_mir.tmp[k]); glBindTexture(GL_TEXTURE_2D,g_mir.tmp[k]); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,(GLsizei)w,(GLsizei)h);
    g_mir.tw[k]=w; g_mir.th[k]=h; g_mir.tf[k]=t->f.ifmt; }
  glCopyImageSubData(t->id,GL_TEXTURE_2D,0,x0,y0,0,g_mir.tmp[k],GL_TEXTURE_2D,0,x0,y0,0,(GLsizei)(x1-x0),(GLsizei)(y1-y0),1);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_mir.tmp[k],0); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  glBlitFramebuffer(x0,y0,x1,y1,x1,y0,x0,y1,GL_COLOR_BUFFER_BIT,GL_NEAREST);   /* x mirrored, texel for texel */
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo);
  t->wgen++; state_dirty(); }
extern volatile i32 g_vi_crop[4];
static void mir_flip(Tex* t){   /* the part that is shown: the target can be wider (widths are rounded up to 16) */
  int x0=0, x1=(int)RW(t); { i32 l=g_vi_crop[0], r=g_vi_crop[2], b=g_vi_crop[3];
    if(l>=0 && r>l && r<=(i32)t->w && b<=(i32)t->h){ float k=(float)RW(t)/t->w; x0=(int)(l*k+0.5f); x1=(int)(r*k+0.5f); } }
  mir_flip_box(t,0,x0,0,x1,(int)RH(t)); g_mir.done=1;
  if(++g_mir.flips==1) LOG("mirror: the 3D picture is flipped (OpenGL, target %llx %ux%u)\n",(unsigned long long)t->gva,(u32)RW(t),(u32)RH(t)); }
/* r3d_draw_gl, after the draw's textures are bound: 1 = it flipped (the draw's state is set again) */
static int mir_draw(int minimap, const u32* r){
  if(!g_opt_mirror){ g_mir.pend=NULL; g_mir.mm=NULL; g_mir.flags=0; return 0; }
  Tex* rt0= g_nrt? g_rt[0] : NULL; int did=0;
  if(g_mir.mm && rt0!=g_mir.mm){   /* the minimap is finished: flip its box */
    mir_flip_box(g_mir.mm,1,g_mir.mx0,g_mir.my0,g_mir.mx1,g_mir.my1); g_mir.mm=NULL; did=1;
    if(++g_mir.mflips==1) LOG("mirror: the minimap is flipped too (OpenGL, box %d,%d-%d,%d)\n",g_mir.mx0,g_mir.my0,g_mir.mx1,g_mir.my1); }
  if(minimap && rt0 && g_mir.done && (r[0x380]&1) && rt0->w && rt0->h){ extern int swr_game_menu(void);
    if(!swr_game_menu()){ float sx=(float)RW(rt0)/rt0->w, sy=(float)RH(rt0)/rt0->h; u32 xs=r[0x381], ys=r[0x382];
      g_mir.mm=rt0; g_mir.mx0=(int)((xs&0xFFFF)*sx); g_mir.mx1=(int)((xs>>16)*sx+0.5f); g_mir.my0=(int)((ys&0xFFFF)*sy); g_mir.my1=(int)((ys>>16)*sy+0.5f); } }
  int comp= rt0 && (g_mir.flags&1) && hd_rgba8(rt0->f.ifmt) && rt0->target==GL_TEXTURE_2D && rt0->w>=640 && rt0->h>=360;
  if(g_mir.pend && !(comp && rt0==g_mir.pend)){ mir_flip(g_mir.pend); g_mir.pend=NULL; did=1; }
  if(rt0 && (g_mir.flags&4) && rt0->f.ifmt==g_e0) g_mir.lit=1;   /* lighting: the G-buffer read into a float target */
  if(comp){ extern int swr_mirror_picture(int); if(swr_mirror_picture(g_mir.lit)) g_mir.pend=rt0; }   /* svc_hid.c: not in the menus; the pause, map and options screens are lit too */
  g_mir.flags=0; return did; }
/* blit_to_screen: the composite was the frame's last draw */
static void mir_present(GLuint tex){
  if(g_mir.pend && g_mir.pend->id==tex) mir_flip(g_mir.pend);
  g_mir.pend=NULL; g_mir.mm=NULL; g_mir.lit=0; g_mir.done=0; g_mir.flags=0; }
static void dlg_read(Tex* t){
  if(!dlg_on() || !t->is_rt) return;
  g_dlg_rc++;
  /* a picture width that is no multiple of 16 (picture shape Window) is read through a copy of the target's visible part
     (rt_crop): the effects work on the target itself. The copy is refreshed when the draw's textures are bound again */
  u32 vw=RW(t), vh=RH(t); { Tex* p=dlg_find(t->gva,t->f.depth); if(p && p->crop==t) t=p; }
  /* the frame's first full-size HDR -> full-size HDR read (Dread: the lighting pass reading the ambient/probe light the
     G-buffer pass accumulated): AO and SSGI go there */
  if((dlg_gi() || dlg_ssr() || dlg_ao() && ao_point()==0) && !g_dlg.amb_seen && dlg_full_hdr(t) && dlg_written(t->gva) && g_nrt && g_rt[0] && g_rt[0]!=t && dlg_full_hdr(g_rt[0])){ g_dlg.amb_seen=1; g_dlg.amb=t; }
  if(sd_trace()) LOG("scenedraw:   reads %llx %ux%u fmt %x%s\n",(unsigned long long)t->gva,t->w,t->h,t->f.ifmt,t->f.depth? " depth" : "");
  if(dlg_full_hdr(t) && dlgl_waiting()) dlgl_size(RW(t),RH(t));   /* DLAA had no memory at another size: again */
  if(dlg_full_hdr(t) && g_dlg.nreads<16){ int dup=0; for(int i=0;i<g_dlg.nreads;i++) dup|=g_dlg.reads[i]==t->gva; if(!dup) g_dlg.reads[g_dlg.nreads++]=t->gva; }
  if(g_dlg.done || !g_dlg.chosen || t->gva!=g_dlg.chosen || !dlg_written(t->gva)) return;
  g_dlg.done=1;
  Tex* z= g_dlg.chosen_z? dlg_find(g_dlg.chosen_z,1) : NULL;
  if(!z || z->w!=t->w || z->h!=t->h || t->target!=GL_TEXTURE_2D || z->target!=GL_TEXTURE_2D) return;
  g_dlg.need=t; g_dlg.need_z=z; g_dlg.vis_w=vw; g_dlg.vis_h=vh;
  if(sp_trace()){ extern int g_frames; LOG("scenept: frame %d at read %u (written %d, reads %d)\n",g_frames,g_dlg_rc,g_dlg.nwritten,g_dlg.nreads); } }
/* r3d_draw_gl, after the draw's textures are bound: a new small pass ends the scene part of the frame; what it writes */
static void dlg_draw(void){
  if(!dlg_on()){ g_dlg.nreads=0; return; }
  Tex* rt0= g_nrt? g_rt[0] : NULL;
  if(g_zt && g_zt->f.depth && rt0 && rt0->w==g_zt->w && rt0->h==g_zt->h && g_zt->w>=640){ g_dlg.last_z=g_zt->gva; g_dlg.scene_w=g_zt->w; g_dlg.scene_h=g_zt->h; }
  if(rt0 && rt0!=g_dlg.last_rt0 && !g_dlg.small_seen && g_dlg.scene_w && rt0->w*4<=g_dlg.scene_w){   /* the first small pass */
    g_dlg.small_seen=1; g_dlg.frame_best=g_dlg.cand;
    for(int i=0;i<g_dlg.nreads;i++) g_dlg.frame_best=g_dlg.reads[i];   /* the target the bloom pass reads: after the post effects */
    g_dlg.frame_best_z=g_dlg.cand_z; }
  g_dlg.last_rt0=rt0;
  if(dlg_full_hdr(rt0)){
    if(g_dlg.evaluated && rt0->gva==g_dlg.chosen) g_dlg_post++;
    if(!dlg_written(rt0->gva) && g_dlg.nwritten<8) g_dlg.written[g_dlg.nwritten++]=rt0->gva;
    for(int i=0;i<g_dlg.nreads;i++) if(g_dlg.reads[i]!=rt0->gva){ g_dlg.cand=g_dlg.reads[i]; g_dlg.cand_z=g_dlg.last_z; } }
  g_dlg.nreads=0; }
/* ---- jitter and motion vectors (as in the native Vulkan renderer's dlss.c): each depth-prepass draw of the scene
   (depth writes on, triangle list, no geometry/tessellation stage) has its positions captured by transform feedback;
   at the DLSS point the frame's captured draws are drawn again with this frame's positions and last frame's of the same
   draw (same vertex shader, buffers and draw parameters, the n-th such draw of the frame), depth test EQUAL against the
   scene depth, so a pixel gets the motion of the surface the game shows there. Jitter: the scene draws that write depth
   or test it EQUAL (prepass and G-buffer) move by a sub-pixel Halton(2,3) offset through the viewport */
#define DMV_BYTES (64u<<20)
#define DMV_MAX 2048
#define DMV_STRIDE 16u   /* bytes a captured vertex: swr_xfb_pos = gl_Position (dlg_vs_xfb) */
typedef struct { u64 key; u32 occ, off, verts, inst; int group; float vp[4], vpj[4], dr[2], po[3]; int clip; } DmvRec;
static struct { GLuint buf[2]; u32 used[2], nrec[2], cur; DmvRec rec[2][DMV_MAX];
  float jx, jy; u32 jframe; int jit_ok, jit_used, hold, misses, failed;
  GLuint prog, vao, fbo, mv; u32 mvw, mvh; GLint loc_c, loc_p;
  float cam[2][32]; int camok[2]; DmvRec camd[2]; GLuint cprog, cvao; GLint cl_t, cl_p, cl_z, cl_s; } g_dmv;
/* r3d_draw_gl: this frame's camera, from its first depth-writing scene draw: VS bank 3 = projection, then the view
   matrix (checked for a perspective projection), with that draw's viewport, jitter and depth range */
static DrawCopies g_copies;   /* DmvRec.group: a draw's copies in it, -1: not known */
static int dlg_scene_draw(void);
static void dlg_cam_note(u32* r){
  u32 c=g_dmv.cur;
  /* also with AO alone (its background fade, ao_pass, needs the view matrix) */
  if(g_dmv.camok[c] || !(dlg_aa() || dlg_ao() || dlg_gi() || dlg_ssr() || dlg_rf()) || !g_dlg.chosen || g_dlg.done || !g_zt || g_zt->gva!=g_dlg.chosen_z || !(r[0x4BA] && r[0x4B3]) || ((r[0x820]|r[0x830]|r[0x840])&1)) return;
  u64 ca=g_cb.cb[0][3]; u32 sz=g_cb.cbsize[0][3]; float m[32];
  if(!ca || sz<128) return;
  gmem_read(ca,m,128);
  #define AZ(x) (fabsf(x)<1e-5f)
  if(!(m[0]>0.05f && m[5]>0.05f && AZ(m[1])&&AZ(m[2])&&AZ(m[3])&&AZ(m[4])&&AZ(m[6])&&AZ(m[7])&&AZ(m[8])&&AZ(m[9])&&AZ(m[12])&&AZ(m[13])&&AZ(m[15])
     && fabsf(m[14]+1.f)<1e-4f && AZ(m[28])&&AZ(m[29])&&AZ(m[30]) && fabsf(m[31]-1.f)<1e-4f)) return;
  #undef AZ
  memcpy(g_dmv.cam[c],m,128); g_dmv.camok[c]=1;
  DmvRec* d=&g_dmv.camd[c]; memset(d,0,sizeof *d);
  memcpy(d->vp,g_dl_vp,16); d->vpj[0]=g_dl_vp[0]+g_dl_jx; d->vpj[1]=g_dl_vp[1]+g_dl_jy; d->vpj[2]=g_dl_vp[2]; d->vpj[3]=g_dl_vp[3];
  memcpy(d->dr,g_dl_dr,8); d->clip=r[0x35F]&1; }
extern void* glq_alloc(size_t sz, size_t extra, void (*ex)(void*)); extern void glq_commit(void); extern int glq_active(void);
typedef void (APIENTRY* PFN_BTF)(GLenum); typedef void (APIENTRY* PFN_ETF)(void);
static PFN_BTF r_btf; static PFN_ETF r_etf;
static volatile int g_tf_missing;
static void e_tf(void* p){   /* on the GL thread, where the driver hands out the functions */
  if(!r_btf){ r_btf=(PFN_BTF)backend_gl_proc("glBeginTransformFeedback"); r_etf=(PFN_ETF)backend_gl_proc("glEndTransformFeedback"); }
  if(!r_btf || !r_etf){ g_tf_missing=1; return; }
  if(*(int*)p) r_btf(GL_TRIANGLES); else r_etf(); }
static void dmv_tf(int begin){   /* begin/end transform feedback: not in the queue's table, a custom entry on the GL thread */
  if(!glq_active()){ e_tf(&begin); return; }
  int* q=(int*)glq_alloc(sizeof(int),0,e_tf); *q=begin; glq_commit(); }
/* ---- driver time per draw (test: SWR_TRACE_DRAWCOST=1): time on the GL thread from the program bind to the draw and of
   the draw itself. Logged for the first draw of every shader pair + state and for every draw over 2 ms, with what was new
   (v / f = first draw with that vertex / pixel shader, p = with the pair, s = with the pair in that state) */
static int g_dc_on=-1;
typedef struct { u64 vs, fs; u32 st[12]; int frame; u8 fl; } DcTag;
static DcTag g_dc_t; static u64 g_dc_t0, g_dc_t1;   /* GL thread */
static void e_dc0(void* p){ (void)p; g_dc_t0=plat_ns(); }
static void e_dc1(void* p){ g_dc_t=*(DcTag*)p; g_dc_t1=plat_ns(); }
static void e_dc2(void* p){ (void)p; u64 t=plat_ns(); double b=(g_dc_t1-g_dc_t0)/1e6, d=(t-g_dc_t1)/1e6; DcTag* q=&g_dc_t; if(!q->fl && b<2 && d<2) return;
  LOG("drawcost: f%d bind %.2f draw %.2f ms new %s%s%s%s vs %016llx fs %016llx rt %x %x %x %x %x n%u z %x blend %x %x topo %x attr %08x tex %08x\n",q->frame,b,d,q->fl&1?"v":"-",q->fl&2?"f":"-",q->fl&4?"p":"-",q->fl&8?"s":"-",
    (unsigned long long)q->vs,(unsigned long long)q->fs,q->st[0],q->st[1],q->st[2],q->st[3],q->st[4],q->st[5],q->st[6],q->st[7],q->st[8],q->st[9],q->st[10],q->st[11]); }
static int dc_seen(u64 k){ static u64 t[1<<16]; k|=1; u32 i=(u32)(k^(k>>29))&0xFFFF; for(int n=0;n<65535 && t[i];n++){ if(t[i]==k) return 1; i=(i+1)&0xFFFF; } t[i]=k; return 0; }
static void dc_post(int w, const DcTag* t){ void (*e)(void*)= w==0? e_dc0 : w==1? e_dc1 : e_dc2; DcTag d; if(t) d=*t; else memset(&d,0,sizeof d);
  if(!glq_active()){ e(&d); return; } DcTag* q=(DcTag*)glq_alloc(sizeof(DcTag),0,e); *q=d; glq_commit(); }
static void dc_draw(u32* r, Sh* vs, Sh* fs, u32 topology){ extern int g_frames; DcTag t; memset(&t,0,sizeof t); t.vs=vs->hash; t.fs=fs->hash; t.frame=g_frames;
  for(int i=0;i<g_nrt && i<5;i++) t.st[i]= g_rt[i]? g_rt[i]->f.ifmt : 0; t.st[5]=(u32)g_nrt; t.st[6]= g_zt? g_zt->f.ifmt : 0;
  for(int i=0;i<8;i++) t.st[7]|=(r[0x4D8+i]&1)<<i; t.st[8]= t.st[7]? (u32)fast_hash((u8*)&r[r[0x4B9]? 0x780 : 0x4CF],32,0) : 0; t.st[9]=topology;
  { u32 a[17]; for(int i=0;i<16;i++) a[i]= vs->si.in_mask&(1u<<i)? r[0x458+i]&0xFFE00000u : 0; a[16]=0; t.st[10]=(u32)fast_hash((u8*)a,sizeof a,0); }
  t.st[11]=(r[0x4B3]&1)|(r[0x4BA]&1)<<1|(r[0x4E0]&1)<<2|(r[0x646]&1)<<3|(r[0x680]&0xFFFF)<<8;
  u64 pk=t.vs*0x9E3779B97F4A7C15ull^t.fs*3; if(!dc_seen(t.vs*5+1)) t.fl|=1; if(!dc_seen(t.fs*7+3)) t.fl|=2; if(!dc_seen(pk)) t.fl|=4; if(!dc_seen(pk^fast_hash((u8*)t.st,sizeof t.st,0)*11)) t.fl|=8;
  dc_post(1,&t); }
/* ---- GPU time per pass (test: SWR_GL_GPU_PROF=1). A GL timestamp at every render-target change and at our own passes,
   read back 3 frames later on the GL thread; the time between two stamps goes to the pass that started at the first.
   Every 300 frames: the passes that take the most GPU time per frame. Off: nothing is queued */
#define GP_Q 768
#define GP_LAB 256
typedef void (APIENTRY* PFN_GQ)(GLsizei, GLuint*); typedef void (APIENTRY* PFN_QC)(GLuint, GLenum);
typedef void (APIENTRY* PFN_QOU64)(GLuint, GLenum, unsigned long long*); typedef void (APIENTRY* PFN_QOI)(GLuint, GLenum, GLint*);
static struct { int on; char lab[GP_LAB][48]; int nlab; u32 slot, pos; } g_gp;          /* GPU-submit thread */
static struct { PFN_GQ gen; PFN_QC qc; PFN_QOU64 get; PFN_QOI geti; GLuint q[4][GP_Q]; u16 lab[4][GP_Q]; u32 n[4];
  double ns[GP_LAB]; double frame_ns; u32 frames, cnt[GP_LAB]; int ok; } g_gpg;                /* GL thread */
static int gp_on(void){ if(!g_gp.on){ const char* e=getenv("SWR_GL_GPU_PROF"); g_gp.on= e&&e[0]=='1'? 1 : -1; } return g_gp.on>0; }
typedef struct { u32 slot, pos, lab, end; } GpEntry;
static void e_gp(void* p){   /* GL thread: a stamp, or the end of a frame (read the frame 3 back) */
  GpEntry* e=(GpEntry*)p;
  if(!g_gpg.ok){ g_gpg.gen=(PFN_GQ)backend_gl_proc("glGenQueries"); g_gpg.qc=(PFN_QC)backend_gl_proc("glQueryCounter");
    g_gpg.get=(PFN_QOU64)backend_gl_proc("glGetQueryObjectui64v"); g_gpg.geti=(PFN_QOI)backend_gl_proc("glGetQueryObjectiv");
    if(!g_gpg.gen || !g_gpg.qc || !g_gpg.get || !g_gpg.geti){ g_gpg.ok=-1; LOG("gpu prof: no timer queries\n"); return; }
    for(int s=0;s<4;s++) g_gpg.gen(GP_Q,g_gpg.q[s]); g_gpg.ok=1; }
  if(g_gpg.ok<0) return;
  if(e->pos<GP_Q){ g_gpg.qc(g_gpg.q[e->slot][e->pos],0x8E28 /* GL_TIMESTAMP */); g_gpg.lab[e->slot][e->pos]=(u16)e->lab; g_gpg.n[e->slot]=e->pos+1; }
  if(!e->end) return;
  u32 rs=(e->slot+1)&3, n=g_gpg.n[rs]; if(n<2) return;   /* the oldest of the 4: 3 frames back */
  GLint av=0; g_gpg.geti(g_gpg.q[rs][n-1],0x8867 /* GL_QUERY_RESULT_AVAILABLE */,&av); if(!av) return;
  unsigned long long t0=0, a=0, b=0; g_gpg.get(g_gpg.q[rs][0],0x8866 /* GL_QUERY_RESULT */,&t0); a=t0;
  for(u32 i=1;i<n;i++){ g_gpg.get(g_gpg.q[rs][i],0x8866,&b); u16 l=g_gpg.lab[rs][i-1]; if(b>a){ g_gpg.ns[l]+=(double)(b-a); g_gpg.cnt[l]++; } a=b; }
  g_gpg.frame_ns+=(double)(a-t0); g_gpg.n[rs]=0;
  if(++g_gpg.frames>=300){ int idx[GP_LAB]; int nl=g_gp.nlab; for(int i=0;i<nl;i++) idx[i]=i;
    for(int i=0;i<nl;i++) for(int j=i+1;j<nl;j++) if(g_gpg.ns[idx[j]]>g_gpg.ns[idx[i]]){ int t=idx[i]; idx[i]=idx[j]; idx[j]=t; }
    LOG("gpu prof: %.2f ms GPU per frame (stamped span), top passes per frame:\n",g_gpg.frame_ns/1e6/g_gpg.frames);
    for(int i=0;i<nl && i<18;i++){ int l=idx[i]; if(g_gpg.ns[l]<=0) break;
      LOG("   %6.3f ms  %5.1f%%  x%-4.1f  %s\n",g_gpg.ns[l]/1e6/g_gpg.frames,100.0*g_gpg.ns[l]/(g_gpg.frame_ns>0? g_gpg.frame_ns : 1),(double)g_gpg.cnt[l]/g_gpg.frames,g_gp.lab[l]); }
    memset(g_gpg.ns,0,sizeof g_gpg.ns); memset(g_gpg.cnt,0,sizeof g_gpg.cnt); g_gpg.frame_ns=0; g_gpg.frames=0; } }
static int gp_label(const char* s){ for(int i=0;i<g_gp.nlab;i++) if(!strcmp(g_gp.lab[i],s)) return i;
  if(g_gp.nlab>=GP_LAB-1){ if(!g_gp.lab[GP_LAB-1][0]) snprintf(g_gp.lab[GP_LAB-1],48,"(other)"); return GP_LAB-1; }
  snprintf(g_gp.lab[g_gp.nlab],48,"%s",s); return g_gp.nlab++; }
static void gp_push(int lab, int end){
  if(!glq_active()) return;
  GpEntry* q=(GpEntry*)glq_alloc(sizeof(GpEntry),0,e_gp); q->slot=g_gp.slot; q->pos=g_gp.pos++; q->lab=(u32)lab; q->end=end; glq_commit();
  if(end){ g_gp.slot=(g_gp.slot+1)&3; g_gp.pos=0; } }
/* ---- one pass at a time (AMD test build: SWR_GL_PASS_SYNC=1). AMD's driver works through our calls on threads of its own, so
   a crash there shows up while we are somewhere later, usually in the present. glFinish after every pass makes the driver
   catch up first: the crash log then names the pass whose work it was doing (gl_pass_crash_note). Slow; off: nothing is queued */
static struct { int on; u32 draws; u64 vs, fs; char cur[48]; } g_ps;   /* GPU-submit thread */
static char g_ps_log[4][160]; static volatile u32 g_ps_n; static volatile int g_ps_busy;   /* GL thread */
static int ps_on(void){ if(!g_ps.on){ const char* e=getenv("SWR_GL_PASS_SYNC"); g_ps.on= e&&e[0]=='1'? 1 : -1; if(g_ps.on>0) LOG("gpu: every render pass is finished before the next one (SWR_GL_PASS_SYNC, slow)\n"); } return g_ps.on>0; }
extern volatile u64 g_crash_ns;   /* glq.c: set when a crash began; these notes stay as they were then */
static void e_ps_pass(void* p){ if(g_crash_ns) return; snprintf(g_ps_log[g_ps_n&3],sizeof g_ps_log[0],"%s",(char*)p); g_ps_busy=1; glFinish(); if(!g_crash_ns){ g_ps_busy=0; g_ps_n++; } }
static void ps_pass(const char* next){
  if(g_ps.cur[0]){ char s[160]; snprintf(s,sizeof s,"%s, %u draws, last programs vs %016llx fs %016llx",g_ps.cur,g_ps.draws,(unsigned long long)g_ps.vs,(unsigned long long)g_ps.fs);
    if(glq_active()){ char* q=(char*)glq_alloc(sizeof s,0,e_ps_pass); memcpy(q,s,sizeof s); glq_commit(); } else e_ps_pass(s); }
  snprintf(g_ps.cur,sizeof g_ps.cur,"%s",next); g_ps.draws=0; g_ps.vs=g_ps.fs=0; }
/* ---- first uses: a pair of shaders with a set of target formats, blending and primitive that was never drawn before is where
   a driver finishes compiling, on a thread of its own (#12: AMD's OpenGL driver crashes on one, in the first gameplay
   frames). With AMD's Windows driver the last 48 of them go into the crash log, newest first. SWR_GL_FIRST_SYNC=1 (AMD test)
   also finishes each before going on: then the first line names the one the driver was working on. 2 = waits with a fence
   instead of glFinish */
typedef struct { u64 vs, fs; u32 vk, fk, mode, nrt, rt[8], z, blend, eq[4]; } FirstUse;
static char g_fu_log[48][200]; static u64 g_fu_ns[48]; static volatile u32 g_fu_n; static volatile int g_fu_busy;   /* GL thread */
static int g_fu_on, g_fu_sync;   /* GPU-submit thread */
static void e_fu(void* p){ if(g_crash_ns) return; u32 i=g_fu_n%48; snprintf(g_fu_log[i],sizeof g_fu_log[0],"%s",(char*)p); g_fu_ns[i]=plat_ns(); g_fu_n++; }
static void e_fu_sync(void* p){ (void)p; if(g_crash_ns) return; g_fu_busy=1;
  static PFNGLFENCESYNCPROC fs; static PFNGLCLIENTWAITSYNCPROC cws; static PFNGLDELETESYNCPROC ds;
  if(g_fu_sync==2 && !fs){ cws=(PFNGLCLIENTWAITSYNCPROC)backend_gl_proc("glClientWaitSync"); ds=(PFNGLDELETESYNCPROC)backend_gl_proc("glDeleteSync"); fs=(PFNGLFENCESYNCPROC)backend_gl_proc("glFenceSync"); }
  if(g_fu_sync==2 && fs && cws && ds){ GLsync f=fs(GL_SYNC_GPU_COMMANDS_COMPLETE,0); GLenum r=GL_TIMEOUT_EXPIRED;
    for(int i=0;f && i<100 && r==GL_TIMEOUT_EXPIRED;i++) r=cws(f,GL_SYNC_FLUSH_COMMANDS_BIT,100000000); if(f) ds(f); }   /* 10 s at most */
  else glFinish();
  if(!g_crash_ns) g_fu_busy=0; }
static int fu_before(u32* r, Sh* vs, Sh* fs, GLenum mode){   /* 1 = new and to be finished after the draw */
  if(!g_fu_on){ const char* e=getenv("SWR_GL_FIRST_SYNC"); g_fu_sync= e && (e[0]=='1' || e[0]=='2')? e[0]-'0' : 0; g_fu_on= g_fu_sync || (!g_gles && gl_vendor_ati())? 1 : -1;
    if(g_fu_sync) LOG("gpu: the first draw with each new pair of shaders and target formats is finished before going on%s (SWR_GL_FIRST_SYNC)\n",g_fu_sync==2? ", waiting with a fence" : ""); }
  if(g_fu_on<0) return 0;
  FirstUse k; memset(&k,0,sizeof k); k.vs=vs->hash; k.fs=fs->hash; k.vk=vs->key2; k.fk=fs->key2; k.mode=mode; k.nrt=(u32)g_nrt;
  for(int i=0;i<g_nrt && i<8;i++) if(g_rt[i]) k.rt[i]=g_rt[i]->fkey&0xFFFF;
  if(g_zt) k.z=g_zt->fkey&0xFFFF;
  for(int i=0;i<8;i++) k.blend|=(r[0x4D8+i]&1)<<i;
  if(k.blend&1){ u32* b= r[0x4B9]? &r[0x781] : &r[0x4D0]; for(int i=0;i<3;i++) k.eq[i]=b[i]; }
  u64 h=fast_hash((const u8*)&k,sizeof k,0)|1; static u64 set[8192]; static u32 used;
  u32 at=(u32)(h>>20)&8191; while(set[at]){ if(set[at]==h) return 0; at=(at+1)&8191; }
  if(used>=6000) return 0;
  set[at]=h; used++;
  char s[200]; int n=snprintf(s,sizeof s,"vs %016llx fs %016llx, primitive %x, blending %02x, depth %x, targets",(unsigned long long)k.vs,(unsigned long long)k.fs,k.mode,k.blend,k.z);
  for(int i=0;i<g_nrt && i<8 && n<(int)sizeof s-10;i++) n+=snprintf(s+n,sizeof s-(size_t)n," %x",k.rt[i]);
  if(glq_active()){ char* q=(char*)glq_alloc(sizeof s,0,e_fu); memcpy(q,s,sizeof s); glq_commit(); } else e_fu(s);
  return g_fu_sync!=0; }
/* SWR_GL_STEP_SYNC=ms (AMD test, with SWR_NO_GLQ=1): the first draw of each new pair of shaders one step at a time, each finished
   before the next, then that many ms with nothing else sent: the crash log names the step the driver was at (g_gl_doing) */
static char g_gl_doing[200];
static int g_st_ms=-1; static const char* const ST_STEP[]={"what came before the draw","its framebuffer","its programs and state","its constants and textures","its vertices and indices","the draw","nothing new, the wait after the draw"};
static void st_step(int k, const Sh* vs, const Sh* fs){ if(g_crash_ns) return;
  snprintf(g_gl_doing,sizeof g_gl_doing,"step %d of 7, %s: vs %016llx fs %016llx",k+1,ST_STEP[k],(unsigned long long)vs->hash,(unsigned long long)fs->hash);
  glFinish(); if(k==6){ plat_sleep_ns((i64)g_st_ms*1000000); glFinish(); if(!g_crash_ns) g_gl_doing[0]=0; } }
static int st_new(const Sh* vs, const Sh* fs){   /* 1 = this pair's first draw */
  if(g_st_ms<0){ const char* e=getenv("SWR_GL_STEP_SYNC"); g_st_ms= e? atoi(e) : 0; if(g_st_ms>0) LOG("gpu: the first draw of each new pair of shaders is finished step by step, then %d ms of nothing (SWR_GL_STEP_SYNC)\n",g_st_ms); }
  if(g_st_ms<=0) return 0;
  static u64 set[4096]; static u32 used; u64 h=(vs->hash^(fs->hash*0x9E3779B97F4A7C15ull))|1; u32 at=(u32)(h>>20)&4095;
  while(set[at]){ if(set[at]==h) return 0; at=(at+1)&4095; } if(used>=3000) return 0; set[at]=h; used++; return 1; }
static void fu_after(void){ if(glq_active()){ glq_alloc(16,0,e_fu_sync); glq_commit(); } else e_fu_sync(NULL); }
static void fu_crash_note(void){ if(g_gl_doing[0]) logf_(0,"  OpenGL was doing: %s\n",g_gl_doing); u32 n=g_fu_n; if(!n) return; u64 now= g_crash_ns? g_crash_ns : plat_ns();
  logf_(0,"  OpenGL shaders first drawn lately, newest first (%u so far)%s:\n",n,
    g_fu_sync? g_fu_busy? ", the driver was still working on the newest" : ", all finished" : "");
  for(u32 i=1;i<=48 && i<=n;i++) logf_(0,"    %.0f ms before: %s\n",(double)(i64)(now-g_fu_ns[(n-i)%48])/1e6,g_fu_log[(n-i)%48]); }
void gl_pass_crash_note(void){ fu_crash_note(); u32 n=g_ps_n; if(!n && !g_ps_busy) return;
  if(g_ps_busy) logf_(0,"  OpenGL pass being finished: %s\n",g_ps_log[n&3]); else logf_(0,"  OpenGL passes: all finished so far\n");
  for(u32 i=1;i<4 && i<=n;i++) logf_(0,"  OpenGL pass %u before: %s\n",i,g_ps_log[(n-i)&3]); }
static void gp_mark(const char* what){ if(ps_on()) ps_pass(what); if(gp_on()) gp_push(gp_label(what),0); }
static void gp_mark_rt(void){   /* a new render target: label by its size, format and address */
  if(!gp_on() && !ps_on()) return;
  char s[48]; Tex* t= g_nrt? g_rt[0] : NULL;
  if(t) snprintf(s,sizeof s,"rt %ux%u f%x %s @%05llx",RW(t),RH(t),t->fkey&0xFFFF,g_zt? "+z" : "",(unsigned long long)(t->gva>>12)&0xFFFFF);
  else if(g_zt) snprintf(s,sizeof s,"depth only %ux%u @%05llx",RW(g_zt),RH(g_zt),(unsigned long long)(g_zt->gva>>12)&0xFFFFF);
  else snprintf(s,sizeof s,"no target");
  if(ps_on()) ps_pass(s);
  if(gp_on()) gp_push(gp_label(s),0); }
static void gp_frame(void){ if(gp_on()) gp_push(gp_label("present / between frames"),1); }
static float halton(u32 i, u32 b){ float f=1, r=0; for(;i;i/=b){ f/=(float)b; r+=f*(float)(i%b); } return r; }
static int dlg_scene_draw(void){ return dlg_aa() &&!g_dmv.failed && g_dlg.chosen && !g_dlg.done && g_zt && g_zt->gva==g_dlg.chosen_z; }
/* r3d_draw_gl, before apply_state: this draw's jitter */
static void dlg_jitter(u32* r){
  g_dl_jx=g_dl_jy=0;
  { static int nj=-1; if(nj<0) nj=getenv("SWR_DLSS_NO_JITTER")!=NULL; if(nj) return; }
  if(!g_dmv.jit_ok || !dlg_scene_draw()) return;
  /* the draws that write depth or test it EQUAL (prepass, G-buffer). SWR_TAA_JIT_ALL=1 (tests): every depth-tested
     draw; measured no difference in still-scene shimmer */
  { static int old=-1; if(old<0) old=getenv("SWR_TAA_JIT_ALL")==NULL;
    int zw= r[0x4BA] && r[0x4B3], zeq= r[0x4B3] && cmp_func(r[0x4C3])==GL_EQUAL;
    if(old? (!zw && !zeq) : !r[0x4B3]) return; }
  g_dl_jx=g_dmv.jx; g_dl_jy=g_dmv.jy; g_dmv.jit_used=1; }
/* r3d_draw_gl, around the draw call: capture a prepass draw's positions. 1 = capturing (end it after the draw) */
/* Depth bounds test (registers 0x66F on, 0x3E7 near, 0x3E8 far; GL_EXT_depth_bounds_test): a fragment is drawn only where the
   depth stored there is within the bounds. Dread's lights set theirs (F_81DA4E0), so a light shades nothing in front of or behind
   its reach. On around the one draw, so none of new here passes ever run with it. SWR_NO_DEPTH_BOUNDS=1 = as before (tests) */
typedef struct { int on; float lo, hi; } DbEnt;
typedef void (APIENTRY *DBND)(GLclampd,GLclampd); static DBND r_dbnd; static int g_dbnd=-1; static void (APIENTRY*r_dben)(GLenum); static void (APIENTRY*r_dbdis)(GLenum);
static void e_db(void* p){ DbEnt* q=(DbEnt*)p; static int got; if(!got){ got=1;   /* looked up here: only this thread has the GL context, WGL finds no extension without one */
    r_dbnd=(DBND)backend_gl_proc("glDepthBoundsEXT"); r_dben=(void (APIENTRY*)(GLenum))backend_gl_proc("glEnable"); r_dbdis=(void (APIENTRY*)(GLenum))backend_gl_proc("glDisable");
    if(!r_dbnd || !r_dben || !r_dbdis){ r_dbnd=NULL; LOG("OpenGL: no depth bounds functions: the test stays off\n"); } }
  if(!r_dbnd) return;
  if(q->on){ r_dbnd(q->lo,q->hi); r_dben(0x8890); } else r_dbdis(0x8890); }
static void db_put(int on, float lo, float hi){ DbEnt d={on,lo,hi}; if(!glq_active()){ e_db(&d); return; } DbEnt* q=(DbEnt*)glq_alloc(sizeof(DbEnt),0,e_db); *q=d; glq_commit(); }
static int db_begin(const u32* r){
  if(!(r[0x66F]&1) || !g_zt) return 0;
  if(g_dbnd<0){ g_dbnd=0; int ext=0; GLint n=0; glGetIntegerv(GL_NUM_EXTENSIONS,&n); typedef const GLubyte* (APIENTRY*GSI)(GLenum,GLuint); GSI gsi=(GSI)backend_gl_proc("glGetStringi");
    for(GLint k=0;k<n && gsi && !g_gles;k++){ const char* e=(const char*)gsi(GL_EXTENSIONS,(GLuint)k); if(e && !strcmp(e,"GL_EXT_depth_bounds_test")) ext=1; }
    g_dbnd= ext && !getenv("SWR_NO_DEPTH_BOUNDS");
    LOG("OpenGL: depth bounds test %s\n",g_dbnd? "in use" : ext? "off" : "not offered by this driver"); }
  if(!g_dbnd) return 0;
  float b[2]; memcpy(b,&r[0x3E7],8); for(int i=0;i<2;i++) b[i]= b[i]>0.0f? b[i]<1.0f? b[i] : 1.0f : 0.0f;   /* a NaN too */
  if(b[0]>b[1]) return 0;   /* an error in OpenGL */
  db_put(1,b[0],b[1]); return 1; }
static int dlg_capture_begin(u32* r, Sh* vs, GLenum mode, int topology, int indexed, u32 first, u32 count, u32 base_vertex, u32 base_instance, u32 instances){
  if(g_tf_missing && !g_dmv.failed){ g_dmv.failed=1; LOG("dlaa (OpenGL): no transform feedback: no motion vectors\n"); }
  dlg_cam_note(r);
  { static int nx=-1; if(nx<0) nx=getenv("SWR_TEST_NO_XFB")!=NULL; if(nx) return 0; }   /* test: no capture */
  if(!vs->xfb || mode!=GL_TRIANGLES || topology!=4 || !dlg_scene_draw() || !(r[0x4BA] && r[0x4B3]) || ((r[0x820]|r[0x830]|r[0x840])&1)) return 0;
  u64 verts=(u64)count/3*3*instances; if(verts<3 || count%3) return 0;
  u32 c=g_dmv.cur; u64 bytes=verts*DMV_STRIDE;
  if(g_dmv.nrec[c]>=DMV_MAX || g_dmv.used[c]+bytes>DMV_BYTES) return 0;
  if(!g_dmv.buf[0]){
    glGenBuffers(2,g_dmv.buf);
    for(int i=0;i<2;i++){ glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER,g_dmv.buf[i]); glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER,DMV_BYTES,NULL,GL_DYNAMIC_COPY); }
    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER,0); }
  DmvRec* d=&g_dmv.rec[c][g_dmv.nrec[c]];
  u64 vb=((u64)r[0x701]<<32)|r[0x702], ib= indexed? (((u64)r[0x5F2]<<32)|r[0x5F3]) : 0;
  u64 mesh=vs->hash ^ vb*0x9E3779B97F4A7C15ull ^ ib*0xC2B2AE3D27D4EB4Full ^ ((u64)first<<32 ^ count) ^ ((u64)base_vertex<<20) ^ (u64)indexed;
  d->key=mesh ^ ((u64)instances<<48);
  d->occ=0; for(u32 i=0;i<g_dmv.nrec[c];i++) if(g_dmv.rec[c][i].key==d->key) d->occ++;
  d->off=g_dmv.used[c]; d->verts=(u32)verts; d->inst=instances;
  d->group= dc_note(&g_copies,c,r,vs->si.in_mask,mesh,g_dmv.nrec[c],base_instance,instances)? (int)g_copies.ngroup[c]-1 : -1;
  memcpy(d->vp,g_dl_vp,16); d->vpj[0]=g_dl_vp[0]+g_dl_jx; d->vpj[1]=g_dl_vp[1]+g_dl_jy; d->vpj[2]=g_dl_vp[2]; d->vpj[3]=g_dl_vp[3];
  memcpy(d->dr,g_dl_dr,8); memcpy(d->po,g_dl_po,12); d->clip=r[0x35F]&1;
  glBindBufferRange(GL_TRANSFORM_FEEDBACK_BUFFER,0,g_dmv.buf[c],(GLintptr)d->off,(GLsizeiptr)bytes);
  dmv_tf(1);
  g_dmv.nrec[c]++; g_dmv.used[c]+=(u32)bytes;
  return 1; }
static void dlg_capture_end(void){ dmv_tf(0); }
static int inv4(const float* a, float* o){   /* 4x4 inverse, row-major */
  float t[16];
  t[0]=a[5]*a[10]*a[15]-a[5]*a[11]*a[14]-a[9]*a[6]*a[15]+a[9]*a[7]*a[14]+a[13]*a[6]*a[11]-a[13]*a[7]*a[10];
  t[4]=-a[4]*a[10]*a[15]+a[4]*a[11]*a[14]+a[8]*a[6]*a[15]-a[8]*a[7]*a[14]-a[12]*a[6]*a[11]+a[12]*a[7]*a[10];
  t[8]=a[4]*a[9]*a[15]-a[4]*a[11]*a[13]-a[8]*a[5]*a[15]+a[8]*a[7]*a[13]+a[12]*a[5]*a[11]-a[12]*a[7]*a[9];
  t[12]=-a[4]*a[9]*a[14]+a[4]*a[10]*a[13]+a[8]*a[5]*a[14]-a[8]*a[6]*a[13]-a[12]*a[5]*a[10]+a[12]*a[6]*a[9];
  t[1]=-a[1]*a[10]*a[15]+a[1]*a[11]*a[14]+a[9]*a[2]*a[15]-a[9]*a[3]*a[14]-a[13]*a[2]*a[11]+a[13]*a[3]*a[10];
  t[5]=a[0]*a[10]*a[15]-a[0]*a[11]*a[14]-a[8]*a[2]*a[15]+a[8]*a[3]*a[14]+a[12]*a[2]*a[11]-a[12]*a[3]*a[10];
  t[9]=-a[0]*a[9]*a[15]+a[0]*a[11]*a[13]+a[8]*a[1]*a[15]-a[8]*a[3]*a[13]-a[12]*a[1]*a[11]+a[12]*a[3]*a[9];
  t[13]=a[0]*a[9]*a[14]-a[0]*a[10]*a[13]-a[8]*a[1]*a[14]+a[8]*a[2]*a[13]+a[12]*a[1]*a[10]-a[12]*a[2]*a[9];
  t[2]=a[1]*a[6]*a[15]-a[1]*a[7]*a[14]-a[5]*a[2]*a[15]+a[5]*a[3]*a[14]+a[13]*a[2]*a[7]-a[13]*a[3]*a[6];
  t[6]=-a[0]*a[6]*a[15]+a[0]*a[7]*a[14]+a[4]*a[2]*a[15]-a[4]*a[3]*a[14]-a[12]*a[2]*a[7]+a[12]*a[3]*a[6];
  t[10]=a[0]*a[5]*a[15]-a[0]*a[7]*a[13]-a[4]*a[1]*a[15]+a[4]*a[3]*a[13]+a[12]*a[1]*a[7]-a[12]*a[3]*a[5];
  t[14]=-a[0]*a[5]*a[14]+a[0]*a[6]*a[13]+a[4]*a[1]*a[14]-a[4]*a[2]*a[13]-a[12]*a[1]*a[6]+a[12]*a[2]*a[5];
  t[3]=-a[1]*a[6]*a[11]+a[1]*a[7]*a[10]+a[5]*a[2]*a[11]-a[5]*a[3]*a[10]-a[9]*a[2]*a[7]+a[9]*a[3]*a[6];
  t[7]=a[0]*a[6]*a[11]-a[0]*a[7]*a[10]-a[4]*a[2]*a[11]+a[4]*a[3]*a[10]+a[8]*a[2]*a[7]-a[8]*a[3]*a[6];
  t[11]=-a[0]*a[5]*a[11]+a[0]*a[7]*a[9]+a[4]*a[1]*a[11]-a[4]*a[3]*a[9]-a[8]*a[1]*a[7]+a[8]*a[3]*a[5];
  t[15]=a[0]*a[5]*a[10]-a[0]*a[6]*a[9]-a[4]*a[1]*a[10]+a[4]*a[2]*a[9]+a[8]*a[1]*a[6]-a[8]*a[2]*a[5];
  float det=a[0]*t[0]+a[1]*t[4]+a[2]*t[8]+a[3]*t[12]; if(!(fabsf(det)>1e-12f)) return 0;
  for(int i=0;i<16;i++) o[i]=t[i]/det; return 1; }
/* the camera's motion for every pixel: view position from the scene depth (as AO: x,y from the projection's scale, row 0
   = the top of the picture), moved by last frame's view times this frame's inverse view, projected with last frame's
   projection. Static scenery gets its true motion even where no captured draw covers it */
static const char* TAA_VS;   /* below (TAA) */
static const char* CAMMV_FS="#version 430 core\nlayout(binding=0) uniform sampler2D zt;\n"
  "uniform vec4 T[4]; uniform vec4 pc; uniform vec4 lz; uniform vec4 sz; out vec2 mv;\n"   /* T rows; pc: P00 P11 now, P00 P11 last frame; lz: view distance = x/(y-depth), zw jitter */
  "void main(){ float d=texelFetch(zt,ivec2(gl_FragCoord.xy),0).r; float dd=lz.x/(lz.y-d);\n"
  "  if(!(dd>0.0 && dd<1.0e7)){ mv=vec2(0.0); return; }\n"
  "  vec2 w=gl_FragCoord.xy-lz.zw, s=w/sz.xy; vec4 v=vec4((2.0*s.x-1.0)*dd/pc.x,(1.0-2.0*s.y)*dd/pc.y,-dd,1.0);\n"
  "  vec4 q=vec4(dot(T[0],v),dot(T[1],v),dot(T[2],v),dot(T[3],v)); float qd=max(-q.z,1e-3); vec2 s2=vec2(pc.z*q.x/qd*0.5+0.5,0.5-pc.w*q.y/qd*0.5);\n"
  "  mv=s2*sz.xy-w; }\n";
/* the motion-vector image for this frame (render size); 0 when there is nothing to draw */
static GLuint dlg_mv_pass(Tex* z, u32 w, u32 h){ gp_mark("ours: motion vectors");
  u32 c=g_dmv.cur, pv=c^1;
  int per_draw= dlg_dlss() || taa_draw_mv();   /* TAA: the camera's motion only (MEASURED 2026-11-19: the per-draw replay
     paired some draws with another object's last position on shot frames: every shot made the textures jump) */
  if(g_dmv.failed || (per_draw? !g_dmv.nrec[c] : !g_dmv.camok[c]) || getenv("SWR_DLSS_NO_MV")) return 0;
  if(!g_dmv.prog){
    static const char* vs="#version 430 core\nlayout(location=0) in vec4 cur; layout(location=1) in vec4 prev; out vec4 vc; out vec4 vp;\n"
      "invariant gl_Position;\nvoid main(){ vc=cur; vp=prev; gl_Position=cur; }";
    static const char* fs="#version 430 core\nin vec4 vc; in vec4 vp; uniform vec4 vcur; uniform vec4 vprev; out vec2 mv;\n"
      "void main(){ vec2 nc=vc.xy/vc.w, np=vp.xy/vp.w; vec2 sc=vcur.xy+(nc*0.5+0.5)*vcur.zw; vec2 sp=vprev.xy+(np*0.5+0.5)*vprev.zw; mv=sp-sc; }";
    char err[512]; GLuint a=compile(GL_VERTEX_SHADER,vs,err,sizeof err), b=compile(GL_FRAGMENT_SHADER,fs,err,sizeof err);
    g_dmv.prog= a&&b? link2(a,b,0) : 0;
    if(!g_dmv.prog){ g_dmv.failed=1; LOG("dlaa (OpenGL): motion-vector program failed: no motion vectors\n"); return 0; }
    g_dmv.loc_c=glGetUniformLocation(g_dmv.prog,"vcur"); g_dmv.loc_p=glGetUniformLocation(g_dmv.prog,"vprev");
    glGenVertexArrays(1,&g_dmv.vao); glGenFramebuffers(1,&g_dmv.fbo); }
  if(g_dmv.mvw!=w || g_dmv.mvh!=h){
    if(g_dmv.mv) glDeleteTextures(1,&g_dmv.mv);
    glGenTextures(1,&g_dmv.mv); glBindTexture(GL_TEXTURE_2D,g_dmv.mv); glTexStorage2D(GL_TEXTURE_2D,1,GL_RG16F,(GLsizei)w,(GLsizei)h);
    g_dmv.mvw=w; g_dmv.mvh=h; mb_reset(); }
  glBindFramebuffer(GL_FRAMEBUFFER,g_dmv.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_dmv.mv,0);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,0,0);
  { GLenum b0=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b0); }
  glDisable(GL_SCISSOR_TEST); glDisablei(GL_BLEND,0); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_FRAMEBUFFER_SRGB);
  glColorMaski(0,1,1,1,1); glViewportIndexedf(0,0,0,(float)w,(float)h);
  { float zero[4]={0,0,0,0}; glClearBufferfv(GL_COLOR,0,zero); }
  { static int nc=-1; if(nc<0) nc=getenv("SWR_TAA_NO_CAMMV")!=NULL;
    const DmvRec* d0=&g_dmv.camd[c]; float iv[16];
    if(!nc && g_dmv.camok[c] && g_dmv.camok[pv] && z->target==GL_TEXTURE_2D && inv4(g_dmv.cam[c]+16,iv)){
      if(!g_dmv.cprog){ char err[512]; GLuint a=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err), b= a? compile(GL_FRAGMENT_SHADER,CAMMV_FS,err,sizeof err) : 0;
        g_dmv.cprog= a&&b? link2(a,b,0) : 0; if(!g_dmv.cprog){ LOG("taa (OpenGL): camera motion program failed: %s\n",err); nc=1; }
        else { g_dmv.cl_t=glGetUniformLocation(g_dmv.cprog,"T"); g_dmv.cl_p=glGetUniformLocation(g_dmv.cprog,"pc"); g_dmv.cl_z=glGetUniformLocation(g_dmv.cprog,"lz");
          g_dmv.cl_s=glGetUniformLocation(g_dmv.cprog,"sz"); glGenVertexArrays(1,&g_dmv.cvao); LOG("taa (OpenGL): camera motion for the whole picture\n"); } }
      if(g_dmv.cprog){
        const float* vq=g_dmv.cam[pv]+16; float T[16];
        for(int i=0;i<4;i++) for(int j=0;j<4;j++){ float s=0; for(int k=0;k<4;k++) s+=vq[i*4+k]*iv[k*4+j]; T[i*4+j]=s; }
        /* view distance from the stored depth, as AO (ao_pass): NDC depth = -P22 + P23/d, through the viewport's depth range */
        float n=d0->dr[0], f=d0->dr[1]; if(!(fabsf(f-n)>1e-6f)){ n=0.f; f=1.f; }
        float A=g_dmv.cam[c][10], B=g_dmv.cam[c][11], s= d0->clip? 1.f/(f-n) : 2.f/(f-n), o= d0->clip? -n/(f-n) : -2.f*n/(f-n)-1.f;
        float pcv[4]={g_dmv.cam[c][0],g_dmv.cam[c][5],g_dmv.cam[pv][0],g_dmv.cam[pv][5]}, lz[4]={-B/s,-(o+A)/s,d0->vpj[0]-d0->vp[0],d0->vpj[1]-d0->vp[1]};
        glDisable(GL_DEPTH_TEST); glUseProgram(g_dmv.cprog); glUniform4fv(g_dmv.cl_t,4,T); glUniform4fv(g_dmv.cl_p,1,pcv); glUniform4fv(g_dmv.cl_z,1,lz);
        { float szv[4]={(float)w,(float)h,0,0}; glUniform4fv(g_dmv.cl_s,1,szv); }
        glBindSampler(0,0); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,z->id); glBindVertexArray(g_dmv.cvao); glDrawArrays(GL_TRIANGLES,0,3); } } }
  glFramebufferTexture2D(GL_FRAMEBUFFER,z->f.fmt==GL_DEPTH_STENCIL? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,z->id,0);
  glColorMaski(0,1,1,0,0); glEnable(GL_DEPTH_TEST); glDepthFunc(GL_EQUAL); glDepthMask(GL_FALSE);
  glUseProgram(g_dmv.prog); glBindVertexArray(g_dmv.vao); glEnableVertexAttribArray(0); glEnableVertexAttribArray(1);
  u32 drawn=0; int clip=-1, po=-1;
  static int oldpair=-1; if(oldpair<0) oldpair=getenv("SWR_TAA_OLD_PAIRING")!=NULL;
  int dmode= !per_draw? 0 : !dlg_dlss() && taa_draw_mv()==2? 2 : 1;   /* tests: SWR_TAA_DRAWMV=1 all, 2 not instanced */
  if(dmode && !oldpair) dc_pair(&g_copies,c);
  for(u32 i=0;i<g_dmv.nrec[c] && dmode;i++){ const DmvRec* d=&g_dmv.rec[c][i]; const DmvRec* q=NULL;
    if(dmode==2 && d->inst>1) continue;
    /* each copy with its own position a frame ago, wherever it stood in the draw then (drawcopies.h) */
    const DcGroup* g= !oldpair && d->group>=0? &g_copies.group[c][d->group] : NULL; u32 per= g? d->verts/g->n : 0;
    if(!g && !oldpair && d->inst>1) continue;   /* which copy is which isn't known: the camera's motion */
    /* only a draw whose key is drawn once in both frames: copies of one mesh (wall pieces, props) share every key part and
       differ only in constants rewritten in place, so the n-th copy got last frame's n-th, another copy's place when the
       draw order changed (walls moved by metres in the motion vectors; Vulkan, MEASURED 2026-11-15). They keep the
       camera's motion from the pass above */
    if(!oldpair && !g){ u32 nc=0, np=0;
      for(u32 k=0;k<g_dmv.nrec[c] && nc<2;k++) nc+=g_dmv.rec[c][k].key==d->key;
      for(u32 k=0;k<g_dmv.nrec[pv] && np<2;k++) np+=g_dmv.rec[pv][k].key==d->key;
      if(nc!=1 || np!=1) continue; }
    for(u32 k=0;k<g_dmv.nrec[pv] && !q && !g;k++){ const DmvRec* e=&g_dmv.rec[pv][k]; if(e->key==d->key && e->occ==d->occ && e->verts==d->verts) q=e; }
    if(!q && !g) continue;   /* new this frame: no previous position, zero motion */
    glViewportIndexedf(0,d->vpj[0],d->vpj[1],d->vpj[2],d->vpj[3]); glDepthRangeIndexed(0,d->dr[0],d->dr[1]);
    if(p_clip && d->clip!=clip){ clip=d->clip; p_clip(0x8CA1,clip? 0x935F : 0x935E); }
    if((int)d->po[0]!=po || po){ po=(int)d->po[0]; if(po){ glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(d->po[1],d->po[2]); } else glDisable(GL_POLYGON_OFFSET_FILL); }
    for(u32 k= g? g->first : 0, e= g? g->first+g->n : 1, n; k<e; k+=n){ u32 a=d->off, b, nv=d->verts; n=1;
      if(g){ if(g_copies.match[k]<0) continue;   /* new this frame: the camera's motion */
        n=dc_run(&g_copies,k,e); const DcGroup* h=&g_copies.group[pv][g_copies.from[k]]; q=&g_dmv.rec[pv][h->rec]; if(q->verts/h->n!=per) continue;
        a+=(k-g->first)*per*DMV_STRIDE; b=q->off+((u32)g_copies.match[k]-h->first)*per*DMV_STRIDE; nv=n*per; }
      else b=q->off;
      glBindBuffer(GL_ARRAY_BUFFER,g_dmv.buf[c]); glVertexAttribPointer(0,4,GL_FLOAT,GL_FALSE,DMV_STRIDE,(void*)(size_t)a);
      glBindBuffer(GL_ARRAY_BUFFER,g_dmv.buf[pv]); glVertexAttribPointer(1,4,GL_FLOAT,GL_FALSE,DMV_STRIDE,(void*)(size_t)b);
      glUniform4fv(g_dmv.loc_c,1,d->vp); glUniform4fv(g_dmv.loc_p,1,q->vp);
      glDrawArrays(GL_TRIANGLES,0,(GLsizei)nv); }
    drawn++; }
  glDepthMask(GL_TRUE);
  /* the renderer's cached GL state is stale now: everything is set again by the next draw */
  state_dirty(); g_fb_sig_ok=0; g_clip_mode=-1; g_pipe_on=0;
  { static int said; if(said<2){ said++; LOG("dlaa (OpenGL): motion vectors from %u of %u captured draws\n",drawn,g_dmv.nrec[c]); } }
  if(sp_trace()){ extern int g_frames; u32 ni=0; for(u32 i=0;i<g_dmv.nrec[c];i++) ni+=g_dmv.rec[c][i].inst>1;
    LOG("mv: frame %d: %u of %u captured draws drawn, %u captured instanced\n",g_frames,drawn,g_dmv.nrec[c],ni); }
  return g_dmv.mv; }
/* r3d_draw_gl, after the draw's textures are bound: DLSS on the scene target this draw is about to read. The draw's own
   framebuffer, program and state are set again afterwards */
/* ReShade: a copy of the finished scene depth, bound to ReShade's DEPTH effect textures (reshade_gl.c) */
static struct { GLuint tex; u32 w, h; GLenum fmt; } g_rsd;
static void rs_depth_copy(Tex* z, u32 w, u32 h){
  if(!g_rsd.tex || g_rsd.w!=w || g_rsd.h!=h || g_rsd.fmt!=z->f.ifmt){
    if(g_rsd.tex){ reshade_gl_set_depth(0); glDeleteTextures(1,&g_rsd.tex); }
    glGenTextures(1,&g_rsd.tex); glBindTexture(GL_TEXTURE_2D,g_rsd.tex); glTexStorage2D(GL_TEXTURE_2D,1,z->f.ifmt,(GLsizei)w,(GLsizei)h);
    g_rsd.w=w; g_rsd.h=h; g_rsd.fmt=z->f.ifmt; mb_reset();
    LOG("reshade: scene depth %ux%u (format %x) copied for ReShade each frame\n",w,h,z->f.ifmt); }
  glCopyImageSubData(z->id,GL_TEXTURE_2D,0,0,0,0,g_rsd.tex,GL_TEXTURE_2D,0,0,0,0,(GLsizei)w,(GLsizei)h,1);
  reshade_gl_set_depth(g_rsd.tex); }

/* TAA ([Graphics] taa=1): the scene target is blended with the previous result, which is moved by the camera's motion
   (dlg_mv_pass: every pixel from the scene depth and the game's camera; the per-draw replay is DLAA's only: it paired
   draws with another object's last position on shot frames). Same maths as the native Vulkan renderer's shaders/taa.frag.
   MEASURED 2026-11-19, owner's room at 2.25x, 160 still frames while shooting, change of fine detail between screen
   frames: TAA off 0.15 (the game's own dither noise), old TAA 0.10 with jumps to 0.21-0.30 after every shot, this one
   0.08, worst 0.17, no jumps.
   - This pixel's own colour: the pixel itself; with jitter (1x only, taa_jamp) a narrow Gaussian at the true sample spots.
   - The history is clipped into this frame's 3x3 colour box (YCoCg on tone-mapped colour: the min/max and the mean
     +-1 sigma, intersected) along the line from the pixel's own colour to the history. The box always holds the pixel's
     own colour, so the clip never pulls the history towards a neighbourhood average: texture detail is kept when a
     shot's light or anything else changes the picture (the old clamp to mean +-1.25 sigma left out the pixel's own
     colour on fine detail; each shot then flattened and restored the detail of every texture, MEASURED 2026-11-19).
   - The weight of this frame depends on the motion only: 1/20 where nothing moves, up to 1/4 for fast motion, each
     weighted by inverse brightness so bright sparks do not flicker.
   History: Catmull-Rom fetch (exact where nothing moves), RGBA16F, tone-mapped. The result replaces the scene target
   before post effects, bloom and the HUD read it. SWR_TAA_W=still,fast (tests) */
static struct { GLuint prog, vao, fbo, hist[2], tmp; u32 w, h, cur; GLenum tfmt; int valid, ao_done; GLint loc, loc_j, loc_2; } g_taa;
static const char* TAA_VS="#version 430 core\nvoid main(){ vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2); gl_Position=vec4(p*2.0-1.0,0.0,1.0); }";
static int g_gl_igpu;   /* integrated GPU (gl_igpu at start; SWR_LOW_GPU=0|1 tests) */
static const char* TAA_FS="#version 430 core\n"
  "layout(binding=0) uniform sampler2D cur; layout(binding=1) uniform sampler2D hist; layout(binding=2) uniform sampler2D mvt;\n"
  "uniform vec4 info;   /* x history valid, y motion vectors, z weight of this frame where nothing moves, w for fast motion */\n"
  "uniform vec4 jit;    /* xy: this frame's jitter in pixels (what was drawn at texel q belongs at q - jitter), z: kernel constant (0 = no jitter) */\n"
  "layout(location=0) out vec4 oh; layout(location=1) out vec4 oc;\n"
  "ivec2 sz;\n"
  "vec3 tm(vec3 c){ c=max(c,vec3(0.0)); return c/(1.0+max(c.r,max(c.g,c.b))); }\n"
  "vec3 itm(vec3 c){ return c/max(1.0-max(c.r,max(c.g,c.b)),1.0/65504.0); }\n"
  "vec3 ycc(vec3 c){ return vec3(0.25*c.r+0.5*c.g+0.25*c.b, 0.5*c.r-0.5*c.b, -0.25*c.r+0.5*c.g-0.25*c.b); }\n"
  "vec3 rgb(vec3 y){ return vec3(y.x+y.y-y.z, y.x+y.z, y.x-y.y-y.z); }\n"
  "vec3 hf(ivec2 p){ return texelFetch(hist,clamp(p,ivec2(0),sz-1),0).rgb; }\n"
  "vec3 hs(vec2 uv){ vec2 q=uv*vec2(sz)-0.5; vec2 i=floor(q); vec2 f=q-i;\n"
  "  vec2 w[4]; w[0]=f*(-0.5+f*(1.0-0.5*f)); w[1]=1.0+f*f*(-2.5+1.5*f); w[2]=f*(0.5+f*(2.0-1.5*f)); w[3]=f*f*(-0.5+0.5*f);\n"
  "  vec3 r=vec3(0.0); ivec2 b=ivec2(i)-1;\n"
  "  for(int y=0;y<4;y++) for(int x=0;x<4;x++) r+=hf(b+ivec2(x,y))*(w[x].x*w[y].y);\n"
  "  return clamp(r,vec3(0.0),vec3(1.0)); }\n"
  /* the same Catmull-Rom from 5 bilinear taps (corner weights under 0.4% dropped): a third of the history fetches, the
     cheaper resolve for the Steam Deck; exact at texel centres. info2.x 1 = the 16 single texels (tests: SWR_TAA_CR16=1) */
  "uniform vec4 info2;\n"
  "vec3 hs5(vec2 uv){ vec2 q=uv*vec2(sz), t1=floor(q-0.5)+0.5, f=q-t1;\n"
  "  vec2 w0=f*(-0.5+f*(1.0-0.5*f)), w1=1.0+f*f*(-2.5+1.5*f), w2=f*(0.5+f*(2.0-1.5*f)), w3=f*f*(-0.5+0.5*f);\n"
  "  vec2 w12=w1+w2, iz=1.0/vec2(sz), t0=(t1-1.0)*iz, t3=(t1+2.0)*iz, t12=(t1+w2/w12)*iz;\n"
  "  float a=w12.x*w0.y, b=w0.x*w12.y, c=w12.x*w12.y, d=w3.x*w12.y, e=w12.x*w3.y;\n"
  "  vec3 r=textureLod(hist,vec2(t12.x,t0.y),0.0).rgb*a+textureLod(hist,vec2(t0.x,t12.y),0.0).rgb*b+textureLod(hist,t12,0.0).rgb*c\n"
  "    +textureLod(hist,vec2(t3.x,t12.y),0.0).rgb*d+textureLod(hist,vec2(t12.x,t3.y),0.0).rgb*e;\n"
  "  return clamp(r/(a+b+c+d+e),vec3(0.0),vec3(1.0)); }\n"
  "void main(){ ivec2 p=ivec2(gl_FragCoord.xy); sz=textureSize(cur,0);\n"
  "  vec3 c0=vec3(0.0), m1=vec3(0.0), m2=vec3(0.0), mn=vec3(1e9), mx=vec3(-1e9); float cw=0.0, best=-1.0; vec2 mv=vec2(0.0);\n"
  /* info2.y 1: motion vectors from the centre + 4 diagonals, info2.z 1: the colour box from the centre + 4 sides (cheaper resolve) */
  "  float nc=0.0;\n"
  "  for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++){ ivec2 q=clamp(p+ivec2(x,y),ivec2(0),sz-1); bool dg= x!=0 && y!=0;\n"
  "    if(info2.z<0.5 || !dg){ vec3 t=tm(texelFetch(cur,q,0).rgb); vec2 d=vec2(x,y)-jit.xy;\n"
  "      float w= jit.z>0.0? exp(-jit.z*dot(d,d)) : (x==0 && y==0? 1.0 : 0.0); c0+=t*w; cw+=w;\n"
  "      vec3 s=ycc(t); m1+=s; m2+=s*s; mn=min(mn,s); mx=max(mx,s); nc+=1.0; }\n"
  "    if(info.y>0.5 && (info2.y<0.5 || dg || (x==0 && y==0))){ vec2 v=texelFetch(mvt,q,0).xy; float l=dot(v,v); if(l>best){ best=l; mv=v; } } }\n"
  "  c0/=cw; vec3 c=ycc(c0); m1/=nc; vec3 sd=sqrt(max(m2/nc-m1*m1,vec3(0.0)));\n"
  "  vec3 lo=min(max(mn,m1-sd),c), hi=max(min(mx,m1+sd),c);   /* the box always holds the pixel's own colour */\n"
  "  vec2 uv=(vec2(p)+0.5+mv)/vec2(sz); vec3 o=c0;\n"
  "  if(info.x>0.5 && all(greaterThanEqual(uv,vec2(0.0))) && all(lessThanEqual(uv,vec2(1.0)))){\n"
  "    vec3 h=ycc(info2.x>0.5? hs(uv) : hs5(uv)), dv=h-c; float t=1.0;   /* clip: from the pixel's own colour towards the history, up to the box */\n"
  "    for(int i=0;i<3;i++) if(abs(dv[i])>1e-7) t=min(t,max(((dv[i]>0.0? hi[i] : lo[i])-c[i])/dv[i],0.0));\n"
  "    vec3 hr=rgb(c+dv*t); float a=mix(info.z,info.w,smoothstep(0.5,8.0,length(mv)));\n"
  "    float wc=a/(1.0+c.x), wh=(1.0-a)/(1.0+ycc(hr).x); o=(c0*wc+hr*wh)/(wc+wh); }\n"
  "  o=clamp(o,vec3(0.0),vec3(0.999));   /* YCoCg can reach outside RGB */\n"
  "  oh=vec4(o,1.0); oc=vec4(itm(o),1.0); }\n";
static float taa_jamp(void);
static int taa_pass(Tex* t, GLuint mv, u32 w, u32 h, int reset){ gp_mark("ours: TAA");
  if(g_dmv.failed){ g_taa_failed=1; LOG("taa (OpenGL): no motion vectors on this driver: TAA off\n"); return 0; }
  if(!g_taa.prog){
    char err[1024]; err[0]=0; GLuint a=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err), b= a? compile(GL_FRAGMENT_SHADER,TAA_FS,err,sizeof err) : 0;
    g_taa.prog= a&&b? link2(a,b,0) : 0;
    if(!g_taa.prog){ g_taa_failed=1; LOG("taa (OpenGL): program failed, TAA off: %s\n",err); return 0; }
    g_taa.loc=glGetUniformLocation(g_taa.prog,"info"); g_taa.loc_j=glGetUniformLocation(g_taa.prog,"jit"); g_taa.loc_2=glGetUniformLocation(g_taa.prog,"info2");
    glGenVertexArrays(1,&g_taa.vao); glGenFramebuffers(1,&g_taa.fbo);
    LOG("taa (OpenGL): on%s\n",mv? "" : " (no motion vectors yet)"); }
  if(g_taa.w!=w || g_taa.h!=h || g_taa.tfmt!=t->f.ifmt){
    if(g_taa.hist[0]){ glDeleteTextures(2,g_taa.hist); glDeleteTextures(1,&g_taa.tmp); }
    glGenTextures(2,g_taa.hist); glGenTextures(1,&g_taa.tmp);
    for(int i=0;i<2;i++){ glBindTexture(GL_TEXTURE_2D,g_taa.hist[i]); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA16F,(GLsizei)w,(GLsizei)h);
      glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);   /* hs5's bilinear taps */
      glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE); }
    glBindTexture(GL_TEXTURE_2D,g_taa.tmp); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,(GLsizei)w,(GLsizei)h);
    g_taa.w=w; g_taa.h=h; g_taa.tfmt=t->f.ifmt; g_taa.valid=0; }
  if(reset) g_taa.valid=0;
  u32 c=(g_taa.cur^=1);
  glBindFramebuffer(GL_FRAMEBUFFER,g_taa.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_taa.hist[c],0);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT1,GL_TEXTURE_2D,g_taa.tmp,0);
  { GLenum b[2]={GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT1}; glDrawBuffers(2,b); }
  glDisable(GL_SCISSOR_TEST); glDisablei(GL_BLEND,0); glDisablei(GL_BLEND,1); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE);
  glDisable(GL_DEPTH_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glDisable(GL_POLYGON_OFFSET_FILL);
  glColorMaski(0,1,1,1,1); glColorMaski(1,1,1,1,1); glViewportIndexedf(0,0,0,(float)w,(float)h);
  glUseProgram(g_taa.prog); glBindVertexArray(g_taa.vao);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,t->id);
  glActiveTexture(GL_TEXTURE0+1); glBindTexture(GL_TEXTURE_2D,g_taa.hist[c^1]); glBindSampler(1,0);   /* the game's sampler would override the filter */
  glActiveTexture(GL_TEXTURE0+2); glBindTexture(GL_TEXTURE_2D,mv? mv : g_taa.hist[c^1]);
  { static int cr=-1, lite=-1; if(cr<0){ const char* e=getenv("SWR_TAA_LITE"); cr=getenv("SWR_TAA_CR16")!=NULL; lite= e? atoi(e) : g_gl_igpu? 3 : 0; }   /* integrated GPU: the cheaper resolve (Iris Xe: 3.2 -> 2.3 ms) */
    float i2[4]={ cr? 1.f : 0.f, (lite&1)? 1.f : 0.f, (lite&2)? 1.f : 0.f, 0 }; glUniform4fv(g_taa.loc_2,1,i2); }
  { static float ws=-1, wf; if(ws<0){ const char* e=getenv("SWR_TAA_W"); ws=0.05f; wf=0.25f; if(e) sscanf(e,"%f,%f",&ws,&wf); }
    float in[4]={ g_taa.valid? 1.f : 0.f, mv? 1.f : 0.f, ws, wf }; glUniform4fv(g_taa.loc,1,in);
    /* the kernel narrows with the jitter; no jitter: the pixel itself (its neighbours would only blur it) */
    float a=taa_jamp(), j[4]={ g_dmv.jit_used? g_dmv.jx : 0.f, g_dmv.jit_used? g_dmv.jy : 0.f, a>0.01f? 4.f/(a*a) : 0.f, 0 }; glUniform4fv(g_taa.loc_j,1,j); }
  glDrawArrays(GL_TRIANGLES,0,3);
  glCopyImageSubData(g_taa.tmp,GL_TEXTURE_2D,0,0,0,0,t->id,GL_TEXTURE_2D,0,0,0,0,(GLsizei)w,(GLsizei)h,1);
  g_taa.valid=1;
  state_dirty(); g_fb_sig_ok=0; g_clip_mode=-1; g_pipe_on=0; mb_reset();
  return 1; }

/* Ambient occlusion ([Graphics] ambient_occlusion 0..100 = strength): Intel's XeGTAO (MIT, github.com/GameTechDev/XeGTAO,
   v1.30; GLSL port of XeGTAO.hlsli: depth MIP prefilter, main pass with in-place normals, one denoise pass), at the scene
   point, multiplied into the lit scene before post effects, bloom and the HUD. The camera projection comes from the
   game: its scene draws carry the perspective matrix in vertex-shader constant bank 3 (MEASURED 2026-11-05, SWR_FIND_PROJ:
   P00 2.414, P11 4.292, near 100, far 100100, OpenGL-style depth). Units are the game's (about 1 cm). The game lights
   the scene first, so AO darkens the whole lit colour (as ReShade's AO effects do), not only the ambient light */
static struct { float p00, p11, a, b, dn, df; int clip, ok; u32 frame; } g_proj;
static void ao_proj_note(u32* r){   /* r3d_draw_gl: a scene draw's projection (VS bank 3), once per frame */
  if(g_proj.frame==g_frame && g_proj.ok) return;
  u64 ca=g_cb.cb[0][3]; u32 sz=g_cb.cbsize[0][3]; if(!ca || sz<64) return;
  float m[16]; gmem_read(ca,m,64);
  for(int tr=0;tr<2;tr++){ float M[16]; for(int i=0;i<16;i++) M[i]= tr? m[(i%4)*4+i/4] : m[i];
    #define AZ(x) (fabsf(x)<1e-6f)
    if(M[0]>0.05f && M[5]>0.05f && AZ(M[1])&&AZ(M[2])&&AZ(M[3])&&AZ(M[4])&&AZ(M[6])&&AZ(M[7])&&AZ(M[12])&&AZ(M[13])&&AZ(M[15]) && fabsf(fabsf(M[11])-1.f)<1e-4f){
      g_proj.p00=M[0]; g_proj.p11=M[5]; g_proj.a=-M[10]*M[11]; g_proj.b=M[14];   /* NDC depth = -a + b/d at view distance d */ g_proj.clip=r[0x35F]&1; g_proj.ok=1; g_proj.frame=g_frame;
      static int said; if(!said){ said=1; LOG("ao: camera projection P00 %.4f P11 %.4f depth %g %g (%s), viewport depth range %g..%g\n",M[0],M[5],M[10],M[14],g_proj.clip? "0..1" : "-1..1",g_dl_dr[0],g_dl_dr[1]); }
      g_proj.dn=g_dl_dr[0]; g_proj.df=g_dl_dr[1];
      { static int tp=-1, n; static float last[6]; if(tp<0) tp=getenv("SWR_TRACE_PROJ")!=NULL;   /* test: each change of the picked projection */
        float cur[6]={M[0],M[5],M[10],M[14],M[8],M[9]};
        if(tp && n<60 && memcmp(cur,last,sizeof cur)){ memcpy(last,cur,sizeof cur); n++;
          LOG("ao proj: frame %u P00 %.5f P11 %.5f A %g B %g M8 %g M9 %g M11 %g tr %d\n",g_frame,M[0],M[5],M[10],M[14],M[8],M[9],M[11],tr); } }
      return; }
    #undef AZ
  } }
static const char* AO_PRE_CS="#version 430 core\nlayout(local_size_x=8,local_size_y=8) in;\n"
  "layout(binding=0) uniform sampler2D dep;\n"
  "layout(r32f,binding=0) writeonly uniform image2D o0; layout(r32f,binding=1) writeonly uniform image2D o1; layout(r32f,binding=2) writeonly uniform image2D o2;\n"
  "layout(r32f,binding=3) writeonly uniform image2D o3; layout(r32f,binding=4) writeonly uniform image2D o4;\n"
  "uniform vec4 u_dep;   /* x,y: view depth = x/(y-depth); z: effect radius */\n"
  "shared float sd[8][8];\n"
  "float lin(ivec2 p){ ivec2 s=textureSize(dep,0); float d=texelFetch(dep,clamp(p,ivec2(0),s-1),0).r; return clamp(u_dep.x/max(u_dep.y-d,1e-7),0.0,3.0e38); }\n"
  "float mipf(float a,float b,float c,float d){ float mx=max(max(a,b),max(c,d)); float er=0.75*u_dep.z*1.457, fr=0.615*er, ff=er*(1.0-0.615);\n"
  "  float fm=-1.0/fr, fa=ff/fr+1.0; vec4 w=clamp((vec4(mx)-vec4(a,b,c,d))*fm+fa,0.0,1.0); return dot(w,vec4(a,b,c,d))/max(dot(w,vec4(1.0)),1e-6); }\n"
  "void main(){ ivec2 g=ivec2(gl_GlobalInvocationID.xy), t=ivec2(gl_LocalInvocationID.xy), pc=g*2;\n"
  "  float d0=lin(pc), d1=lin(pc+ivec2(1,0)), d2=lin(pc+ivec2(0,1)), d3=lin(pc+ivec2(1,1));\n"
  "  imageStore(o0,pc,vec4(d0)); imageStore(o0,pc+ivec2(1,0),vec4(d1)); imageStore(o0,pc+ivec2(0,1),vec4(d2)); imageStore(o0,pc+ivec2(1,1),vec4(d3));\n"
  "  float m1=mipf(d0,d1,d2,d3); imageStore(o1,g,vec4(m1)); sd[t.x][t.y]=m1; barrier();\n"
  "  if(t.x%2==0 && t.y%2==0){ float m2=mipf(sd[t.x][t.y],sd[t.x+1][t.y],sd[t.x][t.y+1],sd[t.x+1][t.y+1]); imageStore(o2,g/2,vec4(m2)); sd[t.x][t.y]=m2; }\n"
  "  barrier();\n"
  "  if(t.x%4==0 && t.y%4==0){ float m3=mipf(sd[t.x][t.y],sd[t.x+2][t.y],sd[t.x][t.y+2],sd[t.x+2][t.y+2]); imageStore(o3,g/4,vec4(m3)); sd[t.x][t.y]=m3; }\n"
  "  barrier();\n"
  "  if(t.x%8==0 && t.y%8==0){ float m4=mipf(sd[t.x][t.y],sd[t.x+4][t.y],sd[t.x][t.y+4],sd[t.x+4][t.y+4]); imageStore(o4,g/8,vec4(m4)); } }\n";
static const char* AO_MAIN_CS="#version 430 core\nlayout(local_size_x=8,local_size_y=8) in;\n"
  "layout(binding=0) uniform sampler2D vz; layout(binding=1) uniform sampler2D nrmT; uniform int u_nrm;   /* the game's G-buffer normals (n*0.5+0.5, view space) */\n"
  "layout(r8,binding=0) writeonly uniform image2D oAO; layout(r8,binding=1) writeonly uniform image2D oEd;\n"
  "uniform vec4 u_vp;    /* w h 1/w 1/h */\n"
  "uniform vec4 u_ndc;   /* NDC->view mul xy, add xy */\n"
  "uniform vec4 u_p;     /* radius, slices, steps per slice, noise index */\n"
  "uniform vec4 u_x;     /* tests: x 1 = depth mip 0 only, y thin-occluder compensation */\n"
  "const float PI=3.14159265, HPI=1.57079633;\n"
  "vec3 vpos(vec2 sp,float z){ return vec3((u_ndc.xy*sp+u_ndc.zw)*z,z); }\n"
  "uniform int u_lv;   /* 1: this pass runs at half resolution: each pixel is the top-left full-size pixel of its 2x2 block */\n"
  "float fz(ivec2 p){ return texelFetch(vz,clamp(p<<u_lv,ivec2(0),textureSize(vz,0)-1),0).r; }   /* a real depth, never a blend of two surfaces */\n"
  "vec4 edges(float c,float l,float r,float t,float b){ vec4 e=vec4(l,r,t,b)-c; float slr=(e.y-e.x)*0.5, stb=(e.w-e.z)*0.5;\n"
  "  vec4 ea=e+vec4(slr,-slr,stb,-stb); e=min(abs(e),abs(ea)); return clamp(1.25-e/(c*0.011),0.0,1.0); }\n"
  "float packE(vec4 e){ e=floor(clamp(e,0.0,1.0)*2.9+0.5); return dot(e,vec4(64.0,16.0,4.0,1.0)/255.0); }\n"
  "vec3 calcN(vec4 e,vec3 C,vec3 L,vec3 R,vec3 T,vec3 B){ vec4 k=clamp(vec4(e.x*e.z,e.z*e.y,e.y*e.w,e.w*e.x)+0.01,0.0,1.0);\n"
  "  L=normalize(L-C); R=normalize(R-C); T=normalize(T-C); B=normalize(B-C);\n"
  "  return normalize(k.x*cross(L,T)+k.y*cross(T,R)+k.z*cross(R,B)+k.w*cross(B,L)); }\n"
  "float facos(float x){ float ax=abs(x); float r=(-0.156583*ax+HPI)*sqrt(max(1.0-ax,0.0)); return x>=0.0? r : PI-r; }\n"
  "uint hilbert(uint x,uint y){ uint i=0u; for(uint c=32u;c>0u;c/=2u){ uint rx=(x&c)>0u?1u:0u, ry=(y&c)>0u?1u:0u; i+=c*c*((3u*rx)^ry);\n"
  "  if(ry==0u){ if(rx==1u){ x=63u-x; y=63u-y; } uint tt=x; x=y; y=tt; } } return i; }\n"
  "vec2 noise(ivec2 p){ uint i=hilbert(uint(p.x)&63u,uint(p.y)&63u)+288u*(uint(u_p.w)%64u); return fract(0.5+float(i)*vec2(0.75487766624669276,0.569840290998053266)); }\n"
  "void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(u_vp.xy)))) return;\n"
  "  vec2 sp=(vec2(p<<u_lv)+0.5)/vec2(textureSize(vz,0));\n"
  "  float z=fz(p), lz=fz(p+ivec2(-1,0)), rz=fz(p+ivec2(1,0)), tz=fz(p+ivec2(0,-1)), bz=fz(p+ivec2(0,1));\n"
  /* no geometry here (the far plane: the void beyond a room, gaps in the background): no AO. Its view depth is ~3e38:
     the normal's squares overflowed into NaN, which became black blocks (the rectangles) and a line where the void
     shows at eye level. A neighbour in the void takes this pixel's depth, so silhouettes against it stay finite */
  "  if(!(z<1.0e7)){ imageStore(oEd,p,vec4(0.0)); imageStore(oAO,p,vec4(1.0/1.5)); return; }\n"
  "  lz=lz<1.0e7? lz : z; rz=rz<1.0e7? rz : z; tz=tz<1.0e7? tz : z; bz=bz<1.0e7? bz : z;\n"
  "  vec4 e=edges(z,lz,rz,tz,bz); imageStore(oEd,p,vec4(packE(e))); vec2 ds=u_vp.zw;\n"
  /* half resolution: the normal from the full-size neighbours of the sampled pixel. Two pixels apart, the depth step on a
     ceiling seen almost edge-on counted as an edge, the normal fell back to the weak terms, the edge-on fade missed it and
     a grey band lay across the surfaces just above eye level (above Samus). The denoiser keeps the half-size edges */
  "  if(u_lv>0){ ivec2 f=p<<u_lv, zs=textureSize(vz,0)-1; ds=1.0/vec2(textureSize(vz,0));\n"
  "    lz=texelFetch(vz,clamp(f+ivec2(-1,0),ivec2(0),zs),0).r; rz=texelFetch(vz,clamp(f+ivec2(1,0),ivec2(0),zs),0).r;\n"
  "    tz=texelFetch(vz,clamp(f+ivec2(0,-1),ivec2(0),zs),0).r; bz=texelFetch(vz,clamp(f+ivec2(0,1),ivec2(0),zs),0).r;\n"
  "    lz=lz<1.0e7? lz : z; rz=rz<1.0e7? rz : z; tz=tz<1.0e7? tz : z; bz=bz<1.0e7? bz : z; e=edges(z,lz,rz,tz,bz); }\n"
  "  vec3 N=calcN(e,vpos(sp,z),vpos(sp-vec2(ds.x,0.0),lz),vpos(sp+vec2(ds.x,0.0),rz),vpos(sp-vec2(0.0,ds.y),tz),vpos(sp+vec2(0.0,ds.y),bz));\n"
  /* the game's own normal (G-buffer; its z points at the camera, here z points into the picture). Used where it and the
     depth normal disagree (the depth normal broken: slivers, silhouettes); elsewhere the depth normal, which has no
     normal-map bumps, so AO stays a property of the shapes and does not pick up the textures. Unwritten (0,0,0: glass,
     effects): depth normal only */
  "  bool gn=false, hg=false; vec3 ng=vec3(0.0); if(u_nrm>0){ vec3 g=texelFetch(nrmT,clamp(p<<u_lv,ivec2(0),textureSize(nrmT,0)-1),0).xyz*2.0-1.0; float gl=length(g);\n"
  "    if(abs(gl-1.0)<0.1){ ng=vec3(g.x,g.y,-g.z)/gl; hg=true; if(dot(ng,N)<0.7){ N=ng; gn=true; } } }\n"
  "  z*=0.99999; vec3 P=vpos(sp,z); vec3 V=normalize(-P);\n"
  "  float er=u_p.x*1.457, fr=0.615*er, ff=er*(1.0-0.615), fm=-1.0/fr, fa=ff/fr+1.0;\n"
  "  float ssr=er/(z*u_ndc.x*u_vp.z);\n"
  "  float vis=clamp((10.0-ssr)/100.0,0.0,1.0)*0.5; float minS=1.3/ssr; vec2 nz=noise(p);\n"
  "  for(float s=0.0;s<u_p.y;s++){\n"
  "    float phi=(s+nz.x)/u_p.y*PI, cp=cos(phi), sph=sin(phi); vec2 om=vec2(cp,-sph)*ssr;\n"
  "    vec3 dir=vec3(cp,sph,0.0), od=dir-dot(dir,V)*V, ax=normalize(cross(od,V)), pn=N-ax*dot(N,ax);\n"
  "    float sn=sign(dot(od,pn)), pl=length(pn), cn=clamp(dot(pn,V)/pl,0.0,1.0), n=sn*facos(cn);\n"
  "    float lo0=cos(n+HPI), lo1=cos(n-HPI), hc0=lo0, hc1=lo1;\n"
  "    for(float j=0.0;j<u_p.z;j++){\n"
  "      float ss=pow((j+fract(nz.y+(s+j*u_p.z)*0.6180339887498948))/u_p.z,2.0)+minS;\n"
  "      vec2 so=ss*om; float mip=u_x.x>0.5? 0.0 : clamp(log2(length(so))-3.3,0.0,4.0); so=floor(so+0.5)*u_vp.zw;\n"
  "      vec2 s0=sp+so, s1=sp-so; vec3 d0=vpos(s0,textureLod(vz,s0,mip+float(u_lv)).r)-P, d1=vpos(s1,textureLod(vz,s1,mip+float(u_lv)).r)-P;\n"
  "      float l0=length(vec3(d0.xy,d0.z*(1.0+u_x.y))), l1=length(vec3(d1.xy,d1.z*(1.0+u_x.y)));   /* thin occluders (XeGTAO option) */\n"
  "      float c0=mix(lo0,dot(normalize(d0),V),clamp(l0*fm+fa,0.0,1.0)), c1=mix(lo1,dot(normalize(d1),V),clamp(l1*fm+fa,0.0,1.0));\n"
  "      hc0=max(hc0,c0); hc1=max(hc1,c1); }\n"
  "    pl=mix(pl,1.0,0.05); float h0=-facos(hc1), h1=facos(hc0);\n"
  "    vis+=pl*((cn+2.0*h0*sin(n)-cos(2.0*h0-n))/4.0+(cn+2.0*h1*sin(n)-cos(2.0*h1-n))/4.0); }\n"
  "  vis=max(0.03,pow(vis/u_p.y,2.2));\n"
  /* a surface seen edge-on (a ledge top or a ceiling at the camera's height) squeezes all its AO into a line one pixel
     tall that moves with the camera: the dark line at Samus's eye level in every room. No AO there, judged by the
     G-buffer normal (right even edge-on; the depth normal is not, which is why the old fade by it missed the line) */
  "  vis=mix(1.0,vis,smoothstep(hg? 0.12 : 0.05,hg? 0.35 : 0.25,abs(dot(hg? ng : N,V))));\n"
  "  if(isnan(vis) || isinf(vis)) vis=1.0;\n"   /* never a NaN into the denoise and the scene */
  "  imageStore(oAO,p,vec4(clamp(vis/1.5,0.0,1.0))); }\n";
static const char* AO_DEN_CS="#version 430 core\nlayout(local_size_x=8,local_size_y=8) in;\n"
  "layout(binding=0) uniform sampler2D aoT; layout(binding=1) uniform sampler2D edT; layout(binding=2) uniform sampler2D col;\n"
  "layout(r8,binding=0) writeonly uniform image2D oF;\n"
  "uniform vec4 u_vp; uniform int u_lv; uniform int u_last;   /* last of the denoise passes: back to 0..1 */\n"
  "ivec2 cl(ivec2 p){ return clamp(p,ivec2(0),ivec2(u_vp.xy)-1); }\n"
  "vec4 ue(ivec2 p){ uint v=uint(texelFetch(edT,cl(p),0).r*255.5); return clamp(vec4(float((v>>6)&3u),float((v>>4)&3u),float((v>>2)&3u),float(v&3u))/3.0,0.0,1.0); }\n"
  "float a(ivec2 p){ return texelFetch(aoT,cl(p),0).r; }\n"
  "void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(u_vp.xy)))) return;\n"
  "  vec4 eL=ue(p+ivec2(-1,0)), eR=ue(p+ivec2(1,0)), eT=ue(p+ivec2(0,-1)), eB=ue(p+ivec2(0,1));\n"
  "  vec4 eC=ue(p)*vec4(eL.y,eR.x,eT.w,eB.z);\n"
  "  eC=clamp(eC+(clamp(4.0-2.5-dot(eC,vec4(1.0)),0.0,1.0)/1.5)*0.5,0.0,1.0);\n"
  "  float dw=0.425, wTL=dw*(eC.x*eL.z+eC.z*eT.x), wTR=dw*(eC.z*eT.y+eC.y*eR.z), wBL=dw*(eC.w*eB.x+eC.x*eL.w), wBR=dw*(eC.y*eR.w+eC.w*eB.y);\n"
  "  float sw=1.2, sum=a(p)*sw;\n"
  "  sum+=a(p+ivec2(-1,0))*eC.x+a(p+ivec2(1,0))*eC.y+a(p+ivec2(0,-1))*eC.z+a(p+ivec2(0,1))*eC.w; sw+=dot(eC,vec4(1.0));\n"
  "  sum+=a(p+ivec2(-1,-1))*wTL+a(p+ivec2(1,-1))*wTR+a(p+ivec2(-1,1))*wBL+a(p+ivec2(1,1))*wBR; sw+=wTL+wTR+wBL+wBR;\n"
  /* AO is a property of the geometry: it never depends on the picture's colour (a brightness fade here imprinted the
     textures into the AO) */
  "  imageStore(oF,p,vec4(u_last>0? clamp(sum/sw*1.5,0.0,1.0) : sum/sw)); }\n";
static const char* AO_APPLY_FS="#version 430 core\nlayout(binding=0) uniform sampler2D aoF; layout(binding=1) uniform sampler2D vzT; uniform vec4 u_a; out vec4 o;\n"
  "layout(binding=2) uniform sampler2D albT; layout(binding=3) uniform sampler2D nrmT; uniform vec4 u_f1, u_f2;\n"
  "uniform int u_lv;\n"
  "uniform vec4 u_pl; uniform vec4 u_pp;   /* background fade (ao_plane): the plane in view space; P00 P11, fade start, end */\n"
  "void main(){ ivec2 f=ivec2(gl_FragCoord.xy); float a;\n"
  "  if(u_lv==0) a=texelFetch(aoF,f,0).r;\n"
  /* half resolution: the 2x2 nearest AO texels, bilinear weights times depth similarity to this pixel (each texel was
     computed at full-size pixel 2q), so AO does not spill across an edge between a near and a far surface */
  "  else { ivec2 hs=textureSize(aoF,0)-1, zs=textureSize(vzT,0)-1; float zc=texelFetch(vzT,f,0).r;\n"
  "    vec2 u=vec2(f)*0.5; ivec2 q0=ivec2(floor(u)); vec2 fr=u-vec2(q0); float s=0.0, ws=0.0, bd=1e30, ba=1.0;\n"
  "    for(int j=0;j<4;j++){ ivec2 d=ivec2(j&1,j>>1), q=min(q0+d,hs); float zq=texelFetch(vzT,min(q*2,zs),0).r, aq=texelFetch(aoF,q,0).r;\n"
  "      float bw=(d.x==1? fr.x : 1.0-fr.x)*(d.y==1? fr.y : 1.0-fr.y), dz=abs(zq-zc)/max(min(zc,zq),1.0);\n"
  "      float w=bw*exp(-dz*40.0); s+=aq*w; ws+=w; if(bw>0.0 && dz<bd){ bd=dz; ba=aq; } }\n"
  "    a= ws>1e-4? s/ws : ba; }\n"
  "  if(u_pp.w>u_pp.z){ float d=texelFetch(vzT,f,0).r; vec2 sp=(vec2(f)+0.5)/vec2(textureSize(vzT,0));\n"
  "    vec3 v=vec3((2.0*sp.x-1.0)*d/u_pp.x,(1.0-2.0*sp.y)*d/u_pp.y,-d); a=mix(1.0,a,1.0-smoothstep(u_pp.z,u_pp.w,dot(u_pl.xyz,v)+u_pl.w)); }\n"
  /* the ambient light is already fogged: the G-buffer shaders end with light=mix(mix(light,u_f1,n),u_f2,m), n and m kept in
     the normal and albedo targets' alpha. AO darkens the light and leaves the fog in front of it as it is:
     result = light*a + fog*(1-a), the blend being ONE, SRC_ALPHA */
  "  a=mix(1.0,a,u_a.x); vec3 fog=vec3(0.0);\n"
  "  if(u_a.y>0.5){ float m=texelFetch(albT,f,0).a, n=texelFetch(nrmT,f,0).a; fog=u_f1.rgb*n*(1.0-m)+u_f2.rgb*m; }\n"
  "  o=vec4(fog*(1.0-a),a); }\n";
static struct { GLuint pre, mainp, den, app, vao, fbo, vz, ao, ed, fin, mid; u32 w, h, n, lv, vw, vh, vz_frame; u64 vz_for; GLint pre_dep, main_vp, main_ndc, main_p, den_vp, app_a, app_f1, app_f2, main_lv, den_lv, app_lv, app_pl, app_pp, main_nrm, main_x, den_last; } g_ao;
/* the G-buffer's normal target: Dread's G-buffer draws write 5 targets, rt2 the normals (RGBA8, n*0.5+0.5, unit length,
   view space: a wall facing the camera is 127,127,255; MEASURED 2026-11-19 by dumping the targets) and rt4 the ambient
   light (R11G11B10F) that AO darkens. Found by address each frame (r3d_draw_gl), 0 = none: depth normals instead */
static u64 g_ao_nrm, g_ao_alb;   /* g_ao_alb: rt0, the albedo; its alpha and rt2's hold the game's fog amounts */
static float g_ao_fog[2][4]; static int g_ao_fog_ok; static u32 g_ao_fog_frame;   /* the two fog layers' colours: the G-buffer shaders' constants bank 3, [6] and [4] */
static void ao_fog_note(void){ if(g_ao_fog_ok && g_ao_fog_frame==g_frame) return; u64 ca=g_cb.cb[4][3]; if(!ca || g_cb.cbsize[4][3]<112) return;
  float c[12]; gmem_read(ca+64,c,sizeof c); for(int i=0;i<12;i++) if((i&3)<3 && i/4!=1 && !(c[i]>=0.f && c[i]<65536.f)) return;
  memcpy(g_ao_fog[0],c+8,12); memcpy(g_ao_fog[1],c,12); g_ao_fog_ok=1; g_ao_fog_frame=g_frame; }
static GLuint ao_cs(const char* src){ char err[1024]; err[0]=0; GLuint s=compile(GL_COMPUTE_SHADER,src,err,sizeof err); GLuint p= s? link2(s,0,0) : 0;
  if(!p) LOG("ao: compute program failed: %s\n",err); return p; }
static void ao_tex(GLuint* t, GLenum f, u32 w, u32 h, int levels){
  if(*t) glDeleteTextures(1,t);
  glGenTextures(1,t); glBindTexture(GL_TEXTURE_2D,*t); glTexStorage2D(GL_TEXTURE_2D,levels,f,(GLsizei)w,(GLsizei)h);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,levels>1? GL_NEAREST_MIPMAP_NEAREST : GL_NEAREST); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE); }
/* AO's background fade: Dread lights its deep background flatly (hazy walls, a statue, machinery thousands of units
   behind the play area), and AO there drew dark outlines around carvings the art leaves flat. AO fades out from 1500 to
   3000 game units behind the gameplay plane (world z=0, the side away from the camera; from the game's view matrix);
   near geometry keeps it. MEASURED (Native Vulkan grabs, statue room / Corpius / save station / lab): the outlines go,
   AO on Samus, bosses and nearby machinery stays. SWR_AO_NO_FADE=1 = old; SWR_AO_PLANE=axis,value,start,end (tests) */
static int ao_plane(float pl[4], float pp[4]){
  static int cfg, axis=2; static float val=0.f, f0=1500.f, f1=3000.f;
  if(!cfg){ cfg=1; const char* e=getenv("SWR_AO_PLANE");
    if(getenv("SWR_AO_NO_FADE")) f1=f0=0;
    else if(e && (sscanf(e,"%d,%f,%f,%f",&axis,&val,&f0,&f1)!=4 || axis<0 || axis>2 || !(f1>f0))) f1=f0=0; }
  u32 c=g_dmv.cur; float iv[16];
  pp[0]=g_proj.p00; pp[1]=g_proj.p11; pp[2]=pp[3]=0; pl[0]=pl[1]=pl[2]=pl[3]=0;
  if(!(f1>f0) || !g_dmv.camok[c] || !inv4(g_dmv.cam[c]+16,iv)) return 0;
  const float* r=iv+axis*4; float sg= r[3]>val? -1.f : 1.f;   /* r[3]: the camera's position on that axis */
  for(int i=0;i<3;i++) pl[i]=sg*r[i];
  pl[3]=sg*(r[3]-val); pp[2]=f0; pp[3]=f1;
  static int said; if(!said){ said=1; LOG("ao: background fade behind world %c=%g, %g..%g units\n","xyz"[axis],val,f0,f1); }
  return 1; }
/* An integrated GPU (the Steam Deck's, Intel graphics, AMD APUs, software rendering): from the renderer string, as the
   driver names it (Mesa: the chip's code name; Windows: "Radeon(TM) Graphics", "Radeon 780M", "Intel(R) Iris(R) Xe").
   Our own passes take their cheaper settings there */
static int gl_igpu(const char* vendor, const char* renderer){
  char s[512]; snprintf(s,sizeof s,"%s | %s",vendor? vendor : "",renderer? renderer : ""); for(char* c=s;*c;c++) *c=(char)tolower((unsigned char)*c);
  if(strstr(s,"llvmpipe") || strstr(s,"softpipe") || strstr(s,"swiftshader") || strstr(s,"microsoft basic")) return 1;
  if(strstr(s,"nvidia")) return 0;
  if(strstr(s,"intel")){ const char* a=strstr(s,"arc"); if(strstr(s,"(dg")) return 0;   /* Arc A/B cards: discrete */
    if(a){ a+=3; while(*a && !isalnum((unsigned char)*a)) a++; if(strncmp(a,"tm",2)==0){ a+=2; while(*a && !isalnum((unsigned char)*a)) a++; }
      if((a[0]=='a' || a[0]=='b') && isdigit((unsigned char)a[1])) return 0; }
    return 1; }
  static const char* const amd_apu[]={"custom gpu","vangogh","renoir","cezanne","rembrandt","phoenix","raphael","mendocino","raven","picasso",
    "lucienne","barcelo","strix","krackan","hawk point","gfx1103","gfx1150","gfx1151","gfx1152","carrizo","stoney","kabini","mullins","kaveri",
    "radeon(tm) graphics","radeon graphics","vega 3 ","vega 6 ","vega 8 ","vega 10 ","vega 11 ","610m","660m","680m","740m","760m","780m","880m","890m","8040s","8050s","8060s",NULL};
  if(strstr(s,"amd") || strstr(s,"ati ") || strstr(s,"radeon")) for(int i=0;amd_apu[i];i++) if(strstr(s,amd_apu[i])) return 1;
  return 0; }
/* view depth and its MIPs (g_ao.vz) from the scene depth: AO's and SSGI's, once a frame */
static int ao_depth(Tex* z, u32 w, u32 h){
  if(!g_ao.pre){ g_ao.pre=ao_cs(AO_PRE_CS); if(!g_ao.pre) return 0; g_ao.pre_dep=glGetUniformLocation(g_ao.pre,"u_dep"); }
  if(g_ao.vw!=w || g_ao.vh!=h){ ao_tex(&g_ao.vz,GL_R32F,w,h,5); g_ao.vw=w; g_ao.vh=h; g_ao.vz_for=0; }
  if(g_ao.vz_for==z->gva && g_ao.vz_frame==g_frame) return 1;
  /* constants (XeGTAO.h GTAOUpdateConstants): view depth = mul/(add-depth); NDC->view from the projection's scale */
  float A=g_proj.a, B=g_proj.b, mul, add;
  /* NDC depth = -A + B/d; the stored depth is NDC through the viewport's depth range n..f (0..1 clip: n+(f-n)*ndc,
     -1..1 clip: n+(f-n)*(ndc*0.5+0.5)), so ndc = s*depth + o and d = mul/(add-depth) */
  { float n=g_proj.dn, f=g_proj.df; if(!(fabsf(f-n)>1e-6f) || getenv("SWR_AO_DR01")){ n=0.f; f=1.f; }
    float s= g_proj.clip? 1.f/(f-n) : 2.f/(f-n), o= g_proj.clip? -n/(f-n) : -2.f*n/(f-n)-1.f;
    mul=-B/s; add=-(o+A)/s;
    static float ln=-9, lf=-9; if(n!=ln || f!=lf){ ln=n; lf=f; LOG("ao: depth range %g..%g, view depth = %g/(%g-depth)\n",n,f,mul,add); } }
  float dep[4]={mul,add,30.f,0}; glBindSampler(0,0);
  glUseProgram(g_ao.pre); glUniform4fv(g_ao.pre_dep,1,dep);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,z->id);
  for(int l=0;l<5;l++) glBindImageTexture(l,g_ao.vz,l,GL_FALSE,0,GL_WRITE_ONLY,GL_R32F);
  glDispatchCompute((w+15)/16,(h+15)/16,1);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  g_ao.vz_for=z->gva; g_ao.vz_frame=g_frame; return 1; }
static int ao_pass(Tex* t, Tex* z, u32 w, u32 h){ gp_mark("ours: XeGTAO");
  if(!g_proj.ok){ static int said; if(!said){ said=1; LOG("ao: no camera projection found yet: AO waits\n"); } return 0; }
  if(z->target!=GL_TEXTURE_2D) return 0;
  if(!g_ao.app){
    if(!g_ao.pre && (g_ao.pre=ao_cs(AO_PRE_CS))) g_ao.pre_dep=glGetUniformLocation(g_ao.pre,"u_dep");
    g_ao.mainp=ao_cs(AO_MAIN_CS); g_ao.den=ao_cs(AO_DEN_CS);
    { char err[512]; GLuint a=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err), b= a? compile(GL_FRAGMENT_SHADER,AO_APPLY_FS,err,sizeof err) : 0; g_ao.app= a&&b? link2(a,b,0) : 0; }
    if(!g_ao.pre || !g_ao.mainp || !g_ao.den || !g_ao.app){ g_ao_failed=1; LOG("ao: programs failed: AO off\n"); return 0; }
    g_ao.main_vp=glGetUniformLocation(g_ao.mainp,"u_vp"); g_ao.main_ndc=glGetUniformLocation(g_ao.mainp,"u_ndc");
    g_ao.main_p=glGetUniformLocation(g_ao.mainp,"u_p"); g_ao.den_vp=glGetUniformLocation(g_ao.den,"u_vp"); g_ao.app_a=glGetUniformLocation(g_ao.app,"u_a"); g_ao.app_f1=glGetUniformLocation(g_ao.app,"u_f1"); g_ao.app_f2=glGetUniformLocation(g_ao.app,"u_f2");
    g_ao.main_lv=glGetUniformLocation(g_ao.mainp,"u_lv"); g_ao.den_lv=glGetUniformLocation(g_ao.den,"u_lv"); g_ao.app_lv=glGetUniformLocation(g_ao.app,"u_lv");
    g_ao.main_nrm=glGetUniformLocation(g_ao.mainp,"u_nrm"); g_ao.main_x=glGetUniformLocation(g_ao.mainp,"u_x");
    g_ao.app_pl=glGetUniformLocation(g_ao.app,"u_pl"); g_ao.app_pp=glGetUniformLocation(g_ao.app,"u_pp"); g_ao.den_last=glGetUniformLocation(g_ao.den,"u_last");
    glGenVertexArrays(1,&g_ao.vao); glGenFramebuffers(1,&g_ao.fbo);
    LOG("ao: XeGTAO on (OpenGL)\n"); }
  /* at a frame cap of 120+ and 2560x1440 and above the AO term is computed at half resolution (on the view-depth level
     below) and filtered up: ~0.9 ms of GPU time at 2.2x, the largest of our passes (MEASURED owner settings, 240 cap:
     233-237 -> 240 FPS). Thin contact shadows come out lighter, so at 60 it stays full. On an integrated GPU always half
     (gl_igpu: the Steam Deck). SWR_AO_FULL=1 = always full */
  static int full=-1, half; if(full<0){ full=getenv("SWR_AO_FULL")!=NULL; half= getenv("SWR_AO_HALF")? atoi(getenv("SWR_AO_HALF")) : 0; }   /* tests: SWR_AO_HALF=1 half at any cap, =2 half on odd frames only */
  extern int g_opt_fps, g_frames;
  u32 lv= half==2? (u32)(g_frames&1) : !full && (half || g_gl_igpu || (g_opt_fps>=120 || g_opt_fps==0) && (u64)w*h>=2560ull*1440ull)? 1 : 0, aw=(w+lv)>>lv, ah=(h+lv)>>lv;
  if(g_ao.w!=w || g_ao.h!=h || g_ao.lv!=lv){
    ao_tex(&g_ao.ao,GL_R8,aw,ah,1); ao_tex(&g_ao.ed,GL_R8,aw,ah,1); ao_tex(&g_ao.fin,GL_R8,aw,ah,1); ao_tex(&g_ao.mid,GL_R8,aw,ah,1);
    glBindTexture(GL_TEXTURE_2D,g_ao.fin); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    g_ao.w=w; g_ao.h=h; g_ao.lv=lv; LOG("ao: %ux%u (%s resolution)\n",aw,ah,lv? "half" : "full"); }
  float tx=1.f/g_proj.p00, ty=1.f/g_proj.p11, radius=30.f;   /* game units (~cm): contact shadows, not a broad haze */
  float vp[4]={(float)aw,(float)ah,1.f/(float)aw,1.f/(float)ah}, ndc[4]={tx*2.f,ty*-2.f,-tx,ty};
  /* the same noise every frame: AO stays still with or without TAA (per-frame noise relied on TAA to average it) */
  static int asl=-1, ast=-1; if(asl<0){ const char* e=getenv("SWR_AO_SLICES"); const char* f=getenv("SWR_AO_STEPS"); int dn= g_gl_igpu? 2 : 3; asl= e? atoi(e) : dn; ast= f? atoi(f) : dn;
    if(asl<1 || asl>8) asl=dn; if(ast<1 || ast>8) ast=dn; }   /* slices x steps per slice: 3 x 3, integrated GPU 2 x 2 (XeGTAO medium; Iris Xe main pass 1.57 -> 1.00 ms); SWR_AO_SLICES / SWR_AO_STEPS (tests) */
  float pp[4]={radius,(float)asl,(float)ast,0.f};
  for(int u=0;u<3;u++) glBindSampler(u,0);
  /* 1: view depth and its MIPs */
  if(!ao_depth(z,w,h)) return 0;
  glActiveTexture(GL_TEXTURE0);
  /* 2: AO term and edges */
  gp_mark("ours: XeGTAO main");
  glUseProgram(g_ao.mainp); glUniform4fv(g_ao.main_vp,1,vp); glUniform4fv(g_ao.main_ndc,1,ndc); glUniform4fv(g_ao.main_p,1,pp); glUniform1i(g_ao.main_lv,(GLint)lv);
  { static float x[4]={-1,0,0,0}; if(x[0]<0){ const char* e=getenv("SWR_AO_THIN"); x[0]=getenv("SWR_AO_MIP0")? 1.f : 0.f; x[1]= e? (float)atof(e) : 0.f; }
    glUniform4fv(g_ao.main_x,1,x); }
  glBindTexture(GL_TEXTURE_2D,g_ao.vz);
  { Tex* n= g_ao_nrm && !getenv("SWR_AO_DEPTH_NORMALS")? dlg_find(g_ao_nrm,0) : NULL;   /* SWR_AO_DEPTH_NORMALS=1 (tests): the old depth normals */
    int ok= n && n->target==GL_TEXTURE_2D && RW(n)==w && RH(n)==h;
    glActiveTexture(GL_TEXTURE0+1); glBindTexture(GL_TEXTURE_2D,ok? n->id : g_ao.vz); glActiveTexture(GL_TEXTURE0);
    glUniform1i(g_ao.main_nrm,ok); static int said=-1; if(said!=ok){ said=ok; LOG("ao: normals from %s\n",ok? "the G-buffer" : "the depth"); } }
  glBindImageTexture(0,g_ao.ao,0,GL_FALSE,0,GL_WRITE_ONLY,GL_R8); glBindImageTexture(1,g_ao.ed,0,GL_FALSE,0,GL_WRITE_ONLY,GL_R8);
  glDispatchCompute((aw+7)/8,(ah+7)/8,1);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  /* 3: denoise, two edge-aware passes (XeGTAO's medium setting): the noise is the same every frame now, so it has to go here */
  gp_mark("ours: XeGTAO denoise");
  glUseProgram(g_ao.den); glUniform4fv(g_ao.den_vp,1,vp); glUniform1i(g_ao.den_lv,(GLint)lv);
  glActiveTexture(GL_TEXTURE0+1); glBindTexture(GL_TEXTURE_2D,g_ao.ed);
  glActiveTexture(GL_TEXTURE0+2); glBindTexture(GL_TEXTURE_2D,t->id);
  for(int pass=0;pass<2;pass++){
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,pass? g_ao.mid : g_ao.ao); glUniform1i(g_ao.den_last,pass);
    glBindImageTexture(0,pass? g_ao.fin : g_ao.mid,0,GL_FALSE,0,GL_WRITE_ONLY,GL_R8);
    glDispatchCompute((aw+7)/8,(ah+7)/8,1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT|GL_FRAMEBUFFER_BARRIER_BIT); }
  /* 4: scene colour *= AO */
  glBindFramebuffer(GL_FRAMEBUFFER,g_ao.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT1,GL_TEXTURE_2D,0,0);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0);
  { GLenum b0=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b0); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_FRAMEBUFFER_SRGB);
  glDisable(GL_POLYGON_OFFSET_FILL); glColorMaski(0,1,1,1,0); glViewportIndexedf(0,0,0,(float)w,(float)h);
  { static int dbg=-1; if(dbg<0) dbg=getenv("SWR_AO_DEBUG")!=NULL;   /* test: the AO term alone in place of the scene */
    if(!dbg){ glEnablei(GL_BLEND,0); glBlendEquationSeparatei(0,GL_FUNC_ADD,GL_FUNC_ADD); glBlendFuncSeparatei(0,GL_ONE,GL_SRC_ALPHA,GL_ZERO,GL_ONE); } else glDisablei(GL_BLEND,0); }
  gp_mark("ours: XeGTAO apply");
  { /* the G-buffer's fog amounts (SWR_AO_NO_FOG=1, tests: AO on the whole ambient light, as before) */
    static int nofog=-1; if(nofog<0) nofog=getenv("SWR_AO_NO_FOG")!=NULL;
    int on=!nofog;
    Tex* al= on && g_ao_alb? dlg_find(g_ao_alb,0) : NULL; Tex* nr= al && g_ao_nrm? dlg_find(g_ao_nrm,0) : NULL;
    int ok= al && nr && g_ao_fog_ok && al->target==GL_TEXTURE_2D && nr->target==GL_TEXTURE_2D && RW(al)==w && RH(al)==h && RW(nr)==w && RH(nr)==h;
    glActiveTexture(GL_TEXTURE0+2); glBindTexture(GL_TEXTURE_2D,ok? al->id : g_ao.vz); glActiveTexture(GL_TEXTURE0+3); glBindTexture(GL_TEXTURE_2D,ok? nr->id : g_ao.vz);
    glUseProgram(g_ao.app); float a[4]={(float)g_opt_ao/100.f,(float)ok,(float)w,(float)h};
    glUniform4fv(g_ao.app_a,1,a); glUniform1i(g_ao.app_lv,(GLint)lv);
    glUniform4fv(g_ao.app_f1,1,g_ao_fog[0]); glUniform4fv(g_ao.app_f2,1,g_ao_fog[1]);
    static int said=-1; if(said!=ok){ said=ok; LOG("ao: %s\n",ok? "behind the game's fog" : "the game's fog is not known: AO on all of the ambient light"); } }
  { float pl[4], pp[4]; ao_plane(pl,pp); glUniform4fv(g_ao.app_pl,1,pl); glUniform4fv(g_ao.app_pp,1,pp); }
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,g_ao.fin); glActiveTexture(GL_TEXTURE0+1); glBindTexture(GL_TEXTURE_2D,g_ao.vz);
  glActiveTexture(GL_TEXTURE0); glBindVertexArray(g_ao.vao);
  glDrawArrays(GL_TRIANGLES,0,3);
  glDisablei(GL_BLEND,0); glColorMaski(0,1,1,1,1);
  { /* test: SWR_AO_DUMP=F0-F1:prefix writes the AO term (after the denoise, at its own resolution) as prefix<frame>.pgm */
    static int cfg, f0, f1; static char pre[512]; extern int g_frames;
    if(!cfg){ cfg=1; const char* e=getenv("SWR_AO_DUMP"); const char* c= e? strchr(e,':') : NULL; if(c && sscanf(e,"%d-%d",&f0,&f1)==2) snprintf(pre,sizeof pre,"%s",c+1); else f1=-1; }
    if(g_frames>=f0 && g_frames<=f1){ u8* px=malloc((size_t)aw*ah);
      if(px){ glBindTexture(GL_TEXTURE_2D,g_ao.fin); glPixelStorei(GL_PACK_ALIGNMENT,1); glGetTexImage(GL_TEXTURE_2D,0,GL_RED,GL_UNSIGNED_BYTE,px); mb_reset();
        char fn[600]; snprintf(fn,sizeof fn,"%s%d.pgm",pre,g_frames); FILE* f=fopen(fn,"wb");
        if(f){ fprintf(f,"P5\n%u %u\n255\n",aw,ah); fwrite(px,1,(size_t)aw*ah,f); fclose(f); } free(px); } } }
  { /* test: SWR_AO_DUMP_Z=F:prefix writes the view distance (R32F, rows as GL stores them) as prefix<F>.f32 and the camera
       (bank 3: projection then view, 32 floats) as prefix<F>.txt */
    static int cfg, fz=-1; static char pre[512]; extern int g_frames;
    if(!cfg){ cfg=1; const char* e=getenv("SWR_AO_DUMP_Z"); const char* c= e? strchr(e,':') : NULL; if(c && sscanf(e,"%d",&fz)==1) snprintf(pre,sizeof pre,"%s",c+1); }
    if(g_frames==fz){ float* px=malloc((size_t)w*h*4);
      if(px){ glBindTexture(GL_TEXTURE_2D,g_ao.vz); glPixelStorei(GL_PACK_ALIGNMENT,4); glGetTexImage(GL_TEXTURE_2D,0,GL_RED,GL_FLOAT,px); mb_reset();
        char fn[600]; snprintf(fn,sizeof fn,"%s%d.f32",pre,g_frames); FILE* f=fopen(fn,"wb"); if(f){ fwrite(px,4,(size_t)w*h,f); fclose(f); }
        snprintf(fn,sizeof fn,"%s%d.txt",pre,g_frames); f=fopen(fn,"w");
        if(f){ u32 c=g_dmv.cur; fprintf(f,"%u %u %d\n",w,h,g_dmv.camok[c]); for(int i=0;i<32;i++) fprintf(f,"%.9g%c",g_dmv.cam[c][i],i%4==3? '\n' : ' ');
          fprintf(f,"proj %.9g %.9g %.9g %.9g\n",g_proj.p00,g_proj.p11,g_proj.a,g_proj.b); fclose(f); }
        free(px); } } }
  state_dirty(); g_fb_sig_ok=0; g_clip_mode=-1; g_pipe_on=0; mb_reset();
  t->wgen++; g_tmap_gen++;   /* copies made from it (rt_crop, rt_prefiltered) are remade */
  return 1; }

#include "ssgi/ssgi_glsl.h"
#include "ssgi/ssgi_gl.inc"
#include "ssr/ssr_glsl.h"
#include "ssr/ssr_gl.inc"
/* test: SWR_SCENE_DUMP=F0-F1:prefix writes the scene target after AO/TAA (before the game's post effects), tone-mapped,
   half size, as prefix<frame>.ppm; with SWR_SCENE_DUMP_PRE=1 also before TAA, as prefix pre<frame>.ppm */
static void scene_dump(Tex* t, u32 w, u32 h, const char* sfx){
  static int cfg, f0, f1; static char pre[512]; extern int g_frames;
  if(!cfg){ cfg=1; const char* e=getenv("SWR_SCENE_DUMP"); const char* c= e? strchr(e,':') : NULL; if(c && sscanf(e,"%d-%d",&f0,&f1)==2) snprintf(pre,sizeof pre,"%s",c+1); else f1=-1; }
  if(g_frames>=f0 && g_frames<=f1 && t->target==GL_TEXTURE_2D){ float* px=malloc((size_t)w*h*16);
    if(px){ glBindTexture(GL_TEXTURE_2D,t->id); glPixelStorei(GL_PACK_ALIGNMENT,4); glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_FLOAT,px); mb_reset();
      u32 ow=w/2, oh=h/2; u8* o=malloc((size_t)ow*oh*3);
      if(o){ for(u32 y=0;y<oh;y++) for(u32 x=0;x<ow;x++) for(int k=0;k<3;k++){ float s=0;
            for(int dy=0;dy<2;dy++) for(int dx=0;dx<2;dx++){ float v=px[(((size_t)(h-1-(y*2+dy)))*w+x*2+dx)*4+k]; if(v<0) v=0; s+=v/(1.f+v); }
            o[((size_t)y*ow+x)*3+k]=(u8)(s/4.f*255.f+0.5f); }
        char fn[600]; snprintf(fn,sizeof fn,"%s%s%d.ppm",pre,sfx,g_frames); FILE* f=fopen(fn,"wb");
        if(f){ fprintf(f,"P6\n%u %u\n255\n",ow,oh); fwrite(o,1,(size_t)ow*oh*3,f); fclose(f); } free(o); }
      free(px); } } }
/* the scene past the room's edges fades to black (roomfade.c; the same shader as snxvk shaders/room_fade.frag) */
static const char* RF_FS="#version 430 core\nuniform vec4 u[22]; layout(location=0) out vec4 o;\n"
  "vec2 pt(int s,int i){ vec4 v=u[s+i/2]; return (i&1)==0? v.xy : v.zw; }\n"
  "float dist(vec2 p,int s,int n){ float d=1e30; bool inside=false; vec2 b=pt(s,n-1);\n"
  "  for(int i=0;i<n;i++){ vec2 a=pt(s,i), e=b-a, w=p-a; w-=e*clamp(dot(w,e)/max(dot(e,e),1e-6),0.0,1.0); d=min(d,dot(w,w));\n"
  "    if((a.y>p.y)!=(b.y>p.y) && p.x<e.x*(p.y-a.y)/e.y+a.x) inside=!inside; b=a; }\n"
  "  return inside? 0.0 : sqrt(d); }\n"
  "float vis(vec2 p,int s,float n){ return 1.0-smoothstep(u[3].w,u[3].w+u[4].z,dist(p,s,int(n))); }\n"
  "void main(){ vec2 n=vec2(2.0*gl_FragCoord.x/u[5].x-1.0,1.0-2.0*gl_FragCoord.y/u[5].y); vec3 d=u[1].xyz+n.x*u[2].xyz+n.y*u[3].xyz; float a=0.0;\n"
  "  if(d.z<-1e-3){ vec2 p=u[0].xy-d.xy*(u[0].z/d.z); a=u[1].w*vis(p,6,u[4].x); if(u[2].w>0.0) a=max(a,u[2].w*vis(p,14,u[4].y)); }\n"
  "  vec2 m=smoothstep(u[5].zw,u[5].zw+0.12,abs(n)); a=max(a,1.0-max(m.x,m.y)); a=mix(1.0,a,u[0].w);\n"
  "  o= u[4].w>0.0? vec4(1.0,a,a,1.0) : vec4(vec3(a),1.0); }\n";
static void rf_pass(Tex* t, u32 w, u32 h){   /* w, h: the picture (the target can be wider) */
  static GLuint prog, vao, fbo; static GLint loc; RoomFadeU u;
  if(t->target!=GL_TEXTURE_2D || !roomfade_eval(g_dmv.camok[g_dmv.cur]? g_dmv.cam[g_dmv.cur] : NULL,w,h,&u)) return;
  if(!prog){ char err[512]; err[0]=0; GLuint a=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err), b= a? compile(GL_FRAGMENT_SHADER,RF_FS,err,sizeof err) : 0;
    prog= a&&b? link2(a,b,0) : 0; if(!prog){ g_rf_failed=1; LOG("room fade (OpenGL): program failed: off: %s\n",err); return; }
    loc=glGetUniformLocation(prog,"u"); glGenVertexArrays(1,&vao); glGenFramebuffers(1,&fbo); LOG("room fade (OpenGL): on\n"); }
  gp_mark("ours: room fade");
  glBindFramebuffer(GL_FRAMEBUFFER,fbo); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0);
  { GLenum b0=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b0); }
  glEnable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_FRAMEBUFFER_SRGB);
  glDisable(GL_POLYGON_OFFSET_FILL); glColorMaski(0,1,1,1,0); glViewportIndexedf(0,0,0,(float)w,(float)h);
  glEnablei(GL_BLEND,0); glBlendEquationSeparatei(0,GL_FUNC_ADD,GL_FUNC_ADD); glBlendFuncSeparatei(0,GL_ZERO,GL_SRC_COLOR,GL_ZERO,GL_ONE);
  glUseProgram(prog); glUniform4fv(loc,RF_VECS,&u.v[0][0]); glBindVertexArray(vao);
  for(int i=0;i<2;i++){ glScissor(u.rect[i][0],u.rect[i][1],u.rect[i][2],u.rect[i][3]); glDrawArrays(GL_TRIANGLES,0,3); }
  glDisable(GL_SCISSOR_TEST); glDisablei(GL_BLEND,0); glColorMaski(0,1,1,1,1); t->wgen++; g_tmap_gen++;
  state_dirty(); g_fb_sig_ok=0; g_clip_mode=-1; g_pipe_on=0; mb_reset(); }
static int dlg_eval(void){
  Tex* t=g_dlg.need; Tex* z=g_dlg.need_z; g_dlg.need=g_dlg.need_z=NULL;
  if(!t || !z) return 0;
  u32 w=RW(t), h=RH(t);
  if(reshade_gl_on()) rs_depth_copy(z,g_dlg.vis_w,g_dlg.vis_h);   /* ReShade stretches it over the picture */
  if(dlg_ao() && !g_taa.ao_done) ao_pass(t,z,w,h);   /* before TAA: its noise is resolved over frames (normally done at the opaque point) */
  if(dlg_gi()) gi_capture(t,w,h);
  if(dlg_ssr()) sr_capture(t,w,h);
  { static int sp=-1; if(sp<0) sp=getenv("SWR_SCENE_DUMP_PRE")!=NULL; if(sp) scene_dump(t,w,h,"pre"); }
  if(dlg_aa()){
    GLuint mv=dlg_mv_pass(z,w,h);
    if(dlg_dlss()) dlgl_queue(t->id,z->id,mv,z->f.ifmt,w,h,g_dmv.jit_used? g_dmv.jx : 0.0f,g_dmv.jit_used? g_dmv.jy : 0.0f,g_dlg.reset);
    else if(!taa_pass(t,mv,w,h,g_dlg.reset)) g_dmv.hold=60;   /* TAA failed: stop the jitter */
    g_dlg_wasreset=g_dlg.reset; g_dlg_evrc=g_dlg_rc;
    g_dlg.reset=0; t->wgen++; g_tmap_gen++; g_dlg.evals++; }
  if(dlg_rf()) rf_pass(t,g_dlg.vis_w,g_dlg.vis_h);
  g_dlg.evaluated=1;
  scene_dump(t,w,h,"");
  { static int said; if(!said){ said=1; LOG("scene point (OpenGL, %s): target %llx %ux%u, depth %llx\n",dlg_dlss()? "DLAA" : dlg_taa()? "TAA" : reshade_gl_on()? "ReShade depth" : dlg_rf()? "room fade" : "AO",
      (unsigned long long)t->gva,w,h,(unsigned long long)z->gva); } }
  return 1; }

/* TAA's jitter: half (+-0.25 px) at 1x, less above, none from 2x up. The extra pixels already smooth the edges there, and
   the jitter is what makes still edges shimmer. MEASURED, owner's save room, frame-to-frame change on a still wall and
   sharpness: 2.25x TAA off 0.002, full jitter 0.030, none 0.003; 1x TAA off 0.002 / 3.31, full jitter 0.053 / 2.94,
   half jitter with 1/40 for still pixels 0.040 / 3.08. DLAA keeps the full jitter. SWR_TAA_JAMP=x (tests) */
static float taa_jamp(void){ if(dlg_dlss()) return 1.f;
  static float e=-2.f; if(e<-1.5f){ const char* s=getenv("SWR_TAA_JAMP"); e= s? (float)atof(s) : -1.f; }
  float s=g_scale*g_lo; return e>=0.f? e : s>=2.f? 0.f : s<=1.f? 0.5f : 0.5f*(2.f-s); }

/* each present */
static void dlg_frame(void){
  sr_frame(); gi_frame();   /* also while they are off: switched on again they start afresh */
  if(!dlg_on()) return;
  if(dlg_dlss()){ static int started; if(!started){ started=1; dlgl_queue(0,0,0,0,0,0,0.0f,0.0f,0); } }   /* NGX up now, not at the first DLAA frame */
  if(g_dlg.small_seen && g_dlg.frame_best){ g_dlg.missing=0;
    if(g_dlg.frame_best==g_dlg.stable){ g_dlg.streak=0;
      if(g_dlg.frame_best_z && g_dlg.frame_best_z!=g_dlg.stable_z){   /* same colour target, another depth: follow it (AO/motion read it) */
        static int n; if(n++<4) LOG("scene point (OpenGL): depth %llx -> %llx\n",(unsigned long long)g_dlg.stable_z,(unsigned long long)g_dlg.frame_best_z);
        g_dlg.stable_z=g_dlg.frame_best_z; g_dlg.reset=1; } }
    else if(!g_dlg.stable || ++g_dlg.streak>=30){ g_dlg.stable=g_dlg.frame_best; g_dlg.stable_z=g_dlg.frame_best_z; g_dlg.streak=0; g_dlg.reset=1; } }
  else if(++g_dlg.missing>=30) g_dlg.stable=0;
  g_dlg.chosen=g_dlg.stable; g_dlg.chosen_z=g_dlg.stable_z;
  g_dmv.cur^=1; g_dmv.nrec[g_dmv.cur]=0; g_dmv.used[g_dmv.cur]=0; dc_clear(&g_copies,g_dmv.cur); g_dmv.camok[g_dmv.cur]=0;
  { u32 i=(g_dmv.jframe++%8)+1; float a=taa_jamp(); g_dmv.jx=(halton(i,2)-0.5f)*a; g_dmv.jy=(halton(i,3)-0.5f)*a; }
  if(g_dmv.jit_used && !g_dlg.evaluated){ g_dmv.hold=60; g_dmv.misses++; } else if(g_dmv.hold) g_dmv.hold--;   /* jittered without DLSS: that frame shook */
  if(sp_trace()){ extern int g_frames; LOG("scenept: frame %d end: evaluated %d hold %d jit_used %d reads %u\n",g_frames,g_dlg.evaluated,g_dmv.hold,g_dmv.jit_used,g_dlg_rc); }
  { static int on=-1, n; if(on<0) on=getenv("SWR_TRACE_TAA")!=NULL; extern int g_frames;
    if(on && n<400 && g_dlg.stable && (!g_dlg.evaluated || g_dlg_wasreset || g_dlg_post || (g_dlg.frame_best && g_dlg.frame_best!=g_dlg.stable))){ n++;
      LOG("taa trace: frame %d evaluated %d reset %d post-writes %u at read %u of %u best %llx stable %llx hold %d\n",g_frames,g_dlg.evaluated,g_dlg_wasreset,g_dlg_post,
          g_dlg_evrc,g_dlg_rc,(unsigned long long)g_dlg.frame_best,(unsigned long long)g_dlg.stable,g_dmv.hold); } }
  g_dlg_post=0; g_dlg_wasreset=0; g_taa.ao_done=0; g_dlg.amb=NULL; g_dlg.amb_seen=0;
  g_dlg_rc=0;
  g_dmv.jit_ok= dlg_aa() && g_dlg.evaluated && !g_dmv.hold; g_dmv.jit_used=0; g_dlg.evaluated=0;
  g_dlg.nwritten=g_dlg.nreads=0; g_dlg.cand=g_dlg.cand_z=0; g_dlg.frame_best=g_dlg.frame_best_z=0;
  g_dlg.small_seen=0; g_dlg.done=0; g_dlg.last_rt0=NULL; }

/* Resolution scale, downsampling and small-buffer passes: the game shrinks the scene for its bloom and glow with a few taps per
   output pixel, placed for the guest resolution. At 4x those taps meet 1 rendered pixel in 16, so small bright things
   (sparks, lamps) came out as dotted grids of glow and the lighting looked wrong (MEASURED 2026-10-22: light-res4 vs
   res1/res2). A filtered read of a scaled render target by a draw at least 2x smaller (guest sizes) gets a copy of the
   target box-averaged by 2^lv (a mip chain, read from level lv), so its taps see the averages they do at 1x. Other
   scales (1.85x: the dots came back, owner's Deck 2026-11-01) go on from that level to a copy of the guest size with a
   linear blit, at most 2:1. SWR_NO_RT_PREFILTER=1 turns it off */
static u64 st_prefilter;
static int g_pf_blit;   /* a blit used the framebuffers and the scissor: bind_textures' caller sets its draw's state again */
static GLuint rt_prefiltered_(Tex* t);
static GLuint rt_prefiltered(Tex* t){   /* GPU profile: its copies and blits as their own pass, then the game's pass again */
  if(!gp_on()) return rt_prefiltered_(t);
  gp_mark("ours: light filter (prefilter)"); GLuint r=rt_prefiltered_(t); gp_mark_rt(); return r; }
static GLuint rt_prefiltered_(Tex* t){
  float sc= t->lo? g_scale*g_lo : g_scale;
  int lv=0; for(float k=2.0f; k<=sc+0.01f; k*=2.0f) lv++;
  int frac= sc>(float)(1<<lv)*1.01f;
  if(!lv && !frac) return 0;
  u32 W=RW(t), H=RH(t);
  if(!lv){ if(!t->pre1 || t->pre1_wgen!=t->wgen || t->pre1_scale!=sc) goto to_guest_size; return t->pre1; }
  if(!t->pre || t->pre_lv!=lv || t->pre_w!=W || t->pre_h!=H){
    if(t->pre) glDeleteTextures(1,&t->pre);
    glGenTextures(1,&t->pre); glBindTexture(GL_TEXTURE_2D,t->pre); glTexStorage2D(GL_TEXTURE_2D,lv+1,t->f.ifmt,W,H);
    t->pre_lv=lv; t->pre_w=W; t->pre_h=H; t->pre_wgen=~0u; }
  if(t->pre_wgen!=t->wgen){
    glCopyImageSubData(t->id,GL_TEXTURE_2D,0,0,0,0,t->pre,GL_TEXTURE_2D,0,0,0,0,(GLsizei)W,(GLsizei)H,1);
    glBindTexture(GL_TEXTURE_2D,t->pre); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_BASE_LEVEL,0); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,lv);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_BASE_LEVEL,lv);   /* every read lands on the averaged level */
    t->pre_wgen=t->wgen; st_prefilter++; }
  if(!frac) return t->pre;
  if(t->pre1 && t->pre1_wgen==t->wgen && t->pre1_scale==sc) return t->pre1;
to_guest_size:
  if(!t->pre1){ glGenTextures(1,&t->pre1); glBindTexture(GL_TEXTURE_2D,t->pre1); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,t->w,t->h); }
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,lv? t->pre : t->id,lv); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->pre1,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  { GLint sw=(GLint)(W>>lv), sh=(GLint)(H>>lv); glBlitFramebuffer(0,0,sw? sw:1,sh? sh:1,0,0,(GLint)t->w,(GLint)t->h,GL_COLOR_BUFFER_BIT,GL_LINEAR); }
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo);
  t->pre1_wgen=t->wgen; t->pre1_scale=sc; g_pf_blit=1; st_prefilter++;
  return t->pre1; }
static int downsample_read(const Tex* t, const ShTex* st){
  static int off=-1; if(off<0) off=getenv("SWR_NO_RT_PREFILTER")!=NULL;
  if(off || !t || (t->lo? g_scale*g_lo : g_scale)<1.01f || !t->is_rt || t->target!=GL_TEXTURE_2D || t->f.depth || t->f.is_int || st->fetch_only || st->type!=1 || st->array || st->shadow) return 0;
  const Tex* o=g_rt[0]; if(!o || o==t) return 0;
  if(t->w>=2*o->w && t->h>=2*o->h) return 1;   /* shrinking it (the scene into the glow chain) */
  /* a small buffer (the glow chain: 320x180 in Dread) blurred in place or spread over the screen: its taps are a
     guest texel apart, which at 4x skipped 3 texels in 4 and left a grid every 20 pixels (MEASURED: light4-fix
     profile). Glow is soft by nature, so the averaged copy loses nothing */
  return !t->lo && rt_sf(t->w,t->h)==g_scale && t->w<=480 && t->h<=270; }   /* only with SWR_SCALE_SMALL_RT=1: otherwise such a target is at its own size */

/* Bloom and lens flares, High ([Graphics] bloom_quality=1): the glow chain stays at the game's own size (its blur, so
   its softness, is the game's), and where a glow target is spread over a bigger target (the scene at the resolution
   scale) the draw reads a copy upsampled to that target's real pixels with a Catmull-Rom cubic (it passes through the
   texels, so the glow keeps the game's strength; kept within the 4 nearest texels, no ringing) instead of one bilinear
   tap: no blocky steps at 2x and above. Only the final spread over a full-size target: the glow chain's own steps stay
   the game's. Remade only when the glow target was written. Both renderers (Native Vulkan: snxvk texture.c
   vk_rt_upsampled) */
static GLuint g_up_prog, g_up_vao, g_up_fbo, g_up_samp; static GLint g_up_loc; static int g_up_drawn, g_up_failed; static u64 st_upsample;
static const char* UP_FS="#version 430 core\nlayout(binding=0) uniform sampler2D t; uniform vec4 info; out vec4 o;\n"
  "void main(){ ivec2 sz=textureSize(t,0); vec2 p=gl_FragCoord.xy*info.zw*vec2(sz)-0.5; vec2 fi=floor(p), f=p-fi; ivec2 i=ivec2(fi);\n"
  "  vec2 w[4]; w[0]=f*(-0.5+f*(1.0-0.5*f)); w[1]=1.0+f*f*(-2.5+1.5*f); w[2]=f*(0.5+f*(2.0-1.5*f)); w[3]=f*f*(-0.5+0.5*f);\n"
  "  vec4 c=vec4(0.0), lo=vec4(1e30), hi=vec4(-1e30);\n"
  "  for(int y=0;y<4;y++) for(int x=0;x<4;x++){ vec4 s=texelFetch(t,clamp(i+ivec2(x-1,y-1),ivec2(0),sz-1),0); c+=w[x].x*w[y].y*s;\n"
  "    if(x>=1&&x<=2&&y>=1&&y<=2){ lo=min(lo,s); hi=max(hi,s); } }\n"
  "  o=clamp(c,lo,hi); }\n";
/* bloom_quality=2: no bloom. A full-size pass that reads one of the game's small glow buffers (at most 480x270,
   16:9, 40 pixels wide or more: not a luminance or exposure buffer) gets a black texture, so no glow is added */
static int bloom_off_read(const Tex* t, const ShTex* st){
  if(g_opt_bloom_hq!=2 || !t || !t->is_rt || t->target!=GL_TEXTURE_2D || t->f.depth || t->f.is_int || st->fetch_only ||
     st->type!=1 || st->array || st->shadow || t->w>480 || t->h>270 || t->w<40) return 0;
  int d=(int)(t->w*9)-(int)(t->h*16); if(d<0) d=-d; if(d>(int)t->w) return 0;
  const Tex* o=g_rt[0]; return o && o!=t && o->w>480 && o->h>270; }
static int upsample_read(const Tex* t, const ShTex* st, u32* W, u32* H){
  if(g_opt_bloom_hq!=1 || g_up_failed || g_scale<1.01f || !t || !t->is_rt || t->target!=GL_TEXTURE_2D || t->f.depth || t->f.is_int || st->fetch_only ||
     st->type!=1 || st->array || st->shadow || t->w>480 || t->h>270 || RW(t)!=t->w) return 0;
  const Tex* o=g_rt[0]; if(!o || o==t || o->w<=480 || o->h<=270) return 0;   /* only the final spread over a full-size target: the glow chain's own steps stay the game's */
  u32 ow=RW(o), oh=RH(o); if(ow<t->w*3/2 || oh<t->h*3/2) return 0;   /* only where it is magnified */
  if(ow>8192) ow=8192; if(oh>8192) oh=8192; *W=ow; *H=oh; return 1; }
static GLuint rt_upsampled(Tex* t, u32 W, u32 H){
  if(!g_up_prog){
    char err[1024]; err[0]=0; GLuint a=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err), b= a? compile(GL_FRAGMENT_SHADER,UP_FS,err,sizeof err) : 0;
    g_up_prog= a&&b? link2(a,b,0) : 0;
    if(!g_up_prog){ g_up_failed=1; LOG("bloom (OpenGL): upsample program failed, off: %s\n",err); return 0; }
    g_up_loc=glGetUniformLocation(g_up_prog,"info"); glGenVertexArrays(1,&g_up_vao); glGenFramebuffers(1,&g_up_fbo);
    glGenSamplers(1,&g_up_samp); glSamplerParameteri(g_up_samp,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glSamplerParameteri(g_up_samp,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glSamplerParameteri(g_up_samp,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glSamplerParameteri(g_up_samp,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    LOG("bloom (OpenGL): glow upsampled with a cubic B-spline\n"); }
  if(!t->up || t->up_w!=W || t->up_h!=H){
    if(t->up) glDeleteTextures(1,&t->up);
    glGenTextures(1,&t->up); glBindTexture(GL_TEXTURE_2D,t->up); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,(GLsizei)W,(GLsizei)H);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    t->up_w=W; t->up_h=H; t->up_wgen=~0u; }
  if(t->up_wgen==t->wgen) return t->up;
  if(gp_on()) gp_mark("ours: bloom upsample");
  glBindFramebuffer(GL_FRAMEBUFFER,g_up_fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0);
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->up,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisablei(GL_BLEND,0); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST);
  glDisable(GL_FRAMEBUFFER_SRGB); glDisable(GL_POLYGON_OFFSET_FILL); glColorMaski(0,1,1,1,1); glViewportIndexedf(0,0,0,(float)W,(float)H);
  glUseProgram(g_up_prog); glBindVertexArray(g_up_vao);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,t->id); glBindSampler(0,g_up_samp);
  { float in[4]={1.0f/(float)t->w,1.0f/(float)t->h,1.0f/(float)W,1.0f/(float)H}; glUniform4fv(g_up_loc,1,in); }
  glDrawArrays(GL_TRIANGLES,0,3);
  glBindSampler(0,0); glBindFramebuffer(GL_FRAMEBUFFER,g_fbo);
  t->up_wgen=t->wgen; g_up_drawn=1; st_upsample++;
  if(gp_on()) gp_mark_rt();
  return t->up; }

static void bind_textures(GpuChannel* ch, int stage, Sh* s){
  u32* r=ch->r3d; u32 tcb=r[0x982];
  u64 tic_base=((u64)r[0x55D]<<32)|r[0x55E], tsc_base=((u64)r[0x557]<<32)|r[0x558];
  int mb= p_bt!=NULL, slot=(stage==0? 0 : stage==4? 1 : 2), nt=s->si.ntex; if(nt>32) nt=32;
  GLuint tids[32], sids[32];
  for(int i=0;i<nt;i++){ ShTex* st=&s->si.tex[i];
    u32 handle=sh_tex_handle(stage,tcb,st);
    u32 tic_id=handle&0xFFFFF, tsc_id=(handle>>20)&0xFFF;
    u32 tic[8], tsc[8]; gmem_read(tic_base+tic_id*32ull,tic,32); gmem_read(tsc_base+tsc_id*32ull,tsc,32);
    Tex* t=tex_from_tic(tic);
    int unit=(stage==0? 0 : stage==4? 1 : 2)*(g_gles? 16 : 32)+i; if(!mb) glActiveTexture(GL_TEXTURE0+unit);
    /* the shader's sampler type wins */
    GLenum want= st->type==2? GL_TEXTURE_3D : st->type==3? (st->array? GL_TEXTURE_CUBE_MAP_ARRAY : GL_TEXTURE_CUBE_MAP) : st->array? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
    tids[i]=0;
    if(t && t->target==want && !(want==GL_TEXTURE_3D && t->zero3d && !t->is_rt)){ if(t->is_rt){ dlg_read(t); hdg_read(t); mir_read(t); if(t->lo) g_fsr.flags|=1; } GLuint use=t->id;
      if(want==GL_TEXTURE_2D && downsample_read(t,st)){ GLuint pf=rt_prefiltered(t); if(pf) use=pf; }
      else if(want==GL_TEXTURE_2D && bloom_off_read(t,st)){ GLuint z=null_tex(GL_TEXTURE_2D); if(z) use=z; }
      else if(want==GL_TEXTURE_2D){ u32 uw, uh; if(upsample_read(t,st,&uw,&uh)){ GLuint u=rt_upsampled(t,uw,uh); if(u) use=u; } }
      { static int dbg=-1; if(dbg<0) dbg=getenv("SWR_PREFILTER_DEBUG")!=NULL;
        if(dbg && t->is_rt && g_rt[0] && g_rt[0]!=t && (t->w>g_rt[0]->w || t->h>g_rt[0]->h)){ static u64 seen[64]; static int ns; u64 k=((u64)t->w<<48)^((u64)t->h<<32)^((u64)g_rt[0]->w<<16)^g_rt[0]->h^((u64)st->fetch_only<<63)^((u64)stage<<60);
          int f=0; for(int q=0;q<ns;q++) if(seen[q]==k) f=1;
          if(!f && ns<64){ seen[ns++]=k; LOG("prefilter: stage %d reads rt %ux%u fmt %x into %ux%u: fetch_only %d type %d array %d shadow %d int %d -> %s\n",stage,t->w,t->h,t->f.ifmt,g_rt[0]->w,g_rt[0]->h,st->fetch_only,st->type,st->array,st->shadow,t->f.is_int,use!=t->id? "PREFILTERED" : "as is"); } } }
      if(mb) tids[i]=use; else glBindTexture(want,use); if(t->is_rt) st_tex_rt++; else st_tex_ok++;
      if(want==GL_TEXTURE_3D){ static u64 seen3[16]; static int n3; int k=0; for(;k<n3;k++) if(seen3[k]==t->gva) break;
        if(k==n3 && n3<16){ seen3[n3++]=t->gva; LOG("gpu: 3D texture %ux%ux%u at %llx %s\n",t->w,t->h,t->d,(unsigned long long)t->gva,t->is_rt? "rendered by the GPU (3D render target)" : "read from memory (has data)"); } } }
    else if(want==GL_TEXTURE_3D){ /* 3D LUT with no data (its writer isn't emulated yet): hand out a neutral table instead of black */
      /* identity table at the LUT's size. an sRGB->linear curve is the theoretically right thing for float
         LUTs but compared to real hw it came out much too dark; identity is close. SWR_LUT_LINEAR=1 for the curve */
      int lin_out= 0;
      static int force_lin=-1; if(force_lin<0) force_lin=getenv("SWR_LUT_LINEAR")!=NULL;
      if(force_lin && t && (t->f.ifmt==g_e0 || t->f.ifmt==GL_RGBA16F || t->f.ifmt==GL_RGBA32F)) lin_out=1;
      /* must match the LUT's real size: the shader samples texel centers (c*(N-1)+0.5)/N, so a 32^3 read as 8^3
         lifts black to ~6% gray */
      int NN= t && t->w>=2 && t->w<=64 && t->w==t->h && t->d==t->w? (int)t->w : 32;
      static GLuint lut_tex[65][2]; GLuint* lt=&lut_tex[NN][lin_out];
      if(!*lt){ const int N=NN; float* px=malloc((size_t)N*N*N*4*4);
        for(int z=0;z<N;z++) for(int y=0;y<N;y++) for(int x=0;x<N;x++){ float* q=px+((size_t)(z*N+y)*N+x)*4; int c3[3]={x,y,z};
          for(int k=0;k<3;k++){ float v=(float)c3[k]/(float)(N-1); if(lin_out) v= v<=0.04045f? v/12.92f : powf((v+0.055f)/1.055f,2.4f); q[k]=v; } q[3]=1.f; }
        glGenTextures(1,lt); glBindTexture(GL_TEXTURE_3D,*lt); glTexStorage3D(GL_TEXTURE_3D,1,GL_RGBA16F,N,N,N); glTexParameteri(GL_TEXTURE_3D,GL_TEXTURE_MAX_LEVEL,0);
        glPixelStorei(GL_UNPACK_ALIGNMENT,1); glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
        glTexSubImage3D(GL_TEXTURE_3D,0,0,0,0,N,N,N,GL_RGBA,GL_FLOAT,px); free(px); }
      if(mb) tids[i]=*lt; else glBindTexture(GL_TEXTURE_3D,*lt); st_tex_mismatch++;
      { static u64 seenz[8]; static int nz; int k=0; u64 g= t? t->gva : 0; for(;k<nz;k++) if(seenz[k]==g) break;
        if(k==nz && nz<8){ seenz[nz++]=g; LOG("gpu: 3D texture (color LUT) %ux%ux%u at %llx (fmt %x) has no data: using a %s LUT (SWR_LUT_LINEAR=1: sRGB->linear)\n",
            t? t->w:0,t? t->h:0,t? t->d:0,(unsigned long long)g,t? t->fkey:0,lin_out? "neutral sRGB->linear" : "identity"); } } }
    else if(t && tex_view(t,want)){ GLuint v=t->view; if(mb) tids[i]=v; else glBindTexture(want,v); }
    else if(!t && null_tex(want)){ GLuint z=null_tex(want); if(mb) tids[i]=z; else glBindTexture(want,z); st_tex_null++; }
    else { if(!mb) glBindTexture(want,0); if(!t) st_tex_null++; else { st_tex_mismatch++;
        static int said; if(said<6){ said++; LOG("gpu: texture %ux%ux%u TIC type %u does not match the shader sampler (wants %x, has %x)\n",t->w,t->h,t->d,(tic[4]>>23)&0xF,want,t->target); } } }
    /* sRGB storage read through a non-sRGB TIC returns raw values on hw */
    /* sRGB storage read through a non-sRGB TIC returns raw values on hw. in GL the sampler's SRGB_DECODE wins
       over the texture's, so it's a sampler flag (tsc[7] bit 31) */
    int srgb_raw= t && t->f.ifmt==GL_SRGB8_ALPHA8 && !((tic[4]>>22)&1);
    /* compare mode from the shader's sampler type; a non-shadow sampler with compare on reads 0 in GL */
    if(st->shadow){ if(!((tsc[0]>>9)&1)){ tsc[0]|=1u<<9; tsc[0]=(tsc[0]&~(7u<<10))|(3u<<10); } } else tsc[0]&=~(1u<<9);
    if(t && t->f.is_int) tsc[1]=(tsc[1]&~0xF3u)|0x51u;   /* int textures must be NEAREST, LINEAR makes them incomplete */
    if(srgb_raw) tsc[7]|=0x80000000u;
    if(mb) sids[i]=sampler_get(tsc); else glBindSampler(unit,sampler_get(tsc));
    /* TIC swizzle */
    if(t && want==GL_TEXTURE_CUBE_MAP && trace_cube()){ static u64 seen[64]; static int ns; int k=0; u64 key=t->gva^((u64)i<<56)^((u64)st->cbuf_off<<40); for(;k<ns&&seen[k]!=key;k++);
      if(k==ns && ns<64){ seen[ns++]=key; LOG("cube bind: tic7 %08x slot %d cbuf off %u gva %llx\n",tic[7],i,(unsigned)st->cbuf_off,(unsigned long long)t->gva); LOG("cube: gva %llx %ux%u levels %u tic0 %08x fmt %02x swz %u%u%u%u target %x want %x view %u is_rt %d bh %u bl %d tic3 %08x\n",(unsigned long long)t->gva,t->w,t->h,t->levels,tic[0],tic[0]&0x7F,(tic[0]>>19)&7,(tic[0]>>22)&7,(tic[0]>>25)&7,(tic[0]>>28)&7,t->target,want,t->view,t->is_rt,t->bh,t->bl,tic[3]); }
      { static long at=-2; static u64 dn[8]; static int nd; extern int g_frames; if(at==-2){ const char* e=getenv("SWR_GL_CUBE_DUMP_AT"); at= e? atol(e) : -1; }   /* test: level 0 faces decoded, RGBA32F */
        int k2=0; for(;k2<nd&&dn[k2]!=t->gva;k2++);
        if(at>=0 && g_frames>=at && k2==nd && nd<8 && t->target==GL_TEXTURE_CUBE_MAP){ dn[nd++]=t->gva; size_t fs=(size_t)t->w*t->h*16; float* px=malloc(fs*6);
          glBindTexture(GL_TEXTURE_CUBE_MAP,t->id); glPixelStorei(GL_PACK_ALIGNMENT,4);
          for(int fc=0;fc<6;fc++) glGetTexImage(GL_TEXTURE_CUBE_MAP_POSITIVE_X+fc,0,GL_RGBA,GL_FLOAT,(u8*)px+fc*fs);
          path_mkdir(SP_LOGS,"captures"); char fp[400]; snprintf(fp,sizeof fp,"%scaptures/cube_%llx_%ux%u_gldec.bin",path_cwd(SP_LOGS),(unsigned long long)t->gva,t->w,t->h); FILE* fo=fopen(fp,"wb"); if(fo){ fwrite(px,1,fs*6,fo); fclose(fo); } free(px); } } }
    if(t && (t->target==want || (t->view && t->view_target==want))){ static const GLint sw[8]={GL_ZERO,GL_ZERO,GL_RED,GL_GREEN,GL_BLUE,GL_ALPHA,GL_ONE,GL_ONE};
      GLint m[4]={sw[(tic[0]>>19)&7],sw[(tic[0]>>22)&7],sw[(tic[0]>>25)&7],sw[(tic[0]>>28)&7]};
      /* RTs: only apply swizzles with constant 0/1 (e.g. an R8 HUD mask read as 1,1,1,R). pure reorders are
         left alone since the RT format already has the host order */
      /* RTs: the TIC swizzle is in memory component order but the GL texture is in logical order, so only RTs
         stored BGRA (A8R8G8B8 / X8R8G8B8) need R/B swapped. SMO reads its light buffer as GBAR and R8 masks as RRRR */
      if(t->is_rt && !getenv_cached_rtswz()){ u32 rf=t->fkey&0xFF; int bgra= rf==0xCF || rf==0xD0 || rf==0xE6 || rf==0xE7;
        if(bgra) for(int k=0;k<4;k++){ if(m[k]==GL_RED) m[k]=GL_BLUE; else if(m[k]==GL_BLUE) m[k]=GL_RED; } }
      else if(t->is_rt){ int hc=0; for(int k=0;k<4;k++) if(m[k]==GL_ZERO||m[k]==GL_ONE) hc=1;
        if(!hc){ m[0]=GL_RED; m[1]=GL_GREEN; m[2]=GL_BLUE; m[3]=GL_ALPHA; } }
      if(t->f.depth){ m[0]=GL_RED; m[1]=GL_RED; m[2]=GL_RED; m[3]=GL_RED; }
      int isv= t->target!=want; GLint* cur= isv? t->vswz : t->swz; GLuint tid= isv? t->view : t->id;
      if(memcmp(cur,m,sizeof m)){ memcpy(cur,m,sizeof m); if(mb) glBindTexture(want,tid); /* use the scratch unit */ else glBindTexture(want,tid); glTexParameteriv(want,GL_TEXTURE_SWIZZLE_RGBA,m); } }
  }
  if(mb && nt>0){ int base=slot*32;
    if(g_tb_ok[slot] && g_tb_n[slot]==nt && !memcmp(g_tb_last[slot],tids,(size_t)nt*4) && !memcmp(g_sb_last[slot],sids,(size_t)nt*4)){ st_tb_skip++; return; }
    if(!g_tb_ok[slot] || g_tb_n[slot]!=nt || memcmp(g_tb_last[slot],tids,(size_t)nt*4)) p_bt(base,nt,tids);
    if(!g_tb_ok[slot] || g_tb_n[slot]!=nt || memcmp(g_sb_last[slot],sids,(size_t)nt*4)) p_bs(base,nt,sids);
    memcpy(g_tb_last[slot],tids,(size_t)nt*4); memcpy(g_sb_last[slot],sids,(size_t)nt*4); g_tb_n[slot]=nt; g_tb_ok[slot]=1; } }

static u8* g_stage_buf; static size_t g_stage_cap;
/* buffer cache keyed by guest range, validated once per submit */
u32 g_submit_epoch;
typedef struct VbC { u64 start, len, hash, cpu, write_gen; u32 epoch, used; GLuint id; struct VbC* next; u32 stable, chk_epoch; int dirty; u32 csseen; u64 shash; u32 schk; int ar; u32 off;   /* ar: block of the arena (vb_arena.h) + 1, off: place in it */
  u64 imax_hash; u32 imax, imax_rs; u8 imax_ok; } VbC;
/* 64K blocks (by gpu va, hashed) that got compute output, with a generation. a cached buffer on one of them
   gets reread. avoids walking the whole cache on every compute result */
static u32 g_csblk[65536], g_csgen;

static int cs_blk_dirty(u64 a, u64 n, u32 seen){ if(g_csgen==seen) return 0; for(u64 b=a>>16, e=(a+n-1)>>16; b<=e; b++) if(g_csblk[b&0xFFFF]>seen) return 1; return 0; }
static VbC* vbc[2048];
/* write-watch generation per 64K block; untouched ranges skip the reread/hash */
static u32* g_cgen; static int g_ww=-1; static u64 st_ww_skip; static int g_va_inval;
static void ww_touch(u64 cpu);

static void ww_mark(u64 off){ if(off<AS_SIZE) g_cgen[off>>16]=g_submit_epoch; }

static void ww_poll(void){
  if(!g_ww) return;
  if(g_ww<0){ g_ww= g_ww_ok? 1 : 0; if(g_ww){ g_cgen=calloc((size_t)(AS_SIZE>>16),4); if(!g_cgen) g_ww=0; else { extern void (*g_ww_touch)(u64); g_ww_touch=ww_touch; } } if(!g_ww) return; LOG("gpu: write tracking active (unchanged buffers are not re-read)\n"); }
  if(plat_ww_collect(g_mem,AS_SIZE,ww_mark)){ g_ww=0; LOG("gpu: write watch not available\n"); } }

static void ww_touch(u64 cpu){ if(g_cgen && cpu<AS_SIZE) g_cgen[cpu>>16]=g_submit_epoch+1; }

static int ww_dirty(u64 ga, u64 len, u32 since){
  for(u64 c=ga>>16, e=(ga+len-1)>>16; c<=e; c++) if(g_cgen[c]>since) return 1;
  return 0; }
void cs_mem_need(u64 a, u64 n); extern volatile int g_cs_any;

/* cheap check for big ranges: first/last 64 bytes + 62 spread out 32-byte blocks (~2K read). good at catching
   a new level loaded over old data, not small edits; the full check handles those */
static u64 sample_hash(u64 gva, u64 len){
  u8 tmp[2048+128]; u32 n=0;
  if(len<=sizeof tmp){ gmem_read(gva,tmp,len); return fast_hash(tmp,len,7); }
  gmem_read(gva,tmp,64); n=64; gmem_read(gva+len-64,tmp+n,64); n+=64;
  u64 step=(len-32)/62; for(int i=0;i<62;i++){ gmem_read(gva+(u64)i*step,tmp+n,32); n+=32; }
  return fast_hash(tmp,n,7); }
static int g_nosample=-1;
/* range fully inside a compute result that hasn't landed in guest memory yet: copy GPU->GPU instead of
   waiting, reading back and reuploading (SMO particles hit this every frame) */
static int cs_gpu_src(u64 a, u64 n, GLuint* buf, u32* off);
static u64 st_cs_gpucopy, st_cs_sync, st_cs_sync_ns;

/* the highest vertex an indexed draw reads (primitive restart values skipped); ~0u = unknown. Cached in the index
   range's buffer entry while its contents (hash) stay the same, so static meshes are scanned once */
static u32 index_max(VbC* e, u64 ia, u32 count, u32 isz, u32 restart){
  if(!e) return ~0u;
  if(e->imax_ok && e->imax_hash==e->hash && e->imax_rs==restart) return e->imax;
  u8* ip=gmem_ptr(ia,(u64)count*isz); if(!ip) return ~0u;
  u32 mx=0;   /* restart: the primitive restart index when restart is on (that value isn't a vertex), else ~0u */
  if(isz==1){ for(u32 k=0;k<count;k++) if(ip[k]>mx && ip[k]!=restart) mx=ip[k]; }
  else if(isz==2){ const u16* q=(const u16*)ip; for(u32 k=0;k<count;k++) if(q[k]>mx && q[k]!=restart) mx=q[k]; }
  else { const u32* q=(const u32*)ip; for(u32 k=0;k<count;k++) if(q[k]>mx && q[k]!=restart) mx=q[k]; }
  e->imax=mx; e->imax_hash=e->hash; e->imax_rs=restart; e->imax_ok=1; return mx; }
static int g_vb_full=-1;   /* SWR_VB_FULL_RANGE=1: upload the vertex buffers' whole declared range (the old way) */

/* SWR_TRACE_VB=1 (diagnostic): every 5 s, the vertex buffers that cost the most: declared range, bytes hashed and
   uploaded, draws, and the highest byte the draws actually read (from first/count, instances, or the indices) */
typedef struct { u64 start, len, hashed, up, need, draws, idraws; u32 stride; } VbTr;
static VbTr g_vbt[256]; static int g_vbt_on=-1;
static VbTr* vbt_get(u64 start, u64 len){
  for(int i=0;i<256;i++){ VbTr* t=&g_vbt[i]; if(t->start==start && t->len==len) return t; if(!t->len){ t->start=start; t->len=len; return t; } }
  return NULL; }
static void vbt_report(void){
  static u64 last; u64 now=plat_ns(); if(now-last<5000000000ull) return; last=now;
  for(int n=0;n<6;n++){ int best=-1; for(int i=0;i<256;i++) if(g_vbt[i].len && g_vbt[i].hashed && (best<0 || g_vbt[i].hashed>g_vbt[best].hashed)) best=i;
    if(best<0) break; VbTr* t=&g_vbt[best];
    LOG("vb trace: %llx len %llu KB stride %u: hashed %.1f MB, uploaded %.1f MB, %llu draws (%llu indexed), reads up to %llu KB\n",(unsigned long long)t->start,
        (unsigned long long)(t->len>>10),t->stride,t->hashed/1048576.0,t->up/1048576.0,(unsigned long long)t->draws,(unsigned long long)t->idraws,(unsigned long long)(t->need>>10));
    t->hashed=0; }
  memset(g_vbt,0,sizeof g_vbt); }

#include "vb_arena.h"
static VbC* g_vbc_last;   /* the entry buf_cached used last, NULL when the data came from a compute result on the GPU */
static GLuint buf_cached_(GLenum target, u64 start, u64 len);
static GLuint buf_cached(GLenum target, u64 start, u64 len){ g_vbc_last=NULL; return buf_cached_(target,start,len); }
/* an entry leaves the arena: its contents change, or it is used as something else than vertices */
static void vb_own(VbC* e){ if(e->ar){ va_drop(e->ar-1); e->ar=0; e->off=0; e->id=0; glGenBuffers(1,&e->id); e->hash=~e->hash; e->epoch=0; e->chk_epoch=g_submit_epoch-100000u; e->stable=0; } }
static GLuint buf_cached_(GLenum target, u64 start, u64 len){
  if(g_cs_any){ GLuint sb; u32 so;
    if(cs_gpu_src(start,len,&sb,&so)){
      u32 k=(u32)((start>>6)^(start>>20)^len)&2047;
      VbC* e=vbc[k]; for(;e;e=e->next) if(e->start==start && e->len==len) break;
      if(!e){ e=calloc(1,sizeof *e); e->start=start; e->len=len; glGenBuffers(1,&e->id); e->next=vbc[k]; vbc[k]=e; }
      vb_own(e);
      glBindBuffer(GL_COPY_WRITE_BUFFER,e->id); glBufferData(GL_COPY_WRITE_BUFFER,(GLsizeiptr)len,NULL,GL_STATIC_DRAW);
      glBindBuffer(GL_COPY_READ_BUFFER,sb); glCopyBufferSubData(GL_COPY_READ_BUFFER,GL_COPY_WRITE_BUFFER,so,0,(GLsizeiptr)len);
      /* the CPU-side copy lands later (cs_apply marks the block); the reread then finds identical data */
      e->hash=~0ull; e->stable=0; e->epoch=g_submit_epoch; e->chk_epoch=g_submit_epoch; e->csseen=g_csgen; e->cpu=0;
      st_cs_gpucopy++; { static int said; if(!said){ said=1; LOG("gpu: compute results reused on the GPU (no wait for the readback)\n"); } }
      glBindBuffer(target,e->id); return e->id; }
    cs_mem_need(start,len); }
  u32 k=(u32)((start>>6)^(start>>20)^len)&2047;
  VbC* e=vbc[k]; for(;e;e=e->next) if(e->start==start && e->len==len) break;
  if(e && target==GL_SHADER_STORAGE_BUFFER) vb_own(e);
  if(e && e->csseen!=g_csgen){ if(cs_blk_dirty(start,len,e->csseen)){ e->epoch=0; e->chk_epoch=g_submit_epoch-100000u; e->stable=0; } e->csseen=g_csgen; }   /* written by a compute, reread */
  extern u64 g_gw_gen; extern int gpu_mem_dirty_since(u64,u64,u64);
  if(e && gpu_mem_dirty_since(e->write_gen,start,len)){
    e->epoch=0; e->chk_epoch=g_submit_epoch-100000u; e->stable=0;
  }
  /* Small vertex/index streams include full-screen postprocessing quads.
     CPU writes are not tracked by the GPU write log; validate their bytes
     even when a command submission or write-watch page stays unchanged. */
  if(e && len>4096 && e->epoch==g_submit_epoch){ glBindBuffer(target,e->id); g_vbc_last=e; return e->id; }
  /* nobody touched it since last time (still rechecked every 240 submits) */
  if(e && len>4096 && g_ww>0 && e->cpu && g_submit_epoch-e->chk_epoch<240 && gmmu_translate(start)==e->cpu && !ww_dirty(e->cpu,len,e->chk_epoch)){
    e->epoch=g_submit_epoch; st_ww_skip++; glBindBuffer(target,e->id); g_vbc_last=e; return e->id; }
  /* big buffers that never changed (static geometry): check every 8 submits */
  if(e && len>4096 && g_ww<=0 && e->stable>=16 && len>=(64u<<10) && g_submit_epoch-e->chk_epoch<8){ e->epoch=g_submit_epoch; glBindBuffer(target,e->id); g_vbc_last=e; return e->id; }
  if(e && len>4096 && g_ww<=0 && e->stable>=32 && len<(64u<<10) && g_submit_epoch-e->chk_epoch<4){ e->epoch=g_submit_epoch; glBindBuffer(target,e->id); g_vbc_last=e; return e->id; }
  /* long-stable buffers: full check every 64/240 submits, sampled every 4 in between.
     no write tracking on Proton/Linux, without this the Deck hashed ~9 MB of vertices a frame */
  if(g_nosample<0) g_nosample=getenv("SWR_NO_SAMPLE_CHECK")!=NULL;
  if(e && len>4096 && g_ww<=0 && !g_nosample && e->stable>=64 && len>=4096 && g_submit_epoch-e->chk_epoch<(e->stable>=256? 240u : 64u)){
    if(g_submit_epoch-e->schk<4){ e->epoch=g_submit_epoch; glBindBuffer(target,e->id); g_vbc_last=e; return e->id; }
    u64 sh=sample_hash(start,len); e->schk=g_submit_epoch; st_vb_hashed+=2048;
    if(sh==e->shash){ e->epoch=g_submit_epoch; glBindBuffer(target,e->id); g_vbc_last=e; return e->id; } }
  u8* src=gmem_ptr(start,len); u64 cpu= src? (u64)(src-g_mem) : 0;
  if(!src){ if(g_stage_cap<len){ u8* nb=realloc(g_stage_buf,len); if(!nb) return 0; g_stage_buf=nb; g_stage_cap=len; } gmem_read(start,g_stage_buf,len); src=g_stage_buf; }
  u64 h=fast_hash(src,len,0); st_vb_hashed+=len;
  VbTr* vt_= g_vbt_on>0 && target==GL_ARRAY_BUFFER? vbt_get(start,len) : NULL; if(vt_) vt_->hashed+=len;
  if(!e){ e=calloc(1,sizeof *e); e->start=start; e->len=len; e->csseen=g_csgen; e->next=vbc[k]; vbc[k]=e; e->hash=h^1;
    if(target!=GL_SHADER_STORAGE_BUFFER){ int b_=va_put(src,len,&e->off); if(b_>=0){ e->ar=b_+1; e->id=g_va[b_].id; e->hash=h; st_vb_up+=len; } }
    if(!e->ar) glGenBuffers(1,&e->id); }
  else if(e->ar && e->hash!=h){ vb_own(e); e->hash=h^1; }
  glBindBuffer(target,e->id);
  /* 2026-10-23: orphaning rewritten buffers and uploading them as STREAM_DRAW measured no gain at a 240 cap (worse
     seconds under 170): the per-draw driver stall in heavy rooms is not this upload */
  if(e->hash!=h){ e->hash=h; glBufferData(target,(GLsizeiptr)len,src,GL_STATIC_DRAW); st_vb_up+=len; e->stable=0; if(vt_) vt_->up+=len; } else if(e->stable<100000) e->stable++;
  if(e->stable>=63 && len>=4096){ e->shash=sample_hash(start,len); e->schk=g_submit_epoch; }
  e->write_gen=g_gw_gen;
  e->cpu=cpu; e->epoch=g_submit_epoch; e->chk_epoch=g_submit_epoch; g_vbc_last=e; return e->id; }
/* ============================================================ F5 frame trace */
static int g_tr_arm, g_tr_on, g_tr_n, g_tr_img; static FILE* g_tr;
static Tex* g_tr_tex[2048]; static int g_tr_ntex;
static u64 g_tr_sh[1024]; static int g_tr_nsh;
static GLuint g_tr_fb, g_tr_tx;
#define TRW 256
#define TRH 144

static void trace_note(const char* fmt, ...){ if(!g_tr_on || !g_tr) return; va_list ap; va_start(ap,fmt); vfprintf(g_tr,fmt,ap); va_end(ap); }

void gpu_gl_note_compute(void){ }

void gpu_gl_trace(const char* s){ trace_note("%s",s); }

/* color | alpha side by side, row 0 at the top */
static void tr_save(const char* path, const u8* rgba, u32 w, u32 h){
  FILE* f=fopen(path,"wb"); if(!f) return; fprintf(f,"P6\n%u %u\n255\n",w*2,h);
  u8* row=malloc((size_t)w*6);
  for(u32 y=0;y<h;y++){ const u8* q=rgba+(size_t)y*w*4;
    for(u32 x=0;x<w;x++){ row[x*3]=q[x*4]; row[x*3+1]=q[x*4+1]; row[x*3+2]=q[x*4+2]; u8 a=q[x*4+3]; row[(w+x)*3]=a; row[(w+x)*3+1]=a; row[(w+x)*3+2]=a; }
    fwrite(row,1,(size_t)w*6,f); }
  free(row); fclose(f); }

static void tr_thumb(Tex* t, char* out){ state_dirty();
  strcpy(out,"-"); if(!t || t->f.depth || t->f.is_int || g_tr_img>=2500) return;
  if(!g_tr_fb){ glGenFramebuffers(1,&g_tr_fb); glGenTextures(1,&g_tr_tx); glBindTexture(GL_TEXTURE_2D,g_tr_tx); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,TRW,TRH); }
  GLboolean sc=glIsEnabled(GL_SCISSOR_TEST), sr=glIsEnabled(GL_FRAMEBUFFER_SRGB);
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_tr_fb); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_tr_tx,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glBlitFramebuffer(0,0,(GLint)RW(t),(GLint)RH(t),0,0,TRW,TRH,GL_COLOR_BUFFER_BIT,GL_LINEAR);
  static u8 px[TRW*TRH*4];
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_tr_fb); glReadBuffer(GL_COLOR_ATTACHMENT0); glPixelStorei(GL_PACK_ALIGNMENT,1); glReadPixels(0,0,TRW,TRH,GL_RGBA,GL_UNSIGNED_BYTE,px);
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); if(sc) glEnable(GL_SCISSOR_TEST); if(sr) glEnable(GL_FRAMEBUFFER_SRGB);
  u64 h=fast_hash(px,sizeof px,0); if(h==t->tr_last){ strcpy(out,"(no change)"); return; }
  t->tr_last=h; char p[400]; snprintf(p,sizeof p,"%scaptures/traces/d%04d.ppm",path_cwd(SP_LOGS),g_tr_n); tr_save(p,px,TRW,TRH); g_tr_img++; snprintf(out,32,"d%04d.ppm",g_tr_n); }

static int tr_tex_id(Tex* t){ if(!t) return -1; for(int i=0;i<g_tr_ntex;i++) if(g_tr_tex[i]==t) return i; if(g_tr_ntex<2048){ g_tr_tex[g_tr_ntex]=t; return g_tr_ntex++; } return -1; }

static void tr_shader(u64 addr, Sh* sh, int stage){
  if(!sh) return; for(int i=0;i<g_tr_nsh;i++) if(g_tr_sh[i]==sh->hash) return; if(g_tr_nsh>=1024) return; g_tr_sh[g_tr_nsh++]=sh->hash;
  u8* b=malloc(0x8000); gmem_read(addr,b,0x8000); char p[400];
  snprintf(p,sizeof p,"%scaptures/traces/sh_%016llx_%s.bin",path_cwd(SP_LOGS),(unsigned long long)sh->hash,stage==ST_VS?"vs":"fs"); FILE* f=fopen(p,"wb"); if(f){ fwrite(b,1,0x8000,f); fclose(f); }
  ShaderInfo si; memset(&si,0,sizeof si); si.attr_int_mask=sh->si.attr_int_mask; si.attr_sint_mask=sh->si.attr_sint_mask; char* g=shader_to_glsl(b,0x8000,stage,&si);
  if(g){ snprintf(p,sizeof p,"%scaptures/traces/sh_%016llx_%s.glsl",path_cwd(SP_LOGS),(unsigned long long)sh->hash,stage==ST_VS?"vs":"fs"); f=fopen(p,"wb"); if(f){ fputs(g,f); fclose(f); } free(g); }
  free(b);
  trace_note("  shader %016llx %s: %d untranslated%s%s, failed=%d\n",(unsigned long long)sh->hash,stage==ST_VS?"vs":"fs",sh->si.unsupported,sh->si.unsupported?" first: ":"",sh->si.first_unsupported,sh->failed); }

static void tr_textures(GpuChannel* ch, int stage, Sh* sh){
  u32* r=ch->r3d; u32 tcb=r[0x982];
  u64 tic_base=((u64)r[0x55D]<<32)|r[0x55E], tsc_base=((u64)r[0x557]<<32)|r[0x558];
  for(int i=0;i<sh->si.ntex;i++){ ShTex* st=&sh->si.tex[i];
    u32 handle=sh_tex_handle(stage,tcb,st);
    u32 tic[8], tsc[8]; gmem_read(tic_base+(handle&0xFFFFF)*32ull,tic,32); gmem_read(tsc_base+((handle>>20)&0xFFF)*32ull,tsc,32);
    Tex* t=tex_from_tic(tic);
    trace_note("  %s tex%d: sampler type%u%s%s  tic fmt=%05x %ux%ux%u type=%u levels=%u srgb=%u addr=%llx swz=%03x -> %s #%d %ux%u  tsc %08x %08x %08x\n",stage==0?"vs":"fs",i,
      st->type,st->array?" array":"",st->shadow?" shadow":"",tic[0]&0x7FFFF,(tic[4]&0xFFFF)+1,(tic[5]&0xFFFF)+1,((tic[5]>>16)&0x3FFF)+1,(tic[4]>>23)&0xF,((tic[3]>>28)&0xF)+1,(tic[4]>>22)&1,
      (unsigned long long)(((u64)(tic[2]&0xFFFF)<<32)|tic[1]),(tic[0]>>19)&0xFFF,t? (t->is_rt? "RT" : "tex") : "NULL",tr_tex_id(t),t?t->w:0,t?t->h:0,tsc[0],tsc[1],tsc[2]); } }

static void tr_draw(GpuChannel* ch, Sh* vs, Sh* fs, u64 vsa, u64 fsa, int indexed, u32 topology, u32 count, u32 instances){
  if(!g_tr_on || g_tr_n>=6000) return; u32* r=ch->r3d; g_tr_n++;
  float vt[6]; memcpy(vt,&r[0x280],24); float ref; memcpy(&ref,&r[0x4C4],4);
  trace_note("#%d DRAW vs=%016llx fs=%016llx count=%u inst=%u topo=%u idx=%d\n",g_tr_n,(unsigned long long)vs->hash,(unsigned long long)fs->hash,count,instances,topology,indexed);
  for(int i=0;i<g_nrt;i++) if(g_rt[i]) trace_note("  rt%d %llx %ux%u fmt=%x%s\n",i,(unsigned long long)g_rt[i]->gva,g_rt[i]->w,g_rt[i]->h,g_rt[i]->fkey,
      g_rt[i]->vol? (g_fb_lay[i]==-1? " (volume: all layers)" : " (volume: one layer)") : "");
  if(g_zt){ float dn,df; memcpy(&dn,&r[0x302],4); memcpy(&df,&r[0x303],4);
    trace_note("  z %llx %ux%u fmt=%x test=%u func=%x write=%u stencil=%u zscale=%.9g ztrans=%.9g range=%.9g..%.9g mode=%u\n",(unsigned long long)g_zt->gva,g_zt->w,g_zt->h,g_zt->fkey,r[0x4B3],r[0x4C3],r[0x4BA],r[0x4E0],vt[2],vt[5],dn,df,r[0x35F]&1); }
  trace_note("  blend en=%u,%u indep=%u common[sep=%u eq=%x src=%x dst=%x eqa=%x srca=%x dsta=%x] ind0[%x %x %x %x %x %x %x] mask=%x/%x common=%u srgb=%u alphatest=%u f=%x ref=%.3f cull=%u/%x vp(%.0f,%.0f,%.0f,%.0f) origin=%x yctl=%x vpctl=%x\n",
    r[0x4D8],r[0x4D9],r[0x4B9],r[0x4CF],r[0x4D0],r[0x4D1],r[0x4D2],r[0x4D3],r[0x4D4],r[0x4D6],r[0x780],r[0x781],r[0x782],r[0x783],r[0x784],r[0x785],r[0x786],r[0x680],r[0x681],r[0x3E4],r[0x4B8],r[0x4BB],r[0x4C5],ref,r[0x646],r[0x648],vt[0],vt[1],vt[3],vt[4],r[0x4EB],r[0x5E4],r[0x35F]);
  tr_shader(vsa,vs,ST_VS); if(fsa) tr_shader(fsa,fs,ST_FS);
  tr_textures(ch,0,vs); if(fsa) tr_textures(ch,4,fs);
  { static int all=-1; if(all<0) all=getenv("SWR_TRACE_CB_ALL")!=NULL;   /* test only: constants of every draw (camera matrices) */
  if(count<=6 || all){ /* fullscreen passes (tonemap, fog, lighting): dump their constants */
    int nv= all? 32 : 16;
    for(int st=0;st<2;st++){ Sh* sh= st? fs : vs; int stg= st? 4 : 0; if(!sh || (st && !fsa)) continue;
      for(int ci=0;ci<18;ci++) if(sh->si.cbuf_mask&(1u<<ci)){ u64 ca=g_cb.cb[stg][ci]; if(!ca) continue; float v[128]; gmem_read(ca,v,sizeof v);
        trace_note("  %s cb%d @%llx:",st? "fs" : "vs",ci,(unsigned long long)ca); for(int k=0;k<nv;k++) trace_note(" d[%d]=(%.6g,%.6g,%.6g,%.6g)",k,v[k*4],v[k*4+1],v[k*4+2],v[k*4+3]); trace_note("\n"); } } } }
  char nm[40]; tr_thumb(g_rt[0],nm); trace_note("  result rt0: %s\n",nm); }

static void trace_frame(void){
  if(g_tr_on){
    trace_note("==== end of frame. textures used: %d ====\n",g_tr_ntex);
    for(int i=0;i<g_tr_ntex;i++){ Tex* t=g_tr_tex[i];
      trace_note("tex #%d %llx %ux%ux%u fmt=%x target=%x levels=%u rt=%d\n",i,(unsigned long long)t->gva,t->w,t->h,t->d,t->fkey,t->target,t->levels,t->is_rt);
      if(!t->f.depth && !t->f.is_int && !t->f.compressed && (u64)t->w*t->h*t->d<=4096 && !g_gles && (t->target==GL_TEXTURE_2D || t->target==GL_TEXTURE_3D)){
        /* small textures (exposure, LUTs): first texel + average */
        u32 W=t->is_rt? RW(t) : t->w, H=t->is_rt? RH(t) : t->h, D= t->target==GL_TEXTURE_3D? t->d : 1; float* px=malloc((size_t)W*H*D*16);
        if(px){ glBindTexture(t->target,t->id); glPixelStorei(GL_PACK_ALIGNMENT,4); glGetTexImage(t->target,0,GL_RGBA,GL_FLOAT,px); double m[4]={0};
          for(u32 k=0;k<W*H*D;k++) for(int c=0;c<4;c++) m[c]+=px[k*4+c];
          trace_note("   texel0=(%.4g,%.4g,%.4g,%.4g) mean=(%.4g,%.4g,%.4g,%.4g)\n",px[0],px[1],px[2],px[3],m[0]/(W*H*D),m[1]/(W*H*D),m[2]/(W*H*D),m[3]/(W*H*D)); free(px); mb_reset(); } }
      if(t->f.depth || t->f.is_int || (t->target!=GL_TEXTURE_2D && t->target!=GL_TEXTURE_2D_ARRAY)) continue;
      /* GPU downsizes to max 512 and we read only that; layer 0 for arrays */
      u32 w=t->is_rt? RW(t) : t->w, h=t->is_rt? RH(t) : t->h;
      u32 st=1; while(w/st>512 || h/st>512) st*=2; u32 ow=w/st? w/st : 1, oh=h/st? h/st : 1;
      u8* o=malloc((size_t)ow*oh*4); if(!o) continue; int ok=0;
      if(!t->f.compressed){ GLuint tt=0, fb=0; glGenTextures(1,&tt); glBindTexture(GL_TEXTURE_2D,tt); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,ow,oh);
        glGenFramebuffers(1,&fb); glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo);
        if(t->target==GL_TEXTURE_2D_ARRAY) glFramebufferTextureLayer(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,t->id,0,0); else glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0);
        glReadBuffer(GL_COLOR_ATTACHMENT0); glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fb); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tt,0);
        if(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE && glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE){
          glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1); { GLenum bb=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&bb); }
          glBlitFramebuffer(0,0,(GLint)w,(GLint)h,0,0,(GLint)ow,(GLint)oh,GL_COLOR_BUFFER_BIT,GL_LINEAR);
          glBindFramebuffer(GL_READ_FRAMEBUFFER,fb); glReadBuffer(GL_COLOR_ATTACHMENT0); glPixelStorei(GL_PACK_ALIGNMENT,1); glReadPixels(0,0,ow,oh,GL_RGBA,GL_UNSIGNED_BYTE,o); ok=1; }
        glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); glDeleteFramebuffers(1,&fb); glDeleteTextures(1,&tt); state_dirty(); mb_reset(); }
      if(!ok && t->target==GL_TEXTURE_2D && (u64)w*h<=(1u<<20)){ u8* px=malloc((size_t)w*h*4);
        if(px){ glBindTexture(GL_TEXTURE_2D,t->id); glPixelStorei(GL_PACK_ALIGNMENT,1); glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,px);
          for(u32 y=0;y<oh;y++) for(u32 x=0;x<ow;x++) memcpy(o+((size_t)y*ow+x)*4,px+((size_t)y*st*w+x*st)*4,4); free(px); ok=1; } }
      if(ok){ char p[400]; snprintf(p,sizeof p,"%scaptures/traces/tex%03d_%llx_%ux%u_f%x%s.ppm",path_cwd(SP_LOGS),i,(unsigned long long)t->gva,t->w,t->h,t->fkey,t->is_rt?"_rt":""); tr_save(p,o,ow,oh); }
      free(o); }
    fclose(g_tr); g_tr=NULL; g_tr_on=0; LOG("trace: frame saved in captures/traces (%d draws, %d images)\n",g_tr_n,g_tr_img); fflush(NULL); }
  { static int envf=-2; if(envf==-2){ const char* e=getenv("SWR_TRACE"); envf= e? atoi(e) : -1; } if(envf>=0 && (int)g_frame==envf) g_tr_arm=1; }
  if(g_tr_arm){ g_tr_arm=0; path_mkdir(SP_LOGS,"captures"); path_mkdir(SP_LOGS,"captures/traces"); { char tp[400]; snprintf(tp,sizeof tp,"%scaptures/traces/trace.txt",path_cwd(SP_LOGS)); g_tr=fopen(tp,"w"); }
    g_tr_on= g_tr!=NULL; g_tr_n=0; g_tr_img=0; g_tr_ntex=0; g_tr_nsh=0;
    for(int k=0;k<TEXH;k++) for(Tex* t=texh[k];t;t=t->next) t->tr_last=0;
    LOG("trace: recording the next frame...\n"); }
}
static void lsfg_pump(void); static int g_lfn;
void cs_flush_pending(void);

/* Detailed paired lighting capture. Only enabled by SWR_CAPTURE_LIGHTING. */
typedef struct { u64 hash, addr; u32 size; float values[128]; } LightingPayload;
static LightingPayload lp_current[512],lp_previous[512];static u32 lp_count,lp_prev_count,lp_frame=~0u;
static void lighting_payload(Sh* fs){
  static int on=-1;if(on<0)on=getenv("SWR_CAPTURE_LIGHTING")!=NULL;if(!on)return;
  if(lp_frame!=g_frame){lp_frame=g_frame;lp_count=0;}
  if(lp_count>=512)return;LightingPayload*p=&lp_current[lp_count++];memset(p,0,sizeof *p);p->hash=fs->hash;p->addr=g_cb.cb[4][3];
  u32 n=g_cb.cbsize[4][3];if(n>sizeof p->values)n=sizeof p->values;p->size=n;if(p->addr&&n)gmem_read(p->addr,p->values,n);
}
static void dump_rts(void);
void r3d_draw_gl(GpuChannel* ch, int indexed, u32 topology, u32 first, u32 count, u32 base_vertex, u32 base_instance, u32 instances){
  u32* r=ch->r3d; g_draws++;
  if(g_lfn && !(g_draws&15)) lsfg_pump();   /* push pending generated frames out on time even mid-frame */
  if(!count) return;
  { /* test only: SWR_FIND_PROJ=1 logs perspective-looking 4x4 matrices in the constant buffers of scene draws */
    static int fp=-1; static int found; if(fp<0) fp=getenv("SWR_FIND_PROJ")!=NULL;
    if(fp && found<40 && g_frame>1500 && g_zt && g_zt->w>=640){
      for(int st=0;st<5 && found<40;st+=4) for(int b=0;b<18 && found<40;b++){ u64 ca=g_cb.cb[st][b]; u32 sz=g_cb.cbsize[st][b]; if(!ca||!sz) continue; if(sz>0x4000) sz=0x4000;
        static float v[0x1000]; gmem_read(ca,v,sz);
        for(u32 o=0;o+16<=sz/4 && found<40;o++){ float* m=v+o;
          for(int tr=0;tr<2;tr++){ float M[16]; for(int i=0;i<16;i++) M[i]= tr? m[(i%4)*4+i/4] : m[i];
            #define Z(x) (fabsf(x)<1e-6f)
            if(M[0]>0.05f && M[5]>0.05f && Z(M[1])&&Z(M[2])&&Z(M[3])&&Z(M[4])&&Z(M[6])&&Z(M[7])&&Z(M[12])&&Z(M[13])&&Z(M[15]) && fabsf(fabsf(M[11])-1.f)<1e-4f){
              static u64 seen[64]; static int ns; u64 key=(ca+o*4)^((u64)st<<60)^((u64)tr<<59); int dup=0; for(int i=0;i<ns;i++) dup|=seen[i]==key;
              if(!dup && ns<64){ seen[ns++]=key; found++;
                LOG("findproj: frame %u draw %llu stage %d bank %d off %u %s rt0 %ux%u: %g %g %g %g | %g %g %g %g | %g %g %g %g | %g %g %g %g\n",g_frame,(unsigned long long)g_draws,st,b,o*4,tr? "transposed" : "as stored",
                    g_nrt&&g_rt[0]? g_rt[0]->w:0,g_nrt&&g_rt[0]? g_rt[0]->h:0,M[0],M[1],M[2],M[3],M[4],M[5],M[6],M[7],M[8],M[9],M[10],M[11],M[12],M[13],M[14],M[15]); } }
            #undef Z
          } } } } }
  /* shaders */
  u64 code=((u64)r[0x582]<<32)|r[0x583];
  Sh* vs=NULL; Sh* fs=NULL;
  u32 attr_int=0, attr_sint=0;
  for(int i=0;i<32;i++){ u32 a=r[0x458+i]; u32 ty=(a>>27)&7; if(ty==3||ty==4){ attr_int|=1u<<i; if(ty==3) attr_sint|=1u<<i; } }
  /* stage slots: 0 VertexA, 1 VertexB, 2 TessCtrl, 3 TessEval, 4 Geometry, 5 Fragment.
     VertexB is always on even with the enable bit clear (NVN doesn't set it) */
  g_last_r3d=r;
  for(int i=1;i<6;i+=4){ u32 cfg=r[0x800+i*0x10]; if(i!=1 && !(cfg&1)) continue; u64 addr=code+r[0x801+i*0x10];
    if(i==1) TM(TM_SH,vs=shader_get(addr,ST_VS,attr_int,attr_sint)); else TM(TM_SH,fs=fs_get_keyed(ch,addr)); }
  { /* test: SWR_STOP_AFTER_FS=hex, as in snxvk render.c */
    static long stop_fs=-2, reset_fs=-1, stop_at=-1; static int stop_state, active, done, last_reset;
    if(stop_fs==-2){ const char* e=getenv("SWR_STOP_AFTER_FS"); stop_fs= e? strtol(e,0,16) : -1; e=getenv("SWR_STOP_RESET_FS"); reset_fs= e? strtol(e,0,16) : -1;
      e=getenv("SWR_STOP_AT_FRAME"); stop_at= e? atol(e) : -1; }   /* only in the first frame from this guest frame on, then the targets are dumped */
    if(stop_fs>=0){ extern int g_frames; u64 fsa= (r[0x850]&1)? ((code+r[0x801+5*0x10])&0xffffff) : ~0ull; int rs= ((code+r[0x801+5*0x10])&0xffffff)==(u64)reset_fs;
      if(rs && !last_reset){ stop_state=0; active= stop_at<0 || (!done && g_frames>=stop_at); } last_reset=rs;
      int me= fsa==(u64)stop_fs;
      if(me && stop_state==0) stop_state=1; else if(!me && stop_state==1){ stop_state=2; if(active && stop_at>=0 && !done){ done=1; dump_rts(); } }
      if(stop_state==2 && active) return; } }
  if((r[0x820]|r[0x830]|r[0x840])&1){ /* tess / geometry: not translated yet, draw with just VS+FS */
    static u64 gseen[16]; static int ng; u64 ga=code+r[0x841]; int k=0; for(;k<ng;k++) if(gseen[k]==ga) break;
    if(k==ng && ng<16){ gseen[ng++]=ga; LOG("gpu: draw uses unsupported stages:%s%s%s (gs at %llx, rt0 %ux%u layers %u 3d %u) - drawn without them\n",(r[0x820]&1)?" TessCtrl":"",(r[0x830]&1)?" TessEval":"",(r[0x840]&1)?" Geometry":"",
        (unsigned long long)ga,r[0x202],r[0x203],r[0x206]&0xFFFF,(r[0x205]>>16)&1);
      if(r[0x840]&1){ path_mkdir(SP_LOGS,"captures"); char fp[400]; snprintf(fp,sizeof fp,"%scaptures/gs_%02d.bin",path_cwd(SP_LOGS),ng); u8* b=malloc(0x8000); gmem_read(ga,b,0x8000); FILE* f=fopen(fp,"wb"); if(f){ fwrite(b,1,0x8000,f); fclose(f); } free(b); } }
    trace_note("WARNING: unsupported stages enabled (tess/geometry)\n"); }
  if(vs && !fs){ /* depth-only passes: use an empty FS */
    static Sh nullfs; static char nsrc[64]; if(!nullfs.gl && !nullfs.failed){ char e[512]; if(g_gles) snprintf(nsrc,sizeof nsrc,"#version 320 es\nvoid main(){}\n"); else snprintf(nsrc,sizeof nsrc,"#version %d core\nvoid main(){}\n",g_glsl_version); nullfs.stage=ST_FS; nullfs.hash=0x4E554C4C46530001ull; nullfs.src=nsrc; nullfs.gl=compile(GL_FRAGMENT_SHADER,nsrc,e,sizeof e); if(!nullfs.gl) nullfs.failed=1; }
    fs=&nullfs; }
  if(!vs || !fs){ st_noshader++; trace_note("DRAW SKIPPED: no shader\n"); return; }
  if(vs->failed || fs->failed){ st_shfail++; trace_note("DRAW SKIPPED: failed shader vs=%016llx(%d) fs=%016llx(%d)\n",(unsigned long long)vs->hash,vs->failed,(unsigned long long)fs->hash,fs->failed); return; }
  if((sd_trace() || g_opt_mirror) && !fs->hudi && (r[0x850]&1)){ extern int swr_hud_index(const u8*,u32); u8* c=malloc(0x10000); if(c){ gmem_read(code+r[0x801+5*0x10],c,0x10000); fs->hudi=swr_hud_index(c,0x10000)+2; free(c); } }   /* which HUD program (photo.c): the trace, and mirror mode finds the minimap (program 4, pp_minimap_nx) */
  { extern volatile int g_hud_hide; extern int swr_hud_code(const u8*,u32);   /* photo mode / [Graphics] hud=0 (photo.c): no HUD draws */
    if(g_hud_hide && (r[0x850]&1)){ if(!fs->hud){ u8* c=malloc(0x10000); if(c){ gmem_read(code+r[0x801+5*0x10],c,0x10000); fs->hud= swr_hud_code(c,0x10000)? 2 : 1; free(c); } }
      if(fs->hud==2){ extern int swr_hud_copy(const u32*,const u32*); int cp=0; u64 tb=((u64)r[0x55D]<<32)|r[0x55E];
        for(int i=0;i<fs->si.ntex && i<8 && !cp && tb;i++){ u32 tic[8]; gmem_read(tb+(sh_tex_handle(4,r[0x982],&fs->si.tex[i])&0xFFFFF)*32ull,tic,32); cp=swr_hud_copy(r,tic); }
        if(!cp) return; } } }
  Prog* p=NULL; GLuint vpp=0, atp=0; GLint vpl=-1, atl=-1;
  /* draws into tables (3D/array RTs, or <= 64x64) usually happen once at level load. if we skip them while the
     shader compiles the table stays empty forever, so wait for the compile here (one hitch) */
  int must_wait=0;
  { u32 ctl=r[0x487]; if((ctl&15)>=1){ u32* q=&r[0x200+((ctl>>4)&7)*0x10];
      if(q[0]|q[1]){ if(((q[5]>>16)&1) || (q[6]&0xFFFF)>1 || (q[2] && q[3] && q[2]<=64 && q[3]<=64)) must_wait=1; } } }
  if(must_wait && g_sep>0){ u64 t0=plat_ns(); while((!sh_sep_ready(vs) || !sh_sep_ready(fs)) && plat_ns()-t0<3000000000ull) plat_sleep_ns(500000); st_waited++; }
  if(g_sep>0){ int rv, rf; TM(TM_SHREADY,(rv=sh_sep_ready(vs), rf=sh_sep_ready(fs)));
    if(!rv || !rf){ st_compiling++; trace_note("DRAW SKIPPED: compiling\n"); return; }
    if(!vs->sp || !fs->sp){ st_noprog++; trace_note("DRAW SKIPPED: shader without program vs=%016llx fs=%016llx\n",(unsigned long long)vs->hash,(unsigned long long)fs->hash); return; }
    vpp=vs->sp; vpl=vs->uloc; atp=fs->sp; atl=fs->uloc; }
  else {
  p=program_get(vs,fs);
  if(must_wait){ u64 t0=plat_ns(); while(!program_ready(p) && plat_ns()-t0<3000000000ull) plat_sleep_ns(500000); st_waited++; }
  if(!program_ready(p)){ st_compiling++; trace_note("DRAW SKIPPED: compiling\n"); return; }
  vpp=atp=p->p; vpl=p->vp_loc; atl=p->at_loc;
  if(!p->p){ st_noprog++;
    { static int said; if(said<5){ said++; LOG("gpu: program not linked vs=%016llx fs=%016llx active stages:%s%s%s%s%s%s\n",(unsigned long long)vs->hash,(unsigned long long)fs->hash,
        (r[0x800]&1)?" VertexA":"",(r[0x810]&1)?" VertexB":"",(r[0x820]&1)?" TessCtrl":"",(r[0x830]&1)?" TessEval":"",(r[0x840]&1)?" Geometry":"",(r[0x850]&1)?" Fragment":""); } } trace_note("DRAW SKIPPED: link failed vs=%016llx fs=%016llx\n",(unsigned long long)vs->hash,(unsigned long long)fs->hash); return; } }
  g_draw_layered=vs->si.writes_layer;
  g_fsr.flags=0; g_fsr.redir=NULL;
  int st_=st_new(vs,fs); if(st_) st_step(0,vs,fs);
  TM(TM_STATE,bind_framebuffer(ch)); if(st_) st_step(1,vs,fs);
  if(g_nrt && g_rt[0]){ g_last_cw=g_rt[0]->w; g_last_ch=g_rt[0]->h; }
  { extern int g_opt_shadows; /* shadows=0: skip depth-only passes at a different size (shadow maps) */
    { static int tr=-1; if(tr<0) tr=getenv("SWR_TRACE_RT")!=NULL;
      if(tr && !g_nrt && g_zt && (g_zt->w!=g_last_cw || g_zt->h!=g_last_ch) && !g_zt->shtrace){ g_zt->shtrace=1;
        LOG("rt shadow pass: depth %ux%u fmt %x gva %llx (scene %ux%u) frame %u\n",g_zt->w,g_zt->h,g_zt->fkey&0xFFFF,(unsigned long long)g_zt->gva,g_last_cw,g_last_ch,g_frame); } }
    if(!g_opt_shadows && !g_nrt && g_zt && (g_zt->w!=g_last_cw || g_zt->h!=g_last_ch)){ trace_note("DRAW SKIPPED: shadow\n");
      /* ...and clear the map to far (1.0) once a frame so it reads as fully lit instead of black */
      { extern int g_frames; if(g_zt->skipclr!=g_frames+1){ g_zt->skipclr=g_frames+1;
        static PFNGLCLEARTEXIMAGEPROC p_cz; if(!p_cz) p_cz=(PFNGLCLEARTEXIMAGEPROC)backend_gl_proc("glClearTexImage");
        if(p_cz){ if(g_zt->f.fmt==GL_DEPTH_STENCIL){ struct { float d; u32 s; } ds={1.0f,0}; p_cz(g_zt->id,0,GL_DEPTH_STENCIL,GL_FLOAT_32_UNSIGNED_INT_24_8_REV,&ds); }
          else { float one=1.0f; p_cz(g_zt->id,0,GL_DEPTH_COMPONENT,GL_FLOAT,&one); } g_zt->wgen++; } } }
      return; } }
  if(!g_nrt && !g_zt){ st_nort++; trace_note("DRAW SKIPPED: no target\n"); return; }
  st_drawn++;
  if(g_dc_on<0) g_dc_on=getenv("SWR_TRACE_DRAWCOST")!=NULL;
  if(g_dc_on) dc_post(0,NULL);
  if(g_sep>0){ if(!g_pipe_on){ glUseProgram(0); p_bpp(g_pipe); g_pipe_on=1; }
    if(g_pipe_vs!=vpp){ p_ups(g_pipe,0x00000001 /* VERTEX_SHADER_BIT */,vpp); g_pipe_vs=vpp; }
    if(g_pipe_fs!=atp){ p_ups(g_pipe,0x00000002 /* FRAGMENT_SHADER_BIT */,atp); g_pipe_fs=atp; } }
  else glUseProgram(p->p);
  dlg_jitter(r);
  TM(TM_STATE,apply_state(ch));
  lighting_payload(fs);
  /* Targeted diagnostic for Metroid Dread's deferred lighting shader only.
     Invalidate both state caches after an override so the next draw restores
     the guest state. Normal launches do not override any lighting tests. */
  if(fs->hash==0x9da586a770c2665aull){
    static int mask_test=-1; if(mask_test<0){ const char* e=getenv("SWR_LIGHTING_MASK_TEST"); mask_test=e? atoi(e):0; }
    if(mask_test==1 || mask_test==2){
      static int said; if(!said){ said=1; LOG("lighting diagnostic: shader %016llx, bypass %s; stencil front func/ref/mask=%x/%x/%x ops=%x/%x/%x write=%x, back enable=%x func/ref/mask=%x/%x/%x, depth enable/func=%x/%x\n",
        (unsigned long long)fs->hash, mask_test==1? "stencil":"depth",
        r[0x4E4],r[0x4E5],r[0x4E6],r[0x4E1],r[0x4E2],r[0x4E3],r[0x4E7],
        r[0x565],r[0x569],r[0x3D5],r[0x3D7],r[0x4B3],r[0x4C3]); }
      if(mask_test==1) glDisable(GL_STENCIL_TEST); else glDisable(GL_DEPTH_TEST);
      state_dirty();
    }
  }

  { float vt[2]; memcpy(vt,&r[0x280],8); float fl[4]={ vt[1]<0? -1.f : 1.f, p_clip? 0.f : (float)(r[0x35F]&1), 0, 0 };
    if(vpl>=0){ if(g_sep>0){ if(!vs->lu_ok || memcmp(vs->lu,fl,16)){ memcpy(vs->lu,fl,16); vs->lu_ok=1; glProgramUniform4fv(vpp,vpl,1,fl); } } else glProgramUniform4fv(vpp,vpl,1,fl); } }
  if(atl>=0){ /* alpha test: 0x4BB enable, 0x4C4 ref, 0x4C5 func (GL 0x200.. or D3D 1..8) */
    u32 fn=r[0x4C5]; int f= fn>=0x200 && fn<=0x207? (int)(fn-0x200) : fn>=1 && fn<=8? (int)fn-1 : 7; float ref; memcpy(&ref,&r[0x4C4],4);
    float at[4]={ (r[0x4BB]&1)? 1.f : 0.f, (float)f, ref, 0 };
    if(g_sep>0){ if(!fs->lu_ok || memcmp(fs->lu,at,16)){ memcpy(fs->lu,at,16); fs->lu_ok=1; glProgramUniform4fv(atp,atl,1,at); } } else glProgramUniform4fv(atp,atl,1,at); }
  if(st_) st_step(2,vs,fs);
  TM(TM_CB,(ur_begin_draw(), upload_cbufs(0,vs), upload_cbufs(4,fs)));
  TM(TM_GB,(bind_gbufs(0,vs), bind_gbufs(4,fs)));
  TM(TM_TEX,(bind_textures(ch,0,vs), bind_textures(ch,4,fs))); if(st_) st_step(3,vs,fs);
  if(mir_draw(fs->hudi==6,r)) g_pf_blit=1;   /* mirror mode flipped the composited picture: this draw's state again */
  if(g_pf_blit){ g_pf_blit=0; state_dirty(); apply_state(ch); }
  if(g_up_drawn){ g_up_drawn=0;   /* the bloom upsample drew: this draw's framebuffer, program, state and textures again */
    bind_framebuffer(ch);
    if(g_sep>0){ glUseProgram(0); p_bpp(g_pipe); g_pipe_on=1; p_ups(g_pipe,0x00000001,vpp); g_pipe_vs=vpp; p_ups(g_pipe,0x00000002,atp); g_pipe_fs=atp; }
    else glUseProgram(p->p);
    state_dirty(); apply_state(ch); mb_reset(); TM(TM_TEX,(bind_textures(ch,0,vs), bind_textures(ch,4,fs))); g_up_drawn=0; }
  hdg_draw();
  dlg_draw();
  if((dlg_ao() || dlg_gi() || dlg_ssr()) && g_nrt>=5 && g_rt[0] && g_rt[2] && g_rt[4] && g_rt[2]->f.ifmt==GL_RGBA8 && g_rt[4]->f.ifmt==g_e0
     && g_rt[2]->w==g_rt[0]->w && g_rt[2]->h==g_rt[0]->h && g_rt[4]->w==g_rt[0]->w && g_rt[0]->w>=640){ g_ao_nrm=g_rt[2]->gva; g_ao_alb= g_rt[0]->f.ifmt==GL_RGBA8? g_rt[0]->gva : 0; ao_fog_note();   /* a G-buffer draw */ }
  { extern int g_frames;
    if(sd_trace() && ((g_nrt && g_rt[0]) || g_zt)){ if(!g_nrt || !g_rt[0]){ LOG("scenedraw: f%d depth-only %llx %ux%u\n",g_frames,(unsigned long long)g_zt->gva,g_zt->w,g_zt->h); } else { int bl= r[0x4B9]? (int)(r[0x4D8]&1) : (int)(r[0x4D8]&1);
      LOG("scenedraw: f%d rt0 %llx %ux%u fmt %x n%d zt %llx ztest %u zfunc %x zwrite %u blend %d chosen %llx need %d done %d vs %016llx fs %016llx hud %d vp %.1f %.1f %.1f %.1f sc %u %x %x\n",g_frames,
        (unsigned long long)g_rt[0]->gva,g_rt[0]->w,g_rt[0]->h,g_rt[0]->f.ifmt,g_nrt,(unsigned long long)(g_zt? g_zt->gva : 0),r[0x4B3],r[0x4C3],r[0x4BA],bl,
        (unsigned long long)g_dlg.chosen,g_dlg.need!=0,g_dlg.done,(unsigned long long)vs->hash,(unsigned long long)fs->hash,fs->hudi-2,
        ((float*)&r[0x280])[0],((float*)&r[0x280])[1],((float*)&r[0x280])[3],((float*)&r[0x280])[4],r[0x380]&1,r[0x381],r[0x382]);
      for(int i=1;i<g_nrt && i<8;i++) if(g_rt[i]) LOG("scenedraw:   rt%d %llx %ux%u fmt %x\n",i,(unsigned long long)g_rt[i]->gva,g_rt[i]->w,g_rt[i]->h,g_rt[i]->f.ifmt); } } }
  if(g_zt && g_dlg.chosen_z && g_zt->gva==g_dlg.chosen_z && (dlg_ao() || dlg_gi() || dlg_ssr())) ao_proj_note(r);
  if(g_dlg.amb){ Tex* a=g_dlg.amb; g_dlg.amb=NULL;   /* AO and SSGI on the ambient light, before the lighting pass reads it */
    Tex* z= g_dlg.chosen_z? dlg_find(g_dlg.chosen_z,1) : NULL;
    int ao= dlg_ao() && ao_point()==0 && !g_taa.ao_done;
    if(!r[0x4B3] && (ao || dlg_gi() || dlg_ssr()) && z && z->w==a->w && z->h==a->h && z->target==GL_TEXTURE_2D && a->target==GL_TEXTURE_2D){
      if(dlg_ssr()) sr_pass(a,z,RW(a),RH(a));   /* first: AO darkens it like the cube map's */
      if(ao){ ao_pass(a,z,RW(a),RH(a)); g_taa.ao_done=1; }
      if(dlg_gi()) gi_pass(a,z,RW(a),RH(a));
      { static int said; if(ao && !said){ said=1; LOG("ao: on the ambient light (target %llx, read by the lighting pass)\n",(unsigned long long)a->gva); } }
      bind_framebuffer(ch);
      if(g_sep>0){ glUseProgram(0); p_bpp(g_pipe); g_pipe_on=1; p_ups(g_pipe,0x00000001,vpp); g_pipe_vs=vpp; p_ups(g_pipe,0x00000002,atp); g_pipe_fs=atp; }
      else glUseProgram(p->p);
      state_dirty(); dlg_jitter(r); apply_state(ch); mb_reset(); TM(TM_TEX,(bind_textures(ch,0,vs), bind_textures(ch,4,fs))); } }
  { static int old_ao=-1; if(old_ao<0) old_ao=ao_point()!=1;   /* SWR_AO_POINT=opaque (tests): AO on the scene before the effects */
    Tex* rt0= g_nrt? g_rt[0] : NULL;
    if(rt0 && g_dlg.chosen && rt0->gva==g_dlg.chosen && g_zt && g_zt->gva==g_dlg.chosen_z && !g_dlg.done && (r[0x4D8]&1) && !r[0x4BA] && r[0x4B3]
       && !g_taa.ao_done && dlg_ao() && !old_ao && rt0->target==GL_TEXTURE_2D){   /* the first blended effect draw */
      u32 w=RW(rt0), h=RH(rt0); Tex* z=dlg_find(g_dlg.chosen_z,1);
      if(z && z->w==rt0->w && z->h==rt0->h && z->target==GL_TEXTURE_2D){ ao_pass(rt0,z,w,h); g_taa.ao_done=1; }
      /* this draw's framebuffer, program and state again */
      bind_framebuffer(ch);
      if(g_sep>0){ glUseProgram(0); p_bpp(g_pipe); g_pipe_on=1; p_ups(g_pipe,0x00000001,vpp); g_pipe_vs=vpp; p_ups(g_pipe,0x00000002,atp); g_pipe_fs=atp; }
      else glUseProgram(p->p);
      state_dirty(); dlg_jitter(r); apply_state(ch); mb_reset(); TM(TM_TEX,(bind_textures(ch,0,vs), bind_textures(ch,4,fs))); } }
  if(g_dlg.need && dlg_eval()){   /* DLSS ran before this draw: its framebuffer, program and state again */
    bind_framebuffer(ch);
    if(g_sep>0){ glUseProgram(0); p_bpp(g_pipe); g_pipe_on=1; p_ups(g_pipe,0x00000001,vpp); g_pipe_vs=vpp; p_ups(g_pipe,0x00000002,atp); g_pipe_fs=atp; }
    else glUseProgram(p->p);
    dlg_jitter(r); apply_state(ch); mb_reset(); TM(TM_TEX,(bind_textures(ch,0,vs), bind_textures(ch,4,fs))); }
  if(fsr_composite(r)){ bind_framebuffer(ch); state_dirty(); apply_state(ch); }   /* the composite goes into the small copy of the presented target */
  if(g_diag_draws>0 && g_rt[0] && g_rt[0]->w>=640){ g_diag_draws--; capture_draw(ch,indexed,first,count);
    float vt[6]; memcpy(vt,&r[0x280],24);
    LOG("draw %llu: vs %016llx fs %016llx rt0 %ux%u fmt=%x zt=%s count=%u inst=%u topo=%u\n",(unsigned long long)g_draws,(unsigned long long)vs->hash,(unsigned long long)fs->hash,
      g_rt[0]->w,g_rt[0]->h,g_rt[0]->fkey,g_zt? "yes":"no",count,instances,topology);
    LOG("   viewport scale(%.1f,%.1f,%.2f) center(%.1f,%.1f,%.2f) zmode=%u scissor=%u mask0=%x common=%u blend0=%u eq=%x src=%x dst=%x ztest=%u zfunc=%x zwrite=%u cull=%u\n",
      vt[0],vt[1],vt[2],vt[3],vt[4],vt[5],r[0x35F]&1,r[0x380]&1,r[0x680],r[0x3E4],r[0x4D8],r[0x4B9]? r[0x781] : r[0x4D0],r[0x4B9]? r[0x782] : r[0x4D1],r[0x4B9]? r[0x783] : r[0x4D2],r[0x4B3],r[0x4C3],r[0x4BA],r[0x646]);
    LOG("   vs: %d textures, cbufs %x   fs: %d textures, cbufs %x, sph outputs %x\n",vs->si.ntex,vs->si.cbuf_mask,fs->si.ntex,fs->si.cbuf_mask,fs->si.sph[18]);
    for(int k=0;k<fs->si.ntex && k<6;k++){ ShTex* st=&fs->si.tex[k]; u32 tcb=r[0x982]; u32 hd=sh_tex_handle(4,tcb,st);
      u64 tb=((u64)r[0x55D]<<32)|r[0x55E]; u32 tic[8]; gmem_read(tb+(hd&0xFFFFF)*32ull,tic,32);
      LOG("   fs tex%d: handle=%x tic fmt=%x %ux%u type=%u addr=%llx\n",k,hd,tic[0]&0x7FFFF,(tic[4]&0xFFFF)+1,(tic[5]&0xFFFF)+1,(tic[4]>>23)&0xF,(unsigned long long)(((u64)(tic[2]&0xFFFF)<<32)|tic[1])); }
  }
  if(g_opt_ssr>0 && g_sr.s[0] && g_fb_sig[6]==g_sr.s[0]){ int on=fs->spc && !(r[0x4D8]&1); g_sr.drawn|=on; for(int i=6;i<8;i++){ glColorMaski(i,on,on,on,on); glDisablei(GL_BLEND,i); } }   /* its targets: only by shaders that write them */
  /* vertex attribs */
  u64 tb0_=plat_ns();
  glBindVertexArray(g_vao);
  u32 used=vs->si.in_mask;
  /* Vertex range actually read (2026-10-29, the acid enemy; 2026-11-05 for 240 FPS: 2-5.5 MB uploaded per frame in the
     regression route's combat): each attribute buffer used to be hashed and uploaded over its whole declared range
     (start..limit). Particles rewrite a 144 KB buffer, bound as 3 streams, every frame while the draws read 1-2 KB of
     it. Now the range ends at the last vertex/instance the draw reads, rounded up to a power of two (from 4 KB) so a
     changing count reuses a few cached GL buffers instead of making one per size. (The crashes first blamed on this
     were the game's particle pool overflowing at high FPS: main.c pool guard.) SWR_VB_FULL_RANGE=1 = old */
  if(g_vb_full<0) g_vb_full=getenv("SWR_VB_FULL_RANGE")!=NULL;
  u32 imx=~0u; int idx_bound=0; GLuint idx_id=0; size_t idx_off=0;
  if(indexed && topology!=7){ u32 fmt=r[0x5F6]; u32 isz= fmt==0? 1 : fmt==1? 2 : 4; u64 ia=((u64)r[0x5F2]<<32)|r[0x5F3];
    idx_id=buf_cached(GL_ELEMENT_ARRAY_BUFFER,ia+(u64)first*isz,(u64)count*isz); idx_bound=1; idx_off= g_vbc_last? g_vbc_last->off : 0;   /* just this draw's range */
    if(!g_vb_full) imx=index_max(g_vbc_last,ia+(u64)first*isz,count,isz,r[0x591]? r[0x592] : ~0u); }
  /* attrib state cache for g_vao */
  static u32 va_en; static u32 va_key[16][8]; static int va_const[16];
  if(g_va_inval){ g_va_inval=0; memset(va_key,0,sizeof va_key); }
#define VA_OFF(i_) do{ if(va_en&(1u<<(i_))){ glDisableVertexAttribArray(i_); va_en&=~(1u<<(i_)); } }while(0)
  for(int i=0;i<16;i++){
    if(!(used&(1u<<i))){ VA_OFF(i); continue; }
    u32 a=r[0x458+i]; u32 buf=a&31; int constant=(a>>6)&1; u32 off=(a>>7)&0x3FFF; u32 size=(a>>21)&0x3F, ty=(a>>27)&7; int bgra=(a>>31)&1;
    u32* va=&r[0x700+buf*4];
    if(constant || !(va[0]&0x1000)){ VA_OFF(i); if(!va_const[i]){ glVertexAttrib4f(i,0,0,0,1); va_const[i]=1; } continue; }
    u64 start=((u64)va[1]<<32)|va[2]; u64 lim=((u64)r[0x7C0+buf*2]<<32)|r[0x7C1+buf*2]; u32 stride=va[0]&0xFFF;
    u64 len= lim>=start? lim-start+1 : 0; if(len>64u<<20) len=64u<<20;
    if(!len) { VA_OFF(i); continue; }
    if(!g_vb_full){ u32 dv= r[0x620+buf]? (va[3]? va[3] : 1) : 0; u64 hi=~0ull;
      if(dv) hi=(u64)base_instance+((u64)instances+dv-1)/dv;   /* instanced: GL reads element base_instance + instance/divisor */
      else if(!indexed) hi=(u64)first+count;
      else if(topology!=7 && imx!=~0u && (int)base_vertex>=0) hi=(u64)imx+base_vertex+1;
      if(hi!=~0ull){ hi=hi*stride+off+16;   /* past the last element read (an attribute is at most 16 bytes) */
        u64 b=4096; while(b<hi) b<<=1;
        if(b<len) len=b; } }
    GLuint vbid=buf_cached(GL_ARRAY_BUFFER,start,len); if(g_vbc_last) off+=g_vbc_last->off;
    if(g_vbt_on<0) g_vbt_on=getenv("SWR_TRACE_VB")!=NULL;
    if(g_vbt_on>0){ VbTr* t=vbt_get(start,len);
      if(t){ u32 dv= r[0x620+buf]? (va[3]? va[3] : 1) : 0; u64 hi;
        t->draws++; t->stride=stride; if(indexed) t->idraws++;
        if(dv) hi=((u64)base_instance+((u64)instances+dv-1)/dv)*stride;
        else if(!indexed) hi=((u64)first+count)*stride;
        else { u32 fmt=r[0x5F6]; u32 isz= fmt==0? 1 : fmt==1? 2 : 4; u64 ia=((u64)r[0x5F2]<<32)|r[0x5F3]; u32 mx=0;
          u8* ip=gmem_ptr(ia+(u64)first*isz,(u64)count*isz);
          if(ip) for(u32 k=0;k<count;k++){ u32 v= isz==1? ip[k] : isz==2? ((u16*)ip)[k] : ((u32*)ip)[k]; if(v>mx && v!=0xFFFFFFFFu && !(isz==2 && v==0xFFFF)) mx=v; }
          else mx=(u32)(len/(stride? stride : 1));
          hi=((u64)mx+base_vertex+1)*stride; }
        if(hi>t->need) t->need=hi; } }
    u32 cnt=attr_count(size), bits=attr_bits(size);
    GLenum gt; GLboolean norm= ty==1||ty==2;
    if(size==0x30) gt= ty==1? GL_INT_2_10_10_10_REV : GL_UNSIGNED_INT_2_10_10_10_REV;
    else if(size==0x31) gt=GL_UNSIGNED_INT_10F_11F_11F_REV;
    else if(ty==7) gt= bits==32? GL_FLOAT : GL_HALF_FLOAT;
    else if(ty==1||ty==3||ty==6) gt= bits==32? GL_INT : bits==16? GL_SHORT : GL_BYTE;
    else gt= bits==32? GL_UNSIGNED_INT : bits==16? GL_UNSIGNED_SHORT : GL_UNSIGNED_BYTE;
    GLint gcnt= (bgra && cnt==4)? GL_BGRA : (GLint)cnt; if(gcnt==GL_BGRA) norm=GL_TRUE;
    u32 div= r[0x620+buf]? (va[3]? va[3] : 1) : 0;
    u32 key[8]={vbid,(u32)gcnt,gt,(u32)norm|((ty==3||ty==4)? 2u : 0u),stride,off,div,cnt};
    if(!(va_en&(1u<<i))){ glEnableVertexAttribArray(i); va_en|=1u<<i; }
    va_const[i]=0;
    if(memcmp(va_key[i],key,sizeof key)){ memcpy(va_key[i],key,sizeof key);
      if(ty==3||ty==4) glVertexAttribIPointer(i,cnt,gt,stride,(void*)(size_t)off);
      else glVertexAttribPointer(i,gcnt,gt,norm,stride,(void*)(size_t)off);
      glVertexAttribDivisor(i,div); }
  }
  g_tm[TM_BUF]+=plat_ns()-tb0_; tb0_=plat_ns();
  if(g_vbt_on>0) vbt_report();
  GLenum mode=topo(topology);
  if(g_dc_on) dc_draw(r,vs,fs,topology);
  int fu_=fu_before(r,vs,fs,mode); if(st_) st_step(4,vs,fs);
  int db_=db_begin(r);
  if(topology==7 || topology==8 || topology==9){ mode=GL_TRIANGLE_FAN; if(topology==7) mode=GL_TRIANGLES; if(topology==8) mode=GL_TRIANGLE_STRIP; }   /* quad strip = tri strip */
  if(indexed){
    u32 fmt=r[0x5F6]; u32 isz= fmt==0? 1 : fmt==1? 2 : 4; u64 ia=((u64)r[0x5F2]<<32)|r[0x5F3];
    u64 ilen=((u64)first+count)*isz; u8* src=NULL;   /* 64-bit: first+count can wrap */
    if(topology==7){ src=gmem_ptr(ia,ilen); if(!src){ if(g_stage_cap<ilen){ u8* nb=realloc(g_stage_buf,ilen); if(!nb) return; g_stage_buf=nb; g_stage_cap=ilen; } gmem_read(ia,g_stage_buf,ilen); src=g_stage_buf; } }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,g_ibuf);
    GLenum it= isz==1? GL_UNSIGNED_BYTE : isz==2? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT;
    if(topology==7){ /* quads -> tris */
      u32 nq=count/4; u32* idx=malloc((size_t)nq*6*4); if(!idx) return;
      for(u32 k=0;k<nq;k++){ u32 v[4]; for(int j=0;j<4;j++){ u64 o=((u64)first+(u64)k*4+j)*isz; v[j]= isz==1? src[o] : isz==2? *(u16*)(src+o) : *(u32*)(src+o); }
        u32 t6[6]={v[0],v[1],v[2],v[0],v[2],v[3]}; memcpy(idx+k*6,t6,24); }
      glBufferData(GL_ELEMENT_ARRAY_BUFFER,(GLsizeiptr)nq*24,idx,GL_STREAM_DRAW); free(idx);
      glDrawElementsInstancedBaseVertexBaseInstance(GL_TRIANGLES,nq*6,GL_UNSIGNED_INT,0,instances,(GLint)base_vertex,base_instance);
    } else {
      if(idx_bound) glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,idx_id);   /* read and uploaded before the attributes */
      else { buf_cached(GL_ELEMENT_ARRAY_BUFFER,ia+(u64)first*isz,(u64)count*isz); idx_off= g_vbc_last? g_vbc_last->off : 0; }   /* just this draw's range */
      glDrawElementsInstancedBaseVertexBaseInstance(mode,count,it,(void*)idx_off,instances,(GLint)base_vertex,base_instance);
      if(dlg_capture_begin(r,vs,mode,(int)topology,1,first,count,base_vertex,base_instance,instances)){   /* TAA/DLAA positions: a second, vertex-only run */
        glEnable(GL_RASTERIZER_DISCARD); glDrawElementsInstancedBaseVertexBaseInstance(mode,count,it,(void*)idx_off,instances,(GLint)base_vertex,base_instance);
        glDisable(GL_RASTERIZER_DISCARD); dlg_capture_end(); }
    }
  } else {
    if(topology==7){ u32 nq=count/4; u32* idx=malloc((size_t)nq*24+4); for(u32 k=0;k<nq;k++){ u32 b=first+k*4; u32 t6[6]={b,b+1,b+2,b,b+2,b+3}; memcpy(idx+k*6,t6,24); }
      glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,g_ibuf); glBufferData(GL_ELEMENT_ARRAY_BUFFER,(GLsizeiptr)nq*24,idx,GL_STREAM_DRAW); free(idx);
      glDrawElementsInstancedBaseVertexBaseInstance(GL_TRIANGLES,nq*6,GL_UNSIGNED_INT,0,instances,0,base_instance); }
    else { glDrawArraysInstancedBaseInstance(mode,first,count,instances,base_instance);
      if(dlg_capture_begin(r,vs,mode,(int)topology,0,first,count,0,base_instance,instances)){
        glEnable(GL_RASTERIZER_DISCARD); glDrawArraysInstancedBaseInstance(mode,first,count,instances,base_instance);
        glDisable(GL_RASTERIZER_DISCARD); dlg_capture_end(); } }
  }
  if(db_) db_put(0,0,1);
  if(fu_) fu_after();
  if(st_){ st_step(5,vs,fs); st_step(6,vs,fs); }
  if(g_dc_on) dc_post(2,NULL);
  if(g_fsr.redir) fsr_upscale();
  g_tm[TM_DRAW]+=plat_ns()-tb0_; if(g_ps.on>0){ g_ps.draws++; g_ps.vs=vs->hash; g_ps.fs=fs->hash; }
  tr_draw(ch,vs,fs,code+r[0x801+1*0x10],(r[0x800+5*0x10]&1)? code+r[0x801+5*0x10] : 0,indexed,topology,count,instances);
}

void r3d_clear_gl(GpuChannel* ch, u32 v){ state_dirty(); g_tmap_gen++;
  u32* r=ch->r3d; st_clears++;
  u32 rt=(v>>6)&15;
  g_clear_layer=(int)((v>>10)&0x7FF); bind_framebuffer(ch); g_clear_layer=-1; ds_update();
  if(r[0x43E]&0x10 && (r[0x380]&1)){ u32 xs=r[0x381], ys=r[0x382]; glEnable(GL_SCISSOR_TEST); glScissorIndexed(0,(GLint)((xs&0xFFFF)*g_ds),(GLint)((ys&0xFFFF)*g_ds),(GLsizei)(((xs>>16)-(xs&0xFFFF))*g_ds+0.5f),(GLsizei)(((ys>>16)-(ys&0xFFFF))*g_ds+0.5f)); }
  else glDisable(GL_SCISSOR_TEST);
  if(v&0x3C){ Tex* t= rt<8? g_rt[rt] : NULL;
    if(!t && rt<8){ /* clear targets an RT that isn't bound (Kirby does this): clear the texture directly */
      u32* q=&r[0x200+rt*0x10]; u64 a=((u64)q[0]<<32)|q[1];
      if(a && q[2] && q[3] && q[4]){ Tex* ct=rt_texture(a,q[2],q[3],q[4],q[5],0);
        static PFNGLCLEARTEXIMAGEPROC p_cti; if(!p_cti) p_cti=(PFNGLCLEARTEXIMAGEPROC)backend_gl_proc("glClearTexImage");
        if(ct && p_cti && !ct->f.depth){ float cc[4]; memcpy(cc,&r[0x360],16);
          if(ct->f.is_int){ GLuint ui[4]={(GLuint)cc[0],(GLuint)cc[1],(GLuint)cc[2],(GLuint)cc[3]}; p_cti(ct->id,0,ct->f.fmt,GL_UNSIGNED_INT,ui); }
          else p_cti(ct->id,0,GL_RGBA,GL_FLOAT,cc);
          ct->wgen++; static int said; if(!said){ said=1; LOG("gpu: clear of a RT outside the active list: cleared directly\n"); } } } }
    /* single float RT with color + depth (+stencil): one glClear so the driver can fast clear it all at once */
    static int nomerge=-1;
    if(t && rt==0 && g_nrt==1 && !t->f.is_int && (v&0x3C)==0x3C && (v&1) && g_zt && !env_on(&nomerge,"SWR_NO_CLEARMERGE")){
      float cc[4], dz; memcpy(cc,&r[0x360],16); memcpy(&dz,&r[0x364],4);
      glColorMaski(0,1,1,1,1); glClearColor(cc[0],cc[1],cc[2],cc[3]); glDepthMask(GL_TRUE); glClearDepth((double)dz);
      GLbitfield m=GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT;
      if((v&2) && g_zt->f.fmt==GL_DEPTH_STENCIL){ glStencilMaskSeparate(GL_FRONT_AND_BACK,0xFF); glClearStencil((GLint)r[0x368]); m|=GL_STENCIL_BUFFER_BIT; }
      glClear(m); v&=~3u; t=NULL; }
    if(t){ glColorMaski(rt,(v>>2)&1,(v>>3)&1,(v>>4)&1,(v>>5)&1); float cc[4]; memcpy(cc,&r[0x360],16);
      if(t->f.is_int){ GLuint ui[4]={(GLuint)cc[0],(GLuint)cc[1],(GLuint)cc[2],(GLuint)cc[3]}; glClearBufferuiv(GL_COLOR,rt,ui); }
      else glClearBufferfv(GL_COLOR,rt,cc); } }
  if(g_tr_on && g_tr_n<6000){ g_tr_n++; float cc[4]; memcpy(cc,&r[0x360],16); char nm[40]; Tex* t= rt<8? g_rt[rt] : NULL;
    { float dz; memcpy(&dz,&r[0x364],4); trace_note("#%d CLEAR rt%u %llx mask=%x color=(%.2f,%.2f,%.2f,%.2f) depth=%.9g z=%llx\n",g_tr_n,rt,(unsigned long long)(t?t->gva:0),v&0x3F,cc[0],cc[1],cc[2],cc[3],dz,(unsigned long long)(g_zt?g_zt->gva:0)); }
    if(v&0x3C){ tr_thumb(t,nm); trace_note("  result: %s\n",nm); } }
  if((v&3) && g_zt){ float dz; memcpy(&dz,&r[0x364],4); glDepthMask(GL_TRUE); glStencilMaskSeparate(GL_FRONT_AND_BACK,0xFF);
    if((v&3)==3 && g_zt->f.fmt==GL_DEPTH_STENCIL) glClearBufferfi(GL_DEPTH_STENCIL,0,dz,(GLint)r[0x368]);
    else if(v&1) glClearBufferfv(GL_DEPTH,0,&dz); else { GLint s=(GLint)r[0x368]; glClearBufferiv(GL_STENCIL,0,&s); } }
  if((v&3) && g_lo!=1.0f && !g_zt && g_fsr.zcut){   /* FSR: the depth has another size than the colour target: its own framebuffer */
    Tex* z=g_fsr.zcut; int ds= z->f.fmt==GL_DEPTH_STENCIL; GLenum none=GL_NONE, att= ds? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT; float dz, k=TSF(z); memcpy(&dz,&r[0x364],4);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,att,GL_TEXTURE_2D,z->id,0); glDrawBuffers(1,&none);
    if(r[0x43E]&0x10 && (r[0x380]&1)){ u32 xs=r[0x381], ys=r[0x382]; glScissorIndexed(0,(GLint)((xs&0xFFFF)*k),(GLint)((ys&0xFFFF)*k),(GLsizei)(((xs>>16)-(xs&0xFFFF))*k+0.5f),(GLsizei)(((ys>>16)-(ys&0xFFFF))*k+0.5f)); }
    glDepthMask(GL_TRUE); glStencilMaskSeparate(GL_FRONT_AND_BACK,0xFF); z->wgen++;
    if((v&3)==3 && ds) glClearBufferfi(GL_DEPTH_STENCIL,0,dz,(GLint)r[0x368]);
    else if(v&1) glClearBufferfv(GL_DEPTH,0,&dz); else if(ds){ GLint s=(GLint)r[0x368]; glClearBufferiv(GL_STENCIL,0,&s); }
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,att,GL_TEXTURE_2D,0,0); { GLenum c0=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&c0); } glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); }
}

/* ============================================================ present */
static GLuint g_blit_prog, g_cpu_tex; static int g_cpu_w, g_cpu_h;
/* Final scale to the window when the game image is larger (resolution > 1): one bilinear tap per pixel skips
   source pixels and moving detail shimmers. Average a 4x4 grid of bilinear taps over each pixel's footprint
   instead (covers every source pixel up to 8 texels per pixel). At 1:1 or upscaling it is a single tap. */
static GLuint g_down_prog; static GLint g_down_xf=-1, g_down_px=-1;
/* px.z = 1: anti-aliasing (ini antialiasing=1), FXAA 3.11 quality (12 taps of edge search) on the game image's own
   texels, on the gamma-encoded values as FXAA expects; only where no supersampling already averages the image */
int g_opt_aa;
/* px.w > 0: sharpening (ini sharpening=1..100), contrast-adaptive like AMD CAS: each pixel minus a share of its four
   neighbours, the share scaled down where the neighbourhood is already near black or white, so no halos or clipping.
   Neighbours one window pixel away (the picture as it is shown, after downscale or FXAA) */
int g_opt_sharp;
/* the sharpening the final pass applies: the setting, or a light 30 with TAA when it is Off (TAA averages jittered frames,
   which softens like any TAA; Unreal's TAA and DLAA sharpen too). Also the native Vulkan present pass (hdr.c) */
/* TAA used to switch on light sharpening (30) by itself: it made shot flashes and small lights flicker on the background
   (MEASURED, frame-to-frame change in a still room: TAA off 0.69, TAA + 30 0.88, TAA alone 0.73). Only the setting now;
   SWR_TAA_AUTOSHARP=N (tests) restores it */
int swr_sharp(void){ extern int g_opt_taa; static int as=-1; if(as<0){ const char* e=getenv("SWR_TAA_AUTOSHARP"); as= e? atoi(e) : 0; }
  return g_opt_sharp>0? g_opt_sharp : g_opt_taa? as : 0; }
/* Picture rows ([Graphics] colour_filter, brightness, contrast, flash_damping): one last step in the final pass, after the scale, FXAA and sharpening, on
   the display-encoded picture as shown. The F1 menu and the FPS counter are drawn after it and stay as they are. The
   native Vulkan present pass runs the same step (snxvk hdr.c, shaders/hdr_out.frag keeps a copy of PIC_GLSL). With
   every row at its default the step is skipped: the picture is the one without it. The uniform vec4 pic has one slot
   per row (0 = off):
   pic.x  colour filter: 0 off, 1 protanopia, 2 deuteranopia, 3 tritanopia. Daltonize, not simulate: the colour is
          simulated as that viewer sees it (Machado, Oliveira and Fernandes 2009, severity 1, linear light), and the
          difference the viewer loses is moved into channels the viewer still tells apart (Fidaner, Lin and Ozguven 2005:
          red's loss into green and blue for protanopia and deuteranopia, blue's into red and green for tritanopia)
   pic.y  brightness: a power curve on the display-encoded value, so black stays black and white stays white; the
          setting 50..150 (100 = as the game draws it) is the exponent 2^((100-b)/100) minus 1: 150 lifts the shadows
          (exponent 0.71), 50 darkens them (1.41)
   pic.z  contrast: an S-curve around mid grey that keeps black black and white white (power curves on each half,
          exponent = the setting 50..150 / 100; pic.z is that minus 1). A straight line around mid grey would lift
          black to grey below 100, and with it the black bars the native Vulkan present pass draws over
   pic.w  flash damping: 1 = on. A compute pass (FD_CS) measures the picture about to be shown on a 64x64 grid and
          keeps what the screen showed last, all on the GPU: no read back, so the frame that flashes is already
          limited. A darker picture shows as it is. A brighter one may rise only so fast; the rest of the rise is taken
          away by scaling the picture's linear light (the gain the pass leaves in its result's .g). Two measures, the
          lower gain counts:
          - the mean luminance (linear light, Rec. 709 weights) may rise PIC_FLASH_RISE of white per second: a
            full-screen change of 20 cd/m2 at 200 nits for white (0.1) takes at least 1/3 s, so no more than three
            such flashes a second, the line ITU-R BT.1702 draws (a flash is a pair of opposite changes of 20 cd/m2 or
            more; more than three a second is a hazard);
          - the mean lightness (each sample's cube root, like CIE L*) may rise PIC_FLASH_RISE_L per second, so black
            to white takes 2 s. The linear mean alone misses what the eye sees: a dark shot with bright details has a
            high linear mean, and a cut from it to a white frame stayed a grey flash (MEASURED 2026-12-02 in the
            intro's white cuts: the recorded mean luma still jumped 37 -> 71 of 255 in one frame).
          Scaling linear light by g scales each sample's lightness by the cube root of g, so both measures of the
          picture shown follow from the gain; they are what the next frame is compared with. Small bright things
          (shots, sparks) barely move either mean and stay as they are */
int g_opt_flash;
#define PIC_FLASH_RISE 0.3f
#define PIC_FLASH_RISE_L 0.5f
/* flash damping, once per presented frame: fr[0] the most the mean luminance may rise in this frame, fr[2] the mean
   lightness, fr[1] 1 when the damping starts again from the picture as it is (the first frame, or after more than a
   second without one) */
void swr_flash_step(float fr[4]){ static u64 last; u64 now=plat_ns(), d= last? now-last : 0; last=now;
  fr[1]= !d || d>1000000000ull? 1.0f : 0.0f; fr[0]= fr[1]>0.0f? 0.0f : PIC_FLASH_RISE*(float)d/1e9f; fr[2]= fr[1]>0.0f? 0.0f : PIC_FLASH_RISE_L*(float)d/1e9f; fr[3]=0.0f; }
int g_opt_cfilter;
int g_opt_bright=100, g_opt_contrast=100;
#define PIC_GLSL \
  "vec3 pic_lin(vec3 c){ return mix(c/12.92,pow((c+0.055)/1.055,vec3(2.4)),step(vec3(0.04045),c)); }\n" \
  "vec3 pic_enc(vec3 c){ return mix(c*12.92,1.055*pow(c,vec3(1.0/2.4))-0.055,step(vec3(0.0031308),c)); }\n" \
  "vec3 picture(vec3 c, vec4 p, float gain){ c=clamp(c,0.0,1.0);\n" \
  " if(p.x>0.5){ vec3 l=pic_lin(c);\n" \
  "  mat3 m= p.x<1.5? mat3(0.152286,1.052583,-0.204868, 0.114503,0.786281,0.099216, -0.003882,-0.048116,1.051998)\n" \
  "        : p.x<2.5? mat3(0.367322,0.860646,-0.227968, 0.280085,0.672501,0.047413, -0.011820,0.042940,0.968881)\n" \
  "        :          mat3(1.255528,-0.076749,-0.178779, -0.078411,0.930809,0.147602, 0.004733,0.691367,0.303900);\n" \
  "  vec3 e=l-l*m;   /* l*m = the matrix (written row by row) times l: what this viewer sees */\n" \
  "  vec3 d= p.x<2.5? vec3(0.0,0.7*e.r+e.g,0.7*e.r+e.b) : vec3(e.r+0.7*e.b,e.g+0.7*e.b,0.0);\n" \
  "  c=pic_enc(clamp(l+d,0.0,1.0)); }\n" \
  " if(p.y!=0.0) c=pow(c,vec3(p.y+1.0));\n" \
  " if(p.z!=0.0) c=mix(0.5*pow(2.0*c,vec3(p.z+1.0)),1.0-0.5*pow(2.0-2.0*c,vec3(p.z+1.0)),step(vec3(0.5),c));\n" \
  " if(p.w>0.5) c=pic_enc(pic_lin(c)*gain);\n" \
  " return c; }\n"
/* the picture step's uniform; 0 = the step is skipped (all rows at their defaults) */
int swr_pic(float v[4]){
  int f= g_opt_cfilter>=1 && g_opt_cfilter<=3? g_opt_cfilter : 0;
  int b= g_opt_bright<50? 50 : g_opt_bright>150? 150 : g_opt_bright, k= g_opt_contrast<50? 50 : g_opt_contrast>150? 150 : g_opt_contrast;
  v[0]=(float)f; v[1]=b==100? 0.0f : powf(2.0f,(float)(100-b)/100.0f)-1.0f; v[2]=k==100? 0.0f : (float)k/100.0f-1.0f; v[3]=g_opt_flash? 1.0f : 0.0f;
  { static int was=-1; if(f!=was){ was=f; static const char* nm[4]={"off","protanopia","deuteranopia","tritanopia"};
      LOG("picture: colour filter %s\n",nm[f]); } }
  { static int wb=-1, wk=-1; if(b!=wb || k!=wk){ wb=b; wk=k;
      LOG("picture: brightness %d, contrast %d\n",b,k); } }
  { static int wd=-1; if(g_opt_flash!=wd){ wd=g_opt_flash;
      LOG("picture: flash damping %s\n",g_opt_flash? "on" : "off"); } }
  return v[0]!=0.0f || v[1]!=0.0f || v[2]!=0.0f || v[3]!=0.0f; }
/* flash damping's measure (pic.w above): one work group; its result in a 1x1 image: the mean luminance shown, the gain,
   the mean luminance measured, the mean lightness shown. The native Vulkan present pass runs a copy (snxvk
   shaders/flash.comp) */
static const char* FD_CS="#version 430 core\nlayout(local_size_x=16,local_size_y=16) in;\n"
  "layout(binding=0) uniform sampler2D t; layout(binding=0,rgba32f) uniform image2D st; uniform vec4 xf, fr;   /* fr.x most rise (linear), fr.z (lightness), fr.y 1 = start again */\n"
  "shared vec2 s[256];\n"
  "float lum(vec3 c){ c=mix(c/12.92,pow((c+0.055)/1.055,vec3(2.4)),step(vec3(0.04045),c)); return dot(c,vec3(0.2126,0.7152,0.0722)); }\n"
  "void main(){ uint i=gl_LocalInvocationIndex; vec2 a=vec2(0.0);\n"
  " for(int y=0;y<4;y++) for(int x=0;x<4;x++){ vec2 g=(vec2(gl_LocalInvocationID.xy*4u+uvec2(x,y))+0.5)/64.0; float l=lum(clamp(textureLod(t,xf.xy+g*xf.zw,0.0).rgb,0.0,1.0)); a+=vec2(l,pow(l,1.0/3.0)); }\n"
  " s[i]=a; memoryBarrierShared(); barrier();\n"
  " for(uint k=128u;k>0u;k>>=1){ if(i<k) s[i]+=s[i+k]; memoryBarrierShared(); barrier(); }\n"
  " if(i==0u){ float m=s[0].x/4096.0, q=s[0].y/4096.0; vec4 o= fr.y>0.5? vec4(m,1.0,m,q) : imageLoad(st,ivec2(0)); float g=1.0;\n"
  "  if(m>o.x+fr.x) g=min(g,(o.x+fr.x)/m);\n"
  "  if(q>o.w+fr.z) g=min(g,pow((o.w+fr.z)/q,3.0));\n"
  "  imageStore(st,ivec2(0),vec4(m*g, g, m, q*pow(g,1.0/3.0))); } }";
static const char* DOWN_FS="#version 430 core\nin vec2 uv; out vec4 o; layout(binding=0) uniform sampler2D t; uniform vec4 px;\n"
  "float L(vec2 p){ return dot(texture(t,p).rgb,vec3(0.299,0.587,0.114)); }\n"
  "vec3 fxaa(vec2 uv){ vec2 rc=1.0/vec2(textureSize(t,0)); vec3 rgbM=texture(t,uv).rgb; float M=dot(rgbM,vec3(0.299,0.587,0.114));\n"
  " float N=L(uv+vec2(0,-rc.y)), S=L(uv+vec2(0,rc.y)), E=L(uv+vec2(rc.x,0)), W=L(uv+vec2(-rc.x,0));\n"
  " float mx=max(max(N,W),max(E,max(S,M))), mn=min(min(N,W),min(E,min(S,M))), range=mx-mn;\n"
  " if(range<max(0.0312,mx*0.125)) return rgbM;\n"
  " float NW=L(uv+vec2(-rc.x,-rc.y)), NE=L(uv+vec2(rc.x,-rc.y)), SW=L(uv+vec2(-rc.x,rc.y)), SE=L(uv+vec2(rc.x,rc.y));\n"
  " float NS=N+S, WE=W+E, subNSWE=NS+WE, eH1=-2.0*M+NS, eV1=-2.0*M+WE, NESE=NE+SE, NWNE=NW+NE, eH2=-2.0*E+NESE, eV2=-2.0*N+NWNE;\n"
  " float NWSW=NW+SW, SWSE=SW+SE, eH4=abs(eH1)*2.0+abs(eH2), eV4=abs(eV1)*2.0+abs(eV2), eH3=-2.0*W+NWSW, eV3=-2.0*S+SWSE;\n"
  " float eH=abs(eH3)+eH4, eV=abs(eV3)+eV4; bool horz=eH>=eV; float len=horz? rc.y : rc.x;\n"
  " float subA=subNSWE*2.0+NWSW+NESE; if(!horz){ N=W; S=E; } float subB=subA*(1.0/12.0)-M;\n"
  " float gN=N-M, gS=S-M, lNN=N+M, lSS=S+M; bool pairN=abs(gN)>=abs(gS); float grad=max(abs(gN),abs(gS)); if(pairN) len=-len;\n"
  " float subC=clamp(abs(subB)/range,0.0,1.0); vec2 posB=uv; vec2 off=horz? vec2(rc.x,0.0) : vec2(0.0,rc.y);\n"
  " if(!horz) posB.x+=len*0.5; else posB.y+=len*0.5; vec2 pN=posB-off, pP=posB+off; float subD=-2.0*subC+3.0, subE=subC*subC;\n"
  " if(!pairN) lNN=lSS; float gsc=grad*0.25, MM=M-lNN*0.5, subF=subD*subE; bool mLT0=MM<0.0;\n"
  " float eN=L(pN)-lNN*0.5, eP=L(pP)-lNN*0.5; bool dN=abs(eN)>=gsc, dP=abs(eP)>=gsc;\n"
  " const float st[11]=float[](1.5,2.0,2.0,2.0,2.0,4.0,8.0,8.0,8.0,8.0,8.0);\n"
  " for(int i=0;i<11 && !(dN&&dP);i++){ if(!dN){ pN-=off*st[i]; eN=L(pN)-lNN*0.5; dN=abs(eN)>=gsc; } if(!dP){ pP+=off*st[i]; eP=L(pP)-lNN*0.5; dP=abs(eP)>=gsc; } }\n"
  " float dstN= horz? uv.x-pN.x : uv.y-pN.y, dstP= horz? pP.x-uv.x : pP.y-uv.y;\n"
  " bool goodN=(eN<0.0)!=mLT0, goodP=(eP<0.0)!=mLT0; float spanLen=dstP+dstN; bool dirN=dstN<dstP; float dst=min(dstN,dstP);\n"
  " bool good=dirN? goodN : goodP; float subG=subF*subF, pxOff=dst*(-1.0/spanLen)+0.5, subH=subG*0.75;\n"
  " float o2=max(good? pxOff : 0.0,subH); vec2 p=uv; if(!horz) p.x+=o2*len; else p.y+=o2*len; return texture(t,p).rgb; }\n"
  "vec3 cas(vec3 c,vec3 n,vec3 s,vec3 e,vec3 w,float k){ vec3 mn=min(c,min(min(n,s),min(e,w))), mx=max(c,max(max(n,s),max(e,w)));\n"
  " vec3 a=sqrt(clamp(min(mn,1.0-mx)/max(mx,vec3(1e-4)),0.0,1.0)); vec3 wt=-a*mix(0.125,0.2,k); return clamp((c+(n+s+e+w)*wt)/(1.0+4.0*wt),0.0,1.0); }\n"
  "vec3 pick(vec2 p){ vec2 r=px.xy*vec2(textureSize(t,0)); if(max(r.x,r.y)<=1.05) return texture(t,p).rgb;\n"
  " vec3 c=vec3(0.0);\n"
  " if(max(r.x,r.y)<=2.05){ for(int j=0;j<2;j++) for(int i=0;i<2;i++) c+=texture(t,p+((vec2(i,j)+0.5)*0.5-0.5)*px.xy).rgb; return c*0.25; }   /* up to 2:1, 4 bilinear taps cover it */\n"
  " for(int j=0;j<4;j++) for(int i=0;i<4;i++) c+=texture(t,p+((vec2(i,j)+0.5)*0.25-0.5)*px.xy).rgb; return c*(1.0/16.0); }\n"
  "void main(){ vec2 r=px.xy*vec2(textureSize(t,0)); bool one=max(r.x,r.y)<=1.05;\n"
  " vec3 c= one&&px.z>0.5? fxaa(uv) : pick(uv);\n"
  " if(px.w>0.0){ vec2 d=one? 1.0/vec2(textureSize(t,0)) : px.xy;\n"
  "  vec3 n=texture(t,uv+vec2(0,-d.y)).rgb, s=texture(t,uv+vec2(0,d.y)).rgb, e=texture(t,uv+vec2(d.x,0)).rgb, w=texture(t,uv+vec2(-d.x,0)).rgb;\n"
  "  c=cas(c,n,s,e,w,px.w); }\n"
  " o=vec4(c,1.0); }";
static GLuint g_last_present_tex; static int g_last_flip, g_last_w, g_last_h; static int g_last_is_rt;
static const char* BLIT_VS_ES="#version 310 es\nprecision highp float;\nout vec2 uv; uniform vec4 xf; void main(){ vec2 p=vec2(float(gl_VertexID&1)*2.0-1.0,float(gl_VertexID>>1)*2.0-1.0); uv=(p*0.5+0.5)*xf.zw+xf.xy; gl_Position=vec4(p,0.0,1.0); }";
static const char* BLIT_FS_ES="#version 310 es\nprecision highp float;\nin vec2 uv; out vec4 o; layout(binding=0) uniform highp sampler2D t; void main(){ o=vec4(texture(t,uv).rgb,1.0); }";
static const char* BLIT_VS="#version 430 core\nout vec2 uv; uniform vec4 xf; void main(){ vec2 p=vec2((gl_VertexID&1)*2.0-1.0,(gl_VertexID>>1)*2.0-1.0); uv=(p*0.5+0.5)*xf.zw+xf.xy; gl_Position=vec4(p,0.0,1.0); }";
static const char* BLIT_FS="#version 430 core\nin vec2 uv; out vec4 o; layout(binding=0) uniform sampler2D t; void main(){ o=vec4(texture(t,uv).rgb,1.0); }";
volatile i32 g_vi_crop[4]; volatile u32 g_vi_transform;   /* crop/transform from QueueBuffer */
#ifdef _WIN32
/* ============================================================ F7 recorder
   each presented frame gets converted to NV12 (BT.709) on the GPU at window size, same letterboxing as on
   screen. read back through a PBO two frames later so the GPU thread never waits. Windows does the H.264
   encode on its own thread */
extern volatile int g_rec_toggle; extern void backend_rec_state(int on);
extern int rec_open(const wchar_t* path, int w, int h, int fps); extern void rec_frame(const u8* nv12, i64 t100, i64 dur100); extern void rec_close(void);
#define REC_N 3
extern volatile int g_vt_on; extern int g_opt_rec_fps; extern u64 guest_ns(void); static u64 g_rec_n, g_rec_vt0, g_rec_lastts;
static int g_rec_on, g_rec_w, g_rec_h; static u64 g_rec_t0, g_rec_last; static u32 g_rec_k; static u64 g_rec_out, g_rec_base; static int g_rec_have;
static GLuint g_rec_fbo[2], g_rec_tex[2], g_rec_prog[2], g_rec_pbo[REC_N]; static GLsync g_rec_sync[REC_N]; static u64 g_rec_ts[REC_N];
static PFNGLMAPBUFFERRANGEPROC p_rmap; static PFNGLUNMAPBUFFERPROC p_runmap; static PFNGLFENCESYNCPROC p_rfs; static PFNGLCLIENTWAITSYNCPROC p_rcws; static PFNGLDELETESYNCPROC p_rds;
static const char* REC_VS="#version 430 core\nout vec2 uv; uniform vec4 xf; void main(){ vec2 p=vec2((gl_VertexID&1)*2.0-1.0,(gl_VertexID>>1)*2.0-1.0); vec2 q=p*0.5+0.5; q.y=1.0-q.y; uv=q*xf.zw+xf.xy; gl_Position=vec4(p,0.0,1.0); }";
static const char* REC_FS_Y="#version 430 core\nin vec2 uv; out vec4 o; layout(binding=0) uniform sampler2D t; void main(){ vec3 c=clamp(texture(t,uv).rgb,0.0,1.0); o=vec4(16.0/255.0+dot(c,vec3(0.2126,0.7152,0.0722))*(219.0/255.0)); }";
static const char* REC_FS_UV="#version 430 core\nin vec2 uv; out vec4 o; layout(binding=0) uniform sampler2D t; void main(){ vec3 c=clamp(texture(t,uv).rgb,0.0,1.0);\n"
  " o=vec4(128.0/255.0+dot(c,vec3(-0.1146,-0.3854,0.5))*(224.0/255.0), 128.0/255.0+dot(c,vec3(0.5,-0.4542,-0.0458))*(224.0/255.0), 0.0, 0.0); }";

static void rec_gl_free(void){
  for(int i=0;i<REC_N;i++){ if(g_rec_sync[i]){ p_rds(g_rec_sync[i]); g_rec_sync[i]=0; } }
  glDeleteBuffers(REC_N,g_rec_pbo); glDeleteFramebuffers(2,g_rec_fbo); glDeleteTextures(2,g_rec_tex); memset(g_rec_pbo,0,sizeof g_rec_pbo); memset(g_rec_fbo,0,sizeof g_rec_fbo); memset(g_rec_tex,0,sizeof g_rec_tex); }

static void rec_start(void){
  if(!p_rmap){ p_rmap=(PFNGLMAPBUFFERRANGEPROC)backend_gl_proc("glMapBufferRange"); p_runmap=(PFNGLUNMAPBUFFERPROC)backend_gl_proc("glUnmapBuffer");
    p_rfs=(PFNGLFENCESYNCPROC)backend_gl_proc("glFenceSync"); p_rcws=(PFNGLCLIENTWAITSYNCPROC)backend_gl_proc("glClientWaitSync"); p_rds=(PFNGLDELETESYNCPROC)backend_gl_proc("glDeleteSync"); }
  if(!p_rmap || !p_runmap || !p_rfs || !p_rcws || !p_rds){ WARN("recorder: the video driver lacks the required features\n"); return; }
  if(!g_rec_prog[0]){ GLuint v=compile(GL_VERTEX_SHADER,REC_VS,NULL,0);
    g_rec_prog[0]=link2(v,compile(GL_FRAGMENT_SHADER,REC_FS_Y,NULL,0),0); g_rec_prog[1]=link2(compile(GL_VERTEX_SHADER,REC_VS,NULL,0),compile(GL_FRAGMENT_SHADER,REC_FS_UV,NULL,0),0); }
  int ww,wh; backend_window_size(&ww,&wh); g_rec_w=ww&~3; g_rec_h=wh&~3;
  if(g_rec_w<64 || g_rec_h<64 || !g_rec_prog[0] || !g_rec_prog[1]) return;
  wchar_t dir[MAX_PATH], path[MAX_PATH]; GetModuleFileNameW(NULL,dir,MAX_PATH); wchar_t* sl=wcsrchr(dir,L'\\'); wchar_t name[128]=L"game";
  if(sl){ wcsncpy(name,sl+1,127); name[127]=0; wchar_t* dot=wcsrchr(name,L'.'); if(dot) *dot=0; sl[1]=0; } else dir[0]=0;
  wcscat(dir,L"recordings"); CreateDirectoryW(dir,NULL);
  SYSTEMTIME st; GetLocalTime(&st);
  _snwprintf(path,MAX_PATH,L"%ls\\%ls_%04d-%02d-%02d_%02d-%02d-%02d.mp4",dir,name,st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);
  if(!rec_open(path,g_rec_w,g_rec_h,g_opt_rec_fps)) return;
  glGenTextures(2,g_rec_tex); glGenFramebuffers(2,g_rec_fbo);
  for(int i=0;i<2;i++){ glBindTexture(GL_TEXTURE_2D,g_rec_tex[i]); glTexStorage2D(GL_TEXTURE_2D,1,i? GL_RG8 : GL_R8,i? g_rec_w/2 : g_rec_w,i? g_rec_h/2 : g_rec_h);
    glBindFramebuffer(GL_FRAMEBUFFER,g_rec_fbo[i]); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_rec_tex[i],0); }
  glGenBuffers(REC_N,g_rec_pbo);
  for(int i=0;i<REC_N;i++){ glBindBuffer(GL_PIXEL_PACK_BUFFER,g_rec_pbo[i]); glBufferData(GL_PIXEL_PACK_BUFFER,(GLsizeiptr)g_rec_w*g_rec_h*3/2,NULL,GL_STREAM_READ); g_rec_sync[i]=0; }
  glBindBuffer(GL_PIXEL_PACK_BUFFER,0); glBindFramebuffer(GL_FRAMEBUFFER,0);
  g_rec_t0=plat_ns(); g_rec_last=0; g_rec_k=0; g_rec_on=1; g_rec_n=0; g_rec_out=0; g_rec_base=0; g_rec_have=0; backend_rec_state(1);
  { extern void vt_set(int); extern volatile int g_vt_on; extern volatile int g_rec_active; g_rec_active=1; vt_set(1); g_rec_vt0=guest_ns(); g_rec_lastts=0; if(g_vt_on) LOG("recorder: smooth mode (the game runs in slow motion if the PC can't keep up; the video comes out at a steady %d FPS)\n",g_opt_rec_fps); } }

/* PBO from REC_N-1 frames ago: hand it over if it's ready, otherwise skip (never wait) */
static void rec_drain(int all){
  for(u32 n=0;n<REC_N;n++){ u32 i=(g_rec_k+n)%REC_N; if(!g_rec_sync[i]) continue;
    GLenum r=p_rcws(g_rec_sync[i],0,all? 2000000000ull : 0); if(r!=GL_ALREADY_SIGNALED && r!=GL_CONDITION_SATISFIED){ if(all){ p_rds(g_rec_sync[i]); g_rec_sync[i]=0; continue; } else return; }
    p_rds(g_rec_sync[i]); g_rec_sync[i]=0;
    glBindBuffer(GL_PIXEL_PACK_BUFFER,g_rec_pbo[i]); size_t n12=(size_t)g_rec_w*g_rec_h*3/2;
    const u8* p=(const u8*)p_rmap(GL_PIXEL_PACK_BUFFER,0,(GLsizeiptr)n12,GL_MAP_READ_BIT);
    if(p){ /* constant-fps output: output frame k sits at k/fps. each captured frame covers its guest time up to the
         next one, so it gets repeated or dropped. weird clock jumps are clamped */
      u64 per=1000000000ull/(u64)(g_opt_rec_fps>0? g_opt_rec_fps : 60);
      u64 ts=g_rec_ts[i];
      if(g_rec_out==0 && !g_rec_have){ g_rec_base=ts; }
      u64 rel= ts>g_rec_base? ts-g_rec_base : 0;
      u64 want=rel/per+1;                                   /* output frames that should exist up to this one */
      if(g_rec_have && want>g_rec_out+30){ g_rec_base+= (want-(g_rec_out+1))*per; want=g_rec_out+1; }   /* > 0.5s jump: emit one frame */
      if(!g_rec_have) want= want>g_rec_out? want : g_rec_out+1;
      u64 fps=(u64)(g_opt_rec_fps>0? g_opt_rec_fps : 60); while(g_rec_out<want){ rec_frame(p,(i64)(g_rec_out*10000000ull/fps),(i64)((g_rec_out+1)*10000000ull/fps-g_rec_out*10000000ull/fps)); g_rec_out++; }
      g_rec_have=1; p_runmap(GL_PIXEL_PACK_BUFFER); }
    glBindBuffer(GL_PIXEL_PACK_BUFFER,0); } }

static void rec_stop(void){ if(!g_rec_on) return; rec_drain(1); rec_close(); rec_gl_free(); g_rec_on=0; backend_rec_state(0); { extern void vt_set(int); extern volatile int g_rec_active; vt_set(0); g_rec_active=0; } }
volatile int g_rec_exit;   /* at exit: 1 = finalize, 2 = done */
void gpu_gl_rec_finish(void){ aw_drain(); if(!g_rec_on) return; g_rec_exit=1; u64 t0=plat_ns(); while(g_rec_exit!=2 && plat_ns()-t0<4000000000ull) plat_sleep_ns(10000000); }

static void rec_capture(GLuint tex, const float* xf, int tw, int th){
  if(g_rec_toggle){ g_rec_toggle=0; if(g_rec_on) rec_stop(); else rec_start(); }
  if(!g_rec_on) return;
  u64 now=plat_ns(); if(!g_vt_on && g_rec_last && now-g_rec_last<15500000ull) return;   /* max 60/s (smooth mode: every real frame) */
  g_rec_last=now;
  rec_drain(0);
  u32 i=g_rec_k%REC_N; if(g_rec_sync[i]){ if(!g_vt_on) return; rec_drain(1); }   /* smooth mode never drops */
  int dw=g_rec_w, dh=g_rec_w*th/(tw?tw:1); if(dh>g_rec_h){ dh=g_rec_h; dw=g_rec_h*tw/(th?th:1); } dw&=~1; dh&=~1;
  int ox=((g_rec_w-dw)/2)&~1, oy=((g_rec_h-dh)/2)&~1;
  glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_FRAMEBUFFER_SRGB);
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,tex); glBindSampler(0,0);
  for(int k=0;k<2;k++){ int sx= k? 2 : 1;
    glBindFramebuffer(GL_FRAMEBUFFER,g_rec_fbo[k]); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
    glViewport(0,0,g_rec_w/sx,g_rec_h/sx);
    if(k) glClearColor(128.0f/255,128.0f/255,0,0); else glClearColor(16.0f/255,0,0,0); glClear(GL_COLOR_BUFFER_BIT);
    glViewport(ox/sx,oy/sx,dw/sx,dh/sx);
    glUseProgram(g_rec_prog[k]); glUniform4fv(glGetUniformLocation(g_rec_prog[k],"xf"),1,xf);
    glBindVertexArray(g_scratch_vao); glDrawArrays(GL_TRIANGLE_STRIP,0,4); }
  glBindBuffer(GL_PIXEL_PACK_BUFFER,g_rec_pbo[i]); glPixelStorei(GL_PACK_ALIGNMENT,1);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rec_fbo[0]); glReadPixels(0,0,g_rec_w,g_rec_h,GL_RED,GL_UNSIGNED_BYTE,(void*)0);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rec_fbo[1]); glReadPixels(0,0,g_rec_w/2,g_rec_h/2,GL_RG,GL_UNSIGNED_BYTE,(void*)(size_t)((size_t)g_rec_w*g_rec_h));
  glBindBuffer(GL_PIXEL_PACK_BUFFER,0); glPixelStorei(GL_PACK_ALIGNMENT,4);
  g_rec_sync[i]=p_rfs(GL_SYNC_GPU_COMMANDS_COMPLETE,0); { u64 ts= g_vt_on? guest_ns()-g_rec_vt0 : now-g_rec_t0; if(g_rec_n && ts<g_rec_lastts) ts=g_rec_lastts; g_rec_lastts=ts; g_rec_ts[i]=ts; } g_rec_n++; g_rec_k++;
  glBindFramebuffer(GL_FRAMEBUFFER,0); glUseProgram(g_blit_prog); }
#else
static void rec_capture(GLuint tex, const float* xf, int tw, int th){ (void)tex; (void)xf; (void)tw; (void)th; }

void gpu_gl_rec_finish(void){ aw_drain(); }
#endif
/* ============================================================ F8 full-res screenshot (png)
   GPU copies the frame into a PBO, we map it a frame or two later and a worker thread writes the png */
volatile int g_shot8_req;
static GLuint g_s8_fbo, g_s8_tex, g_s8_pbo; static GLsync g_s8_sync; static int g_s8_w, g_s8_h, g_s8_tw, g_s8_th;
static PFNGLMAPBUFFERRANGEPROC p_s8map; static PFNGLUNMAPBUFFERPROC p_s8unmap; static PFNGLFENCESYNCPROC p_s8fs; static PFNGLCLIENTWAITSYNCPROC p_s8cws; static PFNGLDELETESYNCPROC p_s8ds;
typedef struct { u8* px; int w, h; char path[400]; } S8Job;
static u32 s8_crc_tab[256];

static u32 s8_crc(u32 c, const u8* d, size_t n){ if(!s8_crc_tab[1]) for(u32 i=0;i<256;i++){ u32 k=i; for(int j=0;j<8;j++) k= (k&1)? 0xEDB88320u^(k>>1) : k>>1; s8_crc_tab[i]=k; }
  c=~c; for(size_t i=0;i<n;i++) c=s8_crc_tab[(c^d[i])&255]^(c>>8); return ~c; }

static void s8_be32(u8* p, u32 v){ p[0]=(u8)(v>>24); p[1]=(u8)(v>>16); p[2]=(u8)(v>>8); p[3]=(u8)v; }

static void s8_chunk(FILE* f, const char* t, const u8* d, u32 n){ u8 h[8]; s8_be32(h,n); memcpy(h+4,t,4); fwrite(h,1,8,f); if(n) fwrite(d,1,n,f);
  u32 c=s8_crc(0,(const u8*)t,4); c=s8_crc(c,d,n); u8 cc[4]; s8_be32(cc,c); fwrite(cc,1,4,f); }

/* RGB png, Sub filter per row, stored (uncompressed) deflate. fast, ~3 bytes/px */
/* captures/F8_<date>_<time>_<n>.png */
static void s8_name(S8Job* j){
  time_t tt=time(NULL); struct tm* tm=localtime(&tt); static int seq;
  path_mkdir(SP_LOGS,"captures"); snprintf(j->path,sizeof j->path,"%scaptures/F8_%04d%02d%02d_%02d%02d%02d_%d.png",path_cwd(SP_LOGS),tm->tm_year+1900,tm->tm_mon+1,tm->tm_mday,tm->tm_hour,tm->tm_min,tm->tm_sec,++seq); }

static void s8_thread(void* arg){
  S8Job* j=(S8Job*)arg; int w=j->w, h=j->h; size_t row=(size_t)w*3+1, raw=row*h;
  u8* r=malloc(raw); if(!r){ free(j->px); free(j); return; }
  for(int y=0;y<h;y++){ const u8* s=j->px+(size_t)(h-1-y)*w*4; u8* o=r+(size_t)y*row; o[0]=1; u8 pr=0,pg=0,pb=0;
    for(int x=0;x<w;x++){ u8 R=s[x*4],G=s[x*4+1],B=s[x*4+2]; o[1+x*3]=(u8)(R-pr); o[2+x*3]=(u8)(G-pg); o[3+x*3]=(u8)(B-pb); pr=R; pg=G; pb=B; } }
  free(j->px);
  size_t nb=(raw+65534)/65535; size_t zn=2+raw+nb*5+4; u8* z=malloc(zn);
  if(z){ size_t o=0; z[o++]=0x78; z[o++]=0x01; u32 a=1,b=0;
    for(size_t i=0;i<raw;i+=65535){ size_t n=raw-i; if(n>65535) n=65535; z[o++]= (i+n>=raw)? 1 : 0; z[o++]=(u8)n; z[o++]=(u8)(n>>8); z[o++]=(u8)~n; z[o++]=(u8)(~n>>8);
      memcpy(z+o,r+i,n); o+=n; for(size_t k=0;k<n;k++){ a=(a+r[i+k])%65521u; b=(b+a)%65521u; } }
    s8_be32(z+o,(b<<16)|a); o+=4;
    FILE* f=fopen(j->path,"wb");
    if(f){ static const u8 sig[8]={0x89,'P','N','G',13,10,26,10}; fwrite(sig,1,8,f);
      u8 ih[13]; s8_be32(ih,(u32)w); s8_be32(ih+4,(u32)h); ih[8]=8; ih[9]=2; ih[10]=0; ih[11]=0; ih[12]=0; s8_chunk(f,"IHDR",ih,13);
      s8_chunk(f,"IDAT",z,(u32)o); s8_chunk(f,"IEND",NULL,0); fclose(f); LOG("F8 screenshot: %s (%dx%d)\n",j->path,w,h); }
    else WARN("F8 screenshot: could not write %s\n",j->path);
    free(z); }
  free(r); free(j); }

static void shot8_poll(void){
  if(!g_s8_sync) return;
  GLenum st=p_s8cws(g_s8_sync,0,0); if(st!=GL_ALREADY_SIGNALED && st!=GL_CONDITION_SATISFIED) return;
  p_s8ds(g_s8_sync); g_s8_sync=0;
  size_t n=(size_t)g_s8_w*g_s8_h*4; glBindBuffer(GL_PIXEL_PACK_BUFFER,g_s8_pbo);
  const u8* p=(const u8*)p_s8map(GL_PIXEL_PACK_BUFFER,0,(GLsizeiptr)n,GL_MAP_READ_BIT);
  S8Job* j=calloc(1,sizeof *j);
  if(p && j && (j->px=malloc(n))){ memcpy(j->px,p,n); j->w=g_s8_w; j->h=g_s8_h;
    s8_name(j);
    if(plat_thread(s8_thread,j,4u<<20)){ s8_thread(j); } j=NULL; }
  if(j){ free(j->px); free(j); }
  if(p) p_s8unmap(GL_PIXEL_PACK_BUFFER);
  glBindBuffer(GL_PIXEL_PACK_BUFFER,0); }

static void shot8_capture(GLuint tex, const float* xf, int tw, int th){
  shot8_poll();
  { static int tf; if(!tf){ tf= getenv("SWR_SHOT8_TEST")? 1 : -1; } if(tf>0 && ++tf==40) g_shot8_req=1; }   /* automated test hook */
  if(!g_shot8_req || g_s8_sync) return;
  g_shot8_req=0;
  if(!p_s8map){ p_s8map=(PFNGLMAPBUFFERRANGEPROC)backend_gl_proc("glMapBufferRange"); p_s8unmap=(PFNGLUNMAPBUFFERPROC)backend_gl_proc("glUnmapBuffer");
    p_s8fs=(PFNGLFENCESYNCPROC)backend_gl_proc("glFenceSync"); p_s8cws=(PFNGLCLIENTWAITSYNCPROC)backend_gl_proc("glClientWaitSync"); p_s8ds=(PFNGLDELETESYNCPROC)backend_gl_proc("glDeleteSync"); }
  if(!p_s8map || !p_s8unmap || !p_s8fs || !p_s8cws || !p_s8ds){ WARN("F8 screenshot: the video driver lacks the required features\n"); return; }
  /* actual size of the shown content (visible part of the texture) */
  int w=(int)(tw*fabsf(xf[2])+0.5f), h=(int)(th*fabsf(xf[3])+0.5f); if(w<16||h<16) return;
  if(w>8192||h>8192){ extern void ov_notice(const char*,float); WARN("F8 screenshot: the picture is %dx%d, larger than 8192 pixels: not taken\n",w,h);
    ov_notice("Screenshot not taken: the picture is larger than 8192 pixels (lower the resolution)",6); return; }
  if(w!=g_s8_w || h!=g_s8_h){
    if(g_s8_tex){ glDeleteTextures(1,&g_s8_tex); glDeleteFramebuffers(1,&g_s8_fbo); glDeleteBuffers(1,&g_s8_pbo); }
    glGenTextures(1,&g_s8_tex); glBindTexture(GL_TEXTURE_2D,g_s8_tex); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,w,h);
    glGenFramebuffers(1,&g_s8_fbo); glBindFramebuffer(GL_FRAMEBUFFER,g_s8_fbo); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_s8_tex,0);
    glGenBuffers(1,&g_s8_pbo); glBindBuffer(GL_PIXEL_PACK_BUFFER,g_s8_pbo); glBufferData(GL_PIXEL_PACK_BUFFER,(GLsizeiptr)w*h*4,NULL,GL_STREAM_READ); glBindBuffer(GL_PIXEL_PACK_BUFFER,0);
    g_s8_w=w; g_s8_h=h; }
  (void)g_s8_tw; (void)g_s8_th;
  glBindFramebuffer(GL_FRAMEBUFFER,g_s8_fbo); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  glViewport(0,0,w,h); glUseProgram(g_blit_prog); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,tex); glBindSampler(0,0);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
  { static GLint xl=-2; static GLuint xp; if(xl==-2 || xp!=g_blit_prog){ xl=glGetUniformLocation(g_blit_prog,"xf"); xp=g_blit_prog; } glUniform4fv(xl,1,xf); }
  glBindVertexArray(g_scratch_vao); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
  glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  glBindBuffer(GL_PIXEL_PACK_BUFFER,g_s8_pbo); glPixelStorei(GL_PACK_ALIGNMENT,4);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_s8_fbo); glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,(void*)0);
  glBindBuffer(GL_PIXEL_PACK_BUFFER,0); glBindFramebuffer(GL_FRAMEBUFFER,0);
  g_s8_sync=p_s8fs(GL_SYNC_GPU_COMMANDS_COMPLETE,0); glFlush(); }
/* native Vulkan's F8 (snxvk_glue.c, on its own thread): the PNG of px, RGBA with the top row first; frees px */
void shot8_png(u8* px, int w, int h){
  S8Job* j=calloc(1,sizeof *j); size_t row=(size_t)w*4; u8* t=malloc(row); if(!j || !t){ free(j); free(t); free(px); return; }
  for(int y=0;y<h/2;y++){ u8 *a=px+row*y, *b=px+row*(h-1-y); memcpy(t,a,row); memcpy(a,b,row); memcpy(b,t,row); }   /* s8_thread takes GL's order */
  free(t); j->px=px; j->w=w; j->h=h; s8_name(j); s8_thread(j); }

#ifndef GL_READ_WRITE
#define GL_READ_WRITE 0x88BA
#endif
/* flash damping's measure (FD_CS) on the texture about to be shown, xf = the part shown; its result goes to unit 1 for
   the final pass. 0 = not available (the program failed: no damping) */
static GLuint g_fd_prog, g_fd_tex; static GLint g_fd_xf=-1, g_fd_fr=-1; static int g_fd_failed;
static int pic_flash_gl(const float* xf){
  if(!g_fd_prog){ if(g_fd_failed) return 0;
    char err[1024]; err[0]=0; GLuint cs=compile(GL_COMPUTE_SHADER,FD_CS,err,sizeof err); g_fd_prog= cs? link2(cs,0,0) : 0;
    if(!g_fd_prog){ g_fd_failed=1; LOG("picture: flash damping's compute program failed (no damping): %s\n",err); return 0; }
    g_fd_xf=glGetUniformLocation(g_fd_prog,"xf"); g_fd_fr=glGetUniformLocation(g_fd_prog,"fr");
    glActiveTexture(GL_TEXTURE1); glGenTextures(1,&g_fd_tex); glBindTexture(GL_TEXTURE_2D,g_fd_tex); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA32F,1,1);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST); glActiveTexture(GL_TEXTURE0); }
  float fr[4]; swr_flash_step(fr);
  glUseProgram(g_fd_prog); glUniform4fv(g_fd_xf,1,xf); glUniform4fv(g_fd_fr,1,fr);
  glBindImageTexture(0,g_fd_tex,0,GL_FALSE,0,GL_READ_WRITE,GL_RGBA32F);
  glDispatchCompute(1,1,1);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  glBindImageTexture(0,0,0,GL_FALSE,0,GL_READ_WRITE,GL_RGBA32F);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,g_fd_tex); glBindSampler(1,0); glActiveTexture(GL_TEXTURE0);
  return 1; }
static int hd_measure(const float* xf){
  if(!g_fd_prog && !g_fd_failed){ char err[1024]; err[0]=0; GLuint cs=compile(GL_COMPUTE_SHADER,FD_CS,err,sizeof err); g_fd_prog= cs? link2(cs,0,0) : 0;
    if(!g_fd_prog){ g_fd_failed=1; LOG("picture: flash damping's compute program failed (no damping): %s\n",err); }
    else { g_fd_xf=glGetUniformLocation(g_fd_prog,"xf"); g_fd_fr=glGetUniformLocation(g_fd_prog,"fr");
      glActiveTexture(GL_TEXTURE1); glGenTextures(1,&g_fd_tex); glBindTexture(GL_TEXTURE_2D,g_fd_tex); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA32F,1,1);
      glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST); glActiveTexture(GL_TEXTURE0); } }
  if(!g_fd_prog) return 0;
  static const float fr[4]={1e9f,1.0f,1e9f,0};   /* measured, gain 1: flash damping's own state is left alone */
  glUseProgram(g_fd_prog); glUniform4fv(g_fd_xf,1,xf); glUniform4fv(g_fd_fr,1,fr);
  glBindImageTexture(0,g_fd_tex,0,GL_FALSE,0,GL_READ_WRITE,GL_RGBA32F);
  glDispatchCompute(1,1,1);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
  glBindImageTexture(0,0,0,GL_FALSE,0,GL_READ_WRITE,GL_RGBA32F);
  glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D,g_fd_tex); glBindSampler(1,0); glActiveTexture(GL_TEXTURE0);
  return 1; }
/* the final pass with the picture step: DOWN_FS with the step spliced in (its uniforms and PIC_GLSL after the header,
   the call before the output). DOWN_FS itself stays as it was, so with every row off the final pass is the same
   program, byte for byte: a different program text, even with the step skipped, compiles differently on some
   drivers (MEASURED 2026-12-02, radeonsi/ACO: with sharpening on, 1 to 30 pixels a frame off by one) */
static char* down_fs_pic(void){ static const char* head="uniform vec4 px;\n";
  static const char* add="uniform vec4 pic; layout(binding=1) uniform sampler2D fd;\n" PIC_GLSL; static const char* call=" if(pic!=vec4(0.0)) c=picture(c,pic,pic.w>0.5? texelFetch(fd,ivec2(0),0).g : 1.0);\n";
  const char* a=strstr(DOWN_FS,head); const char* b=strstr(DOWN_FS," o=vec4(c,1.0); }"); if(!a || !b || b<a) return NULL; a+=strlen(head);
  char* s=malloc(strlen(DOWN_FS)+strlen(add)+strlen(call)+1); if(!s) return NULL;
  size_t n=(size_t)(a-DOWN_FS); memcpy(s,DOWN_FS,n); s[n]=0; strcat(s,add); strncat(s,a,(size_t)(b-a)); strcat(s,call); strcat(s,b); return s; }
static GLuint g_pic_prog; static GLint g_pic_loc[3]={-1,-1,-1}; static int g_pic_failed;
/* HDR output (OpenGL): the final pass with the picture step and then the expansion of the 3D picture; its output stays in
   the display encoding (values above 1 where expanded), vk_present.inc's resolve turns it into scRGB. hd0 = (peak /
   paper, knee, 0, 0), hd1 = (amount, compare with unit 2 (g_hd.pre), fade out on bright pictures (unit 1's mean), 0) */
static char* down_fs_hdr(void){ char* pic=down_fs_pic(); if(!pic) return NULL;
  static const char* head="uniform vec4 pic;";
  static const char* add=" uniform vec4 hd0; uniform vec4 hd1; layout(binding=2) uniform sampler2D hpre;";
  static const char* call=
    " { vec3 l=pow(clamp(c,0.0,1.0),vec3(2.2)); float sc=hd1.x;\n"
    "  if(hd1.y>0.5){ ivec2 sz=textureSize(t,0), q=ivec2(uv*vec2(sz)-0.5); float dm=0.0;\n"
    "   for(int j=0;j<2;j++) for(int i=0;i<2;i++){ ivec2 k=clamp(q+ivec2(i,j),ivec2(0),sz-1); vec3 d=abs(texelFetch(t,k,0).rgb-texelFetch(hpre,k,0).rgb); dm=max(dm,max(d.r,max(d.g,d.b))); }\n"
    "   sc*=1.0-smoothstep(0.5/255.0,2.5/255.0,dm); }\n"
    "  if(hd1.z>0.5) sc*=1.0-smoothstep(0.25,0.5,texelFetch(fd,ivec2(0),0).b);\n"
    "  float y=max(l.r,max(l.g,l.b)), r=1.0+(max(hd0.x,1.0)-1.0)*clamp(sc,0.0,1.0), k=clamp(hd0.y,0.0,0.99), tt=clamp((y-k)/(1.0-k),0.0,1.0), f=y+(r-1.0)*tt*tt;\n"
    "  c=pow(l*(y>1e-5? f/y : 1.0),vec3(1.0/2.2)); }\n";
  const char* a=strstr(pic,head); const char* b=strstr(pic," o=vec4(c,1.0); }"); if(!a || !b || b<a){ free(pic); return NULL; } a+=strlen(head);
  char* r=malloc(strlen(pic)+strlen(add)+strlen(call)+1); if(!r){ free(pic); return NULL; }
  size_t n=(size_t)(a-pic); memcpy(r,pic,n); r[n]=0; strcat(r,add); strncat(r,a,(size_t)(b-a)); strcat(r,call); strcat(r,b); free(pic); return r; }
static GLuint g_hdr_prog; static GLint g_hdr_loc[5]={-1,-1,-1,-1,-1}; static int g_hdr_failed;
/* the picture's mean luminance only (FD_CS with no damping), for the fade out on bright pictures */
static int hd_measure(const float* xf);
/* the final pass's program for this frame and its xf and px uniform locations; g_down_prog with every row off. Called
   with g_down_prog in use and the texture shown on unit 0. xf = the part of the texture shown */
static const GLint* pic_gl(const float* xf){ static GLint down[2]; float p[4]; down[0]=g_down_xf; down[1]=g_down_px;
  if(!swr_pic(p)) return down;
  if(!g_pic_prog && !g_pic_failed){ char err[1024]; err[0]=0; char* fs=down_fs_pic();
    GLuint a= fs? compile(GL_VERTEX_SHADER,BLIT_VS,err,sizeof err) : 0, b= a? compile(GL_FRAGMENT_SHADER,fs,err,sizeof err) : 0; free(fs);
    g_pic_prog= a&&b? link2(a,b,0) : 0;
    if(!g_pic_prog){ g_pic_failed=1; LOG("picture: the final pass with the picture step failed (picture rows off): %s\n",err); }
    else { g_pic_loc[0]=glGetUniformLocation(g_pic_prog,"xf"); g_pic_loc[1]=glGetUniformLocation(g_pic_prog,"px"); g_pic_loc[2]=glGetUniformLocation(g_pic_prog,"pic"); } }
  if(!g_pic_prog) return down;
  if(p[3]>0.0f && !pic_flash_gl(xf)) p[3]=0.0f; glUseProgram(g_pic_prog); glUniform4fv(g_pic_loc[2],1,p); return g_pic_loc; }
/* HDR output: the final pass's program for this frame (screen_quad, with the shown texture on unit 0); its xf and px
   locations, or NULL to use the SDR pass. scene: 0 nothing expanded, 1 compare with g_hd.pre, 2 the whole picture */
static int g_hd_scene;
static const GLint* hdr_gl(const float* xf){
  float paper, peak; if(!backend_gl_hdr(&paper,&peak) || g_hdr_failed) return NULL;
  if(!g_hdr_prog){ char err[1024]; err[0]=0; char* fs=down_fs_hdr();
    GLuint a= fs? compile(GL_VERTEX_SHADER,BLIT_VS,err,sizeof err) : 0, b= a? compile(GL_FRAGMENT_SHADER,fs,err,sizeof err) : 0; free(fs);
    g_hdr_prog= a&&b? link2(a,b,0) : 0;
    if(!g_hdr_prog){ g_hdr_failed=1; LOG("HDR output: the final pass failed to build (the picture is not expanded): %s\n",err); return NULL; }
    g_hdr_loc[0]=glGetUniformLocation(g_hdr_prog,"xf"); g_hdr_loc[1]=glGetUniformLocation(g_hdr_prog,"px"); g_hdr_loc[2]=glGetUniformLocation(g_hdr_prog,"pic");
    g_hdr_loc[3]=glGetUniformLocation(g_hdr_prog,"hd0"); g_hdr_loc[4]=glGetUniformLocation(g_hdr_prog,"hd1"); }
  float p[4]; if(!swr_pic(p)) memset(p,0,sizeof p);
  int measured= p[3]>0.0f? pic_flash_gl(xf) : hd_measure(xf);
  if(p[3]>0.0f && !measured) p[3]=0.0f;
  extern int ov_is_open(void);
  static float knee=-1; if(knee<0){ const char* e=getenv("SWR_HDR_KNEE"); knee= e? (float)atof(e) : 0.75f; if(knee<0 || knee>0.95f) knee=0.75f; }
  float hd0[4]={ peak/(paper>1? paper : 1), knee, 0, 0 };
  float hd1[4]={ g_hd_scene && !ov_is_open()? 1.0f : 0.0f, g_hd_scene==1? 1.0f : 0.0f, measured? 1.0f : 0.0f, 0 };
  if(g_hd_scene==1){ glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D,g_hd.pre); glBindSampler(2,0); glActiveTexture(GL_TEXTURE0); }
  glUseProgram(g_hdr_prog); glUniform4fv(g_hdr_loc[2],1,p); glUniform4fv(g_hdr_loc[3],1,hd0); glUniform4fv(g_hdr_loc[4],1,hd1);
  return g_hdr_loc; }
/* SWR_GL_PRESENT_COPY (sh_loop_exit's comment): the finished picture copied into a texture only the window pass uses, whose
   parameters are set once when it is made. Same size and format, so the copy is exact. A blit, not glCopyImageSubData:
   that one copies wrongly on AMD in the driver check at start */
static struct { GLuint tex; u32 w, h; GLenum fmt; } g_pcp;
static Tex* g_present_rt;   /* the render target blit_to_screen shows (present_addr), NULL: another texture */
static GLuint present_copy(GLuint tex){
  static int on=-1; if(on<0){ on=amd_care("SWR_GL_PRESENT_COPY"); if(on) LOG("gpu: the window pass draws from its own copy of the picture (SWR_GL_PRESENT_COPY=0 turns this off)\n"); }
  Tex* t=g_present_rt; if(!on || !t || t->id!=tex || t->target!=GL_TEXTURE_2D || t->f.depth || t->f.is_int) return tex;
  u32 w=(u32)RW(t), h=(u32)RH(t); if(!w || !h) return tex;
  glActiveTexture(GL_TEXTURE0);
  if(!g_pcp.tex || g_pcp.w!=w || g_pcp.h!=h || g_pcp.fmt!=t->f.ifmt){
    if(g_pcp.tex) glDeleteTextures(1,&g_pcp.tex);
    glGenTextures(1,&g_pcp.tex); glBindTexture(GL_TEXTURE_2D,g_pcp.tex); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,(GLsizei)w,(GLsizei)h);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,0x8A48,0x8A4A);   /* TEXTURE_SRGB_DECODE = SKIP_DECODE */
    g_pcp.w=w; g_pcp.h=h; g_pcp.fmt=t->f.ifmt; g_fb_sig_ok=0; }
  glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,0); glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_pcp.tex,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  glBlitFramebuffer(0,0,(GLint)w,(GLint)h,0,0,(GLint)w,(GLint)h,GL_COLOR_BUFFER_BIT,GL_NEAREST);
  return g_pcp.tex; }
/* blit a texture to the window, 16:9 letterboxed. xf = uv transform (crop/flip) */
static void screen_quad(GLuint tex, const float* xf, int tw, int th){ gp_mark("ours: final pass (scale, FXAA, sharpen)");
  int ww,wh; backend_window_size(&ww,&wh);
  glBindFramebuffer(GL_FRAMEBUFFER,0); glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST);
  glDisable(GL_FRAMEBUFFER_SRGB);
  int own= tex==g_pcp.tex;   /* the window pass's own copy: its parameters never change */
  if(!own){ glBindTexture(GL_TEXTURE_2D,tex); glTexParameteri(GL_TEXTURE_2D,0x8A48,0x8A4A); }   /* TEXTURE_SRGB_DECODE = SKIP_DECODE */
  glColorMaski(0,1,1,1,1);
  glViewport(0,0,ww,wh); glClearColor(0,0,0,1); glClear(GL_COLOR_BUFFER_BIT);
  int dw=ww, dh=ww*th/(tw?tw:1); if(dh>wh){ dh=wh; dw=wh*tw/(th?th:1); }
  { extern int g_aspect_window; if(g_aspect_window && tw>0 && th>0 && ww>0 && wh>0){ u32 a, b; aw_letterbox((u32)ww,(u32)wh,(u32)tw,(u32)th,1,&a,&b); dw=(int)a; dh=(int)b; } }   /* aspect=window: no rounding bar */
  glViewport((ww-dw)/2,(wh-dh)/2,dw,dh);
  glUseProgram(g_down_prog? g_down_prog : g_blit_prog); g_pipe_on=0; glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,tex); glBindSampler(0,0);
  if(!own){ glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    static const GLint idm[4]={GL_RED,GL_GREEN,GL_BLUE,GL_ALPHA}; glTexParameteriv(GL_TEXTURE_2D,GL_TEXTURE_SWIZZLE_RGBA,idm); }
  if(g_down_prog){ const GLint* loc=hdr_gl(xf); if(!loc) loc=pic_gl(xf); glUniform4fv(loc[0],1,xf); float pxv[4]={ fabsf_(xf[2])/(float)(dw>0? dw : 1), fabsf_(xf[3])/(float)(dh>0? dh : 1), g_opt_aa && !g_fsr.shown? 1.0f : 0.0f, swr_sharp()>0 && !g_fsr.shown? (float)swr_sharp()/100.0f : 0.0f }; glUniform4fv(loc[1],1,pxv); }
  else { static GLint xl=-2; static GLuint xp; if(xl==-2 || xp!=g_blit_prog){ xl=glGetUniformLocation(g_blit_prog,"xf"); xp=g_blit_prog; } glUniform4fv(xl,1,xf); }
  glBindVertexArray(g_scratch_vao); glDrawArrays(GL_TRIANGLE_STRIP,0,4); gp_mark("present (swap and waits)");
  { /* test only: SWR_TEST_BACKBUFFER=frame,frame,...:prefix writes the window's back buffer (what goes on screen,
       after the window pass) as prefix<frame>.ppm. Desktop grabs need the game in front; this does not */
    static int cfg; static const char* list; static char pre[512]; extern int g_frames; static int last=-1;
    if(!cfg){ cfg=1; const char* e=getenv("SWR_TEST_BACKBUFFER"); const char* c=e? strchr(e,':') : NULL; if(c){ list=e; snprintf(pre,sizeof pre,"%s",c+1); } }
    if(list && g_frames!=last){ last=g_frames; const char* p=list;
      while(*p && *p!=':'){ int f=atoi(p); if(f==g_frames){ u8* px=malloc((size_t)ww*wh*3);
          if(px){ glReadBuffer(GL_BACK); glPixelStorei(GL_PACK_ALIGNMENT,1); glReadPixels(0,0,ww,wh,GL_RGB,GL_UNSIGNED_BYTE,px);
            char fn[600]; snprintf(fn,sizeof fn,"%s%d.ppm",pre,f); FILE* o=fopen(fn,"wb");
            if(o){ fprintf(o,"P6\n%d %d\n255\n",ww,wh); for(int y=wh-1;y>=0;y--) fwrite(px+(size_t)y*ww*3,1,(size_t)ww*3,o); fclose(o); } free(px); } }
        while(*p && *p!=',' && *p!=':') p++; if(*p==',') p++; } } }
  rec_capture(tex,xf,tw,th); shot8_capture(tex,xf,tw,th); glUseProgram(g_blit_prog); glBindFramebuffer(GL_FRAMEBUFFER,0); glBindTexture(GL_TEXTURE_2D,tex);
  if(!own) glTexParameteri(GL_TEXTURE_2D,0x8A48,0x8A49); }   /* restore DECODE for when the game samples it */
static void screen_swap(void){ TM(TM_SWAP,backend_gl_swap()); state_dirty(); g_pipe_on=0; mb_reset(); }   /* Android overlay may touch state/program */

/* ============================================================ LSFG frame gen (user's own Lossless.dll) */
extern int lsfg_init(void); extern int lsfg_ready(void); extern int lsfg_context(u32,u32); extern GLuint lsfg_in_tex(void); extern void lsfg_reset(void); extern int lsfg_process(int, GLuint*);
extern int g_lsfg_mult, g_lsfg_height; extern float g_lsfg_target;
static GLuint g_lf_fbo; static u64 g_lf_last, g_lf_int=33333333ull; static int g_lf_on, g_lf_W, g_lf_H;
typedef struct { GLuint tex; u64 t; } LfQ; static LfQ g_lfq[6]; static int g_lfn; static u64 st_lsfg_gen, st_lsfg_ns;
static const float XF_ID[4]={0,0,1,1};

static void lf_flush(void){ for(int i=0;i<g_lfn;i++){ screen_quad(g_lfq[i].tex,XF_ID,g_lf_W,g_lf_H); screen_swap(); } g_lfn=0; }

static void lsfg_pump(void){ if(!g_lfn) return; u64 now=plat_ns(); int k=0;
  while(k<g_lfn && now>=g_lfq[k].t){ screen_quad(g_lfq[k].tex,XF_ID,g_lf_W,g_lf_H); screen_swap(); k++; }
  if(k){ memmove(g_lfq,g_lfq+k,(size_t)(g_lfn-k)*sizeof *g_lfq); g_lfn-=k; } }

/* real frame: copy into the LSFG input, generate the in-between frames and present them spread over the
   interval, real one last. 0 = not active (already at target, or no dll) */
static int g_blit_rt;   /* shown image is an RT, i.e. scaled by the res scale */
static int lsfg_frame(GLuint tex, const float* xf, int tw, int th){
  if(!lsfg_ready() || tw<=0 || th<=0) return 0;
#ifdef _WIN32
  { extern volatile int g_vt_on; if(g_vt_on){ lf_flush(); g_lf_on=0; return 0; } }   /* smooth recording: only real frames */
#endif
  u64 now=plat_ns();
  if(g_lf_last){ u64 d=now-g_lf_last; if(d>250000000ull) d=250000000ull; g_lf_int=(g_lf_int*7+d)/8; }
  g_lf_last=now;
  double base=1e9/(double)g_lf_int;
  int m=(int)(g_lsfg_target/base+0.5); if(m>g_lsfg_mult) m=g_lsfg_mult;
  if(base>g_lsfg_target*(g_lf_on? 0.92 : 0.85)) m=1;     /* already at target */
  { static int ls=-1; int st= m>=2? m : 0; if(st!=ls){ ls=st;
#ifdef _WIN32
      extern void backend_lsfg_state(int,int); backend_lsfg_state(st!=0,st);
#endif
      LOG("lsfg: %s\n",st? "ON" : "standby (the game already reaches the target)"); } }
  if(m<2){ lf_flush(); g_lf_on=0; return 0; }
  /* at a low res scale the real image is smaller than the window; generating bigger just burns GPU on
     stretched pixels (x0.25 at 720p cost ~29ms on an iGPU). min 360 */
  int content= g_blit_rt? (int)(th*g_scale+0.5f) : th; if(content<360) content=360; if(content>th) content=th;
  u32 H=(u32)(content<g_lsfg_height? content : g_lsfg_height), W=(u32)((u64)H*(u32)tw/(u32)th)&~1u; if(W<16 || H<16) return 0;
  if(!lsfg_context(W,H)){ return 0; }
  if(!g_lf_on){ g_lf_on=1; lsfg_reset(); }
  lf_flush();
  g_lf_W=(int)W; g_lf_H=(int)H;
  GLuint in=lsfg_in_tex();
  if(!g_lf_fbo) glGenFramebuffers(1,&g_lf_fbo);
  glBindFramebuffer(GL_FRAMEBUFFER,g_lf_fbo); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,in,0); { GLenum b=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1);
  glViewport(0,0,(GLsizei)W,(GLsizei)H);
  glUseProgram(g_blit_prog); glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,tex); glBindSampler(0,0);
  glTexParameteri(GL_TEXTURE_2D,0x8A48,0x8A4A); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
  { static const GLint idm[4]={GL_RED,GL_GREEN,GL_BLUE,GL_ALPHA}; glTexParameteriv(GL_TEXTURE_2D,GL_TEXTURE_SWIZZLE_RGBA,idm); }
  { static GLint xl=-2; static GLuint xp; if(xl==-2 || xp!=g_blit_prog){ xl=glGetUniformLocation(g_blit_prog,"xf"); xp=g_blit_prog; } glUniform4fv(xl,1,xf); }
  glBindVertexArray(g_scratch_vao); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
  glTexParameteri(GL_TEXTURE_2D,0x8A48,0x8A49);
  GLuint outs[4]; u64 t0=plat_ns(); int n=lsfg_process(m-1,outs); st_lsfg_ns+=plat_ns()-t0;
  { static int nl; if(nl<4 && n>0){ nl++; glFinish(); LOG("lsfg: frame generated in %.1f ms (GPU included, x%d, base %.1f FPS)\n",(plat_ns()-t0)/1e6,m,base); } }
  { static int shot=-1, cnt; if(shot<0){ const char* e=getenv("SWR_LSFG_SHOT"); shot= e? atoi(e) : 0; }
    if(shot>0 && n>0 && ++cnt==shot){ extern void lsfg_debug_tex(GLuint*,GLuint*,u32*,u32*); GLuint a,b; u32 w,h; lsfg_debug_tex(&a,&b,&w,&h);
      GLuint tx[3]={a,outs[0],b}; u8* px=malloc((size_t)w*h*4*3); u8* row=malloc((size_t)w*3*3);
      for(int k=0;k<3;k++){ glBindTexture(GL_TEXTURE_2D,tx[k]); glPixelStorei(GL_PACK_ALIGNMENT,1); glGetTexImage(GL_TEXTURE_2D,0,GL_RGBA,GL_UNSIGNED_BYTE,px+(size_t)k*w*h*4); }
      FILE* f=fopen("lsfg_shot.ppm","wb"); if(f){ fprintf(f,"P6\n%u %u\n255\n",w*3,h);
        for(int y=(int)h-1;y>=0;y--){ for(int k=0;k<3;k++) for(u32 x=0;x<w;x++){ u8* q=px+(size_t)k*w*h*4+((size_t)y*w+x)*4; memcpy(row+((size_t)k*w+x)*3,q,3); } fwrite(row,1,(size_t)w*9,f); }
        fclose(f); LOG("lsfg: previous | generated | current saved to lsfg_shot.ppm\n"); }
      free(px); free(row); mb_reset(); } }
  /* the LSFG dispatches clobbered programs, textures, samplers and UBO 0 */
  g_pipe_on=0; state_dirty(); mb_reset(); memset(g_ub_bound,0,sizeof g_ub_bound); glBindFramebuffer(GL_FRAMEBUFFER,g_fbo);
  g_last_present_tex=in; g_last_flip=0; g_last_w=(int)W; g_last_h=(int)H; g_last_is_rt=0;
  if(n<=0){ screen_quad(in,XF_ID,(int)W,(int)H); screen_swap(); return 1; }
  u64 step=g_lf_int/(u64)(n+1);
  screen_quad(outs[0],XF_ID,(int)W,(int)H); screen_swap(); st_lsfg_gen+=(u64)n;
  for(int k=1;k<n;k++){ g_lfq[g_lfn].tex=outs[k]; g_lfq[g_lfn].t=now+step*(u64)k; g_lfn++; }
  g_lfq[g_lfn].tex=in; g_lfq[g_lfn].t=now+step*(u64)n; g_lfn++;
  return 1; }

/* Diagnostic only: sample the actual final image before presentation and
   preserve render targets at abrupt brightness drops, without timing F5. */
static void dump_rts(void);
/* Only active under RenderDoc injection and the diagnostic launcher.
   Queue a short run of full frames after the first measured brightness drop. */
static void renderdoc_capture_drop(void){
#ifdef _WIN32
  static int queued,want=-1;
  if(queued || !env_on(&want,"SWR_CAPTURE_RENDERDOC"))return;
  HMODULE module=GetModuleHandleA("renderdoc.dll");
  pRENDERDOC_GetAPI get_api=module?(pRENDERDOC_GetAPI)GetProcAddress(module,"RENDERDOC_GetAPI"):NULL;
  RENDERDOC_API_1_6_0* api=NULL;
  if(!get_api || !get_api(eRENDERDOC_API_Version_1_6_0,(void**)&api)){
    queued=1;LOG("RenderDoc: capture API unavailable\n");return;
  }
  queued=1;
  api->TriggerMultiFrameCapture(4);
  LOG("RenderDoc: queued four full frames after brightness drop at frame %u\n",g_frame);
#endif
}
static void lighting_auto_capture(GLuint tex,int tw,int th){
  static int enabled=-1; if(enabled<0) enabled=getenv("SWR_CAPTURE_LIGHTING")!=NULL;
  if(!enabled || g_frame<1200 || tw<16 || th<16) return;
  static GLuint sf,df,small; static u8 previous[16*9*4]; static float last;
  static float raw_previous[5][16*9*4];
  static int have,captures; if(captures>=3)return;
  if(!small){ glGenTextures(1,&small); glBindTexture(GL_TEXTURE_2D,small); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,16,9); glGenFramebuffers(1,&sf);glGenFramebuffers(1,&df); }
  glBindFramebuffer(GL_READ_FRAMEBUFFER,sf);glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,tex,0);glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,df);glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,small,0);{GLenum b=GL_COLOR_ATTACHMENT0;glDrawBuffers(1,&b);}
  glDisable(GL_SCISSOR_TEST);glDisable(GL_FRAMEBUFFER_SRGB);glColorMaski(0,1,1,1,1);
  glBlitFramebuffer(0,0,SF(tw,tw,th),SF(th,tw,th),0,0,16,9,GL_COLOR_BUFFER_BIT,GL_LINEAR);
  glBindFramebuffer(GL_READ_FRAMEBUFFER,df);glReadBuffer(GL_COLOR_ATTACHMENT0);u8 pixels[16*9*4];glReadPixels(0,0,16,9,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
  float mean=0;for(int y=1;y<8;y++)for(int x=1;x<15;x++){u8*p=pixels+(y*16+x)*4;mean+=(p[0]+p[1]+p[2])/3.0f;}mean/=98;
  /* Preserve linear floating-point inputs, not 8-bit thumbnails: HDR values
     and non-finite values disappear when converted to screenshot bytes. */
  static GLuint fsmall; if(!fsmall){glGenTextures(1,&fsmall);glBindTexture(GL_TEXTURE_2D,fsmall);glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA32F,16,9);}
  static const u64 addresses[5]={0x5c0550000ull,0x5bf890000ull,0x5bfef0000ull,0x5c1210000ull,0x5c1ed0000ull};
  float raw[5][16*9*4];memset(raw,0,sizeof raw);
  for(int k=0;k<5;k++){
    Tex*q=tex_find_rt(addresses[k]);if(!q)continue;
    glBindFramebuffer(GL_READ_FRAMEBUFFER,sf);glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,q->id,0);glReadBuffer(GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,df);glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,fsmall,0);{GLenum b=GL_COLOR_ATTACHMENT0;glDrawBuffers(1,&b);}
    glBlitFramebuffer(0,0,RW(q),RH(q),0,0,16,9,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,df);glReadBuffer(GL_COLOR_ATTACHMENT0);glReadPixels(0,0,16,9,GL_RGBA,GL_FLOAT,raw[k]);
  }
  glBindFramebuffer(GL_FRAMEBUFFER,g_fbo);state_dirty();mb_reset();
  if(have && last>10 && mean<last*0.78f){
    renderdoc_capture_drop();
    captures++;path_mkdir(SP_LOGS,"captures");char path[256];snprintf(path,sizeof path,"%scaptures/lighting-drop-%d.txt",path_cwd(SP_LOGS),captures);FILE*f=fopen(path,"w");
    if(f){fprintf(f,"frame=%u previous_mean=%.3f current_mean=%.3f\n",g_frame,last,mean);fclose(f);}
    for(int side=0;side<2;side++){snprintf(path,sizeof path,"%scaptures/lighting-drop-%d-%s.ppm",path_cwd(SP_LOGS),captures,side?"dark":"before");f=fopen(path,"wb");if(f){fprintf(f,"P6\n16 9\n255\n");u8*p=side?pixels:previous;for(int y=8;y>=0;y--)for(int x=0;x<16;x++)fwrite(p+(y*16+x)*4,1,3,f);fclose(f);}}
    for(int side=0;side<2;side++){
      snprintf(path,sizeof path,"%scaptures/lighting-drop-%d-%s.f32",path_cwd(SP_LOGS),captures,side?"dark":"before");f=fopen(path,"wb");if(f){fwrite(side?raw:raw_previous,1,sizeof raw,f);fclose(f);}
      snprintf(path,sizeof path,"%scaptures/lighting-drop-%d-%s-constants.bin",path_cwd(SP_LOGS),captures,side?"dark":"before");f=fopen(path,"wb");if(f){u32 n=side?lp_count:lp_prev_count;fwrite(&n,4,1,f);fwrite(side?lp_current:lp_previous,sizeof(LightingPayload),n,f);fclose(f);}
    }
    LOG("lighting capture: drop %d, frame %u, brightness %.2f -> %.2f; dumping current render targets\n",captures,g_frame,last,mean);dump_rts();
  }
  memcpy(raw_previous,raw,sizeof raw);lp_prev_count=lp_count;memcpy(lp_previous,lp_current,lp_count*sizeof(LightingPayload));
  memcpy(previous,pixels,sizeof pixels);last=mean;have=1;
}
static void blit_to_screen(GLuint tex, int flip, int tw, int th){ state_dirty();
  mir_present(tex);   /* mirror mode: the composite was the last draw */
  g_fsr.shown= g_fsr.did==tex; g_fsr.did=0;
  lighting_auto_capture(tex,tw,th);
  /* game-requested crop (e.g. 1280x720 inside a 1920x1080 buffer) */
  float u0=0, v0=0, u1=1, v1=1; { i32 l=g_vi_crop[0], t=g_vi_crop[1], r=g_vi_crop[2], b=g_vi_crop[3];
    if(r>l && b>t && tw>0 && th>0 && r<=tw*4 && b<=th*4){ u0=(float)l/tw; u1=(float)r/tw; v0=(float)t/th; v1=(float)b/th; tw=r-l; th=b-t; } }
  if(g_vi_transform&2){ float x=v0; v0=v1; v1=x; }   /* FLIP_V */
  if(g_vi_transform&1){ float x=u0; u0=u1; u1=x; }   /* FLIP_H */
  float xf[4]; if(flip){ xf[0]=u0; xf[1]=v1; xf[2]=u1-u0; xf[3]=v0-v1; } else { xf[0]=u0; xf[1]=1-v1; xf[2]=u1-u0; xf[3]=v1-v0; }
  if(lsfg_frame(tex,xf,tw,th)) return;
  { /* HDR output: this frame's 3D picture (hdg_draw) */
    g_hd_scene=0;
    if(g_hd.on && g_hd.lit){
      if(g_hd.cap_pending){ Tex* c=tex_find_rt(g_hd.cap); if(c && c->id==tex) g_hd_scene=2; }   /* the composite was its last draw */
      else if(g_hd.pre_ok && g_hd.pre_src==tex) g_hd_scene=1; }
    { static int logged=-1; int now=g_hd_scene!=0; if(g_hd.on && now!=logged){ logged=now;
        LOG("HDR: %s\n",now? "a 3D frame: its picture expanded, the HUD and menus kept at paper white" : "no 3D picture (menus, title, text): nothing expanded"); } }
    g_hd.on=backend_gl_hdr(NULL,NULL); g_hd.lit=0; g_hd.cap_pending=0; g_hd.flags=0; }
  screen_quad(present_copy(tex),xf,tw,th); screen_swap(); g_hd.pre_ok=0;
  g_last_present_tex=tex; g_last_flip=flip; g_last_w=tw; g_last_h=th;
}

static void present_cpu(u32* px, int w, int h){
  if(!g_cpu_tex || g_cpu_w!=w || g_cpu_h!=h){ if(g_cpu_tex){ glDeleteTextures(1,&g_cpu_tex); g_fb_sig_ok=0; } glGenTextures(1,&g_cpu_tex); glBindTexture(GL_TEXTURE_2D,g_cpu_tex); glTexStorage2D(GL_TEXTURE_2D,1,GL_RGBA8,w,h); g_cpu_w=w; g_cpu_h=h; }
  glBindTexture(GL_TEXTURE_2D,g_cpu_tex); glPixelStorei(GL_UNPACK_ROW_LENGTH,0); glTexSubImage2D(GL_TEXTURE_2D,0,0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,px);
  blit_to_screen(g_cpu_tex,1,w,h); g_last_is_rt=0; }
/* eviction: free memory-backed textures unused for ~40s and orphaned RTs, otherwise switching worlds slowly
   eats the iGPU's shared RAM. walks part of the table each frame; textures get recreated from memory if needed */
static u64 st_tex_evict, st_vb_evict;

static void tex_free(Tex* t){
  if(t->crop) tex_gl_free(t->crop);
  if(t->vol) tex_gl_free(t->vol);
  if(t->lay) tex_gl_free(t->lay);
  tex_gl_free(t); }

static void gpu_evict_step(void){
  static u32 cur, vcur; if(g_tr_on) return; int any=0;
  for(int n=0;n<TEXH/64;n++,cur=(cur+1)&(TEXH-1)){
    for(Tex** pp=&texh[cur];*pp;){ Tex* t=*pp; u32 age=g_frame-t->last_used; int busy=(t==g_zt); for(int i=0;i<8;i++) if(g_rt[i]==t) busy=1;
      int old= t->is_rt? (t->gva==~0ull && age>300) : (age>2400);
      if(old && !busy){ *pp=t->next; tex_free(t); st_tex_evict++; any=1; } else pp=&t->next; } }
  if(any){ mb_reset(); g_fb_sig_ok=0; memset(g_tdc,0,sizeof g_tdc); g_tmap_gen++; }
  int vany=0;
  for(int n=0;n<2048/64;n++,vcur=(vcur+1)&2047){
    for(VbC** pp=&vbc[vcur];*pp;){ VbC* e=*pp;
      if(g_submit_epoch-e->epoch>4800){ *pp=e->next; if(e->ar) va_drop(e->ar-1); else glDeleteBuffers(1,&e->id); free(e); st_vb_evict++; vany=1; } else pp=&e->next; } }
  if(vany) g_va_inval=1;
  names_ahead(); map_step(); }

static int present_addr(u64 cpu_addr, int w, int h){
  /* find the RT whose gva maps this memory */
  Tex* best=NULL;
  for(int k=0;k<TEXH;k++) for(Tex* t=texh[k];t;t=t->next) if(t->is_rt && gmmu_translate(t->gva)==cpu_addr){ if(!best || (t->w==(u32)w && t->h==(u32)h) || t->last_used>best->last_used) best=t; }
  trace_note("PRESENT %llx %dx%d -> %s %llx\n",(unsigned long long)cpu_addr,w,h,best?"rt":"(none, CPU)",(unsigned long long)(best?best->gva:0));
  if(best){ best->last_used=g_frame; fsr_present_note(best); g_blit_rt=1; g_present_rt=best; blit_to_screen(best->id,1,(int)best->w,(int)best->h); g_present_rt=NULL; g_blit_rt=0; g_last_is_rt=1; st_pres_rt++; return 1; }
  st_pres_cpu++;
  static int said; if(said<3){ said++;
    LOG("gpu: the image to present (%llx %dx%d) is not a known render target. Render targets:\n",(unsigned long long)cpu_addr,w,h);
    int n=0; for(int k=0;k<TEXH && n<12;k++) for(Tex* t=texh[k];t && n<12;t=t->next) if(t->is_rt){ n++;
      LOG("   rt gva=%llx cpu=%llx %ux%u fmt=%x used=%u\n",(unsigned long long)t->gva,(unsigned long long)gmmu_translate(t->gva),t->w,t->h,t->fkey,t->last_used); }
    if(!n) LOG("   (none: the game has not drawn with the GPU yet)\n"); }
  return 0; }

/* ============================================================ GPU thread */
extern void gpu_submit_now(u64* e, u32 n, u32 channel);
static u64 g_last_shot_hash; static u32 g_shot_done;   /* sequence number of the last screenshot taken */
static void do_screenshot(const char* path){
  int w=g_last_w? g_last_w : 1280, h=g_last_h? g_last_h : 720; if(g_last_is_rt){ w=(int)SF((u32)w,(u32)w,(u32)h); h=(int)SF((u32)h,(u32)w,(u32)h); }
  u8* px=malloc((size_t)w*h*4);
  if(g_last_present_tex){ GLuint fb; glGenFramebuffers(1,&fb); glBindFramebuffer(GL_FRAMEBUFFER,fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,g_last_present_tex,0); glReadBuffer(GL_COLOR_ATTACHMENT0);
    glPixelStorei(GL_PACK_ALIGNMENT,1); glReadPixels(0,0,w,h,GL_RGBA,GL_UNSIGNED_BYTE,px); glBindFramebuffer(GL_FRAMEBUFFER,0); glDeleteFramebuffers(1,&fb); }
  else memset(px,0,(size_t)w*h*4);
  u64 hh=1469598103934665603ull;
  for(int y=0;y<h;y++){ int sy= g_last_flip? y : h-1-y; for(int x=0;x<w;x++){ u32 v; memcpy(&v,px+((size_t)sy*w+x)*4,4); v|=0xFF000000u; hh^=v; hh*=1099511628211ull; } }
  if(path){ char p[1210]; snprintf(p,sizeof p,"%s.ppm",path); FILE* f=fopen(p,"wb");
    if(f){ fprintf(f,"P6\n%d %d\n255\n",w,h); for(int y=0;y<h;y++){ int sy= g_last_flip? y : h-1-y; for(int x=0;x<w;x++) fwrite(px+((size_t)sy*w+x)*4,1,3,f); } fclose(f); } }
  free(px); g_last_shot_hash=hh; }

/* debug: dump the recently used RTs to screenshots/ with some stats */
static void dump_rts(void){
  Tex* list[16]; int n=0;
  for(int k=0;k<TEXH;k++) for(Tex* t=texh[k];t;t=t->next) if(t->is_rt && !t->f.depth && !t->f.is_int){
    if(n<16){ list[n++]=t; } else { int mi=0; for(int i=1;i<16;i++) if(list[i]->last_used<list[mi]->last_used) mi=i; if(t->last_used>list[mi]->last_used) list[mi]=t; } }
  static int ndump; ndump++;
  LOG("---- render targets (dump %d, frame %u) ----\n",ndump,g_frame);
  path_mkdir(SP_LOGS,"captures");
  GLuint fb; glGenFramebuffers(1,&fb); glBindFramebuffer(GL_READ_FRAMEBUFFER,fb);
  for(int i=0;i<n;i++){ Tex* t=list[i]; u32 w=RW(t), h=RH(t); if(!w||!h||w>8192||h>8192) continue;
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0);
    if(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){ LOG("  rt %llx %ux%u fmt=%x: cannot be read\n",(unsigned long long)t->gva,t->w,t->h,t->fkey); continue; }
    u8* px=malloc((size_t)w*h*4); glReadBuffer(GL_COLOR_ATTACHMENT0); glPixelStorei(GL_PACK_ALIGNMENT,1);
    /* read as floats and clamped here: a float target read as bytes isn't clamped (GL_CLAMP_READ_COLOR is FIXED_ONLY) */
    { float* fp=malloc((size_t)w*h*16); glReadPixels(0,0,(GLsizei)w,(GLsizei)h,GL_RGBA,GL_FLOAT,fp);
      for(size_t k=0;k<(size_t)w*h*4;k++){ float v=fp[k]; v= v!=v? 0.f : v<0.f? 0.f : v>1.f? 1.f : v; px[k]=(u8)(v*255.f+0.5f); } free(fp); }
    u64 sr=0,sg=0,sb=0,sa=0,nz=0; size_t np=(size_t)w*h;
    for(size_t k=0;k<np;k++){ u8* q=px+k*4; sr+=q[0]; sg+=q[1]; sb+=q[2]; sa+=q[3]; if(q[0]+q[1]+q[2]>12) nz++; }
    LOG("  rt %llx %ux%u fmt=%x used=%u  average color=(%llu,%llu,%llu,a%llu)  non-black=%llu%%\n",(unsigned long long)t->gva,t->w,t->h,t->fkey,t->last_used,
      (unsigned long long)(sr/np),(unsigned long long)(sg/np),(unsigned long long)(sb/np),(unsigned long long)(sa/np),(unsigned long long)(nz*100/np));
    /* downscaled, max 480 wide */
    u32 step=(w+479)/480; if(!step || getenv("SWR_DUMP_FULL")) step=1;   /* SWR_DUMP_FULL=1: at the full size (tests) */ u32 ow=w/step, oh=h/step; char path[256]; snprintf(path,sizeof path,"%scaptures/rt_%d_%02d_%llx_%ux%u.ppm",path_cwd(SP_LOGS),ndump,i,(unsigned long long)t->gva,t->w,t->h);
    FILE* f=fopen(path,"wb"); if(f){ fprintf(f,"P6\n%u %u\n255\n",ow,oh); for(u32 y=0;y<oh;y++) for(u32 x=0;x<ow;x++){ u8* q=px+(((size_t)(h-1-y*step))*w+x*step)*4; fwrite(q,1,3,f); } fclose(f); }
    free(px); }
  glBindFramebuffer(GL_READ_FRAMEBUFFER,0); glDeleteFramebuffers(1,&fb);
  LOG("--------------------------------------------\n"); fflush(NULL);
}

static void APIENTRY gl_dbg(GLenum src, GLenum type, GLuint id, GLenum sev, GLsizei len, const GLchar* msg, const void* up){
  (void)src;(void)id;(void)len;(void)up; if(sev==GL_DEBUG_SEVERITY_NOTIFICATION) return; if(type==GL_DEBUG_TYPE_ERROR) WARN("GL: %s\n",msg); }
/* ============================================================ shader pack
   every new program's GLSL (driver independent) gets appended to shader_cache/shader_pack_v<TR_VERSION>.bin. at startup
   whatever isn't in the binary cache yet is compiled in the background. the pack can be moved to another PC */
static const char* pack_path(void){ static char p[400]; if(!p[0]) snprintf(p,sizeof p,"%sshader_cache/shader_pack_v%x.bin",path_cwd(SP_CACHE),TR_VERSION); return p; }
#define PACK_PATH pack_path()   /* versioned with the translator */
static u64* pk_keys; static u32 pk_n, pk_cap;

static int pk_has(u64 k){ if(!pk_cap) return 0; u32 i=(u32)(k^(k>>29))&(pk_cap-1); while(pk_keys[i]){ if(pk_keys[i]==k) return 1; i=(i+1)&(pk_cap-1); } return 0; }

static void pk_put(u64 k){ if(!k) k=1; if(pk_n*2>=pk_cap){ u32 oc=pk_cap; u64* ok=pk_keys; pk_cap= oc? oc*2 : 4096; pk_keys=calloc(pk_cap,8); pk_n=0; for(u32 i=0;i<oc;i++) if(ok[i]) pk_put(ok[i]); free(ok); }
  u32 i=(u32)(k^(k>>29))&(pk_cap-1); while(pk_keys[i]){ if(pk_keys[i]==k) return; i=(i+1)&(pk_cap-1); } pk_keys[i]=k; pk_n++; }
/* disk writes happen on a background thread; with AV scanning, an fopen on Windows can take tens of ms */
typedef struct AwJob { struct AwJob* next; char path[400]; u8* data; size_t n; int append; } AwJob;
static AwJob* volatile g_aw_head; static AwJob* g_aw_tail; static PMutex g_aw_m; static volatile int g_aw_on, g_aw_left;   /* g_aw_left: queued or being written, under g_aw_m */

static void aw_thread(void* arg){ plat_diag_role("cache-writer"); (void)arg; plat_thread_low_priority();
  for(;;){ pm_lock(&g_aw_m); AwJob* j=g_aw_head; if(j){ g_aw_head=j->next; if(!g_aw_head) g_aw_tail=NULL; } pm_unlock(&g_aw_m);
    if(!j){ plat_sleep_ns(20000000); continue; }
    FILE* f=fopen(j->path,j->append? "ab" : "wb"); if(f){ fwrite(j->data,1,j->n,f); fclose(f); } free(j->data); free(j);
    pm_lock(&g_aw_m); g_aw_left--; pm_unlock(&g_aw_m); } }

static void aw_init(void){ pm_init(&g_aw_m); g_aw_on= plat_thread(aw_thread,NULL,256*1024)? -1 : 1; }   /* at start, before the compile threads write */
static void aw_write(const char* path, const void* d, size_t n, int append){
  if(g_aw_on<=0){ FILE* f=fopen(path,append? "ab" : "wb"); if(f){ fwrite(d,1,n,f); fclose(f); } return; }
  AwJob* j=calloc(1,sizeof *j); snprintf(j->path,sizeof j->path,"%s",path); j->data=malloc(n?n:1); memcpy(j->data,d,n); j->n=n; j->append=append;
  pm_lock(&g_aw_m); if(g_aw_tail) g_aw_tail->next=j; else g_aw_head=j; g_aw_tail=j; g_aw_left++; pm_unlock(&g_aw_m); }

/* at exit (gpu_gl_rec_finish): what is still queued goes to disk, else a short session's new shaders are lost and the last
   record is cut in two. At most 3 s (a disk that hangs) */
static void aw_drain(void){
  if(g_aw_on<=0) return;
  for(u64 t0=plat_ns(); plat_ns()-t0<3000000000ull; plat_sleep_ns(2000000)){ pm_lock(&g_aw_m); int n=g_aw_left; pm_unlock(&g_aw_m); if(n<=0) return; }
  LOG("shaders: the cache writer did not finish in time at exit\n"); }

static void pack_add(u64 key, Sh* vs, Sh* fs){
  if(!vs->src || !fs->src || pk_has(key)) return; pk_put(key);
  u32 a=(u32)strlen(vs->src), b=(u32)strlen(fs->src), mg=0x4B435053; size_t n=4+8+4+a+4+b; u8* d=malloc(n), *q=d;
  memcpy(q,&mg,4); q+=4; memcpy(q,&key,8); q+=8; memcpy(q,&a,4); q+=4; memcpy(q,vs->src,a); q+=a; memcpy(q,&b,4); q+=4; memcpy(q,fs->src,b);
  aw_write(PACK_PATH,d,n,1); free(d); }

static void pack_add_sh(u64 key, Sh* s){
  if(!s->src || pk_has(key)) return; pk_put(key);
  u32 a=(u32)strlen(s->src), mg=0x33504853, st=(u32)s->stage; u8* d=malloc(20+a); { u8* q=d; memcpy(q,&mg,4); q+=4; memcpy(q,&key,8); q+=8; memcpy(q,&st,4); q+=4; memcpy(q,&a,4); q+=4; memcpy(q,s->src,a); }
  aw_write(PACK_PATH,d,20+a,1); free(d); }
typedef struct { u64 key; char* vs; char* fs; int sep; u32 stage; } PackEnt;
static PackEnt* wq; static u32 wq_n, wq_i, wq_done;
typedef struct { GLuint p, a, b; u64 key; } WarmJob;
static WarmJob wj[6]; static int wj_n;

/* Cached stage binaries are loaded before the game starts, in the order earlier runs first used them. That costs
   0.5-1 s on NVIDIA and Intel, but 22-45 s on AMD's Windows OpenGL driver (MEASURED from players' logs, issues #12 #39
   #45 #66 #68 #69: ~28-55 ms per glProgramBinary), with a black window; players closed it thinking the game hung.
   After SWR_WARM_BUDGET_MS (default 4000; 0 = no limit, the old behaviour) the rest are left to first use, which loads
   the same binary from shader_cache (sh_sep_ready). The window title shows the progress meanwhile. */
/* The shader preparation before the game's first frame, drawn in the window (the title says it too, but a fullscreen
   player never sees the title): black, "Preparing shaders  42%" in the game's font and a bar, then swapped. Only while
   warm_load / prebuild_shaders run (frac < 0: no bar); one black frame at the end. Nothing of it runs afterwards */
static int g_pb_shown;
static void pb_screen(const char* text, float frac){
  if(g_gles) return;
  int w=1,h=1; backend_window_size(&w,&h); if(w<2 || h<2) return;
  if(g_sk_state==0) g_sk_state= skip_prompt_load()? 1 : -1;
  glBindFramebuffer(GL_FRAMEBUFFER,0); glViewport(0,0,w,h); glDisable(GL_SCISSOR_TEST); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
  glDisable(GL_STENCIL_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glDisable(GL_BLEND); glColorMaski(0,1,1,1,1);
  glClearColor(0,0,0,1); glClear(GL_COLOR_BUFFER_BIT);
  if(text){ float k=(float)h/1080.0f; if(k<0.5f) k=0.5f;
    float bw=640*k, bh=8*k, bx=((float)w-bw)/2, by=(float)h*0.5f+12*k;
    if(g_sk_state>0){ float ts=1.1f*k, tw=sk_text(text,0,0,ts,1,0);
      glEnable(GL_BLEND); glBlendFuncSeparatei(0,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA); glBlendEquationSeparatei(0,GL_FUNC_ADD,GL_FUNC_ADD);
      glUseProgram(g_sk_prog); { float sc[4]={(float)w,(float)h,0,0}; glUniform4fv(g_sk_u_scr,1,sc); } glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,g_sk_tex); glBindSampler(0,0);
      glUniform1i(glGetUniformLocation(g_sk_prog,"t"),0); glBindVertexArray(g_scratch_vao);
      sk_text(text,((float)w-tw)/2,by-52*k,ts,1,1);
      glDisable(GL_BLEND); glUseProgram(0); }
    if(frac>=0){ if(frac>1) frac=1;   /* the bar, as cleared rectangles (GL's origin is bottom left) */
      glEnable(GL_SCISSOR_TEST);
      glScissor((int)bx,(int)((float)h-by-bh),(int)bw,(int)bh); glClearColor(0.25f,0.25f,0.25f,1); glClear(GL_COLOR_BUFFER_BIT);
      if(frac>0){ glScissor((int)bx,(int)((float)h-by-bh),(int)(bw*frac+0.5f),(int)bh); glClearColor(1,1,1,1); glClear(GL_COLOR_BUFFER_BIT); }
      glDisable(GL_SCISSOR_TEST); } }
  backend_gl_swap(); state_dirty(); g_pb_shown=1; }
extern void (*g_backend_status)(const char* text);
static void warm_load(void){
  pcache_init();cache_tidy();translated_load(); FILE* f=fopen(PACK_PATH,"rb"); if(!f) return; u32 cap=0; long good=0;
  const char* wb=getenv("SWR_WARM_BUDGET_MS"); long wb_ms= wb? atol(wb) : 4000;
  u64 wl_t0=plat_ns(), wl_budget= wb_ms<=0? ~0ull : (u64)wb_ms*1000000ull, wl_next=wl_t0+500000000ull; u32 wl_left=0;
  for(;;){ u32 mg,a,b; u64 key; good=ftell(f); if(fread(&mg,4,1,f)!=1 || (mg!=0x4B435053 && mg!=0x33504853) || fread(&key,8,1,f)!=1) break;
    if(mg==0x33504853){ u32 st=0; if(fread(&st,4,1,f)!=1 || fread(&a,4,1,f)!=1 || a>(8u<<20)) break;
      char* src=malloc(a+1); if(fread(src,1,a,f)!=a){ free(src); break; } src[a]=0;
      if(pk_has(key)){free(src);continue;}pk_put(key);
      if(g_worker!=1){
        if(g_pcache>0 && (st!=ST_VS || strstr(src,"gl_Position = vec4(0.0, 0.0, 0.0, 1.0)"))){
          u64 now=plat_ns(); if(now-wl_t0>wl_budget){ wl_left++; free(src); continue; }
          if(now>=wl_next){ char t[96]; snprintf(t,sizeof t,"Loading shaders (%u)",warm_stage_count); if(g_backend_status) g_backend_status(t);
            pb_screen("Loading shaders",-1); wl_next=now+250000000ull; }
          char path[400];snprintf(path,sizeof path,"%sshader_cache/%s_s%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);
          GLuint p=binary_load(path,1);if(p){GLint uloc=glGetUniformLocation(p,st==ST_VS?"swr_vp":"swr_at");warm_stage_put(key,p,uloc);}
        }free(src);continue;
      }
      char path[400]; snprintf(path,sizeof path,"%sshader_cache/%s_s%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);
      FILE* t= g_pcache? fopen(path,"rb") : NULL; if(t){ fclose(t); free(src); continue; }
      if(wq_n>=cap){ cap= cap? cap*2 : 256; wq=realloc(wq,cap*sizeof *wq); } wq[wq_n].key=key; wq[wq_n].vs=src; wq[wq_n].fs=NULL; wq[wq_n].sep=1; wq[wq_n].stage=st; wq_n++; continue; }
    if(fread(&a,4,1,f)!=1 || a>(8u<<20)) break;
    char* vs=malloc(a+1); if(fread(vs,1,a,f)!=a){ free(vs); break; } vs[a]=0;
    if(fread(&b,4,1,f)!=1 || b>(8u<<20)){ free(vs); break; } char* fs=malloc(b+1); if(fread(fs,1,b,f)!=b){ free(vs); free(fs); break; } fs[b]=0;
    if(pk_has(key)){ free(vs); free(fs); continue; } pk_put(key);
    char path[400]; snprintf(path,sizeof path,"%sshader_cache/%s_%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);
    FILE* t= g_pcache? fopen(path,"rb") : NULL; if(t){ fclose(t); free(vs); free(fs); continue; }   /* already have a binary for this PC */
    if(wq_n>=cap){ cap= cap? cap*2 : 256; wq=realloc(wq,cap*sizeof *wq); } wq[wq_n].key=key; wq[wq_n].vs=vs; wq[wq_n].fs=fs; wq[wq_n].sep=0; wq[wq_n].stage=0; wq_n++; }
  cache_cut(f,PACK_PATH,good);
  if(warm_stage_count)LOG("shaders: %u cached stage programs prepared before starting the game in %.1f s\n",warm_stage_count,(double)(plat_ns()-wl_t0)/1e9);
  if(wl_left) LOG("shaders: %u more cached stage programs load at first use (the %ld ms start budget ran out; SWR_WARM_BUDGET_MS=0 = all before starting)\n",wl_left,wb_ms);
  if(g_backend_status && plat_ns()-wl_t0>500000000ull) g_backend_status(NULL);
  if(g_pb_shown){ pb_screen(NULL,0); g_pb_shown=0; }   /* black again (prebuild_shaders draws its own) */
  if(wq_n) LOG("shaders: %u from the pack are precompiled in the background while you play\n",wq_n); }
static WJob* wlo[16]; static int wlo_n;

static void warm_step(void){
  if(g_worker==1){   /* compile thread available: feed it a few low priority jobs at a time */
    for(int j=0;j<wlo_n;){ if(__atomic_load_n(&wlo[j]->state,__ATOMIC_ACQUIRE)){ free(wlo[j]->own_vs); free(wlo[j]->own_fs); free(wlo[j]); wlo[j]=wlo[--wlo_n]; wq_done++;
        if(wq_done==wq_n) LOG("shaders: precompiled pack (%u programs)\n",wq_n); } else j++; }
    while(wlo_n<8 && wq_i<wq_n){ PackEnt* e=&wq[wq_i]; WJob* j=calloc(1,sizeof *j); j->own_vs=e->vs; j->own_fs=e->fs; j->vs=e->vs; j->fs=e->fs; j->key=e->key; j->keep=0; j->sep=e->sep; j->stype= e->stage==ST_VS? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER;
      if(!wr_push(&wq_lo,j)){ free(j); break; } e->vs=e->fs=NULL; wq_i++; wlo[wlo_n++]=j; }
    return; }
  if(g_par<=0 || !g_pcache) return;
  for(int j=0;j<wj_n;){ GLint done=0; glGetProgramiv(wj[j].p,0x91B1,&done); if(!done){ j++; continue; }
    GLint ok=0; glGetProgramiv(wj[j].p,GL_LINK_STATUS,&ok);
    if(ok)binary_save(wj[j].p,wj[j].key,0);
    glDeleteProgram(wj[j].p); glDeleteShader(wj[j].a); glDeleteShader(wj[j].b); wj[j]=wj[--wj_n]; wq_done++;
    if(wq_done==wq_n) LOG("shaders: precompiled pack (%u programs)\n",wq_n); }
  while(wj_n<4 && wq_i<wq_n){ PackEnt* e=&wq[wq_i++]; if(e->sep){ free(e->vs); e->vs=NULL; wq_done++; continue; } WarmJob* j=&wj[wj_n++]; j->key=e->key;
    j->a=glCreateShader(GL_VERTEX_SHADER); const char* s1=e->vs; glShaderSource(j->a,1,&s1,NULL); glCompileShader(j->a);
    j->b=glCreateShader(GL_FRAGMENT_SHADER); const char* s2=e->fs; glShaderSource(j->b,1,&s2,NULL); glCompileShader(j->b);
    j->p=glCreateProgram(); glAttachShader(j->p,j->a); glAttachShader(j->p,j->b); p_glProgramParameteri(j->p,GL_PROGRAM_BINARY_RETRIEVABLE_HINT,GL_TRUE); glLinkProgram(j->p);
    free(e->vs); free(e->fs); e->vs=e->fs=NULL; } }
/* ============================================================ shader pre-build (ini prebuild_shaders=1)
   Metroid Dread keeps every shader as NVN compiled programs in romfs/system/shd/*.bshdat. Before the game draws,
   every vertex and pixel program found there goes through what a draw does on first use (translate, sh_post, the
   separable program's binary under the same key), so a later draw loads a binary instead of compiling. Programs are
   keyed as a draw with all-float vertex attributes, textures and render targets keys them (key2 0): integer variants
   (skinning indices, integer targets) still build at first use. A file once done is listed (name and size) in
   shader_cache/prebuilt_<tag>_<TR_VERSION>.txt and skipped next time, so only new or changed files cost time; without any
   stored translation (deleted files, a first start after an update) the list doesn't count and everything is stored again */
int g_opt_prebuild;
extern int shader_program_check(const u8* code, u32 max_bytes, u32* out_len, int* type);
void (*g_backend_status)(const char* text);   /* the window title (backend_win32.c sets it); NULL elsewhere */
static void backend_status(const char* t){ if(g_backend_status) g_backend_status(t); }
static int pb_no_cb(u32 idx, u32 off, u32* out){ (void)idx; (void)off; *out=0; trans_overflow=1; return 0; }   /* no GPU state yet */
static void prebuild_shaders(void){
  if(!g_opt_prebuild || g_gles || g_sep!=1) return;
  pcache_init(); if(g_pcache<=0){ LOG("shaders: pre-build needs program binaries, which this driver lacks\n"); return; }
  extern char g_romfs_dir_override[1024]; char dir[1200];
  if(g_romfs_dir_override[0]) snprintf(dir,sizeof dir,"%s/system/shd",g_romfs_dir_override); else snprintf(dir,sizeof dir,"%sromfs/system/shd",g_datadir);
  PDir d; if(plat_dir_open(&d,dir)){ LOG("shaders: pre-build: no shader folder at %s\n",dir); return; }
  typedef struct { char name[256]; u64 size; } PbFile; PbFile* fl=NULL; u32 nf=0, cap=0;
  while(plat_dir_next(&d)){ size_t l=strlen(d.name); if(d.is_dir || l<7 || l>=256 || strcmp(d.name+l-7,".bshdat")) continue;
    if(nf==cap){ cap= cap? cap*2 : 512; fl=realloc(fl,cap*sizeof *fl); } snprintf(fl[nf].name,256,"%s",d.name); fl[nf].size=d.size; nf++; }
  plat_dir_close(&d);
  char donep[400]; snprintf(donep,sizeof donep,"%sshader_cache/prebuilt_%s_%x%s.txt",path_cwd(SP_CACHE),g_pc_tag,TR_VERSION,ssr_started()? "_ssr" : "");   /* a new translation pre-builds again, and so do the shaders changed for rough_ssr */
  char* done=NULL; { FILE* f= translated_count? fopen(donep,"rb") : NULL; if(f){ fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET); done=calloc(1,(size_t)n+2); done[0]='\n'; if(fread(done+1,1,(size_t)n,f)){} fclose(f); } }
  u32 todo=0; for(u32 i=0;i<nf;i++){ char ln[300]; snprintf(ln,sizeof ln,"\n%s %llu\n",fl[i].name,(unsigned long long)fl[i].size);
    if(done && strstr(done,ln)) fl[i].size=~0ull; else todo++; }   /* size ~0: already built */
  free(done);
  if(!todo){ LOG("shaders: pre-build: all %u shader files were built before\n",nf); free(fl); if(g_pb_shown){ pb_screen(NULL,0); g_pb_shown=0; } return; }
  LOG("shaders: pre-build: %u of %u shader files to go through\n",todo,nf);
  u64* seen=calloc(1u<<16,8); u32 nseen=0;   /* program hash ^ stage, open addressing */
  u64 t0=plat_ns(), last_ui=0; u32 progs=0, built=0, had=0, failed=0, filesdone=0; u64 compile_ns=0;
  u64 tot_b=0, done_b=0; for(u32 i=0;i<nf;i++) if(fl[i].size!=~0ull) tot_b+=fl[i].size; if(!tot_b) tot_b=1;
  pb_screen("Preparing shaders  0%",0);
  FILE* df=fopen(donep,translated_count? "ab" : "wb");
  u64 had_ns=0, had_max; { const char* wb=getenv("SWR_WARM_BUDGET_MS"); long ms= wb? atol(wb) : 4000; had_max= ms<=0? ~0ull : (u64)ms*1000000ull; }
  for(u32 fi=0;fi<nf;fi++){ if(fl[fi].size==~0ull) continue;
    char path[1500]; snprintf(path,sizeof path,"%s/%s",dir,fl[fi].name);
    FILE* f=fopen(path,"rb"); if(!f) continue; u8* buf=malloc(fl[fi].size+8); size_t n=fread(buf,1,fl[fi].size,f); fclose(f);
    for(size_t o=0;o+128<=n;o+=4){
      u32 w0; memcpy(&w0,buf+o,4); if(((w0>>5)&31)!=3 || ((w0&31)!=1 && (w0&31)!=2)) continue;
      u32 avail= n-o>0x10000? 0x10000 : (u32)(n-o), len=0; int ty=0;
      if(!shader_program_check(buf+o,avail,&len,&ty)) continue;
      int stage= ty==1? ST_VS : ty==5? ST_FS : -1; if(stage<0) continue;
      u32 hl; u64 h=shader_hash(buf+o,avail,&hl);
      { u64 k=(h^(u64)(stage+1))|1; u32 i=(u32)(k^(k>>31))&0xFFFF; while(seen[i] && seen[i]!=k) i=(i+1)&0xFFFF;
        if(seen[i]) continue; if(nseen>=60000) continue; seen[i]=k; nseen++; }
      progs++;
      ShaderInfo si; memset(&si,0,sizeof si); g_sh_bind= stage==ST_VS? 0 : 4;
      u64 tk=translated_key(h,stage,0,&si); Translated* c=translated_get(tk); char* src=NULL;
      if(c){ si=c->si; src=malloc(strlen(c->src)+1); strcpy(src,c->src); }
      else { trans_ndep=0; trans_overflow=0; g_shader_cb_read=pb_no_cb; src=shader_to_glsl(buf+o,avail,stage,&si); g_shader_cb_read=sh_cb_read;
        if(!src || si.unsupported){ free(src); failed++; continue; }
        src=sh_post(src,stage); translated_save(tk,&si,src); }   /* translated_save skips one that needed constant buffers */
      if(stage==ST_VS) src=dlg_vs_xfb(src); else src=sr_fs_spec(sh_loop_exit(src));
      src=sh_no_opt(src,h);
      Sh* s=calloc(1,sizeof *s); s->stage=stage; s->hash=h; s->src=src; u64 key=sh_key(s);
      char bp[400]; snprintf(bp,sizeof bp,"%sshader_cache/%s_s%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);
      FILE* t=fopen(bp,"rb");
      if(t){ fclose(t); had++;
        /* a binary the pack didn't list (first start after an update that left this program as it was): ready for the game
           too, like the ones built below, within warm_load's time budget */
        if(!pk_has(key) && had_ns<had_max && (stage!=ST_VS || strstr(src,"gl_Position = vec4(0.0, 0.0, 0.0, 1.0)"))){ u64 c0=plat_ns();
          GLuint p=binary_load(bp,1); if(p) warm_stage_put(key,p,glGetUniformLocation(p,stage==ST_VS?"swr_vp":"swr_at")); had_ns+=plat_ns()-c0; } }
      else { u64 c0=plat_ns();
        GLuint a=glCreateShader(stage==ST_VS? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER); const char* s1=src; glShaderSource(a,1,&s1,NULL); glCompileShader(a);
        GLuint p=glCreateProgram(); glAttachShader(p,a); p_glProgramParameteri(p,0x8258,GL_TRUE); p_glProgramParameteri(p,GL_PROGRAM_BINARY_RETRIEVABLE_HINT,GL_TRUE);
        glLinkProgram(p); glDeleteShader(a); GLint ok=0; glGetProgramiv(p,GL_LINK_STATUS,&ok);
        if(ok){ binary_save(p,key,1); built++;
          /* kept ready for the game, as warm_load does with binaries from earlier runs (same stage rule): warm_load ran
             before this, so a program built now would otherwise be loaded back from disk at its first draw (measured
             10-20 ms each on a GTX 1080: 264 such loads in a first session) */
          if(stage!=ST_VS || strstr(src,"gl_Position = vec4(0.0, 0.0, 0.0, 1.0)")){ warm_stage_put(key,p,glGetUniformLocation(p,stage==ST_VS?"swr_vp":"swr_at")); p=0; } }
        else failed++;
        if(p) glDeleteProgram(p); compile_ns+=plat_ns()-c0; }
      pack_add_sh(key,s); free(src); free(s);
      u64 now=plat_ns(); if(now-last_ui>100000000ull){ last_ui=now; char st[160];
        snprintf(st,sizeof st,"Building shaders: file %u of %u, %u shaders (%u new)",filesdone+1,todo,progs,built); backend_status(st);
        float fr=(float)((double)(done_b+o)/(double)tot_b); snprintf(st,sizeof st,"Preparing shaders  %d%%",(int)(fr*100)); pb_screen(st,fr); } }
    free(buf); filesdone++; done_b+=fl[fi].size;
    if(df){ fprintf(df,"%s %llu\n",fl[fi].name,(unsigned long long)fl[fi].size); fflush(df); } }
  if(df) fclose(df);
  backend_status(NULL); free(seen); free(fl);
  pb_screen(NULL,0); g_pb_shown=0;   /* black until the game's first frame */
  LOG("shaders: pre-build: %u files, %u programs: %u compiled now (%.1f s), %u had a binary, %u failed; %.1f s in all\n",
      filesdone,progs,built,compile_ns/1e9,had,failed,(plat_ns()-t0)/1e9); }
static GLuint g_rs_ubo;   /* 1/scale for the shaders: rs_update */
/* ============================================================ first draws ahead (Intel's Windows driver)
   Intel's OpenGL driver compiles a shader pair for real at its first draw (20-70 ms each), seven of Dread's pixel shaders
   once more at their second draw, and none of that is kept in the program binaries: every session had 180-660 ms frames
   where a new scene starts (Iris Xe, MEASURED). So every pair in the shipped pipeline list (vertex + pixel shader, target
   formats, blending) is drawn twice into a 16x16 target while the game boots, when this thread has nothing else to do;
   what is left at the first picture is done right there. Other drivers: off. SWR_WARM_DRAW=0/1 = never / always (tests) */
typedef struct { u64 vs, fs; u32 nc, col[8], dep; struct { u32 en,sc,dc,cop,sa,da,aop,mask; } bl[8]; GLuint pv, pf; } WdRec;
static struct { WdRec* w; u32 n, pos, slow, left; u64 ns; } g_wd;
static WdRec* wd_read(const char* path, u32* n){ *n=0; FILE* f=fopen(path,"rb"); if(!f) return NULL; u32 hd[4]; WdRec* w=NULL;   /* the list's layout: snxvk pipeline.c, "SWR: pipeline recipes" */
  if(fread(hd,16,1,f)==1 && hd[0]==0x524B5653 && hd[1]==0x31434552 && hd[2]==1160 && hd[3]<100000 && (w=calloc(hd[3]+1,sizeof *w))){ u8 b[1368];
    for(u32 i=0;i<hd[3] && fread(b,1368,1,f)==1;i++){ WdRec* q=&w[*n]; u32 pres; memcpy(&q->vs,b,8); memcpy(&q->fs,b+160,8); memcpy(&pres,b+200,4);
      const u8* k=b+208+40+24+512+264; memcpy(&q->nc,k,4); memcpy(q->col,k+4,32); memcpy(&q->dep,k+36,4); memcpy(q->bl,k+44,256);
      if((pres&~17u) || !(pres&1) || q->nc>8) continue; if(!(pres&16)) q->fs=0; (*n)++; } }
  fclose(f); return w; }
static GLenum wd_fmt(u32 v){ switch(v){ case 122: return GL_R11F_G11F_B10F; case 37: return GL_RGBA8; case 100: return GL_R32F; case 97: return GL_RGBA16F; case 129: return GL_DEPTH24_STENCIL8; case 124: return GL_DEPTH_COMPONENT16; } return 0; }
static GLenum wd_bf(u32 v){ static const GLenum t[]={GL_ZERO,GL_ONE,GL_SRC_COLOR,GL_ONE_MINUS_SRC_COLOR,GL_DST_COLOR,GL_ONE_MINUS_DST_COLOR,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_DST_ALPHA,GL_ONE_MINUS_DST_ALPHA,GL_CONSTANT_COLOR,GL_ONE_MINUS_CONSTANT_COLOR,GL_CONSTANT_ALPHA,GL_ONE_MINUS_CONSTANT_ALPHA,GL_SRC_ALPHA_SATURATE}; return v<15? t[v] : GL_ONE; }
static GLenum wd_be(u32 v){ static const GLenum t[]={GL_FUNC_ADD,GL_FUNC_SUBTRACT,GL_FUNC_REVERSE_SUBTRACT,GL_MIN,GL_MAX}; return v<5? t[v] : GL_FUNC_ADD; }
static GLuint wd_prog(u64 h, int stage){ Sh s; memset(&s,0,sizeof s); s.stage=stage; s.hash=h; char nul[64];   /* the program warm_load or the pre-build has ready; 0 = none */
  if(!h){ snprintf(nul,sizeof nul,"#version %d core\nvoid main(){}\n",g_glsl_version); s.hash=0x4E554C4C46530001ull; s.src=nul; }
  else { u64 tk=translated_key(h,stage,0,&s.si); Translated* c=translated_get(tk); if(!c) return 0; s.si=c->si; s.src=malloc(strlen(c->src)+1); strcpy(s.src,c->src); if(stage==ST_VS) s.src=dlg_vs_xfb(s.src); else s.src=sr_fs_spec(sh_loop_exit(s.src)); s.src=sh_no_opt(s.src,h); }
  u64 key=sh_key(&s); if(h) free(s.src);
  for(WarmStage* w=warm_stages[(u32)(key^(key>>32))&511];w;w=w->next) if(w->key==key) return w->program;
  char path[400]; snprintf(path,sizeof path,"%sshader_cache/%s_s%016llx.bin",path_cwd(SP_CACHE),g_pc_tag,(unsigned long long)key);   /* warm_load's start budget ran out before it (slow disk) */
  GLuint p= g_pcache>0? binary_load(path,1) : 0; if(p) warm_stage_put(key,p,glGetUniformLocation(p,stage==ST_VS?"swr_vp":"swr_at"));
  return p; }
static void warm_draws_init(void){
  int on=g_gl_intel;
  { const char* e=getenv("SWR_WARM_DRAW"); if(e) on=atoi(e)!=0; }
  if(!on || g_gles || g_sep!=1) return;
  extern char g_exedir[1024]; char path[1200]; snprintf(path,sizeof path,"%svulkan_native/pipeline_recipes_shipped.bin",g_exedir);
  u32 n, k=0; u64 t0=plat_ns(); WdRec* w=wd_read(path,&n); if(!w){ LOG("shaders: draws ahead: no list at %s\n",path); return; }
  for(u32 i=0;i<n;i++){ w[i].pv=wd_prog(w[i].vs,ST_VS); w[i].pf=wd_prog(w[i].fs,ST_FS); if(w[i].pv && w[i].pf) w[k++]=w[i]; }
  LOG("shaders: %u of %u shader pairs are drawn twice ahead while the game boots (%.0f ms to look up)\n",k,n,(plat_ns()-t0)/1e6);
  if(k){ g_wd.w=w; g_wd.n=k; } else free(w); }
/* SWR_WARM_DRAW=2 (AMD test): every pair in the log before its draw, and in the first round SWR_WARM_DRAW_PAUSE=ms with nothing sent after it */
static void wd_note(const WdRec* q, u32 at, u32 n){ static int lg=-1; if(lg<0){ const char* e=getenv("SWR_WARM_DRAW"); lg= e && atoi(e)==2; }
  if(g_crash_ns || !lg) return; snprintf(g_gl_doing,sizeof g_gl_doing,"draw ahead %u of %u: vs %016llx fs %016llx",at+1,2*n,(unsigned long long)q->vs,(unsigned long long)q->fs);
  if(at<n) LOG("shaders: %s\n",g_gl_doing); }
static void wd_pause(void){ static int ms=-1; if(ms<0){ const char* e=getenv("SWR_WARM_DRAW_PAUSE"); ms= e? atoi(e) : 0; } if(ms>0){ plat_sleep_ns((i64)ms*1000000); glFinish(); } }
/* draws until the list is done, or (idle) until there is work in the queue */
static void warm_draws(int idle){ u64 t0=plat_ns(); u32 n=g_wd.n; WdRec* w=g_wd.w; if(!idle) g_wd.left=2*n-g_wd.pos;
  GLuint fbo; glGenFramebuffers(1,&fbo); glBindFramebuffer(GL_FRAMEBUFFER,fbo); GLuint ct[8]={0}, dt=0; u32 cf[8]={0}, df=0;
  static GLuint vao; GLuint ub, ib; glGenBuffers(1,&ub); glBindBuffer(GL_UNIFORM_BUFFER,ub); { void* z=calloc(1,65536); glBufferData(GL_UNIFORM_BUFFER,65536,z,GL_STATIC_DRAW); free(z); }
  if(!vao) glGenVertexArrays(1,&vao); glBindVertexArray(vao); glGenBuffers(1,&ib); glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ib); { u32 z[3]={0,1,2}; glBufferData(GL_ELEMENT_ARRAY_BUFFER,12,z,GL_STATIC_DRAW); }
  for(int i=0;i<36;i++) glBindBufferBase(GL_UNIFORM_BUFFER,i,ub); for(int i=0;i<16;i++) glBindBufferBase(GL_SHADER_STORAGE_BUFFER,i,ub);
  glViewport(0,0,16,16); glDisable(GL_SCISSOR_TEST); glDisable(GL_CULL_FACE); glDisable(GL_STENCIL_TEST); glDisable(GL_DEPTH_TEST);
  glUseProgram(0); p_bpp(g_pipe);
  for(;g_wd.pos<2*n;g_wd.pos++){ WdRec* q=&w[g_wd.pos%n]; if(idle && __atomic_load_n(&qh,__ATOMIC_ACQUIRE)!=qt) break;
    GLenum db[8]; for(u32 c=0;c<8;c++){ u32 v= c<q->nc? q->col[c] : 0; GLenum gf=wd_fmt(v); db[c]= gf? GL_COLOR_ATTACHMENT0+c : GL_NONE;
      if(cf[c]!=gf){ cf[c]=gf; if(ct[c]) glDeleteTextures(1,&ct[c]); ct[c]=0; if(gf){ glGenTextures(1,&ct[c]); glBindTexture(GL_TEXTURE_2D,ct[c]); glTexStorage2D(GL_TEXTURE_2D,1,gf,16,16); } glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+c,GL_TEXTURE_2D,ct[c],0); } }
    { GLenum gf=wd_fmt(q->dep); if(df!=gf){ df=gf; glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0); if(dt) glDeleteTextures(1,&dt); dt=0; if(gf){ glGenTextures(1,&dt); glBindTexture(GL_TEXTURE_2D,dt); glTexStorage2D(GL_TEXTURE_2D,1,gf,16,16);
        glFramebufferTexture2D(GL_FRAMEBUFFER,gf==GL_DEPTH24_STENCIL8? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,dt,0); } } if(gf){ glEnable(GL_DEPTH_TEST); glDepthFunc(GL_LEQUAL); } else glDisable(GL_DEPTH_TEST); }
    glDrawBuffers(q->nc? (GLsizei)q->nc : 1,db);
    for(u32 c=0;c<8;c++){ u32 m= c<q->nc? q->bl[c].mask : 15; glColorMaski(c,m&1,(m>>1)&1,(m>>2)&1,(m>>3)&1); if(c<q->nc && q->bl[c].en){ glEnablei(GL_BLEND,c); glBlendFuncSeparatei(c,wd_bf(q->bl[c].sc),wd_bf(q->bl[c].dc),wd_bf(q->bl[c].sa),wd_bf(q->bl[c].da)); glBlendEquationSeparatei(c,wd_be(q->bl[c].cop),wd_be(q->bl[c].aop)); } else glDisablei(GL_BLEND,c); }
    p_ups(g_pipe,1,q->pv); p_ups(g_pipe,2,q->pf);
    wd_note(q,g_wd.pos,n); glFinish(); u64 a=plat_ns(); glDrawElementsInstancedBaseVertexBaseInstance(GL_TRIANGLES,3,GL_UNSIGNED_INT,(void*)0,1,0,0); glFinish(); if(plat_ns()-a>3000000ull) g_wd.slow++; if(g_wd.pos<n) wd_pause(); }
  if(!g_crash_ns) g_gl_doing[0]=0;
  while(glGetError()!=GL_NO_ERROR){}
  for(u32 c=0;c<8;c++){ glColorMaski(c,1,1,1,1); glDisablei(GL_BLEND,c); } glDisable(GL_DEPTH_TEST);
  g_pipe_on=0; g_pipe_vs=g_pipe_fs=0; glBindFramebuffer(GL_FRAMEBUFFER,0); glDeleteFramebuffers(1,&fbo); for(int c=0;c<8;c++) if(ct[c]) glDeleteTextures(1,&ct[c]); if(dt) glDeleteTextures(1,&dt);
  for(int i=0;i<36;i++) glBindBufferBase(GL_UNIFORM_BUFFER,i,0); for(int i=0;i<16;i++) glBindBufferBase(GL_SHADER_STORAGE_BUFFER,i,0); glBindVertexArray(0); glDeleteBuffers(1,&ub); glDeleteBuffers(1,&ib);
  if(g_rs_ubo){ extern int g_rs_binding; glBindBufferBase(GL_UNIFORM_BUFFER,(GLuint)g_rs_binding,g_rs_ubo); }
  g_fb_sig_ok=0; memset(g_ub_bound,0,sizeof g_ub_bound); state_dirty(); mb_reset(); glBindFramebuffer(GL_FRAMEBUFFER,g_fbo);
  g_wd.ns+=plat_ns()-t0;
  if(g_wd.pos>=2*n){ LOG("shaders: %u pairs drawn ahead in %.1f s, %u draws over 3 ms; the last %u draws (%.1f s) held up the first picture\n",n,g_wd.ns/1e9,g_wd.slow,g_wd.left,idle? 0.0 : (plat_ns()-t0)/1e9); free(w); memset(&g_wd,0,sizeof g_wd); } }
/* performance.txt: the lines are put together in memory and written on the log's thread (plat_awrite) with each 5-second
   report: a write that takes long (antivirus, a sleeping disk) held up the GPU thread. GPU thread only */
static int g_rf; static u64 g_rf_t0; static char g_rfb[32768]; static int g_rfn;   /* g_rf: the header is out */
extern int plat_thread_cpu_text(char* out, int cap, u64 now, int prime);   /* rt.h */
static void rf_send(void){ static int app; static char pp[1200]; if(!pp[0]) snprintf(pp,sizeof pp,"%sperformance.txt",path_cwd(SP_LOGS));
  if(g_rfn) plat_awrite(pp,g_rfb,(size_t)g_rfn,app); app=1; g_rfn=0; }
static void rf_put(const char* fmt, ...){ if(g_rfn>(int)sizeof g_rfb-2048) rf_send();
  int room=(int)sizeof g_rfb-g_rfn; va_list a; va_start(a,fmt); int n=vsnprintf(g_rfb+g_rfn,(size_t)room,fmt,a); va_end(a); if(n>0) g_rfn+= n<room? n : room-1; }
static u64 g_fr_t0, g_fr_max; static int g_fr_slow; static u64 g_fr_shnew;
/* ---- dynamic res: move every RT to the new scale with a GPU copy */
/* UBO with 1/scale for gl_FragCoord math (shaders do uv = pos * 1/native size) */

static void rs_update(void){ extern int g_rs_binding;
  if(!g_rs_ubo){ GLint mx=84; glGetIntegerv(GL_MAX_UNIFORM_BUFFER_BINDINGS,&mx); if(mx<2) return; g_rs_binding=mx-1; glGenBuffers(1,&g_rs_ubo); glBindBuffer(GL_UNIFORM_BUFFER,g_rs_ubo); glBufferData(GL_UNIFORM_BUFFER,16,NULL,GL_DYNAMIC_DRAW); }
  float v[4]={1.0f/g_ds,1.0f/g_ds,g_ds,0}; glBindBuffer(GL_UNIFORM_BUFFER,g_rs_ubo); glBufferSubData(GL_UNIFORM_BUFFER,0,16,v); glBindBufferBase(GL_UNIFORM_BUFFER,(GLuint)g_rs_binding,g_rs_ubo); }

/* the widest game picture (docked; 32:9 = 2560) times the scale must fit the driver's texture and framebuffer size.
   aspect=window: the base written from the window (loader.c), and its longer side, which is the height in a tall window.
   Above 4x also the video memory: render targets, filter copies, TAA / AO images take ~140 bytes per pixel of the game picture
   (MEASURED: 4.8 GB at 8K, Native Vulkan + TAA + AO); use more than 60% of the card's memory (Windows and the driver need the rest) and it pages to system RAM (16K on a 12 GB
   card: OpenGL 0.2 FPS, Native Vulkan stuck at the boot logo). Up to 4x nothing changes. */
float swr_res_cap(float s, int max_dim, int vram_mb, const char* who){
  extern int g_opt_ultrawide; int w= g_opt_ultrawide==4? 2560 : g_opt_ultrawide==1? 1680 : g_opt_ultrawide==2? 1440 : 1600, h= g_opt_ultrawide==1 || g_opt_ultrawide==4? 720 : 900;
  { extern int dread_aspect_window_base(u32*,u32*); u32 bw, bh; if(g_opt_ultrawide==3 && dread_aspect_window_base(&bw,&bh)){ w=(int)bw; h=(int)bh; } }
  int side= w>h? w : h;
  float cap=s; const char* why=NULL;
  if(max_dim>0){ float c=floorf((float)max_dim/side*100.f)/100.f; if(c<cap){ cap=c; why="pixels across"; } }
  if(vram_mb>0 && cap>4.f){ float c=floorf(sqrtf(0.6f*vram_mb*1048576.f/140.f/((float)w*h))*100.f)/100.f; if(c<4.f) c=4.f; if(c<cap){ cap=c; why="video memory"; } }
  if(cap<s){ static int said; if(!said++) LOG("%s: resolution x%.2f is more than this GPU holds (%s: %d across allowed, %d MB): using x%.2f\n",who,s,why,max_dim,vram_mb,cap); }
  return cap; }
static float gl_res_cap(float s){
  static GLint m=-1, vram=0; if(m<0){ GLint a=0,b=0,c=0,v[2]={0,0}; glGetIntegerv(GL_MAX_TEXTURE_SIZE,&a); glGetIntegerv(GL_MAX_RENDERBUFFER_SIZE,&b);
    glGetIntegerv(0x9315 /* GL_MAX_FRAMEBUFFER_WIDTH */,&c); glGetIntegerv(GL_MAX_VIEWPORT_DIMS,v); m=a;
    if(b>0 && b<m) m=b; if(c>0 && c<m) m=c; if(v[0]>0 && v[0]<m) m=v[0];
    GLint kb[4]={0,0,0,0}; glGetIntegerv(0x9047 /* GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX (NVIDIA, Mesa) */,kb); vram=kb[0]/1024;
    if(vram<=0){ kb[0]=0; glGetIntegerv(0x87FC /* TEXTURE_FREE_MEMORY_ATI: free, not total */,kb); vram=kb[0]/1024; }
    while(glGetError()!=GL_NO_ERROR){} }
  return swr_res_cap(s,m,vram,"opengl"); }
/* one render target to another scale (osf -> nsf), with its picture */
static void rt_resize(Tex* t, float osf, float nsf){
  glDisable(GL_SCISSOR_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1); glDepthMask(GL_TRUE); glStencilMaskSeparate(GL_FRONT_AND_BACK,0xFF);
    u32 ow=(u32)(t->w*osf+0.5f), oh=(u32)(t->h*osf+0.5f), nw=(u32)(t->w*nsf+0.5f), nh=(u32)(t->h*nsf+0.5f); if(!ow) ow=1; if(!oh) oh=1; if(!nw) nw=1; if(!nh) nh=1;
    GLuint nt=0; glGenTextures(1,&nt); glBindTexture(GL_TEXTURE_2D,nt); glTexStorage2D(GL_TEXTURE_2D,1,t->f.ifmt,nw,nh);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAX_LEVEL,0); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR); glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    int ds= t->f.depth && t->f.fmt==GL_DEPTH_STENCIL;
    GLenum att= t->f.depth? (ds? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT) : GL_COLOR_ATTACHMENT0;
    GLbitfield mask= t->f.depth? (GL_DEPTH_BUFFER_BIT|(ds? GL_STENCIL_BUFFER_BIT : 0)) : GL_COLOR_BUFFER_BIT;
    GLenum none=GL_NONE, c0=GL_COLOR_ATTACHMENT0;
    glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_READ_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER,att,GL_TEXTURE_2D,t->id,0); glReadBuffer(t->f.depth? GL_NONE : GL_COLOR_ATTACHMENT0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,GL_DEPTH_STENCIL_ATTACHMENT,GL_TEXTURE_2D,0,0);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,att,GL_TEXTURE_2D,nt,0); glDrawBuffers(1,t->f.depth? &none : &c0);
    glBlitFramebuffer(0,0,(GLint)ow,(GLint)oh,0,0,(GLint)nw,(GLint)nh,mask,(t->f.depth||t->f.is_int)? GL_NEAREST : GL_LINEAR);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER,att,GL_TEXTURE_2D,0,0); glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,att,GL_TEXTURE_2D,0,0);
    if(g_last_present_tex==t->id) g_last_present_tex=nt;
    glDeleteTextures(1,&t->id); t->id=nt; t->wgen++;
    if(t->crop){ tex_gl_free(t->crop); t->crop=NULL; }
    /* assembled cubemaps/arrays/mip chains have scaled storage too: rebuild them at the new size */
    if(t->lay){ tex_gl_free(t->lay); t->lay=NULL; }
    if(t->view){ glDeleteTextures(1,&t->view); t->view=0; } }
static void rt_resize_end(void){ GLenum c0=GL_COLOR_ATTACHMENT0; glBindFramebuffer(GL_READ_FRAMEBUFFER,g_rfbo); glReadBuffer(GL_COLOR_ATTACHMENT0); glBindFramebuffer(GL_DRAW_FRAMEBUFFER,g_dfbo); glDrawBuffers(1,&c0);
  g_fb_sig_ok=0; g_tmap_gen++; mb_reset(); state_dirty(); glBindFramebuffer(GL_FRAMEBUFFER,g_fbo); }
static void rt_rescale2(float ns, float nlo){
  float old=g_scale, olo=g_lo; if(ns==old && nlo==olo) return;
  int n=0;
  /* parked aliases (gva ~0, alias set) come back through rt_texture without a size check: resize them too */
  for(int k=0;k<TEXH;k++) for(Tex* t=texh[k];t;t=t->next){ if(!t->is_rt || (t->gva==~0ull && !t->alias)) continue;
    float osf=TSF_(t,old,olo), nsf=TSF_(t,ns,nlo); if(osf==nsf) continue;   /* stays at its size (small targets at the guest size) */
    rt_resize(t,osf,nsf); n++; }
  while(glGetError()!=GL_NO_ERROR){}
  g_scale=ns; g_lo=nlo; g_ds=ns; rs_update(); rt_resize_end();
  if(ns!=old) LOG("gpu: internal resolution %.0f%% -> %.0f%% (%d render targets)\n",old*100,ns*100,n);
  if(nlo!=olo){ if(nlo<1.0f) LOG("gpu: FSR 1: the 3D picture is drawn at %.0f%% and upscaled to %.0f%%\n",ns*nlo*100,ns*100); else LOG("gpu: FSR off\n"); }
  if(g_rf) rf_put("   internal resolution %.0f%% -> %.0f%%\n",old*olo*100,ns*nlo*100); }
static void rt_rescale(float ns){ rt_rescale2(ns,g_lo); }
static u64 rd_t0, rd_f0, rd_busy0, rd_cpu0, rd_swap; static int rd_hold, rd_up; static u64 rd_lastdown;

static void res_dyn_step(void){
  extern int g_opt_resdyn; extern float g_opt_resmin, g_opt_resf;
  if(!g_opt_resdyn || g_gles || !p_cis) return;
  u64 now=plat_ns(); extern u64 plat_thread_cpu_ns(void);
  if(!rd_t0){ rd_t0=now; rd_f0=g_frame; rd_busy0=g_gpu_busy; rd_cpu0=plat_thread_cpu_ns(); rd_swap=0; return; }
  u64 dt=now-rd_t0; if(dt<1000000000ull) return;
  double fps=(double)(g_frame-rd_f0)*1e9/dt, swapw=(double)rd_swap/dt, busy=(double)(g_gpu_busy-rd_busy0)/dt; u64 c=plat_thread_cpu_ns(); double cpu=(double)(c-rd_cpu0)/dt;
  rd_t0=now; rd_f0=g_frame; rd_busy0=g_gpu_busy; rd_cpu0=c; rd_swap=0;
  { static int tst=-1; if(tst<0) tst=getenv("SWR_RES_TEST")!=NULL; if(tst){ rt_rescale(g_scale>0.95f? 0.7f : 1.0f); return; } }   /* test: flip the scale back and forth */
  { /* compiling shaders / loading: those hitches aren't GPU load, don't drop res */
    static u64 last_new; u32 pend=__atomic_load_n(&wq_hi.t,__ATOMIC_RELAXED)-__atomic_load_n(&wq_hi.h,__ATOMIC_RELAXED);
    if(pend>0 || st_sh_new!=last_new){ last_new=st_sh_new; rd_hold=2; return; } }
  if(rd_hold>0){ rd_hold--; return; }
  float mx=gl_res_cap(g_opt_resf), mn=g_opt_resmin; if(mn>mx) mn=mx;
  /* GPU-bound if the GPU thread spends its time in swap or busy without using CPU */
  int gpu_bound= swapw>0.20 || (busy>0.90 && cpu<0.55*busy);
  int headroom= swapw<0.04 && busy<0.65;
  if(fps<28.5 && gpu_bound && g_scale>mn+0.01f){ float ns=g_scale-0.1f; if(ns<mn) ns=mn; rt_rescale(ns); rd_hold=2; rd_up=0; rd_lastdown=now; }
  else if(headroom && g_scale<mx-0.01f && now-rd_lastdown>20000000000ull){ if(++rd_up>=4){ float ns=g_scale+0.1f; if(ns>mx) ns=mx; rt_rescale(ns); rd_hold=3; rd_up=0; } }
  else rd_up=0; }

/* end of frame: was it slow, and where did the time go */
static void frame_stats(void){
  u64 now=plat_ns(); if(!g_fr_t0){ g_fr_t0=now; memset(g_tm,0,sizeof g_tm); g_fr_shnew=st_sh_new; return; }
  u64 dt=now-g_fr_t0; g_fr_t0=now; if(dt>g_fr_max) g_fr_max=dt;
  if(dt>50000000ull && g_rf && g_fr_slow<300){   /* 50 ms: low-end PCs should show their drops too */ g_fr_slow++; u32 pend=__atomic_load_n(&wq_hi.t,__ATOMIC_RELAXED)-__atomic_load_n(&wq_hi.h,__ATOMIC_RELAXED);
    rf_put("   slow frame %.0f ms (GPU thread: shaders %.0f+%.0f, state %.0f, textures %.0f, buffers %.0f, driver %.0f, present %.0f ms) new shaders %llu, queued %u\n",
      dt/1e6,g_tm[TM_SH]/1e6,g_tm[TM_SHREADY]/1e6,g_tm[TM_STATE]/1e6,g_tm[TM_TEX]/1e6,(g_tm[TM_BUF]+g_tm[TM_CB]+g_tm[TM_GB])/1e6,g_tm[TM_DRAW]/1e6,g_tm[TM_SWAP]/1e6,(unsigned long long)(st_sh_new-g_fr_shnew),pend); }
  rd_swap+=g_tm[TM_SWAP];
  for(int k=0;k<TM_N;k++){ g_tmp[k]+=g_tm[k]; g_tm[k]=0; } g_fr_shnew=st_sh_new;
  { /* resolution edited in the ini while running: apply now */
    extern int g_opt_resdyn; extern float g_opt_resf; float want=gl_res_cap(g_opt_resf); float lo=fsr_lo(); if(g_opt_resdyn || (g_scale<=want+0.01f && g_scale>=want-0.01f)) want=g_scale; if(!g_gles && p_cis && (want!=g_scale || lo!=g_lo)) rt_rescale2(want,lo); }
  res_dyn_step(); }

static void gpu_thread(void* arg){ plat_diag_role("GPU-submit"); t_gpu_thread=1; if(getenv("SWR_PROFILE_RING_HOST")){ extern void plat_prof_mark_gpu(void); plat_prof_mark_gpu(); }   /* ring samples this thread too */
  (void)arg;
  { extern void plat_thread_high_priority(void); plat_thread_high_priority(); }
  { int qs=glq_start();   /* 1: GL lives on its own thread (context + fn pointers made there), 0: this thread */
    if(qs<0 || (qs==0 && (!backend_gl_create() || !swr_gl_load(backend_gl_proc)))){ WARN("No OpenGL 4.3: running without a graphics card\n"); g_gl=0; g_gl_ready=1; return; } }
  { extern int g_glsl_version, g_glsl_es; GLint mj=4, mn=3; glGetIntegerv(GL_MAJOR_VERSION,&mj); glGetIntegerv(GL_MINOR_VERSION,&mn); g_glsl_version= (mj>4||(mj==4&&mn>=4))? 440 : 430;
    const char* vs=(const char*)glGetString(GL_VERSION); if(vs && strstr(vs,"OpenGL ES")){ g_gles=1; g_glsl_es=1; }
    if(g_gles){ GLint n=0; glGetIntegerv(GL_NUM_EXTENSIONS,&n); typedef const GLubyte* (APIENTRY*GSI)(GLenum,GLuint); GSI gsi=(GSI)backend_gl_proc("glGetStringi");
      for(GLint k=0;k<n && gsi;k++){ const char* e=(const char*)gsi(GL_EXTENSIONS,(GLuint)k); if(!e) continue;
        if(!strcmp(e,"GL_KHR_texture_compression_astc_ldr")) g_has_astc=1;
        if(!strcmp(e,"GL_EXT_texture_compression_s3tc")) g_has_s3tc=1;
        if(!strcmp(e,"GL_EXT_texture_compression_rgtc")) g_has_rgtc=1;
        if(!strcmp(e,"GL_EXT_texture_compression_bptc")) g_has_bptc=1; }
      if(getenv("SWR_FORCE_DECODE")){ g_has_s3tc=g_has_rgtc=g_has_bptc=0; }
      LOG("GLES: native ASTC=%d, BC1-3=%d, BC4-5=%d, BC6-7=%d (the rest are decoded on the CPU)\n",g_has_astc,g_has_s3tc,g_has_rgtc,g_has_bptc); } }
  LOG("OpenGL: %s / %s / %s\n",(const char*)glGetString(GL_VENDOR),(const char*)glGetString(GL_RENDERER),(const char*)glGetString(GL_VERSION));
#ifdef _WIN32
  { const char* v=(const char*)glGetString(GL_VENDOR); g_gl_intel= v && strstr(v,"Intel"); }
#endif
  g_gl_igpu=gl_igpu((const char*)glGetString(GL_VENDOR),(const char*)glGetString(GL_RENDERER));
  { const char* e=getenv("SWR_LOW_GPU"); if(e) g_gl_igpu=atoi(e)!=0; }   /* tests: 1 = treat the GPU as integrated, 0 = as discrete */
  if(g_gl_igpu) LOG("OpenGL: integrated GPU: ambient occlusion at half resolution\n");
  { /* compile on the driver's threads so we don't freeze */
    g_par=0; int vl=0; GLint n=0; glGetIntegerv(GL_NUM_EXTENSIONS,&n); typedef const GLubyte* (APIENTRY*GSI2)(GLenum,GLuint); GSI2 gsi=(GSI2)backend_gl_proc("glGetStringi");
    for(GLint k=0;k<n && gsi;k++){ const char* e=(const char*)gsi(GL_EXTENSIONS,(GLuint)k); if(!e) continue;
      if(!strcmp(e,"GL_KHR_parallel_shader_compile")||!strcmp(e,"GL_ARB_parallel_shader_compile")) g_par=1;
      if(!g_gles && !strcmp(e,"GL_KHR_texture_compression_astc_ldr")) g_has_astc=1;
      if(!strcmp(e,"GL_ARB_shader_viewport_layer_array")) vl|=1; if(!strcmp(e,"GL_AMD_vertex_shader_layer")) vl|=2; if(!strcmp(e,"GL_NV_viewport_array2")) vl|=4; }
    { extern int g_vs_layer_ext; g_vs_layer_ext= g_gles? 0 : (vl&1)? 1 : (vl&2)? 2 : (vl&4)? 3 : 0;
      LOG("gpu: render target layer from the vertex shader: %s\n",g_vs_layer_ext==1? "ARB_shader_viewport_layer_array" : g_vs_layer_ext==2? "AMD_vertex_shader_layer" : g_vs_layer_ext==3? "NV_viewport_array2" : "not available (drawn to layer 0)"); }
    /* Desktop ASTC from the driver only on Intel, whose GPUs decode it in hardware. AMD's driver lists the extension
       on GPUs without ASTC hardware, and two AMD cards (RX 9060 XT, RX 7800 XT) crashed inside the driver on the same
       instruction as the first gameplay area's textures loaded (GitHub issues #12, #7), on the path no NVIDIA card
       takes: everyone else gets our CPU decoder (Dread has few ASTC textures: 0.2 ms in all). SWR_ASTC_GPU=1 = trust
       any driver that lists it (tests) */
    if(!g_gles && g_has_astc && !getenv("SWR_ASTC_GPU")){ const char* v=(const char*)glGetString(GL_VENDOR); if(!v || !strstr(v,"Intel")) g_has_astc=0; }
    if(!g_gles) LOG("ASTC textures: %s\n",g_has_astc && !getenv("SWR_ASTC_CPU")? "decoded by the GPU (fast, with mipmaps)" : "decoded on the CPU");
    int has_par= g_par>0; if(getenv("SWR_SYNC_SHADERS")) g_par=0;
    if(g_par){ typedef void (APIENTRY*MSCT)(GLuint); MSCT f=(MSCT)backend_gl_proc("glMaxShaderCompilerThreadsKHR"); if(!f) f=(MSCT)backend_gl_proc("glMaxShaderCompilerThreadsARB"); if(f) f(0xFFFFFFFFu); }
    { const char* e=getenv("SWR_GL_COMPILER_THREADS");   /* tests: how many threads of its own the driver may compile with (0 = none) */
      if(e){ typedef void (APIENTRY*MSCT)(GLuint);
        MSCT f=(MSCT)backend_gl_proc("glMaxShaderCompilerThreadsKHR"); if(!f) f=(MSCT)backend_gl_proc("glMaxShaderCompilerThreadsARB"); if(has_par && f) f((GLuint)atoi(e));
        LOG("shaders: the driver's own compile threads: %s\n",has_par && f? e : "no such setting in this driver"); } }
    LOG("shaders: parallel compilation %s\n",g_par? "enabled (no stutter: anything still compiling is drawn as soon as it is ready)" : "not available in this driver"); }
  { GLint v[6]={0}; glGetIntegerv(0x8B4D,&v[0]); glGetIntegerv(0x8872,&v[1]); glGetIntegerv(0x8A2F,&v[2]); glGetIntegerv(0x8A2B,&v[3]); glGetIntegerv(0x8A2D,&v[4]); glGetIntegerv(0x826E,&v[5]);
    LOG("OpenGL limits: textures %d (per stage %d), UBO %d (VS %d, FS %d), uniform locations %d\n",v[0],v[1],v[2],v[3],v[4],v[5]); }
  if(g_verbose>=2){ typedef void (APIENTRY*DBGCB)(GLDEBUGPROC,const void*); DBGCB f=(DBGCB)backend_gl_proc("glDebugMessageCallback"); if(f){ glEnable(GL_DEBUG_OUTPUT); f(gl_dbg,NULL); } }
  glGenFramebuffers(1,&g_fbo); glGenFramebuffers(1,&g_rfbo); glGenFramebuffers(1,&g_dfbo); glGenVertexArrays(1,&g_vao); glGenVertexArrays(1,&g_scratch_vao); glGenBuffers(32,g_vbuf); glGenBuffers(1,&g_ibuf);
  for(int s=0;s<5;s++) glGenBuffers(18,g_ubuf[s]);
  { GLuint a=compile(GL_VERTEX_SHADER,g_gles? BLIT_VS_ES : BLIT_VS,NULL,0), b=compile(GL_FRAGMENT_SHADER,g_gles? BLIT_FS_ES : BLIT_FS,NULL,0); g_blit_prog=link2(a,b,0); }
  if(!g_gles){ GLuint a=compile(GL_VERTEX_SHADER,BLIT_VS,NULL,0), b=compile(GL_FRAGMENT_SHADER,DOWN_FS,NULL,0); g_down_prog=link2(a,b,0);
    if(g_down_prog){ g_down_xf=glGetUniformLocation(g_down_prog,"xf"); g_down_px=glGetUniformLocation(g_down_prog,"px"); } }
  if(!g_gles){ glEnable(GL_FRAMEBUFFER_SRGB); glDisable(GL_FRAMEBUFFER_SRGB); glEnable(0x8642); }   /* GL_PROGRAM_POINT_SIZE, gl_PointSize comes from the shader */
  { extern float g_opt_resf; g_scale=gl_res_cap(g_opt_resf); g_ds=g_scale; if(g_scale!=1.0f) LOG("internal resolution x%.2f\n",g_scale);
    g_lo=fsr_lo(); if(g_lo<1.0f) LOG("FSR 1: the 3D picture is drawn at x%.2f and upscaled to x%.2f\n",g_scale*g_lo,g_scale); }
  rs_update();
  aw_init(); worker_start();
  sep_init();
  mb_init(); ur_init();
  if(!g_gles && !getenv("SWR_NO_CLIPCONTROL")) p_clip=(PFNGLCLIPCONTROLPROC)backend_gl_proc("glClipControl");
  if(getenv("SWR_GL_E0_16F")){ g_e0=GL_RGBA16F; LOG("gpu: R11G11B10F render targets and textures stored as RGBA16F (SWR_GL_E0_16F)\n"); }
  if(!g_gles && !getenv("SWR_NO_TEXVIEW")) p_tview=(PFNGLTEXTUREVIEWPROC)backend_gl_proc("glTextureView");
  if(!g_gles) lsfg_init();
  p_cis=(PFNGLCOPYIMAGESUBDATAPROC)backend_gl_proc("glCopyImageSubData");
  gl_selftest(); state_dirty(); mb_reset();
  LOG("gpu: native 0..1 depth %s, texture views %s\n",p_clip? "yes" : "no",p_tview? "yes" : "no");
  LOG("gpu: texture multi-bind %s, persistent constant ring %s\n",p_bt? "yes" : "no",g_ur_ptr? "yes" : "no");
  warm_load();
  prebuild_shaders();
  warm_draws_init();
  FILE*work_trace=NULL;const char*work_path=getenv("SWR_TRACE_GPU_WORK");
  if(work_path&&work_path[0]){work_trace=fopen(work_path,"w");if(work_trace)fprintf(work_trace,"kind,frame,queued_ns,dequeued_ns,finished_ns,queue_ms,execute_ms,cpu_ms\n");}
  unsigned work_trace_rows=0;
  g_gl=1; g_gl_ready=1;
  for(;;){
    warm_step();
    { /* loading screens etc: log how long we went without a new image */
      static u64 lp_t, lp_f; u64 tn=plat_ns(); if(g_frame!=lp_f){ if(lp_t && tn-lp_t>1500000000ull && g_rf) rf_put("   -> %.1f s without a new image (loading or waiting)\n",(double)(tn-lp_t)/1e9); lp_f=g_frame; lp_t=tn; } }
    { static u64 next_st; u64 now=plat_ns(); if(!next_st) next_st=now+5000000000ull;
      if(now>=next_st){ static int nst; nst++; next_st=now+5000000000ull;
        extern volatile u64 g_gpu_submits; extern int g_frames; extern volatile u64 g_dma_copies; extern volatile u64 g_compute_launches;
        LOG("gpu: frames=%d submits=%llu draws=%llu (drawn %llu, no shader %llu, failed shader %llu, no program %llu, no target %llu) clears=%llu shaders=%llu present: rt=%llu cpu=%llu | textures ok=%llu rt=%llu null=%llu type-mismatch=%llu, dma copies=%llu, compute=%llu, waiting for shader=%llu\n",
          g_frames,(unsigned long long)g_gpu_submits,(unsigned long long)g_draws,(unsigned long long)st_drawn,(unsigned long long)st_noshader,(unsigned long long)st_shfail,(unsigned long long)st_noprog,(unsigned long long)st_nort,
          (unsigned long long)st_clears,(unsigned long long)st_shaders,(unsigned long long)st_pres_rt,(unsigned long long)st_pres_cpu,
          (unsigned long long)st_tex_ok,(unsigned long long)st_tex_rt,(unsigned long long)st_tex_null,(unsigned long long)st_tex_mismatch,(unsigned long long)g_dma_copies,(unsigned long long)g_compute_launches,(unsigned long long)st_compiling);
        static u64 last_frames_pf;
        { static u64 last_t, last_cpu, last_frames; u64 cpu_now=plat_thread_cpu_ns(),dt=now-last_t; if(last_t && dt){
            LOG("performance: %.1f FPS, GPU thread CPU busy %d%% (host rendering-thread CPU time; not hardware GPU utilization)\n",
              (double)(g_frame-last_frames)*1e9/(double)dt,(int)((cpu_now-last_cpu)*100/dt)); }
          last_t=now; last_cpu=cpu_now; last_frames=g_frame; }
          { /* performance.txt: compact summary for diagnosing on someone else's PC */
            static u64 l_now, l_pcpu, l_gcpu, l_cn, l_cns, l_fr2, l_skip, l_dr2; int rf=g_rf; u64 t_start=g_rf_t0; if(!rf){ rf=g_rf=1; t_start=g_rf_t0=now; { extern int plat_ncpu(void);
                rf_put("SwitchRecomp - performance (each line = last few seconds). CPU: %d logical processors. GPU: %s\n",plat_ncpu(),(const char*)glGetString(GL_RENDERER));
                { extern int g_code_tcc; if(g_code_tcc) rf_put("WARNING: the game code was compiled with TCC and runs several times slower than with GCC. Recompile with GCC.\n"); }
                rf_put("CPU accounting: 1.000 logical-core equivalents = one logical processor fully busy during the interval.\n");
                rf_put(" sec |  FPS | process CPU (logical-core equivalents) | GPU thread CPU (percent of one core) | draws/frame | shaders compiled (avg ms, max) | draws waiting for shader\n"); } }
            u64 pc=plat_process_cpu_ns(), gc=plat_thread_cpu_ns(); u64 dtn=now-l_now;
            if(rf && l_now && dtn){ extern int plat_ncpu(void); u64 cn=g_cmp_n-l_cn, cns=g_cmp_ns-l_cns; u64 frn=g_frame-l_fr2;
              rf_put("%4llu | %4.1f | %.3f core equivalents | %3d%% | %6llu | %4llu (%5.1f, %5.1f) | %llu\n",(unsigned long long)((now-t_start)/1000000000ull),(double)frn*1e9/(double)dtn,
                (double)(pc-l_pcpu)/dtn,(int)((gc-l_gcpu)*100/dtn),(unsigned long long)(frn? (st_drawn-l_dr2)/frn : 0),(unsigned long long)cn,cn? (double)cns/cn/1e6 : 0.0,(double)g_cmp_max/1e6,(unsigned long long)(st_compiling-l_skip));
              { double fr= frn? (double)frn : 1.0; static u64 l_bn, l_bns, l_csw;
                rf_put("      GPU thread breakdown (ms per frame): shaders %.1f + load %.1f | state %.1f | textures %.1f | buffers %.1f (constants %.1f, storage %.1f, vertices %.1f, compute waits %.1f) | driver draw %.1f | present/wait GPU %.1f | slowest frame %.0f ms | cache binaries %llu (%.1f ms)\n",
                  g_tmp[TM_SH]/1e6/fr,g_tmp[TM_SHREADY]/1e6/fr,g_tmp[TM_STATE]/1e6/fr,g_tmp[TM_TEX]/1e6/fr,(g_tmp[TM_BUF]+g_tmp[TM_CB]+g_tmp[TM_GB])/1e6/fr,
                  g_tmp[TM_CB]/1e6/fr,g_tmp[TM_GB]/1e6/fr,g_tmp[TM_BUF]/1e6/fr,(double)(st_cs_sync_ns-l_csw)/1e6/fr,g_tmp[TM_DRAW]/1e6/fr,g_tmp[TM_SWAP]/1e6/fr,g_fr_max/1e6,
                  (unsigned long long)(g_bin_n-l_bn),(g_bin_n-l_bn)? (double)(g_bin_ns-l_bns)/(g_bin_n-l_bn)/1e6 : 0.0);
                l_bn=g_bin_n; l_bns=g_bin_ns; l_csw=st_cs_sync_ns; memset(g_tmp,0,sizeof g_tmp); g_fr_max=0;
                {extern volatile u64 g_fs_read_ns,g_fs_lock_ns,g_fs_open_ns,g_fs_read_calls,g_fs_read_bytes,g_guest_poll_ns,g_guest_poll_calls;
                  static u64 io0,lock0,open0,call0,bytes0,poll0,pcall0;
                  u64 io=g_fs_read_ns,lk=g_fs_lock_ns,op=g_fs_open_ns,n=g_fs_read_calls,by=g_fs_read_bytes,po=g_guest_poll_ns,pn=g_guest_poll_calls;
                  rf_put("      asset IO: %llu calls, %.1f MB, %.1f ms total, %.1f ms lock wait, %.1f ms open; main load-group sleeps: %llu / %.1f ms; warmed programs used %u/%u\n",(unsigned long long)(n-call0),(by-bytes0)/1048576.0,(io-io0)/1e6,(lk-lock0)/1e6,(op-open0)/1e6,(unsigned long long)(pn-pcall0),(po-poll0)/1e6,warm_stage_used,warm_stage_count);rf_put("      translated shader cache: %u reused / %u stored\n",translated_hits,translated_count);{static u64 ha0,tr0,re0,un0;rf_put("      shader work totals: hash %.2f ms, translate %.2f ms, reuse %.2f ms, uniform query %.2f ms\n",(shader_hash_ns-ha0)/1e6,(shader_translate_ns-tr0)/1e6,(shader_reuse_ns-re0)/1e6,(shader_uniform_ns-un0)/1e6);ha0=shader_hash_ns;tr0=shader_translate_ns;re0=shader_reuse_ns;un0=shader_uniform_ns;}{static u64 na0,nb0,nw0;rf_put("      GL object names: %llu allocated, %llu queue round trips, %.2f ms waiting\n",(unsigned long long)(name_allocations-na0),(unsigned long long)(name_batches-nb0),(name_wait_ns-nw0)/1e6);na0=name_allocations;nb0=name_batches;nw0=name_wait_ns;}
                  {static u64 previous[5]; double elapsed[5]; extern int g_frames,g_opt_fps; static int previous_presented; int presented=g_frames; rf_put("      frame cap: active fps_limit=%d, guest presents=%d, GPU presents=%llu in %.3f seconds\n",g_opt_fps,presented-previous_presented,(unsigned long long)frn,dtn/1e9); previous_presented=presented; {static u64 sc0,sn0;rf_put("      sampler name requests: %llu calls, %.2f ms\n",(unsigned long long)(sampler_query_calls-sc0),(sampler_query_ns-sn0)/1e6);sc0=sampler_query_calls;sn0=sampler_query_ns;} {static u64 last_total,last_names,last_storage,last_calls;rf_put("      texture creation: %llu objects, %.2f ms total, %.2f names/bind, %.2f storage submission\n",(unsigned long long)(tex_creation_calls-last_calls),(tex_creation_ns-last_total)/1e6,(tex_creation_names_ns-last_names)/1e6,(tex_creation_storage_ns-last_storage)/1e6);last_total=tex_creation_ns;last_names=tex_creation_names_ns;last_storage=tex_creation_storage_ns;last_calls=tex_creation_calls;} {static u64 previous_allocations;rf_put("      upload scratch: %llu allocation calls, %.1f MB retained\n",(unsigned long long)(upload_allocations-previous_allocations),(upload_linear.capacity+upload_source.capacity+upload_decoded.capacity)/1048576.0);previous_allocations=upload_allocations;} for(int j=0;j<5;j++){elapsed[j]=(tex_stage_totals[j]-previous[j])/1e6; previous[j]=tex_stage_totals[j];} rf_put("      texture upload totals: %.2f ms, read %.2f, unpack %.2f, decode %.2f, driver %.2f\n",elapsed[0],elapsed[1],elapsed[2],elapsed[3],elapsed[4]);}
                  io0=io;lock0=lk;open0=op;call0=n;bytes0=by;poll0=po;pcall0=pn;}
                { static u64 l_lg, l_lns; u64 ng=st_lsfg_gen-l_lg; if(ng){ rf_put("      frame generation (LSFG): +%llu frames -> %.1f FPS on screen, %.1f ms of GPU thread per generated frame\n",
                    (unsigned long long)ng,(double)(frn+ng)*1e9/(double)dtn,(double)(st_lsfg_ns-l_lns)/(double)ng/1e6); } l_lg=st_lsfg_gen; l_lns=st_lsfg_ns; } }
              g_cmp_max=0; }
            if(g_rfn>(int)sizeof g_rfb-8192) rf_send();   /* room for a line per busy thread */
            g_rfn+=plat_thread_cpu_text(g_rfb+g_rfn,(int)sizeof g_rfb-g_rfn,now,!l_now); rf_send();
            l_now=now; l_pcpu=pc; l_gcpu=gc; l_cn=g_cmp_n; l_cns=g_cmp_ns; l_fr2=g_frame; l_skip=st_compiling; l_dr2=st_drawn; }
          { static u64 l_cbs, l_cbb, l_vbh, l_vbu, l_tex, l_dr; u64 fr=g_frame-last_frames_pf; if(!fr) fr=1;
            static u64 l_shf, l_sh, l_fbs, l_tbs, l_urw, l_tck, l_ss, l_dm, l_csg, l_css, l_csn, l_th, l_tm; extern u64 g_draws_merged;
            LOG("per-frame profile: %llu draws | constants: %.1f KB copied, %llu reused | vertices/indices: %.1f KB checked, %.1f KB uploaded | textures: %.1f KB checked, %.1f KB uploaded | shaders via fast cache %llu/%llu | same fbo %llu, same textures %llu, same state %llu, ring waits %llu, merged instances %llu | compute: %llu GPU copies, %llu waits (%.1f ms) | texture lookups reused %.0f%%\n",
              (unsigned long long)((st_drawn-l_dr)/fr),(double)(st_cb_bytes-l_cbb)/1024.0/fr,(unsigned long long)((st_cb_skip-l_cbs)/fr),(double)(st_vb_hashed-l_vbh)/1024.0/fr,(double)(st_vb_up-l_vbu)/1024.0/fr,
              (double)(st_tex_chk-l_tck)/1024.0/fr,(double)(st_tex_up-l_tex)/1024.0/fr,(unsigned long long)((st_sh_fast-l_shf)/fr),(unsigned long long)((st_shaders-l_sh)/fr),
              (unsigned long long)((st_fb_skip-l_fbs)/fr),(unsigned long long)((st_tb_skip-l_tbs)/fr),(unsigned long long)((st_state_skip-l_ss)/fr),(unsigned long long)(st_ur_wait-l_urw),(unsigned long long)((g_draws_merged-l_dm)/fr),
              (unsigned long long)((st_cs_gpucopy-l_csg)/fr),(unsigned long long)((st_cs_sync-l_css)/fr),(double)(st_cs_sync_ns-l_csn)/1e6/fr,
              (st_tdc_hit-l_th)+(st_tdc_miss-l_tm)? 100.0*(st_tdc_hit-l_th)/(double)((st_tdc_hit-l_th)+(st_tdc_miss-l_tm)) : 0.0);
            l_th=st_tdc_hit; l_tm=st_tdc_miss;
            l_csg=st_cs_gpucopy; l_css=st_cs_sync; l_csn=st_cs_sync_ns;
            l_dm=g_draws_merged; l_shf=st_sh_fast; l_sh=st_shaders; l_fbs=st_fb_skip; l_tbs=st_tb_skip; l_urw=st_ur_wait; l_tck=st_tex_chk; l_ss=st_state_skip;
            l_cbs=st_cb_skip; l_cbb=st_cb_bytes; l_vbh=st_vb_hashed; l_vbu=st_vb_up; l_tex=st_tex_up; l_dr=st_drawn; last_frames_pf=g_frame; } } }
    lsfg_pump();
    i64 to_=100000000; if(g_lfn){ u64 nw=plat_ns(); to_= g_lfq[0].t>nw? (i64)(g_lfq[0].t-nw) : 0; if(to_<200000) to_=200000; }
#ifdef _WIN32
    if(g_rec_exit==1){ rec_stop(); g_rec_exit=2; }
    if(g_rec_toggle && g_rec_on){ g_rec_toggle=0; rec_stop(); }   /* let F7 stop even when nothing is being presented */
#endif
    if(cs_inflight()){ cs_complete(0); if(cs_inflight() && to_>1000000) to_=1000000; }
    if(g_wd.n){ if(g_frame) warm_draws(0); else if(qh==qt) warm_draws(1); }
    Work w; if(!q_pop(&w,to_)){ lsfg_pump(); continue; }
    u64 t_busy0=plat_ns(),work_cpu=work_trace?plat_thread_cpu_ns():0;u32 work_frame=g_frame;
    switch(w.kind){
      case WK_SUBMIT: g_submit_epoch++; ww_poll(); { extern volatile u64 g_gpu_sub_ns; static u32 fr=~0u; if(fr!=g_frame || !g_gpu_sub_ns){ fr=g_frame; g_gpu_sub_ns=w.sub_ns; } }   /* stamp the whole frame with the time of its first submit */ gpu_submit_now(w.ent,w.n,w.syncpt); cs_kick_async(); free(w.ent); cs_submit_done(w.syncpt,w.incs); break;
      case WK_PRESENT_CPU: trace_note("PRESENT CPU image %dx%d\n",w.w,w.h); present_cpu(w.px,w.w,w.h); free(w.px); g_frame++; gpu_evict_step(); frame_stats(); trace_frame(); break;
      case WK_PRESENT_ADDR: if(!present_addr(w.addr,w.w,w.h)){ extern void vi_convert_cpu(u64 a, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt, u32* out);
          u32* px=malloc((size_t)w.w*w.h*4); vi_convert_cpu(w.addr,w.w,w.h,w.n,(w.fmt>>8)&15,(w.fmt>>12)&15,w.fmt&0xFF,px); present_cpu(px,w.w,w.h); free(px); } g_frame++; dlg_frame(); gp_frame(); gpu_evict_step(); frame_stats(); trace_frame(); break;
      case WK_SYNC: pm_lock(&g_ql);__atomic_store_n(w.done,1,__ATOMIC_RELEASE);pc_broadcast(&g_frame_consumed_cv);pm_unlock(&g_ql);break;
      case WK_DUMP: dump_rts(); g_tr_arm=1; break;
      case WK_SHOT: do_screenshot(w.path); free(w.path); __atomic_store_n(&g_shot_done,w.n,__ATOMIC_SEQ_CST); break;
    }
    u64 finished=plat_ns();g_gpu_busy+=finished-t_busy0;
    if(work_trace){u64 cpu=plat_thread_cpu_ns()-work_cpu;
      fprintf(work_trace,"%d,%u,%llu,%llu,%llu,%.6f,%.6f,%.6f\n",w.kind,work_frame,(unsigned long long)w.queued_ns,(unsigned long long)t_busy0,(unsigned long long)finished,(t_busy0-w.queued_ns)/1e6,(finished-t_busy0)/1e6,cpu/1e6);
      if((++work_trace_rows&255)==0)fflush(work_trace);
    }
  }
}

void gpu_gl_start(void){
  trace_work_enabled=getenv("SWR_TRACE_GPU_WORK")!=NULL;
  pm_init(&g_ql); pc_init(&g_qcv); pc_init(&g_qspace);pc_init(&g_frame_consumed_cv);
  gl_frontend_available=1;
  if(plat_thread(gpu_thread,NULL,64u<<20)) fatal("could not create the GPU thread");
#if defined(__linux__) && !defined(__ANDROID__)
  while(!g_gl_ready) backend_present_wait(1000000);   /* the shader warm-up presents from the GL thread */
#else
  while(!g_gl_ready) plat_sleep_ns(1000000);
#endif
}

int gpu_gl_present_pacing(void){
#if defined(_WIN32)
  extern int g_present_pacing_candidate,g_opt_fps,g_opt_vsync,g_lsfg_opt;extern volatile int g_vt_on,g_rec_active;
  return g_present_pacing_candidate&&g_gl&&glq_active()&&g_opt_fps&&!g_opt_vsync&&!g_lsfg_opt&&!g_vt_on&&!g_rec_active;
#else   /* Linux: same presentation-thread pacing (before: the main.c limiter, which paces before the GL work, so frames reached the screen 14-19 ms apart on a Steam Deck) */
  extern int g_present_pacing_candidate,g_opt_fps,g_opt_vsync;extern volatile int g_vt_on,g_rec_active;
  return g_present_pacing_candidate&&g_gl&&glq_active()&&g_opt_fps&&!g_opt_vsync&&!g_vt_on&&!g_rec_active;
#endif
}
void gpu_gl_frame_consumed(void){
  volatile int consumed=0;Work marker;memset(&marker,0,sizeof marker);marker.kind=WK_SYNC;marker.done=&consumed;q_push(&marker);
  pm_lock(&g_ql);while(!__atomic_load_n(&consumed,__ATOMIC_ACQUIRE))pc_wait(&g_frame_consumed_cv,&g_ql,-1);pm_unlock(&g_ql);
}
/* requests from other threads */
int gpu_async_submit(u64* e, u32 n, u32 syncpt, u32 incs){
  if(!g_gl) return 0;
  Work w; memset(&w,0,sizeof w); w.kind=WK_SUBMIT; { extern u64 guest_ns(void); w.sub_ns=guest_ns(); } w.ent=malloc((size_t)n*8+8); memcpy(w.ent,e,(size_t)n*8); w.n=n; w.syncpt=syncpt; w.incs=incs; q_push(&w); return 1; }

void gpu_gl_present_cpu(const u32* px, int w, int h, int stride){
  if(!g_gl) return;
  Work k; memset(&k,0,sizeof k); k.kind=WK_PRESENT_CPU; k.px=malloc((size_t)w*h*4); for(int y=0;y<h;y++) memcpy(k.px+(size_t)y*w,px+(size_t)y*stride,(size_t)w*4); k.w=w; k.h=h; q_push(&k); }

void gpu_gl_present_buffer(u64 cpu_addr, u32 w, u32 h, u32 pitch, u32 layout, u32 bhl, u32 fmt){
  Work k; memset(&k,0,sizeof k); k.kind=WK_PRESENT_ADDR; k.addr=cpu_addr; k.w=(int)w; k.h=(int)h; k.fmt=fmt|(layout<<8)|(bhl<<12); k.n=pitch; q_push(&k); }

/* the resolution scale the renderer runs at now (photo.c: bigger screenshots wait for it) */
float gpu_render_scale(void){ extern int g_snxvk_on; extern float snxvk_render_scale(void); return g_snxvk_on? snxvk_render_scale() : g_scale; }
u64 gpu_gl_screenshot(const char* path){
  { extern int g_snxvk_on; extern u64 snxvk_screenshot(const char*); if(g_snxvk_on) return snxvk_screenshot(path); }   /* renderer=vulkan_native */
  if(!g_gl) return 0;
  /* wait on a sequence number, not a flag on this stack: after a timeout the GPU thread would
     write into a stack frame that is gone */
  static u32 seq; u32 my=++seq;
  Work k; memset(&k,0,sizeof k); k.kind=WK_SHOT; k.n=my; if(path && *path && (k.path=malloc(strlen(path)+1))) strcpy(k.path,path); q_push(&k);
  u64 t0=plat_ns(); while((i32)(__atomic_load_n(&g_shot_done,__ATOMIC_SEQ_CST)-my)<0 && plat_ns()-t0<30000000000ull){
#if defined(__linux__) && !defined(__ANDROID__)
    backend_present_wait(2000000);   /* on the main thread (screenshots, test exit): keep SDL presents going */
#else
    plat_sleep_ns(2000000);
#endif
  }
  return g_last_shot_hash; }

void gpu_gl_dump_rts(void){ if(!g_gl) return; Work k; memset(&k,0,sizeof k); k.kind=WK_DUMP; q_push(&k); }

/* ============================================================ compute (Kepler compute class, QMD)
   SMO fires ~25 dispatches a frame (particles, sims) touching global memory and a 3D texture.
   QMD -> compute GLSL, bind cbufs, textures and ssbos ({addr,size} in c0), and copy whatever got written
   back to guest memory afterwards. */
/* compute output goes GPU-side into a staging buffer and is read back in one go: before the next draw,
   at the end of the submit, or earlier if another dispatch reads that memory */
static GLuint g_cs_stage; static u32 g_cs_stage_cap, g_cs_stage_used; static int g_cs_npend;
static struct { u64 addr; u32 off, size; } g_cs_pend[256];

/* readback is async: at the end of each submit the staging copy gets a fence and we pick it up when it's
   signaled. only an actual read of that memory (draw, texture, DMA, another compute) has to wait */
typedef struct { u64 addr; u32 off, size; } CsPend;
static struct { GLuint buf; u32 cap, used; GLsync fence; int n; CsPend p[256]; } g_cs_fl;   /* in flight */
static u64 g_cs_lo=~0ull, g_cs_hi;   /* bounds of everything pending/in flight, for a quick reject */
static int g_cs_busy; volatile int g_cs_any; static struct { u32 id, n; } g_cs_incs[64]; static int g_cs_nincs;   /* g_cs_any: anything pending/in flight (gmem_ptr/gmem_read check it) */
static void cs_apply(const u8* tmp, const CsPend* p, int n){
  g_cs_busy=1;
  /* cached vertex/storage buffers on this range are stale */
  g_csgen++; for(int i=0;i<n;i++) for(u64 b=p[i].addr>>16, e=(p[i].addr+p[i].size-1)>>16; b<=e; b++) g_csblk[b&0xFFFF]=g_csgen;
  for(int i=0;i<n;i++){ u8* dst=gmem_ptr(p[i].addr,p[i].size);
    if(dst){ memcpy(dst,tmp+p[i].off,p[i].size); ww_touch((u64)(dst-g_mem)); } else gmem_write(p[i].addr,tmp+p[i].off,p[i].size); }
  g_cs_busy=0; }

static u8* cs_tmp(u32 n){ static u8* tmp; static u32 cap; if(cap<n){ tmp=realloc(tmp,n); cap=n; } return tmp; }

/* wait=0: only if the GPU is already done */
static void cs_complete(int wait){
  if(!g_cs_fl.fence) return;
  GLenum r=p_cws? p_cws(g_cs_fl.fence,GL_SYNC_FLUSH_COMMANDS_BIT,wait? 4000000000ull : 0) : GL_ALREADY_SIGNALED;
  if(r==GL_TIMEOUT_EXPIRED) return;
  if(p_ds) p_ds(g_cs_fl.fence); g_cs_fl.fence=0;
  u8* tmp=cs_tmp(g_cs_fl.used); glBindBuffer(GL_COPY_READ_BUFFER,g_cs_fl.buf); glGetBufferSubData(GL_COPY_READ_BUFFER,0,g_cs_fl.used,tmp);
  cs_apply(tmp,g_cs_fl.p,g_cs_fl.n); g_cs_fl.n=0; g_cs_fl.used=0; g_cs_any= g_cs_npend>0; if(!g_cs_any){ g_cs_lo=~0ull; g_cs_hi=0; }
  /* submits that completed while this was in flight only count as done now; the game waits on them before reading */
  extern void syncpt_incr(u32 id); for(int i=0;i<g_cs_nincs;i++) for(u32 k=0;k<g_cs_incs[i].n;k++) syncpt_incr(g_cs_incs[i].id); g_cs_nincs=0; }

/* syncpoint incrs of a submit get held back (in order) while compute results are in flight */
static void cs_submit_done(u32 id, u32 n){
  extern void syncpt_incr(u32 id);
  if(g_cs_fl.fence && g_cs_nincs>=64){ cs_complete(1);
    /* still full after a timeout: release what is held rather than writing past g_cs_incs */
    if(g_cs_nincs>=64){ for(int i=0;i<g_cs_nincs;i++) for(u32 k=0;k<g_cs_incs[i].n;k++) syncpt_incr(g_cs_incs[i].id); g_cs_nincs=0; } }
  if(g_cs_fl.fence){ g_cs_incs[g_cs_nincs].id=id; g_cs_incs[g_cs_nincs].n=n; g_cs_nincs++; return; }
  for(u32 k=0;k<n;k++) syncpt_incr(id); }

/* an incr inside the stream means everything before it is done, so it has to go after any pending compute results */
void gpu_gl_stream_incr(u32 id){
  extern void syncpt_incr(u32 id);
  if(!t_gpu_thread){ syncpt_incr(id); return; }
  if(g_cs_npend) cs_kick_async();
  cs_submit_done(id,1); }

/* the stream is about to wait on a syncpoint: flush everything in flight */
void gpu_gl_before_syncwait(void){ if(t_gpu_thread && g_cs_fl.fence) cs_complete(1); }

static int cs_inflight(void){ return g_cs_fl.fence!=0; }

/* sync path: land everything pending/in flight in guest memory now */
void cs_flush_pending(void){
  cs_complete(1);
  if(!g_cs_npend){ g_cs_any=0; g_cs_lo=~0ull; g_cs_hi=0; return; }
  glMemoryBarrier(0x00000200 /* GL_BUFFER_UPDATE_BARRIER_BIT */); glBindBuffer(GL_COPY_READ_BUFFER,g_cs_stage);
  u8* tmp=cs_tmp(g_cs_stage_used); glGetBufferSubData(GL_COPY_READ_BUFFER,0,g_cs_stage_used,tmp);
  cs_apply(tmp,(const CsPend*)g_cs_pend,g_cs_npend);
  g_cs_npend=0; g_cs_stage_used=0; g_cs_any=0; g_cs_lo=~0ull; g_cs_hi=0; }

/* end of submit: pending copy goes in flight with a fence */
static void cs_kick_async(void){
  if(!g_cs_npend) return;
  static int sync=-1; if(sync<0) sync=getenv("SWR_CS_SYNC")!=NULL || !p_fs || !p_cws || !p_ds;
  if(sync){ cs_flush_pending(); return; }
  cs_complete(1);   /* one in flight at a time */
  glMemoryBarrier(0x00000200);
  GLuint b=g_cs_fl.buf; u32 c=g_cs_fl.cap;
  g_cs_fl.buf=g_cs_stage; g_cs_fl.cap=g_cs_stage_cap; g_cs_fl.used=g_cs_stage_used; g_cs_fl.n=g_cs_npend; memcpy(g_cs_fl.p,g_cs_pend,sizeof(CsPend)*g_cs_npend);
  g_cs_fl.fence=p_fs(GL_SYNC_GPU_COMMANDS_COMPLETE,0); glFlush();
  g_cs_stage=b; g_cs_stage_cap=c;   /* the other staging buffer (0 = create on next use) */
  g_cs_npend=0; g_cs_stage_used=0; g_cs_any=1; }

/* gmem_ptr/gmem_read on the GPU thread hit memory a compute wrote that hasn't landed yet -> pull it now */
void cs_mem_need(u64 a, u64 n){
  if(a>=g_cs_hi || a+n<=g_cs_lo) return;
  if(g_cs_busy || !t_gpu_thread) return;   /* GL from the GPU thread only */
  int hit=0; for(int i=0;i<g_cs_fl.n && !hit;i++) if(a<g_cs_fl.p[i].addr+g_cs_fl.p[i].size && g_cs_fl.p[i].addr<a+n) hit=1;
  for(int i=0;i<g_cs_npend && !hit;i++) if(a<g_cs_pend[i].addr+g_cs_pend[i].size && g_cs_pend[i].addr<a+n) hit=1;
  if(hit){ u64 t0=plat_ns(); cs_flush_pending(); st_cs_sync++; st_cs_sync_ns+=plat_ns()-t0; } }

static int cs_pending_overlaps(u64 a, u32 n){ for(int i=0;i<g_cs_npend;i++) if(a<g_cs_pend[i].addr+g_cs_pend[i].size && g_cs_pend[i].addr<a+n) return 1; return 0; }

/* newest overlapping result must cover all of [a,a+n) (pending is newer than in flight) */
static int cs_gpu_src(u64 a, u64 n, GLuint* buf, u32* off){
  static int off_=-1; if(off_<0) off_=getenv("SWR_CS_NO_GPUCOPY")!=NULL; if(off_) return 0;
  if(!t_gpu_thread || g_cs_busy || a>=g_cs_hi || a+n<=g_cs_lo || n==0) return 0;
  for(int i=g_cs_npend-1;i>=0;i--){ u64 pa=g_cs_pend[i].addr, pe=pa+g_cs_pend[i].size;
    if(a<pe && pa<a+n){ if(a>=pa && a+n<=pe && g_cs_stage){ *buf=g_cs_stage; *off=g_cs_pend[i].off+(u32)(a-pa); return 1; } return 0; } }
  if(g_cs_fl.fence) for(int i=g_cs_fl.n-1;i>=0;i--){ u64 pa=g_cs_fl.p[i].addr, pe=pa+g_cs_fl.p[i].size;
    if(a<pe && pa<a+n){ if(a>=pa && a+n<=pe && g_cs_fl.buf){ *buf=g_cs_fl.buf; *off=g_cs_fl.p[i].off+(u32)(a-pa); return 1; } return 0; } }
  return 0; }

/* format class for raw SUST.D / SULD.D: 0 f32, 1 f16, 2 unorm8, 3 unorm16 */
static int fmt_cls(GLenum f){ switch(f){ case GL_R16F: case GL_RG16F: case GL_RGBA16F: return 1;
  case GL_R8: case GL_RG8: case GL_RGBA8: case GL_SRGB8_ALPHA8: return 2; case GL_R16: case GL_RG16: case GL_RGBA16: return 3; default: return 0; } }

static GLenum img_fmt(GLenum f){ switch(f){ case GL_SRGB8_ALPHA8: return GL_RGBA8;
  case GL_RGBA32F: case GL_RGBA16F: case GL_RG32F: case GL_RG16F: case GL_R11F_G11F_B10F: case GL_R32F: case GL_R16F: case GL_RGBA32UI: case GL_RGBA16UI:
  case GL_RGB10_A2UI: case GL_RGBA8UI: case GL_RG32UI: case GL_RG16UI: case GL_RG8UI: case GL_R32UI: case GL_R16UI: case GL_R8UI: case GL_RGBA32I: case GL_RGBA16I:
  case GL_RGBA8I: case GL_RG32I: case GL_RG16I: case GL_RG8I: case GL_R32I: case GL_R16I: case GL_R8I: case GL_RGBA16: case GL_RGB10_A2: case GL_RGBA8: case GL_RG16:
  case GL_RG8: case GL_R16: case GL_R8: case GL_RGBA16_SNORM: case GL_RGBA8_SNORM: case GL_RG16_SNORM: case GL_RG8_SNORM: case GL_R16_SNORM: case GL_R8_SNORM: return f;
  default: return 0; } }
typedef struct CsProg { u64 key; GLuint prog; int failed; ShaderInfo si; struct CsProg* next; GLint loc[4]; int loc_ok; } CsProg;
static CsProg* g_csp[256]; static u64 st_cs_run, st_cs_fail;
static u8 g_cs_cb_[8][0x10000]; static u32 g_cs_cbn[8];

static int cs_cb_read(u32 idx, u32 off, u32* out){ if(idx<8 && off+4<=g_cs_cbn[idx]){ memcpy(out,g_cs_cb_[idx]+off,4); return 1; } return 0; }

void gpu_gl_dispatch(GpuChannel* ch, const u32* q, u64 code){
  static int off=-1; if(env_on(&off,"SWR_NO_COMPUTE")) return;
  extern void r3d_pending_flush(void); r3d_pending_flush();
  u32* rc=ch->rcomp; u64 prog=code+q[8];
  u32 gx=q[12]&0x7FFFFFFF, gy=q[13]&0xFFFF, gz=q[13]>>16, lx=q[18]>>16, ly=q[19]&0xFFFF, lz=q[19]>>16, shm=q[17]&0x3FFFF;
  if(!gx || !gy || !gz || !lx || !ly || !lz) return;
  /* cbufs from the QMD */
  u64 cba[8]={0}; u32 cbs[8]={0};
  for(int i=0;i<8;i++) if((q[20]>>i)&1){ cba[i]=((u64)(q[30+2*i]&0xFF)<<32)|q[29+2*i]; u32 sz=(q[30+2*i]>>15)&0x1FFFF; if(!sz || sz>0x10000) sz=0x10000; cbs[i]=sz;
    g_cs_cbn[i]=sz; gmem_read(cba[i],g_cs_cb_[i],sz); } else g_cs_cbn[i]=0;
  static u8 buf[0x10000+80];
  memset(buf,0,80); gmem_read(prog,buf+80,0x10000);
  u64 key=fast_hash(buf+80,0x4000,0)^((u64)lx<<40)^((u64)ly<<48)^((u64)lz<<56)^((u64)shm<<20);
  CsProg* p=g_csp[key&255]; while(p && p->key!=key) p=p->next;
  if(!p){ p=calloc(1,sizeof *p); p->key=key; p->next=g_csp[key&255]; g_csp[key&255]=p;
    memset(&p->si,0,sizeof p->si); p->si.cs_local[0]=lx; p->si.cs_local[1]=ly; p->si.cs_local[2]=lz; p->si.shared_size=(int)shm;
    int (*old)(u32,u32,u32*)=g_shader_cb_read; g_shader_cb_read=cs_cb_read;
    char* src=shader_to_glsl(buf,sizeof buf,ST_CS,&p->si); g_shader_cb_read=old;
    if(!src || p->si.unsupported){ p->failed=1; LOG("compute %016llx: not translated (%d instructions, first %s)\n",(unsigned long long)key,p->si.unsupported,p->si.first_unsupported); }
    else { char err[4096]; GLuint sh=compile(GL_COMPUTE_SHADER,src,err,sizeof err);
      if(!sh){ p->failed=1; LOG("compute %016llx failed to compile: %.600s\n",(unsigned long long)key,err); }
      else { GLuint pr=glCreateProgram(); glAttachShader(pr,sh); glLinkProgram(pr); GLint ok=0; glGetProgramiv(pr,GL_LINK_STATUS,&ok); glDeleteShader(sh);
        if(!ok){ glGetProgramInfoLog(pr,sizeof err,NULL,err); LOG("compute %016llx failed to link: %.600s\n",(unsigned long long)key,err); glDeleteProgram(pr); p->failed=1; }
        else { p->prog=pr; static int said; if(said<12){ said++; LOG("compute %016llx ready: block %ux%ux%u, %d global buffers, %d textures\n",(unsigned long long)key,lx,ly,lz,p->si.ngbuf,p->si.ntex); } } } }
    if(src && getenv("SWR_DUMP_SHADERS")){ char pth[128]; snprintf(pth,sizeof pth,"shader_%016llx_cs.glsl",(unsigned long long)key); FILE* f=fopen(pth,"w"); if(f){ fputs(src,f); fclose(f); } }
    free(src); }
  if(p->failed || !p->prog){ st_cs_fail++; trace_note("COMPUTE %016llx (not translated)\n",(unsigned long long)key); return; }
  glUseProgram(p->prog); g_pipe_on=0;
  /* cbufs at binding 36+i (translator's 'other stages' range) */
  static GLuint ub[8]; for(int i=0;i<8;i++) if(p->si.cbuf_mask&(1u<<i)){ if(!ub[i]) glGenBuffers(1,&ub[i]);
      glBindBuffer(GL_UNIFORM_BUFFER,ub[i]); static u8 z[0x10000]; u32 n=g_cs_cbn[i];
      if(n){ if(n<0x10000){ memcpy(z,g_cs_cb_[i],n); memset(z+n,0,0x10000-n); glBufferData(GL_UNIFORM_BUFFER,0x10000,z,GL_STREAM_DRAW); } else glBufferData(GL_UNIFORM_BUFFER,0x10000,g_cs_cb_[i],GL_STREAM_DRAW); }
      else { memset(z,0,sizeof z); glBufferData(GL_UNIFORM_BUFFER,0x10000,z,GL_STREAM_DRAW); }
      glBindBufferRange(GL_UNIFORM_BUFFER,36+i,ub[i],0,0x10000); g_ub_bound[36+i]=0; }
  /* texture handles come from bank tex_cb_index (0x982) of the compute engine */
  GLint tcls[32]={0}, tbpp[32]={0}, icls[8]={0}, ibpp[8]={0}; int nimg_ok=0;
  { u64 tic_base=((u64)rc[0x55D]<<32)|rc[0x55E], tsc_base=((u64)rc[0x557]<<32)|rc[0x558]; u32 tcb=rc[0x982]&7;
    for(int i=0;i<p->si.ntex && i<32;i++){ ShTex* st=&p->si.tex[i]; u32 cb= st->bindless? (st->bl_cbuf&7) : tcb; u32 h=0; cs_cb_read(cb,st->cbuf_off*4,&h);
      if(st->bindless && st->bl2){ u32 h2=0; cs_cb_read(st->bl2_cbuf&7,st->bl2_off*4,&h2); h|=h2; }
      u32 tic[8], tsc[8]; gmem_read(tic_base+(h&0xFFFFF)*32ull,tic,32); gmem_read(tsc_base+((h>>20)&0xFFF)*32ull,tsc,32);
      GLenum want= st->type==2? GL_TEXTURE_3D : st->type==3? (st->array? GL_TEXTURE_CUBE_MAP_ARRAY : GL_TEXTURE_CUBE_MAP) : st->array? GL_TEXTURE_2D_ARRAY : GL_TEXTURE_2D;
      Tex* t=tex_from_tic(tic); GLuint id= t && t->target==want? t->id : (t && tex_view(t,want)? t->view : null_tex(want));
      glActiveTexture(GL_TEXTURE0+64+i); glBindTexture(want,id); glBindSampler(64+i,sampler_get(tsc));
      tcls[i]= t? fmt_cls(t->f.ifmt) : 0; tbpp[i]= t && t->f.bpp? (int)t->f.bpp : 4; }
    /* SUST targets */
    for(int i=0;i<p->si.nimg && i<8;i++){ u32 cb= p->si.img[i].bindless? (p->si.img[i].bl_cbuf&7) : tcb; u32 h=0; cs_cb_read(cb,p->si.img[i].cbuf_off*4,&h);
      u32 tic[8]; gmem_read(tic_base+(h&0xFFFFF)*32ull,tic,32); Tex* t=tex_from_tic(tic); GLenum f= t? img_fmt(t->f.ifmt) : 0;
      icls[i]= t? fmt_cls(t->f.ifmt) : 0; ibpp[i]= t && t->f.bpp? (int)t->f.bpp : 4;
      if(t && f){ int ty=p->si.img[i].type; glBindImageTexture(i,t->id,0,(ty==2||ty==4||ty==5)? GL_TRUE : GL_FALSE,0,GL_WRITE_ONLY,f); t->gpu_written=1; t->wgen++; nimg_ok++;
        static int said; if(said<8){ said++; LOG("compute: writes image %ux%ux%u at %llx (format %x)\n",t->w,t->h,t->d,(unsigned long long)t->gva,f); } }
      else { glBindImageTexture(i,0,0,GL_FALSE,0,GL_WRITE_ONLY,GL_R32F); static int said; if(said<4){ said++; LOG("compute: image %d without a usable texture (tic %x)\n",i,h); } } }
    { /* cache uniform locations per program; a glGet per dispatch stalls mesa_glthread */
      if(!p->loc_ok){ p->loc[0]=glGetUniformLocation(p->prog,"swr_ic"); p->loc[1]=glGetUniformLocation(p->prog,"swr_ib"); p->loc[2]=glGetUniformLocation(p->prog,"swr_tc"); p->loc[3]=glGetUniformLocation(p->prog,"swr_tb"); p->loc_ok=1; }
      if(p->loc[0]>=0) glUniform1iv(p->loc[0],8,icls); if(p->loc[1]>=0) glUniform1iv(p->loc[1],8,ibpp);
      if(p->loc[2]>=0) glUniform1iv(p->loc[2],32,tcls); if(p->loc[3]>=0) glUniform1iv(p->loc[3],32,tbpp); }
    mb_reset(); }
  /* ssbos */
  static GLuint sb[16]; u64 sa[16]; u32 ss[16];
  for(int i=0;i<p->si.ngbuf && i<16;i++){ if(!sb[i]) glGenBuffers(1,&sb[i]);
    u32 v[3]={0,0,0}; cs_cb_read(0,p->si.gbuf_cbuf_off[i],&v[0]); cs_cb_read(0,p->si.gbuf_cbuf_off[i]+4,&v[1]); cs_cb_read(0,p->si.gbuf_cbuf_off[i]+8,&v[2]);
    sa[i]=((u64)v[1]<<32)|v[0]; ss[i]=v[2]; if(!ss[i]) ss[i]=16; if(ss[i]>(16u<<20)) ss[i]=16u<<20; ss[i]=(ss[i]+3)&~3u;
    { GLuint gsb; u32 gso; if(sa[i] && g_cs_any && cs_gpu_src(sa[i],ss[i],&gsb,&gso)){
        glBindBuffer(GL_COPY_WRITE_BUFFER,sb[i]); glBufferData(GL_COPY_WRITE_BUFFER,ss[i],NULL,GL_DYNAMIC_COPY);
        glBindBuffer(GL_COPY_READ_BUFFER,gsb); glCopyBufferSubData(GL_COPY_READ_BUFFER,GL_COPY_WRITE_BUFFER,gso,0,ss[i]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER,i,sb[i]); st_cs_gpucopy++; continue; } }
    if(sa[i] && cs_pending_overlaps(sa[i],ss[i])){ u64 t0=plat_ns(); cs_flush_pending(); st_cs_sync++; st_cs_sync_ns+=plat_ns()-t0; }
    static u8* tmp; static u32 cap; if(cap<ss[i]){ tmp=realloc(tmp,ss[i]); cap=ss[i]; }
    if(sa[i]) gmem_read(sa[i],tmp,ss[i]); else memset(tmp,0,ss[i]);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER,sb[i]); glBufferData(GL_SHADER_STORAGE_BUFFER,ss[i],tmp,GL_DYNAMIC_COPY); glBindBufferBase(GL_SHADER_STORAGE_BUFFER,i,sb[i]); }
  glDispatchCompute(gx,gy,gz); st_cs_run++;
  if(nimg_ok) glMemoryBarrier(0x20|0x08|0x100|0x400|0x80);   /* images -> textures, copies, fbos */
  trace_note("COMPUTE %016llx grid %ux%ux%u block %ux%ux%u buffers %d (writes %x)\n",(unsigned long long)key,gx,gy,gz,lx,ly,lz,p->si.ngbuf,p->si.gbuf_wmask);
  if(p->si.gbuf_wmask){ glMemoryBarrier(0x00000200|0x00002000 /* BUFFER_UPDATE | SHADER_STORAGE */);
    for(int i=0;i<p->si.ngbuf && i<16;i++) if(((p->si.gbuf_wmask>>i)&1) && sa[i]){
      if(g_cs_npend>=256 || g_cs_stage_used+ss[i]>(32u<<20)) cs_flush_pending();
      u32 need=g_cs_stage_used+ss[i];
      if(!g_cs_stage || need>g_cs_stage_cap){ /* growing: read back what's pending first */
        cs_flush_pending(); u32 nc=g_cs_stage_cap? g_cs_stage_cap*2 : (1u<<20); while(nc<ss[i]) nc*=2;
        if(!g_cs_stage) glGenBuffers(1,&g_cs_stage); glBindBuffer(GL_COPY_WRITE_BUFFER,g_cs_stage); glBufferData(GL_COPY_WRITE_BUFFER,nc,NULL,GL_DYNAMIC_READ); g_cs_stage_cap=nc; }
      glBindBuffer(GL_COPY_READ_BUFFER,sb[i]); glBindBuffer(GL_COPY_WRITE_BUFFER,g_cs_stage);
      glCopyBufferSubData(GL_COPY_READ_BUFFER,GL_COPY_WRITE_BUFFER,0,g_cs_stage_used,ss[i]);
      g_cs_pend[g_cs_npend].addr=sa[i]; g_cs_pend[g_cs_npend].off=g_cs_stage_used; g_cs_pend[g_cs_npend].size=ss[i]; g_cs_npend++; g_cs_any=1;
      if(sa[i]<g_cs_lo) g_cs_lo=sa[i]; if(sa[i]+ss[i]>g_cs_hi) g_cs_hi=sa[i]+ss[i];
      g_cs_stage_used=(g_cs_stage_used+ss[i]+255)&~255u; }
    /* fresh SSBOs for the next dispatch so it doesn't wait on these */
    for(int i=0;i<p->si.ngbuf && i<16;i++) if((p->si.gbuf_wmask>>i)&1){ glDeleteBuffers(1,&sb[i]); sb[i]=0; } }
  glUseProgram(0); state_dirty(); }

/* HDR output with OpenGL (vk_present.inc vkp_swap, on the GL thread): the picture in the display encoding (src, values
   above 1 where expanded; the overlays drawn over it) into the shared image dst_fbo as scRGB: linear light by gamma 2.2,
   paper white = paper nits (scRGB 1.0 = 80 nits). Row for row: the swap's blit flips it.
   SWR_TEST_HDR_DUMP=N[,N...]:prefix (tests): the scRGB image of frames N to <prefix><N>.raw (16-byte header: width,
   height, 3 = RGBA32F scRGB, paper nits; rows top first), as snxvk hdr.c writes it */
static const char* HDR_RESOLVE_FS="#version 430 core\nin vec2 uv; out vec4 o; layout(binding=0) uniform sampler2D t; uniform vec4 hr;\n"
  "void main(){ vec3 e=max(texelFetch(t,ivec2(gl_FragCoord.xy),0).rgb,vec3(0.0)); o=vec4(pow(e,vec3(2.2))*hr.x,1.0); }";
void gpu_gl_hdr_resolve(unsigned src, unsigned dst_fbo, int w, int h, float paper){
  static GLuint prog; static GLint loc=-1; static int failed;
  if(!prog && !failed){ char err[1024]; err[0]=0; GLuint a=compile(GL_VERTEX_SHADER,BLIT_VS,err,sizeof err), b= a? compile(GL_FRAGMENT_SHADER,HDR_RESOLVE_FS,err,sizeof err) : 0;
    prog= a&&b? link2(a,b,0) : 0; if(!prog){ failed=1; LOG("HDR output: the scRGB pass failed to build: %s\n",err); } else loc=glGetUniformLocation(prog,"hr"); }
  if(!prog) return;
  g_hd.on=1;
  glBindFramebuffer(GL_DRAW_FRAMEBUFFER,dst_fbo); glDisable(GL_SCISSOR_TEST); glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDisable(GL_CULL_FACE);
  glDisable(GL_STENCIL_TEST); glDisable(GL_FRAMEBUFFER_SRGB); glColorMaski(0,1,1,1,1); glViewport(0,0,w,h);
  glUseProgram(prog); { float hr[4]={ paper/80.0f, 0, 0, 0 }; glUniform4fv(loc,1,hr); }
  glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D,src); glBindSampler(0,0);
  glBindVertexArray(g_scratch_vao); glDrawArrays(GL_TRIANGLE_STRIP,0,4);
  { static int cfg; static char pre[512]; static int at[16], n; extern int g_frames;
    if(!cfg){ cfg=1; const char* e=getenv("SWR_TEST_HDR_DUMP"); const char* c= e? strchr(e,':') : NULL;
      if(c){ for(const char* q=e; q<c && n<16;){ at[n++]=atoi(q); while(q<c && *q!=',') q++; if(*q==',') q++; } snprintf(pre,sizeof pre,"%s",c+1); } }
    for(int i=0;i<n;i++) if(at[i]==g_frames){ at[i]=-1;
      float* px=malloc((size_t)w*h*16);
      if(px){ glBindFramebuffer(GL_READ_FRAMEBUFFER,dst_fbo); glReadBuffer(GL_COLOR_ATTACHMENT0); glPixelStorei(GL_PACK_ALIGNMENT,4);
        glReadPixels(0,0,w,h,GL_RGBA,GL_FLOAT,px);
        char fn[600]; snprintf(fn,sizeof fn,"%s%d.raw",pre,g_frames); FILE* f=fopen(fn,"wb");
        if(f){ u32 hd[4]={(u32)w,(u32)h,3,(u32)(paper+0.5f)}; fwrite(hd,4,4,f); for(int y=h-1;y>=0;y--) fwrite(px+(size_t)y*w*4,16,(size_t)w,f); fclose(f);
          LOG("HDR test dump %s (%dx%d, scRGB float)\n",fn,w,h); }
        free(px); } } }
  glBindFramebuffer(GL_FRAMEBUFFER,0); state_dirty(); }
