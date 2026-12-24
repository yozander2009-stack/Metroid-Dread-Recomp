#version 450
// SWR, HDR from the game's tone map (fsr.c): the small composite, RGBA16F with highlights above 1, brought into 0..1 by
// x / (1 + x) before FSR 1's FXAA, EASU and RCAS, which are made for 0..1; the last of them unfolds it (SWR_TM_HDR)
layout(set = 0, binding = 0) uniform sampler2D img;
layout(location = 0) out vec4 o;
void main() {
    vec3 x = max(texelFetch(img, ivec2(gl_FragCoord.xy), 0).rgb, vec3(0.0));
    o = vec4(x / (1.0 + x), 1.0);
}
