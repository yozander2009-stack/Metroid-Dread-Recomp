/* SwitchRecomp: FSR ([Graphics] upscaler=fsr1, upscale_quality) on native Vulkan, as gpu_gl.c's FSR block (the OpenGL
   renderer), which explains it: the 3D picture is drawn smaller than the output and upscaled by AMD FSR 1 (runtime/fsr/fsr1.glsl)
   before the game draws its HUD over it, so the HUD, text, menus and videos keep the full size.
   Dread draws its 3D picture into full-size targets (the G-buffer, the HDR targets, their depth: Surf.lo, at the
   resolution scale times g_vk_lo), then composites it (bloom, tone mapping) into the presented 8-bit target in one draw
   and draws the HUD on that. With FSR that one draw goes into a small copy of the presented target (g_tmp); FXAA, if
   on, runs there; EASU enlarges it and RCAS sharpens it into the presented target itself.
   SWR, HDR from the game's tone map (tonemap.c): the presented target is RGBA16F with highlights above 1, and so is the
   small copy. Its passes then run on RGBA16F images, on the values brought into 0..1 by x / (1 + x) (fsr1_fold.frag)
   and unfolded by the last of them (fsr1_{easu,rcas}_hdr_spv.h), as FXAA, EASU and RCAS are made for 0..1. */
#include "nx/gpu/vk/vk.h"
#include <math.h>
#include "nx/gpu/vk/hdr_spv.h"
#include "nx/gpu/vk/fsr1_easu_spv.h"
#include "nx/gpu/vk/fsr1_rcas_spv.h"
#include "nx/gpu/vk/fsr1_easu16_spv.h"
#include "nx/gpu/vk/fsr1_rcas16_spv.h"
#include "nx/gpu/vk/fsr1_fxaa_spv.h"
#include "nx/gpu/vk/fsr1_fold_spv.h"
#include "nx/gpu/vk/fsr1_easu_hdr_spv.h"
#include "nx/gpu/vk/fsr1_rcas_hdr_spv.h"
#include "nx/gpu/vk/fsr1_easu16_hdr_spv.h"
#include "nx/gpu/vk/fsr1_rcas16_hdr_spv.h"
#include "nx/runtime/platform/log.h"

extern float swr_fsr_lo(void);    /* gpu_gl.c: render size / output size for the settings, 1 = off */
extern float swr_fsr_sharp(void); /* gpu_gl.c: RCAS's strength for the sharpening setting */
extern int g_shader_float16;     /* device.c */
extern int g_opt_aa;
void vk_hdr_nits(int* paper, int* peak); /* SWR: hdr.c, paper white and the peak in use */
float vk_hdr_paper(void);                /* SWR: hdr.c, the UI white with HDR from the tone map */
int vk_hdr_ui_nits(void);                /* hdr.c: the HUD's and menus' white with HDR from the tone map */

static struct { u64 gva; u32 w, h, fkey; } g_known[32]; /* the 3D picture's targets, for one made again (surface.c) */
static int g_nknown;
static u64 g_pres[4]; /* the presented targets: never drawn small */
static int g_npres;
static u32 g_pw, g_ph;
static int g_failed;
static Surf g_tmp, g_up, g_aa, g_dz, g_fold; /* the small composite, EASU's output, the small picture after FXAA; a depth target of the
                                        presented size (vk_fsr_targets); SWR: the small composite folded (HDR) */
static VkImageView g_tmp_view;       /* g_tmp's bytes, without sRGB decoding */
static u64 g_redir, g_did;           /* the presented target the composite belongs to; the one upscaled this frame */
static int g_shown;
static u64 g_n;
enum { EASU, RCAS, FXAA, FOLD, EASU_HDR, RCAS_HDR, PROGS }; /* SWR: the last three for HDR from the tone map */
static VkDescriptorSetLayout g_dsl;
static VkPipelineLayout g_layout;
static VkSampler g_samp;
static struct { int prog; VkFormat fmt; VkPipeline p; } g_pipe[16];
static int g_npipe;

float vk_fsr_lo(void) { return g_failed ? 1.0f : swr_fsr_lo(); }
int vk_fsr_shown(void) { return g_shown; }
int vk_fsr_was_lo(u64 gva, u32 w, u32 h, u32 fkey) {
    for (int i = 0; i < g_nknown; i++)
        if (g_known[i].gva == gva && g_known[i].w == w && g_known[i].h == h && g_known[i].fkey == fkey) return 1;
    return 0;
}
static int presented(u64 gva) {
    for (int i = 0; i < g_npres; i++)
        if (g_pres[i] == gva) return 1;
    return 0;
}
void vk_fsr_present(Surf* src) {
    g_shown = src && ((g_did && g_did == src->gva) || vk_fsr3_done() == 1); /* sharpened (and smoothed) already; DLSS (2) doesn't sharpen */
    g_did = 0;
    if (!src || !src->is_rt || vk_rt_find(src->gva) != src) return; /* not a render target (a frame out of memory) */
    g_pw = src->w;
    g_ph = src->h;
    if (!presented(src->gva)) g_pres[g_npres < 4 ? g_npres++ : 3] = src->gva;
}

static void surf_free(Surf* s) {
    if (s->img) vk_defer_image(s->img, s->mem, s->att, s->att_linear);
    memset(s, 0, sizeof *s);
}
/* an image of our own, wrapped as a target the draws can use; not in the tables, so never found as one */
static int surf_make(Surf* s, VkFmt f, u32 fkey, u32 w, u32 h, u32 sw, u32 sh) {
    if (s->img && s->f.vk == f.vk && s->sw == sw && s->sh == sh && s->w == w && s->h == h) return 1;
    surf_free(s);
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                            .imageType = VK_IMAGE_TYPE_2D,
                            .format = f.vk,
                            .extent = {sw, sh, 1},
                            .mipLevels = 1,
                            .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | (f.depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                                                           : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) |
                                     (f.depth ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0),
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    if (!f.depth && g_vk.has_feedback) ii.usage |= VK_IMAGE_USAGE_ATTACHMENT_FEEDBACK_LOOP_BIT_EXT;
    VkViewFormats vf;
    vk_view_formats(&ii, &vf);
    if (!vk_image_create(&ii, &s->img, &s->mem)) {
        s->img = VK_NULL_HANDLE;
        return 0;
    }
    s->w = w;
    s->h = h;
    s->sw = sw;
    s->sh = sh;
    s->layers = s->levels = s->depth3d = 1;
    s->f = f;
    s->fkey = fkey;
    s->type = VK_IMAGE_VIEW_TYPE_2D;
    s->is_rt = 1;
    s->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = s->img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = f.vk,
                                .subresourceRange = {vk_aspect(&f), 0, 1, 0, 1}};
    return VK_OK(vkCreateImageView(g_vk.dev, &vi, NULL, &s->att));
}
int vk_fsr_own(const Surf* s) { return s == &g_tmp || s == &g_dz; }

static int blended_or_tested(const u32* r) { return (r[0x4D8] & 1) || (r[0x4B3] & 1) || (r[0x4E0] & 1); }

/* a depth-tested draw over the finished picture (Dread has some: solid things drawn on the presented target after a depth
   clear): g_dz takes the scene depth's (z) contents, enlarged, when that changed since */
static void dz_fill(Surf* z) {
    static VkImage was;
    static u64 from;
    static u32 gen;
    VkFormatProperties fp;
    if (was == g_dz.img && from == z->gva && gen == z->wgen) return;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, z->f.vk, &fp);
    if ((fp.optimalTilingFeatures & (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) !=
            (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT) || z->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
        LOG_LIMIT(1, "vulkan: FSR: a depth-tested draw over the finished picture, without the scene's depth\n");
        return;
    }
    if (was != g_dz.img)
        LOG_LIMIT(4, "vulkan: FSR: a depth-tested draw over the finished picture: depth %ux%u of its own\n", g_dz.sw, g_dz.sh);
    was = g_dz.img;
    from = z->gva;
    gen = z->wgen;
    vk_render_end();
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, z, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    vk_surf_use(cb, &g_dz, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_BLIT_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageAspectFlags a = vk_aspect(&z->f);
    VkImageBlit b = {.srcSubresource = {a, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {(i32)z->sw, (i32)z->sh, 1}},
                     .dstSubresource = {a, 0, 0, 1}, .dstOffsets = {{0, 0, 0}, {(i32)g_dz.sw, (i32)g_dz.sh, 1}}};
    rec_CmdBlitImage(cb, z->img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_dz.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
}
/* render.c, a draw's targets as the registers name them. The targets of a scene pass (a full-size HDR target among
   them, or the G-buffer's set) and its depth go to the 3D picture's size, once: 1 = the draw looks its textures up again.
   A depth of another size than the color target is replaced by one of ours (Dread's draws on the presented target keep the scene's
   depth bound with the test off; the pipelines keep the depth format they have without FSR). r NULL: a clear, which
   does its depth part apart then (vk_render_clear) */
int vk_fsr_targets(Surf** rt, Surf** zt, u32 n, const u32* r) {
    Surf* c = n ? rt[0] : NULL;
    if (!c || !g_npres) return 0;
    if (c->w == g_pw && c->h == g_ph) {
        int scene = n >= 4;
        for (u32 i = 0; i < n; i++)
            if (rt[i] && (rt[i]->fkey & 0xFFFF) == 0xE0) scene = 1; /* R11G11B10F */
        if (vk_fsr3_done()) { /* FSR 3 or DLSS made the scene full-size: what is drawn from it now is too */
            if (scene && n == 1 && c->lo && c->layers == 1 && !c->volume) {
                int keep = r && blended_or_tested(r);
                if (keep) LOG_LIMIT(4, "vulkan: upscaling: a blended draw into the small %llx after the scene\n", (unsigned long long)c->gva);
                if (vk_rt_lo(c, 0, keep)) return 1;
            }
            scene = 0;
        }
        if (scene) {
            int back = 0;
            for (u32 i = 0; i <= n; i++) {
                Surf* t = i < n ? rt[i] : *zt;
                if (t && !t->lo && t->twin) back |= vk_rt_lo(t, 1, 0); /* a new frame's scene is small again */
            }
            if (back) return 1;
            Surf* l[9];
            u32 k = 0;
            for (u32 i = 0; i <= n; i++) {
                Surf* t = i < n ? rt[i] : *zt;
                int dup = 0;
                if (!t || t->lo || t->w != c->w || t->h != c->h || t->layers != 1 || t->volume || presented(t->gva)) continue;
                for (u32 j = 0; j < k; j++) dup |= l[j] == t;
                if (!dup) l[k++] = t;
            }
            if (k) {
                if (!vk_rt_make_lo(l, k)) {
                    g_failed = 1; /* the next present goes back to the full size */
                    LOG("vulkan: FSR: no memory for the 3D picture's targets, off\n");
                    return 0;
                }
                for (u32 i = 0; i < k; i++)
                    if (g_nknown < 32 && !vk_fsr_was_lo(l[i]->gva, l[i]->w, l[i]->h, l[i]->fkey)) {
                        g_known[g_nknown].gva = l[i]->gva;
                        g_known[g_nknown].w = l[i]->w;
                        g_known[g_nknown].h = l[i]->h;
                        g_known[g_nknown++].fkey = l[i]->fkey;
                    }
                return 1;
            }
        }
    }
    if (r && *zt && (*zt)->lo != c->lo && ((*zt)->sw != c->sw || (*zt)->sh != c->sh)) {
        Surf* z = *zt;
        *zt = NULL;
        if (surf_make(&g_dz, z->f, z->fkey, c->w, c->h, c->sw, c->sh)) {
            if ((r[0x4B3] & 1) || (r[0x4E0] & 1)) dz_fill(z);
            g_dz.gva = z->gva;
            *zt = &g_dz;
        }
    }
    return 0;
}

/* render.c, the draw's textures known: 1 = it composites the 3D picture into the presented target, and is drawn into g_tmp
   instead; its depth is then the scene's own */
int vk_fsr_composite(Surf** rt, u32 n, const u32* r, int reads_lo) {
    Surf* p = n == 1 ? rt[0] : NULL;
    g_redir = 0;
    if (!reads_lo || vk_fsr3_done() || g_failed || !p || p->lo || p->layers != 1 || p->w != g_pw || p->h != g_ph || !presented(p->gva) ||
        blended_or_tested(r))
        return 0;
    if (p->f.vk != VK_FORMAT_R8G8B8A8_UNORM && p->f.vk != VK_FORMAT_R8G8B8A8_SRGB && p->f.vk != VK_FORMAT_B8G8R8A8_UNORM &&
        p->f.vk != VK_FORMAT_B8G8R8A8_SRGB && p->f.vk != VK_FORMAT_A8B8G8R8_UNORM_PACK32 && p->f.vk != VK_FORMAT_A8B8G8R8_SRGB_PACK32 &&
        !(p->tm_f16 && p->f.vk == VK_FORMAT_R16G16B16A16_SFLOAT)) /* SWR: HDR from the game's tone map (surface.c, tonemap.c) */
        return 0;
    VkViewport vp = vk_render_viewport(r);
    float x0 = vp.x, x1 = vp.x + vp.width, y0 = vp.height < 0 ? vp.y + vp.height : vp.y, y1 = vp.height < 0 ? vp.y : vp.y + vp.height;
    if (x0 > 1.0f || y0 > 1.0f || x1 - x0 < (float)p->sw * 0.98f || y1 - y0 < (float)p->sh * 0.98f) return 0; /* the whole picture only */
    float k = g_vk_scale * g_vk_lo;
    u32 w = (u32)((float)p->w * k + 0.5f), h = (u32)((float)p->h * k + 0.5f);
    VkImage was = g_tmp.img;
    if (!surf_make(&g_tmp, p->f, p->fkey, p->w, p->h, w ? w : 1, h ? h : 1)) return 0;
    if (g_tmp.img != was) {
        if (g_tmp_view) vk_defer_image(VK_NULL_HANDLE, VK_NULL_HANDLE, g_tmp_view, VK_NULL_HANDLE);
        g_tmp_view = VK_NULL_HANDLE;
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                    .image = g_tmp.img,
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                    .format = vk_srgb_as(p->f.vk, 0),
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if (!VK_OK(vkCreateImageView(g_vk.dev, &vi, NULL, &g_tmp_view))) {
            surf_free(&g_tmp);
            g_failed = 1;
            return 0;
        }
    }
    g_tmp.gva = p->gva; /* mirror mode and the HDR output (hdr.c) go by the address: they act on the presented target */
    g_tmp.lo = 1;
    g_redir = p->gva;
    rt[0] = &g_tmp;
    g_vk_ds = vk_surf_scale(&g_tmp);
    return 1;
}

static VkPipeline pipeline(int prog, VkFormat format) {
    for (int i = 0; i < g_npipe; i++)
        if (g_pipe[i].prog == prog && g_pipe[i].fmt == format) return g_pipe[i].p;
    if (g_npipe == 16) return VK_NULL_HANDLE;
    if (!g_layout) {
        VkDescriptorSetLayoutBinding b = {.binding = 0,
                                          .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                          .descriptorCount = 1,
                                          .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        VkDescriptorSetLayoutCreateInfo dci = {
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &b};
        VkPushConstantRange pc = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                          .setLayoutCount = 1,
                                          .pSetLayouts = &g_dsl,
                                          .pushConstantRangeCount = 1,
                                          .pPushConstantRanges = &pc};
        VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                   .magFilter = VK_FILTER_LINEAR,
                                   .minFilter = VK_FILTER_LINEAR,
                                   .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                   .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        if (!g_samp && !VK_OK(vkCreateSampler(g_vk.dev, &sci, NULL, &g_samp))) return VK_NULL_HANDLE;
        if (!g_dsl && !VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_dsl))) return VK_NULL_HANDLE;
        if (!VK_OK(vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_layout))) return VK_NULL_HANDLE;
    }
    const unsigned int* code[PROGS] = {g_fsr1_easu_frag, g_fsr1_rcas_frag, g_fsr1_fxaa_frag, g_fsr1_fold_frag, g_fsr1_easu_hdr_frag, g_fsr1_rcas_hdr_frag};
    const size_t len[PROGS] = {sizeof g_fsr1_easu_frag / 4, sizeof g_fsr1_rcas_frag / 4, sizeof g_fsr1_fxaa_frag / 4,
                               sizeof g_fsr1_fold_frag / 4, sizeof g_fsr1_easu_hdr_frag / 4, sizeof g_fsr1_rcas_hdr_frag / 4};
    const unsigned int* src = code[prog];
    size_t words = len[prog];
    if (g_shader_float16 && prog == EASU) src = g_fsr1_easu16_frag, words = sizeof g_fsr1_easu16_frag / 4; /* the same in 16-bit math */
    if (g_shader_float16 && prog == RCAS) src = g_fsr1_rcas16_frag, words = sizeof g_fsr1_rcas16_frag / 4;
    if (g_shader_float16 && prog == EASU_HDR) src = g_fsr1_easu16_hdr_frag, words = sizeof g_fsr1_easu16_hdr_frag / 4;
    if (g_shader_float16 && prog == RCAS_HDR) src = g_fsr1_rcas16_hdr_frag, words = sizeof g_fsr1_rcas16_hdr_frag / 4;
    VkShaderModule vs = vk_module_spv(g_hdr_out_vert, sizeof g_hdr_out_vert / 4), fs = vk_module_spv(src, words);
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
    VkPipelineDynamicStateCreateInfo ds = {.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
                                           .dynamicStateCount = 2u + (u32)g_vk.has_dyn_vi,
                                           .pDynamicStates = dyn};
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
    VkPipeline p = VK_NULL_HANDLE;
    int ok = vs && fs && VK_OK(vkCreateGraphicsPipelines(g_vk.dev, vk_pipeline_cache(), 1, &gci, NULL, &p));
    if (vs) vkDestroyShaderModule(g_vk.dev, vs, NULL);
    if (fs) vkDestroyShaderModule(g_vk.dev, fs, NULL);
    if (!ok) return VK_NULL_HANDLE;
    g_pipe[g_npipe].prog = prog;
    g_pipe[g_npipe].fmt = format;
    g_pipe[g_npipe++].p = p;
    return p;
}

/* one full-size pass from src (read through view) into dst (through att, its format fmt) */
static int pass(int prog, Surf* src, VkImageView view, Surf* dst, VkImageView att, VkFormat fmt, const float v[4]) {
    VkPipeline pipe = pipeline(prog, fmt);
    if (!pipe || !att || !view) return 0;
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, src, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    vk_surf_use(cb, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkDescriptorImageInfo di = {g_samp, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                               .dstBinding = 0,
                               .descriptorCount = 1,
                               .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                               .pImageInfo = &di};
    VkDescriptorSet set = vk_rec_new_set(g_dsl, 1, &wr);
    if (!set) return 0;
    VkExtent2D ext = {dst->sw, dst->sh};
    VkRenderingAttachmentInfo at = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                    .imageView = att,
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
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_layout, 0, 1, &set, 0, NULL);
    rec_CmdPushConstants(cb, g_layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, v);
    rec_CmdDraw(cb, 3, 1, 0, 0);
    rec_CmdEndRendering(cb);
    return 1;
}
/* dlss.c vk_feature_prepare: before the first upscaled frame, for an 8-bit presented target (Dread's) */
void vk_fsr_setup(void);
void vk_fsr_setup(void) {
    for (int i = g_opt_aa ? FXAA + 1 : FXAA; i-- > 0;) (void)pipeline(i, VK_FORMAT_R8G8B8A8_UNORM);
    int vk_hdr_wanted(void);
    if (vk_hdr_wanted()) /* the same on the RGBA16F images of HDR from the game's tone map */
        for (int i = PROGS; i-- > 0;)
            if (i != RCAS && (i != FXAA || g_opt_aa)) (void)pipeline(i, VK_FORMAT_R16G16B16A16_SFLOAT);
}
/* right after the composite: (FXAA,) EASU, RCAS into the presented target, which is returned */
Surf* vk_fsr_upscale(void) {
    Surf* p = g_redir ? vk_rt_find(g_redir) : NULL;
    void vk_feature_wait(void);
    g_redir = 0;
    if (!p) return NULL;
    vk_feature_wait();
    vk_render_end();
    VkFmt f8 = p->f;
    int hdr = p->tm_f16 && p->f.vk == VK_FORMAT_R16G16B16A16_SFLOAT; /* SWR: HDR from the game's tone map: float images, folded */
    f8.vk = hdr ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    VkFormat pf = vk_srgb_as(p->f.vk, 0);
    float v[4] = {0}, sharp = swr_fsr_sharp();
    Surf* src = &g_tmp;
    VkImageView view = g_tmp_view;
    int ok = 1;
    if (hdr) { /* v[2]: the fold of the peak (the tone map's most, gamma 2.2 over UI white or, in a video, paper white: the
                  present pass puts the frame's 1.0 at that, hdr.c) */
        int paper, peak;
        vk_hdr_nits(&paper, &peak);
        float m = powf((float)peak / (vk_tm_video() ? (float)paper : vk_hdr_paper()), 1.0f / 2.2f);
        v[2] = m / (1.0f + m);
        ok = surf_make(&g_fold, f8, 0, p->w, p->h, g_tmp.sw, g_tmp.sh) && pass(FOLD, src, view, &g_fold, g_fold.att, f8.vk, v);
        src = &g_fold;
        view = g_fold.att;
    }
    if (ok && g_opt_aa && surf_make(&g_aa, f8, 0, p->w, p->h, g_tmp.sw, g_tmp.sh) &&
        pass(FXAA, src, view, &g_aa, g_aa.att, f8.vk, v)) {
        src = &g_aa;
        view = g_aa.att;
    }
    v[0] = (float)p->w * g_vk_scale * g_vk_lo / (float)p->sw;
    v[1] = (float)p->h * g_vk_scale * g_vk_lo / (float)p->sh;
    if (sharp > 0.0f && surf_make(&g_up, f8, 0, p->w, p->h, p->sw, p->sh)) {
        ok = ok && pass(EASU, src, view, &g_up, g_up.att, f8.vk, v);
        v[0] = sharp;
        ok = ok && pass(hdr ? RCAS_HDR : RCAS, &g_up, g_up.att, p, vk_rt_attachment(p, 0), pf, v);
    } else
        ok = ok && pass(hdr ? EASU_HDR : EASU, src, view, p, vk_rt_attachment(p, 0), pf, v);
    vk_render_forget_state(); /* its pipelines and state, not a draw's: the next draw sets all again */
    if (!ok) {
        LOG_LIMIT(1, "vulkan: FSR: its passes can't be made on this GPU, off\n");
        g_failed = 1;
        return p;
    }
    g_did = p->gva;
    static int hdr_said; /* SWR: the first frame on HDR from the tone map too (its targets turn RGBA16F a frame later) */
    if (!g_n++ || (hdr && !hdr_said++))
        LOG("vulkan: FSR 1: the 3D picture %ux%u upscaled to %ux%u%s, sharpening %.2f%s\n", g_tmp.sw, g_tmp.sh, p->sw, p->sh,
            g_opt_aa ? " after FXAA" : "", sharp, hdr ? ", on HDR from the game's tone map (RGBA16F, x / (1 + x))" : "");
    return p;
}
