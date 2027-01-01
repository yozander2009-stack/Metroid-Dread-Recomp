// Shared theme, widgets and settings table for the front end (fe.cpp) and the in-game menu (ov.cpp).
#include "../achievements.h"
#include <time.h>
#include "ui.h"
#include "imgui_internal.h"
#ifdef _WIN32
#include <windows.h>
#else
#include <strings.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#define _stricmp strcasecmp
#endif
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <algorithm>

namespace ui {

const ImU32 C_BG0 = IM_COL32(4, 7, 13, 255), C_BG1 = IM_COL32(10, 17, 30, 255), C_PANEL = IM_COL32(9, 15, 27, 215),
            C_PANEL_HI = IM_COL32(18, 32, 52, 235), C_LINE = IM_COL32(52, 96, 128, 140), C_CYAN = IM_COL32(64, 214, 255, 255),
            C_CYAN_DIM = IM_COL32(64, 214, 255, 70), C_RED = IM_COL32(226, 30, 44, 255), C_RED_HI = IM_COL32(240, 52, 60, 255),
            C_TEXT = IM_COL32(232, 238, 246, 255), C_DIM = IM_COL32(140, 156, 180, 255), C_OK = IM_COL32(80, 220, 150, 255),
            C_WARN = IM_COL32(250, 196, 80, 255), C_BAD = IM_COL32(255, 84, 84, 255);
Fonts g_fonts; float g_scale = 1.0f; RowCtx g_row; bool g_focus_first;

float S(float px) { return px * g_scale; }

std::string fmt(const char* f, ...) {
    char b[2048]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b;
}

// ---------------------------------------------------------------- UI language
struct LangEntry { unsigned h; const char* s; };
#include "lang_tables.inc"
static UiLang g_lang = LANG_EN, g_lang_req = LANG_EN;
static const char* const LANG_CODES[LANG_COUNT] = {"en", "ja", "fr", "de", "it", "es", "es_419", "zh_hans", "ko", "nl", "pt_br", "ru", "zh_hant"};
static const char* const LANG_NATIVE[LANG_COUNT] = {"English", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E", "Fran\xC3\xA7" "ais", "Deutsch", "Italiano",
    "Espa\xC3\xB1ol", "Espa\xC3\xB1ol (Latinoam\xC3\xA9rica)", "\xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87", "\xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4",
    "Nederlands", "Portugu\xC3\xAAs (Brasil)", "\xD0\xA0\xD1\x83\xD1\x81\xD1\x81\xD0\xBA\xD0\xB8\xD0\xB9", "\xE7\xB9\x81\xE9\xAB\x94\xE4\xB8\xAD\xE6\x96\x87"};
// what a language is called when no font has its script: in the UI language, as far as that one can show it
static const char* lang_english_name(UiLang l) {
    switch (l) { case LANG_JA: return T("Japanese"); case LANG_KO: return T("Korean"); case LANG_ZH_HANS: return T("Chinese (Simplified)");
                 case LANG_ZH_HANT: return T("Chinese (Traditional)"); default: return LANG_NATIVE[l]; }
}

static unsigned fnv1a(const char* s) { unsigned h = 0x811C9DC5u; for (; *s; s++) h = (h ^ (unsigned char)*s) * 0x01000193u; return h; }
static const char* lang_find(UiLang l, unsigned h) {
    const LangEntry* e = LANG_TABLES[l - 1].e; int lo = 0, hi = LANG_TABLES[l - 1].n - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (e[m].h == h) return e[m].s; if (e[m].h < h) lo = m + 1; else hi = m - 1; }
    return nullptr;
}
const char* T(const char* en) {
    if (!en || !*en || g_lang == LANG_EN) return en;
    unsigned h = fnv1a(en); const char* t = lang_find(g_lang, h);
    if (!t && g_lang == LANG_ES_419) t = lang_find(LANG_ES, h);   // Latin American Spanish holds only what differs from Spanish
    return t ? t : en;
}
std::string T(const std::string& en) { const char* t = T(en.c_str()); return t == en.c_str() ? en : std::string(t); }

UiLang lang_from_game(int g) {
    static const UiLang M[18] = {LANG_JA, LANG_EN, LANG_FR, LANG_DE, LANG_IT, LANG_ES, LANG_ZH_HANS, LANG_KO, LANG_NL, LANG_PT_BR, LANG_RU,
                                 LANG_ZH_HANT, LANG_EN, LANG_FR, LANG_ES_419, LANG_ZH_HANS, LANG_ZH_HANT, LANG_PT_BR};   // 13 = French (Canada)
    return g >= 0 && g < 18 ? M[g] : LANG_EN;
}
const char* lang_code(UiLang l) { return l >= 0 && l < LANG_COUNT ? LANG_CODES[l] : "en"; }
UiLang lang_current() { return g_lang; }
UiLang lang_requested() { return g_lang_req; }
const char* lang_native_name(UiLang l) { if (l < 0 || l >= LANG_COUNT) l = LANG_EN; return lang_font_available(l) ? LANG_NATIVE[l] : lang_english_name(l); }
void lang_set(const char* ui, const char* game) {
    UiLang r = LANG_EN;
    if (!ui || !*ui || !strcmp(ui, "auto")) r = lang_from_game(game && *game ? atoi(game) : 1);
    else for (int i = 0; i < LANG_COUNT; i++) if (!strcmp(ui, LANG_CODES[i])) r = (UiLang)i;
    g_lang_req = r; g_lang = lang_font_available(r) ? r : LANG_EN;
}

// The system fonts that have a language's script (none is shipped). Chinese, Japanese and Korean need one; the others
// are Latin or Cyrillic, which the body font or Segoe UI / Noto Sans / DejaVu have. The font files are mapped, not read:
// a CJK font is 10-20 MB and only the glyphs drawn are touched.
struct FontFile { const char* path; int index; };
static std::vector<FontFile> cjk_fonts(UiLang l) {
#ifdef _WIN32
    switch (l) {
    case LANG_ZH_HANS: return {{"msyh.ttc", 0}, {"simhei.ttf", 0}, {"simsun.ttc", 0}};
    case LANG_ZH_HANT: return {{"msjh.ttc", 0}, {"mingliu.ttc", 0}};
    case LANG_JA: return {{"YuGothM.ttc", 0}, {"meiryo.ttc", 0}, {"msgothic.ttc", 0}};
    case LANG_KO: return {{"malgun.ttf", 0}, {"gulim.ttc", 0}};
    default: return {};
    }
#else   // Noto Sans CJK .ttc: 0 JP, 1 KR, 2 SC, 3 TC (Arch / SteamOS noto-fonts-cjk, Debian / Ubuntu fonts-noto-cjk, Fedora)
    int i = l == LANG_JA ? 0 : l == LANG_KO ? 1 : l == LANG_ZH_HANS ? 2 : l == LANG_ZH_HANT ? 3 : -1;
    if (i < 0) return {};
    static const char* const S[4] = {"JP", "KR", "SC", "TC"}; static const char* const s[4] = {"jp", "kr", "sc", "tc"};
    std::vector<FontFile> v;
    for (const char* d : {"/usr/share/fonts/noto-cjk/", "/usr/share/fonts/opentype/noto/", "/usr/share/fonts/google-noto-cjk/", "/usr/share/fonts/noto/", "/usr/share/fonts/OTF/"})
        v.push_back({strdup((std::string(d) + "NotoSansCJK-Regular.ttc").c_str()), i});
    for (const char* d : {"/usr/share/fonts/noto-cjk/", "/usr/share/fonts/opentype/noto/", "/usr/share/fonts/noto/", "/usr/share/fonts/OTF/"}) {
        v.push_back({strdup((std::string(d) + "NotoSansCJK" + s[i] + "-Regular.otf").c_str()), 0});
        v.push_back({strdup((std::string(d) + "NotoSans" + S[i] + "-Regular.otf").c_str()), 0});
    }
    if (l != LANG_KO) for (const char* p : {"/usr/share/fonts/wenquanyi/wqy-microhei/wqy-microhei.ttc", "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
                                            "/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "/usr/share/fonts/droid/DroidSansFallbackFull.ttf"}) v.push_back({p, 0});
    return v;
#endif
}
static std::string font_dir() {
#ifdef _WIN32
    char win[MAX_PATH]; GetWindowsDirectoryA(win, MAX_PATH); return std::string(win) + "\\Fonts\\";
#else
    return "";
#endif
}
static bool font_exists(const std::string& p) {
#ifdef _WIN32
    return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES;
#else
    return access(p.c_str(), R_OK) == 0;
#endif
}
static const FontFile* cjk_font(UiLang l) {   // the first installed one, cached
    static std::vector<FontFile> v[LANG_COUNT]; static int done[LANG_COUNT], found[LANG_COUNT];
    if (l < 0 || l >= LANG_COUNT) return nullptr;
    if (!done[l]) { done[l] = 1; found[l] = -1; v[l] = cjk_fonts(l);
        for (int i = 0; i < (int)v[l].size(); i++) if (font_exists(font_dir() + v[l][i].path)) { found[l] = i; break; } }
    return found[l] >= 0 ? &v[l][found[l]] : nullptr;
}
bool lang_font_available(UiLang l) { return !(l == LANG_JA || l == LANG_KO || l == LANG_ZH_HANS || l == LANG_ZH_HANT) || cjk_font(l); }
// the whole file mapped read-only for the program's life (ImGui keeps the pointer; FontDataOwnedByAtlas = false)
static void* map_font(const std::string& p, int* size) {
#ifdef _WIN32
    HANDLE f = CreateFileA(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr); if (f == INVALID_HANDLE_VALUE) return nullptr;
    LARGE_INTEGER sz; if (!GetFileSizeEx(f, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 0x7FFFFFFF) { CloseHandle(f); return nullptr; }
    HANDLE m = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr); CloseHandle(f); if (!m) return nullptr;
    void* d = MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0); CloseHandle(m);
    *size = (int)sz.QuadPart; return d;
#else
    int fd = open(p.c_str(), O_RDONLY); if (fd < 0) return nullptr;
    struct stat st; if (fstat(fd, &st) || st.st_size <= 0 || st.st_size > 0x7FFFFFFF) { close(fd); return nullptr; }
    void* d = mmap(nullptr, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0); close(fd);
    if (d == MAP_FAILED) return nullptr;
    *size = (int)st.st_size; return d;
#endif
}
static void merge_font_file(ImGuiIO& io, const std::string& p, int index) {
    int size = 0; void* d = map_font(p, &size); if (!d) return;
    ImFontConfig m; m.MergeMode = true; m.FontNo = index; m.FontDataOwnedByAtlas = false; m.OversampleH = 1;
    io.Fonts->AddFontFromMemoryTTF(d, size, 20.0f, &m);
}

void load_fonts(ImGuiIO& io) {
    ImFontConfig cfg; cfg.OversampleH = 2;
    // #138: each ImGui context has its own atlas. The Play screen's font died with its context, so it must not count
    // as this one's body font (it skipped the default font below, then the merges below hit an empty atlas: crash)
    g_fonts.body = g_fonts.head = nullptr;
    static const bool no_sys = getenv("SWR_TEST_NO_UI_FONT") != nullptr;   // test only: as if no listed body font exists
#ifdef _WIN32
    std::string dir = font_dir();
    const char* names[] = {"bahnschrift.ttf", "segoeui.ttf", "arial.ttf"};
    auto exists = [](const std::string& p) { return GetFileAttributesA(p.c_str()) != INVALID_FILE_ATTRIBUTES; };
#else   /* the system's fonts (SteamOS has Noto and DejaVu) */
    std::string dir;
    const char* names[] = {"/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/TTF/NotoSans-Regular.ttf",
                           "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf",
                           "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                           /* Fedora / Bazzite */ "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
                           "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/google-noto-vf/NotoSans[wght].ttf"};
    auto exists = [](const std::string& p) { return access(p.c_str(), R_OK) == 0; };
#endif
    for (const char* n : names) {
        std::string p = dir + n;
        if (no_sys || !exists(p)) continue;
        g_fonts.body = io.Fonts->AddFontFromFileTTF(p.c_str(), 20.0f, &cfg);
        if (g_fonts.body) break;
    }
    if (!g_fonts.body) g_fonts.body = io.Fonts->AddFontDefault();
    g_fonts.head = g_fonts.body;
    if (!g_fonts.body || io.Fonts->Fonts.Size == 0) return;   // nothing to merge into (ImGui then uses its own font)
#ifdef _WIN32
    // a symbol font for arrows and prompt glyphs, merged into the body font
    std::string sym = dir + "seguisym.ttf";
    if (exists(sym)) { ImFontConfig m; m.MergeMode = true; io.Fonts->AddFontFromFileTTF(sym.c_str(), 20.0f, &m); }
#else   // DejaVu has the arrows and shapes Noto Sans lacks (the Play screen's "CHANGE ▸")
    for (const char* sym : {"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                            "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf"})
        if (exists(sym)) { ImFontConfig m; m.MergeMode = true; io.Fonts->AddFontFromFileTTF(sym, 20.0f, &m); break; }
#endif
    // Chinese, Japanese and Korean from the system's fonts, the UI language's first (Chinese and Japanese draw the same
    // characters differently), then the others for the language list's own names; Cyrillic for Russian if the body
    // font lacks it (Segoe UI; on Linux Noto Sans / DejaVu above have it)
    UiLang order[5] = {g_lang_req, LANG_ZH_HANS, LANG_JA, LANG_ZH_HANT, LANG_KO};
    for (int i = 0; i < 5; i++) {
        bool dup = false; for (int j = 0; j < i; j++) if (order[j] == order[i]) dup = true;
        const FontFile* f = dup ? nullptr : cjk_font(order[i]);
        if (f) merge_font_file(io, font_dir() + f->path, f->index);
    }
#ifdef _WIN32
    { std::string seg = dir + "segoeui.ttf"; if (exists(seg)) merge_font_file(io, seg, 0); }
#endif
    g_fonts.head = g_fonts.body;
}

void apply_style(float scale) {
    g_scale = scale;
    ImGuiStyle st;
    ImGui::StyleColorsDark(&st);
    st.WindowRounding = 0; st.FrameRounding = 2; st.GrabRounding = 2; st.ScrollbarRounding = 2; st.ChildRounding = 0;
    st.WindowBorderSize = 0; st.FrameBorderSize = 0; st.ScrollbarSize = 10;
    st.ItemSpacing = ImVec2(10, 6); st.WindowPadding = ImVec2(0, 0); st.FramePadding = ImVec2(10, 6);
    ImVec4* c = st.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0, 0, 0, 0); c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_Text] = ImGui::ColorConvertU32ToFloat4(C_TEXT); c[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(C_DIM);
    c[ImGuiCol_FrameBg] = ImVec4(0.06f, 0.11f, 0.19f, 0.9f); c[ImGuiCol_FrameBgHovered] = ImVec4(0.09f, 0.17f, 0.28f, 1);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0); c[ImGuiCol_ScrollbarGrab] = ImVec4(0.25f, 0.84f, 1, 0.25f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.25f, 0.84f, 1, 0.5f); c[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.25f, 0.84f, 1, 0.7f);
    c[ImGuiCol_NavCursor] = ImVec4(0, 0, 0, 0);   // our rows draw their own focus
    c[ImGuiCol_Button] = ImVec4(0.07f, 0.13f, 0.22f, 1); c[ImGuiCol_ButtonHovered] = ImVec4(0.12f, 0.22f, 0.36f, 1);
    c[ImGuiCol_ButtonActive] = ImVec4(0.886f, 0.118f, 0.173f, 1); c[ImGuiCol_PopupBg] = ImVec4(0.03f, 0.06f, 0.1f, 0.97f);
    c[ImGuiCol_Border] = ImGui::ColorConvertU32ToFloat4(C_LINE); c[ImGuiCol_InputTextCursor] = ImGui::ColorConvertU32ToFloat4(C_CYAN);
    st.ScaleAllSizes(scale);
    st.FontScaleDpi = scale;
    ImGui::GetStyle() = st;
}

// ---------------------------------------------------------------- navigation
const char* const NAV_NAMES[NAV_COUNT] = {"Confirm", "Back", "Previous page", "Next page", "Play / home"};
const int NAV_DEFAULT[NAV_COUNT] = {1, 0, 6, 7, 10};
const char* const POSITION_NAMES[16] = {"Right face button", "Bottom face button", "Top face button", "Left face button",
    "Left stick click", "Right stick click", "Left shoulder", "Right shoulder", "Left trigger", "Right trigger",
    "Start / +", "Back / -", "D-pad left", "D-pad up", "D-pad right", "D-pad down"};

bool Nav::valid() const {   // previous / next / play may be unbound (-1): nav_game_layout took their button
    for (int i = 0; i < NAV_COUNT; i++) {
        if (bind[i] < (i < NAV_PREV ? 0 : -1) || bind[i] > 11) return false;
        for (int j = 0; j < i; j++) if (bind[i] >= 0 && bind[i] == bind[j]) return false;
    }
    return true;
}

extern "C" { void prompts_parse_map(const char*, int[16]); int prompts_position(int, const int[16], int); }   // runtime prompts.c
void nav_game_layout(int b[NAV_COUNT], int menu_swap, const char* controller_map) {
    int map[16]; prompts_parse_map(controller_map, map);
    int c = prompts_position(0, map, menu_swap), k = prompts_position(1, map, menu_swap);   // the game's A and B (swapped: B and A)
    if (c < 0 || c > 11) c = menu_swap ? 1 : 0;
    if (k < 0 || k > 11 || k == c) k = c == 0 ? 1 : 0;
    b[NAV_CONFIRM] = c; b[NAV_BACK] = k;
    for (int i = NAV_PREV; i < NAV_COUNT; i++) if (b[i] == c || b[i] == k) b[i] = (NAV_DEFAULT[i] != c && NAV_DEFAULT[i] != k) ? NAV_DEFAULT[i] : -1;
}

void Nav::update(unsigned long long phys, int lx, int ly, double now) {
    int d = 0;
    if ((phys >> 13 & 1) || ly > 18000) d = 1;
    else if ((phys >> 15 & 1) || ly < -18000) d = 2;
    else if ((phys >> 12 & 1) || lx < -18000) d = 3;
    else if ((phys >> 14 & 1) || lx > 18000) d = 4;
    up = down = left = right = false;
    bool fire = false;
    if (d != pdir) { pdir = d; rep = 0; if (d) { fire = true; next_rep = now + 0.38; } }
    else if (d && now >= next_rep) { fire = true; rep++; next_rep = now + 0.09; }
    if (fire) { up = d == 1; down = d == 2; left = d == 3; right = d == 4; }
    // ZL / ZR page through long lists, unless a menu action is set to one of them
    bool zl_free = true, zr_free = true; for (int i = 0; i < NAV_COUNT; i++) { if (bind[i] == 8) zl_free = false; if (bind[i] == 9) zr_free = false; }
    int pg = (zl_free && (phys >> 8 & 1)) ? -1 : (zr_free && (phys >> 9 & 1)) ? 1 : 0;
    page = 0;
    if (pg != ppage) { ppage = pg; if (pg) { page = pg; next_page = now + 0.4; } }
    else if (pg && now >= next_page) { page = pg; next_page = now + 0.15; }
    unsigned long long pressed = phys & ~prev, released = prev & ~phys; prev = phys;
    // + and - (positions 10, 11) act when released, and never when both were held: holding them together is the reset gesture,
    // which must work even when Confirm or Back is bound to one of them
    const unsigned long long PM = (1ull << 10) | (1ull << 11);
    if ((phys & PM) == PM) pm_chord = true;
    unsigned long long trig = (pressed & ~PM) | (pm_chord ? 0 : (released & PM));
    if (!(phys & PM)) pm_chord = false;
    for (int i = 0; i < NAV_COUNT; i++) act[i] = enabled && bind[i] >= 0 && (trig >> bind[i] & 1);
    if (!enabled) { up = down = left = right = false; page = 0; }
    if (phys || lx > 18000 || lx < -18000 || ly > 18000 || ly < -18000) any_pad = true;
}

void Nav::feed_imgui(ImGuiIO& io) {
    // ImGui's own gamepad nav moves focus; we send it a short press for each step (repeat is ours)
    (void)io;   // up/down go through nav_move (ImGui's own gamepad nav is not used)
}

bool Nav::reset_hold(double now, unsigned long long phys) {
    bool both = (phys >> 10 & 1) && (phys >> 11 & 1);
    if (!both) { reset_t0 = 0; return false; }
    if (reset_t0 == 0) reset_t0 = now;
    if (now - reset_t0 >= 3.0) { for (int i = 0; i < NAV_COUNT; i++) bind[i] = NAV_DEFAULT[i]; enabled = true; reset_t0 = now + 1e9; return true; }
    return false;
}

std::string bindings_to_string(const int b[NAV_COUNT]) {
    std::string s; for (int i = 0; i < NAV_COUNT; i++) { if (i) s += ","; s += std::to_string(b[i]); } return s;
}
bool bindings_from_string(const char* s, int b[NAV_COUNT]) {
    int v[NAV_COUNT]; const char* p = s;
    for (int i = 0; i < NAV_COUNT; i++) {
        char* e; long x = strtol(p, &e, 10); if (e == p || x < (i < NAV_PREV ? 0 : -1) || x > 11) return false; v[i] = (int)x;   // -1 = None, as Nav::valid
        p = e; if (i < NAV_COUNT - 1) { if (*p != ',') return false; p++; }
    }
    for (int i = 0; i < NAV_COUNT; i++) for (int j = 0; j < i; j++) if (v[i] >= 0 && v[i] == v[j]) return false;
    memcpy(b, v, sizeof v); return true;
}

PromptStyle prompt_style_from(const char* s) {
    if (!s) return PROMPT_AUTO;
    if (!_stricmp(s, "xbox")) return PROMPT_XBOX; if (!_stricmp(s, "playstation")) return PROMPT_PS;
    if (!_stricmp(s, "nintendo")) return PROMPT_NINTENDO; if (!_stricmp(s, "positions")) return PROMPT_POSITIONS;
    return PROMPT_AUTO;
}
const char* prompt_style_key(PromptStyle p) {
    switch (p) { case PROMPT_XBOX: return "xbox"; case PROMPT_PS: return "playstation"; case PROMPT_NINTENDO: return "nintendo";
                 case PROMPT_POSITIONS: return "positions"; default: return "auto"; }
}
PromptStyle prompt_resolve(PromptStyle p, const char* name) {
    if (p != PROMPT_AUTO) return p;
    std::string n = name ? name : ""; for (auto& ch : n) ch = (char)tolower((unsigned char)ch);
    auto has = [&](const char* k) { return n.find(k) != std::string::npos; };
    if (has("dualsense") || has("dualshock") || has("playstation") || has("ps4") || has("ps5") || has("ps3")) return PROMPT_PS;
    if (has("nintendo") || has("switch") || has("joy-con") || has("pro controller")) return PROMPT_NINTENDO;
    return PROMPT_XBOX;   // XInput pads and unknown ones
}

void draw_prompt(ImDrawList* dl, ImVec2 c, float r, int pos, PromptStyle style) {
    static const char* XB[16] = {"B", "A", "Y", "X", "LS", "RS", "LB", "RB", "LT", "RT", "Menu", "View", "<", "^", ">", "v"};
    static const char* NT[16] = {"A", "B", "X", "Y", "LS", "RS", "L", "R", "ZL", "ZR", "+", "-", "<", "^", ">", "v"};
    static const ImU32 XC[4] = {IM_COL32(230, 70, 70, 255), IM_COL32(110, 200, 80, 255), IM_COL32(240, 200, 60, 255), IM_COL32(70, 140, 240, 255)};
    if (pos < 4 && style == PROMPT_PS) {
        dl->AddCircleFilled(c, r, IM_COL32(20, 26, 40, 255)); dl->AddCircle(c, r, IM_COL32(200, 210, 225, 255), 0, 1.5f);
        float s = r * 0.48f; ImU32 col;
        switch (pos) {
        case 0: col = IM_COL32(240, 90, 90, 255); dl->AddCircle(c, s, col, 0, 2); break;   // circle
        case 1: col = IM_COL32(110, 160, 240, 255); dl->AddLine({c.x - s, c.y - s}, {c.x + s, c.y + s}, col, 2); dl->AddLine({c.x - s, c.y + s}, {c.x + s, c.y - s}, col, 2); break;
        case 2: col = IM_COL32(80, 210, 170, 255); dl->AddTriangle({c.x, c.y - s}, {c.x + s, c.y + s * 0.8f}, {c.x - s, c.y + s * 0.8f}, col, 2); break;
        default: col = IM_COL32(230, 120, 200, 255); dl->AddRect({c.x - s * 0.8f, c.y - s * 0.8f}, {c.x + s * 0.8f, c.y + s * 0.8f}, col, 0, 0, 2); break;
        }
        return;
    }
    const char* t = style == PROMPT_NINTENDO ? NT[pos] : style == PROMPT_PS ? (pos == 6 ? "L1" : pos == 7 ? "R1" : pos == 8 ? "L2" : pos == 9 ? "R2" : pos == 10 ? "Opt" : pos == 11 ? "Share" : pos == 4 ? "L3" : pos == 5 ? "R3" : NT[pos])
                  : style == PROMPT_POSITIONS ? (pos == 0 ? "E" : pos == 1 ? "S" : pos == 2 ? "N" : pos == 3 ? "W" : XB[pos]) : XB[pos];
    bool face = pos < 4;
    ImVec2 ts = ImGui::CalcTextSize(t);
    float w = std::max(r * 2, ts.x * 0.8f + r);
    ImU32 fg = face && style == PROMPT_XBOX ? XC[pos] : IM_COL32(225, 232, 242, 255);
    if (face) { dl->AddCircleFilled(c, r, IM_COL32(20, 26, 40, 255)); dl->AddCircle(c, r, fg, 0, 1.5f); }
    else dl->AddRectFilled({c.x - w / 2, c.y - r * 0.8f}, {c.x + w / 2, c.y + r * 0.8f}, IM_COL32(30, 40, 60, 255), r * 0.35f);
    float fs = ImGui::GetFontSize() * (face ? 0.8f : 0.7f);
    ImVec2 t2 = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, t);
    dl->AddText(ImGui::GetFont(), fs, {c.x - t2.x / 2, c.y - t2.y / 2}, fg, t);
}

float prompt_bar(const std::vector<std::pair<int, const char*>>& items, PromptStyle style, ImVec2 p, ImDrawList* dl) {
    if (!dl) dl = ImGui::GetWindowDrawList(); float x = p.x, r = S(13);
    for (auto& it : items) {
        if (it.first < 0 || it.first > 15) continue;   // an unbound action (nav_game_layout)
        draw_prompt(dl, {x + r, p.y + r}, r, it.first, style); x += r * 2 + S(8);
        const char* lb = T(it.second);
        dl->AddText({x, p.y + r - ImGui::GetFontSize() / 2}, C_TEXT, lb);
        x += *lb ? ImGui::CalcTextSize(lb).x + S(26) : -S(4);   // no label: the next prompt right beside it (ZL ZR Page)
    }
    return x - p.x;
}

// ---------------------------------------------------------------- drawing
void chamfer_rect(ImDrawList* dl, ImVec2 a, ImVec2 b, float cut, ImU32 fill, ImU32 border, float thick) {
    ImVec2 pts[6] = {{a.x + cut, a.y}, {b.x, a.y}, {b.x, b.y - cut}, {b.x - cut, b.y}, {a.x, b.y}, {a.x, a.y + cut}};
    if (fill) dl->AddConvexPolyFilled(pts, 6, fill);
    if (border) dl->AddPolyline(pts, 6, border, ImDrawFlags_Closed, thick);
}

void background(ImDrawList* dl, ImVec2 a, ImVec2 b, float t, bool translucent) {
    float w = b.x - a.x, h = b.y - a.y;
    if (translucent) dl->AddRectFilled(a, b, IM_COL32(2, 5, 10, 205));
    else dl->AddRectFilledMultiColor(a, b, C_BG1, C_BG0, C_BG0, C_BG1);
    // a faint hexagonal lattice
    float hs = S(46), hx = hs * 1.732f;
    for (int row = -1; row * hs * 1.5f < h + hs; row++)
        for (int col = -1; col * hx < w + hx; col++) {
            ImVec2 c(a.x + col * hx + (row & 1) * hx / 2, a.y + row * hs * 1.5f);
            ImVec2 pts[6];
            for (int k = 0; k < 6; k++) { float an = 3.14159f / 3 * k + 3.14159f / 6; pts[k] = {c.x + cosf(an) * hs, c.y + sinf(an) * hs}; }
            float dx = (c.x - a.x) / w; int alpha = (int)(10 + 14 * dx);
            dl->AddPolyline(pts, 6, IM_COL32(64, 214, 255, alpha), ImDrawFlags_Closed, 1.0f);
        }
    // scanner rings on the right, slowly turning
    ImVec2 rc(a.x + w * 0.80f, a.y + h * 0.42f); float R = h * 0.42f;
    for (int i = 0; i < 3; i++) {
        float r = R * (0.55f + 0.22f * i), s = t * (0.10f + 0.05f * i) * (i & 1 ? -1 : 1);
        dl->PathArcTo(rc, r, s, s + 4.2f, 64); dl->PathStroke(IM_COL32(64, 214, 255, 26 + 8 * i), 0, S(1.5f));
        dl->PathArcTo(rc, r, s + 4.6f, s + 5.6f, 24); dl->PathStroke(IM_COL32(226, 30, 44, 46), 0, S(2.0f));
    }
    // a light streak and a vignette
    dl->AddRectFilledMultiColor({a.x, a.y + h * 0.70f}, {b.x, a.y + h * 0.70f + S(2)}, IM_COL32(226, 30, 44, 0), IM_COL32(226, 30, 44, 60),
                                IM_COL32(226, 30, 44, 60), IM_COL32(226, 30, 44, 0));
    dl->AddRectFilledMultiColor(a, {b.x, a.y + h * 0.18f}, IM_COL32(0, 0, 0, 150), IM_COL32(0, 0, 0, 150), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0));
    dl->AddRectFilledMultiColor({a.x, b.y - h * 0.2f}, b, IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 170), IM_COL32(0, 0, 0, 170));
}

static void spaced_text(ImDrawList* dl, ImVec2 p, float size, ImU32 col, const char* s, float spacing, bool bold) {
    ImFont* f = ImGui::GetFont();
    for (const char* c = s; *c;) {   // one character at a time (UTF-8: CJK and accented letters are several bytes)
        unsigned cp; int n = ImTextCharFromUtf8(&cp, c, nullptr); if (n <= 0) n = 1;
        std::string ch(c, (size_t)n); c += n;
        dl->AddText(f, size, p, col, ch.c_str());
        if (bold) dl->AddText(f, size, {p.x + size * 0.03f, p.y}, col, ch.c_str());
        p.x += f->CalcTextSizeA(size, FLT_MAX, 0, ch.c_str()).x + (cp >= 0x2E80 ? spacing * 0.3f : spacing);   // CJK: already wide
    }
}

void logo(ImDrawList* dl, ImVec2 pos, float size, bool tag) {
    spaced_text(dl, pos, size, C_TEXT, "METROID", size * 0.10f, true);
    spaced_text(dl, {pos.x, pos.y + size * 0.95f}, size * 1.25f, C_RED, "DREAD", size * 0.14f, true);
    if (tag) spaced_text(dl, {pos.x + size * 0.04f, pos.y + size * 2.35f}, size * 0.30f, C_CYAN, T("RECOMPILED FOR PC"), size * 0.08f, false);
}

void page_title(const char* title, const char* sub) {
    title = T(title); sub = T(sub);
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 p = ImGui::GetCursorScreenPos();
    float fs = S(40);
    spaced_text(dl, p, fs, C_TEXT, title, S(3), true);
    dl->AddRectFilled({p.x, p.y + fs + S(8)}, {p.x + S(60), p.y + fs + S(11)}, C_RED);
    dl->AddLine({p.x + S(66), p.y + fs + S(9.5f)}, {p.x + S(420), p.y + fs + S(9.5f)}, C_CYAN_DIM, S(1));
    ImGui::Dummy({1, fs + S(18)});
    if (sub && *sub) { ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(C_DIM)); ImGui::TextWrapped("%s", sub); ImGui::PopStyleColor(); }
    ImGui::Dummy({1, S(10)});
}

void section(const char* title) {
    title = T(title);
    ImGui::Dummy({1, S(10)});
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 p = ImGui::GetCursorScreenPos();
    float w = ImGui::GetContentRegionAvail().x;
    dl->AddRectFilled({p.x, p.y + S(4)}, {p.x + S(4), p.y + S(22)}, C_CYAN);
    spaced_text(dl, {p.x + S(14), p.y}, S(19), C_CYAN, title, S(2), false);
    dl->AddLine({p.x, p.y + S(30)}, {p.x + w, p.y + S(30)}, C_LINE, 1);
    ImGui::Dummy({1, S(36)});
}

static void note_text(const char* s, ImU32 col);
void help_text(const char* s) { note_text(s, C_DIM); }

bool row_button_list(const char* id, std::string& list) {
    static const char* const N[][2] = {{"a", "A"}, {"b", "B (jump)"}, {"x", "X"}, {"y", "Y (shoot)"}, {"l", "L (free aim)"}, {"r", "R (missiles)"},
                                       {"zl", "ZL"}, {"zr", "ZR"}, {"lstick", "Left stick click"}, {"rstick", "Right stick click"}};
    const int n = (int)(sizeof N / sizeof N[0]); bool on[sizeof N / sizeof N[0]] = {}, ch = false;
    for (size_t p = 0; p <= list.size();) {
        size_t e = list.find(',', p); if (e == std::string::npos) e = list.size();
        std::string t = list.substr(p, e - p); t.erase(0, t.find_first_not_of(' ')); t.erase(t.find_last_not_of(' ') + 1);
        for (char& c : t) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        for (int i = 0; i < n; i++) if (t == N[i][0]) on[i] = true;
        p = e + 1;
    }
    for (int i = 0; i < n; i++) if (row_bool(fmt("%s%d", id, i).c_str(), T(N[i][1]), &on[i])) ch = true;
    if (ch) { list.clear(); for (int i = 0; i < n; i++) if (on[i]) { if (!list.empty()) list += ","; list += N[i][0]; } }
    return ch;
}
void warn_text(const char* s) { note_text(s, C_RED_HI); }
static void note_text(const char* s, ImU32 col) {
    s = T(s);
    ImGui::Indent(S(18)); ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(col));
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - S(18));
    ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 0.86f); ImGui::TextUnformatted(s); ImGui::PopFont();
    ImGui::PopTextWrapPos(); ImGui::PopStyleColor(); ImGui::Unindent(S(18)); ImGui::Dummy({1, S(4)});
}

// ---------------------------------------------------------------- our own up/down navigation
struct NavItem { ImGuiID id; ImRect r; ImGuiWindow* w; bool value; };
static std::vector<NavItem> g_nav_items;
void nav_frame_begin() { g_nav_items.clear(); }

// IDs used in the current frame of the current ImGui context (the Play screen and the in-game menu have their own)
static ImGuiContext* g_ids_ctx; static int g_ids_frame = -1;
static std::vector<std::pair<ImGuiID, int>> g_ids;
static void dup_report(const char* id, int n) {
    if (!getenv("SWR_FE_TEST")) return;
    static std::vector<std::string> said; std::string k = std::string(id) + "#" + std::to_string(n);
    for (auto& s : said) if (s == k) return;
    said.push_back(k);
    fprintf(stderr, "ui duplicate id: \"%s\" used %d times in one frame (window %s)\n", id, n + 1, ImGui::GetCurrentWindow()->Name);
    const char* rp = getenv("SWR_FE_RESULT"); FILE* f = rp ? fopen(rp, "a") : nullptr;
    if (f) { fprintf(f, "ui duplicate id: \"%s\" used %d times in one frame (window %s)\n", id, n + 1, ImGui::GetCurrentWindow()->Name); fclose(f); }
}
bool ui_button(const char* id, ImVec2 size, int flags) {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx != g_ids_ctx || ctx->FrameCount != g_ids_frame) { g_ids_ctx = ctx; g_ids_frame = ctx->FrameCount; g_ids.clear(); }
    ImGuiID base = ImGui::GetID(id); int n = 0;
    for (auto& e : g_ids) if (e.first == base) { n = ++e.second; break; }
    if (!n) { g_ids.push_back({base, 0}); return ImGui::InvisibleButton(id, size, flags); }
    dup_report(id, n);
    ImGui::PushID(n); bool c = ImGui::InvisibleButton(id, size, flags); ImGui::PopID();   // its own ID: stable while the order is
    return c;
}
static bool item_disabled() { return (ImGui::GetCurrentContext()->CurrentItemFlags & ImGuiItemFlags_Disabled) != 0; }   // SwrUi.disabled
void nav_item(bool value) { if (item_disabled()) return; g_nav_items.push_back({ImGui::GetItemID(), ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), ImGui::GetCurrentWindow(), value}); }
int nav_accel(int rep) { return rep >= 20 ? 10 : rep >= 8 ? 4 : 1; }
static const NavItem* nav_cur() {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    for (auto& it : g_nav_items) if (it.id == g.NavId) return &it;
    return nullptr;
}
static void nav_focus(const NavItem* best) {
    ImGuiContext& g = *ImGui::GetCurrentContext();
    ImGui::FocusWindow(best->w); ImGui::SetFocusID(best->id, best->w);
    best->w->NavRectRel[0] = ImGui::WindowRectAbsToRel(best->w, best->r);
    g.NavCursorVisible = true;
    // keep the focused row in view, with some of the rows around it
    ImRect v = best->r; v.Min.y -= S(70); v.Max.y += S(70);
    ImGui::ScrollToRect(best->w, v, ImGuiScrollFlags_KeepVisibleEdgeY);
}
// The right stick scrolls the pane with the focus (or under the mouse) by dy pixels (+ = down); after the frame, like
// nav_after. A focused row that scrolls out of view hands the focus to the nearest row still in view, so up / down go
// on from what the player sees
void nav_scroll(float dy) {
    if (dy == 0) return;
    ImGuiContext& g = *ImGui::GetCurrentContext();
    const NavItem* cur = nav_cur();
    ImGuiWindow* w = cur ? cur->w : g.HoveredWindow ? g.HoveredWindow : g.NavWindow;
    while (w && w->ScrollMax.y <= 0 && (w->Flags & ImGuiWindowFlags_ChildWindow)) w = w->ParentWindow;   // a pane that scrolls
    if (!w || w->ScrollMax.y <= 0) return;
    float y = ImClamp(w->Scroll.y + dy, 0.0f, w->ScrollMax.y); dy = y - w->Scroll.y;
    if (dy == 0) return;
    ImGui::SetScrollY(w, y);
    if (!cur || cur->w != w) return;
    ImRect clip = w->InnerClipRect; ImRect r = cur->r; r.Translate({0, -dy});
    if (r.Min.y >= clip.Min.y && r.Max.y <= clip.Max.y) return;
    const NavItem* best = nullptr; float bd = 1e30f;
    for (auto& it : g_nav_items) {
        if (it.w != w) continue;
        ImRect q = it.r; q.Translate({0, -dy});
        if (q.Min.y < clip.Min.y || q.Max.y > clip.Max.y) continue;
        float d = fabsf((q.Min.y + q.Max.y) / 2 - (r.Min.y + r.Max.y) / 2);
        if (d < bd) { bd = d; best = &it; }
    }
    if (!best) return;
    ImGui::SetFocusID(best->id, w); w->NavRectRel[0] = ImGui::WindowRectAbsToRel(w, best->r);   // no ScrollToRect: the stick scrolls
}
float nav_stick_scroll(int ry, float dt) {   // ry: the right stick's up (+) / down (-), -32767..32767 -> pixels (+ = down)
    if (ry > -8000 && ry < 8000) return 0;
    float v = (ry - (ry > 0 ? 8000 : -8000)) / 24767.0f; v = ImClamp(v, -1.0f, 1.0f);
    return -v * fabsf(v) * S(2000) * dt;   // up to 2000 px/s at 1080p, gentle near the centre
}
// how far apart two items are sideways: 0 when they overlap; among overlapping ones the left-most wins (a full-width row
// above RETURN TO GAME / QUIT GAME goes to RETURN TO GAME)
static float nav_dx(const NavItem* a, const NavItem& b) {
    float g = std::max(0.0f, std::max(b.r.Min.x - a->r.Max.x, a->r.Min.x - b.r.Max.x));
    return g + b.r.Min.x * 0.001f;
}
// the nearest item strictly below (dir +1) / above (-1) the given one, the one most in line first; null at the end
static const NavItem* nav_step(const NavItem* cur, int dir) {
    const NavItem* best = nullptr; float best_score = 1e30f;
    for (auto& it : g_nav_items) {
        if (it.id == cur->id) continue;
        // into another window (list <-> the menu's buttons under it) only to rows scrolled into view: rows scrolled out
        // below the list lie lower on screen than those buttons
        if (it.w != cur->w && !it.r.Overlaps(it.w->InnerClipRect)) continue;
        float gap = dir > 0 ? it.r.Min.y - cur->r.Max.y : cur->r.Min.y - it.r.Max.y;   // rows strictly below / above
        if (gap < -2) continue;
        float score = (gap < 0 ? 0 : gap) * 4 + nav_dx(cur, it);   // nearest row first, then the one most in line
        if (score < best_score) { best_score = score; best = &it; }
    }
    return best;
}
// past the end: the top-most item (going down) / the bottom-most (going up), the one most in line with the current one
static const NavItem* nav_wrap(const NavItem* cur, int dir) {
    const NavItem* best = nullptr;
    for (auto& it : g_nav_items) {
        if (!best) { best = &it; continue; }
        float y = dir > 0 ? it.r.Min.y : -it.r.Max.y, by = dir > 0 ? best->r.Min.y : -best->r.Max.y;
        if (y < by - 2) best = &it;
        else if (y < by + 2 && cur && nav_dx(cur, it) < nav_dx(cur, *best)) best = &it;
    }
    return best;
}
void nav_move(int dir) {
    if (!dir || g_nav_items.empty()) return;
    const NavItem* cur = nav_cur();
    const NavItem* best = cur ? nav_step(cur, dir) : &g_nav_items[dir > 0 ? 0 : g_nav_items.size() - 1];
    if (!best) best = nav_wrap(cur, dir);
    if (best) nav_focus(best);
}
void nav_after(int vdir, bool left, bool right, int page) {
    if (g_nav_items.empty()) return;
    if (vdir) { nav_move(vdir); return; }
    const NavItem* cur = nav_cur();
    if ((left || right) && cur && !cur->value) {   // buttons and tiles side by side: left / right moves between them
        int d = right ? 1 : -1; const NavItem* best = nullptr; float cy = (cur->r.Min.y + cur->r.Max.y) / 2, bs = 1e30f;
        for (auto& it : g_nav_items) {
            if (it.id == cur->id || it.r.Max.y < cur->r.Min.y + 2 || it.r.Min.y > cur->r.Max.y - 2) continue;   // same line only
            float gap = d > 0 ? it.r.Min.x - cur->r.Max.x : cur->r.Min.x - it.r.Max.x;
            if (gap < -2) continue;
            float s = (gap < 0 ? 0 : gap) + fabsf((it.r.Min.y + it.r.Max.y) / 2 - cy) * 4;
            if (s < bs) { bs = s; best = &it; }
        }
        if (best) nav_focus(best);
        return;
    }
    if (page && cur) {   // about a screenful of rows, stopping at the first / last instead of wrapping
        float target = cur->w->InnerRect.GetHeight() * 0.8f, moved = 0;
        const NavItem* at = cur;
        while (moved < target) {
            const NavItem* n = nav_step(at, page); if (!n) break;
            moved += fabsf(n->r.Min.y - at->r.Min.y); at = n;
        }
        if (at != cur) nav_focus(at);
    }
}

// a page or tab just opened: its first row (or big button) takes the focus, so the controller starts there
static void take_focus_if_first() {
    if (!g_focus_first || item_disabled()) return;   // a disabled row passes the focus on to the next one
    g_focus_first = false;
    ImGuiWindow* w = ImGui::GetCurrentWindow(); ImGui::FocusWindow(w); ImGui::SetFocusID(ImGui::GetItemID(), w);
    ImGui::GetCurrentContext()->NavCursorVisible = true;
}

// one option row: returns its rect; focus drawn here
static bool row_begin(const char* id, const char* label, const char* tag, ImRect& r, bool& focused, bool& clicked, float h = 0, bool value = true) {
    float w = ImGui::GetContentRegionAvail().x; if (h <= 0) h = S(48);
    ImVec2 p = ImGui::GetCursorScreenPos(); label = T(label); tag = T(tag);
    clicked = ui_button(id, {w, h});
    take_focus_if_first(); nav_item(value);
    bool dis = item_disabled();   // greyed out: no focus, no hover, no presses
    focused = !dis && ImGui::IsItemFocused(); bool hovered = !dis && ImGui::IsItemHovered(); if (dis) clicked = false;
    r = ImRect(p, {p.x + w, p.y + h});
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (focused || hovered) {
        dl->AddRectFilledMultiColor(r.Min, r.Max, IM_COL32(64, 214, 255, focused ? 46 : 22), IM_COL32(64, 214, 255, 6),
                                    IM_COL32(64, 214, 255, 6), IM_COL32(64, 214, 255, focused ? 46 : 22));
        if (focused) { dl->AddRectFilled(r.Min, {r.Min.x + S(4), r.Max.y}, C_RED); dl->AddRect(r.Min, r.Max, C_CYAN_DIM, 0, 0, 1); }
    } else dl->AddLine({r.Min.x, r.Max.y - 1}, {r.Max.x, r.Max.y - 1}, IM_COL32(52, 96, 128, 50), 1);
    float ty = r.Min.y + (h - ImGui::GetFontSize()) / 2;
    dl->AddText({r.Min.x + S(18), ty}, focused ? IM_COL32(255, 255, 255, 255) : C_TEXT, label);
    if (tag && *tag) {
        float lw = ImGui::CalcTextSize(label).x; float fs = ImGui::GetFontSize() * 0.68f;
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, tag);
        ImVec2 tp(r.Min.x + S(30) + lw, r.Min.y + (h - ts.y) / 2 - S(2));
        dl->AddRect({tp.x - S(5), tp.y - S(2)}, {tp.x + ts.x + S(5), tp.y + ts.y + S(2)}, C_WARN, S(3), 0, 1);
        dl->AddText(ImGui::GetFont(), fs, tp, C_WARN, tag);
    }
    return true;
}

static void arrows_value(ImDrawList* dl, const ImRect& r, const char* value, bool focused, float wv) {
    float h = r.GetHeight(); float x1 = r.Max.x - S(16), x0 = x1 - wv;
    ImU32 ac = focused ? C_RED : C_DIM;
    float cy = r.Min.y + h / 2, a = S(6);
    dl->AddTriangleFilled({x0, cy}, {x0 + a, cy - a}, {x0 + a, cy + a}, ac);
    dl->AddTriangleFilled({x1, cy}, {x1 - a, cy - a}, {x1 - a, cy + a}, ac);
    // a text wider than the box: smaller, and past that cut off at the right arrow, never over the arrows
    float fs = ImGui::GetFontSize(), room = wv - 2 * a - S(12); ImVec2 ts = ImGui::CalcTextSize(value);
    if (ts.x > room) { fs *= std::max(0.65f, room / ts.x); ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, value); }
    dl->PushClipRect({x0 + a, r.Min.y}, {x1 - a, r.Max.y}, true);
    dl->AddText(ImGui::GetFont(), fs, {std::max(x0 + a + S(6), (x0 + x1) / 2 - ts.x / 2), cy - ts.y / 2}, focused ? C_CYAN : C_TEXT, value);
    dl->PopClipRect();
}

bool row_bool(const char* id, const char* label, bool* v, const char* tag) {
    ImRect r; bool f, c; row_begin(id, label, tag, r, f, c);
    bool ch = false;
    if (c || (f && (g_row.pad_left || g_row.pad_right || g_row.confirm))) { *v = !*v; ch = true; }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = r.GetHeight(), sw = S(52), sh = S(24); ImVec2 a(r.Max.x - S(16) - sw, r.Min.y + (h - sh) / 2);
    dl->AddRectFilled(a, {a.x + sw, a.y + sh}, *v ? IM_COL32(226, 30, 44, 200) : IM_COL32(30, 44, 66, 255), sh / 2);
    dl->AddRect(a, {a.x + sw, a.y + sh}, *v ? C_RED_HI : C_LINE, sh / 2, 0, 1);
    float kx = *v ? a.x + sw - sh / 2 : a.x + sh / 2;
    dl->AddCircleFilled({kx, a.y + sh / 2}, sh / 2 - S(3), *v ? IM_COL32(255, 255, 255, 255) : C_DIM);
    const char* t = T(*v ? "ON" : "OFF"); ImVec2 ts = ImGui::CalcTextSize(t);
    dl->AddText({a.x - ts.x - S(12), r.Min.y + (h - ts.y) / 2}, *v ? C_CYAN : C_DIM, t);
    return ch;
}

bool row_choice(const char* id, const char* label, int* idx, const std::vector<std::string>& items, const char* tag) {
    ImRect r; bool f, c; row_begin(id, label, tag, r, f, c);
    int n = (int)items.size(); bool ch = false; if (n == 0) return false;
    float wv = S(300);
    if (f && g_row.pad_left) { *idx = (*idx - 1 + n) % n; ch = true; }
    if (f && (g_row.pad_right || g_row.confirm)) { *idx = (*idx + 1) % n; ch = true; }
    if (c) { float mx = ImGui::GetIO().MousePos.x; float x0 = r.Max.x - S(16) - wv;
             if (mx < x0 + wv / 2) *idx = (*idx - 1 + n) % n; else *idx = (*idx + 1) % n; ch = true; }
    if (*idx < 0 || *idx >= n) *idx = 0;
    arrows_value(ImGui::GetWindowDrawList(), r, T(items[*idx].c_str()), f, wv);
    return ch;
}

// n steps up (or down) from v: one between two steps (set by hand) goes to the nearest step on that side first
static float slider_step(float v, float lo, float hi, float step, int n) {
    float k = (v - lo) / step, r = roundf(k);
    if (fabsf(k - r) > 0.01f) r = n < 0 ? ceilf(k) : floorf(k);
    float x = std::max(lo, std::min(hi, lo + (r + n) * step));
    return n < 0 ? std::min(v, x) : std::max(v, x);
}
bool row_slider(const char* id, const char* label, float* v, float lo, float hi, float step, const char* text, const char* tag) {
    ImRect r; bool f, c; row_begin(id, label, tag, r, f, c, S(56));
    bool ch = false; float old = *v;
    if (f && g_row.pad_left) *v = slider_step(*v, lo, hi, step, -(int)g_row.accel);
    if (f && g_row.pad_right) *v = slider_step(*v, lo, hi, step, (int)g_row.accel);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = r.GetHeight(), bw = S(380), bh = S(30);
    ImVec2 a(r.Max.x - S(16) - bw, r.Min.y + (h - bh) / 2), b(a.x + bw, a.y + bh);
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(0)) {
        float mx = ImGui::GetIO().MousePos.x;
        if (mx >= a.x - S(10)) { float t = (mx - a.x) / bw; t = t < 0 ? 0 : t > 1 ? 1 : t; *v = lo + t * (hi - lo); *v = std::max(lo, std::min(hi, roundf(*v / step) * step)); }
    }
    if (*v != old) ch = true;   // a value outside lo..hi (set by hand) stays until the player moves it
    text = T(text);
    float t = std::max(0.0f, std::min(1.0f, (*v - lo) / (hi - lo)));
    chamfer_rect(dl, a, b, S(6), IM_COL32(12, 22, 38, 255), f ? C_CYAN : C_LINE, 1);
    ImVec2 fb(a.x + (b.x - a.x) * t, b.y);
    dl->PushClipRect(a, fb, true); chamfer_rect(dl, a, b, S(6), f ? IM_COL32(226, 30, 44, 190) : IM_COL32(226, 30, 44, 120), 0); dl->PopClipRect();
    dl->AddRectFilled({fb.x - S(1.5f), a.y - S(3)}, {fb.x + S(1.5f), b.y + S(3)}, IM_COL32(255, 255, 255, 230));
    ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText({(a.x + b.x) / 2 - ts.x / 2 + 1, (a.y + b.y) / 2 - ts.y / 2 + 1}, IM_COL32(0, 0, 0, 200), text);
    dl->AddText({(a.x + b.x) / 2 - ts.x / 2, (a.y + b.y) / 2 - ts.y / 2}, IM_COL32(255, 255, 255, 255), text);
    return ch;
}

bool row_button(const char* id, const char* label, const char* value, bool primary) {
    ImRect r; bool f, c; row_begin(id, label, nullptr, r, f, c, 0, false);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (value && !*value) return c || (f && g_row.confirm);   // "": the row alone, no value shown
    const char* t = T(value ? value : "SELECT"); ImVec2 ts = ImGui::CalcTextSize(t);
    ImVec2 a(r.Max.x - S(16) - ts.x - S(28), r.Min.y + S(9)), b(r.Max.x - S(16), r.Max.y - S(9));
    chamfer_rect(dl, a, b, S(5), primary ? IM_COL32(226, 30, 44, f ? 255 : 200) : IM_COL32(20, 36, 58, 255), f ? C_CYAN : C_LINE, 1);
    dl->AddText({a.x + S(14), (a.y + b.y) / 2 - ts.y / 2}, IM_COL32(255, 255, 255, 255), t);
    return c || (f && g_row.confirm);
}

void text_fit(ImDrawList* dl, ImVec2 c, float w, ImU32 col, const char* t) {
    float fs = ImGui::GetFontSize(); ImVec2 ts = ImGui::CalcTextSize(t);
    if (ts.x > w && ts.x > 0) { fs *= w / ts.x; ts.x = w; }
    dl->AddText(ImGui::GetFont(), fs, {c.x - ts.x / 2, c.y - fs / 2}, col, t);
}

int row_chips(const char* id, const char* label, const std::vector<std::string>& items, int active, const char* tag, int before) {
    ImRect r; bool f, c; row_begin(id, label, tag, r, f, c); label = T(label); tag = T(tag);
    int n = (int)items.size(); if (n == 0) return -1;
    int pick = -1;
    if (before < 0) before = 0;
    if (f && g_row.pad_left) pick = ((active < 0 ? before : active) - 1 + n) % n;
    if (f && (g_row.pad_right || g_row.confirm)) pick = (active < 0 ? before : active + 1) % n;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float gap = S(6), x1 = r.Max.x - S(16), x0 = r.Min.x + S(30) + ImGui::CalcTextSize(label).x + (tag && *tag ? S(90) : 0);
    float cw = std::min(S(82), (x1 - x0 - gap * (n - 1)) / n); if (cw < S(40)) cw = S(40);
    // a longer translation makes its own chip wider while the row has room for it, else its text smaller
    std::vector<float> ws(n, cw); float total = gap * (n - 1);
    for (int i = 0; i < n; i++) { ws[i] = std::max(cw, ImGui::CalcTextSize(T(items[i].c_str())).x + S(16)); total += ws[i]; }
    if (total > x1 - x0) { ws.assign(n, cw); total = n * cw + gap * (n - 1); }
    float h = r.GetHeight(), ch = S(30), y0 = r.Min.y + (h - ch) / 2, sx = x1 - total;
    float mx = ImGui::GetIO().MousePos.x;
    for (int i = 0; i < n; i++) {
        ImVec2 a(sx, y0), b(a.x + ws[i], y0 + ch); sx = b.x + gap;
        if (c && mx >= a.x && mx < b.x + gap) pick = i;
        bool on = i == active;
        chamfer_rect(dl, a, b, S(5), on ? IM_COL32(226, 30, 44, f ? 255 : 210) : IM_COL32(20, 36, 58, 255), on ? C_RED_HI : (f ? C_CYAN_DIM : C_LINE), 1);
        text_fit(dl, {(a.x + b.x) / 2, (a.y + b.y) / 2}, ws[i] - S(8), on ? IM_COL32(255, 255, 255, 255) : C_TEXT, T(items[i].c_str()));
    }
    return pick;
}

// a label (and dim detail after it, e.g. an address) with small buttons on the right (a lobby's KICK / BAN). Left /
// right picks a button while the row has the focus, confirm presses it; the mouse presses any. Returns the button or -1
int row_buttons(const char* id, const char* label, const std::vector<std::string>& items, const char* detail) {
    ImRect r; bool f, c; row_begin(id, label, nullptr, r, f, c);
    int n = (int)items.size(); if (n == 0) return -1;
    static ImGuiID hi_id; static int hi_at;   // the highlighted button of the focused row
    ImGuiID me = ImGui::GetItemID(); if (f && hi_id != me) { hi_id = me; hi_at = 0; }
    int pick = -1;
    if (f && g_row.pad_left) hi_at = (hi_at - 1 + n) % n;
    if (f && g_row.pad_right) hi_at = (hi_at + 1) % n;
    if (f && g_row.confirm) pick = hi_at;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    float h = r.GetHeight(), x = r.Max.x - S(16), mx = ImGui::GetIO().MousePos.x;
    for (int i = n - 1; i >= 0; i--) {
        ImVec2 ts = ImGui::CalcTextSize(items[i].c_str());
        ImVec2 a(x - ts.x - S(24), r.Min.y + S(9)), b(x, r.Max.y - S(9));
        if (c && mx >= a.x && mx <= b.x) { pick = i; hi_id = me; hi_at = i; }
        bool on = f && hi_id == me && hi_at == i;
        chamfer_rect(dl, a, b, S(5), on ? IM_COL32(226, 30, 44, 255) : IM_COL32(20, 36, 58, 255), on ? C_CYAN : C_LINE, 1);
        dl->AddText({a.x + S(12), (a.y + b.y) / 2 - ts.y / 2}, IM_COL32(255, 255, 255, 255), items[i].c_str());
        x = a.x - S(8);
    }
    if (detail && *detail) {
        float lx = r.Min.x + S(30) + ImGui::CalcTextSize(label).x, fs = ImGui::GetFontSize() * 0.86f;
        ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, detail);
        dl->PushClipRect({lx, r.Min.y}, {x - S(8), r.Max.y}, true);
        dl->AddText(ImGui::GetFont(), fs, {lx, r.Min.y + (h - ts.y) / 2}, C_DIM, detail);
        dl->PopClipRect();
    }
    return pick;
}

// row_text with a coloured dot before the value (connected / not)
void row_status(const char* label, const char* value, ImU32 dot) {
    float w = ImGui::GetContentRegionAvail().x, h = S(40); ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy({w, h});
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText({p.x + S(18), p.y + (h - ImGui::GetFontSize()) / 2}, C_DIM, label);
    ImVec2 ts = ImGui::CalcTextSize(value ? value : "");
    float vx = p.x + w - S(16) - ts.x;
    dl->AddText({vx, p.y + (h - ts.y) / 2}, C_TEXT, value ? value : "");
    if (dot) dl->AddCircleFilled({vx - S(14), p.y + h / 2}, S(6), dot);
}

std::vector<ResPreset> res_presets(bool docked, const char* aspect) {
    static const struct { int h; const char* name; } P[] = {{720, "720p"}, {900, "900p"}, {1080, "1080p"}, {1440, "1440p"}, {1800, "1800p"}, {2160, "4K"}, {2880, "5K"}, {4320, "8K"}};
    std::vector<ResPreset> v; float base = game_base_h(docked, aspect);
    for (auto& p : P) { float s = roundf(p.h / base * 100) / 100; if (s >= 0.25f && s <= 9.6f) v.push_back({p.name, s}); }
    return v;
}
int res_preset_index(const std::vector<ResPreset>& v, float scale) {
    for (int i = 0; i < (int)v.size(); i++) if (fabsf(v[i].scale - scale) < 0.001f) return i;
    return -1;
}
int res_preset_before(const std::vector<ResPreset>& v, float scale) { int i = 0; while (i < (int)v.size() && v[i].scale < scale) i++; return i; }

// an image cut to fill the box a..b (its middle part when the shapes differ)
static void image_cover(ImDrawList* dl, ImTextureID tex, float aspect, ImVec2 a, ImVec2 b) {
    float ba = (b.x - a.x) / std::max(1.0f, b.y - a.y); ImVec2 uv0(0, 0), uv1(1, 1);
    if (aspect > ba) { float k = ba / aspect; uv0.x = (1 - k) / 2; uv1.x = 1 - uv0.x; } else if (aspect > 0) { float k = aspect / ba; uv0.y = (1 - k) / 2; uv1.y = 1 - uv0.y; }
    dl->AddImage(ImTextureRef(tex), a, b, uv0, uv1);
}
bool row_tile(const char* id, ImTextureID tex, float aspect, const char* title, const char* line1, const char* line2, const char* badge, ImU32 badge_col) {
    float w = ImGui::GetContentRegionAvail().x, h = S(96); ImVec2 p = ImGui::GetCursorScreenPos();
    bool clicked = ui_button(id, {w, h}); take_focus_if_first(); nav_item(false);
    bool f = ImGui::IsItemFocused(), hv = ImGui::IsItemHovered();
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImRect r(p, {p.x + w, p.y + h});
    if (f || hv) {
        dl->AddRectFilledMultiColor(r.Min, r.Max, IM_COL32(64, 214, 255, f ? 46 : 22), IM_COL32(64, 214, 255, 6), IM_COL32(64, 214, 255, 6), IM_COL32(64, 214, 255, f ? 46 : 22));
        if (f) { dl->AddRectFilled(r.Min, {r.Min.x + S(4), r.Max.y}, C_RED); dl->AddRect(r.Min, r.Max, C_CYAN_DIM, 0, 0, 1); }
    } else dl->AddLine({r.Min.x, r.Max.y - 1}, {r.Max.x, r.Max.y - 1}, IM_COL32(52, 96, 128, 50), 1);
    float th = h - S(16), tw = th * 16 / 9; ImVec2 ta(p.x + S(16), p.y + S(8)), tb(ta.x + tw, ta.y + th);
    dl->AddRectFilled(ta, tb, IM_COL32(10, 20, 36, 255));
    if (tex) image_cover(dl, tex, aspect, ta, tb);
    dl->AddRect(ta, tb, f ? C_CYAN_DIM : C_LINE, 0, 0, 1);
    float bx = r.Max.x - S(16);   // the badge, right
    if (badge && *badge) {
        float fs = ImGui::GetFontSize() * 0.72f; ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, badge);
        ImVec2 a(bx - ts.x - S(20), p.y + (h - ts.y) / 2 - S(6)), b(bx, p.y + (h + ts.y) / 2 + S(6));
        chamfer_rect(dl, a, b, S(5), IM_COL32(8, 16, 28, 230), badge_col ? badge_col : C_CYAN, 1);
        dl->AddText(ImGui::GetFont(), fs, {a.x + S(10), a.y + S(6)}, badge_col ? badge_col : C_CYAN, badge);
        bx = a.x - S(12);
    }
    float tx = tb.x + S(18), fs1 = ImGui::GetFontSize(), fs2 = fs1 * 0.8f;
    dl->PushClipRect({tx, p.y}, {bx, p.y + h}, true);
    dl->AddText(ImGui::GetFont(), fs1, {tx, p.y + S(12)}, f ? IM_COL32(255, 255, 255, 255) : C_TEXT, title ? title : "");
    if (line1) dl->AddText(ImGui::GetFont(), fs2, {tx, p.y + S(18) + fs1}, C_CYAN, line1);
    if (line2) dl->AddText(ImGui::GetFont(), fs2, {tx, p.y + S(22) + fs1 + fs2}, C_DIM, line2);
    dl->PopClipRect();
    return clicked || (f && g_row.confirm);
}
void image_row(ImTextureID tex, int iw, int ih, float max_h) {
    float w = ImGui::GetContentRegionAvail().x, a = ih > 0 ? (float)iw / ih : 16.0f / 9;
    float h = std::min(max_h, w / a), bw = h * a; ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy({w, h + S(8)});
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 b0(p.x + (w - bw) / 2, p.y), b1(b0.x + bw, p.y + h);
    dl->AddRectFilled(b0, b1, IM_COL32(10, 20, 36, 255));
    if (tex) dl->AddImage(ImTextureRef(tex), b0, b1);
    dl->AddRect(b0, b1, C_LINE, 0, 0, 1);
}

// ---------------------------------------------------------------- achievements (../achievements.c, ../achievements.def)
static std::string ach_text(const char* t, const char* arg) {   // the translation with the name in its %s
    std::string s = T(t); size_t i = s.find("%s"); if (*arg && i != std::string::npos) s.replace(i, 2, T(arg)); return s; }
// each achievement's own picture: ach_icons.inc says what the strokes mean; c is the middle, r half its size
static const struct { const char *id, *draw; } ACH_ICONS[] = {
#include "ach_icons.inc"
};
static const ImU32 C_TILE = IM_COL32(196, 27, 41, 255);   // behind an earned one
static void ach_icon(ImDrawList* dl, ImVec2 c, float r, const char* id, ImU32 ink, ImU32 back) {
    const char* s = ACH_ICONS[0].draw; for (auto& e : ACH_ICONS) if (!strcmp(e.id, id)) s = e.draw;
    float g = r / 12, t = std::max(1.0f, 1.9f * g); const float D = 3.14159265f / 180;
    while (*s) {
        char k = *s++; float v[80]; int n = 0; ImU32 col = k < 'a' ? back : ink; k |= 32;   // a capital letter cuts out
        while (n < 80) { char* e; float x = strtof(s, &e); if (e == s) break; v[n++] = x; s = e; }
        while (*s == ';' || *s == ' ') s++;
        if (k == 'l' || k == 'p' || k == 'f') {
            ImVec2 q[40]; int m = n / 2; for (int i = 0; i < m; i++) q[i] = {c.x + (v[2 * i] - 12) * g, c.y + (v[2 * i + 1] - 12) * g};
            if (k == 'f') {   // ImGui smooths the edge on the right side only when the points run clockwise
                float w = 0; for (int i = 0; i < m; i++) { const ImVec2 &e = q[i], &h = q[(i + 1) % m]; w += e.x * h.y - h.x * e.y; }
                if (w < 0) std::reverse(q, q + m);
                dl->AddConcavePolyFilled(q, m, col); continue;
            }
            dl->AddPolyline(q, m, col, k == 'p' ? ImDrawFlags_Closed : 0, t);
            if (k == 'l' && t > 2) { dl->AddCircleFilled(q[0], t / 2, col); dl->AddCircleFilled(q[m - 1], t / 2, col); }   // round ends
            continue;
        }
        if (n < 3) continue;
        ImVec2 o(c.x + (v[0] - 12) * g, c.y + (v[1] - 12) * g);
        if (k == 'c') dl->AddCircle(o, v[2] * g, col, 0, t);
        else if (k == 'o') dl->AddCircleFilled(o, v[2] * g, col);
        else if (n >= 5) { dl->PathArcTo(o, v[2] * g, v[3] * D, v[4] * D); if (k == 'h') dl->PathFillConvex(col); else dl->PathStroke(col, 0, t); }
    }
}
static void ach_fit(ImDrawList* dl, float fs, ImVec2 p, float w, ImU32 col, const char* s) {   // smaller when it doesn't fit, not cut off
    float tw = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, s).x; if (tw > w && tw > 0) { float f2 = std::max(fs * 0.6f, fs * w / tw); p.y += (fs - f2) / 2; fs = f2; }
    dl->AddText(ImGui::GetFont(), fs, p, col, s); }
static void ach_row(int i, const AchView& v) {
    float w = ImGui::GetContentRegionAvail().x, h = S(66); ImVec2 p = ImGui::GetCursorScreenPos();
    ui_button(fmt("##ach%d", i).c_str(), {w, h}); take_focus_if_first(); nav_item(false);
    bool f = ImGui::IsItemFocused(), hv = ImGui::IsItemHovered(), got = v.when != 0, hide = v.hidden && !got;
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 q(p.x + w, p.y + h);
    if (f || hv) dl->AddRectFilled(p, q, IM_COL32(64, 214, 255, f ? 30 : 14)); else dl->AddLine({p.x, q.y - 1}, {q.x, q.y - 1}, IM_COL32(52, 96, 128, 50), 1);
    if (f) { dl->AddRectFilled(p, {p.x + S(4), q.y}, C_RED); dl->AddRect(p, q, C_CYAN_DIM, 0, 0, 1); }
    ImVec2 a(p.x + S(16), p.y + S(9)), b(a.x + h - S(18), q.y - S(9));
    chamfer_rect(dl, a, b, S(7), got ? C_TILE : IM_COL32(14, 24, 40, 255), got ? C_RED_HI : C_LINE, 1);
    ImVec2 c((a.x + b.x) / 2, (a.y + b.y) / 2);
    if (hide) { ImVec2 ts = ImGui::CalcTextSize("?"); dl->AddText({c.x - ts.x / 2, c.y - ts.y / 2}, C_DIM, "?"); }
    else ach_icon(dl, c, S(18), v.id, got ? IM_COL32(255, 255, 255, 255) : C_DIM, got ? C_TILE : IM_COL32(14, 24, 40, 255));
    float fs1 = ImGui::GetFontSize(), fs2 = fs1 * 0.8f, right = q.x - S(16);
    std::string pt = fmt(T("%d points"), v.points), st;
    if (got) { time_t tt = (time_t)v.when; struct tm* m = localtime(&tt); if (m) { char d[24]; snprintf(d, sizeof d, "%04d-%02d-%02d", m->tm_year + 1900, m->tm_mon + 1, m->tm_mday); st = d; } }
    else if (!hide && v.goal > 0) st = fmt("%.0f / %.0f", v.cur, v.goal);
    float pw = ImGui::GetFont()->CalcTextSizeA(fs2, FLT_MAX, 0, pt.c_str()).x, sw = ImGui::GetFont()->CalcTextSizeA(fs2, FLT_MAX, 0, st.c_str()).x;
    dl->AddText(ImGui::GetFont(), fs2, {right - pw, p.y + S(12)}, got ? C_CYAN : C_DIM, pt.c_str());
    dl->AddText(ImGui::GetFont(), fs2, {right - sw, p.y + S(16) + fs2}, C_DIM, st.c_str());
    float tx = b.x + S(18), tw = right - std::max(pw, sw) - S(18) - tx;
    std::string t1 = hide ? std::string(T("Hidden")) : ach_text(v.title, v.arg), t2 = hide ? std::string(T("The story gives this one away: it shows once you have earned it.")) : ach_text(v.desc, v.arg);
    ach_fit(dl, fs1, {tx, p.y + S(9)}, tw, got ? IM_COL32(255, 255, 255, 255) : C_TEXT, t1.c_str());
    ach_fit(dl, fs2, {tx, p.y + S(15) + fs1}, tw, C_DIM, t2.c_str());
}
void ach_list() {
    int n = ach_count(), got = 0, pts = 0, all = 0; std::vector<AchView> v((size_t)n);
    for (int i = 0; i < n; i++) { ach_get(i, &v[i]); all += v[i].points; if (v[i].when) { got++; pts += v[i].points; } }
    ImVec2 p = ImGui::GetCursorScreenPos(); ImGui::SetCursorScreenPos({p.x, p.y + S(10)});
    progress_bar(n ? (float)got / n : 0, {ImGui::GetContentRegionAvail().x, S(34)}, fmt(T("%d of %d earned, %d of %d points"), got, n, pts, all).c_str());
    switch (ach_block()) {
    case 1: warn_text("Nothing is earned right now: a cheat was on. Turn cheats off and restart the game to earn achievements again."); break;
    case 2: warn_text("Nothing is earned right now: damage taken was at 50%. Set it to 100% or more and restart the game to earn achievements again."); break;
    case 3: warn_text("Nothing is earned right now: the practice tools were used. Restart the game to earn achievements again."); break;
    case 4: warn_text("This save file was started with New Game+: it doesn't earn achievements."); break;
    case 5: warn_text("Randovania seeds don't earn achievements: they change where everything is."); break;
    default: break;
    }
    static const char* const CAT[] = {"E.M.M.I.", "BOSSES", "ABILITIES", "ITEMS", "FINISHING THE GAME", "CHALLENGES"};
    for (int c = 0, i = 0; c < 6; c++) { section(CAT[c]); for (; i < n && v[i].cat == c; i++) ach_row(i, v[i]); }
    help_text("Loading a save adds what you have already done in it. Cheats (the free camera is fine), damage taken at 50%, the practice tools, "
              "New Game+ files and Randovania seeds don't earn achievements.");
}
void ach_popup(ImDrawList* dl, ImVec2 a, ImVec2 size, int idx, int n, float al) {
    auto A = [&](ImU32 c, float k = 1) { return (c & 0x00FFFFFF) | ((ImU32)(((c >> 24) & 255) * al * k) << 24); };
    ImVec2 b(a.x + size.x, a.y + size.y); AchView v; bool one = idx >= 0 && ach_get(idx, &v);
    chamfer_rect(dl, a, b, S(12), A(IM_COL32(5, 10, 19, 235)), A(C_CYAN, 0.8f), 1); dl->AddRectFilled(a, {a.x + S(5), b.y}, A(C_RED));
    float ic = size.y - S(28); ImVec2 i0(a.x + S(20), a.y + S(14)), i1(i0.x + ic, i0.y + ic);
    chamfer_rect(dl, i0, i1, S(8), A(C_TILE), A(C_RED_HI), 1);
    ach_icon(dl, {(i0.x + i1.x) / 2, (i0.y + i1.y) / 2}, ic * 0.38f, one ? v.id : "", A(IM_COL32(255, 255, 255, 255)), A(C_TILE));
    float tx = i1.x + S(16), tw = b.x - S(18) - tx, f1 = S(16), f2 = S(25);
    std::string head = T(one ? "ACHIEVEMENT" : "ACHIEVEMENTS"), name = one ? ach_text(v.title, v.arg) : fmt(T(idx == -2 ? "Taken back, this save isn't finished: %d" : "Already earned in this save: %d"), n);
    if (one) head += std::string("   ") + fmt(T("%d points"), v.points);
    float y = a.y + (size.y - f1 - f2 - S(5)) / 2;
    ach_fit(dl, f1, {tx, y}, tw, A(C_CYAN), head.c_str()); ach_fit(dl, f2, {tx, y + f1 + S(5)}, tw, A(IM_COL32(255, 255, 255, 255)), name.c_str());
}

void row_text(const char* label, const char* value, ImU32 col) {
    label = T(label); value = T(value);
    float w = ImGui::GetContentRegionAvail().x, h = S(40); ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::Dummy({w, h});
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddText({p.x + S(18), p.y + (h - ImGui::GetFontSize()) / 2}, C_DIM, label);
    ImVec2 ts = ImGui::CalcTextSize(value);
    dl->AddText({p.x + w - S(16) - ts.x, p.y + (h - ts.y) / 2}, col ? col : C_TEXT, value);
}

bool big_button(const char* id, const char* label, ImVec2 size, bool primary) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    bool c = ui_button(id, size); take_focus_if_first(); nav_item(); bool dis = item_disabled(); bool f = !dis && ImGui::IsItemFocused(), h = !dis && ImGui::IsItemHovered(); if (dis) c = false;
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 b(p.x + size.x, p.y + size.y);
    ImU32 fill = primary ? (f || h ? C_RED_HI : C_RED) : (f || h ? IM_COL32(28, 52, 84, 255) : IM_COL32(16, 30, 50, 255));
    chamfer_rect(dl, p, b, size.y * 0.28f, fill, f ? IM_COL32(255, 255, 255, 255) : (primary ? 0 : C_LINE), f ? S(2) : 1);
    if (f) chamfer_rect(dl, {p.x - S(4), p.y - S(4)}, {b.x + S(4), b.y + S(4)}, size.y * 0.3f, 0, C_CYAN_DIM, S(1.5f));
    label = T(label);
    float fs = std::min(size.y * 0.42f, S(30)); ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, label);
    if (ts.x > size.x - S(24)) { fs *= (size.x - S(24)) / ts.x; ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0, label); }   // longer translations
    dl->AddText(ImGui::GetFont(), fs, {p.x + size.x / 2 - ts.x / 2, p.y + size.y / 2 - ts.y / 2}, IM_COL32(255, 255, 255, 255), label);
    return c || (f && g_row.confirm);
}

void progress_bar(float frac, ImVec2 size, const char* text) {
    ImVec2 p = ImGui::GetCursorScreenPos(); ImGui::Dummy(size);
    ImDrawList* dl = ImGui::GetWindowDrawList(); ImVec2 b(p.x + size.x, p.y + size.y);
    if (frac < 0) frac = 0; if (frac > 1) frac = 1;
    chamfer_rect(dl, p, b, S(8), IM_COL32(8, 16, 28, 255), C_LINE, 1);
    ImVec2 fb(p.x + size.x * frac, b.y);
    dl->PushClipRect(p, fb, true);
    dl->AddRectFilledMultiColor(p, b, IM_COL32(226, 30, 44, 255), IM_COL32(240, 52, 60, 255), IM_COL32(240, 52, 60, 255), IM_COL32(226, 30, 44, 255));
    float t = (float)ImGui::GetTime();
    for (float x = p.x - size.y + fmodf(t * 60, size.y * 2); x < fb.x; x += size.y * 2)   // moving stripes
        dl->AddQuadFilled({x, b.y}, {x + size.y, p.y}, {x + size.y * 1.6f, p.y}, {x + size.y * 0.6f, b.y}, IM_COL32(255, 255, 255, 28));
    dl->PopClipRect();
    text = T(text); ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText({p.x + size.x / 2 - ts.x / 2 + 1, p.y + size.y / 2 - ts.y / 2 + 1}, IM_COL32(0, 0, 0, 220), text);
    dl->AddText({p.x + size.x / 2 - ts.x / 2, p.y + size.y / 2 - ts.y / 2}, IM_COL32(255, 255, 255, 255), text);
}

// ---------------------------------------------------------------- resolution text
float game_base_w(bool docked, const char* aspect) {
    if (!docked) return 1280; if (aspect && !strcmp(aspect, "21:9")) return 1680; if (aspect && !strcmp(aspect, "32:9")) return 2560; if (aspect && !strcmp(aspect, "16:10")) return 1440; return 1600;
}
float game_base_h(bool docked, const char* aspect) {
    if (!docked) return 720; if (aspect && (!strcmp(aspect, "21:9") || !strcmp(aspect, "32:9"))) return 720; return 900;
}
std::string res_text(float s, bool docked, const char* aspect) {
    int w = (int)(game_base_w(docked, aspect) * s), h = (int)(game_base_h(docked, aspect) * s);
    return fmt("%.2f\xC3\x97 (%d \xC3\x97 %d)", s, w, h);
}

// ---------------------------------------------------------------- settings table
static std::vector<Opt> build_options() {
    std::vector<Opt> o;
    auto B = [&](const char* k, const char* sec, const char* page, const char* label, OptLive live, const char* def, const char* help, bool menu = true) {
        Opt x; x.key = k; x.section = sec; x.page = page; x.label = label; x.help = help; x.type = OPT_BOOL; x.live = live; x.def = def; x.menu = menu; o.push_back(x); };
    auto C = [&](const char* k, const char* sec, const char* page, const char* label, OptLive live, const char* def, std::vector<Choice> ch, const char* help, bool menu = true) {
        Opt x; x.key = k; x.section = sec; x.page = page; x.label = label; x.help = help; x.type = OPT_CHOICE; x.live = live; x.def = def; x.choices = ch; x.menu = menu; o.push_back(x); };
    auto F = [&](const char* k, const char* sec, const char* page, const char* label, OptLive live, const char* def, float lo, float hi, float st, const char* help, bool menu = true) {
        Opt x; x.key = k; x.section = sec; x.page = page; x.label = label; x.help = help; x.type = OPT_FLOAT; x.live = live; x.def = def; x.lo = lo; x.hi = hi; x.step = st; x.menu = menu; o.push_back(x); };
    auto I = [&](const char* k, const char* sec, const char* page, const char* label, OptLive live, const char* def, float lo, float hi, float st, const char* help, bool menu = true) {
        Opt x; x.key = k; x.section = sec; x.page = page; x.label = label; x.help = help; x.type = OPT_INT; x.live = live; x.def = def; x.lo = lo; x.hi = hi; x.step = st; x.menu = menu; o.push_back(x); };
    // Display
    B("docked", "Display", "Display", "Docked (TV) mode", LIVE_RESTART, "1", "Docked: the game renders 1600\xC3\x97" "900. Handheld: 1280\xC3\x97" "720.");
    B("fullscreen", "Display", "Display", "Fullscreen", LIVE_YES, "1", "F11 or Alt+Enter also switches it.");
    C("aspect", "Display", "Display", "Picture shape", LIVE_RESTART, "16:9", {{"16:9", "16:9"}, {"21:9", "21:9 ultrawide"}, {"32:9", "32:9 super-ultrawide"}, {"16:10", "16:10"}, {"window", "Window"}},
      "21:9 is theboy181's patch (commissioned by Nikorasu081); 16:10 uses the same spot for 1440\xC3\x97" "900 (Steam Deck, 1920\xC3\x97" "1200). "
      "They need Docked mode and may cut off a little in some menus. 21:9 and 32:9 show more to the sides (Hor+), never a "
      "stretched or cropped picture; past a room's edge the game draws nothing, so the extra width can show black there. "
      "Window takes the window's own shape at start: wider shows more at the sides, taller more above and below; "
      "restart after the window changes shape.");
    B("room_blackout", "Display", "Display", "Black out beyond the room", LIVE_YES, "0",
      "With a picture wider or taller than 16:9, the scene fades to black past the edges of the room, so the backs of walls and half-drawn rooms "
      "next door stay hidden. Everything a 16:9 picture can show stays visible.");
    B("videos_16x9", "Display", "Display", "Story videos at 16:9", LIVE_YES, "1",
      "With a 21:9, 32:9 or 16:10 picture, or a Window wider than 16:9, the prologue, flashback and ending videos keep their 16:9 shape, with black bars. "
      "Off: they fill the screen and lose their top and bottom (the sides at 16:10).");
    C("language", "Display", "Display", "Language", LIVE_RESTART, "1", {{"0", "Japanese"}, {"1", "English (US)"}, {"2", "French"}, {"3", "German"},
      {"4", "Italian"}, {"5", "Spanish"}, {"6", "Chinese"}, {"7", "Korean"}, {"8", "Dutch"}, {"9", "Portuguese (Brazil): fan translation"}, {"10", "Russian"},
      {"11", "Taiwanese"}, {"12", "English (UK)"}, {"13", "French (Canada)"}, {"14", "Spanish (Latin America)"},
      {"100", "Arabic"}}, "");   // shown as each language's own name (choice_label)
    C("ui_language", "Launcher", "Display", "Menu language", LIVE_YES, "auto", {{"auto", "Same as the game"}, {"en", "en"}, {"ja", "ja"}, {"fr", "fr"},
      {"de", "de"}, {"it", "it"}, {"es", "es"}, {"es_419", "es_419"}, {"zh_hans", "zh_hans"}, {"zh_hant", "zh_hant"}, {"ko", "ko"}, {"nl", "nl"},
      {"pt_br", "pt_br"}, {"ru", "ru"}},
      "The language of the Play screen and the in-game menu (F1). Chinese, Japanese and Korean need a font for them on this PC "
      "(Windows has them; on Linux, Noto Sans CJK); without one the menus stay in English.");
    // Graphics
    F("resolution", "Graphics", "Graphics", "Internal resolution", LIVE_YES, "1", 0.25f, 9.6f, 0.05f,
      "The game's 3D resolution. Above your screen's size it is averaged down (smoother edges, no shimmer).");
    C("renderer", "Graphics", "Graphics", "Renderer", LIVE_RESTART, "opengl", {{"opengl", "OpenGL"},
#ifdef _WIN32
      {"vulkan", "Vulkan output"},
#endif
      {"vulkan_native", "Native Vulkan"}},
      "Native Vulkan: ScarletNX's Vulkan renderer draws everything; smoothest at high frame rates. OpenGL: best on older graphics cards "
      "(Native Vulkan builds its shaders the first time it sees them). Vulkan output: OpenGL draws, Vulkan presents.");
    C("upscaler", "Graphics", "Graphics", "Upscaling", LIVE_YES, "off", {{"off", "Off"}, {"fsr1", "AMD FSR 1"}, {"fsr3", "AMD FSR 3"},
#ifdef _WIN32
      {"dlss", "NVIDIA DLSS"},   // offered with nvngx_dlss.dll or an RTX card only (offer_dlss)
#endif
      },
      "Off looks best. Draws the 3D picture smaller and enlarges it to the internal resolution. Faster where the graphics chip is the limit, for example "
      "above 1\xC3\x97 on a laptop or a handheld. The HUD and menus keep their full size. FSR 3 needs Native Vulkan and a restart: smoother edges "
      "than FSR 1, but it costs too much for most laptops and handhelds.");
    C("upscale_quality", "Graphics", "Graphics", "Upscaling quality", LIVE_YES, "quality", {{"native", "Native (FSR 3, DLSS)"}, {"ultra", "Ultra quality (1.3\xC3\x97)"}, {"quality", "Quality (1.5\xC3\x97)"}, {"balanced", "Balanced (1.7\xC3\x97)"}, {"performance", "Performance (2\xC3\x97)"}},
      "How much smaller the 3D picture is drawn, per side. Native: full size, FSR 3 and DLSS only smooth the edges.");
    B("antialiasing", "Graphics", "Graphics", "Anti-aliasing (FXAA)", LIVE_YES, "0", "Smooths jagged edges on the final picture. Not needed above 1\xC3\x97 resolution.");
    B("taa", "Graphics", "Graphics", "Temporal anti-aliasing (TAA)", LIVE_RESTART, "0", "Smooths edges and shimmer using the previous frames. OpenGL and Native Vulkan. Not used while DLAA, DLSS or FSR 3 runs.");
    C("ambient_occlusion", "Graphics", "Graphics", "Ambient occlusion (XeGTAO)", LIVE_YES, "0", {{"0", "Off"}, {"40", "Low"}, {"70", "Medium"}, {"100", "High"}},
      "Intel XeGTAO: soft shadows in corners, creases and where things touch. OpenGL and Native Vulkan.");
    C("ssgi", "Graphics", "Graphics", "Bounced light (SSGI)", LIVE_YES, "0", {{"0", "Off"}, {"40", "Low"}, {"70", "Medium"}, {"100", "High"}},
      "Screen-space global illumination: lit surfaces, lamps and glowing things on the screen colour what is near them. OpenGL and Native Vulkan.");
    C("rough_ssr", "Graphics", "Graphics", "Reflections on rough surfaces", LIVE_YES, "0", {{"0", "Off"}, {"40", "Low"}, {"70", "Medium"}, {"100", "High"}},
      "Screen-space reflections on metal and floors that are not mirror-smooth: lights, doors and glowing things show in them, blurrier the rougher the surface. OpenGL and Native Vulkan.");
#ifdef _WIN32
    C("ray_traced_ao", "Graphics", "Graphics", "Ray-traced ambient occlusion", LIVE_RESTART, "0", {{"0", "Off"}, {"40", "Low"}, {"70", "Medium"}, {"100", "High"}},
      "Native Vulkan on graphics cards with ray tracing (RTX, Radeon RX 6000 and newer). Traces rays against the frame's own "
      "geometry for the corner and contact shadows instead of reading the depth image. Replaces the ambient occlusion above while on.");
#endif
    C("sharpening", "Graphics", "Graphics", "Sharpening", LIVE_YES, "0", {{"0", "Off"}, {"25", "Low"}, {"50", "Medium"}, {"75", "High"}, {"100", "Maximum"}},
      "Sharpens the final picture. Helps when the game looks soft, most at 1\xC3\x97 resolution.");
    C("colour_filter", "Graphics", "Graphics", "Colour filter", LIVE_YES, "off", {{"off", "Off"}, {"protanopia", "Protanopia (red-blind)"}, {"deuteranopia", "Deuteranopia (green-blind)"}, {"tritanopia", "Tritanopia (blue-blind)"}},
      "Shifts the colours your eyes confuse toward ones they tell apart. The game's picture only: menus stay as they are.");
    I("brightness", "Graphics", "Graphics", "Brightness", LIVE_YES, "100", 50, 150, 5, "100 is the game as drawn. Higher lifts dark areas; black and white stay as they are.");
    I("contrast", "Graphics", "Graphics", "Contrast", LIVE_YES, "100", 50, 150, 5, "100 is the game as drawn. Black and white stay as they are.");
    B("flash_damping", "Graphics", "Graphics", "Flash damping", LIVE_YES, "0", "Limits full-screen flashes and sudden bright scenes: the picture brightens gradually. Small lights and shots stay as they are.");
    C("screen_shake", "Graphics", "Graphics", "Screen shake", LIVE_YES, "on", {{"on", "On"}, {"reduced", "Reduced"}, {"off", "Off"}},
      "How much the view shakes from explosions, boss slams and hits. Reduced: about a third. Only the camera shakes less: Samus, enemies and timing are the same.");
    C("anisotropy", "Graphics", "Graphics", "Anisotropic filtering", LIVE_RESTART, "0", {{"0", "Game default"}, {"2", "2\xC3\x97"}, {"4", "4\xC3\x97"}, {"8", "8\xC3\x97"}, {"16", "16\xC3\x97"}},
      "Sharper floors and walls at an angle.");
    B("shadows", "Graphics", "Graphics", "Shadows", LIVE_GL, "1", "");
    C("shadow_resolution", "Graphics", "Graphics", "Shadow resolution", LIVE_RESTART, "1", {{"1", "Game"}, {"2", "2×"}, {"4", "4×"}},
      "Sharper shadow edges. On top of the resolution scale; 4× needs a strong graphics card.");
    C("bloom_quality", "Graphics", "Graphics", "Bloom and lens flares", LIVE_RESTART, "0", {{"0", "Game"}, {"1", "Smooth"}, {"2", "Off"}},
      "Smooth keeps the game's soft glow but spreads it over the screen with a cubic filter: no blocky steps at 2× resolution and above. Off removes the glow.");
    B("dynamic_resolution", "Graphics", "Graphics", "Dynamic resolution", LIVE_YES, "0", "OpenGL only. Lowers the resolution only when the game falls below about 28 FPS because of the graphics card, and raises it again later.");
    F("dynamic_resolution_min", "Graphics", "Graphics", "Lowest dynamic resolution", LIVE_YES, "0.6", 0.25f, 1.0f, 0.05f, "");
    B("game_dynamic_resolution", "Graphics", "Graphics", "Game's own dynamic resolution", LIVE_YES, "0", "Let the game lower its own resolution like on the console.");
#if defined(__linux__) && !defined(__ANDROID__)   // HDR output: Native Vulkan on Wayland
    const char* hdr_help = "Native Vulkan in a Wayland session. Turn on HDR in the desktop's display settings first; without it the picture stays SDR. Turning it off takes effect at once; turning it on again does too if the game started with HDR on, otherwise at the next start.";
    const char* hdr_auto = "Match the desktop";
    const char* hdr_paper_help = "How bright white HUD, menus, videos and normal scenes are. Match the desktop uses the SDR brightness from the desktop's display settings.";
#else
    const char* hdr_help = "Every renderer. Turn on \"Use HDR\" in Windows display settings; without it the picture stays SDR. Native Vulkan: turning it off takes effect at once; turning it on again does too if the game started with HDR on, otherwise at the next start.";
    const char* hdr_auto = "Match Windows";
    const char* hdr_paper_help = "How bright white HUD, menus, videos and normal scenes are. Match Windows uses the \"SDR content brightness\" slider in Windows display settings.";
#endif
    B("hdr", "Graphics", "Graphics", "HDR output (experimental)", LIVE_RESTART, "0", hdr_help);
    C("hdr_paper_white", "Graphics", "Graphics", "HDR paper white (nits)", LIVE_YES, "0", {{"0", hdr_auto}, {"100", "100"}, {"150", "150"}, {"200", "200"}, {"250", "250"}, {"300", "300"}, {"400", "400"}, {"500", "500"}, {"600", "600"}, {"800", "800"}, {"1000", "1000"}},
      hdr_paper_help);
    C("hdr_peak", "Graphics", "Graphics", "HDR peak brightness (nits)", LIVE_YES, "0", {{"0", "The display's own"}, {"400", "400"}, {"600", "600"}, {"800", "800"}, {"1000", "1000"}, {"1500", "1500"}, {"2000", "2000"}, {"4000", "4000"}},
      "How bright the brightest lights get. Lower it if highlights look clipped or harsh.");
    C("hdr_ui_brightness", "Graphics", "Graphics", "HDR UI brightness (nits)", LIVE_YES, "0", {{"0", "Same as paper white"}, {"100", "100"}, {"150", "150"}, {"200", "200"}, {"250", "250"}, {"300", "300"}, {"400", "400"}, {"500", "500"}, {"600", "600"}, {"800", "800"}, {"1000", "1000"}},
      "Native Vulkan: how bright white HUD and menus are, apart from the game world and videos (paper white).");
    F("hdr_exposure", "Graphics", "Graphics", "HDR exposure", LIVE_YES, "1", 0.0f, 2.0f, 0.05f, "Native Vulkan: how bright the game world is. 1 = no change.");
    I("hdr_highlights", "Graphics", "Graphics", "HDR highlights", LIVE_YES, "50", 0, 100, 1, "Native Vulkan: bright surfaces and lights. 50 = no change; lower tames them, higher makes them brighter.");
    I("hdr_shadows", "Graphics", "Graphics", "HDR shadows", LIVE_YES, "50", 0, 100, 1, "Native Vulkan: dark areas. 50 = no change; higher lifts them, lower deepens them.");
    I("hdr_contrast", "Graphics", "Graphics", "HDR contrast", LIVE_YES, "50", 0, 100, 1, "Native Vulkan: contrast of the game world (Contrast under Accessibility changes the whole picture). 50 = no change.");
    I("hdr_saturation", "Graphics", "Graphics", "HDR saturation", LIVE_YES, "50", 0, 100, 1, "Native Vulkan: how colourful the game world is. 50 = no change.");
    B("dlss", "Graphics", "Graphics", "NVIDIA DLAA", LIVE_RESTART, "0", "OpenGL or Native Vulkan, RTX cards. The Play screen's Graphics page downloads NVIDIA's DLSS.", false);
    // Gameplay
    C("fps_limit", "Performance", "Gameplay", "Frame rate", LIVE_YES, "1", {{"30", "30 FPS (saves battery)"}, {"40", "40 FPS (saves battery)"}, {"1", "60 FPS (console)"}, {"90", "90 FPS"}, {"120", "120 FPS"}, {"144", "144 FPS"}, {"165", "165 FPS"}, {"240", "240 FPS"}, {"0", "Unlimited"}},
      "Dread's engine uses real elapsed time, so the game keeps its speed at any cap your PC holds steadily. Slow-motion moments follow the cap (with 30 or 40 they run at 60). "
      "30 and 40 save battery on handhelds; 40 looks even only on a screen running at 40 or 120 Hz.");
    B("forced_vsync", "Performance", "Gameplay", "Force VSync", LIVE_YES, "0", "Can lower FPS a lot on slow PCs.");
    C("show_fps", "Graphics", "Gameplay", "FPS counter", LIVE_YES, "0", {{"0", "Off"}, {"1", "FPS only"}, {"2", "Simple"}, {"3", "Full"}},
      "Top-left corner, counted from the frames that reach the screen. FPS only: the frames per second. Simple: a box with the frame rate, "
      "the frame time and the 1 percent low. Full: also the average, highest and lowest frame rate of the last 5 seconds, graphs of the "
      "frame rate and the frame time (green on time, yellow late, red more than twice the time), and how busy the game's main thread "
      "and the render thread are, in percent of one CPU core.");
    B("photo_mode", "Graphics", "Gameplay", "Photo mode shortcut", LIVE_YES, "0",
      "F9 (or the photo mode button, Controls) holds the game still, frees the camera and hides the HUD. A takes a screenshot (screenshots folder), "
      "Y shows the HUD, X puts the camera back, B leaves. D-pad up / down changes the field of view, left / right the screenshot size. "
      "The in-game menu's START button works without it.");
    C("photo_scale", "Graphics", "Gameplay", "Photo mode screenshot size", LIVE_YES, "1", {{"1", "1x (the render resolution)"}, {"2", "2x"}, {"4", "4x"}},
      "Photo mode saves screenshots this many times larger than the render resolution: the game is drawn again at that size for the shot. "
      "Your graphics card may hold less; the \"Saved\" message says the real size. Also D-pad left / right in photo mode.");
    B("hud", "Graphics", "Gameplay", "HUD", LIVE_YES, "1", "Off hides energy, ammo and the minimap while playing. Menus, the map and dialogs still show.");
    // the game's own debug display (svc_fs.c aidebug_cfg: RomFS config.ini [AIManager])
    B("show_boss_health", "Graphics", "Gameplay", "Boss health bars", LIVE_RESTART, "0", "A green bar at the top of the screen with the health of the boss or mini-boss you are fighting. The game's own debug display, left in by its developers.");
    B("show_enemy_health", "Graphics", "Gameplay", "Enemy health", LIVE_RESTART, "0", "Each enemy's health as numbers next to it, like 3400.00/3800.00. The game's own debug display: the numbers can stay on screen behind the pause menu.");
    B("show_damage_dealt", "Graphics", "Gameplay", "Damage dealt", LIVE_RESTART, "0", "Red numbers on an enemy for each hit Samus lands. The game's own debug display.");
    B("show_damage_taken", "Graphics", "Gameplay", "Damage taken", LIVE_RESTART, "0", "Magenta numbers above Samus for each hit she takes. The game's own debug display.");
    B("mirror", "Graphics", "Gameplay", "Mirror mode", LIVE_YES, "0",
      "The world and the minimap are drawn mirrored left-right, and left and right are swapped on the sticks, the D-pad, mouse and gyro aim while you play. "
      "The HUD, text, menus and the map screen stay as they are, and so do their controls.");
    C("speedrun_timer", "Graphics", "Gameplay", "Speedrun timer", LIVE_YES, "0", {{"0", "Off"}, {"1", "Real time"}, {"2", "Without loads"}, {"3", "Both"}},
      "A run timer in the top-left corner. Without loads stops while the game loads: loading screens, elevators and black screens longer than 0.1 s. "
      "It starts with a new game and stops at Raven Beak X's defeat.");
    C("speedrun_start", "Graphics", "Gameplay", "Timer starts", LIVE_YES, "0", {{"0", "New game"}, {"1", "Any save loaded (practice)"}},
      "Any save loaded: the timer starts again each time a save or a checkpoint is loaded, also after a death, and at each Boss Rush fight.");
    C("speedrun_splits", "Graphics", "Gameplay", "Automatic splits", LIVE_YES, "1", {{"0", "Bosses"}, {"1", "Bosses and items"}, {"2", "Bosses, items and areas"}, {"3", "Every room"}},
      "Bosses include mini-bosses and E.M.M.I.s. Every room adds a split at each room change, on top of the others.");
    C("input_display", "Graphics", "Gameplay", "Input display", LIVE_YES, "0", {{"0", "Off"}, {"1", "Bottom left"}, {"2", "Bottom right"}},
      "A small controller on screen that lights up the buttons and shows the sticks as the game sees them, for streams and runs.");
    B("livesplit", "Graphics", "Gameplay", "Send splits to LiveSplit", LIVE_YES, "0",
      "Sends the start, each split and the time without loads to LiveSplit. In LiveSplit: right-click, Control, Start TCP Server (port 16834).");
    B("discord_presence", "Graphics", "Gameplay", "Show the game in Discord", LIVE_YES, "0",
      "Your Discord status shows the area, the boss you are fighting and the time played. Needs the Discord app running on this computer. Nothing is sent while this is off.");
    B("achievements", "Graphics", "Gameplay", "Achievements", LIVE_YES, "1",
      "Keeps a list of what you have done in the game: bosses, abilities, items, finishing it. The list is this PC version's own and stays on this computer; the game's save files are only read.");
    B("achievement_popups", "Graphics", "Gameplay", "Achievement pop-ups", LIVE_YES, "1", "A short message in the bottom right corner when you earn one. Off: they are still added to the list.");
    B("practice_tools", "Graphics", "Gameplay", "Practice tools", LIVE_RESTART, "0",
      "Adds a PRACTICE tab to the in-game menu (F1): go to any area's start, save station or checkpoint, refight bosses (the game's Boss Rush fights), "
      "switch upgrades on and off, reveal the map, see Samus's position and save. Everything uses the game's own loads and saves. "
      "Warps can skip scripted story events: practise on a copy of your save.");
    B("new_game_plus", "Graphics", "Gameplay", "New Game+ (every upgrade)", LIVE_YES, "0",
      "With practice tools on: a new file starts with every upgrade, full energy tanks, missiles and power bombs. Files you already have stay as they are.");
    B("loading_60fps", "Launcher", "Gameplay", "Elevators and loading screens at the frame-rate limit", LIVE_YES, "1", "The game draws them at 30.");
#ifndef SWR_NO_SKIPCUT
    C("skip_cutscenes", "Gameplay", "Gameplay", "Skip any cutscene", LIVE_YES, "0", {{"0", "Off"}, {"1", "Hold -"}, {"2", "By themselves"}},
      "Hold -: hold - to skip a cutscene, even the first time you see it, the story pages of a new game, or a conversation with "
      "ADAM at a Navigation Station (what it gives you is kept). The game's own + then - works too. A prompt shows in the "
      "top-left corner while you can. By themselves: all of these skip without a button.");
#endif
    C("skip_rides", "Gameplay", "Gameplay", "Skip elevator and train rides", LIVE_YES, "0", {{"0", "Off"}, {"1", "Hold -"}, {"2", "By themselves"}},
      "Hold - while Samus gets into or out of an elevator, train, capsule or teleporter: only the loading is left. "
      "Story rides play in full until their cutscene has been seen.");
    B("cutscenes_60fps", "Launcher", "Gameplay", "Cutscenes at the frame-rate limit (theboy181)", LIVE_YES, "1", "Port of theboy181's 60fps patch: cinematics show a new picture every frame. Off: the game's own 30 FPS.");
    B("fast_loading", "Performance", "Gameplay", "Fast loading", LIVE_YES, "0", "Loads an area's textures ahead on several CPU cores and shortens the game's fixed pauses during loads.");
    B("fast_station_start", "Performance", "Gameplay", "Faster start at a station", LIVE_YES, "0",
      "After you open a save at a station, Samus leaves it at once instead of waiting for the whole music (about 8 seconds). Normal saving is unchanged.");
    B("fast_forward", "Performance", "Gameplay", "Fast-forward toggle (Tab or L3+R3)", LIVE_YES, "0", "For elevator and train rides. Don't leave it on during play.");
    I("fast_forward_speed", "Performance", "Gameplay", "Fast-forward speed", LIVE_YES, "3", 2, 8, 1, "");
    B("fast_forward_hold", "Performance", "Gameplay", "Fast-forward only while held", LIVE_YES, "0",
      "On: fast forward runs while Tab (or L3+R3) is held and stops when you let go. Off: each press switches it on or off.");
    C("game_speed", "Performance", "Gameplay", "Game speed (slow motion)", LIVE_YES, "100",
      {{"100", "100% (normal)"}, {"90", "90%"}, {"80", "80%"}, {"70", "70%"}, {"60", "60%"}, {"50", "50%"}},
      "The whole game runs slower, for hard fights and jumps. The sound keeps its pitch.");
    // Animation speed-ups (animspeed.c): each one only while its sequence plays
    B("fast_map_stations", "Performance", "Gameplay", "Faster map stations", LIVE_YES, "0",
      "Map stations play their download animation faster. The map you get is the same.");
    B("fast_generators", "Performance", "Gameplay", "Faster blackout generators", LIVE_YES, "0",
      "Generators that end a blackout play their animation faster.");
    B("fast_lava_drain", "Performance", "Gameplay", "Faster thermal devices and lava drains", LIVE_YES, "0",
      "Thermal devices play their animation faster, and the lava they drain goes down faster.");
    B("fast_transit", "Performance", "Gameplay", "Faster elevator and train rides", LIVE_YES, "0",
      "Elevator, train and teleporter rides take less time. The ride runs on a faster game clock, only while it lasts.");
    B("fast_travel_map", "Performance", "Gameplay", "Faster map before a ride", LIVE_YES, "0",
      "The map shown before an elevator, train or teleporter asks to travel keeps its movements without the pauses (elevators: about 1.4 seconds instead of 4).");
    C("animation_speed", "Performance", "Gameplay", "Speed of these animations", LIVE_YES, "3",
      {{"2", "2 times"}, {"3", "3 times"}, {"4", "4 times"}}, "");
    // Cheats (cheats.c)
    C("damage_taken", "Cheats", "Cheats", "Damage taken", LIVE_YES, "100", {{"50", "Half"}, {"100", "Normal"}, {"200", "Double"}, {"400", "Quadruple"}},
      "How much energy Samus loses when she is hit.");
    // Audio
    I("volume", "Audio", "Audio", "Master volume", LIVE_YES, "100", 0, 200, 5, "");
    I("music_volume", "Audio", "Audio", "Music", LIVE_YES, "100", 0, 100, 5, "Area, boss and title music and cutscene scores. Off: no music; sound effects, ambience and voices keep their level.");
    I("fanfare_volume", "Audio", "Audio", "Fanfares", LIVE_YES, "100", 0, 100, 5, "The short jingles when you find an item or an upgrade.");
    I("ambience_volume", "Audio", "Audio", "Ambience", LIVE_YES, "100", 0, 100, 5, "Room sounds: wind, machines, water, creatures in the background.");
    I("effects_volume", "Audio", "Audio", "Effects and voices", LIVE_YES, "100", 0, 100, 5, "Everything else: Samus, weapons, enemies, voices and menu sounds.");
    B("audio_surround_downmix", "Performance", "Audio", "Mix all six surround channels into stereo", LIVE_YES, "0", "");
    // Controls
    B("mouse_aim", "Input", "Controls", "Mouse free aim", LIVE_YES, "1",
      "Hold the right mouse button and move the mouse to aim in any direction. Left click shoots, middle click arms missiles.");
    B("mouse_aim_toggle", "Input", "Controls", "Aim button toggles (touchpads)", LIVE_YES, "0",
      "A right click turns free aim on, the next one off, so a touchpad aims with one finger and taps to shoot.");
    I("mouse_sensitivity", "Input", "Controls", "Mouse aim sensitivity", LIVE_YES, "100", 25, 400, 5, "Percent: higher turns the aim with less mouse movement.");
    B("gyro_aim", "Input", "Controls", "Gyro aim", LIVE_YES, "0",
      "Hold free aim (L) and turn and tilt the controller to aim, like the mouse does: DualSense, DualShock 4, Switch Pro, Joy-Con, Switch 2 controllers and the Steam Deck.");
    I("gyro_sensitivity", "Input", "Controls", "Gyro aim sensitivity", LIVE_YES, "100", 25, 400, 5, "Percent: higher aims further with less turning (at 100, full aim takes 20 degrees of turning).");
    B("gyro_invert_x", "Input", "Controls", "Invert gyro left and right", LIVE_YES, "0", "");
    B("gyro_invert_y", "Input", "Controls", "Invert gyro up and down", LIVE_YES, "0", "");
    C("button_icons", "Input", "Controls", "Button icons", LIVE_RESTART, "auto",
      {{"auto", "Automatic"}, {"switch", "Switch (original)"}, {"xbox", "Xbox"}, {"ps4", "PlayStation 4"}, {"ps5", "PlayStation 5"}},
      "Automatic: from the controller connected when the game starts. Xbox controllers and the Steam Deck get Xbox icons, DualShock 4 PS4 icons, DualSense PS5 icons, Switch controllers the originals. In Chinese, Japanese, Korean, Russian and the Portuguese translation the packs don't reach the text, so the same icons are drawn as with Draw the button icons live.");
    B("live_button_icons", "Input", "Controls", "Draw the button icons live", LIVE_YES, "0",
      "The runtime redraws the game's own button icons as you play, with no icon pack: Automatic follows the controller in use and switches when you change controllers, and every prompt shows the button that now does the action (Game buttons, Confirm / back in menus). Unknown controllers get Xbox icons.");
    B("keyboard_icons", "Input", "Controls", "Show keyboard keys in prompts", LIVE_YES, "1",
      "While you play with the keyboard or mouse, the game's button prompts show the keys you set (Keyboard) instead of controller buttons. Pressing a controller button brings its icons back.");
    C("audio_channels", "Audio", "Audio", "Speakers", LIVE_YES, "stereo", {{"stereo", "Stereo"}, {"mono", "Mono"}, {"5.1", "5.1 surround"}},
      "Mono: both sides play the whole mix, for one ear or one speaker. 5.1: the game's own surround mix (front, centre, subwoofer, rear) goes to your 5.1 speakers or receiver. On stereo speakers Windows mixes it down.");
    C("menu_buttons", "Input", "Controls", "Confirm / back in menus", LIVE_YES, "game", {{"game", "As in the game"}, {"swap", "Swapped (A = bottom)"}},
      "Swapped: in the game's menus (pause, map, options, dialogs, title, Boss Rush's screens) and in conversations such as ADAM's, A and B change places, so the bottom button confirms like on Xbox and PlayStation. Gameplay buttons stay the same.");
    B("remap_in_menus", "Input", "Controls", "Remapped buttons in menus too", LIVE_YES, "0",
      "Off: in the game's menus (pause, map, dialogs, title) the right and bottom buttons stay Confirm and Back, whatever the "
      "gameplay buttons are set to (Confirm / back in menus decides which is which). On: menus use your remapped buttons too.");
    C("controller_api", "Input", "Controls", "Controller support", LIVE_RESTART, "auto", {{"auto", "Automatic"}, {"sdl", "SDL3"}, {"xinput", "XInput"}},
      "Automatic: SDL3 (Switch 2, Switch Pro, Joy-Con, DualShock 4, DualSense, 8BitDo, Xbox) when SDL3.dll is next to the game, else XInput.");
    I("controller_index", "Input", "Controls", "Player 1 controller", LIVE_YES, "0", 0, 8, 1, "0 = any connected controller.", false);
    I("stick_deadzone", "Input", "Controls", "Stick dead zone", LIVE_YES, "7000", 0, 20000, 500, "");
    I("stick_sensitivity", "Input", "Controls", "Stick sensitivity", LIVE_YES, "100", 25, 300, 5, "Percent. Above 100 the sticks reach full tilt sooner; below 100 they move more finely.");
    I("stick_deadzone_right", "Input", "Controls", "Right stick dead zone", LIVE_YES, "", -500, 20000, 500, "Same as left stick: Stick dead zone sets both sticks. Any other value: the right stick's own, and Stick dead zone sets the left stick only.");
    o.back().empty_label = "Same as left stick";
    I("stick_sensitivity_right", "Input", "Controls", "Right stick sensitivity", LIVE_YES, "", 20, 300, 5, "Same as left stick: Stick sensitivity sets both sticks. Any other value: the right stick's own, and Stick sensitivity sets the left stick only.");
    o.back().empty_label = "Same as left stick";
    B("stick_snapback", "Input", "Controls", "Ignore stick snap-back", LIVE_YES, "0", "When you let go of the left stick it can spring past the centre for a moment, which turns Samus around. On: that bounce is ignored for 60 ms after a release.");
    B("dpad_movement", "Input", "Controls", "Move with the D-pad", LIVE_YES, "0", "On: the D-pad moves Samus too (exact 8-way movement; the left stick still works), and the D-pad's own buttons move to the right stick.");
    {   // back buttons (sdl3.c sdl3_paddle_positions): each presses one button position, like the button there
        static std::vector<Choice> pc; if (pc.empty()) { pc.push_back({"", "None"}); static const char* const NUM[16] = {"0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15"};
            for (int i = 0; i < 16; i++) pc.push_back({NUM[i], POSITION_NAMES[i]}); }
        const char* ph = "A back button (Switch 2 GR / GL, Xbox Elite and DualSense Edge paddles, Steam Deck R4 / L4 / R5 / L5) presses the button chosen here. None: it does nothing.";
        C("paddle_right", "Input", "Controls", "Right back button", LIVE_YES, "", pc, ph);
        C("paddle_left", "Input", "Controls", "Left back button", LIVE_YES, "", pc, ph);
        C("paddle_right2", "Input", "Controls", "Second right back button", LIVE_YES, "", pc, ph);
        C("paddle_left2", "Input", "Controls", "Second left back button", LIVE_YES, "", pc, ph);
    }
    I("rumble", "Input", "Controls", "Rumble strength", LIVE_YES, "100", 0, 200, 10, "0 = off. Up to 200% boosts soft effects.");
    B("hd_rumble", "Input", "Controls", "HD rumble", LIVE_RESTART, "1", "Switch Pro Controller, Switch 2 Pro Controller, Joy-Con and DualSense play the game's own vibration, left and right, like on the Switch. Made by RenHDrum.");
    C("trigger_effect", "Input", "Controls", "DualSense trigger kick", LIVE_YES, "100", {{"0", "Off"}, {"25", "25%"}, {"50", "50%"}, {"75", "75%"}, {"100", "100%"}, {"125", "125%"}},
      "L2 and R2 kick back with the game's rumble while you hold them. Needs HD rumble.");
    I("controller_speaker", "Input", "Controls", "DualSense speaker clicks", LIVE_YES, "60", 0, 100, 10, "The controller's speaker adds short clicks to the rumble. 0 = off. Needs HD rumble.");
    B("hd_rumble_xbox", "Input", "Controls", "HD rumble on Xbox and DualShock 4", LIVE_YES, "0", "On: finer, but much softer than these controllers' normal rumble. Needs HD rumble.");
    I("auto_repeat_rate", "Input", "Controls", "Auto-repeat speed", LIVE_YES, "10", 2, 15, 1, "Presses per second while an auto-repeat button is held.");
    B("deck_trackpad_rumble", "Input", "Controls", "Steam Deck trackpad rumble", LIVE_RESTART, "0", "On a Steam Deck the trackpads also play the game's vibration frequencies, on top of the normal grip rumble.");
    // Advanced
    B("wait_for_shaders", "Launcher", "Advanced", "Wait for new shaders", LIVE_RESTART, "1", "On: no missing objects, a short stutter the first time an effect appears. Off: no stutter, objects can pop in.");
    B("prebuild_shaders", "Graphics", "Advanced", "Build all shaders before playing", LIVE_RESTART, "1",
      "OpenGL: the first start after an update or driver change takes up to about 30 s. Native Vulkan: the game's shaders are prepared in the background while the title screen plays, so the first session stutters much less.");
    B("low_priority_shader_compiler", "Performance", "Advanced", "Compile shaders at low priority", LIVE_RESTART, "1", "");
    B("sleep_waits", "Performance", "Advanced", "Sleep instead of spinning while waiting for the driver", LIVE_RESTART, "1", "Frees CPU time on 2-4 core PCs.");
    C("texture_threads", "Performance", "Advanced", "Texture unpacking threads", LIVE_RESTART, "0", {{"0", "Automatic"}, {"1", "1"}, {"2", "2"}, {"4", "4"}, {"8", "8"}}, "");
    C("memory_gb", "Performance", "Advanced", "Memory the game sees", LIVE_RESTART, "0", {{"0", "Automatic"}, {"4", "4 GB"}, {"6", "6 GB"}, {"8", "8 GB"}}, "Larger values only help heavily modded games.");
    B("smooth_recording", "Recording", "Advanced", "Smooth F7 recordings", LIVE_YES, "1", "Slow motion while recording if the PC can't keep up; the video plays at normal speed.");
    C("recording_fps", "Recording", "Advanced", "Recording FPS", LIVE_YES, "60", {{"30", "30"}, {"60", "60"}}, "");
    C("log", "Debug", "Advanced", "Log detail", LIVE_YES, "1", {{"1", "Normal"}, {"2", "Everything (slow)"}}, "");
    B("diag", "Debug", "Advanced", "Automatic diagnostic dumps", LIVE_YES, "0", "");
    B("profile", "Debug", "Advanced", "CPU profiler (profile.txt every 10 s)", LIVE_RESTART, "0", "");
    C("menu_shortcut", "Launcher", "Controls", "In-game menu button", LIVE_YES, "home", {{"home", "Home / Guide / PS"}, {"minus_plus", "- and + together"}, {"l3_r3", "L3 + R3 held 1 s"}},
      "F1 and Esc on the keyboard always open the menu.");
    C("freeze_button", "Input", "Controls", "Freeze game button", LIVE_YES, "none", {{"none", "None"}, {"home", "Home / Guide / PS"}, {"minus_plus", "- and + together"}, {"l3_r3", "L3 + R3 together"}},
      "Stops the game where it is, with no pause menu (the sound stops too); the same button lets it run again. On the keyboard: Pause (Keyboard and mouse). When it is the in-game menu's button, the menu wins.");
    B("freeze_on_focus_loss", "Input", "Controls", "Freeze when the window is in the background", LIVE_YES, "0", "On: the game and its sound stop where they are while you are in another window (Alt+Tab, another app in front); they run again when the game is back in front.");
    B("freeze_on_pad_loss", "Input", "Controls", "Freeze when the controller disconnects", LIVE_YES, "0", "On: the game and its sound stop when player 1's controller is switched off, runs out of battery or is unplugged. They run again when a controller is back, or on any key, click or button.");
    C("photo_button", "Input", "Controls", "Photo mode button", LIVE_YES, "l3_r3", {{"none", "None"}, {"home", "Home / Guide / PS"}, {"minus_plus", "- and + together"}, {"l3_r3", "L3 + R3 together"}},
      "Starts and leaves photo mode when Photo mode shortcut (Gameplay) is on. On the keyboard: F9 (Keyboard and mouse). When it is the in-game menu's or the freeze button, those win.");
    B("skip_launcher", "Launcher", "Advanced", "Start the game directly (skip the Play screen)", LIVE_RESTART, "0", "Hold Shift while starting, or turn it off in the in-game menu (Gameplay > Startup), to see the Play screen again.");
    B("save_backups", "Saves", "Play", "Back up saves automatically", LIVE_YES, "1", "When the game starts, after a save while you play, and when it ends; only if the saves changed.");
    I("save_backup_keep", "Saves", "Play", "Automatic backups to keep", LIVE_YES, "10", 3, 50, 1, "Older automatic ones are deleted. Backups you made yourself never are.");
    I("save_backup_minutes", "Saves", "Play", "Minutes between backups while you play", LIVE_YES, "30", 5, 60, 5, "");
    B("continue", "Launcher", "Advanced", "Start in the newest save", LIVE_RESTART, "0", "The game starts in the file you saved last, without the title or a menu.");
    return o;
}
std::string choice_label(const Opt& o, int i) {
    const char* v = o.choices[i].value;
    if (!strcmp(o.key, "language")) {   // each language by its own name, so a player who can't read the current one finds theirs
        int g = atoi(v); if (g >= 100) return T(o.choices[i].label) + std::string(" \xE2\x80\x94 ") + T("fan translation");   // no menus in it (lang_packs.h)
        UiLang l = lang_from_game(g); std::string n = lang_native_name(l);
        if (g == 1) return n + " (US)"; if (g == 12) return n + " (UK)"; if (g == 2) return n + " (France)"; if (g == 13) return n + " (Canada)";
        if (g == 5) return n + " (Espa\xC3\xB1" "a)"; if (g == 9) return n + " \xE2\x80\x94 " + T("fan translation");
        return n;
    }
    if (!strcmp(o.key, "ui_language") && strcmp(v, "auto")) { for (int l = 0; l < LANG_COUNT; l++) if (!strcmp(v, lang_code((UiLang)l))) return lang_native_name((UiLang)l); }
    return T(o.choices[i].label);
}
const std::vector<Opt>& options() { static std::vector<Opt> o = build_options(); return o; }
const char* const DLSS_UP_HELP = "DLSS (NVIDIA RTX cards) needs Native Vulkan and replaces TAA and DLAA. With OpenGL, or where DLSS can't run, FSR 1 does the upscaling.";
void offer_dlss(bool on) {
    for (auto& o : const_cast<std::vector<Opt>&>(options())) if (!strcmp(o.key, "upscaler")) {
        auto& c = o.choices; auto it = std::find_if(c.begin(), c.end(), [](const Choice& x) { return !strcmp(x.value, "dlss"); });
        if (on && it == c.end()) c.push_back({"dlss", "NVIDIA DLSS"}); else if (!on && it != c.end()) c.erase(it);
    }
}
const Opt* find_option(const char* key) { for (auto& o : options()) if (!strcmp(o.key, key)) return &o; return nullptr; }

// a value as a number to compare the choices by (the frame rate's words: 1 = 60, 0 = unlimited); false: not a number
static bool choice_num(const Opt& o, const char* s, double* x) {
    char* e; *x = strtod(s, &e); if (e == s || *e) return false;
    if (!strcmp(o.key, "fps_limit")) { if (*x == 1) *x = 60; else if (*x <= 0) *x = 1e9; }
    return true;
}
int opt_choice_items(const Opt& o, const std::string& cur, std::vector<std::string>* items, int* custom) {
    int n = (int)o.choices.size(), idx = -1; double x = 0, a, b; bool num = choice_num(o, cur.c_str(), &x);
    items->clear(); for (int i = 0; i < n; i++) items->push_back(choice_label(o, i));
    *custom = -1;
    const char* want = cur.empty() ? o.def : cur.c_str();
    for (int i = 0; i < n && idx < 0; i++) if (!strcmp(want, o.choices[i].value)) idx = i;
    for (int i = 0; i < n && idx < 0; i++) if (num && choice_num(o, o.choices[i].value, &a) && a == x) idx = i;   // "60", "2.0"
    if (idx < 0 && num && x < 0 && !*o.choices[0].value) idx = 0;   // back buttons: -1 = none, as empty
    if (idx >= 0) return idx;
    // between the two choices around it (rising or falling), else past the nearer end
    int at = -1;
    for (int i = 0; num && at < 0 && i + 1 < n; i++)
        if (choice_num(o, o.choices[i].value, &a) && choice_num(o, o.choices[i + 1].value, &b) && ((a < x && x < b) || (b < x && x < a))) at = i + 1;
    if (at < 0) at = num && choice_num(o, o.choices[n - 1].value, &b) && !(choice_num(o, o.choices[0].value, &a) && fabs(x - a) < fabs(x - b)) ? n : 0;
    items->insert(items->begin() + at, fmt(T("Custom (%s)"), cur.c_str())); *custom = at;
    return at;
}
bool row_opt_choice(const char* id, const Opt& o, const std::string& cur, const char* tag, std::string* out) {
    std::vector<std::string> items; int own, idx = opt_choice_items(o, cur, &items, &own);
    if (!row_choice(id, o.label, &idx, items, tag) || idx == own) return false;
    *out = o.choices[own >= 0 && idx > own ? idx - 1 : idx].value; return true;
}

} // namespace ui
