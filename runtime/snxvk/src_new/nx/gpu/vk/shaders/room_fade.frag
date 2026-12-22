#version 450
// SwitchRecomp: the scene beyond the room fades to black (runtime/roomfade.c; the same code as gpu_gl.c RF_FS).
// Blended dst * src. The pixel's ray meets the gameplay plane z = 0; its distance outside the room's polygon fades it.
layout(set = 0, binding = 0) uniform U { vec4 u[22]; };
layout(location = 0) out vec4 o;
vec2 pt(int s, int i) { vec4 v = u[s + i / 2]; return (i & 1) == 0 ? v.xy : v.zw; }
float dist(vec2 p, int s, int n) {
    float d = 1e30; bool inside = false; vec2 b = pt(s, n - 1);
    for (int i = 0; i < n; i++) {
        vec2 a = pt(s, i), e = b - a, w = p - a;
        w -= e * clamp(dot(w, e) / max(dot(e, e), 1e-6), 0.0, 1.0);
        d = min(d, dot(w, w));
        if ((a.y > p.y) != (b.y > p.y) && p.x < e.x * (p.y - a.y) / e.y + a.x) inside = !inside;
        b = a;
    }
    return inside ? 0.0 : sqrt(d);
}
float vis(vec2 p, int s, float n) { return 1.0 - smoothstep(u[3].w, u[3].w + u[4].z, dist(p, s, int(n))); }
void main() {
    vec2 n = vec2(2.0 * gl_FragCoord.x / u[5].x - 1.0, 1.0 - 2.0 * gl_FragCoord.y / u[5].y);
    vec3 d = u[1].xyz + n.x * u[2].xyz + n.y * u[3].xyz;
    float a = 0.0;
    if (d.z < -1e-3) {
        vec2 p = u[0].xy - d.xy * (u[0].z / d.z);
        a = u[1].w * vis(p, 6, u[4].x);
        if (u[2].w > 0.0) a = max(a, u[2].w * vis(p, 14, u[4].y));
    }
    vec2 m = smoothstep(u[5].zw, u[5].zw + 0.12, abs(n)); // no hard line at the middle 16:9 part
    a = max(a, 1.0 - max(m.x, m.y));
    a = mix(1.0, a, u[0].w);
    o = u[4].w > 0.0 ? vec4(1.0, a, a, 1.0) : vec4(vec3(a), 1.0);
}
