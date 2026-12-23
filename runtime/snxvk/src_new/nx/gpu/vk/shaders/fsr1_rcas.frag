#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef FSR_FP16
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#endif
// AMD FSR 1's sharpening (RCAS, runtime/fsr/fsr1.glsl) after the upscale (fsr.c). As gpu_gl.c FSR_RCAS_FS.
layout(set = 0, binding = 0) uniform sampler2D img;
layout(push_constant) uniform PC {
    vec4 v; // the sharpening (x): exp2(-stops), 1 = the most
} pc;
layout(location = 0) out vec4 o;
#include "../../../../../../fsr/fsr1.glsl"
void main() { o = vec4(fsr_rcas(img, gl_FragCoord.xy, 1.0 / vec2(textureSize(img, 0)), pc.v.x), 1.0); }
