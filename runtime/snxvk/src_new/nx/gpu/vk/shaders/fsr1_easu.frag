#version 450
#extension GL_GOOGLE_include_directive : require
#ifdef FSR_FP16
#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require
#endif
// AMD FSR 1's upscale (EASU, runtime/fsr/fsr1.glsl) of the composited 3D picture onto the full-size target the HUD is
// then drawn over (fsr.c). As gpu_gl.c FSR_EASU_FS.
layout(set = 0, binding = 0) uniform sampler2D img;
layout(push_constant) uniform PC {
    vec4 v; // rendered pixels per output pixel (xy)
} pc;
layout(location = 0) out vec4 o;
#include "../../../../../../fsr/fsr1.glsl"
void main() { o = vec4(fsr_easu(img, floor(gl_FragCoord.xy), pc.v.xy, 1.0 / vec2(textureSize(img, 0))), 1.0); }
