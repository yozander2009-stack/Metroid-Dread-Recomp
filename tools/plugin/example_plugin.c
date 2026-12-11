/* example_plugin.c - the smallest complete code mod (runtime/plugin/swr_plugin.h).

   Install as <game>_data/mods/example/ with:
     mod.json          {"title": "Example plugin", "version": "1.0",
                        "hooks": [{"name": "frame", "kind": "label", "at": "0x8006A60"}]}
     plugin/example.dll
   then let the Play screen rebuild the game code (it does when a mod's hooks change).

   Build (the game's bundled Clang; -I the recompiler's runtime folder for cpu.h and plugin/swr_plugin.h):
     clang -shared -O2 -I <game>/recompiler/runtime example_plugin.c -o example.dll
*/
#include <stdio.h>
#include <string.h>
#include "cpu.h"
#include "plugin/swr_plugin.h"

static const SwrPluginApi* A;
static volatile unsigned g_frames;     /* counted by the guest hook */
static int g_show = 1;
static char g_text[32] = "hello";

/* 0x8006A60: an empty function the game calls once per logic frame (after CGame::Update) */
static int on_game_frame(CPU* c) { (void)c; g_frames++; return SWR_HOOK_CONTINUE; }

static void tab(const SwrUi* ui, void* user) {
    (void)user;
    char b[64];
    ui->section("EXAMPLE");
    if (ui->row_bool("##ex_show", "Show the HUD label", &g_show, NULL)) A->setting_set("show", g_show ? "1" : "0");
    if (ui->row_input("##ex_text", "Label text", g_text, sizeof g_text, SWR_INPUT_ANY)) A->setting_set("text", g_text);
    snprintf(b, sizeof b, "%u", g_frames);
    ui->row_text("Game frames seen by the hook", b);
    if (ui->row_button("##ex_note", "Show a notice", "TRY", 1)) A->notice("A notice from the example plugin", 3.f);
    ui->help_text("This tab, the label and the notice come from tools/plugin/example_plugin.c.");
}

static void hud(const SwrUi* ui, void* user) {
    (void)user;
    if (!g_show) return;
    float s = ui->scale, w, h;
    char b[96]; snprintf(b, sizeof b, "%s  |  frame %u", g_text, g_frames);
    ui->text_size(20 * s, b, &w, &h);
    ui->chamfer(16 * s, 16 * s, 16 * s + w + 32 * s, 16 * s + h + 16 * s, 8 * s, ui->color(SWR_COL_PANEL), ui->color(SWR_COL_LINE));
    ui->text(32 * s, 24 * s, 20 * s, ui->color(SWR_COL_TEXT), b);
}

SWR_PLUGIN_EXPORT int swr_plugin_init(const SwrPluginApi* api, uint32_t version, const char** message) {
    (void)version;
    if (!api || api->size < offsetof(SwrPluginApi, menu_is_open) + sizeof api->menu_is_open) { *message = "This game is too old for the example plugin."; return 1; }
    A = api;
    g_show = strcmp(api->setting_get("show", "1"), "0") != 0;
    snprintf(g_text, sizeof g_text, "%s", api->setting_get("text", "hello"));
    if (api->hook("frame", on_game_frame)) api->log("the frame hook is not in the game code yet");
    api->menu_tab("EXAMPLE", tab, NULL);
    api->hud(hud, NULL);
    api->notice("Example plugin loaded", 4.f);
    api->log("loaded (runtime %s, mod folder %s)", api->runtime_version, api->mod_dir);
    return 0;
}
