/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* aspect=window (loader.c): the game's base render size from the window's drawable, and the letterbox the presenters
   use (gpu_gl.c screen_quad; snxvk renderer.c has the same rule). Pure, so a test can include it
   (work-profiler/test_aspect_window.c).
   A window wider than the base keeps the base height and gets more columns (Hor+: more world at the sides); a taller
   one keeps the base width and gets more rows (Vert+: more above and below). The free side is the nearest even size
   (the game halves and quarters its targets). Neither side may pass AW_MAX: the runtime reads no texture larger than
   16384 (gpu_gl.c tex_from_tic_), so past it the shape is kept and the picture is scaled. */
#ifndef SWR_ASPECT_WINDOW_H
#define SWR_ASPECT_WINDOW_H
#include <stdint.h>

enum { AW_MAX=16384 };

/* window ww x wh, game base bw x bh -> *w x *h. 0 = the window has the base's shape: keep the base */
static int aspect_window_size(uint32_t ww, uint32_t wh, uint32_t bw, uint32_t bh, uint32_t* w, uint32_t* h){
  *w=bw; *h=bh;
  if(!ww || !wh || !bw || !bh) return 0;
  uint64_t a=(uint64_t)ww*bh, b=(uint64_t)wh*bw;
  if(a==b) return 0;
  int wide= a>b;
  uint64_t num= wide? (uint64_t)bh*ww : (uint64_t)bw*wh, den= wide? wh : ww;
  uint64_t x=((num+den)/(2*den))*2;   /* the free side: nearest even */
  if(x<2) x=2;
  if(x>AW_MAX){   /* past the texture limit: keep the shape, scale the picture */
    if(wide){ *w=AW_MAX; *h=(uint32_t)(((uint64_t)AW_MAX*wh/ww)&~1ull); } else { *h=AW_MAX; *w=(uint32_t)(((uint64_t)AW_MAX*ww/wh)&~1ull); }
    if(!*w) *w=2;
    if(!*h) *h=2;
    return 1; }
  if(wide) *w=(uint32_t)x; else *h=(uint32_t)x;
  return 1; }

/* the largest rectangle of the picture's shape that fits the window, centred by the caller. With fill (aspect=window
   in use) a bar no wider than two of the picture's pixels on the screen is rounding, not shape: the picture covers the
   window there. The picture is the window's shape to the nearest even pixel; that pixel, seen on the other axis of a
   near-16:9 picture, is up to 1.8 pixels of the picture (1600/900). The stretch this leaves is at most 2 pixels in
   1600, 0.13 %. Without fill this is the presenters' letterbox as it always was */
static void aw_letterbox(uint32_t ww, uint32_t wh, uint32_t fw, uint32_t fh, int fill, uint32_t* dw, uint32_t* dh){
  *dw=ww; *dh=(uint32_t)((uint64_t)ww*fh/fw);
  if(*dh>wh){ *dh=wh; *dw=(uint32_t)((uint64_t)wh*fw/fh); }
  if(!fill) return;
  if(ww-*dw<=2*((ww+fw-1)/fw)) *dw=ww;   /* two picture pixels, rounded up, in window pixels */
  if(wh-*dh<=2*((wh+fh-1)/fh)) *dh=wh; }
#endif
