#version 450
// SWR XeGTAO (dlss.c): the AO factor, multiplied into the scene target by the pipeline's blend, behind the game's fog
layout(set = 0, binding = 0) uniform sampler2D aoF;
layout(set = 0, binding = 1) uniform sampler2D vz; // view distance (level 0 = full size)
layout(set = 0, binding = 2) uniform sampler2D albT; // the G-buffer albedo: alpha = the game's distance fog amount
layout(set = 0, binding = 3) uniform sampler2D nrmT; // the G-buffer normals: alpha = its other fog layer's amount
layout(push_constant) uniform PC {
    vec4 a;  // x strength, y 1 = the AO term is half size, z 1 = the fog is known
    vec4 pl; // background fade (dlss.c ao_plane): the plane in view space
    vec4 pp; // P00 P11, fade start, end (end <= start: off)
    vec4 f1, f2; // the colours of the game's two fog layers
} pc;
layout(location = 0) out vec4 o;
void main() {
    ivec2 f = ivec2(gl_FragCoord.xy);
    float v;
    if (pc.a.y < 0.5) v = texelFetch(aoF, f, 0).r;
    else { /* SWR: half size: the 2x2 nearest AO texels, bilinear weights times depth similarity to this pixel (each texel
              was computed at full-size pixel 2q), so AO does not spill across an edge between a near and a far surface */
        ivec2 hs = textureSize(aoF, 0) - 1, zs = textureSize(vz, 0) - 1;
        float zc = texelFetch(vz, f, 0).r;
        vec2 u = vec2(f) * 0.5;
        ivec2 q0 = ivec2(floor(u));
        vec2 fr = u - vec2(q0);
        float s = 0.0, ws = 0.0, bd = 1e30, ba = 1.0;
        for (int j = 0; j < 4; j++) {
            ivec2 d = ivec2(j & 1, j >> 1), q = min(q0 + d, hs);
            float zq = texelFetch(vz, min(q * 2, zs), 0).r, aq = texelFetch(aoF, q, 0).r;
            float bw = (d.x == 1 ? fr.x : 1.0 - fr.x) * (d.y == 1 ? fr.y : 1.0 - fr.y), dz = abs(zq - zc) / max(min(zc, zq), 1.0);
            float w = bw * exp(-dz * 40.0);
            s += aq * w; ws += w;
            if (bw > 0.0 && dz < bd) { bd = dz; ba = aq; }
        }
        v = ws > 1e-4 ? s / ws : ba;
    }
    if (pc.pp.w > pc.pp.z) { // same view position as cam_mv.comp: row 0 = the top
        float d = texelFetch(vz, f, 0).r;
        vec2 s = (vec2(f) + 0.5) / vec2(textureSize(vz, 0));
        vec3 p = vec3((2.0 * s.x - 1.0) * d / pc.pp.x, (1.0 - 2.0 * s.y) * d / pc.pp.y, -d);
        v = mix(1.0, v, 1.0 - smoothstep(pc.pp.z, pc.pp.w, dot(pc.pl.xyz, p) + pc.pl.w));
    }
    // the ambient light is already fogged: the G-buffer shaders end with light = mix(mix(light, f1, n), f2, m), n and m kept
    // in the normal and albedo targets' alpha. AO darkens the light and leaves the fog in front of it as it is:
    // result = light * v + fog * (1 - v), the blend being ONE, SRC_ALPHA
    v = mix(1.0, v, pc.a.x);
    vec3 fog = vec3(0.0);
    if (pc.a.z > 0.5) {
        float m = texelFetch(albT, f, 0).a, n = texelFetch(nrmT, f, 0).a;
        fog = pc.f1.rgb * n * (1.0 - m) + pc.f2.rgb * m;
    }
    o = vec4(fog * (1.0 - v), v);
}
