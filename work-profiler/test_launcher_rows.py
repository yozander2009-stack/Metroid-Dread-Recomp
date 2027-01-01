# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Launcher rows without a window: (1) every choice text of the settings table, in every menu language, stays between its
two arrows (ui.cpp arrows_value); (2) SAVES > Restore a backup (fe.cpp restore_rows) driven like a controller: it asks
first, starts on CANCEL, restores the backup asked about, and the focus comes back; (3) a value no choice has
(fps_limit=165 before it was offered, resolution=2.3) stays until the player changes it, and the first press goes to the
nearest one on that side; (4) CONTROLS > Menus: None for Previous / Next / Play survives a restart (bindings_from_string)
and is never offered for Confirm / Back; (5) the footer's messages stay inside the window and off the key hints; (6) CONTROLS >
Keyboard: SET, then a click on CANCEL, another row or beside them sets no key (#179), on the row's text the left mouse button. Uses Dear ImGui as built by
build_imgui.py and this PC's fonts; no saves or game files are read.
Run: python -B work-profiler/test_launcher_rows.py --cxx /path/to/g++ [--imgui folder with imgui.h and libimgui.a]
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
ap.add_argument('--imgui', default=str(ROOT / 'runtime/imgui'))
a = ap.parse_args()

s = (ROOT / 'runtime/dread_ui/fe.cpp').read_text(encoding='utf-8')
i = s.index('static std::vector<SaveBackup> g_bk;')
rows = s[i:s.index('\nstatic void page_play()', i)]
i = s.index('    std::vector<std::string> pos(POSITION_NAMES')   # page_controls: the menu buttons' rows
binds = s[i:s.index('\n    if (gl) nav_game_layout(b', i)]
i = s.index('    // a message goes right of the key hints')   # frame(): the footer's text
footer = s[i:s.index('\n    ImGui::End();', i)]
i = s.index('static const char* const BUTTON_ACTIONS'); kb = s[i:s.index('};', i) + 2] + '\n'   # Controls > Keyboard: the actions, and a row that waits for its key
i = s.index('static const char KB_DEFAULT[]')
kb += s[i:s.index('};', s.index('static const char* const KB_ACTIONS', i)) + 2] + '\n'
i = s.index('static int g_kb_capture = -1;')
kb += s[i:s.index('\n// a pack added by hand', i)]
i = kb.index('#ifdef _WIN32')   # key names: each system's own
kb = kb[:i] + 'static std::string key_name(int vk) { return std::to_string(vk); } static bool kb_reserved(int vk) { return vk == 27; }' + kb[kb.index('#endif', i) + 6:]
harness = r'''
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include "imgui.h"
#include "imgui_internal.h"
#include "dread_ui/ui.h"
#include "dread_ui/fe_sys.h"
#include "achievements.h"
using namespace ui;
static std::string g_flash; static void flash(const std::string& s) { g_flash = T(s); }
static std::vector<std::string> g_done; static bool g_refuse; static int g_n = 3;
namespace fe {
bool backup_elsewhere(const std::string& n) { return n.find("-ffffff") != std::string::npos; }
std::vector<SaveBackup> backups_list() { std::vector<SaveBackup> v; for (int i = 0; i < g_n; i++) { SaveBackup b; b.name = i == 1 ? "auto-20261221-10111" + std::to_string(i) : "Metroid-Dread-saves-20261221-10101" + std::to_string(i) + ".zip"; b.path = "p" + std::to_string(i); b.bytes = 40960; v.push_back(b); } return v; }
SaveInfo backup_info(const SaveBackup& b) { SaveInfo r; r.ok = b.path != "p2"; return r; }   // the third one is damaged
bool restore_backup(const std::string& p, std::string* e) { if (g_refuse) { *e = "The game is running."; return false; } g_done.push_back(p); return true; }
}
using namespace fe;
extern "C" void prompts_parse_map(const char*, int* m) { for (int i = 0; i < 16; i++) m[i] = i; }   // prompts.c, not used here
extern "C" int prompts_position(int b, const int*, int) { return b; }
extern "C" int practice_area_count(void) { return 0; } extern "C" const char* practice_area_id(int) { return ""; } extern "C" const char* practice_area_name(int) { return ""; }   // practice.c
extern "C" int ach_count(void) { return 0; }   // achievements.c, not used here
extern "C" int ach_get(int, AchView*) { return 0; }
extern "C" int ach_block(void) { return 0; }
''' + rows + r'''
static Nav g_nav; static struct { std::string name; } g_pad; enum { PG_SETUP, PG_PLAY }; static int g_page = PG_PLAY; static double g_flash_t = -100; static std::vector<int> g_ask;
static PromptStyle fe_style(const std::string&) { return PROMPT_XBOX; }
static bool g_hints;   // drawn this frame
static std::map<std::string, std::string> g_kv; static std::string get(const char* k) { return g_kv[k]; } static void set(const char* k, const std::string& v) { g_kv[k] = v; }
''' + kb + r'''
static void foot(float W, float H) { ImDrawList* dl = ImGui::GetWindowDrawList();
''' + footer + r'''
    g_hints = hints; }
static bool bind_rows(bool gl, int* out) {
''' + binds + r'''
    memcpy(out, b, sizeof b); return ch; }
static int fails; static void check(bool ok, const char* what) { if (!ok) { fails++; printf("FAIL %s\n", what); } }
static ImVec2 g_size(1920, 1080);
template <class F> static void frame(F draw, bool confirm = false, int down = 0) {
    ImGuiIO& io = ImGui::GetIO(); io.DisplaySize = g_size; io.DeltaTime = 1 / 60.0f; ImGui::NewFrame(); nav_frame_begin();
    g_row = RowCtx(); g_row.confirm = confirm;
    ImGui::SetNextWindowPos({0, 0}); ImGui::SetNextWindowSize({1150, 300}); ImGui::Begin("w", nullptr, ImGuiWindowFlags_NoDecoration);
    draw(); ImGui::End(); nav_after(down, false, false, 0); ImGui::Render();
    for (ImTextureData* t : *ImGui::GetDrawData()->Textures) if (t->Status != ImTextureStatus_OK) { if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); } else { t->SetTexID(1); t->SetStatus(ImTextureStatus_OK); } }
}
static bool on(const char* id) { ImGuiWindow* w = ImGui::FindWindowByName("w"); return ImGui::GetCurrentContext()->NavId == w->GetID(id); }
int main() {
    lang_set("ja", "0"); ImGui::CreateContext(); ImGuiIO& io = ImGui::GetIO(); io.IniFilename = nullptr;
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad; io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    load_fonts(io); apply_style(1.0f);
    int texts = 0; float worst = 0; std::string wt;
    for (int l = 0; l < LANG_COUNT; l++) {
        lang_set(lang_code((UiLang)l), "1");
        for (auto& o : options()) {
            if (o.type != OPT_CHOICE) continue;
            std::vector<std::string> items; for (int i = 0; i < (int)o.choices.size(); i++) items.push_back(choice_label(o, i));
            for (int i = 0; i < (int)items.size(); i++) {
                int idx = i; frame([&] { row_choice("##c", "x", &idx, items); });
                if (items[i].empty()) continue;
                float lo = 1e9f, hi = -1e9f, c0 = 0, c1 = 0;   // the value's draw command: the one clipped to the box
                for (const ImDrawList* d : ImGui::GetDrawData()->CmdLists) for (auto& c : d->CmdBuffer) {
                    if (c.ClipRect.z - c.ClipRect.x < 280 || c.ClipRect.z - c.ClipRect.x > 290) continue;
                    c0 = c.ClipRect.x; c1 = c.ClipRect.z;
                    for (unsigned k = 0; k < c.ElemCount; k++) { float x = d->VtxBuffer[c.VtxOffset + d->IdxBuffer[c.IdxOffset + k]].pos.x; lo = std::min(lo, x); hi = std::max(hi, x); } }
                texts++; if (hi < lo) { check(false, ("no text drawn: " + items[i]).c_str()); continue; }
                float over = std::max(c0 - lo, hi - c1); if (hi - lo > worst) { worst = hi - lo; wt = std::string(lang_code((UiLang)l)) + ": " + items[i]; }
                if (over > 0) { fails++; printf("FAIL cut off (%.0f of %.0f units): %s %s: %s\n", hi - lo, c1 - c0, lang_code((UiLang)l), o.key, items[i].c_str()); }
            }
        }
    }
    printf("%d choice texts in %d languages; the widest: %.0f of 288 units (%s)\n", texts, (int)LANG_COUNT, worst, wt.c_str());

    lang_set("en", "1"); auto page = [] { if (row_button("##bk", "Back up saves now", "BACK UP")) {} restore_rows(); row_button("##ob", "Open backups folder", "OPEN"); };
    auto idle = [&] { frame(page); };
    g_focus_first = true; idle(); idle(); check(on("##bk"), "the first row has the focus");
    frame(page, false, 1); check(on("##rsl"), "down: Restore a backup");
    frame(page, true); idle(); check(g_bk_open && g_bk.size() == 3, "confirm opens the list, no more"); check(g_bk_ask.empty(), "the press that opens the list asks nothing"); idle(); check(on("##rs0"), "opening the list goes to the newest backup");
    idle(); idle(); check(g_bk_info.size() == 3 && g_bk_info["p0"].ok && !g_bk_info["p2"].ok, "each backup is read, one per frame");
    frame(page, false, 1); check(on("##rs1"), "down to the second backup");
    frame(page, true); check(g_done.empty() && g_bk_ask == "p1", "RESTORE asks first");
    idle(); check(on("##rsno"), "the question starts on CANCEL");
    frame(page, true); idle(); idle(); check(g_done.empty() && g_bk_ask.empty() && on("##rsl"), "CANCEL restores nothing, the focus is back");
    frame(page, false, 1); frame(page, false, 1); frame(page, true); idle(); frame(page, false, 1); check(on("##rsyes"), "down: RESTORE");
    frame(page, true); check(g_done.size() == 1 && g_done[0] == "p1", "RESTORE restores that backup, once"); idle(); idle();
    check(g_done.size() == 1 && on("##rsl") && !g_bk_bad && g_bk_msg.find("2026-12-21  10:11:11") != std::string::npos && g_bk_msg.find("automatic") != std::string::npos, "the result shows, the focus is back");
    g_refuse = true; frame(page, false, 1); frame(page, true); idle(); frame(page, false, 1); frame(page, true); idle();
    check(g_bk_bad && g_bk_msg.find("The game is running.") != std::string::npos, "a refusal says why");
    g_refuse = false; frame(page, true); check(!g_bk_open, "CLOSE closes the list"); g_n = 0; frame(page, true); idle(); check(!g_bk_open && g_flash == "No backups yet.", "no backups: says so");

    // (3) values set by hand
    std::string cur, shown; auto opt = [&](const char* k) { const Opt& o = *find_option(k); std::vector<std::string> it; int own; int i = opt_choice_items(o, cur, &it, &own); shown = it[i];
        g_focus_first = true; auto page1 = [&] { std::string v; if (row_opt_choice("##o", o, cur, "", &v)) cur = v; }; frame(page1); frame(page1); frame(page1); return page1; };
    auto press = [&](const char* k, const char* from, bool left) { cur = from; auto p1 = opt(k); check(cur == from, "a hand-set value stays while shown");
        frame([&] { g_row.confirm = false; g_row.pad_left = left; g_row.pad_right = !left; p1(); }); return cur; };
    check(press("fps_limit", "100", true) == "90" && shown == "Custom (100)", "100 FPS, left: 90");
    check(press("fps_limit", "100", false) == "120", "100 FPS, right: 120");
    check(press("fps_limit", "35", true) == "30" && press("fps_limit", "35", false) == "40", "35 FPS: 30 / 40");
    check(press("fps_limit", "300", true) == "240" && press("fps_limit", "300", false) == "0", "300 FPS: 240 / unlimited");
    check(press("fps_limit", "165", true) == "144" && shown == "165 FPS", "165 FPS is a choice of its own");
    check(press("fps_limit", "60", true) == "40" && shown == "60 FPS (console)", "60 is the 60 FPS choice (1)");
    check(press("fps_limit", "", false) == "90" && shown == "60 FPS (console)", "empty: the default");
    check(press("anisotropy", "3", false) == "4" && press("anisotropy", "3", true) == "2" && shown == "Custom (3)", "anisotropy=3: 2 / 4");
    for (auto& o : options()) if (o.type == OPT_CHOICE) for (auto& c : o.choices) { std::vector<std::string> it; int own;   // every choice: shown as itself
        int i = opt_choice_items(o, c.value, &it, &own); check(own < 0 && it.size() == o.choices.size() && !strcmp(o.choices[i].value, c.value), (std::string("a choice of ") + o.key + " shown as custom: " + c.value).c_str()); }
    float v = 0; auto sl = [&] { row_slider("##s", "x", &v, 0.25f, 9.6f, 0.05f, ""); };
    auto slide = [&](float from, int dir) { v = from; g_focus_first = true; frame(sl); frame(sl); frame(sl); check(v == from, "a slider leaves a hand-set value alone");
        if (dir) frame([&] { g_row.pad_left = dir < 0; g_row.pad_right = dir > 0; sl(); }); return v; };
    auto near = [](float a, float b) { return a > b - 0.001f && a < b + 0.001f; };
    check(near(slide(2.33f, -1), 2.30f) && near(slide(2.33f, 1), 2.35f) && near(slide(2.0f, -1), 1.95f) && near(slide(2.0f, 1), 2.05f), "resolution=2.33: 2.30 / 2.35, 2 as before");
    check(near(slide(12, -1), 9.6f) && slide(12, 1) == 12 && near(slide(0.1f, 1), 0.25f) && slide(0.1f, -1) == 0.1f, "past an end: back inside, never further out");
    std::vector<ResPreset> pre = res_presets(true, "16:9"); int pick = -1; std::vector<std::string> names; for (auto& p : pre) names.push_back(p.name);
    auto chips = [&](float scale, bool left) { auto row = [&] { pick = row_chips("##p", "Preset", names, res_preset_index(pre, scale), nullptr, res_preset_before(pre, scale)); };
        g_focus_first = true; frame(row); frame(row); frame([&] { g_row.pad_left = left; g_row.pad_right = !left; row(); }); return pick >= 0 ? pre[pick].scale : 0; };
    float lower = 0, higher = 0; for (auto& p : pre) { if (p.scale < 2.3f) lower = p.scale; else if (!higher) higher = p.scale; }
    check(chips(2.3f, true) == lower && chips(2.3f, false) == higher, "the presets next to 2.3x");

    // (4) menu buttons
    int b[NAV_COUNT] = {9, 9, 9, 9, 9};
    check(bindings_from_string("1,0,-1,-1,-1", b) && b[0] == 1 && b[2] == -1 && b[3] == -1 && b[4] == -1 && bindings_to_string(b) == "1,0,-1,-1,-1", "None for the last three is read back");
    int keep[NAV_COUNT]; memcpy(keep, b, sizeof b);
    for (const char* bad : {"-1,0,6,7,10", "1,-1,6,7,10", "1,0,6,6,10", "1,0,-2,7,10", "1,0,12,7,10", "1,0,6,7", ""}) check(!bindings_from_string(bad, b) && !memcmp(b, keep, sizeof b), bad);
    for (int gl = 0; gl < 2; gl++) for (int i = gl ? NAV_PREV : 0; i < NAV_COUNT; i++) {   // left from the first button: the list's end
        int out[NAV_COUNT]; for (int j = 0; j < NAV_COUNT; j++) g_nav.bind[j] = j == i ? 0 : j + 1;
        auto r = [&] { bind_rows(gl != 0, out); }; g_focus_first = true; frame(r); frame(r); for (int j = gl ? NAV_PREV : 0; j < i; j++) frame(r, false, 1);
        check(on(("##nb" + std::to_string(i)).c_str()), "the row has the focus"); frame([&] { g_row.pad_left = true; r(); });
        check(out[i] == (i >= NAV_PREV ? -1 : 11), "None only for Previous, Next and Play");
        g_nav.bind[i] = -1; frame(r); check(out[i] == -1, "None stays None"); }

    // (5) the footer: the message's own colour tells its vertices from the hints'
    g_page = PG_PLAY; const std::string path = "C:\\Users\\Player\\Downloads\\MetroidDread-PC-v0.7.0-Windows-x64\\Metroid Dread\\reports\\Metroid-Dread-report-20261221-101112.zip";
    const std::string msgs[] = {"Saves restored", "Logs packed: " + path + ". Drag it into the bug report.", "Logs packed: " + path + " " + path + ". Drag it into the bug report."};
    for (ImVec2 win : {ImVec2(1280, 720), ImVec2(1280, 800), ImVec2(1920, 1080), ImVec2(3840, 2160)}) for (int pad = 0; pad < 2; pad++) for (auto& m : msgs) {
        float W = win.x, H = win.y; apply_style(std::max(std::min(0.85f, W / 1500.0f), std::max(0.55f, std::min(2.2f, std::min(H / 1080.0f, W / 1700.0f)))));
        g_nav.any_pad = pad != 0; g_nav.enabled = true;
        g_size = win; auto draw = [&] { ImGui::SetNextWindowPos({0, H - S(70)}); ImGui::SetNextWindowSize({W, S(70)}); ImGui::Begin("##foot", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs); foot(W, H); ImGui::End(); };
        g_flash.clear(); frame(draw); frame(draw); check(g_hints, "no message: the hints");
        g_flash = m; g_flash_t = ImGui::GetTime(); frame(draw); frame(draw);
        float x0 = 1e9f, x1 = -1e9f, y0 = 1e9f, y1 = -1e9f, hx = -1e9f;
        for (const ImDrawList* d : ImGui::GetDrawData()->CmdLists) if (!strcmp(d->_OwnerName, "##foot")) for (auto& v : d->VtxBuffer) {
            if (v.col == C_CYAN) { x0 = std::min(x0, v.pos.x); x1 = std::max(x1, v.pos.x); y0 = std::min(y0, v.pos.y); y1 = std::max(y1, v.pos.y); }
            else if (g_hints && v.pos.x < W - 1) hx = std::max(hx, v.pos.x); }
        bool in = x0 < x1 && x0 >= S(28) && x1 <= W - S(28) && y0 >= H - S(70) && y1 <= H, off = !g_hints || x0 > hx;
        if (!in || !off) { fails++; printf("FAIL footer %.0fx%.0f pad=%d hints=%d: x %.0f..%.0f y %.0f..%.0f, hints end %.0f: %.40s\n", W, H, pad, g_hints, x0, x1, y0, y1, hx, m.c_str()); }
        if (m.size() < 20) check(g_hints, "a short message leaves the hints"); }
    // (6) a key waited for, and the left mouse button (fe_wndproc / x_events)
    g_size = ImVec2(1920, 1080); apply_style(1.0f);
    auto keys = [] { g_kb_drawn = false; for (int i = 16; i < 20; i++) kb_row(i, ("##kb" + std::to_string(i)).c_str(), "Move"); if (!g_kb_drawn) g_kb_capture = -1; };
    auto wait = [&](int i) { g_kb_capture = -1; g_flash.clear(); g_kv.clear(); ImGui::SetWindowFocus("w"); frame(keys); frame(keys); g_kb_capture = i; frame(keys); return g_kb_row; };
    auto now = [] { int k[24][2]; kb_parse(get("keyboard_map"), k); return std::vector<int>{k[16][0], k[17][0], k[18][0], k[19][0]}; }; const std::vector<int> wasd = {65, 87, 68, 83};
    ImRect row = wait(19); check(g_kb_capture == 19 && row.GetWidth() > 500, "Move down waits for its key");
    check(kb_click(row.Max.x - S(40), row.GetCenter().y) && g_kb_capture < 0 && now() == wasd && g_flash == "Not changed", "a click on CANCEL leaves the key");
    row = wait(19); check(!kb_click(row.GetCenter().x, row.Min.y - S(20)) && g_kb_capture < 0 && now() == wasd, "a click on another row leaves the key, and goes to that row");
    row = wait(19); check(!kb_click(row.Max.x + S(300), row.GetCenter().y) && g_kb_capture < 0 && now() == wasd, "a click beside the rows leaves the key");
    row = wait(19); check(kb_click(row.Min.x + S(60), row.GetCenter().y) && g_kb_capture < 0 && now() == std::vector<int>({65, 87, 68, 1}), "a click on the row's text: the left mouse button");
    row = wait(19); kb_assign('T'); check(now() == std::vector<int>({65, 87, 68, 'T'}), "a key"); g_kb_capture = 19; frame([] { g_kb_drawn = false; row_button("##x", "x", "GO"); if (!g_kb_drawn) g_kb_capture = -1; }); check(g_kb_capture < 0, "another page: nothing waits any more");
    printf("%d failed\n", fails); return fails != 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = os.path.join(d, 't.cpp'), os.path.join(d, 't.exe')
    Path(src).write_text(harness, encoding='utf-8')
    env = dict(os.environ); env['PATH'] = os.path.dirname(os.path.abspath(a.cxx)) + os.pathsep + env['PATH']
    subprocess.run([a.cxx, '-std=c++17', '-O1', '-w', '-static', '-DIMGUI_DISABLE_OBSOLETE_FUNCTIONS', '-DIM_ASSERT(_EXPR)=((void)0)', '-I', str(ROOT / 'runtime'), '-I', a.imgui,
                    '-o', exe, src, str(ROOT / 'runtime/dread_ui/ui.cpp'), os.path.join(a.imgui, 'libimgui.a')] + (['-lgdi32', '-limm32', '-ldwmapi', '-ld3dcompiler'] if os.name == 'nt' else []), check=True, env=env)
    raise SystemExit(subprocess.run([exe]).returncode)
