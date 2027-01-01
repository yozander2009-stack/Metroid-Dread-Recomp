// Metroid Dread front end and in-game menu: shared theme, widgets and the settings table.
// Original design: dark translucent panels, cyan lines, red accents, Bahnschrift (a Windows font, not bundled).
#pragma once
#include "imgui.h"
#include <string>
#include <vector>
#include <functional>

namespace ui {

// ---------------------------------------------------------------- colours
extern const ImU32 C_BG0, C_BG1, C_PANEL, C_PANEL_HI, C_LINE, C_CYAN, C_CYAN_DIM, C_RED, C_RED_HI, C_TEXT,
    C_DIM, C_OK, C_WARN, C_BAD;

// ---------------------------------------------------------------- UI language (#123, #128)
// The UI's English texts are the keys: T("Fullscreen") is that text in the UI language, or the English when it has no
// translation. The tables (lang_tables.inc) come from lang/*.po via lang/lang_tool.py. The widgets below translate
// their labels themselves; texts built with fmt() translate the format: fmt(T("Version %s is available"), v).
enum UiLang { LANG_EN, LANG_JA, LANG_FR, LANG_DE, LANG_IT, LANG_ES, LANG_ES_419, LANG_ZH_HANS, LANG_KO, LANG_NL, LANG_PT_BR,
              LANG_RU, LANG_ZH_HANT, LANG_COUNT };
const char* T(const char* en);
std::string T(const std::string& en);
// ui_language: "auto" (or empty) follows the game's language (the "language" setting, 0..17), else a UiLang code
// ("en", "zh_hans", ...). A language whose script no installed font has (Chinese, Japanese, Korean) falls back to English.
void lang_set(const char* ui_language, const char* game_language);
UiLang lang_current();
UiLang lang_requested();                 // before the font fallback
const char* lang_code(UiLang l);
const char* lang_native_name(UiLang l);  // "简体中文"; the English name when no font has its script
UiLang lang_from_game(int game_language);
bool lang_font_available(UiLang l);

// ---------------------------------------------------------------- fonts / style
struct Fonts { ImFont* body = nullptr; ImFont* head = nullptr; };
extern Fonts g_fonts;
void load_fonts(ImGuiIO& io);   // call lang_set first: its script's system font is merged first (Chinese / Japanese glyph shapes)
void apply_style(float scale);
float S(float px);            // px at 1080p -> current scale
extern float g_scale;

// ---------------------------------------------------------------- controller navigation (both UIs)
// Physical button positions, the runtime's order: 0 right face, 1 bottom face, 2 top face, 3 left face, 4 L3, 5 R3,
// 6 L, 7 R, 8 ZL, 9 ZR, 10 +, 11 -, 12 left, 13 up, 14 right, 15 down.
enum NavAction { NAV_CONFIRM, NAV_BACK, NAV_PREV, NAV_NEXT, NAV_PLAY, NAV_COUNT };
extern const char* const NAV_NAMES[NAV_COUNT];
extern const int NAV_DEFAULT[NAV_COUNT];
extern const char* const POSITION_NAMES[16];
struct Nav {
    int bind[NAV_COUNT] = {1, 0, 6, 7, 10};
    bool enabled = true;
    // filled each frame by update()
    bool up = false, down = false, left = false, right = false;   // edge + repeat
    int rep = 0;                                                   // repeats so far of the held direction (0 = first press)
    int page = 0;                                                  // ZL -1 / ZR +1 (edge + repeat), when not bound to a menu action
    bool act[NAV_COUNT] = {};                                      // edge
    bool any_pad = false;                                          // a pad was used last (prompts on)
    void update(unsigned long long phys, int lx, int ly, double now);
    void feed_imgui(ImGuiIO& io);                                  // up/down + confirm/back into ImGui's gamepad nav
    bool reset_hold(double now, unsigned long long phys);          // hold + and - for 3 s: default bindings back
    bool valid() const;
private:
    unsigned long long prev = 0; int dir = 0, pdir = 0, ppage = 0; double next_rep = 0, next_page = 0, reset_t0 = 0;
    bool pm_chord = false;   // + and - were held together: no action from them (the reset gesture)
};
// Confirm and Back are the game's own (one layout for the game and both menus): the positions that do A and B in the
// game's menus, from controller_map and menu_buttons=swap. Previous / next / play bound to one of them are unbound (-1)
void nav_game_layout(int b[NAV_COUNT], int menu_swap, const char* controller_map);
std::string bindings_to_string(const int b[NAV_COUNT]);
bool bindings_from_string(const char* s, int b[NAV_COUNT]);

enum PromptStyle { PROMPT_AUTO, PROMPT_XBOX, PROMPT_PS, PROMPT_NINTENDO, PROMPT_POSITIONS };
PromptStyle prompt_style_from(const char* s);
const char* prompt_style_key(PromptStyle p);
PromptStyle prompt_resolve(PromptStyle p, const char* pad_name);
void draw_prompt(ImDrawList* dl, ImVec2 c, float r, int position, PromptStyle style);
float prompt_bar(const std::vector<std::pair<int, const char*>>& items, PromptStyle style, ImVec2 pos, ImDrawList* dl = nullptr);   // returns width; dl: the window's by default

// ---------------------------------------------------------------- settings table (shared by both UIs)
enum OptType { OPT_BOOL, OPT_CHOICE, OPT_FLOAT, OPT_INT };
enum OptLive { LIVE_YES, LIVE_RESTART, LIVE_GL };   // LIVE_GL: live with OpenGL / Vulkan output, restart with Native Vulkan
struct Choice { const char* value; const char* label; };
struct Opt {
    const char* key; const char* section; const char* label; const char* help;
    OptType type; OptLive live;
    std::vector<Choice> choices;      // OPT_CHOICE
    float lo = 0, hi = 1, step = 1;   // OPT_FLOAT / OPT_INT
    const char* def = "0";
    const char* page = "";
    bool menu = true;                 // shown in the in-game menu
    const char* empty_label = nullptr;   // OPT_INT / OPT_FLOAT: the lowest step stands for an empty value, shown as this
};
const std::vector<Opt>& options();
std::string choice_label(const Opt& o, int i);   // a choice as shown: translated; languages by their own names
const Opt* find_option(const char* key);
extern const char* const DLSS_UP_HELP;   // Upscaling is set to DLSS
void offer_dlss(bool on);   // the DLSS choice of Upscaling: only where it can be used (Windows)
// a choice row for an OPT_CHOICE. A value none of its choices has (fps_limit=165 written in the .ini) shows as
// "Custom (165)" in its place between them and stays until the player changes it. True when changed: *out = the new value
bool row_opt_choice(const char* id, const Opt& o, const std::string& cur, const char* tag, std::string* out);
// its parts: the labels, the shown one's index, and (custom) the hand-set value's place among them or -1
int opt_choice_items(const Opt& o, const std::string& cur, std::vector<std::string>* items, int* custom);

// ---------------------------------------------------------------- row widgets (console-style option rows)
// Every row is one focusable item: up/down moves, left/right (or a click) changes the value.
// vertical controller navigation done here, not by ImGui (whose gamepad nav needs the window to have OS focus):
// every focusable row registers itself (nav_item), and after the frame nav_move(+1 down / -1 up) moves the focus
void nav_frame_begin();
// every clickable item (rows, buttons, tiles, tabs): ImGui::InvisibleButton with an ID unique in this frame. An ID
// already used this frame (one row drawn in two places) gets its own scope instead of sharing, so a click always reaches
// the item under it; with SWR_FE_TEST each such case is written to SWR_FE_RESULT ("ui duplicate id") and stderr (#72)
bool ui_button(const char* id, ImVec2 size, int flags = 0);
void nav_item(bool value = false);   // value: the item uses left/right itself (option rows); others move the focus sideways
// after the frame: the controller's up (-1) / down (+1), left / right (moves sideways only from items that don't use them),
// and page (ZL -1 / ZR +1: a screenful of rows). The ends wrap around
void nav_move(int dir);
void nav_after(int vdir, bool left, bool right, int page);
// the right stick: nav_stick_scroll turns its up/down into pixels this frame, nav_scroll scrolls the focused pane by them
float nav_stick_scroll(int ry, float dt);
void nav_scroll(float dy);
extern bool g_focus_first;   // the next row / big button takes the focus (a page or tab just opened)
// accel: step multiplier for sliders while a direction is held (1, then 4, then 10)
struct RowCtx { bool pad_left = false, pad_right = false; bool confirm = false; int accel = 1; };
int nav_accel(int rep);
extern RowCtx g_row;
bool row_bool(const char* id, const char* label, bool* v, const char* tag = nullptr);
bool row_choice(const char* id, const char* label, int* idx, const std::vector<std::string>& items, const char* tag = nullptr);
bool row_slider(const char* id, const char* label, float* v, float lo, float hi, float step, const char* value_text,
                const char* tag = nullptr);
bool row_button(const char* id, const char* label, const char* value = nullptr, bool primary = false);
void row_text(const char* label, const char* value, ImU32 col = 0);
// a row of small buttons (presets); returns the index picked this frame or -1. active = the one drawn as selected (-1 none)
// active -1 (a value set by hand): before = the item just above it, so left / right go to the ones next to it
int row_chips(const char* id, const char* label, const std::vector<std::string>& items, int active, const char* tag = nullptr, int before = -1);
// a list of game buttons (svc_hid.c: a b x y l r zl zr lstick rstick, comma-separated): one on/off row per button;
// true when a row changed the list
bool row_button_list(const char* id, std::string& list);
int row_buttons(const char* id, const char* label, const std::vector<std::string>& items, const char* detail);   // the button pressed or -1
void row_status(const char* label, const char* value, ImU32 dot);   // row_text with a coloured dot (0: none)
// a taller row for a list of things with pictures (the mod store): the picture (tex 0: an empty frame) on the left, a
// title and two lines of detail, a badge on the right (badge_col 0: cyan). Not translated: the caller's texts as given.
// True when chosen (click, confirm)
bool row_tile(const char* id, ImTextureID tex, float aspect, const char* title, const char* line1, const char* line2, const char* badge, ImU32 badge_col);
// achievements (achievements.c), the same in both menus: the list with what is earned, and a pop-up's box at its top left
void ach_list();
void ach_popup(ImDrawList* dl, ImVec2 a, ImVec2 size, int idx, int n, float alpha);   // idx -1: n were found in a loaded save, -2: n were taken back
void image_row(ImTextureID tex, int w, int h, float max_h);   // a picture, centred, at most max_h tall (not a focus stop)
void help_text(const char* s);
void warn_text(const char* s);   // help_text in red
void text_fit(ImDrawList* dl, ImVec2 c, float w, ImU32 col, const char* t);   // centred on c, smaller when wider than w
void section(const char* title);
void page_title(const char* title, const char* sub);
bool big_button(const char* id, const char* label, ImVec2 size, bool primary = true);
void chamfer_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 fill, ImU32 border, float thick = 1.0f);
void background(ImDrawList* dl, ImVec2 a, ImVec2 b, float t, bool translucent);
void logo(ImDrawList* dl, ImVec2 pos, float size, bool with_tag);
void progress_bar(float frac, ImVec2 size, const char* text);

// helpers
std::string fmt(const char* f, ...);
float game_base_w(bool docked, const char* aspect);
float game_base_h(bool docked, const char* aspect);
std::string res_text(float scale, bool docked, const char* aspect);   // "2.00× (3200 × 1800)"
struct ResPreset { const char* name; float scale; };   // "1080p" -> 1.2 at docked 16:9 (game height 900)
std::vector<ResPreset> res_presets(bool docked, const char* aspect);   // 720p..8K that fit 0.25x-9.6x
int res_preset_index(const std::vector<ResPreset>& v, float scale);    // -1 = custom
int res_preset_before(const std::vector<ResPreset>& v, float scale);   // the first preset above it (row_chips' before)

} // namespace ui
