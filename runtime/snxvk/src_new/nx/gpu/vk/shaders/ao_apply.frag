#version 450
// SWR XeGTAO (dlss.c): the AO factor, multiplied into the scene target by the pipeline's blend (dst * src colour)
layout(set = 0, binding = 0) uniform sampler2D aoF;
layout(set = 0, binding = 1) uniform sampler2D vz; // view distance (level 0 = full size)
layout(push_constant) uniform PC {
    vec4 a;  // x strength
    vec4 pl; // background fade (dlss.c ao_plane): the plane in view space
    vec4 pp; // P00 P11, fade start, end (end <= start: off)
} pc;
layout(location = 0) out vec4 o;
void main() {
    ivec2 f = ivec2(gl_FragCoord.xy);
    float v = texelFetch(aoF, f, 0).r;
    if (pc.pp.w > pc.pp.z) { // same view position as cam_mv.comp: row 0 = the top
        float d = texelFetch(vz, f, 0).r;
        vec2 s = (vec2(f) + 0.5) / vec2(textureSize(vz, 0));
        vec3 p = vec3((2.0 * s.x - 1.0) * d / pc.pp.x, (1.0 - 2.0 * s.y) * d / pc.pp.y, -d);
        v = mix(1.0, v, 1.0 - smoothstep(pc.pp.z, pc.pp.w, dot(pc.pl.xyz, p) + pc.pl.w));
    }
    o = vec4(vec3(mix(1.0, v, pc.a.x)), 1.0);
}
