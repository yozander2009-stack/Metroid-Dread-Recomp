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
int  sdl3_via_steam(SdlPad* g);       /* 1 = Steam Input's stand-in for a controller */
int  sdl3_wireless(SdlPad* g);        /* 1 = without a cable, 0 = with one, -1 = SDL doesn't know */
const char* sdl3_path(SdlPad* g);     /* the device it is read from, or NULL */
int  sdl3_dualsense(void);            /* any thread: 1 = an open pad is a DualSense read by SDL itself, 2 = one is Steam Input's stand-in */
void rumble_pad(SdlPad* g, unsigned short lo, unsigned short hi);   /* rumble_hd.c: SDL's rumble, where no HD rumble plays the pad */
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
/* ---- SDL video (Linux window for both renderers, Vulkan surface for renderer=vulkan_native, and OpenGL contexts for
   renderer=opengl; backend_linux.c). Resolved apart from the gamepad symbols above, so a missing video symbol never
   takes controllers or audio down. Window handles are SDL_Window*; events are SDL_Event* (runtime/sdl3/include/SDL3/
   SDL_events.h). Call sdl3_video_init() first, then sdl3_app_metadata() and sdl3_window_create(), and sdl3_vk_extensions()
   /vk_surface() only after a Vulkan window was made. The OpenGL wrappers load their own SDL symbols with sdl3_gl_load()
   (an SDL3 built without OpenGL still serves Vulkan and controllers). Setters return 1 on success, 0 on failure (SDL's
   error is logged). A window icon is not wrapped (backend_linux.c does not set one either; the desktop entry has the
   icon). Events from sdl3_poll_event(): SDL_EVENT_QUIT and SDL_EVENT_WINDOW_CLOSE_REQUESTED (SDL can send both on
   close), SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED (resize), SDL_EVENT_WINDOW_HDR_STATE_CHANGED (HDR), focus/move/key/mouse/
   text events. sdl3_pads_init() disables gamepad and joystick events: keep polling the pads through it. */
int  sdl3_video_init(const char* drivers);   /* SDL_InitSubSystem(VIDEO), once; drivers e.g. "wayland,x11" or NULL; 1 = ready */
int  sdl3_video_ok(void);
const char* sdl3_video_driver(void);         /* "wayland", "x11", ... or NULL */
const char* sdl3_error(void);                /* SDL_GetError() */
void sdl3_video_quit(void);
int  sdl3_app_metadata(const char* appname, const char* appversion, const char* appid);   /* Wayland app_id = appid */
void* sdl3_window_create(const char* title, int w, int h, int vulkan, int opengl, int hidden, int resizable);   /* SDL_Window* */
void sdl3_window_destroy(void* window);
int  sdl3_window_size(void* window, int* w, int* h);   /* drawable pixels (SDL_GetWindowSizeInPixels) */
unsigned sdl3_window_id(void* window);       /* SDL_WindowID, to match its events */
int  sdl3_window_show(void* window);
int  sdl3_window_set_title(void* window, const char* title);
int  sdl3_window_set_position(void* window, int x, int y);
int  sdl3_window_set_min_size(void* window, int w, int h);
int  sdl3_window_set_resizable(void* window, int on);
int  sdl3_window_set_fullscreen(void* window, int on);
int  sdl3_window_relative_mouse(void* window, int on);   /* raw movement, cursor hidden/locked (SDL_SetWindowRelativeMouseMode) */
int  sdl3_window_mouse_grab(void* window, int on);
int  sdl3_cursor_show(int on);               /* SDL_ShowCursor / SDL_HideCursor */
void sdl3_mouse_warp(void* window, float x, float y);
int  sdl3_text_input(void* window, int on);  /* Start/StopTextInput for the menu's and plugins' text fields */
int  sdl3_display_bounds(void* window, int* x, int* y, int* w, int* h);   /* the window's display, desktop coordinates */
int  sdl3_window_display_hdr(void* window);  /* display-level HDR enabled; 0 if off or unknown */
double sdl3_display_refresh(void* window);   /* current mode refresh rate in Hz, 0 if unknown */
int  sdl3_display_mode_size(void* window, int* w, int* h);   /* current display mode size in pixels */
const char* sdl3_display_name(void* window);
int  sdl3_vk_extensions(const char* const** names);   /* count; SDL_Vulkan_GetInstanceExtensions (needs a vulkan window) */
int  sdl3_vk_surface(void* window, void* instance, unsigned long long* surface);   /* SDL_Vulkan_CreateSurface */
void sdl3_vk_destroy_surface(void* instance, unsigned long long surface);
int  sdl3_poll_event(void* event);           /* SDL_Event*; 1 = an event was taken */
unsigned sdl3_shift_key(int scancode);       /* the SDL_Keycode a key gives with Shift, 0 = unknown */
int  sdl3_window_hdr(void* window, int* on, float* sdr_white, float* headroom);   /* window HDR properties; 1 = read */
/* OpenGL contexts: loaded apart from the video symbols, so an SDL3 without OpenGL does not disable the Window/Vulkan path */
int  sdl3_gl_load(void);                              /* resolve the SDL_GL_* functions; 1 = ready */
int  sdl3_gl_set_attribute(int attr, int value);      /* SDL_GL_SetAttribute(SDL_GLAttr, value) */
void* sdl3_gl_create_context(void* window);           /* SDL_GL_CreateContext; main thread (makes it current) */
int  sdl3_gl_make_current(void* window, void* context); /* SDL_GL_MakeCurrent; NULL, NULL releases the thread */
int  sdl3_gl_swap_window(void* window);               /* SDL_GL_SwapWindow; main thread, context current */
int  sdl3_gl_set_swap_interval(int interval);         /* SDL_GL_SetSwapInterval */
void* sdl3_gl_get_proc_address(const char* name);     /* SDL_GL_GetProcAddress */
int  sdl3_gl_destroy_context(void* context);          /* SDL_GL_DestroyContext */
#ifdef __cplusplus
}
#endif
#endif
