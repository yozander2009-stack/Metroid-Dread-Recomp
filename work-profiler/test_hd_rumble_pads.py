# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""HD rumble with several controllers: the production thread (rumble_hd.c) with stand-in devices. Checked: with no chosen
player 1 controller every one vibrates; with one chosen only that one does, the others get a stop and then nothing, and
SDL's rumble is left to the backend where HD rumble can't tell which device is the chosen pad. No game files.
Run: python -B work-profiler/test_hd_rumble_pads.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--src', type=Path, default=ROOT / 'runtime')   # another version of rumble_hd.c
a = ap.parse_args()
harness = r'''
#include "rumble_hd.c"
#include "sdl3.h"
#include <setjmp.h>
static int t_ren=-1;
static jmp_buf out; static u64 t_now=1000000000ull, t_end; u64 plat_ns(void){ return t_now; } void plat_diag_role(const char* r){ (void)r; }
void plat_sleep_ns(i64 n){ t_now+=(u64)n; if(t_now>=t_end) longjmp(out,1); } void logf_(int l, const char* f, ...){ (void)l;(void)f; } int g_verbose;
int plat_thread(PThreadFn f, void* a, size_t s){ (void)f;(void)a;(void)s; return 0; }
static float t_amp; int hid_rumble_hd(float v[2][4]){ for(int s=0;s<2;s++){ v[s][0]=v[s][2]=t_amp; v[s][1]=160; v[s][3]=320; } return t_amp>0; }
int rumble_ren_start(void){ return -1; } int rumble_ren_ready(void){ return t_ren; } static int t_left; int rumble_ren_owns(unsigned v, unsigned p){ return t_ren==1 && !t_left && (v==0x054C || p==0x2009); }
static Sdl3Player1 t_p1; static int t_ver=1; int sdl3_player1_info(int have, Sdl3Player1* o){ if(have!=t_ver) *o=t_p1; return t_ver; }
/* the devices: loud = reports with vibration, quiet = without, since the last look */
typedef struct { const char* path; unsigned short vid, pid; int bus, here, loud, quiet; } T; static T t[7]={
  {"\\\\?\\HID#pro_a",0x057E,0x2009,2,0,0,0},{"\\\\?\\HID#pro_b",0x057E,0x2009,1,0,0,0},{"\\\\?\\HID#ds_a",0x054C,0x0CE6,2,0,0,0},{"\\\\?\\HID#ds_b",0x054C,0x0CE6,2,0,0,0},
  {"\\\\?\\HID#joy_l",0x057E,0x2006,2,0,0,0},{"\\\\?\\HID#joy_r",0x057E,0x2007,2,0,0,0},{"/dev/hidraw0",0x28DE,0x1205,1,0,0,0}};
static HidInfo* en(unsigned short v, unsigned short p){ (void)p; HidInfo* l=NULL; for(int i=6;i>=0;i--) if(t[i].here && t[i].vid==v){ HidInfo* k=calloc(1,sizeof *k); k->path=(char*)t[i].path; k->vendor_id=v; k->product_id=t[i].pid; k->bus_type=t[i].bus; k->interface_number=2; k->next=l; l=k; } return l; }
static void fr(HidInfo* l){ while(l){ HidInfo* n=l->next; free(l); l=n; } } static void cl(void* h){ (void)h; }
static void* op(const char* p){ for(int i=0;i<7;i++) if(!strcmp(p,t[i].path)) return t+i; return NULL; }
static int wr(void* h, const unsigned char* r, size_t n){ T* d=h; int on=0; static const u8 z[8]={0,1,0x40,0x40,0,1,0x40,0x40};
  if(r[0]==0x10) on=memcmp(r+2,z,8)!=0; else { u32 c=ds_crc(r,138); if(n!=142 || r[138]!=(u8)c || r[141]!=(u8)(c>>24)) printf("FAIL: a DualSense report's checksum\n"),exit(1); for(int i=13;i<77;i++) on|=r[i]!=0; }
  if(on) d->loud++; else d->quiet++; return (int)n; }
static int fe(void* h, const unsigned char* r, size_t n){ T* d=h; if(r[4]) d->loud++; else d->quiet++; return (int)n; }
/* the DualSense's USB sound device: feed() = what its voice coils get is not silent */
static void (*a_cb)(void*, void*, int, int); static float a_sum; static bool a_yes(void* p){ (void)p; return 1; } static bool a_init(u32 f){ (void)f; return 1; } static u32* a_list(int* n){ static u32 id[1]={5}; *n=1; return id; }
static const char* a_name(u32 i){ (void)i; return "DualSense Wireless Controller"; } static void* a_open(u32 i, const SdlSpec* s, void (*f)(void*, void*, int, int), void* u){ (void)i;(void)s;(void)u; a_cb=f; return t; }
static bool a_put(void* s, const void* d, int n){ (void)s; const float* f=d; for(int i=0;i<n/4;i++) a_sum+=fabsf(f[i]); return 1; } static void a_none(void* p){ (void)p; }
static int feed(void){ a_cb(NULL,NULL,48000,0); a_sum=0; a_cb(NULL,NULL,48000,0); return a_sum>1; }
static void* sy(const char* n){ static const struct { const char* n; void* f; } s[]={{"InitSub",a_init},{"PlaybackDevices",a_list},{"DeviceName",a_name},{"OpenAudio",a_open},{"Resume",a_yes},{"PutAudio",a_put},{"SDL_free",a_none},{"Destroy",a_none}};
  for(int i=0;i<8;i++) if(strstr(n,s[i].n)) return s[i].f; return NULL; }
static void run(int ms){ for(int i=0;i<7;i++) t[i].loud=t[i].quiet=0; t_end=t_now+(u64)ms*1000000ull; if(!setjmp(out)) hd_thread(NULL); }
static int loud(void){ int m=0; for(int i=0;i<7;i++) if(t[i].loud) m|=1<<i; return m; } static int quiet(void){ int m=0; for(int i=0;i<7;i++) if(t[i].quiet) m|=1<<i; return m; }
static void pick(unsigned model, int type, const char* path){ memset(&t_p1,0,sizeof t_p1); if(model){ t_p1.on=1; t_p1.model=model; t_p1.type=type; if(path) snprintf(t_p1.path,sizeof t_p1.path,"%s",path); } t_ver++; }
static void here(int m){ t_amp=0; for(int i=0;i<7;i++) t[i].here=m>>i&1; pick(0,0,NULL); run(300); t_amp=0.8f; run(300); }
static int fails, n;
#define CHECK(c) do{ n++; if(!(c)){ fails++; printf("FAIL line %d: %s (loud %x, quiet %x)\n",__LINE__,#c,loud(),quiet()); } }while(0)
#define PRO 0x057E2009u
#define DS 0x054C0CE6u
/* the switch to a chosen pad while everything vibrates: the others stop (their last reports are silent), then get nothing */
#define ONLY(play,stop) do{ run(300); CHECK(quiet()==(stop)); CHECK(loud()==(play)); run(300); CHECK(loud()==(play) && !quiet()); }while(0)
int main(void){
  hdr_enum=en; hdr_free=fr; hdr_open=op; hdr_write=wr; hdr_close=cl; hdr_feature=fe; g_sym=sy; g_opt_deck_pads=1;
  here(0x3); CHECK(loud()==3 && hd_rumble_covers(5,NULL)); pick(PRO,5,"\\\\?\\hid#pro_b"); ONLY(2,1); CHECK(hd_rumble_covers(5,NULL));   /* two Pro Controllers, by path */
  pick(PRO,5,"\\\\?\\HID#PRO_A"); ONLY(1,2); pick(0,0,NULL); run(100); CHECK(loud()==3);                                                  /* the other one; it is away: both */
  pick(PRO,5,"/dev/input/event7"); ONLY(0,3); CHECK(!hd_rumble_covers(5,NULL));                                                            /* which one isn't known: SDL's rumble */
  pick(PRO,5,"\\\\?\\HID#pro_new"); run(300); CHECK(!loud() && !hd_rumble_covers(5,NULL));                                                 /* the chosen one isn't found yet */
  here(0x1); pick(PRO,5,"/dev/input/event7"); run(300); CHECK(loud()==1 && hd_rumble_covers(5,NULL));                                      /* the only one of its kind */
  here(0xC); CHECK(loud()==0xC && hd_rumble_covers(7,NULL)); pick(DS,7,"\\\\?\\HID#ds_b"); ONLY(8,4); CHECK(hd_rumble_covers(7,NULL));      /* two DualSense over Bluetooth */
  here(0x31); pick(0x057E2008u,13,"nintendo_joycons_combined"); ONLY(0x30,1); CHECK(hd_rumble_covers(13,NULL));                            /* a Joy-Con pair, a Pro Controller */
  here(0x45); pick(0x045E0B13u,2,"\\\\?\\HID#xbox"); ONLY(0,0x45); CHECK(!hd_rumble_covers(5,NULL) && !hd_rumble_covers(7,NULL));           /* an Xbox pad: none of them */
  pick(0x28DE11FFu,1,"/dev/input/event3"); ONLY(0x40,0); t_amp=0; run(300); CHECK(!loud() && quiet()==0x40);                               /* the Steam Deck's trackpads */
  here(0); t[2].bus=t[3].bus=1; here(0x5); CHECK(feed() && hd_rumble_covers(7,NULL)); pick(PRO,5,t[0].path); ONLY(1,0); CHECK(!feed() && !hd_rumble_covers(7,NULL));   /* a DualSense by USB: its sound device */
  pick(DS,7,t[2].path); ONLY(0,1); CHECK(feed() && hd_rumble_covers(7,NULL)); here(0xC); CHECK(feed()); pick(DS,7,t[2].path); ONLY(0,0); CHECK(!feed() && !hd_rumble_covers(7,NULL));   /* two of them: SDL's rumble */
  here(0); t_ren=1; here(0x35); CHECK(loud()==0x30 && !hd_rumble_covers(5,NULL) && !hd_rumble_covers(7,NULL) && hd_rumble_covers(13,NULL));          /* RenHDrum plays the Pro Controller and the DualSense: the Joy-Con are left */
  t_left=1; here(0); t[2].bus=2; here(0x5); CHECK(loud()==5 && hd_rumble_covers(5,NULL) && hd_rumble_covers(7,NULL)); t_left=0; run(6000); run(300); CHECK(!loud() && !hd_rumble_covers(5,NULL) && !hd_rumble_covers(7,NULL));   /* behind Steam Input: this plays them, until RenHDrum does */
  if(fails) return 1; printf("HD rumble: %d checks PASS (only the chosen controller vibrates)\n",n); return 0; }
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'h.c'; exe = Path(tmp) / 'h.exe'; c.write_text(harness, encoding='utf-8')
    env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    for k in [k for k in env if k.startswith('SWR_')]: del env[k]
    subprocess.run([a.cc, '-O1', '-w', '-fno-strict-aliasing', '-I', str(a.src), '-I', str(ROOT / 'runtime'), str(c), '-o', str(exe), '-lm'] + (['-static'] if os.name == 'nt' else ['-lpthread']), check=True, env=env)
    raise SystemExit(subprocess.run([str(exe)], env=env).returncode)
