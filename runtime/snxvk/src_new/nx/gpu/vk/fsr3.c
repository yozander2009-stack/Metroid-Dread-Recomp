/* SwitchRecomp: AMD FSR 3's upscaler ([Graphics] upscaler=fsr3) on native Vulkan. The passes are AMD's shaders, unchanged,
   from the FidelityFX SDK v1.1.4 (runtime/fsr/ffx-sdk-1.1.4, MIT; fsr3_spv.h holds them compiled); this file does what the SDK's
   ffx_fsr3upscaler.cpp and its Vulkan backend do around them: the images, the constants, the order of the passes. Only
   the upscaler: no frame generation.
   dlss.c calls it at the scene point (the scene drawn, before bloom and the post effects) with the scene, its depth and
   the motion vectors it makes for DLAA and TAA, and copies the result into the scene target's full-size image, so what
   follows works at the output's size (fsr.c). At upscale_quality=native both sizes are the same: anti-aliasing only. */
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/vk/fsr3_spv.h"
#include "nx/gpu/vk/fsr3.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/plat.h"
#include <math.h>

enum { ACC1, ACC2, LUMA1, LUMA2, INTER, SHCH, LOCKS, UP1, UP2, SPD, FDM1, LH1, LH2, ATOMIC, REACT, ZERO1, INFO, DMV, DDEPTH, RECON, RESULT, IMAGES };
enum { S_RENDER, S_HALF, S_OUT, S_ONE };
static const struct { VkFormat f; u8 size, mips; } g_def[IMAGES] = {
    [ACC1] = {VK_FORMAT_R8_UNORM, S_RENDER, 0},           [ACC2] = {VK_FORMAT_R8_UNORM, S_RENDER, 0},
    [LUMA1] = {VK_FORMAT_R16_SFLOAT, S_RENDER, 0},        [LUMA2] = {VK_FORMAT_R16_SFLOAT, S_RENDER, 0},
    [INTER] = {VK_FORMAT_R16_SFLOAT, S_RENDER, 0},        [SHCH] = {VK_FORMAT_R8_UNORM, S_HALF, 0},
    [LOCKS] = {VK_FORMAT_R8_UNORM, S_OUT, 0},             [UP1] = {VK_FORMAT_R16G16B16A16_SFLOAT, S_OUT, 0},
    [UP2] = {VK_FORMAT_R16G16B16A16_SFLOAT, S_OUT, 0},    [SPD] = {VK_FORMAT_R16G16_SFLOAT, S_HALF, 1},
    [FDM1] = {VK_FORMAT_R16_SFLOAT, S_HALF, 0},           [LH1] = {VK_FORMAT_R16G16B16A16_SFLOAT, S_RENDER, 0},
    [LH2] = {VK_FORMAT_R16G16B16A16_SFLOAT, S_RENDER, 0}, [ATOMIC] = {VK_FORMAT_R32_UINT, S_ONE, 0},
    [REACT] = {VK_FORMAT_R8G8B8A8_UNORM, S_RENDER, 0},    [ZERO1] = {VK_FORMAT_R8_UNORM, S_ONE, 0},
    [INFO] = {VK_FORMAT_R32G32B32A32_SFLOAT, S_ONE, 0},   [DMV] = {VK_FORMAT_R16G16_SFLOAT, S_RENDER, 0},
    [DDEPTH] = {VK_FORMAT_R32_SFLOAT, S_RENDER, 0},       [RECON] = {VK_FORMAT_R32_UINT, S_RENDER, 0},
    [RESULT] = {VK_FORMAT_UNDEFINED, S_OUT, 0}, /* the scene's format where the GPU can store to it */
};
static struct { VkImage img; VmaAllocation mem; VkImageView view, mip[6]; u32 mips; } g_im[IMAGES];
static u32 g_w, g_h, g_ow, g_oh;
static VkFormat g_out_fmt;
static struct { VkDescriptorSetLayout dsl; VkPipelineLayout pl; VkPipeline pipe; } g_ps[F3P_COUNT];
static VkSampler g_point, g_linear;
static int g_fresh, g_ready;
static u32 g_frame;
typedef struct {
    i32 render[2], prev_render[2], upscale[2], prev_upscale[2], max_render[2], max_upscale[2];
    float depth[4];
    float jitter[2], prev_jitter[2], mv_scale[2], downscale[2], mv_cancel[2];
    float tan_half_fov, phases, dt, delta_pre, meters, frame, velocity, reactive, shading, accum_add, min_disocc;
} Consts; /* cbFSR3UPSCALER_t */
static Consts g_c;
static u64 g_last_ns;

static void images_free(void) {
    for (int i = 0; i < IMAGES; i++) {
        if (g_im[i].view) vk_defer_image(VK_NULL_HANDLE, VK_NULL_HANDLE, g_im[i].view, VK_NULL_HANDLE);
        for (int k = 0; k < 6; k++)
            if (g_im[i].mip[k]) vk_defer_image(VK_NULL_HANDLE, VK_NULL_HANDLE, g_im[i].mip[k], VK_NULL_HANDLE);
        if (g_im[i].img) vk_defer_image(g_im[i].img, g_im[i].mem, VK_NULL_HANDLE, VK_NULL_HANDLE);
    }
    memset(g_im, 0, sizeof g_im);
    g_w = g_h = g_ow = g_oh = 0;
}
static int images(u32 w, u32 h, u32 ow, u32 oh, VkFormat scene) {
    if (g_w == w && g_h == h && g_ow == ow && g_oh == oh) return 1;
    images_free();
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, scene, &fp);
    g_out_fmt = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ? scene : VK_FORMAT_R16G16B16A16_SFLOAT;
    for (int i = 0; i < IMAGES; i++) {
        u32 a = 1, b = 1, m = 1;
        if (g_def[i].size == S_RENDER) a = w, b = h;
        else if (g_def[i].size == S_HALF) a = w / 2 ? w / 2 : 1, b = h / 2 ? h / 2 : 1;
        else if (g_def[i].size == S_OUT) a = ow, b = oh;
        if (g_def[i].mips)
            while ((a > b ? a : b) >> m) m++;
        VkFormat f = i == RESULT ? g_out_fmt : g_def[i].f;
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                .imageType = VK_IMAGE_TYPE_2D,
                                .format = f,
                                .extent = {a, b, 1},
                                .mipLevels = m,
                                .arrayLayers = 1,
                                .samples = VK_SAMPLE_COUNT_1_BIT,
                                .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                         VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ii, &ai, &g_im[i].img, &g_im[i].mem, NULL) != VK_SUCCESS) {
            g_im[i].img = VK_NULL_HANDLE;
            images_free();
            return 0;
        }
        g_im[i].mips = m;
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                    .image = g_im[i].img,
                                    .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                    .format = f,
                                    .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, m, 0, 1}};
        int ok = vkCreateImageView(g_vk.dev, &vi, NULL, &g_im[i].view) == VK_SUCCESS;
        for (u32 k = 0; g_def[i].mips && k < 6 && ok; k++) { /* a level the image doesn't have (a very small picture): its last */
            vi.subresourceRange.baseMipLevel = k < m ? k : m - 1;
            vi.subresourceRange.levelCount = 1;
            ok = vkCreateImageView(g_vk.dev, &vi, NULL, &g_im[i].mip[k]) == VK_SUCCESS;
        }
        if (!ok) {
            images_free();
            return 0;
        }
    }
    g_w = w;
    g_h = h;
    g_ow = ow;
    g_oh = oh;
    g_fresh = 1;
    return 1;
}

static VkDescriptorType kind(int what) {
    if (what == F3_CB_FSR3UPSCALER || what == F3_CB_SPD || what == F3_CB_RCAS) return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    switch (what) {
        case F3_UAV_DILATED_MOTION_VECTORS: case F3_UAV_DILATED_DEPTH: case F3_UAV_RECONSTRUCTED_PREV_NEAREST_DEPTH:
        case F3_UAV_FARTHEST_DEPTH: case F3_UAV_CURRENT_LUMA: case F3_UAV_SPD_GLOBAL_ATOMIC: case F3_UAV_FRAME_INFO:
        case F3_UAV_SPD_MIPS_LEVEL_0: case F3_UAV_SPD_MIPS_LEVEL_1: case F3_UAV_SPD_MIPS_LEVEL_2: case F3_UAV_SPD_MIPS_LEVEL_3:
        case F3_UAV_SPD_MIPS_LEVEL_4: case F3_UAV_SPD_MIPS_LEVEL_5: case F3_UAV_FARTHEST_DEPTH_MIP1: case F3_UAV_SHADING_CHANGE:
        case F3_UAV_DILATED_REACTIVE_MASKS: case F3_UAV_NEW_LOCKS: case F3_UAV_ACCUMULATION: case F3_UAV_LUMA_HISTORY:
        case F3_UAV_LUMA_INSTABILITY: case F3_UAV_INTERNAL_UPSCALED: case F3_UAV_UPSCALED_OUTPUT:
            return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    }
    return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
}
static int setup(void) {
    if (g_ready) return 1;
    static const VkFormat need[] = {VK_FORMAT_R8_UNORM, VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R32_UINT,
                                    VK_FORMAT_R32_SFLOAT, VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R32G32B32A32_SFLOAT};
    for (u32 i = 0; i < sizeof need / sizeof *need; i++) {
        VkFormatProperties fp;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, need[i], &fp);
        if (!(fp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) return 0;
    }
    if (!g_vk.feat.shaderStorageImageExtendedFormats || !g_vk.feat.shaderStorageImageWriteWithoutFormat) return 0;
    /* AMD's 32-bit shaders on every GPU: with the 16-bit ones bright parts came out at about half (RTX 5070), the glow with them */
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                               .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .maxLod = VK_LOD_CLAMP_NONE};
    if (!g_point && !VK_OK(vkCreateSampler(g_vk.dev, &sci, NULL, &g_point))) return 0;
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    if (!g_linear && !VK_OK(vkCreateSampler(g_vk.dev, &sci, NULL, &g_linear))) return 0;
    for (int p = 0; p < F3P_COUNT; p++) {
        VkDescriptorSetLayoutBinding b[18];
        u32 n = 0;
        for (int i = 0; i < g_fsr3_pass[p].n; i++)
            b[n++] = (VkDescriptorSetLayoutBinding){.binding = g_fsr3_pass[p].b[i].at, .descriptorType = kind(g_fsr3_pass[p].b[i].what),
                                                    .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
        b[n++] = (VkDescriptorSetLayoutBinding){.binding = 20, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = 1,
                                                .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .pImmutableSamplers = &g_point};
        b[n++] = (VkDescriptorSetLayoutBinding){.binding = 21, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = 1,
                                                .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT, .pImmutableSamplers = &g_linear};
        VkDescriptorSetLayoutCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = n, .pBindings = b};
        if (!g_ps[p].dsl && !VK_OK(vkCreateDescriptorSetLayout(g_vk.dev, &dci, NULL, &g_ps[p].dsl))) return 0;
        VkPipelineLayoutCreateInfo lci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_ps[p].dsl};
        if (!g_ps[p].pl && !VK_OK(vkCreatePipelineLayout(g_vk.dev, &lci, NULL, &g_ps[p].pl))) return 0;
        VkShaderModule m = vk_module_spv(g_fsr3_pass[p].code, g_fsr3_pass[p].words);
        if (!m) return 0;
        VkComputePipelineCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                          .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                    .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"},
                                          .layout = g_ps[p].pl};
        int ok = g_ps[p].pipe || VK_OK(vkCreateComputePipelines(g_vk.dev, vk_pipeline_cache(), 1, &ci, NULL, &g_ps[p].pipe));
        vkDestroyShaderModule(g_vk.dev, m, NULL);
        if (!ok) return 0;
    }
    g_ready = 1;
    return 1;
}

static void barrier(VkCommandBuffer cb, VkPipelineStageFlags2 from, VkAccessFlags2 fa, VkPipelineStageFlags2 to, VkAccessFlags2 ta) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = from, .srcAccessMask = fa, .dstStageMask = to, .dstAccessMask = ta};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    rec_CmdPipelineBarrier2(cb, &di);
}
static void clear(VkCommandBuffer cb, int i, float a, float b) { /* the bits of the floats, in the uint images too (as AMD's backend) */
    VkClearColorValue c = {{a, b, 0, 0}};
    if (g_def[i].f == VK_FORMAT_R32_UINT) {
        VkClearColorValue u = {.uint32 = {0}};
        memcpy(u.uint32, &a, 4);
        c = u;
    }
    VkImageSubresourceRange r = {VK_IMAGE_ASPECT_COLOR_BIT, 0, g_im[i].mips, 0, 1};
    rec_CmdClearColorImage(cb, g_im[i].img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &r);
}
static VkImageView view(int what, const Fsr3In* in) {
    int odd = (int)(g_frame & 1);
    switch (what) {
        case F3_SRV_INPUT_MOTION_VECTORS: return in->mv;
        case F3_SRV_INPUT_DEPTH: return in->depth;
        case F3_SRV_INPUT_COLOR: return in->color;
        case F3_UAV_DILATED_MOTION_VECTORS: case F3_SRV_DILATED_MOTION_VECTORS: return g_im[DMV].view;
        case F3_UAV_DILATED_DEPTH: case F3_SRV_DILATED_DEPTH: return g_im[DDEPTH].view;
        case F3_UAV_RECONSTRUCTED_PREV_NEAREST_DEPTH: case F3_SRV_RECONSTRUCTED_PREV_NEAREST_DEPTH: return g_im[RECON].view;
        case F3_UAV_FARTHEST_DEPTH: case F3_SRV_FARTHEST_DEPTH: case F3_UAV_LUMA_INSTABILITY: case F3_SRV_LUMA_INSTABILITY: return g_im[INTER].view;
        case F3_UAV_CURRENT_LUMA: case F3_SRV_CURRENT_LUMA: return g_im[odd ? LUMA2 : LUMA1].view;
        case F3_SRV_PREVIOUS_LUMA: return g_im[odd ? LUMA1 : LUMA2].view;
        case F3_UAV_SPD_GLOBAL_ATOMIC: return g_im[ATOMIC].view;
        case F3_UAV_FRAME_INFO: case F3_SRV_FRAME_INFO: case F3_SRV_INPUT_EXPOSURE: return g_im[INFO].view; /* auto exposure */
        case F3_UAV_SPD_MIPS_LEVEL_0: return g_im[SPD].mip[0];
        case F3_UAV_SPD_MIPS_LEVEL_1: return g_im[SPD].mip[1];
        case F3_UAV_SPD_MIPS_LEVEL_2: return g_im[SPD].mip[2];
        case F3_UAV_SPD_MIPS_LEVEL_3: return g_im[SPD].mip[3];
        case F3_UAV_SPD_MIPS_LEVEL_4: return g_im[SPD].mip[4];
        case F3_UAV_SPD_MIPS_LEVEL_5: return g_im[SPD].mip[5];
        case F3_SRV_SPD_MIPS: return g_im[SPD].view;
        case F3_UAV_FARTHEST_DEPTH_MIP1: case F3_SRV_FARTHEST_DEPTH_MIP1: return g_im[FDM1].view;
        case F3_UAV_SHADING_CHANGE: case F3_SRV_SHADING_CHANGE: return g_im[SHCH].view;
        case F3_SRV_ACCUMULATION: return g_im[odd ? ACC2 : ACC1].view;
        case F3_UAV_ACCUMULATION: return g_im[odd ? ACC1 : ACC2].view;
        case F3_UAV_DILATED_REACTIVE_MASKS: case F3_SRV_DILATED_REACTIVE_MASKS: return g_im[REACT].view;
        case F3_UAV_NEW_LOCKS: return g_im[LOCKS].view;
        case F3_SRV_LUMA_HISTORY: return g_im[odd ? LH2 : LH1].view;
        case F3_UAV_LUMA_HISTORY: return g_im[odd ? LH1 : LH2].view;
        case F3_SRV_INTERNAL_UPSCALED: return g_im[odd ? UP2 : UP1].view;
        case F3_UAV_INTERNAL_UPSCALED: case F3_SRV_RCAS_INPUT: return g_im[odd ? UP1 : UP2].view;
        case F3_UAV_UPSCALED_OUTPUT: return g_im[RESULT].view;
    }
    return g_im[ZERO1].view; /* the reactive and composition masks, the Lanczos table (computed in the shader instead) */
}
typedef struct { VkBuffer b; u64 o; u32 n; } Ub;
static int upload(const void* d, u32 n, Ub* u) {
    u8* p = vk_stage(n, vk_stage_align(), &u->b, &u->o);
    if (!p) return 0;
    memcpy(p, d, n);
    u->n = n;
    return 1;
}
static int dispatch(VkCommandBuffer cb, int p, const Fsr3In* in, const Ub ub[3], u32 x, u32 y) {
    VkWriteDescriptorSet w[16];
    VkDescriptorImageInfo ii[16];
    VkDescriptorBufferInfo bi[16];
    int n = g_fsr3_pass[p].n;
    for (int i = 0; i < n; i++) {
        int what = g_fsr3_pass[p].b[i].what;
        VkDescriptorType t = kind(what);
        w[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstBinding = g_fsr3_pass[p].b[i].at, .descriptorCount = 1, .descriptorType = t};
        if (t == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER) {
            const Ub* u = &ub[what == F3_CB_FSR3UPSCALER ? 0 : what == F3_CB_SPD ? 1 : 2];
            bi[i] = (VkDescriptorBufferInfo){u->b, u->o, u->n};
            w[i].pBufferInfo = &bi[i];
        } else {
            ii[i] = (VkDescriptorImageInfo){VK_NULL_HANDLE, view(what, in), VK_IMAGE_LAYOUT_GENERAL};
            w[i].pImageInfo = &ii[i];
        }
    }
    VkDescriptorSet set = vk_rec_new_set(g_ps[p].dsl, (u32)n, w);
    if (!set) return 0;
    rec_CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_ps[p].pipe);
    rec_CmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_ps[p].pl, 0, 1, &set, 0, NULL);
    vk_ck_named(cb, "FSR (groups x, y)", x, y, 0);
    rec_CmdDispatch(cb, x, y, 1);
    barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);
    return 1;
}

int vk_fsr3_setup(void) { return setup(); }
int vk_fsr3_prepare(u32 w, u32 h, u32 ow, u32 oh, VkFormat scene) { return setup() && images(w, h, ow, oh, scene); }
u32 vk_fsr3_phases(float ratio) { return (u32)(8.0f * ratio * ratio + 0.01f); }

VkImage vk_fsr3_run(VkCommandBuffer cb, const Fsr3In* in, VkFormat* fmt) {
    int reset = in->reset || g_fresh;
    if (g_fresh) { /* new images: into the layout they keep, with nothing in them */
        VkImageMemoryBarrier2 b[IMAGES];
        for (int i = 0; i < IMAGES; i++)
            b[i] = (VkImageMemoryBarrier2){.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                                           .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                           .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                           .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                           .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                           .image = g_im[i].img,
                                           .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, g_im[i].mips, 0, 1}};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = IMAGES, .pImageMemoryBarriers = b};
        rec_CmdPipelineBarrier2(cb, &di);
        for (int i = 0; i < IMAGES; i++) clear(cb, i, 0, 0);
        memset(&g_c, 0, sizeof g_c);
        g_frame = 0;
        g_fresh = 0;
    } /* the clears below come after the first frame's too */
    barrier(cb, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    int odd = (int)(g_frame & 1);
    if (reset) {
        clear(cb, odd ? ACC2 : ACC1, 0, 0);
        clear(cb, INFO, -1.0f, 1.0f);
    }
    clear(cb, RECON, 1.0f, 0); /* the far plane */
    clear(cb, ATOMIC, 0, 0);
    clear(cb, SPD, 0, 0);
    barrier(cb, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
            VK_ACCESS_2_SHADER_READ_BIT | VK_ACCESS_2_SHADER_WRITE_BIT);

    Consts* c = &g_c;
    for (int i = 0; i < 2; i++) {
        c->prev_jitter[i] = c->jitter[i];
        c->jitter[i] = in->jitter[i];
        c->prev_render[i] = c->render[i];
        c->prev_upscale[i] = c->upscale[i];
    }
    c->render[0] = c->max_render[0] = (i32)g_w;
    c->render[1] = c->max_render[1] = (i32)g_h;
    c->upscale[0] = c->max_upscale[0] = (i32)g_ow;
    c->upscale[1] = c->max_upscale[1] = (i32)g_oh;
    float q = in->zfar / (in->znear - in->zfar); /* setupDeviceDepthToViewSpaceDepthParams: 0 near, 1 far */
    c->depth[0] = -q;
    c->depth[1] = q * in->znear;
    c->depth[2] = 1.0f / in->p00;
    c->depth[3] = 1.0f / in->p11;
    c->tan_half_fov = 1.0f / in->p00;
    c->meters = 0.01f; /* the game's units are centimetres */
    c->downscale[0] = (float)g_w / (float)g_ow;
    c->downscale[1] = (float)g_h / (float)g_oh;
    c->delta_pre = 1.0f;
    c->mv_scale[0] = 1.0f / (float)g_w; /* the vectors are in render pixels, from this frame's place to the last one's */
    c->mv_scale[1] = 1.0f / (float)g_h;
    float phases = (float)vk_fsr3_phases((float)g_ow / (float)g_w);
    if (reset || c->phases == 0.0f) c->phases = phases;
    else if (phases > c->phases) c->phases++;
    else if (phases < c->phases) c->phases--;
    u64 now = plat_ns();
    float dt = g_last_ns ? (float)((double)(now - g_last_ns) * 1e-9) : 1.0f / 60;
    g_last_ns = now;
    c->dt = dt < 1.0f ? dt : 1.0f;
    c->frame = reset ? 0.0f : c->frame + 1.0f;
    c->velocity = c->reactive = c->shading = 1.0f;
    c->accum_add = 1.0f / 3;
    c->min_disocc = -1.0f / 3;
    u32 gx = (g_w - 1) / 64 + 1, gy = (g_h - 1) / 64 + 1, big = g_w > g_h ? g_w : g_h, mips = 0; /* ffxSpdSetup */
    while (big >> (mips + 1) && mips < 12) mips++;
    u32 spd[8] = {mips, gx * gy, 0, 0, g_w, g_h, 0, 0}, rcas[4] = {0};
    memcpy(rcas, &in->sharp, 4);
    Ub ub[3];
    if (!upload(c, (sizeof *c + 15) & ~15u, &ub[0]) || !upload(spd, sizeof spd, &ub[1]) || !upload(rcas, sizeof rcas, &ub[2])) return VK_NULL_HANDLE;
    u32 rx = (g_w + 7) / 8, ry = (g_h + 7) / 8, ox = (g_ow + 7) / 8, oy = (g_oh + 7) / 8;
    int ok = dispatch(cb, F3P_PREPARE_INPUTS, in, ub, rx, ry) && dispatch(cb, F3P_LUMA_PYRAMID, in, ub, gx, gy) &&
             dispatch(cb, F3P_SHADING_CHANGE_PYRAMID, in, ub, gx, gy) &&
             dispatch(cb, F3P_SHADING_CHANGE, in, ub, (g_w / 2 + 7) / 8, (g_h / 2 + 7) / 8) &&
             dispatch(cb, F3P_PREPARE_REACTIVITY, in, ub, rx, ry) && dispatch(cb, F3P_LUMA_INSTABILITY, in, ub, rx, ry) &&
             dispatch(cb, in->sharp > 0.0f ? F3P_ACCUMULATE_SHARPEN : F3P_ACCUMULATE, in, ub, ox, oy) &&
             (in->sharp <= 0.0f || dispatch(cb, F3P_RCAS, in, ub, (g_ow + 15) / 16, (g_oh + 15) / 16));
    if (!ok) return VK_NULL_HANDLE;
    g_frame++;
    *fmt = g_out_fmt;
    return g_im[RESULT].img;
}
