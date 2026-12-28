/* The rough reflections' numbers, the same in both renderers (ssr.glsl says what each is): the trace pass's u2 (its first is
   the size's level), u3, u4; the filter passes' step and reach; how much brighter than the light on screen the cube maps may be
   taken to be; the scene width from which the light is a quarter of its size, not half */
#define SSR_TRACE {{0, 3000.f, 40.f, 32.f}, {.5f, .75f, .8f, .35f}, {240.f, 0, 0, 0}}
#define SSR_BLUR {{1.f, 2.f}, {3.f, 1.f}, {6.f, 1.f}}
#define SSR_CALMAX 4.f
#define SSR_WIDE 2600
#define SSR_CALTIME 1.5 /* seconds the scale takes to follow the picture */
static float ssr_share(u64 now) { /* once a frame: its part of that time */
    static u64 last;
    double d = last && now > last ? (double)(now - last) / 1e9 : 0.0;
    last = now;
    return (float)((d > 0.1 ? 0.1 : d) / SSR_CALTIME);
}
int ssr_started(void); /* main.c: rough_ssr was on at the start, when the shaders were changed for it */
