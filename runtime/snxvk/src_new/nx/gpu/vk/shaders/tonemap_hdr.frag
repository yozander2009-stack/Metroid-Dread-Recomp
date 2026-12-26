#version 450
// SwitchRecomp: Metroid Dread's tone map pass, replaced (tonemap.c). The game's own pass, as translated, adds two bloom
// layers to the scene, scales by its exposure, maps each channel with a rational curve (the constants in c1), grades
// (a shadow curve with a tint, c3[2]) and encodes with its own gamma (c3[0].y, c3[5].x). This one reads the same
// bindings and constants, so the game's exposure, grade and gamma stay live.
//   hdr.x = 0: the game's own result, computed as its pass computes it (SDR, and for checking the swap).
//   hdr.x > 0: HDR, hdr.x = peak / paper white (the game's white), hdr.y = paper white / UI brightness. Up to a
//   knee (where the game's curve reaches KNEE, before its grade and encode) brightness follows the game's curve; above
//   it, it rolls off to the peak (Neutwo) instead of flattening at white. Above the knee that picture is pulled from a
//   per-cone one by SDR_PULL (RenoDX's convention, as its Hue Shift: 1 = the game's colour, 0 = the per-cone picture
//   alone; the pull is all of it at the knee and eases to SDR_PULL over the stop above it): there each LMS cone goes
//   through the same curve and roll-off, so bright colours pale toward white as the game's per-channel curve makes
//   them, their hue turned back toward the game's (RenoDX's HueICtCp). Below the knee the picture is the game's
//   exactly. The colour (hue and how pale) is taken as a COLOUR_CEILING peak gives it and the brightness from the real
//   peak, so every display shows the same colours. Values above 1 survive because the targets after this pass are
//   made in a float format; the HUD, drawn over this later in the game's own way, stays at the UI brightness.
//   The game's shadow grade and gamma apply after the curve. The player's exposure, highlights, shadows and contrast
//   grade the scene light before all this; their saturation grades the display light at the end, before the peak.
// Built twice: as it is for the game's normal pass, and with SWR_TM_FX for its second one, the camera-effects pass
// (cutscenes, the E.M.M.I. zones): the same light and curve, then saturation, lift and contrast, a gamma, levels,
// a vignette, film grain and scanlines, each clamped to 0-1 (fx_sdr). In HDR that pass computes the game's own
// picture and the HDR one, and adds to the game's picture what the HDR one has above it, scaled by how much the
// effects brighten or darken that pixel (fx_carry): the effects stay exactly the game's, highlights keep their light.
// The bindings are the translation's (tonemap.c checks them before swapping): set 1, 1 = c1, 3 = c3, 34-36 (34-37 for
// the camera-effects pass) the textures.
// Ported from RenoDX (github.com/clshortfuse/renodx, MIT, Copyright (c) 2025 Carlos Lopez Jr.; the licence is
// runtime/renodx/LICENSE.txt): its user colour grading, the Neutwo roll-off, ICtCp and HueICtCp, and the cone matrices
// of its PsychoV tone mapper. HLSL mul(M, v) is v * M here.
layout(location = 0) in vec4 v0;
layout(set = 1, binding = 1, std140) uniform C1 { uvec4 d[4096]; } c1;
layout(set = 1, binding = 3, std140) uniform C3 { uvec4 d[4096]; } c3;
layout(set = 1, binding = 34) uniform sampler2D bloom_a;
layout(set = 1, binding = 35) uniform sampler2D bloom_b;
#ifdef SWR_TM_FX
layout(set = 1, binding = 36) uniform sampler2D bloom_mask; // the bloom times this times c3[3].y is added to it
layout(set = 1, binding = 37) uniform sampler2D scene;
#define CA 2 // the curve's a and e in c1[0]: this pass has them the other way round
#define CE 1
#else
layout(set = 1, binding = 36) uniform sampler2D scene;
#define CA 1
#define CE 2
#endif
layout(push_constant) uniform PC {
    layout(offset = 16) vec4 alpha; // the alpha test as every translated fragment shader reads it: on, function, reference
    layout(offset = 40) vec2 hdr;   // render.c pc[10..11] (tonemap.c vk_tm_push)
    layout(offset = 48) vec4 grade; // pc[12..15]: exposure, highlights, shadows, contrast (1 = no change)
    layout(offset = 64) float sat;  // pc[16]: saturation (1 = no change)
} pc;
layout(location = 0) out vec4 o;

float f1(uint i, uint c) { return uintBitsToFloat(c1.d[i][c]); }
float f3(uint i, uint c) { return uintBitsToFloat(c3.d[i][c]); }

// the game's curve: x (x a + 0.03) / (x (x b + 0.59) + e), b = c1[0].x, a and e c1[0].y and .z (.z and .y in the
// camera-effects pass)
vec3 curve(vec3 x) { return x * (x * f1(0, CA) + 0.03) / (x * (x * f1(0, 0) + 0.59) + f1(0, CE)); }
float curve1(float x) { return x * (x * f1(0, CA) + 0.03) / (x * (x * f1(0, 0) + 0.59) + f1(0, CE)); }
float curve1_slope(float x) {
    float a = f1(0, CA), b = f1(0, 0), e = f1(0, CE), n = x * (x * a + 0.03), d = x * (x * b + 0.59) + e;
    return ((2.0 * a * x + 0.03) * d - n * (2.0 * b * x + 0.59)) / (d * d);
}
float max3(vec3 v) { return max(v.x, max(v.y, v.z)); }
float luminance(vec3 c) { return dot(c, vec3(0.2126390059, 0.7151686788, 0.0721923154)); }

// BT.709 to and from AP1 (HueICtCp's clamp)
const mat3 BT709_AP1 = mat3(0.6130974024, 0.3395231462, 0.0473794514, 0.0701937225, 0.9163538791, 0.0134523985,
                            0.0206155929, 0.1095697729, 0.8698146342);
const mat3 AP1_BT709 = mat3(1.7050509927, -0.6217921207, -0.0832588720, -0.1302564175, 1.1408047366, -0.0105483191,
                            -0.0240033568, -0.1289689761, 1.1529723329);

// the player's grading on the scene light, before the tone map: RenoDX's user colour grading (exposure; contrast,
// highlights and shadows on luminance about mid-grey 0.18, version 4). All 1 = no change: then it is not run at all.
// Saturation is not here: it runs on the display light after the tone map (user_saturation)
// that Yf of BT.709 (white = 1): Stockman-Sharpe LMS, weights 0.68990272 L and 0.34832189 M over the neutral's
const vec3 YF_709 = vec3(0.2142587053, 0.6966312202, 0.0891100745);
float smoother(float t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); }
float grade_highlights(float x, float h) {
    if (h == 1.0) return x;
    float t = x > 0.18 ? smoother(clamp(log2(x / 0.18) / log2(1.0 / 0.18), 0.0, 1.0)) : 0.0;
    if (h > 1.0) return mix(x, 0.18 * pow(x / 0.18, h), t);
    float d = mix(x, 0.18 * pow(x / 0.18, 2.0 - h), t);
    return d != 0.0 ? x * x / d : x;
}
float grade_shadows(float x, float sd) {
    if (sd == 1.0) return x;
    float ratio = max(x / 0.18, 0.0), base = x * 0.18, bs = ratio != 0.0 ? base / ratio : 0.0;
    float t = x > 0.18 / 16.0 ? smoother(clamp(log2(x / 0.18) / log2(1.0 / 16.0), 0.0, 1.0)) : 1.0;
    float pr = pow(ratio, sd > 1.0 ? sd : 2.0 - sd), v = pr != 0.0 ? base / pr : 0.0;
    return sd > 1.0 ? x + (x * (1.0 + v) - x * (1.0 + bs)) * t : x + (x * (1.0 - v) - x * (1.0 - bs)) * t;
}
vec3 user_grade(vec3 c, float exposure, float highlights, float shadows, float contrast) {
    c *= exposure;
    float y = luminance(c);
    float yf = grade_shadows(grade_highlights(pow(max(y, 0.0) / 0.18, contrast) * 0.18, highlights), shadows);
    return y > 0.0 ? c * (yf / y) : c;
}
// the player's saturation, on the display light after the tone map (as RenoDX's Baldur's Gate 3 and Wuthering Waves
// mods grade after their tone map): the purity of RenoDX's Death Stranding 2 mod (ApplyAdaptiveMBPurity, its neutral
// the LMS of BT.709 grey 0.18): the MacLeod-Boynton chromaticity mixed toward the neutral's, the cone luminance (Yf:
// RenoDX's CIE 170-2 weights of L and M, each cone relative to the neutral's) held. With a grey neutral that is exactly
// the colour mixed toward the grey of the same Yf, done here in BT.709. After the tone map, not before it: there the
// game's per-channel curve clips, and the faint tint it leaves on near-white light changes far more than the slider
// does (one step from 50 doubled some lamps' colour). Unlike RenoDX, raised saturation stops at the edge of BT.709
// (where a channel reaches 0), as the picture is stored without negatives. 1 = no change: then it is not run at all
vec3 user_saturation(vec3 c, float saturation) {
    float g = dot(c, YF_709); // the grey of the same Yf (the neutral at k = 0)
    float k = saturation;
    int edge = -1; // the channel that reaches 0 first, if raised saturation reaches the edge
    for (int i = 0; i < 3; i++) if (saturation > 1.0 && c[i] < g && g / (g - c[i]) < k) { k = g / (g - c[i]); edge = i; }
    c = c * k + g * (1.0 - k); // an exact 1 gives the colour back exactly, and a channel at 0 stays 0
    if (edge >= 0) c[edge] = 0.0; // exactly 0 at the edge, not a rounding error either side of it
    return max(c, vec3(0.0));
}

// the cones the per-cone picture works in: Stockman-Sharpe LMS (as RenoDX's PsychoV), each normalised by BT.709
// white's (D65), so a grey is equal in all three and the peak is the same number in each
const mat3 BT709_LMS = mat3(0.289605777, 0.697246644, 0.076371279, 0.090183758, 0.707349026, 0.112203146,
                            0.015528740, 0.053609307, 0.509797830);
const mat3 LMS_BT709 = mat3(4.967619650, -4.922379529, 0.339199181, -0.619682879, 2.051750652, -0.358743984,
                            -0.086152004, -0.065819383, 1.988954483);
const vec3 LMS_WHITE = vec3(1.063223699, 0.909735930, 0.578935878);
vec3 lms_from_709(vec3 c) { return (c * BT709_LMS) / LMS_WHITE; }
vec3 lms_to_709(vec3 l) { return (l * LMS_WHITE) * LMS_BT709; }
// back inside BT.709 at the same luminance (a gamut clip): toward its grey until no channel is negative
vec3 into_709(vec3 c) {
    float y = luminance(c), mn = min(c.r, min(c.g, c.b));
    if (y <= 0.0) return vec3(0.0);
    return mn < 0.0 ? y + (c - y) * (y / (y - mn)) : c;
}

// ICtCp as RenoDX's (its LMS with 4% crosstalk, close to but not exactly BT.2100's; PQ with 1 = 100 nits), for its
// HueICtCp: the hue turned toward the correct colour's, the chrominance kept, then clamped to AP1
const mat3 I_709_LMS = mat3(0.3027377353, 0.6117495665, 0.0903553244, 0.1620859767, 0.7139109355, 0.1237074041,
                            0.0392856878, 0.1400891479, 0.8122365101);
const mat3 I_PLMS_ICTCP = mat3(0.5, 0.5, 0.0, 1.6136999239, -3.3233960609, 1.7096961370, 4.3780624629, -4.2455398318,
                               -0.1325226311);
const mat3 I_ICTCP_PLMS = mat3(1.0, 0.0086064742, 0.1110335308, 1.0, -0.0086064742, -0.1110335308, 1.0, 0.5600463089,
                               -0.3206319458);
const mat3 I_LMS_709 = mat3(6.0977476238, -5.2489180410, 0.1211051942, -1.3743992515, 2.6269652232, -0.2472072550,
                            -0.0578843585, -0.1992054805, 1.2679476236);
const float I_M1 = 0.1593017578125, I_M2 = 78.84375, I_C1 = 0.8359375, I_C2 = 18.8515625, I_C3 = 18.6875;
vec3 i_pq_enc(vec3 c) { vec3 y = pow(max(c, 0.0) * 0.01, vec3(I_M1)); return pow((I_C1 + I_C2 * y) / (1.0 + I_C3 * y), vec3(I_M2)); }
vec3 i_pq_dec(vec3 e) { vec3 p = pow(max(e, 0.0), vec3(1.0 / I_M2)); return pow(max(p - I_C1, 0.0) / (I_C2 - I_C3 * p), vec3(1.0 / I_M1)) * 100.0; }
vec3 i_from_709(vec3 c) { return i_pq_enc(c * I_709_LMS) * I_PLMS_ICTCP; }
vec3 i_to_709(vec3 i) { return i_pq_dec(i * I_ICTCP_PLMS) * I_LMS_709; }
float i_div(float a, float b, float d) { return b != 0.0 ? a / b : d; }
vec3 hue_ictcp(vec3 incorrect_color, vec3 correct_color, float strength) {
    if (strength <= 0.0) return incorrect_color;
    vec3 a = i_from_709(incorrect_color), b = i_from_709(correct_color);
    vec2 bl = mix(a.yz, b.yz, strength);
    bl *= i_div(length(a.yz), length(bl), 1.0);
    return max(i_to_709(vec3(a.x, bl)) * BT709_AP1, 0.0) * AP1_BT709;
}

// above the knee: u = light past it times the curve's slope there (so the hand-over is smooth), q = room to the peak;
// RenoDX's Neutwo, q u / sqrt(u u + q q)
float neutwo(float u, float q) { return q * u * inversesqrt(u * u + q * q); }
const float KNEE = 0.5; // the game's curve output (before its grade and encode) where the roll-off begins
const float SDR_PULL = 0.75;        // a stop above the knee, how far the picture is pulled toward the one that keeps
                                    // the game's colour and continues its brightness, from the per-cone one (bright
                                    // colours paling toward white): 1 = the game's colour, 0 = per cone alone. All the
                                    // way (1) at the knee and below: the game's colour there
const float COLOUR_CEILING = 5.0;   // the peak, in the game's white, the colour is taken at (the brightness is the real
                                    // peak's): hue and paleness don't change with the display

#ifdef SWR_TM_FX
// the camera-effects pass's film grain: a hash of the pixel and the time (c3[8].x), the same for all channels
float fx_noise(vec2 uv) {
    float fr = f3(8, 0) - floor(f3(8, 0));
    float h = fma(fma(roundEven(uv.y * 8000.0), f1(1, 1), fr), f1(1, 2), fma(roundEven(uv.x * 8000.0), f1(1, 1), fr));
    float n = sin(h) * 493013.0;
    return n - floor(n);
}
// its column mask (every other column of c3[11].x times c3[9].w) and its moving scanline (c3[9], c3[10].y)
float fx_stripe(vec2 uv) {
    float px = floor(uv.x * f3(11, 0));
    return clamp(fma(floor(px * 0.5), -2.0, px) + f3(9, 3), 0.0, 1.0);
}
float fx_scan(vec2 uv) { return sin(fma(uv.y * f3(10, 1), 1.0 / f3(9, 0), -(f3(8, 0) * f3(9, 2) * 6.28))) * f3(9, 1); }
// the vignette: c3[7].x at the centre to c3[7].y at radius 1, c3[7].z the size, c3[7].w its strength
float fx_radial(vec2 uv) {
    float hr = 0.5 * f3(7, 2);
    return fma(f3(7, 1) - f3(7, 0), length((uv - hr) / hr), f3(7, 0));
}
// the game's camera-effects pass from its clamped curve result m: what it writes (gamma encoded)
vec3 fx_sdr(vec3 m, vec2 uv) {
    float y = dot(m, vec3(0.299, f1(0, 3), f1(1, 0)));
    vec3 t = vec3(f3(2, 0), f3(2, 1), f3(2, 2));
    vec3 s = clamp(y + (m - y) * f3(0, 2), 0.0, 1.0);                                  // saturation
    vec3 v = (s - y * t) * clamp(exp2(log2(y) * f3(2, 3)), 0.0, 1.0) + y * t + f3(1, 0); // shadow grade, lift
    vec3 k = clamp((v - 1.5) * f3(0, 3) + 0.5, 0.0, 1.0);                               // contrast
    vec3 p = exp2(f3(0, 1) * 0.454545438 * log2(k));                                     // gamma
    vec3 q = (p - f3(6, 0)) / clamp(1.0 - f3(6, 1), 0.0, 1.0);                           // levels
    float r = fx_radial(uv), vw = f3(7, 3);
    q = (q - q * r) * vw + (q - q * vw);                                                 // vignette
    float g = 1.0 / (f3(4, 1) + 1e-4);
    float lum = clamp(q.b * g * f1(1, 3) + q.g * g * f1(1, 3) + q.r * g * 0.33, 0.0, 1.0);
    vec3 e = clamp(q - (f3(4, 0) - lum * f3(4, 0)) * fx_noise(uv), 0.0, 1.0) * fx_stripe(uv) + fx_scan(uv); // grain
    return exp2(log2(abs(e)) * (2.2 / f3(5, 0)));
}
// HDR through the effects: the game's picture fx plus the HDR picture's excess over the game's normal pass (base),
// desaturated as the effects desaturate (c3[0].z: 0 is greyscale) and scaled by their brightness change; all display
// light, the game's white = 1, at most the peak
vec3 fx_carry(vec3 h, vec3 base, vec3 fx, float peak) {
    const vec3 y709 = vec3(0.2126390059, 0.7151686788, 0.0721923154);
    float k = clamp(dot(fx, y709) / max(dot(base, y709), 1e-5), 0.0, 4.0);
    vec3 d = h - base;
    float sat = max(f3(0, 2), 0.0);
    if (sat != 1.0) d = dot(d, y709) + (d - dot(d, y709)) * sat;
    vec3 r = max(fx + d * k, 0.0);
    float mx = max3(r);
    return mx > peak ? r * (peak / mx) : r;
}
#endif

// the HDR colour above the knee for a room to the peak (main runs it twice: at the real peak and at COLOUR_CEILING)
vec3 tm_colour(vec3 x, vec3 m, vec3 w, float k, float y0, float s, float room) {
    float yi = dot(x, w);
    vec3 c = m * (yi > k ? (y0 + neutwo(s * (yi - k), room)) / clamp(curve1(yi), 1e-6, 1.0) : 1.0); // m is clamped to 1
    // per channel in LMS: each cone through the same curve, back inside BT.709, then the hue turned toward the game's
    // colour in the darks and mids, less toward white (strength (1 - Y) / (1 - 0.18), as RenoDX's World of Tanks mod)
    vec3 r, hc = max(lms_from_709(x), vec3(1e-7));
    for (int i = 0; i < 3; i++) r[i] = hc[i] <= k ? curve1(hc[i]) : y0 + neutwo(s * (hc[i] - k), room);
    r = hue_ictcp(into_709(lms_to_709(r)), m, clamp((1.0 - luminance(m)) / (1.0 - 0.18), 0.0, 1.0));
    // pulled all the way to the game's colour up to the knee (the game's luma of the scene light), by SDR_PULL a stop above
    return mix(c, r, (1.0 - SDR_PULL) * smoothstep(k, 2.0 * k, yi));
}

void main() {
    // the alpha test, as the translation does it (the pass writes alpha 0)
    if (pc.alpha.x != 0.0) {
        float f = pc.alpha.y, r = pc.alpha.z;
        bool pass = f == 7.0 || (f == 1.0 && 0.0 < r) || (f == 2.0 && 0.0 == r) || (f == 3.0 && 0.0 <= r) ||
                    (f == 4.0 && 0.0 > r) || (f == 5.0 && 0.0 != r) || (f == 6.0 && 0.0 >= r);
        if (!pass) discard;
    }
    vec2 uv = v0.xy;
    vec2 luv = clamp(uv * vec2(f3(11, 0), f3(11, 1)) * vec2(f3(10, 2), f3(10, 3)), 0.0, 1.0);
    vec3 bloom = texture(bloom_a, luv).rgb + texture(bloom_b, luv).rgb;
#ifdef SWR_TM_FX
    bloom += bloom * texture(bloom_mask, uv).rgb * f3(3, 1);
#endif
    vec3 light = exp2(f3(0, 0)) * (bloom + texture(scene, uv).rgb); // the scene light, exposed
    // the player's exposure, highlights, shadows and contrast, on the scene light before anything uses it: HDR only, and
    // not run at their defaults (saturation comes last, on the display light). Then
    // inside BT.709 at the same luminance, as the scene buffer holds it (into_709). Not only rounding: shadows below 50
    // take the darkest light below 0 luminance (RenoDX's formula), which into_709 makes black. The game's curve turns
    // positive again for negative light (curve(-0.3) = 1.19, clipped to 1), so a negative channel would show at full
    if (pc.hdr.x > 0.0 && pc.grade != vec4(1.0))
        light = into_709(user_grade(max(light, vec3(0.0)), pc.grade.x, pc.grade.y, pc.grade.z, pc.grade.w));
    vec3 w = vec3(0.299, f1(0, 3), f1(1, 0)); // the game's luma weights (it applies them to its curve's output)
    vec3 t = vec3(f3(2, 0), f3(2, 1), f3(2, 2));
    float sh = f3(2, 3);
    vec3 m = clamp(curve(light), 0.0, 1.0);
    // the game's pass as it is: what it writes
#ifdef SWR_TM_FX
    vec3 game = fx_sdr(m, uv);
#else
    float ym = dot(m, w);
    vec3 gm = (m - ym * t) * clamp(exp2(log2(ym) * sh), 0.0, 1.0) + ym * t;
    vec3 game = exp2(log2(exp2(log2(abs(gm)) * (f3(0, 1) * 0.4545))) * (2.2 / f3(5, 0)));
#endif
    if (pc.hdr.x <= 0.0) {
        o = vec4(game, 0.0);
        return;
    }
    // the display exponent of the game's encode: stored = g^(c3[0].y 0.4545 2.2 / c3[5].x), shown as stored^2.2
    float ex = f3(0, 1) * 0.4545 * 2.2 / f3(5, 0) * 2.2;
    float peak = exp2(log2(max(pc.hdr.x, 1.0)) / ex); // the peak before the encode
    vec3 x = max(light, vec3(0.0));
    // the knee in scene light: where the game's curve reaches KNEE (a quadratic). A curve that never reaches it (not
    // Dread's) gets the game's own picture
    float qa = f1(0, CA) - KNEE * f1(0, 0), qb = 0.03 - 0.59 * KNEE;
    float k = (-qb + sqrt(qb * qb + 4.0 * qa * KNEE * f1(0, CE))) / (2.0 * qa);
    if (!(qa > 1e-4) || isnan(k) || isinf(k)) {
        o = vec4(game, 0.0);
        return;
    }
    float y0 = curve1(k), s = curve1_slope(k), room = max(peak - y0, 1e-4);
    // by the game's luma (its weights, on the scene light): the game's colour per pixel, its brightness continued to
    // the peak (tm_colour). Its colour as at COLOUR_CEILING, its brightness (the game's luma) as at the peak
    vec3 c = tm_colour(x, m, w, k, y0, s, room);
    // With little room above white (peak under twice the game's white) that colour, scaled down to fit, came out darker
    // than the game's own picture: there the ceiling goes toward the real peak
    float ceiling = mix(max(pc.hdr.x, 1.0), COLOUR_CEILING, smoothstep(1.0, 2.0, pc.hdr.x));
    vec3 cc = tm_colour(x, m, w, k, y0, s, max(exp2(log2(ceiling) / ex) - y0, 1e-4));
    float yc = dot(cc, w);
    if (yc > 1e-9) c = cc * (dot(c, w) / yc);
    if (any(isnan(c)) || any(isinf(c))) c = vec3(0.0); // never NaN to the screen
    float y = dot(c, w);
    vec3 g = (c - y * t) * clamp(exp2(log2(max(y, 1e-9)) * sh), 0.0, 1.0) + y * t; // no grade left above white
    vec3 lin = exp2(log2(max(g, vec3(0.0))) * ex); // display light, the game's white = 1
#ifdef SWR_TM_FX
    // the game's normal pass for this pixel, in the same terms: what the HDR picture's difference is measured from
    float yb = dot(m, w);
    vec3 gb = (m - yb * t) * clamp(exp2(log2(max(yb, 1e-9)) * sh), 0.0, 1.0) + yb * t;
    lin = fx_carry(lin, exp2(log2(max(gb, vec3(0.0))) * ex), exp2(log2(max(game, vec3(0.0))) * 2.2), max(pc.hdr.x, 1.0));
#endif
    if (pc.sat != 1.0) lin = user_saturation(lin, pc.sat); // the player's saturation, on the display light
    { float mx = max3(lin), pk = max(pc.hdr.x, 1.0); if (mx > pk) lin *= pk / mx; } // at most the peak, the colour kept
    lin *= pc.hdr.y; // the frame's 1.0 is UI white (the present pass puts it at the UI brightness)
    o = vec4(exp2(log2(max(lin, vec3(0.0))) / 2.2), 0.0); // stored as gamma 2.2, as the present pass decodes it
}
