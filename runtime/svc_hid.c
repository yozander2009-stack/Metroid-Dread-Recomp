/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* hid. Games read the shared memory directly, so we fill it in the real layout (17 entry LIFOs). */
#include <math.h>
#include <ctype.h>
#include "rt.h"
#include "hid_layout.h"

KShmem* kshmem_new(u64 size, const char* name);
u8* kshmem_ptr(KShmem* s);
static KShmem* g_hid_shm;
PadState g_pad;
static u64 g_samp;
static u32 g_style_supported=0x7F;
static KEvent* g_style_ev[10];

static void lifo_push(u8* lifo, u32 esize, const void* state, u32 ssize, u64 samp){
  /* lifo header: unused, buffer_count, tail, count. entries: {u64 sampling_number; state} */
  u64 cnt=17, tail, count; memcpy(&tail,lifo+0x10,8); memcpy(&count,lifo+0x18,8);
  tail=(tail+1)%cnt; u8* e=lifo+0x20+tail*esize;
  memcpy(e,&samp,8); memcpy(e+8,state,ssize);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  memcpy(lifo+8,&cnt,8); memcpy(lifo+0x10,&tail,8); if(count<16) count++; memcpy(lifo+0x18,&count,8);
}

/* npad index: 0..7 = No1..No8, 8 = Handheld (0x20), 9 = Other (0x10) */
static void npad_setup(u8* base, int idx, u32 style, u32 devtype){
  u8* e=base+HO_HidSharedMemory_npad+idx*HS_HidNpadSharedMemoryEntry;
  memcpy(e+HO_HidNpadInternalState_style_set,&style,4);
  u32 jam=0; memcpy(e+HO_HidNpadInternalState_joy_assignment_mode,&jam,4);
  u32 col[3]={1,0xFF323232u,0xFF0A0A0A}; memcpy(e+HO_HidNpadInternalState_full_key_color,col,12);
  u32 jc[5]={1,0xFF3C3C3Cu,0xFF0A0A0A,0xFF3C3C3Cu,0xFF0A0A0A}; memcpy(e+HO_HidNpadInternalState_joy_color,jc,20);
  memcpy(e+HO_HidNpadInternalState_device_type,&devtype,4);
  u64 props=(1ull<<0)|(1ull<<1)|(1ull<<2)|(1ull<<3)|(1ull<<11)|(1ull<<12); /* charging, powered, dual joy... + abxy + plus/minus */
  memcpy(e+HO_HidNpadInternalState_system_properties,&props,8);
  u32 bat[3]={4,4,4}; memcpy(e+HO_HidNpadInternalState_battery_level,bat,12);
  u32 fattr=0; memcpy(e+HO_HidNpadInternalState_applet_footer_ui_attribute,&fattr,4);
  e[HO_HidNpadInternalState_applet_footer_ui_type]=3;   /* pro controller */
}

/* Dread wants almost full tilt for crouching and the Morph Ball (measured: 28000 of 32767 does nothing), so no stick
   setting may take anything from a full push (#180): from STICK_OUT, 80% of the stick's way, on, a dead zone larger than
   the default and a sensitivity below 100 give what the defaults give. They only act on the way there.
   stick_dz_out: the strength (0..32767) of a stick tilted by m with the round dead zone dz (the backends' stick_dz) */
#define STICK_DZ_DEF 7000.0f
#define STICK_OUT 26214.0f
float stick_dz_out(float m, float dz){
  if(m<=dz) return 0;
  float e= dz>STICK_DZ_DEF? STICK_OUT : 0; if(e && e<(dz+32767.0f)/2) e=(dz+32767.0f)/2;
  float out= m<e? (e-STICK_DZ_DEF)/(32767.0f-STICK_DZ_DEF)*((m-dz)/(e-dz)) : dz>STICK_DZ_DEF? (m-STICK_DZ_DEF)/(32767.0f-STICK_DZ_DEF) : (m-dz)/(32767.0f-dz);
  return (out>1.0f? 1.0f : out)*32767.0f; }
/* stick_sensitivity below 100: sens% around the centre, rising to the reading itself at what STICK_OUT gives */
static float stick_fine(float m, float sens){
  float e=(STICK_OUT-STICK_DZ_DEF)/(32767.0f-STICK_DZ_DEF)*32767.0f, r=m/e; if(r>=1.0f) return m;
  return m*(sens+(1.0f-sens)*r*r); }
/* [Input] stick_sensitivity (percent, 100 = as read) changes both sticks after the dead zone (#35): above 100 full tilt
   comes sooner, below 100 small movements are finer (stick_fine). stick_snapback (#54):
   a released stick springs back past the centre for a moment; the game read that as a turn. Within 60 ms of a release
   from a strong push, a left-stick reading in the opposite direction counts as centred */
int g_opt_stick_sens=100, g_opt_snapback=0;
/* [Input] stick_deadzone_right and stick_sensitivity_right: the right stick's own dead zone (read by the backends'
   stick_dz) and sensitivity. -1 (an empty value, the default) = the same as stick_deadzone / stick_sensitivity */
int g_opt_deadzone_r=-1, g_opt_stick_sens_r=-1;
static void stick_post(i32* x, i32* y, int left){
  float fx=(float)*x, fy=(float)*y, m=sqrtf(fx*fx+fy*fy);
  int sens= !left && g_opt_stick_sens_r>0? g_opt_stick_sens_r : g_opt_stick_sens;
  if(sens!=100 && m>0){ float nm= sens<100? stick_fine(m,(float)sens/100.f) : m*(float)sens/100.f; if(nm>32767.f) nm=32767.f; float k=nm/m; fx*=k; fy*=k; m=nm; }
  if(left && g_opt_snapback){ static float dx, dy; static u64 strong_ns, rel_ns; extern u64 plat_ns(void); u64 now=plat_ns();
    /* #54: a bounce stays below ~80% tilt; a real turn reaches full tilt and passes at once */
    if(rel_ns && now-rel_ns<60000000ull && m>0 && m<26000.f && (fx*dx+fy*dy)/m < -0.3f){ fx=fy=0; m=0; }   /* the bounce: centred */
    /* #54: a fast spring-back can go from a strong push straight to the other side between two readings, never near the
       centre: an opposite reading below full tilt right after a strong push is that bounce */
    else if(!rel_ns && strong_ns && now-strong_ns<150000000ull && m>0 && m<26000.f && (fx*dx+fy*dy)/m < -0.3f){ rel_ns=now; fx=fy=0; m=0; }
    else if(m>16000.f){ dx=fx/m; dy=fy/m; strong_ns=now; rel_ns=0; }
    else if(m<6000.f && strong_ns && now-strong_ns<150000000ull && !rel_ns) rel_ns=now; }
  *x=(i32)lrintf(fx); *y=(i32)lrintf(fy); }
/* Keys and the mouse push a stick all the way (the backends set this: 1 = the left stick, 2 = the right): the settings
   above are for a real stick. Scaled down, the movement keys stayed below the tilt the game's menus and crouching want,
   and did nothing there (#179) */
int g_stick_full;
static void sticks_post(i32* lx, i32* ly, i32* rx, i32* ry){
  if(!(g_stick_full&1)) stick_post(lx,ly,1);
  if(!(g_stick_full&2)) stick_post(rx,ry,0); }
/* [Input] dpad_movement (#79): the D-pad moves Samus like a fully tilted left stick (the stick still works; a held D-pad
   direction wins), and the D-pad's own buttons move to the right stick, which Dread doesn't use otherwise */
int g_opt_dpad_move=0;
static void dpad_move(u64* btn, i32* lx, i32* ly, i32 rx, i32 ry){
  const u64 D=0xF000ull;   /* Left 12, Up 13, Right 14, Down 15 */
  u64 b=*btn; int dx=(int)((b>>14)&1)-(int)((b>>12)&1), dy=(int)((b>>13)&1)-(int)((b>>15)&1);
  if(dx||dy){ i32 v=(dx&&dy)? 23170 : 32767; *lx=dx*v; *ly=dy*v; }
  b&=~D;
  if(rx<-16000) b|=1ull<<12; if(ry>16000) b|=1ull<<13; if(rx>16000) b|=1ull<<14; if(ry<-16000) b|=1ull<<15;
  *btn=b; }
/* [Graphics] mirror (mirror mode, gpu_gl.c / snxvk hdr.c flip the 3D picture): while playing, left and right are
   swapped for the game too: both sticks, the D-pad, and with them mouse and gyro aim (the backends turn those into the
   left stick) and the free camera. In the game's menus (title, file select, pause, map, dialogs: main.c
   swr_game_menu), which are not mirrored, the controls stay as they are */
int g_opt_mirror=0;
int swr_mirror_input(void){ extern int swr_game_menu(void); return g_opt_mirror && !swr_game_menu(); }
/* the renderers, at each composite of the 3D picture (gpu_gl.c mir_draw, snxvk hdr.c vk_hdr_draw): 1 = it is flipped. lit:
   the frame had a lighting pass. One without (Samus's death: the room is gone, only she is drawn) goes on as the picture
   before it, or she jumps to the other side in the middle of it; a menu or Game Over ends that. Full-screen videos have
   no such composite. Renderer thread only */
int swr_mirror_picture(int lit){ extern int swr_game_menu(void); static int held; int m=swr_game_menu();
  held= !m && (lit || held);
  { static int tr=-1, last=-1; int s=(lit!=0)|m<<1|held<<2; if(tr<0) tr=getenv("SWR_TRACE_MIRROR")!=NULL;   /* tests */
    if(tr && s!=last){ extern int g_frames; last=s; LOG("mirror: frame %d lit %d menu %d -> %s\n",g_frames,lit!=0,m,held? "flipped" : "as it is"); } }
  return held; }
/* every picture (main.c vi_show_buffer): the game's own health and damage numbers sit beside their enemy in the HUD, which is
   not flipped, so the patched game code (code_118.c) puts them at the mirrored place. NULL: game code made before the patch */
void mirror_frame(void){ extern void* g_code_mod; static volatile int* p; static int tried;
  if(!tried && g_code_mod){ tried=1; if(!getenv("SWR_TEST_NO_MIRROR_NUMBERS")) p=(volatile int*)plat_dl_sym(g_code_mod,"swr_mirror_numbers"); }
  if(p) *p=swr_mirror_input(); }
static i32 neg_axis(i32 v){ return v<=-32767? 32767 : -v; }
static void mirror_input(u64* btn, i32* lx, i32* rx){
  u64 b=*btn, l=(b>>12)&1, r=(b>>14)&1;   /* D-pad Left 12, Right 14 */
  b&=~((1ull<<12)|(1ull<<14)|0xFF0000ull); b|=(l<<14)|(r<<12);   /* the stick-direction bits are set again from the sticks */
  *btn=b; *lx=neg_axis(*lx); *rx=neg_axis(*rx); }
/* [Input] game buttons by name for the controls below: a b x y l r zl zr lstick rstick, comma-separated (the names
   mouse_buttons uses). They work on the game's buttons after controller_map, so a controller, the keyboard and the
   mouse all count. Unknown names are ignored */
static u64 buttons_parse(const char* v){
  static const struct { const char* n; int bit; } N[]={{"a",0},{"b",1},{"x",2},{"y",3},{"lstick",4},{"rstick",5},{"l",6},{"r",7},{"zl",8},{"zr",9}};
  u64 m=0;
  while(*v){ char t[16]; int k=0; while(*v==' ') v++; while(*v && *v!=',' && k<15) t[k++]=(char)tolower((unsigned char)*v++); t[k]=0;
    while(*v && *v!=',') v++; if(*v==',') v++;
    while(k && t[k-1]==' ') t[--k]=0;
    for(unsigned j=0;j<sizeof N/sizeof *N;j++) if(!strcmp(t,N[j].n)) m|=1ull<<N[j].bit; }
  return m; }
/* [Input] toggle_buttons: these buttons toggle instead of being held. A press holds the button down for the game, the
   next press lets it go. While a menu is open (the in-game menu, or the game's own: title, file select, pause, map,
   dialogs; main.c swr_game_menu) they pass through as pressed, and opening one lets go of every held button */
static u64 g_opt_toggle_btn;
static u64 hold_toggle(u64 b){
  extern int ov_is_open(void), swr_game_menu(void);
  static u64 prev, latched;
  u64 down=b;
  if(!g_opt_toggle_btn){ latched=0; prev=down; return b; }
  if(ov_is_open() || swr_game_menu()){
    if(latched){ LOG("input: menu open, toggled buttons let go (%llx)\n",(unsigned long long)latched); latched=0; }
    prev=down; return b; }
  latched^= down & ~prev & g_opt_toggle_btn;   /* a press flips the button */
  latched&= g_opt_toggle_btn;                   /* a button taken off the list lets go */
  prev=down;
  return (b & ~g_opt_toggle_btn) | latched; }
/* [Input] auto_repeat_buttons and auto_repeat_rate: while one of these buttons is down the game sees it pressed and
   let go auto_repeat_rate times a second, starting with a press, for prompts that ask for fast presses. It stops while
   a menu is open (the in-game menu, or the game's own; main.c swr_game_menu): there the button passes through as held */
static u64 g_opt_repeat_btn; static int g_opt_repeat_rate=10;
static u64 auto_repeat(u64 b){
  extern int ov_is_open(void), swr_game_menu(void); extern u64 plat_ns(void);
  static u64 repeating, t0[10];
  if(!g_opt_repeat_btn || ov_is_open() || swr_game_menu()){ repeating=0; return b; }
  u64 now=plat_ns(), half=500000000ull/(u64)g_opt_repeat_rate;
  for(int i=0;i<10;i++){ u64 m=1ull<<i;
    if(!(g_opt_repeat_btn&m) || !(b&m)){ repeating&=~m; continue; }
    if(!(repeating&m)){ repeating|=m; t0[i]=now; }   /* starts with a press */
    if((now-t0[i])/half&1) b&=~m; }
  return b; }
/* ini keys of the controls above (main.c ini_apply hands them on). 1 = the key is one of them */
int hid_ini(const char* k, const char* v){
  if(!strcmp(k,"stick_deadzone_right")){ g_opt_deadzone_r= *v? atoi(v) : -1; if(*v && g_opt_deadzone_r<0) g_opt_deadzone_r=0; if(g_opt_deadzone_r>30000) g_opt_deadzone_r=30000; }
  else if(!strcmp(k,"stick_sensitivity_right")){ g_opt_stick_sens_r= *v? atoi(v) : -1; if(*v && g_opt_stick_sens_r<25) g_opt_stick_sens_r=25; if(g_opt_stick_sens_r>300) g_opt_stick_sens_r=300; }
  else if(!strcmp(k,"toggle_buttons")) g_opt_toggle_btn=buttons_parse(v);
  else if(!strcmp(k,"auto_repeat_buttons")) g_opt_repeat_btn=buttons_parse(v);
  else if(!strcmp(k,"auto_repeat_rate")){ g_opt_repeat_rate=atoi(v); if(g_opt_repeat_rate<2) g_opt_repeat_rate=2; if(g_opt_repeat_rate>15) g_opt_repeat_rate=15; }
  else return 0;
  return 1; }
/* test only: SWR_TEST_TRACE_PAD=1 logs player 1's state as the game gets it (buttons, left and right stick) on every
   change. Inert when unset */
static void pad_trace(u64 btn, i32 lx, i32 ly, i32 rx, i32 ry){
  static int on=-1; static u64 pb=~0ull; static i32 p[4];
  if(on<0) on= getenv("SWR_TEST_TRACE_PAD")!=NULL;
  if(!on || (btn==pb && lx==p[0] && ly==p[1] && rx==p[2] && ry==p[3])) return;
  pb=btn; p[0]=lx; p[1]=ly; p[2]=rx; p[3]=ry;
  LOG("test pad: frame=%d buttons=%llx l=%d,%d r=%d,%d\n",g_frames,(unsigned long long)btn,lx,ly,rx,ry); }
volatile u64 g_hid_shown_btn; volatile i32 g_hid_shown_st[4];   /* what the game sees, for the input display (perf_overlay.c) */
void hid_update(void){
  if(!g_hid_shm) return;
  i32 lx=g_pad.lx, ly=g_pad.ly, rx=g_pad.rx, ry=g_pad.ry;   /* copies: g_pad is only rewritten by the next input poll */
  sticks_post(&lx,&ly,&rx,&ry);
  u8* b=kshmem_ptr(g_hid_shm);
  g_samp++;
  u8 st[0x28]; memset(st,0,sizeof st);
  u64 btn=g_pad.buttons;
  if(swr_mirror_input()) mirror_input(&btn,&lx,&rx);   /* mirror mode: before dpad_movement, so it moves the mirrored way */
  if(g_opt_dpad_move) dpad_move(&btn,&lx,&ly,rx,ry);
  btn=hold_toggle(btn);
  btn=auto_repeat(btn);
  /* sticks also set the stick-direction button bits, like hw */
  if(lx<-16000) btn|=1ull<<16; if(ly>16000) btn|=1ull<<17; if(lx>16000) btn|=1ull<<18; if(ly<-16000) btn|=1ull<<19;
  if(rx<-16000) btn|=1ull<<20; if(ry>16000) btn|=1ull<<21; if(rx>16000) btn|=1ull<<22; if(ry<-16000) btn|=1ull<<23;
  pad_trace(btn,lx,ly,rx,ry);
  g_hid_shown_btn=btn; g_hid_shown_st[0]=lx; g_hid_shown_st[1]=ly; g_hid_shown_st[2]=rx; g_hid_shown_st[3]=ry;
  memcpy(st+HO_HidNpadCommonState_sampling_number,&g_samp,8);
  memcpy(st+HO_HidNpadCommonState_buttons,&btn,8);
  i32 s4[4]={lx,ly,rx,ry}; memcpy(st+HO_HidNpadCommonState_analog_stick_l,s4,16);
  u32 attr=1; memcpy(st+HO_HidNpadCommonState_attributes,&attr,4);   /* IsConnected */
  /* one controller: No1 = pro / dual joycon. Handheld stays disconnected (svc_hid_init) */
  u8* e0=b+HO_HidSharedMemory_npad;
  lifo_push(e0+HO_HidNpadInternalState_full_key_lifo,HS_HidNpadCommonStateAtomicStorage,st,0x28,g_samp);
  lifo_push(e0+HO_HidNpadInternalState_joy_dual_lifo,HS_HidNpadCommonStateAtomicStorage,st,0x28,g_samp);
  lifo_push(e0+HO_HidNpadInternalState_handheld_lifo,HS_HidNpadCommonStateAtomicStorage,st,0x28,g_samp);
  /* unused npads still need a sampling number, the SDK looks at it */
  u8 z[0x28]; memset(z,0,sizeof z); memcpy(z,&g_samp,8);
  for(int i=1;i<10;i++){ u8* e=b+HO_HidSharedMemory_npad+i*HS_HidNpadSharedMemoryEntry;
    lifo_push(e+HO_HidNpadInternalState_full_key_lifo,HS_HidNpadCommonStateAtomicStorage,z,0x28,g_samp);
    if(i==8) lifo_push(e+HO_HidNpadInternalState_handheld_lifo,HS_HidNpadCommonStateAtomicStorage,z,0x28,g_samp); }
  /* six-axis: at rest, gravity down */
  u8 six[HS_HidSixAxisSensorState]; memset(six,0,sizeof six);
  memcpy(six,&g_samp,8); memcpy(six+8,&g_samp,8);
  float acc[3]={0,0,-1}; memcpy(six+HO_HidSixAxisSensorState_acceleration,acc,12);
  float dir[9]={1,0,0, 0,1,0, 0,0,1}; memcpy(six+HO_HidSixAxisSensorState_direction,dir,36);
  u32 sattr=1; memcpy(six+HO_HidSixAxisSensorState_attributes,&sattr,4);
  lifo_push(e0+HO_HidNpadInternalState_full_key_six_axis_sensor_lifo,HS_HidSixAxisSensorStateAtomicStorage,six,sizeof six,g_samp);
  lifo_push(e0+HO_HidNpadInternalState_joy_dual_left_six_axis_sensor_lifo,HS_HidSixAxisSensorStateAtomicStorage,six,sizeof six,g_samp);
  lifo_push(e0+HO_HidNpadInternalState_joy_dual_right_six_axis_sensor_lifo,HS_HidSixAxisSensorStateAtomicStorage,six,sizeof six,g_samp);
  /* touch */
  u8 ts[HS_HidTouchScreenState]; memset(ts,0,sizeof ts); memcpy(ts,&g_samp,8);
  if(g_pad.touch){ u32 cnt=1; memcpy(ts+HO_HidTouchScreenState_count,&cnt,4);
    u8* t=ts+HO_HidTouchScreenState_touches; u64 dt=0; memcpy(t,&dt,8); u32 attr2=0, fid=0; memcpy(t+8,&attr2,4); memcpy(t+12,&fid,4);
    u32 xy[4]={(u32)g_pad.tx,(u32)g_pad.ty,20,20}; memcpy(t+16,xy,16); }
  lifo_push(b+HO_HidSharedMemory_touchscreen+HO_HidTouchScreenSharedMemoryFormat_lifo,HS_HidTouchScreenStateAtomicStorage,ts,sizeof ts,g_samp);
  /* keyboard/mouse/debug pad: only bump the counters */
  u8 kb[HS_HidKeyboardState]; memset(kb,0,sizeof kb); memcpy(kb,&g_samp,8);
  lifo_push(b+HO_HidSharedMemory_keyboard,8+HS_HidKeyboardState,kb,sizeof kb,g_samp);
  u8 ms[HS_HidMouseState]; memset(ms,0,sizeof ms); memcpy(ms,&g_samp,8);
  lifo_push(b+HO_HidSharedMemory_mouse,8+HS_HidMouseState,ms,sizeof ms,g_samp);
  u8 dp[HS_HidDebugPadState]; memset(dp,0,sizeof dp); memcpy(dp,&g_samp,8);
  lifo_push(b+HO_HidSharedMemory_debug_pad,8+HS_HidDebugPadState,dp,sizeof dp,g_samp);
}

static int hid_applet_res(SvcObj* o, IpcCtx* c){
  if(c->cmd==0){ out_copy_h(c,h_new(&g_hid_shm->o)); return 0; }
  return stub_ok(o,c); }

static int hid_vibration_list(SvcObj* o, IpcCtx* c){ (void)o; (void)c; return 0; }   /* IActiveVibrationDeviceList: 0 ActivateVibrationDevice */
static u64 g_hold_type=0, g_comm_mode=0, g_handheld_mode=0;

/* controller rumble: the newest HD rumble value the game sent for each controller (VibrationDeviceHandle: npad id in
   bits 8-15, 0x20 = handheld; device index in bits 16-23, 0 left, 1 right) as {low amplitude, low frequency, high
   amplitude, high frequency}. The backends read player 1's (npad 0 or handheld) as a standard pad's two motors
   (hid_rumble_get). Kept per controller: one slot per side let the zeros the game sends the other npads in the same
   SendVibrationValues batch overwrite player 1's, so nothing rumbled in game (GitHub #20) */
int g_opt_rumble=100;   /* ini [Input] rumble: strength in percent, 0 = off */
#define VIB_PADS 9      /* npads 0..7, then handheld */
static volatile float g_vib[VIB_PADS][2][4]; static volatile u64 g_vib_ns[VIB_PADS][2]; static u64 g_vib_n;
int ride_black(void);   /* rideskip.c: the hidden part of a ride */
volatile int g_rumble_mute;   /* backend: the window is in the background, or the game is closing (#93) */
#define VIB_FLOOR 0.01f      /* below this the game's value counts as silence: a leftover 0.001 the game keeps sending was
                                raised to the 0.1 minimum below and buzzed forever (#93) */
static volatile float g_vib_peak[2];   /* player 1's strongest low / high since the backend last read: a pulse shorter
                                          than the backend's refresh still reaches the motors */
static void vib_set(u32 handle, const float* v){
  u32 npad=(handle>>8)&0xFF, dev=(handle>>16)&0xFF; if(dev>1) dev=1;
  u32 p= npad==0x20? 8 : npad;
  if(p>=VIB_PADS) return;
  for(int i=0;i<4;i++) g_vib[p][dev][i]= v[i]==v[i] && v[i]>0? v[i] : 0;   /* NaN or negative: silent */
  if(g_vib[p][dev][0]<VIB_FLOOR) g_vib[p][dev][0]=0; if(g_vib[p][dev][2]<VIB_FLOOR) g_vib[p][dev][2]=0;
  g_vib_ns[p][dev]=plat_ns();
  if(p==0 || p==8){ if(g_vib[p][dev][0]>g_vib_peak[0]) g_vib_peak[0]=g_vib[p][dev][0]; if(g_vib[p][dev][2]>g_vib_peak[1]) g_vib_peak[1]=g_vib[p][dev][2]; }
  if((g_vib[p][dev][0]>0 || g_vib[p][dev][2]>0) && !g_vib_n++) LOG("input: the game sent its first rumble (npad %u, amplitudes %.2f low / %.2f high; strength in the settings %d%%)\n",npad,v[0],v[2],g_opt_rumble); }
/* the pad's motors, 0..1: the heavy (low-frequency) one takes the stronger low band of player 1's sides, the light one
   the stronger high band, and at least the peak since the last read. A side not refreshed for 200 ms counts as stopped
   (the game stops sending when it ends). A weak effect (beam shots send 0.03) is raised to 0.1, which a pad's motors
   can be felt at; 0 stays 0 */
void hid_rumble_get(float* lo, float* hi){
  u64 now=plat_ns(); float l=g_vib_peak[0], h=g_vib_peak[1];
  g_vib_peak[0]=g_vib_peak[1]=0;
  for(int p=0;p<VIB_PADS;p+=8) for(int d=0;d<2;d++){ if(!g_vib_ns[p][d] || now-g_vib_ns[p][d]>200000000ull) continue;
    if(g_vib[p][d][0]>l) l=g_vib[p][d][0]; if(g_vib[p][d][2]>h) h=g_vib[p][d][2]; }
  float rl=l, rh=h;   /* as the game sent them, for the log below */
  if(l>0 && l<0.1f) l=0.1f;
  if(h>0 && h<0.1f) h=0.1f;
  float s= g_opt_rumble>0 && !g_rumble_mute && !ride_black()? g_opt_rumble/100.0f : 0;
  { /* rumble that never pauses: say once per stretch what the game keeps sending (#93) */
    static u64 on_since; static int said;
    if(s>0 && (rl>0 || rh>0)){ if(!on_since) on_since=now; else if(!said && now-on_since>10000000000ull){ said=1;
        LOG("input: rumble on for 10 s without a pause (the game keeps sending %.3f low / %.3f high)\n",rl,rh); } }
    else { on_since=0; said=0; } }
  { static int said; if(!said && s==0 && (rl>0 || rh>0) && !(g_rumble_mute&2) && !ride_black()){ said=1;   /* #43: a pad that stays still by design */
      LOG("input: the game's rumble is not played: %s\n",g_opt_rumble>0? "the game is in the background" : "it is off in the settings"); } }
  l*=s; h*=s;
  *lo= l>1? 1 : l; *hi= h>1? 1 : h;
  { static int said; if(!said && (*lo>0 || *hi>0)){ said=1; LOG("input: first rumble to the pad (%.2f low / %.2f high)\n",*lo,*hi); } } }

/* HD rumble (rumble_hd.c): player 1's left and right {low amp, low Hz, high amp, high Hz} as the game sent them, the
   strength setting applied, a side not refreshed for 200 ms silent. 1 = something plays */
int hid_rumble_hd(float v[2][4]){
  u64 now=plat_ns(); float s= g_opt_rumble>0 && !g_rumble_mute && !ride_black()? g_opt_rumble/100.0f : 0; int on=0;
  int m=swr_mirror_input();   /* mirror mode: what is felt on the left is on the left of the picture */
  for(int d=0;d<2;d++){ int o= m? 1-d : d, p= g_vib_ns[8][d]>g_vib_ns[0][d]? 8 : 0;
    if(!g_vib_ns[p][d] || now-g_vib_ns[p][d]>200000000ull){ v[o][0]=v[o][2]=0; v[o][1]=160; v[o][3]=320; continue; }
    for(int i=0;i<4;i++) v[o][i]=g_vib[p][d][i];
    v[o][0]*=s; v[o][2]*=s; if(v[o][0]>0.001f || v[o][2]>0.001f) on=1; }
  return on; }

static int hid_disp(SvcObj* o, IpcCtx* c){
  switch(c->cmd){
    case 0: out_obj(c,svcobj_new("IAppletResource",hid_applet_res,0)); return 0;
    case 40: out_copy_h(c,h_new(&kevent_new("xpad id",0)->o)); return 0;         /* AcquireXpadIdEventHandle */
    case 55: case 59: out64(c,0); return 0;                                        /* GetXpadIds: none */
    case 58: case 62: out_copy_h(c,h_new(&kshmem_new(0x1000,"hid lifo")->o)); return 0;
    case 68: case 82: out8(c,1); return 0;                                         /* IsSixAxisSensorFusionEnabled / AtRest */
    case 69: case 70: case 71: case 72: case 73: case 74: case 75: case 76: case 77: case 78: case 79: case 80: case 81: case 83: case 84: case 85: case 86: case 87: case 88: case 89:
      if(c->cmd==71||c->cmd==73||c->cmd==79||c->cmd==84||c->cmd==86||c->cmd==88){ out32(c,0); out32(c,0); } return 0;
    case 100: g_style_supported=in32(c,0); return 0;                               /* SetSupportedNpadStyleSet */
    case 101: out32(c,g_style_supported); return 0;
    case 106: { u32 id=in32(c,0); int i= id==0x20? 8 : id==0x10? 9 : (int)(id&7);
      if(!g_style_ev[i]){ g_style_ev[i]=kevent_new("npad style",0); kobj_ref(&g_style_ev[i]->o); kevent_signal(g_style_ev[i]); }
      out_copy_h(c,h_new(&g_style_ev[i]->o)); return 0; }
    case 108: { u32 id=in32(c,0); u64 led= id<8? (1ull<<id) : 0; out64(c,led); return 0; }   /* GetPlayerLedPattern */
    case 120: g_hold_type=in64(c,8); return 0;
    case 121: out64(c,g_hold_type); return 0;                                      /* GetNpadJoyHoldType */
    case 127: g_handheld_mode=in64(c,8); return 0;
    case 128: out64(c,g_handheld_mode); return 0;                                  /* GetNpadHandheldActivationMode */
    case 129: out32(c,0); return 0;                                                /* GetNpadFullKeyGripColor... */
    case 133: case 134: case 135: case 136: case 137: case 138: out8(c,0); return 0;
    case 200: { u32 h=in32(c,0); u32 dev=(h>>16)&0xFF; out32(c,1); out32(c,dev==0? 1 : 2); return 0; }  /* GetVibrationDeviceInfo: LRA, left/right */
    case 201: { float v[4]; for(int i=0;i<4;i++){ u32 w=in32(c,4+4*i); memcpy(&v[i],&w,4); } vib_set(in32(c,0),v); return 0; }   /* SendVibrationValue(handle, value, aruid) */
    case 206: if(c->nx>=2){ u64 nh=c->x[0].size/4, nv=c->x[1].size/16, n= nh<nv? nh : nv;   /* SendVibrationValues(aruid, handles[], values[]) */
        for(u64 i=0;i<n && i<8;i++){ float v[4]; memcpy(v,GP(c->x[1].addr+i*16),16); vib_set(gr32(c->x[0].addr+i*4),v); } } return 0;
    case 202: { u32 h=in32(c,0), dev=(h>>16)&0xFF, npad=(h>>8)&0xFF, p= npad==0x20? 8 : npad; if(dev>1) dev=1; if(p>=VIB_PADS) p=0;   /* GetActualVibrationValue: what was last sent */
      float v[4]={g_vib[p][dev][0], g_vib[p][dev][1]>0? g_vib[p][dev][1] : 160.f, g_vib[p][dev][2], g_vib[p][dev][3]>0? g_vib[p][dev][3] : 320.f}; outbytes(c,v,16); return 0; }
    case 203: out_obj(c,svcobj_new("IActiveVibrationDeviceList",hid_vibration_list,0)); return 0;
    case 205: case 211: out8(c,1); return 0;                                       /* IsVibrationPermitted / Mounted */
    case 208: out32(c,0); return 0;
    case 400: out8(c,0); return 0;                                                 /* IsUsbFullKeyControllerEnabled */
    case 1000: g_comm_mode=in64(c,8); return 0;
    case 1001: out64(c,g_comm_mode); return 0;
    case 1003: out8(c,0); return 0;
    case 102: case 103: case 104: case 107: case 109: case 122: case 123: case 124: case 125: case 126: case 130: case 131: case 132:
    case 204: case 207: case 209: case 210: case 212:
    case 1002: case 1004:
    case 300: case 301: case 302: case 303: case 304: case 305: case 306: case 307: case 308: case 309: case 310: case 311: case 312: case 313: case 314: case 315: case 316: case 317:
    case 60: case 61: case 63: case 64: case 65: case 66: case 67: case 91:
    case 1: case 11: case 21: case 31: case 32: case 51: case 56: return 0;
  }
  return stub_ok(o,c); }

static SvcObj* new_hid(void){ return svcobj_new("hid",hid_disp,0); }

static int hidsys_disp(SvcObj* o, IpcCtx* c){ (void)o; (void)c; return 0; }

static SvcObj* new_hidsys(void){ return svcobj_new("hid:sys",hidsys_disp,0); }

void svc_hid_init(void){
  g_hid_shm=kshmem_new(0x40000,"hid"); kobj_ref(&g_hid_shm->o);
  u8* b=kshmem_ptr(g_hid_shm);
  npad_setup(b,0,(1u<<0)|(1u<<2),(1u<<0)|(1u<<5));    /* No1: FullKey + JoyDual */
  /* Handheld (index 8) is not connected. It used to be, with the same input as No1: with two controllers that both have
     input Dread keeps opening the system's controller screen (F_8072EAC), which pauses and resumes every movie. A loading
     screen does that on its own thread while the main thread opens and closes movies in the same list: null call (#153) */
  hid_update(); hid_update();
  svc_register("hid",new_hid); svc_register("hid:sys",new_hidsys);
}
