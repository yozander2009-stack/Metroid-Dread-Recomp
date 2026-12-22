/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* SDL3, loaded at run time (sdl3.c): controllers for both backends and the Play screen, HD rumble's raw HID access, the
   DualSense's USB audio device and the Linux sound output. */
#ifndef SWR_SDL3_H
#define SWR_SDL3_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SdlPad SdlPad;   /* SDL_Gamepad */
int  sdl3_load(void);                 /* 1 = SDL3 is loaded (tried once) */
const char* sdl3_where(void);         /* the file it came from, for the log */
void* sdl3_sym(const char* name);     /* any SDL3 function (rumble_hd.c, audio.c) */
int  sdl3_pads_init(void);            /* the hints and SDL_Init(GAMEPAD), once; 1 = controllers work */
int  sdl3_pads_ok(void);
void sdl3_pads_quit(void);
void sdl3_pump(void);                 /* SDL_PumpEvents */
void sdl3_update(void);               /* SDL_UpdateGamepads: new input and plugged / unplugged pads */
int  sdl3_switch2_blocked(void);   /* Linux: a Switch 2 controller is on USB but its device node is not writable (logged) */
int  sdl3_pad_ids(unsigned* ids, int max);   /* the connected gamepads in SDL's order (connection order) */
/* player 1's controller ([Input] controller_index): its place in the backend's list of open pads, -1 = every pad plays (0,
   or too few pads, or the chosen one is away). Called by the backends' input poll only */
int  sdl3_player1(SdlPad* const* g, int n);
int  sdl3_player1_away(void);         /* 1 = the chosen controller was here and is gone now */
typedef struct { int on, type; unsigned model; char path[300]; } Sdl3Player1;   /* on: one pad was chosen and is here; model: vendor<<16 | product */
int  sdl3_player1_info(int have, Sdl3Player1* o);   /* any thread: its version; fills *o when that isn't `have` */
SdlPad* sdl3_open(unsigned id);
void sdl3_close(SdlPad* g);
int  sdl3_connected(SdlPad* g);
unsigned sdl3_id(SdlPad* g);
const char* sdl3_name(SdlPad* g);
const char* sdl3_name_id(unsigned id);
int  sdl3_button(SdlPad* g, int button);   /* SDL_GamepadButton: 0..14 as SDL2's (south, east, west, north, back, guide,
                                              start, sticks, shoulders, D-pad up/down/left/right), 16..19 the paddles */
int  sdl3_axis(SdlPad* g, int axis);       /* left x/y, right x/y, left/right trigger, -32768..32767 (y down) */
int  sdl3_rumble(SdlPad* g, unsigned short lo, unsigned short hi, unsigned ms);
/* #139: for SDL_GetGamepadMapping's string, 1 = swap south/east, 2 = swap west/north (a Switch 2 Pro Controller on
   the system's Linux driver read by letter; 0 for every other pad). sys_driver: count the system's driver (Linux);
   sys_virtual: count SDL virtual pads (tests) */
int  sdl3_face_fix_for_mapping(const char* mapping, int sys_driver, int sys_virtual);
/* the controller kind in SDL2's SDL_GameControllerType numbers, which the rest of the runtime keeps using (1/2 Xbox,
   3 PS3, 4 PS4, 5 Switch Pro, 7 PS5, 11-13 Joy-Con), and 100 for Switch 2 controllers and GameCube pads (Nintendo
   buttons, but not the Switch Pro's rumble reports: HD rumble leaves them to SDL) */
int  sdl3_type(SdlPad* g);
int  sdl3_type_id(unsigned id);
int  sdl3_family(int type);   /* button-icon family: 1 Xbox or any other, 2 DualShock 4, 3 DualSense, 4 Nintendo */
/* the back buttons (Switch 2 GR/GL, Xbox Elite / DualSense Edge paddles, Steam Deck R4/L4/R5/L5): bit 0 right 1, bit 1
   left 1, bit 2 right 2, bit 3 left 2 */
unsigned sdl3_paddles(SdlPad* g);
unsigned sdl3_paddles_present(SdlPad* g);
int  sdl3_has_gyro(SdlPad* g);   /* SDL reads a gyro from this pad (gyro aim, gyro.c) */
/* [Input] paddle_right / paddle_left / paddle_right2 / paddle_left2 (main.c): the physical button position (0..15,
   controller_map's numbering) a back button presses, -1 none. Returns those position bits */
unsigned long long sdl3_paddle_positions(unsigned paddles);
/* test only: SWR_TEST_VPAD=SECONDS:KIND,... plugs in an SDL virtual controller of that kind (xbox, ps4, ps5, switch,
   switch2; none = unplug) and SECONDS:press=HEX holds those SDL buttons on it (bit n = SDL_GamepadButton n, so
   10000 = the right paddle); called by the backends' polls */
void sdl3_vpad_test(void);
#ifdef __cplusplus
}
#endif
#endif
