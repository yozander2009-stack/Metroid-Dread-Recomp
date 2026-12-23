#version 450
#extension GL_GOOGLE_include_directive : require
// FXAA ([Graphics] antialiasing=1) on the small 3D picture before FSR 1 upscales it (fsr.c)
layout(set = 0, binding = 0) uniform sampler2D img;
layout(location = 0) out vec4 o;
#include "fxaa.glsl"
void main() { o = vec4(fxaa(gl_FragCoord.xy / vec2(textureSize(img, 0))), 1.0); }
