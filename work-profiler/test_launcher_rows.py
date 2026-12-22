# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Launcher rows without a window: (1) every choice text of the settings table, in every menu language, stays between its
two arrows (ui.cpp arrows_value); (2) SAVES > Restore a backup (fe.cpp restore_rows) driven like a controller: it asks
first, starts on CANCEL, restores the backup asked about, and the focus comes back. Uses Dear ImGui as built by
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
harness = r'''
#include <algorithm>
#include <cstdio>
#include <cstring>
#include "imgui.h"
#include "imgui_internal.h"
#include "dread_ui/ui.h"
#include "dread_ui/fe_sys.h"
using namespace ui;
static std::string g_flash; static void flash(const std::string& s) { g_flash = T(s); }
static std::vector<std::string> g_done; static bool g_refuse; static int g_n = 3;
namespace fe {
std::vector<SaveBackup> backups_list() { std::vector<SaveBackup> v; for (int i = 0; i < g_n; i++) { SaveBackup b; b.name = i == 1 ? "auto-20261221-10111" + std::to_string(i) : "Metroid-Dread-saves-20261221-10101" + std::to_string(i) + ".zip"; b.path = "p" + std::to_string(i); b.bytes = 40960; v.push_back(b); } return v; }
bool restore_backup(const std::string& p, std::string* e) { if (g_refuse) { *e = "The game is running."; return false; } g_done.push_back(p); return true; }
}
using namespace fe;
extern "C" void prompts_parse_map(const char*, int* m) { for (int i = 0; i < 16; i++) m[i] = i; }   // prompts.c, not used here
extern "C" int prompts_position(int b, const int*, int) { return b; }
''' + rows + r'''
static int fails; static void check(bool ok, const char* what) { if (!ok) { fails++; printf("FAIL %s\n", what); } }
template <class F> static void frame(F draw, bool confirm = false, int down = 0) {
    ImGuiIO& io = ImGui::GetIO(); io.DisplaySize = {1920, 1080}; io.DeltaTime = 1 / 60.0f; ImGui::NewFrame(); nav_frame_begin();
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
    frame(page, true); idle(); check(g_bk_open && g_bk.size() == 3, "confirm opens the list");
    frame(page, false, 1); frame(page, false, 1); check(on("##rs1"), "down to the second backup");
    frame(page, true); check(g_done.empty() && g_bk_ask == "p1", "RESTORE asks first");
    idle(); check(on("##rsno"), "the question starts on CANCEL");
    frame(page, true); idle(); idle(); check(g_done.empty() && g_bk_ask.empty() && on("##rsl"), "CANCEL restores nothing, the focus is back");
    frame(page, false, 1); frame(page, false, 1); frame(page, true); idle(); frame(page, false, 1); check(on("##rsyes"), "down: RESTORE");
    frame(page, true); check(g_done.size() == 1 && g_done[0] == "p1", "RESTORE restores that backup, once"); idle(); idle();
    check(g_done.size() == 1 && on("##rsl") && !g_bk_bad && g_bk_msg.find("2026-12-21  10:11:11") != std::string::npos && g_bk_msg.find("automatic") != std::string::npos, "the result shows, the focus is back");
    g_refuse = true; frame(page, false, 1); frame(page, true); idle(); frame(page, false, 1); frame(page, true); idle();
    check(g_bk_bad && g_bk_msg.find("The game is running.") != std::string::npos, "a refusal says why");
    g_refuse = false; frame(page, true); check(!g_bk_open, "CLOSE closes the list"); g_n = 0; frame(page, true); idle(); check(!g_bk_open && g_flash == "No backups yet.", "no backups: says so");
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
