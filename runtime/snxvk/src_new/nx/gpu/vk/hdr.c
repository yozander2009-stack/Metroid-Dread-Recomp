/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 SwitchRecomp (this file is part of the GPL-3.0 ScarletNX fork) */
/* HDR output (ini hdr=1, Windows HDR on): the swapchain is FP16 scRGB (else HDR10 PQ). The frame is letterboxed into
   an SDR image as before, then one fullscreen pass (shaders/hdr_out.frag) writes it to the swapchain: normal content
   at paper white (ini hdr_paper_white, 0 = Windows' "SDR content brightness"), the brightest tones of the game's 3D
   picture expanded smoothly toward the peak (hdr_peak, 0 = the display's own). The HUD, menus, text and videos stay at
   paper white (which pixels are the 3D picture: below, at "SWR HDR: which pixels"). The game's tone mapping stays as it
   is: this is an SDR-to-HDR presentation, like Windows Auto HDR */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/hdr_spv.h"
#include "nx/gpu/vk/flash_spv.h"
#include "nx/gpu/vk/hdr_pic_spv.h"
#include "nx/runtime/platform/log.h"
#include "nx/gpu/renderer.h"
#include <stdio.h>

int g_vk_hdr_ext;   /* VK_EXT_swapchain_colorspace enabled on the instance (device.c) */
int g_vk_sc_hdr;    /* the swapchain: 0 SDR, 1 scRGB FP16, 2 HDR10 PQ (device.c) */
extern int g_opt_hdr, g_opt_hdr_paper, g_opt_hdr_peak, g_opt_aa, g_opt_sharp;   /* the runtime's .ini (g_opt_aa: FXAA, gpu_gl.c) */
extern int backend_hdr_display(int* on, int* peak, int* sdr); /* snxvk_glue.c: Windows HDR on, peak and SDR white (nits) */
extern int ov_is_open(void);                                   /* the runtime's in-game menu (ui.c vk_ov_draw) */
static int g_disp_peak, g_disp_sdr;                            /* the display's, from the last swapchain creation */
static int g_hdr_peak = 400, g_hdr_paper = 200;                /* nits in use (hdr_nits: the settings are live) */
/* SWR: the nits the settings ask for now; also for the game's tone map (tonemap.c, on the render thread) */
void vk_hdr_nits(int* paper, int* peak);
void vk_hdr_nits(int* paper, int* peak) {
    *peak = g_opt_hdr_peak > 0 ? g_opt_hdr_peak : g_disp_peak >= 200 ? g_disp_peak : 400;
    *paper = g_opt_hdr_paper > 0 ? g_opt_hdr_paper : g_disp_sdr > 0 ? g_disp_sdr : 200;
    if (*paper > *peak) *paper = *peak; /* white can't be brighter than the display goes */
}
static void hdr_nits(void) { vk_hdr_nits(&g_hdr_paper, &g_hdr_peak); }
/* SWR: with HDR from the game's tone map (tonemap.c) the HUD and menus have their own white: ini hdr_ui_brightness,
   0 = paper white; at most the peak. Videos stay at paper white (tonemap.c vk_tm_video) */
extern int g_opt_hdr_ui;
int vk_hdr_ui_nits(void);
int vk_hdr_ui_nits(void) {
    int paper, peak;
    vk_hdr_nits(&paper, &peak);
    int ui = g_opt_hdr_ui > 0 ? g_opt_hdr_ui : paper;
    return ui > peak ? peak : ui;
}

/* the white of what we draw ourselves on an HDR swapchain: our menu, the photo bar and notices (ui.c), the FPS counter and
   the speedrun timer (below). With HDR from the game's tone map the UI brightness, as the game's own HUD and menus */
float vk_hdr_paper(void) { return vk_tm_hdr_frame() ? (float)vk_hdr_ui_nits() : (float)g_hdr_paper; }

/* Windows only: Linux has no tested HDR path (its Play screen and menu don't offer it); hdr=1 there is ignored */
#ifdef _WIN32
int vk_hdr_wanted(void) { return g_opt_hdr && g_vk_hdr_ext; }
#else
int vk_hdr_wanted(void) {
    if (g_opt_hdr) LOG_LIMIT(1, "vulkan: hdr=1 ignored: HDR output is Windows-only\n");
    return 0;
}
#endif
/* where the expansion starts, in linear light 0..1 (0.75 = 88% in the display encoding): below it the picture is as in
   SDR. SWR_HDR_KNEE=x for tuning */
static float hdr_knee(void) {
    static float k = -1;
    if (k < 0) { const char* e = getenv("SWR_HDR_KNEE"); k = e ? (float)atof(e) : 0.75f; if (k < 0 || k > 0.95f) k = 0.75f; }
    return k;
}
/* SWR: device.c, at every swapchain creation with hdr=1: the display as Windows sees it now (the window may have moved
   to another display). 0 = Windows HDR is off there: SDR output, whatever formats the driver lists */
int vk_hdr_display_ok(void);
int vk_hdr_display_ok(void) {
    int on = 0, peak = 0, sdr = 0;
    int known = backend_hdr_display(&on, &peak, &sdr);
    if (getenv("SWR_TEST_HDR_OFF")) { known = 1; on = 0; } /* tests: as if Windows HDR were off for this display */
    if (getenv("SWR_TEST_HDR_ON")) { known = 1; on = 1; }  /* tests: the HDR path (dumps) while Windows HDR is off */
    static int last_on = -1, last_peak = -1, last_sdr = -1;
    g_disp_peak = peak;
    g_disp_sdr = sdr;
    hdr_nits();
    if (on != last_on || peak != last_peak || sdr != last_sdr)
        LOG("vulkan: display: Windows HDR %s, peak %d nits, SDR content brightness %d nits%s\n",
            !known ? "unknown" : on ? "on" : "off", peak, sdr, known ? "" : " (not readable: the swapchain formats decide)");
    last_on = on; last_peak = peak; last_sdr = sdr;
    return !known || on;
}
extern int swr_sharp(void);  /* gpu_gl.c: the setting, or light sharpening with TAA */
extern int g_opt_show_fps;                               /* FPS counter / performance overlay (main.c fps_overlay_rects) */
extern int g_opt_input_display;                         /* SWR: input display (perf_overlay.c, same rectangles) */
extern int fps_overlay_rects(int W, int H, int (*r)[5], int max);
extern void overlay_rgb(int code, float c[3]); /* main.c: sRGB colour of an overlay rectangle */
extern int overlay_lines(void);                /* main.c: seven-segment lines in the corner (FPS counter, speedrun timer) */
extern int g_opt_sr;                           /* speedrun.c: speedrun timer on */
extern volatile int g_skip_prompt;   /* SWR: "Hold (-) to skip" (main.c skip_hold_filter) */
extern volatile float g_skip_hold;
extern int ride_pass(void);          /* SWR: a ride is on that can be skipped: this pass runs, whatever else is off */
extern float ride_pic(void);         /* SWR: a skipped ride (rideskip.c): how much black lies over this picture, set in renderer.c show */
static int g_all_black;              /* SWR: this picture went out all black */
int vk_hdr_all_black(void) { int b = g_all_black; g_all_black = 0; return b; }
extern u64 plat_ns(void);
extern int skip_prompt_rgba(u8** px, int* w, int* h, int* tw);   /* gpu_gl.c: the prompt in the game's font */
static float g_ovl_alpha;
/* SWR: "Preparing shaders  42%" in the prompt's place while the pipelines of earlier runs and the recipes are made in
   the background (pipeline.c vk_pipeline_prepare): the game draws meanwhile, but its first scenes wait for some of
   them. Polled once per shown frame by vk_prep_poll (renderer.c show, before the frame decides on the present pass),
   shown once it has taken 0.5 s, faded like the prompt. Once done it is never polled again */
extern int prep_text_rgba(const char* s, u8** px, int* w, int* h, int* tw); /* gpu_gl.c: the line in the game's font */
static int g_prep_over, g_prep_on, g_prep_pct = -1, g_prep_shown, g_ovl_kind; /* kind: 0 the prompt, 1 the line */
static float g_prep_frac, g_prep_alpha, g_prep_bw;
static u64 g_prep_t0, g_prep_next;
void vk_prep_poll(void) {
    static RendererPrepare p; /* its notes are 12 KB: not on the stack */
    u64 now;
    if (g_prep_over) return;
    now = plat_ns();
    if (!g_prep_t0) {
        void vk_feature_prepare(void);
        vk_feature_prepare(); /* SWR: dlss.c, the enabled features' own pipelines in the background */
        g_prep_t0 = now;
    }
    if (now < g_prep_next) return;
    g_prep_next = now + 100000000ull;
    vk_pipeline_prepare(&p);
    if (p.done || now - g_prep_t0 > 300000000000ull) { /* 5 minutes: never longer, whatever the counts say */
        g_prep_over = 1;
        g_prep_on = 0;
        if (g_prep_shown)
            LOG("vulkan: shader preparation shown on screen until %.1f s (%u of %u pipelines)\n",
                (double)(now - g_prep_t0) / 1e9, p.pipes_made, p.pipes);
        return;
    }
    g_prep_frac = p.pipes ? (float)p.pipes_made / (float)p.pipes : 0.0f;
    if (g_prep_frac > 1.0f) g_prep_frac = 1.0f;
    g_prep_on = now - g_prep_t0 > 500000000ull || getenv("SWR_TEST_PREP_SHOW") != NULL;
    if (g_prep_on) g_prep_shown = 1;
}
/* the present pass runs for HDR output, anti-aliasing, the FPS counter or the skip prompt (renderer.c show) */
extern int swr_pic(float v[4]); /* gpu_gl.c: the picture step (colour filter, brightness, contrast, flash damping), 0 = all rows at their defaults */
extern void swr_flash_step(float fr[4]); /* gpu_gl.c: flash damping, once per presented frame */
/* SWR_TEST_HDR_DUMP=N[,N...]:prefix (tests): after the present pass of presents N, the swapchain image as sent to the
   display is copied out and written to <prefix><N>.raw: a 16-byte header (u32 width, height, mode 0 SDR / 1 scRGB FP16 /
   2 HDR10 PQ, paper white nits) then the pixels (8 bytes each for scRGB, 4 for the others). The present pass runs for
   every frame while it is set, so hdr=0 can be dumped as well */
static int g_dump_on = -1;
static u32 g_dump_at[16];
static int g_dump_n;
static char g_dump_prefix[512];
static VkBuffer g_dump_buf;
static VmaAllocation g_dump_mem;
static u8* g_dump_ptr;
static u32 g_dump_pending, g_dump_w, g_dump_h, g_dump_mode, g_dump_paper, g_dump_bpp;
static int dump_on(void) {
    if (g_dump_on >= 0) return g_dump_on;
    g_dump_on = 0;
    const char* e = getenv("SWR_TEST_HDR_DUMP");
    const char* c = e ? strchr(e, ':') : NULL;
    if (!c) return 0;
    for (const char* p = e; p < c && g_dump_n < 16;) {
        g_dump_at[g_dump_n++] = (u32)strtoul(p, (char**)&p, 10);
        if (*p == ',') p++;
        else break;
    }
    snprintf(g_dump_prefix, sizeof g_dump_prefix, "%s", c + 1);
    return g_dump_on = g_dump_n > 0;
}
static int dump_now(void) {
    if (!dump_on() || g_dump_pending) return 0;
    for (int i = 0; i < g_dump_n; i++)
        if (g_dump_at[i] == g_vk_present) return 1;
    return 0;
}
/* the copy made some presents ago: wait for it, write it (before the frame's command buffer is taken) */
static void dump_write(void) {
    if (!g_dump_pending || g_vk_present < g_dump_pending + 2) return;
    if (vk_rec_threaded()) vk_rec_sync();
    vk_finish();
    vmaInvalidateAllocation(g_vk.vma, g_dump_mem, 0, VK_WHOLE_SIZE);
    char path[600];
    snprintf(path, sizeof path, "%s%u.raw", g_dump_prefix, g_dump_pending);
    FILE* f = fopen(path, "wb");
    if (f) {
        u32 hd[4] = {g_dump_w, g_dump_h, g_dump_mode, g_dump_paper};
        fwrite(hd, 4, 4, f);
        fwrite(g_dump_ptr, (size_t)g_dump_w * g_dump_h * g_dump_bpp, 1, f);
        fclose(f);
        LOG("vulkan: HDR test dump %s (%ux%u, mode %u)\n", path, g_dump_w, g_dump_h, g_dump_mode);
    }
    g_dump_pending = 0;
}
int vk_hdr_dump_usage(void); /* device.c: the swapchain can be copied from while dumps are wanted */
int vk_hdr_dump_usage(void) { return dump_on(); }
int vk_present_pass_wanted(void) {
    float p[4];
    return g_vk_sc_hdr || dump_on() || ((g_opt_aa || swr_sharp() > 0) && !vk_fsr_shown()) || g_opt_show_fps || g_opt_input_display || g_opt_sr || g_skip_prompt || ride_pass() || g_ovl_alpha > 0 || swr_pic(p) ||
           g_prep_on || g_prep_alpha > 0;
}

static VkImage g_mid;
static VmaAllocation g_mid_mem;
static VkImageView g_mid_view;
static u32 g_mid_w, g_mid_h;
static VkFormat g_mid_fmt;
static VkDescriptorSetLayout g_dsl;
static VkPipelineLayout g_layout;
static VkDescriptorPool g_pool;
static VkDescriptorSet g_set;
static VkSampler g_samp;
static VkPipeline g_pipe, g_pipe_pic, g_pipe_dim; /* g_pipe_dim: only darkens what is there, by the blend constant.
                                                    SWR: g_pipe_pic = hdr_out.frag built with SWR_PICTURE (the picture step) */
static VkFormat g_pipe_fmt, g_pipe_pic_fmt, g_pipe_dim_fmt;
static VkImage g_ovl; /* SWR: the skip prompt image (1x1 clear until the font is ready) */
static VmaAllocation g_ovl_mem;
static VkImageView g_ovl_view;
static int g_ovl_w, g_ovl_h, g_ovl_tw, g_ovl_state; /* state: 0 none, 1 created, 2 uploaded */
static u8* g_ovl_px;
static VkBuffer g_fd_buf; /* SWR: flash damping's measure (shaders/flash.comp), read by the present pass (binding 2) */
static VmaAllocation g_fd_mem;
static VkPipelineLayout g_fd_layout;
static VkPipeline g_fd_pipe;
static int g_fd_failed;
/* SWR HDR: the presented image right after the game's 3D composite (g_pre) and as presented (g_fin), at its guest size */
static VkImage g_pre, g_fin;
static VmaAllocation g_pre_mem, g_fin_mem;
static VkImageView g_pre_view, g_fin_view;
static u32 g_cmp_w, g_cmp_h;
static float g_ui_map[4];             /* presented-image coordinates from swapchain pixels (shader ua..ud) */
static VkImage g_sc_img[VK_SC_MAX];
static VkImageView g_sc_view[VK_SC_MAX];

static int layout_make(void) {
    if (g_layout) return 1;
    VkDescriptorSetLayoutBinding b[5] = {{.binding = 0, /* SWR: also flash damping's measure (compute) */
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT},
                                         {.binding = 1, /* SWR: skip prompt */
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT},
                                         {.binding = 2, /* SWR: flash damping's measure */
                                          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT},
                                         {.binding = 3, /* SWR HDR: the presented image after the 3D composite */
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT},
                                         {.binding = 4, /* SWR HDR: the presented image as presented */
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT}};
    VkDescriptorSetLayoutCreateInfo dci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 5, .pBindings = b};
    /* SWR: + the picture step's 4 floats (hdr_pic_spv.h), + HDR's UI layer coordinates and amounts (7 floats) */
    VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 116};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 1,
                                      .pSetLayouts = &g_dsl,
                                      .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pc};
    VkDescriptorPoolSize size[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pci = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = size};
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                               .magFilter = VK_FILTER_LINEAR, /* FXAA samples between texels */
                               .minFilter = VK_FILTER_LINEAR,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
    if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_dsl))) return 0;
    if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_layout))) return 0;
    if (!VK_OK(vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_pool))) return 0;
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                      .descriptorPool = g_pool,
                                      .descriptorSetCount = 1,
                                      .pSetLayouts = &g_dsl};
    if (!VK_OK(vkAllocateDescriptorSets(g_vk.dev, &ai, &g_set))) return 0;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, /* SWR: flash damping's measure, 16 bytes */
                             .size = 16,
                             .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                             .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo bai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (!VK_OK(vmaCreateBuffer(g_vk.vma, &bi, &bai, &g_fd_buf, &g_fd_mem, NULL))) return 0;
    return VK_OK(vkCreateSampler(g_vk.dev, &sci, NULL, &g_samp));
}

/* SWR: flash damping's measure (ini flash_damping, shaders/flash.comp), made at its first use. 0 = not available */
static int flash_make(void) {
    if (g_fd_pipe) return 1;
    if (g_fd_failed) return 0;
    VkPushConstantRange pc = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 32};
    VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                      .setLayoutCount = 1,
                                      .pSetLayouts = &g_dsl,
                                      .pushConstantRangeCount = 1,
                                      .pPushConstantRanges = &pc};
    VkShaderModule cs = vk_module_spv(g_flash_comp, sizeof g_flash_comp / 4);
    int ok = cs && VK_OK(vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_fd_layout));
    if (ok) {
        VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                          .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                    .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                                                    .module = cs,
                                                    .pName = "main"},
                                          .layout = g_fd_layout};
        ok = VK_OK(vkCreateComputePipelines(g_vk.dev, vk_pipeline_cache(), 1, &ci, NULL, &g_fd_pipe));
    }
    if (cs) vkDestroyShaderModule(g_vk.dev, cs, NULL);
    if (!ok) {
        g_fd_pipe = VK_NULL_HANDLE;
        g_fd_failed = 1;
        LOG("vulkan: flash damping's compute pipeline failed: no damping\n");
    }
    return ok;
}

/* SWR: pic = 1, the pass with the picture step; 0, the pass as it was, so with every picture row off the same shader
   runs (another shader, even with the step skipped, can compile differently on some drivers); 2, the first shader with
   its colour ignored: the target times the blend constant (a skipped ride's fade) */
static int pipeline_make(VkFormat format, int pic) {
    VkPipeline* pipe = pic == 2 ? &g_pipe_dim : pic ? &g_pipe_pic : &g_pipe;
    VkFormat* pipe_fmt = pic == 2 ? &g_pipe_dim_fmt : pic ? &g_pipe_pic_fmt : &g_pipe_fmt;
    if (*pipe && *pipe_fmt == format) return 1;
    if (*pipe) vkDestroyPipeline(g_vk.dev, *pipe, NULL); /* the swapchain changed format: vk_finish ran */
    *pipe = VK_NULL_HANDLE;
    VkShaderModule vs = vk_module_spv(g_hdr_out_vert, sizeof g_hdr_out_vert / 4),
                   fs = pic == 1 ? vk_module_spv(g_hdr_pic_frag, sizeof g_hdr_pic_frag / 4)
                            : vk_module_spv(g_hdr_out_frag, sizeof g_hdr_out_frag / 4);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = 0xF};
    if (pic == 2)
        ba = (VkPipelineColorBlendAttachmentState){.blendEnable = VK_TRUE,
                                                   .srcColorBlendFactor = VK_BLEND_FACTOR_ZERO,
                                                   .dstColorBlendFactor = VK_BLEND_FACTOR_CONSTANT_COLOR,
                                                   .colorBlendOp = VK_BLEND_OP_ADD,
                                                   .srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO,
                                                   .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
                                                   .alphaBlendOp = VK_BLEND_OP_ADD,
                                                   .colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[4] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    u32 ndyn = 2;
    if (g_vk.has_dyn_vi) dyn[ndyn++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    if (pic == 2) dyn[ndyn++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;
    VkPipelineDynamicStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = ndyn, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &format};
    VkGraphicsPipelineCreateInfo gci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &ri,
                                        .stageCount = 2,
                                        .pStages = st,
                                        .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia,
                                        .pViewportState = &vp,
                                        .pRasterizationState = &rs,
                                        .pMultisampleState = &ms,
                                        .pColorBlendState = &cb,
                                        .pDynamicState = &ds,
                                        .layout = g_layout};
    int ok = vs && fs && VK_OK(vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &gci, NULL, pipe));
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    *pipe_fmt = format;
    if (!ok) *pipe = VK_NULL_HANDLE;
    return ok;
}

static VkImageView sc_view(VkImage sc) {
    for (u32 i = 0; i < VK_SC_MAX; ++i)
        if (g_sc_img[i] == sc) return g_sc_view[i];
    for (u32 i = 0; i < VK_SC_MAX; ++i)
        if (!g_sc_img[i]) {
            VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                         .image = sc,
                                         .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                         .format = g_vk.sc_format,
                                         .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            if (!VK_OK(vkCreateImageView(g_vk.dev, &vci, NULL, &g_sc_view[i]))) return VK_NULL_HANDLE;
            g_sc_img[i] = sc;
            return g_sc_view[i];
        }
    return VK_NULL_HANDLE;
}
void vk_hdr_swapchain_gone(void) {
    for (u32 i = 0; i < VK_SC_MAX; ++i) {
        if (g_sc_view[i]) vkDestroyImageView(g_vk.dev, g_sc_view[i], NULL);
        g_sc_view[i] = VK_NULL_HANDLE;
        g_sc_img[i] = VK_NULL_HANDLE;
    }
}

/* SWR HDR: which pixels are the game's 3D picture. Dread composites its post-processed 3D picture (a full-size
   R11G11B10F target) into the presented image in one draw, then blends its HUD layer over it and draws more HUD, menus,
   Game Over text and fades straight into it (MEASURED 2026-12-11 with SWR_HDR_TRACE, work-profiler\hdr071 runs hdr5/6:
   gameplay = composite, HUD layer, 18-25 HUD draws; cutscenes = composite + HUD draws that leave the picture as it is;
   Game Over = composite of an unlit picture + text; title and file select = their menus drawn into a float target,
   then the post chain). g_pre is the presented image right after the composite draw (copied at the next pass event,
   before anything else draws into it) and g_fin the image as presented: the HDR pass expands only pixels the two agree
   on. A frame without a lighting pass (a draw into a float target that reads the G-buffer) is not a 3D frame and is
   never expanded: menus, text and the title stay at paper white.
   SWR_HDR_UI=all = every pixel of every frame expanded (the old behaviour), SWR_HDR_UI=0 = nothing (tests).
   render.c / texture.c report each draw's sampled render targets (vk_hdr_note_tex, vk_hdr_pass) and each draw
   (vk_hdr_draw); SWR_HDR_TRACE=N,N,... logs what a frame did */
static int g_ui_mode = -2; /* 1 compare, 0 nothing expanded, 3 everything expanded */
static int ui_mode(void) {
    if (g_ui_mode == -2) {
        const char* e = getenv("SWR_HDR_UI");
        g_ui_mode = !e ? 1 : !strcmp(e, "0") ? 0 : !strcmp(e, "all") ? 3 : 1;
    }
    return g_ui_mode;
}
static struct { u64 dst, src; u32 w, h, fkey; } g_rd[64]; /* reads per target this frame, for the trace */
static int g_nrd;
static int rgba8(u32 fkey) { u32 f = fkey & 0xFFFF; return f == 0xD5 || f == 0xD6 || f == 0xCF || f == 0xD0; }
static u64 g_pend[16]; /* render targets the next draw samples, before its pass is known (texture.c) */
static int g_npend;
/* draws per target this frame: all, those that read the float 3D picture, those that read no render target at all
   ("direct": text, sprites, fades drawn straight into the target) */
static struct { u64 gva; u32 draws, e0, direct, direct_after; char seq[48]; } g_dc[16];
static int g_ndc, g_draw_flags; /* flags of the draw being set up: 1 read R11G11B10F, 2 read a render target */
static u64 g_draw_rt;
static u32 g_draw_fkey;
static int g_lit;      /* this frame had a lighting pass */
static u64 g_cap_rt;   /* a composite draw was just made into this target: copy it at the next pass event */
static u64 g_pre_rt;   /* g_pre holds this target as composited this frame */
static int g_cmp, g_scene_all; /* this frame's HDR pass: compare g_pre with g_fin / every pixel is the 3D picture */
static u64 g_shown;    /* this frame's presented surface */
/* SWR mirror mode ([Graphics] mirror=1, the runtime's svc_hid.c g_opt_mirror): the world drawn mirrored left-right, the
   HUD and text as they are. The composite draw above (the finished 3D picture: bloom, tone mapping, the game's own
   effects, after the scene point TAA/DLAA/AO use) is flipped in place in a frame with a lighting pass (or one that
   goes on from it without: svc_hid.c swr_mirror_picture), at the next pass
   event that is not another composite into the same target, or at the present: before the HUD layer, the HUD, menus and
   text are drawn into it. Videos, the title, file select and Game Over (no lighting pass) are never flipped, nor the
   game's menus (swr_game_menu: pause, map, options and dialogs have a lighting pass too). The same
   bookkeeping as the HDR output's runs while either is on (vk_hdr_track).
   The minimap: Dread draws it into its own target (1280x720 docked: the rooms, pp_minimap_nx, its icons, inside the
   draws' scissor box) and copies that onto the picture with a HUD program. In a present whose world was flipped and
   outside the game's menus (the map screen stays as it is), the scissor box of the pp_minimap_nx draw's target is
   flipped in place at the next pass into another target (render.c reports the draw: vk_mir_note) */
extern int g_opt_mirror;
extern volatile i32 g_vi_crop[4]; /* the game's crop of the presented buffer (gpu_gl.c) */
int vk_hdr_track(void);
int vk_hdr_track(void) { return g_vk_sc_hdr || g_opt_mirror; }
static u64 g_mir_rt;     /* the composite to flip */
static u32 g_mir_at;     /* the present it was drawn for */
static VkImage g_mir_tmp[2]; /* scratch copies: 0 the world, 1 the minimap */
static VmaAllocation g_mir_mem[2];
static u32 g_mir_w[2], g_mir_h[2];
static VkFormat g_mir_fmt[2];
static u64 g_mir_flips, g_mm_flips;
static u32 g_mir_done;               /* the present whose world was flipped */
static u64 g_mm_rt;                  /* the minimap's target, to flip at the next pass into another one */
static u32 g_mm_at;
static i32 g_mm_box[4];              /* guest texels x0 y0 x1 y1 */
static int g_mm_note;
static u32 g_mm_sx, g_mm_sy;
void vk_mir_note(int minimap, u32 sc_on, u32 sx, u32 sy);
void vk_mir_note(int minimap, u32 sc_on, u32 sx, u32 sy) { g_mm_note = minimap && sc_on; g_mm_sx = sx; g_mm_sy = sy; }
/* the box x0..x1, y0..y1 (host texels) of s mirrored left-right in place, through scratch copy k */
static void mir_flip_box(Surf* s, int k, i32 x0, i32 y0, i32 x1, i32 y1) {
    if (!s || !s->img || !s->sw || !s->sh) return;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (i32)s->sw) x1 = (i32)s->sw;
    if (y1 > (i32)s->sh) y1 = (i32)s->sh;
    if (x1 <= x0 || y1 <= y0) return;
    if (!g_mir_tmp[k] || g_mir_w[k] != s->sw || g_mir_h[k] != s->sh || g_mir_fmt[k] != s->f.vk) {
        if (g_mir_tmp[k]) vk_defer_image(g_mir_tmp[k], g_mir_mem[k], VK_NULL_HANDLE, VK_NULL_HANDLE);
        g_mir_tmp[k] = VK_NULL_HANDLE;
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = s->f.vk,
                                .extent = {s->sw, s->sh, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        if (!vk_image_create(&ii, &g_mir_tmp[k], &g_mir_mem[k])) {
            static int said;
            if (!said++) LOG("vulkan: mirror: no image for the flip (%ux%u)\n", s->sw, s->sh);
            g_mir_tmp[k] = VK_NULL_HANDLE;
            return;
        }
        g_mir_w[k] = s->sw; g_mir_h[k] = s->sh; g_mir_fmt[k] = s->f.vk;
    }
    VkImage tmp = g_mir_tmp[k];
    vk_render_end();
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    vk_barrier(cb, tmp, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
               VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageCopy cp = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffset = {x0, y0, 0},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffset = {x0, y0, 0},
                      .extent = {(u32)(x1 - x0), (u32)(y1 - y0), 1}};
    rec_CmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, tmp, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
    vk_barrier(cb, tmp, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vk_surf_use(cb, s, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .srcOffsets = {{x0, y0, 0}, {x1, y1, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .dstOffsets = {{x1, y0, 0}, {x0, y1, 1}}}; /* x mirrored, texel for texel */
    rec_CmdBlitImage(cb, tmp, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                     VK_FILTER_NEAREST);
    vk_surf_wrote(s);
}
static void mir_flip(Surf* s) {
    if (!s) return;
    /* the part that is shown: the target can be wider (widths are rounded up to 16) */
    i32 l = g_vi_crop[0], r = g_vi_crop[2], b = g_vi_crop[3], x0 = 0, x1 = (i32)s->sw;
    if (l >= 0 && r > l && r <= (i32)s->w && b <= (i32)s->h) {
        float k = (float)s->sw / (float)s->w;
        x0 = (i32)((float)l * k + 0.5f);
        x1 = (i32)((float)r * k + 0.5f);
    }
    mir_flip_box(s, 0, x0, 0, x1, (i32)s->sh);
    g_mir_done = g_vk_present;
    if (!g_mir_flips++)
        LOG("vulkan: mirror: the 3D picture is flipped (target %llx %ux%u)\n", (unsigned long long)s->gva, s->sw, s->sh);
}
void vk_hdr_note_tex(Surf* t);
void vk_hdr_note_tex(Surf* t) {
    if (!vk_hdr_track() || !t || g_npend == 16) return;
    Surf* r = vk_rt_find(t->gva);
    if (r) g_pend[g_npend++] = r->gva;
}
static void note_read(Surf* dst, Surf* src) {
    if (!dst || !src || dst == src) return;
    for (int i = 0; i < g_nrd; i++)
        if (g_rd[i].dst == dst->gva && g_rd[i].src == src->gva) return;
    if (g_nrd == 64) { memmove(g_rd, g_rd + 1, sizeof g_rd[0] * 63); g_nrd = 63; }
    g_rd[g_nrd].dst = dst->gva; g_rd[g_nrd].src = src->gva;
    g_rd[g_nrd].w = src->w; g_rd[g_nrd].h = src->h; g_rd[g_nrd].fkey = src->fkey;
    g_nrd++;
}
/* s (its whole image) into one of the compare images at their guest size, nearest texels: two copies of the same
   pixels come out equal */
static void cmp_copy(VkCommandBuffer cb, Surf* s, VkImage dst) {
    vk_surf_use(cb, s, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    vk_barrier(cb, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .srcOffsets = {{0, 0, 0}, {(i32)s->sw, (i32)s->sh, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .dstOffsets = {{0, 0, 0}, {(i32)g_cmp_w, (i32)g_cmp_h, 1}}};
    rec_CmdBlitImage(cb, s->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl,
                     VK_FILTER_NEAREST);
    vk_barrier(cb, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
}
void vk_hdr_pass(Surf* rt0); /* render.c, at each draw's (or clear's) pass: the reads noted since belong to rt0 */
void vk_hdr_pass(Surf* rt0) {
    if (g_mm_rt && (!rt0 || rt0->gva != g_mm_rt)) { /* SWR mirror mode: the minimap is finished */
        Surf* m = vk_rt_find(g_mm_rt);
        if (m && g_mm_at == g_vk_present && g_opt_mirror && m->w && m->h) {
            float sx = (float)m->sw / m->w, sy = (float)m->sh / m->h;
            mir_flip_box(m, 1, (i32)(g_mm_box[0] * sx), (i32)(g_mm_box[1] * sy), (i32)(g_mm_box[2] * sx + 0.5f),
                         (i32)(g_mm_box[3] * sy + 0.5f));
            if (!g_mm_flips++)
                LOG("vulkan: mirror: the minimap is flipped too (guest box %d,%d-%d,%d)\n", g_mm_box[0], g_mm_box[1], g_mm_box[2], g_mm_box[3]);
        }
        g_mm_rt = 0;
    }
    if (g_mir_rt) { /* SWR mirror mode: the composite, unless this draw is another composite into it */
        int again = 0;
        if (rt0 && rt0->gva == g_mir_rt && g_mir_at == g_vk_present)
            for (int i = 0; i < g_npend; i++) {
                Surf* s = vk_rt_find(g_pend[i]);
                if (s && s != rt0 && (s->fkey & 0xFFFF) == 0xE0) again = 1;
            }
        if (!again) {
            if (g_mir_at == g_vk_present && g_opt_mirror) mir_flip(vk_rt_find(g_mir_rt));
            g_mir_rt = 0;
        }
    }
    if (g_cap_rt) { /* the composite is drawn: keep a copy before anything else draws */
        Surf* p = vk_rt_find(g_cap_rt);
        g_cap_rt = 0;
        if (p && p->img && g_pre && p->w == g_cmp_w && p->h == g_cmp_h && ui_mode() == 1) {
            vk_render_end();
            cmp_copy(vk_cmd(), p, g_pre);
            g_pre_rt = p->gva;
        }
    }
    if (g_npend) g_draw_flags = 0; /* a pass begun again for the same draw (render.c feedback_order) keeps its flags */
    g_draw_rt = rt0 ? rt0->gva : 0;
    g_draw_fkey = rt0 ? rt0->fkey : 0;
    int gbuf = 0;
    for (int i = 0; i < g_npend; i++) {
        Surf* s = vk_rt_find(g_pend[i]);
        if (!s || s == rt0) continue;
        g_draw_flags |= 2 | ((s->fkey & 0xFFFF) == 0xE0 ? 1 : 0);
        gbuf |= rgba8(s->fkey);
        note_read(rt0, s);
    }
    g_npend = 0;
    if (rt0 && gbuf && (rt0->fkey & 0xFFFF) == 0xE0) g_lit = 1; /* lighting: the G-buffer read into a float target */
}
void vk_hdr_draw(void); /* render.c: the draw whose pass vk_hdr_pass saw is made */
void vk_hdr_draw(void) {
    if (!vk_hdr_track() || !g_draw_rt) return;
    int i = 0;
    while (i < g_ndc && g_dc[i].gva != g_draw_rt) i++;
    if (i == g_ndc && g_ndc < 16) {
        g_dc[g_ndc].gva = g_draw_rt; g_dc[g_ndc].draws = g_dc[g_ndc].e0 = g_dc[g_ndc].direct = g_dc[g_ndc].direct_after = 0;
        g_dc[g_ndc].seq[0] = 0;
        g_ndc++;
    }
    if (i < g_ndc) {
        if (g_dc[i].draws < sizeof g_dc[i].seq - 1) { /* the order, for the trace: E read the 3D picture, r another target, d none */
            g_dc[i].seq[g_dc[i].draws] = (g_draw_flags & 1) ? 'E' : (g_draw_flags & 2) ? 'r' : 'd';
            g_dc[i].seq[g_dc[i].draws + 1] = 0;
        }
        g_dc[i].draws++;
        if (g_draw_flags & 1) { g_dc[i].e0++; g_dc[i].direct_after = 0; }
        if (!(g_draw_flags & 2)) { g_dc[i].direct++; if (g_dc[i].e0) g_dc[i].direct_after++; }
    }
    /* the 3D picture composited into an 8-bit target (the presented one, in Dread): copied before the next draw */
    if ((g_draw_flags & 1) && rgba8(g_draw_fkey)) { g_cap_rt = g_draw_rt; g_pre_rt = 0; }
    if ((g_draw_flags & 1) && rgba8(g_draw_fkey) && g_opt_mirror) { /* SWR mirror mode: flipped at the next pass event */
        int swr_mirror_picture(int lit); /* svc_hid.c: not in the menus (the pause, map and options screens are lit too) */
        Surf* m = vk_rt_find(g_draw_rt);
        if (m && m->w >= 640 && m->h >= 360 && m->layers == 1 && swr_mirror_picture(g_lit)) { g_mir_rt = g_draw_rt; g_mir_at = g_vk_present; }
    }
    if (g_mm_note && g_opt_mirror && g_mir_flips && g_mir_done == g_vk_present && !g_mm_rt) { /* the minimap's pp_minimap_nx draw */
        int swr_game_menu(void);
        if (!swr_game_menu()) {
            g_mm_rt = g_draw_rt; g_mm_at = g_vk_present;
            g_mm_box[0] = (i32)(g_mm_sx & 0xFFFF); g_mm_box[2] = (i32)(g_mm_sx >> 16);
            g_mm_box[1] = (i32)(g_mm_sy & 0xFFFF); g_mm_box[3] = (i32)(g_mm_sy >> 16);
        }
    }
    g_mm_note = 0;
    g_draw_flags = 0;
}
int vk_fmap_on(void);
/* SWR_HDR_TRACE=N,N,... (tests): at those presents, log what the frame did (as SNX_FRAME_MAP does for one) */
static int hdr_trace(void) {
    static int n = -1;
    static u32 at[32];
    if (n < 0) {
        n = 0;
        const char* e = getenv("SWR_HDR_TRACE");
        for (const char* q = e; q && *q && n < 32;) {
            at[n++] = (u32)strtoul(q, (char**)&q, 10);
            if (*q == ',') q++;
            else break;
        }
    }
    for (int i = 0; i < n; i++)
        if (at[i] == g_vk_present) return 1;
    return vk_fmap_on();
}
/* the binding of each image the pass reads; bindings 3 and 4 fall back to the SDR image (never read then) */
static void set_write(void) {
    VkDescriptorImageInfo di[4] = {{g_samp, g_mid_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {g_samp, g_ovl_view ? g_ovl_view : g_mid_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {g_samp, g_pre_view ? g_pre_view : g_mid_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                   {g_samp, g_fin_view ? g_fin_view : g_mid_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkDescriptorBufferInfo dbi = {g_fd_buf, 0, VK_WHOLE_SIZE}; /* SWR: flash damping's measure */
    VkWriteDescriptorSet wr[5];
    for (int i = 0; i < 5; i++)
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_set, .dstBinding = (u32)i,
                                       .descriptorCount = 1,
                                       .descriptorType = i == 2 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       .pImageInfo = i < 2 ? &di[i] : i > 2 ? &di[i - 1] : NULL,
                                       .pBufferInfo = i == 2 ? &dbi : NULL};
    vkUpdateDescriptorSets(g_vk.dev, 5, wr, 0, NULL);
}
static int cmp_one(VkImage* img, VmaAllocation* mem, VkImageView* view, u32 w, u32 h) {
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (!VK_OK(vmaCreateImage(g_vk.vma, &ii, &ai, img, mem, NULL))) { *img = VK_NULL_HANDLE; return 0; }
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = *img,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vci, NULL, view))) {
        vmaDestroyImage(g_vk.vma, *img, *mem);
        *img = VK_NULL_HANDLE; *view = VK_NULL_HANDLE; return 0;
    }
    return 1;
}
/* the compare images at the presented image's guest size, made before the frame's command buffer is taken: a remake
   waits for every frame in flight, as vk_hdr_mid's does. 0 = they changed (this frame's copy is gone) or can't */
static int cmp_images(u32 w, u32 h) {
    static u32 fail_w, fail_h; /* no memory at this size: not tried (nor waited for) again until it changes */
    if (g_pre && g_fin && g_cmp_w == w && g_cmp_h == h) return 1;
    if (fail_w == w && fail_h == h) return 0;
    fail_w = fail_h = 0;
    if (g_pre || g_fin || g_mid) { /* g_mid: its set, written below, is in the frames in flight */
        if (vk_rec_threaded()) vk_rec_sync();
        vk_finish();
        if (g_pre) vk_defer_image(g_pre, g_pre_mem, g_pre_view, VK_NULL_HANDLE);
        if (g_fin) vk_defer_image(g_fin, g_fin_mem, g_fin_view, VK_NULL_HANDLE);
        g_pre = g_fin = VK_NULL_HANDLE; g_pre_view = g_fin_view = VK_NULL_HANDLE;
    }
    if (!cmp_one(&g_pre, &g_pre_mem, &g_pre_view, w, h) || !cmp_one(&g_fin, &g_fin_mem, &g_fin_view, w, h)) {
        if (g_pre) vk_defer_image(g_pre, g_pre_mem, g_pre_view, VK_NULL_HANDLE);
        g_pre = g_fin = VK_NULL_HANDLE; g_pre_view = g_fin_view = VK_NULL_HANDLE;
        fail_w = w; fail_h = h;
    } else {
        g_cmp_w = w; g_cmp_h = h;
    }
    if (g_mid) set_write();
    return 0;
}
/* renderer.c show, before the frame's command buffer is taken: what this frame's HDR pass does */
void vk_hdr_pick(Surf* src);
void vk_hdr_pick(Surf* src) {
    if (g_mir_rt) { /* SWR mirror mode: the composite was the frame's last draw */
        if (src && src->gva == g_mir_rt && g_mir_at == g_vk_present && g_opt_mirror) mir_flip(src);
        g_mir_rt = 0;
    }
    dump_write();
    g_npend = 0;
    g_cmp = g_scene_all = 0;
    g_shown = src ? src->gva : 0;
    /* HDR from the game's tone map (tonemap.c; vk_hdr_mid has just picked this frame's image) expands nothing: no compare */
    if (g_vk_sc_hdr && src && g_mid_fmt != VK_FORMAT_R16G16B16A16_SFLOAT) {
        int mode = ui_mode();
        if (mode == 1 && g_lit) {
            if (g_cap_rt == src->gva) g_scene_all = 1; /* the composite was its last draw */
            else if (g_pre_rt == src->gva) g_cmp = 1;
        }
        if (!cmp_images(src->w, src->h)) g_cmp = 0;
        if (hdr_trace()) {
            LOG("hdrtrace: present %u shown %llx %ux%u lit %d compare %d all %d\n", g_vk_present, (unsigned long long)src->gva,
                src->w, src->h, g_lit, g_cmp, g_scene_all);
            for (int i = 0; i < g_ndc; i++)
                LOG("hdrtrace:   draws into %llx: %u, %u read the 3D picture, %u read no render target (%u after it) %s\n",
                    (unsigned long long)g_dc[i].gva, g_dc[i].draws, g_dc[i].e0, g_dc[i].direct, g_dc[i].direct_after, g_dc[i].seq);
            for (int i = 0; i < g_nrd; i++)
                LOG("hdrtrace:   read %llx -> %llx %ux%u fmt=%x%s\n", (unsigned long long)g_rd[i].src, (unsigned long long)g_rd[i].dst,
                    g_rd[i].w, g_rd[i].h, g_rd[i].fkey, g_rd[i].dst == src->gva ? " (presented)" : "");
        }
        static int logged = -1;
        int now = g_cmp || g_scene_all || mode == 3;
        if (now != logged) {
            LOG("vulkan: HDR: %s\n", now ? "a 3D frame: its picture expanded, the HUD and menus kept at paper white"
                                         : "no 3D picture (menus, title, text): nothing expanded");
            logged = now;
        }
    }
    g_ndc = g_nrd = 0;
    g_lit = 0;
    g_cap_rt = g_pre_rt = 0;
}
/* renderer.c show: the presented surface's rectangle (sx, sy, sw, sh in image pixels, flips in transform bits 0/1)
   and where it lands in the swapchain-sized image (dx, dy, dw, dh) */
void vk_hdr_frame(Surf* src, u32 sx, u32 sy, u32 sw, u32 sh, i32 dx, i32 dy, u32 dw, u32 dh, u32 transform);
void vk_hdr_frame(Surf* src, u32 sx, u32 sy, u32 sw, u32 sh, i32 dx, i32 dy, u32 dw, u32 dh, u32 transform) {
    if (!g_cmp || !src || !src->sw || !src->sh || !dw || !dh) {
        g_cmp = 0;
        return;
    }
    /* swapchain pixel -> presented image pixel -> 0..1 over the presented surface */
    float kx = (float)sw / (float)dw, ky = (float)sh / (float)dh, x0 = (float)sx, y0 = (float)sy;
    if (transform & 1) { x0 += (float)sw; kx = -kx; }
    if (transform & 2) { y0 += (float)sh; ky = -ky; }
    g_ui_map[0] = (x0 - (float)dx * kx) / (float)src->sw;
    g_ui_map[1] = (y0 - (float)dy * ky) / (float)src->sh;
    g_ui_map[2] = kx / (float)src->sw;
    g_ui_map[3] = ky / (float)src->sh;
}

/* the SDR image the frame is letterboxed into while the swapchain is HDR: the swapchain's size, sRGB when the frame
   is (a blit between sRGB formats keeps the bytes, as the SDR path's blit to an sRGB swapchain does). NULL = can't */
static VkFormat vk_hdr_mid_format_of(VkFormat f) { return f == VK_FORMAT_R16G16B16A16_SFLOAT ? f : VK_FORMAT_R8G8B8A8_UNORM; }
VkImage vk_hdr_mid(int srgb) {
    /* SWR: HDR from the game's tone map (latched for this frame: renderer.c vk_tm_latch): the frame holds values above
       1 (still gamma 2.2 encoded), kept as floats. An sRGB frame keeps the bytes path below: a blit into a float image
       would decode it */
    VkFormat f = vk_tm_hdr_frame() && !srgb ? VK_FORMAT_R16G16B16A16_SFLOAT : srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    u32 w = g_vk.sc_extent.width, h = g_vk.sc_extent.height;
    if (g_mid && g_mid_w == w && g_mid_h == h && g_mid_fmt == f) return g_mid;
    if (!layout_make()) return VK_NULL_HANDLE;
    if (g_mid) {
        /* SWR: the present pass is queued on the recording thread now: the set it binds is rewritten below, so let
           every queued and submitted frame finish first (a size or format change only) */
        if (vk_rec_threaded()) vk_rec_sync();
        vk_finish();
        vk_defer_image(g_mid, g_mid_mem, g_mid_view, VK_NULL_HANDLE);
    }
    g_mid = VK_NULL_HANDLE;
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = f,
                            .extent = {w, h, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, /* read through a UNORM view: the bytes */
                            .usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (!VK_OK(vmaCreateImage(g_vk.vma, &ii, &ai, &g_mid, &g_mid_mem, NULL))) {
        g_mid = VK_NULL_HANDLE;
        return VK_NULL_HANDLE;
    }
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = g_mid,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = vk_hdr_mid_format_of(f), /* display-encoded bytes, sRGB image or not; SWR: floats */
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vci, NULL, &g_mid_view))) {
        vmaDestroyImage(g_vk.vma, g_mid, g_mid_mem);
        g_mid = VK_NULL_HANDLE;
        return VK_NULL_HANDLE;
    }
    if (!g_ovl) { /* SWR: the skip prompt, composed once on the CPU; uploaded by vk_hdr_resolve before its first use */
        if (!skip_prompt_rgba(&g_ovl_px, &g_ovl_w, &g_ovl_h, &g_ovl_tw)) {
            g_ovl_w = g_ovl_h = 1; g_ovl_tw = 0; g_ovl_px = calloc(1, 4);
        }
        VkImageCreateInfo oci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D,
                                 .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {(u32)g_ovl_w, (u32)g_ovl_h, 1},
                                 .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                                 .tiling = VK_IMAGE_TILING_OPTIMAL,
                                 .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo oai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (g_ovl_px && VK_OK(vmaCreateImage(g_vk.vma, &oci, &oai, &g_ovl, &g_ovl_mem, NULL))) {
            VkImageViewCreateInfo ovci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = g_ovl,
                                          .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = VK_FORMAT_R8G8B8A8_UNORM,
                                          .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            if (VK_OK(vkCreateImageView(g_vk.dev, &ovci, NULL, &g_ovl_view))) g_ovl_state = 1;
        }
    }
    set_write();
    g_mid_w = w;
    g_mid_h = h;
    g_mid_fmt = f;
    if (g_vk_sc_hdr)
        LOG("vulkan: HDR output %s, paper white %d nits%s, peak %d nits%s%s%s\n", g_vk_sc_hdr == 1 ? "scRGB" : "HDR10 (PQ)",
            g_hdr_paper, g_opt_hdr_paper > 0 ? "" : " (Windows' SDR content brightness)", g_hdr_peak,
            g_opt_hdr_peak > 0 ? "" : " (the display's)", g_opt_aa ? ", FXAA" : "",
            f == VK_FORMAT_R16G16B16A16_SFLOAT ? ", from the game's tone map" : "");
    else { /* SWR: the picture step as at this moment; gpu_gl.c logs each later change ("picture: ...") */
        float p[4];
        int pic = swr_pic(p);
        LOG("vulkan: present pass:%s%s%s%s\n", g_opt_aa ? " FXAA" : "", swr_sharp() > 0 ? " sharpening" : "",
            pic ? " picture" : "", g_opt_aa || swr_sharp() > 0 || pic ? "" : " overlays only");
    }
    return g_mid;
}

/* the SDR image (left in TRANSFER_DST, drawn) onto the swapchain image, which ends in PRESENT_SRC */
void vk_hdr_resolve(VkCommandBuffer cb, VkImage sc) {
    /* SWR: these go through the recording thread's ring (rec_Cmd*, record.c) like the rest of the frame, in order
       after it. They used to be made directly after draining the ring (vk_rec_sync) every frame: with FXAA that wait
       sometimes lasted 0.8-2.6 s (MEASURED 2026-10-22, stall-fxaa-1/2/5/7: all of it in this pass) */
    VkImageView view = sc_view(sc);
    if (!view || !pipeline_make(g_vk.sc_format, 0)) return;
    float pic[4];
    int tm_hdr = g_mid_fmt == VK_FORMAT_R16G16B16A16_SFLOAT; /* SWR: HDR made by the game's tone map (tonemap.c) */
    int picon = swr_pic(pic) && pipeline_make(g_vk.sc_format, 1); /* SWR: the picture step's own pipeline (tone-map HDR: on its HDR values, hdr_out.frag picture_hdr) */
    int damp = picon && pic[3] > 0.0f;
    /* SWR: flash damping's measure first (compute), then this pass; HDR output uses its mean luminance as well */
    int flash = (damp || g_vk_sc_hdr) && flash_make();
    vk_barrier(cb, g_mid, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | (flash ? VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT : 0),
               VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    hdr_nits(); /* before the measure too: a live change of paper white must reach both in the same frame */
    if (flash) {
        struct {
            float xf[4], fr[4];
        } fpc = {{0, 0, 1, 1}, {1e9f, 1.0f, 1e9f, 0}}; /* HDR only: measured, no damping (gain 1) */
        if (damp) swr_flash_step(fpc.fr);
        /* SWR: tone-map HDR: measured on the HDR values, in units of paper white: the frame's 1.0 is UI white (flash.comp) */
        fpc.fr[3] = tm_hdr ? (vk_tm_video() ? 1.0f : vk_hdr_paper() / (float)g_hdr_paper) : 0.0f;
        /* the last frame's present pass read the measure; this one rewrites it, then this frame's pass reads it */
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                               .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                               .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
        VkDependencyInfo d = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        rec_CmdPipelineBarrier2(cb, &d);
        rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_fd_pipe);
        rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_fd_layout, 0, 1, &g_set, 0, NULL);
        rec_CmdPushConstants(cb, g_fd_layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof fpc, &fpc);
        vk_ck_named(cb, "HDR: flash limit", 0, 0, 0);
        rec_CmdDispatch(cb, 1, 1, 1);
        VkMemoryBarrier2 mb2 = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                                .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                                .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                                .dstStageMask = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                                .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT};
        VkDependencyInfo d2 = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb2};
        rec_CmdPipelineBarrier2(cb, &d2);
    }
    vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
               VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    { /* SWR: live button icons changed: compose the prompt again (same size) and upload it again */
        extern unsigned prompts_generation(void); static unsigned gen; unsigned g = prompts_generation();
        if (g_ovl_kind == 0) { /* SWR: while the image holds the shader line, the prompt is composed again after it */
            if (g != gen && g_ovl_state == 2) {
                u8* px = NULL; int w, h, tw;
                if (skip_prompt_rgba(&px, &w, &h, &tw) && w == g_ovl_w && h == g_ovl_h) { free(g_ovl_px); g_ovl_px = px; g_ovl_tw = tw; g_ovl_state = 1; }
                else free(px);
            }
            gen = g;
        }
    }
    if (g_ovl_state >= 1) { /* SWR: the image shows the shader line while it is wanted (vk_prep_poll), then the prompt again */
        u8* px = NULL; int w, h, tw;
        if (g_prep_on || g_prep_alpha > 0) {
            int pct = (int)(g_prep_frac * 100.0f);
            if (g_ovl_kind != 1 || pct != g_prep_pct) {
                char t[48];
                snprintf(t, sizeof t, "Preparing shaders  %d%%", pct);
                if (prep_text_rgba(t, &px, &w, &h, &tw) && w == g_ovl_w && h == g_ovl_h) {
                    free(g_ovl_px); g_ovl_px = px; g_ovl_state = 1; g_ovl_kind = 1; g_prep_pct = pct;
                    if ((float)tw > g_prep_bw) g_prep_bw = (float)tw;
                } else free(px);
            }
        } else if (g_ovl_kind == 1) {
            if (skip_prompt_rgba(&px, &w, &h, &tw) && w == g_ovl_w && h == g_ovl_h) { free(g_ovl_px); g_ovl_px = px; g_ovl_tw = tw; g_ovl_state = 1; }
            else free(px);
            g_ovl_kind = 0;
        }
    }
    struct {
        float paper, peak, mode, aa, out_srgb, knee;
        float ox, oy, ow, oh, oa, hold, bx, by, bw, bh;
        float sharp; /* SWR: 0 off, else 0..1 (ini sharpening / 100) */
        float pic[4]; /* SWR: the picture step (gpu_gl.c swr_pic), all 0 = skipped */
        float ui[4], ui_on, amount; /* SWR HDR: presented-image coordinates, compare on, expansion amount */
        float apl;                  /* SWR HDR: 1 = the measure ran this frame (fades expansion out on bright pictures) */
        float gw;                   /* SWR, tone-map HDR: the game's white in the frame, (paper / UI)^(1/2.2), for the picture rows */
    } pc = {(float)g_hdr_paper, (float)g_hdr_peak, (float)g_vk_sc_hdr, g_opt_aa && !vk_fsr_shown() ? 1.0f : 0.0f, g_vk.sc_srgb ? 1.0f : 0.0f,
            hdr_knee()};
    /* nothing expanded behind our open menu; nothing either in a frame without a 3D picture */
    pc.amount = !ov_is_open() && (g_cmp || g_scene_all || ui_mode() == 3) ? 1.0f : 0.0f;
    if (g_vk_sc_hdr && g_cmp && g_fin) {
        Surf* f = vk_rt_find(g_shown);
        if (f && f->img && f->w == g_cmp_w && f->h == g_cmp_h) { /* the picture as presented, next to its copy after the composite */
            cmp_copy(cb, f, g_fin);
            memcpy(pc.ui, g_ui_map, sizeof pc.ui);
            pc.ui_on = 1.0f;
        } else pc.amount = 0.0f;
    }
    pc.sharp = swr_sharp() > 0 && !vk_fsr_shown() ? (float)swr_sharp() / 100.0f : 0.0f; /* SWR: tone-map HDR: hdr_out.frag cas_hdr */
    if (tm_hdr) { /* SWR: no expansion: decode gamma 2.2, the frame's 1.0 (UI white) at the UI brightness (hdr_out.frag) */
        pc.knee = -1.0f;
        if (!vk_tm_video()) pc.paper = (float)vk_hdr_ui_nits(); /* the white the tone map pass drew for */
        pc.gw = powf((float)g_hdr_paper / pc.paper, 1.0f / 2.2f);
    }
    if (picon) memcpy(pc.pic, pic, sizeof pic);
    if (!damp) pc.pic[3] = 0.0f;
    pc.apl = flash ? 1.0f : 0.0f;
    if (g_ovl_state == 1) { /* SWR: first use: the prompt image to the GPU, in this frame's commands */
        VkBuffer sb; u64 so; u64 n = (u64)g_ovl_w * g_ovl_h * 4;
        u8* dst = vk_stage(n, 16, &sb, &so);
        if (dst) {
            memcpy(dst, g_ovl_px, n);
            vk_barrier(cb, g_ovl, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
                       VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy cp = {.bufferOffset = so, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                                    .imageExtent = {(u32)g_ovl_w, (u32)g_ovl_h, 1}};
            rec_CmdCopyBufferToImage(cb, sb, g_ovl, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &cp);
            vk_barrier(cb, g_ovl, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                       VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                       VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            g_ovl_state = 2;
        }
    }
    { /* SWR: the prompt fades in and out like the OpenGL one (gpu_gl.c gpu_gl_skip_prompt) */
        static u64 last; u64 now = plat_ns(); float dt = last ? (float)(now - last) / 1e9f : 0; last = now;
        if (dt > 0.1f) dt = 0.1f;
        float want = g_skip_prompt ? 1.0f : 0.0f, step = dt * 8.0f > 1 ? 1 : dt * 8.0f;
        g_ovl_alpha += (want - g_ovl_alpha) * step; if (g_ovl_alpha < 0.01f && !g_skip_prompt) g_ovl_alpha = 0;
        g_prep_alpha += ((g_prep_on ? 1.0f : 0.0f) - g_prep_alpha) * step; if (g_prep_alpha < 0.01f && !g_prep_on) g_prep_alpha = 0;
        if (g_ovl_kind == 1) { /* SWR: the shader line, its progress as the prompt's hold bar */
            if (g_ovl_state == 2 && g_prep_alpha > 0) {
                float k = (float)g_vk.sc_extent.height / 1080.0f; if (k < 0.5f) k = 0.5f;
                float x = 48 * k, y = (float)(44 + 52 * overlay_lines()) * k;
                pc.ox = x - 2 * k; pc.oy = y - 4 * k; pc.ow = g_ovl_w * k; pc.oh = g_ovl_h * k; pc.oa = g_prep_alpha;
                pc.hold = g_prep_frac > 0.001f ? g_prep_frac : 0.001f; pc.bx = x; pc.by = y + 42 * k; pc.bw = g_prep_bw * k; pc.bh = 4 * k;
            }
        } else if (g_ovl_state == 2 && g_ovl_tw > 0 && g_ovl_alpha > 0) {
            float k = (float)g_vk.sc_extent.height / 1080.0f; if (k < 0.5f) k = 0.5f;
            float x = 48 * k, y = (float)(44 + 52 * overlay_lines()) * k;
            pc.ox = x - 2 * k; pc.oy = y - 4 * k; pc.ow = g_ovl_w * k; pc.oh = g_ovl_h * k; pc.oa = g_ovl_alpha;
            pc.hold = g_skip_hold; pc.bx = x; pc.by = y + 42 * k; pc.bw = g_ovl_tw * k; pc.bh = 4 * k;
        }
    }
    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = view,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = {{0, 0}, g_vk.sc_extent},
                          .layerCount = 1,
                          .colorAttachmentCount = 1,
                          .pColorAttachments = &at};
    VkViewport vp = {0, 0, (float)g_vk.sc_extent.width, (float)g_vk.sc_extent.height, 0, 1};
    VkRect2D sci = {{0, 0}, g_vk.sc_extent};
    rec_CmdBeginRendering(cb, &ri);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, picon ? g_pipe_pic : g_pipe);
    vk_set_vi(cb, NULL);
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sci);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 0, 1, &g_set, 0, NULL);
    rec_CmdPushConstants(cb, g_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    { /* SWR: a skipped ride: the picture fades to black and back (rideskip.c). All black is a clear, which needs no pipeline */
        float dim = ride_pic();
        /* made as the ride starts, before the first fade needs it */
        int faded = ride_pass() && pipeline_make(g_vk.sc_format, 2);
        g_all_black = 0;
        if (dim >= 1 || (dim >= 0.5f && !faded)) {
            VkClearAttachment ca = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {{{0, 0, 0, 1}}}};
            VkClearRect cr = {{{0, 0}, g_vk.sc_extent}, 0, 1};
            rec_CmdClearAttachments(cb, 1, &ca, 1, &cr);
            g_all_black = 1;
        } else if (dim > 0 && faded) {
            float k = 1 - dim;
            if (g_vk_sc_hdr == 1 || g_vk.sc_srgb) k = powf(k, 2.2f); /* the blend works on linear values there */
            float c[4] = {k, k, k, 1};
            rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_pipe_dim);
            rec_CmdSetBlendConstants(cb, c);
            rec_CmdDraw(cb, 3, 1, 0, 0);
        }
    }
    { /* SWR: the FPS counter and the speedrun timer as cleared rectangles over the picture, in the swapchain's encoding */
        int r[1024][5];
        int n = fps_overlay_rects((int)g_vk.sc_extent.width, (int)g_vk.sc_extent.height, r, 1024);
        /* SWR: consecutive rectangles of one colour go out as one clear (a text line is one colour): the performance
           overlay is several hundred rectangles */
        static VkClearRect crs[1024];
        VkClearAttachment ca = {VK_IMAGE_ASPECT_COLOR_BIT, 0, {{{0, 0, 0, 1}}}};
        int ncr = 0, cur = -1;
        for (int i = 0; i <= n; i++) {
            if (i == n || r[i][4] != cur) {
                if (ncr) rec_CmdClearAttachments(cb, 1, &ca, (u32)ncr, crs);
                ncr = 0;
                if (i == n) break;
                cur = r[i][4];
                ca.clearValue.color.float32[0] = ca.clearValue.color.float32[1] = ca.clearValue.color.float32[2] = 0.0f;
                if (r[i][4] == 1) {
                    float y[3] = {1.0f, 0.92f, 0.2f};
                    if (g_vk_sc_hdr) { /* the same yellow at paper white: scRGB 1.0 = 80 nits, HDR10 = PQ code values */
                        float lin[3] = {1.0f, 0.83f, 0.033f};
                        for (int k = 0; k < 3; k++) {
                            float n = lin[k] * vk_hdr_paper();
                            if (g_vk_sc_hdr == 1) y[k] = n / 80.0f;
                            else { /* BT.709 and BT.2020 differ little for a counter's yellow */
                                float l = powf(n / 10000.0f, 0.1593017578125f);
                                y[k] = powf((0.8359375f + 18.8515625f * l) / (1.0f + 18.6875f * l), 78.84375f);
                            }
                        }
                    }
                    else if (g_vk.sc_srgb) { y[1] = 0.83f; y[2] = 0.033f; }                  /* linear for an sRGB view */
                    ca.clearValue.color.float32[0] = y[0]; ca.clearValue.color.float32[1] = y[1]; ca.clearValue.color.float32[2] = y[2];
                } else if (r[i][4]) { /* SWR: speedrun timer colours (main.c overlay_rgb), encoded like the yellow above */
                    float c[3], l[3];
                    overlay_rgb(r[i][4], c);
                    for (int q = 0; q < 3; q++) /* HDR: gamma 2.2 at paper white, as the HUD and the menus */
                        l[q] = g_vk_sc_hdr ? powf(c[q], 2.2f) : c[q] <= 0.04045f ? c[q] / 12.92f : powf((c[q] + 0.055f) / 1.055f, 2.4f);
                    if (g_vk_sc_hdr == 1) { for (int q = 0; q < 3; q++) c[q] = l[q] * vk_hdr_paper() / 80.0f; }
                    else if (g_vk_sc_hdr == 2) { /* BT.709 -> BT.2020, PQ */
                        float b[3] = {0.6274f * l[0] + 0.3293f * l[1] + 0.0433f * l[2], 0.0691f * l[0] + 0.9195f * l[1] + 0.0114f * l[2],
                                      0.0164f * l[0] + 0.0880f * l[1] + 0.8956f * l[2]};
                        for (int q = 0; q < 3; q++) { float y = powf(b[q] * vk_hdr_paper() / 10000.0f, 0.1593017578125f);
                            c[q] = powf((0.8359375f + 18.8515625f * y) / (1.0f + 18.6875f * y), 78.84375f); }
                    } else if (g_vk.sc_srgb) { for (int q = 0; q < 3; q++) c[q] = l[q]; }
                    ca.clearValue.color.float32[0] = c[0]; ca.clearValue.color.float32[1] = c[1]; ca.clearValue.color.float32[2] = c[2];
                }
            }
            int x0 = r[i][0] < 0 ? 0 : r[i][0], y0 = r[i][1] < 0 ? 0 : r[i][1];
            int x1 = r[i][0] + r[i][2], y1 = r[i][1] + r[i][3];
            if (x1 > (int)g_vk.sc_extent.width) x1 = (int)g_vk.sc_extent.width;
            if (y1 > (int)g_vk.sc_extent.height) y1 = (int)g_vk.sc_extent.height;
            if (x1 <= x0 || y1 <= y0) continue;
            VkClearRect cr = {{{x0, y0}, {(u32)(x1 - x0), (u32)(y1 - y0)}}, 0, 1};
            crs[ncr++] = cr;
        }
    }
    rec_CmdEndRendering(cb);
    vk_render_forget_state(); /* its pipeline and state, not a draw's: the next draw sets all again */
    vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
}

/* SWR_TEST_HDR_DUMP: the image as the display gets it, our menu included (renderer.c show, after vk_ov_draw) */
void vk_hdr_dump(VkCommandBuffer cb, VkImage sc);
void vk_hdr_dump(VkCommandBuffer cb, VkImage sc) {
    if (!dump_now()) return;
    u32 w = g_vk.sc_extent.width, h = g_vk.sc_extent.height, bpp = g_vk.sc_format == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
    if (g_dump_buf && (g_dump_w != w || g_dump_h != h || g_dump_bpp != bpp)) {
        vk_defer_buffer(g_dump_buf, g_dump_mem);
        g_dump_buf = VK_NULL_HANDLE;
    }
    if (!g_dump_buf) {
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = (u64)w * h * bpp,
                                  .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
        VmaAllocationCreateInfo aci = {.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT,
                                       .usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST};
        VmaAllocationInfo info;
        if (VK_OK(vmaCreateBuffer(g_vk.vma, &bci, &aci, &g_dump_buf, &g_dump_mem, &info))) g_dump_ptr = info.pMappedData;
        else g_dump_buf = VK_NULL_HANDLE;
    }
    if (g_dump_buf) {
        vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                   VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_COPY_BIT,
                   VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy cp = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
        rec_CmdCopyImageToBuffer(cb, sc, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_dump_buf, 1, &cp);
        vk_barrier(cb, sc, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT, 0,
                   VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        g_dump_pending = g_vk_present ? g_vk_present : 1;
        g_dump_w = w; g_dump_h = h; g_dump_bpp = bpp; g_dump_mode = (u32)g_vk_sc_hdr; g_dump_paper = (u32)g_hdr_paper;
    }
}

/* ------------------------------------------------------------ SWR: the frame shrunk to its on-screen size
   A frame larger than its place in the window (resolution 2 and up) went there through one linear blit, which reads
   2x2 texels per window pixel: at 2x and more most of the frame was skipped rather than averaged, and edges aliased
   where the OpenGL renderer's were smooth (GitHub issue #17). vk_shrink draws the frame's rectangle into an image of
   exactly the on-screen size with shaders/shrink.frag (4x4 filtered taps per pixel, as gpu_gl.c's window pass does);
   renderer.c show then copies that 1:1, flip included. SWR_NO_SHRINK=1 = the single blit (tests) */
#include "nx/gpu/vk/shrink_spv.h"
static VkDescriptorSetLayout g_shr_dsl;
static VkPipelineLayout g_shr_layout;
static struct { VkFormat fmt; VkPipeline p; } g_shr_pipes[4]; /* one per format the frame comes in (RGBA8, sRGB; RGBA16F with HDR) */
static VkImage g_shr_img;
static VmaAllocation g_shr_mem;
static VkImageView g_shr_view;
static u32 g_shr_w, g_shr_h;
static VkFormat g_shr_fmt;

/* whether a frame of sw x sh going to a dw x dh place in the window is shrunk (more than 5% either way) */
int vk_shrink_wanted(u32 sw, u32 sh, u32 dw, u32 dh) {
    static int off = -1;
    if (off < 0) off = getenv("SWR_NO_SHRINK") != NULL;
    return !off && dw && dh && (sw * 20 > dw * 21 || sh * 20 > dh * 21);
}
/* a pipeline per format, kept: the frame's format changes while the game runs (HDR from the game's tone map turns the
   presented target into RGBA16F, HDR off turns it back), and this runs while show() records the frame's commands, where
   waiting for the GPU to destroy an old one (vk_finish) would submit them half made */
static VkPipeline shrink_pipeline(VkFormat format) {
    int at = 0;
    while (at < 4 && g_shr_pipes[at].p && g_shr_pipes[at].fmt != format) at++;
    if (at == 4) return VK_NULL_HANDLE;
    if (g_shr_pipes[at].p) return g_shr_pipes[at].p;
    if (!g_shr_layout) {
        VkDescriptorSetLayoutBinding b = {.binding = 0,
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        VkDescriptorSetLayoutCreateInfo dci = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                          .setLayoutCount = 1,
                                          .pSetLayouts = &g_shr_dsl,
                                          .pushConstantRangeCount = 1,
                                          .pPushConstantRanges = &pc};
        if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_shr_dsl))) return 0;
        if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_shr_layout))) return 0;
    }
    VkShaderModule vs = vk_module_spv(g_hdr_out_vert, sizeof g_hdr_out_vert / 4),
                   fs = vk_module_spv(g_shrink_frag, sizeof g_shrink_frag / 4);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2u + (u32)g_vk.has_dyn_vi, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &format};
    VkGraphicsPipelineCreateInfo gci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &ri,
                                        .stageCount = 2,
                                        .pStages = st,
                                        .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia,
                                        .pViewportState = &vp,
                                        .pRasterizationState = &rs,
                                        .pMultisampleState = &ms,
                                        .pColorBlendState = &cb,
                                        .pDynamicState = &ds,
                                        .layout = g_shr_layout};
    int ok = vs && fs && VK_OK(vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &gci, NULL, &g_shr_pipes[at].p));
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    g_shr_pipes[at].fmt = format;
    if (!ok) g_shr_pipes[at].p = VK_NULL_HANDLE;
    return g_shr_pipes[at].p;
}
/* the image of the on-screen size (format f), made or remade */
static int shrink_image(u32 w, u32 h, VkFormat f) {
    if (g_shr_img && g_shr_w == w && g_shr_h == h && g_shr_fmt == f) return 1;
    if (g_shr_img) vk_defer_image(g_shr_img, g_shr_mem, g_shr_view, VK_NULL_HANDLE); /* frames in flight may read it */
    g_shr_img = VK_NULL_HANDLE;
    g_shr_view = VK_NULL_HANDLE;
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = f,
                            .extent = {w, h, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (!VK_OK(vmaCreateImage(g_vk.vma, &ii, &ai, &g_shr_img, &g_shr_mem, NULL))) {
        g_shr_img = VK_NULL_HANDLE;
        return 0;
    }
    VkImageViewCreateInfo vci = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                 .image = g_shr_img,
                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                 .format = f,
                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!VK_OK(vkCreateImageView(g_vk.dev, &vci, NULL, &g_shr_view))) {
        vmaDestroyImage(g_vk.vma, g_shr_img, g_shr_mem);
        g_shr_img = VK_NULL_HANDLE;
        return 0;
    }
    g_shr_w = w;
    g_shr_h = h;
    g_shr_fmt = f;
    LOG("vulkan: the frame is shrunk to %ux%u on screen (averaged, not one blit)\n", w, h);
    return 1;
}
/* src's rectangle (sx, sy, sw, sh) drawn averaged into a dw x dh image, left in TRANSFER_SRC_OPTIMAL for the caller's
   1:1 blit: that image, or VK_NULL_HANDLE (then the caller blits as before) */
VkImage vk_shrink(VkCommandBuffer cb, Surf* src, u32 sx, u32 sy, u32 sw, u32 sh, u32 dw, u32 dh) {
    VkPipeline pipe = VK_NULL_HANDLE;
    if (!src || !src->att || src->f.depth || src->f.is_int || !layout_make() || !(pipe = shrink_pipeline(src->f.vk)) ||
        !shrink_image(dw, dh, src->f.vk))
        return VK_NULL_HANDLE;
    vk_surf_use(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    VkDescriptorImageInfo di = {g_samp, src->att, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstBinding = 0,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                               .pImageInfo = &di};
    VkDescriptorSet set = vk_rec_new_set(g_shr_dsl, 1, &wr);
    if (!set) return VK_NULL_HANDLE;
    vk_barrier(cb, g_shr_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_BLIT_BIT, 0, VK_IMAGE_LAYOUT_UNDEFINED,
               VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    struct {
        float ox, oy, kx, ky;
    } pc = {(float)sx, (float)sy, (float)sw / (float)dw, (float)sh / (float)dh};
    VkExtent2D ext = {dw, dh};
    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = g_shr_view,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = {{0, 0}, ext},
                          .layerCount = 1,
                          .colorAttachmentCount = 1,
                          .pColorAttachments = &at};
    VkViewport vp = {0, 0, (float)dw, (float)dh, 0, 1};
    VkRect2D sci = {{0, 0}, ext};
    rec_CmdBeginRendering(cb, &ri);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vk_set_vi(cb, NULL);
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sci);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_shr_layout, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, g_shr_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    vk_render_forget_state(); /* its pipeline and state, not a draw's: the next draw sets all again */
    vk_barrier(cb, g_shr_img, VK_IMAGE_ASPECT_COLOR_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
               VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
               VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    return g_shr_img;
}

/* ------------------------------------------------------------ SWR: bloom upsample ([Graphics] bloom_quality=1)
   A glow target at the game's own size drawn into dst (a copy at the size of the target that reads it, texture.c
   vk_rt_upsampled) with shaders/up.frag: a cubic B-spline, so the game's soft glow spreads over the screen without the
   blocky steps of one bilinear tap per pixel. As gpu_gl.c rt_upsampled. Pipelines per destination format */
#include "nx/gpu/vk/up_spv.h"
static VkDescriptorSetLayout g_up_dsl;
static VkPipelineLayout g_up_layout;
static VkPipeline g_up_pipe[4];
static VkFormat g_up_fmt[4];
static int g_up_n;
static VkPipeline up_pipeline(VkFormat format) {
    for (int i = 0; i < g_up_n; i++)
        if (g_up_fmt[i] == format) return g_up_pipe[i];
    if (g_up_n == 4) return VK_NULL_HANDLE;
    if (!g_up_layout) {
        VkDescriptorSetLayoutBinding b = {.binding = 0,
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        VkDescriptorSetLayoutCreateInfo dci = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                          .setLayoutCount = 1,
                                          .pSetLayouts = &g_up_dsl,
                                          .pushConstantRangeCount = 1,
                                          .pPushConstantRanges = &pc};
        if (!VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_up_dsl))) return VK_NULL_HANDLE;
        if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_up_layout))) return VK_NULL_HANDLE;
    }
    VkShaderModule vs = vk_module_spv(g_hdr_out_vert, sizeof g_hdr_out_vert / 4),
                   fs = vk_module_spv(g_up_frag, sizeof g_up_frag / 4);
    VkPipelineShaderStageCreateInfo st[2] = {
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main"},
        {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main"}};
    VkPipelineVertexInputStateCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                 .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkPipelineViewportStateCreateInfo vp = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1};
    VkPipelineRasterizationStateCreateInfo rs = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                 .polygonMode = VK_POLYGON_MODE_FILL,
                                                 .cullMode = VK_CULL_MODE_NONE,
                                                 .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                               .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState ba = {.colorWriteMask = 0xF};
    VkPipelineColorBlendStateCreateInfo cb = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &ba};
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VERTEX_INPUT_EXT};
    VkPipelineDynamicStateCreateInfo ds = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2u + (u32)g_vk.has_dyn_vi, .pDynamicStates = dyn};
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &format};
    VkGraphicsPipelineCreateInfo gci = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                        .pNext = &ri,
                                        .stageCount = 2,
                                        .pStages = st,
                                        .pVertexInputState = &vi,
                                        .pInputAssemblyState = &ia,
                                        .pViewportState = &vp,
                                        .pRasterizationState = &rs,
                                        .pMultisampleState = &ms,
                                        .pColorBlendState = &cb,
                                        .pDynamicState = &ds,
                                        .layout = g_up_layout};
    VkPipeline p = VK_NULL_HANDLE;
    int ok = vs && fs && VK_OK(vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &gci, NULL, &p));
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    if (!ok) return VK_NULL_HANDLE;
    g_up_fmt[g_up_n] = format;
    g_up_pipe[g_up_n++] = p;
    LOG_LIMIT(1, "vulkan: glow upsampled with a cubic B-spline (bloom_quality=1)\n");
    return p;
}
void vk_up_prepare(VkFormat f); /* dlss.c feature_make */
void vk_up_prepare(VkFormat f) { (void)up_pipeline(f); }
int vk_upsample_draw(Surf* src, Surf* dst) {
    void vk_feature_wait(void);
    if (!src || !dst || !src->att || !dst->att || !layout_make()) return 0;
    vk_feature_wait();
    VkPipeline pipe = up_pipeline(dst->f.vk);
    if (!pipe) return 0;
    vk_render_end(); /* outside the game's pass */
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    vk_surf_use(cb, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkDescriptorImageInfo di = {g_samp, src->att, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstBinding = 0,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                               .pImageInfo = &di};
    VkDescriptorSet set = vk_rec_new_set(g_up_dsl, 1, &wr);
    if (!set) return 0;
    struct {
        float tx, ty, ix, iy;
    } pc = {1.0f / (float)src->sw, 1.0f / (float)src->sh, 1.0f / (float)dst->sw, 1.0f / (float)dst->sh};
    VkExtent2D ext = {dst->sw, dst->sh};
    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = dst->att,
                                    .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                    .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                          .renderArea = {{0, 0}, ext},
                          .layerCount = 1,
                          .colorAttachmentCount = 1,
                          .pColorAttachments = &at};
    VkViewport vp = {0, 0, (float)dst->sw, (float)dst->sh, 0, 1};
    VkRect2D sci = {{0, 0}, ext};
    rec_CmdBeginRendering(cb, &ri);
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    vk_set_vi(cb, NULL);
    rec_CmdSetViewport(cb, 0, 1, &vp);
    rec_CmdSetScissor(cb, 0, 1, &sci);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_up_layout, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, g_up_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    vk_render_forget_state(); /* its pipeline and state, not a draw's: the next draw sets all again */
    return 1;
}
