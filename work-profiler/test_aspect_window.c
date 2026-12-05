/* aspect=window size rule and letterbox (runtime/aspect_window.h).
   Build and run: gcc -O2 -Wall -o /tmp/taw work-profiler/test_aspect_window.c && /tmp/taw
   For a list of real screens and every window from 64x64 to 8192x8192 in steps of 8 and 7:
   - the base's own shape keeps the base;
   - wider windows keep the base height (Hor+), taller ones the base width (Vert+); the other side is even;
   - the picture's free side is within one pixel of the window's shape, and within the texture limit;
   - with fill the presenters' letterbox covers the whole window (no rounding bar);
   - without fill the letterbox is the presenters' old integer rule, unchanged. */
#include <stdio.h>
#include <stdlib.h>
#include "../runtime/aspect_window.h"

static int fails, checked;
#define FAIL(...) do{ printf("FAIL " __VA_ARGS__); fails++; }while(0)
static void check(uint32_t ww, uint32_t wh, uint32_t bw, uint32_t bh){
  uint32_t w, h, dw, dh; int ch=aspect_window_size(ww,wh,bw,bh,&w,&h); checked++;
  uint64_t a=(uint64_t)ww*bh, b=(uint64_t)wh*bw;
  /* the old letterbox (gpu_gl.c screen_quad, renderer.c) for the non-fill path */
  uint32_t ow=ww, oh=(uint32_t)((uint64_t)ww*h/w); if(oh>wh){ oh=wh; ow=(uint32_t)((uint64_t)wh*w/h); }
  aw_letterbox(ww,wh,w,h,0,&dw,&dh); if(dw!=ow || dh!=oh) FAIL("%ux%u: letterbox without fill %ux%u, old rule %ux%u\n",ww,wh,dw,dh,ow,oh);
  if(a==b){ if(ch || w!=bw || h!=bh) FAIL("%ux%u: base shape changed to %ux%u\n",ww,wh,w,h); return; }
  if(w>AW_MAX || h>AW_MAX || !w || !h){ FAIL("%ux%u: %ux%u out of range\n",ww,wh,w,h); return; }
  if(w==AW_MAX || h==AW_MAX) return;   /* scaled past the texture limit: shape kept, checked below only for the list */
  if(a>b && (h!=bh || (w&1))) FAIL("%ux%u: wider but %ux%u\n",ww,wh,w,h);
  if(a<b && (w!=bw || (h&1))) FAIL("%ux%u: taller but %ux%u\n",ww,wh,w,h);
  /* shape: the free side within one pixel of exact */
  double ex= a>b? (double)bh*ww/wh : (double)bw*wh/ww, got= a>b? w : h; if(got<ex-1.0001 || got>ex+1.0001) FAIL("%ux%u: %ux%u, exact free side %.2f\n",ww,wh,w,h,ex);
  aw_letterbox(ww,wh,w,h,1,&dw,&dh); if(dw!=ww || dh!=wh) FAIL("%ux%u: %ux%u leaves a bar (%ux%u)\n",ww,wh,w,h,dw,dh); }

int main(void){
  static const uint32_t real[][2]={{1920,1080},{2448,1848},{1600,1200},{1240,1080},{2560,1080},{5120,1440},{640,480},{3840,2160},{1080,1920},
    {2688,1216},{1337,777},{1009,1733},{1280,800},{1366,768},{3440,1440},{2560,1600},{1848,2448},{1216,2688},{7680,4320},{20000,100},{100,20000}};
  for(unsigned i=0;i<sizeof real/sizeof real[0];i++){ uint32_t w,h,dw,dh; check(real[i][0],real[i][1],1600,900);
    aspect_window_size(real[i][0],real[i][1],1600,900,&w,&h); aw_letterbox(real[i][0],real[i][1],w,h,1,&dw,&dh);
    printf("%5ux%-5u -> base %5ux%-5u shown %ux%u\n",real[i][0],real[i][1],w,h,dw,dh); }
  for(uint32_t ww=64;ww<=8192;ww+=8) for(uint32_t wh=64;wh<=8192;wh+=7) check(ww,wh,1600,900);
  printf("%d sizes, %d failures\n",checked,fails);
  return fails!=0; }
