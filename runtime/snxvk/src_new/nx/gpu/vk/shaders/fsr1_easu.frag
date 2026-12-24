#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef FSR_FP16
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#endif
// AMD FSR 1's upscale (EASU, runtime/fsr/fsr1.glsl) of the composited 3D picture onto the full-size target the HUD is
// then drawn over (fsr.c). As gpu_gl.c FSR_EASU_FS.
layout(set = 0, binding = 0) uniform sampler2D img;
layout(push_constant) uniform PC {
    vec4 v; // rendered pixels per output pixel (xy); SWR_TM_HDR: z, the fold of the peak
} pc;
layout(location = 0) out vec4 o;
#include "../../../../../../fsr/fsr1.glsl"
#ifdef SWR_TM_HDR
// SWR, HDR from the game's tone map (fsr.c: fsr1_easu_hdr_spv.h, this file with SWR_TM_HDR defined): the picture came in brought
// into 0..1 by x / (1 + x) (fsr1_fold.frag) and goes out unfolded to the HDR values it was. pc.v.z: the fold of the
// peak, the most the tone map writes: the filter's small overshoot near the top of 0..1 would unfold many times brighter
vec3 unfold(vec3 t) { t = clamp(t, 0.0, pc.v.z); return t / (1.0 - t); }
void main() { o = vec4(unfold(fsr_easu(img, floor(gl_FragCoord.xy), pc.v.xy, 1.0 / vec2(textureSize(img, 0)))), 1.0); }
#else
void main() { o = vec4(fsr_easu(img, floor(gl_FragCoord.xy), pc.v.xy, 1.0 / vec2(textureSize(img, 0))), 1.0); }
#endif
