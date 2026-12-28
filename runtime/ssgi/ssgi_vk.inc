/* Screen-space global illumination on native Vulkan ([Graphics] ssgi 0..100): part of dlss.c. The passes are in ssgi.glsl
   and run as ssgi_gl.inc runs them (it says where the light goes and why). Everything is recorded through the recording
   thread's ring; the images stay in GENERAL. */
#include "nx/gpu/vk/ssgi_spv.h"
#include "ssgi.h"
static struct {
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkDescriptorPool pool;
    VkDescriptorSet set[9]; /* 1 reproject, 2 gather, 3 / 4 denoise (gi 0 -> 1, 1 -> 0), 5 taken off, 6 apply, 7 capture, 8 AO's view depth pass */
    VkSampler lin;
    VkPipeline p[7];
    VkFormat fmt;
    VkImage hist, rad, gi[2], add;
    VmaAllocation hist_mem, rad_mem, gi_mem[2], add_mem;
    VkImageView hist_v, rad_v, rad_lv[4], gi_v[2], add_v;
    VkImageView key_z, key_vz, key_n, key_a, key_s;
    u32 w, h, lv, sw, sh; /* the light's size, 1 / 2^lv of the scene's sw x sh */
    int ready, age, captured, ran; /* age: frames since hist was captured, 0 = none */
    float cam[32];
} g_gi;
#define GI_FMT VK_FORMAT_R16G16B16A16_SFLOAT
static float gi_env(const char* n, float d) { const char* e = getenv(n); return e && *e ? (float)atof(e) : d; }
static void gi_forget(const Surf* s) { /* NULL: the depth's or AO's views are gone */
    if (!s) g_gi.key_z = VK_NULL_HANDLE;
    else if (s->att == g_gi.key_n || s->att == g_gi.key_a) g_gi.key_z = VK_NULL_HANDLE;
    else if (s->att == g_gi.key_s) g_gi.key_s = VK_NULL_HANDLE;
}
static int gi_base(void) { /* the layout, the sampler and passes 1 and 6 (last frame's light): the rough reflections' too (ssr_vk.inc) */
    if (g_gi.p[1]) return 1;
    if (g_gi.lin || !ao_setup()) return 0;
    VkDescriptorSetLayoutBinding b[8];
    for (u32 i = 0; i < 8; i++)
        b[i] = (VkDescriptorSetLayoutBinding){.binding = i, .descriptorType = i < 4 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                              .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 8, .pBindings = b};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &g_gi.dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_gi.dsl,
                                     .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_gi.pl) != VK_SUCCESS) return 0;
    VkSamplerCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR,
                               .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR, .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                               .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 3.0f};
    if (vkCreateSampler(g_vk.dev, &sci, NULL, &g_gi.lin) != VK_SUCCESS) return 0;
    for (int i = 6; i >= 1; i -= 5)
        if (!(g_gi.p[i] = ao_compute(g_ssgi_pass[i].code, g_ssgi_pass[i].words, g_gi.pl))) { g_gi.p[1] = VK_NULL_HANDLE; return 0; }
    return 1;
}
static int gi_setup(void) {
    if (g_gi.p[2]) return 1;
    if (g_gi.pool || !gi_base()) return 0;
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 7 * 4 + 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 7 * 4 + 5}};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 8, .poolSizeCount = 2, .pPoolSizes = ps};
    if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_gi.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout lay[8];
    for (int i = 0; i < 7; i++) lay[i] = g_gi.dsl;
    lay[7] = g_aov.dsl[0];
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_gi.pool, .descriptorSetCount = 8, .pSetLayouts = lay};
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, g_gi.set + 1) != VK_SUCCESS) return 0;
    for (int i = 4; i >= 2; i--)
        if (!(g_gi.p[i] = ao_compute(g_ssgi_pass[i].code, g_ssgi_pass[i].words, g_gi.pl))) { g_gi.p[2] = VK_NULL_HANDLE; return 0; }
    LOG("ssgi: on (vulkan)\n");
    return 1;
}
static int gi_apply_pipeline(VkFormat fmt) {
    if (g_gi.p[5] && g_gi.fmt == fmt) return 1;
    if (g_gi.p[5]) { vk_finish(); vkDestroyPipeline(g_vk.dev, g_gi.p[5], NULL); }
    g_gi.p[5] = mul_pipeline(fmt, g_ssgi_pass[5].code, g_ssgi_pass[5].words, g_gi.pl, 3);
    g_gi.fmt = fmt;
    return g_gi.p[5] != VK_NULL_HANDLE;
}
static void gi_free(void) {
    VkImageView* v[9] = {&g_gi.hist_v, &g_gi.rad_v, &g_gi.rad_lv[0], &g_gi.rad_lv[1], &g_gi.rad_lv[2], &g_gi.rad_lv[3], &g_gi.gi_v[0], &g_gi.gi_v[1], &g_gi.add_v};
    for (int i = 0; i < 9; i++) if (*v[i]) { vkDestroyImageView(g_vk.dev, *v[i], NULL); *v[i] = VK_NULL_HANDLE; }
    VkImage* im[5] = {&g_gi.hist, &g_gi.rad, &g_gi.gi[0], &g_gi.gi[1], &g_gi.add};
    VmaAllocation* me[5] = {&g_gi.hist_mem, &g_gi.rad_mem, &g_gi.gi_mem[0], &g_gi.gi_mem[1], &g_gi.add_mem};
    for (int i = 0; i < 5; i++) if (*im[i]) { vmaDestroyImage(g_vk.vma, *im[i], *me[i]); *im[i] = VK_NULL_HANDLE; }
    g_gi.key_z = g_gi.key_s = VK_NULL_HANDLE;
    g_gi.ready = g_gi.age = g_gi.captured = g_gi.ran = 0;
    g_gi.w = g_gi.h = 0;
}
static int gi_images(u32 w, u32 h, u32 lv) {
    u32 gw = (w + (1u << lv) - 1) >> lv, gh = (h + (1u << lv) - 1) >> lv;
    if (g_gi.hist && g_gi.sw == w && g_gi.sh == h && g_gi.lv == lv) return 1;
    vk_finish();
    gi_free();
    if (!ao_image_f(gw, gh, 1, GI_FMT, &g_gi.hist, &g_gi.hist_mem) || !ao_image_f(gw, gh, 4, GI_FMT, &g_gi.rad, &g_gi.rad_mem) ||
        !ao_image_f(gw, gh, 1, GI_FMT, &g_gi.gi[0], &g_gi.gi_mem[0]) || !ao_image_f(gw, gh, 1, GI_FMT, &g_gi.gi[1], &g_gi.gi_mem[1]) ||
        !ao_image_f(gw, gh, 1, GI_FMT, &g_gi.add, &g_gi.add_mem)) { gi_free(); return 0; }
    g_gi.hist_v = ao_view_f(g_gi.hist, 0, 1, GI_FMT);
    g_gi.rad_v = ao_view_f(g_gi.rad, 0, 4, GI_FMT);
    for (u32 l = 0; l < 4; l++) g_gi.rad_lv[l] = ao_view_f(g_gi.rad, l, 1, GI_FMT);
    for (int i = 0; i < 2; i++) g_gi.gi_v[i] = ao_view_f(g_gi.gi[i], 0, 1, GI_FMT);
    g_gi.add_v = ao_view_f(g_gi.add, 0, 1, GI_FMT);
    g_gi.w = gw; g_gi.h = gh; g_gi.lv = lv; g_gi.sw = w; g_gi.sh = h;
    LOG("ssgi (vulkan): %ux%u for a %ux%u scene\n", gw, gh, w, h);
    return 1;
}
static void gi_write(int set, u32 bind, VkSampler s, VkImageView v) { /* no sampler: a storage image */
    VkDescriptorImageInfo d = {s, v, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = g_gi.set[set], .dstBinding = bind, .descriptorCount = 1,
                              .descriptorType = s ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &d};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
}
static void gi_sets(VkImageView zv, VkImageView nv, VkImageView av) {
    VkSampler N = g_aov.samp, L = g_gi.lin, I = VK_NULL_HANDLE;
    VkImageView vz = g_aov.vz_all;
    gi_write(1, 0, N, vz); gi_write(1, 1, L, g_gi.hist_v);
    for (u32 l = 0; l < 4; l++) gi_write(1, 4 + l, I, g_gi.rad_lv[l]);
    gi_write(2, 0, N, vz); gi_write(2, 1, N, nv); gi_write(2, 2, L, g_gi.rad_v); gi_write(2, 4, I, g_gi.gi_v[0]);
    for (int i = 0; i < 2; i++) { gi_write(3 + i, 0, N, g_gi.gi_v[i]); gi_write(3 + i, 1, N, vz); gi_write(3 + i, 2, N, nv); gi_write(3 + i, 4, I, g_gi.gi_v[!i]); }
    gi_write(5, 0, N, g_gi.gi_v[0]); gi_write(5, 1, L, av); gi_write(5, 2, L, nv); gi_write(5, 4, I, g_gi.add_v);
    gi_write(6, 0, N, g_gi.gi_v[0]); gi_write(6, 1, N, vz); gi_write(6, 2, N, nv); gi_write(6, 3, N, av);
    gi_write(8, 0, N, zv);
    for (u32 l = 0; l < 5; l++) gi_write(8, 1 + l, I, g_aov.vz_lv[l]);
}
static void gi_barrier(VkCommandBuffer cb) { /* between the passes, and against last frame's reads */
    const VkPipelineStageFlags2 st = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, .srcStageMask = st, .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, .dstStageMask = st,
                           .dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}
static void gi_go(VkCommandBuffer cb, int pass, int set, const float* u, u32 vecs) {
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gi.p[pass]);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_gi.pl, 0, 1, &g_gi.set[set], 0, NULL);
    vkCmdPushConstants(cb, g_gi.pl, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, vecs * 16, u);
    vk_ck_named(cb, "SSGI (width, height, pass)", g_gi.w, g_gi.h, (u32)pass);
    u32 g = pass == 1 ? 16 : 8;
    vkCmdDispatch(cb, (g_gi.w + g - 1) / g, (g_gi.h + g - 1) / g, 1);
    gi_barrier(cb);
}
/* the bounce, added to the ambient target t */
static void evaluate_gi(Surf* t, Surf* z) {
    u32 w = t->sw, h = t->sh, c = g_mv.cur;
    float iv[16];
    Surf *ns = g_ao_nrm ? vk_rt_find(g_ao_nrm) : NULL, *as = g_ao_alb ? vk_rt_find(g_ao_alb) : NULL;
    if (!g_vproj.ok || !ns || !as || ns->sw != w || ns->sh != h || as->sw != w || as->sh != h || !g_mv.camok[c] || !cam_inv4(g_mv.cam[c] + 16, iv)) return;
    if (!gi_setup() || !gi_apply_pipeline(t->f.vk)) { g_gi_failed = 1; LOG("ssgi (vulkan): setup failed: off\n"); return; }
    static int cfg, flv;
    static float rad, slices, steps;
    if (!cfg) { /* tests */
        cfg = 1; flv = (int)gi_env("SWR_GI_LV", -1); rad = gi_env("SWR_GI_RADIUS", SSGI_RADIUS); slices = gi_env("SWR_GI_SLICES", 2.f);
        steps = gi_env("SWR_GI_STEPS", vk_low_gpu() ? 4.f : 6.f);
    }
    u32 lv = flv >= 0 ? (u32)flv : vk_low_gpu() || w > 2600 ? 2 : 1;
    if (!ao_images(w, h, ao_level(w, h, rt_active()), 0) || !gi_images(w, h, lv)) return mem_fail(4, &g_gi_failed, "ssgi (vulkan)", "its images", w, h);
    VkImageView zv = depth_view(z), nv = ns->att, av = as->att;
    if (!zv) return;
    if (g_gi.key_z != zv || g_gi.key_vz != g_aov.vz_all || g_gi.key_n != nv || g_gi.key_a != av) { /* before the command buffer: it submits it */
        vk_finish(); gi_sets(zv, nv, av); g_gi.key_z = zv; g_gi.key_vz = g_aov.vz_all; g_gi.key_n = nv; g_gi.key_a = av;
    }
    VkCommandBuffer cb = vk_cmd();
    ao_images_general(cb);
    if (!g_gi.ready) {
        VkImage im[5] = {g_gi.hist, g_gi.rad, g_gi.gi[0], g_gi.gi[1], g_gi.add};
        for (int i = 0; i < 5; i++) image_general(cb, im[i], i == 1 ? 4 : 1);
        g_gi.ready = 1;
    }
    if (!g_ao_depth_done) ao_depth_pass(cb, z, w, h, g_gi.set[8]);
    vk_surf_use(cb, ns, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    vk_surf_use(cb, as, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    gi_barrier(cb);
    float tx = 1.f / g_vproj.p00, ty = 1.f / g_vproj.p11, gw = (float)g_gi.w, gh = (float)g_gi.h, k = (float)g_opt_gi / 100.f * SSGI_GAIN;
    float u[8][4] = {{gw, gh, 1.f / gw, 1.f / gh}, {tx * 2.f, ty * -2.f, -tx, ty}};
    { /* 1: last frame's light where this frame shows it */
        const float *P = g_gi.cam, *V = g_gi.cam + 16;
        float T[16];
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) { float s = 0; for (int m = 0; m < 4; m++) s += V[i * 4 + m] * iv[m * 4 + j]; T[i * 4 + j] = s; }
        for (int j = 0; j < 4; j++) { u[2][j] = P[0] * T[j]; u[3][j] = P[5] * T[4 + j]; u[4][j] = -T[8 + j]; }
        u[5][0] = (float)lv; u[5][1] = g_gi.age ? 1.f : 0.f;
    }
    gi_go(cb, 1, 1, u[0], 6);
    /* 2: what each pixel sees of it */
    u[2][0] = rad; u[2][1] = slices; u[2][2] = steps; u[2][3] = 1.f; u[3][0] = (float)lv; u[3][1] = u[3][2] = u[3][3] = 0;
    gi_go(cb, 2, 2, u[0], 4);
    /* 3: denoise */
    for (int i = 0; i < 4; i++) { u[2][0] = (float)(1 << i); u[2][1] = (float)lv; u[2][2] = 1.f; u[2][3] = 0; gi_go(cb, 3, 3 + (i & 1), u[0], 3); }
    /* 4: what the capture takes off again */
    u[1][0] = k; u[1][1] = u[1][2] = u[1][3] = 0;
    for (int i = 0; i < 2; i++) for (int j = 0; j < 4; j++) u[2 + i][j] = g_ao_fog_ok && j < 3 ? g_ao_fog[i][j] : 0.f;
    gi_go(cb, 4, 5, u[0], 4);
    /* 5: added to the ambient light */
    float ap[12] = {0}, a[4][4] = {{k, (float)lv, 0, 0}, {tx * 2.f, ty * -2.f, -tx, ty}};
    ao_plane(ap);
    memcpy(a[2], ap + 4, 32);
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t->att, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gi.p[5]);
    vk_set_vi(cb, NULL);
    VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_gi.pl, 0, 1, &g_gi.set[6], 0, NULL);
    vkCmdPushConstants(cb, g_gi.pl, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 64, a[0]);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    t->wgen++;
    vk_rt_drawn(t);
    vk_render_forget_state();
    g_gi.ran = 1;
}
/* the scene point, before TAA / DLSS / FSR 3: this frame's lit scene for the next one */
static void gi_capture(Surf* t) {
    u32 c = g_mv.cur;
    if (!g_gi.ran || g_gi.captured || !g_mv.camok[c] || t->sw != g_gi.sw || t->sh != g_gi.sh) return;
    if (g_gi.key_s != t->att) {
        vk_finish();
        gi_write(7, 0, g_aov.samp, t->att); gi_write(7, 1, g_aov.samp, g_gi.add_v); gi_write(7, 4, VK_NULL_HANDLE, g_gi.hist_v);
        g_gi.key_s = t->att;
    }
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    float u[2][4] = {{(float)g_gi.w, (float)g_gi.h, 1.f / (float)g_gi.w, 1.f / (float)g_gi.h}, {(float)g_gi.lv, 16.f, 0, 0}};
    gi_go(cb, 6, 7, u[0], 2);
    vk_render_forget_state();
    memcpy(g_gi.cam, g_mv.cam[c], sizeof g_gi.cam);
    g_gi.captured = 1;
}
static void gi_frame(void) { /* each present */
    if (g_gi.captured) g_gi.age = 1;
    else if (g_gi.age && ++g_gi.age > 4) g_gi.age = 0; /* a frame or two without a scene point: the light before it stays */
    g_gi.captured = g_gi.ran = 0;
}
