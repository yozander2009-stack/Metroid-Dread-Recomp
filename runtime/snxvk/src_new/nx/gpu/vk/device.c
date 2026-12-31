/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Vulkan instance, device, queues and swapchain. Vulkan 1.3 is required: timeline semaphores (1.2),
   synchronization2 and dynamic rendering (1.3) are what the renderer is built on. */
#include <stdlib.h>
#include <string.h>
#include "nx/runtime/options.h"
#include "nx/runtime/platform/backend.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include "nx/gpu/gpu.h"
#include "nx/gpu/vk/vk.h"
#include "common/gpu/vk/swapchain.h"
#include "common/gpu/vk/vk_common.h"

int g_vk_preserve_infnan;
int g_vk_preserve_infnan64;
int g_vk_flush_denorm;
VkShaderStageFlags g_vk_subgroup_stages;
u32 g_vk_spv_mark; /* SWR (#102): SPIR-V generator word per vertex-input mode on AMD's driver (create_device), 0 = none */

VkState g_vk;
/* reentrant on the thread that holds it: landing compute results writes guest memory, which can come back here */
static PMutex g_vklock;
static _Thread_local int t_vkdepth;
static u32 g_vk_owner; /* the thread holding it (plat_tid), 0 when none: a trap's fault on it can't be answered */
void vk_lock(void) {
    if (!t_vkdepth++) {
        if (!pm_trylock(&g_vklock)) { /* held: the GPU thread says so for the stall report */
            /* Only a contended acquisition gets a zone. */
            SNX_ZONE(z_wait, "vk lock wait");
            gpu_wait_note("vk_lock, which another thread holds", 0);
            pm_lock(&g_vklock);
            gpu_wait_note(NULL, 0);
        }
        __atomic_store_n(&g_vk_owner, plat_tid(), __ATOMIC_RELAXED);
    }
}
/* lets go of this thread's last hold, then signals the event slots its releases under it reached */
static void vk_let_go(void) {
    __atomic_store_n(&g_vk_owner, 0, __ATOMIC_RELAXED);
    pm_unlock(&g_vklock);
    vk_release_events();
}
void vk_unlock(void) {
    if (!--t_vkdepth) vk_let_go();
}
int vk_trylock(void) {
    if (!t_vkdepth && !pm_trylock(&g_vklock)) return 0;
    if (!t_vkdepth++) __atomic_store_n(&g_vk_owner, plat_tid(), __ATOMIC_RELAXED);
    return 1;
}
u32 vk_lock_owner(void) { return __atomic_load_n(&g_vk_owner, __ATOMIC_RELAXED); }

int vk_ok_(VkResult r, const char* what, const char* file, int line) {
    if (r >= 0) return 1;
    WARN("vulkan: %s failed: %s (%d) at %s:%d\n", what, snx_vk_result_str(r), (int)r, file, line);
    return 0;
}

u32 g_vk_validation_messages;
static VKAPI_ATTR VkBool32 VKAPI_CALL debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT sev,
                                               VkDebugUtilsMessageTypeFlagsEXT type,
                                               const VkDebugUtilsMessengerCallbackDataEXT* d, void* user) {
    (void)type;
    (void)user;
    g_vk_validation_messages++;
    if (sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        WARN("vulkan validation: %s\n", d->pMessage);
    else
        LOG("vulkan validation: %s\n", d->pMessage);
    return VK_FALSE;
}

/* VkPhysicalDevicePortabilitySubsetFeaturesKHR, which vulkan_beta.h holds back */
#define PORTABILITY_FEATURES_STYPE ((VkStructureType)1000163000)
typedef struct {
    VkStructureType sType;
    void* pNext;
    VkBool32 constantAlphaColorBlendFactors, events, imageViewFormatReinterpretation, imageViewFormatSwizzle,
        imageView2DOn3DImage, multisampleArrayImage, mutableComparisonSamplers, pointPolygons, samplerMipLodBias,
        separateStencilMaskRef, shaderSampleRateInterpolationFunctions, tessellationIsolines, tessellationPointMode,
        triangleFans, vertexAttributeAccessBeyondStride;
} PortabilityFeatures;
/* MoltenVK (macOS, iOS) is a portability driver: the loader lists it only for an instance that asks for those */
void vk_dlss_instance_exts(const char** ext, u32* next, u32 max);
void vk_dlss_device_exts(VkPhysicalDevice pd, const char** ext, u32* next, u32 max);
int vk_dlss_init(void);
int vk_dlss_wanted(void);
static int create_instance(void) {
    u32 nbe = 0;
    const char* const* be = g_opt_headless ? NULL : backend_vk_extensions(&nbe);
    const char* ext[16]; /* SWR: the window's, then DLSS's and HDR's */
    u32 next = 0;
    for (u32 i = 0; be && i < nbe && next < 15; i++) ext[next++] = be[i];
    if (nbe > 15) WARN("vulkan: the window backend wants %u instance extensions, only 15 are taken\n", nbe);
    vk_dlss_instance_exts(ext, &next, 16); /* SWR: DLSS (dlss.c) */
    {   /* SWR: HDR output (hdr.c) needs the HDR colour spaces; only asked for when hdr=1 and the loader has it */
        extern int g_opt_hdr, g_vk_hdr_ext;
#if defined(_WIN32) || (defined(__linux__) && !defined(__ANDROID__)) /* HDR output: Windows DXGI, Linux SDL/Wayland (hdr.c vk_hdr_wanted) */
        if (g_opt_hdr && !g_opt_headless && next < 16 && snx_vk_has_instance_extension("VK_EXT_swapchain_colorspace")) {
            ext[next++] = "VK_EXT_swapchain_colorspace";
            g_vk_hdr_ext = 1;
        }
#else
        (void)g_opt_hdr;
#endif
    }
    SnxVkInstanceInfo info = {.app_name = "ScarletNX",
                              .extensions = ext,
                              .extension_count = next,
                              .validation = g_settings.vulkan_validation_layer != 0,
                              .portability = true,
                              .debug = debug_cb};
    SnxVkInstance made;
    if (!VK_OK(snx_vk_instance_create(&info, &made))) return 0;
    if (info.validation && !made.validation)
        WARN("vulkan: validation was asked for (vk_validation), but "
             "VK_LAYER_KHRONOS_validation is not installed\n");
    g_vk.instance = made.instance;
    g_vk.debug = made.messenger;
    return 1;
}

/* the queue family that decodes H.264 with Vulkan Video, other than the graphics and compute ones; ~0u when none */
static u32 video_decode_family(void) {
    u32 n = 0, found = ~0u;
    vkGetPhysicalDeviceQueueFamilyProperties2(g_vk.phys, &n, NULL);
    VkQueueFamilyProperties2* q = calloc(n ? n : 1, sizeof *q);
    VkQueueFamilyVideoPropertiesKHR* v = calloc(n ? n : 1, sizeof *v);
    if (!q || !v) fatal("vulkan: out of memory for the queue families");
    for (u32 i = 0; i < n; i++) {
        v[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR;
        q[i].sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
        q[i].pNext = &v[i];
    }
    vkGetPhysicalDeviceQueueFamilyProperties2(g_vk.phys, &n, q);
    for (u32 i = 0; i < n && found == ~0u; i++)
        if ((q[i].queueFamilyProperties.queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) &&
            (v[i].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR) && i != g_vk.gfx_family &&
            i != g_vk.compute_family)
            found = i;
    free(q);
    free(v);
    return found;
}

/* Vulkan 1.3 and a graphics queue. Only windowed runs need WSI and presentation support.
   *gfx_queues: how many queues the graphics family has */
static int device_score(VkPhysicalDevice pd, const VkPhysicalDeviceProperties* p, u32* gfx, u32* compute,
                        u32* gfx_queues) {
    SnxVkExtensions e;
    int swapchain = snx_vk_device_extensions(pd, &e) && snx_vk_extensions_has(&e, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    snx_vk_extensions_free(&e);
    if (!g_opt_headless && !swapchain) return -1;
    u32 nq = 0;
    VkQueueFamilyProperties* q = snx_vk_queue_families(pd, &nq);
    /* ASTC uploads use compute */
    *gfx = snx_vk_queue_family(pd, VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT,
                               g_opt_headless ? VK_NULL_HANDLE : g_vk.surface, 0);
    *compute = ~0u;
    /* a compute family without graphics runs alongside the graphics queue */
    for (u32 i = 0; i < nq; i++)
        if ((q[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(q[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && *compute == ~0u)
            *compute = i;
    if (*compute == ~0u) *compute = *gfx;
    *gfx_queues = *gfx < nq ? q[*gfx].queueCount : 0;
    free(q);
    if (*gfx == ~0u) return -1;
    return p->deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? 3
           : p->deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                                                                     : 1;
}
/* device_score as snx_vk_best_device rates a device */
static int device_rating(VkPhysicalDevice pd, const VkPhysicalDeviceProperties* p, void* user) {
    u32 gf, cf, gq;
    (void)user;
    return device_score(pd, p, &gf, &cf, &gq);
}

/* SWR: after VK_ERROR_DEVICE_LOST, what the driver says the GPU faulted on (VK_EXT_device_fault): the address and
   kind of each fault, the nearest valid addresses, and the vendor's own codes. Once */
/* SWR: the last compute dispatches recorded (which kind, its code address or id, its group counts), printed with a
   device fault: AMD's crash dumps name only "Dispatch" and its group counts */
static struct { const char* what; u64 id; u32 gx, gy, gz; } g_dn[16];
static u32 g_dn_at;
void vk_note_dispatch(const char* what, u64 id, u32 gx, u32 gy, u32 gz) {
    u32 i = __atomic_fetch_add(&g_dn_at, 1, __ATOMIC_RELAXED) & 15;
    g_dn[i].what = what; g_dn[i].id = id; g_dn[i].gx = gx; g_dn[i].gy = gy; g_dn[i].gz = gz;
}
void vk_set_vi(VkCommandBuffer cb, const VkPipelineVertexInputStateCreateInfo* vi) {
    if (!g_vk.has_dyn_vi) return;
    VkVertexInputBindingDescription2EXT b[4] = {0};
    VkVertexInputAttributeDescription2EXT a[8] = {0};
    u32 nb = vi ? vi->vertexBindingDescriptionCount : 0, na = vi ? vi->vertexAttributeDescriptionCount : 0;
    if (nb > 4) nb = 4;
    if (na > 8) na = 8;
    for (u32 i = 0; i < nb; i++)
        b[i] = (VkVertexInputBindingDescription2EXT){.sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_BINDING_DESCRIPTION_2_EXT,
                                                     .binding = vi->pVertexBindingDescriptions[i].binding,
                                                     .stride = vi->pVertexBindingDescriptions[i].stride,
                                                     .inputRate = vi->pVertexBindingDescriptions[i].inputRate,
                                                     .divisor = 1};
    for (u32 i = 0; i < na; i++)
        a[i] = (VkVertexInputAttributeDescription2EXT){.sType = VK_STRUCTURE_TYPE_VERTEX_INPUT_ATTRIBUTE_DESCRIPTION_2_EXT,
                                                       .location = vi->pVertexAttributeDescriptions[i].location,
                                                       .binding = vi->pVertexAttributeDescriptions[i].binding,
                                                       .format = vi->pVertexAttributeDescriptions[i].format,
                                                       .offset = vi->pVertexAttributeDescriptions[i].offset};
    rec_CmdSetVertexInputEXT(cb, nb, b, na, a);
}

/* SWR: the GPU markers (vk.h vk_ck) */
int g_vk_markers;
#define CK_RING (1u << 16)
typedef struct {
    u32 kind, a, b, c, d, queue;
    const char* what; /* VK_CK_NAMED */
} VkCk;
static VkCk* g_ck;
static u32 g_ck_next; /* atomic: compute records on its own thread */
static VkBuffer g_ck_buf;
static VkDeviceMemory g_ck_mem;
static volatile u32* g_ck_words; /* graphics started, graphics finished, compute started, compute finished */
static const char* const g_ck_names[VK_CK_KINDS] = {
    "deswizzle (row bytes, rows, slices, to block linear)",
    "game compute dispatch (groups x, y, z, program)",
    "rendering pass (width, height, color targets, depth)",
    "end of a submission (number)",
    "draw (number, vertices, vertex program, fragment program)",
    "draw captured for ray-traced AO / motion vectors (vertices, captured before it this frame, vertex program, fragment program)",
    "",
};
int g_vk_ck_draws = -1;
static int g_dyn_vi_auto_off; /* SWR: dynamic vertex input left off by auto on AMD (create_device) */
static int g_dyn_vi_from_file; /* SWR: on because an earlier start lost the device without it (snxvk_dyn_vi_file) */
static void ck_put(VkCommandBuffer cb, u32 kind, const char* what, u32 a, u32 b, u32 c, u32 d) {
    if (!g_ck) return;
    u32 at = __atomic_fetch_add(&g_ck_next, 1, __ATOMIC_RELAXED);
    u32 q = vk_cb_is_compute(cb) ? 1u : 0u;
    VkCk* e = &g_ck[at % CK_RING];
    e->kind = kind;
    e->a = a;
    e->b = b;
    e->c = c;
    e->d = d;
    e->queue = q;
    e->what = what;
    if (g_vk_ck_draws == 1 && at < 400)
        LOG("ckmark %u (%s): %s: %u, %u, %u, %u\n", at + 1, q ? "compute" : "graphics",
            what ? what : kind < VK_CK_KINDS ? g_ck_names[kind] : "?", a, b, c, d);
    if (g_vk_markers == 1) { /* marker values are at + 1: 0 is "none yet" */
        rec_CmdWriteBufferMarkerAMD(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_ck_buf, q * 8, at + 1);
        rec_CmdWriteBufferMarkerAMD(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_ck_buf, q * 8 + 4, at + 1);
    } else
        rec_CmdSetCheckpointNV(cb, (const void*)(uintptr_t)((u64)at + 1));
}
void vk_ck_(VkCommandBuffer cb, u32 kind, u32 a, u32 b, u32 c, u32 d) { ck_put(cb, kind, NULL, a, b, c, d); }
void vk_ck_named_(VkCommandBuffer cb, const char* what, u32 a, u32 b, u32 c) { ck_put(cb, VK_CK_NAMED, what, a, b, c, 0); }
static int g_ck_asked; /* a start that is tried again uses up one only */
static int g_ck_lost; /* snxvk_lost_starts' answer: it uses up one of the marked starts, so it is asked once (create_device) */
static void ck_init(void) {
    g_vk_ck_draws = getenv("SWR_VK_CK_DRAWS") != NULL;
    if (!g_vk_markers) return;
    if (!g_vk_ck_draws && g_ck_lost) g_vk_ck_draws = 2;
    g_ck = calloc(CK_RING, sizeof *g_ck);
    if (!g_ck) {
        g_vk_markers = 0;
        return;
    }
    if (g_vk_markers == 1) { /* a small host-visible buffer the GPU writes the markers into: readable after a loss */
        u32 fam[2] = {g_vk.gfx_family, g_vk.compute_family};
        int two = fam[0] != fam[1];
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                 .size = 64,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                 .sharingMode = two ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE,
                                 .queueFamilyIndexCount = two ? 2u : 0u,
                                 .pQueueFamilyIndices = fam};
        VkMemoryRequirements mr;
        VkPhysicalDeviceMemoryProperties mp;
        u32 type = ~0u;
        void* p = NULL;
        VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        int ok = vkCreateBuffer(g_vk.dev, &bi, NULL, &g_ck_buf) == VK_SUCCESS;
        if (ok) {
            vkGetBufferMemoryRequirements(g_vk.dev, g_ck_buf, &mr);
            vkGetPhysicalDeviceMemoryProperties(g_vk.phys, &mp);
            for (int pass = 0; pass < 2 && type == ~0u; pass++) /* system memory first, then any host-visible */
                for (u32 i = 0; i < mp.memoryTypeCount && type == ~0u; i++)
                    if ((mr.memoryTypeBits >> i & 1) && (mp.memoryTypes[i].propertyFlags & want) == want &&
                        (pass || !(mp.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
                        type = i;
            VkMemoryAllocateInfo ai = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = type};
            ok = type != ~0u && vkAllocateMemory(g_vk.dev, &ai, NULL, &g_ck_mem) == VK_SUCCESS &&
                 vkBindBufferMemory(g_vk.dev, g_ck_buf, g_ck_mem, 0) == VK_SUCCESS &&
                 vkMapMemory(g_vk.dev, g_ck_mem, 0, VK_WHOLE_SIZE, 0, &p) == VK_SUCCESS;
        }
        if (!ok) {
            WARN("vulkan: no buffer for the GPU markers: a lost device's report won't say what the GPU was doing\n");
            g_vk_markers = 0;
            return;
        }
        memset(p, 0, 16);
        g_ck_words = (volatile u32*)p;
    }
    LOG("vulkan: GPU markers on (%s): a lost device's report names the work the GPU was busy with\n",
        g_vk_markers == 1 ? "AMD buffer markers" : "NVIDIA diagnostic checkpoints");
}
static void ck_entry(const char* state, u32 m) {
    const VkCk* e = &g_ck[(m - 1) % CK_RING];
    if (e->kind == VK_CK_DRAW || e->kind == VK_CK_CAPTURE) /* the programs as the log's pipeline lines print them (low half) */
        LOG("vulkan:   %s marker %u: %s: %u, %u, %08x, %08x\n", state, m, g_ck_names[e->kind], e->a, e->b, e->c, e->d);
    else
        LOG("vulkan:   %s marker %u: %s: %u, %u, %u, %u\n", state, m,
            e->what ? e->what : e->kind < VK_CK_KINDS ? g_ck_names[e->kind] : "?", e->a, e->b, e->c, e->d);
}
/* the work the GPU was busy with. A marker is written before the work it names, and its "finished" half once all the
   work before it has ended: so on AMD the newest finished marker's own work is the first suspect (up to 2026-12-27 it
   was left out: #165's report began one entry too late). After it, each queue's markers up to the newest started one
   and the first few it hadn't started; on NVIDIA, what the driver says
   each queue's stages reached */
void vk_features_log(void) {
    void vk_dlss_features(char* s, size_t n, u32 cap[2], int* shaders);
    char f[256];
    u32 cap[2] = {0, 0};
    int shaders = 0;
    vk_dlss_features(f, sizeof f, cap, &shaders);
    LOG("vulkan: active: %s\n", f);
    LOG("vulkan: active: recording thread %s, dynamic vertex input %s, vertex capture: %u draws this frame so far, %u in the "
        "last one, shaders made for it: %s\n", vk_rec_threaded() ? "on" : "off", g_vk.has_dyn_vi ? "on" : "off", cap[0], cap[1],
        shaders ? "yes" : "no");
}
/* the captured draws in what the GPU had not finished: in the rendering pass of the first suspect (marker from), and among
   everything it had started (up to marker to) */
static void ck_captures(u32 from, u32 to, u32 newest) {
    u32 pass = 0, in_pass = 0, open = 0;
    if (!from || newest - from >= CK_RING) return;
    for (u32 m = from; m && newest - m < CK_RING && !pass; m--) {
        const VkCk* e = &g_ck[(m - 1) % CK_RING];
        if (e->queue) continue;
        if (e->kind == VK_CK_PASS) pass = m;
        else if (e->kind != VK_CK_DRAW && e->kind != VK_CK_CAPTURE) break; /* it ended the pass */
    }
    for (u32 m = pass ? pass + 1 : newest + 1; m <= newest; m++) {
        const VkCk* e = &g_ck[(m - 1) % CK_RING];
        if (e->queue) continue;
        if (e->kind != VK_CK_DRAW && e->kind != VK_CK_CAPTURE) break;
        in_pass += e->kind == VK_CK_CAPTURE;
    }
    for (u32 m = from; m <= to; m++)
        open += !g_ck[(m - 1) % CK_RING].queue && g_ck[(m - 1) % CK_RING].kind == VK_CK_CAPTURE;
    LOG("vulkan: draws captured: %u in the unfinished rendering pass%s, %u among the started and unfinished work\n", in_pass,
        pass ? "" : " (the first suspect is not in one)", open);
}
void vk_ck_report(const char* why) {
    static int said;
    if (said++) return;
    u32 newest = __atomic_load_n(&g_ck_next, __ATOMIC_RELAXED);
    u64 submitted = 0, done = 0;
    vk_submit_progress(&submitted, &done);
    if (!g_vk_markers || !g_ck) { /* the crash form starts at this line (fe_mods.cpp): the driver's fault lines follow it */
        LOG("vulkan: GPU markers, %s: none in this start; graphics submissions done %llu of %llu\n", why,
            (unsigned long long)done, (unsigned long long)submitted);
        vk_features_log();
        return;
    }
    LOG("vulkan: GPU markers, %s: %u recorded; graphics submissions done %llu of %llu\n", why, newest,
        (unsigned long long)done, (unsigned long long)submitted);
    vk_features_log();
    if (g_vk_markers == 1) {
        for (u32 q = 0; q < 2; q++) {
            u32 started = g_ck_words[q * 2], finished = g_ck_words[q * 2 + 1], shown = 0, after = 0;
            LOG("vulkan: %s queue: reached marker %u; everything before marker %u has finished\n", q ? "compute" : "graphics",
                started, finished);
            if (!q) ck_captures(finished ? finished : 1, started, newest);
            if (finished && newest - finished < CK_RING) ck_entry("reached, its work possibly unfinished (the first suspect):", finished);
            for (u32 m = finished + 1; m <= newest && shown < 24 && after < 3; m++) {
                if (newest - m >= CK_RING || g_ck[(m - 1) % CK_RING].queue != q) continue;
                ck_entry(m <= started ? "started, not finished:" : "not started yet:", m);
                shown++;
                after += m > started;
            }
        }
        return;
    }
    VkQueue qs[2] = {g_vk.gfx, g_vk.compute};
    for (u32 q = 0; q < (g_vk.compute != g_vk.gfx ? 2u : 1u); q++) {
        enum { MAX = 32 };
        VkCheckpointDataNV data[MAX];
        u32 n = 0;
        vkGetQueueCheckpointDataNV(qs[q], &n, NULL);
        if (n > MAX) n = MAX;
        for (u32 i = 0; i < n; i++) data[i] = (VkCheckpointDataNV){.sType = VK_STRUCTURE_TYPE_CHECKPOINT_DATA_NV};
        vkGetQueueCheckpointDataNV(qs[q], &n, data);
        LOG("vulkan: %s queue: %u stages reached a marker\n", q ? "compute" : "graphics", n);
        if (!q && n) {
            u32 lo = ~0u, hi = 0;
            for (u32 i = 0; i < n; i++) {
                u32 m = (u32)(uintptr_t)data[i].pCheckpointMarker;
                if (m && m < lo) lo = m;
                if (m > hi) hi = m;
            }
            if (hi) ck_captures(lo, hi, newest);
        }
        for (u32 i = 0; i < n; i++) {
            u64 m = (u64)(uintptr_t)data[i].pCheckpointMarker;
            if (!m || newest - (u32)m >= CK_RING) continue;
            char st[48];
            snprintf(st, sizeof st, "stage %#x reached", (unsigned)data[i].stage);
            ck_entry(st, (u32)m);
        }
    }
}

int g_vk_test_lost; /* VK_LOST_*, or 0 (snxvk_glue.c, before the renderer starts) */
static int g_fake_loss;
void vk_device_fault_log(void) {
    static int done;
    if (g_fake_loss) { /* the device is well: no other vertex input at the next start, and the driver has nothing to say */
        vk_ck_report("the device was lost");
        return;
    }
    if (g_dyn_vi_auto_off && g_vk_present < 600) {
        void snxvk_dyn_vi_failed(u32 vendor, u32 device, u32 driver); /* SWR: snxvk_glue.c, the next start uses dynamic vertex input */
        snxvk_dyn_vi_failed(g_vk.props.vendorID, g_vk.props.deviceID, g_vk.props.driverVersion);
    } else if (g_dyn_vi_from_file && g_vk_present < 600) {
        void snxvk_dyn_vi_undo(void); /* SWR: it doesn't help either: auto again from the next start */
        snxvk_dyn_vi_undo();
        g_dyn_vi_from_file = 0;
    }
    vk_ck_report("the device was lost");
    { /* SWR (as upstream 946ba01c): each memory heap's use against what the driver allows */
        VmaBudget b[VK_MAX_MEMORY_HEAPS];
        const VkPhysicalDeviceMemoryProperties* mp;
        if (g_vk.vma) {
            vmaGetMemoryProperties(g_vk.vma, &mp);
            vmaGetHeapBudgets(g_vk.vma, b);
            for (u32 i = 0; i < mp->memoryHeapCount; i++)
                LOG("vulkan: memory heap %u (%s): %llu of %llu MB in use, %llu MB of it in %u blocks of ours\n", i,
                    mp->memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT ? "video" : "system",
                    (unsigned long long)(b[i].usage >> 20), (unsigned long long)(b[i].budget >> 20),
                    (unsigned long long)(b[i].statistics.blockBytes >> 20), b[i].statistics.blockCount);
        }
    }
    for (u32 i = 0; i < 16; i++) {
        u32 j = (g_dn_at + i) & 15;
        if (g_dn[j].what)
            LOG("vulkan: recent dispatch: %s %llx groups %ux%ux%u\n", g_dn[j].what, (unsigned long long)g_dn[j].id,
                g_dn[j].gx, g_dn[j].gy, g_dn[j].gz);
    }
    if (done++ || !g_vk.has_fault || !vkGetDeviceFaultInfoEXT) {
        if (done == 1) LOG("vulkan: no fault details from this driver (VK_EXT_device_fault %s)\n",
                           g_vk.has_fault ? "loaded no function" : "not offered");
        return;
    }
    VkDeviceFaultCountsEXT n = {.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_COUNTS_EXT};
    VkResult r = vkGetDeviceFaultInfoEXT(g_vk.dev, &n, NULL);
    LOG("vulkan: device fault: %u address records, %u vendor records, %llu bytes of vendor data (%d)\n",
        n.addressInfoCount, n.vendorInfoCount, (unsigned long long)n.vendorBinarySize, (int)r);
    if (n.addressInfoCount > 64) n.addressInfoCount = 64;
    if (n.vendorInfoCount > 64) n.vendorInfoCount = 64;
    n.vendorBinarySize = 0;
    VkDeviceFaultAddressInfoEXT ai[64];
    VkDeviceFaultVendorInfoEXT vi[64];
    VkDeviceFaultInfoEXT fi = {.sType = VK_STRUCTURE_TYPE_DEVICE_FAULT_INFO_EXT,
                               .pAddressInfos = n.addressInfoCount ? ai : NULL,
                               .pVendorInfos = n.vendorInfoCount ? vi : NULL};
    r = vkGetDeviceFaultInfoEXT(g_vk.dev, &n, &fi);
    LOG("vulkan: device fault: %s (%d)\n", fi.description, (int)r);
    static const char* const kind[] = {"none", "read invalid", "write invalid", "execute invalid",
                                       "instruction pointer unknown", "instruction pointer invalid",
                                       "instruction pointer fault"};
    for (u32 i = 0; i < n.addressInfoCount; i++)
        LOG("vulkan: device fault address %llx (+-%llx): %s\n", (unsigned long long)ai[i].reportedAddress,
            (unsigned long long)ai[i].addressPrecision, ai[i].addressType <= 6 ? kind[ai[i].addressType] : "?");
    for (u32 i = 0; i < n.vendorInfoCount; i++)
        LOG("vulkan: device fault vendor: %s, code %llx, data %llx\n", vi[i].description,
            (unsigned long long)vi[i].vendorFaultCode, (unsigned long long)vi[i].vendorFaultData);
}

void vk_device_lost(void) {
    int vk_rtao_running(void); /* dlss.c */
    void snxvk_lost_write(u32 vendor, u32 device, u32 driver); /* snxvk_glue.c */
    void fatal_own(void); /* runtime/plat.c: only one thread reports; the others that find the device lost wait there */
    extern int g_crash_offer; /* runtime/main.c: the message offers to start the game again */
    fatal_own();
    g_crash_offer = 2;
    snxvk_lost_write(g_vk.props.vendorID, g_vk.props.deviceID, g_vk.props.driverVersion);
    vk_device_fault_log();
    if (vk_rtao_running())
        fatal("vulkan: the GPU device was lost (driver reset or crash). Ray-traced AO was on: if this happens again, turn it off (Graphics)");
    fatal("vulkan: the GPU device was lost (driver reset or crash)");
}

void vk_test_lost(int where, u64 n) {
    int snxvk_test_lost_now(u64 n); /* snxvk_glue.c */
    if (g_vk_test_lost != where || !snxvk_test_lost_now(n)) return;
    g_fake_loss = 1;
    LOG("vulkan: TEST: a made-up loss of the device at submission %llu\n", (unsigned long long)n);
    vk_device_lost();
}

static int create_device(void) {
    g_vk.phys = snx_vk_best_device(g_vk.instance, VK_API_VERSION_1_3, device_rating, NULL);
    if (!g_vk.phys) {
        WARN("vulkan: no Vulkan 1.3 device with a suitable %s queue\n", g_opt_headless ? "graphics" : "presentation");
        return 0;
    }
    vkGetPhysicalDeviceProperties(g_vk.phys, &g_vk.props);
    u32 gfx_queues = 0;
    device_score(g_vk.phys, &g_vk.props, &g_vk.gfx_family, &g_vk.compute_family, &gfx_queues);
    VkPhysicalDeviceSubgroupProperties subgroup = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceVulkan12Properties p12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES,
                                              .pNext = &subgroup};
    VkPhysicalDeviceProperties2 pp2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &p12};
    vkGetPhysicalDeviceProperties2(g_vk.phys, &pp2);
    g_vk_subgroup_stages =
        subgroup.subgroupSize >= 32 &&
                (subgroup.supportedOperations & (VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
                                                 VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)) ==
                    (VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT |
                     VK_SUBGROUP_FEATURE_ARITHMETIC_BIT)
            ? subgroup.supportedStages
            : 0;
    g_shader_quad = (g_vk_subgroup_stages & VK_SHADER_STAGE_FRAGMENT_BIT) &&
                    (subgroup.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT) && !getenv("SWR_VK_NO_SHFL_QUAD");
    g_vk_preserve_infnan = p12.shaderSignedZeroInfNanPreserveFloat32 != 0;
    /* SWR: gathers (TLD4) pick their four texels with Maxwell's rounding; AMD and Intel round a coordinate between two
       texels the other way, which draws dark lines along object edges in shadow filtering (yuzu "Add subpixel offset
       for correct rounding at ImageGather", Ryujinx InsertCoordGatherBias, TotK / BotW recomps on AMD and RADV). Every
       GPU but NVIDIA's gets the coordinates moved by its sub-texel precision. SWR_VK_GATHER_BIAS=<bits> (0 = off, tests) */
    {
        const char* gb = getenv("SWR_VK_GATHER_BIAS");
        g_shader_gather_bias = gb && *gb ? (u32)atoi(gb)
                                         : g_vk.props.vendorID == 0x10de ? 0 : g_vk.props.limits.subTexelPrecisionBits;
        if (g_shader_gather_bias > 16) g_shader_gather_bias = 16;
        if (g_shader_gather_bias)
            LOG("vulkan: gather coordinates biased for %u sub-texel bits (SWR_VK_GATHER_BIAS)\n", g_shader_gather_bias);
    }
    /* MoltenVK fails every pipeline that lists VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE (Metal's dynamic stride).
       SWR: SWR_VK_DYN_STRIDE=0 / 1 (tests, recording); AMD's Windows driver below, once dynamic vertex input is known */
    g_vk.amd_proprietary = p12.driverID == VK_DRIVER_ID_AMD_PROPRIETARY;
    const char* dyn_stride_env = getenv("SWR_VK_DYN_STRIDE");
    int dyn_stride_forced = dyn_stride_env && (*dyn_stride_env == '0' || *dyn_stride_env == '1');
    g_vk.has_dynamic_stride =
        p12.driverID != VK_DRIVER_ID_MOLTENVK && (dyn_stride_forced ? *dyn_stride_env == '1' : 1);
    g_vk_preserve_infnan64 = p12.shaderSignedZeroInfNanPreserveFloat64 != 0;
    /* 32 bit alone: a device whose denorm modes can't differ per width would need 16 and 64 bit declared too.
       Qualcomm's driver claims the mode but miscompiles with it: a fragment shader of one game's waterfalls, all of
       its FMUL, FADD and FFMA FTZ as NVIDIA's compiler made them, drew the background's colour on an Adreno 740
       (driver 512.676), and right with the execution mode taken out of the same SPIR-V. Its FTZ is done per
       instruction there, as on a device without the mode */
    g_vk_flush_denorm = p12.shaderDenormFlushToZeroFloat32 &&
                        p12.denormBehaviorIndependence != VK_SHADER_FLOAT_CONTROLS_INDEPENDENCE_NONE &&
                        p12.driverID != VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
    /* without it, vk_pipeline_init measures whether the device flushes by itself (vk_ftz_native) */
    if (!g_vk_preserve_infnan) WARN("vulkan: FP32 signed-zero/Inf/NaN preservation unavailable on this GPU\n");

    /* compute gets a queue of its own: of a compute-only family, or else a second one of the graphics family */
    int second = g_vk.compute_family == g_vk.gfx_family && gfx_queues >= 2;
    float prio[2] = {1.0f, 1.0f};
    VkDeviceQueueCreateInfo qci[3] = {{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                       .queueFamilyIndex = g_vk.gfx_family,
                                       .queueCount = second ? 2 : 1,
                                       .pQueuePriorities = prio},
                                      {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                       .queueFamilyIndex = g_vk.compute_family,
                                       .queueCount = 1,
                                       .pQueuePriorities = prio}};
    /* the features drawing uses, where the device has them */
    VkPhysicalDeviceFeatures have;
    vkGetPhysicalDeviceFeatures(g_vk.phys, &have);
    VkPhysicalDeviceFeatures* want = &g_vk.feat;
#define WANT(f) want->f = have.f
    /* constant buffers are bound with the bytes the shader reads, not the 64K it declares: reads past them stay in
       bounds (their values are undefined) */
    WANT(robustBufferAccess);
    WANT(imageCubeArray);
    WANT(independentBlend);
    WANT(dualSrcBlend);
    WANT(logicOp);
    WANT(depthClamp);
    WANT(depthBiasClamp);
    WANT(fillModeNonSolid);
    WANT(depthBounds);
    WANT(wideLines);
    WANT(largePoints);
    WANT(multiViewport);
    WANT(samplerAnisotropy);
    WANT(occlusionQueryPrecise); /* samples-passed counts (query.c) are exact */
    WANT(sampleRateShading);
    /* BCn, ASTC and ETC2 sampled as they are (format.c) where the settings ask for it and the device has them, else
       decoded on the GPU as they are uploaded */
    if (g_settings.native_bc) WANT(textureCompressionBC);
    if (g_settings.native_astc) WANT(textureCompressionASTC_LDR);
    if (g_settings.native_etc2) WANT(textureCompressionETC2);
    if (g_settings.native_bc && !want->textureCompressionBC)
        WARN("vulkan: the GPU can't sample BCn textures: they are decoded on the GPU as they are loaded\n");
    if (g_settings.native_astc && !want->textureCompressionASTC_LDR)
        WARN("vulkan: native ASTC textures were asked for, but the GPU can't sample ASTC: they are decoded to RGBA8\n");
    if (g_settings.native_etc2 && !want->textureCompressionETC2)
        WARN("vulkan: native ETC2 textures were asked for, but the GPU can't sample ETC2: they are decoded\n");
    WANT(vertexPipelineStoresAndAtomics);
    WANT(fragmentStoresAndAtomics);
    WANT(shaderImageGatherExtended);
    WANT(shaderStorageImageExtendedFormats);
    WANT(shaderStorageImageWriteWithoutFormat);
    WANT(shaderStorageImageReadWithoutFormat);
    WANT(shaderClipDistance);
    WANT(shaderCullDistance);
    WANT(shaderFloat64);
    WANT(shaderInt64);
    WANT(shaderInt16);
    WANT(geometryShader);
    WANT(tessellationShader);
    WANT(shaderTessellationAndGeometryPointSize);
    /* images bigger than one allocation may be are bound in pieces, on the graphics queue (memory.c) */
    int sparse_queue = 0;
    {
        u32 nq = 0;
        VkQueueFamilyProperties* q = snx_vk_queue_families(g_vk.phys, &nq);
        sparse_queue = g_vk.gfx_family < nq && (q[g_vk.gfx_family].queueFlags & VK_QUEUE_SPARSE_BINDING_BIT);
        free(q);
    }
    if (sparse_queue) WANT(sparseBinding);
#undef WANT
    /* points out of tessellation and geometry programs take the size those write, as the vertex program's do */
    g_shader_stage_point_size = want->shaderTessellationAndGeometryPointSize != 0;
    g_shader_geometry = want->geometryShader != 0;
    g_shader_tessellation = want->tessellationShader != 0;
    const char** ext = g_vk.dev_ext;
    int has_pipeline_robustness = 0, has_robustness2 = 0;
    int has_budget = 0, has_hdr_metadata = 0;
    u32 next = 0;
    int has_shader_clock = 0, has_feedback_dynamic = 0, has_cond = 0, has_provoking = 0, video_exts = 0;
    int has_portability = 0, has_reconvergence = 0;
    int has_calibrated = 0;
    if (!g_opt_headless) ext[next++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    {
        SnxVkExtensions e;
        snx_vk_device_extensions(g_vk.phys, &e);
        g_vk.has_divisor = snx_vk_extensions_has(&e, VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME);
        g_vk.has_xfb = snx_vk_extensions_has(&e, VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
        g_vk.has_border_color = snx_vk_extensions_has(&e, VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
        has_shader_clock = snx_vk_extensions_has(&e, VK_KHR_SHADER_CLOCK_EXTENSION_NAME);
        has_reconvergence = snx_vk_extensions_has(&e, VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME);
        g_vk.has_feedback = snx_vk_extensions_has(&e, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME);
        has_feedback_dynamic = snx_vk_extensions_has(&e, VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME);
        g_vk.has_local_read = snx_vk_extensions_has(&e, VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME);
        has_cond = snx_vk_extensions_has(&e, VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
        has_provoking = snx_vk_extensions_has(&e, VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
        /* SWR: SWR_VK_DYN_VI (the .ini's vk_dynamic_vertex_input, snxvk_glue.c) 0 = off, else on where the device
           has it. MEASURED 2026-11-12 on a Ryzen 9900X's Radeon iGPU (RDNA2, AMD driver 26.10.1): with it OFF, the first block
           linear deswizzle of a render target (blocklinear.c, from vk_rt_reload) faults reading 0xbeefdead...
           (device lost); with it on, the same dispatch runs. SWR_VK_NO_DYN_VI=1 = off (tests).
           Unset (auto): off on AMD's Windows driver. Players on an RX 6700 (RDNA2, 26.10.1) and an AMD handheld
           got a black picture with it on (every render target black before present) and a working game with it
           off (#68, 2026-11-19/20). The 9900X iGPU above still loses the device with it off (2026-11-20, current
           main, in the first frame's present work): a loss within the first presents with auto's "off" makes the
           next start use it on (vk_device_fault_log -> snxvk_dyn_vi_failed, snxvk_glue.c), as long as the GPU and its
           driver stay the same */
        {
            int snxvk_dyn_vi_file(u32 vendor, u32 device, u32 driver);
            const char* dv = getenv("SWR_VK_DYN_VI");
            int want = p12.driverID != VK_DRIVER_ID_AMD_PROPRIETARY;
            if (dv && (*dv == '0' || *dv == '1'))
                want = *dv == '1';
            else if (!getenv("SWR_VK_NO_DYN_VI") && snxvk_dyn_vi_file(g_vk.props.vendorID, g_vk.props.deviceID, g_vk.props.driverVersion))
                want = g_dyn_vi_from_file = 1;
            g_dyn_vi_auto_off = !want && !(dv && *dv == '0') && !getenv("SWR_VK_NO_DYN_VI");
            g_vk.has_dyn_vi = snx_vk_extensions_has(&e, VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME) && want &&
                              !getenv("SWR_VK_NO_DYN_VI");
        }
        has_pipeline_robustness = snx_vk_extensions_has(&e, VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME);
        has_robustness2 = snx_vk_extensions_has(&e, VK_EXT_ROBUSTNESS_2_EXTENSION_NAME);
        g_vk.has_fault = snx_vk_extensions_has(&e, VK_EXT_DEVICE_FAULT_EXTENSION_NAME);
        /* the driver's budget for each heap, the other processes' use taken out, for VMA: without it VMA took
           80% of a heap's size as its budget, blind to what the desktop and other programs hold */
        has_budget = snx_vk_extensions_has(&e, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
        /* the GPU's clock next to the client's, for the profiler's GPU track (gpuprof.c's calibration) */
        has_calibrated = snx_vk_extensions_has(&e, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        /* SWR: the HDR swapchain metadata (Wayland color management uses it to classify the surface as HDR) */
        { extern int g_opt_hdr;
          has_hdr_metadata = g_opt_hdr && !g_opt_headless && snx_vk_extensions_has(&e, VK_EXT_HDR_METADATA_EXTENSION_NAME); }
        /* a portability driver's subset must be enabled when it has one (MoltenVK) */
        has_portability = snx_vk_extensions_has(&e, "VK_KHR_portability_subset");
        if (has_portability) ext[next++] = "VK_KHR_portability_subset";
        video_exts = snx_vk_extensions_has(&e, VK_KHR_VIDEO_QUEUE_EXTENSION_NAME) +
                     snx_vk_extensions_has(&e, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME) +
                     snx_vk_extensions_has(&e, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME);
        snx_vk_extensions_free(&e);
    }
    if (has_budget) ext[next++] = VK_EXT_MEMORY_BUDGET_EXTENSION_NAME;
    g_vk.has_hdr_metadata = has_hdr_metadata;
    if (has_hdr_metadata) ext[next++] = VK_EXT_HDR_METADATA_EXTENSION_NAME;
    /* the extension only with a host time domain among the calibrateable ones: CLOCK_MONOTONIC_RAW is the clock
       the Tracy client keeps its own time in, so the two domains' pair maps the GPU's timestamps onto it */
    if (has_calibrated) {
        u32 nd = 0;
        if (VK_OK(vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(g_vk.phys, &nd, NULL)) && nd) {
            VkTimeDomainEXT* dom = malloc(sizeof *dom * nd);
            if (dom) {
                if (VK_OK(vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(g_vk.phys, &nd, dom)))
                    for (u32 i = 0; i < nd; i++)
                        if (dom[i] == VK_TIME_DOMAIN_CLOCK_MONOTONIC_RAW_EXT) g_vk.has_calibrated_host = 1;
                free(dom);
            }
        }
        if (g_vk.has_calibrated_host) ext[next++] = VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    }
    g_vk.video_family = g_settings.vulkan_video_decode && video_exts == 3 ? video_decode_family() : ~0u;
    if (g_vk.video_family != ~0u) {
        ext[next++] = VK_KHR_VIDEO_QUEUE_EXTENSION_NAME;
        ext[next++] = VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME;
        ext[next++] = VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME;
        LOG("vulkan: H.264 movies decode with Vulkan Video, on queue family %u (experimental)\n", g_vk.video_family);
    } else if (g_settings.vulkan_video_decode)
        WARN("vulkan: Vulkan Video decode was asked for, but the device has no H.264 decode queue: FFmpeg decodes "
             "movies on the CPU\n");
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT fdiv = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT};
    VkPhysicalDeviceCustomBorderColorFeaturesEXT fbc = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT fxfb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT};
    VkPhysicalDeviceShaderClockFeaturesKHR qclock = {.sType =
                                                         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR};
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR qreconv = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR};
    VkPhysicalDevicePipelineRobustnessFeaturesEXT qpipeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT};
    VkPhysicalDeviceRobustness2FeaturesEXT qrobust = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceVulkan12Features q12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan11Features q11 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
    VkPhysicalDeviceFeatures2 f2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT qloop = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT};
    VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT qloop_dyn = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR qlocal = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR};
    VkPhysicalDeviceConditionalRenderingFeaturesEXT qcond = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    VkPhysicalDeviceProvokingVertexFeaturesEXT qprov = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT};
    /* with the subset enabled, each of its features is off until the device asks for it: a view's swizzle, for one */
    PortabilityFeatures qport = {.sType = PORTABILITY_FEATURES_STYPE};
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT qdvi = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT};
    VkPhysicalDeviceFaultFeaturesEXT qfault = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT};
    int robustness = has_pipeline_robustness && has_robustness2;
    void* const query[] = {&f2,
                           g_vk.has_fault ? &qfault : NULL,
                           g_vk.has_dyn_vi ? &qdvi : NULL,
                           &q11,
                           &q12,
                           g_vk.has_divisor ? &fdiv : NULL,
                           g_vk.has_border_color ? &fbc : NULL,
                           g_vk.has_xfb ? &fxfb : NULL,
                           g_vk.has_feedback ? &qloop : NULL,
                           has_feedback_dynamic ? &qloop_dyn : NULL,
                           g_vk.has_local_read ? &qlocal : NULL,
                           has_cond ? &qcond : NULL,
                           has_provoking ? &qprov : NULL,
                           has_portability ? &qport : NULL,
                           has_reconvergence ? &qreconv : NULL,
                           robustness ? &qpipeline : NULL,
                           robustness ? &qrobust : NULL,
                           has_shader_clock ? &qclock : NULL};
    snx_vk_chain(query, sizeof query / sizeof *query);
    vkGetPhysicalDeviceFeatures2(g_vk.phys, &f2);
    g_vk.has_vertex_robustness2 = qpipeline.pipelineRobustness && qrobust.robustBufferAccess2;
    g_vk.has_cond_render = has_cond && qcond.conditionalRendering;
    g_vk.has_provoking_last = has_provoking && qprov.provokingVertexLast;
    g_vk.has_dyn_vi = g_vk.has_dyn_vi && qdvi.vertexInputDynamicState;
    /* SWR: without dynamic vertex input, AMD's Windows driver gets the strides in the pipeline too, as yuzu does (its
       extended dynamic state, the dynamic stride, is off on VK_DRIVER_ID_AMD_PROPRIETARY: the driver handles it
       wrongly). With dynamic vertex input the draw sets the strides with the layout, as before */
    if (p12.driverID == VK_DRIVER_ID_AMD_PROPRIETARY && !g_vk.has_dyn_vi && !dyn_stride_forced) g_vk.has_dynamic_stride = 0;
    /* SWR (#102): AMD's Windows driver reuses shaders it compiled with dynamic vertex input for the same SPIR-V
       without it, and the other way round, from caches it keeps per program path (Windows' D3DSCache folder for the
       EXE, and %LOCALAPPDATA%\AMD\VkCache). MEASURED 2026-12-04/05 on a Ryzen 9900X's Radeon iGPU (driver 00800161),
       our own caches emptied each run: a folder that had run one way, run the other way, drew 90% black (on after
       off) or lost the device on the first frame reading 0xbeefdead... (off after on); a copy of the folder at a new
       path drew right both ways, and so did the old one once its D3DSCache and VkCache entries were moved away. The
       first mode run at a path always worked. So: v0.5.10 (on) then v0.6.1 (off on AMD) = the player's black
       picture; the "AMD loses the device without dynamic vertex input" (2026-11-20) and "draws nothing with it"
       (2026-11-25) findings were this too. Each mode's SPIR-V gets one unused constant of its own (pipeline.c
       spv_marked), so neither cache hands one mode's shader to the other, nor any from before this build.
       SWR_VK_NO_SPV_MARK=1 = unmarked (tests). Strides in the pipeline (no dynamic stride, above) are a third mode
       with a mark of its own: a cache from a build with dynamic strides is not reused for it */
    g_vk_spv_mark = p12.driverID == VK_DRIVER_ID_AMD_PROPRIETARY && !getenv("SWR_VK_NO_SPV_MARK")
                        ? (g_vk.has_dyn_vi ? 0x53570002u : g_vk.has_dynamic_stride ? 0x53570001u : 0x53570003u)
                        : 0;
    g_vk.has_fault = g_vk.has_fault && qfault.deviceFault;
    /* the dynamic state and the barriers within a pass only serve feedback loops */
    g_vk.has_feedback = g_vk.has_feedback && qloop.attachmentFeedbackLoopLayout;
    g_vk.has_feedback_dynamic =
        g_vk.has_feedback && has_feedback_dynamic && qloop_dyn.attachmentFeedbackLoopDynamicState;
    g_vk.has_local_read = g_vk.has_feedback && g_vk.has_local_read && qlocal.dynamicRenderingLocalRead;
    /* SWR: SWR_VK_NO_MAX_RECONV=1 (tests) leaves it out, as on a driver without it (AMD's Vega driver, #127) */
    g_shader_maximal_reconvergence =
        has_reconvergence && qreconv.shaderMaximalReconvergence && !getenv("SWR_VK_NO_MAX_RECONV");
    /* SWR (#127): helper lanes follow their quad in the flow loop where the device can't reconverge structured flow.
       SWR_VK_HELPER_FOLLOW=0 / 1 (tests) */
    {
        const char* hf = getenv("SWR_VK_HELPER_FOLLOW");
        g_shader_helper_follow = hf && *hf ? *hf != '0' : !g_shader_maximal_reconvergence;
    }
    /* SWR (#143): derivatives-only fragment programs structured without maximal reconvergence. SWR_VK_DERIV_LOOP=1
       (tests): in the flow loop as before */
    g_shader_deriv_structured = !getenv("SWR_VK_DERIV_LOOP");
    if (!g_shader_maximal_reconvergence)
        LOG("vulkan: no maximal reconvergence: fragment programs that need derivatives take %s\n",
            g_shader_deriv_structured ? "structured flow (#143)" : "the flow loop (SWR_VK_DERIV_LOOP)");
    g_shader_clock_scopes =
        has_shader_clock ? (qclock.shaderSubgroupClock ? 1 : 0) | (qclock.shaderDeviceClock ? 2 : 0) : 0;
    g_vk.has_divisor = g_vk.has_divisor && fdiv.vertexAttributeInstanceRateDivisor;
    g_vk.has_xfb = g_vk.has_xfb && fxfb.transformFeedback;
    g_vk.has_border_color = g_vk.has_border_color && fbc.customBorderColors && fbc.customBorderColorWithoutFormat;
    if (g_vk.has_border_color) { /* how many samplers may have a custom border color: as few as 32 */
        VkPhysicalDeviceCustomBorderColorPropertiesEXT cbp = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 cp2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &cbp};
        vkGetPhysicalDeviceProperties2(g_vk.phys, &cp2);
        g_vk.border_color_max = cbp.maxCustomBorderColorSamplers;
    }
    /* FFmpeg's decoder makes views of its two plane pictures */
    VkPhysicalDeviceVulkan11Features f11 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .shaderDrawParameters = q11.shaderDrawParameters,
        .samplerYcbcrConversion = g_vk.video_family != ~0u && q11.samplerYcbcrConversion};
    g_vk.has_shader_draw_parameters = q11.shaderDrawParameters != 0;
    /* Enable mirror clamp and vertex shader Layer output when the device supports them. */
    g_vk.has_mirror_clamp = q12.samplerMirrorClampToEdge;
    /* SWR: ray-traced AO (dlss.c, ini ray_traced_ao): its extensions and features only when it is on and the GPU has
       them; buffer device addresses for the acceleration structures */
    int vk_rtao_probe(VkPhysicalDevice pd);
    int rtao = vk_rtao_probe(g_vk.phys);
    VkPhysicalDeviceVulkan12Features f12 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                            .pNext = &f11,
                                            .bufferDeviceAddress = rtao || vk_dlss_wanted() ? VK_TRUE : VK_FALSE, /* SWR: NGX uses it too */
                                            .samplerMirrorClampToEdge = q12.samplerMirrorClampToEdge,
                                            .timelineSemaphore = VK_TRUE,
                                            .shaderFloat16 = q12.shaderFloat16,
                                            .shaderOutputViewportIndex = q12.shaderOutputViewportIndex,
                                            .shaderOutputLayer = q12.shaderOutputLayer,
                                            .shaderSampledImageArrayNonUniformIndexing =
                                                q12.shaderSampledImageArrayNonUniformIndexing};
    /* shaders pick an indexed texture per invocation from an array (SNX_VKB_TEXARRAY) */
    g_shader_texture_arrays = q12.shaderSampledImageArrayNonUniformIndexing != 0;
    g_shader_float16 = q12.shaderFloat16 != 0 && !getenv("SWR_VK_NO_FP16"); /* SWR test: fp16 math widened to fp32 */
    g_shader_output_layer = q12.shaderOutputLayer != 0; /* ShaderLayer: a vertex or tessellation program's layer */
    g_shader_viewport_index = have.multiViewport ? 2 | (q12.shaderOutputViewportIndex ? 1 : 0) : 0;
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .pNext = &f12,
                                            .synchronization2 = VK_TRUE,
                                            .dynamicRendering = VK_TRUE,
                                            /* KIL demotes the lane; S2R queries its helper status */
                                            .shaderDemoteToHelperInvocation = VK_TRUE};
    void* chain = &f13;
    if (g_vk.has_divisor) {
        fdiv = (VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT){
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT,
            .pNext = chain,
            .vertexAttributeInstanceRateDivisor = VK_TRUE};
        chain = &fdiv;
        ext[next++] = VK_EXT_VERTEX_ATTRIBUTE_DIVISOR_EXTENSION_NAME;
    }
    if (g_vk.has_border_color) {
        fbc = (VkPhysicalDeviceCustomBorderColorFeaturesEXT){
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT,
            .pNext = chain,
            .customBorderColors = VK_TRUE,
            .customBorderColorWithoutFormat = VK_TRUE};
        chain = &fbc;
        ext[next++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
    }
    if (g_vk.has_xfb) {
        fxfb = (VkPhysicalDeviceTransformFeedbackFeaturesEXT){
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT,
            .pNext = chain,
            .transformFeedback = VK_TRUE};
        chain = &fxfb;
        ext[next++] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
    }
    VkPhysicalDeviceShaderClockFeaturesKHR fclock = {.sType =
                                                         VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_CLOCK_FEATURES_KHR,
                                                     .pNext = chain,
                                                     .shaderSubgroupClock = !!(g_shader_clock_scopes & 1),
                                                     .shaderDeviceClock = !!(g_shader_clock_scopes & 2)};
    if (g_shader_clock_scopes) {
        chain = &fclock;
        ext[next++] = VK_KHR_SHADER_CLOCK_EXTENSION_NAME;
    }
    VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR freconv = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR,
        .pNext = chain,
        .shaderMaximalReconvergence = VK_TRUE};
    if (g_shader_maximal_reconvergence) {
        chain = &freconv;
        ext[next++] = VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME;
    }
    PortabilityFeatures fport = qport;
    fport.pNext = chain;
    if (has_portability) chain = &fport;
    VkPhysicalDeviceAttachmentFeedbackLoopLayoutFeaturesEXT floop = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_FEATURES_EXT,
        .pNext = chain,
        .attachmentFeedbackLoopLayout = VK_TRUE};
    if (g_vk.has_feedback) {
        chain = &floop;
        ext[next++] = VK_EXT_ATTACHMENT_FEEDBACK_LOOP_LAYOUT_EXTENSION_NAME;
    }
    VkPhysicalDeviceAttachmentFeedbackLoopDynamicStateFeaturesEXT floop_dyn = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_FEATURES_EXT,
        .pNext = chain,
        .attachmentFeedbackLoopDynamicState = VK_TRUE};
    if (g_vk.has_feedback_dynamic) {
        chain = &floop_dyn;
        ext[next++] = VK_EXT_ATTACHMENT_FEEDBACK_LOOP_DYNAMIC_STATE_EXTENSION_NAME;
    }
    /* a barrier within a vkCmdBeginRendering pass needs this feature (VUID-vkCmdPipelineBarrier2-None-09553) */
    VkPhysicalDeviceDynamicRenderingLocalReadFeaturesKHR flocal = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_LOCAL_READ_FEATURES_KHR,
        .pNext = chain,
        .dynamicRenderingLocalRead = VK_TRUE};
    if (g_vk.has_local_read) {
        chain = &flocal;
        ext[next++] = VK_KHR_DYNAMIC_RENDERING_LOCAL_READ_EXTENSION_NAME;
    }
    /* the render enable's comparison of an occlusion query's count, made on the GPU (gpu/vk/query.c) */
    VkPhysicalDeviceConditionalRenderingFeaturesEXT fcond = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT,
        .pNext = chain,
        .conditionalRendering = VK_TRUE};
    if (g_vk.has_cond_render) {
        chain = &fcond;
        ext[next++] = VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
    }
    VkPhysicalDeviceProvokingVertexFeaturesEXT fprov = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT,
        .pNext = chain,
        .provokingVertexLast = VK_TRUE};
    if (g_vk.has_provoking_last) {
        chain = &fprov;
        ext[next++] = VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME;
    }
    VkPhysicalDevicePipelineRobustnessFeaturesEXT fpipeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_ROBUSTNESS_FEATURES_EXT,
        .pNext = chain,
        .pipelineRobustness = VK_TRUE};
    if (g_vk.has_vertex_robustness2) {
        chain = &fpipeline;
        ext[next++] = VK_EXT_PIPELINE_ROBUSTNESS_EXTENSION_NAME;
        ext[next++] = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;
    }
    VkPhysicalDeviceVertexInputDynamicStateFeaturesEXT fdvi = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_INPUT_DYNAMIC_STATE_FEATURES_EXT,
        .pNext = chain,
        .vertexInputDynamicState = VK_TRUE};
    if (g_vk.has_dyn_vi) {
        chain = &fdvi;
        ext[next++] = VK_EXT_VERTEX_INPUT_DYNAMIC_STATE_EXTENSION_NAME;
    }
    /* SWR (GitHub #131): RADV 26.3.0 / 26.3.1 give a fragment program that writes depth a "PS epilog" when the depth test
       enable is dynamic state (core in Vulkan 1.3, pipeline.c uses it), but create the epilogs' cache only when one of
       a few features is on, extendedDynamicState among them: the first such draw called through a NULL table in
       radv_shader_part_cache_get (MEASURED with Arch's 26.3.1 symbols: vkCmdDrawIndexed > radv_before_draw >
       radv_bind_ps_epilog > lookup_ps_epilog). 26.3.2 always creates it. Turning the feature on makes those versions
       create it too; it changes nothing else there. RADV 26.3.0 and 26.3.1 only (Mesa's driverVersion is
       VK_MAKE_VERSION(major, minor, patch)). SWR_VK_EDS1=1 = on with any RADV, =0 = off (tests) */
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT feds = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT,
        .pNext = chain,
        .extendedDynamicState = VK_TRUE};
    const char* eds_env = getenv("SWR_VK_EDS1");
    u32 mesa = g_vk.props.driverVersion;
    int eds_want = eds_env ? *eds_env == '1'
                           : VK_VERSION_MAJOR(mesa) == 26 && VK_VERSION_MINOR(mesa) == 3 && VK_VERSION_PATCH(mesa) <= 1;
    if (p12.driverID == VK_DRIVER_ID_MESA_RADV && eds_want) {
        SnxVkExtensions eds;
        snx_vk_device_extensions(g_vk.phys, &eds);
        if (snx_vk_extensions_has(&eds, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)) {
            chain = &feds;
            ext[next++] = VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME;
            LOG("vulkan: RADV: extended dynamic state feature on (its fragment epilog cache; GitHub #131)\n");
        }
        snx_vk_extensions_free(&eds);
    }
    /* SWR: pipeline binaries stored by the runtime (pipeline.c pb_*): AMD's Windows driver keeps nothing of its compiles in a
       VkPipelineCache, so every start compiled every pipeline again (LAS Recomp #509 / #540: 44-54 s each launch on an
       RX 6700 XT, 3 s with stored binaries). On AMD's drivers where VK_KHR_pipeline_binary and maintenance5 are there.
       SWR_VK_PIPELINE_BINARY=0 / 1 = off, or on with any driver that has them (tests) */
    VkPhysicalDevicePipelineBinaryFeaturesKHR fpb = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR, .pNext = chain, .pipelineBinaries = VK_TRUE};
    VkPhysicalDeviceMaintenance5FeaturesKHR fm5 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR, .pNext = &fpb, .maintenance5 = VK_TRUE};
    {
        const char* pe = getenv("SWR_VK_PIPELINE_BINARY");
        int want = pe && *pe ? *pe != '0'
                             : p12.driverID == VK_DRIVER_ID_AMD_PROPRIETARY || p12.driverID == VK_DRIVER_ID_AMD_OPEN_SOURCE;
        SnxVkExtensions pbe;
        snx_vk_device_extensions(g_vk.phys, &pbe);
        int have = snx_vk_extensions_has(&pbe, VK_KHR_PIPELINE_BINARY_EXTENSION_NAME) &&
                   snx_vk_extensions_has(&pbe, VK_KHR_MAINTENANCE_5_EXTENSION_NAME);
        snx_vk_extensions_free(&pbe);
        if (have) {
            VkPhysicalDevicePipelineBinaryFeaturesKHR q = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_FEATURES_KHR};
            VkPhysicalDeviceMaintenance5FeaturesKHR q5 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
                                                          .pNext = &q};
            VkPhysicalDeviceFeatures2 qf = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &q5};
            vkGetPhysicalDeviceFeatures2(g_vk.phys, &qf);
            VkPhysicalDevicePipelineBinaryPropertiesKHR pp = {
                .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_BINARY_PROPERTIES_KHR};
            VkPhysicalDeviceProperties2 qp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &pp};
            vkGetPhysicalDeviceProperties2(g_vk.phys, &qp);
            have = q.pipelineBinaries && q5.maintenance5;
            LOG("vulkan: pipeline binaries: feature %s, internal cache %u (control %u, prefers it %u, precompiled %u), "
                "compressed %u -> %s\n",
                have ? "yes" : "no", (u32)pp.pipelineBinaryInternalCache, (u32)pp.pipelineBinaryInternalCacheControl,
                (u32)pp.pipelineBinaryPrefersInternalCache, (u32)pp.pipelineBinaryPrecompiledInternalCache,
                (u32)pp.pipelineBinaryCompressedData,
                have && want ? "stored in shader_cache/vk_binaries.bin"
                : pe && *pe  ? "pipeline cache only (SWR_VK_PIPELINE_BINARY=0)"
                             : "pipeline cache only (not an AMD driver)");
        }
        g_vk.has_pbin = want && have;
        if (g_vk.has_pbin) {
            chain = &fm5;
            ext[next++] = VK_KHR_MAINTENANCE_5_EXTENSION_NAME;
            ext[next++] = VK_KHR_PIPELINE_BINARY_EXTENSION_NAME;
            /* (#102) another device setup: its own SPIR-V mark, so AMD's shader caches keep it apart from builds without */
            if (g_vk_spv_mark) g_vk_spv_mark += 0x10u;
        }
    }
    VkPhysicalDeviceFaultFeaturesEXT ffault = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT, .pNext = chain, .deviceFault = VK_TRUE};
    if (g_vk.has_fault) {
        chain = &ffault;
        ext[next++] = VK_EXT_DEVICE_FAULT_EXTENSION_NAME;
    }
    /* SWR: the GPU markers (vk_ck): AMD's by default on AMD (two small writes per pass, dispatch and submission), NVIDIA's
       checkpoints on NVIDIA (upstream leaves them off; a loss there said nothing about where, #168. MEASURED on an RTX 5070
       at about 460 FPS, 4 pairs: no cost, per draw neither) */
    if (!getenv("SWR_VK_NO_MARKERS")) {
        int snxvk_lost_starts(u32 vendor, u32 device, u32 driver); /* snxvk_glue.c */
        SnxVkExtensions ck;
        snx_vk_device_extensions(g_vk.phys, &ck);
        if (snx_vk_extensions_has(&ck, VK_AMD_BUFFER_MARKER_EXTENSION_NAME) &&
            (g_vk.props.vendorID == 0x1002 || getenv("SWR_VK_MARKERS"))) {
            g_vk_markers = 1;
            if (!g_ck_asked++) g_ck_lost = snxvk_lost_starts(g_vk.props.vendorID, g_vk.props.deviceID, g_vk.props.driverVersion);
            ext[next++] = VK_AMD_BUFFER_MARKER_EXTENSION_NAME;
        } else if (snx_vk_extensions_has(&ck, VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME)) {
            if (!g_ck_asked++) g_ck_lost = snxvk_lost_starts(g_vk.props.vendorID, g_vk.props.deviceID, g_vk.props.driverVersion);
            g_vk_markers = 2;
            ext[next++] = VK_NV_DEVICE_DIAGNOSTIC_CHECKPOINTS_EXTENSION_NAME;
        }
        snx_vk_extensions_free(&ck);
    }
    u32 nq = g_vk.compute_family == g_vk.gfx_family ? 1 : 2;
    if (g_vk.video_family != ~0u)
        qci[nq++] = (VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                              .queueFamilyIndex = g_vk.video_family,
                                              .queueCount = 1,
                                              .pQueuePriorities = prio};
    /* SWR: DLSS's device extensions and its feature chain (dlss.c) */
    vk_dlss_device_exts(g_vk.phys, ext, &next, (u32)(sizeof g_vk.dev_ext / sizeof g_vk.dev_ext[0]));
    { const void* vk_dlss_device_chain(const void* next); chain = (void*)vk_dlss_device_chain(chain); }
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .pNext = chain,
                              .queueCreateInfoCount = nq,
                              .pQueueCreateInfos = qci,
                              .enabledExtensionCount = next,
                              .ppEnabledExtensionNames = ext,
                              .pEnabledFeatures = &g_vk.feat};
    if (!VK_OK(vkCreateDevice(g_vk.phys, &dci, NULL, &g_vk.dev))) return 0;
    g_vk.gfx_queues = second ? 2 : 1;
    g_vk.dev_ext_n = next;
    g_vk.feat11 = f11;
    g_vk.feat12 = f12;
    g_vk.feat13 = f13;
    g_vk.feat11.pNext = &g_vk.feat12;
    g_vk.feat12.pNext = &g_vk.feat13;
    g_vk.feat13.pNext = NULL;
    g_vk.feat2 = (VkPhysicalDeviceFeatures2){
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &g_vk.feat11, .features = g_vk.feat};
    volkLoadDevice(g_vk.dev);
    pm_lock_announce(&g_vklock, "vulkan"); /* the device's calls, every thread's */
    vkGetDeviceQueue(g_vk.dev, g_vk.gfx_family, 0, &g_vk.gfx);
    vkGetDeviceQueue(g_vk.dev, g_vk.compute_family, second ? 1 : 0, &g_vk.compute);
    VmaVulkanFunctions vf = {.vkGetInstanceProcAddr = vkGetInstanceProcAddr,
                             .vkGetDeviceProcAddr = vkGetDeviceProcAddr};
    vk_mem_init(sparse_queue);
    /* VMA's blocks are 256 MiB at most already, and kept within a smaller cap */
    VmaAllocatorCreateInfo vai = {.physicalDevice = g_vk.phys,
                                  .device = g_vk.dev,
                                  .instance = g_vk.instance,
                                  .preferredLargeHeapBlockSize = g_vk.alloc_cap < (256ull << 20) ? g_vk.alloc_cap : 0,
                                  .vulkanApiVersion = VK_API_VERSION_1_3,
                                  .pVulkanFunctions = &vf,
                                  .flags = (has_budget ? VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT : 0) |
                                           (rtao ? VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT : 0)};
    if (!VK_OK(vmaCreateAllocator(&vai, &g_vk.vma))) return 0;
    vk_dlss_init();
    { void vk_dlss_xfb_decide(void); vk_dlss_xfb_decide(); } /* SWR: before the first shader is translated */
    ck_init(); /* SWR: the GPU markers' ring and buffer */
    LOG("vulkan: %s, Vulkan %u.%u.%u, driver %08x, graphics queue family %u, compute %u%s\n", g_vk.props.deviceName,
        VK_API_VERSION_MAJOR(g_vk.props.apiVersion), VK_API_VERSION_MINOR(g_vk.props.apiVersion),
        VK_API_VERSION_PATCH(g_vk.props.apiVersion), g_vk.props.driverVersion, g_vk.gfx_family, g_vk.compute_family,
        g_vk.compute_family != g_vk.gfx_family ? " (separate family)"
        : second                               ? " (a second queue)"
                                               : " (the graphics queue)");
    if (g_vk.has_feedback)
        LOG("vulkan: draws sample the color targets they render to in place (attachment feedback loops, %s, %s)\n",
            g_vk.has_feedback_dynamic ? "enabled by dynamic state" : "enabled per pipeline",
            g_vk.has_local_read ? "ordered by barriers within the pass" : "ordered by beginning the pass again");
    else
        LOG("vulkan: draws that sample a color target they render to read a copy of it (no attachment feedback "
            "loops)\n");
    LOG("vulkan: vertex layouts %s\n", g_vk.has_dyn_vi ? "set per draw (dynamic vertex input): pipelines don't depend on them"
                                                       : g_vk.has_dynamic_stride
                                                           ? "part of each pipeline (no dynamic vertex input), strides set per draw"
                                                           : "part of each pipeline with their strides (no dynamic vertex input or stride)");
    if (g_vk_spv_mark)
        LOG("vulkan: AMD's driver: shaders marked for this vertex input mode, so no cached pipeline of the other mode "
            "is used (#102)\n");
    return 1;
}

/* the swapchain destroyed. Its images' semaphores: a present may still wait on one after the device is idle (the
   presentation engine isn't covered by vkDeviceWaitIdle), so they go a swapchain later, when those presents are long
   done */
static void swapchain_retire(void) {
    static VkSemaphore retired[VK_SC_MAX];
    static u32 nretired;
    for (u32 i = 0; i < nretired; i++) vkDestroySemaphore(g_vk.dev, retired[i], NULL);
    nretired = 0;
    for (u32 i = 0; i < g_vk.sc_count; i++) retired[nretired++] = g_vk.sc_done[i];
    vk_ui_swapchain_gone();
    {
        void vk_hdr_swapchain_gone(void);
        vk_hdr_swapchain_gone(); /* SWR: HDR output's views of the images (hdr.c) */
    }
    vkDestroySwapchainKHR(g_vk.dev, g_vk.swapchain, NULL);
    g_vk.swapchain = VK_NULL_HANDLE;
    g_vk.sc_count = 0;
}

/* the window's surface made anew, its swapchain to follow: Android destroys a window's surface while the app is in
   the background, and the Vulkan surface on it is lost for good */
int vk_surface_recreate(void) {
    vk_rec_sync(); /* the device wait covers only what was submitted */
    vkDeviceWaitIdle(g_vk.dev);
    if (g_vk.swapchain) swapchain_retire();
    vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, NULL);
    g_vk.surface = VK_NULL_HANDLE;
    if (backend_vk_surface(g_vk.instance, &g_vk.surface)) {
        VkBool32 present = VK_FALSE; /* the queue chosen for the old surface, asked again for the new one */
        if (vkGetPhysicalDeviceSurfaceSupportKHR(g_vk.phys, g_vk.gfx_family, g_vk.surface, &present) == VK_SUCCESS &&
            present)
            return 1;
        WARN_LIMIT(4, "vulkan: the window's new surface can't be presented to from the graphics queue\n");
        return 0;
    }
    WARN_LIMIT(4, "vulkan: the window's surface could not be made again\n");
    return 0;
}

int vk_window_release(void) {
    int waited = 0;
    /* a thread that holds the renderer and doesn't let go (stuck on a lost device) must not keep the error unseen */
    while (!vk_trylock()) {
        if (++waited == 200) return 0;
        plat_sleep_ns(10000000);
    }
    vk_rec_sync();
    vkDeviceWaitIdle(g_vk.dev); /* a lost device answers at once */
    if (g_vk.swapchain) swapchain_retire();
    if (g_vk.surface) vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, NULL);
    g_vk.surface = VK_NULL_HANDLE;
    /* every hold of this thread's at once: it won't return to the callers that took them */
    t_vkdepth = 0;
    vk_let_go();
    return 1;
}

int vk_swapchain_create(int srgb) {
    if (g_opt_headless) return 0; /* no WSI calls, even on a resize/recreate path */
    VkSurfaceCapabilitiesKHR caps;
    VkResult cr = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(g_vk.phys, g_vk.surface, &caps);
    if (cr != VK_SUCCESS) { /* asked again on each present while it fails: said a few times */
        WARN_LIMIT(4, "vulkan: the window's surface could not be queried: %s (%d)\n", snx_vk_result_str(cr), (int)cr);
        if (cr == VK_ERROR_SURFACE_LOST_KHR) g_vk.sc_lost = 1;
        return 0;
    }
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        WARN("vulkan: the window's surface can't be drawn to by copies, which presenting needs\n");
        return 0;
    }
    int ww, wh; /* what presents compare against, whatever the surface makes of it */
    backend_window_size(&ww, &wh);
    /* Wayland: the swapchain decides, so the window's size */
    VkExtent2D ext = snx_vk_swap_extent(&caps, (VkExtent2D){ww > 0 ? (u32)ww : 0, wh > 0 ? (u32)wh : 0});
    if (!ext.width || !ext.height) return 0;

    /* 8-bit, in the encoding of the frames presented: a blit from an sRGB target to a UNORM image decodes the bytes,
       where the console's display shows them as they are */
    static const VkFormat srgb_formats[] = {VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_SRGB};
    static const VkFormat unorm_formats[] = {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
    VkSurfaceFormatKHR fmt;
    if (!(srgb && snx_vk_surface_format(g_vk.phys, g_vk.surface, srgb_formats, 2, &fmt)))
        snx_vk_surface_format(g_vk.phys, g_vk.surface, unorm_formats, 2, &fmt);
    {   /* SWR: HDR output (hdr.c): scRGB FP16, else HDR10 PQ, when hdr=1 and the display (HDR on) offers it */
        extern int g_vk_sc_hdr;
        int vk_hdr_wanted(void), vk_hdr_display_ok(void);
        int was = g_vk_sc_hdr;
        g_vk_sc_hdr = 0;
        if (vk_hdr_wanted() && !vk_hdr_display_ok()) {
            LOG_LIMIT(4, "vulkan: hdr=1 but display HDR is off for this display: SDR output\n");
        } else if (vk_hdr_wanted()) {
            u32 nf = 0;
            vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, NULL);
            VkSurfaceFormatKHR* fs = calloc(nf ? nf : 1, sizeof *fs);
            if (fs) vkGetPhysicalDeviceSurfaceFormatsKHR(g_vk.phys, g_vk.surface, &nf, fs);
            else nf = 0;
            /* SWR_HDR_PREFER=pq (tests): HDR10 PQ before scRGB, to check that path on a display that offers both */
            const char* pref = getenv("SWR_HDR_PREFER");
            int pq_first = pref && !strcmp(pref, "pq");
            for (int k = 1; k <= 2 && !g_vk_sc_hdr; k++)
                for (u32 i = 0, want = pq_first ? 3 - k : k; i < nf; i++)
                    if ((want == 1 && fs[i].format == VK_FORMAT_R16G16B16A16_SFLOAT &&
                         fs[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) ||
                        (want == 2 && fs[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
                         fs[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)) {
                        fmt = fs[i];
                        g_vk_sc_hdr = want;
                        break;
                    }
            free(fs);
            if (!g_vk_sc_hdr && !was)
                LOG_LIMIT(1, "vulkan: hdr=1 but the display offers no HDR format (is display HDR on?): SDR output\n");
        }
        if (g_vk_sc_hdr) srgb = 0; /* the HDR pass writes the swapchain; the frame goes to its own SDR image */
    }
    if (srgb && fmt.format != VK_FORMAT_B8G8R8A8_SRGB && fmt.format != VK_FORMAT_R8G8B8A8_SRGB) {
        LOG_LIMIT(1, "vulkan: the window has no sRGB format: frames in sRGB show darker\n");
    }

    /* vsync=1: FIFO, which every device has. Otherwise mailbox, else immediate, else FIFO all the same. Read once: the
       main thread's .ini reload writes it */
    int vsync = __atomic_load_n(&g_settings.vsync, __ATOMIC_RELAXED);
    u32 nm = 0;
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &nm, NULL);
    VkPresentModeKHR* ms = calloc(nm ? nm : 1, sizeof *ms);
    vkGetPhysicalDeviceSurfacePresentModesKHR(g_vk.phys, g_vk.surface, &nm, ms);
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
    for (u32 i = 0; i < nm && !vsync; i++)
        if (ms[i] == VK_PRESENT_MODE_MAILBOX_KHR) mode = ms[i];
    if (mode == VK_PRESENT_MODE_FIFO_KHR && !vsync)
        for (u32 i = 0; i < nm; i++)
            if (ms[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) mode = ms[i];
    free(ms);

    /* an image for each frame in flight beyond what the driver keeps: a frame's present waits in the recording ring
       (vk_rec_present) while the next frame acquires, which takes no wait, so with one image fewer it found none */
    u32 count = snx_vk_swap_image_count(&caps, VK_FRAMES, VK_SC_MAX);
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha)) /* the lowest one it has */
        alpha = (VkCompositeAlphaFlagBitsKHR)(caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
    /* frames are drawn upright: a display held other than its own way (a phone held wide) has its compositor turn
       them, where its current transform would say they come turned already */
    VkSurfaceTransformFlagBitsKHR transform = caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                  ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                  : caps.currentTransform;
    VkSwapchainKHR old = g_vk.swapchain;
    if (old) {
        vk_rec_sync();
        vkDeviceWaitIdle(g_vk.dev);
    }
    vk_rec_present_result(); /* the old swapchain's presents, all made (a retire drained the ring), say nothing of it */
    int vk_hdr_dump_usage(void);
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                   .surface = g_vk.surface,
                                   .minImageCount = count,
                                   .imageFormat = fmt.format,
                                   .imageColorSpace = fmt.colorSpace,
                                   .imageExtent = ext,
                                   .imageArrayLayers = 1,
                                   .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                                 (vk_hdr_dump_usage() && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)
                                                      ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0), /* SWR: hdr.c test dumps */
                                   .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
                                   .preTransform = transform,
                                   .compositeAlpha = alpha,
                                   .presentMode = mode,
                                   .clipped = VK_TRUE,
                                   .oldSwapchain = old};
    /* old is retired by the create, made or not: on any failure it goes too, and the next present starts anew */
    VkSwapchainKHR sc;
    VkSemaphore done[VK_SC_MAX];
    u32 nimg = 0, ndone = 0;
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    cr = vkCreateSwapchainKHR(g_vk.dev, &ci, NULL, &sc);
    if (cr != VK_SUCCESS) { /* tried again on each present while it fails: said a few times */
        WARN_LIMIT(4, "vulkan: the swapchain could not be made: %s (%d)\n", snx_vk_result_str(cr), (int)cr);
        if (cr == VK_ERROR_SURFACE_LOST_KHR) g_vk.sc_lost = 1;
        if (old) swapchain_retire();
        return 0;
    }
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &nimg, NULL);
    if (nimg > VK_SC_MAX) WARN("vulkan: the swapchain has %u images, more than the %d taken\n", nimg, VK_SC_MAX);
    while (nimg <= VK_SC_MAX && ndone < nimg && VK_OK(vkCreateSemaphore(g_vk.dev, &si, NULL, &done[ndone]))) ndone++;
    if (nimg > VK_SC_MAX || ndone < nimg) {
        while (ndone) vkDestroySemaphore(g_vk.dev, done[--ndone], NULL);
        vkDestroySwapchainKHR(g_vk.dev, sc, NULL);
        if (old) swapchain_retire();
        return 0;
    }
    if (old) swapchain_retire();
    g_vk.swapchain = sc;
    g_vk.sc_extent = ext;
    g_vk.sc_win_w = ww;
    g_vk.sc_win_h = wh;
    g_vk.sc_srgb = fmt.format == VK_FORMAT_B8G8R8A8_SRGB || fmt.format == VK_FORMAT_R8G8B8A8_SRGB;
    g_vk.sc_format = fmt.format;
    g_vk.sc_turned = transform != caps.currentTransform;
    g_vk.sc_vsync = vsync;
    { int vk_hdr_wanted(void); g_vk.sc_hdr_opt = vk_hdr_wanted(); } /* SWR: HDR on or off in the menu remakes it (show()) */
    extern int g_vk_sc_hdr;
#if defined(__linux__) && !defined(__ANDROID__) /* Windows takes the display's values by itself: nothing is sent there, as before */
    if (g_vk_sc_hdr && g_vk.has_hdr_metadata && vkSetHdrMetadataEXT) {
        /* SWR: Wayland color management (Umbriel and others) only sees a client as HDR when its image description carries
           an HDR luminance range or mastering metadata: give the scRGB/HDR10 swapchain the display's peak and sRGB primaries */
        extern void vk_hdr_nits(int* paper, int* peak);
        int paper = 0, peak = 400;
        vk_hdr_nits(&paper, &peak);
        VkHdrMetadataEXT md = {.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT,
                               .displayPrimaryRed = {0.64f, 0.33f},
                               .displayPrimaryGreen = {0.30f, 0.60f},
                               .displayPrimaryBlue = {0.15f, 0.06f},
                               .whitePoint = {0.3127f, 0.3290f},
                               .maxLuminance = (float)peak,
                               .minLuminance = 0.005f,
                               .maxContentLightLevel = (float)peak,
                               .maxFrameAverageLightLevel = (float)peak};
        vkSetHdrMetadataEXT(g_vk.dev, 1, &sc, &md);
    }
#endif
    g_vk.sc_count = nimg;
    vkGetSwapchainImagesKHR(g_vk.dev, sc, &g_vk.sc_count, g_vk.sc_images);
    memcpy(g_vk.sc_done, done, sizeof done[0] * nimg);
    LOG("vulkan: swapchain %ux%u, %u images%s, %s\n", ext.width, ext.height, g_vk.sc_count,
        g_vk.sc_srgb ? ", sRGB" : "",
        mode == VK_PRESENT_MODE_MAILBOX_KHR     ? "mailbox"
        : mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate"
                                                : "fifo");
    return 1;
}

/* SWR: after a failed vk_init, so that it can be tried again (snxvk_glue.c: just after a driver reset the driver may still
   refuse). A device that got as far as existing is left alone with what hangs on it. 0 = the start failed later than that */
static int g_vk_init_ok;
int vk_init_undo(void) {
    if (g_vk_init_ok) return 0;
    if (g_vk.instance && !g_vk.dev) {
        if (g_vk.surface) vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, NULL);
        if (g_vk.debug) vkDestroyDebugUtilsMessengerEXT(g_vk.instance, g_vk.debug, NULL);
        vkDestroyInstance(g_vk.instance, NULL);
    } else if (g_vk.surface && !g_vk.swapchain) {
        vkDestroySurfaceKHR(g_vk.instance, g_vk.surface, NULL); /* a window has one at a time */
    }
    memset(&g_vk, 0, sizeof g_vk);
    return 1;
}

int vk_init(void) {
    pm_init(&g_vklock);
    if (g_opt_headless) {
        /* Load libvulkan/vulkan-1 directly, or the driver the program's folders carry (an Apple app's MoltenVK): no SDL
           video driver or headless-surface extension is needed. */
        void* own = backend_vk_driver();
        if (own) volkInitializeCustom((PFN_vkGetInstanceProcAddr)own);
        else if (!VK_OK(volkInitialize())) return 0;
    } else {
        PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)backend_vk_loader();
        if (!gipa) {
            WARN("vulkan: no Vulkan loader (is a Vulkan driver installed?)\n");
            return 0;
        }
        volkInitializeCustom(gipa);
    }
    vk_renderdoc_load(); /* its capture layer is enabled when the instance is created */
    if (!create_instance()) return 0;
    if (!g_opt_headless && !backend_vk_surface(g_vk.instance, &g_vk.surface)) {
        WARN("vulkan: the window backend could not create a surface\n");
        return 0;
    }
    {   /* SWR_VK_TEST_NOSTART=N (tests): the first N tries find no device */
        static int fail = -1;
        if (fail < 0) fail = getenv("SWR_VK_TEST_NOSTART") ? atoi(getenv("SWR_VK_TEST_NOSTART")) : 0;
        if (fail > 0) { fail--; WARN("vulkan: TEST: no device\n"); return 0; }
    }
    if (!create_device()) return 0;
    return g_vk_init_ok = g_opt_headless ? 1 : vk_swapchain_create(0);
}
