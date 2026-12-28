/* [Graphics] rough_ssr (off by default): screen-space reflections on surfaces with some roughness, which the
   game's own pass (pp_ssr_nx: depth, normals, colour, no roughness) doesn't cover. SSR_PASS picks the pass:
   1 trace    one ray per pixel of the half-size picture, spread over the roughness's lobe in a fixed 4x4 pattern; it reads
              last frame's lit scene (SSGI's reprojection and capture passes, ssgi/ssgi.glsl 1 and 6) at the cone's size
   2 filter   a whole 4x4 set over the same surface, then wider with roughness and distance: no history
   3 apply    where the ray found something, the game's cube-map highlight is taken out and this put in its place
   4 taken off what pass 3 changed and the fog, at this size: pass 6 of SSGI takes both off the lit scene again
   View space here: x right, y up, z into the picture. */
#ifdef VULKAN
layout(push_constant) uniform PC { vec4 u[8]; } pc;
#define U(i) pc.u[i]
#define IB(b) b+2
#else
uniform vec4 u[8];
#define U(i) u[i]
#define IB(b) b
#endif
#define SMP(b) layout(binding=b) uniform sampler2D
#define IMG(b) layout(rgba16f,binding=IB(b)) writeonly uniform image2D
#if SSR_PASS != 3
layout(local_size_x=8,local_size_y=8) in;
#endif
const float VOID_Z=1.0e7, PI=3.14159265;
vec3 vpos(vec2 sp,vec4 ndc,float z){ return vec3((ndc.xy*sp+ndc.zw)*z,z); }
vec2 proj(vec3 v,vec4 ndc){ return (v.xy/v.z-ndc.zw)/ndc.xy; }
vec4 gnrm(sampler2D t,ivec2 f){ vec3 g=texelFetch(t,clamp(f,ivec2(0),textureSize(t,0)-1),0).xyz*2.0-1.0; float l=length(g);
  return abs(l-1.0)<0.15? vec4(vec3(g.x,g.y,-g.z)/l,1.0) : vec4(0.0,0.0,-1.0,0.0); }

/* what the light gets: v = traced light and how sure it is, F the factor, C the cube map's part. The game's cube maps are far
   brighter than what is really on screen around a surface: a plain swap darkens the metal everywhere. So it comes in where it
   is the brighter one of the two (never both), fading over half to one and a half times the cube map's */
vec3 swap(vec4 v,vec3 F,vec3 C){ const vec3 l=vec3(0.299,0.587,0.114); vec3 n=v.rgb*min(F,vec3(1.0)), d=n-v.a*C;   /* never brighter than what it reflects */
  return d*clamp(dot(n,l)/max(v.a*dot(C,l),1e-5)-0.5,0.0,1.0); }

/* a surface as the trace pass leaves it for the filter: normal x y, depth, then in one whole number: roughness in 63rds, + 64 the
   normal points away, + 128 * how wide the reflection is there (0 = the ray met nothing). -1: nothing that reflects */
float spack(float ro,float nz,float wide){ return floor(clamp(ro,0.0,1.0)*63.0+0.5)+(nz>0.0? 64.0 : 0.0)+ (wide>0.0? 128.0*clamp(floor(log2(wide)*2.0+5.5),1.0,15.0) : 0.0); }
float swide(float w){ float c=floor(w/128.0); return c>0.0? exp2((c-5.0)*0.5) : 0.0; }

#if SSR_PASS == 1
/* u0 size, 1/size; u1 ndc; u2 lv, longest ray, thickness, steps; u3 roughness: full up to, none from, lobe share, how much what it met must face it; u4 upright surfaces: none from nearer than a third of this, full from it */
SMP(0) vz; SMP(1) nrmT; SMP(2) rad; SMP(3) rghT;
IMG(4) o0; IMG(5) o1;
/* the ray's half vector: GGX's visible normals (Heitz 2018), the pattern's 16 samples */
vec3 ggx(vec3 V,float a,vec2 r){ vec3 Vh=normalize(vec3(a*V.xy,V.z)); float l=dot(Vh.xy,Vh.xy); vec3 T1= l>1e-8? vec3(-Vh.y,Vh.x,0.0)*inversesqrt(l) : vec3(1.0,0.0,0.0), T2=cross(Vh,T1);
  float q=sqrt(r.x), ph=6.2831853*r.y, t1=q*cos(ph), t2=q*sin(ph), s=0.5*(1.0+Vh.z); t2=(1.0-s)*sqrt(max(1.0-t1*t1,0.0))+s*t2;
  vec3 n=t1*T1+t2*T2+sqrt(max(1.0-t1*t1-t2*t2,0.0))*Vh; return normalize(vec3(a*n.xy,max(n.z,1e-4))); }
void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(U(0).xy)))) return;
  imageStore(o0,p,vec4(0.0)); imageStore(o1,p,vec4(0.0,0.0,0.0,-1.0));
  int lv=int(U(2).x); ivec2 zs=textureSize(vz,0), f=min(p<<lv,zs-1); float z=texelFetch(vz,f,0).r; if(!(z<VOID_Z)) return;
  vec4 N=gnrm(nrmT,f); float ro=texelFetch(rghT,f,0).r; if(N.w<0.5 || ro>=U(3).y) return; imageStore(o1,p,vec4(N.xy,z,spack(ro,N.z,0.0)));
  vec2 sp=(vec2(f)+0.5)/vec2(zs); vec3 P=vpos(sp,U(1),z), V=-normalize(P); if(dot(N.xyz,V)<0.02) return;
  int i=((p.x&1)^(p.y&1))*8+(p.y&1)*4+(((p.x>>1)&1)^((p.y>>1)&1))*2+((p.y>>1)&1); vec2 r=vec2((float(i)+0.5)/16.0,fract(float(i)*0.6180339887+0.3)); float jit=fract(float(i)*0.7548776662+0.5);
  float a=ro*ro; vec3 up=abs(N.y)<0.9? vec3(0.0,1.0,0.0) : vec3(1.0,0.0,0.0), T=normalize(cross(up,N.xyz)), B=cross(N.xyz,T);
  vec3 h=ggx(vec3(dot(V,T),dot(V,B),dot(V,N.xyz)),a*U(3).z,vec2(r.x*0.9,r.y)), H=T*h.x+B*h.y+N.xyz*h.z, R=reflect(-V,H); if(dot(R,N.xyz)<0.02) R=reflect(-V,N.xyz);
  vec3 S=P+N.xyz*z*0.002; float len=U(2).y; if(R.z<0.0) len=min(len,(S.z-10.0)/-R.z*0.95);
  vec3 E=S+R*len; vec2 s0=proj(S,U(1)), s1=proj(E,U(1)), d=s1-s0;
  float tm=1.0; { vec2 b=mix(vec2(0.0),vec2(1.0),greaterThan(d,vec2(0.0))), t=(b-s0)/(mix(d,vec2(1e-6),lessThan(abs(d),vec2(1e-6)))); tm=min(tm,min(abs(t.x),abs(t.y))); }   /* to the picture's edge */
  float px=length(d*tm*U(0).xy); if(px<1.5) return;
  float iz0=1.0/S.z, iz1=1.0/E.z, n=min(U(2).w,ceil(px)), pt=0.0, hit=-1.0;
  for(float k=0.0;k<n;k++){ float x=(k+jit+0.2)/n, t=tm*x*mix(x,1.0,min(n/px,1.0)); vec2 at=s0+d*t; if(any(lessThan(at,vec2(0.0))) || any(greaterThan(at,vec2(1.0)))) break;
    float st=(t-pt)/tm*px, sz=textureLod(vz,at,clamp(log2(max(st,1.0))-1.0,0.0,2.0)+float(lv)).r, rz=1.0/mix(iz0,iz1,t), rp=1.0/mix(iz0,iz1,pt);
    if(sz<VOID_Z && rz>sz && min(rz,rp)-sz<U(2).z+abs(rz-rp)){   /* went behind something in this step: where exactly */
      float lo=pt, hi=t; for(int q=0;q<6;q++){ float m=0.5*(lo+hi); vec2 am=s0+d*m; float mz=textureLod(vz,am,0.0).r; if(1.0/mix(iz0,iz1,m)>mz) hi=m; else lo=m; }
      vec2 ah=s0+d*hi; float hz=textureLod(vz,ah,0.0).r, rh=1.0/mix(iz0,iz1,hi); if(hz<VOID_Z && rh>=hz && rh-hz<U(2).z){ hit=hi; break; } }
    pt=t; }
  if(hit<0.0) return;
  vec2 ah=s0+d*hit; float hz=texelFetch(vz,ivec2(ah*vec2(zs)),0).r; vec3 X=vpos(ah,U(1),hz), D=X-P; float dl=length(D);
  vec4 M=gnrm(nrmT,ivec2(ah*vec2(zs))); if(M.w<0.5) M.xyz=-normalize(X); float c=smoothstep(U(3).w-0.25,U(3).w,-dot(M.xyz,R));   /* the back of what it met */
  vec2 e=min(ah,1.0-ah); c*=smoothstep(0.0,0.08,e.x)*smoothstep(0.0,0.1,e.y);                              /* the picture's edge */
  c*=1.0-smoothstep(0.7,1.0,dl/len); c*=1.0-smoothstep(U(3).x,U(3).y,ro);
  c*=mix(smoothstep(U(4).x*0.33,U(4).x+1e-3,dl),1.0,smoothstep(0.5,0.8,abs(N.y)));   /* a lamp on the thing itself (Samus's boots on her shins); floors and ceilings keep theirs */
  float cone=dl*a*0.5/(hz*abs(U(1).x))*U(0).x, mip=clamp(log2(max(cone,1.0)),0.0,3.0);
  vec3 L=textureLod(rad,ah,mip).rgb; if(any(isnan(L)) || any(isinf(L))) return;
  imageStore(o0,p,vec4(L*c,c)); imageStore(o1,p,vec4(N.xy,z,spack(ro,N.z,max(cone*2.0,0.1)))); }

#elif SSR_PASS == 2
/* u0 size, 1/size; u1 ndc; u2 step, reach in taps. A light close to the surface stays small, a far one spreads: each
   pixel gives its light as far as its reflection is wide */
SMP(0) sr; SMP(1) srf;
IMG(4) o0;
vec4 dn(vec4 g){ float r=mod(g.w,128.0); return vec4(g.xy,(r>=64.0? 1.0 : -1.0)*sqrt(max(1.0-dot(g.xy,g.xy),0.0)),mod(r,64.0)/63.0); }
void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy), sz=ivec2(U(0).xy); if(any(greaterThanEqual(p,sz))) return;
  int st=int(U(2).x), n=int(U(2).y); vec4 g=texelFetch(srf,p,0); if(g.w<0.0){ imageStore(o0,p,vec4(0.0)); return; }
  vec4 N=dn(g); vec3 P=vpos((vec2(p)+0.5)*U(0).zw,U(1),g.z); float ro=N.w, k=mix(64.0,8.0,ro), pl=1.0/(g.z*0.006), sm=smoothstep(0.02,0.12,ro), ws= st==1? 1.0 : 2.0, wp=swide(g.w); vec4 s=texelFetch(sr,p,0)*ws;
  for(int y=-n;y<=n;y++) for(int x=-n;x<=n;x++){ if(x==0 && y==0) continue; ivec2 q=p+ivec2(x,y)*st; if(any(lessThan(q,ivec2(0))) || any(greaterThanEqual(q,sz))) continue;
    vec4 h=texelFetch(srf,q,0); if(h.w<0.0) continue; vec4 M=dn(h);
    float w= st==1? (abs(x)==2? 0.5 : 1.0)*(abs(y)==2? 0.5 : 1.0) : exp(-0.4*float(x*x+y*y));   /* 5 taps with half ends = 4 wide */
    w*=exp(-abs(dot(N.xyz,vpos((vec2(q)+0.5)*U(0).zw,U(1),h.z)-P))*pl)*pow(max(dot(N.xyz,M.xyz),0.0),k)*max(1.0-abs(M.w-ro)*6.0,0.0)*sm;
    float wq=swide(h.w), d2=float((x*x+y*y)*st*st); if(wq<=0.0) wq= wp>0.0? wp : 64.0; d2=exp(-d2/(wq*wq+0.5)); w*= st==1? mix(d2,1.0,smoothstep(0.5,2.0,wq)) : d2;
    s+=texelFetch(sr,q,0)*w; ws+=w; }
  imageStore(o0,p,s/ws); }

#elif SSR_PASS == 3
/* added to the ambient light, signed: found * (what it saw * factor - the cube map's part). u0 strength, lv */
SMP(0) sr; SMP(1) vz; SMP(2) nrmT; SMP(3) cubeT; SMP(4) facT; SMP(5) calT;
layout(location=0) out vec4 o;
void main(){ ivec2 f=ivec2(gl_FragCoord.xy), hs=textureSize(sr,0)-1, zs=textureSize(vz,0); int lv=int(U(0).y); float zc=texelFetch(vz,f,0).r;
  o=vec4(0.0); if(!(zc<VOID_Z)) return; vec4 N=gnrm(nrmT,f); if(N.w<0.5) return;
  vec2 q=vec2(f)/float(1<<lv); ivec2 q0=ivec2(floor(q)); vec2 fr=q-vec2(q0); vec4 s=vec4(0.0), bs=vec4(0.0); float ws=0.0, bw=-1.0;
  for(int j=0;j<4;j++){ ivec2 d=ivec2(j&1,j>>1), c=min(q0+d,hs), g=min(c<<lv,zs-1); vec4 v=texelFetch(sr,c,0); float zq=texelFetch(vz,g,0).r;
    float b=(d.x==1? fr.x : 1.0-fr.x)*(d.y==1? fr.y : 1.0-fr.y), k=zq<VOID_Z? exp(-abs(zq-zc)/zc*60.0) : 0.0; vec4 M=gnrm(nrmT,g); k*= M.w>0.5? 0.01+pow(max(dot(N.xyz,M.xyz),0.0),16.0) : 0.0;
    s+=v*b*k; ws+=b*k; if(k>bw){ bw=k; bs=v; } }
  s= (ws>1e-4? s/ws : bs)*U(0).x; vec3 F=texelFetch(facT,f,0).rgb, C=texelFetch(cubeT,f,0).rgb;
  o=vec4(swap(s,F*texelFetch(calT,ivec2(0),0).z,C),1.0); }

#elif SSR_PASS == 4
/* the same at the light's size, for the capture. u0 size, 1/size; u1 strength */
SMP(0) sr; SMP(1) cubeT; SMP(2) facT; SMP(5) calT;
IMG(4) o0;
void main(){ ivec2 p=ivec2(gl_GlobalInvocationID.xy); if(any(greaterThanEqual(p,ivec2(U(0).xy)))) return; vec2 sp=(vec2(p)+0.5)*U(0).zw; vec4 s=texelFetch(sr,p,0)*U(1).x;
  imageStore(o0,p,vec4(swap(s,textureLod(facT,sp,0.0).rgb*texelFetch(calT,ivec2(0),0).z,textureLod(cubeT,sp,0.0).rgb),1.0)); }

#elif SSR_PASS == 7
/* how much brighter the cube maps are than the light on screen that takes their place, over the whole picture and about a second:
   shots and passing lamps must not make every reflection pulse. u0 1 = start afresh, highest, this picture's share.
   cal: log2 of it in 64ths, the rest of that, the scale, pictures counted */
SMP(0) sr; SMP(1) cubeT; SMP(2) facT;
layout(rgba16f,binding=IB(4)) uniform image2D cal;
void main(){ if(gl_GlobalInvocationID.x+gl_GlobalInvocationID.y!=0u) return; const vec3 l=vec3(0.299,0.587,0.114); vec2 a=vec2(0.0); float n=0.0;
  for(int y=0;y<36;y++) for(int x=0;x<64;x++){ vec2 sp=(vec2(x,y)+0.5)/vec2(64.0,36.0); vec4 s=textureLod(sr,sp,0.0); if(s.a<0.05) continue;
    a+=vec2(dot(textureLod(cubeT,sp,0.0).rgb,l)*s.a,dot(s.rgb*textureLod(facT,sp,0.0).rgb,l)); n+=1.0; }
  vec4 o= U(0).x>=1.0? vec4(0.0) : imageLoad(cal,ivec2(0)); float e=o.x+o.y; a/=2304.0;
  if(n>0.0 && a.y>1e-6 && !any(isnan(a)) && !any(isinf(a))){ e=mix(e,log2(clamp(a.x/a.y,1.0,U(0).y)),max(U(0).z,1.0/(o.w+1.0))); o.w=min(o.w+1.0,1000.0); }
  float q=floor(e*64.0)/64.0; imageStore(cal,ivec2(0),vec4(q,e-q,exp2(e),o.w)); }
#endif
