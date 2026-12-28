/* Reflections on surfaces with some roughness on native Vulkan ([Graphics] rough_ssr 0..100): part of dlss.c. The passes are
   in ssr.glsl and run as ssr_gl.inc runs them (it says how the game's cube-map reflection is taken out and why).
   The game's shaders are changed where their modules are made: vk_module_spv (pipeline.c) also makes, for each fragment shader
   with one cube sample at a roughness level, a second module (vk_ssr_patch) that writes the cube map's part and its factor to
   targets 6 and 7. A draw into the G-buffer, or of such a shader into the ambient light alone, takes it and gets the two targets
   (vk_ssr_draw, render.c). Its pipeline is the usual one with 8 targets (vk_ssr_key): the shipped lists and the stored
   pipelines hold the usual ones, and each is made in both forms while this is on (vk_ssr_twin). */
#include "nx/gpu/vk/ssr_spv.h"
#include "ssr.h"
extern int g_opt_ssr;
#define SR_TGT VK_FORMAT_B10G11R11_UFLOAT_PACK32
#define SR_FMT VK_FORMAT_R16G16B16A16_SFLOAT
#define SR_PAIRS 1024
static struct { VkShaderModule m, s; } g_sr_pair[SR_PAIRS]; /* the game's shader, and the one that writes the two targets */
static int g_sr_npair, g_sr_lock;                            /* made on more than one thread */
int vk_ssr_on(void) { /* the start's setting: the shaders and pipelines depend on it */
    static int on = -1;
    if (on < 0) on = ssr_started() && g_vk.props.limits.maxColorAttachments >= 8 && g_vk.feat.independentBlend;
    return on;
}
static int g_sr_failed;
static int dl_sr(void) { return g_opt_ssr > 0 && !g_sr_failed && vk_ssr_on(); }

/* ---- the shaders */
#define W(n, o) ((u32)(n) << 16 | (o))
/* fragment SPIR-V with one non-zero-level sample of a cube map: its rgb * m + a, main run three times with (m, a) = 0,0 / 0,1 /
   1,0, and the differences of the light (output 4, or 0) written to outputs 6 and 7. NULL: another shader. The caller frees it */
u32* vk_ssr_patch(const u32* spv, size_t nw, size_t* out_nw) {
    if (nw < 6 || spv[0] != 0x07230203u || spv[1] < 0x10400u || spv[3] > (1u << 20)) return NULL;
    u32 bound = spv[3], *t = calloc((size_t)bound * 4, sizeof *t); /* per id: its type (values), then what a type or variable is */
    if (!t) return NULL;
    u32 *kind = t + bound, *arg = kind + bound, *loc = arg + bound; /* loc: location + 1 */
    u32 entry = 0, ext = 0, flt = 0, v4 = 0, voidt = 0, pf = 0, pv4 = 0, out[2] = {0}, fty = 0, cube = 0;
    size_t dec = 0, func = 0, at = 0;
    int frag = 0, bad = 0;
    for (size_t i = 5; i < nw;) {
        const u32* w = spv + i;
        u32 c = w[0] >> 16, op = w[0] & 0xFFFFu;
        if (!c || i + c > nw) { bad = 1; break; }
        #define ID(k) (w[k] < bound ? w[k] : (bad = 1, 0))
        switch (op) {
        case 11: if (c >= 4 && !strncmp((const char*)(w + 2), "GLSL.std.450", 12)) ext = ID(1); break;
        case 15: if (w[1] == 4 && !entry) { frag = 1; entry = ID(2); } else bad = 1; break;
        case 71: if (!dec) dec = i; if (c == 4 && w[2] == 30) loc[ID(1)] = w[3] + 1; break;
        case 19: voidt = ID(1); break;
        case 22: if (w[2] == 32) flt = ID(1); break;
        case 23: if (w[2] == flt && w[3] == 4) v4 = ID(1); break;
        case 25: { u32 id = ID(1); kind[id] = 25; arg[id] = w[3]; } break;  /* image: its dimension, 3 = cube */
        case 27: { u32 id = ID(1); kind[id] = 27; arg[id] = ID(2); } break; /* sampled image */
        case 32: if (w[2] == 6 && w[3] == flt) pf = ID(1); else if (w[2] == 3 && w[3] == v4) pv4 = ID(1); break;
        case 43: if (c == 4 && w[1] == flt && !w[3]) kind[ID(2)] = 43; break; /* 0.0 */
        case 59: if (w[3] == 3 && w[1] == pv4) kind[ID(2)] = 59; break;
        case 54: if (!func) func = i; if (w[2] == entry) { if (w[1] != voidt) bad = 1; fty = w[4]; } break;
        case 61: case 86: case 100: t[ID(2)] = w[1]; break; /* load, sampled image, image */
        case 88: { /* OpImageSampleExplicitLod: type, result, image, coordinate, operands, level */
            u32 ty = t[ID(3)];
            if (c >= 7 && ty < bound && kind[ty] == 27 && kind[arg[ty]] == 25 && arg[arg[ty]] == 3 && (w[5] & 2) && w[6] < bound && kind[w[6]] != 43 && w[1] == v4) { at = i; cube++; }
        } break;
        }
        if (bad) break;
        i += c;
    }
    u32 o4 = 0, o0 = 0, o67 = 0;
    for (u32 id = 0; id < bound; id++)
        if (kind[id] == 59 && loc[id]) {
            if (loc[id] == 5) o4 = id;
            else if (loc[id] == 1) o0 = id;
            else if (loc[id] > 6) o67 = 1;
        }
    free(t);
    u32 o = o4 ? o4 : o0;
    if (bad || !frag || cube != 1 || !o || o67 || !ext || !flt || !v4 || !pv4 || !dec || !func || !fty) return NULL;
    u32* r = malloc((nw + 256) * sizeof *r);
    if (!r) return NULL;
    size_t n = 0;
    u32 id = bound, pfn = pf ? pf : id++, f0 = id++, f1 = id++, vm = id++, va = id++, fn = id++;
    out[0] = id++; out[1] = id++;
    #define P(...) do { const u32 q_[] = {__VA_ARGS__}; memcpy(r + n, q_, sizeof q_); n += sizeof q_ / 4; } while (0)
    memcpy(r, spv, 20);
    n = 5;
    for (size_t i = 5; i < nw;) {
        const u32* w = spv + i;
        u32 c = w[0] >> 16, op = w[0] & 0xFFFFu;
        if (i == dec) { P(W(4, 71), out[0], 30, 6); P(W(4, 71), out[1], 30, 7); }
        if (i == func) {
            if (!pf) P(W(4, 32), pfn, 6, flt);
            P(W(4, 43), flt, f0, 0); P(W(4, 43), flt, f1, 0x3F800000u);
            P(W(4, 59), pfn, vm, 6); P(W(4, 59), pfn, va, 6);
            P(W(4, 59), pv4, out[0], 3); P(W(4, 59), pv4, out[1], 3);
        }
        memcpy(r + n, w, (size_t)c * 4);
        if (op == 15) { r[n] = W(c + 4, 15); r[n + 2] = fn; n += c; P(vm, va, out[0], out[1]); }
        else if ((op == 16 || op == 331) && w[1] == entry) { r[n + 1] = fn; n += c; }
        else if (i == at) { /* the sample, under another name, scaled */
            u32 s = id++, m = id++, a = id++, x = id++, y = id++, z = id++, l = id++;
            r[n + 2] = s; n += c;
            P(W(4, 61), flt, m, vm); P(W(4, 61), flt, a, va);
            P(W(5, 142), v4, x, s, m); P(W(7, 80), v4, y, a, a, a, a); P(W(5, 129), v4, z, x, y); /* times scalar, all four, sum */
            P(W(5, 81), flt, l, s, 3); P(W(6, 82), v4, w[2], l, z, 3);                             /* the sample's own alpha */
        } else n += c;
        i += c;
    }
    { /* the new entry */
        u32 l = id++, c[3], v[3];
        P(W(5, 54), voidt, fn, 0, fty); P(W(2, 248), l);
        for (int i = 0; i < 3; i++) {
            c[i] = id++; v[i] = id++;
            P(W(3, 62), vm, i == 2 ? f1 : f0); P(W(3, 62), va, i == 1 ? f1 : f0);
            P(W(4, 57), voidt, c[i], entry); P(W(4, 61), v4, v[i], o);
        }
        u32 z = id++;
        P(W(7, 80), v4, z, f0, f0, f0, f0);
        for (int i = 0; i < 2; i++) {
            u32 d = id++, m = id++;
            P(W(5, 131), v4, d, i ? v[1] : v[2], v[0]); P(W(7, 12), v4, m, ext, 40, d, z); P(W(3, 62), out[i], m); /* difference, FMax with 0 */
        }
        P(W(1, 253)); P(W(1, 56));
    }
    #undef P
    #undef ID
    r[3] = id;
    *out_nw = n;
    return r;
}
#undef W
static void sr_locked(int on) {
    if (on) while (__atomic_test_and_set(&g_sr_lock, __ATOMIC_ACQUIRE)) {}
    else __atomic_clear(&g_sr_lock, __ATOMIC_RELEASE);
}
void vk_ssr_pair(VkShaderModule m, VkShaderModule s) {
    sr_locked(1);
    int n = g_sr_npair, ok = n < SR_PAIRS;
    if (ok) {
        g_sr_pair[n].m = m;
        g_sr_pair[n].s = s;
        __atomic_store_n(&g_sr_npair, n + 1, __ATOMIC_RELEASE);
    }
    sr_locked(0);
    if (!ok) { static int once; if (!once++) LOG("rough_ssr: more shaders than %d: the rest keep the game's reflection alone\n", SR_PAIRS); }
}
VkShaderModule vk_ssr_of(VkShaderModule m) { /* the other form of one of the game's shaders, or none */
    int n = __atomic_load_n(&g_sr_npair, __ATOMIC_ACQUIRE);
    for (int i = 0; m && i < n; i++)
        if (g_sr_pair[i].m == m) return g_sr_pair[i].s;
    return VK_NULL_HANDLE;
}

/* ---- the pipelines */
void vk_ssr_key(PipeKey* k, VkShaderModule s) { /* a draw's or a recipe's key, with the two targets. s: vk_ssr_of(k->fs) */
    int on = s && !k->blend[0].en;
    if (on) k->fs = s;
    k->ncolor = 8;
    for (int i = 6; i < 8; i++) {
        k->color[i] = SR_TGT;
        memset(&k->blend[i], 0, sizeof k->blend[i]);
        k->blend[i].mask = on ? 7 : 0;
    }
}
int vk_ssr_twin(PipeKey* k) { /* a stored pipeline's other form: 0 = it has none */
    if (!vk_ssr_on() || !k->fs || !k->depth) return 0;
    VkShaderModule s = vk_ssr_of(k->fs);
    int f16 = VK_FORMAT_R16G16B16A16_SFLOAT; /* HDR makes the ambient light's target that */
    int g = (k->ncolor == 5 || k->ncolor == 6) && k->color[0] == VK_FORMAT_R8G8B8A8_UNORM && k->color[1] == VK_FORMAT_R8G8B8A8_UNORM &&
            (k->color[4] == SR_TGT || k->color[4] == (u32)f16);
    if (!g && !(k->ncolor == 1 && s && !k->blend[0].en && (k->color[0] == SR_TGT || k->color[0] == (u32)f16))) return 0;
    vk_ssr_key(k, s);
    return 1;
}
int vk_ssr_strip(PipeKey* k) { /* the other way, for the files: 1 = it was one */
    if (!vk_ssr_on() || k->ncolor != 8 || k->color[6] != SR_TGT || k->color[7] != SR_TGT) return 0;
    int n = __atomic_load_n(&g_sr_npair, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (g_sr_pair[i].s == k->fs) { k->fs = g_sr_pair[i].m; break; }
    k->ncolor = k->color[5] ? 6 : k->color[1] ? 5 : 1;
    for (int i = 6; i < 8; i++) { k->color[i] = 0; memset(&k->blend[i], 0, sizeof k->blend[i]); }
    return 1;
}

/* ---- the targets and passes */
static struct {
    Surf s[2]; /* targets 6 and 7: the cube map's part, its factor. No guest memory: never in the renderer's lists */
    VkDescriptorSetLayout dsl;
    VkPipelineLayout pl;
    VkDescriptorPool pool;
    VkDescriptorSet set[7], gset[2], zset; /* trace, filter 0 -> 1, 1 -> 0, calibration, taken off, apply; SSGI's reproject and capture; AO's view depth */
    VkPipeline p[8];
    VkFormat fmt;
    VkImage hist, rad, r[2], d, add, cal;
    VmaAllocation hist_mem, rad_mem, r_mem[2], d_mem, add_mem, cal_mem;
    VkImageView hist_v, rad_v, rad_lv[4], r_v[2], d_v, add_v, cal_v;
    VkImageView key_z, key_vz, key_n, key_r, key_s;
    u64 amb, rgh;
    u32 w, h, lv, sw, sh;
    int ready, age, captured, ran, over, drawn, calok;
    float cam[32];
} g_sr;
static void sr_forget(const Surf* s) {
    if (!s) g_sr.key_z = VK_NULL_HANDLE;
    else if (s->att == g_sr.key_n || s->att == g_sr.key_r) g_sr.key_z = VK_NULL_HANDLE;
    else if (s->att == g_sr.key_s) g_sr.key_s = VK_NULL_HANDLE;
}
static void sr_clear(void) { /* the two targets, for the next frame */
    VkCommandBuffer cb = vk_cmd();
    for (int i = 0; i < 2; i++) {
        vk_surf_use(cb, &g_sr.s[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkClearColorValue zero = {{0}};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, g_sr.s[i].img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &zero, 1, &all);
    }
}
static void sr_targets_free(void) {
    for (int i = 0; i < 2; i++) {
        if (g_sr.s[i].att) vkDestroyImageView(g_vk.dev, g_sr.s[i].att, NULL);
        if (g_sr.s[i].img) vmaDestroyImage(g_vk.vma, g_sr.s[i].img, g_sr.s[i].mem);
        memset(&g_sr.s[i], 0, sizeof g_sr.s[i]);
    }
    g_sr.sw = g_sr.sh = 0;
    g_sr.key_z = VK_NULL_HANDLE;
}
static int sr_targets_make(u32 w, u32 h) {
    if (g_sr.s[0].img) { vk_finish(); sr_targets_free(); }
    for (int i = 0; i < 2; i++) {
        VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = SR_TGT, .extent = {w, h, 1},
                                .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        Surf* s = &g_sr.s[i];
        s->f.vk = SR_TGT;
        s->w = s->sw = w; s->h = s->sh = h; s->layers = s->levels = 1; s->is_rt = 1; s->type = VK_IMAGE_VIEW_TYPE_2D;
        if (test_img_fail() || vmaCreateImage(g_vk.vma, &ii, &ai, &s->img, &s->mem, NULL) != VK_SUCCESS) { s->img = VK_NULL_HANDLE; sr_targets_free(); return 0; }
        s->att = ao_view_f(s->img, 0, 1, SR_TGT);
    }
    g_sr.sw = w; g_sr.sh = h;
    sr_clear();
    return 1;
}
/* render.c, a draw's targets as its registers name them: 1 = it gets the two targets as well. s: vk_ssr_of its shader; blend:
   its first target blends. *again: a new size, the draw starts over */
int vk_ssr_draw(Surf** rt, u32 n, const Surf* zt, VkShaderModule s, int blend, int* again) {
    if (!dl_sr() || g_sr.over || !zt || !n || !rt[0] || rt[0]->w < 640) return 0;
    if ((n == 5 || n == 6) && rt[1] && rt[4] && (rt[4]->fkey & 0xFFFF) == DL_FMT_R11G11B10F && (rt[0]->fkey & 0xFFFF) == 0xD5 && (rt[1]->fkey & 0xFFFF) == 0xD5 &&
        rt[4]->w == rt[0]->w && rt[4]->h == rt[0]->h) {
        g_sr.amb = rt[4]->gva;
        g_sr.rgh = rt[1]->gva;
    } else if (n != 1 || !s || blend || rt[0]->gva != g_sr.amb || !g_sr.s[0].img || g_sr.sw != rt[0]->sw || g_sr.sh != rt[0]->sh) return 0;
    if (!g_sr.s[0].img || g_sr.sw != rt[0]->sw || g_sr.sh != rt[0]->sh) {
        u32 w = rt[0]->sw, h = rt[0]->sh;
        if (!sr_targets_make(w, h)) { mem_fail(5, &g_sr_failed, "rough_ssr (vulkan)", "its targets", w, h); return 0; }
        *again = 1;
        return 0;
    }
    return 1;
}
void vk_ssr_slots(Surf** rt, u32 mask) {
    rt[6] = &g_sr.s[0];
    rt[7] = &g_sr.s[1];
    g_sr.drawn |= mask != 0;
}
static int sr_setup(void) {
    if (g_sr.p[1]) return 1;
    if (g_sr.dsl || !gi_base()) return 0;
    VkDescriptorSetLayoutBinding b[8];
    for (u32 i = 0; i < 8; i++)
        b[i] = (VkDescriptorSetLayoutBinding){.binding = i, .descriptorType = i < 6 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                              .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT};
    VkDescriptorSetLayoutCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 8, .pBindings = b};
    if (vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &g_sr.dsl) != VK_SUCCESS) return 0;
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128};
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &g_sr.dsl,
                                     .pushConstantRangeCount = 1, .pPushConstantRanges = &pr};
    if (vkCreatePipelineLayout(g_vk.dev, &li, NULL, &g_sr.pl) != VK_SUCCESS) return 0;
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6 * 6 + 2 * 4 + 1}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6 * 2 + 2 * 4 + 5}};
    VkDescriptorPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 9, .poolSizeCount = 2, .pPoolSizes = ps};
    if (vkCreateDescriptorPool(g_vk.dev, &pci, NULL, &g_sr.pool) != VK_SUCCESS) return 0;
    VkDescriptorSetLayout lay[9] = {g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_gi.dsl, g_gi.dsl, g_aov.dsl[0]};
    VkDescriptorSet set[9];
    VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = g_sr.pool, .descriptorSetCount = 9, .pSetLayouts = lay};
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, set) != VK_SUCCESS) return 0;
    memcpy(g_sr.set, set, 6 * sizeof *set);
    g_sr.gset[0] = set[6]; g_sr.gset[1] = set[7]; g_sr.zset = set[8];
    static const int pass[4] = {7, 4, 2, 1};
    for (int i = 0; i < 4; i++)
        if (!(g_sr.p[pass[i]] = ao_compute(g_ssr_pass[pass[i]].code, g_ssr_pass[pass[i]].words, g_sr.pl))) return 0;
    LOG("rough_ssr: on (vulkan)\n");
    return 1;
}
static int sr_apply_pipeline(VkFormat fmt) {
    if (g_sr.p[3] && g_sr.fmt == fmt) return 1;
    if (g_sr.p[3]) { vk_finish(); vkDestroyPipeline(g_vk.dev, g_sr.p[3], NULL); }
    g_sr.p[3] = mul_pipeline(fmt, g_ssr_pass[3].code, g_ssr_pass[3].words, g_sr.pl, 3);
    g_sr.fmt = fmt;
    return g_sr.p[3] != VK_NULL_HANDLE;
}
static void sr_free(void) {
    VkImageView* v[11] = {&g_sr.hist_v, &g_sr.rad_v, &g_sr.rad_lv[0], &g_sr.rad_lv[1], &g_sr.rad_lv[2], &g_sr.rad_lv[3], &g_sr.r_v[0], &g_sr.r_v[1], &g_sr.d_v, &g_sr.add_v, &g_sr.cal_v};
    for (int i = 0; i < 11; i++) if (*v[i]) { vkDestroyImageView(g_vk.dev, *v[i], NULL); *v[i] = VK_NULL_HANDLE; }
    VkImage* im[7] = {&g_sr.hist, &g_sr.rad, &g_sr.r[0], &g_sr.r[1], &g_sr.d, &g_sr.add, &g_sr.cal};
    VmaAllocation* me[7] = {&g_sr.hist_mem, &g_sr.rad_mem, &g_sr.r_mem[0], &g_sr.r_mem[1], &g_sr.d_mem, &g_sr.add_mem, &g_sr.cal_mem};
    for (int i = 0; i < 7; i++) if (*im[i]) { vmaDestroyImage(g_vk.vma, *im[i], *me[i]); *im[i] = VK_NULL_HANDLE; }
    g_sr.key_z = g_sr.key_s = VK_NULL_HANDLE;
    g_sr.ready = g_sr.age = g_sr.captured = g_sr.ran = g_sr.calok = 0;
    g_sr.w = g_sr.h = 0;
}
static int sr_images(u32 w, u32 h, u32 lv) {
    u32 gw = (w + (1u << lv) - 1) >> lv, gh = (h + (1u << lv) - 1) >> lv;
    if (g_sr.hist && g_sr.w == gw && g_sr.h == gh && g_sr.lv == lv) return 1;
    vk_finish();
    sr_free();
    if (!ao_image_f(gw, gh, 1, SR_FMT, &g_sr.hist, &g_sr.hist_mem) || !ao_image_f(gw, gh, 4, SR_FMT, &g_sr.rad, &g_sr.rad_mem) ||
        !ao_image_f(gw, gh, 1, SR_FMT, &g_sr.r[0], &g_sr.r_mem[0]) || !ao_image_f(gw, gh, 1, SR_FMT, &g_sr.r[1], &g_sr.r_mem[1]) ||
        !ao_image_f(gw, gh, 1, SR_FMT, &g_sr.d, &g_sr.d_mem) || !ao_image_f(gw, gh, 1, SR_FMT, &g_sr.add, &g_sr.add_mem) ||
        !ao_image_f(1, 1, 1, SR_FMT, &g_sr.cal, &g_sr.cal_mem)) { sr_free(); return 0; }
    g_sr.hist_v = ao_view_f(g_sr.hist, 0, 1, SR_FMT);
    g_sr.rad_v = ao_view_f(g_sr.rad, 0, 4, SR_FMT);
    for (u32 l = 0; l < 4; l++) g_sr.rad_lv[l] = ao_view_f(g_sr.rad, l, 1, SR_FMT);
    for (int i = 0; i < 2; i++) g_sr.r_v[i] = ao_view_f(g_sr.r[i], 0, 1, SR_FMT);
    g_sr.d_v = ao_view_f(g_sr.d, 0, 1, SR_FMT);
    g_sr.add_v = ao_view_f(g_sr.add, 0, 1, SR_FMT);
    g_sr.cal_v = ao_view_f(g_sr.cal, 0, 1, SR_FMT);
    g_sr.w = gw; g_sr.h = gh; g_sr.lv = lv;
    LOG("rough_ssr (vulkan): %ux%u for a %ux%u scene\n", gw, gh, w, h);
    return 1;
}
static void sr_write(VkDescriptorSet set, u32 bind, VkSampler s, VkImageView v) { /* no sampler: a storage image */
    VkDescriptorImageInfo d = {s, v, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w = {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = bind, .descriptorCount = 1,
                              .descriptorType = s ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, .pImageInfo = &d};
    vkUpdateDescriptorSets(g_vk.dev, 1, &w, 0, NULL);
}
static void sr_sets(VkImageView zv, VkImageView nv, VkImageView rv) {
    VkSampler N = g_aov.samp, L = g_gi.lin, I = VK_NULL_HANDLE;
    VkImageView vz = g_aov.vz_all, c = g_sr.s[0].att, f = g_sr.s[1].att, last = g_sr.r_v[1];
    VkDescriptorSet* s = g_sr.set;
    sr_write(g_sr.gset[0], 0, N, vz); sr_write(g_sr.gset[0], 1, L, g_sr.hist_v);
    for (u32 l = 0; l < 4; l++) sr_write(g_sr.gset[0], 4 + l, I, g_sr.rad_lv[l]);
    sr_write(s[0], 0, N, vz); sr_write(s[0], 1, N, nv); sr_write(s[0], 2, L, g_sr.rad_v); sr_write(s[0], 3, N, rv); sr_write(s[0], 6, I, g_sr.r_v[0]); sr_write(s[0], 7, I, g_sr.d_v);
    for (int i = 0; i < 2; i++) { sr_write(s[1 + i], 0, N, g_sr.r_v[i]); sr_write(s[1 + i], 1, N, g_sr.d_v); sr_write(s[1 + i], 6, I, g_sr.r_v[!i]); }
    sr_write(s[3], 0, N, last); sr_write(s[3], 1, L, c); sr_write(s[3], 2, L, f); sr_write(s[3], 6, I, g_sr.cal_v);
    sr_write(s[4], 0, N, last); sr_write(s[4], 1, L, c); sr_write(s[4], 2, L, f); sr_write(s[4], 5, N, g_sr.cal_v); sr_write(s[4], 6, I, g_sr.add_v);
    sr_write(s[5], 0, N, last); sr_write(s[5], 1, N, vz); sr_write(s[5], 2, N, nv); sr_write(s[5], 3, N, c); sr_write(s[5], 4, N, f); sr_write(s[5], 5, N, g_sr.cal_v);
    sr_write(g_sr.zset, 0, N, zv);
    for (u32 l = 0; l < 5; l++) sr_write(g_sr.zset, 1 + l, I, g_aov.vz_lv[l]);
}
static void sr_go(VkCommandBuffer cb, VkPipeline p, VkPipelineLayout pl, VkDescriptorSet set, int pass, const float* u, u32 vecs) {
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &set, 0, NULL);
    vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, vecs * 16, u);
    vk_ck_named(cb, "rough reflections (width, height, pass)", g_sr.w, g_sr.h, (u32)pass);
    u32 g = pass == 5 ? 16 : 8;
    if (pass == 7) vkCmdDispatch(cb, 1, 1, 1);
    else vkCmdDispatch(cb, (g_sr.w + g - 1) / g, (g_sr.h + g - 1) / g, 1);
    gi_barrier(cb);
}
/* the traced reflections in place of the cube map's, in the ambient target t */
static void evaluate_sr(Surf* t, Surf* z) {
    u32 w = t->sw, h = t->sh, c = g_mv.cur;
    float iv[16];
    g_sr.over = 1;
    if (!g_sr.s[0].img || g_sr.sw != w || g_sr.sh != h || !g_sr.drawn) return;
    g_sr.drawn = 0;
    Surf *ns = g_ao_nrm ? vk_rt_find(g_ao_nrm) : NULL, *rs = g_sr.rgh ? vk_rt_find(g_sr.rgh) : NULL;
    if (!g_vproj.ok || !ns || !rs || ns->sw != w || ns->sh != h || rs->sw != w || rs->sh != h || !g_mv.camok[c] || !cam_inv4(g_mv.cam[c] + 16, iv)) return sr_clear();
    if (!sr_setup() || !sr_apply_pipeline(t->f.vk)) { g_sr_failed = 1; LOG("rough_ssr (vulkan): setup failed: off\n"); return sr_clear(); }
    static int flv = -2;
    if (flv < -1) flv = (int)gi_env("SWR_SR_LV", -1); /* tests */
    u32 lv = flv >= 0 ? (u32)flv : vk_low_gpu() || w > SSR_WIDE ? 2 : 1;
    if (!ao_images(w, h, ao_level(w, h, rt_active()), 0) || !sr_images(w, h, lv)) { mem_fail(5, &g_sr_failed, "rough_ssr (vulkan)", "its images", w, h); return sr_clear(); }
    VkImageView zv = depth_view(z), nv = ns->att, rv = rs->att;
    if (!zv) return sr_clear();
    if (g_sr.key_z != zv || g_sr.key_vz != g_aov.vz_all || g_sr.key_n != nv || g_sr.key_r != rv) { /* before the command buffer: it submits it */
        vk_finish(); sr_sets(zv, nv, rv); g_sr.key_z = zv; g_sr.key_vz = g_aov.vz_all; g_sr.key_n = nv; g_sr.key_r = rv;
    }
    VkCommandBuffer cb = vk_cmd();
    ao_images_general(cb);
    if (!g_sr.ready) {
        VkImage im[7] = {g_sr.hist, g_sr.rad, g_sr.r[0], g_sr.r[1], g_sr.d, g_sr.add, g_sr.cal};
        for (int i = 0; i < 7; i++) image_general(cb, im[i], i == 1 ? 4 : 1);
        g_sr.ready = 1;
    }
    if (!g_ao_depth_done) ao_depth_pass(cb, z, w, h, g_sr.zset);
    Surf* in[4] = {ns, rs, &g_sr.s[0], &g_sr.s[1]};
    for (int i = 0; i < 4; i++)
        vk_surf_use(cb, in[i], VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    gi_barrier(cb);
    float tx = 1.f / g_vproj.p00, ty = 1.f / g_vproj.p11, gw = (float)g_sr.w, gh = (float)g_sr.h, k = (float)g_opt_ssr / 100.f;
    float u[8][4] = {{gw, gh, 1.f / gw, 1.f / gh}, {tx * 2.f, ty * -2.f, -tx, ty}};
    { /* last frame's light where this frame shows it: SSGI's pass 1 */
        const float *P = g_sr.cam, *V = g_sr.cam + 16;
        float T[16];
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 4; j++) { float s = 0; for (int m = 0; m < 4; m++) s += V[i * 4 + m] * iv[m * 4 + j]; T[i * 4 + j] = s; }
        for (int j = 0; j < 4; j++) { u[2][j] = P[0] * T[j]; u[3][j] = P[5] * T[4 + j]; u[4][j] = -T[8 + j]; }
        u[5][0] = (float)lv; u[5][1] = g_sr.age ? 1.f : 0.f;
    }
    sr_go(cb, g_gi.p[1], g_gi.pl, g_sr.gset[0], 5, u[0], 6);
    { static const float q[3][4] = SSR_TRACE; memcpy(u[2], q, sizeof q); u[2][0] = (float)lv; }
    sr_go(cb, g_sr.p[1], g_sr.pl, g_sr.set[0], 1, u[0], 5);
    static const float blur[3][2] = SSR_BLUR;
    for (int i = 0; i < 3; i++) { u[2][0] = blur[i][0]; u[2][1] = blur[i][1]; u[2][2] = u[2][3] = 0; sr_go(cb, g_sr.p[2], g_sr.pl, g_sr.set[1 + (i & 1)], 2, u[0], 3); }
    float cal[4] = {g_sr.calok ? 0.f : 1.f, SSR_CALMAX, ssr_share(plat_ns()), 0};
    sr_go(cb, g_sr.p[7], g_sr.pl, g_sr.set[3], 7, cal, 1);
    g_sr.calok = g_sr.age != 0; /* the first frame has no light to compare with: the next one starts afresh */
    u[1][0] = k; u[1][1] = u[1][2] = u[1][3] = 0;
    sr_go(cb, g_sr.p[4], g_sr.pl, g_sr.set[4], 4, u[0], 2);
    float a[4] = {k, (float)lv, 0, 0};
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    VkRenderingAttachmentInfo ca = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = t->att, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                    .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = 1, .pColorAttachments = &ca};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_sr.p[3]);
    vk_set_vi(cb, NULL);
    VkViewport v = {0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = {{0, 0}, {w, h}};
    vkCmdSetViewport(cb, 0, 1, &v);
    vkCmdSetScissor(cb, 0, 1, &sc);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_sr.pl, 0, 1, &g_sr.set[5], 0, NULL);
    vkCmdPushConstants(cb, g_sr.pl, VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, a);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    sr_clear();
    t->wgen++;
    vk_rt_drawn(t);
    vk_render_forget_state();
    g_sr.ran = 1;
}
/* the scene point, before TAA / DLSS / FSR 3: this frame's lit scene for the next one, SSGI's pass 6 */
static void sr_capture(Surf* t) {
    u32 c = g_mv.cur;
    if (!g_sr.ran || g_sr.captured || !g_mv.camok[c] || t->sw != g_sr.sw || t->sh != g_sr.sh) return;
    if (g_sr.key_s != t->att) {
        vk_finish();
        sr_write(g_sr.gset[1], 0, g_aov.samp, t->att); sr_write(g_sr.gset[1], 1, g_aov.samp, g_sr.add_v); sr_write(g_sr.gset[1], 4, VK_NULL_HANDLE, g_sr.hist_v);
        g_sr.key_s = t->att;
    }
    VkCommandBuffer cb = vk_cmd();
    vk_surf_use(cb, t, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    float u[2][4] = {{(float)g_sr.w, (float)g_sr.h, 1.f / (float)g_sr.w, 1.f / (float)g_sr.h}, {(float)g_sr.lv, 16.f, 0, 0}};
    sr_go(cb, g_gi.p[6], g_gi.pl, g_sr.gset[1], 6, u[0], 2);
    vk_render_forget_state();
    memcpy(g_sr.cam, g_mv.cam[c], sizeof g_sr.cam);
    g_sr.captured = 1;
}
static void sr_frame(void) { /* each present */
    if (g_sr.captured) g_sr.age = 1;
    else if (g_sr.age && ++g_sr.age > 4) g_sr.age = g_sr.calok = 0;
    g_sr.captured = g_sr.ran = g_sr.over = 0;
}
