# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Sound mixer (audio.c audio_render) on random voices, routings, mixes and buffers, all made up here. Checked: the gain
list made once per buffer gives the same output, bit for bit, as reading every gain for every sample (every mix buffer,
the stereo result and what the game is told); a reverb that starts anew has no echo of the last one, and only then. No
sound is played and no game files are read. --old FILE compares with another version of audio.c instead.
Run: python -B work-profiler/test_audio_mixer.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--old', type=Path)
a = ap.parse_args()
new = (ROOT / 'runtime/audio.c').read_text(encoding='utf-8')
LIST = '            for(u32 k=0;k<gn[ch];k++)mo[(size_t)gd[ch][k]*AF+n]+=value*gv[ch][k];}\n'
EACH = ('            u32 resource=au32(vi+0x140+ch*4);const u8*res=resource<AR&&r->resource_valid[resource]?r->resources[resource]:NULL;\n'
        '            for(u32 dst=0;dst<nc;dst++){float gain=res?af32(res+4+dst*4):(b->channels==1?1.f:dst==ch?1.f:0.f);if(gain)r->samples[((size_t)mix*24+dst)*AF+n]+=value*gain;}}\n')
assert new.count(LIST) == 1, 'the mixing line of audio.c has changed: update this test'
ref = a.old.read_text(encoding='utf-8') if a.old else new.replace(LIST, EACH)
harness = r'''
static int aoutput6(const short* pcm6);
#include AUDIO
u8* g_mem; int g_verbose, g_frames, g_opt_audio_surround_downmix=1, g_opt_volume=100, g_opt_audio_eos_sample_count=1; volatile int g_photo_on; float ride_volume(void){ return 1.0f; } int ride_cut_now; int ride_cut(void){ return ride_cut_now; }
void logf_(int l, const char* f, ...){ (void)l;(void)f; } u64 plat_ns(void){ static u64 t; return t+=1000; }
void pm_init(PMutex* m){ (void)m; } void pm_lock(PMutex* m){ (void)m; } void pm_unlock(PMutex* m){ (void)m; } int plat_thread(PThreadFn f, void* p, size_t s){ (void)f;(void)p;(void)s; return 1; }
int romfs_read(u64 o, void* b, u64 n){ (void)o;(void)b;(void)n; return 1; } int romfs_list(const char* d, int (*e)(void*,const char*,u64,u64), void* c){ (void)d;(void)e;(void)c; return -1; }
int discord_boss_of_stream(const char* f){ (void)f; return 0; } int discord_wants_audio(void){ return 0; } int swr_mirror_input(void){ return 0; } void discord_boss_heard(int b){ (void)b; }
#define MEM (1u<<20)
void mem_query(u64 a, MemBlock* b){ memset(b,0,sizeof *b); if(a<MEM){ b->addr=0; b->size=MEM; b->perm=PERM_R; } }
static u64 g_h=1469598103934665603ull; static FILE* out;
static void hash(const void* p, size_t n){ const u8* c=p; for(size_t i=0;i<n;i++) g_h=(g_h^c[i])*1099511628211ull; }
static void aoutput(const i16* pcm){ hash(pcm,AF*4); } static int aoutput6(const i16* p){ (void)p; return 0; }
static u32 x_=2463534242u; static u32 rnd(void){ x_^=x_<<13; x_^=x_>>17; x_^=x_<<5; return x_; } static u32 R(u32 n){ return rnd()%n; } static float F(void){ return (float)(rnd()&0xFFFFFF)/16777216.f; }
static void p32(u8* p, u32 v){ memcpy(p,&v,4); } static void pf(u8* p, float v){ memcpy(p,&v,4); } static void p64(u8* p, u64 v){ memcpy(p,&v,8); }
static float gain(void){ u32 k=R(12); return k<5? 0 : k==5? 1.f : k==6? -F() : k==7? NAN : k==8? INFINITY : k==9? 1e-30f : F()*2; }
#define NV 24
static u8 vo[NV*0x170], in[1<<16], st[NV*16];
static void buffer(u8* vi, int slot){ u8* wb=vi+0x60+slot*0x38; memset(wb,0,0x38); u32 len=1+R(R(3)? 900 : 60);
  p64(wb,vi[0xB]==5? MEM/2+R(MEM/16)*4 : 16+R(MEM/4)); p64(wb+8,MEM/4-64); p32(wb+0x10,R(4)? 0 : R(len)); p32(wb+0x14,len); wb[0x18]=R(6)==0; wb[0x19]=R(3)==0; }
static void param(u8* q, int nch){ memset(q,0,0xA0); for(int c=0;c<6;c++){ q[c]=(u8)c; q[6+c]=(u8)c; } p32(q+0xE,(u32)nch); p32(q+0x14,48000);
  static const float v[12]={-600,5000,1.4f,.6f,-300,-1200,-400,80,.01f,.02f,90,.25f}; for(int i=0;i<12;i++) pf(q+0x18+i*4,v[i]*(0.9f+0.2f*F())); }
static u32 scene_in(u32* ih, int with_fx){   /* resources, effects, mixes, the sink */
  memset(in,0,sizeof in); memset(ih,0,64); u8* p=in+64; u32 nr=40; ih[4]=nr*0x70;
  for(u32 i=0;i<nr;i++,p+=0x70){ p32(p,i); for(int d=0;d<24;d++) pf(p+4+d*4,gain()); }
  if(with_fx){ ih[5]=0xC0; p[0]=5; p[1]=0; p[2]=1; p32(p+4,1); param(p+0x20,R(2)? 6 : 2); p+=0xC0; }
  u32 nm=4; ih[6]=nm*0x930; for(u32 m=0;m<nm;m++,p+=0x930){ pf(p,0.3f+F()); static const u32 cn[4]={6,24,12,1}; p32(p+8,R(3)? cn[m] : 1+R(26)); p[0xC]=1; p32(p+0x10,m); p32(p+0x924,m? (R(4)? 0 : R(4)) : 0); for(int k=0;k<24*24;k++) if(R(8)==0) pf(p+0x24+k*4,gain()); }
  ih[7]=0x140; p[0]=1; p[1]=1; p32(p+0x120,R(2)? 6 : 2); for(int k=0;k<6;k++) p[0x124+k]=(u8)k; p+=0x140; return (u32)(p-in); }
static void voice(u8* vi, u32 id){ memset(vi,0,0x170); p32(vi,id); vi[8]=1; vi[9]=1; vi[0xA]=R(8)==0? 2 : 0; vi[0xB]=(u8)(1+R(6)); static const u32 rt[5]={48000,32000,22050,44100,96000}; p32(vi+0xC,rt[R(5)]);
  p32(vi+0x18,vi[0xB]==6? 1 : 1+R(6)); pf(vi+0x1C,R(2)? 1.f : 0.5f+F()*2); pf(vi+0x20,F()); p32(vi+0x58,R(5)); p64(vi+0x48,64); p64(vi+0x50,32);
  if(R(3)==0){ u8* q=vi+0x24+12*R(2); q[0]=1; i16 c[5]={1200,2400,1200,20000,-8000}; memcpy(q+2,c,10); }
  for(int c=0;c<6;c++) p32(vi+0x140+c*4,R(4)==0? 0xFFFFFFFFu : R(4)==0? 39+R(3000) : R(40)); for(int s=0;s<4;s++) buffer(vi,s); }
#ifdef NEW
static int fails;
#define CHECK(c,...) do{ if(!(c)){ fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } }while(0)
static float io_[2][6][AF];
static void run(AR3d* s, int k, u32 seed, int nch){ u32 keep=x_; x_=seed; float* io[6]; for(int c=0;c<6;c++){ io[c]=io_[k][c]; for(int n=0;n<AF;n++) io[c][n]=F()-0.5f; } x_=keep; ar3_run(s,io,io,nch); }
static void reverb(void){ static const int nc[4]={1,2,4,6}; for(int t=0;t<40;t++){ u8 q1[0xA0], q2[0xA0]; int nch=nc[t&3]; param(q1,nch); param(q2,nch); AR3d *a=calloc(1,sizeof *a), *b=calloc(1,sizeof *b); ar3_param(a,q1); for(u32 i=0;i<30+R(120);i++) run(a,0,1+i,nch);
    ar3_clear(a); ar3_param(a,q2); ar3_param(b,q2); int same=1; for(int i=0;i<200;i++){ run(a,0,77+i,nch); run(b,1,77+i,nch); if(memcmp(io_[0],io_[1],sizeof io_[0])) same=0; } CHECK(same,"a cleared reverb differs from a new one (%d channels)",nch); }
  /* through the game's updates: new = silent, the flag still up = goes on, up again = silent, another type and back = silent */
  ARenderer* r=calloc(1,sizeof *r); r->samples=calloc(AM*24*AF,sizeof(float)); u32 ih[16]; memset(ih,0,sizeof ih); memset(in,0,sizeof in); ih[5]=0xC0; u8* e=in+64; e[0]=5; e[2]=1; p32(e+4,1); param(e+0x20,6);
  static const struct { u8 type, isnew, silent; const char* what; } T[]={{5,1,1,"new"},{5,1,0,"flag held"},{5,1,0,"flag held"},{5,0,0,"flag down"},{5,1,1,"new again"},{5,0,0,"goes on"},{0,0,0,"none"},{5,0,1,"back after another type"}};
  for(unsigned k=0;k<sizeof T/sizeof *T;k++){ e[0]=T[k].type; e[1]=T[k].isnew; aroutes(r,ih,in,64+0xC0); memset(r->samples,0,AM*24*AF*sizeof(float)); double s=0; for(int i=0;i<60;i++){ memset(r->samples+24*AF,0,24*AF*sizeof(float)); aeffects_run(r,1); for(int n=0;n<24*AF;n++) s+=fabs(r->samples[24*AF+n]); }
    if(T[k].type) CHECK((s==0)==T[k].silent,"reverb, %s: echo %g",T[k].what,s);
    for(int i=0;i<40;i++){ for(int n=0;n<6*AF;n++) r->samples[24*AF+n]=F()-0.5f; aeffects_run(r,1); } } }
/* mirror mode: front and rear sides swapped, centre and low left alone, no jump when it goes on or off */
static void mirror(void){ ARenderer* r=calloc(1,sizeof *r); r->samples=calloc(24*AF,sizeof(float)); static const float L[6]={1,-1,3,4,5,-5}; r->sink_count=6; for(int c=0;c<6;c++) r->sink_inputs[c]=(u32)c;
  for(int k=0;k<3;k++){ for(int c=0;c<6;c++) for(int n=0;n<AF;n++) r->samples[c*AF+n]=L[c]; amirror(r,k>0,k<2);
    float *f=r->samples; CHECK(f[2*AF]==3 && f[3*AF+AF-1]==4,"mirror: centre changed"); int e=AF-1;
    if(k==0) CHECK(f[0]>0.98f && f[e]==-1 && f[AF]<-0.98f && f[AF+e]==1 && f[4*AF+e]==-5,"mirror on: %g..%g",f[0],f[e]);
    if(k==1) CHECK(f[0]==-1 && f[AF]==1 && f[4*AF]==-5 && f[5*AF+e]==5,"mirrored: %g",f[0]);
    if(k==2) CHECK(f[0]<-0.98f && fabsf(f[e]-1)<1e-6f && fabsf(f[5*AF+e]+5)<1e-5f,"mirror off: %g..%g",f[0],f[e]);
    for(int c=0;c<6;c++) for(int n=1;n<AF;n++) CHECK(fabsf(f[c*AF+n]-f[c*AF+n-1])<0.1f,"mirror: jump in channel %d",c); }
  free(r->samples); free(r); }
/* a skipped ride (rideskip.c): the short sounds that play then stay silent to their end; loops, streams and later sounds do not */
static void cut(void){ static u8 v[4*0x170], s[4*16]; SvcObj o; memset(&o,0,sizeof o); u32 ih[16]; memset(ih,0,sizeof ih); memset(in,0,sizeof in); memset(v,0,sizeof v); double e[3][4]; memset(e,0,sizeof e); u32 done0=0;
  for(int i=0;i<4;i++){ u8* q=v+i*0x170; p32(q,i); q[8]=1; q[9]=1; q[0xB]=5; p32(q+0xC,48000); p32(q+0x18,1); pf(q+0x1C,1); pf(q+0x20,1); q[0xA]= i==3? 2 : 0;   /* 0 short, 1 loop, 2 stream (two buffers), 3 short, starts after */
    for(int c=0;c<6;c++) p32(q+0x140+c*4,0xFFFFFFFFu); for(int b=0;b<(i==2? 2 : 1);b++){ u8* w=q+0x60+b*0x38; p64(w,MEM/2); p64(w+8,MEM/4); p32(w+0x14,40*AF); w[0x18]= i==1; w[0x19]=1; } }
  for(int t=0;t<60;t++){ int ph= t<5? 0 : t<20? 1 : 2; ride_cut_now= ph==1; if(ph==2) v[3*0x170+0xA]=0;
    for(int i=0;i<4;i++){ u8 one[4*0x170]; memcpy(one,v,sizeof one); static SvcObj oo[4]; for(int k=0;k<4;k++) if(k!=i) one[k*0x170+9]=0; audio_render(&oo[i],ih,in,64,one,4,s); ARenderer* r=(ARenderer*)(size_t)oo[i].u[4]; double x=0; for(int n=0;n<AF;n++) x+=fabs(r->samples[n]);
      if(!(t==5||t==20)) e[ph][i]+=x; if(i==0 && r->voices[0].consumed && !done0) done0=t; }
    for(int i=0;i<4;i++) v[i*0x170+8]=0; }
  CHECK(e[0][0]>0 && e[1][0]==0 && e[2][0]==0,"a short sound: %g, %g, %g",e[0][0],e[1][0],e[2][0]); CHECK(done0==39 || done0==40,"a silent sound still ends in time, at %u",done0);
  CHECK(e[1][1]>0 && e[2][1]>0,"a loop was cut"); CHECK(e[1][2]>0 && e[2][2]>0,"a stream was cut"); CHECK(e[2][3]>0,"a sound that starts after the ride was cut"); ride_cut_now=0; }
#endif
int main(int argc, char** argv){ (void)argc; g_mem=malloc(MEM); for(u32 i=0;i<MEM;i++) g_mem[i]=(u8)rnd();
  static const i16 cf[16]={2048,0,1536,-256,1024,512,3000,-1200,2048,-512,512,256,3400,-1500,0,0}; memcpy(g_mem+64,cf,32);
  for(u32 i=MEM/8;i<MEM/4;i++) ((float*)g_mem)[i]=F()-0.5f;   /* the upper half: float samples */
  out=fopen(argv[1],"w"); u32 played=0; float peak=0;
  for(int sc=0;sc<60;sc++){ SvcObj o; memset(&o,0,sizeof o); u32 ih[16]; for(u32 i=0;i<NV;i++) voice(vo+i*0x170,i); u32 size=scene_in(ih,sc%3==0);
    for(int t=0;t<50;t++){ if(t && R(10)==0) size=scene_in(ih,sc%3==0);
      audio_render(&o,ih,in,size,vo,NV,st); ARenderer* r=(ARenderer*)(size_t)o.u[4]; hash(r->samples,AM*24*AF*sizeof(float)); hash(st,sizeof st); fprintf(out,"%d %d %016llx\n",sc,t,(unsigned long long)g_h);
      for(int n=0;n<24*4*AF;n++) if(isfinite(r->samples[n]) && fabsf(r->samples[n])>peak) peak=fabsf(r->samples[n]);
      for(u32 i=0;i<NV;i++){ u8* vi=vo+i*0x170; vi[8]=0; if(r->voices[i].nq) played++; vi[0x159]=R(40)==0; pf(vi+0x20,R(5)? af32(vi+0x20) : F());
        if(R(30)==0){ voice(vi,i); continue; } if(R(12)==0) p32(vi+0x18,vi[0xB]==6? 1 : 1+R(6));   /* the next buffers have another channel count */
        for(int s=0;s<4;s++) if(vi[0x60+s*0x38+0x1A]){ vi[0x60+s*0x38+0x1A]=0; buffer(vi,s); } else if(!r->voices[i].submitted[s] || R(6)==0) vi[0x60+s*0x38+0x1A]=1; } }
    ARenderer* r=(ARenderer*)(size_t)o.u[4]; for(int i=0;i<AV;i++) aclear(&r->voices[i],1); free(r->voices); free(r->samples); free(r); }
  fclose(out); printf("%u voice updates played, loudest sample %.2f\n",played,peak); if(played<10000 || !(peak>0.1f)){ printf("FAIL: too little sound to mean anything\n"); return 1; }
#ifdef NEW
  reverb(); mirror(); cut(); if(fails) return 1;
#endif
  return 0; }
'''
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp); env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    for k in [k for k in env if k.startswith('SWR_')]: del env[k]
    (t / 'h.c').write_text(harness, encoding='utf-8'); res = []
    for name, src, defs in (('ref', ref, []), ('new', new, ['-DNEW'])):
        (t / (name + '.c')).write_text(src, encoding='utf-8'); exe = t / (name + '.exe')
        subprocess.run([a.cc, '-O2', '-w', '-fno-strict-aliasing', '-DSWR_AUDIO_TEST', '-DAUDIO="%s.c"' % name, *defs, '-I', str(ROOT / 'runtime'), '-I', str(t), str(t / 'h.c'), '-o', str(exe), '-lm'], check=True, env=env)
        r = subprocess.run([str(exe), str(t / (name + '.txt'))], env=env, capture_output=True, text=True); print(name + ':', r.stdout.strip() or 'exit %d' % r.returncode)
        if r.returncode: raise SystemExit(1)
        res.append((t / (name + '.txt')).read_text().splitlines())
bad = [x for x, y in zip(*res) if x != y]
if bad or len(res[0]) != len(res[1]): raise SystemExit('FAIL: the output differs from scene/update %s on' % (bad or ['?'])[0])
print('Sound mixer: %d updates bit-identical; a new reverb starts silent: PASS' % len(res[0]))
