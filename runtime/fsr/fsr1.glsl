/* AMD FidelityFX Super Resolution 1 (FSR 1): EASU (edge-adaptive upscale) and RCAS (sharpening), from ffx_fsr1.h
   v1.20210629 (FidelityFX-FSR v1.0.2, commit a21ffb8f), written out as plain GLSL and CHANGED to cost less than half on weak
   graphics chips (an Iris Xe: 2.25 -> 1.2 ms for a 1920x1200 output; the original cost it more than the smaller picture saved):
   - both filter the green channel only, AMD's own stand-in for brightness; red and blue take the same change on top of a
     bilinear (EASU) or unfiltered (RCAS) picture. 5 texture reads instead of 12, and 3 instead of 5
   - where the 12 texels around a pixel are nearly even (FSR_EVEN), plain bilinear: it looks the same there
   - the direction of an edge comes from four gradients weighed together; the exact division and square root
   - 16-bit math where FSR_FP16 is defined (Native Vulkan, on a GPU that has it)
   Checked against the original on a shot of a boss fight, shrunk 1.5x and enlarged again: 30.8 against 31.0 dB to the full
   picture (bilinear 30.5), no difference by eye.
   Shared by both renderers: OpenGL through fsr1_glsl.h, Native Vulkan through shaders/fsr1_*.frag
   (work-profiler/gen_spv_headers.py makes both).

   Copyright (c) 2021 Advanced Micro Devices, Inc. All rights reserved.
   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
   persons to whom the Software is furnished to do so, subject to the following conditions:
   The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
   Software.
   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE. */
#ifdef FSR_FP16
#define H float16_t
#define H2 f16vec2
#define H4 f16vec4
#else
#define H float
#define H2 vec2
#define H4 vec4
#endif
#define FSR_EVEN 0.05
/* FsrEasuTapF's weight for four taps at once: ox, oy = where they are from the output pixel */
H4 fsr_taps(H4 ox, H4 oy, H2 dir, H2 len, H lob, H clp){
  H4 vx=(ox*dir.x+oy*dir.y)*len.x, vy=(oy*dir.x-ox*dir.y)*len.y, d2=min(vx*vx+vy*vy,H4(clp));
  H4 wB=H(0.4)*d2-H(1.0), wA=lob*d2-H(1.0); wB*=wB; wA*=wA; wB=H(1.5625)*wB-H(0.5625); return wB*wA; }
/* ip: the output pixel (integer); k: rendered pixels per output pixel; r: 1 / the source texture's size. The 12 texels:
      b c
    e f g h      the output pixel is between f, g, j and k
    i j k l
      n o   */
vec3 fsr_easu(sampler2D t, vec2 ip, vec2 k, vec2 r){
  vec2 at=ip*k+(0.5*k-0.5), fp=floor(at), pp=at-fp, p0=fp*r+vec2(1.0,-1.0)*r;
  H4 bczz=H4(textureGather(t,p0,1)), ijfe=H4(textureGather(t,p0+vec2(-1.0,2.0)*r,1)), klhg=H4(textureGather(t,p0+vec2(1.0,2.0)*r,1)), zzon=H4(textureGather(t,p0+vec2(0.0,4.0)*r,1));
  vec3 lin=textureLod(t,(at+0.5)*r,0.0).rgb;
  H2 mn=min(min(bczz.xy,zzon.zw),min(min(ijfe.xy,ijfe.zw),min(klhg.xy,klhg.zw))), mx=max(max(bczz.xy,zzon.zw),max(max(ijfe.xy,ijfe.zw),max(klhg.xy,klhg.zw)));
  if(max(mx.x,mx.y)-min(mn.x,mn.y)<H(FSR_EVEN)) return lin;
  H2 p=H2(pp), q=H(1.0)-p; H4 w=H4(q.x*q.y,p.x*q.y,q.x*p.y,p.x*p.y);   /* f, g, j, k */
  H4 mid=H4(ijfe.z,klhg.w,ijfe.y,klhg.x), left=H4(ijfe.w,ijfe.z,ijfe.x,ijfe.y), right=H4(klhg.w,klhg.z,klhg.x,klhg.y), up=H4(bczz.x,bczz.y,ijfe.z,klhg.w), down=H4(ijfe.y,klhg.x,zzon.w,zzon.z);
  H4 dx=right-left, dy=down-up, lx=min(abs(dx)/max(max(abs(right-mid),abs(mid-left)),H4(0.001)),H4(1.0)), ly=min(abs(dy)/max(max(abs(down-mid),abs(mid-up)),H4(0.001)),H4(1.0));
  H2 dir=H2(dot(dx,w),dot(dy,w)); H len=dot(lx*lx+ly*ly,w)*H(0.5); len*=len;
  H d=dot(dir,dir); dir= d<H(0.0001)? H2(1.0,0.0) : dir*inversesqrt(d);
  H stretch=H(1.0)/max(abs(dir.x),abs(dir.y)); H2 len2=H2(H(1.0)+(stretch-H(1.0))*len,H(1.0)-H(0.5)*len);
  H lob=H(0.5)-H(0.29)*len, clp=H(1.0)/lob;
  H4 wa=fsr_taps(H4(0.0,1.0,1.0,0.0)-p.x,H4(-1.0,-1.0,2.0,2.0)-p.y,dir,len2,lob,clp), wb=fsr_taps(H4(-1.0,0.0,0.0,-1.0)-p.x,H4(1.0,1.0,0.0,0.0)-p.y,dir,len2,lob,clp), wc=fsr_taps(H4(1.0,2.0,2.0,1.0)-p.x,H4(1.0,1.0,0.0,0.0)-p.y,dir,len2,lob,clp);
  H g=(dot(wa,H4(bczz.xy,zzon.zw))+dot(wb,ijfe)+dot(wc,klhg))/dot(wa+wb+wc,H4(1.0));
  g=clamp(g,min(min(mid.x,mid.y),min(mid.z,mid.w)),max(max(mid.x,mid.y),max(mid.z,mid.w)));
  return max(lin+(float(g)-lin.g),vec3(0.0)); }
/* at: the pixel (gl_FragCoord.xy); r: 1 / the texture's size; sharp: exp2(-stops), 1 = the most */
vec3 fsr_rcas(sampler2D t, vec2 at, vec2 r, float sharp){
  vec3 e=texelFetch(t,ivec2(at),0).rgb; H4 lu=H4(textureGather(t,(at-0.5)*r,1)), dr=H4(textureGather(t,(at+0.5)*r,1));
  H g=H(e.g); H4 n=H4(lu.x,lu.z,dr.x,dr.z);   /* left, up, down, right */
  H mn=min(min(n.x,n.y),min(n.z,n.w)), mx=max(max(n.x,n.y),max(n.z,n.w));
  H hitMin=min(mn,g)/max(H(4.0)*mx,H(0.001)), hitMax=(H(1.0)-max(mx,g))/min(H(4.0)*mn-H(4.0),H(-0.001));
  H lobe=max(H(-0.1875),min(max(-hitMin,hitMax),H(0.0)))*H(sharp);
  H o=(lobe*dot(n,H4(1.0))+g)/(H(4.0)*lobe+H(1.0));
  return max(e+(float(o)-e.g),vec3(0.0)); }
