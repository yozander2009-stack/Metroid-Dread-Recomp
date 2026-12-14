/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* SDL3, loaded at run time, for everything that used SDL2: controllers (backend_win32.c / backend_x11.c and the Play
   screen's dread_ui/fe_sys*.cpp), HD rumble's raw HID access (rumble_hd.c), the DualSense's USB audio device and the
   Linux sound output (audio.c). SDL3 3.4 drives the Switch 2 controllers (Pro, Joy-Con, GameCube), which SDL2 does not
   know (#64: on Linux the Switch 2 Pro sent nothing until Steam re-initialised it on a re-plug): they send no input
   until an init sequence goes to their USB bulk interface, which SDL3 does through libusb. So the bundled SDL3 is built
   with libusb, loaded by SDL3 itself when such a controller is plugged in (libusb-1.0.dll / libusb-1.0.so.0 next to
   it; without it, or without the permission to open the USB device, the Switch 2 pad is just not listed and everything
   else works). Windows: SDL3.dll next to the game. Linux: lib/libSDL3.so.0 next to the game (the AppImage's AppRun
   puts it there), else the system's. */
#include "rt.h"
#include "sdl3.h"
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <dirent.h>
#include <unistd.h>
#include <stdio.h>
#include <time.h>
#endif

static void* g_h; static char g_where[1100];
static int g_tried, g_pads;   /* g_pads: 0 not started, 1 working, -1 failed */
#define F(ret, name, args) static ret (*name) args;
F(bool, s_Init, (unsigned)) F(void, s_QuitSubSystem, (unsigned)) F(bool, s_SetHint, (const char*, const char*)) F(const char*, s_GetError, (void))
F(int, s_GetVersion, (void)) F(void, s_free, (void*)) F(void, s_PumpEvents, (void)) F(void, s_UpdateGamepads, (void))
F(unsigned*, s_GetGamepads, (int*)) F(void*, s_OpenGamepad, (unsigned)) F(void, s_CloseGamepad, (void*)) F(bool, s_GamepadConnected, (void*))
F(unsigned, s_GetGamepadID, (void*)) F(const char*, s_GetGamepadName, (void*)) F(const char*, s_GetGamepadNameForID, (unsigned))
F(bool, s_GetGamepadButton, (void*, int)) F(short, s_GetGamepadAxis, (void*, int)) F(bool, s_RumbleGamepad, (void*, unsigned short, unsigned short, unsigned))
F(int, s_GetGamepadType, (void*)) F(int, s_GetGamepadTypeForID, (unsigned)) F(unsigned short, s_GetGamepadVendor, (void*)) F(unsigned short, s_GetGamepadProduct, (void*))
F(unsigned short, s_GetGamepadVendorForID, (unsigned)) F(unsigned short, s_GetGamepadProductForID, (unsigned)) F(bool, s_GamepadHasButton, (void*, int))
F(void, s_SetGamepadEventsEnabled, (bool)) F(void, s_SetJoystickEventsEnabled, (bool))
#undef F

void* sdl3_sym(const char* n){
  if(!g_h) return NULL;
#ifdef _WIN32
  return (void*)GetProcAddress((HMODULE)g_h,n);
#else
  return dlsym(g_h,n);
#endif
}
const char* sdl3_where(void){ return g_where; }

#ifndef _WIN32
static void* try_dl(const char* dir, const char* name, int global){
  char p[1200]; snprintf(p,sizeof p,"%s%s",dir,name);
  void* h=dlopen(p,RTLD_NOW|(global? RTLD_GLOBAL : RTLD_LOCAL));
  if(h && !global) snprintf(g_where,sizeof g_where,"%s",p);
  return h; }
#endif

int sdl3_load(void){
  if(g_tried) return g_h!=NULL; g_tried=1;
  if(getenv("SWR_NO_SDL")){ LOG("input: SDL turned off (SWR_NO_SDL)\n"); return 0; }
#ifdef _WIN32
  { char p[1200]; snprintf(p,sizeof p,"%sSDL3.dll",g_exedir);
    /* SDL3 loads libusb-1.0.dll by name: Windows looks in the EXE's folder first, where it is */
    g_h=(void*)LoadLibraryA(p); if(g_h) snprintf(g_where,sizeof g_where,"%s",p);
    else { g_h=(void*)LoadLibraryA("SDL3.dll"); if(g_h) snprintf(g_where,sizeof g_where,"SDL3.dll (from the system)"); } }
  if(!g_h){ LOG("input: SDL3.dll not found next to the game: only Xbox (XInput) controllers work\n"); return 0; }
#else
  { /* the game's own copy first (lib/ next to the program, put there by the AppImage), then the system's. libusb is
       loaded first from the same folder and globally, so SDL3's later dlopen("libusb-1.0.so.0") finds that one */
    char dir[1100]; snprintf(dir,sizeof dir,"%slib/",g_exedir);
    void* u=try_dl(dir,"libusb-1.0.so.0",1); (void)u;
    g_h=try_dl(dir,"libSDL3.so.0",0);
    if(!g_h){ g_h=dlopen("libSDL3.so.0",RTLD_NOW|RTLD_LOCAL); if(g_h) snprintf(g_where,sizeof g_where,"libSDL3.so.0 (from the system)"); } }
  if(!g_h){ LOG("input: SDL3 (libSDL3.so.0) not found: keyboard only\n"); return 0; }
#endif
#define L(v,n) *(void**)&v=sdl3_sym(n); if(!v){ LOG("input: %s lacks %s: no controllers through SDL\n",g_where,n); g_h=NULL; return 0; }
  L(s_Init,"SDL_Init") L(s_QuitSubSystem,"SDL_QuitSubSystem") L(s_SetHint,"SDL_SetHint") L(s_GetError,"SDL_GetError") L(s_GetVersion,"SDL_GetVersion")
  L(s_free,"SDL_free") L(s_PumpEvents,"SDL_PumpEvents") L(s_UpdateGamepads,"SDL_UpdateGamepads") L(s_GetGamepads,"SDL_GetGamepads")
  L(s_OpenGamepad,"SDL_OpenGamepad") L(s_CloseGamepad,"SDL_CloseGamepad") L(s_GamepadConnected,"SDL_GamepadConnected") L(s_GetGamepadID,"SDL_GetGamepadID")
  L(s_GetGamepadName,"SDL_GetGamepadName") L(s_GetGamepadNameForID,"SDL_GetGamepadNameForID") L(s_GetGamepadButton,"SDL_GetGamepadButton")
  L(s_GetGamepadAxis,"SDL_GetGamepadAxis") L(s_RumbleGamepad,"SDL_RumbleGamepad") L(s_GetGamepadType,"SDL_GetGamepadType")
  L(s_GetGamepadTypeForID,"SDL_GetGamepadTypeForID") L(s_GetGamepadVendor,"SDL_GetGamepadVendor") L(s_GetGamepadProduct,"SDL_GetGamepadProduct")
  L(s_GetGamepadVendorForID,"SDL_GetGamepadVendorForID") L(s_GetGamepadProductForID,"SDL_GetGamepadProductForID") L(s_GamepadHasButton,"SDL_GamepadHasButton")
  L(s_SetGamepadEventsEnabled,"SDL_SetGamepadEventsEnabled") L(s_SetJoystickEventsEnabled,"SDL_SetJoystickEventsEnabled")
#undef L
  { int v=s_GetVersion(); LOG("input: SDL %d.%d.%d from %s\n",v/1000000,v/1000%1000,v%1000,g_where); }
  return 1; }

int sdl3_pads_ok(void){ return g_pads==1; }
int sdl3_pads_init(void){
  if(g_pads) return g_pads==1;
  if(!sdl3_load()){ g_pads=-1; return 0; }
  { extern void hd_rumble_selftest(void); hd_rumble_selftest(); }
  /* SDL3 reads buttons by position (south, east, west, north) for every controller, Nintendo ones included */
  static const char* const H[][2]={
    {"SDL_JOYSTICK_HIDAPI_PS4","1"},{"SDL_JOYSTICK_HIDAPI_PS5","1"},
    /* PS4/PS5 pads rumble over Bluetooth only in their enhanced report mode: a DualSense felt nothing in game (#20) */
    {"SDL_JOYSTICK_ENHANCED_REPORTS","1"},
    {"SDL_JOYSTICK_HIDAPI_SWITCH","1"},{"SDL_JOYSTICK_HIDAPI_JOY_CONS","1"},{"SDL_JOYSTICK_HIDAPI_COMBINE_JOY_CONS","1"},
    {"SDL_JOYSTICK_HIDAPI_SWITCH2","1"},{"SDL_HIDAPI_LIBUSB","1"},
    {"SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS","1"},
    /* the game polls from its own input thread, not the one that started SDL, and pumps events once a second: RawInput
       (SDL's default for XInput pads on Windows) only updates through window messages and would see no presses. The
       XInput backend and SDL's own device thread do it without them */
    {"SDL_JOYSTICK_RAWINPUT","0"},{"SDL_JOYSTICK_THREAD","1"}};
  for(unsigned i=0;i<sizeof H/sizeof H[0];i++) s_SetHint(H[i][0],H[i][1]);
  if(!s_Init(0x00002000u)){ LOG("input: SDL3 could not start its controllers: %s\n",s_GetError()); g_pads=-1; return 0; }   /* SDL_INIT_GAMEPAD */
  /* nothing reads SDL's event queue: the state is polled, so the events would only pile up */
  s_SetGamepadEventsEnabled(0); s_SetJoystickEventsEnabled(0);
  g_pads=1; return 1; }
void sdl3_pads_quit(void){ if(g_pads==1) s_QuitSubSystem(0x00002000u); g_pads=0; }

void sdl3_pump(void){ if(g_pads==1) s_PumpEvents(); }
void sdl3_update(void){ if(g_pads==1) s_UpdateGamepads(); }
#ifndef _WIN32
/* Linux: SDL3 reaches a Switch 2 controller through libusb, which needs write access to its /dev/bus/usb node. Distros
   give it for known controllers only (SteamOS 3.7's udev rules: Switch Pro hidraw, no Switch 2 USB node). Without it SDL
   leaves the controller out; say so once per plugged-in controller, with the rule that fixes it (#64). Every 5 s at most */
static int g_s2_blocked;
static void switch2_usb_check(void){
  static time_t last; static char seen[64][16]; static int nseen;
  time_t now=time(NULL); if(last && now-last<5) return; last=now;
  DIR* d=opendir("/sys/bus/usb/devices"); if(!d) return;
  int blocked=0; struct dirent* e;
  while((e=readdir(d))){
    if(e->d_name[0]=='.' || strchr(e->d_name,':')) continue;   /* devices only, not their interfaces */
    char p[300], v[16]={0}, pid[16]={0}, bus[16]={0}, dev[16]={0}; FILE* fp;
#define RD(name, buf) snprintf(p,sizeof p,"/sys/bus/usb/devices/%s/" name,e->d_name); \
    if((fp=fopen(p,"r"))){ if(!fgets(buf,sizeof buf,fp)) buf[0]=0; fclose(fp); } buf[strcspn(buf,"\n")]=0;
    RD("idVendor", v) if(strcmp(v,"057e")) continue;
    RD("idProduct", pid)
    if(strcmp(pid,"2066") && strcmp(pid,"2067") && strcmp(pid,"2068") && strcmp(pid,"2069") && strcmp(pid,"2073")) continue;
    RD("busnum", bus) RD("devnum", dev)
#undef RD
    snprintf(p,sizeof p,"/dev/bus/usb/%03d/%03d",atoi(bus),atoi(dev));
    if(access(p,R_OK|W_OK)==0) continue;
    blocked=1;
    char key[16]; snprintf(key,sizeof key,"%s:%s",bus,dev); int i;
    for(i=0;i<nseen;i++) if(!strcmp(seen[i],key)) break;
    if(i<nseen) continue;
    if(nseen<64) strcpy(seen[nseen++],key);
    LOG("input: a Switch 2 controller (057e:%s) is plugged in, but %s is not writable for this user, so SDL3 cannot start it "
        "over USB and it stays unlisted. To allow it, add this line as /etc/udev/rules.d/70-switch2-controllers.rules and "
        "plug it in again:\n  SUBSYSTEM==\"usb\", ATTRS{idVendor}==\"057e\", ATTRS{idProduct}==\"20[6-7][0-9]\", TAG+=\"uaccess\"\n",pid,p);
  }
  closedir(d); g_s2_blocked=blocked; }
int sdl3_switch2_blocked(void){ return g_s2_blocked; }
#else
int sdl3_switch2_blocked(void){ return 0; }
#endif
int sdl3_pad_ids(unsigned* ids, int max){
  if(g_pads!=1) return 0;
#ifndef _WIN32
  switch2_usb_check();
#endif
  int n=0; unsigned* l=s_GetGamepads(&n); if(!l) return 0;
  if(n>max) n=max; memcpy(ids,l,sizeof(unsigned)*(size_t)n); s_free(l); return n; }
SdlPad* sdl3_open(unsigned id){ return g_pads==1? (SdlPad*)s_OpenGamepad(id) : NULL; }
void sdl3_close(SdlPad* g){ if(g && g_pads==1) s_CloseGamepad(g); }
int sdl3_connected(SdlPad* g){ return g && s_GamepadConnected(g); }
unsigned sdl3_id(SdlPad* g){ return g? s_GetGamepadID(g) : 0; }
const char* sdl3_name(SdlPad* g){ return g? s_GetGamepadName(g) : NULL; }
const char* sdl3_name_id(unsigned id){ return g_pads==1? s_GetGamepadNameForID(id) : NULL; }
int sdl3_button(SdlPad* g, int b){ return g && s_GetGamepadButton(g,b); }
int sdl3_axis(SdlPad* g, int a){ return g? s_GetGamepadAxis(g,a) : 0; }
int sdl3_rumble(SdlPad* g, unsigned short lo, unsigned short hi, unsigned ms){ return g && s_RumbleGamepad(g,lo,hi,ms); }

static int type2(int t3, unsigned short vid, unsigned short pid){
  if(vid==0x057E && (pid==0x2066 || pid==0x2067 || pid==0x2068 || pid==0x2069 || pid==0x2073)) return 100;   /* Switch 2 */
  switch(t3){   /* SDL_GamepadType -> SDL_GameControllerType */
    case 2: return 1;  case 3: return 2;  case 4: return 3;  case 5: return 4;  case 6: return 7;   /* Xbox 360 / One, PS3, PS4, PS5 */
    case 7: return 5;  case 8: return 11; case 9: return 12; case 10: return 13;                    /* Switch Pro, Joy-Con L / R / pair */
    case 11: return 100;                                                                             /* GameCube */
    default: break; }                                                                                /* unknown, standard, Steam */
  /* SDL left the kind open (virtual test pads, some mappings): by maker / model */
  if(vid==0x045E) return 2;
  if(vid==0x054C) return pid==0x0CE6 || pid==0x0DF2? 7 : pid==0x0268? 3 : 4;
  if(vid==0x057E) return pid==0x2006? 11 : pid==0x2007? 12 : 5;
  return 0; }
int sdl3_type(SdlPad* g){ return g? type2(s_GetGamepadType(g),s_GetGamepadVendor(g),s_GetGamepadProduct(g)) : 0; }
int sdl3_type_id(unsigned id){ return g_pads==1? type2(s_GetGamepadTypeForID(id),s_GetGamepadVendorForID(id),s_GetGamepadProductForID(id)) : 0; }
int sdl3_family(int t){ return t==4||t==3? 2 : t==7? 3 : t==5||t==11||t==12||t==13||t==100? 4 : 1; }

unsigned sdl3_paddles(SdlPad* g){
  unsigned r=0; if(!g) return 0;
  for(int i=0;i<4;i++) if(s_GetGamepadButton(g,16+i)) r|=1u<<i;   /* SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1.. */
  return r; }
unsigned sdl3_paddles_present(SdlPad* g){
  unsigned r=0; if(!g) return 0;
  for(int i=0;i<4;i++) if(s_GamepadHasButton(g,16+i)) r|=1u<<i;
  return r; }
unsigned long long sdl3_paddle_positions(unsigned paddles){
  extern int g_opt_paddle[4]; unsigned long long b=0;
  for(int i=0;i<4;i++) if((paddles>>i&1) && g_opt_paddle[i]>=0 && g_opt_paddle[i]<16) b|=1ull<<g_opt_paddle[i];
  return b; }

/* ---------------------------------------------------------------- test: virtual controllers (SWR_TEST_VPAD) */
typedef struct {
  unsigned version; unsigned short type, padding, vendor_id, product_id, naxes, nbuttons, nballs, nhats, ntouchpads, nsensors, padding2[2];
  unsigned button_mask, axis_mask; const char* name; const void* touchpads; const void* sensors;
  void* userdata; void* fn[8];
} VDesc;   /* SDL_VirtualJoystickDesc, 136 bytes on 64-bit */
void sdl3_vpad_test(void){
  static const char* plan; static int init, next; static unsigned cur; static void* joy; static u64 t0;
  static unsigned (*attach)(const VDesc*); static bool (*detach)(unsigned); static void* (*jopen)(unsigned); static void (*jclose)(void*);
  static bool (*setb)(void*, int, bool);
  if(!init){ init=1; plan=getenv("SWR_TEST_VPAD"); if(!plan || g_pads!=1){ plan=NULL; return; }
    *(void**)&attach=sdl3_sym("SDL_AttachVirtualJoystick"); *(void**)&detach=sdl3_sym("SDL_DetachVirtualJoystick");
    *(void**)&jopen=sdl3_sym("SDL_OpenJoystick"); *(void**)&jclose=sdl3_sym("SDL_CloseJoystick"); *(void**)&setb=sdl3_sym("SDL_SetJoystickVirtualButton");
    if(!attach || !detach || !jopen || !jclose || !setb){ LOG("test vpad: SDL has no virtual joysticks\n"); plan=NULL; return; } t0=plat_ns(); }
  if(!plan) return;
  const char* p=plan; for(int i=0;i<next && p;i++){ p=strchr(p,','); if(p) p++; }
  if(!p || !*p) return;
  double at=atof(p); if((plat_ns()-t0)/1e9<at) return;
  const char* k=strchr(p,':'); next++; if(!k) return; k++;
  if(!strncmp(k,"press=",6)){   /* hold these SDL buttons on the virtual pad */
    unsigned m=(unsigned)strtoul(k+6,NULL,16);
    if(joy){ for(int b=0;b<20;b++) setb(joy,b,(m>>b)&1); LOG("test vpad: buttons %x held\n",m); }
    return; }
  if(cur){ if(joy){ jclose(joy); joy=NULL; } detach(cur); cur=0; }
  unsigned short vid=0, pid=0;
  if(!strncmp(k,"xbox",4)){ vid=0x045e; pid=0x0b00; }        /* Xbox Elite Series 2: has paddles */
  else if(!strncmp(k,"ps4",3)){ vid=0x054c; pid=0x09cc; }
  else if(!strncmp(k,"ps5",3)){ vid=0x054c; pid=0x0ce6; }
  else if(!strncmp(k,"switch2",7)){ vid=0x057e; pid=0x2069; }
  else if(!strncmp(k,"switch",6)){ vid=0x057e; pid=0x2009; }
  if(!vid){ LOG("test vpad: unplugged\n"); return; }
  VDesc d; memset(&d,0,sizeof d); d.version=(unsigned)sizeof d; d.type=1; d.naxes=6; d.nbuttons=20; d.vendor_id=vid; d.product_id=pid;
  d.button_mask=0xFFFFFu & ~(1u<<15); d.axis_mask=0x3F; d.name=k;   /* every button but misc1, the four paddles included */
  cur=attach(&d); joy= cur? jopen(cur) : NULL;
  LOG("test vpad: %.*s plugged in (SDL id %u, %s)\n",(int)strcspn(k,","),k,cur,cur? "ok" : s_GetError()); }
