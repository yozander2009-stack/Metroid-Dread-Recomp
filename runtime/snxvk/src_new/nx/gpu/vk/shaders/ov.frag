#version 450
// SwitchRecomp: the in-game menu, photo mode's bar, notices and plugin HUDs on an HDR swapchain (ui.c vk_ov_draw), after
// the HDR step, so they stay at paper white and are never expanded with the 3D picture under them. ui.frag's quads: the
// texel (alpha premultiplied) times the colour. The blend is in linear light there, the menu's colours are made for a
// blend in the display encoding: alpha is bent to match it (exact over black and for black; opaque pixels as they are).
layout(set = 0, binding = 0) uniform sampler2D atlas;
layout(push_constant) uniform Picture {
    vec2 size;
    uint mode;   // 1 scRGB FP16 (1.0 = 80 nits), 2 HDR10 PQ
    float paper; // nits of white
} pc;
layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 o;
vec3 pq(vec3 nits) {
    vec3 l = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(0.1593017578125));
    return pow((0.8359375 + 18.8515625 * l) / (1.0 + 18.6875 * l), vec3(78.84375));
}
void main() {
    vec4 c = clamp(texture(atlas, v_uv) * vec4(v_color.rgb, 1.0) * v_color.a, 0.0, 1.0);
    vec3 nits = pow(c.rgb, vec3(2.2)) * pc.paper;
    if (pc.mode == 2u) { // PQ blends about as the display encoding does: alpha as it is
        const mat3 to2020 = mat3(0.6274, 0.0691, 0.0164, 0.3293, 0.9195, 0.0880, 0.0433, 0.0114, 0.8956);
        o = vec4(c.a > 0.0 ? pq(max(to2020 * (pow(c.rgb / c.a, vec3(2.2)) * pc.paper), vec3(0.0))) * c.a : vec3(0.0), c.a);
    } else
        o = vec4(nits / 80.0, 1.0 - pow(1.0 - c.a, 2.2));
}
