/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Gyro aim: a controller's gyro (DualSense, DualShock 4, Switch Pro / Joy-Con / Switch 2, Steam Deck with Steam Input
   off) aims Samus's 360-degree free aim, the same way mouse free aim does (backend_win32.c / backend_linux.c
   mouse_apply): the game only ever sees its left stick. Dread has no motion controls; svc_hid.c's six-axis state stays
   neutral. The gyro is read through SDL3 (sdl3.c), from the pads the backends poll.
   [Input] gyro_aim: 0 off, 1 on while free aim (the game's L) is held. Nothing holds L for the player: holding L plants
   Samus in place, so a gyro that started free aim by itself would stop her mid-run.
   gyro_sensitivity (percent), gyro_invert_x / gyro_invert_y. The arithmetic is in gyro_math.h. */
#include "rt.h"
#include "sdl3.h"
#include "gyro.h"
#include "gyro_math.h"
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

int g_opt_gyro_aim=0, g_opt_gyro_sens=100, g_opt_gyro_inv_x=0, g_opt_gyro_inv_y=0;

/* SDL_SensorType */
enum { S_GYRO=2, S_GYRO_L=4, S_GYRO_R=6 };
static bool (*s_HasSensor)(void*, int);
static bool (*s_SetSensorEnabled)(void*, int, bool);
static bool (*s_GetSensorData)(void*, int, float*, int);
static float (*s_GetSensorDataRate)(void*, int);
static const char* (*s_GetGamepadPath)(void*);
static unsigned short (*s_GetVendor)(void*); static unsigned short (*s_GetProduct)(void*);
static void* (*s_hid_open_path)(const char*); static int (*s_hid_feature)(void*, const unsigned char*, size_t); static void (*s_hid_close)(void*);
static int g_syms;   /* 0 not looked up, 1 found, -1 missing */
static int syms(void){
  if(!g_syms){
    *(void**)&s_HasSensor=sdl3_sym("SDL_GamepadHasSensor"); *(void**)&s_SetSensorEnabled=sdl3_sym("SDL_SetGamepadSensorEnabled");
    *(void**)&s_GetSensorData=sdl3_sym("SDL_GetGamepadSensorData"); *(void**)&s_GetSensorDataRate=sdl3_sym("SDL_GetGamepadSensorDataRate");
    *(void**)&s_GetGamepadPath=sdl3_sym("SDL_GetGamepadPath"); *(void**)&s_GetVendor=sdl3_sym("SDL_GetGamepadVendor"); *(void**)&s_GetProduct=sdl3_sym("SDL_GetGamepadProduct");
    *(void**)&s_hid_open_path=sdl3_sym("SDL_hid_open_path"); *(void**)&s_hid_feature=sdl3_sym("SDL_hid_send_feature_report"); *(void**)&s_hid_close=sdl3_sym("SDL_hid_close");
    g_syms= s_HasSensor && s_SetSensorEnabled && s_GetSensorData? 1 : -1;
    if(g_syms<0) LOG("input: gyro aim: this SDL3 has no gamepad sensors\n"); }
  return g_syms>0; }

/* the pads whose gyro is on (SDL sends the sensor reports only while it is); type -1 = has none. deck: the Steam
   Deck's own controls, opened a second time as raw HID to switch its IMU on (deck_imu) */
static struct { void* g; int type; void* deck; u64 deck_ns; } g_on[8];

/* Steam Deck: SDL 3.4's Deck driver takes the IMU as always on, but Steam turns it off unless a Steam Input layout
   uses the gyro, and the gyro then reads 0. Its controller settings (feature report: 0, ID_SET_SETTINGS_VALUES 0x87,
   3 bytes per setting) take SETTING_IMU_MODE 0x30 = raw gyro 0x10 | raw accel 0x08, as SDL's Steam Controller
   driver sends. Steam can set it back, so it is sent again every 2 s while gyro aim reads the Deck, and turned off
   when gyro aim stops. SWR_NO_DECK_IMU=1: not sent */
static int deck_imu(int s, int on){
  if(!g_on[s].deck) return 0;
  unsigned char r[65]={0}; r[1]=0x87; r[2]=3; r[3]=0x30; r[4]= on? 0x18 : 0x00;
  int ok=s_hid_feature(g_on[s].deck,r,sizeof r)>=0;
  static int said; if(said<2){ said++; LOG("input: gyro aim: Steam Deck IMU %s%s\n",on? "switched on" : "switched off",ok? "" : " (the write failed)"); }
  return ok; }
static void deck_open(int s){
  static int off=-1; if(off<0){ const char* e=getenv("SWR_NO_DECK_IMU"); off= e && *e=='1'; }
  if(off || !s_GetGamepadPath || !s_GetVendor || !s_GetProduct || !s_hid_open_path || !s_hid_feature || !s_hid_close) return;
  void* g=g_on[s].g; if(s_GetVendor(g)!=0x28DE || s_GetProduct(g)!=0x1205) return;
  const char* p=s_GetGamepadPath(g); if(!p || !*p) return;   /* SDL's HIDAPI Deck driver: the hidraw node / Windows HID path */
  g_on[s].deck=s_hid_open_path(p);
  if(!g_on[s].deck){ LOG("input: gyro aim: could not open the Steam Deck controls (%s) to switch the IMU on\n",p); return; }
  deck_imu(s,1); g_on[s].deck_ns=plat_ns(); }
static void slot_free(int s){
  if(g_on[s].deck){ deck_imu(s,0); s_hid_close(g_on[s].deck); }
  g_on[s].g=NULL; g_on[s].type=0; g_on[s].deck=NULL; g_on[s].deck_ns=0; }
static float g_rate[2]; static float g_best;   /* the strongest turn read since the last gyro_apply: pitch, yaw (rad/s) */
static int g_have;   /* a pad with a gyro was read since the last gyro_apply */

static int pad_slot(void* g){
  for(int i=0;i<8;i++) if(g_on[i].g==g) return i;
  for(int i=0;i<8;i++) if(!g_on[i].g){ g_on[i].g=g; g_on[i].type=0; g_on[i].deck=NULL; g_on[i].deck_ns=0; return i; }
  return -1; }

void gyro_pad_closed(void* g){
  if(g_syms<=0) return;
  for(int i=0;i<8;i++) if(g_on[i].g==g) slot_free(i); }

void gyro_pad_read(SdlPad* gp){
  void* g=gp;
  if(!g) return;
  if(!g_opt_gyro_aim){   /* off: stop the sensor reports of pads that had them */
    for(int i=0;i<8;i++) if(g_on[i].g==g){ if(g_on[i].type>0 && syms()) s_SetSensorEnabled(g,g_on[i].type,0); slot_free(i); }
    return; }
  if(!syms()) return;
  int s=pad_slot(g); if(s<0) return;
  if(!g_on[s].type){
    static const int T[]={S_GYRO,S_GYRO_R,S_GYRO_L};
    g_on[s].type=-1;
    for(int i=0;i<3;i++) if(s_HasSensor(g,T[i]) && s_SetSensorEnabled(g,T[i],1)){ g_on[s].type=T[i]; break; }
    const char* n=sdl3_name(gp);
    if(g_on[s].type>0) LOG("input: gyro aim: %s has a gyro (%s, %.0f reports/s)\n",n? n : "controller",
                         g_on[s].type==S_GYRO? "gyro" : g_on[s].type==S_GYRO_R? "right Joy-Con" : "left Joy-Con",
                         s_GetSensorDataRate? s_GetSensorDataRate(g,g_on[s].type) : 0.0f);
    else LOG("input: gyro aim: %s has no gyro SDL can read\n",n? n : "controller");
    if(g_on[s].type>0) deck_open(s); }
  if(g_on[s].deck){ u64 t=plat_ns(); if(t-g_on[s].deck_ns>2000000000ull){ g_on[s].deck_ns=t; deck_imu(s,1); } }
  if(g_on[s].type<0) return;
  float v[3]={0,0,0};
  if(!s_GetSensorData(g,g_on[s].type,v,3)) return;
  g_have=1;
  float m=v[0]*v[0]+v[1]*v[1];
  if(m>=g_best){ g_best=m; g_rate[0]=v[0]; g_rate[1]=v[1]; } }

/* test only: SWR_TEST_GYRO="FRAME:PITCH,YAW;..." (degrees per second) turns a virtual gyro from that guest frame to
   the next entry, as if a controller with a gyro were connected */
static int gyro_test(float* pitch, float* yaw){
  static const char* s; static int init; static float tp, ty; static int on;
  if(!init){ init=1; s=getenv("SWR_TEST_GYRO"); }
  if(!s) return 0;
  while(*s){ char* e; long f=strtol(s,&e,10); if(e==s || *e!=':' || g_frames<f) break;
    tp=strtof(e+1,&e); if(*e==',') e++; ty=strtof(e,&e); on=1; s= *e==';'? e+1 : e; }
  if(!on) return 0;
  *pitch=tp/57.2957795f; *yaw=ty/57.2957795f;
  return 1; }

static int g_trace=-1;
void gyro_reset(void){ g_best=0; g_rate[0]=g_rate[1]=0; g_have=0; }

void gyro_apply(u64* b, i32* lx, i32* ly, int blocked){
  extern int swr_samus_facing(void), swr_mirror_input(void);
  static GyroPoint p; static int was_manual, aims; static u64 last;   /* aims: this hold of L has aimed (gyro_point_begin) */
  u64 now=plat_ns(); float dt= last? (float)((double)(now-last)*1e-9) : 0.0f; last=now;
  float pitch=g_rate[0], yaw=g_rate[1]; int have=g_have; gyro_reset();
  if(gyro_test(&pitch,&yaw)) have=1;
  if(g_trace<0){ const char* e=getenv("SWR_TRACE_GYRO"); g_trace= e && *e=='1'; }
  if(g_trace && have){ static u64 t; if(now-t>1000000000ull){ t=now; LOG("gyro: pitch %.3f yaw %.3f rad/s, point %.2f,%.2f\n",pitch,yaw,p.vx,p.vy); } }
  if(!g_opt_gyro_aim || blocked || !have){ p.vx=p.vy=0; was_manual=aims=0; return; }
  int manual=(*b>>6)&1;   /* the game's L: free aim (after controller_map, keyboard and mouse) */
  if(manual && !was_manual) p.vx=p.vy=0, aims=0;   /* free aim starts where the controller points now */
  was_manual=manual;
  if(!manual){ p.vx=p.vy=0; return; }
  gyro_point_step(&p,pitch,yaw,dt,g_opt_gyro_sens,g_opt_gyro_inv_x,g_opt_gyro_inv_y);
  if(gyro_point_follow_stick(&p,*lx,*ly)){ aims=1; return; }   /* the stick, pushed past half, aims; the gyro goes on from there */
  if(!aims && gyro_point_mag(&p)>=GYRO_AIM_MIN){ aims=1;
    int face=swr_samus_facing(); if(swr_mirror_input()) face=-face;   /* on the screen, as the stick is here (svc_hid.c swaps it later) */
    float x=p.vx, y=p.vy; gyro_point_begin(&p,face);
    if(g_trace) LOG("gyro: aim starts, turned %.2f,%.2f, facing %d -> point %.2f,%.2f\n",x,y,face,p.vx,p.vy); }
  int sx, sy;
  if(gyro_point_stick(&p,&sx,&sy)){ *lx=sx; *ly=sy;
    { static int said; if(!said){ said=1; LOG("input: gyro aim in use\n"); } } } }
