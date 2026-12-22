/* swr_plugin.h - code mods (plugins) for the Metroid Dread recompilation.

   A mod is a folder in <game>_data/mods/<name>/ with any of:
     mod.json            title, version, and the guest hooks the plugin wants (see below)
     plugin/<file>.dll   plugins: every library here is loaded when the mod is enabled (helpers go elsewhere).
     plugin/<file>.so    Windows loads only the .dll files, Linux only the .so files: one mod folder (and one
                         release zip) can carry both builds of a plugin, and each system takes its own
     romfs/...           game files it replaces (as before)
   Enabled and order: <game>_data/mods/load_order.txt, as for RomFS mods (later = higher priority).

   A plugin exports one function:
     SWR_PLUGIN_EXPORT int swr_plugin_init(const SwrPluginApi* api, uint32_t api_version, const char** message);
   called once at start, before the game is loaded (don't read guest_mem yet: do that in a hook or a callback). Return
   0 to stay loaded, and keep api: the table then stays valid for the whole run. Anything else declines: *message (if
   set) is shown to the player, and the callbacks and hooks the plugin registered are taken back. Its library stays in
   memory, but its api table goes to the next plugin: don't leave a thread running that uses it.
   SWR_PLUGIN_EXPORT exports it on every system (dllexport on Windows, default visibility elsewhere). Build a plugin
   with the system's own compiler and this folder (recompiler/runtime) as an include path, for example:
     Windows: clang -shared -O2 -I <recompiler>/runtime myplugin.c -o myplugin.dll
     Linux:   gcc -shared -fPIC -O2 -fvisibility=hidden -I <recompiler>/runtime myplugin.c -o myplugin.so
   (on Linux, build on a glibc no newer than the players': the Steam Deck's SteamOS, for one)

   ABI rules (so plugins and runtimes of different versions work together):
   - Every table starts with uint32_t size. A field exists only if offsetof(field) + sizeof(field) <= size: use
     SWR_HAS(table, Type, field) before using anything added after version 1. Tables only ever grow at the end.
   - SWR_PLUGIN_API_VERSION goes up when fields are added; nothing is ever removed or changed.
   - Strings are UTF-8 and owned by whoever passes them (copy what you keep).

   Guest hooks. The game code is generated C (one F_<addr> per guest function, labels L_<addr> at block starts),
   built on the player's PC by setup. A mod declares hook points in mod.json, and setup weaves a call to the runtime
   in at each one (when the mod is installed: enabling or disabling it needs no rebuild, an unregistered hook does
   nothing). Installing or updating a mod that changes its hooks makes the Play screen rebuild the game code.
     "hooks": [ { "name": "frame",   "kind": "label", "at": "0x8006A60" },
                { "name": "canfire", "kind": "call",  "at": "0x8853C74" } ]
   kind "label": at the start of the guest block at address "at" (a block start: a function entry, a branch target or
     the instruction after a call). The hook returns SWR_HOOK_CONTINUE, or SWR_HOOK_RETURN: the guest function
     returns at once (set c->x[0] first for a return value). Use SWR_HOOK_RETURN at a function's entry only: further
     in, the stack and the saved registers would not be put back, and x30 may no longer be the return address.
   kind "call": around the call instruction (bl/blr) at "at". SWR_HOOK_CONTINUE makes the call, SWR_HOOK_SKIP skips
     it (set c->x[0] for its result).
   A hook runs on the guest thread that reached it, with that thread's CPU state: guest memory is c->mem (guest
   address a is at c->mem + a), registers c->x[], c->v[] (cpu.h, shipped in recompiler/runtime). Return quickly.

   The Play screen's MODS page reads more of mod.json (all optional; dread_ui/fe_mods.cpp):
     "description", "author", "license"     shown on the mod's own page (ABOUT)
     "repo": "owner/name"                   its GitHub repository: update check, WHAT'S NEW, ABOUT, FOUND A BUG?
     "asset": "MyMod-{version}.zip"         the release file an update installs ({version} = the tag without a "v")
     "changelog": "CHANGELOG.md"            WHAT'S NEW: this file of the repository, else the release's notes
     "folder": "mymod"                      the folder under mods/ that MODS > import (zip or folder) installs it in;
                                            without it: the plugin's name (plugin/mymod.dll), else the zip's name
     "keep": ["seen.txt"]                   never replaced by an update (settings.ini and *.log always are kept)
     "logs": ["mymod*.log"]                 what FOUND A BUG? packs with the game's logs
     "options": [{"key": "debug", "type": "bool", "label": "Debug mode", "help": "...", "default": "0"},
                 {"key": "update_channel", "type": "choice", "label": "Updates", "choices": ["Alpha", "Stable"], "default": "Alpha"}]
                                            rows on the mod's page, saved in settings.ini (setting_get reads them;
                                            in a mod with several plugins, don't setting_set these keys: see there;
                                            "type": bool "1"/"0", choice its text, text). update_channel, if declared,
                                            picks the update: Alpha = the newest release (release candidates too),
                                            Stable (also without the option) = GitHub's latest release
   An update is the asset zip with mod.json at its root (or in one top folder), copied over the mod's folder before
   the game starts; files a previous update installed and the new one no longer has are removed (.mod_files).

   Threads: init, frame, input and exit callbacks on the program's main thread, which is not the game's own thread (the
   game runs meanwhile); on_key on the window's thread;
   menu and HUD callbacks on the render thread (between their begin and end only); hooks on guest threads.
   Synchronise your own state between them. */
#ifndef SWR_PLUGIN_H
#define SWR_PLUGIN_H
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define SWR_EXPORT_ATTR __declspec(dllexport)
#else
#define SWR_EXPORT_ATTR __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#define SWR_PLUGIN_EXPORT extern "C" SWR_EXPORT_ATTR
#else
#define SWR_PLUGIN_EXPORT SWR_EXPORT_ATTR
#endif

#define SWR_PLUGIN_API_VERSION 7   /* 2: on_key; 3: open_url, bug_report; 4: SwrUi page (tab sidebar), row_buttons, row_status, segmented;
                                     5: SwrUi hold_prompt, ring; 6: window_focused; 7: image_create, image_free, menu_open,
                                     SwrUi image, row_image, row_canvas, page_default, disabled */
#define SWR_HAS(table, Type, field) ((table) && (table)->size >= offsetof(Type, field) + sizeof((table)->field))

struct CPU;   /* cpu.h */

enum { SWR_HOOK_CONTINUE = 0, SWR_HOOK_RETURN = 1, SWR_HOOK_SKIP = 1 };
typedef int (*SwrHookFn)(struct CPU* c);

/* the controller state the game is about to read (after the runtime's own mapping of keyboard, mouse and pads) */
typedef struct SwrPad {
    uint32_t size;
    uint64_t buttons;           /* nn::hid NpadButton bits */
    int32_t lx, ly, rx, ry;     /* sticks, -32767..32767 */
} SwrPad;

/* controller buttons (SwrUi.hold_prompt): Switch bit order, as SwrPad.buttons */
enum { SWR_BTN_A = 0, SWR_BTN_B = 1, SWR_BTN_X = 2, SWR_BTN_Y = 3, SWR_BTN_LSTICK = 4, SWR_BTN_RSTICK = 5, SWR_BTN_L = 6, SWR_BTN_R = 7,
       SWR_BTN_ZL = 8, SWR_BTN_ZR = 9, SWR_BTN_PLUS = 10, SWR_BTN_MINUS = 11, SWR_BTN_LEFT = 12, SWR_BTN_UP = 13, SWR_BTN_RIGHT = 14, SWR_BTN_DOWN = 15 };

/* colours of the runtime's theme (SwrUi.color) */
enum { SWR_COL_TEXT, SWR_COL_TEXT_DIM, SWR_COL_ACCENT /* red */, SWR_COL_ACCENT2 /* cyan */, SWR_COL_PANEL, SWR_COL_LINE,
       SWR_COL_GOOD, SWR_COL_WARN, SWR_COL_BAD, SWR_COL_COUNT };

/* text input filters (SwrUi.row_input / input_line) */
enum { SWR_INPUT_ANY = 0, SWR_INPUT_ALNUM = 1 /* letters and digits */, SWR_INPUT_HOSTPORT = 2 /* host:port: letters, digits . : - [ ] / */,
       SWR_INPUT_NUMBER = 3 /* digits, . and - (API 4) */ };
/* With a controller, a row_input opens the menu's on-screen keyboard when the player confirms on it (reaching it is not
   enough), an input_line when it gets the focus: a keypad for SWR_INPUT_NUMBER and SWR_INPUT_HOSTPORT (ABC for letters),
   the full keyboard for the others */

/* Drawing for menu tabs and the HUD, in the runtime's own style. Valid only inside the callback it is passed to.
   Row widgets (menu tabs): one focusable row each, navigated like the built-in tabs (controller, keyboard, mouse);
   they return 1 when the player changed or pressed them this frame. HUD primitives: screen pixels, colours 0xAABBGGRR. */
typedef struct SwrUi {
    uint32_t size;
    float width, height;        /* screen size in pixels */
    float scale;                /* the theme's scale (1 = 1080p): multiply your sizes by it */
    /* menu rows */
    void (*section)(const char* title);
    int  (*row_bool)(const char* id, const char* label, int* value, const char* tag);
    int  (*row_choice)(const char* id, const char* label, int* index, const char* const* items, int count, const char* tag);
    int  (*row_slider)(const char* id, const char* label, float* value, float lo, float hi, float step, const char* value_text, const char* tag);
    int  (*row_button)(const char* id, const char* label, const char* value, int primary);
    void (*row_text)(const char* label, const char* value);
    int  (*row_input)(const char* id, const char* label, char* buf, int buf_size, int filter);   /* 1 = Enter pressed */
    void (*help_text)(const char* text);
    void (*warn_text)(const char* text);
    /* HUD primitives */
    uint32_t (*color)(int which);
    void (*rect)(float x0, float y0, float x1, float y1, uint32_t col, float rounding);
    void (*rect_line)(float x0, float y0, float x1, float y1, uint32_t col, float rounding, float thickness);
    void (*chamfer)(float x0, float y0, float x1, float y1, float cut, uint32_t fill, uint32_t border);
    void (*text)(float x, float y, float size, uint32_t col, const char* text);
    void (*text_size)(float size, const char* text, float* w, float* h);
    /* a one-line text field on the HUD (chat): drawn at x,y, width w; takes the keyboard while focused.
       Returns 1 when Enter was pressed, -1 when the player gave it up (Esc, or a click elsewhere): the field loses focus
       either way. B on the on-screen keyboard closes that keyboard and the field, with 0: the text stays */
    int  (*input_line)(const char* id, float x, float y, float w, char* buf, int buf_size, int focus);
    /* (added in API 2, check with SWR_HAS) text turned 90 degrees counter-clockwise, read bottom to top: x,y is its
       bottom-left corner on screen (the text runs up from y, its letters' tops face left; it takes size px across) */
    void (*text_up)(float x, float y, float size, uint32_t color, const char* text);
    /* (added in API 4, check with SWR_HAS(ui, SwrUi, page)) menu tabs only.
       page: a sidebar entry on the left of the tab, in call order. Returns 1 for the page being shown: draw its rows then,
       until the next page() call. dot: a small coloured circle on the entry (0xAABBGGRR, e.g. color(SWR_COL_GOOD)),
       0 = none. The selection is kept per tab; a tab that never calls page() looks as before. Mouse: click an entry.
       Controller: L / R (LB / RB) go through the pages like the Play screen's sidebar, and on to the next / previous
       tab past the last / first page (API 7; before: ZL / ZR); ZL / ZR scroll. Keyboard: Tab / Shift+Tab. Each page scrolls
       on its own and its first row takes the focus when it opens.
         if (ui->page("player", "Player", 0)) { ...rows... }
         if (ui->page("conn", "Connection", online ? ui->color(SWR_COL_GOOD) : ui->color(SWR_COL_TEXT_DIM))) { ... } */
    int  (*page)(const char* id, const char* title, uint32_t dot);
    /* a label, dim detail text after it (an address), n small buttons on the right. Returns the index pressed this
       frame or -1. Controller: left / right picks the button while the row has the focus, confirm presses it */
    int  (*row_buttons)(const char* id, const char* label, const char* const* buttons, int n, const char* detail);
    void (*row_status)(const char* label, const char* text, uint32_t dot);   /* row_text with a coloured dot (0 = none) */
    /* a segmented switch (HOST | JOIN): *value is the selected index; returns 1 when the player changed it */
    int  (*segmented)(const char* id, const char* label, int* value, const char* const* names, int n);
    /* (added in API 5, check with SWR_HAS(ui, SwrUi, hold_prompt)) HUD and menu tabs.
       hold_prompt: a question the player answers by holding a button, drawn at the bottom centre like a notice (notices
       move up above it), with the button's glyph where the text says {button} (or after the text): the controller's
       button, or its keyboard_map key while the keyboard is in use, inside a ring that fills while it is held.
         if (ui->hold_prompt("swap-2", "Anarqz wants to play as Blue. Hold {button} to accept", SWR_BTN_MINUS, 1.0f, 15.0f) == 1) swap();
       Call it every frame while it should show, with the same id; stop calling it and it is gone (in the next frame).
       Returns 0 while waiting, then once 1 (held for hold_seconds) or -1 (timeout_seconds passed; 0 = no timeout);
       after that it is not drawn and returns 0 while you keep calling with that id: a new prompt needs a frame without
       the call, or a new id. A button already down when it appears must be let go and pressed again. While it shows,
       the game does not get that button (a tap does not open the map), nor after it is accepted until it is released.
       Several at once: the oldest shows, the others return 0 and wait (their timeouts count from their first call).
       In the F1 menu the controller's button is watched (the keyboard drives the menu itself).
       ring: a HUD primitive, an arc from 12 o'clock clockwise for fraction 0..1 of a circle (0xAABBGGRR) */
    int  (*hold_prompt)(const char* id, const char* text, int button, float hold_seconds, float timeout_seconds);
    void (*ring)(float x, float y, float radius, float fraction, uint32_t col, float thickness);
    /* (added in API 7, check with SWR_HAS(ui, SwrUi, image)) images made with SwrPluginApi.image_create.
       Since API 7 the drawing calls (rect, text, image, chamfer ...) draw into the menu tab when called from a tab's
       callback, so they scroll and are clipped with its rows (before: over everything); on the HUD nothing changed.
       image: the part u0,v0 .. u1,v1 (0..1) of the image into the screen rectangle x0,y0 .. x1,y1, multiplied by tint
       (0xAABBGGRR; 0 = white, as drawn): tint's alpha fades it (a pulse). HUD and menu tabs. An id that is not (yet)
       made, or freed, draws nothing. */
    void (*image)(int id, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t tint);
    /* menu tabs: a row as wide as the tab, height px tall (0 = the image's own aspect at that width), not a focus stop.
       cover = 1: the image fills the row, cropped at its long side (a banner background); 0: it fits inside, centred */
    void (*row_image)(int id, float height, int cover);
    /* menu tabs: a full-width area height px tall for your own drawing, not a focus stop. out[4] = x0, y0, x1, y1 of it in
       screen pixels; draw into it with image, rect, text ... right after (they are clipped to the tab). Returns 1 when
       any of it is on screen.
         float r[4]; if (ui->row_canvas("invite", 220 * ui->scale, r)) {
             ui->image(bg, r[0], r[1], r[2], r[3], 0, 0, 1, 1, 0);  ...logo, heading... }
         if (ui->row_button("discord", "Join the Discord server", "OPEN", 1)) api->open_url("https://discord.gg/...");
       page_default: the page (SwrUi.page id) the tab shows until the player picks another; call it before the page()
       calls. Without it the first page shows */
    int  (*row_canvas)(const char* id, float height, float* out);
    void (*page_default)(const char* id);
    /* (added in API 7, check with SWR_HAS(ui, SwrUi, disabled)) disabled(1): the rows after it are greyed out and
       take no focus, no presses and no clicks (the controller skips them), until disabled(0), the next page() call or
       the end of the tab's callback. Drawing calls in that span are dimmed too. Menu tabs only (nothing on the HUD) */
    void (*disabled)(int on);
} SwrUi;

typedef void (*SwrUiFn)(const SwrUi* ui, void* user);
typedef void (*SwrFn)(void* user);
typedef int (*SwrPadFn)(SwrPad* pad, void* user);   /* return 1: the game sees no input this poll */

/* keys (SwrKeyFn): letters and digits as their upper-case ASCII ("T" = 0x54), these for the rest */
enum { SWR_KEY_TAB = 9, SWR_KEY_ENTER = 13, SWR_KEY_ESCAPE = 27, SWR_KEY_SPACE = 32, SWR_KEY_BACKSPACE = 8,
       SWR_KEY_F1 = 0x101 /* .. SWR_KEY_F1 + 11 = F12 */ };
typedef int (*SwrKeyFn)(int key, void* user);   /* return 1: the key is taken (the game and the runtime do not see it) */

typedef struct SwrPluginApi {
    uint32_t size, version;     /* sizeof(SwrPluginApi) of the runtime, its SWR_PLUGIN_API_VERSION */
    const char* runtime_version;    /* "0.6.1"; "dev" when no release is installed */
    const char* game_version;       /* "2.1.0" */
    const char* mod_name;           /* the mod's folder name */
    const char* mod_dir;            /* <game>_data/mods/<name>/ (ends with a slash) */
    const char* data_dir;           /* <game>_data/ */
    const char* save_dir;           /* the game's save files */
    void (*log)(const char* fmt, ...);   /* into the game's .log, prefixed with the mod's name */

    /* settings: <game>_data/mods/<name>/settings.ini, one key=value a line. A mod with more than one plugin: each plugin
       writes settings-<its file's name without .dll / .so>.ini, and settings.ini (the options on the mod's page) gives
       the values the plugin has not set itself.
       get: the value, or def when unset. The text is cut at 511 bytes and good for the next three calls: copy it.
       set: saved at once; no line breaks, no = in the key, at most 128 keys. Any thread */
    const char* (*setting_get)(const char* key, const char* def);
    void (*setting_set)(const char* key, const char* value);

    /* guest */
    uint8_t* guest_mem;             /* guest address a is at guest_mem + a */
    int (*hook)(const char* name, SwrHookFn fn);   /* a hook from mod.json; 0 = ok, -1 = not woven (setup not rerun) */

    /* host callbacks */
    /* (at most 32 of each kind over all plugins) */
    void (*on_frame)(SwrFn fn, void* user);        /* main thread, about 60 times a second at any frame rate */
    void (*on_input)(SwrPadFn fn, void* user);     /* each controller poll (often several a frame), before the game reads it. Windows and Linux */
    void (*on_exit)(SwrFn fn, void* user);         /* the game is closing */

    /* UI */
    void (*menu_tab)(const char* title, SwrUiFn draw, void* user);   /* a tab in the F1 menu, after the built-in ones */
    void (*hud)(SwrUiFn draw, void* user);         /* drawn every frame over the game while the menu is closed */
    void (*notice)(const char* text, float seconds);   /* a short message at the bottom of the screen */
    void (*hud_keyboard)(int on);                  /* the HUD takes keyboard and controller (a chat line is open) */
    int  (*menu_is_open)(void);

    /* version 2 (check with SWR_HAS(api, SwrPluginApi, on_key)) */
    /* a key pressed on the keyboard while the menu is closed and the HUD does not have the keyboard (not repeats).
       Letters, digits, Enter, Tab, Space, Backspace and F2 .. F12; Esc and F1 are the menu's. Windows only so far (elsewhere
       it is never called). Called on the window thread: keep it short (set a flag). A taken key's typed character is
       dropped too. */
    void (*on_key)(SwrKeyFn fn, void* user);

    /* version 3 (check with SWR_HAS(api, SwrPluginApi, bug_report)) */
    void (*open_url)(const char* url);   /* https:// only, in the player's browser */
    /* "Found a bug?": packs this mod's mod.json, settings.ini and the files its mod.json "logs" patterns name, with the
       game's own logs, into <game>/reports/<mod>-bugreport-<time>.zip, shows the folder, and opens a new issue on the
       mod.json "repo" (title prefilled; NULL = "[Bug] "). Returns the zip's path, or NULL when it could not be written
       (or this build has no front end). Main or UI thread; it reads files, so not every frame */
    const char* (*bug_report)(const char* title);
    /* version 6 (check with SWR_HAS(api, SwrPluginApi, window_focused)): 1 while the game's window has the keyboard
       focus (Windows: the active app; Linux X11: FocusIn / FocusOut), else 0. Two games on one PC both read the
       controller and the keyboard: an on_input filter can hold back the one in the background. Systems with one
       window and no focus (Android, headless) always answer 1. Any thread */
    int (*window_focused)(void);
    /* version 7 (check with SWR_HAS(api, SwrPluginApi, image_create)): images for SwrUi.image / row_image.
       image_create: w x h pixels, 4 bytes each, R G B A in that order, rows top to bottom, alpha not premultiplied (as
       stb_image gives a PNG with 4 channels). The pixels are copied: free yours after. Returns the image's id (> 0), or
       0 when w or h is not 1..4096. Any thread; it can be drawn from the next menu or HUD frame. Keep the number of
       images small (a few banners and icons: every one is a texture on the GPU).
       image_free: the id is gone (drawing it draws nothing). Any thread */
    int  (*image_create)(const uint8_t* rgba, int w, int h);
    void (*image_free)(int id);
    /* opens the F1 menu (when closed) on the menu tab with this title (SwrPluginApi.menu_tab), and on its page with
       this SwrUi.page id when not NULL; NULL tab = only open the menu. For a first-time welcome, not unasked during
       play: the menu pauses the player's game. Any thread */
    void (*menu_open)(const char* tab_title, const char* page_id);
} SwrPluginApi;

typedef int (*SwrPluginInit)(const SwrPluginApi* api, uint32_t api_version, const char** message);

#ifdef __cplusplus
}
#endif
#endif
