/* SwitchRecomp local addition (2026-10-18), part of the vendored ScarletNX renderer build (GPL-3.0-or-later).
   DLSS / DLAA through NVIDIA NGX, loaded at run time from the graphics driver's NGX core (_nvngx.dll, found through
   HKLM\SOFTWARE\NVIDIA Corporation\Global\NGXCore). No NVIDIA SDK code or header is compiled in: the few NGX types
   used are declared here, and the DLSS model itself (nvngx_dlss.dll) is loaded by the driver from the game folder.

   The core's exports take the signatures NVIDIA's own standalone loader uses for it (nvsdk_ngx_standalone_*.h), not
   the SDK's static-library wrappers. Its parameter object is a C++ class: its virtual functions are called through the
   MSVC vtable, Set overloads in slots 0-7 and Get overloads in 8-15, each group in reverse declaration order (MSVC's
   layout for overloads); vk_dlss_probe checks that layout with a set-then-get round trip before anything relies on it. */
#include "nx/gpu/vk/vk.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "nx/gpu/vk/fsr3.h"
/* Every command here goes through the recording thread's ring (record.c rec_Cmd*: the same arguments, recorded in
   order with the frame, or made directly when the thread is off), so TAA, ambient occlusion, the motion vectors and
   ReShade's depth copy no longer need the thread off: with it off Native Vulkan lost ~40% of its frame rate at 240.
   NGX writes into the command buffer itself: it is called from the ring too (vk_rec_call), so with DLSS on its parameter
   object belongs to the recording thread */
#define vkCmdBeginRendering rec_CmdBeginRendering
#define vkCmdEndRendering rec_CmdEndRendering
#define vkCmdBeginTransformFeedbackEXT rec_CmdBeginTransformFeedbackEXT
#define vkCmdEndTransformFeedbackEXT rec_CmdEndTransformFeedbackEXT
#define vkCmdBindTransformFeedbackBuffersEXT rec_CmdBindTransformFeedbackBuffersEXT
#define vkCmdBindDescriptorSets rec_CmdBindDescriptorSets
#define vkCmdBindPipeline rec_CmdBindPipeline
#define vkCmdBindVertexBuffers rec_CmdBindVertexBuffers
#define vkCmdBlitImage rec_CmdBlitImage
#define vkCmdClearColorImage rec_CmdClearColorImage
#define vkCmdCopyImage rec_CmdCopyImage
#define vkCmdDispatch rec_CmdDispatch
#define vkCmdDraw rec_CmdDraw
#define vkCmdPipelineBarrier2 rec_CmdPipelineBarrier2
#define vkCmdPushConstants rec_CmdPushConstants
#define vkCmdSetScissor rec_CmdSetScissor
#define vkCmdSetViewport rec_CmdSetViewport
#ifndef SWR_NO_NGX
extern char g_exedir[1024];
#endif
/* SWR ray-traced AO (ini ray_traced_ao, below): its device extensions ride with DLSS's */
static void rtao_exts(VkExtensionProperties* have, u32 n, const char** ext, u32* next, u32 max);
static const void* rtao_chain(const void* next);
static int rt_capture(void);

#ifndef SWR_NO_NGX /* SWR_NO_NGX (public release, Linux): no NGX code at all; scene point, motion vectors, TAA and
                      the ReShade depth below still work */
typedef int NgxResult; /* NVSDK_NGX_Result: 1 success, 0xBAD00000 | n failures */
#define NGX_OK(r) (((r) & 0xFFF00000) != 0xBAD00000)
#define NGX_VERSION_API 0x15
#define NGX_FEATURE_SUPERSAMPLING 1
typedef struct NgxParam NgxParam; /* NVSDK_NGX_Parameter */
typedef struct NgxHandle NgxHandle;
typedef struct NgxParamVtbl { void* slot[17]; } NgxParamVtbl;
struct NgxParam { const NgxParamVtbl* vt; };
/* NVSDK_NGX_ImageViewInfo_VK / NVSDK_NGX_Resource_VK */
typedef struct {
    VkImageView ImageView;
    VkImage Image;
    VkImageSubresourceRange SubresourceRange;
    VkFormat Format;
    unsigned int Width, Height;
} NgxImageView;
typedef struct {
    union { NgxImageView ImageViewInfo; struct { VkBuffer Buffer; unsigned int SizeInBytes; } BufferInfo; } Resource;
    int Type; /* 0 image view, 1 buffer */
    _Bool ReadWrite;
} NgxResourceVK;

typedef NgxResult (*PFN_Init_Ext2)(unsigned long long app, const wchar_t* path, VkInstance, VkPhysicalDevice, VkDevice,
                                   PFN_vkGetInstanceProcAddr, PFN_vkGetDeviceProcAddr, int version, const NgxParam*);
typedef NgxResult (*PFN_ReqExt)(unsigned* ni, const char*** ie, unsigned* nd, const char*** de);
typedef NgxResult (*PFN_GetParams)(NgxParam**);
typedef NgxResult (*PFN_DestroyParams)(NgxParam*);
typedef NgxResult (*PFN_Create)(VkCommandBuffer, int feature, NgxParam*, NgxHandle**);
typedef NgxResult (*PFN_Evaluate)(VkCommandBuffer, const NgxHandle*, const NgxParam*, void* callback);
typedef NgxResult (*PFN_Release)(NgxHandle*);
typedef NgxResult (*PFN_Shutdown)(void);

static struct {
    HMODULE core;
    PFN_Init_Ext2 init;
    PFN_ReqExt req_ext;
    PFN_GetParams caps, alloc_params;
    PFN_DestroyParams destroy_params;
    PFN_Create create;
    PFN_Evaluate evaluate;
    PFN_Release release;
    PFN_Shutdown shutdown;
    int tried, loaded, up, available;
} g_ngx;

static void xfb_ext(VkExtensionProperties* have, u32 n, const char** ext, u32* next, u32 max);
static void mv_frame(int evaluated);
/* the INI's dlss= (0 off, 1 DLAA, 2 quality, 3 balanced, 4 performance), from runtime/snxvk_glue.c */
extern int snxvk_dlss_mode;
int vk_dlss_wanted(void);
/* NGX and its device extensions come up at start only: for DLAA (dlss=1) or DLSS upscaling (upscaler=dlss) */
extern int g_opt_upscaler;
int vk_dlss_wanted(void) {
    static int on = -1;
    if (on < 0) on = snxvk_dlss_mode > 0 || g_opt_upscaler == 3 || getenv("SWR_DLSS_PROBE") != NULL;
    return on;
}

/* ---- the parameter object's virtual functions */
typedef void (*SetU64)(NgxParam*, const char*, unsigned long long);
typedef void (*SetF)(NgxParam*, const char*, float);
typedef void (*SetD)(NgxParam*, const char*, double);
typedef void (*SetU32)(NgxParam*, const char*, unsigned);
typedef void (*SetI)(NgxParam*, const char*, int);
typedef void (*SetP)(NgxParam*, const char*, void*);
typedef NgxResult (*GetU64)(const NgxParam*, const char*, unsigned long long*);
typedef NgxResult (*GetF)(const NgxParam*, const char*, float*);
typedef NgxResult (*GetU32)(const NgxParam*, const char*, unsigned*);
typedef NgxResult (*GetI)(const NgxParam*, const char*, int*);
typedef NgxResult (*GetP)(const NgxParam*, const char*, void**);
/* MSVC: each overload group in reverse declaration order */
enum { S_P = 0, S_D12, S_D11, S_I, S_U32, S_D, S_F, S_U64, G_P, G_D12, G_D11, G_I, G_U32, G_D, G_F, G_U64, RESET };
static void p_seti(NgxParam* p, const char* n, int v) { ((SetI)p->vt->slot[S_I])(p, n, v); }
static void p_setu(NgxParam* p, const char* n, unsigned v) { ((SetU32)p->vt->slot[S_U32])(p, n, v); }
static void p_setf(NgxParam* p, const char* n, float v) { ((SetF)p->vt->slot[S_F])(p, n, v); }
static void p_setp(NgxParam* p, const char* n, void* v) { ((SetP)p->vt->slot[S_P])(p, n, v); }
static int p_geti(const NgxParam* p, const char* n, int* v) { return NGX_OK(((GetI)p->vt->slot[G_I])(p, n, v)); }
static int p_getu(const NgxParam* p, const char* n, unsigned* v) { return NGX_OK(((GetU32)p->vt->slot[G_U32])(p, n, v)); }
static int p_getf(const NgxParam* p, const char* n, float* v) { return NGX_OK(((GetF)p->vt->slot[G_F])(p, n, v)); }
static int p_getp(const NgxParam* p, const char* n, void** v) { return NGX_OK(((GetP)p->vt->slot[G_P])(p, n, v)); }

static int core_load(void) {
    if (g_ngx.tried) return g_ngx.loaded;
    g_ngx.tried = 1;
    char dir[MAX_PATH] = {0}, path[MAX_PATH + 32];
    DWORD n = sizeof dir;
    if (RegGetValueA(HKEY_LOCAL_MACHINE, "SOFTWARE\\NVIDIA Corporation\\Global\\NGXCore", "FullPath", RRF_RT_REG_SZ, NULL, dir,
                     &n) != ERROR_SUCCESS) {
        LOG("dlss: no NVIDIA NGX in the driver (registry NGXCore missing): DLSS unavailable\n");
        return 0;
    }
    snprintf(path, sizeof path, "%s\\_nvngx.dll", dir);
    g_ngx.core = LoadLibraryA(path);
    if (!g_ngx.core) {
        LOG("dlss: could not load %s (error %lu): DLSS unavailable\n", path, GetLastError());
        return 0;
    }
#define NGXFN(f, n) g_ngx.f = (void*)GetProcAddress(g_ngx.core, n)
    NGXFN(init, "NVSDK_NGX_VULKAN_Init_Ext2");
    NGXFN(req_ext, "NVSDK_NGX_VULKAN_RequiredExtensions");
    NGXFN(caps, "NVSDK_NGX_VULKAN_GetCapabilityParameters");
    NGXFN(alloc_params, "NVSDK_NGX_VULKAN_AllocateParameters");
    NGXFN(destroy_params, "NVSDK_NGX_VULKAN_DestroyParameters");
    NGXFN(create, "NVSDK_NGX_VULKAN_CreateFeature");
    NGXFN(evaluate, "NVSDK_NGX_VULKAN_EvaluateFeature");
    NGXFN(release, "NVSDK_NGX_VULKAN_ReleaseFeature");
    NGXFN(shutdown, "NVSDK_NGX_VULKAN_Shutdown");
#undef NGXFN
    if (!g_ngx.init || !g_ngx.req_ext || !g_ngx.caps || !g_ngx.alloc_params || !g_ngx.create || !g_ngx.evaluate ||
        !g_ngx.release) {
        LOG("dlss: the driver's NGX core lacks Vulkan entry points: DLSS unavailable\n");
        return 0;
    }
    g_ngx.loaded = 1;
    LOG("dlss: NGX core %s\n", path);
    return 1;
}

static int has_name(const char* const* list, u32 n, const char* s) {
    for (u32 i = 0; i < n; i++)
        if (!strcmp(list[i], s)) return 1;
    return 0;
}

/* create_instance / create_device add NGX's extensions to theirs (ext has room for max) */
void vk_dlss_instance_exts(const char** ext, u32* next, u32 max);
void vk_dlss_instance_exts(const char** ext, u32* next, u32 max) {
    unsigned ni = 0, nd = 0;
    const char **ie = NULL, **de = NULL;
    if (!vk_dlss_wanted() || !core_load() || !NGX_OK(g_ngx.req_ext(&ni, &ie, &nd, &de))) return;
    for (unsigned i = 0; i < ni; i++)
        if (!has_name(ext, *next, ie[i]) && *next < max) ext[(*next)++] = ie[i];
}
/* only extensions the device has: one it lacks would fail the whole device */
void vk_dlss_device_exts(VkPhysicalDevice pd, const char** ext, u32* next, u32 max);
void vk_dlss_device_exts(VkPhysicalDevice pd, const char** ext, u32* next, u32 max) {
    unsigned ni = 0, nd = 0;
    const char **ie = NULL, **de = NULL;
    extern int g_opt_taa;
    int ngx = vk_dlss_wanted() && core_load() && NGX_OK(g_ngx.req_ext(&ni, &ie, &nd, &de));
    if (!ngx) nd = 0;
    if (!ngx && !g_opt_taa && !vk_fsr3_wanted() && !rt_capture()) return; /* TAA needs only the motion vectors' transform feedback */
    u32 n = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
    VkExtensionProperties* have = calloc(n ? n : 1, sizeof *have);
    if (!have) return;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, have);
    for (unsigned i = 0; i < nd; i++) {
        int ok = 0;
        for (u32 k = 0; k < n && !ok; k++) ok = !strcmp(have[k].extensionName, de[i]);
        if (!ok) LOG("dlss: device lacks %s (NGX asked for it)\n", de[i]);
        else if (!has_name(ext, *next, de[i]) && *next < max) ext[(*next)++] = de[i];
    }
    xfb_ext(have, n, ext, next, max); /* motion vectors */
    rtao_exts(have, n, ext, next, max);
    free(have);
}

/* the parameter vtable layout, checked on a scratch parameter object */
static int vtable_ok(void) {
    NgxParam* p = NULL;
    if (!NGX_OK(g_ngx.alloc_params(&p)) || !p) return 0;
    int i = 0;
    unsigned u = 0;
    float f = 0;
    void* v = NULL;
    p_seti(p, "SWR.Test.I", -12345);
    p_setu(p, "SWR.Test.U", 4000000000u);
    p_setf(p, "SWR.Test.F", 1.25f);
    p_setp(p, "SWR.Test.P", (void*)p);
    int ok = p_geti(p, "SWR.Test.I", &i) && i == -12345 && p_getu(p, "SWR.Test.U", &u) && u == 4000000000u &&
             p_getf(p, "SWR.Test.F", &f) && f == 1.25f && p_getp(p, "SWR.Test.P", &v) && v == (void*)p;
    if (g_ngx.destroy_params) g_ngx.destroy_params(p);
    if (!ok) LOG("dlss: NGX parameter layout check failed (i=%d u=%u f=%g p=%p): DLSS off\n", i, u, f, v);
    return ok;
}

/* after the device: NGX up, DLSS availability. 0 = no DLSS this run */
int vk_dlss_init(void);
int vk_dlss_init(void) {
    if (!vk_dlss_wanted() || !core_load()) return 0;
    wchar_t wdir[1024];
    MultiByteToWideChar(CP_UTF8, 0, g_exedir, -1, wdir, 1024);
    /* 231313132: the application id NVIDIA's DLSS samples use for development builds */
    NgxResult r = g_ngx.init(231313132ull, wdir, g_vk.instance, g_vk.phys, g_vk.dev, vkGetInstanceProcAddr,
                             vkGetDeviceProcAddr, NGX_VERSION_API, NULL);
    if (!NGX_OK(r)) {
        LOG("dlss: NGX init failed (%08x)\n", (unsigned)r);
        return 0;
    }
    g_ngx.up = 1;
    if (!vtable_ok()) return 0;
    NgxParam* caps = NULL;
    int avail = 0, needs_driver = 0;
    if (NGX_OK(g_ngx.caps(&caps)) && caps) {
        p_geti(caps, "SuperSampling.Available", &avail);
        p_geti(caps, "SuperSampling.NeedsUpdatedDriver", &needs_driver);
    }
    g_ngx.available = avail != 0;
    LOG("dlss: NGX up; DLSS %s%s\n", avail ? "available" : "NOT available",
        needs_driver ? " (the driver needs an update)" : "");
    return g_ngx.available;
}
#else
static struct { int available; } g_ngx;
typedef struct NgxParam NgxParam; /* only as pointers in g_dl */
typedef struct NgxHandle NgxHandle;
static void xfb_ext(VkExtensionProperties* have, u32 n, const char** ext, u32* next, u32 max);
static void mv_frame(int evaluated);
extern int snxvk_dlss_mode;
int vk_dlss_wanted(void);
int vk_dlss_wanted(void) { return 0; }
static int has_name(const char* const* list, u32 n, const char* s) {
    for (u32 i = 0; i < n; i++)
        if (!strcmp(list[i], s)) return 1;
    return 0;
}
void vk_dlss_instance_exts(const char** ext, u32* next, u32 max);
void vk_dlss_instance_exts(const char** ext, u32* next, u32 max) { (void)ext; (void)next; (void)max; }
void vk_dlss_device_exts(VkPhysicalDevice pd, const char** ext, u32* next, u32 max);
void vk_dlss_device_exts(VkPhysicalDevice pd, const char** ext, u32* next, u32 max) {
    extern int g_opt_taa;
    if (!g_opt_taa && !vk_fsr3_wanted() && !rt_capture()) return;
    u32 n = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
    VkExtensionProperties* have = calloc(n ? n : 1, sizeof *have);
    if (!have) return;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, have);
    xfb_ext(have, n, ext, next, max); /* motion vectors */
    rtao_exts(have, n, ext, next, max);
    free(have);
}
int vk_dlss_init(void);
int vk_dlss_init(void) { return 0; }
#endif

/* ---------------------------------------------------------------- where DLSS runs in Dread's frame
   Measured (SNX_FRAME_MAP, 2026-10-18, a combat room and the save room): the lit scene goes from the lighting buffer
   through a composite pass into a full-size R11G11B10F "scene" target (transparents, when a room has them, are drawn
   into it too); the post effects read that target into another full-size R11G11B10F one; bloom then starts at 1/5
   size and the HUD is drawn at 1280x720 and composited last. The rule that holds in both rooms: the scene is the last
   full-size R11G11B10F target read by a full-size R11G11B10F pass before the first small (<= 1/4 width) pass. It is
   never the lighting buffer (the composite after it samples the jittered depth and G-buffer: that shimmered on the
   save room floor) and never the post target (read only by the small bloom pass).
   The next frame runs DLSS on that address at its first read after it was drawn to, so post effects, bloom and the HUD
   get the anti-aliased image and the HUD is never touched. A different target has to win 30 frames in a row before
   DLSS moves to it (no flip-flopping between targets, each switch drops DLSS's history); a frame jittered without DLSS
   having run turns the jitter off for 60 frames (a raw jittered frame on screen is a visible shake). */
#define DL_FMT_R11G11B10F 0xE0
static struct {
    /* this frame */
    u64 reads[16];      /* full-size HDR targets this draw samples, before its pass is known */
    int nreads;
    u64 written[8];     /* full-size HDR targets drawn to this frame */
    int nwritten;
    u64 cand, cand_z, last_z, frame_best, frame_best_z;
    int small_seen, evaluated;
    u32 scene_w, scene_h;
    /* across frames */
    u64 stable, stable_z, chosen, chosen_z;
    int streak, missing;
    int done;
    /* resources */
    u32 w, h;
    VkImage mv, out;
    VmaAllocation mv_mem, out_mem;
    VkImageView mv_view, out_view;
    VkImage zimg;
    VkImageView zview;
    NgxHandle* feat;
    NgxParam* params;
    u32 fw, fh;
    int reset, evals, failed, switches;
    u32 fow, foh, ow, oh; /* what the feature and the output image make: the scene's full size, or w x h with DLAA */
    int fq;               /* the feature's quality value */
} g_dl;
static struct { int seen, done; } g_aamb; /* AO on the ambient light this frame (below, evaluate) */
/* SWR: DLSS, TAA, AO or ray-traced AO failed: its flag is 1 = off for this run (not supported here) or 2 = no memory at
   this scene size: one photo at 4x or a resolution set too high must not cost it for the whole session, so it is tried
   again once the scene has another size (mem_retry). 8 such failures = off for this run */
static struct {
    int* flag;
    const char* what;
    u32 w, h, n;
} g_memfail[6];
static int g_memwait; /* features off with flag 2: the scene target is still looked for */
static void mem_fail(int i, int* flag, const char* what, const char* where, u32 w, u32 h) {
    int more = ++g_memfail[i].n < 8;
    if (!*flag) g_memwait += more;
    *flag = more ? 2 : 1;
    g_memfail[i].flag = flag;
    g_memfail[i].what = what;
    g_memfail[i].w = w;
    g_memfail[i].h = h;
    LOG("%s: no memory for %s at %ux%u: off %s\n", what, where, w, h, more ? "at this size" : "for this run");
}
static void mem_retry(u32 w, u32 h) {
    if (!g_memwait) return;
    for (int i = 0; i < 6; i++)
        if (g_memfail[i].flag && *g_memfail[i].flag == 2 && (g_memfail[i].w != w || g_memfail[i].h != h)) {
            *g_memfail[i].flag = 0;
            g_memwait--;
            LOG("%s: the scene is %ux%u now (failed at %ux%u): trying again\n", g_memfail[i].what, w, h, g_memfail[i].w, g_memfail[i].h);
        }
}

/* The scene point serves DLSS, TAA (ini taa=1, when DLSS is not running) and ReShade's depth (runtime/reshade_gl.c) */
extern int g_opt_taa;
extern int reshade_vk_on(void);
extern void reshade_set_view(unsigned long long view);
static int g_taa_failed;
/* FSR 3 (upscaler=fsr3, fsr3.c): instead of DLAA and TAA. Chosen at start, as it changes the vertex shaders (vk_dlss_xfb_wanted);
   picked while the game runs, FSR 1 stands in until the next start (fsr.c) */
extern int g_opt_upscaler;
static int g_ao_fog_seen; /* the fog colours (vk_ao_gbuf) were read in this frame */
static int g_f3_on = -1, g_f3_failed, g_f3_done;
int vk_fsr3_wanted(void) {
    if (g_f3_on < 0) g_f3_on = g_opt_upscaler == 2;
    return g_f3_on && g_opt_upscaler == 2 && !g_f3_failed;
}
int vk_fsr3_done(void) { return g_f3_done; }
/* DLSS on the scene: upscaling (upscaler=dlss: DLSS makes the full-size scene as FSR 3 does, at the same place and with the same
   small targets; dlss= doesn't matter then) or DLAA (dlss=1, at the size the scene is drawn). Where it can't run, FSR 1
   stands in for the upscaling (fsr.c) */
static int dl_dlss(void) { return g_ngx.available && (snxvk_dlss_mode > 0 || g_opt_upscaler == 3) && !g_dl.failed && !vk_fsr3_wanted(); }
static int dl_up(void) { return g_opt_upscaler == 3 && dl_dlss(); }
static int dl_taa(void) { return g_opt_taa && !g_taa_failed && !dl_dlss() && !vk_fsr3_wanted(); }
static int dl_aa(void) { return dl_dlss() || dl_taa() || vk_fsr3_wanted(); }           /* jitter and motion vectors */
/* ReShade's depth copy is recorded directly into the frame: only with the recording thread off (snxvk_glue.c turns it
   off when ReShade's Vulkan layer is installed) */
static int dl_reshade(void) { return !vk_rec_threaded() && reshade_vk_on(); }
static int dl_ao(void); /* XeGTAO, below */
static int dl_gi(void); /* SSGI, runtime/ssgi */
static void gi_frame(void);
static int dl_sr(void); /* rough reflections, runtime/ssr */
static void sr_frame(void);
static int g_ao_depth_done; /* the view depth MIPs are this frame's */
static int dl_rf(void); /* SWR: the scene fades to black past the room's edges, below */
static int dl_active(void) { return dl_aa() || dl_reshade() || dl_ao() || dl_gi() || dl_sr() || dl_rf() || g_memwait; } /* finding the scene target */

static int full_hdr(const Surf* s) {
    return s && (s->fkey & 0xFFFF) == DL_FMT_R11G11B10F && g_dl.scene_w && s->w == g_dl.scene_w && s->h == g_dl.scene_h;
}
static int written_now(u64 gva) {
    for (int i = 0; i < g_dl.nwritten; i++)
        if (g_dl.written[i] == gva) return 1;
    return 0;
}

/* render.c, every draw once its pass is open: what it writes, and the pending reads attributed to it */
void vk_dlss_draw(Surf* rt0, Surf* zt, int depth_test);
void vk_dlss_draw(Surf* rt0, Surf* zt, int depth_test) {
    (void)depth_test;
    if (!dl_active()) return;
    if (zt && zt->f.depth && rt0 && rt0->w == zt->w && rt0->h == zt->h && zt->w >= 640) { /* the scene's depth */
        g_dl.last_z = zt->gva;
        g_dl.scene_w = zt->w;
        g_dl.scene_h = zt->h;
    }
    if (full_hdr(rt0)) {
        if (!written_now(rt0->gva) && g_dl.nwritten < 8) g_dl.written[g_dl.nwritten++] = rt0->gva;
        for (int i = 0; i < g_dl.nreads; i++)
            if (g_dl.reads[i] != rt0->gva) {
                g_dl.cand = g_dl.reads[i];
                g_dl.cand_z = g_dl.last_z;
            }
    }
    g_dl.nreads = 0;
}

/* render.c, a new render pass: the first small one ends the scene part of the frame */
void vk_dlss_pass(Surf** rt, u32 n);
void vk_dlss_pass(Surf** rt, u32 n) {
    if (!dl_active() || g_dl.small_seen || !n || !rt[0] || !g_dl.scene_w) return;
    if (rt[0]->w * 4 <= g_dl.scene_w) {
        g_dl.small_seen = 1;
        g_dl.frame_best = g_dl.cand;
        /* SWR_DLSS_POINT=scene: before the post effects. Default (post): the target the small bloom pass reads, after
           the post effects, some of which depth-test against the jittered scene depth (measured: the save room floor
           still flickered with DLSS before them) */
        static int at_scene = -1;
        if (at_scene < 0) at_scene = getenv("SWR_DLSS_POINT") && !strcmp(getenv("SWR_DLSS_POINT"), "scene");
        if (!at_scene)
            for (int i = 0; i < g_dl.nreads; i++) g_dl.frame_best = g_dl.reads[i];
        g_dl.frame_best_z = g_dl.cand_z;
    }
}

/* renderer.c, each game present */
void vk_dlss_frame(void);
void vk_dlss_frame(void) {
    g_f3_done = 0;
    g_ao_fog_seen = g_ao_depth_done = 0;
    gi_frame();
    sr_frame();
    if (!dl_active()) return;
    if (g_dl.small_seen && g_dl.frame_best) {
        g_dl.missing = 0;
        if (g_dl.frame_best == g_dl.stable) {
            g_dl.streak = 0;
            if (g_dl.frame_best_z && g_dl.frame_best_z != g_dl.stable_z) { /* same colour target, another depth: follow it */
                static int n;
                if (n++ < 4) LOG("scene point (Vulkan): depth %llx -> %llx\n", (unsigned long long)g_dl.stable_z, (unsigned long long)g_dl.frame_best_z);
                g_dl.stable_z = g_dl.frame_best_z;
                g_dl.reset = 1;
            }
        } else if (!g_dl.stable || ++g_dl.streak >= 30) {
            g_dl.stable = g_dl.frame_best;
            g_dl.stable_z = g_dl.frame_best_z;
            g_dl.streak = 0;
            g_dl.reset = 1; /* a new scene target: no history to blend with */
            g_dl.switches++;
        }
    } else if (++g_dl.missing >= 30)
        g_dl.stable = 0; /* no scene for half a second: a menu, a video, a loading screen */
    g_dl.chosen = g_dl.stable;
    g_dl.chosen_z = g_dl.stable_z;
    mv_frame(g_dl.evaluated);
    g_dl.nwritten = g_dl.nreads = 0;
    g_dl.cand = g_dl.cand_z = 0;
    g_dl.frame_best = g_dl.frame_best_z = 0;
    g_dl.small_seen = 0;
    g_dl.done = 0;
    g_dl.evaluated = 0;
    g_aamb.seen = g_aamb.done = 0;
}

/* tests: SWR_TEST_IMG_FAIL=N: the N-th image made here (DLSS, TAA, AO) fails as if the memory was full */
static int test_img_fail(void) {
    static int at = -1, n;
    if (at < 0) at = getenv("SWR_TEST_IMG_FAIL") ? atoi(getenv("SWR_TEST_IMG_FAIL")) : 0;
    return at > 0 && ++n == at;
}

static int image2d(u32 w, u32 h, VkFormat f, VkImageUsageFlags usage, VkImage* img, VmaAllocation* mem, VkImageView* view) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = f,
                            .extent = {w, h, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = usage,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (test_img_fail() || vmaCreateImage(g_vk.vma, &ii, &ai, img, mem, NULL) != VK_SUCCESS) return 0;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = *img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = f,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    return vkCreateImageView(g_vk.dev, &vi, NULL, view) == VK_SUCCESS;
}

/* the lasting descriptor sets (camera motion, TAA, AO, ray-traced AO) are written again when a view in their key
   changes. A destroyed view's handle can come back for the next one made: whoever destroys a view a set names clears it
   from the key (below): the depth view's, or the motion vectors' (mv) */
static void sets_forget(int mv);

static void free_images(void) {
    if (g_dl.mv_view) vkDestroyImageView(g_vk.dev, g_dl.mv_view, NULL);
    if (g_dl.out_view) vkDestroyImageView(g_vk.dev, g_dl.out_view, NULL);
    if (g_dl.mv) vmaDestroyImage(g_vk.vma, g_dl.mv, g_dl.mv_mem);
    if (g_dl.out) vmaDestroyImage(g_vk.vma, g_dl.out, g_dl.out_mem);
    g_dl.mv = g_dl.out = VK_NULL_HANDLE;
    g_dl.mv_view = g_dl.out_view = VK_NULL_HANDLE;
    sets_forget(1);
}

/* ow, oh: DLSS's output, 0 = none needed (TAA, FSR 3) */
static int ensure_images(u32 w, u32 h, u32 ow, u32 oh) {
    if (g_dl.mv && g_dl.w == w && g_dl.h == h && (!ow || (g_dl.ow == ow && g_dl.oh == oh))) return 1;
    vk_finish(); /* the old images may still be in flight */
    free_images();
    VkImageUsageFlags u = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                          VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!image2d(w, h, VK_FORMAT_R16G16_SFLOAT, u | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, &g_dl.mv, &g_dl.mv_mem, &g_dl.mv_view) ||
        (ow && !image2d(ow, oh, VK_FORMAT_R16G16B16A16_SFLOAT, u, &g_dl.out, &g_dl.out_mem, &g_dl.out_view))) {
        free_images();
        return 0;
    }
    g_dl.w = w;
    g_dl.h = h;
    g_dl.ow = ow;
    g_dl.oh = oh;
    g_dl.reset = 1;
    return 1;
}

static VkImageView depth_view(Surf* z) {
    if (g_dl.zimg == z->img && g_dl.zview) return g_dl.zview;
    if (g_dl.zview) {
        vk_finish();
        vkDestroyImageView(g_vk.dev, g_dl.zview, NULL);
        g_dl.zview = VK_NULL_HANDLE;
    }
    sets_forget(0);
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = z->img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = z->f.vk,
                                .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &g_dl.zview) != VK_SUCCESS) return VK_NULL_HANDLE;
    g_dl.zimg = z->img;
    return g_dl.zview;
}

#ifndef SWR_NO_NGX
static NgxResourceVK res_image(VkImageView v, VkImage img, VkFormat f, u32 w, u32 h, VkImageAspectFlags aspect, int rw) {
    NgxResourceVK r;
    memset(&r, 0, sizeof r);
    r.Resource.ImageViewInfo.ImageView = v;
    r.Resource.ImageViewInfo.Image = img;
    r.Resource.ImageViewInfo.SubresourceRange = (VkImageSubresourceRange){aspect, 0, 1, 0, 1};
    r.Resource.ImageViewInfo.Format = f;
    r.Resource.ImageViewInfo.Width = w;
    r.Resource.ImageViewInfo.Height = h;
    r.Type = 0;
    r.ReadWrite = rw;
    return r;
}

/* NVSDK_NGX_PerfQuality_Value and the model preset's hint for it. DLSS takes any size between the modes' own: the value picks
   the model NVIDIA made for about that much upscaling */
static int quality_value(int up, const char** hint) {
    static const char* const h[6] = {"DLSS.Hint.Render.Preset.Performance", "DLSS.Hint.Render.Preset.Balanced", "DLSS.Hint.Render.Preset.Quality",
                                     "DLSS.Hint.Render.Preset.UltraPerformance", "DLSS.Hint.Render.Preset.UltraQuality", "DLSS.Hint.Render.Preset.DLAA"};
    int q = !up ? 5 : g_vk_lo > 1 / 1.6f ? 2 : g_vk_lo > 1 / 1.85f ? 1 : 0; /* DLAA; up to 1.5x quality, 1.7x balanced, 2x performance */
    *hint = h[q];
    return q;
}

static void dl_fail(const char* what, NgxResult r) {
    LOG("dlss: %s failed (%08x): DLSS off for this run%s\n", what, (unsigned)r, g_vk_lo < 1.0f ? " (the picture is upscaled with FSR 1)" : "");
    g_dl.failed = 1;
}

/* the two NGX calls that take the command buffer, made in order with the frame's commands (vk_rec_call): by the
   recording thread when it is on. What they return comes back through g_ngx_err */
static NgxResult g_ngx_err; /* atomic: the last failure not looked at yet, 0 none */
typedef struct {
    NgxResourceVK color, out, depth, mv;
    NgxHandle* feat;
    NgxParam* p;
    u32 w, h;
    float jx, jy, mx, my;
    int reset;
} NgxEval;
static void ngx_eval_run(VkCommandBuffer cb, const void* data) {
    NgxEval e;
    memcpy(&e, data, sizeof e); /* NGX takes its resources through non-const pointers */
    NgxParam* p = e.p;
    p_setp(p, "Color", &e.color);
    p_setp(p, "Output", &e.out);
    p_setp(p, "Depth", &e.depth);
    p_setp(p, "MotionVectors", &e.mv);
    p_setf(p, "Jitter.Offset.X", e.jx);
    p_setf(p, "Jitter.Offset.Y", e.jy);
    p_setf(p, "Sharpness", 0.0f);
    p_seti(p, "Reset", e.reset);
    p_setf(p, "MV.Scale.X", e.mx);
    p_setf(p, "MV.Scale.Y", e.my);
    p_setu(p, "DLSS.Render.Subrect.Dimensions.Width", e.w);
    p_setu(p, "DLSS.Render.Subrect.Dimensions.Height", e.h);
    p_setf(p, "DLSS.Pre.Exposure", 1.0f);
    p_setf(p, "DLSS.Exposure.Scale", 1.0f);
    p_setf(p, "FrameTimeDeltaInMsec", 16.67f);
    NgxResult r = g_ngx.evaluate(cb, e.feat, p, NULL);
    if (!NGX_OK(r)) __atomic_store_n(&g_ngx_err, r, __ATOMIC_RELEASE);
}
static void ngx_create_run(VkCommandBuffer cb, const void* data) {
    (void)data;
    NgxResult r = g_ngx.create(cb, NGX_FEATURE_SUPERSAMPLING, g_dl.params, &g_dl.feat);
    if (NGX_OK(r) && !g_dl.feat) r = (NgxResult)0xBAD00000;
    if (!NGX_OK(r)) { g_dl.feat = NULL; __atomic_store_n(&g_ngx_err, r, __ATOMIC_RELEASE); }
}
static NgxResult ngx_err(void) { return __atomic_exchange_n(&g_ngx_err, 0, __ATOMIC_ACQ_REL); }

/* test switches, read once: the conventions NGX is given (sign and scale of jitter and motion), the model, no motion */
static struct {
    int read, flags, preset, no_mv, mv_zero, no_jitter, debug_mv;
    float jsx, jsy, mx, my;
} g_dlt;
static void dl_tests(void) {
    if (g_dlt.read) return;
    g_dlt.read = 1;
    const char* e = getenv("SWR_DLSS_FLAGS");
    /* IsHDR | MVLowRes | AutoExposure: linear scene light, motion vectors at render size, no exposure texture */
    g_dlt.flags = e ? atoi(e) : (1 << 0) | (1 << 1) | (1 << 6);
    e = getenv("SWR_DLSS_PRESET"); /* DLSS model preset hint (0 = NVIDIA's default for the mode; 6 = F, the older CNN) */
    g_dlt.preset = e ? atoi(e) : 0;
    g_dlt.no_mv = getenv("SWR_DLSS_NO_MV") != NULL;
    g_dlt.mv_zero = getenv("SWR_DLSS_MV_ZERO") != NULL; /* the pass runs, its vectors are cleared */
    g_dlt.no_jitter = getenv("SWR_DLSS_NO_JITTER") != NULL;
    g_dlt.debug_mv = getenv("SWR_DLSS_DEBUG_MV") != NULL; /* the motion vectors in place of the scene (R = x, G = y, render pixels) */
    e = getenv("SWR_DLSS_JSIGN"); /* -1 flips the jitter's sign */
    g_dlt.jsx = g_dlt.jsy = e ? (float)atof(e) : 1.0f;
    if ((e = getenv("SWR_DLSS_JSCALE"))) sscanf(e, "%f,%f", &g_dlt.jsx, &g_dlt.jsy); /* per axis */
    g_dlt.mx = g_dlt.my = 1.0f; /* render pixels */
    if ((e = getenv("SWR_DLSS_MVSCALE"))) sscanf(e, "%f,%f", &g_dlt.mx, &g_dlt.my);
}
#endif

/* ---------------------------------------------------------------- motion vectors and jitter
   Exact per-pixel motion, camera and objects alike: each depth-prepass draw of the scene (depth writes on, triangle
   list, no geometry/tessellation stage) has the game's own vertex positions captured by transform feedback. At the
   DLSS point the frame's captured draws are drawn again with dlss_mv.vert/.frag, this frame's positions with last
   frame's of the same draw (same vertex shader, buffers and draw parameters, the n-th such draw of the frame) as a
   second stream, depth test EQUAL against the scene depth: a pixel gets the motion of the surface the game shows
   there. Draws without a match last frame (new objects) and pixels without prepass geometry keep zero motion.
   Jitter: the scene draws' viewport moves by a sub-pixel Halton(2,3) offset, which shifts what they rasterize the way
   a jittered projection would; the deferred passes that read render targets by screen position are left alone. */
#include "nx/gpu/vk/dlss_mv_spv.h"
#include "nx/gpu/vk/cam_mv_spv.h"
#include "../../../../../drawcopies.h"
#define XFB_BYTES (64u << 20) /* per frame: 4M vertices */
#define XFB_MAX 2048          /* captured draws per frame */
typedef struct {
    u64 key;
    u32 occ, off, verts;
    u32 copies; /* instances */
    int group;  /* its copies (drawcopies.h), -1: not known */
    VkViewport vp, vpj; /* unjittered and as drawn */
    int rt;             /* SWR: drawn with the frame's camera projection: its triangles go into the ray-traced AO's scene */
} XfbRec;
/* SWR ray-traced AO (below): it takes the same captures */
static int rt_active(void);
static int rt_capture(void);
static int rt_dev(void); /* it can be switched on in this run */
static struct {
    int ext, on; /* VK_EXT_transform_feedback asked for, enabled on the device */
    VkBuffer buf[2];
    VmaAllocation mem[2];
    XfbRec rec[2][XFB_MAX];
    u32 nrec[2], used[2], cur;
    u32 shown; /* the last whole frame's captures (vk_dlss_features) */
    int capturing;
    VkPipeline pipe;
    VkPipelineLayout layout;
    VkFormat pipe_depth;
    int reads_rt; /* the draw being set up samples a render target */
    float jx, jy; /* this frame's jitter, render pixels */
    float jamp;   /* its amplitude (1 = +-0.5 px) */
    u32 jframe;
    int jit_ok, jit_used, hold, misses;
    /* SWR: each frame's camera (VS bank 3 of its first captured draw: projection, view matrix) for cam_pass */
    float cam[2][32];
    int camok[2], camclip[2], cb3clip, cfail;
    u64 cb3; /* the draw being set up: its vertex constant bank 3 (vk_ao_note) */
    u32 cb3_size;
    VkPipeline cpipe;
    VkPipelineLayout clayout;
    VkDescriptorSetLayout cdsl;
    VkDescriptorPool cpool;
    VkDescriptorSet cset;
    VkSampler csamp;
    VkImageView ckey_z, ckey_mv;
} g_mv;
static DrawCopies g_copies;

/* SWR: TAA uses the camera's motion only (cam_pass): the per-draw replay paired some draws with another object's last
   position on shot frames, so every shot made the textures jump (MEASURED 2026-11-19 on OpenGL, the same pairing).
   DLAA keeps the per-draw motion. SWR_TAA_DRAWMV=1 (tests): TAA with the per-draw motion too */
static int taa_draw_mv(void) { static int v = -1; if (v < 0) v = getenv("SWR_TAA_DRAWMV") ? atoi(getenv("SWR_TAA_DRAWMV")) : 0; return v; }
static int fsr3_draw_mv(void) { static int v = -1; if (v < 0) v = getenv("SWR_FSR3_DRAWMV") ? atoi(getenv("SWR_FSR3_DRAWMV")) : 1; return v; }
/* SWR (#165, #170): 1 = no draw's vertices are captured. RX 9000 cards with AMD's Windows driver (vk_rtao_probe): both logs
   of a lost GPU on them had draws captured by transform feedback in every frame (3.1 and 1.9 million captures until then),
   no fault record, and the GPU stood still in the scene's geometry passes; one of the two players had 29 minutes with
   TAA, which captures nothing, without a loss. INFERRED, no such card here: in that generation's transform feedback the
   vertex shader groups wait for each other inside the shader (Mesa's GFX12 code), so a step going wrong stops the GPU.
   Without captures FSR 3 has the camera's motion, as TAA, and ray-traced AO, built from them, is XeGTAO.
   The .ini's vk_vertex_capture=0 / 1 decides instead (SWR_VK_VERTEX_CAPTURE, snxvk_glue.c) */
static int g_no_capture;
static int g_xfb_only; /* vk_vertex_capture=2 (a test for players): the vertex shaders as for captures, but no capture */
static int per_draw_mv(void) { return g_no_capture ? 0 : vk_fsr3_wanted() ? fsr3_draw_mv() : dl_dlss() || (g_opt_taa && taa_draw_mv()); }
/* are vertex shaders made for captures (the Xfb mode and a decorated position)? One answer for the whole run, taken once the
   device exists and before the first shader is made: from everything that can capture in this run, also what is only
   switched on in the menu later. It followed the menu before: shaders first seen while FSR 3 or ray-traced AO was
   switched off lacked the mode, and once it was on again a capture ran over them, which Vulkan forbids. 0 without
   captures: RADV's and AMD's open compiler put the capture's ordering code into every shader with the mode, captured
   or not */
static int g_xfb_shaders;
void vk_dlss_xfb_decide(void);
void vk_dlss_xfb_decide(void) {
    vk_fsr3_wanted(); /* settles g_f3_on */
    if (g_no_capture)
        g_xfb_shaders = g_xfb_only && g_vk.has_xfb;
    else
        g_xfb_shaders = g_mv.on && ((g_f3_on > 0 && fsr3_draw_mv()) || g_ngx.available /* DLSS can be switched to while the game runs */ ||
                                    rt_dev() || (g_opt_taa && taa_draw_mv()));
    if (g_xfb_shaders) LOG("vulkan: vertex shaders are made for vertex capture%s\n", g_no_capture ? ", but nothing is captured (vk_vertex_capture=2)" : "");
}
int vk_dlss_xfb_wanted(void);
int vk_dlss_xfb_wanted(void) { return g_xfb_shaders; }

static VkPhysicalDeviceTransformFeedbackFeaturesEXT g_xfb_feat;
const void* vk_dlss_device_chain(const void* next);
const void* vk_dlss_device_chain(const void* next) {
    next = rtao_chain(next); /* SWR: acceleration structures and ray queries, when ray-traced AO is on */
    if (!g_mv.ext) return next;
    if (g_vk.has_xfb) { /* the renderer enables transform feedback itself (games that use it): a second feature
                           struct of the same type in the chain fails the device */
        g_mv.on = 1;
        return next;
    }
    VkPhysicalDeviceTransformFeedbackFeaturesEXT q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &q};
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &f2);
    if (!q.transformFeedback) {
        LOG("dlss: no transform feedback: no motion vectors\n");
        g_mv.ext = 0;
        return next;
    }
    g_xfb_feat = (VkPhysicalDeviceTransformFeedbackFeaturesEXT){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, .pNext = (void*)next, .transformFeedback = 1};
    g_mv.on = 1;
    return &g_xfb_feat;
}
/* called from vk_dlss_device_exts: transform feedback rides with the NGX extensions */
static void xfb_ext(VkExtensionProperties* have, u32 n, const char** ext, u32* next, u32 max) {
    for (u32 k = 0; k < n; k++)
        if (!strcmp(have[k].extensionName, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME)) {
            if (!has_name(ext, *next, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME) && *next < max)
                ext[(*next)++] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
            g_mv.ext = 1;
            return;
        }
}

static int xfb_buffers(void) {
    if (g_mv.buf[0]) return 1;
    for (int i = 0; i < 2; i++) {
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                 .size = XFB_BYTES,
                                 .usage = VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                                          (rt_dev() ? VK_BUFFER_USAGE_STORAGE_BUFFER_BIT : 0)}; /* SWR: read by rtao_cvt.comp; also when ray-traced AO is off just now */
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &g_mv.buf[i], &g_mv.mem[i], NULL) != VK_SUCCESS) {
            LOG("dlss: no memory for the motion-vector capture: no motion vectors\n");
            g_mv.on = 0;
            return 0;
        }
    }
    return 1;
}

static float halton(u32 i, u32 b) {
    float f = 1, r = 0;
    for (; i; i /= b) {
        f /= (float)b;
        r += f * (float)(i % b);
    }
    return r;
}

/* render.c: a draw starts being set up / it samples a render target */
void vk_dlss_draw_begin(void);
void vk_dlss_draw_begin(void) { g_mv.reads_rt = 0; g_dl.nreads = 0; } /* reads belong to the draw being set up */
void vk_dlss_rt_read(void);
void vk_dlss_rt_read(void) { g_mv.reads_rt = 1; }

static int scene_draw(Surf* zt) {
    return dl_aa() && g_dl.chosen && !g_dl.done && zt && zt->gva == g_dl.chosen_z;
}

/* render.c, before the viewport is set: scene geometry moves by the frame's jitter. Draws that write depth or test it
   EQUAL (the prepass and the G-buffer, which must agree exactly) always do; others unless they read render targets
   (deferred lighting and screen-space passes, which sample by screen position) */
void vk_dlss_jitter(Surf* zt, int depth_write, int depth_equal, VkViewport* vp);
void vk_dlss_jitter(Surf* zt, int depth_write, int depth_equal, VkViewport* vp) {
    { static int nj = -1; if (nj < 0) nj = getenv("SWR_DLSS_NO_JITTER") != NULL; /* once: this runs at every draw */
      if (!scene_draw(zt) || nj) return; }
    { static int all = -1; if (all < 0) all = getenv("SWR_DLSS_JITTER_ALL") != NULL;
      if (!all && !depth_write && !depth_equal && g_mv.reads_rt) return; }
    if (!g_mv.jit_ok) return;
    vp->x += g_mv.jx;
    vp->y += g_mv.jy;
    g_mv.jit_used = 1;
}

/* render.c, right before the draw: capture its positions when it is a prepass draw of the scene */
/* key: the draw; mesh: the same without the number of copies; verts: of all copies */
int vk_dlss_capture_begin(VkCommandBuffer cb, Surf* zt, int depth_write, int plain_tris, int predicated, u64 key, u64 mesh, u32 verts,
                          const u32* regs, u32 in_mask, u32 base_instance, u32 instances,
                          const VkViewport* vp, const VkViewport* vpj, u32 vsh, u32 fsh, int has_xfb);
int vk_dlss_capture_begin(VkCommandBuffer cb, Surf* zt, int depth_write, int plain_tris, int predicated, u64 key, u64 mesh, u32 verts,
                          const u32* regs, u32 in_mask, u32 base_instance, u32 instances,
                          const VkViewport* vp, const VkViewport* vpj, u32 vsh, u32 fsh, int has_xfb) {
    int rt = rt_capture(); /* SWR: ray-traced AO takes the captures without anti-aliasing too */
    if (!depth_write || !plain_tris || verts < 3) return 0;
    if (predicated) return 0; /* the GPU may skip the draw: its part of the buffer would keep old or never written positions */
    if (!scene_draw(zt) && !((rt || dl_ao() || dl_gi() || dl_sr() || dl_rf()) && g_dl.chosen && !g_dl.done && zt && zt->gva == g_dl.chosen_z)) return 0; /* SWR: AO alone needs the camera too (its background fade) */
    u32 c = g_mv.cur, bytes = verts / 3 * 3 * 16;
    if (!g_mv.camok[c] && g_mv.cb3 && g_mv.cb3_size >= 128) { /* SWR: this frame's camera, from its first depth-writing scene draw */
        float m[32];
        gmem_read(g_mv.cb3, m, sizeof m);
#define AZ(x) (fabsf(x) < 1e-5f)
        if (m[0] > 0.05f && m[5] > 0.05f && AZ(m[1]) && AZ(m[2]) && AZ(m[3]) && AZ(m[4]) && AZ(m[6]) && AZ(m[7]) && AZ(m[8]) && AZ(m[9]) &&
            AZ(m[12]) && AZ(m[13]) && AZ(m[15]) && fabsf(m[14] + 1.f) < 1e-4f && AZ(m[28]) && AZ(m[29]) && AZ(m[30]) && fabsf(m[31] - 1.f) < 1e-4f) {
            memcpy(g_mv.cam[c], m, sizeof m);
            g_mv.camclip[c] = g_mv.cb3clip;
            g_mv.camok[c] = 1;
        }
#undef AZ
    }
    if (!g_mv.on || !(per_draw_mv() || rt)) return 0;
    if (!has_xfb) return 0; /* a shader without the Xfb mode can't be captured */
    if (g_mv.nrec[c] >= XFB_MAX || g_mv.used[c] + bytes > XFB_BYTES || !xfb_buffers()) return 0;
    XfbRec* r = &g_mv.rec[c][g_mv.nrec[c]];
    r->rt = 0;
    if (rt && g_mv.camok[c] && g_mv.cb3 && g_mv.cb3_size >= 64) { /* the frame's projection: its clip space is the rays' */
        float m[16];
        gmem_read(g_mv.cb3, m, sizeof m);
        const float* q = g_mv.cam[c];
        r->rt = fabsf(m[0] - q[0]) <= 1e-4f * q[0] && fabsf(m[5] - q[5]) <= 1e-4f * q[5] && fabsf(m[2]) < 1e-5f && fabsf(m[6]) < 1e-5f &&
                fabsf(m[3]) < 1e-5f && fabsf(m[7]) < 1e-5f && fabsf(m[14] + 1.f) < 1e-4f && fabsf(m[15]) < 1e-5f;
    }
    r->key = key;
    r->occ = 0;
    for (u32 i = 0; i < g_mv.nrec[c]; i++)
        if (g_mv.rec[c][i].key == key) r->occ++;
    r->off = g_mv.used[c];
    r->copies = instances ? instances : 1;
    r->group = -1;
    if (!(verts / r->copies % 3) && dc_note(&g_copies, c, regs, in_mask, mesh, g_mv.nrec[c], base_instance, r->copies)) r->group = (int)g_copies.ngroup[c] - 1;
    r->verts = verts / 3 * 3;
    r->vp = *vp;
    r->vpj = *vpj;
    VkDeviceSize off = r->off, size = bytes;
    vk_ck(cb, VK_CK_CAPTURE, verts, g_mv.nrec[c], vsh, fsh); /* a lost device's report names the captured draw (#165) */
    vkCmdBindTransformFeedbackBuffersEXT(cb, 0, 1, &g_mv.buf[c], &off, &size);
    vkCmdBeginTransformFeedbackEXT(cb, 0, 0, NULL, NULL);
    g_mv.nrec[c]++;
    g_mv.used[c] += bytes;
    return 1;
}
void vk_dlss_capture_end(VkCommandBuffer cb);
void vk_dlss_capture_end(VkCommandBuffer cb) { vkCmdEndTransformFeedbackEXT(cb, 0, 0, NULL, NULL); }

static VkShaderModule module(const unsigned* code, size_t bytes) {
    VkShaderModuleCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = bytes, .pCode = code};
    VkShaderModule m = VK_NULL_HANDLE;
    vk_create_module(g_vk.dev, &ci, NULL, &m);
    return m;
}

/* the motion-vector pass's vertex layout (positions now and a frame ago); also set at draw time with dynamic vertex input */
static const VkVertexInputBindingDescription g_mv_vb[2] = {{0, 16, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 16, VK_VERTEX_INPUT_RATE_VERTEX}};
static const VkVertexInputAttributeDescription g_mv_va[2] = {{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0}, {1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0}};
static const VkPipelineVertexInputStateCreateInfo g_mv_vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
                                                             .vertexBindingDescriptionCount = 2, .pVertexBindingDescriptions = g_mv_vb,
                                                             .vertexAttributeDescriptionCount = 2, .pVertexAttributeDescriptions = g_mv_va};
static int mv_pipeline(VkFormat depth) {
    if (g_mv.pipe && g_mv.pipe_depth == depth) return 1;
    if (g_mv.pipe) {
        vk_finish();
        vkDestroyPipeline(g_vk.dev, g_mv.pipe, NULL);
        g_mv.pipe = VK_NULL_HANDLE;
    }
    if (!g_mv.layout) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32};
        VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .pushConstantRangeCount = 1,
                                         .pPushConstantRanges = &pr};
        if (vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_mv.layout) != VK_SUCCESS) return 0;
    }
    VkShaderModule vs = module(g_dlss_mv_vert, sizeof g_dlss_mv_vert), fs = module(g_dlss_mv_frag, sizeof g_dlss_mv_frag);
    if (!vs || !fs) return 0;
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    const VkPipelineVertexInputStateCreateInfo vi = g_mv_vi;
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                             .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
                                                .depthTestEnable = VK_TRUE, .depthWriteEnable = VK_FALSE,
                                                .depthCompareOp = VK_COMPARE_OP_EQUAL};
    VkPipelineColorBlendAttachmentState cba = {.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                              .attachmentCount = 1, .pAttachments = &cba};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2u + (u32)g_vk.has_dyn_vi, .pDynamicStates = dyn};
    VkFormat color = VK_FORMAT_R16G16_SFLOAT;
    int stencil = depth == VK_FORMAT_D24_UNORM_S8_UINT || depth == VK_FORMAT_D32_SFLOAT_S8_UINT || depth == VK_FORMAT_D16_UNORM_S8_UINT;
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &color, .depthAttachmentFormat = depth,
                                        .stencilAttachmentFormat = stencil ? depth : VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri,
                                       .stageCount = 2, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
                                       .pViewportState = &vps, .pRasterizationState = &rs, .pMultisampleState = &ms,
                                       .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dy,
                                       .layout = g_mv.layout};
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &pi, NULL, &g_mv.pipe);
    vkDestroyShaderModule(g_vk.dev, vs, NULL);
    vkDestroyShaderModule(g_vk.dev, fs, NULL);
    if (r != VK_SUCCESS) return 0;
    g_mv.pipe_depth = depth;
    return 1;
}

/* SWR: the camera's motion for every pixel, from the scene depth and the game's camera (shaders/cam_mv.comp), before
   the captured draws go on top (mv_pass, which pairs only draws whose key is unique). Copies of one mesh (wall pieces)
   share a key, so they get the camera's motion, which is right for scenery. As OpenGL (gpu_gl.c CAMMV_FS).
   1 = written (g_dl.mv in GENERAL after a compute write). SWR_TAA_NO_CAMMV=1: off (tests) */
static int cam_inv4(const float* a, float* o) { /* 4x4 inverse, row-major */
    float t[16];
    t[0] = a[5] * a[10] * a[15] - a[5] * a[11] * a[14] - a[9] * a[6] * a[15] + a[9] * a[7] * a[14] + a[13] * a[6] * a[11] - a[13] * a[7] * a[10];
    t[4] = -a[4] * a[10] * a[15] + a[4] * a[11] * a[14] + a[8] * a[6] * a[15] - a[8] * a[7] * a[14] - a[12] * a[6] * a[11] + a[12] * a[7] * a[10];
    t[8] = a[4] * a[9] * a[15] - a[4] * a[11] * a[13] - a[8] * a[5] * a[15] + a[8] * a[7] * a[13] + a[12] * a[5] * a[11] - a[12] * a[7] * a[9];
    t[12] = -a[4] * a[9] * a[14] + a[4] * a[10] * a[13] + a[8] * a[5] * a[14] - a[8] * a[6] * a[13] - a[12] * a[5] * a[10] + a[12] * a[6] * a[9];
    t[1] = -a[1] * a[10] * a[15] + a[1] * a[11] * a[14] + a[9] * a[2] * a[15] - a[9] * a[3] * a[14] - a[13] * a[2] * a[11] + a[13] * a[3] * a[10];
    t[5] = a[0] * a[10] * a[15] - a[0] * a[11] * a[14] - a[8] * a[2] * a[15] + a[8] * a[3] * a[14] + a[12] * a[2] * a[11] - a[12] * a[3] * a[10];
    t[9] = -a[0] * a[9] * a[15] + a[0] * a[11] * a[13] + a[8] * a[1] * a[15] - a[8] * a[3] * a[13] - a[12] * a[1] * a[11] + a[12] * a[3] * a[9];
    t[13] = a[0] * a[9] * a[14] - a[0] * a[10] * a[13] - a[8] * a[1] * a[14] + a[8] * a[2] * a[13] + a[12] * a[1] * a[10] - a[12] * a[2] * a[9];
    t[2] = a[1] * a[6] * a[15] - a[1] * a[7] * a[14] - a[5] * a[2] * a[15] + a[5] * a[3] * a[14] + a[13] * a[2] * a[7] - a[13] * a[3] * a[6];
    t[6] = -a[0] * a[6] * a[15] + a[0] * a[7] * a[14] + a[4] * a[2] * a[15] - a[4] * a[3] * a[14] - a[12] * a[2] * a[7] + a[12] * a[3] * a[6];
    t[10] = a[0] * a[5] * a[15] - a[0] * a[7] * a[13] - a[4] * a[1] * a[15] + a[4] * a[3] * a[13] + a[12] * a[1] * a[7] - a[12] * a[3] * a[5];
    t[14] = -a[0] * a[5] * a[14] + a[0] * a[6] * a[13] + a[4] * a[1] * a[14] - a[4] * a[2] * a[13] - a[12] * a[1] * a[6] + a[12] * a[2] * a[5];
    t[3] = -a[1] * a[6] * a[11] + a[1] * a[7] * a[10] + a[5] * a[2] * a[11] - a[5] * a[3] * a[10] - a[9] * a[2] * a[7] + a[9] * a[3] * a[6];
    t[7] = a[0] * a[6] * a[11] - a[0] * a[7] * a[10] - a[4] * a[2] * a[11] + a[4] * a[3] * a[10] + a[8] * a[2] * a[7] - a[8] * a[3] * a[6];
    t[11] = -a[0] * a[5] * a[11] + a[0] * a[7] * a[9] + a[4] * a[1] * a[11] - a[4] * a[3] * a[9] - a[8] * a[1] * a[7] + a[8] * a[3] * a[5];
    t[15] = a[0] * a[5] * a[10] - a[0] * a[6] * a[9] - a[4] * a[1] * a[10] + a[4] * a[2] * a[9] + a[8] * a[1] * a[6] - a[8] * a[2] * a[5];
    float det = a[0] * t[0] + a[1] * t[4] + a[2] * t[8] + a[3] * t[12];
    if (!(fabsf(det) > 1e-12f)) return 0;
    for (int i = 0; i < 16; i++) o[i] = t[i] / det;
    return 1;
}
static int cam_setup(void) {
    if (g_mv.cpipe) return 1;
    if (g_mv.cfail) return 0;
    VkDescriptorSetLayoutBinding b[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = b};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 112};
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1}};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = ps};
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                               .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    int ok = vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_mv.cdsl) == VK_SUCCESS;
    if (ok) {
        VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_mv.cdsl,
                                         .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        ok = vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_mv.clayout) == VK_SUCCESS;
    }
    if (ok) ok = vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_mv.cpool) == VK_SUCCESS;
    if (ok) {
        VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_mv.cpool,
                                          .descriptorSetCount = 1, .pSetLayouts = &g_mv.cdsl};
        ok = vkAllocateDescriptorSets(g_vk.dev, &ai, &g_mv.cset) == VK_SUCCESS;
    }
    if (ok) ok = vkCreateSampler(g_vk.dev, &sci, NULL, &g_mv.csamp) == VK_SUCCESS;
    if (ok) {
        VkShaderModule m = vk_module_spv(g_cam_mv_comp, sizeof g_cam_mv_comp / 4);
        VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                          .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                    .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                          .layout = g_mv.clayout};
        ok = m && vkCreateComputePipelines(g_vk.dev, vk_pipeline_cache(), 1, &ci, NULL, &g_mv.cpipe) == VK_SUCCESS;
        if (m) vkDestroyShaderModule(g_vk.dev, m, NULL);
    }
    if (!ok) {
        g_mv.cfail = 1;
        g_mv.cpipe = VK_NULL_HANDLE;
        LOG("taa (vulkan): camera motion pass could not be set up\n");
        return 0;
    }
    LOG("taa (vulkan): camera motion for the whole picture\n");
    return 1;
}
/* SWR: what may wait for the GPU (vk_finish: the depth view, the set's images) done BEFORE the caller takes the frame's
   command buffer: vk_finish submits it, and AMD's driver crashed (null read in vkCmdPipelineBarrier2) when cam_pass
   went on recording into the submitted one (first TAA frame, Radeon iGPU, 2026-11-20). NVIDIA let it pass */
static int cam_off(void) {
    static int off = -1;
    if (off < 0) off = getenv("SWR_TAA_NO_CAMMV") != NULL;
    return off;
}
static void cam_prepare(Surf* z) {
    u32 c = g_mv.cur, p = c ^ 1;
    if (cam_off() || !g_mv.camok[c] || !g_mv.camok[p] || !cam_setup()) return;
    VkImageView zv = depth_view(z);
    if (!zv || (g_mv.ckey_z == zv && g_mv.ckey_mv == g_dl.mv_view)) return;
    vk_finish(); /* the set may be in use by a frame in flight */
    VkDescriptorImageInfo d[2] = {{g_mv.csamp, zv, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_dl.mv_view, VK_IMAGE_LAYOUT_GENERAL}};
    VkWriteDescriptorSet wr[2] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_mv.cset, .dstBinding = 0, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &d[0]},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_mv.cset, .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &d[1]}};
    vkUpdateDescriptorSets(g_vk.dev, 2, wr, 0, NULL);
    g_mv.ckey_z = zv;
    g_mv.ckey_mv = g_dl.mv_view;
}
static int cam_pass(VkCommandBuffer cb, Surf* z, u32 w, u32 h) {
    u32 c = g_mv.cur, p = c ^ 1;
    float iv[16];
    if (cam_off() || !g_mv.camok[c] || !g_mv.camok[p] || !cam_inv4(g_mv.cam[c] + 16, iv) || !cam_setup()) return 0;
    /* cam_prepare made the view and the set; one that still differs would need a vk_finish here, which would leave cb
       submitted: skip this frame's camera motion instead */
    if (g_dl.zimg != z->img || !g_dl.zview || g_mv.ckey_z != g_dl.zview || g_mv.ckey_mv != g_dl.mv_view) return 0;
    float pcs[28];
    const float* vq = g_mv.cam[p] + 16;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += vq[i * 4 + k] * iv[k * 4 + j];
            pcs[i * 4 + j] = s; /* last frame's view times this frame's inverse view */
        }
    /* view distance from the stored depth, as AO (evaluate_ao): NDC depth = -P22 + P23/d, 0..1 or -1..1 clip */
    float A = g_mv.cam[c][10], B = g_mv.cam[c][11], mul, add;
    if (g_mv.camclip[c]) { mul = -B; add = -A; } else { mul = -0.5f * B; add = 0.5f * (1.f - A); }
    pcs[16] = g_mv.cam[c][0]; pcs[17] = g_mv.cam[c][5]; pcs[18] = g_mv.cam[p][0]; pcs[19] = g_mv.cam[p][5];
    pcs[20] = mul; pcs[21] = add; pcs[22] = g_mv.jit_used ? g_mv.jx : 0.0f; pcs[23] = g_mv.jit_used ? g_mv.jy : 0.0f;
    pcs[24] = (float)w; pcs[25] = (float)h; pcs[26] = 0.0f; pcs[27] = 0.0f;
    vk_surf_use(cb, z, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
               VK_IMAGE_LAYOUT_GENERAL);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_mv.cpipe);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_mv.clayout, 0, 1, &g_mv.cset, 0, NULL);
    vkCmdPushConstants(cb, g_mv.clayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pcs, pcs);
    vk_ck_named(cb, "camera motion vectors (width, height)", w, h, 0);
    vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    return 1;
}

/* the frame's captured draws again into the motion-vector image; 0 when there was nothing to draw */
static u32 mv_pass(VkCommandBuffer cb, Surf* z, u32 w, u32 h) {
    u32 c = g_mv.cur, p = c ^ 1, drawn = 0;
    if (!per_draw_mv()) return cam_pass(cb, z, w, h) ? 2 : 0; /* TAA: the camera's motion only; the image stays in GENERAL */
    if (!g_mv.on || !g_mv.nrec[c] || !mv_pipeline(z->f.vk)) return 0;
    { static int said; if (said < 3) { said++;
        LOG("dlss: motion-vector pass %ux%u, depth %llx image %ux%u scaled %ux%u layers %u format %d stencil %d samples-type %d\n", w, h,
            (unsigned long long)z->gva, z->w, z->h, z->sw, z->sh, z->layers, (int)z->f.vk, z->f.stencil, (int)z->type); } }
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT,
                           .srcAccessMask = VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT,
                           .dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
    int cam = cam_pass(cb, z, w, h);
    if (cam)
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                   VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                   VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    else
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                   VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    vk_surf_use(cb, z, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_dl.mv_view,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingAttachmentInfo za = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = z->att,
                                    .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_NONE};
    int stencil = z->f.stencil;
    VkRenderingInfo rinfo = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                             .colorAttachmentCount = 1, .pColorAttachments = &ca, .pDepthAttachment = &za,
                             .pStencilAttachment = stencil ? &za : NULL};
    vkCmdBeginRendering(cb, &rinfo);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_mv.pipe);
    vk_set_vi(cb, &g_mv_vi);
    VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetScissor(cb, 0, 1, &sc);
    static int skipdraw = -1;
    if (skipdraw < 0) skipdraw = getenv("SWR_DLSS_MV_SKIPDRAW") != NULL;
    static int oldpair = -1;
    if (oldpair < 0) oldpair = getenv("SWR_TAA_OLD_PAIRING") != NULL;
    if (!skipdraw && !oldpair) dc_pair(&g_copies, c);
    for (u32 i = 0; i < (skipdraw ? 0 : g_mv.nrec[c]); i++) {
        const XfbRec* r = &g_mv.rec[c][i];
        if (!oldpair && r->group >= 0) { /* each copy with its own position a frame ago, wherever it stood in the draw then */
            const DcGroup* g = &g_copies.group[c][r->group];
            u32 per = r->verts / g->n;
            vkCmdSetViewport(cb, 0, 1, &r->vpj);
            for (u32 k = g->first, n; k < g->first + g->n; k += n) {
                n = dc_run(&g_copies, k, g->first + g->n);
                if (g_copies.match[k] < 0) { n = 1; continue; } /* new this frame: the camera's motion */
                const DcGroup* h = &g_copies.group[p][g_copies.from[k]];
                const XfbRec* o = &g_mv.rec[p][h->rec];
                if (o->verts / h->n != per) continue;
                VkBuffer bufs[2] = {g_mv.buf[c], g_mv.buf[p]};
                VkDeviceSize offs[2] = {r->off + (VkDeviceSize)(k - g->first) * per * 16,
                                        o->off + (VkDeviceSize)(g_copies.match[k] - (int)h->first) * per * 16};
                vkCmdBindVertexBuffers(cb, 0, 2, bufs, offs);
                float pc[8] = {r->vp.x, r->vp.y, r->vp.width, r->vp.height, o->vp.x, o->vp.y, o->vp.width, o->vp.height};
                vkCmdPushConstants(cb, g_mv.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
                vkCmdDraw(cb, n * per, 1, 0, 0);
            }
            drawn++;
            continue;
        }
        if (!oldpair && r->copies > 1) continue; /* which copy is which isn't known: the camera's motion */
        const XfbRec* q = NULL;
        /* SWR: a draw is paired with last frame's only when its key is drawn once in both frames. Copies of one mesh
           (wall pieces, props) share every key part and differ only in constants the game rewrites in place, so the
           n-th copy paired with last frame's n-th: when the draw order changed (shots, effects, culling as the camera
           moved), copies got another copy's old position and walls moved by metres in the motion vectors. MEASURED
           2026-11-15: 46 of 127 captured draws shared a key; a still camera showed 8+ px of motion on walls */
        if (!oldpair) {
            u32 nc = 0, np = 0;
            for (u32 k = 0; k < g_mv.nrec[c] && nc < 2; k++) nc += g_mv.rec[c][k].key == r->key;
            for (u32 k = 0; k < g_mv.nrec[p] && np < 2; k++) np += g_mv.rec[p][k].key == r->key;
            if (nc != 1 || np != 1) continue;
        }
        for (u32 k = 0; k < g_mv.nrec[p] && !q; k++)
            if (g_mv.rec[p][k].key == r->key && g_mv.rec[p][k].occ == r->occ && g_mv.rec[p][k].verts == r->verts) q = &g_mv.rec[p][k];
        if (!q) continue; /* new this frame: no previous position, the camera's motion (or zero) */
        VkBuffer bufs[2] = {g_mv.buf[c], g_mv.buf[p]};
        VkDeviceSize offs[2] = {r->off, q->off};
        vkCmdBindVertexBuffers(cb, 0, 2, bufs, offs);
        float pc[8] = {r->vp.x, r->vp.y, r->vp.width, r->vp.height, q->vp.x, q->vp.y, q->vp.width, q->vp.height};
        vkCmdPushConstants(cb, g_mv.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pc);
        vkCmdSetViewport(cb, 0, 1, &r->vpj);
        vkCmdDraw(cb, r->verts, 1, 0, 0);
        drawn++;
    }
    vkCmdEndRendering(cb);
    vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    return cam ? drawn + 2 : drawn ? drawn : 1; /* the image is in GENERAL either way; with the camera pass it has vectors */
}

/* each present: the capture buffers swap, the jitter moves on */
static void mv_frame(int evaluated) {
    g_mv.cur ^= 1;
    if (g_mv.buf[0] && g_mv.nrec[g_mv.cur]) { /* captured into two frames ago, read by the frame that just ended and the one before: they end first */
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT |
                                               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                               .srcAccessMask = VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT,
                               .dstAccessMask = VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vk_render_end();
        vkCmdPipelineBarrier2(vk_cmd(), &di);
    }
    g_mv.shown = g_mv.nrec[g_mv.cur ^ 1];
    g_mv.nrec[g_mv.cur] = 0;
    g_mv.used[g_mv.cur] = 0;
    dc_clear(&g_copies, g_mv.cur);
    g_mv.camok[g_mv.cur] = 0;
    u32 i = (g_mv.jframe++ % (vk_fsr3_wanted() || dl_up() ? vk_fsr3_phases(1.0f / g_vk_lo) : 8)) + 1;
    { /* TAA's jitter: half at 1x, less above, none from 2x up (the extra pixels already smooth the edges; the jitter is
         what makes still edges shimmer). DLSS keeps the full one. As OpenGL (gpu_gl.c taa_jamp). SWR_DLSS_JAMP=a (test) */
        static float amp = -2;
        if (amp < -1.5f) amp = getenv("SWR_DLSS_JAMP") ? (float)atof(getenv("SWR_DLSS_JAMP")) : -1.0f;
        float a = amp >= 0.0f ? amp : dl_dlss() || vk_fsr3_wanted() ? 1.0f : g_vk_scale * g_vk_lo >= 2.0f ? 0.0f : g_vk_scale * g_vk_lo <= 1.0f ? 0.5f : 0.5f * (2.0f - g_vk_scale * g_vk_lo);
        g_mv.jamp = a;
        g_mv.jx = (halton(i, 2) - 0.5f) * a;
        g_mv.jy = (halton(i, 3) - 0.5f) * a;
    }
    if (g_mv.jit_used && !evaluated) { /* jittered, but DLSS didn't run: that frame shook */
        g_mv.hold = 60;
        g_mv.misses++;
    } else if (g_mv.hold)
        g_mv.hold--;
    g_mv.jit_ok = dl_aa() && evaluated && !g_mv.hold; /* jitter only after a frame DLSS / TAA ran on */
    g_mv.jit_used = 0;
}

#ifndef SWR_NO_NGX
static void evaluate_dlss(Surf* t, Surf* z) {
    int up = dl_up() && t->lo; /* upscaling: the result is the target's full-size image, which it has from here to the next frame (vk_rt_lo) */
    u32 w = t->sw, h = t->sh, ow = up ? (u32)((float)t->w * g_vk_scale + 0.5f) : w, oh = up ? (u32)((float)t->h * g_vk_scale + 0.5f) : h;
    const char* hint;
    int q = quality_value(up, &hint);
    vk_render_end();
    dl_tests();
    NgxResult r = ngx_err();
    if (r) return dl_fail("evaluation", r);
    if (!ensure_images(w, h, ow, oh)) return mem_fail(0, &g_dl.failed, "dlss", "its images", w, h);
    VkImageView zv = depth_view(z);
    if (!zv) return mem_fail(0, &g_dl.failed, "dlss", "the depth view", w, h);
    if (!g_dl.params && !NGX_OK(g_ngx.alloc_params(&g_dl.params))) return dl_fail("parameter allocation", 0);
    int fresh = 0;
    if (!g_dl.feat || g_dl.fw != w || g_dl.fh != h || g_dl.fow != ow || g_dl.foh != oh || g_dl.fq != q) {
        vk_finish(); /* the old one may be in use, and the parameters: by commands not recorded yet */
        if (g_dl.feat) g_ngx.release(g_dl.feat);
        g_dl.feat = NULL;
        NgxParam* p = g_dl.params;
        p_setu(p, "CreationNodeMask", 1);
        p_setu(p, "VisibilityNodeMask", 1);
        p_setu(p, "Width", w);
        p_setu(p, "Height", h);
        p_setu(p, "OutWidth", ow);
        p_setu(p, "OutHeight", oh);
        p_seti(p, "PerfQualityValue", q);
        p_seti(p, "DLSS.Feature.Create.Flags", g_dlt.flags);
        p_seti(p, "DLSS.Enable.Output.Subrects", 0);
        /* NVIDIA's default model for Performance (M) took 3.7 ms at 5040x2160 on an RTX 5070, the one of the other
           modes (K) 2.7: Performance is there to be faster, so it gets K as well */
        unsigned model = g_dlt.preset ? (unsigned)g_dlt.preset : q == 0 ? 11 : 0;
        if (model) p_setu(p, hint, model);
        vk_rec_call(vk_cmd(), ngx_create_run, NULL, 0);
        vk_rec_sync();
        if ((r = ngx_err())) {
            if ((unsigned)r == 0xBAD0000Du) return mem_fail(0, &g_dl.failed, "dlss", "the DLSS feature", w, h); /* NGX: out of GPU memory */
            return dl_fail("feature creation", r);
        }
        g_dl.fw = w;
        g_dl.fh = h;
        g_dl.fow = ow;
        g_dl.foh = oh;
        g_dl.fq = q;
        g_dl.reset = 1;
        fresh = 1;
        if (up) LOG("dlss: DLSS feature %ux%u to %ux%u created (quality value %d)\n", w, h, ow, oh, q);
        else LOG("dlss: DLSS feature %ux%u created (quality value %d)\n", w, h, q);
    }
    cam_prepare(z); /* before the command buffer: it may vk_finish */
    VkCommandBuffer cb = vk_cmd();
    vk_gpuprof_span(cb, GP_DLSS_MV, 0);
    /* inputs readable by compute, the output writable */
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    vk_surf_use(cb, z, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, g_dl.mv, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    u32 mv_draws = g_dlt.no_mv ? 0 : mv_pass(cb, z, w, h);
    if (!mv_draws)
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    else /* the pass read the depth as an attachment: back to compute reads for DLSS */
        vk_surf_use(cb, z, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    if (mv_draws && g_dlt.mv_zero) {
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
                   VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdClearColorImage(cb, g_dl.mv, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    }
    /* DLSS clears its output before its shaders write it (seen with the validation layer): both are waited for */
    vk_barrier(cb, g_dl.out, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT,
               VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
    int jit = !g_dlt.no_jitter && g_mv.jit_used; /* the jitter the scene was drawn with */
    NgxEval e = {.color = res_image(t->att, t->img, t->f.vk, w, h, VK_IMAGE_ASPECT_COLOR_BIT, 0),
                 .out = res_image(g_dl.out_view, g_dl.out, VK_FORMAT_R16G16B16A16_SFLOAT, ow, oh, VK_IMAGE_ASPECT_COLOR_BIT, 1),
                 .depth = res_image(zv, z->img, z->f.vk, w, h, VK_IMAGE_ASPECT_DEPTH_BIT, 0),
                 .mv = res_image(g_dl.mv_view, g_dl.mv, VK_FORMAT_R16G16_SFLOAT, w, h, VK_IMAGE_ASPECT_COLOR_BIT, 0),
                 .feat = g_dl.feat, .p = g_dl.params, .w = w, .h = h, .jx = jit ? g_dlt.jsx * g_mv.jx : 0.0f,
                 .jy = jit ? g_dlt.jsy * g_mv.jy : 0.0f, .mx = g_dlt.mx, .my = g_dlt.my, .reset = g_dl.reset};
    vk_gpuprof_span(cb, GP_DLSS_MV, 1);
    vk_gpuprof_span(cb, GP_DLSS_NET, 0);
    vk_rec_call(cb, ngx_eval_run, &e, sizeof e);
    if (fresh) vk_rec_sync(); /* one that never works shows now, before its empty picture is used. Later on it shows at the next frame */
    vk_render_forget_state(); /* also when one of the next steps gives up */
    if (fresh && (r = ngx_err())) return dl_fail("evaluation", r);
    vk_gpuprof_span(cb, GP_DLSS_NET, 1);
    if (up && !vk_rt_lo(t, 0, 0)) return mem_fail(0, &g_dl.failed, "dlss", "the full-size scene", w, h);
    cb = vk_cmd();
    vk_gpuprof_span(cb, GP_DLSS_COPY, 0);
    g_dl.reset = 0;
    /* the result back into the scene target, which everything after reads */
    vk_barrier(cb, g_dl.out, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT,
               VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
               VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .srcOffsets = {{0, 0, 0}, {(i32)(g_dlt.debug_mv ? w : ow), (i32)(g_dlt.debug_mv ? h : oh), 1}},
                     .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .dstOffsets = {{0, 0, 0}, {(i32)t->sw, (i32)t->sh, 1}}};
    if (g_dlt.debug_mv)
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                   VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vkCmdBlitImage(cb, g_dlt.debug_mv ? g_dl.mv : g_dl.out, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->img,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    vk_gpuprof_span(cb, GP_DLSS_COPY, 1);
    t->wgen++;
    vk_rt_drawn(t);
    /* the motion-vector pass (and NGX) bound pipelines and state of their own in this command buffer: the next draw
       sets all of its own again. Without this the draws after DLSS kept the replay pass's pipeline and viewport and
       wrote nothing, so the scene held its old picture while the HUD moved on (2026-10-22) */
    vk_render_forget_state();
    if (up) g_f3_done = 2; /* the scene is full-size now, as after FSR 3 */
    if (++g_dl.evals == 1 || g_dl.evals % 600 == 0)
        LOG("dlss: %d frames (scene %llx %ux%u to %ux%u, depth %llx); motion vectors from %u of %u captured draws, jitter %.3f %.3f; %d target switches, %d unjittered-safety holds\n",
            g_dl.evals, (unsigned long long)t->gva, w, h, ow, oh, (unsigned long long)z->gva, mv_draws > 1 ? mv_draws : 0,
            g_mv.nrec[g_mv.cur], g_mv.jx, g_mv.jy, g_dl.switches, g_mv.misses);
}

#endif /* SWR_NO_NGX */

/* ---------------------------------------------------------------- TAA (ini taa=1) and ReShade's depth
   TAA: the scene target blended with the previous result (shaders/taa.frag, the same maths as the OpenGL renderer's),
   moved by the motion vectors above and clipped to this frame's 3x3 colour range. Two attachments: the history
   (RGBA16F, tone-mapped) and the result in the scene's own format, copied back into the scene target that post
   effects, bloom and the HUD read. ReShade: a copy of the finished scene depth, handed to ReShade's effects (DEPTH). */
#include "nx/gpu/vk/hdr_spv.h" /* g_hdr_out_vert: one triangle over the target */
#include "nx/gpu/vk/taa_spv.h"
static struct {
    VkImage hist[2], tmp;
    VmaAllocation hist_mem[2], tmp_mem;
    VkImageView hist_view[2], tmp_view;
    VkImageLayout hist_layout[2];
    u32 w, h, cur;
    VkFormat fmt;
    int valid;
    VkDescriptorSetLayout dsl;
    VkPipelineLayout layout;
    VkDescriptorPool pool;
    VkDescriptorSet set[2];
    VkImageView set_key[2][3];
    VkSampler samp;
    VkPipeline pipe;
    VkFormat pipe_fmt;
} g_taa;

static void taa_fail(const char* what) {
    LOG("taa (vulkan): %s failed: TAA off for this run\n", what);
    g_taa_failed = 1;
}

static int taa_layout(void) {
    if (g_taa.layout) return 1;
    VkDescriptorSetLayoutBinding b[3];
    for (int i = 0; i < 3; i++)
        b[i] = (VkDescriptorSetLayoutBinding){.binding = (u32)i, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                              .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 3, .pBindings = b};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_taa.dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                      .pSetLayouts = &g_taa.dsl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pc};
    if (vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_taa.layout) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize size = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 2, .poolSizeCount = 1, .pPoolSizes = &size};
    if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_taa.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout l2[2] = {g_taa.dsl, g_taa.dsl};
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_taa.pool,
                                      .descriptorSetCount = 2, .pSetLayouts = l2};
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, g_taa.set) != VK_SUCCESS) return 0;
    /* SWR: linear for the history's bilinear taps (taa.frag hs5); every other read is texelFetch */
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR,
                               .minFilter = VK_FILTER_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    return vkCreateSampler(g_vk.dev, &sci, NULL, &g_taa.samp) == VK_SUCCESS;
}

static int taa_pipeline(VkFormat fmt) {
    if (g_taa.pipe && g_taa.pipe_fmt == fmt) return 1;
    if (g_taa.pipe) {
        vk_finish();
        vkDestroyPipeline(g_vk.dev, g_taa.pipe, NULL);
        g_taa.pipe = VK_NULL_HANDLE;
    }
    VkShaderModule vs = vk_module_spv(g_hdr_out_vert, sizeof g_hdr_out_vert / 4), fs = vk_module_spv(g_taa_frag, sizeof g_taa_frag / 4);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba[2] = {{.colorWriteMask = 0xF}, {.colorWriteMask = 0xF}};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 2, .pAttachments = ba};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2u + (u32)g_vk.has_dyn_vi, .pDynamicStates = dyn};
    VkFormat cf[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, fmt};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 2, .pColorAttachmentFormats = cf};
    VkGraphicsPipelineCreateInfo gci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2, .pStages = st,
                                        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps,
                                        .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb,
                                        .pDynamicState = &dy, .layout = g_taa.layout};
    int ok = vs && fs && vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &gci, NULL, &g_taa.pipe) == VK_SUCCESS;
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    if (!ok) g_taa.pipe = VK_NULL_HANDLE;
    g_taa.pipe_fmt = fmt;
    return ok;
}

static void taa_free(void) {
    for (int i = 0; i < 2; i++) {
        if (g_taa.hist_view[i]) vkDestroyImageView(g_vk.dev, g_taa.hist_view[i], NULL);
        if (g_taa.hist[i]) vmaDestroyImage(g_vk.vma, g_taa.hist[i], g_taa.hist_mem[i]);
        g_taa.hist[i] = VK_NULL_HANDLE;
        g_taa.hist_view[i] = VK_NULL_HANDLE;
    }
    if (g_taa.tmp_view) vkDestroyImageView(g_vk.dev, g_taa.tmp_view, NULL);
    if (g_taa.tmp) vmaDestroyImage(g_vk.vma, g_taa.tmp, g_taa.tmp_mem);
    g_taa.tmp = VK_NULL_HANDLE;
    g_taa.tmp_view = VK_NULL_HANDLE;
    memset(g_taa.set_key, 0, sizeof g_taa.set_key);
}

static int taa_images(u32 w, u32 h, VkFormat fmt) {
    if (g_taa.tmp && g_taa.w == w && g_taa.h == h && g_taa.fmt == fmt) return 1;
    vk_finish(); /* the old images may still be in flight */
    taa_free();
    VkImageUsageFlags u = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    for (int i = 0; i < 2; i++) {
        if (!image2d(w, h, VK_FORMAT_R16G16B16A16_SFLOAT, u, &g_taa.hist[i], &g_taa.hist_mem[i], &g_taa.hist_view[i])) {
            taa_free();
            return 0;
        }
        g_taa.hist_layout[i] = VK_IMAGE_LAYOUT_UNDEFINED;
    }
    if (!image2d(w, h, fmt, u, &g_taa.tmp, &g_taa.tmp_mem, &g_taa.tmp_view)) {
        taa_free();
        return 0;
    }
    g_taa.w = w;
    g_taa.h = h;
    g_taa.fmt = fmt;
    g_taa.valid = 0;
    LOG("taa (vulkan): on, %ux%u\n", w, h);
    return 1;
}

/* the motion-vector image for this frame, left readable by fragment shaders; 1 = vectors drawn */
static int mv_for_fragment(VkCommandBuffer cb, Surf* z, u32 w, u32 h) {
    vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cb, g_dl.mv, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    u32 drawn = getenv("SWR_DLSS_NO_MV") ? 0 : mv_pass(cb, z, w, h);
    if (!drawn)
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT,
                   VK_IMAGE_LAYOUT_GENERAL);
    else /* mv_pass left it in GENERAL for compute: fragment reads too */
        vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    return drawn > 1;
}

/* SWR: integrated GPU (the Steam Deck): half-size AO, XeGTAO 2 x 2, the cheaper TAA resolve. SWR_LOW_GPU=0|1 (tests) */
static int vk_low_gpu(void) {
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("SWR_LOW_GPU");
        v = e ? atoi(e) != 0
              : g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || g_vk.props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    }
    return v;
}
/* TAA resolve: bit 0 motion vector from the centre and diagonals, bit 1 colour box from the 5-tap cross (Iris Xe OpenGL
   3.2 -> 2.3 ms). Integrated GPU 3, else 0; SWR_TAA_LITE=0..3 (tests) */
static int taa_lite(void) {
    static int v = -1;
    if (v < 0) { const char* e = getenv("SWR_TAA_LITE"); v = e ? atoi(e) & 3 : vk_low_gpu() ? 3 : 0; }
    return v;
}
static int taa_cr16(void) { static int v = -1; if (v < 0) v = getenv("SWR_TAA_CR16") != NULL; return v; } /* tests: the old 16-texel history */
static void evaluate_taa(Surf* t, Surf* z) {
    u32 w = t->sw, h = t->sh;
    if (!g_mv.on && per_draw_mv()) return taa_fail("motion vectors (no transform feedback)");
    if (!ensure_images(w, h, 0, 0)) return mem_fail(1, &g_taa_failed, "taa (vulkan)", "the motion-vector image", w, h);
    if (!taa_layout()) return taa_fail("layout");
    if (!taa_pipeline(t->f.vk)) return taa_fail("pipeline");
    if (!taa_images(w, h, t->f.vk)) return mem_fail(1, &g_taa_failed, "taa (vulkan)", "its images", w, h);
    if (g_dl.reset) g_taa.valid = 0;
    u32 c = (g_taa.cur ^= 1), p = c ^ 1;
    /* the set for this parity: scene, last result, motion vectors (rewritten only when one of them changed) */
    VkImageView key[3] = {t->att, g_taa.hist_view[p], g_dl.mv_view};
    if (memcmp(key, g_taa.set_key[c], sizeof key)) {
        vk_finish();
        VkDescriptorImageInfo di[3] = {{g_taa.samp, t->att, VK_IMAGE_LAYOUT_GENERAL},
                                       {g_taa.samp, g_taa.hist_view[p], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                       {g_taa.samp, g_dl.mv_view, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet wr[3];
        for (int i = 0; i < 3; i++)
            wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_taa.set[c], .dstBinding = (u32)i,
                                           .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = &di[i]};
        vkUpdateDescriptorSets(g_vk.dev, 3, wr, 0, NULL);
        memcpy(g_taa.set_key[c], key, sizeof key);
    }
    cam_prepare(z); /* before the command buffer: it may vk_finish */
    VkCommandBuffer cb = vk_cmd();
    int have_mv = mv_for_fragment(cb, z, w, h);
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    if (g_taa.hist_layout[p] == VK_IMAGE_LAYOUT_UNDEFINED) { /* first frame: readable, never read (valid 0) */
        vk_barrier(cb, g_taa.hist[p], VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                   VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        g_taa.valid = 0;
    } else /* last frame's result, written as an attachment */
        vk_barrier(cb, g_taa.hist[p], VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                   VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, g_taa.hist_layout[p], VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                   VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_taa.hist_layout[p] = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vk_barrier(cb, g_taa.hist[c], VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    vk_barrier(cb, g_taa.tmp, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo ca[2] = {
        {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_taa.hist_view[c], .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE},
        {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = g_taa.tmp_view, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
         .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE}};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                          .colorAttachmentCount = 2, .pColorAttachments = ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_taa.pipe);
    vk_set_vi(cb, NULL);
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_taa.layout, 0, 1, &g_taa.set[c], 0, NULL);
    static float ws = -1, wf; /* weight of this frame where nothing moves / for fast motion, as OpenGL's TAA_FS; SWR_TAA_W=a,b (tests) */
    if (ws < 0) {
        const char* e = getenv("SWR_TAA_W");
        ws = 0.05f; wf = 0.25f;
        if (e) sscanf(e, "%f,%f", &ws, &wf);
    }
    float pc[12] = {g_taa.valid ? 1.0f : 0.0f, have_mv ? 1.0f : 0.0f, ws, wf,
                    g_mv.jit_used ? g_mv.jx : 0.0f, g_mv.jit_used ? g_mv.jy : 0.0f,
                    g_mv.jamp > 0.01f ? 4.0f / (g_mv.jamp * g_mv.jamp) : 0.0f, /* kernel narrows with the jitter; 0 = the pixel itself */
                    0.0f, taa_cr16() ? 1.0f : 0.0f, (taa_lite() & 1) ? 1.0f : 0.0f, (taa_lite() & 2) ? 1.0f : 0.0f, 0.0f};
    vkCmdPushConstants(cb, g_taa.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48, pc);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    g_taa.hist_layout[c] = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    /* the result into the scene target */
    vk_barrier(cb, g_taa.tmp, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageCopy cp = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .extent = {w, h, 1}};
    vkCmdCopyImage(cb, g_taa.tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    g_taa.valid = 1;
    g_dl.reset = 0;
    t->wgen++;
    vk_rt_drawn(t);
    vk_render_forget_state(); /* the replay pass and this one bound pipelines and state of their own */
    static int cam_frames; /* TAA's motion is the camera's (cam_pass); the per-draw captures are DLAA's, so their count read 0 */
    cam_frames += have_mv != 0;
    if (++g_dl.evals == 1 || g_dl.evals % 600 == 0)
        LOG("taa (vulkan): %d frames (scene %llx %ux%u); camera motion vectors in %d of them, %u draws captured (per-draw motion: DLAA only), %d target switches\n",
            g_dl.evals, (unsigned long long)t->gva, w, h, cam_frames, g_mv.nrec[g_mv.cur], g_dl.switches);
}

/* ReShade: the finished scene depth, copied into an image ReShade's effects sample (left in SHADER_READ_ONLY) */
static struct {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    u32 w, h;
    VkFormat fmt;
    int ready;
} g_rsd;
static void reshade_depth(Surf* z, u32 w, u32 h) {
    VkImageAspectFlags asp = VK_IMAGE_ASPECT_DEPTH_BIT | (z->f.stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
    if (!g_rsd.img || g_rsd.w != w || g_rsd.h != h || g_rsd.fmt != z->f.vk) {
        reshade_set_view(0);
        if (g_rsd.img) {
            vk_finish();
            vkDestroyImageView(g_vk.dev, g_rsd.view, NULL);
            vmaDestroyImage(g_vk.vma, g_rsd.img, g_rsd.mem);
            g_rsd.img = VK_NULL_HANDLE;
        }
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = z->f.vk,
                                .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                                .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ii, &ai, &g_rsd.img, &g_rsd.mem, NULL) != VK_SUCCESS) { g_rsd.img = VK_NULL_HANDLE; return; }
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_rsd.img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                    .format = z->f.vk, .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
        if (vkCreateImageView(g_vk.dev, &vi, NULL, &g_rsd.view) != VK_SUCCESS) {
            vmaDestroyImage(g_vk.vma, g_rsd.img, g_rsd.mem);
            g_rsd.img = VK_NULL_HANDLE;
            return;
        }
        g_rsd.w = w;
        g_rsd.h = h;
        g_rsd.fmt = z->f.vk;
        g_rsd.ready = 0;
        LOG("reshade (vulkan): scene depth %ux%u (format %d) copied for ReShade each frame\n", w, h, (int)z->f.vk);
    }
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, z, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    vk_barrier(cb, g_rsd.img, asp, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
               g_rsd.ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_TRANSFER_BIT,
               VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy cp = {.srcSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                      .extent = {w, h, 1}};
    vkCmdCopyImage(cb, z->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_rsd.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    vk_barrier(cb, g_rsd.img, asp, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_rsd.ready = 1;
    reshade_set_view((unsigned long long)(uintptr_t)g_rsd.view);
}

#include <math.h>
/* ---------------------------------------------------------------- XeGTAO (ini ambient_occlusion 0..100 = strength)
   Intel XeGTAO v1.30 (MIT, github.com/GameTechDev/XeGTAO), ported to GLSL (shaders/ao_pre.comp, ao_main.comp,
   ao_den.comp, ao_apply.frag; the same maths as the OpenGL renderer's gpu_gl.c AO_*): view-space depth MIPs, the AO
   term with normals from depth, one denoise pass, then the scene target is multiplied by it (blend dst * src) before
   post effects, bloom and the HUD. The camera projection comes from the game's scene draws (vertex constant bank 3,
   render.c -> vk_ao_note). All AO images stay in GENERAL. Recorded through the recording thread's ring (rec_Cmd*). */
#include "nx/gpu/vk/ao_pre_spv.h"
#include "nx/gpu/vk/ao_main_spv.h"
#include "nx/gpu/vk/ao_den_spv.h"
#include "nx/gpu/vk/ao_apply_spv.h"
extern int g_opt_ao;
static int g_ao_failed;
static struct { float p00, p11, a, b; int clip, ok; } g_vproj;
extern int g_opt_rtao; /* SWR: ray-traced AO (below) replaces XeGTAO's AO term; without ray queries XeGTAO runs at its strength */
static int ao_strength(void) { return g_opt_rtao > 0 ? g_opt_rtao : g_opt_ao; }
static int dl_ao(void) { return ao_strength() > 0 && !g_ao_failed; }
extern int g_opt_gi; /* [Graphics] ssgi 0..100 */
static int g_gi_failed;
static int dl_gi(void) { return g_opt_gi > 0 && !g_gi_failed; }
/* the G-buffer's normal target (as OpenGL, gpu_gl.c g_ao_nrm): Dread's G-buffer draws write 5 targets, rt2 the normals
   (RGBA8, n*0.5+0.5, view space) and rt4 the ambient light (R11G11B10F) that AO darkens. render.c reports each draw's
   targets; 0 = none seen: normals from depth */
static u64 g_ao_nrm, g_ao_alb; /* g_ao_alb: rt0, the albedo; its alpha and rt2's hold the game's fog amounts */
static float g_ao_fog[2][3]; /* the two fog layers' colours: the G-buffer shaders' constants bank 3, [6] and [4] */
static int g_ao_fog_ok;
void vk_ao_gbuf(u32 n, Surf** rt, u64 fs3, u32 fs3_size);
void vk_ao_gbuf(u32 n, Surf** rt, u64 fs3, u32 fs3_size) {
    if ((!ao_strength() && !dl_gi() && !dl_sr()) || n < 5 || !rt[0] || !rt[2] || !rt[4]) return;
    if ((rt[2]->fkey & 0xFFFF) == 0xD5 /* A8B8G8R8 unorm */ && (rt[4]->fkey & 0xFFFF) == DL_FMT_R11G11B10F && rt[0]->w >= 640 &&
        rt[2]->w == rt[0]->w && rt[2]->h == rt[0]->h && rt[4]->w == rt[0]->w && rt[4]->h == rt[0]->h) {
        g_ao_nrm = rt[2]->gva;
        g_ao_alb = (rt[0]->fkey & 0xFFFF) == 0xD5 ? rt[0]->gva : 0;
        if (g_ao_fog_seen || !fs3 || fs3_size < 112) return;
        float c[12];
        gmem_read(fs3 + 64, c, sizeof c);
        for (int i = 0; i < 12; i++) if ((i & 3) < 3 && i / 4 != 1 && !(c[i] >= 0.f && c[i] < 65536.f)) return;
        memcpy(g_ao_fog[0], c + 8, 12);
        memcpy(g_ao_fog[1], c, 12);
        g_ao_fog_ok = g_ao_fog_seen = 1;
    }
}

void vk_ao_note(Surf* zt, u64 cb3, u32 cb3_size, u32 clip);
void vk_ao_note(Surf* zt, u64 cb3, u32 cb3_size, u32 clip) {
    g_mv.cb3 = cb3; /* for the camera of the motion vectors (vk_dlss_capture_begin, later in the same draw) */
    g_mv.cb3_size = cb3_size;
    g_mv.cb3clip = clip & 1;
    if ((!ao_strength() && !dl_gi() && !dl_sr()) || !zt || !g_dl.chosen_z || zt->gva != g_dl.chosen_z || !cb3 || cb3_size < 64) return;
    float m[16];
    gmem_read(cb3, m, 64);
    for (int tr = 0; tr < 2; tr++) {
        float M[16];
        for (int i = 0; i < 16; i++) M[i] = tr ? m[(i % 4) * 4 + i / 4] : m[i];
#define AZ(x) (fabsf(x) < 1e-6f)
        if (M[0] > 0.05f && M[5] > 0.05f && AZ(M[1]) && AZ(M[2]) && AZ(M[3]) && AZ(M[4]) && AZ(M[6]) && AZ(M[7]) && AZ(M[12]) &&
            AZ(M[13]) && AZ(M[15]) && fabsf(fabsf(M[11]) - 1.f) < 1e-4f) {
            g_vproj.p00 = M[0]; g_vproj.p11 = M[5]; g_vproj.a = -M[10] * M[11]; g_vproj.b = M[14]; g_vproj.clip = clip & 1;
            if (!g_vproj.ok) LOG("ao (vulkan): camera projection P00 %.4f P11 %.4f depth %g %g\n", M[0], M[5], M[10], M[14]);
            g_vproj.ok = 1;
            return;
        }
#undef AZ
    }
}

static struct {
    VkImage vz, ao, ed, fin, mid;
    VmaAllocation vz_mem, ao_mem, ed_mem, fin_mem, mid_mem;
    VkImageView vz_all, vz_lv[5], ao_v, ed_v, fin_v, mid_v;
    u32 w, h, n, lv; /* lv 1: the AO term, its edges and the denoise at half size (ao_level) */
    VkSampler samp;
    VkDescriptorSetLayout dsl[4];
    VkPipelineLayout pl[4];
    VkDescriptorPool pool;
    VkDescriptorSet set[5]; /* pre, main, denoise 1 (ao -> mid), apply, denoise 2 (mid -> fin) */
    VkPipeline pre, mainp, den, app;
    VkFormat app_fmt;
    VkImageView key_z, key_t, key_n, key_a;
    int ready;
} g_aov;

static VkDescriptorSetLayout ao_dsl(const VkDescriptorType* types, int n) {
    VkDescriptorSetLayoutBinding b[6];
    for (int i = 0; i < n; i++)
        b[i] = (VkDescriptorSetLayoutBinding){.binding = (u32)i, .descriptorType = types[i], .descriptorCount = 1,
                                              .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = (u32)n, .pBindings = b};
    VkDescriptorSetLayout l = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &l);
    return l;
}
static VkPipeline ao_compute(const u32* words, size_t n, VkPipelineLayout pl) {
    VkShaderModule m = vk_module_spv(words, n);
    if (!m) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                      .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                      .layout = pl};
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateComputePipelines(g_vk.dev, vk_pipeline_cache(), 1, &ci, NULL, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    vkDestroyShaderModule(g_vk.dev, m, NULL);
    return p;
}
static int ao_setup(void) {
    if (g_aov.pre) return 1;
    const VkDescriptorType S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    VkDescriptorType t0[6] = {S, I, I, I, I, I}, t1[4] = {S, I, I, S}, t2[4] = {S, S, I, S}, t3[4] = {S, S, S, S};
    g_aov.dsl[0] = ao_dsl(t0, 6); g_aov.dsl[1] = ao_dsl(t1, 4); g_aov.dsl[2] = ao_dsl(t2, 4); g_aov.dsl[3] = ao_dsl(t3, 4);
    u32 pcs[4] = {16, 64, 16, 80};
    for (int i = 0; i < 4; i++) {
        if (!g_aov.dsl[i]) return 0;
        VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, pcs[i]};
        VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &g_aov.dsl[i], .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_aov.pl[i]) != VK_SUCCESS) return 0;
    }
    VkDescriptorPoolSize sizes[2] = {{S, 14}, {I, 12}};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 5, .poolSizeCount = 2, .pPoolSizes = sizes};
    if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_aov.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout lay[5] = {g_aov.dsl[0], g_aov.dsl[1], g_aov.dsl[2], g_aov.dsl[3], g_aov.dsl[2]};
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_aov.pool,
                                      .descriptorSetCount = 5, .pSetLayouts = lay};
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, g_aov.set) != VK_SUCCESS) return 0;
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_NEAREST, .minFilter = VK_FILTER_NEAREST,
                               .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .maxLod = 4.0f};
    if (vkCreateSampler(g_vk.dev, &sci, NULL, &g_aov.samp) != VK_SUCCESS) return 0;
    g_aov.pre = ao_compute(g_ao_pre_comp, sizeof g_ao_pre_comp / 4, g_aov.pl[0]);
    g_aov.mainp = ao_compute(g_ao_main_comp, sizeof g_ao_main_comp / 4, g_aov.pl[1]);
    g_aov.den = ao_compute(g_ao_den_comp, sizeof g_ao_den_comp / 4, g_aov.pl[2]);
    if (!g_aov.pre || !g_aov.mainp || !g_aov.den) return 0;
    if (ao_strength()) LOG("ao: XeGTAO on (vulkan)\n");
    return 1;
}
/* a full-screen pass blended dst * src (blend 1: the room fade), src + dst * src alpha (2: AO) or src + dst (3: SSGI) */
static VkPipeline mul_pipeline(VkFormat fmt, const u32* words, size_t n, VkPipelineLayout pl, int blend) {
    VkShaderModule vs = vk_module_spv(g_hdr_out_vert, sizeof g_hdr_out_vert / 4), fs = vk_module_spv(words, n);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vps = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL, .cullMode = VK_CULL_MODE_NONE, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {.blendEnable = blend ? VK_TRUE : VK_FALSE,
                                              .srcColorBlendFactor = blend >= 2 ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO,
                                              .dstColorBlendFactor = blend == 3 ? VK_BLEND_FACTOR_ONE : blend == 2 ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_COLOR,
                                              .colorBlendOp = VK_BLEND_OP_ADD, .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
                                              .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE, .alphaBlendOp = VK_BLEND_OP_ADD,
                                              .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT};
    VkPipelineColorBlendStateCreateInfo cb = {.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo dy = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2u + (u32)g_vk.has_dyn_vi, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &fmt};
    VkGraphicsPipelineCreateInfo gci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = 2, .pStages = st,
                                        .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vps,
                                        .pRasterizationState = &rs, .pMultisampleState = &ms, .pColorBlendState = &cb,
                                        .pDynamicState = &dy, .layout = pl};
    VkPipeline p = VK_NULL_HANDLE;
    if (!vs || !fs || vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &gci, NULL, &p) != VK_SUCCESS) p = VK_NULL_HANDLE;
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    return p;
}
static int ao_apply_pipeline(VkFormat fmt) {
    if (g_aov.app && g_aov.app_fmt == fmt) return 1;
    if (g_aov.app) { vk_finish(); vkDestroyPipeline(g_vk.dev, g_aov.app, NULL); g_aov.app = VK_NULL_HANDLE; }
    static int dbg = -1;
    if (dbg < 0) dbg = getenv("SWR_AO_DEBUG") != NULL; /* test: the AO term alone in place of the scene */
    g_aov.app = mul_pipeline(fmt, g_ao_apply_frag, sizeof g_ao_apply_frag / 4, g_aov.pl[3], dbg ? 0 : 2);
    g_aov.app_fmt = fmt;
    return g_aov.app != VK_NULL_HANDLE;
}
static void rt_forget_ao(void);
static void gi_forget(const Surf* s);
static void sr_forget(const Surf* s);
static void ao_free(void) {
    VkImageView* vs[8] = {&g_aov.vz_all, &g_aov.vz_lv[0], &g_aov.vz_lv[1], &g_aov.vz_lv[2], &g_aov.vz_lv[3], &g_aov.vz_lv[4], &g_aov.ao_v, &g_aov.ed_v};
    for (int i = 0; i < 8; i++) if (*vs[i]) { vkDestroyImageView(g_vk.dev, *vs[i], NULL); *vs[i] = VK_NULL_HANDLE; }
    if (g_aov.fin_v) { vkDestroyImageView(g_vk.dev, g_aov.fin_v, NULL); g_aov.fin_v = VK_NULL_HANDLE; }
    if (g_aov.mid_v) { vkDestroyImageView(g_vk.dev, g_aov.mid_v, NULL); g_aov.mid_v = VK_NULL_HANDLE; }
    if (g_aov.vz) vmaDestroyImage(g_vk.vma, g_aov.vz, g_aov.vz_mem);
    if (g_aov.ao) vmaDestroyImage(g_vk.vma, g_aov.ao, g_aov.ao_mem);
    if (g_aov.ed) vmaDestroyImage(g_vk.vma, g_aov.ed, g_aov.ed_mem);
    if (g_aov.fin) vmaDestroyImage(g_vk.vma, g_aov.fin, g_aov.fin_mem);
    if (g_aov.mid) vmaDestroyImage(g_vk.vma, g_aov.mid, g_aov.mid_mem);
    g_aov.vz = g_aov.ao = g_aov.ed = g_aov.fin = g_aov.mid = VK_NULL_HANDLE;
    g_aov.key_z = g_aov.key_t = g_aov.key_n = g_aov.key_a = VK_NULL_HANDLE;
    g_aov.ready = 0;
    rt_forget_ao();
    gi_forget(NULL);
    sr_forget(NULL);
}
static void sets_forget(int mv) {
    if (mv) {
        g_mv.ckey_mv = VK_NULL_HANDLE;
        memset(g_taa.set_key, 0, sizeof g_taa.set_key);
    } else {
        g_mv.ckey_z = g_aov.key_z = VK_NULL_HANDLE;
        gi_forget(NULL);
        sr_forget(NULL);
    }
}
/* surface.c: this surface's image and views are about to go (evicted, or a new resolution scale): the sets naming them
   are written again at their next use, which waits for the frames in flight first */
void vk_dlss_surf_gone(const Surf* s);
void vk_dlss_surf_gone(const Surf* s) {
    if (s->img && s->img == g_dl.zimg) g_dl.zimg = VK_NULL_HANDLE;
    if (!s->att) return;
    for (int i = 0; i < 2; i++)
        if (g_taa.set_key[i][0] == s->att) memset(g_taa.set_key[i], 0, sizeof g_taa.set_key[i]);
    gi_forget(s);
    sr_forget(s);
    if (g_aov.key_t == s->att) g_aov.key_t = VK_NULL_HANDLE;
    if (g_aov.key_n == s->att || g_aov.key_a == s->att) g_aov.key_t = VK_NULL_HANDLE; /* no normals is NULL too: the scene's key makes the write */
}
static int ao_image_f(u32 w, u32 h, u32 levels, VkFormat f, VkImage* img, VmaAllocation* mem) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                            .extent = {w, h, 1}, .mipLevels = levels, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    return !test_img_fail() && vmaCreateImage(g_vk.vma, &ii, &ai, img, mem, NULL) == VK_SUCCESS;
}
static int ao_image(u32 w, u32 h, u32 levels, VkImage* img, VmaAllocation* mem) { return ao_image_f(w, h, levels, VK_FORMAT_R32_SFLOAT, img, mem); }
static VkImageView ao_view_f(VkImage img, u32 level, u32 count, VkFormat f) {
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = f, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1}};
    VkImageView v = VK_NULL_HANDLE;
    vkCreateImageView(g_vk.dev, &vi, NULL, &v);
    return v;
}
static VkImageView ao_view(VkImage img, u32 level, u32 count) { return ao_view_f(img, level, count, VK_FORMAT_R32_SFLOAT); }
static int ao_images(u32 w, u32 h, u32 lv, int term) { /* term 0: the view depth alone will do (SSGI without AO) */
    if (g_aov.vz && g_aov.w == w && g_aov.h == h && (!term || (g_aov.ao && g_aov.lv == lv))) return 1;
    vk_finish();
    ao_free();
    u32 aw = (w + lv) >> lv, ah = (h + lv) >> lv;
    if (!ao_image(w, h, 5, &g_aov.vz, &g_aov.vz_mem)) { g_aov.vz = VK_NULL_HANDLE; return 0; }
    g_aov.vz_all = ao_view(g_aov.vz, 0, 5);
    for (u32 l = 0; l < 5; l++) g_aov.vz_lv[l] = ao_view(g_aov.vz, l, 1);
    g_aov.w = w; g_aov.h = h; g_aov.lv = lv;
    if (!term) return 1;
    if (!ao_image(aw, ah, 1, &g_aov.ao, &g_aov.ao_mem) || !ao_image(aw, ah, 1, &g_aov.ed, &g_aov.ed_mem) ||
        !ao_image(aw, ah, 1, &g_aov.fin, &g_aov.fin_mem) || !ao_image(aw, ah, 1, &g_aov.mid, &g_aov.mid_mem)) { ao_free(); return 0; }
    LOG("ao (vulkan): %ux%u (%s resolution)\n", aw, ah, lv ? "half" : "full");
    g_aov.ao_v = ao_view(g_aov.ao, 0, 1); g_aov.ed_v = ao_view(g_aov.ed, 0, 1); g_aov.fin_v = ao_view(g_aov.fin, 0, 1);
    g_aov.mid_v = ao_view(g_aov.mid, 0, 1);
    return 1;
}
/* SWR: the AO term at half size (as the OpenGL renderer, gpu_gl.c ao_pass): on an integrated GPU (the Steam Deck: at
   1.85x XeGTAO's full-size passes were its largest cost), and at a cap of 120+ from 2560x1440 up. Not with ray-traced
   AO (its up-sampling writes the full-size term). SWR_AO_FULL=1 = always full, SWR_AO_HALF=1 = always half,
   SWR_LOW_GPU=0|1 (tests) = treat the GPU as discrete / integrated */
extern int g_opt_fps;
static u32 ao_level(u32 w, u32 h, int rt) {
    static int full = -1, half, low;
    if (full < 0) {
        full = getenv("SWR_AO_FULL") != NULL;
        half = getenv("SWR_AO_HALF") != NULL;
        low = vk_low_gpu();
        if (low) LOG("ao (vulkan): integrated GPU: ambient occlusion at half resolution\n");
    }
    if (rt || full) return 0;
    return half || low || ((g_opt_fps >= 120 || g_opt_fps == 0) && (u64)w * h >= 2560ull * 1440ull) ? 1 : 0;
}
static void ao_sets(VkImageView zv, VkImageView tv, VkImageView nv, VkImageView av) {
    VkDescriptorImageInfo d[22] = {
        {g_aov.samp, zv, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, g_aov.vz_lv[0], VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_aov.vz_lv[1], VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, g_aov.vz_lv[2], VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_aov.vz_lv[3], VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, g_aov.vz_lv[4], VK_IMAGE_LAYOUT_GENERAL},
        {g_aov.samp, g_aov.vz_all, VK_IMAGE_LAYOUT_GENERAL}, {VK_NULL_HANDLE, g_aov.ao_v, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, g_aov.ed_v, VK_IMAGE_LAYOUT_GENERAL}, {g_aov.samp, nv ? nv : g_aov.vz_all, VK_IMAGE_LAYOUT_GENERAL},
        {g_aov.samp, g_aov.ao_v, VK_IMAGE_LAYOUT_GENERAL}, {g_aov.samp, g_aov.ed_v, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, g_aov.mid_v, VK_IMAGE_LAYOUT_GENERAL}, {g_aov.samp, tv, VK_IMAGE_LAYOUT_GENERAL},
        {g_aov.samp, g_aov.fin_v, VK_IMAGE_LAYOUT_GENERAL},
        {g_aov.samp, g_aov.mid_v, VK_IMAGE_LAYOUT_GENERAL}, {g_aov.samp, g_aov.ed_v, VK_IMAGE_LAYOUT_GENERAL},
        {VK_NULL_HANDLE, g_aov.fin_v, VK_IMAGE_LAYOUT_GENERAL}, {g_aov.samp, tv, VK_IMAGE_LAYOUT_GENERAL},
        {g_aov.samp, g_aov.vz_all, VK_IMAGE_LAYOUT_GENERAL}, /* SWR: the apply pass's view depth (background fade), the fog amounts */
        {g_aov.samp, av ? av : g_aov.fin_v, VK_IMAGE_LAYOUT_GENERAL}, {g_aov.samp, nv ? nv : g_aov.fin_v, VK_IMAGE_LAYOUT_GENERAL}};
    const int setof[22] = {0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 4, 4, 4, 4, 3, 3, 3};
    const int bind[22] = {0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 0, 1, 2, 3, 0, 0, 1, 2, 3, 1, 2, 3};
    VkWriteDescriptorSet wr[22];
    for (int i = 0; i < 22; i++)
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_aov.set[setof[i]], .dstBinding = (u32)bind[i],
                                       .descriptorCount = 1,
                                       .descriptorType = d[i].sampler ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                       .pImageInfo = &d[i]};
    vkUpdateDescriptorSets(g_vk.dev, 22, wr, 0, NULL);
}
static void ao_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 dst) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                           .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, .dstStageMask = dst,
                           .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}
/* AO's background fade, as the OpenGL renderer's ao_plane (gpu_gl.c, which says why): AO fades out from 1500 to 3000
   game units behind world z=0 (the side away from the camera). SWR_AO_NO_FADE=1 = old; SWR_AO_PLANE=axis,value,start,end
   (tests). ap[4..7] = the plane in view space, ap[8..11] = P00, P11, fade start, end */
static void ao_plane(float* ap) {
    static int cfg, axis = 2;
    static float val = 0.f, f0 = 1500.f, f1 = 3000.f;
    if (!cfg) {
        cfg = 1;
        const char* e = getenv("SWR_AO_PLANE");
        if (getenv("SWR_AO_NO_FADE")) f1 = f0 = 0;
        else if (e && (sscanf(e, "%d,%f,%f,%f", &axis, &val, &f0, &f1) != 4 || axis < 0 || axis > 2 || !(f1 > f0))) f1 = f0 = 0;
    }
    u32 c = g_mv.cur;
    float iv[16];
    ap[8] = g_vproj.p00; ap[9] = g_vproj.p11; ap[10] = ap[11] = 0;
    if (!(f1 > f0) || !g_mv.camok[c] || !cam_inv4(g_mv.cam[c] + 16, iv)) return;
    const float* r = iv + axis * 4;
    float sg = r[3] > val ? -1.f : 1.f; /* r[3]: the camera's position on that axis */
    for (int i = 0; i < 3; i++) ap[4 + i] = sg * r[i];
    ap[7] = sg * (r[3] - val); ap[10] = f0; ap[11] = f1;
    static int said;
    if (!said) { said = 1; LOG("ao (vulkan): background fade behind world %c=%g, %g..%g units\n", "xyz"[axis], val, f0, f1); }
}
/* ---------------------------------------------------------------- ray-traced AO (ini ray_traced_ao 0..100 = strength)
   Native Vulkan on Windows, GPUs with VK_KHR_ray_query and acceleration structures (RTX, Radeon RX 6000 and newer).
   It replaces XeGTAO's AO term (ao_main.comp); the view depth MIPs before it, the denoise passes, and where the result
   goes (the ambient light, evaluate_ao) stay XeGTAO's. The scene for the rays is the frame's own depth-prepass
   triangles: the positions the game's vertex shaders made this frame, captured by transform feedback (the same captures
   as DLSS's motion vectors, vk_dlss_capture_begin), turned from clip space into camera space (rtao_cvt.comp) and built
   into one bottom-level acceleration structure per frame under a one-instance top level. So only what the frame drew is
   there: nothing off screen, behind the camera or culled occludes, alpha cut-outs are solid, effects and glass are not
   in it. Rays are traced at half size (rtao_trace.comp; SWR_RTAO_STEP=1 full size), averaged over 4x4 pixels of one
   surface (rtao_blur.comp: each pixel gets its neighbours' directions too, 64 in all), brought to full size along depth
   (rtao_up.comp). No light directions are known here (Dread's lights are many and come through its own deferred
   passes), so there are no shadows from lights: AO only. The acceleration structure builds are recorded directly into
   the frame, so the recording thread is off while it runs (snxvk_glue.c); toggling needs a restart (device features). */
#include "nx/gpu/vk/rtao_cvt_spv.h"
#include "nx/gpu/vk/rtao_trace_spv.h"
#include "nx/gpu/vk/rtao_blur_spv.h"
#include "nx/gpu/vk/rtao_up_spv.h"
static struct {
    int supported, dev, failed;
    VkBuffer vb, tab, inst, blas_buf, tlas_buf, scratch;
    VmaAllocation vb_mem, tab_mem, inst_mem, blas_mem, tlas_mem, scratch_mem;
    VkDeviceAddress vb_addr, inst_addr, blas_addr, scratch_addr;
    VkAccelerationStructureKHR blas, tlas;
    u32 cap; /* triangles the bottom level is sized for */
    VkDescriptorSetLayout dsl[4];
    VkPipelineLayout pl[4];
    VkDescriptorPool pool;
    VkDescriptorSet set[5]; /* cvt (buffer 0), cvt (buffer 1), trace, up, blur */
    VkPipeline cvt, trace, up, blur;
    VkImage tao, tz, tbl; /* trace size: visibility, distance + normal, filtered visibility */
    VmaAllocation tao_mem, tz_mem, tbl_mem;
    VkImageView tao_v, tz_v, tbl_v;
    u32 w, h, tw, th, step;
    VkBuffer key_src;
    VkImageView key_vz, key_ao;
    VkAccelerationStructureKHR key_tlas;
    int ready, rays, debug;
    float radius;
    u32 frames, tris, draws, other;
    VkQueryPool qp;
    u32 qframe;
    double qms;
    u32 qn;
} g_rt;
static VkPhysicalDeviceAccelerationStructureFeaturesKHR g_rt_asf;
static VkPhysicalDeviceRayQueryFeaturesKHR g_rt_rqf;
static int rt_dev(void) { return g_rt.dev; }
static int rt_capture(void) { return g_rt.dev && g_opt_rtao > 0; }
static int rt_active(void) { return rt_capture() && !g_rt.failed && !vk_rec_threaded(); }
int vk_rtao_running(void);
int vk_rtao_running(void) { return g_rt.frames && rt_active(); } /* device.c: a lost device's message */
int vk_rtao_dev(void);
int vk_rtao_dev(void) { return g_rt.dev; } /* record.c: its structures are built directly into the frame, without the recording thread */
int vk_rtao_supported(void);
int vk_rtao_supported(void) { return g_rt.supported; }
static const char* const g_rt_exts[3] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                         VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
/* device.c, before the device is made: can it, and is it on. Off on Linux (and so on the Steam Deck) */
int vk_rtao_probe(VkPhysicalDevice pd);
int vk_rtao_probe(VkPhysicalDevice pd) {
    g_rt.supported = g_rt.dev = 0;
    {
        const char* e = getenv("SWR_VK_VERTEX_CAPTURE");
        u32 id = g_vk.props.deviceID; /* Navi 48 0x7550.., Navi 44 0x7590.. */
        int rx9000 = g_vk.amd_proprietary && id >= 0x7550 && id <= 0x759F;
        g_xfb_only = e && *e == '2';
        g_no_capture = e && *e >= '0' && *e <= '2' ? *e != '1' : rx9000;
        if (g_no_capture)
            LOG("vulkan: no vertex capture on this GPU (%s): FSR 3 uses the camera's motion, ray-traced AO is XeGTAO\n",
                e && *e >= '0' && *e <= '2' ? (g_xfb_only ? "vk_vertex_capture=2" : "vk_vertex_capture=0") : "RX 9000: possible cause of a lost GPU, vk_vertex_capture=1 turns it on");
    }
#ifdef _WIN32
    u32 n = 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, NULL);
    VkExtensionProperties* have = calloc(n ? n : 1, sizeof *have);
    if (!have) return 0;
    vkEnumerateDeviceExtensionProperties(pd, NULL, &n, have);
    int got = 0, xfb = 0;
    for (u32 k = 0; k < n; k++) {
        for (int i = 0; i < 3; i++) got |= !strcmp(have[k].extensionName, g_rt_exts[i]) << i;
        xfb |= !strcmp(have[k].extensionName, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
    }
    free(have);
    if (got == 7 && xfb && !g_no_capture) {
        VkPhysicalDeviceRayQueryFeaturesKHR rq = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
        VkPhysicalDeviceAccelerationStructureFeaturesKHR as = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &rq};
        VkPhysicalDeviceVulkan12Features v12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &as};
        VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &v12};
        vkGetPhysicalDeviceFeatures2(pd, &f2);
        g_rt.supported = as.accelerationStructure && rq.rayQuery && v12.bufferDeviceAddress;
    }
    g_rt.dev = g_rt.supported && g_opt_rtao > 0 && !getenv("SWR_RTAO_OFF");
    if (g_opt_rtao > 0)
        LOG("ray-traced AO: %s\n", g_rt.dev ? "on (acceleration structures and ray queries)"
                                    : g_rt.supported ? "off (SWR_RTAO_OFF)" : g_no_capture ? "off (no vertex capture): XeGTAO at that strength instead" : "this GPU has no ray queries: XeGTAO at that strength instead");
#else
    (void)pd;
#endif
    return g_rt.dev;
}
static void rtao_exts(VkExtensionProperties* have, u32 n, const char** ext, u32* next, u32 max) {
    (void)have; (void)n;
    if (!g_rt.dev) return;
    for (int i = 0; i < 3; i++)
        if (!has_name(ext, *next, g_rt_exts[i]) && *next < max) ext[(*next)++] = g_rt_exts[i];
}
static const void* rtao_chain(const void* next) {
    if (!g_rt.dev) return next;
    g_rt_rqf = (VkPhysicalDeviceRayQueryFeaturesKHR){.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
                                                     .pNext = (void*)next, .rayQuery = VK_TRUE};
    g_rt_asf = (VkPhysicalDeviceAccelerationStructureFeaturesKHR){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &g_rt_rqf, .accelerationStructure = VK_TRUE};
    return &g_rt_asf;
}
static void rt_fail(const char* what) {
    LOG("ray-traced AO: %s failed: XeGTAO from here on\n", what);
    g_rt.failed = 1;
}
static int rt_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer* b, VmaAllocation* m, VkDeviceAddress* addr) {
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, b, m, NULL) != VK_SUCCESS) { *b = VK_NULL_HANDLE; return 0; }
    if (addr) {
        VkBufferDeviceAddressInfo di = {.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = *b};
        *addr = vkGetBufferDeviceAddress(g_vk.dev, &di);
    }
    return 1;
}
static VkDescriptorSetLayout rt_dsl(const VkDescriptorType* types, int n) {
    VkDescriptorSetLayoutBinding b[5];
    for (int i = 0; i < n; i++)
        b[i] = (VkDescriptorSetLayoutBinding){.binding = (u32)i, .descriptorType = types[i], .descriptorCount = 1,
                                              .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = (u32)n, .pBindings = b};
    VkDescriptorSetLayout l = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &l);
    return l;
}
static VkAccelerationStructureGeometryKHR rt_geometry(u32 tris) {
    return (VkAccelerationStructureGeometryKHR){
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
        .geometry.triangles = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
                               .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT, .vertexData.deviceAddress = g_rt.vb_addr,
                               .vertexStride = 16, .maxVertex = tris ? tris * 3 - 1 : 0, .indexType = VK_INDEX_TYPE_NONE_KHR},
        .flags = VK_GEOMETRY_OPAQUE_BIT_KHR};
}
static VkAccelerationStructureGeometryKHR rt_instances(void) {
    return (VkAccelerationStructureGeometryKHR){
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR, .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
        .geometry.instances = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
                               .data.deviceAddress = g_rt.inst_addr},
        .flags = VK_GEOMETRY_OPAQUE_BIT_KHR};
}
static VkAccelerationStructureKHR rt_make_as(VkBuffer buf, VkDeviceSize size, VkAccelerationStructureTypeKHR type, VkDeviceAddress* addr) {
    VkAccelerationStructureCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, .buffer = buf,
                                               .size = size, .type = type};
    VkAccelerationStructureKHR as = VK_NULL_HANDLE;
    if (vkCreateAccelerationStructureKHR(g_vk.dev, &ci, NULL, &as) != VK_SUCCESS) return VK_NULL_HANDLE;
    if (addr) {
        VkAccelerationStructureDeviceAddressInfoKHR ai = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
                                                          .accelerationStructure = as};
        *addr = vkGetAccelerationStructureDeviceAddressKHR(g_vk.dev, &ai);
    }
    return as;
}
static VkDeviceSize rt_sizes(VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR* g, u32 count,
                             VkDeviceSize* scratch) {
    VkAccelerationStructureBuildGeometryInfoKHR bi = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                                                      .type = type, .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR,
                                                      .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .geometryCount = 1,
                                                      .pGeometries = g};
    VkAccelerationStructureBuildSizesInfoKHR sz = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    vkGetAccelerationStructureBuildSizesKHR(g_vk.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi, &count, &sz);
    *scratch = sz.buildScratchSize;
    return sz.accelerationStructureSize;
}
static void rt_forget_ao(void) { g_rt.key_vz = g_rt.key_ao = VK_NULL_HANDLE; }
static void rt_free_as(void) {
    if (g_rt.blas) vkDestroyAccelerationStructureKHR(g_vk.dev, g_rt.blas, NULL);
    if (g_rt.tlas) vkDestroyAccelerationStructureKHR(g_vk.dev, g_rt.tlas, NULL);
    if (g_rt.blas_buf) vmaDestroyBuffer(g_vk.vma, g_rt.blas_buf, g_rt.blas_mem);
    if (g_rt.tlas_buf) vmaDestroyBuffer(g_vk.vma, g_rt.tlas_buf, g_rt.tlas_mem);
    if (g_rt.scratch) vmaDestroyBuffer(g_vk.vma, g_rt.scratch, g_rt.scratch_mem);
    g_rt.blas = g_rt.tlas = VK_NULL_HANDLE;
    g_rt.blas_buf = g_rt.tlas_buf = g_rt.scratch = VK_NULL_HANDLE;
    g_rt.key_tlas = VK_NULL_HANDLE;
    g_rt.cap = 0;
}
/* the acceleration structures for `tris` triangles; may wait for the GPU, so before the frame's command buffer is taken */
static int rt_size_for(u32 tris) {
    if (g_rt.blas && tris <= g_rt.cap) return 1;
    if (g_rt.blas) vk_finish();
    rt_free_as();
    u32 cap = tris + tris / 4;
    if (cap < 65536) cap = 65536;
    cap = (cap + 65535) & ~65535u;
    VkAccelerationStructureGeometryKHR gb = rt_geometry(cap), gt = rt_instances();
    VkDeviceSize sb, st, bsz = rt_sizes(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &gb, cap, &sb),
                     tsz = rt_sizes(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, &gt, 1, &st);
    VkPhysicalDeviceAccelerationStructurePropertiesKHR ap = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ap};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &p2);
    VkDeviceSize al = ap.minAccelerationStructureScratchOffsetAlignment ? ap.minAccelerationStructureScratchOffsetAlignment : 256;
    VkDeviceSize ssz = (sb > st ? sb : st) + al;
    const VkBufferUsageFlags store = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
    if (!bsz || !tsz || !rt_buffer(bsz, store, &g_rt.blas_buf, &g_rt.blas_mem, NULL) ||
        !rt_buffer(tsz, store, &g_rt.tlas_buf, &g_rt.tlas_mem, NULL) ||
        !rt_buffer(ssz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &g_rt.scratch, &g_rt.scratch_mem, &g_rt.scratch_addr)) {
        rt_free_as();
        return 0;
    }
    g_rt.scratch_addr = (g_rt.scratch_addr + al - 1) & ~(al - 1);
    g_rt.blas = rt_make_as(g_rt.blas_buf, bsz, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &g_rt.blas_addr);
    g_rt.tlas = rt_make_as(g_rt.tlas_buf, tsz, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, NULL);
    if (!g_rt.blas || !g_rt.tlas) { rt_free_as(); return 0; }
    g_rt.cap = cap;
    LOG("ray-traced AO: acceleration structures for %u triangles (%llu + %llu KB, scratch %llu KB)\n", cap,
        (unsigned long long)(bsz >> 10), (unsigned long long)(tsz >> 10), (unsigned long long)(ssz >> 10));
    return 1;
}
static VkPipeline rt_compute(const u32* words, size_t n, VkPipelineLayout pl) { return ao_compute(words, n, pl); }
static int rt_setup(void) {
    if (g_rt.trace) return 1;
    const VkDescriptorType B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                           I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, A = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    VkDescriptorType t0[3] = {B, B, B}, t1[5] = {S, A, B, I, I}, t2[5] = {S, S, S, I, I}, t3[3] = {S, S, I};
    g_rt.dsl[0] = rt_dsl(t0, 3); g_rt.dsl[1] = rt_dsl(t1, 5); g_rt.dsl[2] = rt_dsl(t2, 5); g_rt.dsl[3] = rt_dsl(t3, 3);
    u32 pcs[4] = {32, 64, 16, 48};
    for (int i = 0; i < 4; i++) {
        if (!g_rt.dsl[i]) return 0;
        VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, pcs[i]};
        VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                         .pSetLayouts = &g_rt.dsl[i], .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
        if (vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_rt.pl[i]) != VK_SUCCESS) return 0;
    }
    VkDescriptorPoolSize sizes[4] = {{B, 7}, {S, 6}, {I, 5}, {A, 1}};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 5, .poolSizeCount = 4, .pPoolSizes = sizes};
    if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_rt.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout lay[5] = {g_rt.dsl[0], g_rt.dsl[0], g_rt.dsl[1], g_rt.dsl[2], g_rt.dsl[3]};
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_rt.pool,
                                      .descriptorSetCount = 5, .pSetLayouts = lay};
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, g_rt.set) != VK_SUCCESS) return 0;
    if (!rt_buffer(XFB_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
                   &g_rt.vb, &g_rt.vb_mem, &g_rt.vb_addr) ||
        !rt_buffer(XFB_MAX * 8, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, &g_rt.tab, &g_rt.tab_mem, NULL) ||
        !rt_buffer(sizeof(VkAccelerationStructureInstanceKHR),
                   VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                   &g_rt.inst, &g_rt.inst_mem, &g_rt.inst_addr))
        return 0;
    g_rt.cvt = rt_compute(g_rtao_cvt_comp, sizeof g_rtao_cvt_comp / 4, g_rt.pl[0]);
    g_rt.up = rt_compute(g_rtao_up_comp, sizeof g_rtao_up_comp / 4, g_rt.pl[2]);
    g_rt.trace = rt_compute(g_rtao_trace_comp, sizeof g_rtao_trace_comp / 4, g_rt.pl[1]);
    g_rt.blur = rt_compute(g_rtao_blur_comp, sizeof g_rtao_blur_comp / 4, g_rt.pl[3]);
    if (!g_rt.cvt || !g_rt.up || !g_rt.trace || !g_rt.blur) return 0;
    const char* e;
    g_rt.step = (e = getenv("SWR_RTAO_STEP")) && atoi(e) == 1 ? 1 : 2;
    g_rt.rays = (e = getenv("SWR_RTAO_RAYS")) && atoi(e) > 0 ? atoi(e) : 4;
    g_rt.radius = (e = getenv("SWR_RTAO_RADIUS")) && atof(e) > 0 ? (float)atof(e) : 60.f;
    g_rt.debug = (e = getenv("SWR_RTAO_DEBUG")) ? atoi(e) : 0;
    if (getenv("SWR_RTAO_TIMING")) {
        VkQueryPoolCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 8};
        if (vkCreateQueryPool(g_vk.dev, &qi, NULL, &g_rt.qp) != VK_SUCCESS) g_rt.qp = VK_NULL_HANDLE;
    }
    LOG("ray-traced AO: %s size, %d rays per pixel, radius %.0f\n", g_rt.step == 1 ? "full" : "half", g_rt.rays, g_rt.radius);
    return 1;
}
static void rt_free_images(void) {
    if (g_rt.tao_v) vkDestroyImageView(g_vk.dev, g_rt.tao_v, NULL);
    if (g_rt.tz_v) vkDestroyImageView(g_vk.dev, g_rt.tz_v, NULL);
    if (g_rt.tbl_v) vkDestroyImageView(g_vk.dev, g_rt.tbl_v, NULL);
    if (g_rt.tao) vmaDestroyImage(g_vk.vma, g_rt.tao, g_rt.tao_mem);
    if (g_rt.tbl) vmaDestroyImage(g_vk.vma, g_rt.tbl, g_rt.tbl_mem);
    if (g_rt.tz) vmaDestroyImage(g_vk.vma, g_rt.tz, g_rt.tz_mem);
    g_rt.tao_v = g_rt.tz_v = g_rt.tbl_v = VK_NULL_HANDLE;
    g_rt.tao = g_rt.tz = g_rt.tbl = VK_NULL_HANDLE;
    g_rt.ready = 0;
}
/* before the frame's command buffer is taken (each may wait for the GPU): pipelines, images, sizes, descriptor sets */
static int rt_prepare(u32 w, u32 h) {
    u32 c = g_mv.cur;
    if (!g_mv.camok[c] || !g_mv.nrec[c] || !g_mv.buf[0] || !g_mv.buf[1]) return 0;
    if (!rt_setup()) { rt_fail("setup"); return 0; }
    if (!rt_size_for(g_mv.used[c] / 48)) { mem_fail(3, &g_rt.failed, "ray-traced AO", "the acceleration structures (XeGTAO instead)", w, h); return 0; }
    u32 tw = (w + g_rt.step - 1) / g_rt.step, th = (h + g_rt.step - 1) / g_rt.step;
    if (!g_rt.tao || g_rt.w != w || g_rt.h != h) {
        if (g_rt.tao) vk_finish();
        rt_free_images();
        if (!ao_image(tw, th, 1, &g_rt.tao, &g_rt.tao_mem) || !ao_image(tw, th, 1, &g_rt.tbl, &g_rt.tbl_mem) ||
            !ao_image_f(tw, th, 1, VK_FORMAT_R32G32B32A32_SFLOAT, &g_rt.tz, &g_rt.tz_mem)) { rt_free_images(); mem_fail(3, &g_rt.failed, "ray-traced AO", "its images (XeGTAO instead)", w, h); return 0; }
        g_rt.tao_v = ao_view(g_rt.tao, 0, 1);
        g_rt.tz_v = ao_view_f(g_rt.tz, 0, 1, VK_FORMAT_R32G32B32A32_SFLOAT);
        g_rt.tbl_v = ao_view(g_rt.tbl, 0, 1);
        g_rt.w = w; g_rt.h = h; g_rt.tw = tw; g_rt.th = th;
        g_rt.key_vz = VK_NULL_HANDLE;
    }
    if (g_rt.key_src != g_mv.buf[0] || g_rt.key_vz != g_aov.vz_all || g_rt.key_ao != g_aov.ao_v || g_rt.key_tlas != g_rt.tlas) {
        vk_finish(); /* the sets may be in use by a frame in flight */
        VkDescriptorBufferInfo bs[2] = {{g_mv.buf[0], 0, XFB_BYTES}, {g_mv.buf[1], 0, XFB_BYTES}};
        VkDescriptorBufferInfo bv = {g_rt.vb, 0, XFB_BYTES}, bt = {g_rt.tab, 0, XFB_MAX * 8};
        VkDescriptorImageInfo iz = {g_aov.samp, g_aov.vz_all, VK_IMAGE_LAYOUT_GENERAL}, ita = {VK_NULL_HANDLE, g_rt.tao_v, VK_IMAGE_LAYOUT_GENERAL},
                              itz = {VK_NULL_HANDLE, g_rt.tz_v, VK_IMAGE_LAYOUT_GENERAL}, sta = {g_aov.samp, g_rt.tao_v, VK_IMAGE_LAYOUT_GENERAL},
                              stz = {g_aov.samp, g_rt.tz_v, VK_IMAGE_LAYOUT_GENERAL}, oao = {VK_NULL_HANDLE, g_aov.ao_v, VK_IMAGE_LAYOUT_GENERAL},
                              oed = {VK_NULL_HANDLE, g_aov.ed_v, VK_IMAGE_LAYOUT_GENERAL},
                              itb = {VK_NULL_HANDLE, g_rt.tbl_v, VK_IMAGE_LAYOUT_GENERAL}, stb = {g_aov.samp, g_rt.tbl_v, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSetAccelerationStructureKHR wa = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
                                                           .accelerationStructureCount = 1, .pAccelerationStructures = &g_rt.tlas};
        const VkDescriptorType B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, S = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                               I = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
#define WB(s, b, t, info) {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_rt.set[s], .dstBinding = b, .descriptorCount = 1, .descriptorType = t, .pBufferInfo = info}
#define WI(s, b, t, info) {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_rt.set[s], .dstBinding = b, .descriptorCount = 1, .descriptorType = t, .pImageInfo = info}
        VkWriteDescriptorSet wr[] = {
            WB(0, 0, B, &bs[0]), WB(0, 1, B, &bv), WB(0, 2, B, &bt),
            WB(1, 0, B, &bs[1]), WB(1, 1, B, &bv), WB(1, 2, B, &bt),
            WI(2, 0, S, &iz),
            {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .pNext = &wa, .dstSet = g_rt.set[2], .dstBinding = 1, .descriptorCount = 1,
             .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR},
            WB(2, 2, B, &bv), WI(2, 3, I, &ita), WI(2, 4, I, &itz),
            WI(3, 0, S, &iz), WI(3, 1, S, &stb), WI(3, 2, S, &stz), WI(3, 3, I, &oao), WI(3, 4, I, &oed),
            WI(4, 0, S, &sta), WI(4, 1, S, &stz), WI(4, 2, I, &itb)};
#undef WB
#undef WI
        vkUpdateDescriptorSets(g_vk.dev, sizeof wr / sizeof *wr, wr, 0, NULL);
        g_rt.key_src = g_mv.buf[0]; g_rt.key_vz = g_aov.vz_all; g_rt.key_ao = g_aov.ao_v; g_rt.key_tlas = g_rt.tlas;
    }
    return 1;
}
static void rt_mem_barrier(VkCommandBuffer cb, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = ss, .srcAccessMask = sa, .dstStageMask = ds, .dstAccessMask = da};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}
/* the AO term and edges into g_aov.ao / ed (what ao_main.comp writes), after the view depth MIPs; 0 = not this frame */
static int rt_record(VkCommandBuffer cb, u32 w, u32 h) {
    u32 c = g_mv.cur, n = g_mv.used[c] / 16 / 3 * 3, tris = n / 3, ne = 0;
    static u32 tab[XFB_MAX * 2];
    const XfbRec* first = NULL;
    u32 draws = 0, other = 0;
    for (u32 i = 0; i < g_mv.nrec[c] && ne < XFB_MAX; i++) {
        const XfbRec* r = &g_mv.rec[c][i];
        tab[ne * 2] = r->off / 16;
        tab[ne * 2 + 1] = (u32)r->rt;
        ne++;
        if (r->rt) { draws++; if (!first) first = r; } else other++;
    }
    if (!first || tris > g_rt.cap) return 0;
    const float* cam = g_mv.cam[c];
    if (!g_rt.ready) { /* first use: the trace-size images to GENERAL */
        VkImage im[3] = {g_rt.tao, g_rt.tz, g_rt.tbl};
        for (int i = 0; i < 3; i++)
            vk_barrier(cb, im[i], VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                       VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL);
        g_rt.ready = 1;
    }
    if (g_rt.qp) {
        vkCmdResetQueryPool(cb, g_rt.qp, (g_rt.qframe & 3) * 2, 2);
        vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT, g_rt.qp, (g_rt.qframe & 3) * 2);
    }
    /* 1: the draw table and the instance (transfer), after last frame's readers of the buffers */
    VkAccelerationStructureInstanceKHR in = {.transform = {.matrix = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}}, .mask = 0xFF,
                                             .flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR |
                                                      VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR,
                                             .accelerationStructureReference = g_rt.blas_addr};
    rt_mem_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0,
                   VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vkCmdUpdateBuffer(cb, g_rt.tab, 0, ne * 8, tab);
    vkCmdUpdateBuffer(cb, g_rt.inst, 0, sizeof in, &in);
    /* 2: camera-space vertices from this frame's captures */
    rt_mem_barrier(cb, VK_PIPELINE_STAGE_2_TRANSFORM_FEEDBACK_BIT_EXT | VK_PIPELINE_STAGE_2_TRANSFER_BIT |
                           VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_TRANSFORM_FEEDBACK_WRITE_BIT_EXT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    u32 pc0[8];
    float ip00 = 1.f / cam[0], ip11 = 1.f / cam[5], zero = 0.f;
    memcpy(&pc0[0], &ip00, 4); memcpy(&pc0[1], &ip11, 4); memcpy(&pc0[2], &zero, 4); memcpy(&pc0[3], &zero, 4);
    pc0[4] = n; pc0[5] = ne; pc0[6] = pc0[7] = 0;
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.cvt);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.pl[0], 0, 1, &g_rt.set[c], 0, NULL);
    vkCmdPushConstants(cb, g_rt.pl[0], VK_SHADER_STAGE_COMPUTE_BIT, 0, 32, pc0);
    vk_ck_named(cb, "ray-traced AO: camera-space vertices (vertices, draws, draws with the frame's camera)", n, ne, draws);
    if (n) vkCmdDispatch(cb, (n + 63) / 64, 1, 1);
    /* 3: the bottom level from them, then the top level over it */
    rt_mem_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                   VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                   VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                   VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
    VkAccelerationStructureGeometryKHR gb = rt_geometry(tris), gt = rt_instances();
    VkAccelerationStructureBuildGeometryInfoKHR bb = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                                                      .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                                      .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR,
                                                      .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR, .dstAccelerationStructure = g_rt.blas,
                                                      .geometryCount = 1, .pGeometries = &gb, .scratchData.deviceAddress = g_rt.scratch_addr};
    VkAccelerationStructureBuildRangeInfoKHR rb = {.primitiveCount = tris}, rt1 = {.primitiveCount = 1};
    const VkAccelerationStructureBuildRangeInfoKHR* prb = &rb;
    const VkAccelerationStructureBuildRangeInfoKHR* prt = &rt1;
    vk_ck_named(cb, "ray-traced AO: bottom level build (triangles, room for)", tris, g_rt.cap, 0);
    vkCmdBuildAccelerationStructuresKHR(cb, 1, &bb, &prb);
    rt_mem_barrier(cb, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                   VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                   VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR);
    VkAccelerationStructureBuildGeometryInfoKHR bt = bb;
    bt.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    bt.dstAccelerationStructure = g_rt.tlas;
    bt.pGeometries = &gt;
    vk_ck_named(cb, "ray-traced AO: top level build", 1, 0, 0);
    vkCmdBuildAccelerationStructuresKHR(cb, 1, &bt, &prt);
    rt_mem_barrier(cb, VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_2_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                   VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    /* 4: the rays, at the trace size */
    float pt[16] = {first->vp.x, first->vp.y, first->vp.width, first->vp.height, ip00, ip11, g_rt.radius, (float)g_rt.rays,
                    (float)w, (float)h, (float)g_rt.step, (float)g_rt.debug, 0, 0, 0, 0};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.trace);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.pl[1], 0, 1, &g_rt.set[2], 0, NULL);
    vkCmdPushConstants(cb, g_rt.pl[1], VK_SHADER_STAGE_COMPUTE_BIT, 0, 64, pt);
    vk_ck_named(cb, "ray-traced AO: rays (width, height, rays per pixel)", g_rt.tw, g_rt.th, (u32)g_rt.rays);
    vkCmdDispatch(cb, (g_rt.tw + 7) / 8, (g_rt.th + 7) / 8, 1);
    rt_mem_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    /* 5: filtered over one whole set of directions */
    float pb[12] = {pt[0], pt[1], pt[2], pt[3], pt[4], pt[5], pt[6], pt[7], pt[8], pt[9], pt[10], 1};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.blur);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.pl[3], 0, 1, &g_rt.set[4], 0, NULL);
    vkCmdPushConstants(cb, g_rt.pl[3], VK_SHADER_STAGE_COMPUTE_BIT, 0, 48, pb);
    vk_ck_named(cb, "ray-traced AO: filter (width, height)", g_rt.tw, g_rt.th, 0);
    vkCmdDispatch(cb, (g_rt.tw + 7) / 8, (g_rt.th + 7) / 8, 1);
    rt_mem_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                   VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    /* 6: to full size along depth, with the depth edges */
    float pu[4] = {(float)w, (float)h, (float)g_rt.step, 0};
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.up);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_rt.pl[2], 0, 1, &g_rt.set[3], 0, NULL);
    vkCmdPushConstants(cb, g_rt.pl[2], VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pu);
    vk_ck_named(cb, "ray-traced AO: to full size (width, height)", w, h, 0);
    vkCmdDispatch(cb, (w + 7) / 8, (h + 7) / 8, 1);
    if (g_rt.qp) vkCmdWriteTimestamp2(cb, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, g_rt.qp, (g_rt.qframe & 3) * 2 + 1);
    g_rt.qframe++;
    g_rt.frames++;
    g_rt.tris += tris; g_rt.draws += draws; g_rt.other += other;
    if (g_rt.frames == 1 || g_rt.frames % 3600 == 0) {
        LOG("ray-traced AO: %u frames, this one %u triangles from %u draws (%u with another camera left out), average %u triangles\n",
            g_rt.frames, tris, draws, other, g_rt.tris / (g_rt.frames == 1 ? 1 : 3600));
        g_rt.tris = g_rt.draws = g_rt.other = 0;
    }
    return 1;
}
/* SWR_RTAO_TIMING=1: GPU time of the AO work (ray tracing from the table upload to the full-size term), read 3 frames later */
static void rt_timing(void) {
    if (!g_rt.qp) return;
    if (g_rt.qframe >= 3) {
        u64 ts[2];
        if (vkGetQueryPoolResults(g_vk.dev, g_rt.qp, ((g_rt.qframe - 3) & 3) * 2, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
            ts[1] > ts[0]) {
            g_rt.qms += (double)(ts[1] - ts[0]) * g_vk.props.limits.timestampPeriod * 1e-6;
            if (++g_rt.qn == 600) { LOG("ray-traced AO: GPU %.3f ms per frame (600 frames)\n", g_rt.qms / 600); g_rt.qms = 0; g_rt.qn = 0; }
        }
    }
}

static void image_general(VkCommandBuffer cb, VkImage im, u32 levels) { /* a new image's first use */
    VkImageMemoryBarrier2 ib = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                .image = im, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1}};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &ib};
    vkCmdPipelineBarrier2(cb, &di);
}
static void ao_images_general(VkCommandBuffer cb) {
    if (g_aov.ready) return;
    VkImage im[5] = {g_aov.vz, g_aov.ao, g_aov.ed, g_aov.fin, g_aov.mid};
    for (int i = 0; i < 5; i++) if (im[i]) image_general(cb, im[i], i ? 1 : 5);
    g_aov.ready = 1;
}
/* view depth MIPs from the scene depth: AO's first pass, SSGI's too; once a frame */
static void ao_depth_pass(VkCommandBuffer cb, Surf* z, u32 w, u32 h, VkDescriptorSet set) {
    float A = g_vproj.a, B = g_vproj.b, mul, add;
    if (g_vproj.clip) { mul = -B; add = -A; } else { mul = -0.5f * B; add = 0.5f * (1.f - A); }
    float dep[4] = {mul, add, 30.f, 0};
    vk_surf_use(cb, z, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    ao_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT); /* last frame's AO reads before this frame's writes */
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aov.pre);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aov.pl[0], 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, g_aov.pl[0], VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, dep);
    vk_ck_named(cb, "AO: view depth (width, height)", w, h, 0);
    vkCmdDispatch(cb, (w + 15) / 16, (h + 15) / 16, 1);
    ao_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    g_ao_depth_done = 1;
}

static void evaluate_ao(Surf* t, Surf* z) {
    u32 w = t->sw, h = t->sh;
    if (!g_vproj.ok) return;
    if (!ao_setup()) { g_ao_failed = 1; LOG("ao (vulkan): setup failed: AO off\n"); return; }
    u32 lv = ao_level(w, h, rt_active()), aw = (w + lv) >> lv, ah = (h + lv) >> lv;
    if (!ao_apply_pipeline(t->f.vk)) { g_ao_failed = 1; LOG("ao (vulkan): pipeline failed: AO off\n"); return; }
    if (!ao_images(w, h, lv, 1)) return mem_fail(2, &g_ao_failed, "ao (vulkan)", "its images", w, h);
    VkImageView zv = depth_view(z);
    if (!zv) return;
    static int dn = -1;
    if (dn < 0) dn = getenv("SWR_AO_DEPTH_NORMALS") != NULL; /* tests: the old normals from depth */
    Surf* ns = g_ao_nrm && !dn ? vk_rt_find(g_ao_nrm) : NULL;
    if (ns && (ns->sw != w || ns->sh != h)) ns = NULL;
    VkImageView nv = ns ? ns->att : VK_NULL_HANDLE;
    { static int said = -1; if (said != (nv != 0)) { said = nv != 0; LOG("ao (vulkan): normals from %s\n", nv ? "the G-buffer" : "the depth"); } }
    /* the game fogs the ambient light in its G-buffer shaders (two layers, lerps toward fog colours) and keeps the amounts
       in the albedo (rt0) and normal (rt2) targets' alpha: AO leaves the fog alone (ao_apply.frag).
       SWR_AO_NO_FOG=1 (tests): on the whole ambient light, as before */
    static int nofog = -1;
    if (nofog < 0) nofog = getenv("SWR_AO_NO_FOG") != NULL;
    Surf* as = nv && g_ao_alb ? vk_rt_find(g_ao_alb) : NULL;
    if (as && (as->sw != w || as->sh != h)) as = NULL;
    VkImageView av = as ? as->att : VK_NULL_HANDLE;
    if (g_aov.key_z != zv || g_aov.key_t != t->att || g_aov.key_n != nv || g_aov.key_a != av || !g_aov.ready) {
        vk_finish(); ao_sets(zv, t->att, nv, av); g_aov.key_z = zv; g_aov.key_t = t->att; g_aov.key_n = nv; g_aov.key_a = av;
    }
    int fog = av && g_ao_fog_ok && !nofog;
    { static int said = -1; if (said != fog) { said = fog; LOG("ao (vulkan): %s\n", fog ? "behind the game's fog" : "the game's fog is not known: AO on all of the ambient light"); } }
    int rt = rt_active() && rt_prepare(w, h); /* SWR: ray-traced AO term (may wait for the GPU: before vk_cmd) */
    if (rt) rt_timing(); /* SWR_RTAO_TIMING: the AO work's GPU time, from 3 frames ago */
    VkCommandBuffer cb = vk_cmd();
    ao_images_general(cb);
    float tx = 1.f / g_vproj.p00, ty = 1.f / g_vproj.p11, radius = 30.f; /* game units (~cm): contact shadows, not a broad haze */
    /* slices x steps per slice: 3 x 3, integrated GPU 2 x 2 (XeGTAO medium); SWR_AO_SLICES / SWR_AO_STEPS = 1..8 (tests) */
    static int asl = -1, ast;
    if (asl < 0) {
        const char *e = getenv("SWR_AO_SLICES"), *f = getenv("SWR_AO_STEPS");
        int dn = vk_low_gpu() ? 2 : 3;
        asl = e ? atoi(e) : dn; ast = f ? atoi(f) : dn;
        if (asl < 1 || asl > 8) asl = dn;
        if (ast < 1 || ast > 8) ast = dn;
        LOG("ao (vulkan): %d slices x %d steps\n", asl, ast);
    }
    float mp[16] = {(float)aw, (float)ah, 1.f / (float)aw, 1.f / (float)ah, tx * 2.f, ty * -2.f, -tx, ty, radius, (float)asl, (float)ast, nv ? 1.f : 0.f,
                    (float)lv, 0, 0, 0};
    float ap[20] = {(float)ao_strength() / 100.f, (float)lv, (float)fog, 0};
    memcpy(ap + 12, g_ao_fog[0], 12);
    memcpy(ap + 16, g_ao_fog[1], 12);
    ao_plane(ap);
    ao_depth_pass(cb, z, w, h, g_aov.set[0]); /* 1: view depth MIPs from the scene depth */
    /* 2: AO term and edges (SWR: ray-traced when on and this frame has its captures, else XeGTAO's screen-space term) */
    if (!rt || !rt_record(cb, w, h)) {
        if (ns) vk_surf_use(cb, ns, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aov.mainp);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aov.pl[1], 0, 1, &g_aov.set[1], 0, NULL);
        vkCmdPushConstants(cb, g_aov.pl[1], VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64, mp);
        vk_ck_named(cb, "AO: XeGTAO (width, height)", aw, ah, 0);
        vkCmdDispatch(cb, (aw + 7) / 8, (ah + 7) / 8, 1);
    }
    ao_barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    /* 3: denoise, two edge-aware passes (ao -> mid -> fin; XeGTAO's medium setting): the noise is the same every frame */
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aov.den);
    for (int pass = 0; pass < 2; pass++) {
        float dv[4] = {(float)aw, (float)ah, pass ? 1.f : 0.f, 0.f}; /* z: the last pass */
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_aov.pl[2], 0, 1, &g_aov.set[pass ? 4 : 2], 0, NULL);
        vkCmdPushConstants(cb, g_aov.pl[2], VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, dv);
        vk_ck_named(cb, "AO: denoise (width, height, pass)", aw, ah, (u32)pass);
        vkCmdDispatch(cb, (aw + 7) / 8, (ah + 7) / 8, 1);
        ao_barrier(cb, pass ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT : VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
    }
    /* 4: scene colour *= AO */
    if (fog) { /* the fog amounts, read by the apply pass */
        vk_surf_use(cb, as, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
        vk_surf_use(cb, ns, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t->att,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_aov.app);
    vk_set_vi(cb, NULL);
    VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_aov.pl[3], 0, 1, &g_aov.set[3], 0, NULL);
    vkCmdPushConstants(cb, g_aov.pl[3], VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 80, ap);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    t->wgen++;
    vk_rt_drawn(t);
    vk_render_forget_state();
}

#include "../../../../../ssgi/ssgi_vk.inc"
#include "../../../../../ssr/ssr_vk.inc"

/* AO on the ambient light (as the OpenGL renderer, gpu_gl.c ao_point): Dread's G-buffer pass accumulates the ambient /
   probe light in a full-size HDR target that the lighting pass then reads; AO multiplies that target before the read,
   so direct light, light shafts and effects are not darkened. SWR_AO_POINT=scene = after the effects (old) */
static int ao_at_scene(void) { static int v = -1; if (v < 0) v = getenv("SWR_AO_POINT") && strcmp(getenv("SWR_AO_POINT"), "ambient") != 0; return v; }

/* SWR: [Display] room_blackout (runtime/roomfade.c): the scene fades to black past the room's edges, for pictures wider
   or taller than 16:9. One blended draw per strip outside the middle 16:9 part; its numbers in a small mapped ring */
#include "nx/gpu/vk/room_fade_spv.h"
#include "../../../../../roomfade.h"
#define RF_SLOTS 16
#define RF_STEP 512
static struct { VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkDescriptorPool pool; VkDescriptorSet set; VkBuffer buf; VmaAllocation mem;
                u8* map; VkPipeline pipe; VkFormat fmt; u32 slot; int failed; } g_rf;
static int dl_rf(void) { return !g_rf.failed && roomfade_on(); }
static int rf_setup(void) {
    if (g_rf.map) return 1;
    VkDescriptorSetLayoutBinding b = {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &g_rf.dsl) != VK_SUCCESS) return 0;
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_rf.dsl};
    if (vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_rf.pl) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_rf.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_rf.pool, .descriptorSetCount = 1, .pSetLayouts = &g_rf.dsl};
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, &g_rf.set) != VK_SUCCESS) return 0;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = RF_SLOTS * RF_STEP, .usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT};
    VmaAllocationCreateInfo ma = {.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT,
                                  .usage = VMA_MEMORY_USAGE_AUTO, .requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT};
    VmaAllocationInfo info = {0};
    if (vmaCreateBuffer(g_vk.vma, &bi, &ma, &g_rf.buf, &g_rf.mem, &info) != VK_SUCCESS || !info.pMappedData) return 0;
    VkDescriptorBufferInfo d = {g_rf.buf, 0, RF_VECS * 16};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_rf.set, .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, .pBufferInfo = &d};
    vkUpdateDescriptorSets(g_vk.dev, 1, &wr, 0, NULL);
    g_rf.map = info.pMappedData;
    LOG("room fade (vulkan): on\n");
    return 1;
}
static void evaluate_rf(Surf* t, u32 w, u32 h) { /* w, h: the picture (the target can be wider) */
    RoomFadeU u;
    u32 c = g_mv.cur;
    if (!roomfade_eval(g_mv.camok[c] ? g_mv.cam[c] : NULL, w, h, &u)) return;
    if (!rf_setup()) { g_rf.failed = 1; LOG("room fade (vulkan): setup failed: off\n"); return; }
    if (!g_rf.pipe || g_rf.fmt != t->f.vk) {
        if (g_rf.pipe) { vk_finish(); vkDestroyPipeline(g_vk.dev, g_rf.pipe, NULL); }
        g_rf.pipe = mul_pipeline(t->f.vk, g_room_fade_frag, sizeof g_room_fade_frag / 4, g_rf.pl, 1);
        g_rf.fmt = t->f.vk;
        if (!g_rf.pipe) { g_rf.failed = 1; LOG("room fade (vulkan): pipeline failed: off\n"); return; }
    }
    u32 off = (g_rf.slot++ % RF_SLOTS) * RF_STEP;
    memcpy(g_rf.map + off, u.v, sizeof u.v);
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t->att,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {t->sw, t->sh}}, .layerCount = 1,
                          .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rf.pipe);
    vk_set_vi(cb, NULL);
    VkViewport v = {0, 0, (float)t->sw, (float)t->sh, 0, 1};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rf.pl, 0, 1, &g_rf.set, 1, &off);
    for (int i = 0; i < 2; i++) {
        VkRect2D sc = {{u.rect[i][0], u.rect[i][1]}, {(u32)u.rect[i][2], (u32)u.rect[i][3]}};
        vkCmdSetScissor(cb, 0, 1, &sc);
        vkCmdDraw(cb, 3, 1, 0, 0);
    }
    vkCmdEndRendering(cb);
    t->wgen++;
    vk_rt_drawn(t);
    vk_render_forget_state();
}

/* FSR 3 on the scene target: the scene, its depth and the frame's motion vectors at the render size; the result goes into the
   target's full-size image, which it has from here to the next frame (vk_rt_lo) */
static void fsr3_fail(const char* what) {
    g_f3_failed = 1;
    LOG("vulkan: FSR 3: %s: off (the picture is upscaled with FSR 1)\n", what);
}
static void evaluate_fsr3(Surf* t, Surf* z) {
    extern float swr_fsr_sharp(void); /* gpu_gl.c */
    u32 w = t->sw, h = t->sh, ow = t->lo ? (u32)((float)t->w * g_vk_scale + 0.5f) : w, oh = t->lo ? (u32)((float)t->h * g_vk_scale + 0.5f) : h;
    if (!g_mv.on && per_draw_mv()) return fsr3_fail("no motion vectors (transform feedback)");
    if (!ensure_images(w, h, 0, 0)) return fsr3_fail("no memory for the motion vectors");
    if (!vk_fsr3_prepare(w, h, ow, oh, t->f.vk)) return fsr3_fail("this graphics card can't run it");
    VkImageView zv = depth_view(z);
    if (!zv) return fsr3_fail("no depth view");
    cam_prepare(z); /* before the command buffer: it may vk_finish */
    VkCommandBuffer cb = vk_cmd();
    int have_mv = mv_for_fragment(cb, z, w, h);
    vk_barrier(cb, g_dl.mv, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
               VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    vk_surf_use(cb, z, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_READ_BIT);
    Fsr3In in = {.color = t->att, .depth = zv, .mv = g_dl.mv_view, .p00 = 2.4142f, .p11 = 4.2919f, .znear = 100.0f, .zfar = 100100.0f,
                 .sharp = swr_fsr_sharp(), .reset = g_dl.reset};
    if (g_mv.jit_used) {
        static float sgn = -9; /* SWR_FSR3_JSIGN=-1 (tests): the other sign, to check this one by how sharp still pictures are */
        if (sgn < -8) sgn = getenv("SWR_FSR3_JSIGN") ? (float)atof(getenv("SWR_FSR3_JSIGN")) : 1.0f;
        in.jitter[0] = g_mv.jx * sgn;
        in.jitter[1] = g_mv.jy * sgn;
    }
    if (g_mv.camok[g_mv.cur]) { /* the frame's own camera */
        const float* m = g_mv.cam[g_mv.cur];
        float n = g_mv.camclip[g_mv.cur] ? m[11] / m[10] : m[11] / (m[10] - 1.0f), f = m[10] < -1.0000001f ? m[11] / (m[10] + 1.0f) : 0.0f;
        if (n > 0.0f && f > n) {
            in.p00 = m[0];
            in.p11 = m[5];
            in.znear = n;
            in.zfar = f;
        }
    }
    VkFormat of;
    VkImage out = vk_fsr3_run(cb, &in, &of);
    vk_render_forget_state(); /* also when one of the next steps gives up */
    if (!out) return fsr3_fail("its passes can't be recorded");
    g_dl.reset = 0;
    if (t->lo && !vk_rt_lo(t, 0, 0)) return fsr3_fail("no memory for the full-size scene");
    cb = vk_cmd();
    vk_barrier(cb, out, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
               VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    if (of == t->f.vk && t->sw == ow && t->sh == oh) {
        VkImageCopy cp = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {ow, oh, 1}};
        vkCmdCopyImage(cb, out, VK_IMAGE_LAYOUT_GENERAL, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    } else {
        VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(i32)ow, (i32)oh, 1}},
                         .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(i32)t->sw, (i32)t->sh, 1}}};
        vkCmdBlitImage(cb, out, VK_IMAGE_LAYOUT_GENERAL, t->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    }
    t->wgen++;
    vk_rt_drawn(t);
    vk_render_forget_state();
    g_f3_done = 1;
    static int mv_frames;
    mv_frames += have_mv != 0;
    if (++g_dl.evals == 1 || g_dl.evals % 600 == 0)
        LOG("vulkan: FSR 3: %d frames (scene %llx %ux%u to %ux%u, sharpening %.2f); motion vectors in %d of them, %u draws captured, camera %.3f %.3f near %.0f far %.0f, "
            "jitter over %u frames, %d target switches, %d held\n",
            g_dl.evals, (unsigned long long)t->gva, w, h, ow, oh, in.sharp, mv_frames, g_mv.nrec[g_mv.cur], in.p00, in.p11, in.znear, in.zfar,
            vk_fsr3_phases(1.0f / g_vk_lo), g_dl.switches, g_mv.misses);
}

/* SWR: the pipelines of the features that are on (TAA, FSR, ambient occlusion, ray-traced AO, the room fade, smooth
   bloom, the in-game menu), made on a thread of their own from the first shown frame on. At their first use, in the first
   gameplay frame, they took 0.15-0.35 s with an empty driver cache. Everything they touch belongs to that thread until
   vk_feature_wait, which each user calls first. Dread's scene is R11G11B10F with S8Z24 depth; another format would
   make its pipeline at first use, as before */
void vk_feature_prepare(void);
void vk_feature_wait(void);
void vk_up_prepare(VkFormat f);             /* hdr.c */
void vk_fsr_setup(void);                    /* fsr.c */
int vk_ov_prepare(void);                    /* ui.c: its layouts, on the caller's thread */
void vk_ov_prepare_pipe(VkFormat f, int hdr);
extern int g_vk_sc_hdr;                     /* hdr.c: the swapchain is an HDR one */
void plat_diag_role(const char*);
static struct { PMutex lock; PCond over; int started, busy, waited, menu, hdr; VkFormat sc; } g_feat = {.lock = PMUTEX_INIT};
static void feature_make(void) {
    VkFormat hdr = vk_rt_format(DL_FMT_R11G11B10F).vk;
    if (dl_ao()) {
        if (!ao_setup() || !ao_apply_pipeline(hdr)) { g_ao_failed = 1; LOG("ao (vulkan): setup failed: AO off\n"); }
        else if (rt_active() && !rt_setup()) rt_fail("setup");
    }
    if (dl_gi() && (!gi_setup() || !gi_apply_pipeline(hdr))) { g_gi_failed = 1; LOG("ssgi (vulkan): setup failed: off\n"); }
    if (dl_sr() && (!sr_setup() || !sr_apply_pipeline(hdr))) { g_sr_failed = 1; LOG("rough_ssr (vulkan): setup failed: off\n"); }
    if (dl_taa()) {
        if (!taa_layout()) taa_fail("layout");
        else if (!taa_pipeline(hdr)) taa_fail("pipeline");
    }
    if (dl_aa()) { if (per_draw_mv()) (void)mv_pipeline(vk_zt_format(0x14).vk); if (!cam_off()) (void)cam_setup(); }
    if (dl_rf()) {
        if (rf_setup()) { g_rf.pipe = mul_pipeline(hdr, g_room_fade_frag, sizeof g_room_fade_frag / 4, g_rf.pl, 1); g_rf.fmt = hdr; }
        else { g_rf.failed = 1; LOG("room fade (vulkan): setup failed: off\n"); }
    }
    if (vk_fsr3_wanted()) (void)vk_fsr3_setup(); /* what fails is reported at its first use */
    if (g_vk_lo < 1.0f) vk_fsr_setup();
    if (g_vk_bloom_hq == 1) vk_up_prepare(hdr);
    if (g_feat.menu) vk_ov_prepare_pipe(g_feat.sc, g_feat.hdr);
}
static void feature_thread(void* arg) {
    (void)arg;
    plat_diag_role("vk-features");
    u64 t0 = plat_ns();
    feature_make();
    LOG("vulkan: the enabled features' pipelines made in %.0f ms, in the background\n", (double)(plat_ns() - t0) / 1e6);
    pm_lock(&g_feat.lock);
    g_feat.busy = 0;
    pc_broadcast(&g_feat.over);
    pm_unlock(&g_feat.lock);
}
void vk_feature_prepare(void) {
    if (g_feat.started) return;
    g_feat.started = 1;
    if (getenv("SWR_VK_NO_FEATURE_PREPARE")) return; /* tests: at first use, as before */
    g_feat.menu = vk_ov_prepare();
    g_feat.sc = g_vk.sc_format;
    g_feat.hdr = g_vk_sc_hdr != 0;
    pc_init(&g_feat.over);
    g_feat.busy = 1;
    if (plat_thread(feature_thread, NULL, (size_t)8 << 20)) g_feat.busy = 0; /* no thread: at first use */
}
/* on the GPU thread, before anything feature_make makes is used */
void vk_feature_wait(void) {
    if (!g_feat.started || g_feat.waited) return;
    u64 t0 = plat_ns();
    pm_lock(&g_feat.lock);
    int late = g_feat.busy;
    while (g_feat.busy) pc_wait(&g_feat.over, &g_feat.lock, -1);
    pm_unlock(&g_feat.lock);
    g_feat.waited = 1;
    if (late) LOG("vulkan: waited %.0f ms for the enabled features' pipelines\n", (double)(plat_ns() - t0) / 1e6);
}

static void evaluate(Surf* t, Surf* z, u32 vis_w, u32 vis_h) {
    vk_feature_wait();
    vk_render_end();
    u32 sw = t->sw, sh = t->sh;
    if (dl_reshade()) reshade_depth(z, vis_w, vis_h); /* the picture's part: ReShade stretches it over the picture */
    if (dl_ao() && !g_aamb.done) { vk_gpuprof_span(vk_cmd(), GP_AO, 0); evaluate_ao(t, z); vk_gpuprof_span(vk_cmd(), GP_AO, 1); } /* before TAA: its noise is resolved over frames */
    if (dl_gi()) { vk_gpuprof_span(vk_cmd(), GP_GI_CAPTURE, 0); gi_capture(t); vk_gpuprof_span(vk_cmd(), GP_GI_CAPTURE, 1); }
    if (dl_sr()) { vk_gpuprof_span(vk_cmd(), GP_SR_CAPTURE, 0); sr_capture(t); vk_gpuprof_span(vk_cmd(), GP_SR_CAPTURE, 1); }
    if (vk_fsr3_wanted()) evaluate_fsr3(t, z);
    else
#ifndef SWR_NO_NGX
    if (dl_dlss()) evaluate_dlss(t, z);
    else
#endif
    if (dl_taa()) { vk_gpuprof_span(vk_cmd(), GP_TAA, 0); evaluate_taa(t, z); vk_gpuprof_span(vk_cmd(), GP_TAA, 1); }
    if (dl_rf()) evaluate_rf(t, (u32)((u64)vis_w * t->sw / sw), (u32)((u64)vis_h * t->sh / sh)); /* FSR 3 and DLSS made the target larger */
    g_dl.evaluated = 1;
}

/* texture.c, before a texture over a render target takes its pixels */
int vk_dlss_before_read(Surf* t);
int vk_dlss_before_read(Surf* t) {
    if (!dl_active()) return 0;
    u64 gva = t->gva;
    Surf* r = vk_rt_find(gva);
    if (!r) return 0;
    /* a picture width that is no multiple of 16 (picture shape Window) is read through a copy of the target's visible
       part (texture.c rt_crop), taken before the passes below change the target: 1 = the caller takes it again */
    int crop = t != r && t->is_rt;
    u32 wgen = r->wgen;
    if (full_hdr(r)) mem_retry(r->sw, r->sh); /* SWR */
    if (g_dl.chosen && !g_dl.done) g_mv.reads_rt = 1;
    if (full_hdr(r) && g_dl.nreads < 16) {
        int dup = 0;
        for (int i = 0; i < g_dl.nreads; i++) dup |= g_dl.reads[i] == gva;
        if (!dup) g_dl.reads[g_dl.nreads++] = gva;
    }
    int ao = dl_ao() && !ao_at_scene();
    if ((ao || dl_gi() || dl_sr()) && !g_aamb.seen && full_hdr(r) && written_now(gva) && g_dl.chosen && gva != g_dl.chosen) {
        g_aamb.seen = 1; /* the frame's first read of a full-size HDR target drawn this frame: the ambient light */
        Surf* z = g_dl.chosen_z ? vk_rt_find(g_dl.chosen_z) : NULL;
        if (z && z->f.depth && r->sw == z->sw && r->sh == z->sh) {
            vk_feature_wait();
            vk_render_end();
            if (dl_sr()) { vk_gpuprof_span(vk_cmd(), GP_SR, 0); evaluate_sr(r, z); vk_gpuprof_span(vk_cmd(), GP_SR, 1); } /* first: AO darkens it, SSGI adds to it */
            if (ao) {
                vk_gpuprof_span(vk_cmd(), GP_AO, 0);
                evaluate_ao(r, z);
                vk_gpuprof_span(vk_cmd(), GP_AO, 1);
                g_aamb.done = 1;
            }
            if (dl_gi()) { vk_gpuprof_span(vk_cmd(), GP_GI, 0); evaluate_gi(r, z); vk_gpuprof_span(vk_cmd(), GP_GI, 1); }
            static int said;
            if (ao && !said) { said = 1; LOG("ao (Vulkan): on the ambient light (target %llx, read by the lighting pass)\n", (unsigned long long)gva); }
        }
    }
    if (g_dl.done || !g_dl.chosen || gva != g_dl.chosen || !written_now(gva)) return crop && r->wgen != wgen;
    g_dl.done = 1;
    Surf* z = g_dl.chosen_z ? vk_rt_find(g_dl.chosen_z) : NULL;
    if (!z || !z->f.depth || r->sw != z->sw || r->sh != z->sh) return crop && r->wgen != wgen;
    evaluate(r, z, crop ? t->sw : r->sw, crop ? t->sh : r->sh);
    return g_f3_done || (crop && r->wgen != wgen); /* FSR 3, DLSS upscaling: the target has another image now */
}

/* render.c: what is added to a texture's own detail level bias (1/256 levels) for a draw into the small scene. The levels
   are picked by the pixels drawn: without it the scene DLSS upscales had the coarser textures of its small size, which no
   upscaling brings back. log2(drawn size / full size): the levels full size would take. SWR_DLSS_LOD=levels, more (tests) */
int vk_dlss_lod_add(void);
int vk_dlss_lod_add(void) {
    static float lo, more = -99;
    static int add;
    if (!dl_up() || g_vk_lo >= 1.0f) return 0;
    if (more < -98) more = getenv("SWR_DLSS_LOD") ? (float)atof(getenv("SWR_DLSS_LOD")) : 0.0f;
    if (lo != g_vk_lo) {
        lo = g_vk_lo;
        add = (int)floorf((log2f(lo) + more) * 256.0f + 0.5f);
        LOG("dlss: textures of the scene %.2f detail levels finer\n", (double)-add / 256);
    }
    return add;
}

/* device.c vk_features_log: the parts that really ran, and the vertex captures (this frame's until now, the last whole frame's) */
void vk_dlss_features(char* s, size_t n, u32 cap[2], int* shaders);
void vk_dlss_features(char* s, size_t n, u32 cap[2], int* shaders) {
    snprintf(s, n, "FSR 3 %s, DLSS %s, TAA %s, ray-traced AO %s, AO %s, bounced light %s, rough reflections %s",
             vk_fsr3_wanted() ? "on" : "off", dl_dlss() ? "on" : "off", dl_taa() ? "on" : "off", vk_rtao_running() ? "on" : "off",
             dl_ao() ? "on" : "off", dl_gi() ? "on" : "off", dl_sr() ? "on" : "off");
    cap[0] = g_mv.nrec[g_mv.cur];
    cap[1] = g_mv.shown;
    *shaders = g_xfb_shaders;
}
