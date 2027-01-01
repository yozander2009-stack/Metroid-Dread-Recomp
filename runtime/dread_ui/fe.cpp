// Metroid Dread front end: first-run setup and the Play / settings screens, drawn with Dear ImGui + Direct3D 11
// in the game's own window before the game starts (backend_win32.c). Direct3D leaves no pixel format on the window,
// so OpenGL or Vulkan can take it over afterwards: one process, one window.
// Linux (backend_linux.c): the same screens in their own X11 window with OpenGL 3 (the host at the end of this file); it
// closes on Play and the game opens its window. The system side is fe_sys_linux.cpp.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <objbase.h>
#else
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/XKBlib.h>
#include <X11/keysym.h>
#include <GL/glx.h>
#include <dlfcn.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
#endif
#include <cstdio>
#include <cmath>
#include <cctype>
#include <algorithm>
#include "imgui.h"
#include "imgui_internal.h"
#ifdef _WIN32
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#else
#include "imgui_impl_opengl3.h"
#endif
#include "../achievements.h"
#include "ui.h"
#include "fe.h"
#include "fe_sys.h"
#include "../sdl3.h"
#ifndef _WIN32
#include "../x11_vk.h"   // X11 keys as Windows key codes, for keyboard_map
#endif

#ifdef _WIN32
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
extern "C" void backend_fe_fullscreen(int on);
extern "C" int backend_is_fullscreen(void);
#ifdef _WIN32
extern "C" int backend_gpu_amd(void);   // backend_win32.c: an AMD card drives the main display
#endif
#else
extern char** environ;
#endif

using namespace ui;
#include "../plugin/swr_plugin.h"   // SWR_INPUT_* (the on-screen keyboard test)
void ov_hold_test_draw(float W, float H, const char* text, int btn, float frac);
void osk_input_was_pad(bool pad); void osk_frame_begin(); int osk_field(const char* label, char* buf, int cap, int filter, bool open, bool hud);
bool osk_pad_last(); bool osk_open_for(ImGuiID id); bool osk_key(ImGuiKey key); bool osk_char(unsigned c); void osk_mouse(float x, float y, int button, int down);
void osk_nav(bool up, bool down, bool left, bool right, const bool act[ui::NAV_COUNT], int page, int face); void osk_draw(float W, float H, const std::function<void(ImVec2)>& prompts);
bool osk_open();   // osk.cpp (global)
namespace fe {

[[maybe_unused]] static const bool g_tr_set = (g_tr = T, true);   // fe.h tr() / trf(): this screen's language

// ---------------------------------------------------------------- state
#ifdef _WIN32
static HWND g_hwnd; static ID3D11Device* g_dev; static ID3D11DeviceContext* g_ctx; static IDXGISwapChain* g_sc; static ID3D11RenderTargetView* g_rtv;
#else
static void* g_hwnd;   // the pickers' owner window: none on Linux (zenity / kdialog open their own)
static void backend_fe_fullscreen(int on); static int backend_is_fullscreen(void);   // the front end's own window (host below)
static bool g_focused = true; static double g_rumble_off;   // window focus; when the PULSE test rumble stops
#endif
static bool g_quit, g_play, g_resize;
static IniFile g_ini; static bool g_ini_dirty;
enum Page { PG_SETUP, PG_PLAY, PG_DISPLAY, PG_GRAPHICS, PG_GAMEPLAY, PG_AUDIO, PG_CONTROLS, PG_MODS, PG_CHEATS, PG_ACH, PG_ADVANCED, PG_ABOUT, PG_COUNT };
static const char* const PAGE_NAMES[PG_COUNT] = {"SETUP", "PLAY", "DISPLAY", "GRAPHICS", "GAMEPLAY", "AUDIO", "CONTROLS", "MODS", "CHEATS", "ACHIEVEMENTS", "ADVANCED", "CREDITS"};
static Page g_page = PG_PLAY; static bool g_page_changed = true;
static Nav g_nav; static PadState g_pad; static PromptStyle g_prompts = PROMPT_AUTO;
static int g_rs_ry;   // the right stick's up/down this frame (0 in the background)
static std::string get(const char* k);
// [Launcher] menu_game_layout=1 (default 0): Confirm / Back and the prompts follow the game (below); 0: launcher_bindings
// and launcher_prompts, as before
static bool game_layout() { return get("menu_game_layout") == "1"; }
// the controller_map the game's menus use: none with remap_in_menus=0 (#129: A and B stay on the right and bottom buttons there)
static std::string menu_pad_map() { return get("remap_in_menus") == "0" ? std::string() : get("controller_map"); }
static void nav_restore() {   // launcher_bindings as saved (an unbound or broken entry: the defaults)
    int b[NAV_COUNT]; memcpy(b, NAV_DEFAULT, sizeof b); bindings_from_string(get("launcher_bindings").c_str(), b);
    memcpy(g_nav.bind, b, sizeof b);
}
// the prompts' style: the icons the game will show (as prompts.c / svc_fs.c icon_pack_apply pick them), so the Play
// screen, the in-game menu and the game look alike. Without live icons the Xbox / PlayStation ones need their icon pack
static PromptStyle fe_style(const std::string& pad_name) {
    if (!game_layout()) return prompt_resolve(g_prompts, pad_name.c_str());
    std::string ic = get("button_icons");
    PromptStyle s = ic == "xbox" ? PROMPT_XBOX : (ic == "ps4" || ic == "ps5") ? PROMPT_PS : ic == "switch" ? PROMPT_NINTENDO : prompt_resolve(PROMPT_AUTO, pad_name.c_str());
    if (get("live_button_icons") == "1" || s == PROMPT_NINTENDO) return s;
    static double t0 = -10; static bool xb, ps;   // the packs installed: looked at every 2 seconds
    if (ImGui::GetTime() - t0 > 2) { t0 = ImGui::GetTime(); auto pack = [](const char* n) { return dir_exists(join(join(mods_dir(), n), "romfs")); };
        xb = pack("Switch to XBOX Layout"); ps = pack("Switch to PS4 Layout") || pack("Switch to PS5 Layout"); }
    return (s == PROMPT_XBOX ? xb : ps) ? s : PROMPT_NINTENDO;
}
static std::string g_flash; static double g_flash_t;
static SetupJob g_job; enum SetupStep { SS_WELCOME, SS_RUNNING, SS_FAILED, SS_DONE } ; static SetupStep g_ss = SS_WELCOME;
static bool g_restart_after_setup, g_do_restart;   // updates: start the new EXE after the rebuild / now
static bool g_play_after_setup;   // PLAY with game code that needs a rebuild: the game starts when the rebuild is done
static bool g_rebuild_on_start;   // the Play screen was to be skipped (skip_launcher, --play) but the game code needs a rebuild
static bool g_auto_continue;      // a rebuild the front end started by itself: back to the Play screen when it is done
static bool g_auto_rebuild_tried; // stale game code is rebuilt automatically once per start (a failure stays on its page)
static bool g_first_install;   // the game was not compiled when this screen opened: settings are picked after setup
static std::vector<OldInstall> g_old; static bool g_mig_settings = true, g_mig_saves = true, g_mig_mods = true, g_mig_caches = true;
static std::string g_mig_report;
static Hardware g_hw; static bool g_hw_done;
static std::vector<Mod> g_mods; static int g_mod_sel = -1;
static int g_old_bind[NAV_COUNT];
static int g_frame_no; static bool g_test; static unsigned long long test_input();   // test hooks, below

static void flash(const std::string& s) { g_flash = T(s); g_flash_t = ImGui::GetTime(); }   // whole messages are translated here; built ones with T() on their format
static std::string g_mod_page;   // MODS: the folder whose own page is open (page_mod_options); empty: the list
static int g_store_view;         // MODS: 0 the mod list, 1 the mod store (GameBanana), 2 one of its mods (g_store_sel)
static bool g_kb_goto;           // CONTROLS: open at the keyboard and mouse settings, far down the page
static void go(Page p) { if (p != g_page) { g_page = p; g_page_changed = true; g_mod_page.clear(); g_store_view = 0; } }
// the import buttons: the work runs on its own thread (fe_mods.cpp), import_frame shows how it went
static bool g_play_after_import;   // PLAY while a mod is being added: the game starts when it is in
static void import_go(int kind, const std::string& path, int pack = 0) {
    int st = store_install_state().stage;
    if (st == 1 || st == 4 || !import_start(kind, path, pack)) flash("Another mod is being installed: try again when it is done.");
}
static std::vector<ModCode> g_ask; static int g_ask_then;   // mods whose program code the player hasn't allowed: asked one by one (ask_screen), then 1 play_or_rebuild, 2 the game
static double g_ask_t;   // when this question was first drawn (-1: not yet)
static bool ask_first(int then) { g_ask = mods_code_pending(); g_ask_then = then; g_ask_t = -1; if (!g_ask.empty()) g_focus_first = true; return !g_ask.empty(); }
// the texts of each fan translation (runtime/lang_packs.h) on Display and Mods. web: the row that opens its url
struct LangTexts { int lang; const char *row, *installed, *web, *help, *mods, *done; };
static const LangTexts LANG_TEXTS[] = {
    {9, "Portuguese text", "Installed: the JumpmanClub Brasil fan translation", "Download the translation from JumpmanClub Brasil's website",
     "Metroid Dread has no Portuguese of its own: this is the fan translation by JumpmanClub Brasil (MrVtR, CaninosVermelhos, "
     "Davi Prado, hhgo cb, EsaanAlencar). It applies at the next game start. With it on, button symbols inside text "
     "stay Switch-style: the translation and the icon packs change the same font texture.",
     "Portuguese text: applies with Display > Language > Portuguese", "Portuguese translation installed"},
    {100, "Arabic text", "Installed: the Arabic fan translation by Hesham", "Download Hesham's Arabic translation",
     "Metroid Dread has no Arabic of its own: this is for a fan translation you add yourself. It applies at the next game start, and only "
     "while this language is chosen. If it has program code, you are asked before it is installed. These menus stay in English.",
     "Arabic text: applies with Display > Language > Arabic", "Arabic translation installed"},
};
static const LangTexts* lang_texts_of(const LangPack* k) { if (k) for (auto& x : LANG_TEXTS) if (x.lang == k->lang) return &x; return nullptr; }
static bool leaving() { return (g_quit || g_play) && import_leave(); }   // never in the middle of an import

// ---------------------------------------------------------------- pictures (the mod store's thumbnails and screenshots)
struct Tex { ImTextureID id = 0; int w = 0, h = 0; };
static std::map<std::string, Tex> g_tex;
static ImTextureID tex_create(const unsigned char* px, int w, int h) {
#ifdef _WIN32
    if (!g_dev) return 0;
    D3D11_TEXTURE2D_DESC d = {}; d.Width = (UINT)w; d.Height = (UINT)h; d.MipLevels = 1; d.ArraySize = 1; d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count = 1; d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA s = {px, (UINT)w * 4, 0}; ID3D11Texture2D* t = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&d, &s, &t))) return 0;
    ID3D11ShaderResourceView* v = nullptr; HRESULT hr = g_dev->CreateShaderResourceView(t, nullptr, &v); t->Release();
    return SUCCEEDED(hr) ? (ImTextureID)v : 0;
#else
    GLuint t = 0; glGenTextures(1, &t); if (!t) return 0;
    glBindTexture(GL_TEXTURE_2D, t);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glBindTexture(GL_TEXTURE_2D, 0);
    return (ImTextureID)(intptr_t)t;
#endif
}
static void tex_free_all() {   // before the device / context goes
    for (auto& t : g_tex) if (t.second.id) {
#ifdef _WIN32
        ((ID3D11ShaderResourceView*)t.second.id)->Release();
#else
        GLuint n = (GLuint)(intptr_t)t.second.id; glDeleteTextures(1, &n);
#endif
    }
    g_tex.clear();
}
// the picture at url: 0 while it downloads (the first call starts it; only call it for what is on screen)
static const Tex* tex_get(const std::string& url) {
    if (url.empty()) return nullptr;
    auto it = g_tex.find(url); if (it != g_tex.end()) return it->second.id ? &it->second : nullptr;
    int w = 0, h = 0; std::vector<unsigned char> px;
    if (!store_image_take(url, &w, &h, &px)) return nullptr;
    Tex t; t.id = tex_create(px.data(), w, h); t.w = w; t.h = h; g_tex[url] = t;
    return t.id ? &g_tex[url] : nullptr;
}

// ---------------------------------------------------------------- settings access
extern "C" const char* settings_cli(const char* k);   // main.c: this launch's --key=value, or NULL
extern "C" void settings_cli_drop(const char* k);
static std::string get(const char* k) { if (const char* v = settings_cli(k)) return v; const Opt* o = find_option(k); return g_ini.get(k, o ? o->def : ""); }
static void set(const char* k, const std::string& v) { settings_cli_drop(k); const Opt* o = find_option(k); g_ini.set(o ? o->section : "Launcher", k, v); g_ini_dirty = true; }
static bool getb(const char* k) { return get(k) == "1"; }

static bool draw_opt(const char* key, const char* tag = nullptr) {
    const Opt* o = find_option(key); if (!o) return false;
    std::string cur = get(key); bool ch = false;
    std::string id = std::string("##") + key;
    switch (o->type) {
    case OPT_BOOL: { bool v = cur == "1"; if (row_bool(id.c_str(), o->label, &v, tag)) { set(key, v ? "1" : "0"); ch = true; } break; }
    case OPT_CHOICE: {
        std::string v; if (row_opt_choice(id.c_str(), *o, cur, tag, &v)) { set(key, v); ch = true; } break; }   // a hand-set value stays: "Custom (165)"
    case OPT_FLOAT: case OPT_INT: {
        bool empty = o->empty_label && cur.empty();
        float v = empty ? o->lo : (float)atof(cur.c_str()); std::string t = o->type == OPT_INT ? fmt("%d", (int)lroundf(v)) : fmt("%.2f", v);
        if (!strcmp(key, "volume") || !strcmp(key, "music_volume") || !strcmp(key, "fanfare_volume") || !strcmp(key, "ambience_volume") || !strcmp(key, "effects_volume") || !strcmp(key, "rumble")) t = (int)v == 0 ? "Off" : fmt("%d%%", (int)lroundf(v));
        if (!strcmp(key, "stick_deadzone") || !strcmp(key, "stick_deadzone_right")) t = fmt("%d%%", (int)(v * 100 / 32767));
        if (empty) t = o->empty_label;
        if (row_slider(id.c_str(), o->label, &v, o->lo, o->hi, o->step, t.c_str(), tag)) {
            set(key, o->empty_label && v <= o->lo ? "" : o->type == OPT_INT ? fmt("%d", (int)lroundf(v)) : fmt("%g", roundf(v * 100) / 100)); ch = true; }
        break; }
    }
    if (o->help && *o->help) help_text(o->help);
    return ch;
}

// ---------------------------------------------------------------- environment for the game (same switches the Python launcher set)
#ifdef _WIN32
static void env(const char* name, bool on) {
    SetEnvironmentVariableA(name, on ? "1" : nullptr); char b[160]; snprintf(b, sizeof b, "%s=%s", name, on ? "1" : ""); _putenv(b);
}
#else
static void env(const char* name, bool on) { if (on) setenv(name, "1", 1); else unsetenv(name); }
#endif
extern "C" int g_amd_test;   // main.c: this program is "... AMD test.exe" / "Metroid Dread AMD test"
static bool fe_amd_test() { return g_amd_test != 0; }
static void apply_env(const IniFile& ini) {
    // never inherit stray test / diagnostic switches
    std::vector<std::string> drop;
#ifdef _WIN32
    LPWCH all = GetEnvironmentStringsW();
    for (LPWCH p = all; *p; p += wcslen(p) + 1) { std::string s = utf8(p); if (_strnicmp(s.c_str(), "SWR_", 4) == 0 && !path_env_kept(s.c_str())) drop.push_back(s.substr(0, s.find('='))); }
    FreeEnvironmentStringsW(all);
#else
    // SWR_RECOMPILER is the AppImage's, not a switch; the folders (SWR_SAVES_DIR...) stay for a restart
    for (char** p = environ; *p; p++) if (!strncmp(*p, "SWR_", 4) && strncmp(*p, "SWR_RECOMPILER=", 15) && !path_env_kept(*p)) { std::string s = *p; drop.push_back(s.substr(0, s.find('='))); }
#endif
    // the AMD test build sets its own switches (SWR_NO_GLQ, SWR_AMD_TEST_MODE, ...) before this: kept
    if (!getenv("SWR_FE_TEST") && !fe_amd_test()) for (auto& d : drop) env(d.c_str(), false);
    env("SWR_SYNC_SHADERS", ini.get("wait_for_shaders", "1") == "1");
    env("SWR_LOADING_60", ini.get("loading_60fps", "1") == "1");
    env("SWR_CUTSCENES_60FPS", ini.get("cutscenes_60fps", "1") == "1");
    env("SWR_SKIP_CUTSCENES", atoi(ini.get("skip_cutscenes", "0").c_str()) != 0);
}

// ---------------------------------------------------------------- D3D11
#ifdef _WIN32
static void make_rtv() { ID3D11Texture2D* bb; g_sc->GetBuffer(0, IID_PPV_ARGS(&bb)); g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv); bb->Release(); }
// The Play screen presents with the BitBlt model (DXGI_SWAP_EFFECT_DISCARD), not a flip model. Once a flip-model
// swapchain has been on a window, OpenGL and Vulkan presents to that window never show (MEASURED 2026-10-22), so the
// game used to get a second window after PLAY: the Play screen vanished, a new window appeared, fullscreen was entered
// again and focus moved. With the BitBlt model the game keeps this window (backend_win32.c win_thread, fe_used_flip).
// SWR_FE_FLIP=1 = the old flip model (and the second window). A failing model falls back to the other one, then WARP.
static int g_flip_used;
extern "C" int fe_used_flip(void) { return g_flip_used; }
extern "C" void logf_(int lvl, const char* f, ...);   // plat.c
static bool d3d_init() {
    const bool flip_first = getenv("SWR_FE_FLIP") != nullptr;
    D3D_FEATURE_LEVEL fl; const D3D_FEATURE_LEVEL want[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    for (int i = 0; i < 2; i++) {
        const bool flip = (i == 0) == flip_first;
        DXGI_SWAP_CHAIN_DESC sd = {}; sd.BufferCount = flip ? 2 : 1; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = g_hwnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = flip ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_DISCARD;
        HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, want, 2, D3D11_SDK_VERSION, &sd, &g_sc, &g_dev, &fl, &g_ctx);
        if (FAILED(hr)) hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 2, D3D11_SDK_VERSION, &sd, &g_sc, &g_dev, &fl, &g_ctx);
        if (FAILED(hr)) { logf_(1, "front end: Direct3D 11 %s swapchain failed (0x%08lx)\n", flip ? "flip-model" : "BitBlt", (unsigned long)hr); continue; }
        g_flip_used = flip; make_rtv(); return true;
    }
    return false;
}
static void d3d_shutdown() {
    if (g_ctx) { g_ctx->ClearState(); g_ctx->Flush(); }
    if (g_rtv) g_rtv->Release(); if (g_sc) g_sc->Release(); if (g_ctx) g_ctx->Release(); if (g_dev) g_dev->Release();
    g_rtv = nullptr; g_sc = nullptr; g_ctx = nullptr; g_dev = nullptr;
}
#endif

// ---------------------------------------------------------------- pieces
#ifndef _WIN32
void fe_x11_screen(int* w, int* h, int* hz);   // host below
#endif
static float native_scale() {
    bool docked = getb("docked"); std::string asp = get("aspect");
#ifdef _WIN32
    RECT r; GetWindowRect(GetDesktopWindow(), &r); float sh = (float)(r.bottom - r.top);
#else
    int sw = 1920, shi = 1080, hz = 60; fe_x11_screen(&sw, &shi, &hz); float sh = (float)shi;
#endif
    float s = sh / game_base_h(docked, asp.c_str()); s = roundf(s * 20) / 20; return std::max(0.25f, std::min(9.6f, s));
}

static void resolution_rows(bool live_tag) {
    bool docked = getb("docked"); std::string asp = get("aspect");
    float v = (float)atof(get("resolution").c_str()); if (v <= 0) v = 1;
    std::string t = res_text(v, docked, asp.c_str());
    if (row_slider("##res", "Internal resolution", &v, 0.25f, 9.6f, 0.05f, t.c_str(), live_tag ? "LIVE" : nullptr)) set("resolution", fmt("%g", roundf(v * 100) / 100));
    std::vector<ResPreset> pre = res_presets(docked, asp.c_str()); float nat = native_scale();
    std::vector<std::string> items; for (auto& p : pre) items.push_back(p.name); items.push_back("SCREEN");
    int idx = res_preset_index(pre, v); if (idx < 0 && fabsf(v - nat) < 0.001f) idx = (int)pre.size();
    int pick = row_chips("##respre", "Preset", items, idx, nullptr, res_preset_before(pre, v));
    if (pick >= 0) set("resolution", fmt("%g", pick < (int)pre.size() ? pre[pick].scale : nat));
    help_text(fmt(T("Presets set the picture height (4K = 2160 lines). SCREEN = your screen's height, %s. Above your screen it is averaged down (smoother edges, no shimmer)."), res_text(native_scale(), docked, asp.c_str()).c_str()).c_str());
}

static void controller_status_card() {
    section("CONTROLLER");
    std::string n = g_pad.name.empty() ? std::string(T("No controller detected (keyboard and mouse work)")) : fmt(T("%s \xE2\x80\x94 connected"), T(g_pad.name).c_str());
    row_text("Player 1", n.c_str(), g_pad.name.empty() ? C_DIM : C_OK);
    if (row_button("##ctlcfg", "Controller settings", "CONFIGURE")) go(PG_CONTROLS);
    if (row_button("##kbcfg", "Keyboard and mouse settings", "CONFIGURE")) { go(PG_CONTROLS); g_kb_goto = true; }
}

// ---------------------------------------------------------------- settings picked for this PC (Play screen AUTO-SET, Advanced,
// and once after first-time setup when nothing was brought over from an older installation)
struct Rec { float res = 1; std::string fps, af, asp, sharp, renderer, summary, note; };
static Rec recommend() {
    if (!g_hw_done) { g_hw = detect_hardware(); g_hw_done = true; }
    Rec r; float ratio = (float)g_hw.w / std::max(1, g_hw.h);
    r.asp = ratio >= 3.0f ? "32:9" : ratio >= 2.2f ? "21:9" : fabsf(ratio - 1.6f) < 0.02f ? "16:10" : "16:9";
    float base = game_base_h(true, r.asp.c_str()), native = roundf(g_hw.h / base * 20) / 20;
    r.res = g_hw.tier == "high" ? (g_hw.h >= 2000 ? native : std::max(native, 2.0f)) : g_hw.tier == "mid" ? std::min(native, 1.5f) : 1.0f;
    r.fps = g_hw.hz >= 230 && g_hw.tier == "high" && g_hw.cores >= 8 ? "240" : g_hw.hz >= 164 && g_hw.tier == "high" && g_hw.cores >= 8 ? "165" : g_hw.hz >= 140 && g_hw.tier != "low" ? "144" : g_hw.hz >= 115 && g_hw.tier != "low" ? "120" : g_hw.hz >= 88 && g_hw.hz < 115 && g_hw.tier != "low" ? "90" : "1";
    r.af = g_hw.tier != "low" ? "16" : "4";
    r.sharp = base * r.res < g_hw.h - 1 ? "25" : "0";   // the picture is stretched to the screen: a light sharpen
    // renderer: above 60 FPS on a discrete NVIDIA / AMD card native Vulkan is clearly smoother (2026-10-23, RTX 5070, 240 cap:
    // seconds under 200 FPS 2 vs 33-35 with OpenGL, whose driver-call thread is the limit in heavy rooms). At 60 both hold 60, and
    // OpenGL is the most tested; integrated graphics stay on OpenGL (native Vulkan untested there). It falls back to OpenGL by itself.
    // 2026-11-11 (owner: Vulkan where it runs better, OpenGL elsewhere):
    //  - modern discrete cards only (NVIDIA RTX / GTX 16, AMD RX 5000 and newer). Older cards (GTX 1080 tester) stall on
    //    native Vulkan's first-time pipeline builds (~110 ms each, 9 s in 3 min), so they stay on OpenGL; so do integrated
    //    graphics and Intel (untested on native Vulkan).
    //  - NVIDIA: native Vulkan above 60 FPS only; at 60 both hold 60 and OpenGL is the most tested.
    //  - AMD on Windows: native Vulkan at any rate (AMD's OpenGL driver: issues #12/#39/#49/#55/#62 crash in atio6axx, and
    //    native Vulkan ran for those reporters). On Linux Mesa's OpenGL is fine, so the NVIDIA rule.
    {
        std::string g = g_hw.gpu; for (auto& c : g) c = (char)toupper((unsigned char)c);
        auto has = [&](const char* s) { return g.find(s) != std::string::npos; };
        bool nv_modern = has("NVIDIA") && (has("RTX") || has("GTX 16"));
        int rx = 0; size_t p = g.find("RX "); if (p != std::string::npos) rx = atoi(g.c_str() + p + 3);
        bool amd_modern = (has("AMD") || has("RADEON")) && rx >= 5000;
        bool vk = false;
        if (!g_hw.integrated && nv_modern && r.fps != "1") vk = true;
        if (!g_hw.integrated && amd_modern) {
#ifdef _WIN32
            vk = true;
#else
            vk = r.fps != "1";
#endif
        }
        r.renderer = vk ? "vulkan_native" : "opengl";
#ifdef _WIN32
        if (backend_gpu_amd()) r.renderer = "vulkan_native";   // AMD's OpenGL driver crashes on many PCs
#endif
    }
    r.summary = fmt(T("Resolution %s, %s, picture %s, anisotropic filtering %s\xC3\x97%s, %s, fullscreen."),
                    res_text(r.res, true, r.asp.c_str()).c_str(), r.fps == "1" ? "60 FPS" : (r.fps + " FPS").c_str(), r.asp.c_str(), r.af.c_str(),
                    r.sharp != "0" ? T(", light sharpening") : "", r.renderer == "vulkan_native" ? T("Native Vulkan (smoothest at high frame rates)") : "OpenGL");
    if (g_hw.ram_gb && g_hw.ram_gb < 8) r.note = fmt(T("This PC has %d GB of memory; the game needs about 4 GB, so 8 GB is recommended. Close other programs before playing."), g_hw.ram_gb);
    else if (g_hw.rtx) r.note = T("Optional: Graphics > NVIDIA DLAA (GET) gives the cleanest edges on RTX cards.");
    return r;
}
static void apply_rec(const Rec& r) {
    set("docked", "1"); set("fullscreen", "1"); set("resolution", fmt("%g", r.res)); set("fps_limit", r.fps); set("renderer", r.renderer); set("aspect", r.asp);
    set("anisotropy", r.af); set("sharpening", r.sharp); set("sleep_waits", "1"); set("texture_threads", "0"); set("prebuild_shaders", "1"); set("loading_60fps", "1");
    set("auto_set", "1");
}
// set up without a window (--setup): what the setup page picks for this PC is picked now, at the first start with one. A
// setting that is in the file by then (chosen in RecompLauncher) stays
static void auto_pending() {
    if (g_ini.get("auto_set", "") != "pending" || g_page == PG_SETUP) return;
    IniFile had = g_ini; apply_rec(recommend());
    for (const char* k : {"docked", "fullscreen", "resolution", "fps_limit", "renderer", "aspect", "anisotropy", "sharpening", "sleep_waits", "texture_threads", "prebuild_shaders", "loading_60fps"})
        if (had.has(k)) set(k, had.get(k));
    g_ini.save(); g_ini_dirty = false;
}
// for problem reports: every graphics card (laptops have two) and the one the last run's log says the game drew with. The
// form and the report named only the best card, while #155's game ran on the other one
static std::string all_gpus() { return g_hw.gpus.empty() ? g_hw.gpu : g_hw.gpus; }
static std::string ran_on() {
    for (const char* ext : {".log", ".previous.log"}) {   // the log of this start may hold the Play screen only
        std::string log = read_text(join(P.logs, P.exename + ext)), what;
        for (const char* key : {"] vulkan: ", "] OpenGL: "}) {   // Native Vulkan that could not start goes on with OpenGL: the later line counts
            for (size_t p = log.find(key); p != std::string::npos; p = log.find(key, p + 1)) {
                std::string l = log.substr(p + 2, log.find_first_of("\r\n", p) - p - 2);
                if (l.find(key[2] == 'v' ? ", driver " : " / ") != std::string::npos) { what = l; break; }
            }
        }
        if (!what.empty()) return what;
    }
    return "?";
}
static std::string gpu_info(const char* nl) { return "gpu " + g_hw.gpu + nl + (g_hw.gpus.find(" + ") != std::string::npos ? "all graphics cards " + g_hw.gpus + nl : std::string()) + "last run drew with " + ran_on() + nl; }
static std::string hw_line(bool tr = true) {   // tr = false: English, for problem reports
    if (!g_hw_done) { g_hw = detect_hardware(); g_hw_done = true; }
    auto t = [&](const char* s) { return tr ? T(s) : s; };
    return fmt(t("%s%s  \xC2\xB7  %d\xC3\x97%d at %d Hz  \xC2\xB7  %d CPU threads%s"), t(g_hw.gpu.c_str()), g_hw.integrated ? t(" (integrated)") : "", g_hw.w, g_hw.h, g_hw.hz, g_hw.cores,
               g_hw.ram_gb ? fmt(t("  \xC2\xB7  %d GB memory"), g_hw.ram_gb).c_str() : "");
}

#ifndef _WIN32
// moving the game folder (issues #137 #142): the move runs as g_job on the setup screen, then the game restarts there
static bool g_moving; static Page g_move_back = PG_PLAY; static std::string g_move_dest;
static std::string gbs(long long n) { return fmt("%.1f GB", n / 1073741824.0); }
static void move_start(const std::string& dest, Page back) {
    if (g_ini_dirty) { g_ini.save(); g_ini_dirty = false; }   // the settings go with it
    g_moving = true; g_move_back = back; g_move_dest = dest;
    g_job = SetupJob(); g_job.t0 = ImGui::GetTime();
    g_ss = install_move_start(g_job, dest) ? SS_RUNNING : SS_FAILED; go(PG_SETUP); g_page_changed = true;
}
// a picked folder: checked, asked, then moved (ask = false: tests, no dialogs)
static void move_to(const std::string& picked, Page back, bool ask) {
    MoveCheck c = install_move_check(picked);
    if (!c.error.empty()) { flash(c.error); return; }
    if (c.mode == "use") {
        if (ask && !ask_yes_no(T("Metroid Dread"), fmt(T("%s already has a Metroid Dread installation. Use that one from now on? This one stays where it is."), c.dest.c_str()))) return;
        std::string err; if (!install_use(c.dest, &err)) { flash(err); return; }
        if (g_ini_dirty) { g_ini.save(); g_ini_dirty = false; }
        g_do_restart = true; g_quit = true; return;
    }
    std::string q = c.mode == "move" ? fmt(T("Move the game to %s? It is on the same drive, so this takes a moment. Saves, settings and mods go with it, and the game restarts from there."), c.dest.c_str())
                                     : fmt(T("Copy the game (%s) to %s, then remove it from %s? %s free there. Saves, settings and mods go with it, and the game restarts from there."),
                                           gbs(c.bytes).c_str(), c.dest.c_str(), P.exedir.c_str(), gbs(c.free).c_str());
    if (ask && !ask_yes_no(T("Move Metroid Dread"), q)) return;
    move_start(c.dest, back);
}
static void move_pick(Page back) {
    std::string p = pick_folder(g_hwnd, T("Choose where to install Metroid Dread (a drive, or a folder on it)"));
    if (!p.empty()) move_to(p, back, true);
}
#endif
// ---------------------------------------------------------------- the language of a first start
// The game speaks the player's language where Dread has it and the menus follow it (ui_language=auto); a language only the
// menus have (Portuguese) is set for them alone. game: the "language" setting, -1 = the one that goes with l
static void language_pick(UiLang l, int game) {
    static const int GAME[LANG_COUNT] = {1, 0, 2, 3, 4, 5, 14, 6, 7, 8, -1, 10, 11};   // by UiLang
    if (game < 0) game = GAME[l];
    g_ini.set("Display", "language", fmt("%d", game < 0 ? 1 : game)); g_ini.set("Launcher", "ui_language", game < 0 ? lang_code(l) : "auto"); g_ini_dirty = true;
}
// the system's language ("fr-CA", "zh-Hant-TW") as the menus' and, where it has its own version, the game's; false: neither has it
static bool language_from_locale(std::string s, UiLang* l, int* game) {
    for (auto& c : s) c = c == '_' ? '-' : (char)tolower((unsigned char)c);
    std::string k = s.substr(0, s.find('-')), rest = s.substr(k.size()); auto has = [&](const char* p) { return rest.find(p) != std::string::npos; };
    *game = -1;
    if (k == "en") { *l = LANG_EN; if (has("-gb")) *game = 12; return true; }
    if (k == "fr") { *l = LANG_FR; if (has("-ca")) *game = 13; return true; }
    if (k == "es") { *l = rest.empty() || has("-es") ? LANG_ES : LANG_ES_419; return true; }
    if (k == "zh") { *l = !has("-hans") && (has("-hant") || has("-tw") || has("-hk") || has("-mo")) ? LANG_ZH_HANT : LANG_ZH_HANS; return true; }
    if (k == "pt") { *l = LANG_PT_BR; return true; }
    for (UiLang x : {LANG_JA, LANG_DE, LANG_IT, LANG_KO, LANG_NL, LANG_RU}) if (k == lang_code(x)) { *l = x; return true; }
    return false;
}

// ---------------------------------------------------------------- setup screens
static std::string g_base, g_update; static bool g_verify;   // g_verify: opened by "Check game files and rebuild"
static void setup_screen(ImVec2 a, ImVec2 b) {
    ImGui::SetNextWindowPos(a); ImGui::SetNextWindowSize({b.x - a.x, b.y - a.y});
    ImGui::Begin("##setup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float W = b.x - a.x, colw = std::min(S(1100), W - S(120)), x0 = a.x + (W - colw) / 2;
    logo(dl, {x0, a.y + S(50)}, S(54), true);
    ImGui::SetCursorScreenPos({x0, a.y + S(230)});
    ImGui::BeginChild("##sbody", {colw, b.y - a.y - S(330)}, 0, ImGuiWindowFlags_NoBackground);
    if (g_ss == SS_WELCOME) {
        page_title("FIRST-TIME SETUP", fmt(T("This turns your own copy of Metroid Dread (version 2.1.0) into a native PC game. "
                   "Nothing from Nintendo is included: you provide the game files, and they are compiled on this PC with the bundled %s. "
                   "It takes a few minutes and needs about 7 GB of free space here."), "Clang").c_str());
        {   // the language first; the focus still starts on the game folder, so a quick confirm changes nothing here
            section("LANGUAGE"); bool ff = g_focus_first; g_focus_first = false;
            std::vector<std::string> ls; for (int i = 0; i < LANG_COUNT; i++) ls.push_back(lang_native_name((UiLang)i));
            int li = lang_requested(); if (row_choice("##setlang", "Language", &li, ls)) { settings_cli_drop("language"); settings_cli_drop("ui_language"); language_pick((UiLang)li, -1); }
            help_text("For these menus and, where Metroid Dread has it, the game."); g_focus_first = ff;
        }
        section("YOUR GAME FILES");
        std::string bl = g_base.empty() ? "CHOOSE" : g_base; if (bl.size() > 48) bl = "..." + bl.substr(bl.size() - 45);
        if (row_button("##base", "Game folder (with exefs and romfs)", bl.c_str())) { std::string p = pick_folder(g_hwnd, T("Choose your extracted Metroid Dread folder")); if (!p.empty()) { g_base = p; set("setup_base", p); } }
        help_text("Dump the game and its 2.1.0 update from your own Switch and extract them with the update applied (or use an emulator's Extract RomFS / Extract ExeFS with the update installed). "
                  "That gives the 2.1.0 ExeFS and an already merged RomFS. You can also pick a folder that has exefs and romfs directly.");
        std::string ul = g_update.empty() ? "OPTIONAL" : g_update; if (ul.size() > 48) ul = "..." + ul.substr(ul.size() - 45);
        if (row_button("##upd", "Update folder (if extracted separately)", ul.c_str())) { std::string p = pick_folder(g_hwnd, T("Choose the extracted 2.1.0 update folder")); g_update = p; set("setup_update", p); }
        help_text("Only if your base game and the 2.1.0 update were extracted to separate folders. The update's ExeFS is used, and its RomFS files are "
                  "layered over the base game's. Every file is then checked against the 2.1.0 file list, so a partial or unmerged update is caught.");
#ifndef _WIN32
        if (install_move_available()) {
            section("INSTALL FOLDER");
            std::string il = P.exedir; if (il.size() > 48) il = "..." + il.substr(il.size() - 45);
            long long fb = free_bytes(P.exedir);
            if (row_button("##instdir", fb >= 0 ? fmt(T("The game is installed here (%s free)"), gbs(fb).c_str()).c_str() : T("The game is installed here"), il.c_str())) move_pick(PG_SETUP);
            help_text("Short of space on this drive? Choose a folder on another drive: the game is installed there instead, and starts from there from now on.");
        }
#endif
        if (!g_old.empty()) {
            section("BRING OVER FROM YOUR EXISTING INSTALLATION");
            const OldInstall& o = g_old[0];
            row_text("Found", o.exe.c_str());
            row_bool("##ms", "Settings (graphics, controls, launcher choices)", &g_mig_settings);
            if (!o.saves.empty()) row_bool("##msv", fmt(T("Saves (%.1f KB, copied: the originals are only read)"), o.save_bytes / 1024.0).c_str(), &g_mig_saves);
            if (!o.mods.empty()) row_bool("##mm", fmt(T("Mods and texture packs (%.0f MB)"), o.mods_bytes / 1048576.0).c_str(), &g_mig_mods);
            if (o.cache_bytes) row_bool("##mc", fmt(T("Shader caches (%.0f MB, fewer first-time stutters)"), o.cache_bytes / 1048576.0).c_str(), &g_mig_caches);
        }
        ImGui::Dummy({1, S(16)});
        ImGui::BeginDisabled(g_base.empty());
        if (big_button("##go", "START SETUP", {S(360), S(68)})) {
            g_job = SetupJob(); g_job.base = g_base; g_job.update = g_update; g_job.verify = g_verify; g_job.t0 = ImGui::GetTime();
            if (setup_start(g_job)) g_ss = SS_RUNNING; else g_ss = SS_FAILED;
        }
        ImGui::EndDisabled();
    } else if (g_ss == SS_RUNNING || g_ss == SS_FAILED || g_ss == SS_DONE) {
        setup_lock();
        float pct = g_job.pct; std::string stage = g_job.stage, msg = g_job.message, err = T(g_job.error); bool running = g_job.running, done = g_job.done, failed = g_job.failed;
        std::vector<std::string> tail(g_job.log.end() - std::min<size_t>(g_job.log.size(), 400), g_job.log.end());
        setup_unlock();
#ifndef _WIN32
        if (g_moving && done && !running && g_ss == SS_RUNNING) {   // the new folder is remembered: start from there
            g_ss = SS_DONE; g_ini_dirty = false; g_do_restart = true; g_quit = true;
            // the move's log went to the old folder's setup.log, which is gone now: into the new one's
            if (FILE* f = fopen(join(g_move_dest, "setup.log").c_str(), "ab")) {
                setup_lock(); fprintf(f, "\n===== move to this folder, %s =====\n", now_stamp().c_str()); for (auto& l : g_job.log) fprintf(f, "%s\n", l.c_str()); setup_unlock(); fclose(f); }
        }
#endif
        if (done && !running && g_ss == SS_RUNNING) {
            g_ss = SS_DONE; g_focus_first = true; g_verify = false;
#ifdef _WIN32
            update_rebuilt();   // else the REBUILD banner stayed and PLAY rebuilt once more (Linux: fe_update_linux.cpp)
#endif
            if (!g_old.empty()) { MigrateResult m = migrate(g_old[0], g_mig_settings, g_mig_saves, g_mig_mods, g_mig_caches); g_mig_report = m.text; g_ini.load(P.ini); }
            if (g_first_install && !g_restart_after_setup && (g_old.empty() || !g_mig_settings) && g_ini.get("auto_set", "").empty()) {
                Rec r = recommend(); apply_rec(r); g_ini.save(); g_ini_dirty = false;   // CONTINUE reloads the .ini from disk
                g_mig_report += (g_mig_report.empty() ? "" : "\n") + fmt(T("Settings picked for this PC: %s Change them any time, or use AUTO-SET on the Play screen."), r.summary.c_str());
            }
        }
        if (failed && !running && g_ss == SS_RUNNING) { g_ss = SS_FAILED; g_focus_first = true; }
#ifndef _WIN32
        if (g_moving) page_title(g_ss == SS_DONE ? "GAME MOVED" : g_ss == SS_FAILED ? "MOVE STOPPED" : "MOVING THE GAME",
                                 g_ss == SS_RUNNING ? fmt(T("To %s. The game keeps its current folder until everything is copied and checked."), g_move_dest.c_str()).c_str()
                                                    : g_ss == SS_FAILED ? T("Nothing was removed: the game still starts from its current folder.") : "");
        else
#endif
        page_title(g_ss == SS_DONE ? "SETUP COMPLETE" : g_ss == SS_FAILED ? "SETUP STOPPED" : "BUILDING METROID DREAD",
                   g_ss == SS_RUNNING ? "You can leave this running. Everything is kept if it stops: Retry continues where it left off." : "");
        double el = ImGui::GetTime() - g_job.t0;
        std::string bar = fmt("%.0f%%  \xE2\x80\x94  %s", pct, T(stage).c_str());
        progress_bar(g_ss == SS_DONE ? 1.0f : pct / 100.0f, {ImGui::GetContentRegionAvail().x, S(54)}, g_ss == SS_DONE ? "100%  \xE2\x80\x94  Done" : bar.c_str());
        std::string eta = pct > 3 && running ? fmt(T("   \xC2\xB7   about %d min left"), (int)ceil(el * (100 - pct) / pct / 60)) : "";
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(C_DIM));
        ImGui::TextUnformatted(fmt(T("%s   \xC2\xB7   %d:%02d elapsed%s"), msg.c_str(), (int)el / 60, (int)el % 60, eta.c_str()).c_str()); ImGui::PopStyleColor();
        if (g_ss == SS_FAILED) {
            ImGui::Dummy({1, S(8)});
            ImVec2 p = ImGui::GetCursorScreenPos(); float w = ImGui::GetContentRegionAvail().x;
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + w - S(30));
            ImVec2 ts = ImGui::CalcTextSize(err.c_str(), nullptr, false, w - S(30));
            chamfer_rect(ImGui::GetWindowDrawList(), p, {p.x + w, p.y + ts.y + S(28)}, S(8), IM_COL32(60, 12, 12, 200), C_BAD);
            ImGui::SetCursorScreenPos({p.x + S(14), p.y + S(14)}); ImGui::TextUnformatted(err.c_str()); ImGui::PopTextWrapPos();
            ImGui::SetCursorScreenPos({p.x, p.y + ts.y + S(36)});
#ifndef _WIN32
            if (g_moving) {
                if (row_button("##mretry", "Try again (continues where it stopped)", "RETRY", true)) move_start(g_move_dest, g_move_back);
                if (row_button("##mback", "Keep the game where it is", "BACK")) { g_moving = false; g_ss = SS_WELCOME; if (g_move_back == PG_SETUP) g_page_changed = true; else go(g_move_back); }
            } else {
#endif
            if (row_button("##retry", "Try again (continues where it stopped)", "RETRY", true)) { g_job.t0 = ImGui::GetTime(); if (pct > 30) g_job.verify = false;   // --verify: the files are checked and the old code is gone by then (dread_setup.py), so it goes on from there
                if (setup_start(g_job)) g_ss = SS_RUNNING; }
            if (row_button("##other", "Choose other game files", "BACK")) { g_ss = SS_WELCOME; g_page_changed = true; }
#ifndef _WIN32
            }
#endif
            if (row_button("##log", "Open the full log (setup.log)", "OPEN")) open_in_notepad(join(P.logs, "setup.log"));
        } else if (g_ss == SS_DONE) {
            if (g_play_after_setup && !g_restart_after_setup) { g_play_after_setup = false; g_ini.load(P.ini); go(PG_PLAY); if (!ask_first(2)) g_play = true; }
            else if (g_auto_continue && !g_restart_after_setup) { g_auto_continue = false; g_ini.load(P.ini); go(PG_PLAY); flash("The game code was rebuilt for this version"); }
            ImGui::Dummy({1, S(8)});
            if (!g_mig_report.empty()) help_text(g_mig_report.c_str());
            if (big_button("##cont", g_restart_after_setup ? "RESTART" : "CONTINUE", {S(320), S(64)})) {
                if (g_restart_after_setup) { g_do_restart = true; g_quit = true; } else { g_ini.load(P.ini); go(PG_PLAY); } }
        } else {
#ifndef _WIN32
            if (g_moving) { if (row_button("##mcancel", "Stop moving (the game stays where it is)", "CANCEL")) setup_cancel(g_job); }
            else
#endif
            if (row_button("##cancel", "Stop setup (you can continue it later)", "CANCEL")) setup_cancel(g_job);
        }
        section("LOG");
        ImGui::BeginChild("##log", {0, std::max(S(160), ImGui::GetContentRegionAvail().y - S(10))}, ImGuiChildFlags_Borders);
        ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.78f);
        for (auto& l : tail) ImGui::TextUnformatted(l.c_str());
        if (running) ImGui::SetScrollHereY(1.0f);
        ImGui::PopFont();
        ImGui::EndChild();
        if (g_page_changed) { g_page_changed = false; }
    }
    ImGui::EndChild();
    ImGui::End();
}

// ---------------------------------------------------------------- game code freshness (fe.h code_patches_stale)
// plugin mods whose mod.json declares guest hooks, sorted, comma-separated: setup weaves those hooks into the game code
// (dread/plugin_hooks.py) and records the same list in setup.ok "hooked_mods" (dread_setup.py hooked_mods)
static std::string hooked_mods_now() {
    std::vector<std::string> names;
    for (auto& m : mods_list()) { std::string t = read_text(join(join(mods_dir(), m.name), "mod.json")); if (t.find("\"hooks\"") != std::string::npos) names.push_back(m.name); }
    std::sort(names.begin(), names.end());
    std::string s; for (auto& n : names) { if (!s.empty()) s += ","; s += n; }
    return s;
}
bool code_patches_stale() {
    static std::string last, last_hooked; static int last_gen = -1; static bool stale = false; static double hooked_t = -10;
    std::string ok = read_text(P.setup_ok); int gen = update_generation();
    static std::string hooked, hookfp, last_hookfp; double now = ImGui::GetCurrentContext() ? ImGui::GetTime() : 0;
    if (now - hooked_t > 2 || now < hooked_t) { hooked = hooked_mods_now(); hookfp = mod_hooks_fingerprint(); hooked_t = now; }   // a mod imported, removed or updated meanwhile
    if (ok == last && gen == last_gen && hooked == last_hooked && hookfp == last_hookfp) return stale;   // checked again when setup.ok, an update or the mods change
    last = ok; last_gen = gen; last_hooked = hooked; last_hookfp = hookfp;
    if (ok.empty() || !file_exists(P.code)) return stale = false;   // no setup yet: setup handles it
    size_t ds = ok.find("\"dll_size\"");
    if (ds != std::string::npos) { size_t c = ok.find(':', ds); if (c != std::string::npos && atoll(ok.c_str() + c + 1) != file_size(P.code)) return stale = true; }
    size_t in = ok.find("\"inputs\""), b = in == std::string::npos ? in : ok.find('{', in), e = b == std::string::npos ? b : ok.find('}', b);
    if (e == std::string::npos) return stale = true;   // setup.ok of 0.6.0 or older: an older recompiler made this code
    size_t p = b + 1;
    for (;;) {   // "rel/path": "sha256", ...
        size_t k0 = ok.find('"', p); if (k0 == std::string::npos || k0 > e) break;
        size_t k1 = ok.find('"', k0 + 1), v0 = ok.find('"', k1 + 1), v1 = ok.find('"', v0 + 1);
        if (v1 == std::string::npos || v1 > e) return stale = true;
        std::string rel = ok.substr(k0 + 1, k1 - k0 - 1), sha = ok.substr(v0 + 1, v1 - v0 - 1);
#ifdef _WIN32
        for (auto& ch : rel) if (ch == '/') ch = '\\';
#endif
        if (sha256_file(join(P.recompiler, rel)) != sha) return stale = true;
        p = v1 + 1;
    }
    {   // a plugin mod with guest hooks added or removed since the code was built
        std::string want; size_t hk = ok.find("\"hooked_mods\"");
        if (hk != std::string::npos) { size_t q0 = ok.find('"', ok.find(':', hk)), q1 = q0 == std::string::npos ? q0 : ok.find('"', q0 + 1);
            if (q1 != std::string::npos) want = ok.substr(q0 + 1, q1 - q0 - 1); }
        if (want != hooked) return stale = true;
    }
    {   // or one whose hook points changed (setup.ok "hooks", dread/plugin_hooks.py fingerprint). Only the hook points:
        // a mod's other mod.json changes (its version, options, text) need no rebuild. A setup.ok without "hooks" (older
        // recompiler) listed the whole mod.json in inputs instead, checked above.
        size_t hk = ok.find("\"hooks\"");
        if (hk != std::string::npos) {
            size_t q0 = ok.find('"', ok.find(':', hk)), q1 = q0 == std::string::npos ? q0 : ok.find('"', q0 + 1);
            if (q1 == std::string::npos || ok.substr(q0 + 1, q1 - q0 - 1) != hookfp) return stale = true;
        }
    }
    return stale = false;
}

// ---------------------------------------------------------------- updates (fe_update.cpp)
// the game code is rebuilt from what setup already installed (the _data folder has the verified exefs and romfs)
static void start_rebuild(bool restart_after) {
    g_job = SetupJob(); g_job.base = P.data; g_job.t0 = ImGui::GetTime(); g_restart_after_setup = restart_after;
    g_ss = setup_start(g_job) ? SS_RUNNING : SS_FAILED; go(PG_SETUP);
}
// The game code must be rebuilt before it runs: this version's game patches differ from the ones it was built with, or
// an update's recompiler changed. Old code would run without this version's game fixes (#75: a Linux player's game kept
// the old 1024-buffer particle pool of a version before 0.5.9 and the acid crash came back)
static bool code_needs_rebuild() { return code_patches_stale() || update_state().stage == UP_REBUILD; }
// No extra clicks after an update, and never old game code: an installed update restarts into its new EXE at once,
// a rebuild an update or a start needs runs by itself (with its progress page; CANCEL stops it, RETRY continues it)
// and comes back to the Play screen. Called every frame
static void update_auto() {
    if (import_busy() || !g_ask.empty()) return;   // its restart or rebuild waits until the mod is in, or the question is answered
    static int tried_gen = update_generation();
    if (g_test && getenv("SWR_FE_NO_REBUILD")) return;   // tests on a stripped-down install (no recompiler)
    if (g_ss == SS_RUNNING || g_job.running || (g_page == PG_SETUP && g_ss == SS_WELCOME)) return;
    UpdateState u = update_state();
    if ((u.stage == UP_INSTALLED || u.stage == UP_REBUILD) && u.restart && !g_do_restart) { g_do_restart = true; g_quit = true; return; }   // the new EXE rebuilds if needed
    if (tried_gen != update_generation()) { tried_gen = update_generation(); g_auto_rebuild_tried = false; }   // an update since: once more
    if (g_auto_rebuild_tried || g_page == PG_SETUP || g_rebuild_on_start) return;
    GameCheck c = check_installed(); if (!c.code_ok || !c.data_ok) return;
    if (!code_needs_rebuild()) return;
    g_auto_rebuild_tried = true;
    g_auto_continue = true; start_rebuild(false);
}
// PLAY: the game, or first the rebuild and then the game
static void play_or_rebuild(bool ask = true) {   // ask = false: the questions were just answered (a no that could not be saved must not ask for ever; plugin.c refuses that code)
    if (import_busy()) { g_play_after_import = true; return; }
    GameCheck c = check_installed(); if (!c.code_ok || !c.data_ok) { go(PG_SETUP); return; }
    if (ask && ask_first(1)) return;
    if (!code_needs_rebuild()) { g_play = true; return; }
    UpdateState u = update_state();
    if (u.stage == UP_REBUILD && u.restart) { start_rebuild(true); return; }   // a new EXE as well: the rebuild restarts into it
    g_play_after_setup = true; start_rebuild(false);
}
// banner: only when there is something to do; otherwise the full UPDATES section on the Play page
// drawn twice on the Play page (the banner under PLAY and the UPDATES section): each copy in its own ID scope, or
// their buttons (REBUILD, UPDATE...) share IDs and a click can go to neither (#72)
static void update_rows_body(bool banner);
static void update_rows(bool banner) {
    static const bool dup = getenv("SWR_FE_TEST") && getenv("SWR_FE_TEST_DUP");   // tests: the #72 state, for the duplicate check
    if (dup) { update_rows_body(banner); return; }
    ImGui::PushID(banner ? "upd-banner" : "upd-list"); update_rows_body(banner); ImGui::PopID();
}
static void update_rows_body(bool banner) {
    UpdateState u = update_state();
    std::string have = u.installed.empty() ? std::string(T("an older version")) : u.installed;
    if (code_patches_stale() && u.stage != UP_DOWNLOADING && u.stage != UP_REBUILD && u.stage != UP_INSTALLED) {
        if (row_button(banner ? "##updpb" : "##updp", "This version has game fixes your game code doesn't have yet (a few minutes)", "REBUILD", true)) start_rebuild(false);
        if (banner) return;
    }
    switch (u.stage) {
    case UP_AVAILABLE:
        if (u.manual) {   // a release this updater can't install: its page, never half an install
            if (row_button("##upd", fmt(T("Version %s is available: download it from its page (this version can't install it by itself)"), u.latest.c_str()).c_str(), "OPEN", true)) open_in_explorer(update_notes_url());
            break;
        }
        if (u.repair) {   // same version, files missing or damaged
            if (row_button("##upd", fmt(T("%d game files are missing or damaged: get them again"), u.repair).c_str(), "REPAIR", true)) update_install_async();
            break;
        }
        if (row_button("##upd", fmt(T("Version %s is available (you have %s)"), u.latest.c_str(), have.c_str()).c_str(), "UPDATE", true)) update_install_async();
        if (row_button("##updn", "What's new in it", "OPEN")) open_in_explorer(update_notes_url());
        if (!banner) help_text("Only the files that changed are downloaded, each one is checked before anything is replaced, and the "
                               "replaced files are kept so you can go back. Your saves and settings are not touched.");
        break;
    case UP_DOWNLOADING:
        progress_bar(u.pct / 100.0f, {ImGui::GetContentRegionAvail().x, S(40)}, fmt("%s  —  %.0f%%", T(u.what).c_str(), u.pct).c_str());
        break;
    case UP_INSTALLED:
        if (u.restart) { if (row_button("##updr", fmt(T("Version %s is installed. Restart to use it"), u.installed.c_str()).c_str(), "RESTART", true)) { g_do_restart = true; g_quit = true; } }
        else if (!banner) row_text("Update", fmt(T("Version %s is installed (%d files)"), u.installed.c_str(), u.files).c_str(), C_OK);
        break;
    case UP_REBUILD:
        if (row_button("##updb", fmt(T("Version %s is installed. The game code must be rebuilt (a few minutes)"), u.installed.c_str()).c_str(), "REBUILD", true)) start_rebuild(u.restart);
        break;
    case UP_ERROR: if (!banner) row_text("Update", u.error.c_str(), C_WARN); break;
    case UP_CHECKING: if (!banner) row_text("Update", "Checking..."); break;
    case UP_CURRENT: if (!banner) row_text("Version", fmt(T("%s (the newest)"), u.installed.c_str()).c_str(), C_OK); break;
    default: if (!banner) row_text("Version", u.resumed ? fmt(T("%s (an update that was stopped was finished at this start)"), have.c_str()).c_str() : have.c_str()); break;
    }
}

// ---------------------------------------------------------------- pages
static std::string url_enc(const std::string& s) {
    std::string o; for (unsigned char c : s) { if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' || c == '_' || c == '~') o += (char)c; else o += fmt("%%%02X", c); } return o;
}
// Problem report: pack the logs, show the zip, and open the GitHub bug form with what we know filled in
static std::string g_report_url;   // tests (SWR_FE_REPORT): the page that would open
static void report_problem() {
    if (!g_hw_done) { g_hw = detect_hardware(); g_hw_done = true; }
    if (g_ini_dirty) { g_ini.save(); g_ini_dirty = false; }
    std::string ver = installed_version(), cpu = cpu_name(), rn = get("renderer");
    std::string info = fmt("version %s\r\nrenderer %s\r\n%scpu %s\r\n%s\r\n", ver.c_str(), rn.c_str(), gpu_info("\r\n").c_str(), cpu.c_str(), hw_line(false).c_str());
    std::string zip, err;
    if (!make_report(info, &zip, &err)) { flash(err); return; }
    if (!g_test) open_in_explorer(reports_dir());
    std::string url = "https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/new?template=bug_report.yml&version=" + url_enc(ver) +
                      "&gpu=" + url_enc(all_gpus()) + "&cpu=" + url_enc(cpu) + (g_hw.ram_gb ? "&ram=" + url_enc(fmt("%d GB", g_hw.ram_gb)) : std::string());
    if (g_test) g_report_url = url; else open_in_explorer(url);
    flash(fmt(T("Logs packed: %s. Drag it into the bug report."), zip.c_str()));
}

// SAVES: the backups (the player's and the game's automatic ones), newest first. RESTORE asks with two rows of its own under the
// backup, so the controller, the keyboard and the mouse all answer it; the focus starts on CANCEL
static std::vector<SaveBackup> g_bk; static bool g_bk_open, g_bk_bad; static std::string g_bk_ask, g_bk_msg; static int g_bk_focus, g_bk_show;   // 1 the question, 2 back to the list's row; how many are shown
static std::map<std::string, SaveInfo> g_bk_info;   // what is in them, read one per frame while the list is open
static bool interrupted(const SaveBackup& b) { return b.name.find(".interrupted-") != std::string::npos; }   // the files from before one save, in the save folder itself
static std::string backup_label(const SaveBackup& b) {
    size_t own = b.name.find("-saves-"); bool au = b.name.compare(0, 5, "auto-") == 0, in = interrupted(b); std::string n = b.name;
    if (au || in || own != std::string::npos) { std::string s = b.name.substr(in ? b.name.rfind(".interrupted-") + 13 : au ? 5 : own + 7, 15);   // YYYYMMDD-HHMMSS
        if (s.size() == 15 && s[8] == '-' && s.find_first_not_of("0123456789-") == std::string::npos)
            n = s.substr(0, 4) + "-" + s.substr(4, 2) + "-" + s.substr(6, 2) + "  " + s.substr(9, 2) + ":" + s.substr(11, 2) + ":" + s.substr(13, 2) +
                (in || au ? std::string("  \xC2\xB7  ") + (in ? T("interrupted save") : backup_elsewhere(b.name) ? T("automatic, another installation") : T("automatic")) : "");
        size_t dir = in ? b.name.find_last_of("\\/") : std::string::npos; if (dir != std::string::npos) n += "  \xC2\xB7  " + b.name.substr(0, dir); }   // a Randovania seed's
    return n + "  \xC2\xB7  " + fmt("%.0f KB", b.bytes / 1024.0);
}
// "File 1: Dairon 1:08     File 3: Artaria 0:01     1 Randovania seed"
extern "C" { int practice_area_count(void); const char* practice_area_id(int); const char* practice_area_name(int); }   // practice.c
static std::string backup_text(const SaveInfo& i) {
    std::string r;
    for (auto& s : i.slots) { std::string a = s.area; for (int q = 0; q < practice_area_count(); q++) if (a == practice_area_id(q)) a = practice_area_name(q);
        std::string l = fmt(T("File %d: %s %d:%02d"), s.file, a.c_str(), s.seconds / 3600, s.seconds / 60 % 60); size_t two = a.empty() ? l.find("  ") : std::string::npos; if (two != std::string::npos) l.erase(two, 1);   // a game just started has no area yet
        r += l + "     "; }
    if (i.seeds == 1) r += T("1 Randovania seed"); else if (i.seeds > 1) r += fmt(T("%d Randovania seeds"), i.seeds);
    return r.empty() ? std::string(T("No game in progress in it.")) : r;
}
static bool restore_now(const SaveBackup& b) {
    std::string e; g_bk_bad = !restore_backup(b.path, &e);
    g_bk_msg = g_bk_bad ? fmt(T("Restore failed: %s"), T(e).c_str()) : fmt(T("Saves restored: %s. The saves you had before are in the list as a new backup."), backup_label(b).c_str());
    flash(g_bk_bad ? "Restore failed" : "Saves restored"); return !g_bk_bad;
}
static void restore_rows() {
    const bool back = g_bk_focus == 2; if (back) { g_focus_first = true; g_bk_focus = 0; }
    const bool tog = row_button("##rsl", "Restore a backup", g_bk_open ? "CLOSE" : "CHOOSE");
    if (back) ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
    if (tog) {
        g_bk_open = !g_bk_open; g_bk_ask.clear(); g_bk_msg.clear(); g_bk_show = 20;
        if (g_bk_open) { g_bk = backups_list(); if (g_bk.empty()) { g_bk_open = false; flash("No backups yet."); } else g_bk_focus = 3; }
    }
    if (!g_bk_msg.empty()) { if (g_bk_bad) warn_text(g_bk_msg.c_str()); else help_text(g_bk_msg.c_str()); }
    if (!g_bk_open) return;
    int answer = 0; bool read = false; SaveBackup pick;   // acted on after the list is drawn: a restore changes it
    for (int i = 0; i < (int)g_bk.size() && i < g_bk_show; i++) {
        const bool ask = g_bk[i].path == g_bk_ask, first = g_bk_focus == 3 && !tog; if (first) { g_focus_first = true; g_bk_focus = 0; }   // opened in the last frame: to the newest one, so the list is on the screen (in the same frame the press would count for it too)
        if (row_button(fmt("##rs%d", i).c_str(), backup_label(g_bk[i]).c_str(), "RESTORE")) { g_bk_ask = g_bk[i].path; g_bk_focus = 1; g_bk_msg.clear(); }
        auto it = g_bk_info.find(g_bk[i].path);
        if (it == g_bk_info.end() && !read && !interrupted(g_bk[i])) { read = true; it = g_bk_info.emplace(g_bk[i].path, backup_info(g_bk[i])).first; }
        if (it != g_bk_info.end()) { if (it->second.ok) help_text(backup_text(it->second).c_str()); else warn_text("Damaged, or not made by this game."); }
        if (first) ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
        if (!ask) continue;
        const bool in = interrupted(g_bk[i]);
        warn_text(in ? "Put the files from before this save back? They replace the ones there now, everything else stays. The current saves are backed up first." : "Replace every save slot with this backup? The current saves are backed up first.");
        const bool to = g_bk_focus == 1; if (to) { g_focus_first = true; g_bk_focus = 0; }
        if (row_button("##rsno", "Keep the current saves", "CANCEL")) answer = 1;
        if (row_button("##rsyes", in ? "Put these files back" : "Replace them with this backup", "RESTORE", true)) { answer = 2; pick = g_bk[i]; }
        if (to) ImGui::ScrollToItem(ImGuiScrollFlags_KeepVisibleEdgeY);
    }
    if ((int)g_bk.size() > g_bk_show && row_button("##rsmore", fmt(T("%d older ones"), (int)g_bk.size() - g_bk_show).c_str(), "SHOW")) g_bk_show += 20;
    if (answer) { g_bk_ask.clear(); g_bk_focus = 2; if (answer == 2) { restore_now(pick); g_bk = backups_list(); } }
}

#ifdef _WIN32
static bool g_amd_gl_crashed;   // amd_gl_crash_apply changed the renderer at this start
static const char* const AMD_GL_CRASHED = "OpenGL crashed in AMD's graphics driver: the game now uses Native Vulkan (Graphics > Renderer changes it).";
extern "C" void ov_start_notice(const char* text);   // ov.cpp
#endif
static void page_play() {
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 p = ImGui::GetCursorScreenPos();
    logo(dl, {p.x, p.y + S(10)}, S(70), true);
    ImGui::Dummy({1, S(250)});
    GameCheck g = check_installed();
    bool ready = g.code_ok && g.data_ok, rb = ready && code_needs_rebuild();
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(ready && !rb ? C_OK : C_WARN));
    ImGui::TextUnformatted(!ready ? T(g.summary.c_str()) : T(rb ? "NEW GAME FIXES: PLAY BUILDS THEM IN FIRST (A FEW MINUTES)" : "READY")); ImGui::PopStyleColor();
    if (g_ini.unreadable) warn_text("The settings file is there but could not be read (another program may have it open). The defaults are shown, and nothing "
                                    "is saved over it: changes made now are lost. Close that program, then start the game again.");
#ifdef _WIN32
    if (g_amd_gl_crashed && get("renderer") == "vulkan_native") warn_text(AMD_GL_CRASHED);
#endif
    static std::string bad; static int bad_frame = -1000; if (g_frame_no - bad_frame > 120) { bad_frame = g_frame_no; bad = backup_error(); }
    if (!bad.empty() && getb("save_backups")) warn_text(fmt(T("The last automatic backup failed: %s"), T(bad.c_str())).c_str());
    ImGui::Dummy({1, S(8)});
    if (big_button("##play", "PLAY", {S(420), S(86)})) play_or_rebuild();
    ImGui::Dummy({1, S(14)});
#ifdef _WIN32
    { UpStage st = update_state().stage; if (st == UP_AVAILABLE || st == UP_DOWNLOADING || st == UP_REBUILD || (st == UP_INSTALLED && update_state().restart) || code_patches_stale()) { update_rows(true); ImGui::Dummy({1, S(10)}); } }
#else
    if (code_patches_stale()) { update_rows(true); ImGui::Dummy({1, S(10)}); }
#endif
    // three tiles
    float w = ImGui::GetContentRegionAvail().x, tw = (w - S(24)) / 3, th = S(108);
    std::string rn = get("renderer"); const char* rl = rn == "vulkan" ? "Vulkan output" : rn == "vulkan_native" ? "Native Vulkan" : "OpenGL";
    std::string rr = T(rl); if (rn == "vulkan_native" && get("upscaler") == "dlss") rr += " + DLSS"; else if (rn != "vulkan" && getb("dlss")) rr += " + DLAA";
    float rs = (float)atof(get("resolution").c_str()); if (rs <= 0) rs = 1;
    std::string fl = get("fps_limit"); std::string ft = fl == "0" ? T("Unlimited") : (fl == "1" || fl.empty()) ? "60 FPS" : fl + " FPS";
    struct Tile { const char* id; const char* title; std::string value; Page page; } tiles[3] = {
        {"##t1", "RENDERER", rr, PG_GRAPHICS}, {"##t2", "RESOLUTION", res_text(rs, getb("docked"), get("aspect").c_str()), PG_DISPLAY}, {"##t3", "FPS TARGET", ft, PG_GAMEPLAY}};
    for (int i = 0; i < 3; i++) {
        if (i) ImGui::SameLine(0, S(12));
        ImVec2 q = ImGui::GetCursorScreenPos();
        bool c = ui_button(tiles[i].id, {tw, th}); nav_item(); bool f = ImGui::IsItemFocused(), h = ImGui::IsItemHovered();
        chamfer_rect(dl, q, {q.x + tw, q.y + th}, S(10), f || h ? C_PANEL_HI : C_PANEL, f ? C_CYAN : C_LINE, f ? S(2) : 1);
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.75f, {q.x + S(16), q.y + S(14)}, C_DIM, T(tiles[i].title));
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 1.15f, {q.x + S(16), q.y + S(44)}, C_TEXT, tiles[i].value.c_str());
        dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.7f, {q.x + S(16), q.y + th - S(26)}, f ? C_CYAN : C_DIM, T("CHANGE  \xE2\x96\xB8"));
        if (c || (f && g_row.confirm)) go(tiles[i].page);
    }
    section("BEST SETTINGS FOR THIS PC");
    {
        Rec r = recommend();
        row_text("Detected", hw_line().c_str());
        if (row_button("##auto", "Not sure what to pick? Choose the best settings for this PC", "AUTO-SET", true)) { apply_rec(r); flash(fmt(T("Settings picked for this PC: %s"), r.summary.c_str())); }
        help_text((r.summary + T(" Anything can still be changed afterwards.")).c_str());
        if (!r.note.empty()) help_text(r.note.c_str());
    }
    controller_status_card();
    section("SAVES");
    bool have = dir_exists(P.saves);
    row_text("Save data", have ? "Every slot is backed up together. Close the game first." : "No saves yet.");
    draw_opt("save_backups");
    if (getb("save_backups")) { draw_opt("save_backup_keep"); draw_opt("save_backup_minutes"); }
    if (row_button("##bk", "Back up saves now", "BACK UP")) { std::string z, e; if (backup_saves(&z, &e)) { flash(fmt(T("Saves backed up: %s"), z.c_str())); g_bk = backups_list(); } else flash(fmt(T("Backup failed: %s"), T(e.c_str()))); }
    { static bool read; if (!read) { read = true; g_bk = backups_list(); } }
    for (auto& b : g_bk) if (interrupted(b)) { help_text(fmt(T("A save was interrupted: %s. The files from before it were kept. If a slot is not as you left it, choose Restore a backup."), backup_label(b).c_str()).c_str()); break; }
    restore_rows();
    if (row_button("##ob", "Open backups folder", "OPEN")) { make_dirs(backups_dir()); open_in_explorer(backups_dir()); }
    if (row_button("##os", "Open saves folder", "OPEN")) { if (have) open_in_explorer(P.saves); else flash("No saves yet."); }
    section("STEAM");
    if (row_button("##steam", "Add Metroid Dread to Steam as a non-Steam game", "ADD")) {
        std::string m; steam_add_shortcut(P.exe, P.exedir, m); flash(m); }
#ifdef _WIN32
    help_text("Uses this game's icon. Steam is closed and started again if it's running.");
#else
    help_text("Starts this AppImage (or run.sh) from Steam. Steam is closed and started again if it's running: on a Steam Deck, add it from Desktop Mode.");
#endif
    section("UPDATES");
    update_rows(false);
    { UpStage st = update_state().stage; if (st != UP_CHECKING && st != UP_DOWNLOADING && st != UP_AVAILABLE && row_button("##updc", "Check for a new version now", "CHECK")) update_check_async(); }
    { bool v = get("check_updates") != "0"; if (row_bool("##updauto", "Check for a new version when this screen opens", &v)) set("check_updates", v ? "1" : "0"); }
    if (dir_exists(join(P.exedir, "update_backup")) && row_button("##updu", "Go back to the version before the last update", "UNDO")) {
        std::string m; bool rb = false, rs = false;
        if (update_rollback(&m, &rb, &rs)) { flash(m); if (rb) start_rebuild(rs); else if (rs) { g_do_restart = true; g_quit = true; } } else flash(m); }
    help_text("Updates come from this project's GitHub releases page and only replace this game's own files.");
    section("PROBLEMS");
    if (row_button("##report", "Report a problem: pack the logs and open the bug report page", "REPORT")) report_problem();
#ifdef _WIN32
    help_text("The zip has this game's logs and settings, nothing else (no saves, no game files). Logs show your Windows user name in folder paths. Drag the zip into the report.");
#else
    help_text("The zip has this game's logs and settings, nothing else (no saves, no game files). Logs show your user name in folder paths. Drag the zip into the report.");
#endif
    section("FOLDERS");
    if (row_button("##gf", "Game folder", "OPEN")) open_in_explorer(P.exedir);
#ifndef _WIN32
    if (install_move_available()) {
        long long fb = free_bytes(P.exedir);
        if (row_button("##mvgame", "Move the game to another folder or drive", "MOVE")) move_pick(PG_PLAY);
        help_text(fmt(T("Now in %s%s. Saves, settings and mods go with it."), P.exedir.c_str(), fb >= 0 ? fmt(T(" (%s free on that drive)"), gbs(fb).c_str()).c_str() : "").c_str());
    }
#endif
    if (row_button("##sc", "Screenshots and recordings", "OPEN")) { make_dirs(P.captures); open_in_explorer(P.captures); }
}

static void hw_known() { if (!g_hw_done) { g_hw = detect_hardware(); g_hw_done = true; } }   // otherwise only filled by AUTO-SET / the Play card
#ifdef _WIN32
// NVIDIA's file for DLAA (Graphics) and DLSS upscaling (Display): true when it is there, else the rows that download it.
// GET on the Graphics page turns DLAA on when the download is done; for upscaling the choice is made already
static bool dlss_get_rows(bool up) {
    static bool for_up; std::string msg; int st = dlss_get_state(&msg);
    if (st == 2) { if (!for_up) set("dlss", "1"); dlss_get_state(nullptr); }
    if (dlss_installed()) return true;
    const char* label = up ? "NVIDIA's DLSS file" : "NVIDIA DLAA anti-aliasing";
    if (st == 1) {
        row_button("##dlssget", label, "DOWNLOADING...");
        help_text("Getting NVIDIA's DLSS (59 MB) from NVIDIA. It turns on when the download is done.");
        return false;
    }
    if (row_button("##dlssget", label, "GET")) { for_up = up; dlss_get_start(); }
    if (row_button("##dlsslic", "NVIDIA's licence for DLSS", "READ")) open_in_explorer(DLSS_LICENSE_URL);
    help_text(st == 3 ? msg.c_str() : up ? "DLSS is NVIDIA's and not part of this game: GET downloads it from NVIDIA (59 MB). Until then FSR 1 does the upscaling. "
              "By pressing GET you accept NVIDIA's licence for it (READ)."
              : "Cleaner edges than TAA on RTX cards. DLSS is NVIDIA's and not part of this game: GET downloads it "
              "from NVIDIA (59 MB) and turns DLAA on. By pressing GET you accept NVIDIA's licence for it (READ).");
    return false;
}
#endif

static void page_display() {
    page_title("DISPLAY", "Screen, resolution and language.");
    section("SCREEN");
    if (draw_opt("fullscreen")) backend_fe_fullscreen(getb("fullscreen") ? 1 : 0);
    draw_opt("docked");
    if (draw_opt("aspect")) {
        set("ultrawide", get("aspect") == "21:9" ? "1" : "0");   // the Python launcher writes both; keep them in step
        if (get("aspect") != "16:9" && !getb("docked")) { set("docked", "1"); flash("Docked mode switched on: the picture shape only applies there"); }
    }
    if (get("aspect") != "16:9" && !get("aspect").empty()) { draw_opt("room_blackout"); draw_opt("videos_16x9"); }
    section("RESOLUTION"); resolution_rows(false);
#ifdef _WIN32
    hw_known(); offer_dlss(g_hw.rtx || dlss_installed() || get("upscaler") == "dlss");
#endif
    draw_opt("upscaler");
#ifdef _WIN32
    if (get("upscaler") == "dlss") { help_text(DLSS_UP_HELP); if (get("renderer") == "vulkan_native") dlss_get_rows(true); }
#endif
    if (get("upscaler") != "off") draw_opt("upscale_quality");
    if (get("renderer") != "vulkan_native") { draw_opt("dynamic_resolution"); if (getb("dynamic_resolution")) draw_opt("dynamic_resolution_min"); }   // OpenGL only
    draw_opt("game_dynamic_resolution");
    section("LANGUAGE"); draw_opt("language"); draw_opt("ui_language");
    if (const LangTexts* x = lang_texts_of(lang_pack_of(atoi(get("language").c_str())))) {   // a fan translation, installed by the player (svc_fs.c applies it)
        const LangPack* k = lang_pack_of(x->lang);
        if (lang_pack_installed(k->lang)) row_text(x->row, x->installed, C_OK);
        else row_text(x->row, "Not installed yet: the game shows English until you add it", C_WARN);
        if (k->url && row_button("##ptweb", x->web, "OPEN"))
#ifdef _WIN32
            ShellExecuteW(nullptr, L"open", wide(k->url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
            open_in_explorer(k->url);   // xdg-open (fe_sys_linux.cpp)
#endif
        if (row_button("##ptzip", "Add the downloaded .zip", "CHOOSE")) { std::string z = pick_file(g_hwnd, T("Choose the translation (.zip)"), L"Zip archive", L"*.zip");
            if (!z.empty()) import_go(IM_LANG, z, k->lang); }
        if (row_button("##ptdir", "Add the extracted folder", "CHOOSE")) { std::string d = pick_folder(g_hwnd, T("Choose the extracted translation folder"));
            if (!d.empty()) import_go(IM_LANG, d, k->lang); }
        help_text(x->help);
    }
}

static void page_graphics() {
    page_title("GRAPHICS", "Renderer and image quality. The resolution is on the Display page.");
    section("RENDERER"); bool rch = draw_opt("renderer", nullptr);   // Native Vulkan is no longer experimental (since 0.5.9)
#ifdef _WIN32
    if (backend_gpu_amd()) {   // AMD: Native Vulkan unless chosen otherwise here (main.c reads amd_opengl)
        if (rch) set("amd_opengl", get("renderer") == "vulkan_native" ? "0" : "1");
        if (get("renderer") != "vulkan_native") warn_text("AMD graphics card: OpenGL (and Vulkan output, which draws with OpenGL) crashes in AMD's driver on many PCs. Native Vulkan is recommended.");
    }
#endif
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__))
    // HDR output: Windows (OpenGL through Vulkan, Native Vulkan) and Linux Native Vulkan (SDL/Wayland)
    if (
#ifdef _WIN32
        true
#else
        get("renderer") == "vulkan_native"
#endif
    ) {
        draw_opt("hdr", "EXPERIMENTAL");
        if (getb("hdr")) { draw_opt("hdr_paper_white"); draw_opt("hdr_peak");
            if (get("renderer") == "vulkan_native") for (const char* k : {"hdr_ui_brightness", "hdr_exposure", "hdr_highlights", "hdr_shadows", "hdr_contrast", "hdr_saturation"}) draw_opt(k); }   // HDR from the game's tone map (snxvk tonemap.c)
    }
#endif
    section("ANTI-ALIASING AND SHARPNESS");
    draw_opt("taa"); draw_opt("antialiasing");
#ifdef _WIN32
    hw_known();
    if (get("renderer") != "vulkan" && (g_hw.rtx || dlss_installed())) {   // OpenGL and Native Vulkan, NVIDIA RTX cards
        if (dlss_get_rows(false)) {
            bool v = getb("dlss"); if (row_bool("##dlss", "NVIDIA DLAA anti-aliasing", &v)) set("dlss", v ? "1" : "0");
            help_text(get("renderer") == "vulkan_native" && get("upscaler") == "dlss" ? "Not used: DLSS upscaling is on (Display page)." : "Cleaner edges than TAA, from NVIDIA's DLSS (RTX cards). Applies at the next start.");
        }
    }
#endif
    draw_opt("sharpening");
    section("LIGHTING AND SHADOWS"); draw_opt("shadows"); draw_opt("shadow_resolution"); draw_opt("ambient_occlusion"); draw_opt("ssgi"); draw_opt("rough_ssr");
#ifdef _WIN32
    if (get("renderer") == "vulkan_native" && vk_ray_queries() == 1) draw_opt("ray_traced_ao");   // ray-query GPUs only
#endif
    draw_opt("bloom_quality");
    section("TEXTURES"); draw_opt("anisotropy");
    section("ACCESSIBILITY"); draw_opt("colour_filter"); draw_opt("brightness"); draw_opt("contrast"); draw_opt("flash_damping"); draw_opt("screen_shake");
}

static void page_gameplay() {
    page_title("GAMEPLAY", "Frame rate, cinematics and loading.");
    section("FRAME RATE"); draw_opt("fps_limit"); draw_opt("forced_vsync"); draw_opt("show_fps");
    section("PHOTO MODE AND HUD"); draw_opt("photo_mode"); draw_opt("photo_scale"); draw_opt("hud");
    section("HEALTH AND DAMAGE"); draw_opt("show_boss_health"); draw_opt("show_enemy_health"); draw_opt("show_damage_dealt"); draw_opt("show_damage_taken");
    section("MIRROR MODE"); draw_opt("mirror");
    section("SPEEDRUN"); draw_opt("speedrun_timer"); draw_opt("livesplit"); draw_opt("input_display");
    if ((get("speedrun_timer") != "0" && !get("speedrun_timer").empty()) || getb("livesplit")) { draw_opt("speedrun_start"); draw_opt("speedrun_splits"); }
    section("DISCORD"); draw_opt("discord_presence");
    section("PRACTICE"); draw_opt("practice_tools"); if (getb("practice_tools")) draw_opt("new_game_plus");
    section("CUTSCENES AND LOADING"); draw_opt("cutscenes_60fps"); draw_opt("loading_60fps");
#ifndef SWR_NO_SKIPCUT
    draw_opt("skip_cutscenes");
#endif
    draw_opt("skip_rides");
   
    draw_opt("fast_loading"); draw_opt("fast_station_start"); draw_opt("fast_forward"); if (getb("fast_forward")) { draw_opt("fast_forward_speed"); draw_opt("fast_forward_hold"); }
    draw_opt("game_speed");
    section("FASTER ANIMATIONS"); draw_opt("fast_map_stations"); draw_opt("fast_generators"); draw_opt("fast_lava_drain"); draw_opt("fast_transit");
    draw_opt("fast_travel_map");
    if (getb("fast_map_stations") || getb("fast_generators") || getb("fast_lava_drain") || getb("fast_transit")) draw_opt("animation_speed");
}

// ---------------------------------------------------------------- cheats (fe.h). The runtime's cheats.c parses the files, so the
// names and what each cheat can do are the game's own; listing and copying files is in fe_sys*.cpp (list_files, walk_files)
extern "C" {
int cheats_builtin_count(void); const char* cheats_builtin_name(int i); const char* cheats_builtin_help(int i); const char* cheats_builtin_key(void);
int cheats_text_scan(const char* text, size_t len, unsigned text_size, void (*fn)(void* u, const char* name, int master, int kind, int words), void* u);
}
static std::string lower(std::string s) { for (auto& ch : s) ch = (char)tolower((unsigned char)ch); return s; }
static bool txt_name(const std::string& n) { return n.size() > 4 && lower(n.substr(n.size() - 4)) == ".txt"; }
static bool other_version(const std::string& n, const std::string& bid) {   // Atmosphere's <build id>.txt of another version
    if (n.size() != 20 || !txt_name(n) || bid.empty()) return false;
    for (int i = 0; i < 16; i++) if (!isxdigit((unsigned char)n[i])) return false;
    return lower(n.substr(0, 16)) != lower(bid);
}
static std::vector<std::string> text_lines(const std::string& t) {
    std::vector<std::string> out; size_t i = 0;
    while (i < t.size()) { size_t e = t.find('\n', i); if (e == std::string::npos) e = t.size(); std::string l = t.substr(i, e - i); i = e + 1;
        while (!l.empty() && l.back() == '\r') l.pop_back(); if (!l.empty()) out.push_back(l); }
    return out;
}
struct CheatScan { std::vector<CheatEntry>* out = nullptr; const std::vector<std::string>* on = nullptr; std::string file; int words = 0; };
static void cheat_scan_cb(void* u, const char* name, int master, int kind, int words) {
    CheatScan* s = (CheatScan*)u; s->words += words; if (!s->out) return;
    bool on = master || std::find(s->on->begin(), s->on->end(), std::string(name)) != s->on->end();
    s->out->push_back({name, s->file, "", on, master != 0, false, kind});
}
std::vector<CheatEntry> cheats_list() {
    std::vector<CheatEntry> out; std::string d = cheats_dir(), bid = game_build_id(), key = cheats_builtin_key();
    std::vector<std::string> on = text_lines(read_text(join(d, "enabled.txt")));
    for (int i = 0; i < cheats_builtin_count(); i++) {
        std::string n = cheats_builtin_name(i);
        out.push_back({n, "", cheats_builtin_help(i), std::find(on.begin(), on.end(), key + n) != on.end(), false, true, 0});
    }
    if (!dir_exists(d)) return out;
    unsigned ts = game_text_size();
    for (auto& fn : list_files(d)) {
        if (!txt_name(fn) || lower(fn) == "enabled.txt" || other_version(fn, bid)) continue;   // as the runtime skips them
        std::string t = read_text(join(d, fn)); CheatScan s; s.out = &out; s.on = &on; s.file = fn;
        cheats_text_scan(t.data(), t.size(), ts, cheat_scan_cb, &s);
    }
    return out;
}
void cheats_write(const std::vector<CheatEntry>& c) {
#ifdef _WIN32
    const char* eol = "\r\n";
#else
    const char* eol = "\n";
#endif
    std::string s, key = cheats_builtin_key();
    for (auto& e : c) if (e.on && !e.master) s += (e.builtin ? key : std::string()) + e.name + eol;
    make_dirs(cheats_dir()); write_text(join(cheats_dir(), "enabled.txt"), s);
}
// one cheat file into the cheats folder: 1 added, 0 already there (same contents), -1 refused (err says why). Atmosphere names
// every file <build id>.txt, so another file of that name gets " (2)" and so on
static int cheat_import_one(const std::string& src, const std::string& bid, std::string* err) {
    std::string name = src.substr(src.find_last_of("\\/") + 1);
    if (!txt_name(name)) { *err = "Pick a cheat .txt file"; return -1; }
    if (lower(name) == "enabled.txt") { *err = "That name is used by the game: rename the file first"; return -1; }
    if (other_version(name, bid)) { *err = fmt(T("These cheats are for another version of the game (yours is %s, version 2.1.0)"), bid.c_str()); return -1; }
    std::string t = read_text(src); CheatScan s;
    if (cheats_text_scan(t.data(), t.size(), 0, cheat_scan_cb, &s) == 0 || s.words == 0) { *err = fmt(T("%s has no cheats in it ([name] lines with codes)"), name.c_str()); return -1; }
    std::string d = cheats_dir(), stem = name.substr(0, name.size() - 4), dst; make_dirs(d);
    for (int k = 1; k < 1000 && dst.empty(); k++) {
        std::string p = join(d, k == 1 ? name : stem + " (" + std::to_string(k) + ").txt");
        if (!file_exists(p)) dst = p; else if (read_text(p) == t) return 0;
    }
    if (dst.empty() || !write_text(dst, t)) { *err = fmt(T("Could not copy %s"), name.c_str()); return -1; }
    return 1;
}
bool cheat_import(const std::string& src, std::string* err, int* added) {
    std::string bid = game_build_id(); int n = 0;
    if (dir_exists(src)) {   // a folder: every cheat file in it, Atmosphere (contents/<title>/cheats) and Yuzu (load/<title>/<name>/cheats) layouts too
        int same = 0, refused = 0; std::string why;
        walk_files(src, [&](const std::string& r) {
            std::string leaf = r.substr(r.find_last_of("\\/") + 1); if (!txt_name(leaf) || lower(leaf) == "enabled.txt") return;
            std::string e; int k = cheat_import_one(join(src, r), bid, &e); if (k > 0) n++; else if (k == 0) same++; else { refused++; why = e; } });
        if (!n && !same) { *err = refused ? why : "No cheat .txt files in that folder"; return false; }
    } else { int k = cheat_import_one(src, bid, err); if (k < 0) return false; n = k; }
    if (added) *added = n;
    return true;
}

static void page_cheats() {
    page_title("CHEATS", "The built-in cheats are made for this PC version. Atmosphere cheat files (.txt) for version 2.1.0 work when they change "
               "values (energy, missiles, items); ones that patch the game's code do nothing here, unless the patch is one of the built-in cheats. "
               "Changes apply when the game starts, and the in-game menu (F1) switches them while you play.");
    static std::vector<CheatEntry> ch; if (g_focus_first || ch.empty()) ch = cheats_list();
    bool changed = false, files = false;
    section("DAMAGE"); draw_opt("damage_taken");
    section("BUILT-IN");
    for (size_t i = 0; i < ch.size(); i++) {
        if (!ch[i].builtin) { files = true; continue; }
        bool on = ch[i].on; if (row_bool(fmt("##chb%d", (int)i).c_str(), ch[i].name.c_str(), &on)) { ch[i].on = on; changed = true; }
        help_text(ch[i].help.c_str());
    }
    section("FROM CHEAT FILES");
    if (!files) row_text("Cheat files", "None yet: add a file or folder below.", C_DIM);
    for (size_t i = 0; i < ch.size(); i++) {
        if (ch[i].builtin) continue;
        const char* tag = ch[i].kind == 2 ? "PATCHES GAME CODE: NO EFFECT" : ch[i].kind == 1 ? "AS A BUILT-IN CHEAT" : nullptr;
        if (ch[i].master) { row_text(ch[i].name.c_str(), ch[i].kind == 2 ? "Master code: patches game code, no effect" : "Always on (master code)", C_DIM); continue; }
        bool on = ch[i].on; if (row_bool(fmt("##ch%d", (int)i).c_str(), ch[i].name.c_str(), &on, tag)) { ch[i].on = on; changed = true; }
    }
    if (changed) { cheats_write(ch); flash("Cheats saved"); }
    section("ADD");
    std::string err; int added = 0;
    if (row_button("##chadd", "Add a cheat file (.txt)", "CHOOSE")) {
        std::string f = pick_file(g_hwnd, T("Choose a cheat file"), L"Cheats", L"*.txt");
        if (!f.empty()) { if (cheat_import(f, &err, &added)) { ch = cheats_list(); flash(added ? "Cheat file added" : "That cheat file is already there"); } else flash(err); } }
    if (row_button("##chfold", "Add a folder of cheat files", "CHOOSE")) {
        std::string d = pick_folder(g_hwnd, T("Choose a folder with cheat files (.txt)"));
        if (!d.empty()) { if (cheat_import(d, &err, &added)) { ch = cheats_list(); flash(added == 1 ? std::string(T("1 cheat file added")) : added ? fmt(T("%d cheat files added"), added) : std::string(T("Those cheat files are already there"))); } else flash(err); } }
    if (row_button("##chdir", "Open the cheats folder", "OPEN")) { make_dirs(cheats_dir()); open_in_explorer(cheats_dir()); }
    help_text(fmt(T("Cheat files are Atmosphere's format: a [name] line, then its codes. Files named after another version's build id are skipped "
                  "(this one is %s). A folder is searched for .txt files, Atmosphere's and Yuzu's cheat folders included."), game_build_id().c_str()).c_str());
}

static void page_achievements() {
    page_title("ACHIEVEMENTS", "This PC version's own list. It is kept on this computer, next to the game's data, and never in the game's save files.");
    ach_load();
    section("SETTINGS"); draw_opt("achievements"); if (getb("achievements")) draw_opt("achievement_popups");
    if (getb("achievements")) ach_list();
}

static void page_audio() {
    page_title("AUDIO", "");
    section("SOUND"); draw_opt("volume"); draw_opt("audio_channels"); if (get("audio_channels") != "5.1") draw_opt("audio_surround_downmix");
    section("MIX"); draw_opt("music_volume"); draw_opt("fanfare_volume"); draw_opt("ambience_volume"); draw_opt("effects_volume");
}

// The game's buttons by what they do (names as in the game's own texts: GUI_CONTROLS_LABEL_*, GUI_SAMUSMENU_DESCR_*)
static const char* const BUTTON_ACTIONS[16] = {"A (Flash Shift)", "B (Jump)", "X (Melee Counter)", "Y (Shoot)", "L3 (Speed Booster)",
    "R3 (Phantom Cloak)", "L (Free Aim)", "R (Missile Mode)", "ZL (Slide / Morph Ball)", "ZR (Grapple Beam)", "+ (Map)", "- (Options)",
    "D-pad left (bigger minimap)", "D-pad up", "D-pad right (Pulse Radar)", "D-pad down"};
// keyboard_map (main.c, backend_win32.c / backend_linux.c keymap): 24 actions, each up to two Windows key codes (X11 keys
// are turned into them by x11_vk.h); the first 16 are the game's buttons
static const char KB_DEFAULT[] = "88,32+90,67,86,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75";
static const char* const KB_ACTIONS[24] = {BUTTON_ACTIONS[0], BUTTON_ACTIONS[1], BUTTON_ACTIONS[2], BUTTON_ACTIONS[3], BUTTON_ACTIONS[4], BUTTON_ACTIONS[5],
    BUTTON_ACTIONS[6], BUTTON_ACTIONS[7], BUTTON_ACTIONS[8], BUTTON_ACTIONS[9], BUTTON_ACTIONS[10], BUTTON_ACTIONS[11], BUTTON_ACTIONS[12], BUTTON_ACTIONS[13],
    BUTTON_ACTIONS[14], BUTTON_ACTIONS[15], "Move left", "Move up", "Move right", "Move down",
    "Right stick left", "Right stick up", "Right stick right", "Right stick down"};
// controller_map (main.c, pad_remap.h): 16 numbers, map[physical position] = the game button it sends (-1 none); empty =
// each position sends its own. Controls > Game buttons (#129) shows it per action and binds by pressing the button
static int g_pad_capture = -1;   // the game button (action) waiting for a controller press, -1 = none
static double g_pad_capture_t; static unsigned long long g_pad_capture_prev; static bool g_pad_release_wait;
static void pad_map_parse(const std::string& s, int map[16]) {
    int m[16]; bool ok = !s.empty(); const char* p = s.c_str();
    for (int i = 0; i < 16 && ok; i++) { char* e; long n = strtol(p, &e, 10); if (e == p || n < -1 || n > 15 || (i < 15 ? *e != ',' : *e != 0)) { ok = false; break; } m[i] = (int)n; p = e + (i < 15); }
    for (int i = 0; i < 16; i++) map[i] = ok ? m[i] : i;
}
static void pad_map_save(const int map[16]) {
    bool id = true; for (int i = 0; i < 16; i++) if (map[i] != i) id = false;
    std::string v; if (!id) for (int i = 0; i < 16; i++) { if (i) v += ","; v += std::to_string(map[i]); }
    set("controller_map", v);
}
// a physical position as the player's controller labels it
static std::string pos_name(int p, PromptStyle st) {
    static const char* const XB[12] = {"B", "A", "Y", "X", "LS", "RS", "LB", "RB", "LT", "RT", "Menu", "View"};
    static const char* const NT[12] = {"A", "B", "X", "Y", "L3", "R3", "L", "R", "ZL", "ZR", "+", "-"};
    static const char* const PS[12] = {"Circle", "Cross", "Triangle", "Square", "L3", "R3", "L1", "R1", "L2", "R2", "Options", "Create"};
    if (p >= 12 || st == PROMPT_POSITIONS) return T(POSITION_NAMES[p]);
    if (st == PROMPT_PS) return T(PS[p]);
    return st == PROMPT_NINTENDO ? NT[p] : XB[p];
}
// physical position q now does game button btn; the game button q did moves to the position btn leaves (a button does one thing)
static void pad_assign(int btn, int q) {
    int map[16]; pad_map_parse(get("controller_map"), map);
    int old = map[q], from = -1;
    if (old == btn) { flash("Not changed"); return; }
    for (int p = 0; p < 16; p++) if (p != q && map[p] == btn) { from = p; break; }
    map[q] = btn; if (from >= 0) map[from] = old;
    pad_map_save(map);
    PromptStyle st = prompt_resolve(g_prompts, g_pad.name.c_str());
    if (old >= 0 && from >= 0) flash(fmt(T("%s = %s (%s moved to %s)"), T(BUTTON_ACTIONS[btn]), pos_name(q, st).c_str(), T(BUTTON_ACTIONS[old]), pos_name(from, st).c_str()));
    else if (old >= 0) flash(fmt(T("%s = %s (%s has no button now)"), T(BUTTON_ACTIONS[btn]), pos_name(q, st).c_str(), T(BUTTON_ACTIONS[old])));
    else flash(fmt("%s = %s", T(BUTTON_ACTIONS[btn]), pos_name(q, st).c_str()));
}
static int g_kb_capture = -1;   // the action waiting for a key press, -1 = none
static void kb_parse(const std::string& m, int k[24][2]) {
    for (int pass = 0; pass < 2; pass++) {
        const char* p = pass ? KB_DEFAULT : m.c_str(); if (!pass && !*p) continue;
        bool ok = true; memset(k, 0, sizeof(int) * 48);
        for (int i = 0; i < 24 && ok; i++) {
            for (int j = 0;; j++) { char* e; long v = strtol(p, &e, 10); if (e == p || v < 0 || v > 255 || j > 1) { ok = false; break; }
                k[i][j] = (int)v; p = e; if (*p == '+') { p++; continue; } break; }
            if (ok && i < 23) { if (*p != ',') ok = false; else p++; }
        }
        if (ok && !*p) return;
    }
}
static std::string kb_string(int k[24][2]) {
    std::string v; for (int i = 0; i < 24; i++) { if (i) v += ","; v += std::to_string(k[i][0]); if (k[i][1]) v += "+" + std::to_string(k[i][1]); }
    return v;
}
// mouse buttons have Windows key codes too (#95): keyboard_map stores them like keys, on Linux as well
static const char* mouse_name(int vk) {
    switch (vk) { case 1: return T("Left mouse button"); case 2: return T("Right mouse button"); case 4: return T("Middle mouse button");
                  case 5: return T("Mouse button 4 (back)"); case 6: return T("Mouse button 5 (forward)"); }
    return nullptr;
}
#ifdef _WIN32
static std::string key_name(int vk) {
    if (const char* mn = mouse_name(vk)) return mn;
    switch (vk) { case 0: return "-"; case VK_SPACE: return T("Space"); case VK_RETURN: return T("Enter"); case VK_BACK: return T("Backspace");
        case VK_LEFT: return T("Left arrow"); case VK_RIGHT: return T("Right arrow"); case VK_UP: return T("Up arrow"); case VK_DOWN: return T("Down arrow");
        case VK_SHIFT: return T("Shift"); case VK_CONTROL: return "Ctrl"; case VK_MENU: return "Alt"; }
    UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC); LONG lp = (LONG)(sc << 16);
    if (vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT || vk == VK_DIVIDE) lp |= 1 << 24;
    wchar_t b[64]; if (sc && GetKeyNameTextW(lp, b, 64) > 0) return utf8(b);   // UTF-8, in Windows' language
    return fmt(T("Key %d"), vk);
}
static bool kb_reserved(int vk) { return vk == VK_ESCAPE || vk == VK_TAB || (vk >= VK_F1 && vk <= VK_F24) || vk == VK_LWIN || vk == VK_RWIN; }
#else
static std::string key_name(int vk) { if (const char* mn = mouse_name(vk)) return mn; char b[32]; return x11_vk_name(vk, b, sizeof b); }
static bool kb_reserved(int vk) { return vk == 27 || vk == 9 || (vk >= 0x70 && vk <= 0x87) || vk == 0x5B || vk == 0x5C; }   // Esc, Tab, F keys, Super
#endif
// freeze_key (#129, main.c, backend_win32.c / backend_linux.c): capture row 24; empty = 19 (Pause), 0 = none
static const int KB_FREEZE = 24;
static int freeze_key() { std::string v = get("freeze_key"); return v.empty() ? 19 : atoi(v.c_str()); }
// photo_key (photo.c): capture row 25; empty = 120 (F9), 0 = none. F9 may be picked although F keys are otherwise kept
static const int KB_PHOTO = 25;
static int photo_key() { std::string v = get("photo_key"); return v.empty() ? 120 : atoi(v.c_str()); }
static bool kb_reserved_now(int vk) { return kb_reserved(vk) && !(g_kb_capture == KB_PHOTO && vk == 0x78); }
static void kb_assign(int vk) {
    if (g_kb_capture == KB_FREEZE && vk < 8) { flash("Freeze game needs a key, not a mouse button"); return; }
    if (g_kb_capture == KB_PHOTO && vk < 8) { flash("Photo mode needs a key, not a mouse button"); return; }
    int k[24][2]; kb_parse(get("keyboard_map"), k); std::string moved;
    for (int i = 0; i < 24; i++) for (int j = 0; j < 2; j++) if (i != g_kb_capture && k[i][j] == vk) {   // a key does one thing
        k[i][j] = 0; if (j == 0) { k[i][0] = k[i][1]; k[i][1] = 0; } moved = KB_ACTIONS[i]; }
    if (g_kb_capture != KB_FREEZE && vk == freeze_key()) { set("freeze_key", "0"); moved = "Freeze game"; }
    if (g_kb_capture != KB_PHOTO && vk == photo_key()) { set("photo_key", "0"); moved = "Photo mode"; }
    if (g_kb_capture == KB_FREEZE) set("freeze_key", std::to_string(vk));
    else if (g_kb_capture == KB_PHOTO) set("photo_key", std::to_string(vk));
    else { k[g_kb_capture][0] = vk; k[g_kb_capture][1] = 0; }
    std::string v = kb_string(k); set("keyboard_map", v == KB_DEFAULT ? "" : v);
    const char* what = g_kb_capture == KB_FREEZE ? "Freeze game" : g_kb_capture == KB_PHOTO ? "Photo mode" : KB_ACTIONS[g_kb_capture];
    flash(moved.empty() ? fmt("%s = %s", T(what), key_name(vk).c_str())
                        : fmt(T("%s = %s (taken from %s)"), T(what), key_name(vk).c_str(), T(moved.c_str())));
    g_kb_capture = -1;
}
// The row waiting for its key, as last drawn. The left mouse button is a key like the others, but it is also how this page
// is used: only a click on that row's text sets it. CANCEL and a click anywhere else end the waiting (#179: such a click
// became the action's key, "Move down" = Left mouse button, and S was gone)
static ImRect g_kb_row; static float g_kb_cancel_x; static bool g_kb_drawn;
static void kb_row(int act, const char* id, const std::string& text) {
    const bool wait = g_kb_capture == act;
    const bool c = row_button(id, text.c_str(), wait ? "CANCEL" : "SET");
    if (c) g_kb_capture = wait ? -1 : act;
    if (g_kb_capture != act) return;
    g_kb_row = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()); g_kb_row.ClipWith(ImGui::GetCurrentWindow()->ClipRect); g_kb_drawn = true;
    g_kb_cancel_x = ImGui::GetItemRectMax().x - S(44) - ImGui::CalcTextSize(T("CANCEL")).x;   // row_button's button
}
static bool kb_click(float x, float y) {   // the left button while a row waits; false = the click does what it always does
    const bool in = g_kb_row.Contains(ImVec2(x, y));
    if (in && x < g_kb_cancel_x) kb_assign(1); else { g_kb_capture = -1; flash("Not changed"); }
    return in;
}

// a pack added by hand keeps its download's name (switch_to_ps4_layout_v1, #134): its letters and digits, lower case,
// start with the pack's name's. svc_fs.c icon_pack_family applies the same rule when the game starts
int icon_pack_family(const char* name) {
    static const char* const KEY[] = {"switchtoxboxlayout", "switchtops4layout", "switchtops5layout"};
    std::string k; for (const char* s = name; *s && k.size() < 63; s++) if (isalnum((unsigned char)*s)) k += (char)tolower((unsigned char)*s);
    for (int i = 0; i < 3; i++) if (k.rfind(KEY[i], 0) == 0) return i;
    return -1;
}

static void page_controls() {
#ifdef _WIN32
    page_title("CONTROLS", "Pair Bluetooth controllers in Windows Settings first. With SDL3 the game supports Switch 2, Switch Pro, Joy-Con, DualShock 4, "
               "DualSense, 8BitDo and Xbox controllers over USB or Bluetooth. Switch 2 controllers work over USB.");
    section("CONTROLLER");
    draw_opt("controller_api");
    bool sdl = file_exists(join(P.exedir, "SDL3.dll"));
    row_text("SDL3", sdl ? "Installed next to the game" : "Not installed: only Xbox (XInput) controllers work", sdl ? C_OK : C_WARN);
    if (row_button("##sdl", "Use another SDL3.dll", "CHOOSE")) {
        std::string f = pick_file(g_hwnd, T("Choose SDL3.dll"), L"SDL3", L"SDL3.dll");
        if (!f.empty()) { if (CopyFileW(wide(f).c_str(), wide(join(P.exedir, "SDL3.dll")).c_str(), FALSE)) flash("SDL3.dll installed: restart the launcher to use it"); else flash("Copy failed"); }
    }
#else   // controllers come from SDL3 (runtime sdl3.c): the one the AppImage brings, else the system's
    page_title("CONTROLS", "Pair Bluetooth controllers in your desktop's settings first. With SDL3 the game supports Switch 2, Switch Pro, Joy-Con, DualShock 4, "
               "DualSense, 8BitDo, Xbox and Steam Deck controls over USB or Bluetooth. Switch 2 controllers work over USB.");
    section("CONTROLLER");
    row_text("SDL3", pads_sdl_loaded() ? "Found" : "Not found: install SDL3 (libSDL3.so.0) for controllers", pads_sdl_loaded() ? C_OK : C_WARN);
    if (sdl3_switch2_blocked())   // sdl3.c: plugged in, no USB access (#64)
        row_text("Switch 2", "Plugged in, but USB access is blocked: the log names the udev rule that allows it", C_WARN);
#endif
    if (row_button("##kbgo", "Keyboard and mouse settings", "SHOW")) g_kb_goto = true;
    section("PLAYER 1");
    int cur = atoi(get("controller_index").c_str());
    auto pads = pads_list(); int k = 0;
    if (row_button("##any", "Any connected controller", cur == 0 ? "SELECTED" : "USE")) set("controller_index", "0");
    for (auto& pd : pads) { if (pd.index < 0) continue; k++;
        std::string id = fmt("##pad%d", pd.index);
        if (row_button(id.c_str(), fmt("%d. %s", pd.index, T(pd.name).c_str()).c_str(), cur == pd.index ? "SELECTED" : "USE")) set("controller_index", std::to_string(pd.index)); }
    for (auto& pd : pads) if (pd.index < 0) row_text("XInput", pd.name.c_str());
    if (pads.empty()) row_text("Connected", "No controller found. Connect or pair one.", C_DIM);
    // live tester
    section("LIVE TEST");
    { ImVec2 q = ImGui::GetCursorScreenPos(); float w = ImGui::GetContentRegionAvail().x, h = S(170); ImGui::Dummy({w, h});
      ImDrawList* dl = ImGui::GetWindowDrawList(); chamfer_rect(dl, q, {q.x + w, q.y + h}, S(10), C_PANEL, C_LINE);
      PadState s = g_pad;
      for (int i = 0; i < 2; i++) { ImVec2 c(q.x + S(90) + i * S(150), q.y + S(80)); float R = S(50);
          dl->AddCircle(c, R, C_DIM, 0, S(2)); float x = (i ? s.rx : s.lx) / 32767.0f, y = -(i ? s.ry : s.ly) / 32767.0f;
          dl->AddCircleFilled({c.x + x * R * 0.85f, c.y + y * R * 0.85f}, S(10), C_RED);
          text_fit(dl, {c.x, q.y + h - S(30) + ImGui::GetFontSize() / 2}, S(142), C_DIM, T(i ? "R stick" : "L stick")); }   // S(150) apart: a longer translation gets smaller
      for (int i = 0; i < 2; i++) { float v = (i ? s.rt : s.lt) / 32767.0f; ImVec2 b0(q.x + S(330) + i * S(46), q.y + S(30));
          dl->AddRect(b0, {b0.x + S(30), b0.y + S(100)}, C_DIM); dl->AddRectFilled({b0.x, b0.y + S(100) * (1 - v)}, {b0.x + S(30), b0.y + S(100)}, C_RED);
          dl->AddText({b0.x + S(2), q.y + h - S(30)}, C_DIM, i ? "ZR" : "ZL"); }
      PromptStyle st = fe_style(s.name); float x = q.x + S(450), y = q.y + S(36);
      for (int b : {0, 1, 2, 3, 6, 7, 4, 5, 10, 11, 12, 13, 14, 15}) { bool on = (s.phys >> b) & 1;
          if (on) dl->AddCircleFilled({x, y}, S(19), IM_COL32(226, 30, 44, 120));
          draw_prompt(dl, {x, y}, S(15), b, st); x += S(50); if (x > q.x + w - S(40)) { x = q.x + S(450); y += S(50); } }
      if (s.phys >> 30 & 1) dl->AddText({q.x + S(450), q.y + h - S(30)}, C_CYAN, T("HOME / GUIDE pressed"));
      else if (s.paddles) {   // the back buttons held, by the names their options use
          static const char* const PN[4] = {"Right back button", "Left back button", "Second right back button", "Second left back button"};
          std::string t; for (int i = 0; i < 4; i++) if (s.paddles >> i & 1) t += (t.empty() ? "" : ", ") + std::string(T(PN[i]));
          dl->AddText({q.x + S(450), q.y + h - S(30)}, C_CYAN, t.c_str()); }
    }
    section("BUTTON ICONS");
    draw_opt("button_icons");
    draw_opt("live_button_icons");
    draw_opt("keyboard_icons");
    for (int i = 0; i < 3; i++) {
        const IconPack& k = ICON_PACKS[i];
        bool have = icon_pack_installed(i);
        if (have) row_text(fmt(T("%s icons"), k.label).c_str(), fmt(T("Installed  (by %s)"), k.author).c_str(), C_OK);
        else if (row_button(fmt("##ip%d", i).c_str(), fmt(T("%s icons: not installed  (by %s, from GameBanana)"), k.label, k.author).c_str(), "GET")) import_go(IM_ICONS, "", i);
    }
    help_text("Icon packs are community mods from gamebanana.com, downloaded only when you press GET. Applies at the next game start.");
    section("STICKS");
    draw_opt("stick_deadzone"); draw_opt("stick_sensitivity"); draw_opt("stick_deadzone_right"); draw_opt("stick_sensitivity_right"); draw_opt("stick_snapback"); draw_opt("dpad_movement");
    section("GYRO AIM");
    draw_opt("gyro_aim"); if (get("gyro_aim") != "0") { draw_opt("gyro_sensitivity"); draw_opt("gyro_invert_x"); draw_opt("gyro_invert_y"); }
    help_text(g_pad.gyro ? "This controller has a gyro."
                         : "No gyro found on the connected controller. Steam Deck: with Steam Input on, the game gets Steam's own controller, which has no gyro; turn Steam Input off for this game to aim with the Deck's gyro.");
    section("BACK BUTTONS");
    draw_opt("paddle_right"); draw_opt("paddle_left"); draw_opt("paddle_right2"); draw_opt("paddle_left2");
    help_text(g_pad.paddles_present ? "This controller has back buttons: hold one to see it in the live test above."
                                    : "For controllers with back buttons: Switch 2 Pro Controller (GR / GL), Xbox Elite, DualSense Edge, Steam Deck (R4 / L4 / R5 / L5).");
    section("RUMBLE");
    draw_opt("rumble"); draw_opt("hd_rumble"); if (get("hd_rumble") == "1") { draw_opt("trigger_effect"); draw_opt("controller_speaker"); draw_opt("hd_rumble_xbox"); } draw_opt("deck_trackpad_rumble");
#ifdef _WIN32
    if (row_button("##rt", "Test rumble", "PULSE")) { pads_rumble(atoi(get("rumble").c_str())); SetTimer(g_hwnd, 77, 300, nullptr); }
#else
    if (row_button("##rt", "Test rumble", "PULSE")) { pads_rumble(atoi(get("rumble").c_str())); g_rumble_off = ImGui::GetTime() + 0.3; }
#endif
    section("HOLD TO TOGGLE");
    { std::string l = get("toggle_buttons"); if (row_button_list("##tg", l)) set("toggle_buttons", l); }
    help_text("On: one press holds the button down, the next lets it go. Opening a menu (the game's pause menu, map or a dialog, or the in-game menu) lets go of it.");
    section("AUTO-REPEAT");
    { std::string l = get("auto_repeat_buttons"); if (row_button_list("##ar", l)) set("auto_repeat_buttons", l); }
    draw_opt("auto_repeat_rate");
    help_text("On: while held, the button is pressed again and again, for prompts that ask for fast presses. It stops while a menu is open (the game's pause menu, map or a dialog, or the in-game menu).");
    section("GAME BUTTONS");
    help_text("Press SET, then the controller button that should do that action. A button does one thing: the action it did "
              "moves to the button the changed action leaves. Esc cancels. Applies in the game right away; the keyboard and the sticks are unchanged.");
    {   // #129: by action (controller_map is still by physical position)
        int map[16]; pad_map_parse(get("controller_map"), map);
        PromptStyle st = prompt_resolve(g_prompts, g_pad.name.c_str());
        static const int ORDER[16] = {1, 3, 2, 7, 6, 0, 8, 9, 4, 5, 10, 11, 12, 13, 14, 15};   // the most used first
        for (int btn : ORDER) {
            std::string where;
            for (int p = 0; p < 16; p++) if (map[p] == btn) where += (where.empty() ? "" : T(" or ")) + pos_name(p, st);
            if (g_pad_capture == btn) where = T("press a controller button...");
            else if (where.empty()) where = T("no button");
            if (row_button(fmt("##ga%d", btn).c_str(), fmt("%s:  %s", T(BUTTON_ACTIONS[btn]), where.c_str()).c_str(), g_pad_capture == btn ? "CANCEL" : "SET")) {
                if (g_pad_capture == btn) g_pad_capture = -1;
                else { g_pad_capture = btn; g_pad_capture_t = ImGui::GetTime(); g_pad_capture_prev = (g_pad.phys | test_input()) & 0xFFFF; }
            }
        }
        if (row_button("##gmd", "Default buttons", "RESET")) { set("controller_map", ""); g_pad_capture = -1; flash("Controller buttons reset to the defaults"); }
        if (row_button("##gmx", "Match Xbox face letters (A bottom, B right)", "APPLY")) { int o[16] = {1, 0, 3, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}; pad_map_save(o); }
    }
    draw_opt("remap_in_menus");
    draw_opt("menu_buttons");
    help_text("With buttons changed here the game's button icons show your buttons (the same drawing as Draw the button icons live).");
    section("MENUS");
    draw_opt("menu_shortcut");
    draw_opt("freeze_button"); draw_opt("freeze_on_focus_loss"); draw_opt("freeze_on_pad_loss"); draw_opt("photo_button");
    { bool en = get("launcher_nav") != "0"; if (row_bool("##nav", "Navigate menus with a controller", &en)) { set("launcher_nav", en ? "1" : "0"); g_nav.enabled = en; } }
    bool gl = game_layout();
    { bool v = gl; if (row_bool("##ngl", "Menus use the game's buttons", &v)) { set("menu_game_layout", v ? "1" : "0"); gl = v; if (!v) nav_restore(); } }
    if (gl) help_text("Confirm and Back are the buttons that confirm and go back in the game's menus (Game buttons and Confirm / back in menus above), and the prompts show the game's button icons (Button icons).");
    else { std::vector<std::string> st = {"Automatic", "Xbox", "PlayStation", "Nintendo", "Positions"}; int idx = (int)prompt_style_from(get("launcher_prompts").c_str());
      if (row_choice("##ps", "Button prompts", &idx, st)) { set("launcher_prompts", prompt_style_key((PromptStyle)idx)); g_prompts = (PromptStyle)idx; } }
    std::vector<std::string> pos(POSITION_NAMES, POSITION_NAMES + 12), pos0 = pos; pos0.push_back("None");   // Confirm and Back always have a button
    int b[NAV_COUNT]; memcpy(b, g_nav.bind, sizeof b); bool ch = false;
    for (int i = gl ? NAV_PREV : 0; i < NAV_COUNT; i++) { int idx = b[i] >= 0 ? b[i] : i >= NAV_PREV ? 12 : NAV_DEFAULT[i]; if (row_choice(fmt("##nb%d", i).c_str(), NAV_NAMES[i], &idx, i >= NAV_PREV ? pos0 : pos)) { b[i] = idx == 12 ? -1 : idx; ch = true; } }
    if (gl) nav_game_layout(b, get("menu_buttons") == "swap", menu_pad_map().c_str());
    if (ch) { Nav t; memcpy(t.bind, b, sizeof b); if (t.valid()) { memcpy(g_nav.bind, b, sizeof b); set("launcher_bindings", bindings_to_string(b)); }
              else { memcpy(g_nav.bind, b, sizeof b); flash("Two actions share a button: pick a different one (not saved until each action has its own)"); } }
    if (row_button("##nr", "Reset menu buttons", "RESET")) { for (int i = 0; i < NAV_COUNT; i++) g_nav.bind[i] = NAV_DEFAULT[i]; set("launcher_bindings", bindings_to_string(g_nav.bind)); flash("Menu buttons reset"); }
    help_text("Locked out? Hold + and - together for 3 seconds on any screen, or use the keyboard (arrows, Enter, Esc) or the mouse.");
    const bool kb_goto = g_kb_goto && !g_page_changed; g_kb_goto = g_kb_goto && !kb_goto;
    if (kb_goto) { ImGui::SetScrollHereY(0); g_focus_first = true; }   // its first row takes the focus
    section("KEYBOARD AND MOUSE");
    draw_opt("mouse_aim"); if (getb("mouse_aim")) { draw_opt("mouse_aim_toggle"); draw_opt("mouse_sensitivity"); }
    help_text("Press SET, then a key or a mouse button. A key does one thing: giving it to another action takes it from the old one. Esc cancels. "
              "Esc, Tab and the F keys keep their jobs. A mouse button set here does that instead of its free-aim job below.");
    if (get("keyboard_map").empty()) help_text("Space jumps, and in the game's menus it confirms (Z goes back).");   // main.c swr_kb_space
    { int k[24][2]; kb_parse(get("keyboard_map"), k);
      for (int i = 0; i < 24; i++) {
          std::string keys = g_kb_capture == i ? std::string(T("press a key or mouse button...")) : key_name(k[i][0]) + (k[i][1] ? T(" or ") + key_name(k[i][1]) : "");
          kb_row(i, fmt("##kb%d", i).c_str(), fmt("%s:  %s", T(KB_ACTIONS[i]), keys.c_str()));
      }
      { int fk = freeze_key();   // #129: stops the game in place, the same key lets it run again
        std::string keys = g_kb_capture == KB_FREEZE ? std::string(T("press a key...")) : fk ? key_name(fk) : std::string(T("no key"));
        kb_row(KB_FREEZE, "##kbfz", fmt("%s:  %s", T("Freeze game"), keys.c_str()));
        if (fk && row_button("##kbfz0", "Freeze game without a key", "CLEAR")) set("freeze_key", "0"); }
      { int pk = photo_key();   // photo mode (photo.c), with Photo mode shortcut on (Gameplay)
        std::string keys = g_kb_capture == KB_PHOTO ? std::string(T("press a key...")) : pk ? key_name(pk) : std::string(T("no key"));
        kb_row(KB_PHOTO, "##kbph", fmt("%s:  %s", T("Photo mode"), keys.c_str()));
        if (pk && row_button("##kbph0", "Photo mode without a key", "CLEAR")) set("photo_key", "0"); }
      if (row_button("##kbr", "Default keys (WASD, Space/Z, X, C, V, Shift, F, arrows)", "RESET")) { set("keyboard_map", ""); set("freeze_key", "19"); set("photo_key", "120"); g_kb_capture = -1; flash("Keyboard reset to the default keys"); } }
    const char* kb[][2] = {{"Menu", "F1 or Esc"}, {"Quit", "QUIT in the menu"}, {"Screenshot", "F3 (F8: full resolution PNG)"},
#ifdef _WIN32   // the F7 recorder is Media Foundation
                           {"Record video", "F7 (OpenGL only)"},
#endif
                           {"Fullscreen", "F11 or Alt+Enter"}, {"Fast forward", "Tab"}, {"60 FPS and your own frame rate", "F4 (not saved)"},
                           {"Free aim (L)", "Hold right mouse button, move the mouse"}, {"Shoot (Y)", "Left mouse button"}, {"Missiles (R)", "Middle mouse button"}};
    for (auto& r : kb) row_text(r[0], r[1]);
}

// a mod's own page (its mod.json, fe_mods.cpp): options, update, What's New, About, Found a bug?
static std::map<std::string, ModInfo> g_mod_info;
static const ModInfo& info_of(const std::string& folder) { auto it = g_mod_info.find(folder); if (it == g_mod_info.end()) it = g_mod_info.emplace(folder, mod_info(folder)).first; return it->second; }
// mods' own update checks on their own: only with "Check for a new version when this screen opens" (check_updates), as
// the game's; tests only with a local server (SWR_MOD_API_URL). CHECK and a channel change always ask
static bool mod_auto_check() { return get("check_updates") != "0" && (!g_test || getenv("SWR_MOD_API_URL")); }
static void mods_refresh() { g_mods = mods_list(); g_mod_info.clear(); if (mod_auto_check()) for (auto& m : g_mods) if (info_of(m.name).manifest) mod_update_check(m.name); }
static void mod_update_rows(const ModInfo& mi, int i, bool page) {
    ModUpdate u = mod_update_state(mi.folder);
    switch (u.stage) {
    case MU_AVAILABLE:
        if (g_test && getenv("SWR_FE_MOD_UPDATE") && mi.folder == getenv("SWR_FE_MOD_UPDATE")) mod_update_install(mi.folder);   // tests: press UPDATE
        if (row_button(fmt("##mup%d", i).c_str(), fmt(T("%s: %s available (%s; installed %s)"), page ? T("Update") : ("   " + mi.title).c_str(), u.latest.c_str(), u.channel.c_str(), mi.version.empty() ? "?" : mi.version.c_str()).c_str(), "UPDATE", true))
            { mod_update_install(mi.folder); flash(fmt(T("Updating %s..."), mi.title.c_str())); }
        break;
    case MU_INSTALLING: row_text(page ? "Update" : ("   " + mi.title).c_str(), fmt(T("Installing %s..."), u.latest.c_str()).c_str()); break;
    case MU_INSTALLED: row_text(page ? "Update" : ("   " + mi.title).c_str(), fmt(T("Updated to %s"), u.latest.c_str()).c_str(), C_OK);
        if (info_of(mi.folder).version != u.latest) g_mod_info.erase(mi.folder);   // read the new mod.json
        break;
    case MU_CHECKING: if (page) row_text("Update", "Checking GitHub..."); break;
    case MU_CURRENT: if (page) row_text("Update", fmt(T("%s is the newest (%s)"), mi.version.c_str(), u.channel.c_str()).c_str(), C_OK); break;
    case MU_ERROR: if (page) { row_text("Update", u.error.c_str(), C_WARN); } break;
    default: break;
    }
}
static void markdown_rows(const std::string& md, int max_lines) {   // CHANGELOG.md: headings as sections, the rest as text
    size_t i = 0; int n = 0; std::string para;
    auto flush = [&] { if (!para.empty()) { help_text(para.c_str()); para.clear(); } };
    while (i < md.size() && n < max_lines) {
        size_t e = md.find('\n', i); if (e == std::string::npos) e = md.size();
        std::string l = md.substr(i, e - i); i = e + 1; if (!l.empty() && l.back() == '\r') l.pop_back();
        size_t a = l.find_first_not_of(" \t"); if (a == std::string::npos) { flush(); continue; }
        n++;
        if (l[a] == '#') { flush(); size_t h = l.find_first_not_of("# ", a); if (h != std::string::npos && l.compare(a, 2, "# ") != 0) section(l.substr(h).c_str()); continue; }
        if ((l[a] == '-' || l[a] == '*') && a + 1 < l.size() && l[a + 1] == ' ') { flush(); para = std::string(a, ' ') + "\xE2\x80\xA2 " + l.substr(a + 2); flush(); continue; }
        if (!para.empty()) para += ' '; para += l.substr(a);
    }
    flush();
    if (i < md.size()) help_text("...");
}
static void page_mod_options() {
    const ModInfo mi = info_of(g_mod_page);
    if (mi.manifest && mod_auto_check()) mod_update_check(mi.folder);   // once per run
    page_title(mi.title.c_str(), mi.description.empty() ? "Back (B / Esc) returns to the mod list." : mi.description.c_str());
    if (row_button("##mback", "Back to the mod list", "BACK")) { g_mod_page.clear(); g_focus_first = true; return; }
    if (!mi.options.empty()) {
        section("OPTIONS");
        for (size_t k = 0; k < mi.options.size(); k++) {
            const ModOption& o = mi.options[k]; std::string v = mod_option_get(mi, o), id = fmt("##mo%d", (int)k);
            if (o.type == "bool") { bool b = v == "1" || v == "true"; if (row_bool(id.c_str(), o.label.c_str(), &b)) mod_option_set(mi, o.key, b ? "1" : "0"); }
            else if (o.type == "choice") { int idx = 0; for (size_t c = 0; c < o.choices.size(); c++) if (o.choices[c] == v) idx = (int)c;
                if (row_choice(id.c_str(), o.label.c_str(), &idx, o.choices)) { mod_option_set(mi, o.key, o.choices[idx]);
                    if (o.key == "update_channel" && !mi.repo.empty()) mod_update_check(mi.folder, true); } }   // the other channel's latest release
            else if (row_button(id.c_str(), fmt("%s:  %s", o.label.c_str(), v.empty() ? "(empty)" : v.c_str()).c_str(), "EDIT")) {
                if (!file_exists(join(mi.dir, "settings.ini"))) mod_option_set(mi, o.key, v); open_in_notepad(join(mi.dir, "settings.ini")); }
            if (!o.help.empty()) help_text(o.help.c_str());
        }
        help_text("Options apply the next time the game starts.");
    }
    if (!mi.repo.empty()) {
        section("UPDATE");
        mod_update_rows(mi, 0, true);
        ModUpdate u = mod_update_state(mi.folder);
        if (u.stage != MU_CHECKING && u.stage != MU_INSTALLING && row_button("##mchk", "Check for a new version", "CHECK")) mod_update_check(mi.folder, true);
        section("WHAT'S NEW");
        // fetched once (an error is not retried every frame); without check_updates only when asked
        if (u.changelog == 0 && mod_auto_check()) mod_changelog_load(mi.folder);
        if (u.changelog == 0 && !mod_auto_check()) { if (row_button("##mcload", "What's New from GitHub", "LOAD")) mod_changelog_load(mi.folder); }
        else if (u.changelog <= 1) row_text("Changelog", "Loading...");
        else markdown_rows(u.changelog_text, 80);
        if (row_button("##mcl", "The full changelog on GitHub", "OPEN")) open_url("https://github.com/" + mi.repo + "/blob/HEAD/" + mi.changelog);
    }
    section("ABOUT");
    row_text("Mod", mi.title.c_str());
    row_text("Version", mi.version.empty() ? "?" : mi.version.c_str());
    if (!mi.author.empty()) row_text("Created by", mi.author.c_str());
    row_text("License", mi.license.empty() ? "Not stated" : mi.license.c_str());
    row_text("Folder", mi.dir.c_str(), C_DIM);
    if (!mi.repo.empty()) {
        if (row_button("##mrepo", ("github.com/" + mi.repo).c_str(), "OPEN")) open_url("https://github.com/" + mi.repo);
        if (!mi.license.empty() && row_button("##mlic", "The license's full text", "OPEN")) open_url("https://github.com/" + mi.repo + "/blob/HEAD/LICENSE");
    }
    if (row_button("##mdir", "Open the mod's folder", "OPEN")) open_in_explorer(mi.dir);
    section("FOUND A BUG?");
    help_text(mi.repo.empty() ? "Packs this mod's logs with the game's into a zip you can send to its author."
                              : "Packs this mod's logs with the game's into a zip, shows it, and opens a new issue on the mod's GitHub page: describe what happened, then drag the zip into it.");
    static bool bug_test = g_test && getenv("SWR_FE_MOD_BUG");   // tests: press REPORT once; the zip and the address into SWR_FE_RESULT
    if (row_button("##mbug", "Report a bug in this mod", "REPORT", true) || bug_test) {
        if (!g_hw_done) { g_hw = detect_hardware(); g_hw_done = true; }
        std::string sys = fmt("game %s\ngpu %s\ncpu %s\n%s\n", installed_version().c_str(), g_hw.gpu.c_str(), cpu_name().c_str(), hw_line(false).c_str());
        std::string zip, url, err;
        if (!mod_bug_report(mi, sys, &zip, &url, &err)) flash(err);
        else if (bug_test) { bug_test = false; const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr; if (f) { fprintf(f, "mod bug report zip=%s url=%s\n", zip.c_str(), url.c_str()); fclose(f); } }
        else { open_in_explorer(reports_dir()); if (!url.empty()) open_url(url); flash(fmt(url.empty() ? T("Logs packed: %s") : T("Logs packed: %s. Drag it into the GitHub issue."), zip.c_str())); }
        bug_test = false;
    }
}

// ---------------------------------------------------------------- MODS > GET MODS: the mod store (fe_store.cpp)
static long long g_store_sel; static char g_store_q[64]; static int g_store_kind, g_store_sort, g_store_shot;
static std::map<long long, int> g_store_var;           // a file's chosen version (one of the RomFS folders it holds)
static std::map<long long, std::string> g_store_msg;   // a file's last install result ("+" first: it worked)
static std::vector<StoreLocal> g_store_local; static bool g_store_local_stale = true;
static std::string ymd(long long t) {   // a Unix time as YYYY-MM-DD (UTC; days to civil date, H. Hinnant's algorithm)
    if (t <= 0) return "?";
    long long z = t / 86400 + 719468, era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    return fmt("%04lld-%02lld-%02lld", yoe + era * 400 + (m <= 2), m, d);
}
static std::string size_text(long long n) { return n >= (1 << 20) ? fmt("%.1f MB", n / 1048576.0) : fmt("%.0f KB", std::max(1.0, n / 1024.0)); }
static const StoreLocal* store_local(long long mod) { for (auto& l : g_store_local) if (l.mod == mod) return &l; return nullptr; }
// 0 not installed, 1 installed, 2 an update: GameBanana has a newer file than the one installed, or its mod.json names a
// GitHub repository with a newer release (the mod update check of Mods > Installed)
static int store_status(const StoreMod& m) {
    const StoreLocal* l = store_local(m.id); if (!l) return 0;
    for (auto& f : m.files) if (!f.archived && f.added > l->added && (f.listed != 2 || f.how == SH_ROMFS || f.how == SH_CODE)) return 2;
    if (mod_update_state(l->folder).stage == MU_AVAILABLE) return 2;
    return 1;
}
static const char* store_kind(int k) { return k >= 0 && k < SK_COUNT ? T(STORE_KIND_NAMES[k]) : "..."; }
static const char* store_why(const StoreFile& f) {   // a file the store does not install
    if (!f.clean) return T("Not passed by GameBanana's virus scan: not installed");
    switch (f.how) {
    case SH_SAVES: return T("Save files: never installed (they would replace your own saves)");
    case SH_PROGRAM: return T("A program for your PC, not a mod: see the mod's page");
    case SH_RANDOVANIA: return T("Randovania files: open them in Randovania");
    case SH_RESHADE: return T("A ReShade add-on: see the mod's page");
    case SH_NESTED: return T("An archive inside the archive: install it by hand (Mods > Add)");
    default: return T("Not laid out as a mod (no RomFS): see the mod's page");
    }
}
// the search field: typing on the keyboard, or the on-screen keyboard with a controller (confirm on the field)
static bool store_search_row() {
    float w = ImGui::GetContentRegionAvail().x, h = S(48); ImVec2 p = ImGui::GetCursorScreenPos(); ImDrawList* dl = ImGui::GetWindowDrawList();
    const char* label = T("Search");
    dl->AddLine({p.x, p.y + h - 1}, {p.x + w, p.y + h - 1}, IM_COL32(52, 96, 128, 50), 1);
    dl->AddText({p.x + S(18), p.y + (h - ImGui::GetFontSize()) / 2}, C_TEXT, label);
    ImVec2 a(p.x + w * 0.35f, p.y + S(7)), b(p.x + w - S(16), p.y + h - S(7));
    chamfer_rect(dl, a, b, S(5), IM_COL32(10, 20, 36, 160), C_LINE, 1);
    ImGui::SetCursorScreenPos({a.x + S(10), a.y + (b.y - a.y - ImGui::GetFrameHeight()) / 2});
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(0, 0, 0, 0)); ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, IM_COL32(0, 0, 0, 0)); ImGui::PushStyleColor(ImGuiCol_FrameBgActive, IM_COL32(0, 0, 0, 0));
    ImGui::SetNextItemWidth(b.x - a.x - S(20));
    bool ch = ImGui::InputTextWithHint("##storeq", T("Name, author or type"), g_store_q, sizeof g_store_q);
    ImGuiID fid = ImGui::GetItemID(); nav_item(true);
    bool act = ImGui::IsItemActive(), hov = ImGui::IsItemHovered(), foc = ImGui::IsItemFocused() && !act;
    if (osk_field(label, g_store_q, (int)sizeof g_store_q, SWR_INPUT_ANY, osk_pad_last() && !act && foc && g_row.confirm, false)) ch = true;
    ImGui::PopStyleColor(3);
    if (foc) { dl->AddRectFilledMultiColor({p.x, p.y}, {p.x + w, p.y + h}, IM_COL32(64, 214, 255, 46), IM_COL32(64, 214, 255, 6), IM_COL32(64, 214, 255, 6), IM_COL32(64, 214, 255, 46));
               dl->AddRectFilled({p.x, p.y}, {p.x + S(4), p.y + h}, C_RED); }
    if (act || hov || foc || osk_open_for(fid)) chamfer_rect(dl, a, b, S(5), IM_COL32(0, 0, 0, 0), act || foc ? C_CYAN : C_CYAN_DIM, 1);
    ImGui::SetCursorScreenPos({p.x, p.y + h}); ImGui::Dummy({w, 0});
    return ch;
}
static void store_leave(int view) { g_store_view = view; g_page_changed = true; }
static void page_store_list() {
    StoreState st = store_state();
    page_title("GET MODS", "Mods made by the Metroid Dread community, from gamebanana.com. Each mod belongs to its author: their name and the mod's GameBanana page are on every entry.");
    if (row_button("##sback", "Back to your mods", "BACK")) { store_leave(0); return; }
    if (st.stage <= 1) { row_text("GameBanana", "Loading the mod list...", C_DIM); return; }
    if (st.stage == 3) {
        row_text("GameBanana", fmt(T("The mod list could not be loaded: %s"), T(st.error.c_str())).c_str(), C_WARN);
        if (row_button("##sretry", "Try again", "RETRY", true)) store_open(true);
        return;
    }
    if (g_store_local_stale) { g_store_local = store_installed(); g_store_local_stale = false; }
    store_search_row();
    std::vector<std::string> kinds{"All types"}; for (int k = 0; k < SK_COUNT; k++) kinds.push_back(STORE_KIND_NAMES[k]);
    kinds.push_back("Installed");
    row_choice("##skind", "Show", &g_store_kind, kinds);
    row_choice("##ssort", "Sort by", &g_store_sort, {"Recently updated", "Most downloaded", "Most liked", "Name"});
    // filter
    std::string q = g_store_q; for (auto& c : q) c = (char)tolower((unsigned char)c);
    auto has = [&](const std::string& s) { std::string l = s; for (auto& c : l) c = (char)tolower((unsigned char)c); return l.find(q) != std::string::npos; };
    std::vector<const StoreMod*> v;
    for (auto& m : st.mods) {
        if (g_store_kind > 0 && g_store_kind <= SK_COUNT && m.kind != g_store_kind - 1) continue;
        if (g_store_kind == SK_COUNT + 1 && !store_local(m.id)) continue;
        if (!q.empty() && !has(m.name) && !has(m.author) && !has(m.category) && !(m.kind >= 0 && (has(STORE_KIND_NAMES[m.kind]) || has(store_kind(m.kind))))) continue;
        v.push_back(&m);
    }
    std::stable_sort(v.begin(), v.end(), [](const StoreMod* a, const StoreMod* b) {
        switch (g_store_sort) {
        case 1: return a->downloads > b->downloads;
        case 2: return a->likes > b->likes;
        case 3: { std::string x = a->name, y = b->name; for (auto& c : x) c = (char)tolower((unsigned char)c); for (auto& c : y) c = (char)tolower((unsigned char)c); return x < y; }
        default: return std::max(a->updated, a->added) > std::max(b->updated, b->added);
        } });
    section(fmt(T("%d MODS"), (int)v.size()).c_str());
    if (v.empty()) row_text("Mods", st.mods.empty() ? "GameBanana lists no mods for Metroid Dread." : "No mod matches.", C_DIM);
    for (auto* m : v) {
        // the picture only for rows on screen (it downloads when first shown)
        ImVec2 p = ImGui::GetCursorScreenPos(); bool vis = ImGui::IsRectVisible(p, {p.x + 10, p.y + S(96)});
        const Tex* t = vis ? tex_get(m->thumb) : (g_tex.count(m->thumb) ? &g_tex[m->thumb] : nullptr);
        int s = store_status(*m);
        std::string l1 = fmt(T("by %s  \xC2\xB7  %s  \xC2\xB7  %s"), m->author.c_str(), store_kind(m->kind), m->category.c_str());
        std::string l2 = (m->downloads >= 0 ? fmt(T("%lld downloads"), m->downloads) + "  \xC2\xB7  " : std::string()) + fmt(T("updated %s"), ymd(std::max(m->updated, m->added)).c_str());
        if (row_tile(fmt("##st%lld", m->id).c_str(), t ? t->id : 0, t && t->h ? (float)t->w / t->h : 16.0f / 9, m->name.c_str(), l1.c_str(), l2.c_str(),
                     s == 2 ? T("UPDATE") : s == 1 ? T("INSTALLED") : nullptr, s == 2 ? C_WARN : C_OK)) {
            g_store_sel = m->id; g_store_shot = 0; store_details(m->id); store_leave(2); }
    }
    if (st.listing > 0) help_text(fmt(T("Reading what %d more files hold (for their types)..."), st.listing).c_str());
    help_text("Mods, pictures and texts come from gamebanana.com and belong to their authors. INSTALL downloads the file from GameBanana and installs it only if its size and MD5 checksum are GameBanana's and GameBanana's virus scan passed it. "
              "Save files and programs are never installed. Nothing is downloaded until you open this list.");
}
static void page_store_mod() {
    StoreState st = store_state(); const StoreMod* mp = nullptr;
    for (auto& m : st.mods) if (m.id == g_store_sel) mp = &m;
    if (!mp) { store_leave(1); return; }
    const StoreMod& m = *mp;
    if (g_store_local_stale) { g_store_local = store_installed(); g_store_local_stale = false; }
    page_title(m.name.c_str(), fmt(T("by %s, on gamebanana.com"), m.author.c_str()).c_str());
    if (row_button("##smback", "Back to the mod list", "BACK")) { store_leave(1); return; }
    if (!m.images.empty()) {
        if (g_store_shot >= (int)m.images.size()) g_store_shot = 0;
        const Tex* t = tex_get(m.images[g_store_shot]);
        image_row(t ? t->id : 0, t ? t->w : 16, t ? t->h : 9, S(360));
        if (m.images.size() > 1) { std::vector<std::string> n; for (size_t i = 0; i < m.images.size(); i++) n.push_back(fmt("%d / %d", (int)i + 1, (int)m.images.size()));
            row_choice("##sshot", "Screenshot", &g_store_shot, n); }
    }
    section("ABOUT");
    row_text("Author", m.author.c_str());
    for (size_t i = 0; i < m.credits.size() && i < 10; i++) row_text(i ? "" : "Credits", m.credits[i].c_str(), C_DIM);
    row_text("Mod type", fmt("%s (%s)", store_kind(m.kind), m.category.c_str()).c_str());
    if (!m.version.empty()) row_text("Version", m.version.c_str());
    if (m.downloads >= 0) row_text("Downloads", fmt("%lld", m.downloads).c_str());
    row_text("Updated", ymd(std::max(m.updated, m.added)).c_str());
    if (const StoreLocal* l = store_local(m.id)) row_text("Installed", fmt(T("in Mods as \"%s\""), l->folder.c_str()).c_str(), C_OK);
    if (row_button("##spage", "The mod's page on GameBanana", "OPEN")) open_url(m.url);
    if (m.author_url.rfind("https://", 0) == 0 && row_button("##sauth", fmt(T("%s on GameBanana"), m.author.c_str()).c_str(), "OPEN")) open_url(m.author_url);
    section("FILES");
    StoreInstall in = store_install_state(); bool busy = in.stage == 1 || in.stage == 4;
    if (m.details <= 1) row_text("Files", "Loading...", C_DIM);
    else if (m.details == 3) { row_text("Files", fmt(T("Could not load this mod's details: %s"), T(m.error.c_str())).c_str(), C_WARN);
        if (row_button("##smretry", "Try again", "RETRY")) store_details(m.id); }
    const StoreLocal* loc = store_local(m.id);
    for (auto& f : m.files) {
        if (f.archived) continue;
        std::string head = fmt("%s   (%s, %s)", f.name.c_str(), size_text(f.size).c_str(), ymd(f.added).c_str());
        if (f.listed < 2) { row_text(head.c_str(), f.listed == 3 ? "Could not read what it holds" : "Reading what it holds...", C_DIM); continue; }
        if ((f.how != SH_ROMFS && f.how != SH_CODE) || !f.clean) { row_text(head.c_str(), store_why(f), C_DIM); continue; }
        int& var = g_store_var[f.id];
        if (f.variants.size() > 1) {
            std::vector<std::string> names; for (auto& x : f.variants) names.push_back(x.empty() ? T("(the main one)") : x.substr(x.find_last_of('/') + 1));
            if (var >= (int)names.size()) var = 0;
            row_choice(fmt("##sv%lld", f.id).c_str(), "Version to install", &var, names);
        }
        const char* verb = loc && loc->file == f.id ? "REINSTALL" : loc && f.added > loc->added ? "UPDATE" : "INSTALL";
        if (row_button(fmt("##si%lld", f.id).c_str(), fmt("%s:  %s", store_kind(f.kind), head.c_str()).c_str(), verb, !(loc && loc->file == f.id))) {
            if (busy) flash("Another mod is being installed: wait for it to finish");
            else { g_store_msg.erase(f.id); store_install(m.id, f.id, var); }
        }
        if (busy && in.file == f.id) progress_bar(in.pct, {ImGui::GetContentRegionAvail().x, S(34)}, in.pct >= 0 && in.pct < 1 ? fmt("%s  %d%%", T(in.what.c_str()), (int)(in.pct * 100)).c_str() : T(in.what.c_str()));
        auto mi = g_store_msg.find(f.id);
        if (mi != g_store_msg.end()) { if (!mi->second.empty() && mi->second[0] == '+') help_text(mi->second.c_str() + 1); else warn_text(mi->second.c_str()); }
        if (f.how == SH_CODE) help_text("A code mod (mod.json): if it holds program code you are asked first, with its program files named.");
        if (f.variants.size() > 1) help_text("This file holds several versions: pick one. Each version you install becomes its own mod.");
        if (!f.note.empty()) help_text(f.note.c_str());
    }
    if (!m.text.empty()) { section("DESCRIPTION"); std::string t = m.text; if (t.size() > 4000) { t.resize(4000); while (!t.empty() && ((unsigned char)t.back() & 0xC0) == 0x80) t.pop_back(); if (!t.empty() && (unsigned char)t.back() >= 0xC0) t.pop_back(); t += "..."; }
        help_text(t.c_str()); }
    if (!m.license.empty()) { section("LICENCE"); help_text(m.license.c_str()); }
}

// The Randovania section: its import result stays under the buttons (a long message; a flash goes by too fast)
#define RANDOVANIA_GUIDE_URL "https://github.com/yozander2009-stack/Metroid-Dread-Recomp/blob/main/docs/RANDOVANIA.md"
static std::string g_rando_msg; static bool g_rando_msg_err;
static void seed_import_done(bool ok, const std::string& err) {
    const std::string& s = randovania_last_import();
    if (!ok) { g_rando_msg = T(err); g_rando_msg_err = true; flash(err); return; }
    g_rando_msg = fmt(T("Seed \"%s\" is installed and turned on. Press PLAY and start a new file: the seed has its own save files."), s.c_str());
    g_rando_msg_err = false; flash(g_rando_msg);
}
static bool seed_import(bool zip, const std::string& path, std::string* err) {   // tests: the Randovania buttons, without the thread
    randovania_seeds_only(true);
    bool ok = zip ? mod_import_zip(path, err) : mod_import_folder(path, import_name(path), err);
    randovania_seeds_only(false);
    return ok;
}
// ---------------------------------------------------------------- suit colours (runtime suitcolor.c; MODS > SUIT COLOURS)
// [Graphics] suit_power / suit_varia / suit_gravity / suit_metroid: one colour per paint zone ("RRGGBB", "-" = the game's),
// made from the player's own suit textures when the game starts. The preview recolours the same texture with the same code
extern "C" {
int suit_count(void); const char* suit_key(int s); const char* suit_label(int s); int suit_zones(int s);
const char* suit_zone_name(int s, int z); const char* suit_file(int s, int i); void suit_zone_default(int s, int z, char out[8]);
unsigned char* suit_preview_rgba(const char* host, int s, const char* setting, int* w, int* h);
const char* suit_helmet_file(int s); int suit_helmet_follows(const char* setting, const char* const colours[3]);
}
// the textures a suit's colours go to: its own, then the cutscene helmet when it follows this suit
static std::vector<std::string> suit_files(int s) {
    std::vector<std::string> r; for (int i = 0; suit_file(s, i); i++) r.push_back(suit_file(s, i));
    if (suit_helmet_file(s)) r.push_back(suit_helmet_file(s));
    return r;
}
static int g_suit_sel, g_suit_prev_file;
// the presets: Main, Trim, Accent (suits with two zones use the first two)
static const struct { const char* name; const char* c[3]; } SUIT_PRESETS[] = {
    {"Crimson", {"B4161E", "2A2A30", "D8A21E"}}, {"Midnight", {"1E3278", "141822", "4AA0E6"}}, {"Emerald", {"1E9646", "1E2A24", "D2C83C"}},
    {"Arctic", {"D2DCE6", "3C78B4", "8CC8F0"}}, {"Gold", {"D8A41E", "8C1E1E", "F0DC64"}}, {"Shadow", {"3A3A44", "A01418", "8C8C96"}},
    {"Rose", {"DC5A8C", "5A2850", "F0B4C8"}}, {"Violet", {"7A3CC8", "28203C", "E05AD2"}},
};
static std::vector<std::string> suit_split(const std::string& v, int n) {
    std::vector<std::string> z(n, "-"); size_t i = 0; int k = 0;
    while (k < n && i < v.size()) {
        while (i < v.size() && (v[i] == ',' || v[i] == ' ')) i++;
        size_t e = i; while (e < v.size() && v[e] != ',' && v[e] != ' ') e++;
        if (e > i) { std::string t = v.substr(i, e - i); if (t[0] == '#') t.erase(0, 1);
            bool hex = t.size() == 6 && t.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos;
            z[k++] = hex ? t : "-"; }
        i = e; }
    return z;
}
static std::string suit_join(const std::vector<std::string>& z) {
    std::string s; bool any = false;
    for (size_t i = 0; i < z.size(); i++) { if (i) s += ","; s += z[i]; if (z[i] != "-") any = true; }
    return any ? s : "";
}
static void suit_set(int s, const std::string& v) {
    settings_cli_drop(suit_key(s)); g_ini.set("Graphics", suit_key(s), v); g_ini_dirty = true;
}
static void hex_hsv(const std::string& hx, float* h, float* sa, float* v) {
    unsigned c = (unsigned)strtoul(hx.c_str(), nullptr, 16); float r = (c >> 16 & 255) / 255.f, g = (c >> 8 & 255) / 255.f, b = (c & 255) / 255.f;
    float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b)), d = mx - mn;
    *v = mx; *sa = mx > 0 ? d / mx : 0;
    if (d <= 1e-6f) { *h = 0; return; }
    float x = mx == r ? (g - b) / d : mx == g ? 2 + (b - r) / d : 4 + (r - g) / d; x *= 60; if (x < 0) x += 360; *h = x;
}
static std::string hsv_hex(float h, float sa, float v) {
    h = fmodf(h, 360); if (h < 0) h += 360; h /= 60; int i = (int)h; float f = h - i, p = v * (1 - sa), q = v * (1 - sa * f), t = v * (1 - sa * (1 - f)), r, g, b;
    switch (i) { case 0: r = v; g = t; b = p; break; case 1: r = q; g = v; b = p; break; case 2: r = p; g = v; b = t; break;
        case 3: r = p; g = q; b = v; break; case 4: r = t; g = p; b = v; break; default: r = v; g = p; b = q; }
    return fmt("%02X%02X%02X", (int)(r * 255 + 0.5f), (int)(g * 255 + 0.5f), (int)(b * 255 + 0.5f));
}
static ImU32 hex_col(const std::string& hx) { unsigned c = (unsigned)strtoul(hx.c_str(), nullptr, 16); return IM_COL32(c >> 16 & 255, c >> 8 & 255, c & 255, 255); }
// the enabled mods that bring one of suit s's textures (their skin is used; the colours here are not)
static std::vector<std::string> suit_mods(int s) {
    std::vector<std::string> r;
    for (const Mod& m : g_mods) if (m.enabled) for (const std::string& f : suit_files(s)) {
        std::string p = join(join(join(mods_dir(), m.name), "romfs/textures/actors/characters"), f);
        if (file_exists(p)) { r.push_back(m.name); break; } }
    return r;
}
// the preview: the game's texture and the recoloured one side by side, made again shortly after the colours stop changing
static void suit_preview(int s) {
    static std::string shown, pending; static double changed;
    const std::vector<std::string> files = suit_files(s);
    std::vector<std::string> names; for (std::string f : files) { f = f.substr(f.rfind('/') + 1);
        names.push_back(f.find("morphball") != std::string::npos ? "Morph Ball" : f.find("head") != std::string::npos ? "Helmet"
                      : f.find("helmet") != std::string::npos ? "Cutscene helmet"
                      : f.find("hand") != std::string::npos ? "Hands" : f.find("cannon") != std::string::npos ? "Arm cannon" : "Body"); }
    if (g_suit_prev_file >= (int)names.size()) g_suit_prev_file = 0;
    row_choice("##suitpv", "Preview", &g_suit_prev_file, names);
    std::string host = join(join(P.data, "romfs/textures/actors/characters"), files[g_suit_prev_file]);
    std::string want = fmt("%d|%s|%s", s, host.c_str(), get(suit_key(s)).c_str());
    if (want != pending) { pending = want; changed = ImGui::GetTime(); }
    if (want != shown && ImGui::GetTime() - changed > 0.15) {
        shown = want;
        auto it = g_tex.find("suit:preview");
        if (it != g_tex.end()) {
#ifdef _WIN32
            if (it->second.id) ((ID3D11ShaderResourceView*)it->second.id)->Release();
#else
            if (it->second.id) { GLuint n = (GLuint)(intptr_t)it->second.id; glDeleteTextures(1, &n); }
#endif
            g_tex.erase(it); }
        int w0 = 0, h0 = 0, w1 = 0, h1 = 0;
        unsigned char* a = suit_preview_rgba(host.c_str(), s, "", &w0, &h0);
        unsigned char* b = suit_preview_rgba(host.c_str(), s, get(suit_key(s)).c_str(), &w1, &h1);
        if (a && b && w0 == w1 && h0 == h1) {
            std::vector<unsigned char> px((size_t)w0 * 2 * h0 * 4);
            for (int y = 0; y < h0; y++) { memcpy(&px[(size_t)y * w0 * 8], a + (size_t)y * w0 * 4, (size_t)w0 * 4);
                memcpy(&px[(size_t)y * w0 * 8 + (size_t)w0 * 4], b + (size_t)y * w0 * 4, (size_t)w0 * 4); }
            Tex t; t.id = tex_create(px.data(), w0 * 2, h0); t.w = w0 * 2; t.h = h0; g_tex["suit:preview"] = t; }
        free(a); free(b);
    }
    auto it = g_tex.find("suit:preview");
    if (it != g_tex.end() && it->second.id) image_row(it->second.id, it->second.w, it->second.h, S(300));
    else row_text("Preview", file_exists(host) ? "Making the preview..." : "The game's files are not installed yet", C_DIM);
    help_text("Left: the game's texture. Right: with these colours. This is the texture as it is laid out on the model; in the game it is on Samus. Lights and glowing parts stay as the game draws them.");
}
static void page_suit_colours() {
    page_title("SUIT COLOURS", "Recolour Samus's suits. Made from your own game files when the game starts: nothing is downloaded. Changes apply on the next game start.");
    if (row_button("##suitback", "Back to your mods", "BACK")) { store_leave(0); return; }
    std::vector<std::string> suits; for (int i = 0; i < suit_count(); i++) suits.push_back(suit_label(i));
    if (g_suit_sel >= suit_count()) g_suit_sel = 0;
    row_choice("##suitsel", "Suit", &g_suit_sel, suits);
    const int s = g_suit_sel, nz = suit_zones(s);
    std::vector<std::string> z = suit_split(get(suit_key(s)), nz);
    std::vector<std::string> mods = suit_mods(s);
    for (auto& m : mods) warn_text(fmt(T("The mod %s replaces this suit's textures: its own colours are used, not these. Turn it off under MODS to use these."), m.c_str()).c_str());
    std::vector<std::string> items{"GAME"}; int active = suit_join(z).empty() ? 0 : -1;
    for (size_t i = 0; i < sizeof SUIT_PRESETS / sizeof SUIT_PRESETS[0]; i++) {
        items.push_back(SUIT_PRESETS[i].name);
        std::vector<std::string> p(SUIT_PRESETS[i].c, SUIT_PRESETS[i].c + nz); if (suit_join(p) == suit_join(z)) active = (int)i + 1; }
    int pick = row_chips("##suitpre", "Preset", items, active);
    if (pick == 0) { suit_set(s, ""); z = suit_split("", nz); }
    else if (pick > 0) { std::vector<std::string> p(SUIT_PRESETS[pick - 1].c, SUIT_PRESETS[pick - 1].c + nz); suit_set(s, suit_join(p)); z = p; }
    bool ch = false;
    for (int k = 0; k < nz; k++) {
        char def[8]; suit_zone_default(s, k, def);
        bool game = z[k] == "-"; std::string cur = game ? std::string(def) : z[k];
        static const char* const ZONE[] = {"MAIN COLOUR", "TRIM COLOUR", "ACCENT COLOUR"};   // suitcolor.c: every suit's zones in this order
        section(ZONE[k < 3 ? k : 2]);
        row_status("Colour", game ? fmt(T("The game's (#%s)"), def).c_str() : fmt("#%s", cur.c_str()).c_str(), hex_col(cur));
        float h, sa, v; hex_hsv(cur, &h, &sa, &v); float H = roundf(h), Sa = roundf(sa * 100), V = roundf(v * 100);
        bool c1 = row_slider(fmt("##suith%d", k).c_str(), "Hue", &H, 0, 359, 1, fmt("%.0f\xC2\xB0", H).c_str());
        bool c2 = row_slider(fmt("##suits%d", k).c_str(), "Saturation", &Sa, 0, 100, 1, fmt("%.0f %%", Sa).c_str());
        bool c3 = row_slider(fmt("##suitv%d", k).c_str(), "Brightness", &V, 0, 100, 1, fmt("%.0f %%", V).c_str());
        if (c1 || c2 || c3) { z[k] = hsv_hex(H, Sa / 100, V / 100); ch = true; }
        if (!game && row_button(fmt("##suitr%d", k).c_str(), "Use the game's colour for this part", "RESET")) { z[k] = "-"; ch = true; }
    }
    if (ch) suit_set(s, suit_join(z));
    if (s < 3) {   // Power, Varia, Gravity share the close-up helmet
        static const char* const HK[] = {"auto", "power", "varia", "gravity"};
        std::vector<std::string> hl{"Automatic", "Power Suit", "Varia Suit", "Gravity Suit"};
        std::string hv = get("suit_helmet"); int hi = 0; for (int i = 0; i < 4; i++) if (hv == HK[i]) hi = i;
        section("CUTSCENES");
        if (row_choice("##suithelm", "Close-up helmet follows", &hi, hl)) {
            settings_cli_drop("suit_helmet"); g_ini.set("Graphics", "suit_helmet", HK[hi]); g_ini_dirty = true; }
        std::string c0 = get(suit_key(0)), c1 = get(suit_key(1)), c2 = get(suit_key(2));
        const char* const col[3] = {c0.c_str(), c1.c_str(), c2.c_str()};
        int f = suit_helmet_follows(HK[hi], col);
        help_text(f < 0 ? T("Cutscene close-ups show one helmet for all three suits. It keeps the game's colours now: the suit it follows has none.")
                        : fmt(T("Cutscene close-ups show one helmet for all three suits. It now uses the %s's colours."), T(suit_label(f))).c_str());
    }
    section("PREVIEW");
    suit_preview(s);
    help_text("Each suit's paint is split into parts by colour; greys, the dark undersuit and the lights keep the game's colours. "
              "Mod-store suit skins keep working: a mod that replaces a suit texture wins over these colours.");
}

static void page_mods() {
    if (g_store_view == 3) { page_suit_colours(); return; }
    if (g_store_view == 1) { store_open(); page_store_list(); return; }
    if (g_store_view == 2) { page_store_mod(); return; }
    if (!g_mod_page.empty()) { if (g_focus_first) g_mod_info.erase(g_mod_page); page_mod_options(); return; }
    page_title("MODS & TEXTURE PACKS", "Mods replace game files (RomFS): texture packs, models, text, sounds. Mods lower in the list win when two change the same file. "
               "Changes apply on the next game start.");
    if (g_focus_first && !import_busy()) mods_refresh();   // the page just opened (while a mod goes in: when it is in)
    section("GET MODS");
    if (row_button("##store", "Browse Metroid Dread mods on GameBanana", "BROWSE", true)) { g_store_local_stale = true; store_open(); store_leave(1); }
    help_text("Search the community's mods on gamebanana.com, read about them and install them here. The list loads from the internet when you open it.");
    const bool busy = import_busy(); ImGui::BeginDisabled(busy);   // one import at a time, and the list below is read again after it
    {   // Randovania: one seed at a time, applied when the game starts; each seed plays on its own saves (svc_fs.c).
        // Always shown, so a player who has no seed yet finds where one goes and what Randovania needs (docs/RANDOVANIA.md)
        std::vector<std::string> items{"Off"}; std::vector<int> at{-1}; int idx = 0;
        for (int i = 0; i < (int)g_mods.size(); i++) if (mod_is_seed(g_mods[i].name)) {
            items.push_back(g_mods[i].name); at.push_back(i); if (g_mods[i].enabled && !idx) idx = (int)at.size() - 1; }
        section("RANDOVANIA");
        if (items.size() > 1) {
            if (row_choice("##rando", "Seed", &idx, items)) { for (int k = 1; k < (int)at.size(); k++) g_mods[at[k]].enabled = k == idx; mods_write(g_mods); g_rando_msg.clear(); }
            help_text("One seed at a time, applied when the game starts; the in-game menu (Gameplay) can switch and restart. "
                      "Each seed keeps its own save files, apart from the normal game's. Off = the normal game.");
        }
        if (row_button("##raddf", "Add a seed: the folder you exported it to", "CHOOSE", items.size() == 1)) {
            std::string d = pick_folder(g_hwnd, T("Choose the folder Randovania exported the seed to"));
            if (!d.empty()) import_go(IM_SEED_FOLDER, d); }
        if (row_button("##raddz", "Add a seed from a .zip of that folder", "CHOOSE")) {
            std::string z = pick_file(g_hwnd, T("Choose a Randovania seed (.zip)"), L"Zip archive", L"*.zip");
            if (!z.empty()) import_go(IM_SEED_ZIP, z); }
        if (!g_rando_msg.empty()) { if (g_rando_msg_err) warn_text(g_rando_msg.c_str()); else help_text(g_rando_msg.c_str()); }
        const std::string romfs = join(P.data, "romfs");
        if (row_button("##rromfs", "Randovania's Input Path: your RomFS folder", "COPY")) {
            ImGui::SetClipboardText(romfs.c_str()); flash("RomFS path copied: paste it into Randovania's Input Path"); }
        help_text(fmt(T("Make a seed in Randovania (Metroid Dread), then Export Game: Input Path = %s, target Ryujinx or Atmosphere, "
                        "the Custom Path tab, and a new, empty folder. Add that folder here. Randovania only reads your RomFS."), romfs.c_str()).c_str());
        help_text("Auto-tracker and multiworld: in Randovania open the game connection, choose Dread, then Ryujinx. The game opens the "
                  "connection by itself while a seed exported with it plays; the in-game menu (Gameplay) shows whether Randovania is connected.");
        if (row_button("##rguide", "Step-by-step guide and troubleshooting", "OPEN")) open_url(RANDOVANIA_GUIDE_URL);
    }
    section("SUIT COLOURS");
    {   std::string on; for (int i = 0; i < suit_count(); i++) if (!get(suit_key(i)).empty()) { if (!on.empty()) on += ", "; on += T(suit_label(i)); }
        if (row_button("##suits", "Recolour Samus's suits (Power, Varia, Gravity, Metroid)", on.empty() ? "OPEN" : "CHANGED")) { store_leave(3); g_focus_first = true; }
        if (!on.empty()) help_text(fmt(T("Changed: %s"), on.c_str()).c_str()); }
    section("INSTALLED");
    if (g_mods.empty()) row_text("Mods", "None installed yet.", C_DIM);
    bool ch = false;
    for (int i = 0; i < (int)g_mods.size(); i++) {
        Mod& m = g_mods[i]; bool en = m.enabled;
        bool icons = icon_pack_family(m.name.c_str()) >= 0;
        if (icons) { row_text(m.name.c_str(), "Button icons: chosen under Controls", C_DIM); continue; }
        const ModInfo& mi = info_of(m.name);
        if (const LangTexts* x = lang_texts_of(lang_pack_named(m.name.c_str()))) {   // with a mod.json: its page too (options, updates)
            row_text(m.name.c_str(), x->mods, C_DIM);
            if (mi.manifest) { mod_update_rows(mi, i, false);
                if (row_button(fmt("##lmopt%d", i).c_str(), "Options, updates, what's new, about, report a bug", "OPEN")) { g_mod_page = m.name; g_focus_first = true; } }
            continue; }
        std::string label = mi.manifest ? fmt("%s %s   (%s)", mi.title.c_str(), mi.version.c_str(), m.name.c_str())
                          : mod_is_seed(m.name) ? fmt(T("%s   (Randovania seed)"), m.name.c_str())
                                        : fmt(T("%s   (%d files, %.1f MB)"), m.name.c_str(), m.files, m.bytes / 1048576.0);
        if (row_bool(fmt("##mod%d", i).c_str(), label.c_str(), &en)) { m.enabled = en; ch = true;
            if (en && mod_is_seed(m.name)) for (int k = 0; k < (int)g_mods.size(); k++) if (k != i && mod_is_seed(g_mods[k].name)) g_mods[k].enabled = false; }
        if (ImGui::IsItemFocused()) g_mod_sel = i;
        if (mi.manifest) mod_update_rows(mi, i, false);
    }
    if (g_mod_sel >= 0 && g_mod_sel < (int)g_mods.size()) {
        section(fmt(T("SELECTED: %s"), g_mods[g_mod_sel].name.c_str()).c_str());
        if (info_of(g_mods[g_mod_sel].name).manifest && row_button("##mopt", "Options, updates, what's new, about, report a bug", "OPEN", true)) {
            g_mod_page = g_mods[g_mod_sel].name; g_focus_first = true; }
        if (row_button("##mu", "Move up (lower priority)", "UP") && g_mod_sel > 0) { std::swap(g_mods[g_mod_sel], g_mods[g_mod_sel - 1]); g_mod_sel--; ch = true; }
        if (row_button("##md", "Move down (higher priority)", "DOWN") && g_mod_sel + 1 < (int)g_mods.size()) { std::swap(g_mods[g_mod_sel], g_mods[g_mod_sel + 1]); g_mod_sel++; ch = true; }
        if (row_button("##mr", "Remove (to the Recycle Bin)", "REMOVE")) {
            if (mod_remove(g_mods[g_mod_sel].name)) { g_mod_sel = -1; flash("Mod moved to the Recycle Bin"); } else flash("The mod could not be removed: close the game and any program that has its folder open, then try again.");
            g_mods = mods_list(); if (g_mod_sel >= (int)g_mods.size()) g_mod_sel = -1; }
    }
    if (ch) mods_write(g_mods);
    section("ADD");
    if (busy) row_text("Mods", "Importing...", C_CYAN);
    if (row_button("##az", "Add a .zip", "CHOOSE")) { std::string z = pick_file(g_hwnd, T("Choose a mod or texture pack (.zip)"), L"Zip archive", L"*.zip");
        if (!z.empty()) import_go(IM_ZIP, z); }
    if (row_button("##af", "Add a folder", "CHOOSE")) { std::string d = pick_folder(g_hwnd, T("Choose a mod folder (with romfs or mod.json inside)"));
        if (!d.empty()) import_go(IM_FOLDER, d); }
    ImGui::EndDisabled();
    if (row_button("##om", "Open the mods folder", "OPEN")) { make_dirs(mods_dir()); open_in_explorer(mods_dir()); }
    help_text("A mod is a folder with a 'romfs' inside, laid out like the game's own RomFS, or a code mod with a mod.json (its plugin and files go in whole; importing a newer version updates it). Atmosphere-style zips (atmosphere/contents/010093801237C000/romfs) are recognised.");
}

// every frame: the import buttons' work (import_go), its question asked on this thread, its result shown once
static void import_frame() {
    ImportState im = import_tick();
    if (im.stage == 1) flash(g_quit ? "Importing... This window closes when the mod is in." : im.kind == IM_ICONS ? "Downloading..." : "Importing...");
    if (im.stage != 2) return;
    g_mods = mods_list(); g_mod_info.clear();
    if (im.kind == IM_SEED_FOLDER || im.kind == IM_SEED_ZIP) seed_import_done(im.ok, im.error);
    else if (!im.ok) flash(im.error);
    else if (im.kind == IM_LANG) { if (const LangTexts* x = lang_texts_of(lang_pack_of(im.pack))) flash(x->done); }
    else if (im.kind == IM_ICONS) flash(fmt(T("%s icons installed"), ICON_PACKS[im.pack].label));
    else if (randovania_last_import().empty()) flash("Mod installed");
    else seed_import_done(true, im.error);
    if (g_play_after_import) { g_play_after_import = false; if (im.ok && !g_quit) play_or_rebuild(); }
}

static FILE* ufopen(const std::string& p, const char* m) {
#ifdef _WIN32
    return _wfopen(wide(p).c_str(), wide(m).c_str());
#else
    return fopen(p.c_str(), m);
#endif
}
/* A yuzu-family pipeline cache (vulkan.bin of Metroid Dread) copied to vulkan_native/import_cache.bin: Native Vulkan
   converts it into pipeline recipes at its next start (pipeline.c yz_import) and renames it .done. Only the 2021 format
   (cache version 5) is read so far; the shaders come from the player's own game files, the cache only names them */
static bool vk_cache_import(const std::string& src, std::string* msg) {
    FILE* f = ufopen(src, "rb");
    if (!f) { *msg = "Couldn't open that file"; return false; }
    unsigned char h[12] = {0};
    size_t got = fread(h, 1, sizeof h, f);
    unsigned ver = h[8] | h[9] << 8 | h[10] << 16 | (unsigned)h[11] << 24;
    if (got != sizeof h || memcmp(h, "yuzucach", 8)) { fclose(f); *msg = "That isn't a yuzu-style pipeline cache (vulkan.bin)"; return false; }
    if (ver != 5) { fclose(f); *msg = fmt(T("That cache is format %u: only format 5 (yuzu, 2021-2022) can be read so far"), ver); return false; }
    std::string dir = join(P.cache, "vulkan_native");
    make_dirs(dir);
    FILE* o = ufopen(join(dir, "import_cache.bin"), "wb");
    if (!o) { fclose(f); *msg = "Couldn't write to the vulkan_native folder"; return false; }
    fseek(f, 0, SEEK_SET);
    char buf[65536]; size_t n; bool ok = true;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) if (fwrite(buf, 1, n, o) != n) { ok = false; break; }
    fclose(f);
    if (fclose(o)) ok = false;
    *msg = ok ? "Cache imported: Native Vulkan builds its pipelines at the next start" : "Couldn't copy the cache";
    return ok;
}

static void page_advanced() {
    page_title("ADVANCED", "Shaders, CPU, memory, diagnostics and recommendations.");
    section("RECOMMENDED FOR THIS PC");
    {
        Rec r = recommend();
        row_text("Detected", hw_line().c_str());
        help_text((r.summary + T(r.renderer == "vulkan_native" ? " Also: docked, shaders saved as you play, 60 FPS loading screens."
                                                                : " Also: docked, shaders built before playing, 60 FPS loading screens.")).c_str());
        if (row_button("##rec", "Apply the recommended settings", "APPLY", true)) { apply_rec(r); flash("Recommended settings applied"); }
        if (!r.note.empty()) help_text(r.note.c_str());
    }
    bool gl = get("renderer") != "vulkan_native";   // rows that only OpenGL reads
    section("SHADERS"); if (gl) draw_opt("wait_for_shaders"); draw_opt("prebuild_shaders"); if (gl) draw_opt("low_priority_shader_compiler");
    help_text("Native Vulkan comes with the game's pipelines listed, and builds them in the background at start. "
              "You can add your own pipeline cache from yuzu (vulkan.bin in its shader folder for Metroid Dread): only "
              "the list is used, the shaders always come from your game files.");
    if (row_button("##vkimp", "Import a yuzu pipeline cache (vulkan.bin)", "CHOOSE")) {
        std::string f = pick_file(g_hwnd, T("Choose a yuzu pipeline cache (vulkan.bin)"), L"Pipeline cache", L"*.bin");
        if (!f.empty()) { std::string m; vk_cache_import(f, &m); flash(m); }
    }
    if (gl) { section("CPU"); draw_opt("sleep_waits"); draw_opt("texture_threads"); }
    section("MEMORY"); draw_opt("memory_gb");
#ifdef _WIN32   // the F7 recorder is Media Foundation
    section("RECORDING (F7)"); draw_opt("smooth_recording"); draw_opt("recording_fps");
#endif
    section("DIAGNOSTICS"); draw_opt("log"); draw_opt("diag"); draw_opt("profile");
    section("START-UP");
    draw_opt("continue");
    { bool v = getb("skip_launcher"); if (row_bool("##skip", "Start the game directly (skip this screen)", &v)) set("skip_launcher", v ? "1" : "0");
#ifdef _WIN32
      help_text("Hold Shift while starting the game, or press PLAY SCREEN in the in-game menu, to see this screen again."); }
#else
      help_text("Start the game with --launcher, or press PLAY SCREEN in the in-game menu, to see this screen again."); }
#endif
    section("FILES");
#ifdef _WIN32
    if (row_button("##ini", "Open the settings file in Notepad", "OPEN"))
#else
    if (row_button("##ini", "Open the settings file in a text editor", "OPEN"))
#endif
        { if (g_ini_dirty) { g_ini.save(); g_ini_dirty = false; } open_in_notepad(P.ini); }
    if (row_button("##slog", "Open the setup log", "OPEN")) open_in_notepad(join(P.logs, "setup.log"));
    if (row_button("##resetup", "Check game files and rebuild", "SETUP")) { g_base = get("setup_base"); g_update = get("setup_update"); g_verify = true; g_ss = SS_WELCOME; go(PG_SETUP); }
}

static void page_about() {
    page_title("CREDITS", "Metroid Dread recompiled for PC. Metroid Dread is \xC2\xA9 Nintendo; this program contains none of its files and needs your own copy.");
    struct C { const char* who; const char* what; } cs[] = {
        {"yozander2009-stack", "Project lead: this Metroid Dread PC version, its testing and its direction."},
        {"Claude (Anthropic)", "AI pair programmer: runtime fixes and performance work, this front end and in-game menu, setup, the Linux build, testing and documentation."},
        {"SwitchRecomp by MZ Labs", "The static recompiler and runtime this build is made from (Apache-2.0). \"SwitchRecomp by MZ Labs\" credit and NOTICE kept."},
        {"ScarletNX contributors", "Native Vulkan renderer: GPU front end, Maxwell to SPIR-V shader translation (GPL-3.0)."},
        {"Krydar, Nova77, xSeRosiSx", "Button-icon mods: Switch to XBOX Layout (Krydar), Switch to PS4 Layout (Nova77), Switch to PS5 Layout (xSeRosiSx), downloaded from gamebanana.com when you choose them."},
        {"Xelu's FREE Controller Prompts", "The PlayStation button art in those icon mods."},
        {"Smashicons - Flaticon", "The program icon: Metroid icon created by Smashicons, flaticon.com/free-icons/metroid (Flaticon licence)."},
        {"JumpmanClub Brasil", "Brazilian Portuguese fan translation (jumpmanclubbrasil.com.br), which you add under Display > Language: MrVtR (Vitor Ribeiro), translator, romhacker and proofreader; CaninosVermelhos (Philipe Rodrigues), Davi Prado and hhgo cb, translators; EsaanAlencar, proofreader."},
        {"Hesham", "Arabic fan translation (Metroid Dread - Arabic), which you add under Display > Language."},
        {"Open Dread Rando (Randovania)", "The 2.1.0 executable patch definitions Randovania seeds need, recompiled for this build (GPL-3.0; github.com/randovania/open-dread-rando)."},
        {"theboy181", "60 FPS cutscenes, 21:9 ultrawide and other Dread patches (github.com/theboy181/switch-ptchtxt-mods); 21:9 commissioned by Nikorasu081."},
        {"Dear ImGui by Omar Cornut", "This interface (MIT)."},
        {"SDL3 (Sam Lantinga and contributors)", "Controller support (zlib licence)."},
        {"RenHDrum by Three-Dola", "HD rumble on DualSense, Switch Pro and Switch 2 Pro Controllers, Xbox controllers and DualShock 4 (MIT or Apache-2.0; github.com/trzz1214/RenHDrum), with the Opus audio codec inside (BSD)."},
        {"libusb (Johannes Erdfelt, Daniel Drake, Peter Stuge and contributors)", "Switch 2 controllers over USB, through SDL3 (LGPL 2.1; source next to the game in licenses)."},
        {"zlib (Jean-loup Gailly, Mark Adler)", "Fast game-data decompression (zlib licence)."},
        {"AMD FidelityFX Super Resolution", "FSR 1 and the FSR 3 upscaler (MIT)."},
        {"libvpx (WebM project)", "VP9 video playback (BSD)."},
        {"volk (Arseny Kapoulkine)", "Loads the Vulkan driver for the Native Vulkan renderer (MIT)."},
        {"Vulkan Memory Allocator (AMD)", "Graphics memory for the Native Vulkan renderer (MIT)."},
        {"xxHash (Yann Collet)", "Fast hashing in the Native Vulkan renderer (BSD)."},
        {"FP16 (Marat Dukhan, Facebook)", "Half-precision numbers in the texture decoder (MIT)."},
        {"Intel XeGTAO, RenoDX, Ryujinx, texture2ddecoder by K0lb3, TweetNaCl", "Built in: ambient occlusion, HDR grading, the reverb, texture decoding (all MIT) and the signature check of updates (public domain)."},
        {"Clang / LLVM (llvm-mingw on Windows)", "The bundled compiler setup builds the game with (Apache-2.0 with LLVM exception)."},
        {"MinGW-w64, GNU C library, Python", "The C headers and libraries Clang builds with (on Windows and on Linux), and the Python that runs setup (ZPL, LGPL, PSF)."},
        {"Ryujinx and yuzu projects", "Public documentation of the Switch audio renderer and services, used as reference."},
    };
    for (auto& c : cs) { section(c.who); help_text(c.what); }
    section("LICENCES"); help_text("Full licence texts are in the licenses folder next to the game. The runtime is GPL-3.0 when built with the Native Vulkan renderer; its source is published with the release.");
    if (row_button("##lic", "Open the licenses folder", "OPEN")) open_in_explorer(join(P.exedir, "licenses"));
}

// a mod with program code that was copied in by hand, or whose program files changed: nothing of it runs without a yes
static void ask_answer(bool allow) {
    mods_code_answer(g_ask[0], allow); g_ask.erase(g_ask.begin()); g_focus_first = true; g_ask_t = -1; g_mods = mods_list(); g_mod_info.clear();
    if (!g_ask.empty()) return;
    if (g_ask_then == 2) g_play = true; else play_or_rebuild(false);
}
static void ask_screen(ImVec2 a, ImVec2 b) {
    ImGui::SetNextWindowPos(a); ImGui::SetNextWindowSize({b.x - a.x, b.y - a.y});
    ImGui::Begin("##ask", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
    float W = b.x - a.x, colw = std::min(S(1100), W - S(120)), x0 = a.x + (W - colw) / 2;
    logo(ImGui::GetWindowDrawList(), {x0, a.y + S(50)}, S(54), true);
    ImGui::SetCursorScreenPos({x0, a.y + S(230)});
    ImGui::BeginChild("##askb", {colw, b.y - a.y - S(250)}, 0, ImGuiWindowFlags_NoBackground);
    const ModCode& m = g_ask[0];
    page_title("A MOD WITH PROGRAM CODE", fmt(T(m.changed ? "The program code of \"%s\" has changed since you allowed it. It runs inside the game, with the same access to this PC as the game itself:"
                                                          : "\"%s\" contains program code that runs inside the game, with the same access to this PC as the game itself:"), m.title.c_str()).c_str());
    std::string l; for (size_t i = 0; i < m.files.size() && i < 8; i++) l += (i ? "\n" : "") + m.files[i];
    if (m.files.size() > 8) l += "\n" + fmt(T("and %d more"), (int)m.files.size() - 8);
    ImGui::PushTextWrapPos(0); ImGui::TextUnformatted(l.c_str()); ImGui::PopTextWrapPos();
    ImGui::Dummy({1, S(10)});
    help_text("The game can't check it for malware. Allow it only if you trust where it came from.");
    ImGui::Dummy({1, S(10)});
    if (g_ask_t < 0) { g_ask_t = ImGui::GetTime(); g_focus_first = true; }   // set again: rows after PLAY on its page took the focus in the frame of the press
    int r = 0;
    const bool lang = lang_pack_named(m.folder.c_str()) != nullptr;   // a fan translation: a no leaves its text on
    if (row_button("##askno", lang ? "Don't run it: the translation is used without it" : "Don't run it: the mod is turned off", "DON'T ALLOW")) r = 1;   // the focus starts here
    if (row_button("##askyes", "Run this mod's program code", "ALLOW", true)) r = 2;
    help_text(lang ? "Once allowed, you are asked again only if its program files change. After a no, add the translation again under Display > Language to be asked again."
        : "Once allowed, you are asked again only if its program files change. A mod that was turned off can be turned on again under MODS.");
    ImGui::EndChild(); ImGui::End();
    if (r && ImGui::GetTime() - g_ask_t >= 0.7) ask_answer(r == 2);   // a double click, or the press that hit PLAY, answers nothing the player has not seen
}

// ---------------------------------------------------------------- frame
static void sidebar(ImVec2 a, ImVec2 b) {
    ImGui::SetNextWindowPos(a); ImGui::SetNextWindowSize({b.x - a.x, b.y - a.y});
    ImGui::Begin("##side", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(a, b, IM_COL32(3, 6, 12, 200)); dl->AddLine({b.x - 1, a.y}, {b.x - 1, b.y}, C_LINE);
    logo(dl, {a.x + S(30), a.y + S(36)}, S(30), false);
    float y = a.y + S(160);
    // the page list above the two lines at the bottom: rows get a little closer on short windows (1280x720)
    float step = std::min(S(54), (b.y - S(60) - y) / (float)(PG_COUNT - PG_PLAY)), rh = step - S(2);
    for (int p = PG_PLAY; p < PG_COUNT; p++) {
        ImVec2 r0(a.x, y), r1(b.x, y + rh);
        ImGui::SetCursorScreenPos(r0); bool c = ui_button(fmt("##nav%d", p).c_str(), {b.x - a.x, rh}); bool h = ImGui::IsItemHovered();
        bool sel = g_page == p;
        if (sel) { dl->AddRectFilledMultiColor(r0, r1, IM_COL32(226, 30, 44, 70), IM_COL32(226, 30, 44, 0), IM_COL32(226, 30, 44, 0), IM_COL32(226, 30, 44, 70)); dl->AddRectFilled(r0, {r0.x + S(5), r1.y}, C_RED); }
        else if (h) dl->AddRectFilled(r0, r1, IM_COL32(64, 214, 255, 18));
        const char* pn = T(PAGE_NAMES[p]); float fs = ImGui::GetFontSize() * 0.95f, tw = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, pn).x;
        if (tw > b.x - a.x - S(48)) fs *= (b.x - a.x - S(48)) / tw;   // a long translation: smaller, not cut off
        dl->AddText(ImGui::GetFont(), fs, {a.x + S(34), y + (rh - fs) / 2}, sel ? IM_COL32(255, 255, 255, 255) : C_DIM, pn);
        if (c) go((Page)p);
        y += step;
    }
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.62f, {a.x + S(30), b.y - S(56)}, C_DIM, "SwitchRecomp by MZ Labs  \xC2\xB7  ImGui");
    dl->AddText(ImGui::GetFont(), ImGui::GetFontSize() * 0.62f, {a.x + S(30), b.y - S(36)}, C_DIM, T("Game version 2.1.0"));
    ImGui::End();
}

static void frame() {
    ImGuiIO& io = ImGui::GetIO(); float W = io.DisplaySize.x, H = io.DisplaySize.y;
    auto_pending();
    lang_set(get("ui_language").c_str(), get("language").c_str());   // changes at once with Display > Language / Menu language
    if (g_rebuild_on_start && g_page != PG_SETUP) { g_rebuild_on_start = false; g_auto_rebuild_tried = true; play_or_rebuild(); }
    update_auto();
    osk_frame_begin();
    import_frame();
    {   // the mod store's install (fe_store.cpp): a mod.json mod is put in here, on this thread (its question is a window); results shown once
        StoreInstall si = store_install_state();
        if (si.stage == 4) store_install_finish();
        else if (si.stage == 2 || si.stage == 3) {
            std::string msg = si.stage == 2 ? fmt(T("Installed as \"%s\" (Mods > Installed); it applies at the next game start"), si.folder.c_str()) : T(si.error);
            g_store_msg[si.file] = (si.stage == 2 ? "+" : "") + msg; g_flash = msg; g_flash_t = ImGui::GetTime();
            if (g_test) { const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;   // tests (SWR_FE_STORE_INSTALL)
                if (f) { fprintf(f, "store install %lld:%lld result=%s folder=%s error=%s\n", si.mod, si.file, si.stage == 2 ? "ok" : "failed", si.folder.c_str(), si.error.c_str()); fclose(f); } }
            store_install_ack(); g_mods = mods_list(); g_mod_info.clear(); g_store_local_stale = true;
        }
    }
    // small screens (720p, Steam Deck): the height term alone made the text tiny (#48); the pages scroll, so let the width decide
    float sc = std::max(std::min(0.85f, W / 1500.0f), std::max(0.55f, std::min(2.2f, std::min(H / 1080.0f, W / 1700.0f))));
    if (fabsf(sc - g_scale) > 0.01f) apply_style(sc);
    ImDrawList* bg = ImGui::GetBackgroundDrawList(); background(bg, {0, 0}, {W, H}, (float)ImGui::GetTime(), false);
    g_kb_drawn = false;
    if (!g_ask.empty() && !g_quit) ask_screen({0, 0}, {W, H - S(70)});
    else if (g_page == PG_SETUP) { if (g_page_changed) { g_focus_first = true; g_page_changed = false; } setup_screen({0, 0}, {W, H - S(70)}); }
    else {
        float sw = S(300);
        sidebar({0, 0}, {sw, H - S(70)});
        ImGui::SetNextWindowPos({sw, 0}); ImGui::SetNextWindowSize({W - sw, H - S(70)});
        ImGui::Begin("##content", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
        float cw = std::min(S(1150), W - sw - S(120));
        ImGui::SetCursorPos({S(60), S(40)});
        ImGui::BeginChild("##pg", {cw, H - S(70) - S(60)}, 0, ImGuiWindowFlags_NoBackground);
        if (g_page_changed) { ImGui::SetScrollY(0); g_focus_first = true; g_page_changed = false; }
        if (g_test && getenv("SWR_FE_SCROLL")) ImGui::SetScrollY(S((float)atof(getenv("SWR_FE_SCROLL"))));   // screenshots of lower rows
        switch (g_page) {
        case PG_PLAY: page_play(); break; case PG_DISPLAY: page_display(); break; case PG_GRAPHICS: page_graphics(); break;
        case PG_GAMEPLAY: page_gameplay(); break; case PG_AUDIO: page_audio(); break; case PG_CONTROLS: page_controls(); break;
        case PG_MODS: page_mods(); break; case PG_CHEATS: page_cheats(); break; case PG_ACH: page_achievements(); break; case PG_ADVANCED: page_advanced(); break;
        case PG_ABOUT: page_about(); break; default: break;
        }
        ImGui::EndChild();
        ImGui::End();
    }
    if (!g_kb_drawn) g_kb_capture = -1;   // another page: the keyboard is not waiting any more
    // footer: prompts and messages
    ImGui::SetNextWindowPos({0, H - S(70)}); ImGui::SetNextWindowSize({W, S(70)});
    ImGui::Begin("##foot", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing);
    ImDrawList* dl = ImGui::GetWindowDrawList(); dl->AddRectFilled({0, H - S(70)}, {W, H}, IM_COL32(2, 4, 9, 230)); dl->AddLine({0, H - S(70)}, {W, H - S(70)}, C_LINE);
    // a message goes right of the key hints; one that has no room there takes their place for its 6 seconds. hints_w: as last drawn
    const bool msg = !g_flash.empty() && ImGui::GetTime() - g_flash_t < 6; static float hints_w;
    ImVec2 ts = msg ? ImGui::CalcTextSize(g_flash.c_str()) : ImVec2(0, 0);
    const bool hints = !msg || ts.x <= W - S(30) * 3 - hints_w;
    float x = S(30);
    if (hints && g_nav.any_pad && g_nav.enabled) {
        PromptStyle st = fe_style(g_pad.name);
        std::vector<std::pair<int, const char*>> it = {{g_nav.bind[NAV_CONFIRM], "Select"}, {g_nav.bind[NAV_BACK], "Back"}, {12, "Change"}};
        if (g_page != PG_SETUP && g_ask.empty()) {
            it.push_back({g_nav.bind[NAV_PREV], ""}); it.push_back({g_nav.bind[NAV_NEXT], "Page"});
            bool zl = true, zr = true; for (int i = 0; i < NAV_COUNT; i++) { if (g_nav.bind[i] == 8) zl = false; if (g_nav.bind[i] == 9) zr = false; }
            if (zl && zr) { it.push_back({8, ""}); it.push_back({9, "Scroll"}); }
            it.push_back({g_nav.bind[NAV_PLAY], "Play"}); }
        hints_w = prompt_bar(it, st, {x, H - S(48)});
    } else if (hints) { const char* k = T("Arrows: move   Enter: select   Left / Right: change   Esc: back   F11: fullscreen");
        dl->AddText({x, H - S(46)}, C_DIM, k); hints_w = ImGui::CalcTextSize(k).x; }
    if (msg) {   // wider than the window (a long path, a translation): smaller, then on two lines
        const float room = W - S(60), k = ts.x > room ? std::max(0.7f, room / ts.x) : 1.0f; float fs = ImGui::GetFontSize() * k;
        if (ts.x * k <= room) dl->AddText(ImGui::GetFont(), fs, {W - S(30) - ts.x * k, H - S(46) + ts.y * (1 - k) / 2}, C_CYAN, g_flash.c_str());
        else { float h = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, room, g_flash.c_str()).y; if (h > S(66)) { fs *= S(66) / h; h = S(66); }
            dl->AddText(ImGui::GetFont(), fs, {S(30), H - S(35) - h / 2}, C_CYAN, g_flash.c_str(), nullptr, room); }
    }
    ImGui::End();
    static const bool osk_tested = g_test && getenv("SWR_FE_OSK_TEST");   // osk_test draws its own
    if (!osk_tested) osk_draw(W, H, [](ImVec2 pos) {
        std::vector<std::pair<int, const char*>> pr = {{g_nav.bind[NAV_CONFIRM], "Type"}, {3, "Delete"}, {2, "Space"}, {g_nav.bind[NAV_PREV], ""}, {g_nav.bind[NAV_NEXT], "Cursor"}, {8, "Shift"}, {9, "Symbols"}, {g_nav.bind[NAV_PLAY], "Done"}, {g_nav.bind[NAV_BACK], "Leave"}};
        if (osk_pad_last()) prompt_bar(pr, fe_style(g_pad.name), pos, ImGui::GetForegroundDrawList());
        else ImGui::GetForegroundDrawList()->AddText(pos, C_DIM, T("Type on the keyboard.   Left / Right: cursor   Enter: done   Esc: close   Mouse: click a key")); });
}

static void handle_nav() {
    ImGuiIO& io = ImGui::GetIO();
    double now = ImGui::GetTime();
    int api = get("controller_api") == "sdl" ? 1 : get("controller_api") == "xinput" ? 2 : 0;
#ifdef _WIN32
    bool fg = GetForegroundWindow() == g_hwnd;
#else
    bool fg = g_focused;
#endif
    g_pad = pads_read(api, atoi(get("controller_index").c_str()));
    unsigned long long phys = (fg ? g_pad.phys : 0) | test_input();
    // Controls > Game buttons is waiting for a controller button (#129): the first new press binds it, and the menu
    // sees no controller input until every button is let go again
    bool capturing = g_pad_capture >= 0;
    if (capturing) {
        unsigned long long cur = phys & 0xFFFF, nw = cur & ~g_pad_capture_prev; g_pad_capture_prev = cur;
        if (nw) { int q = 0; while (!(nw >> q & 1)) q++; pad_assign(g_pad_capture, q); g_pad_capture = -1; g_pad_release_wait = true; }
        else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || now - g_pad_capture_t > 10) { g_pad_capture = -1; flash("Not changed"); }
    }
    if (g_pad_release_wait) { if (phys & 0xFFFF) capturing = true; else g_pad_release_wait = false; }
    if (capturing) phys &= ~0xFFFFull;
    if (g_test && test_input()) g_pad.name = g_pad.name.empty() ? "Test pad" : g_pad.name;
    if (g_nav.reset_hold(now, phys)) { set("launcher_bindings", bindings_to_string(g_nav.bind)); set("launcher_nav", "1"); flash("Menu buttons reset to the defaults"); }
    if (game_layout()) nav_game_layout(g_nav.bind, get("menu_buttons") == "swap", menu_pad_map().c_str());   // confirm / back: the game's, as in the in-game menu
    g_nav.update(phys, fg ? g_pad.lx : 0, fg ? g_pad.ly : 0, now);
    g_rs_ry = fg && g_nav.enabled ? g_pad.ry : 0;
    g_nav.feed_imgui(io);
    g_row.pad_left = g_nav.left || ImGui::IsKeyPressed(ImGuiKey_LeftArrow);
    g_row.pad_right = g_nav.right || ImGui::IsKeyPressed(ImGuiKey_RightArrow);
    g_row.confirm = g_nav.act[NAV_CONFIRM] && !capturing;
    g_row.accel = (g_nav.left || g_nav.right) ? nav_accel(g_nav.rep) : 1;
    // the on-screen keyboard (osk.cpp; the mod store's search with a controller) takes the controller and the keyboard while open
    static unsigned long long face_prev; unsigned long long face_new = phys & ~face_prev; face_prev = phys;
    osk_input_was_pad(g_nav.any_pad);
    if (osk_open()) {
        osk_nav(g_nav.up, g_nav.down, g_nav.left, g_nav.right, g_nav.act, g_nav.page, (int)(face_new >> 3 & 1) | (int)(face_new >> 2 & 1) << 1);
        for (ImGuiKey k : {ImGuiKey_Enter, ImGuiKey_KeypadEnter, ImGuiKey_Escape, ImGuiKey_Backspace, ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_LeftArrow,
                           ImGuiKey_RightArrow, ImGuiKey_Home, ImGuiKey_End, ImGuiKey_Delete}) if (ImGui::IsKeyPressed(k)) osk_key(k);
        for (int i = 0; i < io.InputQueueCharacters.Size; i++) osk_char(io.InputQueueCharacters[i]);
        io.InputQueueCharacters.resize(0);
        osk_mouse(io.MousePos.x, io.MousePos.y, -1, 0); if (ImGui::IsMouseClicked(0)) osk_mouse(io.MousePos.x, io.MousePos.y, 0, 1);
        g_row = RowCtx(); g_nav.up = g_nav.down = g_nav.left = g_nav.right = false; g_nav.page = 0;
        for (int i = 0; i < NAV_COUNT; i++) g_nav.act[i] = false;
        return;
    }
    bool typing = io.WantTextInput;   // a text field has the keyboard: Esc / Page Up / Page Down are its
    bool back = !capturing && (g_nav.act[NAV_BACK] || (!typing && ImGui::IsKeyPressed(ImGuiKey_Escape)));
    if (!g_ask.empty()) { if (back) { g_ask.clear(); g_page_changed = true; } }   // back: not answered, the game doesn't start
    else if (g_page != PG_SETUP) {
        if (g_nav.act[NAV_PREV] || (!typing && ImGui::IsKeyPressed(ImGuiKey_PageUp))) go((Page)(g_page <= PG_PLAY ? PG_ABOUT : g_page - 1));
        if (g_nav.act[NAV_NEXT] || (!typing && ImGui::IsKeyPressed(ImGuiKey_PageDown))) go((Page)(g_page >= PG_ABOUT ? PG_PLAY : g_page + 1));
        if (back && g_page == PG_MODS && g_store_view) { g_store_view = g_store_view == 2 ? 1 : 0; g_page_changed = true; }   // the store: a mod, the list, your mods; suit colours
        else if (back && g_page == PG_MODS && !g_mod_page.empty()) { g_mod_page.clear(); g_focus_first = true; }   // a mod's page: back to the list
        else if (back && g_page != PG_PLAY) go(PG_PLAY);
        if (g_nav.act[NAV_PLAY]) { if (g_page == PG_PLAY) { GameCheck c = check_installed(); if (c.code_ok && c.data_ok) play_or_rebuild(); } else go(PG_PLAY); }
    } else if (back && g_ss == SS_FAILED) { g_ss = SS_WELCOME; g_page_changed = true; }
    if (ImGui::IsKeyPressed(ImGuiKey_F11)) { bool fs = !backend_is_fullscreen(); backend_fe_fullscreen(fs); set("fullscreen", fs ? "1" : "0"); }
}

// tests (SWR_FE_OSK_TEST=text|number|hostport): the in-game menu's on-screen keyboard (osk.cpp) over this screen, for
// screenshots; SWR_FE_OSK_MOVES="frame:dir,..." (u d l r a = confirm) drives it like a controller
static void osk_test() {
    { static const char* ht = g_test ? getenv("SWR_FE_HOLD_TEST") : nullptr;   // a hold prompt (ov.cpp), ring at that fraction
      if (ht) { ImGuiIO& io = ImGui::GetIO(); ov_hold_test_draw(io.DisplaySize.x, io.DisplaySize.y, "Anarqz wants to play as Blue. Hold {button} to accept", 11, (float)atof(ht)); } }
    static const char* ot = g_test ? getenv("SWR_FE_OSK_TEST") : nullptr; if (!ot) return;
    static char buf[64]; static bool init;
    int filt = !strcmp(ot, "number") ? SWR_INPUT_NUMBER : !strcmp(ot, "hostport") ? SWR_INPUT_HOSTPORT : SWR_INPUT_ANY;
    if (!init) { init = true; strcpy(buf, filt == SWR_INPUT_NUMBER ? "25565" : filt == SWR_INPUT_HOSTPORT ? "192.168.0.10:" : "Samus"); }
    osk_input_was_pad(true); osk_frame_begin();
    bool mv[5] = {}; const char* s = getenv("SWR_FE_OSK_MOVES");
    for (const char* p = s ? s : ""; *p;) { char* e; long fr = strtol(p, &e, 10); if (*e != ':') break; char d = e[1]; if (fr == g_frame_no) { const char* k = strchr("udlra", d); if (k) mv[k - "udlra"] = true; } p = e + 2; if (*p == ',') p++; }
    bool act[NAV_COUNT] = {}; act[NAV_CONFIRM] = mv[4];
    osk_nav(mv[0], mv[1], mv[2], mv[3], act, 0, 0);
    ImGui::SetNextWindowPos({0, 0}); ImGui::Begin("##osktestw", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoSavedSettings);
    ImGui::InvisibleButton("##osktest", {1, 1});
    osk_field(filt == SWR_INPUT_NUMBER ? "Port" : filt == SWR_INPUT_HOSTPORT ? "Server address (ip:port)" : "Player name", buf, filt == SWR_INPUT_ANY ? 24 : 40, filt, g_frame_no == 3, false);
    ImGui::End();
    ImGuiIO& io = ImGui::GetIO();
    osk_draw(io.DisplaySize.x, io.DisplaySize.y, [](ImVec2 pos) {
        std::vector<std::pair<int, const char*>> pr = {{g_nav.bind[NAV_CONFIRM], "Type"}, {3, "Delete"}, {2, "Space"}, {g_nav.bind[NAV_PREV], ""}, {g_nav.bind[NAV_NEXT], "Cursor"}, {8, "Shift"}, {9, "Symbols"}, {g_nav.bind[NAV_PLAY], "Done"}, {g_nav.bind[NAV_BACK], "Leave"}};
        prompt_bar(pr, fe_style(g_pad.name), pos, ImGui::GetForegroundDrawList()); });
}// ---------------------------------------------------------------- RecompLauncher (recomplauncher.com, recomplauncher.json)
// Started from it (RECOMPLAUNCHER=1): the player already pressed Play there, so a set-up game starts at once instead of
// showing our Play screen. Setup, a pending rebuild or an installed update still show their page. Big Picture mode
// (RECOMPLAUNCHER_MODE=bigpicture) starts full screen.
static void launcher_tick() {
    static const char* rl = getenv("RECOMPLAUNCHER"); static bool done;
    if (!rl || strcmp(rl, "1") || done || g_frame_no < 3) return;
    done = true;
    const char* mode = getenv("RECOMPLAUNCHER_MODE");
    if (mode && !strcmp(mode, "bigpicture") && !getb("fullscreen")) { set("fullscreen", "1"); backend_fe_fullscreen(1); }
    // a rebuild the front end started by itself before this (new game patches, a code mod's hooks): the game after it,
    // as PLAY does, instead of coming back to the Play screen (or the Mods page) and waiting for another click
    if (g_page == PG_SETUP && g_ss == SS_RUNNING && g_auto_continue && !g_restart_after_setup) { g_auto_continue = false; g_play_after_setup = true; return; }
    if (g_page != PG_PLAY) return;
    UpStage st = update_state().stage; if (st == UP_INSTALLED) return;
    GameCheck c = check_installed(); if (c.code_ok && c.data_ok) play_or_rebuild();
}

// ---------------------------------------------------------------- test hooks (SWR_FE_TEST=1 only; inert otherwise)
// SWR_FE_INPUT="FRAME:HEXBUTTONS,..." physical pad buttons from that front-end frame on (held until the next entry)
// SWR_FE_SHOTS="FRAME,..." + SWR_FE_SHOT_PREFIX=path: the window as PPM at those frames
// SWR_FE_AUTOSETUP="base|update": start setup at once; SWR_FE_PLAY_FRAME=N: press Play at frame N (also right after a
// finished setup); SWR_FE_EXIT_FRAME=N: quit; SWR_FE_RESULT=path: a line per second (frame, page, setup state, percent)
static unsigned long long test_input() {
    static const char* s = getenv("SWR_FE_INPUT"); if (!s) return 0;
    unsigned long long v = 0; const char* p = s;
    while (*p) { char* e; long f = strtol(p, &e, 10); if (*e != ':') break; unsigned long long b = strtoull(e + 1, &e, 16); if (f > g_frame_no) break; v = b; p = *e == ',' ? e + 1 : e; }
    return v;
}
static int g_shot_at = -1;   // a frame a test hook picked (SWR_FE_AUTOUPDATE=play): shot as well, with SWR_FE_SHOT_PREFIX
static void test_shot() {
    static const char* s = getenv("SWR_FE_SHOTS"); static const char* pre = getenv("SWR_FE_SHOT_PREFIX"); if (!pre) return;
    bool want = g_frame_no == g_shot_at; for (const char* p = s ? s : ""; *p;) { char* e; long f = strtol(p, &e, 10); if (f == g_frame_no) want = true; if (e == p) break; p = *e == ',' ? e + 1 : e; }
    if (!want) return;
#ifdef _WIN32
    ID3D11Texture2D* bb; g_sc->GetBuffer(0, IID_PPV_ARGS(&bb)); D3D11_TEXTURE2D_DESC d; bb->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
    ID3D11Texture2D* st; if (FAILED(g_dev->CreateTexture2D(&d, nullptr, &st))) { bb->Release(); return; }
    g_ctx->CopyResource(st, bb); D3D11_MAPPED_SUBRESOURCE m;
    if (SUCCEEDED(g_ctx->Map(st, 0, D3D11_MAP_READ, 0, &m))) {
        std::string path = fmt("%s-f%d.ppm", pre, g_frame_no); FILE* f = fopen(path.c_str(), "wb");
        if (f) { fprintf(f, "P6\n%u %u\n255\n", d.Width, d.Height);
            for (UINT y = 0; y < d.Height; y++) { const unsigned char* r = (const unsigned char*)m.pData + y * m.RowPitch; for (UINT x = 0; x < d.Width; x++) fwrite(r + x * 4, 1, 3, f); }
            fclose(f); }
        g_ctx->Unmap(st, 0);
    }
    st->Release(); bb->Release();
#else   // the back buffer of the front end's window, bottom row first in GL
    GLint vp[4]; glGetIntegerv(GL_VIEWPORT, vp); int w = vp[2], h = vp[3]; std::vector<unsigned char> px((size_t)w * h * 3);
    glPixelStorei(GL_PACK_ALIGNMENT, 1); glReadBuffer(GL_BACK); glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px.data());
    std::string path = fmt("%s-f%d.ppm", pre, g_frame_no); FILE* f = fopen(path.c_str(), "wb");
    if (f) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = h - 1; y >= 0; y--) fwrite(&px[(size_t)y * w * 3], 1, (size_t)w * 3, f); fclose(f); }
#endif
}
static void test_tick() {
    if (!g_test) return;
    static int autostarted; static const char* as = getenv("SWR_FE_AUTOSETUP");
    if (as && !autostarted && g_page == PG_SETUP && g_ss == SS_WELCOME) { autostarted = 1;
#ifdef _WIN32
        const wchar_t* wv = _wgetenv(L"SWR_FE_AUTOSETUP"); std::string v = wv ? utf8(wv) : as; size_t bar = v.find('|');   // UTF-8 like the folder picker
#else
        std::string v = as; size_t bar = v.find('|');
#endif
 g_base = v.substr(0, bar); g_update = bar == std::string::npos ? "" : v.substr(bar + 1);
        g_job = SetupJob(); g_job.base = g_base; g_job.update = g_update; g_job.t0 = ImGui::GetTime(); g_ss = setup_start(g_job) ? SS_RUNNING : SS_FAILED; }
    static const char* pf = getenv("SWR_FE_PLAY_FRAME"); static const char* ef = getenv("SWR_FE_EXIT_FRAME");
    if (pf && g_frame_no >= atoi(pf) && g_page != PG_SETUP) g_play = true;
    if (pf && g_ss == SS_DONE) { g_ini.load(P.ini); g_page = PG_PLAY; g_play = true; }
    if (as && g_ss == SS_FAILED && !g_job.running && getenv("SWR_FE_QUIT_ON_FAIL")) g_quit = true;
    if (ef && g_frame_no >= atoi(ef)) g_quit = true;
#ifndef _WIN32
    // SWR_FE_MOVE_TO=folder: at frame 30, the game folder is moved there as with MOVE, without the questions; the check's
    // answer into SWR_FE_RESULT ("move check ...")
    if (const char* mt = getenv("SWR_FE_MOVE_TO")) { static bool moved; if (!moved && g_frame_no >= 30 && !g_job.running && (g_page != PG_SETUP || g_ss == SS_WELCOME)) { moved = true;
        MoveCheck c = install_move_check(mt); const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "move check available=%d mode=%s dest=%s bytes=%lld free=%lld error=%s\n", (int)install_move_available(), c.mode.c_str(), c.dest.c_str(), c.bytes, c.free, c.error.c_str()); fclose(f); }
        if (c.error.empty() && install_move_available()) move_to(mt, g_page, false); } }
#endif
    // the mod store. SWR_FE_STORE=1: MODS > GET MODS open (SWR_FE_STORE_MOD=id: that mod's page) for screenshots.
    // SWR_FE_STORE_INSTALL="mod:file[:version],...": presses INSTALL on each once its contents are known, one after
    // another; each result into SWR_FE_RESULT ("store install ..."); then quits (SWR_STORE_API etc.: a local server)
    if (getenv("SWR_FE_STORE") || getenv("SWR_FE_STORE_INSTALL")) {
        static bool opened, mod_open; if (!opened && g_page != PG_SETUP && g_frame_no >= 5) { opened = true; go(PG_MODS); store_open(); g_store_view = 1; g_page_changed = true; }
        const char* sm = getenv("SWR_FE_STORE_MOD");   // once the list is in
        if (opened && sm && !mod_open && store_state().stage == 2) { mod_open = true; g_store_sel = atoll(sm); store_details(g_store_sel); g_store_view = 2; g_page_changed = true; }
    }
    if (const char* si = getenv("SWR_FE_STORE_INSTALL")) {
        static std::vector<std::string> todo; static bool parsed; static int waiting = -1; static int asked_frame;
        if (!parsed) { parsed = true; std::string s = si; size_t i = 0; while (i <= s.size()) { size_t e = s.find(',', i); if (e == std::string::npos) e = s.size(); if (e > i) todo.push_back(s.substr(i, e - i)); i = e + 1; } }
        StoreInstall in = store_install_state();
        if (waiting >= 0 && in.stage == 0) waiting = -1;   // its result was shown (frame() acknowledged it) and written below
        if (waiting < 0 && !todo.empty() && store_state().stage == 2 && in.stage == 0) {
            long long mod = atoll(todo[0].c_str()), file = 0; int var = 0; size_t c = todo[0].find(':');
            if (c != std::string::npos) { file = atoll(todo[0].c_str() + c + 1); size_t c2 = todo[0].find(':', c + 1); if (c2 != std::string::npos) var = atoi(todo[0].c_str() + c2 + 1); }
            bool known = false;
            for (auto& m : store_state().mods) if (m.id == mod) { if (m.details == 0) store_details(mod); for (auto& f : m.files) if (f.id == file && f.listed >= 2) known = true; }
            if (!asked_frame) { asked_frame = g_frame_no; store_details(mod); }
            if (known) { store_install(mod, file, var); waiting = 0; asked_frame = 0; todo.erase(todo.begin()); }
            else if (g_frame_no - asked_frame > 3600) { const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
                if (f) { fprintf(f, "store install %lld:%lld result=timeout (its contents never became known)\n", mod, file); fclose(f); } todo.erase(todo.begin()); asked_frame = 0; }
        }
        if (waiting < 0 && todo.empty() && in.stage == 0) g_quit = true;   // the results: written by frame() as it shows them
    }
    if (getenv("SWR_FE_AUTOSET") && g_frame_no == 30) {   // presses AUTO-SET, writes what was detected and picked, then quits
        Rec r = recommend(); apply_rec(r); g_ini.save(); g_ini_dirty = false;
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "autoset tier=%s detected=%s | picked=%s | note=%s\n", g_hw.tier.c_str(), hw_line().c_str(), r.summary.c_str(), r.note.c_str()); fclose(f); }
        g_quit = true;
    }
    if (getenv("SWR_FE_REPORT") && g_frame_no == 30) {   // presses REPORT, writes the zip and the page it would open, then quits
        report_problem(); const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "report msg=%s url=%s\n", g_flash.c_str(), g_report_url.c_str()); fclose(f); }
        g_quit = true;
    }
    if (const char* v = getenv("SWR_FE_BACKUPS")) if (g_frame_no == 5 && g_page != PG_SETUP) {   // the list open; =2: with the question for the newest one (screenshots, the ID sweep)
        go(PG_PLAY); g_bk = backups_list(); g_bk_open = true; g_bk_show = 20; if (atoi(v) == 2 && !g_bk.empty()) { g_bk_ask = g_bk[0].path; g_bk_focus = 1; } else g_bk_focus = 3; }
    if (getenv("SWR_FE_RESTORE") && g_frame_no == 30) {   // restores that backup (=newest: the list's first) as the button does, writes the list and the result, quits
        std::string w = getenv("SWR_FE_RESTORE"); std::vector<SaveBackup> v = backups_list(); SaveBackup b; b.path = b.name = w; if (w == "newest" && !v.empty()) b = v[0];
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr; bool ok = restore_now(b);
        if (f) { for (auto& e : v) fprintf(f, "backup %s bytes=%lld\n", e.name.c_str(), e.bytes); fprintf(f, "restore ok=%d msg=%s\n", ok, g_bk_msg.c_str()); fclose(f); }
        g_quit = true;
    }
    if (getenv("SWR_FE_STEAM") && g_frame_no == 30) {   // presses Add to Steam (with SWR_STEAM_VDF on Linux: only that file), writes the result, quits
        std::string m; int r = steam_add_shortcut(P.exe, P.exedir, m);
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "steam r=%d msg=%s\n", r, m.c_str()); fclose(f); }
        g_quit = true;
    }
    if (getenv("SWR_FE_MOD_IMPORT") && g_frame_no == 30) {   // Mods page ADD: a folder (named as the button names it) or a
        // .zip, writes the result and each mod (name, on/off, seed), quits
        std::string p = getenv("SWR_FE_MOD_IMPORT"), err; bool ok;
        // SWR_FE_SEED_ONLY=1: as the RANDOVANIA section's buttons do (seeds only, their message)
        bool zip = p.size() > 4 && (p.compare(p.size() - 4, 4, ".zip") == 0 || p.compare(p.size() - 4, 4, ".ZIP") == 0);
        if (getenv("SWR_FE_SEED_ONLY")) { ok = seed_import(zip, p, &err); seed_import_done(ok, err); }
        else ok = zip ? mod_import_zip(p, &err) : mod_import_folder(p, import_name(p), &err);
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) {
            fprintf(f, "mod_import ok=%d err=%s seed=%s msg=%s\n", ok, err.c_str(), randovania_last_import().c_str(), g_rando_msg.c_str());
            for (auto& m : mods_list()) fprintf(f, "mod %s on=%d seed=%d\n", m.name.c_str(), m.enabled, mod_is_seed(m.name));
            fclose(f);
        }
        g_quit = true;
    }
    if (getenv("SWR_FE_MOD_LIST") && g_frame_no == 30) {   // the Mods page's list as it reads it (older seeds get their marker), quits
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { for (auto& m : mods_list()) fprintf(f, "mod %s on=%d seed=%d\n", m.name.c_str(), m.enabled, mod_is_seed(m.name)); fclose(f); }
        g_quit = true;
    }
    if (getenv("SWR_FE_PT_IMPORT") && g_frame_no == 30) {   // installs the chosen language's fan translation from that path, writes the result, quits
        int lang = atoi(get("language").c_str()); if (!lang_pack_of(lang)) lang = 9;
        std::string err; bool ok = lang_pack_import(lang, getenv("SWR_FE_PT_IMPORT"), &err);
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "%s ok=%d installed=%d err=%s\n", lang == 9 ? "pt_import" : "lang_import", ok, lang_pack_installed(lang), err.c_str()); fclose(f); }
        g_quit = true;
    }
    if (getenv("SWR_FE_ICON_GET") && g_frame_no == 30) {   // Controls > Button icons GET of pack 0..2 (-1: none); writes what is installed, quits
        int i = atoi(getenv("SWR_FE_ICON_GET")); std::string err; bool ok = i >= 0 && i < 3 && icon_pack_get(i, &err);
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "icon_get %d ok=%d err=%s installed=%d%d%d\n", i, ok, err.c_str(), icon_pack_installed(0), icon_pack_installed(1), icon_pack_installed(2)); fclose(f); }
        g_quit = true;
    }
    if ((getenv("SWR_FE_CHEAT_IMPORT") || getenv("SWR_FE_CHEAT_ON")) && g_frame_no == 30) {   // Cheats page: imports a file or folder as
        // the buttons do, switches the named ones on ("a|b", as the switches do), writes the list, quits
        std::string err; int added = 0; bool ok = true;
        if (getenv("SWR_FE_CHEAT_IMPORT")) ok = cheat_import(getenv("SWR_FE_CHEAT_IMPORT"), &err, &added);
        std::vector<CheatEntry> ch = cheats_list();
        if (const char* on = getenv("SWR_FE_CHEAT_ON")) { std::string s = std::string("|") + on + "|";
            for (auto& e : ch) if (s.find("|" + e.name + "|") != std::string::npos) e.on = true;
            cheats_write(ch); ch = cheats_list(); }
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "cheat_import ok=%d added=%d err=%s\n", ok, added, err.c_str());
            for (auto& e : ch) fprintf(f, "cheat builtin=%d master=%d kind=%d on=%d file=%s name=%s\n", e.builtin, e.master, e.kind, e.on, e.file.c_str(), e.name.c_str());
            fclose(f); }
        g_quit = true;
    }
#ifdef _WIN32
    if (getenv("SWR_FE_DLSS_GET")) {   // with SWR_FE_PAGE=3 (Graphics): presses GET, waits for the download, writes the result, quits
        if (g_frame_no == 30) dlss_get_start();
        std::string m; int st = dlss_get_state(&m);
        if (g_frame_no > 30 && (st == 3 || (dlss_installed() && getb("dlss")) || g_frame_no > 60 * 240)) {
            g_ini.save(); g_ini_dirty = false;
            const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
            if (f) { fprintf(f, "dlss_get state=%d installed=%d dlss=%d frame=%d msg=%s\n", st, dlss_installed(), getb("dlss"), g_frame_no, m.c_str()); fclose(f); }
            g_quit = true;
        }
    }
#endif
    if (const char* pc = getenv("SWR_FE_PAD_CAPTURE")) {   // #129: SET on game button N at frame 30 (then SWR_FE_INPUT presses a
        // physical button); at frame 200 writes controller_map and the message to the result file and quits
        if (g_frame_no == 30) { g_pad_capture = atoi(pc); g_pad_capture_t = ImGui::GetTime(); g_pad_capture_prev = test_input() & 0xFFFF; }
        if (g_frame_no == 200) { if (g_ini_dirty) { g_ini.save(); g_ini_dirty = false; }
            const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
            if (f) { fprintf(f, "pad_capture map=%s remap_in_menus=%s msg=%s\n", get("controller_map").c_str(), get("remap_in_menus").c_str(), g_flash.c_str()); fclose(f); }
            g_quit = true; } }
    if (getenv("SWR_FE_VK_IMPORT") && g_frame_no == 30) {   // imports that pipeline cache as the button does, writes the result, quits
        std::string m; bool ok = vk_cache_import(getenv("SWR_FE_VK_IMPORT"), &m);
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "vk_import ok=%d msg=%s\n", ok, m.c_str()); fclose(f); }
        g_quit = true;
    }
    if (getenv("SWR_FE_UNDO")) {   // presses UNDO once, writes what it said to the result file, then quits
        static int done; if (!done) { done = 1; std::string m; bool rb = false, rs = false; bool ok = update_rollback(&m, &rb, &rs);
            const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
            if (f) { fprintf(f, "undo ok=%d rebuild=%d restart=%d installed=%s msg=%s\n", ok, rb, rs, installed_version().c_str(), m.c_str()); fclose(f); }
            g_quit = true; } }
    if (getenv("SWR_FE_AUTOUPDATE")) {   // presses UPDATE, then REBUILD / RESTART, as a player would (=install: UPDATE only, the rest is automatic)
        UpdateState u = update_state();
        static const bool only_install = !strcmp(getenv("SWR_FE_AUTOUPDATE"), "install");
        if (u.stage == UP_AVAILABLE) update_install_async();
        else if (only_install) { if (u.stage == UP_INSTALLED && !u.restart && g_page == PG_PLAY && !g_job.running) g_quit = true; }   // installed (and rebuilt): test over
        else if (u.stage == UP_REBUILD && g_ss != SS_RUNNING && g_ss != SS_DONE && g_ss != SS_FAILED) start_rebuild(u.restart);
        else if (u.stage == UP_INSTALLED && u.restart) { g_do_restart = true; g_quit = true; }
        if (g_ss == SS_DONE && g_restart_after_setup) { g_do_restart = true; g_quit = true; }
        // =play: after a rebuild that needs no restart, CONTINUE, a shot of the Play page 60 frames later (with
        // SWR_FE_SHOT_PREFIX), then PLAY 30 frames after that (on Linux the stage is CURRENT by then: not "test over")
        static const bool play = !strcmp(getenv("SWR_FE_AUTOUPDATE"), "play"); static int back = -1;
        if (play && g_ss == SS_DONE && !g_restart_after_setup) {
            if (back < 0 && (g_page == PG_SETUP || g_page == PG_PLAY)) { g_ini.load(P.ini); go(PG_PLAY); back = g_frame_no; g_shot_at = back + 60; }   // PLAY: an automatic rebuild came back by itself
            else if (back >= 0 && g_frame_no == back + 90 && g_page == PG_PLAY) play_or_rebuild();
        } else if ((u.stage == UP_CURRENT || u.stage == UP_ERROR || g_ss == SS_FAILED) && !g_job.running) g_quit = true;   // test over
    }
    static const char* rp = getenv("SWR_FE_RESULT"); static double last;
    static unsigned last_nav;
    ImGuiContext& gx = *ImGui::GetCurrentContext();
    bool nav_changed = gx.NavId != last_nav; last_nav = gx.NavId;
    // also on every change of page, setup state or update stage: a short state (AVAILABLE before an automatic UPDATE)
    // is in the file too, not only what a once-a-second line happened to catch
    static int last_state = -1; bool state_changed = false;
    if (rp) { int state = (int)g_page * 10000 + (int)g_ss * 100 + (int)update_state().stage; state_changed = state != last_state; last_state = state; }
    if (rp && (ImGui::GetTime() - last >= 1 || g_quit || g_play || nav_changed || state_changed)) { last = ImGui::GetTime(); FILE* f = fopen(rp, "a");
        if (f) { setup_lock(); fprintf(f, "frame=%d page=%s setup=%d pct=%.1f stage=%s nav=%08x navwin=%s active=%08x padflags=%d/%d down=%d update=%d/%s/%.0f stale=%d error=%s%s\n", g_frame_no, PAGE_NAMES[g_page], (int)g_ss, (float)g_job.pct, g_job.stage.c_str(),
                     gx.NavId, gx.NavWindow ? gx.NavWindow->Name : "-", gx.ActiveId, (gx.IO.ConfigFlags & ImGuiConfigFlags_NavEnableGamepad) != 0, (gx.IO.BackendFlags & ImGuiBackendFlags_HasGamepad) != 0,
                     (int)ImGui::IsKeyDown(ImGuiKey_GamepadDpadDown), (int)update_state().stage, update_state().installed.c_str(), update_state().pct, code_patches_stale(), g_job.error.c_str(), update_state().error.c_str()); setup_unlock();
            for (auto& m : g_mods) { ModUpdate u = mod_update_state(m.name); if (u.stage != MU_IDLE) fprintf(f, "mod %s stage=%d latest=%s channel=%s error=%s\n", m.name.c_str(), (int)u.stage, u.latest.c_str(), u.channel.c_str(), u.error.c_str()); }
            fclose(f); } }
}

#ifdef _WIN32
// OpenGL crashed inside AMD's driver in an earlier game (main.c amd_gl_remember wrote the file): once, before anything reads the
// settings, Native Vulkan is picked as if chosen here. No check for an AMD card: the crash was in AMD's driver. Choosing
// OpenGL again works as always, until it crashes again
static void amd_gl_crash_apply(IniFile& ini, bool play_screen) {
    size_t e = P.ini.find_last_of("\\/"); std::string f = P.ini.substr(0, e == std::string::npos ? 0 : e + 1) + "amd_opengl_crashed.txt";
    if (settings_cli("renderer") || ini.unreadable || !file_exists(f)) return;   // a launch told what to use: the next one without that
    if (ini.get("renderer", "opengl") != "vulkan_native") {   // else the player already changed it
        ini.set("Graphics", "renderer", "vulkan_native"); ini.set("Launcher", "amd_opengl", "0");
        if (!ini.save()) return;
        logf_(1, "renderer: OpenGL crashed in AMD's driver in an earlier game: Native Vulkan from now on (Graphics > Renderer changes it)\n");
        if (play_screen) g_amd_gl_crashed = true; else ov_start_notice(AMD_GL_CRASHED);
    }
    DeleteFileW(wide(f).c_str());
}
#endif

// the settings, the page to open and the menu buttons, before the window shows (fe_run on both systems)
static void fe_prepare() {
    // no settings file yet: start in the system's language. An existing file keeps what it says
    if (!g_ini.load(P.ini) || g_ini.unreadable) { UiLang l; int gl; if (language_from_locale(system_locale(), &l, &gl)) language_pick(l, gl); }
    if (g_ini.path.empty()) g_ini.path = P.ini;
    g_old = find_old_installs();
    if (g_test && getenv("SWR_FE_NO_OLD")) g_old.clear();   // tests: a PC with no earlier installation
    g_base = g_ini.get("setup_base", ""); g_update = g_ini.get("setup_update", "");
    // pt-BR (17) is the menu's Portuguese (9): the fan translation applies with either (svc_fs.c), the list shows 9
    { std::string l = g_ini.get("language", ""); if (l == "17") { set("language", "9"); g_ini.save(); g_ini_dirty = false; } }
    // once: cutscenes at the frame-rate limit became the default (older versions wrote 0). Fast loading stays off by
    // default: on the Steam Deck it stalled the boot video 8 of 8 times (2026-11-05)
#ifdef _WIN32
    // AMD: the settings show what runs (main.c starts Native Vulkan unless amd_opengl=1)
    if (backend_gpu_amd() && g_ini.get("amd_opengl", "0") != "1" && g_ini.get("renderer", "opengl") != "vulkan_native") { set("renderer", "vulkan_native"); g_ini.save(); g_ini_dirty = false; }
#endif
    // HDR paper white used to default to 200 nits (the old front end wrote it out): it now follows Windows' SDR content
    // brightness unless chosen. Once, so a later choice of 200 stays
    if (g_ini.get("hdr_defaults", "") == "") { if (g_ini.get("hdr_paper_white", "") == "200") set("hdr_paper_white", "0"); set("hdr_defaults", "1"); g_ini.save(); g_ini_dirty = false; }
    // the game takes a missing line as off; the Play screen shows both as on (an .ini deleted or renamed after setup)
    for (const char* k : {"docked", "prebuild_shaders"}) if (g_ini.get(k, "") == "") { set(k, "1"); g_ini.save(); g_ini_dirty = false; }
    if (g_ini.get("scene_defaults", "") == "") { set("cutscenes_60fps", "1"); set("scene_defaults", "1"); g_ini.save(); g_ini_dirty = false; }
    // #129: menus keep A and B where they are (remap_in_menus=0), except for installs that already remapped buttons,
    // which keep what they had (the runtime reads a missing key as 1)
    if (g_ini.get("remap_in_menus", "") == "") {   // a controller_map that maps every button to itself is no remap
        int m[16]; pad_map_parse(g_ini.get("controller_map", ""), m); bool id = true; for (int i = 0; i < 16; i++) if (m[i] != i) id = false;
        set("remap_in_menus", id ? "0" : "1"); g_ini.save(); g_ini_dirty = false; }
    lang_set(get("ui_language").c_str(), get("language").c_str());   // before load_fonts: its script's font first
    bindings_from_string(g_ini.get("launcher_bindings", "1,0,6,7,10").c_str(), g_nav.bind); memcpy(g_old_bind, g_nav.bind, sizeof g_old_bind);
    g_nav.enabled = g_ini.get("launcher_nav", "1") != "0"; g_prompts = prompt_style_from(g_ini.get("launcher_prompts", "auto").c_str());
    GameCheck gc = check_installed(); g_page = (gc.code_ok && gc.data_ok) ? PG_PLAY : PG_SETUP; g_first_install = !gc.code_ok;
    if (g_test && getenv("SWR_FE_PAGE") && g_page != PG_SETUP) { int pg = atoi(getenv("SWR_FE_PAGE")); if (pg > PG_SETUP && pg < PG_COUNT) g_page = (Page)pg; }   // screenshots
    if (g_test && getenv("SWR_FE_MOD_PAGE")) g_mod_page = getenv("SWR_FE_MOD_PAGE");   // tests: a mod's own page (SWR_FE_PAGE=7)
    if (g_test && getenv("SWR_FE_SUIT") && g_page == PG_MODS && !g_store_view) { g_store_view = 3; g_suit_sel = atoi(getenv("SWR_FE_SUIT")) % 4; }   // tests: suit colours (SWR_FE_PAGE=7, SWR_FE_SUIT=suit)
}

} // namespace fe

using namespace fe;

// ---------------------------------------------------------------- setup without a window (--setup, for RecompLauncher's Easy Setup)
//   --setup --setup-base=DIR [--setup-update=DIR] [--setup-done=FILE]
// The same setup as the page, reported on stdout in RecompLauncher's format: "progress <0-1> <text>" lines, then exit
// code 0, or the reason as the last line ("wrong-input game|update <reason>" when a chosen folder is at fault) and another
// code. Without --setup-base the installed game files are used (a rebuild). --setup-done: a copy of setup.ok is left there
// too; RecompLauncher sees the game is set up by a file in its own folder, and on Linux the game's folder is elsewhere.
#ifndef _WIN32
static volatile sig_atomic_t g_cli_stop;
#endif
static std::string one_line(std::string s) { for (auto& c : s) if (c == '\n' || c == '\r') c = ' '; return s; }
extern "C" int fe_setup_cli(int argc, char** argv, const char* exedir, const char* exename) {
    P.init(exedir, exename);
    std::vector<std::string> args;
#ifdef _WIN32
    (void)argc; (void)argv; int n = 0; LPWSTR* w = CommandLineToArgvW(GetCommandLineW(), &n);   // argv has lost what the ANSI code page can't spell
    for (int i = 1; w && i < n; i++) { int k = WideCharToMultiByte(CP_UTF8, 0, w[i], -1, nullptr, 0, nullptr, nullptr); std::string u(k > 0 ? k : 1, 0);
        WideCharToMultiByte(CP_UTF8, 0, w[i], -1, &u[0], k, nullptr, nullptr); u.resize(strlen(u.c_str())); args.push_back(u); }
    if (w) LocalFree(w);
#else
    for (int i = 1; i < argc; i++) args.push_back(argv[i]);
    signal(SIGPIPE, SIG_IGN); for (int s : {SIGTERM, SIGINT, SIGHUP}) signal(s, [](int) { g_cli_stop = 1; });   // stopped: the compilers too, they have their own process group
#endif
    SetupJob j; std::string done;
    for (auto& a : args) { if (a.rfind("--setup-base=", 0) == 0) j.base = a.substr(13); else if (a.rfind("--setup-update=", 0) == 0) j.update = a.substr(15); else if (a.rfind("--setup-done=", 0) == 0) done = a.substr(13); }
    g_ini.load(P.ini); if (g_ini.path.empty()) g_ini.path = P.ini;
    if (!g_ini.has("language") && !g_ini.has("ui_language")) { UiLang l; int gl; if (language_from_locale(system_locale(), &l, &gl)) language_pick(l, gl); }   // as fe_prepare does for a first start
    lang_set(get("ui_language").c_str(), get("language").c_str());
    GameCheck before = check_installed();
    bool rebuild = j.base.empty();
    if (rebuild) { if (!before.data_ok) { printf("wrong-input game %s\n", T("Choose your extracted Metroid Dread folder")); return 2; } j.base = P.data; }
    float pct = -1; std::string text; bool ok = setup_start(j);
    while (ok) {
        setup_lock(); bool running = j.running; float p = j.pct; std::string t = std::string(T(j.stage)) + (j.message.empty() ? "" : ": " + std::string(T(j.message))); setup_unlock();
        if (!running) break;
        if (p != pct || t != text) {
            pct = p; text = t; printf("progress %.3f %s\n", pct / 100, one_line(text).c_str()); bool lost = fflush(stdout) != 0; (void)lost;
#ifndef _WIN32
            if (lost) g_cli_stop = 1;   // whoever started it is gone
#endif
        }
#ifdef _WIN32
        Sleep(200);
#else
        if (g_cli_stop) setup_cancel(j);
        usleep(200000);
#endif
    }
    if (!j.done || j.failed) {
        printf("setup.log: %s\n", join(P.logs, "setup.log").c_str());
        std::string why = one_line(T(j.error));
        if (j.wrong == "game" || (j.wrong == "update" && !j.update.empty())) printf("wrong-input %s %s\n", j.wrong.c_str(), why.c_str()); else printf("%s\n", why.c_str());
        fflush(stdout); return 1;
    }
#ifdef _WIN32
    update_rebuilt();
#endif
    if (!rebuild) { set("setup_base", j.base); set("setup_update", j.update); }
    // the settings for this PC are picked at the first start with a window (auto_pending): Linux knows the graphics card only then
    if (!before.code_ok && get("auto_set").empty()) set("auto_set", "pending");
    if (g_ini_dirty) g_ini.save();
    if (!done.empty()) {
        std::string s = read_text(P.setup_ok);
        if (read_text(done) != s) { size_t k = done.find_last_of("/\\"); if (k != std::string::npos) make_dirs(done.substr(0, k));
            if (!write_text(done, s)) { printf("Not writable: %s\n", done.c_str()); fflush(stdout); return 1; } }
    }
    printf("progress 1 %s\n", T("Done")); fflush(stdout); return 0;
}

// ---------------------------------------------------------------- entry points (backend_win32.c)
#ifdef _WIN32
// the AMD test (main.c, "... AMD test.exe"): fe_amdtest.inc runs the game many times and packs the results
namespace fe { int amd_selftest(const std::string& info); }
extern "C" int fe_amd_selftest(const char* exedir, const char* exename) {
    P.init(exedir, exename);
    g_hw = detect_hardware(); g_hw_done = true;
    return amd_selftest(fmt("version %s\r\n%scpu %s\r\n%s\r\n", installed_version().c_str(), gpu_info("\r\n").c_str(), cpu_name().c_str(), hw_line(false).c_str()));
}

// the game crashed and the player chose to report it (main.c crash_report_launch): the logs packed, the zip shown in
// Explorer, a new issue on this build's repository opened with the crash's lines, the system and the mods filled in
extern "C" int start_self(const char* first), g_start_quiet;   // svc_launcher.c
extern "C" int fe_crash_report(const char* exedir, const char* exename) {
    Sleep(1500);   // the crashed process finishes and closes its log
    P.init(exedir, exename);
    g_hw = detect_hardware(); g_hw_done = true;
    IniFile ini; ini.load(P.ini); lang_set(ini.get("ui_language").c_str(), ini.get("language").c_str());   // its messages, not the report
    std::string sys = fmt("version %s\nrenderer %s\n%scpu %s\n%s\n", installed_version().c_str(), ini.get("renderer", "opengl").c_str(), gpu_info("\n").c_str(), cpu_name().c_str(), hw_line(false).c_str());
    { std::string s = "settings"; for (const char* k : {"resolution", "shadow_resolution", "fps_limit", "taa", "ambient_occlusion", "ssgi", "rough_ssr", "ray_traced_ao", "upscaler", "dlss", "hdr"}) s += std::string(" ") + k + "=" + ini.get(k, "-"); sys += s + "\n"; }   // what matters for a graphics crash, also without the zip
    std::string zip, url, summary, err;
    bool ok = crash_report_issue(sys, &zip, &url, &summary, &err);
    if (getenv("SWR_FE_TEST") || getenv("SWR_CRASH_REPORT_QUIET")) {   // tests: the result into SWR_FE_RESULT, no windows
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "crash report ok=%d zip=%s summary=%s url=%s err=%s\n", ok, zip.c_str(), summary.c_str(), url.c_str(), err.c_str()); fclose(f); }
        const char* a = getenv("SWR_TEST_CRASH_ANSWER"); if (!a || strcmp(a, "ask")) return ok ? 0 : 1;   // ask: the message below all the same
    }
    if (!ok) { MessageBoxW(nullptr, wide(fmt(T("The crash report could not be saved: %s"), T(err).c_str())).c_str(), wide(T("Metroid Dread - crash report")).c_str(), MB_OK | MB_ICONWARNING); return 1; }
    std::wstring sel = L"/select,\"" + wide(zip) + L"\"";
    if (!getenv("SWR_FE_TEST")) { ShellExecuteW(nullptr, L"open", L"explorer.exe", sel.c_str(), nullptr, SW_SHOWNORMAL); open_url(url); }
    std::string m = std::string(T("Thank you for reporting it.")) + "\n\n" + T("The logs are saved here:") + "\n" + zip + "\n\n" +
                    T("A new GitHub issue is now open in your browser (sign in to GitHub if it asks). Say what you were doing, drag the zip into it, and submit.");
    const bool again = getenv("RECOMP_START_AGAIN") != nullptr;   // main.c crash_start_again: the crashed game could go on from its last save
    if (again) m += std::string("\n\n") + T("Start the game again now?");
    int r = MessageBoxW(nullptr, wide(m).c_str(), wide(T("Metroid Dread - crash report")).c_str(), (again ? MB_YESNO : MB_OK) | MB_ICONINFORMATION);
    if (again && r == IDYES) { g_start_quiet = 1; start_self(nullptr); }
    return 0;
}

// a start step that took over a second goes to the log: one laptop's first start spent 51 s before the Play screen with
// nothing in the log to tell where
static void fe_step(const char* what) {
    static DWORD t0; DWORD now = GetTickCount();
    if (what && now - t0 > 1000) logf_(1, "front end: %s took %lu ms\n", what, (unsigned long)(now - t0));
    t0 = now;
}

extern "C" int fe_should_show(int argc, char** argv, const char* exedir, const char* exename) {
    P.init(exedir, exename);
    restore_recover();
    fe_step(nullptr);
    struct AtEnd { ~AtEnd() { fe_step("checking the installation"); } } at_end;
    update_resume();   // an update stopped half way is finished first; a new EXE then takes over (fe_run restarts)
    if (update_state().restart) return 1;
    IniFile ini; ini.load(P.ini);
    bool play = g_amd_test != 0, launcher = false;   // AMD test mode: straight into the game
    for (int i = 1; i < argc; i++) { if (!strcmp(argv[i], "--play")) play = true; if (!strcmp(argv[i], "--launcher")) launcher = true; }
    const char* sl = settings_cli("skip_launcher");   // Shift or --launcher (the in-game menu's PLAY SCREEN, #146): this screen even when it is skipped
    bool skip = (play || (sl ? std::string(sl) : ini.get("skip_launcher", "0")) == "1") && !launcher && !(GetAsyncKeyState(VK_SHIFT) & 0x8000);
    if (!g_amd_test) amd_gl_crash_apply(ini, !skip);
    GameCheck g = check_installed();
    if (!g.code_ok || !g.data_ok) return 1;   // setup first, whatever was asked
    if (skip && !g_amd_test && (code_needs_rebuild() || !mods_code_pending().empty())) { g_rebuild_on_start = true; return 1; }   // never old game code or a mod's code nobody allowed: rebuild or ask, then play
    if (skip) { apply_env(ini); return 0; }
    return 1;
}

extern "C" int fe_wndproc(void* h, unsigned m, unsigned long long w, long long l, long long* result) {
    if (g_kb_capture >= 0 && (m == WM_KEYDOWN || m == WM_SYSKEYDOWN) && !(l & (1LL << 30))) {   // Controls > Keyboard: SET waits for a key
        int vk = (int)w;
        if (vk == VK_ESCAPE) { g_kb_capture = -1; flash("Not changed"); }
        else if (kb_reserved_now(vk)) flash(fmt(T("%s is reserved: pick another key"), key_name(vk).c_str()));
        else if (vk > 0 && vk < 256) kb_assign(vk);
        *result = 0; return 1;
    }
    if (g_kb_capture >= 0 && (m == WM_KEYUP || m == WM_SYSKEYUP || m == WM_CHAR || m == WM_SYSCHAR)) { *result = 0; return 1; }
    if (g_kb_capture >= 0 && m == WM_LBUTTONDOWN) {
        if (kb_click((float)(short)LOWORD(l), (float)(short)HIWORD(l))) { *result = 0; return 1; }
    } else if (g_kb_capture >= 0 && (m == WM_RBUTTONDOWN || m == WM_MBUTTONDOWN || m == WM_XBUTTONDOWN)) {   // or a mouse button (#95)
        kb_assign(m == WM_RBUTTONDOWN ? 2 : m == WM_MBUTTONDOWN ? 4 : HIWORD(w) == XBUTTON1 ? 5 : 6);
        *result = m == WM_XBUTTONDOWN ? 1 : 0; return 1;
    }
    if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler((HWND)h, m, (WPARAM)w, (LPARAM)l)) { *result = 1; return 1; }
    switch (m) {
    case WM_SIZE: if (w != SIZE_MINIMIZED) g_resize = true; *result = 0; return 1;
    case WM_CLOSE: if (g_job.running) { if (MessageBoxW((HWND)h, wide(T("Setup is still running. Stop it? (You can continue it later.)")).c_str(), L"Metroid Dread", MB_YESNO | MB_ICONQUESTION) != IDYES) { *result = 0; return 1; } setup_cancel(g_job); }
        g_quit = true; *result = 0; return 1;
    case WM_TIMER: if (w == 77) { pads_rumble_off(); KillTimer((HWND)h, 77); } *result = 0; return 1;
    case WM_ERASEBKGND: *result = 1; return 1;
    case WM_SYSCOMMAND: if ((w & 0xfff0) == SC_KEYMENU) { *result = 0; return 1; } break;
    }
    return 0;
}

extern "C" int fe_run(void* hwnd) {
    g_hwnd = (HWND)hwnd; g_test = getenv("SWR_FE_TEST") != nullptr;
    fe_step("the window");
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    fe_prepare(); fe_step("reading the settings");
    if (update_state().resumed && update_state().restart) { update_restart(); return 1; }   // a finished update's new EXE
    // a 16:10 window on the primary screen, centred; fullscreen if the game will be
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int ww = std::min(1440, (int)((wa.right - wa.left) * 0.85f)), wh = std::min((int)(ww * 0.625f), (int)((wa.bottom - wa.top) * 0.9f));
    RECT r = {0, 0, ww, wh}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    SetWindowPos(g_hwnd, nullptr, wa.left + ((wa.right - wa.left) - (r.right - r.left)) / 2, wa.top + ((wa.bottom - wa.top) - (r.bottom - r.top)) / 2, r.right - r.left, r.bottom - r.top, SWP_NOZORDER);
    SetWindowTextW(g_hwnd, L"Metroid Dread");
    // fullscreen before the first show: it used to appear as a window and jump to fullscreen a moment later
    if (g_ini.get("fullscreen", "1") == "1") backend_fe_fullscreen(1);
    ShowWindow(g_hwnd, SW_SHOW); UpdateWindow(g_hwnd); fe_step("showing the window");
    if (!d3d_init()) { MessageBoxW(g_hwnd, wide(T("Direct3D 11 is not available: the Play screen can't open. The game will start directly.")).c_str(), L"Metroid Dread", MB_OK | MB_ICONWARNING); apply_env(g_ini); return 0; }
    fe_step("starting Direct3D 11");
    IMGUI_CHECKVERSION(); ImGui::CreateContext(); ImGuiIO& io = ImGui::GetIO(); io.ConfigDebugHighlightIdConflicts = false;   /* no programmer popups for players */
    io.IniFilename = nullptr; io.LogFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad; io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    load_fonts(io); apply_style(1.0f); fe_step("loading the fonts");
    ImGui_ImplWin32_Init(g_hwnd); ImGui_ImplDX11_Init(g_dev, g_ctx);
    pads_init(); fe_step("loading the controller library");
    if (g_ini.get("check_updates", "1") != "0" && (!g_test || getenv("SWR_UPDATE_URL"))) update_check_async();
    while (!leaving()) {
        MSG msg; while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        if (leaving()) break;
        if (IsIconic(g_hwnd)) { Sleep(30); continue; }
        if (g_resize) { g_resize = false; if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; } g_sc->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0); make_rtv(); }
        ImGui_ImplDX11_NewFrame(); ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        nav_frame_begin();
        handle_nav();
        frame(); osk_test();
        nav_after(g_nav.down ? 1 : g_nav.up ? -1 : 0, g_nav.left, g_nav.right, g_nav.page);
        if (!osk_open()) nav_scroll(nav_stick_scroll(g_rs_ry, ImGui::GetIO().DeltaTime));   // the right stick scrolls the pane
        ImGui::Render();
        const float clear[4] = {0.015f, 0.027f, 0.05f, 1};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr); g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        test_shot(); g_frame_no++; test_tick(); launcher_tick();
        g_sc->Present(1, 0);
        if (g_frame_no == 1) fe_step("the first picture");
        if (g_ini_dirty) { g_ini.save(); g_ini_dirty = false; }
    }
    if (g_ini_dirty) g_ini.save();
    fe_step(nullptr); pads_shutdown(); fe_step("waiting for the controller search");
    tex_free_all();
    ImGui_ImplDX11_Shutdown(); ImGui_ImplWin32_Shutdown(); ImGui::DestroyContext();
    d3d_shutdown();
    if (g_do_restart) update_restart();   // an update replaced the EXE: the new one takes over
    if (g_quit) return 1;
    apply_env(g_ini); fe_step("closing the Play screen");
    InvalidateRect(g_hwnd, nullptr, FALSE);
    return 0;
}
#endif

#ifndef _WIN32
// ---------------------------------------------------------------- Linux host (backend_linux.c backend_frontend)
// An X11 window with an OpenGL 3 context for ImGui's OpenGL3 renderer, input fed to ImGui here. On Play it closes and
// fe_run returns: the game then opens its own window and GL context (video_init), as on Windows after Direct3D.
bool osk_open();   // osk.cpp (global)
namespace fe {
static Display* x_dpy; static Window x_win; static GLXContext x_ctx; static Atom x_wm_delete, x_state, x_fs; static int x_fs_on, x_w = 1280, x_h = 800;

static void backend_fe_fullscreen(int on) {
    if (!x_dpy || (on != 0) == (x_fs_on != 0)) return;
    XEvent e; memset(&e, 0, sizeof e); e.xclient.type = ClientMessage; e.xclient.window = x_win; e.xclient.message_type = x_state; e.xclient.format = 32;
    e.xclient.data.l[0] = on ? 1 : 0; e.xclient.data.l[1] = (long)x_fs; e.xclient.data.l[3] = 1;
    XSendEvent(x_dpy, DefaultRootWindow(x_dpy), False, SubstructureRedirectMask | SubstructureNotifyMask, &e); XFlush(x_dpy); x_fs_on = on;
}
static int backend_is_fullscreen(void) { return x_fs_on; }

// the primary monitor (XRandR 1.5 monitors, libXrandr loaded at run time), else the whole X screen at 60 Hz
void fe_x11_screen(int* w, int* h, int* hz) {
    Display* d = x_dpy ? x_dpy : XOpenDisplay(nullptr); if (!d) return;
    *w = DisplayWidth(d, DefaultScreen(d)); *h = DisplayHeight(d, DefaultScreen(d)); *hz = 60;
    static void* xr = dlopen("libXrandr.so.2", RTLD_NOW | RTLD_LOCAL);
    struct Mon { Atom name; Bool primary, automatic; int noutput, x, y, width, height, mwidth, mheight; unsigned long* outputs; };
    typedef Mon* (*GetMonitors)(Display*, Window, Bool, int*); typedef void (*FreeMonitors)(Mon*);
    typedef void* (*GetInfo)(Display*, Window); typedef short (*Rate)(void*); typedef void (*FreeInfo)(void*);
    if (xr) {
        GetMonitors gm = (GetMonitors)dlsym(xr, "XRRGetMonitors"); FreeMonitors fm = (FreeMonitors)dlsym(xr, "XRRFreeMonitors");
        int n = 0; Mon* m = gm ? gm(d, DefaultRootWindow(d), True, &n) : nullptr;
        if (m && n > 0) { int k = 0; for (int i = 0; i < n; i++) if (m[i].primary) k = i; *w = m[k].width; *h = m[k].height; }
        if (m && fm) fm(m);
        GetInfo gi = (GetInfo)dlsym(xr, "XRRGetScreenInfo"); Rate rt = (Rate)dlsym(xr, "XRRConfigCurrentRate"); FreeInfo fi = (FreeInfo)dlsym(xr, "XRRFreeScreenConfigInfo");
        void* c = gi && rt ? gi(d, DefaultRootWindow(d)) : nullptr; if (c) { short r = rt(c); if (r > 0) *hz = r; if (fi) fi(c); }
    }
    if (d != x_dpy) XCloseDisplay(d);
}
// what the front end's GL context runs on; Mesa also tells the video memory and whether it is the system's (an APU)
std::string fe_x11_gpu(int* vram_mb, bool* integrated) {
    if (!x_ctx) return {};
    const char* r = (const char*)glGetString(GL_RENDERER); std::string n = r ? r : "";
    typedef Bool (*QRI)(int, unsigned*); QRI q = (QRI)glXGetProcAddressARB((const GLubyte*)"glXQueryCurrentRendererIntegerMESA");
    unsigned v[1] = {0};
    if (q && q(0x8187 /* GLX_RENDERER_VIDEO_MEMORY_MESA */, v)) *vram_mb = (int)v[0];
    if (q && q(0x8188 /* GLX_RENDERER_UNIFIED_MEMORY_ARCHITECTURE_MESA */, v)) *integrated = v[0] != 0;
    if (!*vram_mb) { GLint kb = 0; while (glGetError()) {} glGetIntegerv(0x9047 /* GL_GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX */, &kb); if (!glGetError() && kb > 0) *vram_mb = kb / 1024; }
    return n;
}

static ImGuiKey x_key(KeySym k) {
    if (k >= XK_a && k <= XK_z) return (ImGuiKey)(ImGuiKey_A + (k - XK_a));
    if (k >= XK_0 && k <= XK_9) return (ImGuiKey)(ImGuiKey_0 + (k - XK_0));
    switch (k) {
    case XK_Tab: case XK_ISO_Left_Tab: return ImGuiKey_Tab; case XK_Left: return ImGuiKey_LeftArrow; case XK_Right: return ImGuiKey_RightArrow;
    case XK_Up: return ImGuiKey_UpArrow; case XK_Down: return ImGuiKey_DownArrow; case XK_Prior: return ImGuiKey_PageUp; case XK_Next: return ImGuiKey_PageDown;
    case XK_Home: return ImGuiKey_Home; case XK_End: return ImGuiKey_End; case XK_Insert: return ImGuiKey_Insert; case XK_Delete: return ImGuiKey_Delete;
    case XK_BackSpace: return ImGuiKey_Backspace; case XK_space: return ImGuiKey_Space; case XK_Return: return ImGuiKey_Enter; case XK_KP_Enter: return ImGuiKey_KeypadEnter;
    case XK_Escape: return ImGuiKey_Escape; case XK_F11: return ImGuiKey_F11;
    case XK_Shift_L: return ImGuiKey_LeftShift; case XK_Shift_R: return ImGuiKey_RightShift; case XK_Control_L: return ImGuiKey_LeftCtrl; case XK_Control_R: return ImGuiKey_RightCtrl;
    case XK_Alt_L: return ImGuiKey_LeftAlt; case XK_Alt_R: return ImGuiKey_RightAlt;
    }
    return ImGuiKey_None;
}
static void x_events() {
    ImGuiIO& io = ImGui::GetIO();
    while (XPending(x_dpy)) {
        XEvent e; XNextEvent(x_dpy, &e);
        switch (e.type) {
        case KeyPress: case KeyRelease: {
            bool down = e.type == KeyPress; unsigned st = e.xkey.state;
            if (g_kb_capture >= 0) {   // Controls > Keyboard: SET waits for a key (fe_wndproc on Windows)
                if (!down) break;
                int vk = x11_vk(x11_key_sym(&e.xkey));
                if (vk == 27) { g_kb_capture = -1; flash("Not changed"); }
                else if (!vk) flash("This key can't be used: pick another key");
                else if (kb_reserved_now(vk)) flash(fmt(T("%s is reserved: pick another key"), key_name(vk).c_str()));
                else kb_assign(vk);
                break; }
            io.AddKeyEvent(ImGuiMod_Ctrl, (st & ControlMask) != 0); io.AddKeyEvent(ImGuiMod_Shift, (st & ShiftMask) != 0); io.AddKeyEvent(ImGuiMod_Alt, (st & Mod1Mask) != 0);
            KeySym k = XLookupKeysym(&e.xkey, 0);
            if (down && (k == XK_Return || k == XK_KP_Enter) && (st & Mod1Mask)) { bool fs = !x_fs_on; backend_fe_fullscreen(fs); set("fullscreen", fs ? "1" : "0"); break; }   // Alt+Enter, as in the game
            ImGuiKey ik = x_key(k); if (ik != ImGuiKey_None) io.AddKeyEvent(ik, down);
            if (down) { char c[16]; KeySym ks; int n = XLookupString(&e.xkey, c, sizeof c - 1, &ks, nullptr); c[n > 0 ? n : 0] = 0;
                if (n == 1 && (unsigned char)c[0] >= 32 && c[0] != 127) io.AddInputCharacter((unsigned char)c[0]); }
            break; }
        case MotionNotify: io.AddMousePosEvent((float)e.xmotion.x, (float)e.xmotion.y); break;
        case ButtonPress: case ButtonRelease: {
            unsigned b = e.xbutton.button; io.AddMousePosEvent((float)e.xbutton.x, (float)e.xbutton.y);
            if (g_kb_capture >= 0 && e.type == ButtonPress && b == 1) { if (kb_click((float)e.xbutton.x, (float)e.xbutton.y)) break; }
            else if (g_kb_capture >= 0 && e.type == ButtonPress && (b == 2 || b == 3 || b == 8 || b == 9)) {   // or a mouse button (#95)
                kb_assign(b == 3 ? 2 : b == 2 ? 4 : b == 8 ? 5 : 6); break; }
            if (b == 1 || b == 2 || b == 3) io.AddMouseButtonEvent(b == 1 ? 0 : b == 3 ? 1 : 2, e.type == ButtonPress);
            else if (e.type == ButtonPress && (b == 4 || b == 5)) io.AddMouseWheelEvent(0, b == 4 ? 1.0f : -1.0f);
            break; }
        case LeaveNotify: io.AddMousePosEvent(-FLT_MAX, -FLT_MAX); break;
        case FocusIn: g_focused = true; io.AddFocusEvent(true); break;
        case FocusOut: g_focused = false; io.AddFocusEvent(false); break;
        case ConfigureNotify: x_w = std::max(1, e.xconfigure.width); x_h = std::max(1, e.xconfigure.height); break;
        case ClientMessage:
            if ((Atom)e.xclient.data.l[0] == x_wm_delete) { if (g_job.running) setup_cancel(g_job); g_quit = true; }   // setup continues from where it stopped next time
            break;
        }
    }
}
static int x_err_ignore(Display*, XErrorEvent*) { return 0; }
static bool x_open() {
    x_dpy = XOpenDisplay(nullptr); if (!x_dpy) return false;
    int scr = DefaultScreen(x_dpy);
    static int att[] = {GLX_X_RENDERABLE, True, GLX_DRAWABLE_TYPE, GLX_WINDOW_BIT, GLX_RENDER_TYPE, GLX_RGBA_BIT, GLX_RED_SIZE, 8, GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8, GLX_DOUBLEBUFFER, True, None};
    int n = 0; GLXFBConfig* fc = glXChooseFBConfig(x_dpy, scr, att, &n); if (!fc || !n) return false;
    XVisualInfo* vi = glXGetVisualFromFBConfig(x_dpy, fc[0]); if (!vi) return false;
    // a 16:10 window on the primary screen, centred; fullscreen if the game will be (as on Windows)
    int sw = 1920, sh = 1080, hz = 60; fe_x11_screen(&sw, &sh, &hz);
    x_w = std::min(1440, (int)(sw * 0.85f)); x_h = std::min((int)(x_w * 0.625f), (int)(sh * 0.9f));
    XSetWindowAttributes swa; memset(&swa, 0, sizeof swa); swa.colormap = XCreateColormap(x_dpy, RootWindow(x_dpy, vi->screen), vi->visual, AllocNone);
    swa.background_pixel = BlackPixel(x_dpy, scr);
    swa.event_mask = KeyPressMask | KeyReleaseMask | StructureNotifyMask | FocusChangeMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | LeaveWindowMask;
    x_win = XCreateWindow(x_dpy, RootWindow(x_dpy, vi->screen), (sw - x_w) / 2, (sh - x_h) / 2, x_w, x_h, 0, vi->depth, InputOutput, vi->visual, CWColormap | CWEventMask | CWBackPixel, &swa);
    XFree(vi);
    XStoreName(x_dpy, x_win, "Metroid Dread");
    { XClassHint ch = {(char*)"metroid-dread", (char*)"MetroidDread"}; XSetClassHint(x_dpy, x_win, &ch); }
    x_wm_delete = XInternAtom(x_dpy, "WM_DELETE_WINDOW", False); XSetWMProtocols(x_dpy, x_win, &x_wm_delete, 1);
    x_state = XInternAtom(x_dpy, "_NET_WM_STATE", False); x_fs = XInternAtom(x_dpy, "_NET_WM_STATE_FULLSCREEN", False);
    XkbSetDetectableAutoRepeat(x_dpy, True, nullptr);
    if (g_ini.get("fullscreen", "1") == "1") { XChangeProperty(x_dpy, x_win, x_state, XA_ATOM, 32, PropModeReplace, (unsigned char*)&x_fs, 1); x_fs_on = 1; }   // read when mapped
    XMapWindow(x_dpy, x_win);
    typedef GLXContext (*CCA)(Display*, GLXFBConfig, GLXContext, Bool, const int*);
    CCA cca = (CCA)glXGetProcAddressARB((const GLubyte*)"glXCreateContextAttribsARB");
    int (*old)(Display*, XErrorEvent*) = XSetErrorHandler(x_err_ignore);
    if (cca) { int ca[] = {0x2091, 3, 0x2092, 3, 0x9126, 0x00000001, None}; x_ctx = cca(x_dpy, fc[0], nullptr, True, ca); XSync(x_dpy, False); }   // 3.3 core
    if (!x_ctx) x_ctx = glXCreateNewContext(x_dpy, fc[0], GLX_RGBA_TYPE, nullptr, True);
    XSetErrorHandler(old); XFree(fc);
    if (!x_ctx || !glXMakeCurrent(x_dpy, x_win, x_ctx)) return false;
    typedef void (*SIE)(Display*, GLXDrawable, int); typedef int (*SIM)(unsigned);
    SIE sie = (SIE)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalEXT"); SIM sim = (SIM)glXGetProcAddressARB((const GLubyte*)"glXSwapIntervalMESA");
    if (sie) sie(x_dpy, x_win, 1); else if (sim) sim(1);
    return true;
}
static void x_close() {
    if (!x_dpy) return;
    if (x_ctx) { glXMakeCurrent(x_dpy, None, nullptr); glXDestroyContext(x_dpy, x_ctx); x_ctx = nullptr; }
    if (x_win) { XDestroyWindow(x_dpy, x_win); x_win = 0; }
    XCloseDisplay(x_dpy); x_dpy = nullptr;
}
static double x_now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
} // namespace fe

extern "C" void plat_message(const char* text, int error, int wait);   // plat.c: kdialog / zenity
// AMD test mode's report (main.c starts this program again with --amd-report once the game has exited): the logs
// packed, the folder and the issue page opened, a message
extern "C" int fe_amd_report(const char* exedir) {
    usleep(1500000);   // the game's process finishes and closes its log
    P.init(exedir, "Metroid Dread");
    g_hw = detect_hardware(); g_hw_done = true;
    const char* mode = getenv("SWR_AMD_TEST_MODE"); if (!mode) mode = "?";   // main.c: "test 1 of 8: ..."
    std::string info = fmt("version %s\nAMD test build (Linux), %s\ngpu %s\ncpu %s\n%s\n", installed_version().c_str(), mode,
                           g_hw.gpu.c_str(), cpu_name().c_str(), hw_line().c_str());
    std::string zip, err;
    bool ok = make_report(info, &zip, &err);
    if (getenv("SWR_FE_TEST") || getenv("SWR_AMD_REPORT_QUIET")) {   // tests: the zip's path (or the error) into SWR_FE_RESULT, no windows
        const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
        if (f) { fprintf(f, "amd report ok=%d zip=%s err=%s\n", ok, zip.c_str(), err.c_str()); fclose(f); }
        return ok ? 0 : 1;
    }
    if (!ok) { plat_message(("Metroid Dread - AMD test: the report could not be saved.\n\n" + err).c_str(), 1, 1); return 1; }
    open_in_explorer(reports_dir());
    open_in_explorer("https://github.com/yozander2009-stack/Metroid-Dread-Recomp/issues/12");
    std::string m = std::string("Thank you for testing!\n\nThis was ") + mode + ".\n\nThe report is saved here:\n" + zip +
                    "\n\nThe GitHub page for this problem is now open in your browser. Drag the zip file into a comment there.\n\n"
                    "Each start of the AMD test runs the next test. The first four help most.";
    plat_message(m.c_str(), 0, 1);
    return 0;
}

extern "C" int fe_should_show(int argc, char** argv, const char* exedir, const char* exename) {
    P.init(exedir, exename);
    restore_recover();
    IniFile ini; ini.load(P.ini);
    bool play = g_amd_test != 0, launcher = false;   // AMD test mode: straight into the game
    for (int i = 1; i < argc; i++) { if (!strcmp(argv[i], "--play")) play = true; if (!strcmp(argv[i], "--launcher")) launcher = true; }
    const char* sl = settings_cli("skip_launcher");
    bool skip = (play || (sl ? std::string(sl) : ini.get("skip_launcher", "0")) == "1") && !launcher;   // --launcher: the Play screen even when it is skipped
    GameCheck g = check_installed();
    if (!g.code_ok || !g.data_ok) return 1;   // setup first, whatever was asked
    if (skip && !g_amd_test && (code_needs_rebuild() || !mods_code_pending().empty())) { g_rebuild_on_start = true; return 1; }   // never old game code or a mod's code nobody allowed: rebuild or ask, then play
    if (skip) { apply_env(ini); return 0; }
    return 1;
}

// asked to close (Steam, a logout, kill): as with the window's own close. Without this SDL took the signal and nothing
// read it; its handlers are only put in where there are none. plat.c puts in the game's own after Play
static volatile sig_atomic_t g_sig_close;
extern "C" int fe_run(void*) {
    g_test = getenv("SWR_FE_TEST") != nullptr;
    fe_prepare();
    if (!x_open()) { fprintf(stderr, "front end: no X11 display with OpenGL 3: the game starts directly\n"); x_close(); apply_env(g_ini); return check_installed().code_ok ? 0 : 1; }
    for (int s : {SIGTERM, SIGINT, SIGHUP}) if (signal(s, [](int) { g_sig_close = 1; }) == SIG_IGN) signal(s, SIG_IGN);
    IMGUI_CHECKVERSION(); ImGui::CreateContext(); ImGuiIO& io = ImGui::GetIO(); io.ConfigDebugHighlightIdConflicts = false;   /* no programmer popups for players */
    io.IniFilename = nullptr; io.LogFilename = nullptr; io.BackendPlatformName = "fe_x11";
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad; io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    load_fonts(io); apply_style(1.0f);
    ImGui_ImplOpenGL3_Init("#version 150");
    pads_init();
    if (g_ini.get("check_updates", "1") != "0" && (!g_test || getenv("SWR_UPDATE_URL"))) update_check_async();
    double last = x_now();
    while (!leaving()) {
        x_events();
        if (g_sig_close && !g_quit) { if (g_job.running) setup_cancel(g_job); g_quit = true; }
        if (leaving()) break;
        double now = x_now(); io.DeltaTime = (float)std::max(1e-4, now - last); last = now;
        io.DisplaySize = ImVec2((float)x_w, (float)x_h); io.DisplayFramebufferScale = ImVec2(1, 1);
        ImGui_ImplOpenGL3_NewFrame();
        ImGui::NewFrame();
        nav_frame_begin();
        handle_nav();
        frame(); osk_test();
        nav_after(g_nav.down ? 1 : g_nav.up ? -1 : 0, g_nav.left, g_nav.right, g_nav.page);
        if (!osk_open()) nav_scroll(nav_stick_scroll(g_rs_ry, ImGui::GetIO().DeltaTime));   // the right stick scrolls the pane
        ImGui::Render();
        glViewport(0, 0, x_w, x_h); glClearColor(0.015f, 0.027f, 0.05f, 1); glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        test_shot(); g_frame_no++; test_tick(); launcher_tick();
        glXSwapBuffers(x_dpy, x_win);
        if (g_rumble_off && ImGui::GetTime() >= g_rumble_off) { pads_rumble_off(); g_rumble_off = 0; }
        if (g_ini_dirty) { g_ini.save(); g_ini_dirty = false; }
    }
    if (g_ini_dirty) g_ini.save();
    pads_shutdown();
    tex_free_all();
    ImGui_ImplOpenGL3_Shutdown(); ImGui::DestroyContext();
    x_close();
    if (g_do_restart) update_restart();   // an update replaced the AppImage: the new one takes over
    for (int s : {SIGTERM, SIGINT, SIGHUP}) if (signal(s, SIG_DFL) == SIG_IGN) signal(s, SIG_IGN);
    if (g_quit || g_sig_close) return 1;
    apply_env(g_ini);
    return 0;
}
#endif
