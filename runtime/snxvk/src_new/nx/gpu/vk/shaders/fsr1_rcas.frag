#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef FSR_FP16
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#endif
// AMD FSR 1's sharpening (RCAS, runtime/fsr/fsr1.glsl) after the upscale (fsr.c). As gpu_gl.c FSR_RCAS_FS.
layout(set = 0, binding = 0) uniform sampler2D img;
layout(push_constant) uniform PC {
    vec4 v; // the sharpening (x): exp2(-stops), 1 = the most; SWR_TM_HDR: z, the fold of the peak
} pc;
layout(location = 0) out vec4 o;
#include "../../../../../../fsr/fsr1.glsl"
#ifdef SWR_TM_HDR
// SWR, HDR from the game's tone map (fsr.c: fsr1_rcas_hdr_spv.h, this file with SWR_TM_HDR defined): the picture came in brought
// into 0..1 by x / (1 + x) (fsr1_fold.frag) and goes out unfolded to the HDR values it was. pc.v.z: the fold of the
// peak, the most the tone map writes: the filter's small overshoot near the top of 0..1 would unfold many times brighter
vec3 unfold(vec3 t) { t = clamp(t, 0.0, pc.v.z); return t / (1.0 - t); }
void main() { o = vec4(unfold(fsr_rcas(img, gl_FragCoord.xy, 1.0 / vec2(textureSize(img, 0)), pc.v.x)), 1.0); }
#else
void main() { o = vec4(fsr_rcas(img, gl_FragCoord.xy, 1.0 / vec2(textureSize(img, 0)), pc.v.x), 1.0); }
#endif
