/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* AudioRenderer sample playback. Wire offsets follow the audren service ABI.
   Decoding and mixing run on the guest audio update thread; waveOut owns a
   bounded set of copied PCM buffers, never pointers into guest memory. */
#include "rt.h"
#include <math.h>
#ifdef _WIN32
#include <mmsystem.h>
#if !defined(__TINYC__)
#include <mmdeviceapi.h>   /* WASAPI: the output when waveOut has no device (GitHub issue #16) */
#include <audioclient.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#endif
#elif !defined(__ANDROID__)
#include "sdl3.h"   /* SDL3 audio, loaded at run time (sdl3.c) */
#include <stdbool.h>
#endif
#define AF 240
volatile int g_aout_queued;   /* frames waiting in the output at the last chunk (SWR_TRACE_CINE, main.c) */
int g_opt_audio_51;   /* [Audio] audio_channels=5.1 (main.c): aoutput6 below, Windows */
int g_opt_audio_mono;   /* [Audio] audio_channels=mono (main.c): left and right are their average, live */
#define AC 6
#define AM 64
#define AR 1024
#define AV 4096
static u32 au32(const u8*p){u32 v;memcpy(&v,p,4);return v;}
static i32 ai32(const u8*p){i32 v;memcpy(&v,p,4);return v;}
static u64 au64(const u8*p){u64 v;memcpy(&v,p,8);return v;}
static float af32(const u8*p){float v;memcpy(&v,p,4);return isfinite(v)?v:0;}
static i16 as16(const u8*p){i16 v;memcpy(&v,p,2);return v;}
static int avalid(u64 addr,u64 bytes){
  if(!addr || !bytes || addr>=AS_SIZE || bytes>AS_SIZE-addr)return 0;
  while(bytes){MemBlock b;mem_query(addr,&b);if(!(b.perm&PERM_R)||!b.size||addr<b.addr||addr-b.addr>=b.size)return 0;
    u64 n=b.size-(addr-b.addr);if(n>bytes)n=bytes;addr+=n;bytes-=n;}return 1;
}
typedef struct {float *pcm;u32 frames;u8 channels,loop,slot,eos;} ABuffer;
typedef struct {
  ABuffer q[8];int nq;double position,played_fraction;u64 played;u32 consumed;
  u8 submitted[4],was_playing,format_warned; i16 h1[AC],h2[AC];
  float filter[AC][2][4];
  float hist[AC][4]; float vol_prev; u8 vol_ok,cut;   /* last 4 source samples before q[0] (resampler taps); volume of the last frame (ramp); cut: a short sound of a skipped ride, silent to its end */
} AVoice;
typedef struct {u8 valid,used,gprev_ok;u32 count,dest;float volume,matrix[24][24],gprev[24][24];} AMix;
/* I3DL2 reverb (effect type 5). Dread runs one in place on buffers 6-11 of its 24-buffer submix with a dry gain of
   0.25: without it that whole send bus played dry at 4x (+12 dB, ADAM's voice among it) and with no room sound.
   Own implementation of the I3DL2 model: room/HF input gain, a pre-delay with early-reflection taps, two diffusion
   all-passes and a 4-line feedback delay network with HF damping for the late reverb */
#define RV_PRE 32768
#define RV_LINE 4096
#define RV_AP 1024
typedef struct {
  float pre[RV_PRE],line[4][RV_LINE],ap[2][RV_AP],lp[4],inlp;u32 pos;
  u8 key[0x48];float room,hf,inlp_c,refl,rev,dry,diff,g[4],damp[4];u32 refl_d,rev_d,len[4],ap_len[2];
} AReverb;
struct AR3d;
typedef struct {u8 type,enabled,is_new;u32 mix;u8 param[0xA0];AReverb*rv;struct AR3d*r3;} AEffect;
#define AE 32
typedef struct {
  AVoice *voices;AMix mix[AM];u8 resources[AR][0x70];u8 resource_valid[AR];
  float *samples;u8 sink_inputs[AC];u32 sink_count;u64 ticks;int logged_voice,logged_routes;
  float downmix[4];AEffect effect[AE];u32 effect_count;
} ARenderer;
static void atrace_voice(const char*event,u32 id,AVoice*v,const u8*vi,const u8*wb){
  static int checked;static FILE*f;if(!checked){checked=1;const char*p=getenv("SWR_AUDIO_VOICE_CSV");if(p&&*p){f=fopen(p,"w");if(f)fprintf(f,"ns,event,id,played,consumed,queued,state,rate,format,address,bytes,start,end,loop,eos,context,context_bytes,first16\n");}}
  if(!f)return;
  char hex[33]={0};u64 addr=wb?au64(wb):0,bytes=wb?au64(wb+8):0;
  if(wb&&bytes>=16&&avalid(addr,16))for(int k=0;k<16;k++)sprintf(hex+k*2,"%02x",((u8*)GP(addr))[k]);
  fprintf(f,"%llu,%s,%u,%llu,%u,%d,%u,%u,%u,%llx,%llu,%d,%d,%u,%u,%llx,%llu,%s\n",(unsigned long long)plat_ns(),event,id,(unsigned long long)v->played,v->consumed,v->nq,vi[0xA],au32(vi+0xC),vi[0xB],(unsigned long long)addr,(unsigned long long)bytes,wb?ai32(wb+0x10):0,wb?ai32(wb+0x14):0,wb?wb[0x18]:0,wb?wb[0x19]:0,(unsigned long long)(wb?au64(wb+0x20):0),(unsigned long long)(wb?au64(wb+0x28):0),hex);fflush(f);
}
static void ahist_push(AVoice*v,const ABuffer*b){   /* keep the buffer's last samples for the next buffer's first taps */
  if(!b->pcm||!b->frames||!b->channels)return;u32 take=b->frames<4?b->frames:4;
  for(u32 ch=0;ch<AC;ch++){u32 c=ch<b->channels?ch:0;for(u32 k=0;k<4-take;k++)v->hist[ch][k]=v->hist[ch][k+take];
    for(u32 k=0;k<take;k++)v->hist[ch][4-take+k]=b->pcm[(size_t)(b->frames-take+k)*b->channels+c];}}
static void apop(AVoice*v){if(!v->nq)return;ahist_push(v,&v->q[0]);free(v->q[0].pcm);memmove(v->q,v->q+1,(v->nq-1)*sizeof(v->q[0]));v->nq--;v->consumed++;}
static void aclear(AVoice*v,int reset){while(v->nq)apop(v);v->position=0;v->played_fraction=0;if(reset){v->played=0;v->vol_ok=0;}memset(v->hist,0,sizeof v->hist);}
/* source sample k of channel ch, counted from the start of q[0]: earlier ones from hist, later ones from the queued
   buffers (a looping q[0] wraps). Past the end of what is queued: the last sample */
static float asrc_at(const AVoice*v,u32 ch,i64 k){
  if(k<0)return k>=-4?v->hist[ch][4+k]:v->hist[ch][0];
  float last=0;for(int i=0;i<v->nq;i++){const ABuffer*b=&v->q[i];if(!b->pcm||!b->frames)continue;u32 c=ch<b->channels?ch:0;
    if(i==0&&b->loop){k%=b->frames;return b->pcm[(size_t)k*b->channels+c];}
    if(k<b->frames)return b->pcm[(size_t)k*b->channels+c];
    last=b->pcm[(size_t)(b->frames-1)*b->channels+c];k-=b->frames;}
  return last;}
/* resampler: 8-tap Lanczos (a=4), 256 phases. Linear interpolation left images of 22 kHz voices (ADAM) above 11 kHz,
   heard as harsh distortion (MEASURED: -51.6 dB above 11 kHz while ADAM speaks vs -73 dB without). SWR_AUDIO_LINEAR=1 = old */
static float g_lz[257][8];static int g_lz_ok,g_lz_lin=-1;
static void alz_init(void){for(int ph=0;ph<=256;ph++){double f=ph/256.0,sum=0,w[8];
    for(int t=0;t<8;t++){double x=(t-3)-f;double s=fabs(x)<1e-9?1.0:sin(M_PI*x)/(M_PI*x),l=fabs(x)<1e-9?1.0:(fabs(x)<4?sin(M_PI*x/4)/(M_PI*x/4):0);w[t]=s*l;sum+=w[t];}
    for(int t=0;t<8;t++)g_lz[ph][t]=(float)(w[t]/sum);}g_lz_ok=1;}
/* DSP ADPCM: each 8-byte frame has one predictor/scale byte and 14 signed
   four-bit samples. Coefficients are signed Q11; histories are saturated PCM16. */
static i16 adpcm_sample(const u8*data,u32 sample,const i16*coef,i16*h1,i16*h2){
  u32 block=sample/14,sub=sample%14;u8 header=data[block*8];u32 predictor=header>>4;
  if(predictor>=8)return 0;
  u8 packed=data[block*8+1+sub/2];int nibble=(sub&1)?packed&15:packed>>4;if(nibble>=8)nibble-=16;
  i64 value=((i64)nibble*(1u<<(header&15))*2048+(i64)coef[predictor*2]*(*h1)+(i64)coef[predictor*2+1]*(*h2)+1024)>>11;
  if(value>32767)value=32767;if(value< -32768)value= -32768;*h2=*h1;*h1=(i16)value;return (i16)value;
}
static ABuffer adecode(AVoice*v,const u8*vi,const u8*wb,int slot){
  ABuffer b={0};u64 address=au64(wb),size=au64(wb+8);i32 start=ai32(wb+0x10),end=ai32(wb+0x14);
  u32 channels=au32(vi+0x18),format=vi[0xB];
  if(start<0||end<=start||end>8000000||!channels||channels>AC||!avalid(address,size))return b;
  u32 bytes=format==1?1:format==2?2:format==3?3:format==4||format==5?4:0;
  if(format==6){if(channels!=1||(u64)((end+13)/14)*8>size)return b;}
  else if(!bytes||(u64)end*channels*bytes>size)return b;
  b.frames=(u32)(end-start);b.channels=(u8)channels;b.loop=wb[0x18];b.eos=wb[0x19];b.slot=(u8)slot;
  b.pcm=malloc((size_t)b.frames*channels*sizeof(float));if(!b.pcm){b.frames=0;return b;}
  const u8*data=GP(address);
  if(format==6){i16 coef[16]={0};u64 ep=au64(vi+0x48),esz=au64(vi+0x50);
    if(esz<32||!avalid(ep,32)){free(b.pcm);b.pcm=NULL;b.frames=0;return b;}memcpy(coef,GP(ep),32);
    i16 h1=v->h1[0],h2=v->h2[0];u64 context=au64(wb+0x20),context_size=au64(wb+0x28);
    if(context_size>=6&&avalid(context,6)){h1=as16(GP(context)+2);h2=as16(GP(context)+4);}
    for(i32 n=0;n<end;n++){i16 sample=adpcm_sample(data,(u32)n,coef,&h1,&h2);if(n>=start)b.pcm[n-start]=sample/32768.0f;}
    v->h1[0]=h1;v->h2[0]=h2;
  }else for(u32 n=0;n<b.frames;n++)for(u32 ch=0;ch<channels;ch++){
    const u8*p=data+((size_t)n+start)*channels*bytes+ch*bytes;float sample=0;
    if(format==1)sample=(i8)*p/128.0f;
    else if(format==2)sample=as16(p)/32768.0f;
    else if(format==3){i32 a=(i32)((u32)p[0]|((u32)p[1]<<8)|((u32)p[2]<<16));if(a&0x800000)a-=0x1000000;sample=a/8388608.0f;}
    else if(format==4)sample=(float)(ai32(p)/2147483648.0);
    else if(format==5)sample=af32(p);
    b.pcm[n*channels+ch]=sample;
  }
  return b;
}
static void abiquad_trace(const u8*p){   /* SWR_AUDIO_BIQUAD_TRACE=1: each distinct coefficient set once, with its DC gain both ways */
  static int on=-1;static u64 seen[64];static int nseen;if(on<0)on=getenv("SWR_AUDIO_BIQUAD_TRACE")!=NULL;if(!on||nseen>=64)return;
  u64 key=0;memcpy(&key,p+2,8);key^=(u64)as16(p+10)<<48;for(int i=0;i<nseen;i++)if(seen[i]==key)return;seen[nseen++]=key;
  float b0=as16(p+2)/16384.f,b1=as16(p+4)/16384.f,b2=as16(p+6)/16384.f,a1=as16(p+8)/16384.f,a2=as16(p+10)/16384.f;
  LOG("audio biquad: b %.4f %.4f %.4f  a %.4f %.4f  DC gain %.3f (feedback added)\n",b0,b1,b2,a1,a2,(b0+b1+b2)/(1-a1-a2));}
static float abiquad(AVoice*v,const u8*vi,u32 channel,float value){
  for(int k=0;k<2;k++){const u8*p=vi+0x24+k*12;if(!p[0])continue;float*h=v->filter[channel][k];abiquad_trace(p);
    /* the audio renderer stores the feedback coefficients already negated: y = b0 x + b1 x1 + b2 x2 + a1 y1 + a2 y2
       (as Ryujinx's BiquadFilterHelper runs it). Subtracting them turned the game's underwater low-pass unstable:
       the output overflowed, the guard below zeroed it, and Samus was silent underwater instead of muffled */
    float y=(as16(p+2)*value+as16(p+4)*h[0]+as16(p+6)*h[1]+as16(p+8)*h[2]+as16(p+10)*h[3])/16384.0f;
    if(!isfinite(y))y=0;h[1]=h[0];h[0]=value;h[3]=h[2];h[2]=y;value=y;}return value;
}
#if !defined(_WIN32) || defined(__TINYC__)
int audio_device_gain(const char* name, float* gain){ (void)name; (void)gain; return 0; }   /* rumble_hd.c: not known here */
#endif
#ifndef SWR_AUDIO_TEST
#ifdef _WIN32
/* The game's chunks and the sound device run on different clocks, so an output queue slowly runs empty (a cut each time)
   or full (dropped chunks). As on Linux (aoutput below), the queue is held inside a band by one sample frame more or
   less per chunk (0.4%), and an empty one gets silence first: 40 ms, the middle of the 30-50 ms band, so the delay
   stays what a healthy PC had without it. SWR_AUDIO_RESERVE=N = chunks of silence, 0 = no silence and no band */
#define ABAND_LO 1440   /* 30 ms */
#define ABAND_HI 2400   /* 50 ms */
static int areserve(void){static int n=-1;if(n<0){const char*e=getenv("SWR_AUDIO_RESERVE");int v=e?atoi(e):8;n=v<0?0:v>16?16:v;}return n;}
static int aband(u32 queued){return !areserve()?AF:queued<ABAND_LO?AF+1:queued>ABAND_HI?AF-1:AF;}   /* frames to play of the next chunk */
#endif
#if defined(_WIN32) && !defined(__TINYC__)
/* WASAPI shared mode, the output when waveOut can't open one: waveOutOpen(WAVE_MAPPER) answered 2 (no device) on a
   laptop whose other programs played sound (GitHub issue #16). Pushed from aoutput, AF frames a call, at most
   100 ms queued: a chunk past that is dropped, as with waveOut's 32 buffers. Windows converts our 48 kHz stereo PCM16
   to the device's own format (AUTOCONVERTPCM). SWR_AUDIO_WASAPI=1 uses it first (tests) */
static const GUID swr_CLSID_MMDeviceEnumerator={0xBCDE0395,0xE52F,0x467C,{0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E}};
static const GUID swr_IID_IMMDeviceEnumerator={0xA95664D2,0x9614,0x4F35,{0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6}};
static const GUID swr_IID_IAudioClient={0x1CB9AD4C,0xDBFA,0x4C32,{0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2}};
static const GUID swr_IID_IAudioRenderClient={0xF294ACFC,0x3146,0x4483,{0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2}};
static IAudioClient* g_wclient; static IAudioRenderClient* g_wrender; static UINT32 g_wframes;
/* A WASAPI client stays on the device it was opened on. Windows says when its default output changes (headphones plugged
   in, another device picked in the settings): the outputs below are then opened again, on the new one. waveOut's
   WAVE_MAPPER and SDL3's default device follow by themselves. The callback comes on a thread of Windows' own and only counts */
static volatile LONG g_wdev_gen; static LONG g_wgen, g_w6gen;   /* changes so far; as each output's last open saw it */
static HRESULT STDMETHODCALLTYPE wn_query(IMMNotificationClient* c, REFIID id, void** o){
  static const GUID unk={0x00000000,0x0000,0x0000,{0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46}}, own={0x7991EEC9,0x7E89,0x4D85,{0x83,0x90,0x6C,0x70,0x3C,0xEC,0x60,0xC0}};
  if(memcmp(id,&unk,sizeof unk) && memcmp(id,&own,sizeof own)){ *o=NULL; return E_NOINTERFACE; } *o=c; return S_OK; }
static ULONG STDMETHODCALLTYPE wn_ref(IMMNotificationClient* c){ (void)c; return 1; }   /* never freed */
static HRESULT STDMETHODCALLTYPE wn_state(IMMNotificationClient* c, LPCWSTR id, DWORD s){ (void)c;(void)id;(void)s; return S_OK; }
static HRESULT STDMETHODCALLTYPE wn_device(IMMNotificationClient* c, LPCWSTR id){ (void)c;(void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE wn_default(IMMNotificationClient* c, EDataFlow flow, ERole role, LPCWSTR id){ (void)c;(void)id;
  if(flow==eRender && role==eConsole) InterlockedIncrement(&g_wdev_gen); return S_OK; }
static HRESULT STDMETHODCALLTYPE wn_prop(IMMNotificationClient* c, LPCWSTR id, const PROPERTYKEY k){ (void)c;(void)id;(void)k; return S_OK; }
static IMMNotificationClientVtbl g_wn_vt={wn_query,wn_ref,wn_ref,wn_state,wn_device,wn_device,wn_default,wn_prop}; static IMMNotificationClient g_wn={&g_wn_vt};
static void wasapi_follow(IMMDeviceEnumerator* en){ static int on;   /* once; the enumerator is kept, the calls stop with it */
  if(!on && SUCCEEDED(en->lpVtbl->RegisterEndpointNotificationCallback(en,&g_wn))){ on=1; en->lpVtbl->AddRef(en); } }
/* how loud a sound device named as SDL names it plays (its Windows name): 0 = muted, 1 = full, for channels 3 and 4 where
   it has them, with the game's own volume on it. For a DualSense's voice coils (rumble_hd.c). 1 = known */
int audio_device_gain(const char* name, float* gain){
  static const GUID epv={0x5CDF2C82,0x841E,0x4546,{0x97,0x22,0x0C,0xF7,0x40,0x78,0x22,0x9A}}, sm={0xBFA971F1,0x4D5E,0x40BB,{0x93,0x5E,0x96,0x70,0x39,0xBF,0xBE,0xE4}};
  static const PROPERTYKEY pk={{0xA45C254E,0xDF1C,0x4EFD,{0x80,0x20,0x67,0xD1,0x46,0xA8,0x50,0xE0}},14};   /* PKEY_Device_FriendlyName */
  IMMDeviceEnumerator* en=NULL; IMMDeviceCollection* c=NULL; UINT n=0; int ok=0; WCHAR w[256]; static int com;   /* one thread calls this */
  if(!MultiByteToWideChar(CP_UTF8,0,name,-1,w,256)) return 0;
  if(!com){ com=1; CoInitializeEx(NULL,COINIT_MULTITHREADED); }
  if(FAILED(CoCreateInstance(&swr_CLSID_MMDeviceEnumerator,NULL,CLSCTX_ALL,&swr_IID_IMMDeviceEnumerator,(void**)&en))) return 0;
  if(SUCCEEDED(en->lpVtbl->EnumAudioEndpoints(en,eRender,DEVICE_STATE_ACTIVE,&c))) c->lpVtbl->GetCount(c,&n);
  for(UINT i=0;i<n && !ok;i++){ IMMDevice* d=NULL; IPropertyStore* ps=NULL; PROPVARIANT v; memset(&v,0,sizeof v); int same=0;
    if(FAILED(c->lpVtbl->Item(c,i,&d))) continue;
    if(SUCCEEDED(d->lpVtbl->OpenPropertyStore(d,STGM_READ,&ps))){ if(SUCCEEDED(ps->lpVtbl->GetValue(ps,&pk,&v)) && v.vt==VT_LPWSTR) same=!wcscmp(v.pwszVal,w); PropVariantClear(&v); ps->lpVtbl->Release(ps); }
    IAudioEndpointVolume* ev=NULL; IAudioSessionManager* mg=NULL; ISimpleAudioVolume* sv=NULL;
    if(same && SUCCEEDED(d->lpVtbl->Activate(d,&epv,CLSCTX_ALL,NULL,(void**)&ev))){
      BOOL m=FALSE; float db=0, x; UINT ch=0; ev->lpVtbl->GetMute(ev,&m); ev->lpVtbl->GetMasterVolumeLevel(ev,&db); ev->lpVtbl->GetChannelCount(ev,&ch);
      if(ch>=4){ float a=db, b=db; ev->lpVtbl->GetChannelVolumeLevel(ev,2,&a); ev->lpVtbl->GetChannelVolumeLevel(ev,3,&b); db= a>b? a : b; }
      *gain= m? 0 : powf(10,(db>0? 0 : db)/20); ok=1; ev->lpVtbl->Release(ev);
      if(SUCCEEDED(d->lpVtbl->Activate(d,&sm,CLSCTX_ALL,NULL,(void**)&mg))){
        if(SUCCEEDED(mg->lpVtbl->GetSimpleAudioVolume(mg,NULL,0,&sv))){ m=FALSE; if(SUCCEEDED(sv->lpVtbl->GetMute(sv,&m)) && m) *gain=0; if(SUCCEEDED(sv->lpVtbl->GetMasterVolume(sv,&x))) *gain*=x; sv->lpVtbl->Release(sv); }
        mg->lpVtbl->Release(mg); } }
    d->lpVtbl->Release(d); }
  if(c) c->lpVtbl->Release(c);
  en->lpVtbl->Release(en); return ok; }
static void wasapi_close(void){
  if(g_wclient) g_wclient->lpVtbl->Stop(g_wclient);
  if(g_wrender){ g_wrender->lpVtbl->Release(g_wrender); g_wrender=NULL; }
  if(g_wclient){ g_wclient->lpVtbl->Release(g_wclient); g_wclient=NULL; } }
static int wasapi_open(void){
  IMMDeviceEnumerator* en=NULL; IMMDevice* dev=NULL; HRESULT hr;
  CoInitializeEx(NULL,COINIT_MULTITHREADED);   /* this thread's; S_FALSE / RPC_E_CHANGED_MODE when it already was */
  hr=CoCreateInstance(&swr_CLSID_MMDeviceEnumerator,NULL,CLSCTX_ALL,&swr_IID_IMMDeviceEnumerator,(void**)&en);
  if(FAILED(hr)){ WARN("audio: WASAPI not available (%08lx)\n",(unsigned long)hr); return 0; }
  wasapi_follow(en); g_wgen=g_wdev_gen;   /* before the device is asked for: a change from here on counts */
  hr=en->lpVtbl->GetDefaultAudioEndpoint(en,eRender,eConsole,&dev); en->lpVtbl->Release(en);
  if(FAILED(hr)){ WARN("audio: WASAPI found no default output device (%08lx)\n",(unsigned long)hr); return 0; }
  hr=dev->lpVtbl->Activate(dev,&swr_IID_IAudioClient,CLSCTX_ALL,NULL,(void**)&g_wclient); dev->lpVtbl->Release(dev);
  if(FAILED(hr)){ WARN("audio: WASAPI could not use the output device (%08lx)\n",(unsigned long)hr); g_wclient=NULL; return 0; }
  WAVEFORMATEX f={0}; f.wFormatTag=WAVE_FORMAT_PCM; f.nChannels=2; f.nSamplesPerSec=48000; f.wBitsPerSample=16; f.nBlockAlign=4; f.nAvgBytesPerSec=192000;
  hr=g_wclient->lpVtbl->Initialize(g_wclient,AUDCLNT_SHAREMODE_SHARED,0x80000000u|0x08000000u /* AUTOCONVERTPCM, SRC_DEFAULT_QUALITY */,1000000 /* 100 ms */,0,&f,NULL);
  if(SUCCEEDED(hr)) hr=g_wclient->lpVtbl->GetBufferSize(g_wclient,&g_wframes);
  if(SUCCEEDED(hr)) hr=g_wclient->lpVtbl->GetService(g_wclient,&swr_IID_IAudioRenderClient,(void**)&g_wrender);
  if(SUCCEEDED(hr)) hr=g_wclient->lpVtbl->Start(g_wclient);
  if(FAILED(hr)){ WARN("audio: WASAPI output could not start (%08lx)\n",(unsigned long)hr); wasapi_close(); return 0; }
  LOG("audio: Windows output opened through WASAPI, stereo PCM16 at 48000 Hz (%u frames buffered at most)\n",(unsigned)g_wframes);
  return 1; }
/* one chunk of ch channels into a client with `pad` of `cap` frames queued (silence first when it is empty) */
static HRESULT wasapi_put(IAudioRenderClient* rc, UINT32 cap, UINT32 pad, const i16* pcm, int ch){
  BYTE* d=NULL; HRESULT hr; UINT32 quiet=(UINT32)areserve()*AF, n=(UINT32)aband(pad); size_t fb=(size_t)ch*2;
  if(!pad && quiet && quiet+n<=cap){
    hr=rc->lpVtbl->GetBuffer(rc,quiet,&d); if(SUCCEEDED(hr)) hr=rc->lpVtbl->ReleaseBuffer(rc,quiet,AUDCLNT_BUFFERFLAGS_SILENT);
    if(FAILED(hr)) return hr; }
  hr=rc->lpVtbl->GetBuffer(rc,n,&d); if(FAILED(hr)) return hr;
  memcpy(d,pcm,(n<AF? n : AF)*fb); if(n>AF) memcpy(d+AF*fb,pcm+(AF-1)*ch,fb);   /* one frame more: the last one again */
  return rc->lpVtbl->ReleaseBuffer(rc,n,0); }
/* one chunk: 1 written, 0 no room (dropped), -1 the device went away (unplugged, disabled): closed, to be opened again */
static int wasapi_write(const i16* pcm){
  UINT32 pad=0; HRESULT hr=g_wclient->lpVtbl->GetCurrentPadding(g_wclient,&pad);
  if(SUCCEEDED(hr)) g_aout_queued=(int)pad;
  if(SUCCEEDED(hr) && g_wframes-pad<AF) return 0;
  if(SUCCEEDED(hr)) hr=wasapi_put(g_wrender,g_wframes,pad,pcm,2);
  if(FAILED(hr)){ WARN("audio: WASAPI output lost (%08lx), trying again in a few seconds\n",(unsigned long)hr); wasapi_close(); return -1; }
  return 1; }
/* audio_channels=5.1 (GitHub issue #28): the game mixes into a six-channel device sink (FL FR C LFE RL RR) whatever
   the output; the stereo path plays FL/FR only. This sends all six to the default device through a second WASAPI shared
   client (WAVEFORMATEXTENSIBLE, KSAUDIO_SPEAKER_5POINT1, AUTOCONVERTPCM: Windows downmixes for a stereo device).
   Same chunking and 100 ms cap as the stereo WASAPI path. Returns 0 when it can't play (not 5.1, it would not open):
   the caller then uses the stereo output. Tried again every 3 s after a failure. */
static IAudioClient* g_w6client; static IAudioRenderClient* g_w6render; static UINT32 g_w6frames;
static void wasapi6_close(void){
  if(g_w6client) g_w6client->lpVtbl->Stop(g_w6client);
  if(g_w6render){ g_w6render->lpVtbl->Release(g_w6render); g_w6render=NULL; }
  if(g_w6client){ g_w6client->lpVtbl->Release(g_w6client); g_w6client=NULL; } }
static int wasapi6_open(void){
  IMMDeviceEnumerator* en=NULL; IMMDevice* dev=NULL; HRESULT hr;
  CoInitializeEx(NULL,COINIT_MULTITHREADED);
  hr=CoCreateInstance(&swr_CLSID_MMDeviceEnumerator,NULL,CLSCTX_ALL,&swr_IID_IMMDeviceEnumerator,(void**)&en);
  if(FAILED(hr)) return 0;
  wasapi_follow(en); g_w6gen=g_wdev_gen;
  hr=en->lpVtbl->GetDefaultAudioEndpoint(en,eRender,eConsole,&dev); en->lpVtbl->Release(en);
  if(FAILED(hr)) return 0;
  hr=dev->lpVtbl->Activate(dev,&swr_IID_IAudioClient,CLSCTX_ALL,NULL,(void**)&g_w6client); dev->lpVtbl->Release(dev);
  if(FAILED(hr)){ g_w6client=NULL; return 0; }
  static const GUID pcm_sub={0x00000001,0x0000,0x0010,{0x80,0x00,0x00,0xAA,0x00,0x38,0x9B,0x71}};   /* KSDATAFORMAT_SUBTYPE_PCM */
  WAVEFORMATEXTENSIBLE f; memset(&f,0,sizeof f);
  f.Format.wFormatTag=WAVE_FORMAT_EXTENSIBLE; f.Format.nChannels=6; f.Format.nSamplesPerSec=48000; f.Format.wBitsPerSample=16;
  f.Format.nBlockAlign=12; f.Format.nAvgBytesPerSec=48000*12; f.Format.cbSize=22;
  f.Samples.wValidBitsPerSample=16; f.dwChannelMask=0x3F /* FL FR FC LFE BL BR */; f.SubFormat=pcm_sub;
  hr=g_w6client->lpVtbl->Initialize(g_w6client,AUDCLNT_SHAREMODE_SHARED,0x80000000u|0x08000000u,1000000,0,(WAVEFORMATEX*)&f,NULL);
  if(SUCCEEDED(hr)) hr=g_w6client->lpVtbl->GetBufferSize(g_w6client,&g_w6frames);
  if(SUCCEEDED(hr)) hr=g_w6client->lpVtbl->GetService(g_w6client,&swr_IID_IAudioRenderClient,(void**)&g_w6render);
  if(SUCCEEDED(hr)) hr=g_w6client->lpVtbl->Start(g_w6client);
  if(FAILED(hr)){ WARN("audio: 5.1 output could not start (%08lx): stereo instead\n",(unsigned long)hr); wasapi6_close(); return 0; }
  LOG("audio: 5.1 output opened through WASAPI, six channels PCM16 at 48000 Hz (%u frames buffered at most)\n",(unsigned)g_w6frames);
  return 1; }
static int aoutput6(const i16* pcm6){
  static int failed; static u64 retry_ns, writes, dropped; static SRWLOCK lock=SRWLOCK_INIT;
  if(!g_opt_audio_51 || getenv("SWR_MUTE_AUDIO")) return 0;
  AcquireSRWLockExclusive(&lock);
  if(g_w6gen!=g_wdev_gen){ g_w6gen=g_wdev_gen; failed=0;   /* the default output changed: at once onto the new one */
    if(g_w6client){ LOG("audio: Windows' default output changed: 5.1 output opened again\n"); wasapi6_close(); } }
  if(!g_w6client && (!failed || plat_ns()-retry_ns>3000000000ull)){ retry_ns=plat_ns(); failed= !wasapi6_open(); }
  int ok=0;
  if(g_w6client){
    UINT32 pad=0; HRESULT hr=g_w6client->lpVtbl->GetCurrentPadding(g_w6client,&pad);
    if(SUCCEEDED(hr)) g_aout_queued=(int)pad;
    if(SUCCEEDED(hr) && g_w6frames-pad<AF){ dropped++; ok=1; }   /* full: this chunk is dropped, as on the stereo path */
    else{
      if(SUCCEEDED(hr)) hr=wasapi_put(g_w6render,g_w6frames,pad,pcm6,6);
      if(FAILED(hr)){ WARN("audio: 5.1 output lost (%08lx), trying again in a few seconds\n",(unsigned long)hr); wasapi6_close(); failed=1; }
      else{ writes++; ok=1; if(writes%2000==0) LOG("audio: %llu 5.1 chunks queued, %llu overflow drops\n",(unsigned long long)writes,(unsigned long long)dropped); } } }
  ReleaseSRWLockExclusive(&lock);
  return ok; }
#endif
/* the output devices the old waveOut interface sees, in the log when it couldn't open one */
#ifdef _WIN32
static void waveout_devices(void){
  UINT n=waveOutGetNumDevs(); LOG("audio: waveOut sees %u output device(s)\n",n);
  for(UINT i=0;i<n && i<8;i++){ WAVEOUTCAPSA caps; if(waveOutGetDevCapsA(i,&caps,sizeof caps)==MMSYSERR_NOERROR) LOG("audio:   %u: %s, %u channel(s)\n",i,caps.szPname,caps.wChannels); } }
/* n frames of a chunk (AF-1, AF or AF+1: the last frame twice) into a free, prepared buffer; pcm NULL = a chunk of silence */
static MMRESULT waveout_put(HWAVEOUT dev,WAVEHDR*h,const i16*pcm,int n){
  i16*d=(i16*)h->lpData; if(pcm){memcpy(d,pcm,AF*4);d[AF*2]=pcm[AF*2-2];d[AF*2+1]=pcm[AF*2-1];}else memset(d,0,(AF+1)*4);
  h->dwBufferLength=(DWORD)n*4;return waveOutWrite(dev,h,sizeof(WAVEHDR));}
#endif
static void aoutput(const i16*pcm){
#ifdef _WIN32
  enum {NB=32};static HWAVEOUT device;static WAVEHDR headers[NB];static i16 samples[NB][(AF+1)*2];static u8 busy[NB];
  static int attempted;static u64 writes,dropped,retry_ns;static SRWLOCK lock=SRWLOCK_INIT;static int use_wasapi;
  static int trace_checked;static FILE*trace;static u64 previous_ns;
  static int played;static u64 last_ns,stalled;   /* a buffer finished since the device was opened; time without one */
  if(!trace_checked){trace_checked=1;const char*path=getenv("SWR_TEST_AUDIO_STATS");if(path&&*path){trace=fopen(path,"w");if(trace)fprintf(trace,"ns,guest_frame,dt_ms,writes,drops,queued,clipped,silent,potential_empty\n");}}
  AcquireSRWLockExclusive(&lock);
#if !defined(__TINYC__)
  if(!device && g_wgen!=g_wdev_gen){ g_wgen=g_wdev_gen; retry_ns=0;   /* the default output changed: at once onto the new one */
    if(use_wasapi){ LOG("audio: Windows' default output changed: opened again\n"); wasapi_close(); use_wasapi=0; } }
#endif
  /* waveOut first, then WASAPI; with neither, tried again every 3 s (a headset that connects late, a device that comes
     back), and the log says so once */
  if(!device && !use_wasapi && (!attempted || plat_ns()-retry_ns>3000000000ull) && !getenv("SWR_MUTE_AUDIO")){
    int first=!attempted; attempted=1; retry_ns=plat_ns();
    MMRESULT result=MMSYSERR_ERROR;
    if(!getenv("SWR_AUDIO_WASAPI")){
      WAVEFORMATEX format={0};format.wFormatTag=WAVE_FORMAT_PCM;format.nChannels=2;format.nSamplesPerSec=48000;format.wBitsPerSample=16;format.nBlockAlign=4;format.nAvgBytesPerSec=192000;
      result=waveOutOpen(&device,WAVE_MAPPER,&format,0,0,CALLBACK_NULL);
      if(result!=MMSYSERR_NOERROR){device=NULL;if(first){WARN("audio: waveOutOpen failed (%u)\n",result);waveout_devices();}}
      else{for(int k=0;k<NB;k++){headers[k].lpData=(LPSTR)samples[k];headers[k].dwBufferLength=sizeof samples[k];headers[k].dwFlags=0;busy[k]=0;waveOutPrepareHeader(device,&headers[k],sizeof(WAVEHDR));}
        played=0;stalled=0;
        LOG("audio: Windows output opened, stereo PCM16 at 48000 Hz\n");}}
#if !defined(__TINYC__)
    if(!device && wasapi_open()) use_wasapi=1;
#endif
    if(!device && !use_wasapi && first) WARN("audio: no sound output could be opened; trying again every 3 seconds\n");}
#if !defined(__TINYC__)
  if(use_wasapi){ int w=wasapi_write(pcm); if(w>0) writes++; else if(w==0) dropped++; else use_wasapi=0;
    if(writes&&writes%2000==0&&w>0)LOG("audio: %llu chunks queued, %llu overflow drops\n",(unsigned long long)writes,(unsigned long long)dropped); }
#endif
  if(device){int slot=-1,queued=0,done=0;u32 frames=0;for(int k=0;k<NB;k++){if(busy[k]&&(headers[k].dwFlags&WHDR_DONE)){busy[k]=0;done=1;}if(!busy[k]&&slot<0)slot=k;if(busy[k]){queued++;frames+=headers[k].dwBufferLength/4;}}
    int potential_empty=queued==0&&writes>0; g_aout_queued=(int)frames;
    MMRESULT result=MMSYSERR_NOERROR;
    if(!queued)for(int k=0;k<areserve()&&result==MMSYSERR_NOERROR;k++){result=waveout_put(device,&headers[k],NULL,AF);if(result==MMSYSERR_NOERROR){busy[k]=1;slot=k+1;}}   /* empty: all NB buffers are free */
    if(result!=MMSYSERR_NOERROR){}
    else if(slot>=0){result=waveout_put(device,&headers[slot],pcm,aband(frames));if(result==MMSYSERR_NOERROR){busy[slot]=1;writes++;}}else dropped++;
    /* The device went away (unplugged, disabled, its driver reset): a write fails, or nothing finishes any more. Closed,
       and opened again by the 3 s retry above. The time without a finished buffer counts at most 20 ms per chunk, so a
       PC that slept or a stopped process isn't a lost device; a device that has played nothing yet gets 5 s (Bluetooth) */
    {u64 now=plat_ns(),gap=now-last_ns;last_ns=now;if(done)played=1;if(done||!queued)stalled=0;else stalled+=gap>20000000ull?20000000ull:gap;
      int silent=stalled>(played?1000000000ull:5000000000ull);
      if(result!=MMSYSERR_NOERROR||silent){
        if(silent)WARN("audio: the output device stopped taking sound; opening it again in a few seconds\n");
        else WARN("audio: waveOutWrite failed (%u); opening the output again in a few seconds\n",result);
        waveOutReset(device);for(int k=0;k<NB;k++){waveOutUnprepareHeader(device,&headers[k],sizeof(WAVEHDR));busy[k]=0;}
        waveOutClose(device);device=NULL;retry_ns=plat_ns();}}
    if(trace){u64 now=plat_ns();u32 clipped=0,silent=0;for(u32 n=0;n<AF*2;n++){if(pcm[n]==32767||pcm[n]==-32768)clipped++;if(pcm[n]==0)silent++;}
      fprintf(trace,"%llu,%d,%.6f,%llu,%llu,%d,%u,%u,%d\n",(unsigned long long)now,g_frames,previous_ns?(now-previous_ns)/1e6:0,(unsigned long long)writes,(unsigned long long)dropped,queued,clipped,silent,potential_empty);previous_ns=now;if(writes%200==0)fflush(trace);}
    if(writes&&writes%2000==0)LOG("audio: %llu chunks queued, %llu overflow drops\n",(unsigned long long)writes,(unsigned long long)dropped);
  }
  ReleaseSRWLockExclusive(&lock);
#elif !defined(__ANDROID__)
  /* Linux / Steam Deck: an SDL3 audio stream (PipeWire, PulseAudio or ALSA, whichever the system has), loaded at run
     time like the controllers (backend_linux.c). Same format and the same cap as the Windows path: 32 chunks of
     5 ms queued at most, a chunk past that is dropped rather than letting latency grow. The queue has no reserve of
     its own: chunks arrive every 5 ms, PipeWire takes them in larger periods, and whatever it finds short it fills
     with silence. So at the start and whenever the queue ran dry it gets 40 ms of silence first, and from then on it
     rides out late chunks (SWR_AUDIO_RESERVE=N chunks, 0 = none) */
  typedef struct { int format, channels, freq; } SdlSpec;   /* SDL_AudioSpec (SDL3) */
  static int attempted, reserve=8; static void* dev; static u32 minq=~0u; static u64 writes, dropped, dry, maxgap;
  static bool (*init_sub)(u32); static void* (*open_dev)(u32,const SdlSpec*,void*,void*); static bool (*resume_dev)(void*);
  static bool (*queue)(void*,const void*,int); static int (*queued)(void*); static bool (*set_hint)(const char*,const char*);
  static int can, sub; static u64 retry_ns;   /* SDL's audio functions found; its audio part started */
  if(!attempted){ attempted=1;
    { const char* e=getenv("SWR_AUDIO_RESERVE"); if(e) reserve=atoi(e); if(reserve<0) reserve=0; if(reserve>24) reserve=24; }
    if(!getenv("SWR_MUTE_AUDIO")){
      if(sdl3_load()){ *(void**)&init_sub=sdl3_sym("SDL_InitSubSystem"); *(void**)&open_dev=sdl3_sym("SDL_OpenAudioDeviceStream");
        *(void**)&resume_dev=sdl3_sym("SDL_ResumeAudioStreamDevice"); *(void**)&queue=sdl3_sym("SDL_PutAudioStreamData");
        *(void**)&queued=sdl3_sym("SDL_GetAudioStreamQueued"); *(void**)&set_hint=sdl3_sym("SDL_SetHint"); }
      can= init_sub && open_dev && resume_dev && queue && queued && set_hint;
      if(!can) WARN("audio: no sound (SDL3 not found or too old)\n"); } }
  /* no output device (a sound server that starts late, nothing plugged in): tried again every 3 s, as on Windows */
  if(!dev && can && (!retry_ns || plat_ns()-retry_ns>3000000000ull)){ int first=!retry_ns; retry_ns=plat_ns();
        char fr[16]; snprintf(fr,sizeof fr,"%d",AF); set_hint("SDL_AUDIO_DEVICE_SAMPLE_FRAMES",fr);   /* one chunk per period, as before */
        SdlSpec want={0x8010,2,48000};   /* SDL_AUDIO_S16LE, stereo */
        if(!sub) sub=init_sub(0x10);
        if(sub) dev=open_dev(0xFFFFFFFFu,&want,NULL,NULL);   /* SDL_INIT_AUDIO, SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK */
        if(dev){ resume_dev(dev); LOG("audio: SDL3 output opened, stereo PCM16 at 48000 Hz\n"); }
        else if(first){ const char* (*err)(void)=(const char*(*)(void))sdl3_sym("SDL_GetError"); WARN("audio: SDL3 could not open an output device (%s); trying again every 3 seconds\n",err? err() : "?"); } }
  if(dev){
    int qn=queued(dev); u32 q= qn>0? (u32)qn : 0;
    { static u64 last; u64 now=plat_ns(); if(last && now-last>maxgap) maxgap=now-last; last=now; if(writes && q<minq) minq=q; }
    if(!q){ static const i16 quiet[AF*2]; if(writes) dry++; for(int k=0;k<reserve;k++) queue(dev,quiet,AF*4); }
    /* the game's chunks and the sound device run on different clocks: the Deck's device takes a little more than the game makes (MEASURED: the queue fell
       from 90 ms to empty in 60 s with chunks on time, a cut each time; the owner's save-room stutter). So the queue is held between 40 and 120 ms by one
       sample frame more or less in a chunk, 0.4% for as long as it takes, which isn't heard. SWR_AUDIO_RESERVE=0 = old */
    if(q < 32u*AF*4u){ u32 lo=40u*192u, hi=120u*192u, bytes=AF*4; static i16 st[(AF+1)*2];
      if(reserve && q<lo){ memcpy(st,pcm,AF*4); st[AF*2]=pcm[AF*2-2]; st[AF*2+1]=pcm[AF*2-1]; if(queue(dev,st,(AF+1)*4)) writes++; }
      else { if(reserve && q>hi) bytes=(AF-1)*4; if(queue(dev,pcm,(int)bytes)) writes++; } } else dropped++;
    if(writes && writes%2000==0){ LOG("audio: %llu chunks queued, %llu overflow drops, ran dry %llu times; last 10 s: queue never under %.1f ms, longest gap between chunks %.1f ms\n",(unsigned long long)writes,(unsigned long long)dropped,(unsigned long long)dry,minq/192.0,maxgap/1e6); minq=~0u; maxgap=0; } }
#else
  (void)pcm;
#endif
}
#else
static void aoutput(const i16*pcm);
#endif
static void acapture(const i16*pcm){
  static int checked;static FILE*f;static u32 bytes;static u32 limit=48000*4*12;
  if(!checked){checked=1;const char*seconds=getenv("SWR_DUMP_AUDIO_SECONDS");if(seconds){int n=atoi(seconds);if(n>0&&n<=900)limit=48000*4*(u32)n;}const char*path=getenv("SWR_DUMP_AUDIO");if(path&&*path){f=fopen(path,"wb+");if(f){u8 header[44]={0};fwrite(header,1,44,f);}}}
  if(f&&bytes<limit){fwrite(pcm,1,AF*4,f);bytes+=AF*4;u8 h[44]={0};memcpy(h,"RIFF",4);u32 n=bytes+36;memcpy(h+4,&n,4);memcpy(h+8,"WAVEfmt ",8);n=16;memcpy(h+16,&n,4);h[20]=1;h[22]=2;n=48000;memcpy(h+24,&n,4);n=192000;memcpy(h+28,&n,4);h[32]=4;h[34]=16;memcpy(h+36,"data",4);memcpy(h+40,&bytes,4);fseek(f,0,SEEK_SET);fwrite(h,1,44,f);fseek(f,0,SEEK_END);fflush(f);if(bytes>=limit){fclose(f);f=NULL;}}
}
static void ar3_clear(struct AR3d*s);
static void aroutes(ARenderer*r,const u32*ih,const u8*input,u64 size){
  u64 off=64ull+ih[1]+ih[2];if(off+ih[4]>size)return;
  for(u32 i=0;i<ih[4]/0x70;i++){const u8*p=input+off+i*0x70;u32 id=au32(p);if(id<AR){memcpy(r->resources[id],p,0x70);r->resource_valid[id]=1;}}
  {u64 eo=off+ih[4]+(u64)ih[3];u32 n=ih[5]/0xC0;if(n>AE)n=AE;if(eo+(u64)n*0xC0<=size){r->effect_count=n;
    for(u32 i=0;i<n;i++){const u8*e=input+eo+i*0xC0;AEffect*f=&r->effect[i];if(f->type!=e[0]||(e[1]&&!f->is_new)){if(f->rv)memset(f->rv,0,sizeof *f->rv);if(f->r3)ar3_clear(f->r3);}   /* another effect: no echo of the last one (once, however long the flag stays) */
      f->type=e[0];f->is_new=e[1];f->enabled=e[2];f->mix=au32(e+4);memcpy(f->param,e+0x20,0xA0);}}}
  off+=ih[4]+(u64)ih[3]+ih[5]+ih[9];if(off+ih[6]>size)return;
  u32 count=ih[6]/0x930;const u8*p=input+off;
  if(ih[6]>=0x20&&(ih[6]-0x20)%0x930==0){count=au32(p+4);if(count>(ih[6]-0x20)/0x930)return;p+=0x20;}
  for(u32 i=0;i<count;i++,p+=0x930){u32 id=au32(p+0x10);if(id>=AM)continue;AMix*m=&r->mix[id];m->valid=1;m->used=p[0xC];m->count=au32(p+8);if(m->count>24)m->count=24;m->volume=af32(p);m->dest=au32(p+0x924);memcpy(m->matrix,p+0x24,sizeof m->matrix);}
  off+=ih[6];if(off+ih[7]>size)return;
  for(u32 i=0;i<ih[7]/0x140;i++){p=input+off+i*0x140;if(p[0]==1&&p[1]){u32 count=au32(p+0x120);if(count>AC)count=AC;r->sink_count=count;memcpy(r->sink_inputs,p+0x124,count);
    const float defaults[4]={1.f,.707f,.251f,.707f};
    for(int k=0;k<4;k++)r->downmix[k]=p[0x12B]?af32(p+0x12C+k*4):defaults[k];}}
}
/* Device sink channel order: FL, FR, center, LFE, rear L, rear R.
   Coefficients come from the audren device-sink ABI (or standard defaults).
   Keep source buffers untouched; other sinks/mixes may still reference them. */
static float astereo_sample(const ARenderer*r,int n,int ch,float volume){
  extern int g_opt_audio_surround_downmix;
  if(g_opt_audio_surround_downmix&&r->sink_count==6){
    const int inputs[4]={ch,2,3,4+ch};float sum=0;
    for(int k=0;k<4;k++){u32 source=r->sink_inputs[inputs[k]];
      if(source<24)sum+=r->samples[(size_t)source*AF+n]*r->downmix[k];}
    return sum*volume;
  }
  u32 source=r->sink_count?r->sink_inputs[ch<r->sink_count?ch:0]:(u32)ch;
  if(source>=24)source=ch;
  return r->samples[(size_t)source*AF+n]*volume;
}
static float amb(float mb){return powf(10.f,mb/2000.f);}   /* millibels to linear gain */
static void areverb_setup(AReverb*v,const u8*q){
  if(!memcmp(v->key,q,0x48))return;memcpy(v->key,q,0x48);
  const float fs=48000.f;float room_hf=af32(q+0x18),ref_hf=af32(q+0x1C),decay=af32(q+0x20),hf_ratio=af32(q+0x24);
  float refl_delay=af32(q+0x38),rev_delay=af32(q+0x3C),diffusion=af32(q+0x34),density=af32(q+0x40);
  if(!(ref_hf>20.f&&ref_hf<20000.f))ref_hf=5000.f;if(!(decay>=0.1f&&decay<=20.f))decay=decay<0.1f?0.1f:20.f;
  if(!(hf_ratio>=0.1f&&hf_ratio<=2.f))hf_ratio=hf_ratio<0.1f?0.1f:2.f;
  if(!(refl_delay>=0&&refl_delay<=0.3f))refl_delay=refl_delay<0?0:0.3f;if(!(rev_delay>=0&&rev_delay<=0.1f))rev_delay=rev_delay<0?0:0.1f;
  if(!(diffusion>=0&&diffusion<=100.f))diffusion=100.f;if(!(density>=0&&density<=100.f))density=100.f;
  v->room=amb(af32(q+0x28));v->hf=amb(room_hf);if(v->hf>1)v->hf=1;v->refl=amb(af32(q+0x2C));v->rev=amb(af32(q+0x30));
  v->dry=af32(q+0x44);if(!(v->dry>=0&&v->dry<=1))v->dry=v->dry>1?1:0;
  float w=2.f*3.14159265f*ref_hf/fs;v->inlp_c=1.f-expf(-w);   /* one-pole split at the reference frequency */
  v->refl_d=(u32)(refl_delay*fs);v->rev_d=v->refl_d+(u32)(rev_delay*fs);
  static const u32 base[4]={1433,1601,1867,2053};float scale=0.6f+0.4f*density/100.f;
  for(int k=0;k<4;k++){v->len[k]=(u32)(base[k]*scale);
    float t=(float)v->len[k]/fs;v->g[k]=powf(10.f,-3.f*t/decay);
    /* HF damping: a one-pole low-pass whose gain at the reference frequency gives the HF decay time decay*hf_ratio */
    float ghf=powf(10.f,-3.f*t/(decay*(hf_ratio<1.f?hf_ratio:1.f))),want=ghf/v->g[k],a=0;
    if(want<0.999f){float lo=0,hi=0.999f;for(int it=0;it<40;it++){float m=(lo+hi)*0.5f,mag=(1-m)/sqrtf(1-2*m*cosf(w)+m*m);if(mag>want)lo=m;else hi=m;}a=(lo+hi)*0.5f;}
    v->damp[k]=a;}
  v->diff=0.6f*diffusion/100.f;v->ap_len[0]=(u32)(142*scale)+1;v->ap_len[1]=(u32)(379*scale)+1;
}
static void areverb(AReverb*v,float*const*io,int nch,int lfe){
  static const u32 taps[4]={0,211,523,877};static const float tapg[4]={0.5f,0.4f,0.3f,0.25f};
  for(int n=0;n<AF;n++){float x=0;int used=0;for(int c=0;c<nch;c++)if(io[c]&&c!=lfe){x+=io[c][n];used++;}if(used)x/=(float)used;
    v->inlp+=(x-v->inlp)*v->inlp_c;x=(v->inlp+(x-v->inlp)*v->hf)*v->room;
    u32 p=v->pos;v->pre[p&(RV_PRE-1)]=x;
    float early=0;for(int t=0;t<4;t++)early+=v->pre[(p-v->refl_d-taps[t])&(RV_PRE-1)]*tapg[t];early*=v->refl;
    float u=v->pre[(p-v->rev_d)&(RV_PRE-1)];
    for(int a=0;a<2;a++){float d=v->ap[a][(p-v->ap_len[a])&(RV_AP-1)],y=d-v->diff*u;v->ap[a][p&(RV_AP-1)]=u+v->diff*y;u=y;}
    float o[4],sum=0;for(int k=0;k<4;k++){o[k]=v->line[k][(p-v->len[k])&(RV_LINE-1)];v->lp[k]=o[k]+(v->lp[k]-o[k])*v->damp[k];o[k]=v->lp[k];sum+=o[k];}
    for(int k=0;k<4;k++){float f=(o[k]-0.5f*sum)*v->g[k]+u;if(!isfinite(f))f=0;v->line[k][p&(RV_LINE-1)]=f;}   /* Householder feedback */
    float late=v->rev*0.5f,wl=early+(o[0]+o[2])*late,wr=early+(o[1]+o[3])*late;v->pos=p+1;
    float wet[6]={wl,wr,0.5f*(wl+wr),0,early+(o[0]-o[3])*late,early+(o[1]-o[2])*late};
    if(nch==1)wet[0]=0.5f*(wl+wr);
    for(int c=0;c<nch;c++)if(io[c])io[c][n]=io[c][n]*v->dry+(c==lfe?0:wet[c<6?c:0]);}
}
/* effects of one mix, run after its voices and child mixes are summed and before it is routed on. Only I3DL2 reverb
   is modelled; a disabled in-place effect is a bypass, as on the console */
/* I3DL2 reverb as the console's audio DSP runs it: a C port of Ryujinx's Reverb3dCommand / Reverb3dState
   (MIT License, Copyright (c) Ryujinx Team and Contributors; see licenses). Dread runs it in place on the dialogue bus
   (buffers 6-11 of submix 1) with a dry gain of 0.25, so ADAM's voice is mostly this effect's wet signal. The earlier
   approximation (4 early taps, input averaged over the channels) made that wet signal much quieter and duller than the
   console's (20 early taps, input summed): ADAM was buried under the background (#34) and sounded off (#36).
   SWR_AUDIO_OLD_REVERB=1 = the approximation */
typedef struct {float*b;u32 max,cnt,cur,last;float sr;} R3Line;
static void r3_init(R3Line*l,float srk,float tmax){l->sr=srk;l->max=(u32)lroundf(srk*tmax);l->b=calloc(l->max+1,sizeof(float));l->cur=0;l->last=0;l->cnt=0;}
static void r3_cfg(R3Line*l,u32 n){if(l->max>=n){l->cnt=n;l->last=(l->cur+n)%(l->max+1);}}
static void r3_set(R3Line*l,float t){r3_cfg(l,(u32)lroundf(l->sr*t));}
static float r3_read(const R3Line*l){return l->b?l->b[l->cur]:0;}
static float r3_upd(R3Line*l,float v){if(!l->b)return 0;if(!isfinite(v))v=0;l->b[l->last++]=v;float o=l->b[l->cur];l->cur++;if(l->cur>=l->max)l->cur=0;if(l->last>=l->max)l->last=0;return o;}
static float r3_tap(const R3Line*l,u32 idx,int off){if(!l->b)return 0;int t=(int)l->last-((int)idx+off);if(t<0)t+=(int)l->max+1;if(t<0||t>(int)l->max)return 0;return l->b[t];}
typedef struct {R3Line l;float rate;} R3Decay;
static float r3d_upd(R3Decay*d,float v){float x=r3_read(&d->l),p=v-d->rate*x;return r3_upd(&d->l,p)+p*d->rate;}
typedef struct AR3d {
  u8 key[0x48];int ok;
  R3Line fdn[4],pre,fc;R3Decay d1[4],d2[4];
  float dry,prev_pre,prev_pre_gain,target_pre_gain,early_gain,late_gain,decay_direct[4],decay_cur_fdn[4],decay_cur_out[4],prev_fb[4];
  u32 early_t[20],refl_t;
} AR3d;
static float r3_pow10(float x){if(x>=0)return 1;if(x<=-5.3f)return 0;return powf(10.f,x);}
static float r3_cosd(float d){return cosf(d*3.14159265f/180.f);}
static float r3_sind(float d){return sinf(d*3.14159265f/180.f);}
static const float r3_fdn_min[4]={5.0f,6.0f,13.0f,14.0f},r3_fdn_max[4]={45.704f,82.782f,149.94f,271.58f},
  r3_dd1[4]={17.0f,13.0f,9.0f,7.0f},r3_dd2[4]={19.0f,11.0f,10.0f,6.0f},
  r3_early_t[20]={0.017136f,0.059154f,0.16173f,0.39019f,0.42526f,0.45541f,0.68974f,0.74591f,0.83384f,0.8595f,0.0f,0.075024f,0.16879f,0.2999f,0.33744f,0.3719f,0.59901f,0.71674f,0.81786f,0.85166f},
  r3_early_g[20]={0.67096f,0.61027f,1.0f,0.35680f,0.68361f,0.65978f,0.51939f,0.24712f,0.45945f,0.45021f,0.64196f,0.54879f,0.92925f,0.38270f,0.72867f,0.69794f,0.5464f,0.24563f,0.45214f,0.44042f};
static void ar3_param(AR3d*s,const u8*q){
  float sr=(float)au32(q+0x14);if(!(sr>=8000&&sr<=192000))sr=48000;float srk=(float)(au32(q+0x14)/1000);if(!(srk>=8))srk=48;
  float room_hf=af32(q+0x18),hf_ref=af32(q+0x1C),decay=af32(q+0x20),hf_ratio=af32(q+0x24),room=af32(q+0x28),refl=af32(q+0x2C),rev=af32(q+0x30),
    diffusion=af32(q+0x34),refl_delay=af32(q+0x38),rev_delay=af32(q+0x3C),density=af32(q+0x40);
  if(!(decay>0))decay=0.1f;if(!(hf_ratio>0))hf_ratio=0.1f;
  if(!s->ok){for(int i=0;i<4;i++){r3_init(&s->fdn[i],srk,r3_fdn_max[i]);r3_set(&s->fdn[i],r3_fdn_max[i]);r3_init(&s->d1[i].l,srk,r3_dd1[i]);r3_set(&s->d1[i].l,r3_dd1[i]);
      r3_init(&s->d2[i].l,srk,r3_dd2[i]);r3_set(&s->d2[i].l,r3_dd2[i]);}
    r3_init(&s->pre,srk,400);r3_set(&s->pre,400);r3_init(&s->fc,srk,5);r3_set(&s->fc,5);s->ok=1;}
  s->dry=af32(q+0x44);if(!isfinite(s->dry))s->dry=0;
  memset(s->prev_fb,0,sizeof s->prev_fb);s->prev_pre=0;
  s->early_gain=r3_pow10(fminf(room+refl,5000.f)/2000.f);s->late_gain=r3_pow10(fminf(room+rev,5000.f)/2000.f);
  float hfg=r3_pow10(room_hf/2000.f);
  if(hfg<1.f){float a=1.f-hfg,b=2.f-((2.f*hfg)*r3_cosd(256.f*hf_ref/sr)),c=sqrtf(fmaxf(b*b-4.f*(1.f-hfg)*(1.f-hfg),0.f));s->prev_pre_gain=(b-c)/(2.f*a);s->target_pre_gain=1.f-s->prev_pre_gain;}
  else{s->prev_pre_gain=0;s->target_pre_gain=1;}
  s->refl_t=(u32)lroundf(srk*(1000.f*(refl_delay+rev_delay)));
  float echo=0.6f*diffusion*0.01f;
  for(int i=0;i<4;i++){r3_set(&s->fdn[i],r3_fdn_min[i]+(density/100.f*(r3_fdn_max[i]-r3_fdn_min[i])));
    u32 n=s->fdn[i].cnt+s->d1[i].l.cnt+s->d2[i].l.cnt;
    float ta=(-60.f*(float)n)/(decay*sr),tb=ta/hf_ratio,tc=r3_cosd(128.f*0.5f*hf_ref/sr)/r3_sind(128.f*0.5f*hf_ref/sr),td=r3_pow10((tb-ta)/40.f),te=r3_pow10((tb+ta)/40.f)*0.7071f;
    s->decay_direct[i]=te*((td*tc)+1.f)/(tc+td);s->decay_cur_fdn[i]=te*(1.f-(td*tc))/(tc+td);s->decay_cur_out[i]=(tc-td)/(tc+td);
    s->d1[i].rate=echo;s->d2[i].rate=echo*-0.9f;}
  for(int i=0;i<20;i++){u32 n=(u32)lroundf(srk*((refl_delay*1000.f)+(r3_early_t[i]*1000.f*((rev_delay*0.9998f)+0.02f))));if(n>s->pre.max)n=s->pre.max;s->early_t[i]=n;}
}
/* the delay lines empty, as in a reverb just made; the parameters stay */
static void r3_clear(R3Line*l){if(l->b)memset(l->b,0,((size_t)l->max+1)*sizeof(float));l->cur=0;r3_cfg(l,l->cnt);}
static void ar3_clear(AR3d*s){
  if(!s->ok)return;for(int i=0;i<4;i++){r3_clear(&s->fdn[i]);r3_clear(&s->d1[i].l);r3_clear(&s->d2[i].l);}
  r3_clear(&s->pre);r3_clear(&s->fc);memset(s->prev_fb,0,sizeof s->prev_fb);s->prev_pre=0;}
static void ar3_run(AR3d*s,float*const*in,float*const*out,int nch){
  static const int oe_mono[20]={0},oe_st[20]={0,0,0,1,1,1,1,0,0,0,1,1,1,0,0,0,0,1,1,1},oe_quad[20]={0,0,0,1,1,1,1,2,2,2,1,1,1,0,0,0,0,3,3,3},
    oe_sur[40]={4,5,0,5,0,5,1,5,1,5,1,5,1,5,2,5,2,5,2,5,1,5,1,5,1,5,0,5,0,5,0,5,0,5,3,5,3,5,3,5},
    te_sur[40]={0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13,14,14,15,15,16,16,17,17,18,18,19,19},
    fb_mono[1]={0},fb_st[2]={0,1},fb_quad[4]={0,1,2,3},fb_sur[6]={0,1,2,3,-1,3};
  const int*oe,*fbt;int ne,nfb;static const int te_id[20]={0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19};const int*te=te_id;
  if(nch==1){oe=oe_mono;ne=20;fbt=fb_mono;nfb=1;}else if(nch==2){oe=oe_st;ne=20;fbt=fb_st;nfb=2;}else if(nch==4){oe=oe_quad;ne=20;fbt=fb_quad;nfb=4;}
  else if(nch==6){oe=oe_sur;te=te_sur;ne=40;fbt=fb_sur;nfb=6;}else return;
  for(int n=0;n<AF;n++){float ov[6]={0},ci[6]={0},fbo[4],fb[4],val[4];
    float tap=r3_tap(&s->pre,s->refl_t,1);
    for(int i=0;i<ne;i++){int ei=te[i];int oi=oe[ei];ov[oi]+=r3_tap(&s->pre,s->early_t[ei],1)*r3_early_g[ei];}
    float pv=0;for(int c=0;c<nch;c++){ci[c]=in[c]?in[c][n]:0;pv+=ci[c];}
    for(int c=0;c<nch;c++)ov[c]*=s->early_gain;
    s->prev_pre=(pv*s->target_pre_gain)+(s->prev_pre*s->prev_pre_gain);if(!isfinite(s->prev_pre))s->prev_pre=0;
    r3_upd(&s->pre,s->prev_pre);
    for(int i=0;i<4;i++){float f=r3_read(&s->fdn[i]);float o=f*s->decay_direct[i]+s->prev_fb[i];s->prev_fb[i]=(f*s->decay_cur_fdn[i])+(o*s->decay_cur_out[i]);if(!isfinite(s->prev_fb[i]))s->prev_fb[i]=0;fbo[i]=o;}
    fb[0]=fbo[2]+fbo[1];fb[1]=-fbo[0]-fbo[3];fb[2]=fbo[0]-fbo[3];fb[3]=fbo[1]-fbo[2];
    for(int i=0;i<4;i++){float t=r3d_upd(&s->d1[i],tap*s->late_gain+fb[i]);val[i]=r3d_upd(&s->d2[i],t);r3_upd(&s->fdn[i],val[i]);}
    for(int c=0;c<nfb;c++){int t=fbt[c];if(t>=0&&out[c])out[c][n]=ov[c]+val[t]+ci[c]*s->dry;}
    if(nch==1&&out[0])out[0][n]+=val[1];
    if(nch==6&&out[4])out[4][n]+=(ov[4]+r3_upd(&s->fc,(val[2]-val[3])*0.5f)+ci[4]*s->dry);}
}
static void aeffects_run(ARenderer*r,u32 mix){
  for(u32 i=0;i<r->effect_count;i++){AEffect*f=&r->effect[i];if(f->mix!=mix||!f->enabled)continue;
    if(f->type==5){const u8*q=f->param;int nch=au32(q+0xE)&0xFFFF;if(nch<1||nch>6)continue;
      static int oldrv=-1;if(oldrv<0)oldrv=getenv("SWR_AUDIO_OLD_REVERB")!=NULL;
      float*io[6]={0};
      for(int c=0;c<nch;c++){int in=(signed char)q[c],out=(signed char)q[6+c];if(in<0||in>=24||out<0||out>=24)continue;
        float*src=r->samples+((size_t)mix*24+in)*AF,*dst=r->samples+((size_t)mix*24+out)*AF;if(dst!=src)memcpy(dst,src,AF*sizeof(float));io[c]=dst;}
      if(oldrv){if(!f->rv){f->rv=calloc(1,sizeof *f->rv);if(!f->rv)continue;}areverb_setup(f->rv,q);areverb(f->rv,io,nch,nch==6?3:-1);}
      else{if(nch!=1&&nch!=2&&nch!=4&&nch!=6)continue;if(!f->r3){f->r3=calloc(1,sizeof *f->r3);if(!f->r3)continue;}
        if(!f->r3->ok||memcmp(f->r3->key,q,0x48)){memcpy(f->r3->key,q,0x48);ar3_param(f->r3,q);}
        ar3_run(f->r3,io,io,nch);}}
    else{static u32 warned;if(f->type<32&&!(warned&(1u<<f->type))){warned|=1u<<f->type;LOG("audio: effect type %u is not modelled (mix %u)\n",f->type,mix);}}}
}
static void agroups(ARenderer*r,double*e){for(int g=0;g<4;g++)for(int c=0;c<6;c++){const float*x=r->samples+((size_t)24+g*6+c)*AF;for(int n=0;n<AF;n++)e[g]+=(double)x[n]*x[n];}}
static void aeffects(ARenderer*r,u32 mix){
  static int on=-1;static double e[2][4];static u32 ticks;if(on<0)on=getenv("SWR_AUDIO_GROUP_TRACE")!=NULL;   /* RMS per 6-buffer group of submix 1, before/after its effects */
  if(!on||mix!=1){aeffects_run(r,mix);return;}
  agroups(r,e[0]);aeffects_run(r,mix);agroups(r,e[1]);
  if(++ticks%200==0){LOG("audio groups: before %.4f %.4f %.4f %.4f  after %.4f %.4f %.4f %.4f\n",sqrt(e[0][0]/48000),sqrt(e[0][1]/48000),sqrt(e[0][2]/48000),sqrt(e[0][3]/48000),sqrt(e[1][0]/48000),sqrt(e[1][1]/48000),sqrt(e[1][2]/48000),sqrt(e[1][3]/48000));memset(e,0,sizeof e);}
}
/* SWR_AUDIO_ROUTE_TRACE=1: once a second, when it changed, log the effects, splitters, mixes and which mix/splitter
   the playing voices use (what the mixer below does and does not model) */
static void aroute_trace(ARenderer*r,const u32*ih,const u8*input,u64 size,const u8*voices,u32 count){
  static int on=-1;static u64 last;if(on<0)on=getenv("SWR_AUDIO_ROUTE_TRACE")!=NULL;if(!on||r->ticks%200)return;
  u64 off=64ull+ih[1]+ih[2]+ih[4]+ih[3];if(off+ih[5]+ih[9]>size)return;
  char line[4096];int n=0;u64 sig=1469598103934665603ull;
#define AT_ADD(...) do{int k_=snprintf(line+n,sizeof line-n,__VA_ARGS__);if(k_>0&&n+k_<(int)sizeof line)n+=k_;}while(0)
  for(u32 i=0;i<ih[5]/0xC0;i++){const u8*e=input+off+i*0xC0;if(!e[0])continue;AT_ADD(" E%u:t%u en%u mix%u",i,e[0],e[2],au32(e+4));
    if(e[0]==1){u32 c=au32(e+0x20+48+96);if(c>24)c=24;AT_ADD("[");for(u32 k=0;k<c;k++)AT_ADD("%d>%d*%.2f ",(signed char)e[0x20+k],(signed char)e[0x20+24+k],af32(e+0x20+48+k*4));AT_ADD("]");}
    if(e[0]==5){const u8*q=e+0x20;AT_ADD("[in");for(int k=0;k<6;k++)AT_ADD(" %d",(signed char)q[k]);AT_ADD(" out");for(int k=0;k<6;k++)AT_ADD(" %d",(signed char)q[6+k]);
      AT_ADD(" ch%u room%.0f refl%.0f rev%.0f dry%.2f st%u]",au32(q+0xE)&0xFFFF,af32(q+0x28),af32(q+0x2C),af32(q+0x30),af32(q+0x44),q[0x48]);}
    if(e[0]==2){u32 c=au32(e+0x20+48);if(c>24)c=24;AT_ADD("[");for(u32 k=0;k<c;k++)AT_ADD("%d>%d ",(signed char)e[0x20+k],(signed char)e[0x20+24+k]);AT_ADD("]");}}
  off+=ih[5];
  if(ih[9]>=0x20){const u8*h=input+off;AT_ADD(" | split %.4s info %u data %u",(const char*)h,au32(h+4),au32(h+8));}
  AT_ADD(" | mixes");for(u32 id=0;id<AM;id++){AMix*m=&r->mix[id];if(!m->valid||!m->used)continue;AT_ADD(" M%u>%d v%.2f c%u",id,(int)m->dest,m->volume,m->count);
    if(id){AT_ADD("{");for(u32 a=0;a<m->count;a++)for(u32 b=0;b<24;b++)if(m->matrix[a][b])AT_ADD("%u>%u:%.2f ",a,b,m->matrix[a][b]);AT_ADD("}");}}
  u32 hist[8][3];int nh=0;
  for(u32 i=0;i<count;i++){const u8*vi=voices+i*0x170;if(!vi[9]||vi[0xA]!=0)continue;u32 mix=au32(vi+0x58),sp=au32(vi+0x5C);int f=-1;
    for(int k=0;k<nh;k++)if(hist[k][0]==mix&&hist[k][1]==sp)f=k;if(f<0&&nh<8){f=nh++;hist[f][0]=mix;hist[f][1]=sp;hist[f][2]=0;}if(f>=0)hist[f][2]++;}
  for(u32 i=0;i<count;i++){const u8*vi=voices+i*0x170;if(!vi[9]||vi[0xA]!=0)continue;for(int w=0;w<4;w++){const u8*wb=vi+0x60+w*0x38;
    if(au64(wb)&&wb[0x18])AT_ADD(" L%u:%d,%d cnt%d ls%u le%u",au32(vi)&(AV-1),ai32(wb+0x10),ai32(wb+0x14),ai32(wb+0x1C),au32(wb+0x30),au32(wb+0x34));}}
  AT_ADD(" | voices");for(int k=0;k<nh;k++)AT_ADD(" mix%d/split%d x%u",(int)hist[k][0],(int)hist[k][1],hist[k][2]);
#undef AT_ADD
  for(int k=0;k<n;k++)sig=(sig^(u8)line[k])*1099511628211ull;
  if(sig!=last){last=sig;LOG("audio route:%s\n",line);}
}
extern int g_opt_audio_eos_sample_count;
static void audio_eos_env(void){ static int done; if(!done){ done=1; if(getenv("SWR_AUDIO_OLD_EOS")) g_opt_audio_eos_sample_count=0; } }   /* tests only */
/* The ADAM room's crackle loop (sounds/streams/fakeadam_loophigh, 32 kHz mono ADPCM) plays about 12.5 dB louder here
   than in Citron (MEASURED by cross-correlating recordings of the room with the file; the room's other ambience
   matches). Volume, routing, filters and priority look as the game sets them, so the cause is unknown: until it is
   found, that one sound is turned down to Citron's level (GitHub #34/#36). Recognised by its ADPCM coefficients, which
   no other sound in the game uses. SWR_AUDIO_NO_ADAM_FIX=1 = old level. */
static float adam_crackle_gain(const u8*vi){
  static const i16 k[16]={427,267,2346,-1121,825,881,2397,-545,1566,-461,3019,-1312,1696,213,2952,-951};
  static int off=-1;if(off<0)off=getenv("SWR_AUDIO_NO_ADAM_FIX")!=NULL;
  if(off||vi[0xB]!=6)return 1.f;u64 ep=au64(vi+0x48);if(au64(vi+0x50)<32||!avalid(ep,32)||memcmp(GP(ep),k,32))return 1.f;
  static int said;if(!said){said=1;LOG("audio: ADAM room crackle played 12.5 dB quieter (as in Citron)\n");}
  return 0.237f;
}
/* [Audio] music_volume, fanfare_volume, ambience_volume and effects_volume (main.c), live: each type of sound at
   0-100 % of its level. music_volume alone: the game's music, the rest of the mix unchanged.
   The audio renderer sees voices, not the game's sound categories: every voice goes to the same submix (MEASURED,
   SWR_AUDIO_ROUTE_TRACE), and the sound archive puts every stream on its MUSIC player, dialogue too. What does tell
   them apart is the archive's sound names, which carry the folder each sound came from: streams_music_* (area and boss
   music, jingles), streams_gui_* (title screen) and streams_cutscenes_* (cutscene scores) are music. Each stream's
   channels have their own DSP ADPCM coefficients, which the voice playing it hands the renderer, so a table from
   coefficient set to type, built once from system/snd/sm_sounddefinitions_packed.bfsar and the .bfstm files it
   names, types each voice. Fanfares are the item and upgrade jingles among the music (streams_music_s_jingle_*,
   streams_music_get_*); ambience is the room sounds (wave sounds levels_*, and the ambience loops among the streams,
   streams_maps_amb* and *loop): their waves come from wave archives inside the group files packs/sounds/X.bfgrp (or the archive's own
   FILE section), found through each wave sound's FWSD. On 2.1.0 no coefficient set is used by two types (checked over
   all 4718 sounds of the archive). Everything else (effects, voices, menu sounds, any voice the table doesn't know) is
   effects. The table is built in the background the first time a row is not 100 (or SWR_AUDIO_TYPE_TRACE=1 logs the
   types); with every row at 100 nothing changes. */
int g_opt_music_volume=100,g_opt_fanfare_volume=100,g_opt_ambience_volume=100,g_opt_effects_volume=100;
enum { AT_OTHER, AT_MUSIC, AT_FANFARE, AT_AMBIENCE, AT_N };   /* AT_OTHER: effects */
typedef struct { u8 key[32]; u8 used, type; } AtSlot;
#define AT_SLOTS 4096
static u32 at_hash(const u8*k){u32 h=2166136261u;for(int i=0;i<32;i++)h=(h^k[i])*16777619u;return h;}
static int at_get(const AtSlot*t,const u8*k){
  for(u32 i=at_hash(k)&(AT_SLOTS-1);t[i].used;i=(i+1)&(AT_SLOTS-1))if(!memcmp(t[i].key,k,32))return t[i].type;return AT_OTHER;}
/* a set claimed by two types keeps its level (AT_OTHER): never seen on 2.1.0, counted in the log */
static void at_put(AtSlot*t,const u8*k,int type,u32*n,u32*clash){
  for(u32 i=at_hash(k)&(AT_SLOTS-1);;i=(i+1)&(AT_SLOTS-1)){
    if(!t[i].used){if(*n>=AT_SLOTS*3/4)return;memcpy(t[i].key,k,32);t[i].used=1;t[i].type=(u8)type;(*n)++;return;}
    if(!memcmp(t[i].key,k,32)){if(t[i].type!=type&&t[i].type!=AT_OTHER){t[i].type=AT_OTHER;(*clash)++;}return;}}}
/* the sound files as bounded little-endian buffers. NintendoWare references: {u16 type, u16 0, s32 offset from a
   base}; reference tables: u32 count, then the references, offsets from the table */
typedef struct { const u8*p; u64 n; } AtB;
static u32 atb16(AtB b,u64 o){return o+2<=b.n?(u32)b.p[o]|((u32)b.p[o+1]<<8):0;}
static u32 atb32(AtB b,u64 o){return o+4<=b.n?au32(b.p+o):0;}
static i64 atb_ref(AtB b,u64 at,u64 base){
  if(at+8>b.n||!atb16(b,at))return -1;i32 o=ai32(b.p+at+4);if(o==-1)return -1;i64 r=(i64)base+o;return r>=0&&(u64)r<b.n?r:-1;}
static u32 atb_count(AtB b,i64 at){if(at<0)return 0;u32 n=atb32(b,(u64)at);return (u64)at+4+(u64)n*8<=b.n?n:0;}
static i64 atb_item(AtB b,i64 at,u32 i){return atb_ref(b,(u64)at+4+(u64)i*8,(u64)at);}
/* a RomFS file, and a section of a NintendoWare file inside it (header at `base`): its offset and size */
typedef struct { const char*name; u64 off,size; } AtF;
static u8*at_read(const AtF*f,u64 o,u64 n){
  if(!n||o>f->size||n>f->size-o)return NULL;u8*d=malloc(n);if(d&&romfs_read(f->off+o,d,n)){free(d);d=NULL;}return d;}
static int at_section(const AtF*f,u64 base,u32 id,u64*at,u64*size){
  u8 h[0x14+12*8];u64 n=sizeof h;if(base>=f->size)return 0;if(n>f->size-base)n=f->size-base;if(n<0x14||romfs_read(f->off+base,h,n))return 0;
  AtB b={h,n};u32 ns=atb16(b,0x10);
  for(u32 i=0;i<ns&&i<8;i++)if(atb16(b,0x14+i*12)==id){i32 o=(i32)atb32(b,0x18+i*12);u32 s=atb32(b,0x1C+i*12);
    if(o<0||s<8||base+(u64)o+s>f->size)return 0;*at=base+(u64)o;*size=s;return 1;}
  return 0;}
int romfs_list(const char* folder, int (*each)(void* ctx, const char* name, u64 off, u64 size), void* ctx);   /* svc_fs.c */
typedef struct { AtF*f;int n,cap;const char*prefix; } AtList;
static int at_list_add(void*ctx,const char*name,u64 off,u64 size){AtList*l=ctx;
  if(strncmp(name,l->prefix,strlen(l->prefix)))return 0;
  if(l->n==l->cap){int c=l->cap?l->cap*2:256;AtF*f=realloc(l->f,c*sizeof *f);if(!f)return 1;l->f=f;l->cap=c;}
  char*nm=malloc(strlen(name)+1);if(!nm)return 1;strcpy(nm,name);l->f[l->n].name=nm;l->f[l->n].off=off;l->f[l->n].size=size;l->n++;return 0;}
static void at_list_free(AtList*l){for(int i=0;i<l->n;i++)free((char*)l->f[i].name);free(l->f);l->f=NULL;l->n=l->cap=0;}
static AtF*at_find(AtList*l,const char*name){for(int i=0;i<l->n;i++)if(!strcmp(l->f[i].name,name))return &l->f[i];return NULL;}
/* the type of a sound from its name in the archive */
static int at_pre(const char*s,u32 n,const char*p){size_t k=strlen(p);return n>k&&!memcmp(s,p,k);}
static int at_type(const char*s,u32 n){
  {u32 m=0;while(m<n&&s[m])m++;n=m;}
  if(at_pre(s,n,"streams_music_s_jingle_")||at_pre(s,n,"streams_music_get_"))return AT_FANFARE;
  if(at_pre(s,n,"streams_music_")||at_pre(s,n,"streams_gui_")||at_pre(s,n,"streams_cutscenes_"))return AT_MUSIC;
  if(at_pre(s,n,"levels_")||at_pre(s,n,"streams_maps_amb")||(at_pre(s,n,"streams_maps_")&&n>8&&!memcmp(s+n-8,"loop_wav",8)))return AT_AMBIENCE;
  return AT_OTHER;}
/* a .bfstm's channels: INFO (0x4000), its third reference is the channel table; each channel references its DSP
   ADPCM parameters (16 coefficients first) */
static int at_stream(const AtF*f,int type,AtSlot*t,u32*n,u32*clash){
  u64 at,size;if(!at_section(f,0,0x4000,&at,&size))return 0;u8*d=at_read(f,at,size);if(!d)return 0;
  AtB b={d,size};i64 tab=atb_ref(b,8+16,8);int got=0;
  for(u32 c=0;c<atb_count(b,tab)&&c<16;c++){i64 ch=atb_item(b,tab,c);if(ch<0)continue;i64 a=atb_ref(b,(u64)ch,(u64)ch);
    if(a>=0&&(u64)a+32<=b.n){at_put(t,b.p+a,type,n,clash);got++;}}
  free(d);return got;}
/* where a file of the archive lives: in a group file (packs/sounds/X.bfgrp) or the archive's own FILE section */
typedef struct { const AtF*f;u64 off,size; } AtLoc;
/* the FWAV a wave archive (FWAR: INFO 0x6800 lists each wave's place in FILE 0x6801) holds at `wave` */
static int at_fwav(const AtLoc*w,u32 wave,int type,AtSlot*t,u32*n,u32*clash){
  u64 at,size,fat,fsize;if(!w->f||!at_section(w->f,w->off,0x6800,&at,&size)||!at_section(w->f,w->off,0x6801,&fat,&fsize))return 0;
  u8 e[12];if(8+4+(u64)wave*12+12>size||romfs_read(w->f->off+at+8+4+(u64)wave*12,e,12))return 0;
  i32 o=ai32(e+4);if(o<0||(u64)o>=fsize)return 0;u64 base=fat+8+(u64)o;
  if(!at_section(w->f,base,0x7000,&at,&size))return 0;u8*d=at_read(w->f,at,size);if(!d)return 0;
  AtB b={d,size};int got=0;
  if(atb32(b,8)&&b.p[8]==2){i64 tab=0x8+0x14;for(u32 c=0;c<atb_count(b,tab)&&c<16;c++){i64 ch=atb_item(b,tab,c);if(ch<0)continue;
    i64 a=atb_ref(b,(u64)ch+8,(u64)ch);if(a>=0&&(u64)a+32<=b.n){at_put(t,b.p+a,type,n,clash);got++;}}}   /* DSP ADPCM only */
  free(d);return got;}
/* a wave sound: entry `index` of its FWSD (INFO 0x6800: a wave id table {warc item, wave index}, and the sounds; each
   note names an entry of the wave id table) */
static int at_wsd(const AtLoc*loc,u32 index,const AtLoc*warc,u32 nwarc,int type,AtSlot*t,u32*n,u32*clash){
  u64 at,size;if(!loc->f||!at_section(loc->f,loc->off,0x6800,&at,&size))return 0;u8*d=at_read(loc->f,at,size);if(!d)return 0;
  AtB b={d,size};int got=0;i64 idt=atb_ref(b,8,8),dtab=atb_ref(b,16,8),wsd=atb_item(b,dtab,index),nt=wsd<0?-1:atb_ref(b,(u64)wsd+16,(u64)wsd);
  u32 nid=idt<0?0:atb32(b,(u64)idt);
  for(u32 k=0;k<atb_count(b,nt)&&k<64;k++){i64 note=atb_item(b,nt,k);if(note<0)continue;u32 x=atb32(b,(u64)note);
    if(x>=nid||(u64)idt+4+(u64)x*8+8>b.n)continue;u32 wa=atb32(b,(u64)idt+4+(u64)x*8)&0xFFFFFF,wi=atb32(b,(u64)idt+8+(u64)x*8);
    if(wa<nwarc)got+=at_fwav(&warc[wa],wi,type,t,n,clash);}
  free(d);return got;}
/* boss music for Discord presence (discord.c): the channels' coefficient sets of each sounds/streams/s_boss_* file */
int discord_boss_of_stream(const char*file);int discord_wants_audio(void);void discord_boss_heard(int boss);
#define AT_BOSS_N 96
static struct { u8 key[32];int boss; } g_at_boss[AT_BOSS_N];static int g_at_nboss;   /* filled by the builder before g_at_done */
static int at_boss_stream(const AtF*f,int boss){
  u64 at,size;if(!at_section(f,0,0x4000,&at,&size))return 0;u8*d=at_read(f,at,size);if(!d)return 0;
  AtB b={d,size};i64 tab=atb_ref(b,8+16,8);int got=0;
  for(u32 c=0;c<atb_count(b,tab)&&c<16&&g_at_nboss<AT_BOSS_N;c++){i64 ch=atb_item(b,tab,c);if(ch<0)continue;i64 a=atb_ref(b,(u64)ch,(u64)ch);
    if(a>=0&&(u64)a+32<=b.n){memcpy(g_at_boss[g_at_nboss].key,b.p+a,32);g_at_boss[g_at_nboss].boss=boss;g_at_nboss++;got++;}}
  free(d);return got;}
static int at_voice_boss(const u8*vi){
  if(!g_at_nboss||vi[0xB]!=6)return 0;u64 ep=au64(vi+0x48);if(au64(vi+0x50)<32||!avalid(ep,32))return 0;const u8*k=GP(ep);
  for(int i=0;i<g_at_nboss;i++)if(!memcmp(g_at_boss[i].key,k,32))return g_at_boss[i].boss;return 0;}
static PMutex g_at_lock;static AtSlot*g_at_pub;static int g_at_done;   /* set once by the builder, under the lock */
static void at_build(void*arg){
  (void)arg;u64 t0=plat_ns();AtSlot*t=calloc(AT_SLOTS,sizeof *t);AtList snd={0},streams={0},groups={0};u8*head=NULL;const char*why=NULL;
  u32 n=0,clash=0,typed[AT_N]={0},files=0;AtLoc*locs=NULL,*warc=NULL;
  snd.prefix="/system/snd/";streams.prefix="/sounds/streams/";groups.prefix="/packs/sounds/";
  if(!t)why="out of memory";
  else if(romfs_list("/system/snd/",at_list_add,&snd)<0||romfs_list("/sounds/streams/",at_list_add,&streams)<0||
          romfs_list("/packs/sounds/",at_list_add,&groups)<0)why="the RomFS has no file table (romfs.bin)";
  AtF*sar=why?NULL:at_find(&snd,"/system/snd/sm_sounddefinitions_packed.bfsar");
  if(!why&&!sar)why="system/snd/sm_sounddefinitions_packed.bfsar is missing";
  u64 strg=0,ssz=0,info=0,isz=0,fsec=0,fsz=0;
  if(!why&&(!at_section(sar,0,0x2000,&strg,&ssz)||!at_section(sar,0,0x2001,&info,&isz)||!at_section(sar,0,0x2002,&fsec,&fsz)))
    why="the sound archive's header is not as expected";
  /* STRG and INFO are next to each other at the start (2 MB of the 24 MB file) */
  u64 lo=strg<info?strg:info,hi=strg+ssz>info+isz?strg+ssz:info+isz;
  if(!why&&!(head=at_read(sar,lo,hi-lo)))why="the sound archive could not be read";
  if(!why){
    AtB b={head,hi-lo};u64 sb=strg-lo+8,ib=info-lo+8;i64 strtab=atb_ref(b,sb,sb),sounds=-1,ftab=-1,wtab=-1;
    for(int k=0;k<8;k++){u32 ty=atb16(b,ib+k*8);i64 r=atb_ref(b,ib+k*8,ib);if(ty==0x2100)sounds=r;else if(ty==0x2106)ftab=r;else if(ty==0x2103)wtab=r;}
    u32 nstr=atb_count(b,strtab),nfiles=atb_count(b,ftab),nwarc=atb_count(b,wtab);
    /* every file's place: the archive's own FILE section (internal), else the first group file that holds it */
    locs=calloc(nfiles+1,sizeof *locs);warc=calloc(nwarc+1,sizeof *warc);
    if(locs&&warc){
      for(u32 i=0;i<nfiles;i++){i64 fi=atb_item(b,ftab,i);if(fi<0||atb16(b,(u64)fi)!=0x220C)continue;i64 l=atb_ref(b,(u64)fi,(u64)fi);if(l<0)continue;
        i32 o=(i32)atb32(b,(u64)l+4);u32 sz=atb32(b,(u64)l+8);if(o<0||!sz||(u64)o+sz>fsz)continue;locs[i].f=sar;locs[i].off=fsec+8+(u64)o;locs[i].size=sz;}
      for(int g=0;g<groups.n;g++){const AtF*gf=&groups.f[g];u64 at,size,fat,fsize;size_t L=strlen(gf->name);
        if(L<6||strcmp(gf->name+L-6,".bfgrp")||!at_section(gf,0,0x7800,&at,&size)||!at_section(gf,0,0x7801,&fat,&fsize))continue;
        u8*d=at_read(gf,at,size);if(!d)continue;AtB gb={d,size};   /* INFO: {u32 file id, reference into FILE, u32 size} */
        for(u32 k=0;k<atb_count(gb,8);k++){u64 e=8+4+(u64)k*8;i32 eo=(i32)atb32(gb,e+4);if(eo<0||8+(u64)eo+16>gb.n)continue;
          u64 x=8+(u64)eo;u32 fid=atb32(gb,x);i32 o=(i32)atb32(gb,x+8);u32 sz=atb32(gb,x+12);
          if(fid<nfiles&&!locs[fid].f&&o>=0&&sz&&(u64)o+sz<=fsize-8){locs[fid].f=gf;locs[fid].off=fat+8+(u64)o;locs[fid].size=sz;}}
        free(d);}
      for(u32 i=0;i<nwarc;i++){i64 w=atb_item(b,wtab,i);u32 fid=w<0?~0u:atb32(b,(u64)w);if(fid<nfiles)warc[i]=locs[fid];}}
    else why="out of memory";
    for(u32 i=0;i<atb_count(b,sounds);i++){i64 s=atb_item(b,sounds,i);if(s<0)continue;
      u32 fid=atb32(b,(u64)s),kind=atb16(b,(u64)s+12),flags=atb32(b,(u64)s+0x14),si=atb32(b,(u64)s+0x18);
      if(!(flags&1)||si>=nstr||(kind!=0x2201&&kind!=0x2202))continue;   /* streams and wave sounds; named */
      u64 e=(u64)strtab+4+(u64)si*12;i32 so=(i32)atb32(b,e+4);u32 sl=atb32(b,e+8);
      if(so<0||(u64)strtab+(u64)so+sl>b.n)continue;int type=at_type((const char*)b.p+strtab+so,sl);if(type==AT_OTHER)continue;
      if(kind==0x2202){i64 det=atb_ref(b,(u64)s+12,(u64)s);
        if(det>=0&&locs&&fid<nfiles&&at_wsd(&locs[fid],atb32(b,(u64)det),warc,nwarc,type,t,&n,&clash)){typed[type]++;files++;}continue;}
      i64 fi=atb_item(b,ftab,fid);if(fi<0||atb16(b,(u64)fi)!=0x220D)continue;i64 path=atb_ref(b,(u64)fi,(u64)fi);if(path<0)continue;
      /* "../../sounds/streams/x.bfstm", from system/snd/ */
      char p[300];u64 k=0;const char*q=(const char*)b.p+path;u64 room=b.n-(u64)path;while(k<room&&k<sizeof p-2&&q[k]){p[k]=q[k];k++;}p[k]=0;
      const char*rel=p;while(!strncmp(rel,"../",3))rel+=3;char full[320];snprintf(full,sizeof full,"/%s",rel);
      AtF*f=at_find(&streams,full);if(f&&at_stream(f,type,t,&n,&clash)){typed[type]++;files++;}}
  }
  {int nb=0;for(int i=0;i<streams.n;i++){const char*nm=streams.f[i].name+strlen("/sounds/streams/");int b=discord_boss_of_stream(nm);if(b&&at_boss_stream(&streams.f[i],b))nb++;}
    if(nb)LOG("audio: boss music: %d streams, %d coefficient sets\n",nb,g_at_nboss);}
  if(why){free(t);t=NULL;WARN("audio: per-type volume is off: %s\n",why);}
  else LOG("audio: per-type volume ready: %u music, %u fanfare and %u ambience sounds, %u coefficient sets, %u claimed twice, %.0f ms\n",
           typed[AT_MUSIC],typed[AT_FANFARE],typed[AT_AMBIENCE],n,clash,(plat_ns()-t0)/1e6);
  free(head);free(locs);free(warc);at_list_free(&snd);at_list_free(&streams);at_list_free(&groups);
  pm_lock(&g_at_lock);g_at_pub=t;g_at_done=1;pm_unlock(&g_at_lock);
}
/* once per audio frame: the table when a type's volume is not 100, else NULL (the mix as before) */
static float g_at_gain[AT_N];static int g_at_trace=-1;static double g_at_energy[AT_N];   /* SWR_AUDIO_TYPE_TRACE: each type's output */
static const AtSlot*at_frame(void){
  static int state;static const AtSlot*table;   /* state: 0 not started, 1 building, 2 ready, 3 off */
  if(g_at_trace<0)g_at_trace=getenv("SWR_AUDIO_TYPE_TRACE")!=NULL;
  int v[AT_N]={g_opt_effects_volume,g_opt_music_volume,g_opt_fanfare_volume,g_opt_ambience_volume},any=0;
  for(int i=0;i<AT_N;i++){if(v[i]<0)v[i]=0;if(v[i]>100)v[i]=100;any|=v[i]!=100;}
  if(!any&&!g_at_trace&&!discord_wants_audio())return NULL;   /* every row at 100: gains of 1, the mix as before */
  if(!state){pm_init(&g_at_lock);state=1;if(plat_thread(at_build,NULL,256*1024)){state=3;WARN("audio: per-type volume is off: no thread\n");}}
  if(state==1){pm_lock(&g_at_lock);if(g_at_done){table=g_at_pub;state=table?2:3;}pm_unlock(&g_at_lock);}
  if(state!=2)return NULL;
  for(int i=0;i<AT_N;i++)g_at_gain[i]=v[i]*0.01f;
  return table;}
static int at_voice_type(const AtSlot*t,const u8*vi){
  if(vi[0xB]!=6)return AT_OTHER;u64 ep=au64(vi+0x48);if(au64(vi+0x50)<32||!avalid(ep,32))return AT_OTHER;return at_get(t,GP(ep));}
/* swaps the sink's left and right channels (front and rear); from one state to the other over this update */
static void amirror(ARenderer*r,int was,int now){
  for(u32 p=0;p+1<r->sink_count&&p<6;p+=p?2:4){u32 a=r->sink_inputs[p],b=r->sink_inputs[p+1];if(a>=24||b>=24||a==b)continue;
    float*x=r->samples+(size_t)a*AF,*y=r->samples+(size_t)b*AF;
    for(int n=0;n<AF;n++){float l=x[n],q=y[n],t=was==now?1.0f:now?(float)(n+1)/AF:1.0f-(float)(n+1)/AF;if(t>=1.0f){x[n]=q;y[n]=l;}else{x[n]=l+(q-l)*t;y[n]=q+(l-q)*t;}}}}

void audio_render(SvcObj*o,const u32*ih,const u8*input,u64 size,const u8*voices,u32 count,u8*status){
  audio_eos_env();
  if(!o->u[4]){ARenderer*r=calloc(1,sizeof *r);if(!r)return;r->voices=calloc(AV,sizeof(AVoice));r->samples=calloc(AM*24*AF,sizeof(float));if(!r->voices||!r->samples){free(r->voices);free(r->samples);free(r);return;}o->u[4]=(u64)(size_t)r;}
  ARenderer*r=(ARenderer*)(size_t)o->u[4];aroutes(r,ih,input,size);const AtSlot*at=at_frame();u32 at_active[AT_N]={0};int boss_heard=0,want_boss=at&&discord_wants_audio();aroute_trace(r,ih,input,size,voices,count);memset(r->samples,0,AM*24*AF*sizeof(float));u32 active=0;extern int ride_cut(void);int cut=ride_cut();   /* rideskip.c */
  for(u32 i=0;i<count;i++){const u8*vi=voices+i*0x170;u32 id=au32(vi)&(AV-1);AVoice*v=&r->voices[id];u8 in_use=vi[9],play=vi[0xA];
    if(vi[8]){atrace_voice("new",id,v,vi,NULL);aclear(v,1);memset(v,0,sizeof *v);}
    if(!in_use){if(v->nq){atrace_voice("unused",id,v,vi,NULL);aclear(v,1);}v->was_playing=0;}
    else{
      u32 head=au32(vi+0x40)&3;
      for(u32 x=0;x<4;x++){int slot=(head+x)&3;const u8*wb=vi+0x60+slot*0x38;
        if(wb[0x1A])v->submitted[slot]=0;
        else if(au64(wb)&&au64(wb+8)&&!v->submitted[slot]){v->submitted[slot]=1;atrace_voice("submit",id,v,vi,wb);ABuffer b=adecode(v,vi,wb,slot);
          if(b.pcm&&v->nq<8)v->q[v->nq++]=b;else{free(b.pcm);v->consumed++;if(!v->format_warned){v->format_warned=1;WARN("audio: voice %u buffer rejected, format=%u channels=%u start=%d end=%d bytes=%llu\n",id,vi[0xB],au32(vi+0x18),ai32(wb+0x10),ai32(wb+0x14),(unsigned long long)au64(wb+8));}}}}
      for(u8 n=vi[0x159];n&&v->nq;n--){apop(v);v->position=0;}
      if(play==1&&v->was_playing){atrace_voice("stop",id,v,vi,NULL);aclear(v,1);memset(v->filter,0,sizeof v->filter);v->cut=0;}
      v->was_playing=play!=1;
      if(play==0&&v->nq&&o->u[3]==0){active++;u32 rate=au32(vi+0xC);float pitch=af32(vi+0x1C),volume=af32(vi+0x20)*adam_crackle_gain(vi);if(!rate||rate>192000)rate=48000;if(!(pitch>0)||pitch>8)pitch=1;
        /* the short sounds of a skipped ride (one buffer, no loop) would go on for seconds after it: silent, they still run to their end */
        {int once=v->nq==1&&!v->consumed&&!v->q[0].loop;if(cut&&once)v->cut=1;if(v->cut&&once)volume=0;}
        double*ate=NULL;if(at){int ty=at_voice_type(at,vi);volume*=g_at_gain[ty];at_active[ty]++;if(g_at_trace>0)ate=&g_at_energy[ty];
          if(want_boss&&!boss_heard&&af32(vi+0x20)>0.001f)boss_heard=at_voice_boss(vi);}   /* [Audio] *_volume per type; boss music for discord.c */
        double step=(double)rate*pitch/48000.0;u32 mix=au32(vi+0x58);if(mix>=AM)mix=0;u32 nc=r->mix[mix].valid?r->mix[mix].count:2;if(nc>24)nc=24;
        if(!r->logged_voice){r->logged_voice=1;LOG("audio: first voice %u, format %u, %u channels, %u Hz, volume %.3f, mix %u, %u buffers\n",id,vi[0xB],au32(vi+0x18),rate,volume,mix,v->nq);}
        if(!g_lz_ok)alz_init();if(g_lz_lin<0)g_lz_lin=getenv("SWR_AUDIO_LINEAR")!=NULL;
        /* where each channel goes, as {destination, gain} without the zero ones: read once, not for every sample. Again when a
           buffer with another channel count comes up (a mono one without a routing goes to every destination) */
        u8 gn[AC],gd[AC][24];float gv[AC][24];u32 gch=0;float*const mo=r->samples+(size_t)mix*24*AF;
        float vol0=v->vol_ok?v->vol_prev:volume;   /* the console ramps a voice's volume across the frame; a jump clicks */
        for(int n=0;n<AF&&v->nq;n++){ABuffer*b=&v->q[0];u32 at=(u32)v->position;if(at>=b->frames)at=b->frames-1;u32 next=at+1;if(next>=b->frames)next=b->loop?0:at;float fraction=(float)(v->position-at);
          float vol_n=vol0+(volume-vol0)*((float)(n+1)/AF);int ph=(int)(fraction*256.f+0.5f);if(ph>256)ph=256;if(ph<0)ph=0;const float*lw=g_lz[ph];
          if(gch!=b->channels){gch=b->channels;for(u32 ch=0;ch<gch;ch++){gn[ch]=0;u32 resource=au32(vi+0x140+ch*4);const u8*res=resource<AR&&r->resource_valid[resource]?r->resources[resource]:NULL;
            for(u32 dst=0;dst<nc;dst++){float gain=res?af32(res+4+dst*4):(gch==1?1.f:dst==ch?1.f:0.f);if(gain){gd[ch][gn[ch]]=(u8)dst;gv[ch][gn[ch]++]=gain;}}}}
          for(u32 ch=0;ch<b->channels;ch++){float value;
            if(g_lz_lin)value=b->pcm[at*b->channels+ch]+(b->pcm[next*b->channels+ch]-b->pcm[at*b->channels+ch])*fraction;
            else{value=0;for(int t=0;t<8;t++){i64 k=(i64)at+t-3;float x= k>=0&&k<b->frames? b->pcm[(size_t)k*b->channels+ch] : asrc_at(v,ch,k);value+=x*lw[t];}}
            value=abiquad(v,vi,ch,value)*vol_n;if(ate)*ate+=(double)value*value;
            for(u32 k=0;k<gn[ch];k++)mo[(size_t)gd[ch][k]*AF+n]+=value*gv[ch][k];}
          v->position+=step;v->played_fraction+=step;u64 whole=(u64)v->played_fraction;v->played+=whole;v->played_fraction-=whole;
          while(v->nq&&v->position>=v->q[0].frames){u32 frames=v->q[0].frames;v->position-=frames;if(v->q[0].loop){if(v->position>=frames)v->position=fmod(v->position,frames);break;}
            /* EOS resets the reported sample position, not the PCM cursor.
               Preserve source-sample overshoot across resampling boundaries. */
            if(g_opt_audio_eos_sample_count&&v->q[0].eos){v->played=(u64)v->position;v->played_fraction=v->position-v->played;}
            apop(v);}
        }
        v->vol_prev=volume;v->vol_ok=1;if(!v->nq)v->cut=0;
      }
    }
    memcpy(status+i*16,&v->played,8);memcpy(status+i*16+8,&v->consumed,4);
  }
  if(boss_heard)discord_boss_heard(boss_heard);
  if(at&&g_at_trace>0&&r->ticks%200==0){double db[AT_N];for(int k=0;k<AT_N;k++){db[k]=g_at_energy[k]>0?10*log10(g_at_energy[k]/48000.0):-120;g_at_energy[k]=0;}
    LOG("audio types: playing voices: music %u, fanfare %u, ambience %u, effects %u (at %.0f, %.0f, %.0f, %.0f %%); level of the last second, dB: music %.1f, fanfare %.1f, ambience %.1f, effects %.1f\n",
    at_active[AT_MUSIC],at_active[AT_FANFARE],at_active[AT_AMBIENCE],at_active[AT_OTHER],g_at_gain[AT_MUSIC]*100,g_at_gain[AT_FANFARE]*100,g_at_gain[AT_AMBIENCE]*100,g_at_gain[AT_OTHER]*100,
    db[AT_MUSIC],db[AT_FANFARE],db[AT_AMBIENCE],db[AT_OTHER]);}
  /* Route leaves towards the final mix in dependency order. Cycles and
     invalid destinations are ignored instead of recursively feeding audio. */
  u8 done[AM]={0};done[0]=1;
  for(int pass=0;pass<AM;pass++){int progressed=0;for(u32 id=1;id<AM;id++){AMix*m=&r->mix[id];if(done[id]||!m->valid||!m->used)continue;int child=0;for(u32 k=1;k<AM;k++)if(!done[k]&&r->mix[k].valid&&r->mix[k].used&&r->mix[k].dest==id){child=1;break;}if(child)continue;done[id]=1;progressed=1;aeffects(r,id);u32 dest=m->dest;if(dest>=AM||dest==id)continue;u32 dc=r->mix[dest].valid?r->mix[dest].count:2;
    for(u32 src=0;src<m->count;src++)for(u32 d=0;d<dc;d++){float gain=m->matrix[src][d]*m->volume;if(!isfinite(gain))gain=0;
      float g0=m->gprev_ok?m->gprev[src][d]:gain;m->gprev[src][d]=gain;if(!gain&&!g0)continue;   /* ramped like the console's mix volume */
      float*s=r->samples+((size_t)id*24+src)*AF,*out=r->samples+((size_t)dest*24+d)*AF;
      if(g0==gain)for(int n=0;n<AF;n++)out[n]+=s[n]*gain;else for(int n=0;n<AF;n++)out[n]+=s[n]*(g0+(gain-g0)*((float)(n+1)/AF));}
    m->gprev_ok=1;}
    if(!progressed)break;}
  aeffects(r,0);
  {extern int swr_mirror_input(void);static int was;int m=swr_mirror_input()!=0;if(m||was)amirror(r,was,m);was=m;}   /* mirror mode: left and right as the picture shows them */
  if(o->u[3]==0){i16 pcm[AF*2];extern int g_opt_volume;float final_volume=(r->mix[0].valid?r->mix[0].volume:1)*(float)g_opt_volume*0.01f;   /* [Audio] volume, live */float peak=0;
    { extern float ride_volume(void); final_volume*=ride_volume(); }   /* rideskip.c: silent while a ride is skipped */
    { extern volatile int g_photo_on; if(g_photo_on) final_volume=0; }   /* photo mode (photo.c): the game's sound is muted */
    {static int checked;static FILE*csv;if(!checked){checked=1;const char*e=getenv("SWR_AUDIO_MIX_CSV");if(e&&*e){csv=fopen(e,"w");if(csv)fprintf(csv,"ns,tick,active,sink_count,input,source,rms,peak\n");}}
      if(csv&&r->ticks%40==0){for(u32 ch=0;ch<r->sink_count;ch++){u32 source=r->sink_inputs[ch];if(source>=24)continue;double sum=0;float peak=0;for(int n=0;n<AF;n++){float value=r->samples[(size_t)source*AF+n]*final_volume;sum+=(double)value*value;if(fabsf(value)>peak)peak=fabsf(value);}fprintf(csv,"%llu,%llu,%u,%u,%u,%u,%.8f,%.8f\n",(unsigned long long)plat_ns(),(unsigned long long)r->ticks,active,r->sink_count,ch,source,sqrt(sum/AF),peak);}fflush(csv);}}
    for(int n=0;n<AF;n++)for(int ch=0;ch<2;ch++){float sample=g_opt_audio_mono?(astereo_sample(r,n,0,final_volume)+astereo_sample(r,n,1,final_volume))*0.5f   /* mono: the same for both */
                                                :astereo_sample(r,n,ch,final_volume);if(!isfinite(sample))sample=0;float absolute=fabsf(sample);if(absolute>peak)peak=absolute;if(sample>0.9999695f)sample=0.9999695f;if(sample< -1)sample= -1;pcm[n*2+ch]=(i16)lrintf(sample*32768);}
    {int sent6=0;
#if defined(_WIN32) && !defined(__TINYC__)
      if(g_opt_audio_51&&r->sink_count==6){i16 pcm6[AF*6];   /* audio_channels=5.1: the six sink channels as they are */
        for(int n=0;n<AF;n++)for(int ch=0;ch<6;ch++){u32 source=r->sink_inputs[ch];float sample=source<24?r->samples[(size_t)source*AF+n]*final_volume:0;
          if(!isfinite(sample))sample=0;if(sample>0.9999695f)sample=0.9999695f;if(sample< -1)sample= -1;pcm6[n*6+ch]=(i16)lrintf(sample*32768);}
        sent6=aoutput6(pcm6);}
#endif
      if(!sent6)aoutput(pcm);}
    acapture(pcm);if(r->ticks%1000==0)LOG("audio: %u active voices, final mix volume %.3f, peak %.4f, sink channels %u\n",active,final_volume,peak,r->sink_count);
  }r->ticks++;
}
