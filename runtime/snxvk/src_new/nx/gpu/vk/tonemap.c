/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 SwitchRecomp (this file is part of the GPL-3.0 ScarletNX fork) */
/* HDR from the game's own tone map (ini hdr=1, native Vulkan, an HDR swapchain).
   Metroid Dread tone maps in one fragment pass: two bloom layers plus the scene, times its exposure, through a rational
   curve per channel, its shadow grade and its own gamma, into an R11G11B10F target. The next pass copies that into
   the RGBA8 target the HUD is drawn over and the frame is presented from. The pass is found as its translated SPIR-V
   is made into a module (vk_tm_swap, from vk_module_spv): the curve's constants 0.59 and 0.03, the luma weight 0.299
   and the bindings the replacement (shaders/tonemap_hdr.frag) reads, with nothing else bound. The replacement keeps the
   game's look below a knee and continues its curve to the peak above it. For the values above SDR white to reach the
   screen, the targets the tone map writes and the frame is presented from are made RGBA16F (vk_tm_f16: the presented
   ones once a frame with the pass is presented from them), and the present pass (hdr.c) decodes the frame's gamma 2.2
   and places UI white at paper white. Settings reach the pass through push constant words 10-11 (render.c), which no
   translated shader reads, so they apply live. Without the pass (not found, or a game update changed it) HDR output
   is as before: the expansion of the finished frame in hdr.c.
   SWR_TM_FORCE=1 swaps the pass in SDR too, computing the game's own result: to check the swap changes nothing.
   SWR_TM_FORCE=2 also runs the HDR maths and the float targets on an SDR swapchain (clipped on screen): for captures.
   The game has a second tone map pass, with camera effects (cutscenes, the E.M.M.I. zones: film grain, a vignette,
   levels): the same but for a fourth texture (binding 37). It is replaced the same way, by the same shader built with
   SWR_TM_FX (tonemap_fx_spv.h). */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/tonemap_hdr_spv.h"
#include "nx/gpu/vk/tonemap_fx_spv.h"
#include "nx/runtime/platform/log.h"

extern int g_opt_hdr; /* the runtime's .ini (main.c): HDR on */
extern int g_vk_sc_hdr;   /* hdr.c: the swapchain, 0 SDR */
#ifdef _WIN32
extern int g_vk_hdr_ext;  /* hdr.c: the session started with hdr=1 and the colour space extension is on */
#endif
void vk_hdr_nits(int* paper, int* peak); /* hdr.c: paper white and the peak in use */
int vk_hdr_ui_nits(void);                /* hdr.c: the HUD's and menus' white with HDR from the tone map */

#define TM_MODS 32 /* modules are made by the startup shader reader, the pipeline recipes and at draw time */
#define TM_F16 64 /* the game's targets keep their addresses: a handful are used; full = logged once (HDR clips there) */
static VkShaderModule g_tm_mod[TM_MODS]; /* modules made from the replacement, from more than one thread */
static int g_tm_nmod;                     /* published with release order after the slot is written */
static int g_tm_lock;
static struct { u64 gva; u32 fkey; } g_tm_f16[TM_F16]; /* render targets made RGBA16F: address and guest format */
static int g_tm_nf16;
static u64 g_tm_out;       /* this frame's tone map target */
static u32 g_tm_out_fkey;
static int g_tm_frame;     /* the pass drew this frame */
static int g_tm_shown;     /* vk_tm_hdr_active() latched for the frame being shown (vk_tm_latch) */
static int g_tm_video;     /* a video is playing (video_playing), as of the frame being shown */
static int g_tm_in_shown;  /* the pass drew the frame being shown */

static int tm_force(void) {
    static int v = -1;
    if (v < 0) v = getenv("SWR_TM_FORCE") ? atoi(getenv("SWR_TM_FORCE")) : 0;
    return v;
}
/* the replacement is wanted: when the module is made the swapchain may not be there yet, so the extension decides. Not
   hdr= itself: a pass first seen while HDR is off in the menu is needed once it is on again (off, it draws the game's
   own result: vk_tm_push) */
static int tm_wanted(void) {
#ifdef _WIN32
    if (g_vk_hdr_ext) return 1;
#endif
    return tm_force();
}
/* HDR from the pass: it was found and the swapchain is HDR. It follows the swapchain, not hdr= itself: on Native Vulkan
   the swapchain is remade when the setting changes (renderer.c show(), as for a vsync change), so the two can't
   disagree: the frame never goes to the expansion of the SDR picture (the OpenGL path's) on an HDR swapchain */
int vk_tm_hdr_active(void) {
    return __atomic_load_n(&g_tm_nmod, __ATOMIC_ACQUIRE) && (g_vk_sc_hdr || tm_force() == 2);
}
/* SWR: a video is playing: the game asked the video compositor (VIC, the runtime's host1x.c) for a picture within the
   last 15 frames shown (Dread asks about twice a frame while one plays: the title screen, the story videos). Its
   frames are shown at paper white, as the game's picture, not at the UI brightness: with HDR from the game's tone map
   the whole frame is scaled by one white (hdr_out.frag), so the title screen's menu over its video is too. Only a frame
   without the tone map pass, one that is the video: rooms have small videos on their screens too, next to the HUD */
extern volatile unsigned g_vic_jobs;
static int video_playing(void) {
    static unsigned seen;
    static int since = 1000;
    if (g_vic_jobs != seen) {
        if (since >= 15 && g_tm_shown && !g_tm_in_shown) LOG_LIMIT(4, "hdr: a video is playing: shown at paper white\n");
        seen = g_vic_jobs;
        since = 0;
    } else if (since < 1000) since++;
    return since < 15;
}
/* renderer.c, at the start of showing a frame: what the present pass does for it, fixed until the next frame (its
   image is remade when this changes, which must not happen once the frame's commands are being recorded) */
void vk_tm_latch(void) {
    int on = vk_tm_hdr_active();
    if (on != g_tm_shown && g_tm_nmod)
        LOG_LIMIT(16, "tonemap: HDR from the game's tone map %s (the swapchain is %s)\n", on ? "on" : "off",
                  g_vk_sc_hdr == 1 ? "scRGB" : g_vk_sc_hdr == 2 ? "HDR10" : "SDR");
    g_tm_shown = on;
    g_tm_video = video_playing();
}
int vk_tm_hdr_frame(void) { return g_tm_shown; }
int vk_tm_video(void) { return g_tm_video && !g_tm_in_shown; }
/* the frame as an SDR picture (renderer.c surf_read: screenshots): px, w x h RGBA16F pixels, to RGBA8 in place. The 3D
   picture's paper white becomes white again (the frame's own 1.0 is UI white); colours above it keep their hue */
void vk_tm_to_sdr(u8* px, u64 n) {
    float scale = 1.0f;
    if (g_tm_in_shown) {
        int paper, peak;
        vk_hdr_nits(&paper, &peak);
        scale = powf((float)vk_hdr_ui_nits() / (float)paper, 1.0f / 2.2f);
    }
    float* f = malloc(65536 * sizeof *f); /* each half float's value x 255 */
    if (!f) { memset(px, 0, (size_t)n * 4); return; }
    for (u32 i = 0; i < 65536; i++) {
        u32 e = i >> 10 & 31, m = i & 1023;
        f[i] = i >> 15 || (e == 31 && m) ? 0.0f : e == 31 ? 65504.0f : ldexpf((float)(e ? m + 1024 : m), (int)(e ? e : 1) - 25);
        f[i] *= 255.0f * scale;
    }
    for (u64 i = 0; i < n; i++) {
        u16 h[3];
        memcpy(h, px + i * 8, sizeof h);
        float r = f[h[0]], g = f[h[1]], b = f[h[2]], m = r > g ? r : g;
        if (b > m) m = b;
        if (m > 255.0f) { m = 255.0f / m; r *= m; g *= m; b *= m; }
        px[i * 4] = (u8)(r + 0.5f);
        px[i * 4 + 1] = (u8)(g + 0.5f);
        px[i * 4 + 2] = (u8)(b + 0.5f);
        px[i * 4 + 3] = 255;
    }
    free(f);
}

/* the game's tone map pass: a fragment shader with the curve's constants, three textures at set 1 bindings 34-36 (four,
   34-37, for its camera-effects pass) and two uniform buffers at 1 and 3, nothing else bound. The replacement's words,
   or NULL */
const u32* vk_tm_swap(const u32* spv, size_t nw, size_t* out_nw) {
    if (!tm_wanted() || nw < 6 || spv[0] != 0x07230203u) return NULL;
    u32 bound = spv[3];
    if (!bound || bound > (1u << 20)) return NULL;
    u32* set = calloc(bound, sizeof *set);
    u32* bind = calloc(bound, sizeof *bind);
    u8* sc = calloc(bound, 1); /* storage class + 1 of each variable */
    if (!set || !bind || !sc) {
        free(set); free(bind); free(sc);
        return NULL;
    }
    int frag = 0, k059 = 0, k003 = 0, k0299 = 0;
    for (size_t i = 5; i < nw;) {
        u32 count = spv[i] >> 16, op = spv[i] & 0xffffu;
        if (!count || i + count > nw) break;
        if (op == 15 && count >= 2 && spv[i + 1] == 4) frag = 1; /* OpEntryPoint Fragment */
        else if (op == 71 && count == 4 && spv[i + 1] < bound) { /* OpDecorate id Binding / DescriptorSet n */
            if (spv[i + 2] == 33) bind[spv[i + 1]] = spv[i + 3] + 1;
            else if (spv[i + 2] == 34) set[spv[i + 1]] = spv[i + 3] + 1;
        } else if (op == 59 && count >= 4 && spv[i + 2] < bound) /* OpVariable type id class */
            sc[spv[i + 2]] = (u8)(spv[i + 3] + 1);
        else if (op == 43 && count == 4) { /* OpConstant: the float bits */
            k059 |= spv[i + 3] == 0x3F170A3Du;
            k003 |= spv[i + 3] == 0x3CF5C28Fu;
            k0299 |= spv[i + 3] == 0x3E991687u;
        }
        i += count;
    }
    int curve = frag && k059 && k003 && k0299, ok = curve, tex = 0, ubo = 0;
    for (u32 id = 0; ok && id < bound; id++) {
        if (!sc[id] || !bind[id]) continue;
        u32 c = sc[id] - 1u, b = bind[id] - 1u, s = set[id] ? set[id] - 1u : 0;
        if (c == 0 && s == 1 && b >= 34 && b <= 37) tex |= 1 << (b - 34);         /* UniformConstant */
        else if (c == 2 && s == 1 && (b == 1 || b == 3)) ubo |= b == 1 ? 1 : 2;  /* Uniform */
        else ok = 0;                                                              /* something else bound */
    }
    free(set); free(bind); free(sc);
    if (!ok || (tex != 7 && tex != 15) || ubo != 3) {
        /* another pass with the curve, not one of the two this knows: left as it is, so that part of the game stays
           SDR. Said once, to find such passes */
        static int other;
        if (curve && !other++) LOG("tonemap: a fragment shader with the tone map curve's constants but other bindings (%s, textures %x): not replaced\n", ok ? "these bindings" : "something else bound", tex);
        return NULL;
    }
    int fx = tex == 15;
    static int said[2];
    if (!said[fx]++)
        LOG("tonemap: the game's tone map pass%s found: replaced (%s)\n", fx ? " with camera effects" : "",
            tm_force() == 1 && !g_opt_hdr ? "SWR_TM_FORCE, the game's own result" : "HDR from the game's scene light");
    *out_nw = fx ? sizeof g_tonemap_fx_frag / sizeof *g_tonemap_fx_frag : sizeof g_tonemap_hdr_frag / sizeof *g_tonemap_hdr_frag;
    return fx ? g_tonemap_fx_frag : g_tonemap_hdr_frag;
}
void vk_tm_module(VkShaderModule m) {
    if (!m) return;
    while (__atomic_test_and_set(&g_tm_lock, __ATOMIC_ACQUIRE)) {}
    int n = g_tm_nmod;
    if (n < TM_MODS) {
        g_tm_mod[n] = m;
        __atomic_store_n(&g_tm_nmod, n + 1, __ATOMIC_RELEASE);
    }
    __atomic_clear(&g_tm_lock, __ATOMIC_RELEASE);
    if (n >= TM_MODS) { static int once; if (!once) { once = 1; LOG("tonemap: more replaced modules than %d: the rest draw without HDR\n", TM_MODS); } }
}

/* pipeline.c: whether m is one of the replaced modules */
int vk_tm_is(VkShaderModule m) {
    int n = __atomic_load_n(&g_tm_nmod, __ATOMIC_ACQUIRE);
    for (int i = 0; m && i < n; i++)
        if (g_tm_mod[i] == m) return 1;
    return 0;
}

/* render.c, a draw with fragment module fm into rt0 */
void vk_tm_draw(VkShaderModule fm, const Surf* rt0) {
    int n = __atomic_load_n(&g_tm_nmod, __ATOMIC_ACQUIRE);
    if (!fm || !n) return;
    for (int i = 0; i < n; i++)
        if (g_tm_mod[i] == fm) {
            g_tm_frame = 1;
            if (rt0) { g_tm_out = rt0->gva; g_tm_out_fkey = rt0->fkey; }
            return;
        }
}

/* push constant words 10-11: peak / paper white (the game's white; 0 = the game's own SDR result), paper white / UI
   brightness (the frame's 1.0 is UI white: the present pass puts it at the UI brightness) */
void vk_tm_push(float pc2[2]) {
    pc2[0] = pc2[1] = 0.0f;
    if (!vk_tm_hdr_active()) return;
    int paper, peak;
    vk_hdr_nits(&paper, &peak);
    pc2[0] = (float)peak / (float)paper; /* at least 1: paper white is limited to the peak (hdr.c) */
    if (pc2[0] < 1.0f) pc2[0] = 1.0f;
    pc2[1] = (float)paper / (float)vk_hdr_ui_nits();
}

static int f16_has(u64 gva, u32 fkey) {
    for (int i = 0; i < g_tm_nf16; i++)
        if (g_tm_f16[i].gva == gva && g_tm_f16[i].fkey == fkey) return 1;
    return 0;
}
static void f16_add(u64 gva, u32 fkey, const char* what) {
    if (!gva || f16_has(gva, fkey)) return;
    if (g_tm_nf16 >= TM_F16) {
        static int once;
        if (!once) { once = 1; LOG("tonemap: %d float targets already: the %s at %llx stays as it is (HDR clipped there)\n", TM_F16, what, (unsigned long long)gva); }
        return;
    }
    g_tm_f16[g_tm_nf16].gva = gva;
    g_tm_f16[g_tm_nf16].fkey = fkey;
    g_tm_nf16++;
    LOG("tonemap: the %s at %llx (format %x) is made RGBA16F from now on (values above SDR white)\n", what, (unsigned long long)gva, fkey);
}
/* renderer.c, a game frame presented from src */
void vk_tm_present(const Surf* src) {
    if (g_tm_frame && vk_tm_hdr_active()) {
        f16_add(g_tm_out, g_tm_out_fkey, "tone map target");
        if (src && !src->f.depth) f16_add(src->gva, src->fkey, "presented frame");
    }
    g_tm_in_shown = g_tm_frame;
    g_tm_frame = 0;
    g_tm_out = 0;
}
/* surface.c: a colour render target of 4-byte pixels at gva, in the guest format fkey, is made RGBA16F: only at an
   address and in a format the tone map wrote or a frame with it was presented from */
int vk_tm_f16(u64 gva, u32 fkey) { return g_tm_nf16 && vk_tm_hdr_active() && f16_has(gva, fkey); }
