# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""HD rumble through RenHDrum: runtime/rumble_ren.c with the real bridge (runtime/renhdrum) and a stand-in SDL3 with
pretend controllers. With RenHDrum's library (redist/renhdrum.dll, or --lib) it plays them: a Switch Pro Controller, a
Switch 2 Pro Controller, a DualSense by USB (sound) and Bluetooth (reports), an Xbox pad and a DualShock 4 only when asked, the chosen player 1
controller only; nothing touches a closed controller, and everything is silent at the end. A DualSense whose sound device is missing, set to
2 channels, muted or refuses to open, or that refuses Bluetooth reports, is left to SDL's rumble (#43). Without the library: the
built-in HD rumble takes over. No controller and no game files needed.
Run: python -B work-profiler/test_renhdrum.py --cc /path/to/gcc [--lib /path/to/renhdrum.dll]
"""
import argparse, os, shutil, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]; WIN = os.name == 'nt'
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--lib', default=str(ROOT / 'redist' / ('renhdrum.dll' if WIN else 'librenhdrum.so')))
a = ap.parse_args()
fake = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#ifdef _WIN32
#define X __declspec(dllexport)
#else
#define X __attribute__((visibility("default")))
#endif
#include "fake.h"
X int g_closed; X void SDL_CloseGamepad(void* p); X Pad g_pad[6]; X volatile int g_bad; X volatile float g_peak[4]; X volatile int g_audio_open; X volatile int g_ch=4, g_there=1, g_busy, g_btno;
static Pad* P(void* p){ Pad* q=p; if(q<g_pad || q>=g_pad+6 || !q->open){ g_bad++; static Pad none; return &none; } return q; }
X unsigned short SDL_GetGamepadVendor(void* p){ return P(p)->vid; }
X unsigned short SDL_GetGamepadProduct(void* p){ return P(p)->pid; }
X int SDL_GetGamepadConnectionState(void* p){ return P(p)->bt? 2 : 1; }
X void* SDL_GetGamepadJoystick(void* p){ return P(p); }
X uint32_t SDL_GetJoystickID(void* p){ return (uint32_t)(P(p)-g_pad)+1; }
X bool SDL_IsJoystickVirtual(uint32_t i){ (void)i; return false; }
X int SDL_GetGamepadType(void* p){ return P(p)->type; }
X const char* SDL_GetGamepadPath(void* p){ return P(p)->path; }
X int16_t SDL_GetGamepadAxis(void* p, int k){ P(p); return k==5? 32767 : 0; }   /* the right trigger held (another button held too would mute its kicks) */
X bool SDL_GetGamepadButton(void* p, int k){ P(p); (void)k; return false; }
X bool SDL_SendJoystickEffect(void* p, const void* d, int n){ Pad* q=P(p); const uint8_t* b=d; if(q->noeffect) return false;
  static const uint8_t z[8]={0,1,0x40,0x40,0,1,0x40,0x40};
  if(n==10 && b[0]==0x10){ if(memcmp(b+2,z,8)){ q->loud++; q->on=1; } else q->on=0; }
  else if(n==64){ int on=0; for(int s=1;s<=17;s+=16) for(int k=0;k<3;k++){ const uint8_t* r=b+s+1+k*5; on|=(r[1]>>2)|(r[2]&15)|(r[3]>>6)|r[4]; } if(on) q->loud++; q->on=on!=0; }
  else if(n==47){ q->state++; if(b[0]&4){ q->trig= b[10]!=0x05 && b[10]!=0; if(q->trig) q->trigs++; } }
  return true; }
X bool SDL_RumbleGamepad(void* p, uint16_t l, uint16_t h, uint32_t ms){ (void)ms; Pad* q=P(p); if(l||h) q->loud++; q->on= l||h; return true; }
X bool SDL_RumbleJoystick(void* p, uint16_t l, uint16_t h, uint32_t ms){ return SDL_RumbleGamepad(p,l,h,ms); }
X bool SDL_InitSubSystem(uint32_t f){ (void)f; return true; }
X void SDL_free(void* p){ free(p); }
X uint32_t* SDL_GetAudioPlaybackDevices(int* n){ uint32_t* r=calloc(3,4); r[0]=7; *n=1; if(g_pad[1].open && g_there){ r[1]=8; *n=2; } return r; }
X const char* SDL_GetAudioDeviceName(uint32_t i){ return i==8? "Speakers (DualSense Wireless Controller)" : "Realtek"; }
X bool SDL_GetAudioDeviceFormat(uint32_t i, void* s, int* f){ int* v=s; v[0]=0x8120; v[1]= i==8? g_ch : 2; v[2]=48000; if(f) *f=480; return true; }
static void (*cb)(void*,void*,int,int); static void* cbu;
X void* SDL_OpenAudioDeviceStream(uint32_t i, const void* s, void (*c)(void*,void*,int,int), void* u){ (void)s; if(i!=8) g_bad++; if(g_busy) return NULL; cb=c; cbu=u; g_audio_open=1; return &cb; }
X bool SDL_ResumeAudioStreamDevice(void* s){ (void)s; return true; }
X bool SDL_PauseAudioStreamDevice(void* s){ (void)s; return true; }
X bool SDL_ClearAudioStream(void* s){ (void)s; return true; }
X void SDL_DestroyAudioStream(void* s){ (void)s; cb=NULL; g_audio_open=0; }
X bool SDL_PutAudioStreamData(void* s, const void* d, int n){ (void)s; const float* f=d; for(int i=0;i<n/4;i++){ float x=fabsf(f[i]); if(!(x<=1)) g_bad++; if(x>g_peak[i&3]) g_peak[i&3]=x; } return true; }
X void fake_pump(void){ void (*c)(void*,void*,int,int)=cb; if(c) c(cbu,&cb,480*16,480*16); }
X void* SDL_hid_open_path(const char* p){ for(int i=0;i<6;i++) if(g_pad[i].open && g_pad[i].path && !strcmp(p,g_pad[i].path)) return g_pad+i; return NULL; }
X int SDL_hid_write(void* h, const uint8_t* b, size_t n){ Pad* q=h; if(!q->open) g_bad++; if(g_btno) return -1; q->state++; if(b[0]==0x36 || b[0]==0x32) q->loud++; return (int)n; }
X int SDL_hid_read_timeout(void* h, uint8_t* b, size_t n, int ms){ (void)h;(void)b;(void)n;(void)ms; return 0; }
X int SDL_hid_close(void* h){ (void)h; return 0; }
X void* SDL_hid_enumerate(unsigned short v, unsigned short p){ (void)v;(void)p; return NULL; }
X void SDL_hid_free_enumeration(void* l){ (void)l; }
X void SDL_CloseGamepad(void* p){ P(p)->open=0; g_closed++; }
X uint64_t SDL_GetGamepadSteamHandle(void* p){ return (uint64_t)P(p)->steam; }
X const char* SDL_GetError(void){ return "pretend"; }
X int SDL_GetVersion(void){ return 3004022; }
'''
header = r'''
typedef struct { unsigned short vid, pid; int bt, type, noeffect; const char* path; volatile int open, loud, on, state, trig, trigs, steam; } Pad;
'''
harness = r'''
#include "rumble_ren.c"
#include "fake.h"
#ifdef _WIN32
#include <windows.h>
#include <process.h>
static HMODULE so; static void* sy(const char* n){ return (void*)GetProcAddress(so,n); }
static unsigned __stdcall th(void* a){ void** p=a; ((PThreadFn)p[0])(p[1]); return 0; }
int plat_thread(PThreadFn f, void* a, size_t s){ static void* k[4][2]; static int n; k[n][0]=(void*)f; k[n][1]=a; return _beginthreadex(NULL,(unsigned)s,th,k[n++],STACK_SIZE_PARAM_IS_A_RESERVATION,NULL)? 0 : -1; }
u64 plat_ns(void){ LARGE_INTEGER f,c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return (u64)((double)c.QuadPart*1e9/(double)f.QuadPart); }
void plat_sleep_ns(i64 n){ Sleep((DWORD)((n+999999)/1000000)); }
void pm_init(PMutex* m){ InitializeSRWLock(&m->l); } void pm_lock(PMutex* m){ AcquireSRWLockExclusive(&m->l); } void pm_unlock(PMutex* m){ ReleaseSRWLockExclusive(&m->l); }
#else
#include <dlfcn.h>
#include <pthread.h>
#include <time.h>
static void* so; static void* sy(const char* n){ return dlsym(so,n); }
static void* th(void* a){ void** p=a; ((PThreadFn)p[0])(p[1]); return NULL; }
int plat_thread(PThreadFn f, void* a, size_t s){ static void* k[4][2]; static int n; k[n][0]=(void*)f; k[n][1]=a; pthread_attr_t t; pthread_attr_init(&t); pthread_attr_setstacksize(&t,s); pthread_t h; return pthread_create(&h,&t,th,k[n++]); }
u64 plat_ns(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (u64)t.tv_sec*1000000000ull+(u64)t.tv_nsec; }
void plat_sleep_ns(i64 n){ struct timespec t={n/1000000000,n%1000000000}; nanosleep(&t,NULL); }
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); } void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); } void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
#endif
void plat_diag_role(const char* r){ (void)r; } int g_verbose; int g_opt_hd_rumble=1;
void logf_(int l, const char* f, ...){ (void)l; if(!getenv("SHOW")) return; va_list v; va_start(v,f); vprintf(f,v); va_end(v); }
void* sdl3_sym(const char* n){ return sy(n); }
static Pad* pd; static volatile int t_silent; int hd_ds_usb_silent(void){ return t_silent; } int sdl3_via_steam(SdlPad* g){ return ((Pad*)g)->steam!=0; } int sdl3_wireless(SdlPad* g){ return ((Pad*)g)->bt; } int sdl3_type(SdlPad* g){ static const int t[]={0,0,1,2,3,4,7,5}; return t[((Pad*)g)->type]; }
static volatile float t_amp; static volatile int t_pulse; int hid_rumble_hd(float v[2][4]){ float t_amp_= !t_pulse || plat_ns()/1000000%200<60? t_amp : 0; for(int s=0;s<2;s++){ v[s][0]=t_amp_; v[s][1]=160; v[s][2]=t_amp_/2; v[s][3]=320; } return t_amp>0; }
static volatile int* bad; static volatile float* peak; static void (*pump)(void);
static SdlPad* L[6]; static int nl; static u64 slow;
static void list(int mask){ nl=0; for(int i=0;i<6;i++) if(mask>>i&1) L[nl++]=(SdlPad*)(pd+i); }
static void run(int ms){ for(int i=0;i<6;i++) pd[i].loud=pd[i].trigs=pd[i].state=0; for(int i=0;i<4;i++) peak[i]=0; for(int t=0;t<ms;t+=10){ rumble_ren_pads(L,nl,-1); pump(); plat_sleep_ns(10000000); } }
static void gone(int i){ for(int k=0;k<nl;k++) if(L[k]==(SdlPad*)(pd+i)) L[k]=L[--nl]; u64 t=plat_ns(); if(rumble_ren_closing((SdlPad*)(pd+i))) pd[i].open=0; t=plat_ns()-t; if(t>slow) slow=t;
  for(int k=0;k<300 && pd[i].open;k++){ rumble_ren_pads(L,nl,-1); plat_sleep_ns(10000000); } if(pd[i].open) (*bad)++; }   /* the next polls close it */
static int cov(int i){ return rumble_ren_covers((SdlPad*)(pd+i)); }
static int fails, n;
#define CHECK(c) do{ n++; if(!(c)){ fails++; printf("FAIL line %d: %s (loud %d %d %d %d %d %d, peaks %.2f %.2f %.2f %.2f, trigger sets %d, bad %d)\n",__LINE__,#c,pd[0].loud,pd[1].loud,pd[2].loud,pd[3].loud,pd[4].loud,pd[5].loud,peak[0],peak[1],peak[2],peak[3],pd[1].trigs,*bad); } }while(0)
int main(int ac, char** av){
#ifdef _WIN32
  so=LoadLibraryA("SDL3.dll");
#else
  so=dlopen(av[2],RTLD_NOW|RTLD_GLOBAL);
#endif
  if(!so){ printf("the stand-in SDL did not load\n"); return 1; }
  pd=sy("g_pad"); bad=sy("g_bad"); peak=sy("g_peak"); *(void**)&pump=sy("fake_pump");
  static const Pad k[6]={{0x057E,0x2009,0,7,0,"/pro"},{0x054C,0x0CE6,0,6,0,"/ds_usb"},{0x054C,0x0CE6,1,6,0,"/ds_bt"},{0x045E,0x0B13,0,3,0,"/xbox"},{0x054C,0x09CC,0,5,0,"/ds4"},{0x057E,0x2009,0,7,1,"/evdev"}};
  memcpy(pd,k,sizeof k); for(int i=0;i<6;i++) pd[i].open=0;
  rumble_ren_start(); for(int i=0;i<300 && !rumble_ren_ready();i++) plat_sleep_ns(10000000);
  if(av[1][0]=='0'){ pd[0].open=1; list(1); run(100); CHECK(rumble_ren_ready()==-1 && !cov(0)); gone(0); rumble_ren_stop(); CHECK(!*bad && !pd[0].open);
    if(fails) return 1; printf("RenHDrum: %d checks PASS without its library (the built-in HD rumble plays)\n",n); return 0; }
  CHECK(rumble_ren_ready()==1);
  /* a Switch Pro Controller */
  pd[0].open=1; list(1); run(200); CHECK(cov(0) && !pd[0].loud); t_amp=0.6f; run(400); CHECK(pd[0].loud>3); t_amp=0; run(200); run(200); CHECK(!pd[0].on && !pd[0].loud);
  t_amp=0.6f; run(100); gone(0); CHECK(!pd[0].open && !pd[0].on); run(200); CHECK(!pd[0].loud);
  /* a Switch 2 Pro Controller: its own reports, and it stops when the game does */
  t_amp=0; pd[0].pid=0x2069; pd[0].open=1; list(1); run(300); CHECK(cov(0) && !pd[0].on); t_amp=0.6f; run(400); CHECK(pd[0].loud>5 && pd[0].on); t_amp=0; run(200); CHECK(!pd[0].on); run(200); CHECK(!pd[0].loud); t_amp=0.6f; run(100); gone(0); CHECK(!pd[0].open && !pd[0].on); pd[0].pid=0x2009;
  /* one that takes no reports, and one behind Steam Input: left to rumble_hd.c and SDL's rumble */
  CHECK(rumble_ren_owns(0x057E,0x2009) && rumble_ren_owns(0x054C,0x0CE6) && !rumble_ren_owns(0x057E,0x2006)); pd[5].open=1; list(1<<5); run(200); CHECK(!cov(5) && !rumble_ren_owns(0x057E,0x2009)); gone(5); list(0); run(60); CHECK(rumble_ren_owns(0x057E,0x2009));
  pd[1].open=1; pd[1].steam=5; list(2); run(300); CHECK(!cov(1) && !rumble_ren_owns(0x054C,0x0CE6) && rumble_ren_owns(0x057E,0x2009)); pd[2].open=1; list(6); run(300); CHECK(rumble_ren_owns(0x054C,0x0CE6) && cov(2)); gone(1); gone(2); pd[1].steam=0;
  /* a DualSense by USB: its motors are sound channels 3 and 4; its triggers kick while held, and let go */
  t_amp=0; pd[1].open=1; list(2); run(600); CHECK(cov(1)); t_pulse=1; t_amp=0.8f; run(1000); CHECK(peak[2]>0.1f && peak[3]>0.1f && pd[1].trigs>0);
  float sp=peak[1]; g_opt_ren_speaker=0; g_opt_ren_trigger=0; t_amp=0; run(400); t_amp=0.8f; run(600); CHECK(peak[2]>0.1f && !pd[1].trigs && sp>0 && peak[1]<=0.001f && !pd[1].trig);
  g_opt_ren_speaker=60; g_opt_ren_trigger=100; t_amp=0; run(500); run(300); CHECK(peak[2]<0.01f && !pd[1].trig); t_amp=0.8f; run(200); gone(1); CHECK(!pd[1].open);
  t_pulse=0;
  /* by Bluetooth: reports of its own */
  t_amp=0; pd[2].open=1; list(4); run(500); CHECK(cov(2)); t_amp=0.8f; run(400); CHECK(pd[2].loud>10); gone(2); run(100);
  /* states in which nobody would feel the DualSense: not RenHDrum's then, and its again once they are over */
  { volatile int *ch=sy("g_ch"), *there=sy("g_there"), *busy=sy("g_busy"), *btno=sy("g_btno"); t_amp=0.5f;
    t_silent=1; pd[1].open=1; list(2); run(900); CHECK(!cov(1)); t_silent=0; run(900); CHECK(cov(1) && peak[2]>0.1f); t_silent=1; run(300); CHECK(!cov(1) && !pd[1].trig); t_silent=0; run(900); CHECK(cov(1)); gone(1);
    *ch=2; pd[1].open=1; list(2); run(1500); CHECK(!cov(1)); gone(1); *ch=4; *there=0; pd[1].open=1; list(2); run(1500); CHECK(!cov(1)); *there=1; run(6000); CHECK(cov(1)); gone(1);
    *busy=1; pd[1].open=1; list(2); run(1500); CHECK(!cov(1)); *busy=0; run(6000); CHECK(cov(1)); gone(1);
    pd[1].pid=0x0DF2; pd[1].open=1; list(2); run(900); CHECK(cov(1) && peak[2]>0.1f); gone(1); pd[1].pid=0x0CE6;
    t_silent=1; pd[2].open=1; list(4); run(500); CHECK(cov(2) && pd[2].loud); t_silent=0; *btno=1; run(4000); run(300); CHECK(!cov(2)); *btno=0; run(12000); CHECK(cov(2) && pd[2].loud); gone(2); }
  /* Xbox and DualShock 4: only when asked, live both ways */
  t_amp=0.5f; pd[3].open=pd[4].open=1; list(8); run(300); CHECK(!cov(3) && !rumble_ren_xbox() && !pd[3].loud);
  g_opt_ren_xbox=1; run(400); CHECK(cov(3) && rumble_ren_xbox() && pd[3].loud>0); g_opt_ren_xbox=0; run(200); CHECK(!cov(3) && !rumble_ren_xbox() && !pd[3].on);
  g_opt_ren_xbox=1; list(16); run(400); CHECK(cov(4) && !cov(3) && pd[4].loud>0); g_opt_ren_xbox=0; run(200); gone(3); gone(4);
  /* two controllers, then only the second plays */
  pd[0].open=pd[2].open=1; list(5); run(500); CHECK(cov(0) && cov(2) && pd[0].loud && pd[2].loud); list(4); run(200); run(300); CHECK(!cov(0) && !pd[0].loud && !pd[0].on && pd[2].loud); gone(0);
  /* plugged in and out again and again, in the middle of a rumble */
  for(int i=0;i<12;i++){ pd[0].open=pd[1].open=1; list(3); run(10+i*12); gone(1); gone(0); } CHECK(!*bad);
  /* the game closes: silent and let go */
  pd[1].open=pd[0].open=1; list(7); run(700); CHECK(cov(1) && cov(0) && cov(2)); t_amp=0; run(60); rumble_ren_stop(); CHECK(!pd[0].on && !pd[1].trig && !cov(0) && !cov(1));
  gone(0); gone(1); gone(2); plat_sleep_ns(100000000); CHECK(!*bad && !pd[0].open && !pd[1].open && !pd[2].open); CHECK(slow<20000000ull);   /* unplugging never holds up the input poll */
  if(fails) return 1; printf("RenHDrum: %d checks PASS\n",n); return 0; }
'''
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
    t = Path(tmp); env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    for k in [k for k in env if k.startswith(('SWR_', 'HOS_'))]: del env[k]
    (t / 'fake.h').write_text(header); (t / 'fake.c').write_text(fake); (t / 'h.c').write_text(harness)
    sdl = t / ('SDL3.dll' if WIN else 'libSDL3.so.0'); exe = t / 'h.exe'; rt = ROOT / 'runtime'
    lib = ['-static'] if WIN else ['-lpthread', '-ldl']
    subprocess.run([a.cc, '-O1', '-shared', '-fPIC', str(t / 'fake.c'), '-o', str(sdl), '-lm'] + (['-static'] if WIN else ['-Wl,-soname,libSDL3.so.0']), check=True, env=env)
    subprocess.run([a.cc, '-O1', '-w', '-fno-strict-aliasing', '-DSWR_HAVE_RENHDRUM', '-I', str(rt), '-I', str(t), str(t / 'h.c'), str(rt / 'renhdrum' / 'renhdrum_recomp_bridge.c'), '-o', str(exe), '-lm'] + lib, check=True, env=env)
    def go(have): return subprocess.run([str(exe), have, str(sdl)], env=env, cwd=tmp, timeout=120).returncode
    r = go('0')
    if os.path.isfile(a.lib):
        shutil.copy2(a.lib, t / ('renhdrum.dll' if WIN else 'librenhdrum.so')); r |= go('1')
    else: print('RenHDrum: its library is not here (%s): only the fallback was checked' % a.lib)
raise SystemExit(1 if r else 0)
