# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""The first start's language: fe.cpp language_from_locale and language_pick (the settings a new .ini gets from the
system's language), and ui.cpp lang_from_game on top (the language the menus then show); an .ini that is there keeps its language, one that can't be read
counts as none. No window or game files needed.
Run: python -B work-profiler/test_first_language.py --cxx /path/to/g++
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cxx', default=os.environ.get('CXX', 'g++'))
a = ap.parse_args()

def cut(path, start, end):
    s = (ROOT / path).read_text(encoding='utf-8')
    i = s.index(start)
    return s[i:s.index(end, i)]

fe = cut('runtime/dread_ui/fe.cpp', 'static void language_pick(', '\n// ------')
first = cut('runtime/dread_ui/fe.cpp', '    if (!g_ini.load(P.ini)', '\n')
enum = cut('runtime/dread_ui/ui.h', 'enum UiLang {', '\nconst char* T(')
codes = cut('runtime/dread_ui/ui.cpp', 'static const char* const LANG_CODES', '\nstatic const char* const LANG_NATIVE')
game = cut('runtime/dread_ui/ui.cpp', 'UiLang lang_from_game(int g) {', '\nUiLang lang_current()')
harness = r'''
#include <cctype>
#include <cstdio>
#include <map>
#include <string>
''' + enum + '\n' + codes + '\n' + game + r'''
static std::string fmt(const char*, int v) { return std::to_string(v); }
static struct { std::map<std::string, std::string> v; bool there = false, unreadable = false; bool load(int) { return there; } void set(const char* s, const char* k, const std::string& x) { v[std::string(s) + "/" + k] = x; } } g_ini;
static bool g_ini_dirty;
static struct { int ini; } P; static std::string system_locale() { return "de-DE"; }
''' + fe + r'''
static bool first_start(bool there, bool unreadable) { g_ini.v.clear(); g_ini.there = there; g_ini.unreadable = unreadable;
''' + first + r'''
    return g_ini.v["Display/language"] == "3"; }
int main() {
    struct { const char* loc; const char* game; const char* ui; UiLang shown; } C[] = {   // "" = nothing written: the defaults
        {"en-US", "1", "auto", LANG_EN}, {"en-GB", "12", "auto", LANG_EN}, {"en", "1", "auto", LANG_EN}, {"fr-FR", "2", "auto", LANG_FR},
        {"fr-CA", "13", "auto", LANG_FR}, {"fr", "2", "auto", LANG_FR}, {"de-AT", "3", "auto", LANG_DE}, {"it-IT", "4", "auto", LANG_IT},
        {"es-ES", "5", "auto", LANG_ES}, {"es", "5", "auto", LANG_ES}, {"es-MX", "14", "auto", LANG_ES_419}, {"es-419", "14", "auto", LANG_ES_419},
        {"ja-JP", "0", "auto", LANG_JA}, {"ko-KR", "7", "auto", LANG_KO}, {"nl-BE", "8", "auto", LANG_NL}, {"ru-RU", "10", "auto", LANG_RU},
        {"zh-CN", "6", "auto", LANG_ZH_HANS}, {"zh-Hans-HK", "6", "auto", LANG_ZH_HANS}, {"zh-Hant-TW", "11", "auto", LANG_ZH_HANT},
        {"zh-TW", "11", "auto", LANG_ZH_HANT}, {"zh_HK", "11", "auto", LANG_ZH_HANT}, {"pt-BR", "1", "pt_br", LANG_PT_BR}, {"pt-PT", "1", "pt_br", LANG_PT_BR},
        {"pl-PL", "", "", LANG_EN}, {"", "", "", LANG_EN}, {"C", "", "", LANG_EN}, {"fra", "", "", LANG_EN}};
    int fails = 0, n = 0;
    for (auto& c : C) {
        g_ini.v.clear(); UiLang l; int gl; if (language_from_locale(c.loc, &l, &gl)) language_pick(l, gl);
        std::string g = g_ini.v["Display/language"], u = g_ini.v["Launcher/ui_language"];
        UiLang shown = LANG_EN; if (u.empty() || u == "auto") shown = lang_from_game(g.empty() ? 1 : atoi(g.c_str())); else for (int i = 0; i < LANG_COUNT; i++) if (u == LANG_CODES[i]) shown = (UiLang)i;
        n++; if (g != c.game || u != c.ui || shown != c.shown) { fails++; printf("FAIL %s: language=%s ui_language=%s shown=%s\n", c.loc, g.c_str(), u.c_str(), LANG_CODES[shown]); }
    }
    for (int i = 0; i < LANG_COUNT; i++) {   // the setup screen's row: each language shows itself
        g_ini.v.clear(); language_pick((UiLang)i, -1); std::string u = g_ini.v["Launcher/ui_language"];
        n++; if (u == "auto" ? lang_from_game(atoi(g_ini.v["Display/language"].c_str())) != i : u != LANG_CODES[i]) { fails++; printf("FAIL row %s\n", LANG_CODES[i]); }
    }
    n += 4; if (!first_start(false, false) || first_start(true, false) || !first_start(true, true) || !first_start(false, true)) { fails++; printf("FAIL which .ini gets the system's language\n"); }
    printf("%d cases, %d failed\n", n, fails); return fails != 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    src, exe = os.path.join(d, 't.cpp'), os.path.join(d, 't.exe')
    Path(src).write_text(harness, encoding='utf-8')
    env = dict(os.environ); env['PATH'] = os.path.dirname(os.path.abspath(a.cxx)) + os.pathsep + env['PATH']
    subprocess.run([a.cxx, '-std=c++17', '-static', '-o', exe, src], check=True, env=env)
    raise SystemExit(subprocess.run([exe]).returncode)
