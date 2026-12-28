/* Screen-space global illumination ([Graphics] ssgi 0..100 = strength): one bounce of coloured light from what is on
   screen. Shared by both renderers: OpenGL through ssgi_glsl.h (gpu_gl.c gi_*), Native Vulkan through shaders/ssgi_*.comp|frag
   (dlss.c gi_*); work-profiler/gen_spv_headers.py makes both. SSGI_PASS picks the pass:
   1 reproject  last frame's lit scene (6) moved to where this frame shows it, with 3 smaller levels
   2 gather     per slice, the horizon search of XeGTAO (Intel, MIT: runtime/xegtao/LICENSE.txt): each sample that raises
                the horizon covers an arc of the hemisphere; the arc's cosine weight times the sample's light is added
   3 denoise    edge-aware 3x3 blur, run at growing steps
   4 taken off  what pass 5 adds and the fog in front of the surface, at this size: pass 6 takes both off the lit scene again,
                so light bounces once and fog lights nothing
   5 apply      albedo * light * (1 - fog) added to the game's ambient light, which its G-buffer shaders write already
                fogged (two layers, their amounts in normal.a and albedo.a): the bounce is dimmed by the fog in front of it
   6 capture    the lit scene before the post effects, shrunk, less what pass 4 says
   Sizes: the passes run at 1 / 2^lv of the scene's size; pixel q stands for the scene's pixel q << lv.
   View space here: x right, y up, z into the picture (the game's z points at the camera). */
#ifdef VULKAN
layout(push_constant) uniform PC { vec4 u[8]; } pc;
#define U(i) pc.u[i]
#else
uniform vec4 u[8];
#define U(i) u[i]
#endif
#define SMP(b) layout(binding=b) uniform sampler2D
#define IMG(b) layout(rgba16f,binding=b) writeonly uniform image2D
#if SSGI_PASS != 5
layout(local_size_x=8,local_size_y=8) in;
#endif
const float VOID_Z=1.0e7;
vec3 vpos(vec2 sp,vec4 ndc,float z){ return vec3((ndc.xy*sp+ndc.zw)*z,z); }
/* the G-buffer normal of the scene's pixel f; w 0 where nothing wrote one */
vec4 gnrm(sampler2D t,ivec2 f){ vec3 g=texelFetch(t,clamp(f,ivec2(0),textureSize(t,0)-1),0).xyz*2.0-1.0; float l=length(g);
  return abs(l-1.0)<0.15? vec4(vec3(g.x,g.y,-g.z)/l,1.0) : vec4(0.0,0.0,-1.0,0.0); }
float luma(vec3 c){ return dot(c,vec3(0.2126,0.7152,0.0722)); }

#if SSGI_PASS == 1
/* u0 size, 1/size; u1 ndc; u2..u4 rows x, y, w of this view space -> last frame's clip space; u5 lv, last frame valid */
SMP(0) vz; SMP(1) hist;
IMG(4) o0; IMG(5) o1; IMG(6) o2; IMG(7) o3;
shared vec4 sd[8][8];
vec4 rep(ivec2 p){ ivec2 s=ivec2(U(0).xy); p=min(p,s-1); if(U(5).y<0.5) return vec4(0.0,0.0,0.0,1.0);
  ivec2 f=min(p<<int(U(5).x),textureSize(vz,0)-1); float z=texelFetch(vz,f,0).r; vec2 sp=(vec2(p)+0.5)*U(0).zw;
  if(z<VOID_Z){ vec4 v=vec4(vpos((vec2(f)+0.5)/vec2(textureSize(vz,0)),U(1),z),1.0); v.z=-v.z;
    float w=dot(U(4),v); if(w<=1e-3) return vec4(0.0,0.0,0.0,1.0); sp=vec2(0.5)+vec2(0.5,-0.5)*vec2(dot(U(2),v),dot(U(3),v))/w; }
  vec2 o=max(-sp,sp-1.0); float k=1.0-smoothstep(0.0,0.1,max(o.x,o.y));   /* came into view: the light at the edge, fading */
  return vec4(max(textureLod(hist,clamp(sp,vec2(0.0),vec2(1.0)),0.0).rgb,vec3(0.0))*k,1.0); }
/* small bright spots do not take over a level: weighted by inverse brightness */
vec4 avg(vec4 a,vec4 b,vec4 c,vec4 d){ vec4 w=1.0/(1.0+vec4(luma(a.rgb),luma(b.rgb),luma(c.rgb),luma(d.rgb))); return (a*w.x+b*w.y+c*w.z+d*w.w)/dot(w,vec4(1.0)); }
void main(){ ivec2 g=ivec2(gl_GlobalInvocationID.xy), t=ivec2(gl_LocalInvocationID.xy), b=g*2;
  vec4 a0=rep(b), a1=rep(b+ivec2(1,0)), a2=rep(b+ivec2(0,1)), a3=rep(b+ivec2(1,1));
  imageStore(o0,b,a0); imageStore(o0,b+ivec2(1,0),a1); imageStore(o0,b+ivec2(0,1),a2); imageStore(o0,b+ivec2(1,1),a3);
  vec4 m=avg(a0,a1,a2,a3); imageStore(o1,g,m); sd[t.x][t.y]=m; barrier();
  if(t.x%2==0 && t.y%2==0){ m=avg(sd[t.x][t.y],sd[t.x+1][t.y],sd[t.x][t.y+1],sd[t.x+1][t.y+1]); imageStore(o2,g/2,m); sd[t.x][t.y]=m; }
  barrier();
  if(t.x%4==0 && t.y%4==0){ m=avg(sd[t.x][t.y],sd[t.x+2][t.y],sd[t.x][t.y+2],sd[t.x+2][t.y+2]); imageStore(o3,g/4,m); } }

#elif SSGI_PASS == 2
/* u0 size, 1/size; u1 ndc; u2 radius, slices, steps, normals; u3 lv */
SMP(0) vz; SMP(1) nrmT; SMP(2) rad;
IMG(4) o0;
const float PI=3.14159265, HPI=1.57079633;
float fz(ivec2 p){ return texelFetch(vz,clamp(p,ivec2(0),textureSize(vz,0)-1),0).r; }
vec3 dnrm(ivec2 f,vec3 P){ vec2 is=1.0/vec2(textureSize(vz,0)), sp=(vec2(f)+0.5)*is;
  float l=fz(f-ivec2(1,0)), r=fz(f+ivec2(1,0)), t=fz(f-ivec2(0,1)), b=fz(f+ivec2(0,1));
  vec3 dx= abs(l-P.z)<abs(r-P.z)? P-vpos(sp-vec2(is.x,0.0),U(1),l) : vpos(sp+vec2(is.x,0.0),U(1),r)-P;
  vec3 dy= abs(t-P.z)<abs(b-P.z)? P-vpos(sp-vec2(0.0,is.y),U(1),t) : vpos(sp+vec2(0.0,is.y),U(1),b)-P;
  vec3 n=cross(dx,dy); float k=dot(n,n); if(!(k>1e-12)) return vec3(0.0,0.0,-1.0); n*=inversesqrt(k); return dot(n,P)>0.0? -n : n; }
/* the cosine weight between the view direction and the horizon angle h (XeGTAO's arc integral) */
float arc(float h,float n,float cn,float sn){ return (cn+2.0*h*sn-cos(2.0*h-n))*0.25; }
/* a fixed 4x4 pattern: the denoiser's first steps average whole tiles of it, so nothing is left to crawl or flicker */
vec2 noise(ivec2 p){ int i=((p.x&1)^(p.y&1))*8+(p.y&1)*4+(((p.x>>1)&1)^((p.y>>1)&1))*2+((p.y>>1)&1), j=(i*5+3)&15; return (vec2(float(i),float(j))+0.5)/16.0; }
void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(U(0).xy)))) return;
  int lv=int(U(3).x); ivec2 f=min(p<<lv,textureSize(vz,0)-1); vec2 sp=(vec2(f)+0.5)/vec2(textureSize(vz,0)); float z=fz(f);
  if(!(z<VOID_Z)){ imageStore(o0,p,vec4(0.0)); return; }
  vec3 P=vpos(sp,U(1),z*0.9999), V=normalize(-P); vec4 gn= U(2).w>0.5? gnrm(nrmT,f) : vec4(0.0); vec3 N= gn.w>0.5? gn.xyz : dnrm(f,P);
  float er=U(2).x, fr=0.615*er, fm=-1.0/fr, fa=(er-fr)/fr+1.0;
  float ssr=er/(z*U(1).x*U(0).z), minS=1.3/ssr; vec2 nz=noise(p); vec3 sum=vec3(0.0);
  if(ssr>2.0) for(float s=0.0;s<U(2).y;s++){
    float phi=(s+nz.x)/U(2).y*PI, cp=cos(phi), sph=sin(phi); vec2 om=vec2(cp,-sph)*ssr;
    vec3 dir=vec3(cp,sph,0.0), od=dir-dot(dir,V)*V, ax=normalize(cross(od,V)), pn=N-ax*dot(N,ax);
    float pl=length(pn); if(pl<1e-3) continue;
    float cn=clamp(dot(pn,V)/pl,0.0,1.0), n=sign(dot(od,pn))*acos(cn), sn=sin(n); vec3 acc=vec3(0.0);
    for(int k=0;k<2;k++){ float sg= k==0? 1.0 : -1.0, h=n+sg*HPI, lo=cos(h), hc=lo, ah=arc(h,n,cn,sn);
      for(float j=0.0;j<U(2).z;j++){
        float q=(j+fract(nz.y+(s+j*U(2).z)*0.6180339887498948))/U(2).z; vec2 so=(q*q+minS)*om*sg;
        float mip=clamp(log2(length(so))-2.5,0.0,3.0); vec2 at=sp+floor(so+0.5)*U(0).zw;
        if(any(lessThan(at,vec2(0.0))) || any(greaterThan(at,vec2(1.0)))) break;
        float sz=textureLod(vz,at,mip+float(lv)).r; if(!(sz<VOID_Z)) continue;
        vec3 d=vpos(at,U(1),sz)-P; float dl=length(d), w=clamp(dl*fm+fa,0.0,1.0); d/=max(dl,1e-4);
        float c=mix(lo,dot(d,V),w); if(c<=hc) continue;
        hc=c; float a1=arc(sg*acos(clamp(c,-1.0,1.0)),n,cn,sn), cov=max(ah-a1,0.0); ah=a1;
        if(U(2).w>0.5){ vec4 sm=gnrm(nrmT,ivec2(at*vec2(textureSize(nrmT,0)))); if(sm.w>0.5) cov*=smoothstep(-0.05,0.25,-dot(sm.xyz,d)); }   /* its back is turned to this pixel */
        acc+=textureLod(rad,at,mip).rgb*cov; } }
    sum+=acc*pl; }
  sum/=U(2).y; if(any(isnan(sum)) || any(isinf(sum))) sum=vec3(0.0);
  imageStore(o0,p,vec4(sum,1.0)); }

#elif SSGI_PASS == 3
/* u0 size, 1/size; u1 ndc; u2 step, lv, normals */
SMP(0) gi; SMP(1) vz; SMP(2) nrmT;
IMG(4) o0;
void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy), sz=ivec2(U(0).xy); if(any(greaterThanEqual(p,sz))) return;
  int lv=int(U(2).y), st=int(U(2).x); ivec2 zs=textureSize(vz,0); vec2 iz=1.0/vec2(zs); ivec2 f=min(p<<lv,zs-1); float z=texelFetch(vz,f,0).r;
  if(!(z<VOID_Z)){ imageStore(o0,p,vec4(0.0)); return; }
  bool hn=U(2).z>0.5; vec3 P=vpos((vec2(f)+0.5)*iz,U(1),z); vec4 N= hn? gnrm(nrmT,f) : vec4(0.0);
  vec3 s=texelFetch(gi,p,0).rgb*4.0; float ws=4.0;
  for(int y=-1;y<=1;y++) for(int x=-1;x<=1;x++){ if(x==0 && y==0) continue; ivec2 q=p+ivec2(x,y)*st; if(any(lessThan(q,ivec2(0))) || any(greaterThanEqual(q,sz))) continue;
    ivec2 g=min(q<<lv,zs-1); float zq=texelFetch(vz,g,0).r; if(!(zq<VOID_Z)) continue; vec3 D=vpos((vec2(g)+0.5)*iz,U(1),zq)-P;
    vec4 M= hn? gnrm(nrmT,g) : vec4(0.0); bool b=N.w>0.5 && M.w>0.5;
    float dn= b? abs(dot(N.xyz,D)) : abs(D.z), w=(x==0 || y==0)? 2.0 : 1.0;
    w*=exp(-dn/(z*0.006)); if(b) w*=pow(max(dot(N.xyz,M.xyz),0.0),4.0);
    s+=texelFetch(gi,q,0).rgb*w; ws+=w; }
  imageStore(o0,p,vec4(s/ws,1.0)); }

#elif SSGI_PASS == 4
/* u0 size, 1/size; u1 strength; u2, u3 the fog layers' colours: light = mix(mix(light,u2,normal.a),u3,albedo.a) (AO's apply pass) */
SMP(0) gi; SMP(1) alb; SMP(2) nrmT;
IMG(4) o0;
void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(U(0).xy)))) return; vec2 sp=(vec2(p)+0.5)*U(0).zw;
  vec4 a=textureLod(alb,sp,0.0); float n=textureLod(nrmT,sp,0.0).a;
  float on=gnrm(nrmT,ivec2(sp*vec2(textureSize(nrmT,0)))).w;
  imageStore(o0,p,vec4(texelFetch(gi,p,0).rgb*a.rgb*(1.0-a.a)*(1.0-n)*U(1).x*on+U(2).rgb*n*(1.0-a.a)+U(3).rgb*a.a,1.0)); }

#elif SSGI_PASS == 5
/* u0 strength, lv; u1 ndc; u2 fade plane in the game's view space; u3 -, -, fade start, end */
SMP(0) gi; SMP(1) vz; SMP(2) nrmT; SMP(3) alb;
layout(location=0) out vec4 o;
void main(){ ivec2 f=ivec2(gl_FragCoord.xy), hs=textureSize(gi,0)-1, zs=textureSize(vz,0); int lv=int(U(0).y); float zc=texelFetch(vz,f,0).r;
  o=vec4(0.0); if(!(zc<VOID_Z)) return;
  vec4 N=gnrm(nrmT,f); if(N.w<0.5) return;   /* no surface in the G-buffer: its albedo is the clear colour */
  vec2 q=vec2(f)/float(1<<lv); ivec2 q0=ivec2(floor(q)); vec2 fr=q-vec2(q0);
  vec3 P=vpos((vec2(f)+0.5)/vec2(zs),U(1),zc), s=vec3(0.0), bs=vec3(0.0); float ws=0.0, bw=-1.0;
  for(int j=0;j<4;j++){ ivec2 d=ivec2(j&1,j>>1), c=min(q0+d,hs), g=min(c<<lv,zs-1); vec3 v=texelFetch(gi,c,0).rgb; float zq=texelFetch(vz,g,0).r;
    float b=(d.x==1? fr.x : 1.0-fr.x)*(d.y==1? fr.y : 1.0-fr.y), k=zq<VOID_Z? exp(-abs(zq-zc)/zc*60.0) : 0.0;
    if(N.w>0.5){ vec4 M=gnrm(nrmT,g); if(M.w>0.5) k*=0.02+pow(max(dot(N.xyz,M.xyz),0.0),4.0); }
    s+=v*b*k; ws+=b*k; if(k>bw){ bw=k; bs=v; } }
  s= ws>1e-4? s/ws : bs;
  vec4 a=texelFetch(alb,f,0); float t=(1.0-a.a)*(1.0-texelFetch(nrmT,f,0).a);
  if(N.w>0.5) t*=smoothstep(0.05,0.3,-dot(N.xyz,normalize(P)));   /* seen edge-on: one pixel tall, it would be a line */
  if(U(3).w>U(3).z) t*=1.0-smoothstep(U(3).z,U(3).w,dot(U(2).xyz,vec3(P.xy,-P.z))+U(2).w);
  o=vec4(s*a.rgb*t*U(0).x,1.0); }

#elif SSGI_PASS == 6
/* u0 size, 1/size; u1 lv, highest brightness */
SMP(0) scene; SMP(1) added;
IMG(4) o0;
void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(U(0).xy)))) return;
  int n=1<<int(U(1).x); ivec2 zs=textureSize(scene,0)-1; vec3 s=vec3(0.0); float ws=0.0;
  for(int y=0;y<n;y++) for(int x=0;x<n;x++){ vec3 c=max(texelFetch(scene,min(p*n+ivec2(x,y),zs),0).rgb,vec3(0.0)); float w=1.0/(1.0+luma(c)); s+=c*w; ws+=w; }
  s=max(s/ws-texelFetch(added,p,0).rgb,vec3(0.0)); float l=max(s.r,max(s.g,s.b)); if(l>U(1).y) s*=U(1).y/l;
  if(any(isnan(s)) || any(isinf(s))) s=vec3(0.0);
  imageStore(o0,p,vec4(s,1.0)); }
#endif
