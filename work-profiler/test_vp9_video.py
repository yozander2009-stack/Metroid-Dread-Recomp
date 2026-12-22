# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The game's videos (host1x.c with vp9video.inc) with a stand-in for libvpx and made-up files. Checked: a damaged frame
packet never reaches outside itself, the kept pictures stay inside their limit when a mod's video plays in place of the
game's, and a video played too fast is noticed with a mod's video as without one (a normal one isn't). No game files.
Run: python -B work-profiler/test_vp9_video.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--src', type=Path, default=ROOT / 'runtime')   # another version of host1x.c and vp9video.inc
a = ap.parse_args()
harness = r'''
#include "host1x.c"
u8* g_mem; int g_verbose, g_ww_ok, g_frames, g_opt_video_async_retire, g_aspect_window; u32 g_vi_buf_w, g_vi_buf_h; char g_exename[256]="Metroid Dread";
void logf_(int l, const char* f, ...){ (void)l;(void)f; } static u64 g_now=1000000000ull; u64 plat_ns(void){ return g_now; } int plat_ncpu(void){ return 4; }
void pm_init(PMutex* m){ (void)m; } void pm_lock(PMutex* m){ (void)m; } void pm_unlock(PMutex* m){ (void)m; } void pc_init(PCond* c){ (void)c; } void pc_signal(PCond* c){ (void)c; } int pc_wait(PCond* c, PMutex* m, i64 t){ (void)c;(void)m;(void)t; return 0; } int plat_thread(PThreadFn f, void* p, size_t s){ (void)f;(void)p;(void)s; return 1; }
u64 nvmap_addr(u32 h){ (void)h; return 0; } u64 nvmap_addr_by_id(u32 id){ (void)id; return 0; } u32 nvmap_size(u32 h){ (void)h; return 0; } u32 syncpt_read(u32 i){ (void)i; return 0; } void syncpt_incr(u32 i){ (void)i; }
u64 bl_offset(u32 x, u32 y, u32 z, u32 w, u32 h, u32 b, u32 d){ (void)z;(void)h;(void)b;(void)d; return (u64)y*w+x; }
/* libvpx: every frame decodes to a grey 32x32 picture */
static vpx_image_t img; static u8 grey[32*32]; static int have; struct vpx_codec_iface { int x; }; static vpx_codec_iface_t iface;
vpx_codec_iface_t* vpx_codec_vp9_dx(void){ return &iface; } vpx_codec_err_t vpx_codec_dec_init_ver(vpx_codec_ctx_t* c, vpx_codec_iface_t* i, const vpx_codec_dec_cfg_t* g, vpx_codec_flags_t f, int v){ (void)i;(void)g;(void)f;(void)v; memset(c,0,sizeof *c); return VPX_CODEC_OK; }
vpx_codec_err_t vpx_codec_destroy(vpx_codec_ctx_t* c){ (void)c; return VPX_CODEC_OK; } vpx_codec_err_t vpx_codec_decode(vpx_codec_ctx_t* c, const u8* d, unsigned n, void* u, long t){ (void)c;(void)u;(void)t; have=1; memset(grey,d[n-1],sizeof grey); return VPX_CODEC_OK; }
vpx_image_t* vpx_codec_get_frame(vpx_codec_ctx_t* c, vpx_codec_iter_t* it){ (void)c;(void)it; if(!have) return NULL; have=0; img.fmt=VPX_IMG_FMT_I420; img.d_w=img.d_h=32; for(int i=0;i<3;i++){ img.planes[i]=grey; img.stride[i]=i? 16 : 32; } return &img; }
static int fails;
#define CHECK(c,...) do{ if(!(c)){ fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } }while(0)
enum { NF=400, FS=40 };
static void video(V9Vid* V, const char* path, u8 tag){ memset(V,0,sizeof *V); V->path=path; V->cur=V->dec_cur=V->last_visible=-1; V->data=malloc(NF*FS); V->dlen=NF*FS;
  for(int i=0;i<NF;i++){ u8* f=V->data+i*FS; for(int k=0;k<FS;k++) f[k]=(u8)(i*31+k*7+tag); f[0]= i%50==0? 0x80 : 0x84; f[FS-2]=(u8)i; f[FS-3]=(u8)(i>>8); f[FS-1]=tag; v9_addf(V,f,FS); } }
/* n pictures of the game's video, `ms` apart, through vp9_job as the game's decoder jobs come */
static void play(V9Vid* V, int from, int n, double ms){ static u32 r[0x500/4]; r[0x404/4]=0x100000>>8; r[0x408/4]=0x101000>>8; r[0x43c/4]=0x102000>>8; double t=(double)g_now;
  for(int i=0;i<n;i++){ int k=(from+i)%NF; g_now=(u64)(t+=ms*1e6); u32 sz=FS; memcpy(g_mem+0x1000+0x30,&sz,4); memcpy(g_mem+0x2000,V->data+V->fr[k].off,FS);
    CHECK(vp9_job(r,9)==1 && V->cur==k,"job for frame %d: at %d",k,V->cur);
    CHECK(v9_cache_bytes<=V9_CACHE_LIMIT,"%llu bytes of pictures kept",(unsigned long long)v9_cache_bytes); } }
static void packet(const u8* p, u32 n, int want){ static V9Vid V; free(V.fr); memset(&V,0,sizeof V); u8* d=malloc(n); memcpy(d,p,n); V.data=d; V.dlen=n; v9_addpkt(&V,d,n); CHECK((int)V.nfr==want,"%u frames in the packet, not %d",V.nfr,want);
  for(u32 i=0;i<V.nfr;i++) CHECK((u64)V.fr[i].off+V.fr[i].size<=n,"frame %u: %u bytes at %u of a %u byte packet",i,V.fr[i].size,V.fr[i].off,n); free(d); }
int main(void){ setvbuf(stdout,NULL,_IONBF,0);
  g_mem=calloc(1,1<<20); g_iom[0]=(IoMap){0x100000,0x10000,0x1000,1,1}; g_niom=1; h_init();
  /* packets: two frames (10 and 20 bytes); sizes past the end; sizes whose 32-bit sum wraps back inside */
  { u8 p[64]; memset(p,1,sizeof p); u8* x=p+30; x[0]=0xC1; x[1]=10; x[2]=20; x[3]=0xC1; packet(p,34,2); x[2]=21; packet(p,34,1); x[1]=31; packet(p,34,0);
    memset(p,1,sizeof p); x=p+30; u32 s[2]={16,0xFFFFFFF8u}; x[0]=x[9]=0xD9; memcpy(x+1,s,8); packet(p,40,1); s[0]=0xFFFFFFFFu; s[1]=5; memcpy(x+1,s,8); packet(p,40,0); }
  g_v9_recent[0]="game.webm"; V9Vid* V=&g_v9[0]; video(V,"game.webm",1);
  /* 24 pictures fit: a whole loop of the video, then of a mod's in its place, then the game's own again */
  play(V,0,NF,30); u64 own=v9_cache_bytes; CHECK(own>V9_CACHE_LIMIT/2,"nothing kept"); CHECK(!g_v9_fast_until,"33 pictures a second taken for a fast-forward");
  play(V,0,120,10); CHECK(g_v9_fast_until>g_now,"100 pictures a second not noticed"); g_now+=3000000000ull; g_v9_fast_until=0;
  V9Vid* S=calloc(1,sizeof *S); video(S,strdup("mod.webm"),2); V->sub=S; play(V,120,NF-60,30); CHECK(!g_v9_fast_until,"a mod's video at 33 pictures a second taken for a fast-forward");
  CHECK(S->cache_count>12,"the mod's video keeps %u pictures",S->cache_count); u32 last=0; for(u32 i=0;i<S->nfr;i++) if(S->fr[i].pixels) last=i; CHECK(S->fr[S->last_visible].pixels!=NULL,"the mod's newest picture isn't kept (newest kept %u, shown %d)",last,S->last_visible);
  play(V,60,120,10); CHECK(g_v9_fast_until>g_now,"100 pictures a second of a mod's video not noticed");
  v9_free(V); CHECK(!v9_cache_bytes,"%llu bytes left",(unsigned long long)v9_cache_bytes);
  if(fails) return 1; printf("Videos: damaged packets, kept pictures and playing speed, with a mod's video and without: PASS\n"); return 0; }
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'v.c'; exe = Path(tmp) / 'v.exe'; c.write_text(harness, encoding='utf-8')
    env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    for k in [k for k in env if k.startswith('SWR_')]: del env[k]
    subprocess.run([a.cc, '-O1', '-w', '-fno-strict-aliasing', '-DSWR_NO_H264', '-DSWR_HAVE_VP9', '-DV9_CACHE_LIMIT=36864', '-I', str(a.src), '-I', str(ROOT / 'runtime'), '-I', str(ROOT / 'runtime/vp9/include'), str(c), '-o', str(exe)], check=True, env=env)
    rc = subprocess.run([str(exe)], env=env).returncode
    if rc: print("exit code %#x" % (rc & 0xFFFFFFFF))
    raise SystemExit(rc != 0)
