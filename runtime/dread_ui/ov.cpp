// In-game menu: F1, Esc (or the controller shortcut) opens it over the running game. OpenGL: drawn with Dear ImGui's OpenGL3
// backend on the GL thread just before the swap (glq.c). Native Vulkan: ov_vk_frame hands ImGui's triangles to the
// renderer's menu pass (snxvk ui.c vk_ov_draw) at each present. The game keeps running at normal speed; while the menu is open it gets neutral
// input, and after closing it gets input again only once every button is released (no stuck buttons).
// Threads: window thread -> ov_wndproc (keyboard, mouse); main thread -> ov_pad (controller, open/close, settings snapshot);
// GL thread -> ov_gl_frame (drawing). They meet in g_q under its mutex. The window side: ov_wndproc on Windows, the
// ov_input_* functions from the X11 backend on Linux (Steam Deck: touch arrives as the mouse).
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#ifndef APIENTRY
#define APIENTRY
#endif
#include <mutex>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <functional>
#include <atomic>
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_opengl3.h"
#include "../achievements.h"
#include "ui.h"
#include "../plugin/swr_plugin.h"
void osk_input_was_pad(bool pad);                       // osk.cpp: the menu's on-screen keyboard
bool osk_pad_last(); bool osk_open(); bool osk_open_for(ImGuiID id);
int osk_field(const char* label, char* buf, int cap, int filter, bool open, bool hud);
void osk_frame_begin(); void osk_nav(bool up, bool down, bool left, bool right, const bool act[ui::NAV_COUNT], int page, int face);
bool osk_key(ImGuiKey key); bool osk_char(unsigned c); void osk_mouse(float x, float y, int button, int down);
void osk_draw(float W, float H, const std::function<void(ImVec2)>& prompts);

extern "C" { const char* save_backup_status(const char** last); }   // save_guard.inc
extern "C" { int cheats_count(void); const char* cheats_name(int); int cheats_is_on(int); int cheats_is_master(int); int cheats_is_builtin(int); int cheats_kind(int); void cheats_set(int, int); }   // runtime cheats.c
extern "C" { extern volatile int g_freeze_req; void swr_freeze_toggle(const char* by); }   // main.c: freeze game (#129)
extern "C" { int photo_active(void); int photo_bar(void); const char* photo_flash(void); void photo_toggle(const char* by); int photo_hud_shown(void); float photo_fov(void); int photo_scale(void); void photo_hold(int on); extern const char* (*g_ui_tr)(const char*); }   // photo.c
#ifdef _WIN32
extern "C" int backend_gpu_amd(void);   // backend_win32.c
extern "C" int g_rt_supported;   // main.c, set by snxvk_glue.c: the Native Vulkan device can ray-trace (ray-traced AO row)
#else
static int backend_gpu_amd(void) { return 0; }
#endif
extern "C" { int rando_scan(void); const char* rando_name(int); const char* rando_running(void); const char* rando_chosen(void); int rando_choose(const char*); void rando_restart(void); int rdv_remote_state(void); }   // runtime svc_fs.c / svc_launcher.c / rdv_remote.c
extern "C" { int plugin_tab_count(void); const char* plugin_tab_title(int); void plugin_tab_draw(int, const SwrUi*); int plugin_hud_count(void);
             void plugin_hud_draw(const SwrUi*); int plugin_hud_keyboard(void); int plugin_key(int); }   // runtime plugin/plugin.c
extern "C" { int prompts_kb_last(void); void prompts_kb_now(int[16]); void prompts_parse_map(const char*, int[16]); int prompts_position(int, const int[16], int);
             void prompts_key_label(int, char[8]); int backend_pad_family_live(void); int prompts_game_family(void); extern int g_opt_menu_swap, g_opt_remap_in_menus; extern char g_opt_kb_map[]; extern char g_opt_pad_map[]; }   // runtime prompts.c, main.c (hold prompts' glyphs)
extern "C" { int practice_state(void); int practice_dead(void); int practice_do(int, int, int); void practice_want_readout(void); void practice_status(char*, int); void practice_readout(char*, int);
             int practice_area_count(void); const char* practice_area_name(int); const char* practice_area_id(int); int practice_warp_count(int);
             const char* practice_warp_label(int, int); int practice_boss_count(void); const char* practice_boss_name(int);
             int practice_item_count(void); const char* practice_item_name(int); }   // runtime practice.c
extern "C" { void game_restart(int to_play_screen); void ov_notice(const char* text, float seconds); }   // svc_launcher.c: restart the game (#146)
extern "C" { int amiibo_count(void); const char* amiibo_name(int); const char* amiibo_status(void); int amiibo_place(int); const char* amiibo_dir(void); void amiibo_rescan(void); }   // runtime amiibo.c

extern "C" {
void settings_queue(const char* k, const char* v);
const char* settings_get(const char* k, const char* def);
void backend_window_size(int* w, int* h);
void* backend_gl_proc(const char* n);
void gpu_gl_state_dirty(void);
void backend_release_keys(void);
void backend_request_quit(void);
int backend_is_fullscreen(void);
extern void (*g_backend_status)(const char*);
extern int g_snxvk_on;
extern int g_opt_ff; extern int g_opt_input_display;
extern int g_frames;
void logf_(int lvl, const char* f, ...);
}
using namespace ui;

namespace {
const bool g_tr_set = (g_ui_tr = T, true);   // photo.c's messages that are put together there
struct Ev { int type; int a; int b; float x, y; };   // 0 key(OVK_, down) 1 char 2 mouse pos 3 mouse button(btn, down) 4 wheel
// platform-neutral keys the window side reports
enum { OVK_UP = 1, OVK_DOWN, OVK_LEFT, OVK_RIGHT, OVK_ENTER, OVK_ESCAPE, OVK_TAB, OVK_PAGEUP, OVK_PAGEDOWN, OVK_SPACE, OVK_HOME, OVK_END,
       OVK_BACKSPACE, OVK_DELETE };
double now_s() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
struct Shared {
    std::mutex m;
    std::vector<Ev> ev;
    bool want_toggle = false;                     // F1 from the window thread
    volatile bool open = false;                   // visible / taking input
    bool up = false, down = false, left = false, right = false, act[NAV_COUNT] = {}; int face = 0;   // face: the left / top face buttons' presses (on-screen keyboard)
    int rep = 0, page = 0;                        // the held direction's repeat count (slider speed-up), ZL/ZR paging
    std::map<std::string, std::string> vals;      // snapshot of the settings (main thread), updated by the menu
    std::map<std::string, std::string> start;     // the settings this copy of the game started with (first snapshot)
    int bind[NAV_COUNT] = {1, 0, 6, 7, 10}; bool nav_on = true; PromptStyle prompts = PROMPT_AUTO; bool game_layout = false;   // [Launcher] menu_game_layout
    bool pad_used = false; std::string renderer;
    std::string ui_lang, game_lang;               // ui_language and language now (main thread): notices with the menu closed
} g_q;
struct Lock { Lock() { g_q.m.lock(); } ~Lock() { g_q.m.unlock(); } };

bool g_latch, g_open_seen;                        // main thread: block the game until all buttons are up
Nav g_nav; double g_hold_t0;                      // main thread
unsigned long long g_prev_phys;

// GL thread
bool g_ready; double g_t_open; int g_tab; bool g_tab_changed = true;
std::map<std::string, std::string> g_vals;        // the menu's copy
struct Revert { bool active = false; double t0 = 0; std::vector<std::pair<std::string, std::string>> old; } g_rev;
bool g_quit_confirm, g_ps_confirm, g_rst_confirm;   // QUIT GAME, PLAY SCREEN, RESTART: the second press acts
std::map<std::string, std::string> g_start;       // the menu's copy of g_q.start

const char* const TABS[] = {"DISPLAY", "GRAPHICS", "GAMEPLAY", "AUDIO", "CONTROLS", "CHEATS", "PRACTICE", "ACHIEVEMENTS", "HELP"};
const int NTABS = 9;

std::string val(const char* k) { auto it = g_vals.find(k); if (it != g_vals.end()) return it->second; const Opt* o = find_option(k); return o ? o->def : ""; }
void change(const char* k, const std::string& v) {
    g_vals[k] = v; settings_queue(k, v.c_str());
    Lock l; g_q.vals[k] = v;
}
bool is_display_key(const char* k) { return !strcmp(k, "resolution") || !strcmp(k, "fullscreen") || !strcmp(k, "dynamic_resolution") || !strcmp(k, "dynamic_resolution_min"); }
void change_display(const char* k, const std::string& v) {
    if (!g_rev.active) { g_rev.old.clear(); for (const char* x : {"resolution", "fullscreen", "dynamic_resolution", "dynamic_resolution_min"}) g_rev.old.push_back({x, val(x)}); }
    g_rev.active = true; g_rev.t0 = ImGui::GetTime(); change(k, v);
}
void revert_display() { for (auto& p : g_rev.old) if (val(p.first.c_str()) != p.second) change(p.first.c_str(), p.second); g_rev.active = false; }

void opt_row(const char* key, const char* label = nullptr);   // label: shown instead of the option's own (nullptr: its own)
const char* live_tag(const Opt& o) {
    bool native = g_q.renderer == "vulkan_native";
    if (o.live == LIVE_RESTART || (o.live == LIVE_GL && native)) return "NEXT START";
    if (!strcmp(o.key, "rough_ssr") && val("rough_ssr") != "0") { auto it = g_start.find("rough_ssr"); if (it == g_start.end() || atoi(it->second.c_str()) <= 0) return "NEXT START"; }   // the shaders are changed for it at the start
    if (!strcmp(o.key, "upscaler") && native && val("upscaler") == "fsr3") { auto it = g_start.find("upscaler"); if (it != g_start.end() && it->second != "fsr3") return "NEXT START"; }   // FSR 3 records motion from the start
    if (!strcmp(o.key, "upscaler") && native && val("upscaler") == "dlss") {   // NGX comes up at the start, with DLAA or DLSS chosen
        auto u = g_start.find("upscaler"), d = g_start.find("dlss");
        if (u != g_start.end() && u->second != "dlss" && !(d != g_start.end() && atoi(d->second.c_str()) > 0)) return "NEXT START"; }
    return nullptr;
}
void upscaler_rows() {
#ifdef _WIN32
    static int dll = -1;   // NVIDIA's file next to the game (the Play screen downloads it)
    if (dll < 0) { wchar_t p[2048]; DWORD n = GetModuleFileNameW(nullptr, p, 2000); while (n && p[n - 1] != L'\\' && p[n - 1] != L'/') n--; wcscpy(p + n, L"nvngx_dlss.dll"); dll = GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
    offer_dlss(dll || val("upscaler") == "dlss");
#endif
    opt_row("upscaler"); if (val("upscaler") == "off") return;
    if (val("upscaler") == "dlss") help_text(DLSS_UP_HELP);
    opt_row("upscale_quality");
}

void opt_row(const char* key, const char* label) {
    const Opt* o0 = find_option(key); if (!o0) return;
    Opt oc = *o0; if (label) oc.label = label; const Opt* o = &oc;
    std::string cur = val(key), id = std::string("##o_") + key; const char* tag = live_tag(*o);
    auto commit = [&](const std::string& v) { if (is_display_key(key)) change_display(key, v); else change(key, v); };
    switch (o->type) {
    case OPT_BOOL: { bool v = cur == "1"; if (row_bool(id.c_str(), o->label, &v, tag)) commit(v ? "1" : "0"); break; }
    case OPT_CHOICE: { std::string v; if (row_opt_choice(id.c_str(), *o, cur, tag, &v)) commit(v); break; }
    default: {
        bool empty = o->empty_label && cur.empty();
        float v = empty ? o->lo : (float)atof(cur.c_str());
        std::string t = o->type == OPT_INT ? fmt("%d", (int)lroundf(v)) : fmt("%.2f", v);
        if (!strcmp(key, "resolution")) { bool d = val("docked") == "1"; std::string a = val("aspect"); t = res_text(v, d, a.c_str()); }
        if (!strcmp(key, "mouse_sensitivity") || !strcmp(key, "gyro_sensitivity")) t = fmt("%d%%", (int)lroundf(v));
        if (!strcmp(key, "volume") || !strcmp(key, "music_volume") || !strcmp(key, "fanfare_volume") || !strcmp(key, "ambience_volume") || !strcmp(key, "effects_volume") || !strcmp(key, "rumble")) t = (int)v == 0 ? "Off" : fmt("%d%%", (int)lroundf(v));
        if (!strcmp(key, "stick_deadzone") || !strcmp(key, "stick_deadzone_right")) t = fmt("%d%%", (int)(v * 100 / 32767));
        if (empty) t = o->empty_label;
        if (row_slider(id.c_str(), o->label, &v, o->lo, o->hi, o->step, t.c_str(), tag))
            commit(o->empty_label && v <= o->lo ? "" : o->type == OPT_INT ? fmt("%d", (int)lroundf(v)) : fmt("%g", roundf(v * 100) / 100));
    } }
}

// one-click picture heights next to the resolution slider (the slider stays for custom values)
void res_preset_row() {
    bool d = val("docked") == "1"; std::string a = val("aspect"); float v = (float)atof(val("resolution").c_str());
    std::vector<ResPreset> pre = res_presets(d, a.c_str()); std::vector<std::string> items; for (auto& p : pre) items.push_back(p.name);
    const Opt* o = find_option("resolution");
    int pick = row_chips("##o_respre", "Preset", items, res_preset_index(pre, v), o ? live_tag(*o) : nullptr, res_preset_before(pre, v));
    if (pick >= 0) change_display("resolution", fmt("%g", pre[pick].scale));
}

// ---------------------------------------------------------------- plugins (plugin/swr_plugin.h): menu tabs, HUD, notices
// Plugin tabs sit between the built-in ones and HELP. A plugin draws with SwrUi: the rows below are the menu's own
// widgets; the HUD primitives draw over the game (foreground list) while the menu is closed.
const int NBUILTIN = NTABS - 1;   // DISPLAY .. ACHIEVEMENTS; HELP stays last
int ntabs() { return NTABS + plugin_tab_count(); }
const char* tab_name(int i) { int np = plugin_tab_count(); return i < NBUILTIN ? TABS[i] : i < NBUILTIN + np ? plugin_tab_title(i - NBUILTIN) : TABS[NTABS - 1]; }

int swr_filter(ImGuiInputTextCallbackData* d) {
    int f = (int)(intptr_t)d->UserData; ImWchar ch = d->EventChar;
    if (ch < 32) return 1;
    bool an = ch < 128 && (isalnum((int)ch) != 0);
    if (f == SWR_INPUT_ALNUM) return an ? 0 : 1;
    if (f == SWR_INPUT_HOSTPORT) return (an || ch == '.' || ch == ':' || ch == '-' || ch == '[' || ch == ']' || ch == '/') ? 0 : 1;
    if (f == SWR_INPUT_NUMBER) return ((ch >= '0' && ch <= '9') || ch == '.' || ch == '-') ? 0 : 1;
    return 0;
}
extern int g_pg_tab;
// where SwrUi's drawing goes: over the game on the HUD; in a menu tab (API 7) into the tab's window, so it scrolls and
// is clipped with the rows (row_canvas gives it a place)
ImDrawList* swr_dl() { return g_pg_tab >= 0 ? ImGui::GetWindowDrawList() : ImGui::GetForegroundDrawList(); }
// the PromptStyle of the icons the game shows now (prompts.c): the menu's prompts look like the game's
PromptStyle game_style() { int f = prompts_game_family(); return f == 1 ? PROMPT_XBOX : f == 2 ? PROMPT_PS : PROMPT_NINTENDO; }
// the menu's own prompts: the game's icons with menu_game_layout=1, else launcher_prompts (as before)
PromptStyle menu_style() { return g_q.game_layout ? game_style() : prompt_resolve(g_q.prompts, ""); }
// SwrUi.disabled (API 7): the rows after disabled(1) are greyed out, take no focus and no presses, until disabled(0),
// the next page() or the end of the tab. Drawing in that span is dimmed afterwards (its vertices' alpha)
static bool g_dis; static int g_dis_vtx; static ImDrawList* g_dis_dl;
void dis_end() {
    if (!g_dis) return;
    ImGui::PopItemFlag(); g_dis = false;
    ImDrawList* dl = ImGui::GetWindowDrawList(); if (dl != g_dis_dl) return;
    for (int i = g_dis_vtx; i < dl->VtxBuffer.Size; i++) { ImU32& c = dl->VtxBuffer[i].col; c = (c & ~IM_COL32_A_MASK) | (((c >> IM_COL32_A_SHIFT & 0xFF) * 2 / 5) << IM_COL32_A_SHIFT); }
}
void dis_begin() {
    if (g_dis) return;
    ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true); g_dis = true; g_dis_dl = ImGui::GetWindowDrawList(); g_dis_vtx = g_dis_dl->VtxBuffer.Size;
}
void s_disabled(int on) {
    if (g_pg_tab < 0) return;   // the HUD has no rows
    if (on) dis_begin(); else dis_end();
}
void s_section(const char* t) { section(t); }
int s_row_bool(const char* id, const char* label, int* v, const char* tag) { bool b = *v != 0; bool r = row_bool(id, label, &b, tag); *v = b ? 1 : 0; return r; }
int s_row_choice(const char* id, const char* label, int* idx, const char* const* items, int n, const char* tag) {
    std::vector<std::string> v; for (int i = 0; i < n; i++) v.push_back(items[i] ? items[i] : ""); return row_choice(id, label, idx, v, tag); }
int s_row_slider(const char* id, const char* label, float* v, float lo, float hi, float step, const char* t, const char* tag) {
    float old = *v; *v = std::max(lo, std::min(hi, *v)); bool ch = *v != old;   // a plugin's value is kept inside its range
    return row_slider(id, label, v, lo, hi, step, t, tag) || ch; }
int s_row_button(const char* id, const char* label, const char* value, int primary) { return row_button(id, label, value, primary != 0); }
void s_row_text(const char* l, const char* v) { row_text(l, v ? v : ""); }
// a row like the others: the label on the left, a text field on the right half (mouse or keyboard; Enter returns 1)
int s_row_input(const char* id, const char* label, char* buf, int n, int filter) {
    float w = ImGui::GetContentRegionAvail().x, h = S(48); ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddLine({p.x, p.y + h - 1}, {p.x + w, p.y + h - 1}, IM_COL32(52, 96, 128, 50), 1);
    dl->AddText({p.x + S(18), p.y + (h - ImGui::GetFontSize()) / 2}, C_TEXT, label);
    ImVec2 a(p.x + w * 0.5f, p.y + S(7)), b(p.x + w - S(16), p.y + h - S(7));
    chamfer_rect(dl, a, b, S(5), IM_COL32(10, 20, 36, 160), C_LINE, 1);   // under the text
    ImGui::SetCursorScreenPos({a.x + S(10), a.y + (b.y - a.y - ImGui::GetFrameHeight()) / 2});
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0)); ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
    ImGui::SetNextItemWidth(b.x - a.x - S(20));
    bool enter = ImGui::InputText(id, buf, (size_t)n, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter, swr_filter, (void*)(intptr_t)filter);
    // a stop for the controller's up / down; confirm on it opens the on-screen keyboard (osk.cpp)
    ImGuiID fid = ImGui::GetItemID(); nav_item(true);
    bool act = ImGui::IsItemActive(), hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused() && !act;
    int k = osk_field(label, buf, n, filter, osk_pad_last() && !act && foc && g_row.confirm, false);   // the focus alone does not open it
    ImGui::PopStyleColor(3);
    if (foc) { dl->AddRectFilledMultiColor({p.x, p.y}, {p.x + w, p.y + h}, IM_COL32(64, 214, 255, 46), IM_COL32(64, 214, 255, 6), IM_COL32(64, 214, 255, 6), IM_COL32(64, 214, 255, 46));
               dl->AddRectFilled({p.x, p.y}, {p.x + S(4), p.y + h}, C_RED); }
    if (act || hov || foc || osk_open_for(fid)) chamfer_rect(dl, a, b, S(5), IM_COL32(0, 0, 0, 0), act || foc ? C_CYAN : C_CYAN_DIM, 1);
    ImGui::SetCursorScreenPos({p.x, p.y + h}); ImGui::Dummy({w, 0});
    return enter || k == 1 ? 1 : 0;
}
void s_help(const char* t) { help_text(t); }
void s_warn(const char* t) { warn_text(t); }
uint32_t s_color(int w) {
    switch (w) { case SWR_COL_TEXT: return C_TEXT; case SWR_COL_TEXT_DIM: return C_DIM; case SWR_COL_ACCENT: return C_RED; case SWR_COL_ACCENT2: return C_CYAN;
        case SWR_COL_PANEL: return IM_COL32(5, 10, 19, 235); case SWR_COL_LINE: return C_LINE; case SWR_COL_GOOD: return C_OK; case SWR_COL_WARN: return C_WARN;
        case SWR_COL_BAD: return C_BAD; }
    return C_TEXT;
}
void s_rect(float x0, float y0, float x1, float y1, uint32_t c, float r) { swr_dl()->AddRectFilled({x0, y0}, {x1, y1}, c, r); }
void s_rect_line(float x0, float y0, float x1, float y1, uint32_t c, float r, float t) { swr_dl()->AddRect({x0, y0}, {x1, y1}, c, r, 0, t); }
void s_chamfer(float x0, float y0, float x1, float y1, float cut, uint32_t f, uint32_t b) { chamfer_rect(swr_dl(), {x0, y0}, {x1, y1}, cut, f, b, 1); }
void s_text(float x, float y, float size, uint32_t c, const char* t) { swr_dl()->AddText(ImGui::GetFont(), size, {x, y}, c, t); }
void s_text_size(float size, const char* t, float* w, float* h) { ImVec2 s = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0, t); if (w) *w = s.x; if (h) *h = s.y; }
void s_text_up(float x, float y, float size, uint32_t c, const char* t) {
    ImDrawList* dl = swr_dl(); int i0 = dl->VtxBuffer.Size;
    dl->PushClipRectFullScreen();
    dl->AddText(ImGui::GetFont(), size, {0, 0}, c, t);   // drawn at the origin, then turned: (px, py) -> (x + py, y - px)
    dl->PopClipRect();
    for (int i = i0; i < dl->VtxBuffer.Size; i++) { ImVec2& p = dl->VtxBuffer[i].pos; p = {x + p.y, y - p.x}; }
}
int s_input_line(const char* id, float x, float y, float w, char* buf, int n, int focus) {
    float h = S(42);
    chamfer_rect(ImGui::GetBackgroundDrawList(), {x, y}, {x + w, y + h}, S(8), IM_COL32(5, 10, 19, 235), C_CYAN, 1);   // under the field's text
    ImGui::SetNextWindowPos({x + S(12), y}); ImGui::SetNextWindowSize({w - S(24), h});
    ImGui::Begin(fmt("##swrline_%s", id).c_str(), nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav);
    if (focus) ImGui::SetKeyboardFocusHere();
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0)); ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0)); ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0));
    ImGui::SetCursorPosY((h - ImGui::GetFrameHeight()) / 2);
    ImGui::SetNextItemWidth(-1);
    bool enter = ImGui::InputText(fmt("##in_%s", id).c_str(), buf, (size_t)n, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackCharFilter, swr_filter, (void*)(intptr_t)SWR_INPUT_ANY);
    ImGuiID fid = ImGui::GetItemID();
    int k = osk_field("Message", buf, n, SWR_INPUT_ANY, ImGui::IsItemActivated() && osk_pad_last(), true);   // with a controller: the on-screen keyboard
    if (k) ImGui::ClearActiveID();
    bool esc = (!enter && ImGui::IsItemDeactivated() && !osk_open_for(fid) && k != 2) || k < 0;   // Esc, or a click elsewhere: the line is given up
    enter = enter || k == 1;   // 2 (B on the keyboard): the field closes, its text stays for later
    ImGui::PopStyleColor(3);
    ImGui::End();
    return enter ? 1 : esc ? -1 : 0;
}
// SwrUi v4: a plugin tab's sidebar of pages. page() draws an entry at its slot in the left column; the selected one opens
// a child window on the right for the rows the plugin draws next, closed by the following page() call or after the tab.
// The entries are not navigation stops (left / right change values on rows): ZL / ZR or Tab / Shift+Tab switch pages
float g_W = 1, g_H = 1;   // this frame's screen size (tab_content has no arguments)
SwrUi swr_ui(float W, float H);
struct PgState {
    int sel = 0, count = 0, last_count = 0, pending = -1;
    // API 7: def (page_default) is shown until the player picks a page (chosen); open (menu_open) is shown once
    std::string def, open; int pending_def = -1; bool chosen = false;
    std::vector<std::string> ids, last_ids;   // this frame's and last frame's page ids, in call order
};
std::map<int, PgState> g_pg;
int g_pg_tab = -1, g_pg_step = 0; bool g_pg_child = false; ImVec2 g_pg_origin; float g_pg_h = 0;
bool pg_paged(int tab) { auto it = g_pg.find(tab); return it != g_pg.end() && it->second.last_count > 0; }
int s_page(const char* id, const char* title, uint32_t dot) {
    if (g_pg_tab < 0) return 1;   // not in a menu tab (the HUD): everything draws
    PgState& s = g_pg[g_pg_tab]; int k = s.count++;
    s.ids.push_back(id ? id : "");
    if (id && !s.open.empty() && s.open == id) { s.open.clear(); if (s.sel != k) s.pending = k; }   // menu_open: from the next frame
    else if (id && !s.chosen && !s.def.empty() && s.def == id && s.sel != k) s.pending_def = k;    // page_default, first frame
    dis_end();   // a page's rows start enabled
    if (g_pg_child) { ImGui::EndChild(); g_pg_child = false; }
    float sw = S(250), eh = S(46), gap = S(6);
    ImVec2 a(g_pg_origin.x, g_pg_origin.y + k * (eh + gap)), b(a.x + sw, a.y + eh);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav, true);
    if (ui_button(fmt("##pg_%s", id ? id : "").c_str(), {sw, eh})) s.pending = k;   // shown from the next frame: one page's rows per frame
    ImGui::PopItemFlag();
    bool sel = s.sel == k, hov = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    chamfer_rect(dl, a, b, S(6), sel ? IM_COL32(226, 30, 44, 200) : hov ? IM_COL32(64, 214, 255, 30) : IM_COL32(12, 22, 38, 200), sel ? 0 : C_LINE, 1);
    const char* t = title ? title : ""; ImVec2 ts = ImGui::CalcTextSize(t);
    dl->AddText({a.x + S(16), a.y + (eh - ts.y) / 2}, sel ? IM_COL32(255, 255, 255, 255) : C_TEXT, t);
    if (dot) { dl->AddCircleFilled({b.x - S(20), a.y + eh / 2}, S(6), dot); dl->AddCircle({b.x - S(20), a.y + eh / 2}, S(6), IM_COL32(0, 0, 0, 120), 0, 1); }
    if (!sel) return 0;
    ImGui::SetCursorScreenPos({g_pg_origin.x + sw + S(20), g_pg_origin.y});
    ImGui::BeginChild(fmt("##pgc%d_%d", g_pg_tab, k).c_str(), {0, g_pg_h}, 0, ImGuiWindowFlags_NoBackground);
    g_pg_child = true;
    return 1;
}
// a plugin's tab: its sidebar state around plugin_tab_draw
void plugin_tab(int t, int i) {
    PgState& s = g_pg[t];
    if (!s.open.empty()) {   // menu_open: a page seen last frame is shown now (else s_page shows it from the next frame)
        auto it = std::find(s.last_ids.begin(), s.last_ids.end(), s.open);
        if (it != s.last_ids.end()) { s.pending = (int)(it - s.last_ids.begin()); s.open.clear(); }
    }
    if (s.pending >= 0) { if (s.pending != s.sel) g_focus_first = true; s.sel = s.pending; s.pending = -1; s.chosen = true; s.pending_def = -1; }
    else if (s.pending_def >= 0 && !s.chosen) { s.sel = s.pending_def; g_focus_first = true; }
    s.pending_def = -1;
    if (g_pg_step && s.last_count > 0) { s.sel = (s.sel + g_pg_step + s.last_count) % s.last_count; g_focus_first = true; s.chosen = true; }
    g_pg_step = 0;
    if (s.last_count > 0 && s.sel >= s.last_count) s.sel = 0;
    s.count = 0; s.ids.clear(); g_pg_tab = t; g_pg_child = false;
    g_pg_origin = ImGui::GetCursorScreenPos(); g_pg_h = ImGui::GetContentRegionAvail().y - S(4);
    SwrUi u = swr_ui(g_W, g_H); plugin_tab_draw(i, &u);
    dis_end();
    if (g_pg_child) { ImGui::EndChild(); g_pg_child = false; }
    if (s.count) { ImGui::SetCursorScreenPos(g_pg_origin); ImGui::Dummy({1, std::max(g_pg_h, s.count * S(52))}); }   // the body's extent: no outer scrolling
    if (s.count && s.sel >= s.count) s.sel = 0;
    s.last_count = s.count; s.last_ids = s.ids; g_pg_tab = -1;
}
// SwrUi.page_default (API 7): the page a tab shows until the player picks one. Called before the page() calls, a page
// seen last frame is shown in this one; else s_page switches to it for the next frame
void s_page_default(const char* id) {
    if (g_pg_tab < 0 || !id) return;
    PgState& s = g_pg[g_pg_tab]; s.def = id;
    if (s.chosen || s.count) return;
    auto it = std::find(s.last_ids.begin(), s.last_ids.end(), s.def);
    if (it != s.last_ids.end() && s.sel != (int)(it - s.last_ids.begin())) { s.sel = (int)(it - s.last_ids.begin()); g_focus_first = true; }
}
int s_row_buttons(const char* id, const char* label, const char* const* b, int n, const char* detail) {
    std::vector<std::string> v; for (int i = 0; i < n; i++) v.push_back(b && b[i] ? b[i] : ""); return row_buttons(id, label ? label : "", v, detail); }
void s_row_status(const char* l, const char* v, uint32_t dot) { row_status(l ? l : "", v ? v : "", dot); }
int s_segmented(const char* id, const char* label, int* value, const char* const* names, int n) {
    std::vector<std::string> v; for (int i = 0; i < n; i++) v.push_back(names && names[i] ? names[i] : "");
    int p = row_chips(id, label ? label : "", v, value ? *value : -1);
    if (p >= 0 && value && p != *value) { *value = p; return 1; }
    return 0;
}
// ---------------------------------------------------------------- hold prompts (SwrUi.hold_prompt, API 5)
// "Anarqz wants to play as Blue. Hold (-) to accept": a panel like a notice with the button's glyph (the controller's,
// or the key keyboard_map gives it while the keyboard is in use) and a ring that fills while the button is held.
// The plugin calls hold_prompt every frame while it should show (GL thread); the main thread's ov_hold_filter watches
// the button in the input the game is about to get, takes it from the game while a prompt shows (and after, until it
// is released) and decides when it was held long enough. One prompt is active at a time: the oldest; the others wait.
struct HoldP {
    std::string id, text; int btn = 11; float hold_s = 1, timeout_s = 0;
    double t_first = 0, t_seen = 0, held_since = 0;
    int need_release = -1;   // -1 not seen yet by the filter; 1 the button was already down when it appeared
    int result = 0; bool reported = false; float frac = 0;
};
std::mutex g_hm; std::vector<HoldP> g_holds;
unsigned long long g_hold_after;          // main thread: bits kept from the game until released (a prompt just resolved)
std::atomic<unsigned long long> g_menu_phys{0};   // ov_pad: the controller while the menu has it (the prompt in the F1 menu)
float g_notice_lift;                      // GL thread: the hold prompt's height this frame (notices go above it)

HoldP* hold_active() {   // the oldest one still waiting (g_hm held)
    HoldP* a = nullptr;
    for (auto& h : g_holds) if (!h.result && (!a || h.t_first < a->t_first)) a = &h;
    return a;
}
void hold_expire(double now) { g_holds.erase(std::remove_if(g_holds.begin(), g_holds.end(), [&](const HoldP& h) { return now - h.t_seen > 0.3; }), g_holds.end()); }

// the glyph of console button btn (Switch bit order) at c: a keycap while the keyboard is in use, else the controller's
// button; returns its width
float button_glyph(ImDrawList* dl, ImVec2 c, float r, int btn, float alpha) {
    if (prompts_kb_last()) {
        int key[16]; prompts_kb_now(key); int vk = btn >= 0 && btn < 16 ? key[btn] : 0;
        char lab[8] = ""; if (vk) prompts_key_label(vk, lab);
        if (vk == 37) strcpy(lab, "<"); else if (vk == 38) strcpy(lab, "^"); else if (vk == 39) strcpy(lab, ">"); else if (vk == 40) strcpy(lab, "v");
        if (vk) {
            float fs = r * 1.15f; ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, lab);
            float w = std::max(r * 2, ts.x + r * 0.9f), h = r * 2;
            ImU32 a8 = (ImU32)(255 * alpha) << 24;
            chamfer_rect(dl, {c.x - w / 2, c.y - h / 2}, {c.x + w / 2, c.y + h / 2}, r * 0.35f, IM_COL32(30, 40, 60, 0) | a8, (IM_COL32(225, 232, 242, 0) | a8), 1.5f);
            dl->AddText(ImGui::GetFont(), fs, {c.x - ts.x / 2, c.y - ts.y / 2}, IM_COL32(240, 244, 250, 0) | a8, lab);
            return w;
        }
    }
    int map[16]; prompts_parse_map(g_opt_pad_map, map); int pos = prompts_position(btn, map, 0); if (pos < 0) pos = btn;
    draw_prompt(dl, c, r, pos, game_style());
    return r * 2;
}
// a ring from 12 o'clock, clockwise, fraction 0..1
void ring_arc(ImDrawList* dl, ImVec2 c, float r, float frac, ImU32 col, float th) {
    if (frac <= 0) return; if (frac > 1) frac = 1;
    const float a0 = -IM_PI / 2; int n = std::max(8, (int)(64 * frac));
    dl->PathArcTo(c, r, a0, a0 + frac * 2 * IM_PI, n); dl->PathStroke(col, frac >= 1 ? ImDrawFlags_Closed : 0, th);
}
void hold_draw(float W, float H, const std::string& text, int btn, float frac, double age) {
    ImDrawList* dl = ImGui::GetForegroundDrawList(); float fs = S(24), r = S(13), rr = S(26);   // the ring clears the widest glyphs (View, Share, keycaps)
    float a = (float)std::min(1.0, age / 0.2);
    std::string pre = text, post; size_t at = text.find("{button}");
    if (at != std::string::npos) { pre = text.substr(0, at); post = text.substr(at + 8); }
    ImFont* f = ImGui::GetFont();
    float wpre = f->CalcTextSizeA(fs, FLT_MAX, 0, pre.c_str()).x, wpost = f->CalcTextSizeA(fs, FLT_MAX, 0, post.c_str()).x;
    float gw = rr * 2 + S(6);   // the glyph with its ring
    float tw = wpre + gw + wpost + (at == std::string::npos ? S(14) : 0);
    float pw = tw + S(64), ph = std::max(fs, rr * 2) + S(26), x = (W - pw) / 2, y1 = H - S(150) + (1 - a) * S(12), y0 = y1 - ph;
    ImU32 A8 = (ImU32)(255 * a) << 24;
    chamfer_rect(dl, {x, y0}, {x + pw, y1}, S(10), IM_COL32(5, 10, 19, 0) | ((ImU32)(240 * a) << 24), (C_CYAN & 0xFFFFFF) | ((ImU32)(210 * a) << 24), 1);
    dl->AddRectFilled({x, y0}, {x + S(4), y1}, (C_RED & 0xFFFFFF) | A8);
    if (frac > 0) dl->AddRectFilled({x + S(4), y1 - S(3)}, {x + S(4) + (pw - S(4)) * std::min(frac, 1.0f), y1}, (C_CYAN & 0xFFFFFF) | A8);   // the same progress along the bottom edge
    float cy = (y0 + y1) / 2, tx = x + S(32), ty = cy - fs / 2 - S(1);
    dl->AddText(f, fs, {tx, ty}, (C_TEXT & 0xFFFFFF) | A8, pre.c_str()); tx += wpre;
    if (at == std::string::npos) tx += S(14);
    ImVec2 gc(tx + gw / 2, cy);
    float pulse = frac > 0 ? 1 : 0.55f + 0.45f * (float)(0.5 + 0.5 * sin(ImGui::GetTime() * 4));
    dl->AddCircle(gc, rr, IM_COL32(64, 214, 255, (int)(60 * a * pulse)), 48, S(3));
    button_glyph(dl, gc, r, btn, a);
    ring_arc(dl, gc, rr, frac, frac >= 1 ? (C_OK & 0xFFFFFF) | A8 : (C_CYAN & 0xFFFFFF) | A8, S(3.5f));
    tx += gw;
    dl->AddText(f, fs, {tx, ty}, (C_TEXT & 0xFFFFFF) | A8, post.c_str());
    g_notice_lift = ph + S(10);
}
void notice_lift_reset() { g_notice_lift = 0; }
int s_hold_prompt(const char* id, const char* text, int button, float hold_s, float timeout_s) {
    if (!id) return 0;
    std::string txt; int btn; float frac; double age; ImGuiIO& io = ImGui::GetIO();
    {
        std::lock_guard<std::mutex> l(g_hm); double now = now_s(); hold_expire(now);
        HoldP* h = nullptr; for (auto& e : g_holds) if (e.id == id) h = &e;
        if (!h) { HoldP n; n.id = id; n.t_first = now; g_holds.push_back(n); h = &g_holds.back(); }
        h->t_seen = now; h->text = text ? text : ""; h->btn = button >= 0 && button < 16 ? button : 11;
        h->hold_s = hold_s > 0.05f ? hold_s : 0.05f; h->timeout_s = timeout_s;
        if (h->result) { if (h->reported) return 0; h->reported = true; return h->result; }
        if (hold_active() != h) return 0;   // another prompt is showing: this one waits its turn
        if (timeout_s > 0 && now - h->t_first >= timeout_s) { h->result = -1; h->reported = true; return -1; }
        txt = h->text; btn = h->btn; frac = h->frac; age = now - h->t_first;
    }
    hold_draw(io.DisplaySize.x, io.DisplaySize.y, txt, btn, frac, age);
    return 0;
}
void s_ring(float x, float y, float radius, float fraction, uint32_t col, float thickness) {
    ImDrawList* dl = ImGui::GetForegroundDrawList(); ring_arc(dl, {x, y}, radius, fraction, col, thickness > 0 ? thickness : 2);
}
// ---------------------------------------------------------------- images (SwrPluginApi.image_create, SwrUi.image, API 7)
// A plugin hands RGBA pixels from any thread; the GL thread makes them an ImGui user texture before the next frame
// (ImGui::RegisterUserTexture): the OpenGL backend and the Vulkan path (vk_textures) upload them like the font atlas.
// The pixels are kept, so the texture can be made again for a new ImGui context.
struct PlugImg { ImTextureData* tex = nullptr; std::vector<unsigned char> px; int w = 0, h = 0; bool free_req = false; };
std::mutex g_im; std::map<int, PlugImg> g_imgs; int g_img_next = 1; ImGuiContext* g_img_ctx;
void images_update() {   // GL thread, before NewFrame (registered textures join that frame's list)
    std::lock_guard<std::mutex> l(g_im);
    if (g_img_ctx != ImGui::GetCurrentContext()) { for (auto& e : g_imgs) e.second.tex = nullptr; g_img_ctx = ImGui::GetCurrentContext(); }   // a new context: made again
    for (auto it = g_imgs.begin(); it != g_imgs.end();) {
        PlugImg& m = it->second;
        if (m.free_req) {
            if (!m.tex) { it = g_imgs.erase(it); continue; }
            if (m.tex->Status == ImTextureStatus_Destroyed || m.tex->Status == ImTextureStatus_WantCreate) {   // gone, or never uploaded
                ImGui::UnregisterUserTexture(m.tex); IM_DELETE(m.tex); it = g_imgs.erase(it); continue;
            }
            if (m.tex->Status != ImTextureStatus_WantDestroy) {   // the backend frees it (a user texture never counts unused frames itself)
                m.tex->WantDestroyNextFrame = true; m.tex->Status = ImTextureStatus_WantDestroy; m.tex->UnusedFrames = 1; }
        } else if (!m.tex) {
            ImTextureData* t = IM_NEW(ImTextureData)(); t->Create(ImTextureFormat_RGBA32, m.w, m.h);
            memcpy(t->Pixels, m.px.data(), m.px.size()); t->UseColors = true;
            t->UsedRect.w = t->UpdateRect.w = (unsigned short)m.w; t->UsedRect.h = t->UpdateRect.h = (unsigned short)m.h;
            ImGui::RegisterUserTexture(t); m.tex = t;
        }
        ++it;
    }
}
ImTextureData* image_tex(int id, int* w, int* h) {   // GL thread: the texture to draw, or null
    std::lock_guard<std::mutex> l(g_im); auto it = g_imgs.find(id);
    if (it == g_imgs.end() || it->second.free_req || !it->second.tex) return nullptr;
    if (w) *w = it->second.w; if (h) *h = it->second.h;
    return it->second.tex;
}
void s_image(int id, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, uint32_t tint) {
    ImTextureData* t = image_tex(id, nullptr, nullptr); if (!t) return;
    swr_dl()->AddImage(t->GetTexRef(), {x0, y0}, {x1, y1}, {u0, v0}, {u1, v1}, tint ? tint : IM_COL32_WHITE);
}
// the image across the row's width, height px tall (0: its own aspect). cover: cropped to fill; else letterboxed
void s_row_image(int id, float height, int cover) {
    int iw = 0, ih = 0; ImTextureData* t = image_tex(id, &iw, &ih);
    float w = ImGui::GetContentRegionAvail().x; if (w < 1) w = 1;
    float h = height > 0 ? height : t && iw > 0 ? w * ih / iw : 0;
    ImVec2 p = ImGui::GetCursorScreenPos();
    if (t && h > 0 && iw > 0 && ih > 0) {
        ImDrawList* dl = ImGui::GetWindowDrawList();
        float ra = w / h, ri = (float)iw / ih;
        if (cover) {   // crop the image's long side
            ImVec2 uv0(0, 0), uv1(1, 1);
            if (ri > ra) { float k = ra / ri; uv0.x = (1 - k) / 2; uv1.x = 1 - uv0.x; } else { float k = ri / ra; uv0.y = (1 - k) / 2; uv1.y = 1 - uv0.y; }
            dl->AddImage(t->GetTexRef(), p, {p.x + w, p.y + h}, uv0, uv1);
        } else {       // fit inside, centred
            float dw = ri > ra ? w : h * ri, dh = ri > ra ? w / ri : h;
            ImVec2 a(p.x + (w - dw) / 2, p.y + (h - dh) / 2);
            dl->AddImage(t->GetTexRef(), a, {a.x + dw, a.y + dh});
        }
    }
    ImGui::Dummy({w, h > 0 ? h : 1});
}
// a full-width area height px tall for the plugin's own drawing (image, rect, text ... in screen pixels): out = x0, y0, x1,
// y1. Returns 1 when any of it is on screen. Not a focus stop
int s_row_canvas(const char* id, float height, float* out) {
    (void)id;
    float w = ImGui::GetContentRegionAvail().x; if (w < 1) w = 1; float h = height > 1 ? height : 1;
    ImVec2 p = ImGui::GetCursorScreenPos();
    if (out) { out[0] = p.x; out[1] = p.y; out[2] = p.x + w; out[3] = p.y + h; }
    ImGui::Dummy({w, h});
    return ImGui::IsRectVisible(p, {p.x + w, p.y + h}) ? 1 : 0;
}
// SwrPluginApi.menu_open (any thread): open the F1 menu, on a plugin tab and page when named. Applied on the GL thread
std::mutex g_mo; bool g_mo_req; std::string g_mo_tab, g_mo_page;
void menu_open_apply() {   // GL thread, the menu open
    std::string tab, pg;
    { std::lock_guard<std::mutex> l(g_mo); if (!g_mo_req) return; g_mo_req = false; tab = g_mo_tab; pg = g_mo_page; }
    if (tab.empty()) return;
    for (int i = 0; i < plugin_tab_count(); i++)
        if (tab == plugin_tab_title(i)) { g_tab = NBUILTIN + i; g_tab_changed = true; if (!pg.empty()) g_pg[g_tab].open = pg; break; }
}

SwrUi swr_ui(float W, float H) {
    SwrUi u; memset(&u, 0, sizeof u);
    u.size = sizeof u; u.width = W; u.height = H; u.scale = S(1.0f);
    u.section = s_section; u.row_bool = s_row_bool; u.row_choice = s_row_choice; u.row_slider = s_row_slider; u.row_button = s_row_button;
    u.row_text = s_row_text; u.row_input = s_row_input; u.help_text = s_help; u.warn_text = s_warn;
    u.color = s_color; u.rect = s_rect; u.rect_line = s_rect_line; u.chamfer = s_chamfer; u.text = s_text; u.text_size = s_text_size;
    u.input_line = s_input_line; u.text_up = s_text_up;
    u.page = s_page; u.row_buttons = s_row_buttons; u.row_status = s_row_status; u.segmented = s_segmented;
    u.hold_prompt = s_hold_prompt; u.ring = s_ring;
    u.image = s_image; u.row_image = s_row_image; u.row_canvas = s_row_canvas; u.page_default = s_page_default; u.disabled = s_disabled;
    return u;
}

// notices (SwrPluginApi.notice): a few lines at the bottom centre, in the menu's style; any thread
struct Notice { std::string text; double t0; float secs; };
std::mutex g_nm; std::vector<Notice> g_notices;
bool notices_active() { std::lock_guard<std::mutex> l(g_nm); return !g_notices.empty(); }
// photo mode (photo.c): its controls along the bottom for a few seconds after a button, and "Saved ..." after a screenshot.
// Drawn over the window only: screenshots are taken from the game's own picture
static void photo_draw(float W, float H) {
    ImDrawList* dl = ImGui::GetForegroundDrawList(); ImFont* f = ImGui::GetFont(); float fs = S(20), r = S(12);
    if (photo_bar()) {
        char fov[32], size[32]; float fv = photo_fov();   // D-pad up / down: FOV (-1 = older game code: none); left / right: shot size
        snprintf(fov, sizeof fov, "%s %.0f", T("FOV"), fv); snprintf(size, sizeof size, "%s %dx", T("Size"), photo_scale());
        struct It { int btn; const char* t; } all[] = {{0, T("Screenshot")}, {3, photo_hud_shown() ? T("Hide HUD") : T("Show HUD")}, {2, T("Reset camera")}, {1, T("Leave")}, {13, fov}, {14, size}};
        std::vector<It> it; for (auto& i : all) if (i.btn != 13 || fv >= 0) it.push_back(i);
        const char* sticks = T("Left stick: move   Right stick: turn   ZR / ZL: forward / back");
        const char* speed = T("Hold R: move faster   Hold L: move and turn slower");
        float w = 0; for (auto& i : it) w += r * 2 + S(8) + f->CalcTextSizeA(fs, FLT_MAX, 0, i.t).x + S(26);
        float ws = f->CalcTextSizeA(fs * 0.85f, FLT_MAX, 0, sticks).x, wv = f->CalcTextSizeA(fs * 0.85f, FLT_MAX, 0, speed).x; float pw = std::max(w, std::max(ws, wv)) + S(48), ph = fs * 3.3f + S(30);
        float x = (W - pw) / 2, y1 = H - S(40), y0 = y1 - ph;
        chamfer_rect(dl, {x, y0}, {x + pw, y1}, S(10), IM_COL32(5, 10, 19, 225), (C_CYAN & 0xFFFFFF) | (200u << 24), 1);
        dl->AddRectFilled({x, y0}, {x + S(4), y1}, C_RED);
        float tx = x + (pw - w) / 2 + S(13), cy = y0 + S(14) + fs / 2;
        for (auto& i : it) { button_glyph(dl, {tx + r, cy}, r, i.btn, 1.0f); tx += r * 2 + S(8);
            dl->AddText(f, fs, {tx, cy - fs / 2}, C_TEXT, i.t); tx += f->CalcTextSizeA(fs, FLT_MAX, 0, i.t).x + S(26); }
        dl->AddText(f, fs * 0.85f, {x + (pw - ws) / 2, cy + fs * 0.75f}, C_DIM, sticks);
        dl->AddText(f, fs * 0.85f, {x + (pw - wv) / 2, cy + fs * 1.85f}, C_DIM, speed);
    }
    if (const char* m = photo_flash()) {
        m = T(m);
        float w = f->CalcTextSizeA(fs, FLT_MAX, 0, m).x + S(40), x = (W - w) / 2, y0 = S(40);
        chamfer_rect(dl, {x, y0}, {x + w, y0 + fs + S(20)}, S(8), IM_COL32(5, 10, 19, 225), (C_CYAN & 0xFFFFFF) | (200u << 24), 1);
        dl->AddText(f, fs, {x + S(20), y0 + S(10)}, C_TEXT, m);
    }
}
void draw_notices(float W, float H) {
    std::vector<Notice> v; double now = now_s();
    { std::lock_guard<std::mutex> l(g_nm); g_notices.erase(std::remove_if(g_notices.begin(), g_notices.end(), [&](const Notice& n) { return now - n.t0 > n.secs; }), g_notices.end()); v = g_notices; }
    ImDrawList* dl = ImGui::GetForegroundDrawList(); float fs = S(24), y = H - S(150) - g_notice_lift; g_notice_lift = 0;   // above a hold prompt
    for (int i = (int)v.size() - 1; i >= 0; i--) {
        double age = now - v[i].t0; float a = (float)std::min(1.0, std::min(age / 0.2, (v[i].secs - age) / 0.5)); if (a < 0) a = 0;
        const char* s = T(v[i].text.c_str());   // the runtime's own notices (F7, F8) are in the language files; a plugin's text stays
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, s);
        float pw = ts.x + S(56), ph = ts.y + S(22), x = (W - pw) / 2;
        ImVec2 A(x, y - ph + (1 - a) * S(12)), B(x + pw, y + (1 - a) * S(12));
        chamfer_rect(dl, A, B, S(10), IM_COL32(5, 10, 19, (int)(235 * a)), (C_CYAN & 0x00FFFFFF) | ((ImU32)(200 * a) << 24), 1);
        dl->AddRectFilled({A.x, A.y}, {A.x + S(4), B.y}, (C_RED & 0x00FFFFFF) | ((ImU32)(255 * a) << 24));
        dl->AddText(ImGui::GetFont(), fs, {A.x + S(28), A.y + S(11)}, (C_TEXT & 0x00FFFFFF) | ((ImU32)(255 * a) << 24), s);
        y = A.y - S(10);
    }
}

// achievements (achievements.c): one pop-up at a time in the bottom right corner (bottom left when the input display is on
// the right). They wait while the menu or photo mode is open
struct AchPop { int idx = 0, n = 0; double t0 = 0; bool on = false; }; static AchPop g_pop;
static const double POP_SECS = 5;
static bool ach_pop_active() { return g_opt_ach && g_opt_ach_popups && !photo_active() && (g_pop.on || ach_toast_waiting()); }
static bool ach_pop_warm() { return g_opt_ach && g_opt_ach_popups && !g_ready; }   // fonts and textures at the first frame of the start, not when the first one is earned
static void ach_pop_draw(float W, float H) {
    double now = now_s(); static double seen; if (g_pop.on && now - seen > 0.25) g_pop.t0 += now - seen; seen = now;   // its time stands still while it is hidden
    if (g_pop.on && now - g_pop.t0 > POP_SECS) g_pop.on = false;
    if (!g_pop.on) { if (!ach_toast_take(&g_pop.idx, &g_pop.n)) return; g_pop.on = true; g_pop.t0 = now; }
    double age = now - g_pop.t0; float a = (float)std::min(1.0, std::min(age / 0.25, (POP_SECS - age) / 0.4)); if (a <= 0) return;
    float k = 1 - a; ImVec2 sz(std::min(S(470), W - S(80)), S(88)); bool left = g_opt_input_display == 2;
    float x = left ? S(40) - k * k * S(60) : W - S(40) - sz.x + k * k * S(60);
    ach_popup(ImGui::GetForegroundDrawList(), {x, H - S(48) - sz.y}, sz, g_pop.idx, g_pop.n, a);
}

// #146: settings marked NEXT START that differ from what this copy started with; RESTART applies them now
bool restart_needed() {
    for (auto& o : options()) { if (!live_tag(o) || !strcmp(o.key, "continue") || !strcmp(o.key, "skip_launcher")) continue;   // these two: only how the game starts
        auto it = g_start.find(o.key); if (it != g_start.end() && val(o.key) != it->second) return true; }
    return false;
}
void restart_row() {
    if (!restart_needed()) { g_rst_confirm = false; return; }
    section("RESTART");
    if (row_button("##ovrst", "Changes marked NEXT START are waiting", g_rst_confirm ? "SURE?" : "RESTART", true)) {
        if (g_rst_confirm) game_restart(0);
        else { g_rst_confirm = true; g_ps_confirm = g_quit_confirm = false; ov_notice(T("The game closes and starts again with the changes. Press RESTART again."), 5); } }
    warn_text("Progress since your last save is lost.");
}

// practice.c's texts are English (the replies come from the game's Lua): the known ones in the menu's language
std::string practice_place(const std::string& s) {
    int n; static const char AFTER[] = " (after the fight)"; const size_t a = sizeof AFTER - 1;
    if (sscanf(s.c_str(), "Save station %d", &n) == 1) return fmt(T("Save station %d"), n);
    if (s.size() > a && !s.compare(s.size() - a, a, AFTER)) return fmt(T("%s (after the fight)"), s.substr(0, s.size() - a).c_str());
    return s == "Area start" ? T("Area start") : s;
}
std::string practice_reply(const std::string& s) {
    static const char* const WHOLE[] = {"Samus is not in the game yet", "Not in a Boss Rush room", "Every upgrade on", "Map revealed", "Back to the last save",
                                        "Back to the last checkpoint", "No difficulty settings", "Metroid Suit on", "Metroid Suit off",
                                        "Not on the Game Over screen: choose CONTINUE first"};
    static const char* const START[] = {"Did not work: %s", "Going to %s", "Fight: %s", "Saved: you start at %s", "Unlocked: %s"};
    for (auto w : WHOLE) if (s == w) return T(w);
    for (auto p : START) { size_t n = strlen(p) - 2; if (s.compare(0, n, p, n)) continue;
        std::string r = s.substr(n); size_t c = r.find(", ");
        if (p == START[1] && c != std::string::npos) r = r.substr(0, c + 2) + practice_place(r.substr(c + 2));
        return fmt(T(p), r.c_str()); }
    if (s.size() > 3 && !s.compare(s.size() - 3, 3, " on")) return fmt(T("%s: on"), T(s.substr(0, s.size() - 3).c_str()));
    if (s.size() > 4 && !s.compare(s.size() - 4, 4, " off")) return fmt(T("%s: off"), T(s.substr(0, s.size() - 4).c_str()));
    return s;
}
// GRAPHICS > Adjust HDR: a side panel with one group of the HDR settings at a time, over the whole, undimmed game
// picture, to judge them on the real image. While it shows, the game holds still as in photo mode, with the camera where
// it is and the HUD on (photo.c photo_hold). L / R (PgUp / PgDn) change the group; B / Esc: back to GRAPHICS, on its row
static int g_hdr_panel = -1;     // the group shown (0 HDR BRIGHTNESS, 1 GRADING); -1 while closed
static int g_hdr_last;           // the group it showed last: it opens there again
static bool g_hdr_focus_next;    // the panel's first row takes the focus when it next draws
static bool g_hdr_refocus;       // back from it: GRAPHICS' Adjust HDR row takes the focus again (not the tab's first row)
static const char* const HDR_GROUP[2] = {"HDR BRIGHTNESS", "GRADING"};
extern "C" int snxvk_hdr_on(void);   // snxvk_glue.c
#ifdef _WIN32
extern "C" int backend_gl_hdr(float* paper, float* peak);   // vk_present.inc
#endif
// HDR output in effect: hdr=1 and an HDR swapchain (display HDR on). Without it the panel's settings change nothing on screen
static bool hdr_out_on() {
    if (val("hdr") != "1") return false;
    if (g_snxvk_on) return snxvk_hdr_on() != 0;
#ifdef _WIN32
    return backend_gl_hdr(nullptr, nullptr) != 0;
#else
    return false;
#endif
}
static int hdr_groups() { return g_snxvk_on ? 2 : 1; }   // the running renderer, not the one set for the next start. Grading: HDR from the game's tone map (snxvk tonemap.c)
static void hdr_panel_open() { g_hdr_panel = std::min(g_hdr_last, hdr_groups() - 1); g_hdr_focus_next = true; logf_(1, "menu: Adjust HDR (%s)\n", HDR_GROUP[g_hdr_panel]); }
static void hdr_panel_close() { g_hdr_panel = -1; g_hdr_refocus = true; }
static void hdr_panel_step(int d) { int n = hdr_groups(); g_hdr_panel = (g_hdr_panel + d + n) % n; g_focus_first = true; }
static void hdr_group_rows(int g) {   // the panel is all HDR: its rows' names without the Play screen's "HDR" in front
    bool tm = g_snxvk_on != 0;
    if (g == 0) { opt_row("hdr_paper_white", "Paper white (nits)"); opt_row("hdr_peak", "Peak brightness (nits)"); if (tm) opt_row("hdr_ui_brightness", "UI brightness (nits)"); }
    else { opt_row("hdr_exposure", "Exposure"); opt_row("hdr_highlights", "Highlights"); opt_row("hdr_shadows", "Shadows");
           opt_row("hdr_contrast", "Contrast"); opt_row("hdr_saturation", "Saturation");
           if (row_button("##ovhdrrg", "Reset grading", "RESET"))   // the five back to their defaults (no change); brightness stays
               for (const char* k : {"hdr_exposure", "hdr_highlights", "hdr_shadows", "hdr_contrast", "hdr_saturation"})
                   if (const Opt* o = find_option(k)) if (val(k) != o->def) change(k, o->def); }
}
static void draw_hdr_panel(float W, float H) {
    if (g_hdr_focus_next) { g_hdr_focus_next = false; g_focus_first = true; }
    int ng = hdr_groups(); if (g_hdr_panel >= ng) g_hdr_panel = ng - 1;   // the renderer changed under it
    g_hdr_last = g_hdr_panel;
    float pw = std::min(S(680), W * 0.45f), x0 = S(40), y0 = S(100);   // about a third of a 16:9 screen
    ImGui::SetNextWindowPos({x0 + S(24), y0 + S(22)});
    ImGui::SetNextWindowSizeConstraints({pw - S(48), 0}, {pw - S(48), H - y0 - S(80)});
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::Begin("##ovhdrp", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 p = ImGui::GetCursorScreenPos();
    dl->AddText(ImGui::GetFont(), S(24), p, C_TEXT, T("ADJUST HDR"));
    float tx = p.x;   // the groups, as the menu's tabs
    for (int g = 0; g < ng; g++) {
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(S(17), FLT_MAX, 0, T(HDR_GROUP[g])); ImVec2 a(tx, p.y + S(40)), b(tx + ts.x + S(24), p.y + S(72));
        ImGui::SetCursorScreenPos(a); if (ui_button(fmt("##hdrg%d", g).c_str(), {b.x - a.x, b.y - a.y}, ImGuiButtonFlags_None)) { g_hdr_panel = g; g_focus_first = true; }
        bool sel = g_hdr_panel == g;
        if (sel) chamfer_rect(dl, a, b, S(6), IM_COL32(226, 30, 44, 200), 0); else if (ImGui::IsItemHovered()) chamfer_rect(dl, a, b, S(6), IM_COL32(64, 214, 255, 30), 0);
        dl->AddText(ImGui::GetFont(), S(17), {a.x + S(12), a.y + S(6)}, sel ? IM_COL32(255, 255, 255, 255) : C_DIM, T(HDR_GROUP[g]));
        tx = b.x + S(6);
    }
    ImGui::SetCursorScreenPos({p.x, p.y + S(84)});
    hdr_group_rows(g_hdr_panel);
    ImGui::Dummy({0, S(6)});
    if (row_button("##ovhdrpb", "Back to Graphics", "")) hdr_panel_close();   // "": no value shown
    help_text(g_q.pad_used ? (ng > 1 ? "Left / Right change a setting, L / R the group, B goes back to Graphics." : "Left / Right change a setting, B goes back to Graphics.")
                           : (ng > 1 ? "Left / Right change a setting, PgUp / PgDn the group, Esc goes back to Graphics." : "Left / Right change a setting, Esc goes back to Graphics."));
    ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
    ImGui::End();
    ImDrawList* bg = ImGui::GetBackgroundDrawList();   // under the rows, sized to them; the rest of the screen is the game
    ImVec2 a(x0, y0), b(x0 + pw, wp.y + ws.y + S(12));
    chamfer_rect(bg, a, b, S(18), IM_COL32(5, 10, 19, 225), C_LINE, 1);
    bg->AddRectFilled(a, {a.x + S(4), b.y - S(18)}, C_RED);
}
void tab_content(int t) {
    if (t != 1) { g_hdr_panel = -1; g_hdr_refocus = false; }
    {   int np = plugin_tab_count();
        if (t >= NBUILTIN && t < NBUILTIN + np) { plugin_tab(t, t - NBUILTIN); return; }
        if (t >= NBUILTIN) t = 99;   // HELP
    }
    if (t < NBUILTIN) restart_row();
    switch (t) {
    // one place per topic, related settings next to each other (the Play screen's pages use the same groups)
    case 0: section("SCREEN"); opt_row("fullscreen"); opt_row("docked"); { std::string was = val("aspect"); opt_row("aspect"); if (val("aspect") != was && val("aspect") != "16:9" && val("docked") != "1") change("docked", "1"); }   // the wide shapes are docked mode's
            if (val("aspect") != "16:9" && !val("aspect").empty()) { opt_row("room_blackout"); opt_row("videos_16x9"); }
            section("RESOLUTION"); opt_row("resolution"); res_preset_row(); upscaler_rows(); if (val("renderer") != "vulkan_native") { opt_row("dynamic_resolution"); if (val("dynamic_resolution") == "1") opt_row("dynamic_resolution_min"); }   // OpenGL only
            opt_row("game_dynamic_resolution");
            section("LANGUAGE"); opt_row("language"); opt_row("ui_language"); break;
    case 1: section("RENDERER"); { std::string was = val("renderer"); opt_row("renderer");
                if (backend_gpu_amd()) { std::string now = val("renderer"); if (now != was) change("amd_opengl", now == "vulkan_native" ? "0" : "1");
                    if (now != "vulkan_native") warn_text("AMD graphics card: OpenGL (and Vulkan output) crashes in AMD's driver on many PCs. Native Vulkan is recommended."); } }
            {   // HDR output: Windows (OpenGL and Native Vulkan) and Linux Native Vulkan (SDL/Wayland)
#ifdef _WIN32
                bool hdr_row = true;
#elif defined(__ANDROID__)
                bool hdr_row = false;
#else
                bool hdr_row = g_snxvk_on != 0;
#endif
                if (hdr_row) {
                    opt_row("hdr");
                    if (hdr_out_on()) {   // its settings in the Adjust HDR panel, over the game held still (only with HDR output: on SDR they show nothing)
                        if (row_button("##ovhdr", "Adjust HDR", "OPEN") && !g_rev.active) hdr_panel_open();   // not while "Keep these display settings?" waits
                        if (g_hdr_refocus) { g_hdr_refocus = false; g_focus_first = false; ImGuiWindow* w = ImGui::GetCurrentWindow(); ImGui::FocusWindow(w); ImGui::SetFocusID(ImGui::GetItemID(), w);
                            ImGui::GetCurrentContext()->NavCursorVisible = true; ImGui::SetScrollHereY(0.3f); } }   // true: without the cursor Enter does nothing until an arrow key
                }
            }
            section("ANTI-ALIASING AND SHARPNESS"); opt_row("taa"); opt_row("antialiasing"); opt_row("sharpening");
            section("LIGHTING AND SHADOWS"); opt_row("shadows"); opt_row("shadow_resolution"); opt_row("ambient_occlusion"); opt_row("ssgi"); opt_row("rough_ssr");
#ifdef _WIN32
            if (g_rt_supported) opt_row("ray_traced_ao");   // the running Native Vulkan device can ray-trace
#endif
            opt_row("bloom_quality");
            section("TEXTURES"); opt_row("anisotropy");
            section("ACCESSIBILITY"); opt_row("colour_filter"); opt_row("brightness"); opt_row("contrast"); opt_row("flash_damping"); opt_row("screen_shake"); break;
    case 2: section("FRAME RATE"); opt_row("fps_limit"); opt_row("forced_vsync"); opt_row("show_fps");
            section("CUTSCENES AND LOADING"); opt_row("cutscenes_60fps"); opt_row("loading_60fps");
#ifndef SWR_NO_SKIPCUT
            opt_row("skip_cutscenes");
#endif
            opt_row("skip_rides");
            opt_row("fast_loading"); opt_row("fast_station_start"); opt_row("fast_forward"); if (val("fast_forward") == "1") { opt_row("fast_forward_speed"); opt_row("fast_forward_hold"); }
            opt_row("game_speed");
            section("FASTER ANIMATIONS"); opt_row("fast_map_stations"); opt_row("fast_generators"); opt_row("fast_lava_drain"); opt_row("fast_transit");
            opt_row("fast_travel_map");
            if (val("fast_map_stations") == "1" || val("fast_generators") == "1" || val("fast_lava_drain") == "1" || val("fast_transit") == "1") opt_row("animation_speed");
            section("SPEEDRUN"); opt_row("speedrun_timer"); opt_row("livesplit"); opt_row("input_display");
            if (val("speedrun_timer") != "0" || val("livesplit") == "1") { opt_row("speedrun_start"); opt_row("speedrun_splits"); }
            section("DISCORD"); opt_row("discord_presence");
            section("PRACTICE"); opt_row("practice_tools"); if (val("practice_tools") == "1") opt_row("new_game_plus");
            section("FREEZE");   // #129: the game stops where it is, no pause menu
            if (row_button("##ovfz", g_freeze_req ? "The game is frozen" : "Freeze the game where it is", g_freeze_req ? "RESUME" : "FREEZE")) swr_freeze_toggle("menu");
            help_text("The game and its sound stop until you press it again. Also the Pause key (another key: Play screen, Controls) and the Freeze game button (Controls).");
            opt_row("freeze_on_focus_loss"); opt_row("freeze_on_pad_loss");
            section("PHOTO MODE");   // photo.c: the game holds still, the camera is free, no HUD
            if (row_button("##ovph", "Hold the game still and move the camera", "START")) { { Lock k; g_q.open = false; } photo_toggle("menu"); }
            help_text("A: screenshot (screenshots folder)   Y: HUD   X: camera back   B: leave. Left stick moves the camera, right stick turns it, ZR / ZL fly forward / back. D-pad up / down: field of view, left / right: screenshot size.");
            opt_row("photo_mode"); opt_row("photo_scale"); opt_row("hud");
            section("HEALTH AND DAMAGE");   // the game's own debug display (svc_fs.c aidebug_cfg)
            opt_row("show_boss_health"); opt_row("show_enemy_health"); opt_row("show_damage_dealt"); opt_row("show_damage_taken");
            section("MIRROR MODE"); opt_row("mirror");
            { static int seen = -100, nseeds; if (g_frames - seen > 30) { amiibo_rescan(); nseeds = rando_scan(); } seen = g_frames;   // re-read the folders each time the menu opens
                if (nseeds > 0) {   // Randovania: the seed is applied when the game starts, so a change here takes a restart
                    section("RANDOVANIA");
                    std::vector<std::string> items{"Off"}; std::string ch = rando_chosen(), run = rando_running(); int idx = 0;
                    for (int i = 0; i < nseeds; i++) { items.push_back(rando_name(i)); if (ch == rando_name(i)) idx = i + 1; }
                    if (row_choice("##ovrando", "Seed", &idx, items, ch != run ? "NEXT START" : nullptr)) { rando_choose(idx ? rando_name(idx - 1) : ""); ch = rando_chosen(); }
                    if (ch != run) {
                        if (row_button("##ovrrs", "Restart the game now to use it", "RESTART", true)) rando_restart();
                        warn_text("Progress since the last save is lost. Each seed plays on its own save files.");
                    } else help_text(run.empty() ? "Playing without a Randovania seed (normal save files)." : fmt(T("Playing seed %s on its own save files."), run.c_str()).c_str());
                    if (!run.empty()) switch (rdv_remote_state()) {   // rdv_remote.c: the game connection (auto-tracker, multiworld)
                    case 2: row_text("Game connection", "Connected to Randovania", C_OK); break;
                    case 1: row_text("Game connection", "Waiting for Randovania", C_WARN);
                        help_text("In Randovania open the game connection, choose Dread, then Ryujinx. It connects by itself, also after a restart."); break;
                    case 3: row_text("Game connection", "Port 6969 is in use", C_BAD);
                        warn_text("Another program has Randovania's port: close Ryujinx or a second copy of this game. The game keeps trying."); break;
                    default: row_text("Game connection", "Not used by this seed", C_DIM);
                        help_text("For the auto-tracker or multiworld, export the seed from Randovania with its game connection (remote Lua) on."); }
                }
                section("AMIIBO");
                for (int i = 0; i < amiibo_count(); i++) if (row_button(fmt("##ovam%d", i).c_str(), amiibo_name(i), "SCAN")) amiibo_place(i);
                const char* st = amiibo_status();
                help_text(*st ? st : amiibo_count() ? "SCAN puts the figure on the reader; the game reads it when it asks for an amiibo."
                                                   : fmt(T("Put amiibo dumps (.bin) in %s"), amiibo_dir()).c_str()); }
            section("STARTUP"); opt_row("continue"); opt_row("skip_launcher");   // #83: on a Steam Deck there is no Shift to get back to the Play screen
            help_text(val("skip_launcher") == "1" ? "The next start goes straight to the game. Turn this off to see the Play screen (updates, rebuilds, all settings) again."
                                                  : "The next start opens the Play screen (updates, rebuilds, all settings).");
            section("SAVE BACKUPS"); opt_row("save_backups");
            if (val("save_backups") == "1") { const char* last; const char* bad = save_backup_status(&last);
                if (bad) warn_text(fmt(T("The last automatic backup failed: %s"), T(bad)).c_str());
                else if (last[0]) help_text(fmt(T("Last backup: %.2s:%.2s."), last + 9, last + 11).c_str());
                help_text("Restore a backup on the Play screen, under Saves."); } break;
    case 3: section("SOUND"); opt_row("volume"); opt_row("audio_channels"); if (val("audio_channels") != "5.1") opt_row("audio_surround_downmix");
            section("MIX"); opt_row("music_volume"); opt_row("fanfare_volume"); opt_row("ambience_volume"); opt_row("effects_volume"); break;
    case 4: section("CONTROLLER");
#ifdef _WIN32   // Linux always uses SDL
            opt_row("controller_api");
#endif
            opt_row("button_icons"); opt_row("live_button_icons"); opt_row("keyboard_icons"); opt_row("menu_buttons"); opt_row("menu_shortcut"); opt_row("freeze_button"); opt_row("photo_button");
            section("KEYBOARD AND MOUSE"); opt_row("mouse_aim"); if (val("mouse_aim") == "1") { opt_row("mouse_aim_toggle"); opt_row("mouse_sensitivity"); }
            help_text("Controller buttons, keyboard keys, mouse buttons and menu navigation are set on the Play screen's Controls page.");
            section("STICKS"); opt_row("stick_deadzone"); opt_row("stick_sensitivity"); opt_row("stick_deadzone_right"); opt_row("stick_sensitivity_right"); opt_row("stick_snapback"); opt_row("dpad_movement");
            section("GYRO AIM"); opt_row("gyro_aim"); if (val("gyro_aim") != "0") { opt_row("gyro_sensitivity"); opt_row("gyro_invert_x"); opt_row("gyro_invert_y"); }
            section("BACK BUTTONS"); opt_row("paddle_right"); opt_row("paddle_left"); opt_row("paddle_right2"); opt_row("paddle_left2");
            section("RUMBLE"); opt_row("rumble"); opt_row("hd_rumble"); if (val("hd_rumble") == "1") { opt_row("trigger_effect"); opt_row("controller_speaker"); opt_row("hd_rumble_xbox"); } opt_row("deck_trackpad_rumble");
            section("HOLD TO TOGGLE"); { std::string l = val("toggle_buttons"); if (row_button_list("##o_tg", l)) change("toggle_buttons", l); }
            help_text("On: one press holds the button down, the next lets it go. Opening a menu lets go of it.");
            section("AUTO-REPEAT"); { std::string l = val("auto_repeat_buttons"); if (row_button_list("##o_ar", l)) change("auto_repeat_buttons", l); } opt_row("auto_repeat_rate");
            help_text("On: while held, the button is pressed again and again, for prompts that ask for fast presses. It stops while a menu is open.");
            opt_row("remap_in_menus"); break;
    case 5: { int nb = 0, nf = 0;   // built-in ones come first in the list
        section("DAMAGE"); opt_row("damage_taken");
        for (int i = 0; i < cheats_count(); i++) { if (cheats_is_master(i)) continue; cheats_is_builtin(i) ? nb++ : nf++; }
        for (int pass = 0; pass < 2; pass++) {
            if (pass == 0 && nb) section("BUILT-IN"); if (pass == 1 && nf) section("CHEAT FILES");
            for (int i = 0; i < cheats_count(); i++) { if (cheats_is_master(i) || (cheats_is_builtin(i) != 0) != (pass == 0)) continue;
                bool on = cheats_is_on(i) != 0; const char* tag = cheats_kind(i) == 2 ? "PATCHES GAME CODE: NO EFFECT" : nullptr;
                if (row_bool(fmt("##ovch%d", i).c_str(), cheats_name(i), &on, tag)) cheats_set(i, on ? 1 : 0); } }
        if (!nb && !nf) help_text("No cheats yet. Add cheat files (Atmosphere or Yuzu .txt) on the Play screen's Cheats page.");
        else help_text("Cheats apply at once. Cheat files are added on the Play screen's Cheats page."); break; }
    case 7: section("ACHIEVEMENTS"); opt_row("achievements");
        if (val("achievements") != "0") { opt_row("achievement_popups"); ach_list(); } break;
    case 6: {   // practice.c: everything through the game's own Lua (loads, saves, inventory)
        enum { PA_WARP, PA_BOSS, PA_ITEM, PA_ALL_ITEMS, PA_MAP, PA_SAVE, PA_LOAD_SAVE, PA_LOAD_CHECKPOINT, PA_UNLOCK };
        int st = practice_state();
        if (!st) { section("PRACTICE");
            help_text(val("practice_tools") == "1" ? "The practice tools start with the next game start: restart the game."
                                                   : "Turn on Practice tools (GAMEPLAY tab, PRACTICE), then restart the game.");
            if (val("practice_tools") != "1") opt_row("practice_tools"); break; }
        practice_want_readout();
        char ro[512], ss[256]; practice_readout(ro, sizeof ro); practice_status(ss, sizeof ss);
        std::vector<std::string> f; { std::string cur; for (const char* p = ro; ; p++) { if (*p == '|' || !*p) { f.push_back(cur); cur.clear(); if (!*p) break; } else cur += *p; } }
        section("SAMUS");
        if (st == 1) warn_text("Waiting for the game (title screen or a load)...");
        if (f.size() >= 9) { std::string area = f[0];
            for (int a = 0; a < practice_area_count(); a++) if (area == practice_area_id(a)) area = practice_area_name(a) + std::string(" (") + f[0] + ")";
            row_text("Area", area.c_str()); row_text("Position", (f[1] + ", " + f[2]).c_str()); row_text("Energy", (f[3] + " / " + f[4]).c_str());
            row_text("Missiles", (f[5] + " / " + f[6]).c_str()); row_text("Restart point", f[7].c_str()); }
        if (ss[0]) row_text("Last action", practice_reply(ss).c_str());
        if (practice_dead()) { warn_text("Game Over: choose CONTINUE first. The practice tools work again once Samus is back."); dis_begin(); }
        static int area = 0, dest = 0, boss = 0;
        section("GO TO");
        { std::vector<std::string> an, dn; for (int a = 0; a < practice_area_count(); a++) an.push_back(practice_area_name(a));
          if (row_choice("##prarea", "Area", &area, an)) dest = 0;
          for (int i = 0; i < practice_warp_count(area); i++) dn.push_back(practice_place(practice_warp_label(area, i)));
          if (dest >= (int)dn.size()) dest = 0;
          row_choice("##prdest", "Place", &dest, dn);
          if (row_button("##prgo", "Load the area there", "GO", true)) practice_do(PA_WARP, area, dest); }
        help_text("The game's own area load, at its own checkpoints and save stations. Warps can skip scripted story events: practise on a copy of your save.");
        section("BOSS FIGHT");
        { std::vector<std::string> bn; for (int i = 0; i < practice_boss_count(); i++) bn.push_back(practice_boss_name(i));
          row_choice("##prboss", "Boss", &boss, bn);
          if (row_button("##prfight", "Fight it again (the game's Boss Rush fight)", "FIGHT", true)) practice_do(PA_BOSS, boss, 0); }
        help_text("BACK TO LAST SAVE below returns to your game afterwards.");
        section("BACK");
        if (row_button("##prls", "Load the last save again", "BACK TO LAST SAVE")) practice_do(PA_LOAD_SAVE, 0, 0);
        if (row_button("##prlc", "Load the last checkpoint again", "BACK TO CHECKPOINT")) practice_do(PA_LOAD_CHECKPOINT, 0, 0);
        section("UPGRADES");
        if (row_button("##prall", "Every upgrade, full energy and ammo", "GET ALL")) practice_do(PA_ALL_ITEMS, 0, 0);
        { const std::string m = f.size() >= 9 ? f[8] : std::string();
          for (int i = 0; i < practice_item_count(); i++) { bool on = i < (int)m.size() && m[i] == '1';
              if (row_bool(fmt("##pri%d", i).c_str(), practice_item_name(i), &on)) practice_do(PA_ITEM, i, on ? 1 : 0); } }
        section("MAP");
        if (row_button("##prmap", "Reveal the whole map", "REVEAL")) practice_do(PA_MAP, 0, 0);
        section("SAVE");
        if (row_button("##prsave", "Save now (you start again at the restart point above)", "SAVE")) practice_do(PA_SAVE, 0, 0);
        help_text("The game's own save into the file you play. Not in Boss Rush fights.");
        dis_end();
        section("NEW GAME+");
        opt_row("new_game_plus");
        if (row_button("##prunl", "Unlock Hard and Dread mode without finishing the game", "UNLOCK")) practice_do(PA_UNLOCK, 0, 0);
        break; }
    default: {
        section("KEYS");
        const char* kb[][2] = {{"Menu", "F1 or Esc (quit: QUIT below)"}, {"Screenshot", "F3 (F8: full resolution PNG)"},
#ifdef _WIN32   // recording is Windows only
                               {"Record video", "F7 (OpenGL only)"},
#endif
                               {"Fullscreen", "F11 or Alt+Enter"},
                               {"60 FPS and your own frame rate", "F4 (not saved)"},
                               {"Fast forward (if on)", "Tab, or L3 + R3"}, {"Freeze game", "Pause (another key: Play screen, Controls)"}, {"Move / aim", "W A S D / I J K L"}, {"A B X Y", "X  Space / Z  C  V"},
                               {"L R ZL ZR", "Q  E  1  3"}, {"L3 / R3", "Shift / F"}, {"+ / -", "Enter / Backspace"},
                               {"Free aim (L)", "Hold right mouse button, move the mouse"}, {"Shoot (Y)", "Left mouse button"}, {"Missiles (R)", "Middle mouse button"},
                               {"Controller", "Up/Down rows, Left/Right values, ZL/ZR page, L/R tabs, + returns to the game"}};
        for (auto& r : kb) row_text(r[0], r[1]);
        section("ABOUT"); help_text("Metroid Dread recompiled for PC. SwitchRecomp by MZ Labs; Native Vulkan by ScarletNX; 60 FPS cutscenes by theboy181; Dear ImGui; SDL3. Full credits on the Play screen.");
    } }
}

void draw_menu(float W, float H, double t) {
    if (g_hdr_panel >= 0 && !hdr_out_on()) hdr_panel_close();   // HDR turned off, or the display went SDR, under it
    if (g_hdr_panel >= 0 && g_tab == 1) { draw_hdr_panel(W, H); return; }   // Adjust HDR: its side panel alone
    g_hdr_panel = -1;
    float k = (float)std::min(1.0, (t - g_t_open) / 0.16);   // open animation
    ImDrawList* bg = ImGui::GetBackgroundDrawList();
    bg->AddRectFilled({0, 0}, {W, H}, IM_COL32(1, 3, 8, (int)(195 * k)));
    float pw = std::min(S(1360), W - S(80)), ph = H - S(120), x0 = (W - pw) / 2, y0 = S(60) + (1 - k) * S(30);
    chamfer_rect(bg, {x0, y0}, {x0 + pw, y0 + ph}, S(18), IM_COL32(5, 10, 19, (int)(250 * k)), C_LINE, 1);
    bg->AddRectFilled({x0, y0}, {x0 + S(220), y0 + S(3)}, C_RED);
    ImGui::SetNextWindowPos({x0 + S(36), y0 + S(26)}); ImGui::SetNextWindowSize({pw - S(72), ph - S(40)});
    ImGui::SetNextWindowBgAlpha(0);
    ImGui::Begin("##ov", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 p = ImGui::GetCursorScreenPos();
    // header + tabs
    dl->AddText(ImGui::GetFont(), S(30), p, C_TEXT, T("MENU"));
    float tx = p.x + std::max(S(140), ImGui::GetFont()->CalcTextSizeA(S(30), FLT_MAX, 0, T("MENU")).x + S(30));
    g_W = W; g_H = H;
    float tfs = S(19), tpad = S(14);   // the tabs get smaller when they (long translations, plugin tabs) don't fit in the panel
    {   float tw = 0; for (int i = 0; i < ntabs(); i++) tw += ImGui::GetFont()->CalcTextSizeA(tfs, FLT_MAX, 0, T(tab_name(i))).x;
        float room = p.x + ImGui::GetContentRegionAvail().x - tx - ntabs() * S(6), need = tw + ntabs() * tpad * 2;
        if (need > room && room > 0) { tpad = std::max(S(6), std::min(tpad, (room - tw) / (ntabs() * 2))); need = tw + ntabs() * tpad * 2; if (need > room) { float q = std::max(0.6f, room / need); tfs *= q; tpad *= q; } } }
    for (int i = 0; i < ntabs(); i++) {
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(tfs, FLT_MAX, 0, T(tab_name(i))); ImVec2 a(tx, p.y + S(6)), b(tx + ts.x + tpad * 2, p.y + S(40));
        ImGui::SetCursorScreenPos(a); if (ui_button(fmt("##tab%d", i).c_str(), {b.x - a.x, b.y - a.y}, ImGuiButtonFlags_None)) { g_tab = i; g_tab_changed = true; }
        bool sel = g_tab == i;
        if (sel) chamfer_rect(dl, a, b, S(6), IM_COL32(226, 30, 44, 200), 0); else if (ImGui::IsItemHovered()) chamfer_rect(dl, a, b, S(6), IM_COL32(64, 214, 255, 30), 0);
        dl->AddText(ImGui::GetFont(), tfs, {a.x + tpad, a.y + (S(34) - tfs) / 2}, sel ? IM_COL32(255, 255, 255, 255) : C_DIM, T(tab_name(i)));
        tx = b.x + S(6);
    }
    ImGui::SetCursorScreenPos({p.x, p.y + S(60)});
    float bodyh = ImGui::GetContentRegionAvail().y - S(64);
    ImGui::BeginChild("##ovbody", {0, bodyh}, 0, ImGuiWindowFlags_NoBackground);
    if (g_tab_changed) { ImGui::SetScrollY(0); g_focus_first = true; g_tab_changed = false; }
    { static const char* sc = getenv("SWR_TEST_OV_SCROLL"); if (sc && *sc) ImGui::SetScrollY(S((float)atof(sc))); }   // test only: screenshots of lower rows
    tab_content(g_tab);
    ImGui::EndChild();
    // footer: resume / quit and prompts
    ImVec2 f = ImGui::GetCursorScreenPos();
    if (big_button("##resume", "RETURN TO GAME", {S(250), S(48)})) { Lock l; g_q.open = false; }
    ImGui::SameLine(0, S(14));
    // #146: the Play screen's pages (mods, controls, cheat files, all settings) without quitting: the game starts again there
    if (big_button("##psc", g_ps_confirm ? "PLAY SCREEN: SURE?" : "PLAY SCREEN", {S(220), S(48)}, false)) {
        if (g_ps_confirm) game_restart(1);
        else { g_ps_confirm = true; g_quit_confirm = g_rst_confirm = false;
               ov_notice(T("The game closes and opens the Play screen (mods, controls, all settings). Progress since your last save is lost."), 5); } }
    ImGui::SameLine(0, S(14));
    if (big_button("##quit", g_quit_confirm ? "QUIT: SURE?" : "QUIT GAME", {S(190), S(48)}, false)) { if (g_quit_confirm) backend_request_quit(); g_quit_confirm = true; g_ps_confirm = g_rst_confirm = false; }
    float px = f.x + S(702), room = ImGui::GetWindowPos().x + ImGui::GetWindowSize().x - px;   // the prompts right of the buttons
    if (g_q.pad_used) {
        PromptStyle st = menu_style(); bool pgd = pg_paged(g_tab);
        std::vector<std::pair<int, const char*>> pr = {{g_q.bind[NAV_CONFIRM], "Select"}, {g_q.bind[NAV_PLAY], "Return to game"}, {g_q.bind[NAV_PREV], ""}, {g_q.bind[NAV_NEXT], pgd ? "Page / tab" : "Tab"}};
        bool zl = true, zr = true; for (int i = 0; i < NAV_COUNT; i++) { if (g_q.bind[i] == 8) zl = false; if (g_q.bind[i] == 9) zr = false; }
        if (zl && zr) { pr.push_back({8, ""}); pr.push_back({9, "Scroll"}); }
        // prompt_bar's width (ui.cpp). In a narrow window (720p, Steam Deck) the prompts go on two rows; a label-less
        // prompt stays with the one after it (ZL ZR Scroll)
        auto width = [&](size_t a, size_t b) { float x = 0, r = S(13);
            for (size_t i = a; i < b; i++) { auto& it = pr[i]; if (it.first < 0 || it.first > 15) continue; const char* lb = T(it.second); x += r * 2 + S(8) + (*lb ? ImGui::CalcTextSize(lb).x + S(26) : -S(4)); }
            return x; };
        if (width(0, pr.size()) <= room) prompt_bar(pr, st, {px, f.y + S(10)});
        else {
            size_t cut = 1; while (cut < pr.size() && width(0, cut + 1) <= room) cut++;
            while (cut > 1 && !*pr[cut - 1].second) cut--;
            std::vector<std::pair<int, const char*>> a(pr.begin(), pr.begin() + cut), b(pr.begin() + cut, pr.end());
            while (b.size() > 1 && width(cut, cut + b.size()) > room) { b.pop_back(); if (!b.empty() && !*b.back().second) b.pop_back(); }
            prompt_bar(a, st, {px, f.y - S(4)}); prompt_bar(b, st, {px, f.y + S(26)});
        }
    } else {   // on two lines, then smaller, when a translation is longer than the room left of the panel's edge
        const char* ht = T(pg_paged(g_tab) ? "Arrows, Enter, Left/Right, PgUp/PgDn tabs, Tab sections, Esc returns to the game" : "Arrows, Enter, Left/Right, PgUp/PgDn tabs, Esc returns to the game");
        ImFont* fn = ImGui::GetFont(); float fs = ImGui::GetFontSize(), tw = fn->CalcTextSizeA(fs, FLT_MAX, 0, ht).x;
        std::string t1 = ht, t2;
        if (tw > room && room > 0) {   // split after the comma nearest the middle (", ", or the CJK "、" / "，")
            std::string s = ht; size_t best = std::string::npos, blen = 0, mid = s.size() / 2;
            for (const char* sep : {", ", "\xE3\x80\x81", "\xEF\xBC\x8C"}) { size_t n = strlen(sep);
                for (size_t i = s.find(sep); i != std::string::npos; i = s.find(sep, i + 1))
                    if (best == std::string::npos || (i > mid ? i - mid : mid - i) < (best > mid ? best - mid : mid - best)) { best = i; blen = n; } }
            if (best != std::string::npos) { size_t keep = blen == 2 ? 1 : blen; t1 = s.substr(0, best + keep); t2 = s.substr(best + blen); }
            float w = std::max(fn->CalcTextSizeA(fs, FLT_MAX, 0, t1.c_str()).x, t2.empty() ? 0.f : fn->CalcTextSizeA(fs, FLT_MAX, 0, t2.c_str()).x);
            if (w > room) fs *= room / w;
        }
        if (t2.empty()) dl->AddText(fn, fs, {px, f.y + S(14)}, C_DIM, t1.c_str());
        else { dl->AddText(fn, fs, {px, f.y + S(24) - fs - S(1)}, C_DIM, t1.c_str()); dl->AddText(fn, fs, {px, f.y + S(25)}, C_DIM, t2.c_str()); } }
    ImGui::End();
    // keep-or-revert for display changes
    if (g_rev.active) {
        double left = 15 - (t - g_rev.t0);
        if (left <= 0) revert_display();
        else {
            float dw = S(620), dh = S(170); ImVec2 a((W - dw) / 2, H - dh - S(90));
            ImGui::SetNextWindowPos(a); ImGui::SetNextWindowSize({dw, dh}); ImGui::SetNextWindowBgAlpha(0);
            ImGui::Begin("##rev", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
            ImDrawList* d2 = ImGui::GetWindowDrawList(); chamfer_rect(d2, a, {a.x + dw, a.y + dh}, S(12), IM_COL32(8, 16, 30, 245), C_CYAN, 1.5f);
            d2->AddText({a.x + S(24), a.y + S(20)}, C_TEXT, T("Keep these display settings?"));
            d2->AddText({a.x + S(24), a.y + S(52)}, C_DIM, fmt(T("They change back in %d s unless you keep them."), (int)ceil(left)).c_str());
            ImGui::SetCursorScreenPos({a.x + S(24), a.y + S(96)});
            if (big_button("##keep", "KEEP", {S(180), S(48)})) g_rev.active = false;
            ImGui::SameLine(0, S(14));
            if (big_button("##revert", "REVERT", {S(180), S(48)}, false)) revert_display();
            ImGui::End();
        }
    }
}

void snapshot_settings() {   // main thread
    Lock l; g_q.vals.clear();
    for (auto& o : options()) g_q.vals[o.key] = settings_get(o.key, o.def);
    for (const char* k : {"launcher_bindings", "launcher_nav", "launcher_prompts", "renderer", "controller_map", "toggle_buttons", "auto_repeat_buttons"}) g_q.vals[k] = settings_get(k, "");
    if (g_q.vals["remap_in_menus"].empty()) g_q.vals["remap_in_menus"] = "1";   // main.c: empty = 1 (installs that remapped before the setting)
    bindings_from_string(settings_get("launcher_bindings", "1,0,6,7,10"), g_q.bind);
    g_q.nav_on = strcmp(settings_get("launcher_nav", "1"), "0") != 0; g_q.prompts = prompt_style_from(settings_get("launcher_prompts", "auto"));
    g_q.game_layout = !strcmp(settings_get("menu_game_layout", "0"), "1");
    g_q.renderer = settings_get("renderer", "opengl");
    if (backend_gpu_amd() && strcmp(settings_get("amd_opengl", "0"), "1")) g_q.renderer = g_q.vals["renderer"] = "vulkan_native";   // what main.c started
    if (g_q.start.empty()) g_q.start = g_q.vals;
}
} // namespace

// ---------------------------------------------------------------- window thread
extern "C" int ov_is_open(void) { return g_q.open ? 1 : 0; }
/* the window shows the arrow cursor: the menu is open, or a plugin's HUD field has the keyboard and mouse */
extern "C" int ov_wants_cursor(void) { return g_q.open || plugin_hud_keyboard() ? 1 : 0; }
/* a short message at the bottom of the screen (plugins: SwrPluginApi.notice), any thread */
extern "C" void ov_notice(const char* text, float seconds) {
    if (!text || !*text) return;
    std::lock_guard<std::mutex> l(g_nm);
    if (g_notices.size() >= 4) g_notices.erase(g_notices.begin());
    g_notices.push_back({text, now_s(), seconds > 0 ? seconds : 4.f});
}
/* a notice about this start, for a game started without the Play screen: shown once pictures have been coming for a while */
static const char* g_start_notice;
extern "C" void ov_start_notice(const char* text) { g_start_notice = text; }
static void start_notice_poll() {
    if (!g_start_notice) return;
    static double t0; double t = now_s(); if (!t0) t0 = t;
    if (t - t0 > 6) { ov_notice(g_start_notice, 12); g_start_notice = nullptr; }
}
/* the window side, any platform: F1 (toggle) and, while the menu is open, keys, characters and the mouse */
extern "C" void ov_input_toggle(void) { Lock k; g_q.want_toggle = true; }
/* Esc (#38: it used to quit at once and lost unsaved progress): opens the in-game menu, whose QUIT asks again */
extern "C" void ov_escape(void) { Lock k; g_q.want_toggle = true; }
/* a plugin's HUD text field (chat) has the keyboard: keys and characters go to it while the menu is closed */
static bool hud_kb() { return !g_q.open && plugin_hud_keyboard(); }
extern "C" void ov_input_key(int ovk, int down) { if ((!g_q.open && !hud_kb()) || !ovk) return; Lock k; g_q.ev.push_back({0, ovk, down != 0}); }
extern "C" void ov_input_char(unsigned c) { if (!g_q.open && !hud_kb()) return; Lock k; g_q.ev.push_back({1, (int)c, 0}); }
extern "C" void ov_input_mouse(float x, float y) { if (!g_q.open && !hud_kb()) return; Lock k; g_q.ev.push_back({2, 0, 0, x, y}); }
extern "C" void ov_input_button(int b, int down) { if (!g_q.open && !hud_kb()) return; Lock k; g_q.ev.push_back({3, b, down != 0}); }
extern "C" void ov_input_wheel(float dy) { if (!g_q.open) return; Lock k; g_q.ev.push_back({4, 0, 0, 0, dy}); }
#ifdef _WIN32
static int ovk_from_vk(unsigned long long w) {
    switch (w) { case VK_UP: return OVK_UP; case VK_DOWN: return OVK_DOWN; case VK_LEFT: return OVK_LEFT; case VK_RIGHT: return OVK_RIGHT;
        case VK_RETURN: return OVK_ENTER; case VK_ESCAPE: return OVK_ESCAPE; case VK_TAB: return OVK_TAB; case VK_PRIOR: return OVK_PAGEUP;
        case VK_NEXT: return OVK_PAGEDOWN; case VK_SPACE: return OVK_SPACE; case VK_HOME: return OVK_HOME; case VK_END: return OVK_END;
        case VK_BACK: return OVK_BACKSPACE; case VK_DELETE: return OVK_DELETE; }
    return 0;
}
extern "C" int ov_wndproc(void* h, unsigned m, unsigned long long w, long long l) {
    (void)h;
    if (m == WM_KEYDOWN || m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) osk_input_was_pad(false);   // typing or clicking: no on-screen keyboard
    if (m == WM_KEYDOWN && w == VK_F1 && !(l & (1 << 30))) { ov_input_toggle(); return 1; }
    if (hud_kb()) {   // a plugin's HUD text field (chat) has the keyboard and the mouse
        switch (m) {
        case WM_KEYDOWN: case WM_SYSKEYDOWN: ov_input_key(ovk_from_vk(w), 1); return 1;
        case WM_KEYUP: case WM_SYSKEYUP: ov_input_key(ovk_from_vk(w), 0); return 1;
        case WM_CHAR: ov_input_char((unsigned)w); return 1;
        case WM_MOUSEMOVE: ov_input_mouse((float)(short)LOWORD(l), (float)(short)HIWORD(l)); return 1;
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: ov_input_button(0, m == WM_LBUTTONDOWN); return 1;
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: ov_input_button(1, m == WM_RBUTTONDOWN); return 1;
        }
        return 0;
    }
    if (!g_q.open) {   // menu closed: plugins may take a key (SwrPluginApi.on_key), its typed character with it
        static bool drop_char;
        if (m == WM_CHAR && drop_char) { drop_char = false; return 1; }
        if (m == WM_KEYDOWN && !(l & (1 << 30))) {
            int k = 0;
            if ((w >= 'A' && w <= 'Z') || (w >= '0' && w <= '9')) k = (int)w;
            else if (w == VK_RETURN) k = SWR_KEY_ENTER; else if (w == VK_TAB) k = SWR_KEY_TAB; else if (w == VK_SPACE) k = SWR_KEY_SPACE;
            else if (w == VK_BACK) k = SWR_KEY_BACKSPACE; else if (w >= VK_F2 && w <= VK_F12) k = SWR_KEY_F1 + (int)(w - VK_F1);
            if (k && plugin_key(k)) { drop_char = true; return 1; }
        }
        return 0;
    }
    switch (m) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: ov_input_key(ovk_from_vk(w), 1); return 1;
    case WM_KEYUP: case WM_SYSKEYUP: ov_input_key(ovk_from_vk(w), 0); return 1;
    case WM_CHAR: ov_input_char((unsigned)w); return 1;
    case WM_MOUSEMOVE: ov_input_mouse((float)(short)LOWORD(l), (float)(short)HIWORD(l)); return 1;
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: ov_input_button(0, m == WM_LBUTTONDOWN); return 1;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: ov_input_button(1, m == WM_RBUTTONDOWN); return 1;
    case WM_MOUSEWHEEL: ov_input_wheel((float)GET_WHEEL_DELTA_WPARAM(w) / WHEEL_DELTA); return 1;
    }
    return 0;
}
#endif

// ---------------------------------------------------------------- main thread (video_poll)
static volatile int g_rs_ry;   // the right stick's up/down (backends, input thread), for nav_scroll on the GL thread
extern "C" void ov_pad_rs(int ry) { g_rs_ry = ry; }
extern "C" int ov_pad(unsigned long long phys, int lx, int ly) {
    double now = now_s();
    { static bool started; if (!started) { started = true; snapshot_settings(); } }   // the settings this copy started with (g_q.start, #146)
    bool toggle = false;
    { static int at = -1, until; if (at < 0) { at = 0; const char* e = getenv("SWR_TEST_OV_AT"); if (e && *e) sscanf(e, "%d:%d", &at, &until); }   // tests: the menu
      if (at > 0 && g_frames >= at) { at = 0; Lock k; if (!g_q.open) g_q.want_toggle = true; }                                                    // opened at that frame,
      else if (!at && until > 0 && g_frames >= until) { until = 0; Lock k; if (g_q.open) g_q.want_toggle = true; } }                               // closed at the second
    { Lock k; if (g_q.want_toggle) { g_q.want_toggle = false; toggle = true; }
      g_q.ui_lang = settings_get("ui_language", "auto"); g_q.game_lang = settings_get("language", "1"); }
    std::string sc = settings_get("menu_shortcut", "home");
    unsigned long long pressed = phys & ~g_prev_phys;
    if (sc == "home" && (pressed >> 30 & 1)) toggle = true;
    if (sc == "minus_plus" && (phys >> 10 & 1) && (phys >> 11 & 1) && ((pressed >> 10 & 1) || (pressed >> 11 & 1))) toggle = true;
    if (sc == "l3_r3") { bool both = (phys >> 4 & 1) && (phys >> 5 & 1); if (both) { if (!g_hold_t0) g_hold_t0 = now; else if (g_hold_t0 > 0 && now - g_hold_t0 >= 1.0) { toggle = true; g_hold_t0 = -1; } } else g_hold_t0 = 0; }
    {   // freeze game (#129): freeze_button, unless it is the menu's own shortcut; its buttons don't reach the game (g_latch, below)
        std::string fz = settings_get("freeze_button", "none"); bool f = false;
        if (fz != sc && !g_q.open) {
            if (fz == "home" && (pressed >> 30 & 1)) f = true;
            if (fz == "minus_plus" && (phys >> 10 & 1) && (phys >> 11 & 1) && ((pressed >> 10 & 1) || (pressed >> 11 & 1))) f = true;
            if (fz == "l3_r3" && (phys >> 4 & 1) && (phys >> 5 & 1) && ((pressed >> 4 & 1) || (pressed >> 5 & 1))) f = true; }
        if (f) { swr_freeze_toggle("controller"); g_latch = true; } }
    if (pressed || lx * lx + ly * ly > 16000 * 16000) osk_input_was_pad(true);   // a controller: text fields bring the on-screen keyboard
    g_prev_phys = phys;
    bool open;
    // buttons held when the menu opened (the shortcut itself) are ignored until released: with "- and +" the menu's
    // Close (+, acts on release) otherwise closed it again the moment the combo was let go
    static unsigned long long held_at_open;
    { Lock k; if (toggle) { if (!g_q.open) { g_q.m.unlock(); snapshot_settings(); g_q.m.lock(); g_q.open = true; held_at_open = phys; backend_release_keys(); logf_(1, "menu: opened at frame %d\n", g_frames); } else g_q.open = false; } open = g_q.open; }
    held_at_open &= phys; phys &= ~held_at_open;
    g_menu_phys = phys;
    if (open || osk_open()) {   // the menu, or the on-screen keyboard of a HUD field (chat), has the controller
        g_latch = true; g_open_seen = true;
        { Lock k; if (g_q.game_layout) nav_game_layout(g_q.bind, g_opt_menu_swap, g_opt_remap_in_menus ? g_opt_pad_map : ""); memcpy(g_nav.bind, g_q.bind, sizeof g_nav.bind); g_nav.enabled = g_q.nav_on; }   // confirm / back: the game's
        if (g_nav.reset_hold(now, phys)) {   // for this menu at once (the next call takes g_q's), and saved
            { Lock k; memcpy(g_q.bind, g_nav.bind, sizeof g_q.bind); g_q.nav_on = true; }
            settings_queue("launcher_bindings", "1,0,6,7,10"); settings_queue("launcher_nav", "1"); }
        g_nav.update(phys & ~(1ull << 30), lx, ly, now);
        Lock k;   // edges accumulate until the GL thread takes them
        g_q.up |= g_nav.up; g_q.down |= g_nav.down; g_q.left |= g_nav.left; g_q.right |= g_nav.right;
        g_q.rep = g_nav.rep; if (g_nav.page) g_q.page = g_nav.page;
        for (int i = 0; i < NAV_COUNT; i++) g_q.act[i] |= g_nav.act[i];
        { static unsigned long long fprev; unsigned long long fp = phys & ~fprev; fprev = phys; g_q.face |= (int)(fp >> 3 & 1) | (int)(fp >> 2 & 1) << 1; }   // left (X) / top (Y) face buttons
        if (g_nav.any_pad) g_q.pad_used = true;
        return 1;
    }
    g_nav.update(0, 0, 0, now);
    if (g_latch && g_open_seen) { g_open_seen = false; logf_(1, "menu: closed at frame %d\n", g_frames); }
    if (g_latch) { if (phys & ~(1ull << 30)) return 1; g_latch = false; logf_(1, "menu: controller back to the game at frame %d (all buttons released)\n", g_frames); }   // closed: wait for every button to be released
    return 0;
}

// hold prompts: the input the game is about to get (backends, after the menu and before plugins_input). b: Switch
// button bits. While a prompt shows, its button is the prompt's, not the game's; once it resolves the button stays
// away from the game until released (holding - to accept must not open the map afterwards)
extern "C" unsigned long long ov_hold_filter(unsigned long long b) {
    std::lock_guard<std::mutex> l(g_hm); double now = now_s(); hold_expire(now);
    bool menu = ov_is_open();
    g_hold_after &= menu ? 0 : b; b &= ~g_hold_after;
    static double last; double dt = std::min(0.1, now - last); last = now;   // called from about 60 to 250 times a second
    HoldP* h = hold_active(); if (!h) return b;
    unsigned long long bit = 1ull << h->btn;
    bool down;
    if (menu) { int map[16]; prompts_parse_map(g_opt_pad_map, map); int pos = prompts_position(h->btn, map, 0); down = pos >= 0 && (g_menu_phys >> pos & 1); }
    else down = (b & bit) != 0;
    b &= ~bit;
    if (h->need_release < 0) h->need_release = down;   // already held when it appeared (for the map, say): a new press counts
    if (h->need_release) { if (!down) h->need_release = 0; h->frac = 0; return b; }
    if (!down) { h->held_since = 0; h->frac = std::max(0.0f, h->frac - (float)(4.8 * dt)); return b; }   // let go early: the ring empties in 0.2 s
    if (!h->held_since) h->held_since = now - h->frac * h->hold_s;
    h->frac = (float)((now - h->held_since) / h->hold_s);
    if (h->frac >= 1) { h->frac = 1; h->result = 1; if (!menu) g_hold_after |= bit; logf_(1, "hold prompt '%s': accepted\n", h->id.c_str()); }
    return b;
}

// ---------------------------------------------------------------- GL thread (glq.c, before the swap)
// test only: SWR_WIN_SHOT_FRAMES="F,F" + SWR_WIN_SHOT_PREFIX: the window's finished picture (after the present pass, so FXAA and
// the downscale are in it; menu closed) at those guest frames, as PPM
static void test_window_shot() {
    static const char* s = getenv("SWR_WIN_SHOT_FRAMES"); static const char* pre = getenv("SWR_WIN_SHOT_PREFIX"); static int last = -1;
    if (!s || !pre || g_frames == last) return;
    bool want = false; for (const char* p = s; *p;) { char* e; long v = strtol(p, &e, 10); if (v == g_frames) want = true; if (e == p) break; p = *e == ',' ? e + 1 : e; }
    if (!want) return; last = g_frames;
    typedef void (APIENTRY * RP)(int, int, int, int, unsigned, unsigned, void*); typedef void (APIENTRY * BindFB)(unsigned, unsigned);
    static RP rp = (RP)backend_gl_proc("glReadPixels"); static BindFB bind = (BindFB)backend_gl_proc("glBindFramebuffer");
    int w = 1, h = 1; backend_window_size(&w, &h); if (!rp || !bind) return;
    bind(0x8CA8, 0);   // GL_READ_FRAMEBUFFER = the window
    std::vector<unsigned char> px((size_t)w * h * 3); rp(0, 0, w, h, 0x1907, 0x1401, px.data());
    std::string path = fmt("%s-w%d.ppm", pre, g_frames); FILE* f = fopen(path.c_str(), "wb");
    if (f) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = h - 1; y >= 0; y--) fwrite(&px[(size_t)y * w * 3], 1, (size_t)w * 3, f); fclose(f); }
    gpu_gl_state_dirty();
}

// the on-screen keyboard's button hints (osk.cpp), from the player's menu bindings
void osk_prompts(ImVec2 pos) {
    if (!osk_pad_last()) { ImGui::GetForegroundDrawList()->AddText(pos, C_DIM, T("Type on the keyboard.   Left / Right: cursor   Enter: done   Esc: close   Mouse: click a key")); return; }
    std::vector<std::pair<int, const char*>> pr = {{g_q.bind[NAV_CONFIRM], "Type"}, {3, "Delete"}, {2, "Space"}, {g_q.bind[NAV_PREV], ""}, {g_q.bind[NAV_NEXT], "Cursor"}};
    bool zl = true, zr = true; for (int i = 0; i < NAV_COUNT; i++) { if (g_q.bind[i] == 8) zl = false; if (g_q.bind[i] == 9) zr = false; }
    if (zl) pr.push_back({8, "Shift"});
    if (zr) pr.push_back({9, "Symbols"});
    pr.push_back({g_q.bind[NAV_PLAY], "Done"}); pr.push_back({g_q.bind[NAV_BACK], "Leave"});
    prompt_bar(pr, menu_style(), pos, ImGui::GetForegroundDrawList());
}
/* one menu frame up to ImGui::Render, for either renderer: false = closed (nothing to draw). vk: native Vulkan draws
   the result (ov_vk_frame below), else ImGui's OpenGL3 backend */
static bool ov_begin(int w, int h, bool vk) {
    bool open; std::vector<Ev> ev; bool up, down, left, right, act[NAV_COUNT]; int rep, page, face; std::string ul, gl;
    {
        Lock k; open = g_q.open; ev.swap(g_q.ev); if (!open) { ul = g_q.ui_lang; gl = g_q.game_lang; }
        up = g_q.up; down = g_q.down; left = g_q.left; right = g_q.right; memcpy(act, g_q.act, sizeof act); rep = g_q.rep; page = g_q.page; face = g_q.face;
        g_q.up = g_q.down = g_q.left = g_q.right = false; memset(g_q.act, 0, sizeof g_q.act); g_q.page = 0; g_q.face = 0;
        if (open && !g_ready) {}   // first open below
        if (open && g_vals.empty()) g_vals = g_q.vals;
    }
    static bool was_open;
    // menu closed: a HUD-only frame when a plugin draws one or a notice shows (plugin/swr_plugin.h)
    bool pm = !open && (photo_bar() || photo_flash());   // photo mode's controls or its "Saved" message
    bool hud = !open && (plugin_hud_count() > 0 || notices_active() || pm || ach_pop_active() || ach_pop_warm());
    {   // the HUD took or gave back the keyboard: keys held across the change (the Enter that sent a chat line) would
        // stay down in ImGui and repeat into the next field
        static bool was_kb; bool kb = hud && plugin_hud_keyboard();
        if (kb != was_kb && ImGui::GetCurrentContext()) ImGui::GetIO().ClearInputKeys();
        was_kb = kb;
    }
    // closed (F1, Home, RETURN TO GAME, photo START): a display change nobody confirmed goes back, as with Esc
    if (!open) g_hdr_panel = -1;   // the menu closed with Adjust HDR open: it opens on GRAPHICS next time
    { static bool held; bool want = g_hdr_panel >= 0; if (want != held) { held = want; photo_hold(want); } }   // the game held still under it
    if (!open) { if (was_open) { was_open = false; if (g_rev.active) revert_display(); g_vals.clear(); g_quit_confirm = g_ps_confirm = g_rst_confirm = false; } if (!hud) return false; }
    if (open && !was_open) { was_open = true; g_t_open = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0; g_tab_changed = true; { Lock k; g_vals = g_q.vals; g_start = g_q.start; }
        { static const char* t = getenv("SWR_TEST_OV_TAB"); if (t && *t) g_tab = atoi(t) % ntabs(); }   // test only: open on that tab
        { static const char* h = getenv("SWR_TEST_OV_HDR"); if (h && *h) { g_tab = 1; g_hdr_last = std::max(0, atoi(h) - 1); hdr_panel_open(); } }   // test only: on Adjust HDR, on that group (1 the first)
        // #78: the key-up of the Esc that closed the menu last time never reached it (closed menus get no keys), so ImGui
        // still held Esc and its key repeat "pressed" it on the first frame: the menu closed again at once
        if (ImGui::GetCurrentContext()) ImGui::GetIO().ClearInputKeys(); }
    if (open) { ul = val("ui_language"); gl = val("language"); }   // closed: the menu's copy is gone
    lang_set(ul.c_str(), gl.c_str());   // the Play screen's choice; Display > Language changes it at once
    if (!g_ready) {
        IMGUI_CHECKVERSION(); ImGui::CreateContext(); ImGuiIO& io = ImGui::GetIO(); io.ConfigDebugHighlightIdConflicts = false;   /* no programmer popups for players */
        io.IniFilename = nullptr; io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad; io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
        load_fonts(io); apply_style(1.0f);
        if (vk) { io.BackendRendererName = "swr_vulkan"; io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset | ImGuiBackendFlags_RendererHasTextures; }
        else if (!ImGui_ImplOpenGL3_Init(nullptr)) { ImGui::DestroyContext(); Lock k; g_q.open = false; return false; }
        g_ready = true; g_t_open = ImGui::GetTime();
    }
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)w, (float)h);
    static double last; double now = now_s();
    io.DeltaTime = last > 0 ? std::max(1e-4f, (float)(now - last)) : 1.0f / 60; last = now;
    for (auto& e : ev) {
        switch (e.type) {
        case 0: {
            ImGuiKey key = ImGuiKey_None;
            switch (e.a) { case OVK_UP: key = ImGuiKey_UpArrow; break; case OVK_DOWN: key = ImGuiKey_DownArrow; break; case OVK_LEFT: key = ImGuiKey_LeftArrow; break;
                case OVK_RIGHT: key = ImGuiKey_RightArrow; break; case OVK_ENTER: key = ImGuiKey_Enter; break; case OVK_SPACE: key = ImGuiKey_Space; break;
                case OVK_ESCAPE: key = ImGuiKey_Escape; break; case OVK_TAB: key = ImGuiKey_Tab; break; case OVK_PAGEUP: key = ImGuiKey_PageUp; break; case OVK_PAGEDOWN: key = ImGuiKey_PageDown; break;
                case OVK_HOME: key = ImGuiKey_Home; break; case OVK_END: key = ImGuiKey_End; break;
                case OVK_BACKSPACE: key = ImGuiKey_Backspace; break; case OVK_DELETE: key = ImGuiKey_Delete; break; }
            if (key == ImGuiKey_Enter && g_rev.active) { if (e.b) act[NAV_CONFIRM] = true; break; }   // Enter = Keep while that question shows
            if (osk_open()) { if (e.b && key != ImGuiKey_None) osk_key(key); break; }   // the on-screen keyboard takes the PC keyboard
            if (key != ImGuiKey_None) io.AddKeyEvent(key, e.b != 0); break; }
        case 1: if (!osk_char((unsigned)e.a)) io.AddInputCharacter((unsigned)e.a); break;
        case 2: if (osk_open()) osk_mouse(e.x, e.y, -1, 0); else io.AddMousePosEvent(e.x, e.y); break;
        case 3: if (osk_open()) osk_mouse(0, 0, e.a, e.b); else io.AddMouseButtonEvent(e.a, e.b != 0); break;
        case 4: io.AddMouseWheelEvent(0, e.y); break;
        }
    }
    float sc = std::max(std::min(0.85f, w / 1500.0f), std::max(0.55f, std::min(2.2f, std::min(h / 1080.0f, w / 1700.0f))));   /* 720p: readable (#48) */ if (fabsf(sc - g_scale) > 0.01f) apply_style(sc);
    if (!vk) ImGui_ImplOpenGL3_NewFrame();
    images_update();   // plugin images made or freed since the last frame (API 7)
    ImGui::NewFrame();
    osk_frame_begin();
    if (osk_open()) { osk_nav(up, down, left, right, act, page, face); up = down = left = right = false; memset(act, 0, sizeof act); page = 0; }   // the keyboard has the controller
    if (hud) {
        SwrUi u = swr_ui((float)w, (float)h); plugin_hud_draw(&u);
        osk_draw((float)w, (float)h, osk_prompts);
        draw_notices((float)w, (float)h);
        if (ach_pop_active()) ach_pop_draw((float)w, (float)h);
        if (pm) photo_draw((float)w, (float)h);
        ImGui::Render();
        return true;
    }
    nav_frame_begin();
    g_row.pad_left = left || ImGui::IsKeyPressed(ImGuiKey_LeftArrow); g_row.pad_right = right || ImGui::IsKeyPressed(ImGuiKey_RightArrow); g_row.confirm = act[NAV_CONFIRM];
    g_row.accel = (left || right) ? nav_accel(rep) : 1;
    if (g_rev.active && act[NAV_CONFIRM]) { g_rev.active = false; g_row.confirm = false; }   // "Keep these display settings?": confirm keeps
    // Back, or + (the Play button) = return to the game; a held Esc closes once, never by key repeat
    bool close = act[NAV_BACK] || act[NAV_PLAY] || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    if (close && g_hdr_panel >= 0 && !act[NAV_PLAY]) hdr_panel_close();   // Adjust HDR: back to GRAPHICS, on its row
    else if (close) { if (g_rev.active) revert_display(); else { Lock k; g_q.open = false; } }
    // L / R: the tabs, as the Play screen's pages. In a plugin tab with pages (SwrUi.page) they go through its pages
    // first, as the Play screen's sidebar, and on to the next tab after its last page (the previous one before its first)
    int lr = act[NAV_PREV] ? -1 : act[NAV_NEXT] ? 1 : 0;
    if (lr && pg_paged(g_tab)) { PgState& s = g_pg[g_tab]; int n = s.sel + lr; if (n >= 0 && n < s.last_count) { g_pg_step = lr; lr = 0; } }
    if (g_hdr_panel >= 0) {   // Adjust HDR's side panel: L / R (PgUp / PgDn) go through its groups instead
        if (lr < 0 || ImGui::IsKeyPressed(ImGuiKey_PageUp)) hdr_panel_step(-1);
        if (lr > 0 || ImGui::IsKeyPressed(ImGuiKey_PageDown)) hdr_panel_step(1);
    } else {
        if (lr < 0 || ImGui::IsKeyPressed(ImGuiKey_PageUp)) { g_tab = (g_tab + ntabs() - 1) % ntabs(); g_tab_changed = true; }
        if (lr > 0 || ImGui::IsKeyPressed(ImGuiKey_PageDown)) { g_tab = (g_tab + 1) % ntabs(); g_tab_changed = true; }
    }
    menu_open_apply();   // a plugin's menu_open: its tab (and page)
    if (pg_paged(g_tab) && !io.WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Tab, false)) g_pg_step = io.KeyShift ? -1 : 1;   // keyboard: Tab / Shift+Tab
    draw_menu((float)w, (float)h, ImGui::GetTime());
    // the controller, and the keyboard's Up / Down (ImGui's own nav never enters the rows: InvisibleButton is NoNav)
    if (!g_rev.active && !osk_open() && !io.WantTextInput) { down = down || ImGui::IsKeyPressed(ImGuiKey_DownArrow); up = up || ImGui::IsKeyPressed(ImGuiKey_UpArrow); }
    if (!g_rev.active) nav_after(down ? 1 : up ? -1 : 0, left, right, page);
    if (!g_rev.active && !osk_open()) nav_scroll(nav_stick_scroll(g_rs_ry, io.DeltaTime));   // the right stick scrolls the pane
    osk_draw((float)w, (float)h, osk_prompts);
    draw_notices((float)w, (float)h);
    ImGui::Render();
    return true;
}

extern "C" void ov_gl_frame(void) {
    start_notice_poll();
    static const bool shot_after = getenv("SWR_WIN_SHOT_OVERLAY") != nullptr;   // test only: the shot includes the menu / HUD
    if (!shot_after) test_window_shot();
    int w = 1, h = 1; backend_window_size(&w, &h);
    if (!ov_begin(w, h, false)) { if (shot_after) test_window_shot(); return; }
    // draw into the window's framebuffer (with renderer=vulkan the runtime redirects framebuffer 0 to the image Vulkan presents)
    typedef void (APIENTRY * BindFB)(unsigned, unsigned); typedef void (APIENTRY * GetI)(unsigned, int*); typedef void (APIENTRY * Clip)(unsigned, unsigned);
    typedef void (APIENTRY * En)(unsigned); typedef unsigned char (APIENTRY * IsEn)(unsigned); typedef void (APIENTRY * VP)(int, int, int, int);
    static BindFB bind = (BindFB)backend_gl_proc("glBindFramebuffer"); static GetI geti = (GetI)backend_gl_proc("glGetIntegerv");
    static Clip clip = (Clip)backend_gl_proc("glClipControl"); static En en = (En)backend_gl_proc("glEnable"), dis = (En)backend_gl_proc("glDisable");
    static IsEn isen = (IsEn)backend_gl_proc("glIsEnabled"); static VP vp = (VP)backend_gl_proc("glViewport");
    int origin = 0x8CA1, depth = 0x935F; if (geti) { geti(0x935C, &origin); geti(0x935D, &depth); }   // GL_CLIP_ORIGIN, GL_CLIP_DEPTH_MODE
    bool srgb = isen && isen(0x8DB9);
    if (bind) bind(0x8D40, 0); if (clip) clip(0x8CA1, 0x935E); if (srgb && dis) dis(0x8DB9); if (vp) vp(0, 0, w, h);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    if (shot_after) test_window_shot();
    if (clip) clip((unsigned)origin, (unsigned)depth); if (srgb && en) en(0x8DB9);
    gpu_gl_state_dirty();
    { // test only: SWR_OV_SHOTS="N,N" (Nth menu frame) + SWR_OV_SHOT_PREFIX: the window with the menu, as PPM
      static const char* shots = getenv("SWR_OV_SHOTS"); static const char* pre = getenv("SWR_OV_SHOT_PREFIX"); static int n;
      n++;
      if (shots && pre) { bool want = false; for (const char* p = shots; *p;) { char* e; long v = strtol(p, &e, 10); if (v == n) want = true; if (e == p) break; p = *e == ',' ? e + 1 : e; }
        typedef void (APIENTRY * RP)(int, int, int, int, unsigned, unsigned, void*); static RP rp = (RP)backend_gl_proc("glReadPixels");
        if (want && rp) { std::vector<unsigned char> px((size_t)w * h * 3); rp(0, 0, w, h, 0x1907, 0x1401, px.data());
          std::string path = fmt("%s-m%d.ppm", pre, n); FILE* f = fopen(path.c_str(), "wb");
          if (f) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = h - 1; y >= 0; y--) fwrite(&px[(size_t)y * w * 3], 1, (size_t)w * 3, f); fclose(f); } } } }
}

// ---------------------------------------------------------------- native Vulkan (renderer's present, snxvk ui.c vk_ov_draw)
// The menu's triangles for the Vulkan renderer: vertices as ImGui writes them (x, y, u, v, RGBA bytes: 20 bytes, the
// layout of the renderer's own menu pass), 16-bit indices, one command per scissor/texture run. Textures go over whole,
// premultiplied (the pass blends premultiplied), each time ImGui changes one (new glyphs, a new UI scale).
extern "C" {
typedef struct { float x0, y0, x1, y1; unsigned count, first_index; int vertex_offset, tex; } OvVkCmd;
typedef struct { int slot, w, h; const unsigned char* px; } OvVkTex;
typedef struct { float w, h; const void* vtx; int nvtx; const unsigned short* idx; int nidx; const OvVkCmd* cmd; int ncmd;
                 const OvVkTex* tex; int ntex; } OvVkFrame;
int ov_vk_frame(OvVkFrame* f);
}
namespace {
const int OV_VK_SLOTS = 24;   // ImGui's atlas (rarely two) and the plugins' images (SwrPluginApi.image_create): slots 1..24, 0 = none; OV_SLOTS in snxvk vk/ui.c
std::vector<ImDrawVert> g_vv; std::vector<ImDrawIdx> g_vi; std::vector<OvVkCmd> g_vc; std::vector<OvVkTex> g_vt;
std::vector<unsigned char> g_vpx[OV_VK_SLOTS + 1]; bool g_vslot_used[OV_VK_SLOTS + 1];
void vk_textures(ImDrawData* dd) {
    g_vt.clear();
    if (!dd->Textures) return;
    for (ImTextureData* t : *dd->Textures) {
        if (t->Status == ImTextureStatus_OK) continue;
        int slot = (int)t->GetTexID();
        if (t->Status == ImTextureStatus_WantDestroy) {
            if (slot > 0 && slot <= OV_VK_SLOTS) g_vslot_used[slot] = false;
            t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); continue;
        }
        if (slot <= 0 || slot > OV_VK_SLOTS) {   // WantCreate
            slot = 0; for (int i = 1; i <= OV_VK_SLOTS; i++) if (!g_vslot_used[i]) { slot = i; break; }
            if (!slot) continue;   // no room: those glyphs don't show
            g_vslot_used[slot] = true;
        }
        std::vector<unsigned char>& px = g_vpx[slot]; px.resize((size_t)t->Width * t->Height * 4);
        const unsigned char* s = (const unsigned char*)t->GetPixels();
        for (size_t i = 0, n = (size_t)t->Width * t->Height; i < n; i++) {
            if (t->Format == ImTextureFormat_Alpha8) { unsigned char a = s[i]; px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = px[i * 4 + 3] = a; }
            else { const unsigned char* p = s + i * 4; unsigned a = p[3];
                   px[i * 4] = (unsigned char)((p[0] * a + 127) / 255); px[i * 4 + 1] = (unsigned char)((p[1] * a + 127) / 255);
                   px[i * 4 + 2] = (unsigned char)((p[2] * a + 127) / 255); px[i * 4 + 3] = (unsigned char)a; }
        }
        g_vt.push_back({slot, t->Width, t->Height, px.data()});
        t->SetTexID((ImTextureID)slot); t->SetStatus(ImTextureStatus_OK);
    }
}
} // namespace

/* the renderer's GPU thread, once per present: 1 = the menu is open and f says what to draw */
extern "C" int ov_vk_frame(OvVkFrame* f) {
    start_notice_poll();
    if (!g_q.open && !g_ready && !plugin_hud_count() && !notices_active() && !ach_pop_active() && !ach_pop_warm() && !photo_bar() && !photo_flash()) return 0;
    int w = 1, h = 1; backend_window_size(&w, &h);
    if (!ov_begin(w, h, true)) return 0;
    ImDrawData* dd = ImGui::GetDrawData();
    vk_textures(dd);
    g_vv.clear(); g_vi.clear(); g_vc.clear();
    for (const ImDrawList* l : dd->CmdLists) {
        int vb = (int)g_vv.size(), ib = (int)g_vi.size();
        g_vv.insert(g_vv.end(), l->VtxBuffer.begin(), l->VtxBuffer.end());
        g_vi.insert(g_vi.end(), l->IdxBuffer.begin(), l->IdxBuffer.end());
        for (const ImDrawCmd& c : l->CmdBuffer) {
            if (c.UserCallback || !c.ElemCount) continue;
            ImVec2 o = dd->DisplayPos;
            g_vc.push_back({c.ClipRect.x - o.x, c.ClipRect.y - o.y, c.ClipRect.z - o.x, c.ClipRect.w - o.y, c.ElemCount,
                            (unsigned)ib + c.IdxOffset, vb + (int)c.VtxOffset, (int)c.GetTexID()});
        }
    }
    *f = {(float)w, (float)h, g_vv.data(), (int)g_vv.size(), g_vi.data(), (int)g_vi.size(), g_vc.data(), (int)g_vc.size(),
          g_vt.data(), (int)g_vt.size()};
    return 1;
}

// ---------------------------------------------------------------- SwrPluginApi entries (plugin.c), any thread
extern "C" int ov_image_create(const unsigned char* rgba, int w, int h) {
    if (!rgba || w <= 0 || h <= 0 || w > 4096 || h > 4096) return 0;
    PlugImg m; m.w = w; m.h = h; m.px.assign(rgba, rgba + (size_t)w * h * 4);
    std::lock_guard<std::mutex> l(g_im); int id = g_img_next++; g_imgs[id] = std::move(m); return id;
}
extern "C" void ov_image_free(int id) { std::lock_guard<std::mutex> l(g_im); auto it = g_imgs.find(id); if (it != g_imgs.end()) it->second.free_req = true; }
extern "C" void ov_menu_open(const char* tab, const char* page) {
    { std::lock_guard<std::mutex> l(g_mo); g_mo_req = true; g_mo_tab = tab ? tab : ""; g_mo_page = page ? page : ""; }
    Lock k; if (!g_q.open) g_q.want_toggle = true;   // ov_pad opens it (as the menu shortcut does)
}

// test only (fe.cpp SWR_FE_HOLD_TEST): a hold prompt drawn over the launcher, for screenshots
void ov_hold_test_draw(float W, float H, const char* text, int btn, float frac) { hold_draw(W, H, text, btn, frac, 1.0); notice_lift_reset(); }

