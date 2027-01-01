# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Sound output queue: exercise the production code (audio.c aoutput, aoutput6, wasapi_write) against a modelled sound
device whose clock runs a little fast or slow and which takes sound in 10 ms periods, with late chunks. Checked: the queue
stays in its band without running dry or dropping, buffer sizes stay right, a device that goes away is closed and opened
again, a sleeping PC or a slow starting device isn't taken for one, and WASAPI (stereo and 5.1) moves to a new default
device at once. No sound is played and no game files are read.
Windows only (the Linux path is built here too, with stand-ins for SDL3).
Run: python -B work-profiler/test_audio_output.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
s = (ROOT / 'runtime/audio.c').read_text(encoding='utf-8')
i = s.index('#ifndef SWR_AUDIO_TEST\n#ifdef _WIN32')
code = s[i:s.index('#else\nstatic void aoutput(const i16*pcm);', i)] + '#endif\n'
harness = r'''
#define COBJMACROS
#include <windows.h>
#include <mmsystem.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
typedef uint8_t u8; typedef int16_t i16; typedef uint16_t u16; typedef uint32_t u32; typedef int32_t i32; typedef uint64_t u64; typedef int64_t i64;
#define AF 240
static u64 g_now=1000000000ull; static u64 plat_ns(void){ return g_now; }
static int g_warns, g_logs; static int g_frames, g_opt_audio_51, g_aout_queued;
static int cnt(int* c){ ++*c; return 0; }
#define WARN(...) (cnt(&g_warns), g_say? printf("   " __VA_ARGS__) : 0)
#define LOG(...) (cnt(&g_logs))
static int g_say=0;
static int fails; 
#define CHECK(c,...) do{ if(!(c)){ fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } }while(0)
/* the device: takes 480 frames every 10 ms of its own clock (rate = its speed), silence when short */
static double g_rate=1, d_next; static int d_stuck, d_fail, d_nodev; static u64 d_starts; static long d_short;   /* periods it found too little for */
static u32 rnd(void){ static u32 x=12345; x=x*1664525+1013904223; return x>>8; }
/* ---- waveOut */
static WAVEHDR* fifo[64]; static int fn; static u32 fpos; static int w_open, w_prep, w_opens, w_closes; static u32 w_sizes[3];
static MMRESULT f_open(HWAVEOUT* h, UINT id, const WAVEFORMATEX* f, DWORD_PTR a, DWORD_PTR b, DWORD c){ (void)id;(void)f;(void)a;(void)b;(void)c;
  if(d_nodev) return MMSYSERR_BADDEVICEID; *h=(HWAVEOUT)(size_t)0x1234; w_open=1; w_opens++; fn=0; fpos=0; d_next=(double)g_now; return 0; }
static MMRESULT f_prep(HWAVEOUT h, WAVEHDR* w, UINT n){ (void)h;(void)n; w->dwFlags|=WHDR_PREPARED; w->reserved=w->dwBufferLength; w_prep++; return 0; }
static MMRESULT f_unprep(HWAVEOUT h, WAVEHDR* w, UINT n){ (void)h;(void)n; for(int k=0;k<fn;k++) CHECK(fifo[k]!=w,"unprepared a queued buffer"); w->dwFlags=0; w_prep--; return 0; }
static MMRESULT f_write(HWAVEOUT h, WAVEHDR* w, UINT n){ (void)h;(void)n; if(d_fail) return MMSYSERR_NODRIVER;
  CHECK(w_open,"write to a closed device"); CHECK(w->dwFlags&WHDR_PREPARED,"buffer not prepared"); CHECK(w->dwBufferLength<=w->reserved,"longer than prepared");
  CHECK(w->dwBufferLength%4==0,"not whole frames"); int fr=(int)(w->dwBufferLength/4); CHECK(fr>=AF-1 && fr<=AF+1,"%d frames",fr); if(fr>=AF-1 && fr<=AF+1) w_sizes[fr-AF+1]++;
  i16* d=(i16*)w->lpData; if(fr==AF+1) CHECK(d[AF*2]==d[AF*2-2] && d[AF*2+1]==d[AF*2-1],"the added frame isn't the last one");
  for(int k=0;k<fn;k++) CHECK(fifo[k]!=w,"buffer reused while queued"); CHECK(fn<64,"fifo"); w->dwFlags&=~WHDR_DONE; fifo[fn++]=w; return 0; }
static MMRESULT f_reset(HWAVEOUT h){ (void)h; for(int k=0;k<fn;k++) fifo[k]->dwFlags|=WHDR_DONE; fn=0; fpos=0; return 0; }
static MMRESULT f_close(HWAVEOUT h){ (void)h; CHECK(!fn,"closed while playing"); w_open=0; w_closes++; return 0; }
static UINT f_num(void){ return 0; }
static int wave_take(u32 want){ u32 got=0; while(want && fn){ u32 left=fifo[0]->dwBufferLength/4-fpos, t=left<want? left : want; got+=t; want-=t; fpos+=t;
    if(fpos==fifo[0]->dwBufferLength/4){ fifo[0]->dwFlags|=WHDR_DONE; memmove(fifo,fifo+1,sizeof fifo[0]*(size_t)--fn); fpos=0; } } return want==0; }
#define waveOutOpen f_open
#undef waveOutPrepareHeader
#define waveOutPrepareHeader f_prep
#define waveOutUnprepareHeader f_unprep
#define waveOutWrite f_write
#define waveOutReset f_reset
#define waveOutClose f_close
#define waveOutGetNumDevs f_num
/* ---- WASAPI (one modelled client: padding in frames) and the SDL3 stream (bytes) */
static u32 c_pad, c_cap=4800, c_get; static BYTE c_buf[4800*12]; static int c_fail, c_fb=4; static u32 c_sizes[3]; static long c_silence;
static HRESULT STDMETHODCALLTYPE c_padding(IAudioClient* c, UINT32* p){ (void)c; if(c_fail) return AUDCLNT_E_DEVICE_INVALIDATED; *p=c_pad; return S_OK; }
static HRESULT STDMETHODCALLTYPE c_stop(IAudioClient* c){ (void)c; return S_OK; }
static ULONG STDMETHODCALLTYPE c_rel(IAudioClient* c){ (void)c; return 0; }
static HRESULT STDMETHODCALLTYPE r_get(IAudioRenderClient* r, UINT32 n, BYTE** d){ (void)r; CHECK(!c_get,"GetBuffer twice"); CHECK(c_pad+n<=c_cap,"more than the room: %u + %u",c_pad,n); c_get=n; memset(c_buf,0x55,sizeof c_buf); *d=c_buf; return S_OK; }
static HRESULT STDMETHODCALLTYPE r_put(IAudioRenderClient* r, UINT32 n, DWORD fl){ (void)r; CHECK(c_get==n,"released %u of %u",n,c_get); c_get=0; c_pad+=n;
  if(fl&AUDCLNT_BUFFERFLAGS_SILENT){ c_silence+=n; CHECK(n==1920,"%u frames of silence",n); return S_OK; }
  CHECK(n>=AF-1 && n<=AF+1,"%u frames",n); if(n>=AF-1 && n<=AF+1) c_sizes[n-AF+1]++;
  for(u32 k=0;k<n*(u32)c_fb;k+=2) if(*(i16*)(c_buf+k)==0x5555){ CHECK(0,"frame %u of %u not written",k/(u32)c_fb,n); break; }
  if(n==AF+1) CHECK(!memcmp(c_buf+AF*c_fb,c_buf+(AF-1)*c_fb,(size_t)c_fb),"the added frame isn't the last one"); return S_OK; }
static ULONG STDMETHODCALLTYPE r_rel(IAudioRenderClient* r){ (void)r; return 0; }
static IAudioRenderClientVtbl rvt={.GetBuffer=r_get,.ReleaseBuffer=r_put,.Release=r_rel}; static IAudioRenderClient rc={&rvt};
/* the modelled sound system: one enumerator and one device, and whom it tells about a new default device */
static int e_on, e_opens, e_stops; static IMMNotificationClient* e_tell;
static HRESULT STDMETHODCALLTYPE c_stop1(IAudioClient* c){ e_stops++; return c_stop(c); }
static HRESULT STDMETHODCALLTYPE c_init(IAudioClient* c, AUDCLNT_SHAREMODE m, DWORD f, REFERENCE_TIME t, REFERENCE_TIME p, const WAVEFORMATEX* w, LPCGUID g){ (void)c;(void)m;(void)f;(void)t;(void)p;(void)g; c_fb=w->nBlockAlign; c_pad=0; return S_OK; }
static HRESULT STDMETHODCALLTYPE c_size(IAudioClient* c, UINT32* n){ (void)c; *n=c_cap; return S_OK; }
static HRESULT STDMETHODCALLTYPE c_service(IAudioClient* c, REFIID i, void** o){ (void)c;(void)i; *o=&rc; return S_OK; }
static HRESULT STDMETHODCALLTYPE c_start(IAudioClient* c){ (void)c; e_opens++; return S_OK; }
static IAudioClientVtbl cvt={.GetCurrentPadding=c_padding,.Initialize=c_init,.GetBufferSize=c_size,.GetService=c_service,.Start=c_start,.Stop=c_stop1,.Release=c_rel}; static IAudioClient cl={&cvt};
static HRESULT STDMETHODCALLTYPE m_act(IMMDevice* d, REFIID i, DWORD x, PROPVARIANT* v, void** o){ (void)d;(void)i;(void)x;(void)v; *o=&cl; return S_OK; }
static ULONG STDMETHODCALLTYPE m_rel(IMMDevice* d){ (void)d; return 0; } static IMMDeviceVtbl mvt={.Activate=m_act,.Release=m_rel}; static IMMDevice md={&mvt};
static int e_refs; static ULONG STDMETHODCALLTYPE e_add(IMMDeviceEnumerator* e){ (void)e; return (ULONG)++e_refs; } static ULONG STDMETHODCALLTYPE e_rel(IMMDeviceEnumerator* e){ (void)e; return (ULONG)--e_refs; }
static HRESULT STDMETHODCALLTYPE e_def(IMMDeviceEnumerator* e, EDataFlow f, ERole r, IMMDevice** d){ (void)e; CHECK(f==eRender && r==eConsole,"which device"); if(d_nodev) return E_FAIL; *d=&md; return S_OK; }
static HRESULT STDMETHODCALLTYPE e_reg(IMMDeviceEnumerator* e, IMMNotificationClient* n){ (void)e; CHECK(!e_tell,"registered twice"); e_tell=n; return S_OK; }
static IMMDeviceEnumeratorVtbl evt={.AddRef=e_add,.Release=e_rel,.GetDefaultAudioEndpoint=e_def,.RegisterEndpointNotificationCallback=e_reg}; static IMMDeviceEnumerator en_={&evt};
static HRESULT f_create(void** o){ if(!e_on) return E_FAIL; e_refs++; *o=&en_; return S_OK; }
#define CoCreateInstance(c,u,x,i,o) f_create(o)   /* the real sound system is never touched */
#define CoInitializeEx(...) (void)0
static int s_inits, s_opens, s_initfail; static u32 s_q; static bool s_init(u32 f){ CHECK(f==0x10,"init %x",f); s_inits++; return !s_initfail; }
static void* s_open(u32 dev, const void* sp, void* a, void* b){ (void)dev;(void)sp;(void)a;(void)b; s_opens++; s_q=0; return d_nodev? NULL : (void*)&s_q; }
static bool s_resume(void* d){ (void)d; return true; } static bool s_put(void* d, const void* p, int n){ (void)d;(void)p; CHECK(n%4==0,"%d bytes",n); s_q+=(u32)n; return true; }
static int s_queued(void* d){ (void)d; return (int)s_q; } static bool s_hint(const char* a, const char* b){ (void)a;(void)b; return true; } static const char* s_err(void){ return "none"; }
static int sdl3_load(void){ return 1; }
static void* sdl3_sym(const char* n){ static const struct { const char* n; void* f; } t[]={{"SDL_InitSubSystem",(void*)s_init},{"SDL_OpenAudioDeviceStream",(void*)s_open},{"SDL_ResumeAudioStreamDevice",(void*)s_resume},{"SDL_PutAudioStreamData",(void*)s_put},{"SDL_GetAudioStreamQueued",(void*)s_queued},{"SDL_SetHint",(void*)s_hint},{"SDL_GetError",(void*)s_err}};
  for(int i=0;i<7;i++) if(!strcmp(t[i].n,n)) return t[i].f; return NULL; }
#ifdef LINUX_PATH
#undef _WIN32
#endif
@CODE@
/* one chunk every 5 ms on the game's clock, up to 3 ms late, now and then 18 ms late (the next ones catch up) */
static i16 pcm[AF*6]; static u64 due; static int mode;   /* 0 waveOut / SDL, 1 WASAPI stereo, 2 WASAPI 5.1 */
static void device_until(u64 t){ while(d_next<=(double)t){ d_next+=10e6/g_rate; if(d_stuck) continue; int ok;
    if(mode){ ok=c_pad>=480; c_pad-=c_pad<480? c_pad : 480; }
#ifdef LINUX_PATH
    else { ok=s_q>=1920; s_q-=s_q<1920? s_q : 1920; }
#else
    else ok=wave_take(480);
#endif
    if(!ok) d_short++; } }
static int queued_now(void){
#ifdef LINUX_PATH
  return (int)(s_q/4);
#else
  if(mode) return (int)c_pad; int q=0; for(int k=0;k<fn;k++) q+=(int)fifo[k]->dwBufferLength/4; return q-(int)fpos;
#endif
}
static int qmin, qmax; static double qsum; static long qn;
static void run(double sec, int jitter){ u64 end=g_now+(u64)(sec*1e9); if(due<g_now) due=g_now; qmin=1<<30; qmax=0; qsum=0; qn=0;
  while(due<end){ u64 t=due+(jitter? rnd()%3000000u+(rnd()%2000==0? 18000000u : 0) : 0); if(t>g_now) g_now=t; due+=5000000; device_until(g_now);
    for(int k=0;k<AF*6;k++) pcm[k]=(i16)(rnd()%2000+1);
    int q=queued_now(); if(q<qmin) qmin=q; if(q>qmax) qmax=q; qsum+=q; qn++;
#ifndef LINUX_PATH
    if(mode==1){ if(g_wclient) wasapi_write(pcm); } else if(mode==2) aoutput6(pcm); else
#endif
    aoutput(pcm); } }
int main(int argc, char** argv){
  int old=argc>1 && !strcmp(argv[1],"old"); d_next=(double)g_now;
#ifdef LINUX_PATH
  (void)old; d_nodev=1; run(7.2,0); CHECK(s_inits==1 && s_opens==3,"SDL: %d starts, %d opens in 7 s",s_inits,s_opens); CHECK(g_warns==1,"SDL: %d warnings",g_warns);
  d_nodev=0; d_next=(double)g_now; run(3,0); CHECK(s_opens==4 && s_q>0,"SDL: not opened again (%d)",s_opens); run(20,1); int o=s_opens; d_short=0; run(60,1); CHECK(s_opens==o && !d_short,"SDL: %ld short periods",d_short);
  printf("Linux path: opened after 3 failures, then %.0f-%.0f ms queued, ran short %ld times\n",qmin/48.0,qmax/48.0,d_short);
#else
  static const double rates[]={0.997,0.9985,1.0,1.0005,1.0015}; static const char* names[]={"waveOut","WASAPI","WASAPI 5.1"};
  for(mode=0;mode<(old? 1 : 3);mode++) for(int r=0;r<5;r++){ g_rate=rates[r];
    if(mode==1){ g_wclient=&cl; g_wrender=&rc; g_wframes=c_cap; c_fb=4; c_pad=0; } if(mode==2){ g_w6client=&cl; g_w6render=&rc; g_w6frames=c_cap; c_fb=12; c_pad=0; g_opt_audio_51=1; }
    d_next=(double)g_now; run(20,1); d_short=0; run(600,1); u32* z=mode? c_sizes : w_sizes;
    printf("%-10s device clock %+.2f%%: %4.1f-%4.1f ms queued, mean %4.1f, ran short %ld times, chunks -1/0/+1 frame %u/%u/%u\n",names[mode],(g_rate-1)*100,qmin/48.0,qmax/48.0,qsum/qn/48.0,d_short,z[0],z[1],z[2]);
    if(!old){ CHECK(!d_short,"the queue ran dry"); CHECK(qmax<=3400,"queue up to %d frames",qmax); CHECK(qsum/qn>=1000 && qsum/qn<=2600,"mean %.0f frames",qsum/qn); }
    memset(z,0,sizeof w_sizes); }
  if(old) return 0;
  mode=0; g_rate=1; g_warns=0; CHECK(w_opens==1 && !w_closes,"opened %d, closed %d",w_opens,w_closes);
  /* PC asleep for an hour, and a stopped process: no new device */
  g_now+=3600ull*1000000000ull; due=g_now; run(5,0); CHECK(!w_closes,"sleep: closed %d",w_closes);
  d_stuck=1; run(0.5,0); d_stuck=0; run(1,0); CHECK(!w_closes,"half a second stuck: closed %d",w_closes);
  /* the device stops: closed after about 1 s, opened again 3 s later */
  d_stuck=1; run(0.9,0); CHECK(!w_closes,"closed too soon"); run(0.3,0); CHECK(w_closes==1 && !w_open && !w_prep,"stuck: closed %d open %d prepared %d",w_closes,w_open,w_prep);
  d_stuck=0; run(2.5,0); CHECK(w_opens==1,"opened too soon"); run(1,0); CHECK(w_opens==2 && w_open,"not opened again"); d_short=0; run(10,1); CHECK(!d_short && fn>2,"no sound after opening again");
  /* a write fails, no device for 10 s */
  int warned=g_warns; d_fail=1; d_nodev=1; run(0.02,0); CHECK(w_closes==2,"failed write: closed %d",w_closes); CHECK(g_warns==warned+1,"%d warnings",g_warns-warned);
  run(10,0); d_fail=0; d_nodev=0; run(3.1,0); CHECK(w_opens==3 && w_open,"back after 10 s: opened %d",w_opens);
  /* a device that needs 3 s to start (Bluetooth) isn't closed meanwhile; one that never starts is, after 5 s */
  d_fail=1; run(0.02,0); d_fail=0; d_stuck=1; run(3.1,0); CHECK(w_opens==4,"opened %d",w_opens); run(3,0); CHECK(w_closes==3,"slow start: closed %d",w_closes); d_stuck=0; run(2,0); CHECK(w_closes==3 && fn>2,"slow start");
  d_fail=1; run(0.02,0); d_fail=0; d_stuck=1; run(3.1+5.2,0); CHECK(w_closes==5,"never starts: closed %d",w_closes);
  printf("device lost, asleep, slow start: opened %d times, closed %d times\n",w_opens,w_closes);
  /* WASAPI lost: closed, not used again by itself */
  mode=1; g_wclient=&cl; g_wrender=&rc; c_fail=1; CHECK(wasapi_write(pcm)==-1 && !g_wclient,"WASAPI loss"); c_fail=0;
  /* Windows' default output changes: WASAPI, stereo and 5.1, on the new device with the next chunk */
  e_on=1; g_opt_audio_51=0; d_fail=1; mode=0; run(0.02,0); d_fail=0; int w0=w_opens; _putenv("SWR_AUDIO_WASAPI=1"); due=g_now; g_now+=3100000000ull; aoutput(pcm); CHECK(w_opens==w0 && e_opens==1 && g_wclient==&cl,"WASAPI opened %d",e_opens); CHECK(e_tell && e_refs==1,"notifications (%d references)",e_refs);
  { void* u=NULL; static const GUID odd={1,2,3,{4}}; CHECK(e_tell->lpVtbl->QueryInterface(e_tell,&odd,&u)==E_NOINTERFACE && !u,"QueryInterface"); }
  c_pad=1500; aoutput(pcm); CHECK(e_opens==1 && c_pad>1500,"no change: opened again"); e_tell->lpVtbl->OnDefaultDeviceChanged(e_tell,eRender,eCommunications,L"x"); e_tell->lpVtbl->OnDefaultDeviceChanged(e_tell,eCapture,eConsole,L"x"); aoutput(pcm); CHECK(e_opens==1,"another kind of device");
  e_stops=0; e_tell->lpVtbl->OnDefaultDeviceChanged(e_tell,eRender,eConsole,L"x"); aoutput(pcm); CHECK(e_opens==2 && e_stops==1 && g_wclient==&cl && c_pad>1500,"new default device: opened %d, stopped %d, %u queued",e_opens,e_stops,c_pad); aoutput(pcm); CHECK(e_opens==2,"opened again and again");
  d_nodev=1; e_tell->lpVtbl->OnDefaultDeviceChanged(e_tell,eRender,eConsole,NULL); aoutput(pcm); CHECK(!g_wclient && e_opens==2,"no device left"); d_nodev=0; aoutput(pcm); CHECK(e_opens==2,"tried on every chunk"); e_tell->lpVtbl->OnDefaultDeviceChanged(e_tell,eRender,eConsole,L"x"); aoutput(pcm); CHECK(e_opens==3 && g_wclient,"a device comes back: opened %d",e_opens);
  g_w6client=NULL; g_opt_audio_51=1; CHECK(aoutput6(pcm)==1 && e_opens==4 && c_fb==12,"5.1 opened"); aoutput6(pcm); CHECK(e_opens==4,"5.1 opened again"); e_tell->lpVtbl->OnDefaultDeviceChanged(e_tell,eRender,eConsole,L"x"); CHECK(aoutput6(pcm)==1 && e_opens==5,"5.1, new default device: opened %d",e_opens); aoutput6(pcm); CHECK(e_opens==5 && e_refs==1,"5.1 opened again and again (%d references)",e_refs);
  printf("default device changed: followed at once, stereo and 5.1\n");
#endif
  printf(fails? "%d checks failed\n" : "all checks passed\n",fails); return fails!=0; }
'''
if sys.platform != 'win32':
    raise SystemExit('Windows only')
rc = 0
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'a.c'; c.write_text(harness.replace('@CODE@', code), encoding='utf-8')
    for name, defs, runs in (('win', [], [[], ['old']]), ('linux', ['-DLINUX_PATH'], [[]])):
        exe = Path(tmp) / (name + '.exe')
        env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
        subprocess.run([a.cc, '-O1', '-Wall', '-Wno-unused', '-Wno-format', '-Wno-misleading-indentation', *defs, str(c), '-o', str(exe), '-lole32'], check=True, env=env)
        for args in runs:
            e = {k: v for k, v in env.items() if not k.startswith('SWR_')}
            if args: print('before (SWR_AUDIO_RESERVE=0), for comparison:'); e['SWR_AUDIO_RESERVE'] = '0'
            sys.stdout.flush(); rc |= subprocess.run([str(exe), *args], env=e).returncode
raise SystemExit(rc)
