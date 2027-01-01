/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* HD rumble through RenHDrum by Three-Dola (https://github.com/trzz1214/RenHDrum, MIT or Apache-2.0): its library
   (renhdrum.dll / librenhdrum.so next to the game) and its bridge for recompiled games (runtime/renhdrum, unchanged)
   play the game's vibration on DualSense (voice coils, speaker, triggers; USB and Bluetooth), Switch Pro and Switch 2
   Pro Controllers, and, with [Input] hd_rumble_xbox=1, Xbox pads and DualShock 4.
   This file is what the bridge needs from the game: which controllers play, the vibration values, the settings. One
   thread does it all: RenHDrum's setup wants a large stack, and opening a DualSense takes too long for the input poll.
   Without the library, or with SWR_NO_RENHDRUM=1, rumble_hd.c plays instead. Joy-Con and the Steam Deck's trackpads are
   always rumble_hd.c's, and a pad nobody claims keeps SDL's rumble. */
#include "rt.h"
#include "rumble_ren.h"
#ifdef SWR_HAVE_RENHDRUM
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "renhdrum/renhdrum_recomp_bridge.h"

int g_opt_ren_xbox = 0;       /* ini [Input] hd_rumble_xbox */
int g_opt_ren_trigger = 100;  /* ini [Input] trigger_effect, 0..125 */
int g_opt_ren_speaker = 60;   /* ini [Input] controller_speaker, 0..100 */
#define PADS 8
static PMutex g_lk; static int g_lk_ok;
static SdlPad* g_want[PADS]; static int g_nwant;       /* the pads that play (input poll) */
static SdlPad* g_att[PADS]; static int g_xb[PADS], g_no[PADS], g_mute[PADS];   /* the pads this thread looked at (it writes, under g_lk): none of them is closed */
static SdlPad* g_close[16]; static int g_nclose;       /* gone, to be closed once this thread let go of them (input poll) */
static volatile int g_state, g_stop, g_done, g_xbox_on, g_left;

/* ---- what the bridge calls */
void hos_log(const char* fmt, ...) {
    char b[400]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    size_t n = strlen(b); while (n && b[n - 1] == '\n') b[--n] = 0;
    /* two messages come every few seconds for as long as the game runs: the Bluetooth DualSense's count, unless writes
       failed, and a sound device that won't open, unless it is a new text or 10 minutes later */
    if (!strncmp(b, "renhdrum: dualsense bt haptics: ", 32) && n > 10 && !strcmp(b + n - 10, ", 0 failed")) { LOGV("input: %s\n", b); return; }
    if (strstr(b, " open failed")) {
        static volatile u32 was; static volatile u64 at; u32 h = 2166136261u; u64 now = plat_ns();
        for (size_t i = 0; i < n; i++) h = (h ^ (u8)b[i]) * 16777619u;
        if (h == was && now - at < 600000000000ull) return;
        was = h; at = now;
    }
    LOG("input: %s\n", b);
}
int64_t hos_now_ns(void) { return (int64_t)plat_ns(); }
int hos_sdl_init(uint32_t what) {   /* SDL counts these calls: each subsystem once */
    static uint32_t have; static bool (*init)(u32);
    if ((have & what) == what) return 1;
    if (!init) *(void**)&init = sdl3_sym("SDL_InitSubSystem");
    if (!init || !init(what)) return 0;
    have |= what; return 1;
}

/* ---- this thread */
static unsigned pad_model(SdlPad* g) {
    static unsigned short (*vid)(void*), (*pid)(void*);
    if (!vid) { *(void**)&pid = sdl3_sym("SDL_GetGamepadProduct"); *(void**)&vid = sdl3_sym("SDL_GetGamepadVendor"); }
    return vid && pid ? (unsigned)vid(g) << 16 | pid(g) : 0;
}
/* a Switch Pro Controller takes rumble reports only where SDL reads it over HID. On Linux it may come through the
   kernel's driver instead: the bridge would claim it and it would stay still. Asked with a silent report */
static int pro_ok(SdlPad* g) {
    static void* (*joy)(void*); static bool (*effect)(void*, const void*, int);
    if (!joy) { *(void**)&effect = sdl3_sym("SDL_SendJoystickEffect"); *(void**)&joy = sdl3_sym("SDL_GetGamepadJoystick"); }
    static const u8 quiet[10] = {0x10, 0, 0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40};
    void* j = joy && effect ? joy(g) : NULL;
    return j && effect(j, quiet, (int)sizeof quiet);
}
static void options(void) {   /* live: set only when changed (each set writes renhdrum.ini) */
    static int had[3] = {-1, -1, -1}; int now[3] = {g_opt_ren_xbox != 0, g_opt_ren_trigger / 25 * 25, g_opt_ren_speaker};
    static const char* const key[3] = {"xbox_enabled", "trigger_strength", "dualsense_speaker_taps_volume"};
    for (int i = 0; i < 3; i++) if (now[i] != had[i]) {
        int v = -1; had[i] = now[i];
        if (rh_option_get(key[i], &v) == 0 && v != now[i]) rh_option_set(key[i], now[i]);
        if (i == 0) {   /* Xbox and DualShock 4: taken or given back now */
            if (rh_option_get("ds4_enabled", &v) == 0 && v != now[0]) rh_option_set("ds4_enabled", now[0]);
            for (int k = 0; k < PADS; k++) if (g_att[k] && g_xb[k]) { rh_detach(g_att[k]); pm_lock(&g_lk); g_att[k] = NULL; pm_unlock(&g_lk); }
        }
    }
}
static int model_bit(unsigned v, unsigned p) { return v == 0x054C && (p == 0x0CE6 || p == 0x0DF2) ? 1 : v == 0x057E && p == 0x2009 ? 2 : 0; }
/* a DualSense by USB whose sound device is muted or turned far down (rumble_hd.c ds_usb_find): RenHDrum would claim it and
   nobody would feel anything (#43). It gets SDL's rumble until the device can be heard again */
static int unheard(SdlPad* g) {
    extern int hd_ds_usb_silent(void); if (!hd_ds_usb_silent()) return 0;
    unsigned m = pad_model(g); return model_bit(m >> 16, m & 0xFFFF) == 1 && sdl3_wireless(g) != 1;
}
static void sync_pads(void) {
    SdlPad* want[PADS]; int n;
    pm_lock(&g_lk); n = g_nwant; memcpy(want, g_want, sizeof want); pm_unlock(&g_lk);
    for (int k = 0; k < PADS; k++) if (g_att[k]) {
        int keep = 0; for (int i = 0; i < n; i++) if (want[i] == g_att[k]) keep = 1;
        if (keep) {
            int q = unheard(g_att[k]); if (q == g_mute[k]) continue;
            g_mute[k] = q; LOG("input: RenHDrum %s the DualSense\n", q ? "leaves its silent sound device alone: normal rumble on" : "plays");
            if (q) rh_detach(g_att[k]); else rh_attach(g_att[k]);
            continue;
        }
        rh_detach(g_att[k]);
        pm_lock(&g_lk); g_att[k] = NULL; pm_unlock(&g_lk);
    }
    for (int i = 0; i < n; i++) {
        int at = -1, have = 0;
        for (int k = 0; k < PADS; k++) { if (g_att[k] == want[i]) have = 1; else if (!g_att[k] && at < 0) at = k; }
        if (have || at < 0) continue;
        pm_lock(&g_lk);   /* not if the poll is closing it right now (rumble_ren_closing) */
        int still = 0; for (int k = 0; k < g_nwant; k++) if (g_want[k] == want[i]) still = 1;
        if (still) g_att[at] = want[i];
        pm_unlock(&g_lk);
        if (!still) continue;
        unsigned m = pad_model(want[i]); int t = sdl3_type(want[i]), apex = m == 0x37D72501u;
        g_xb[at] = t == 1 || t == 2 || t == 4 || apex; g_no[at] = g_mute[at] = 0;
        /* the Steam Deck's own controls are never RenHDrum's here; attaching them would only start its 1 ms thread. Next
           to another pad Steam's stand-in may be a Steam Controller's, which the bridge has to see */
        if (m == 0x28DE1205u || (m == 0x28DE11FFu && n == 1)) { pm_lock(&g_lk); g_att[at] = NULL; pm_unlock(&g_lk); continue; }
        if (apex && !g_opt_ren_xbox) continue;   /* Flydigi Apex 5: the same soft rumble as an Xbox pad's, but the bridge doesn't ask for that setting */
        if (m == 0x057E2009u && !pro_ok(want[i])) { g_no[at] = 1; LOG("input: RenHDrum can't reach this Switch Pro Controller here\n"); continue; }
        if (unheard(want[i])) { g_mute[at] = 1; LOG("input: RenHDrum leaves a DualSense with a silent sound device alone: normal rumble\n"); continue; }
        rh_attach(want[i]);
    }
    /* a DualSense or Pro Controller that comes as Steam Input's stand-in, or that took no report: RenHDrum leaves it alone,
       and rumble_hd.c may find the real Pro Controller, unless RenHDrum has another (a DualSense keeps Steam's rumble) */
    int x = 0, left = 0, has = 0;
    for (int k = 0; k < PADS; k++) if (g_att[k]) {
        if (g_xb[k] && rh_pad_is_claimed(g_att[k])) x = 1;
        unsigned m = pad_model(g_att[k]); int bit = model_bit(m >> 16, m & 0xFFFF);
        if (g_no[k] || sdl3_via_steam(g_att[k])) left |= bit; else has |= bit;
    }
    g_xbox_on = x; g_left = left & ~has;
}
static void ren_thread(void* a) {
    (void)a; plat_diag_role("renhdrum");
    rh_set_switch_gen(1);   /* Dread is a Switch 1 game */
    if (!rh_load()) { LOG("input: RenHDrum: %s. The built-in HD rumble plays instead\n", rh_status_line()); g_done = 1; g_state = -1; return; }
    rh_set_enabled(1); options();
    LOG("input: HD rumble by RenHDrum (bridge %s)\n", rh_bridge_version());
    g_state = 1;
    float last[2][4]; memset(last, 0, sizeof last); u64 sent = 0, looked = 0;
    while (!g_stop) {
        u64 now = plat_ns();
        if (now - looked > 20000000ull) { looked = now; options(); sync_pads(); }
        extern int hid_rumble_hd(float v[2][4]);
        float v[2][4]; hid_rumble_hd(v);
        for (int s = 0; s < 2; s++) { if (v[s][0] > 1) v[s][0] = 1; if (v[s][2] > 1) v[s][2] = 1; if (!(v[s][1] > 0)) v[s][1] = 160; if (!(v[s][3] > 0)) v[s][3] = 320; }
        /* a change at once, else every 10 ms: the bridge takes 250 ms without values as a stop */
        if (memcmp(v, last, sizeof v) || now - sent > 10000000ull) {
            memcpy(last, v, sizeof v); sent = now;
            for (int s = 0; s < 2; s++) rh_vibration(s, v[s][0], v[s][1], v[s][2], v[s][3]);
        }
        int any = 0; for (int k = 0; k < PADS; k++) any |= g_att[k] && rh_pad_is_claimed(g_att[k]);
        plat_sleep_ns(any ? 1000000 : 20000000);
    }
    rh_shutdown();
    pm_lock(&g_lk); memset(g_att, 0, sizeof g_att); pm_unlock(&g_lk);
    g_done = 1;
}

/* ---- the backends */
int rumble_ren_start(void) {
    static int once; extern int g_opt_hd_rumble;
    if (once) return g_state;
    once = 1;
    const char* off = getenv("SWR_NO_RENHDRUM");
    if (!g_opt_hd_rumble || getenv("SWR_NO_HD_RUMBLE") || (off && *off == '1')) { g_done = 1; g_state = -1; return -1; }
    pm_init(&g_lk); g_lk_ok = 1;
    if (plat_thread(ren_thread, NULL, 8 * 1024 * 1024) != 0) { g_done = 1; g_state = -1; }
    return g_state;
}
int rumble_ren_ready(void) { return g_state; }
void rumble_ren_pads(SdlPad* const* g, int n, int one) {
    if (!g_lk_ok) return;
    SdlPad* shut[16]; int nshut = 0;
    pm_lock(&g_lk);
    for (int i = 0; i < g_nclose;) {
        int in = 0; for (int k = 0; k < PADS; k++) in |= g_att[k] == g_close[i];
        if (in) i++; else { shut[nshut++] = g_close[i]; g_close[i] = g_close[--g_nclose]; }
    }
    g_nwant = 0;
    for (int i = 0; i < n && g_nwant < PADS && !g_done; i++) if (one < 0 || i == one) g_want[g_nwant++] = g[i];
    pm_unlock(&g_lk);
    static void (*shutpad)(void*); if (nshut && !shutpad) *(void**)&shutpad = sdl3_sym("SDL_CloseGamepad");
    for (int i = 0; i < nshut; i++) if (shutpad) shutpad(shut[i]);
}
/* letting go of a DualSense that is out of range can take a second: the poll doesn't wait for it, the next ones close it */
int rumble_ren_closing(SdlPad* g) {
    if (!g_lk_ok || !g) return 1;
    int in = 0;
    pm_lock(&g_lk);
    for (int i = 0; i < g_nwant;) if (g_want[i] == g) g_want[i] = g_want[--g_nwant]; else i++;
    for (int k = 0; k < PADS; k++) in |= g_att[k] == g;
    if (in && g_nclose < 16) g_close[g_nclose++] = g;
    pm_unlock(&g_lk);
    return !in;
}
int rumble_ren_owns(unsigned vid, unsigned pid) { int b = model_bit(vid, pid); return g_state == 1 && b && !(g_left & b); }
int rumble_ren_covers(SdlPad* g) { return g_state == 1 && !g_done && rh_pad_is_claimed(g); }
int rumble_ren_xbox(void) { return g_state == 1 && !g_done && g_xbox_on; }
void rumble_ren_stop(void) {
    if (!g_lk_ok) return;
    g_stop = 1;
    for (int ms = 0; !g_done && ms < 2000; ms++) plat_sleep_ns(1000000);
}
#else
int g_opt_ren_xbox, g_opt_ren_trigger = 100, g_opt_ren_speaker = 60;
int rumble_ren_start(void) { return -1; }
int rumble_ren_ready(void) { return -1; }
void rumble_ren_pads(SdlPad* const* g, int n, int one) { (void)g; (void)n; (void)one; }
int rumble_ren_closing(SdlPad* g) { (void)g; return 1; }
int rumble_ren_owns(unsigned vid, unsigned pid) { (void)vid; (void)pid; return 0; }
int rumble_ren_covers(SdlPad* g) { (void)g; return 0; }
int rumble_ren_xbox(void) { return 0; }
void rumble_ren_stop(void) {}
#endif
