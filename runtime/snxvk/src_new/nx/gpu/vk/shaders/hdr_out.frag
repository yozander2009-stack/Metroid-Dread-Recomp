#version 450
#extension GL_GOOGLE_include_directive : require
// SwitchRecomp present pass (hdr.c): the finished frame (the game's own tone mapping, UI included), letterboxed into
// an image the size of the swapchain, written to the swapchain with
//  - FXAA (aa = 1): FXAA 3.11 quality on the display-encoded values, as FXAA expects;
//  - HDR (mode 1 scRGB, 2 HDR10 PQ): the picture decoded with gamma 2.2 (an SDR screen's response: Windows' sRGB curve
//    for SDR programs lifts near-black), normal content at paper white, only the top of the range of the game's 3D
//    picture expanded smoothly toward the display's peak, keeping each pixel's hue (the RGB ratio). Pixels drawn
//    after the 3D composite (the HUD, menus, text: where bindings 3 and 4 differ), our menu and our prompts stay at
//    paper white. mode 0 = SDR as it was.
// The image is read through a UNORM view: always the display-encoded bytes. SWR, tone-map HDR (knee < 0): the game's own
// tone map pass was replaced and made the HDR (tonemap.c): the image is RGBA16F, gamma 2.2 with UI white at 1 and the
// highlights above it, already at their brightness: decoded only, white at paper, no expansion.
// SWR: binding 1 = the "Hold (-) to skip" prompt (premultiplied, composed on the CPU by gpu_gl.c skip_prompt_rgba),
// blended into the display-encoded picture before any HDR step, with its hold bar drawn here.
layout(set = 0, binding = 0) uniform sampler2D img;
layout(set = 0, binding = 1) uniform sampler2D ovl;
layout(set = 0, binding = 3) uniform sampler2D pre; // SWR HDR: the presented image right after the game's 3D composite
layout(set = 0, binding = 4) uniform sampler2D fin; // SWR HDR: the presented image as presented (hdr.c, same size)
// SWR: flash damping's measure (flash.comp): .y its gain, .z this picture's mean luminance (HDR output reads it too)
layout(set = 0, binding = 2) readonly buffer FD { vec4 st; } fd;
layout(push_constant) uniform PC {
    float paper;    // nits for SDR white
    float peak;     // nits the brightest highlight reaches
    float mode;     // 0 SDR, 1 scRGB, 2 HDR10 PQ
    float aa;       // 1: FXAA
    float out_srgb; // SDR to an sRGB swapchain: the hardware encodes, so hand it linear values
    float knee;     // where HDR expansion starts, in SDR linear (0..1)
    float ox, oy, ow, oh; // prompt rectangle in swapchain pixels (top left origin)
    float oa;             // prompt opacity, 0 = none
    float hold;           // hold progress 0..1
    float bx, by, bw, bh; // hold bar rectangle
    float sharp;          // SWR: sharpening 0 off .. 1 (contrast-adaptive, like AMD CAS)
    float pf, pb, pk, pd; // SWR: the picture step (runtime gpu_gl.c swr_pic, PIC_GLSL); read with SWR_PICTURE only
    float ua, ub, uc, ud; // SWR HDR: presented-image coordinates = (ua, ub) + gl_FragCoord.xy * (uc, ud)
    float um;             // 1: compare bindings 3 and 4; 0: no compare (then ux says how much the whole picture is expanded)
    float ux;             // expansion amount 0..1 (0 while our in-game menu is open)
    float ul;             // 1: the measure ran: expansion fades out for very bright pictures (full-screen flashes)
    float gw;             // SWR, tone-map HDR: the game's white in the frame's values, (paper white / UI white)^(1/2.2) (1 in a video)
} pc;
layout(location = 0) out vec4 o;

#include "fxaa.glsl"

// each pixel minus a share of its four neighbours, scaled down where the neighbourhood is near black or white
vec3 cas(vec3 c, vec3 n, vec3 s, vec3 e, vec3 w, float k) {
    vec3 mn = min(c, min(min(n, s), min(e, w))), mx = max(c, max(max(n, s), max(e, w)));
    vec3 a = sqrt(clamp(min(mn, 1.0 - mx) / max(mx, vec3(1e-4)), 0.0, 1.0));
    vec3 wt = -a * mix(0.125, 0.2, k);
    return clamp((c + (n + s + e + w) * wt) / (1.0 + 4.0 * wt), 0.0, 1.0);
}
// SWR, tone-map HDR: the same sharpening on the values brought into 0..1 by x / (1 + x) (Reinhard) and back, the reversible mapping
// HDR sharpening and TAA use, so highlights are neither clipped to 1 nor sharpened as if they were white. Unfolded, a
// pixel goes at most a quarter of its neighbourhood's range past it (the brightest and darkest of it and its four
// neighbours): near the top of 0..1 a small overshoot would otherwise unfold to a bright halo. And never past the peak
// (pm, the frame's value for it)
const float SHARPEN_OVERSHOOT = 0.25;
vec3 hdr_fold(vec3 x) { x = max(x, vec3(0.0)); return x / (1.0 + x); }
vec3 cas_hdr(vec3 c, vec3 n, vec3 s, vec3 e, vec3 w, float k, float pm) {
    vec3 fc = hdr_fold(c), fn = hdr_fold(n), fs = hdr_fold(s), fe = hdr_fold(e), fw = hdr_fold(w);
    vec3 t = min(cas(fc, fn, fs, fe, fw, k), vec3(0.9999));
    vec3 mn = max(min(c, min(min(n, s), min(e, w))), vec3(0.0)), mx = max(c, max(max(n, s), max(e, w)));
    vec3 r = clamp(t / (1.0 - t), max(mn - SHARPEN_OVERSHOOT * (mx - mn), vec3(0.0)), mx + SHARPEN_OVERSHOOT * (mx - mn));
    return min(r, vec3(pm));
}

#ifdef SWR_PICTURE
// SWR picture rows (hdr_pic_spv.h: this file built with SWR_PICTURE defined; without it, the pass as it was), a copy
// of the runtime's PIC_GLSL (gpu_gl.c), which explains them; pc.pf..pd = its vec4 pic:
// p.x colour filter: 0 off, 1 protanopia, 2 deuteranopia, 3 tritanopia (daltonize)
// p.y brightness (power curve exponent - 1); p.z contrast (S-curve exponent - 1)
// p.w 1 = flash damping, with the gain flash.comp left
vec3 pic_lin(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c)); }
vec3 pic_enc(vec3 c) { return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c)); }
// the colour filter on linear light: l plus the colours this viewer misses, moved to ones they see
vec3 daltonize(vec3 l, float f) {
    mat3 m = f < 1.5 ? mat3(0.152286, 1.052583, -0.204868, 0.114503, 0.786281, 0.099216, -0.003882, -0.048116, 1.051998)
           : f < 2.5 ? mat3(0.367322, 0.860646, -0.227968, 0.280085, 0.672501, 0.047413, -0.011820, 0.042940, 0.968881)
           :           mat3(1.255528, -0.076749, -0.178779, -0.078411, 0.930809, 0.147602, 0.004733, 0.691367, 0.303900);
    vec3 e = l - l * m; // l * m = the matrix (written row by row) times l: what this viewer sees
    vec3 d = f < 2.5 ? vec3(0.0, 0.7 * e.r + e.g, 0.7 * e.r + e.b) : vec3(e.r + 0.7 * e.b, e.g + 0.7 * e.b, 0.0);
    return l + d;
}
vec3 pic_curves(vec3 c, vec4 p) { // brightness and contrast, on 0..1 (both keep 0 and 1 where they are)
    if (p.y != 0.0) c = pow(c, vec3(p.y + 1.0));
    if (p.z != 0.0) c = mix(0.5 * pow(2.0 * c, vec3(p.z + 1.0)), 1.0 - 0.5 * pow(2.0 - 2.0 * c, vec3(p.z + 1.0)), step(vec3(0.5), c));
    return c;
}
vec3 picture(vec3 c, vec4 p, float gain) {
    c = clamp(c, 0.0, 1.0);
    if (p.x > 0.5) c = pic_enc(clamp(daltonize(pic_lin(c), p.x), 0.0, 1.0));
    c = pic_curves(c, p);
    if (p.w > 0.5) c = pic_enc(pic_lin(c) * gain);
    return c;
}
// SWR, tone-map HDR (knee < 0): the frame is gamma 2.2 with UI white at 1 and the highlights above it, the game's white
// at gw. The same rows: the colour filter and flash damping on its linear light (no ceiling at white), brightness and
// contrast on its part up to the game's white with the highlights above carried on top (both curves keep 1 at 1, so
// nothing jumps at white), so they act the same at any UI brightness
vec3 picture_hdr(vec3 c, vec4 p, float gain, float gw) {
    c = max(c, vec3(0.0));
    if (p.x > 0.5) c = pow(max(daltonize(pow(c, vec3(2.2)), p.x), vec3(0.0)), vec3(1.0 / 2.2));
    if (p.y != 0.0 || p.z != 0.0) { vec3 g = c / gw, s = min(g, vec3(1.0)); c = (pic_curves(s, p) + (g - s)) * gw; }
    if (p.w > 0.5) c = pow(pow(c, vec3(2.2)) * gain, vec3(1.0 / 2.2));
    return c;
}
#endif

vec3 srgb_to_linear(vec3 c) {
    return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), c));
}
vec3 pq(vec3 nits) {
    vec3 l = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(0.1593017578125));
    return pow((0.8359375 + 18.8515625 * l) / (1.0 + 18.6875 * l), vec3(78.84375));
}

void main() {
    vec2 uv = gl_FragCoord.xy / vec2(textureSize(img, 0));
    vec3 c = pc.aa > 0.5 ? fxaa(uv) : texelFetch(img, ivec2(gl_FragCoord.xy), 0).rgb;
    if (pc.sharp > 0.0) {
        ivec2 q = ivec2(gl_FragCoord.xy), m = textureSize(img, 0) - 1;
        vec3 n = texelFetch(img, clamp(q + ivec2(0, -1), ivec2(0), m), 0).rgb, s = texelFetch(img, clamp(q + ivec2(0, 1), ivec2(0), m), 0).rgb,
             e = texelFetch(img, clamp(q + ivec2(1, 0), ivec2(0), m), 0).rgb, w = texelFetch(img, clamp(q + ivec2(-1, 0), ivec2(0), m), 0).rgb;
        c = pc.knee < 0.0 ? cas_hdr(c, n, s, e, w, pc.sharp, pow(max(pc.peak / pc.paper, 1.0), 1.0 / 2.2)) : cas(c, n, s, e, w, pc.sharp);
    }
#ifdef SWR_PICTURE
    vec4 pic = vec4(pc.pf, pc.pb, pc.pk, pc.pd);
    if (pic != vec4(0.0)) c = pc.knee < 0.0 ? picture_hdr(c, pic, pic.w > 0.5 ? fd.st.y : 1.0, pc.gw > 0.0 ? pc.gw : 1.0) : picture(c, pic, pic.w > 0.5 ? fd.st.y : 1.0);
#endif
    // our prompt and its hold bar, premultiplied, in the display encoding: blended here for SDR, after the HDR step
    // (at paper white) for HDR
    vec4 ov1 = vec4(0.0), ov2 = vec4(0.0);
    if (pc.oa > 0.0) {
        vec2 f = gl_FragCoord.xy;
        if (f.x >= pc.ox && f.y >= pc.oy && f.x < pc.ox + pc.ow && f.y < pc.oy + pc.oh)
            ov1 = texture(ovl, (f - vec2(pc.ox, pc.oy)) / vec2(pc.ow, pc.oh)) * pc.oa;
        if (pc.hold > 0.0 && f.x >= pc.bx && f.y >= pc.by && f.x < pc.bx + pc.bw && f.y < pc.by + pc.bh)
            ov2 = f.x < pc.bx + pc.bw * pc.hold ? vec4(pc.oa) : vec4(0.0, 0.0, 0.0, 0.5 * pc.oa);
    }
    if (pc.mode < 0.5) { // SDR
        c = c * (1.0 - ov1.a) + ov1.rgb;
        c = c * (1.0 - ov2.a) + ov2.rgb;
        o = vec4(pc.out_srgb > 0.5 ? srgb_to_linear(c) : c, 1.0);
        return;
    }
    vec3 nits;
    if (pc.knee < 0.0) // SWR, tone-map HDR: decoded only, UI white at paper
        nits = pow(max(c, vec3(0.0)), vec3(2.2)) * pc.paper;
    else {
    c = pow(clamp(c, 0.0, 1.0), vec3(2.2));
    // how much of the pixel is the game's 3D picture: 0 where anything was drawn over it after the composite (HUD,
    // menus, text, fades), taken over the 2x2 presented pixels around it so drawn edges count too
    float scene = 1.0;
    if (pc.um > 0.5) {
        vec2 u = vec2(pc.ua, pc.ub) + gl_FragCoord.xy * vec2(pc.uc, pc.ud);
        if (all(greaterThanEqual(u, vec2(0.0))) && all(lessThanEqual(u, vec2(1.0)))) {
            ivec2 sz = textureSize(pre, 0), t = ivec2(u * vec2(sz) - 0.5);
            float dmax = 0.0;
            for (int dy = 0; dy < 2; dy++)
                for (int dx = 0; dx < 2; dx++) {
                    ivec2 q = clamp(t + ivec2(dx, dy), ivec2(0), sz - 1);
                    vec3 dd = abs(texelFetch(fin, q, 0).rgb - texelFetch(pre, q, 0).rgb);
                    dmax = max(dmax, max(dd.r, max(dd.g, dd.b)));
                }
            scene = 1.0 - smoothstep(0.5 / 255.0, 2.5 / 255.0, dmax);
        } else
            scene = 0.0;
    }
    // expansion on the brightest channel: f(y) = y below the knee, then y + (r-1)((y-k)/(1-k))^2, so f(k) = k with a
    // matching slope and f(1) = r = peak/paper; monotonic for r >= 1
    float y = max(c.r, max(c.g, c.b));
    // a picture that is bright as a whole (a white flash, a sunlit room) is not pushed brighter: no full-screen peak
    float apl = pc.ul > 0.5 ? 1.0 - smoothstep(0.25, 0.5, fd.st.z) : 1.0;
    float r = 1.0 + (max(pc.peak / pc.paper, 1.0) - 1.0) * clamp(scene * pc.ux * apl, 0.0, 1.0), k = clamp(pc.knee, 0.0, 0.99);
    float t = clamp((y - k) / (1.0 - k), 0.0, 1.0);
    float f = y + (r - 1.0) * t * t;
    nits = c * (y > 1e-5 ? f / y : 1.0) * pc.paper;
    }
    if (ov1.a > 0.0) nits = nits * (1.0 - ov1.a) + pow(ov1.rgb / ov1.a, vec3(2.2)) * ov1.a * pc.paper;
    if (ov2.a > 0.0) nits = nits * (1.0 - ov2.a) + pow(ov2.rgb / ov2.a, vec3(2.2)) * ov2.a * pc.paper;
    // SWR: the finished picture at most the peak, all three channels scaled together (the colour kept): what sharpening,
    // the picture rows and our prompt could add on top of the tone map's own limit
    { float mx = max(nits.r, max(nits.g, nits.b)); if (pc.peak > 0.0 && mx > pc.peak) nits *= pc.peak / mx; }
    if (pc.mode > 1.5) {
        const mat3 to2020 = mat3(0.6274, 0.0691, 0.0164, 0.3293, 0.9195, 0.0880, 0.0433, 0.0114, 0.8956);
        o = vec4(pq(max(to2020 * nits, vec3(0.0))), 1.0);
    } else
        o = vec4(nits / 80.0, 1.0);
}
