/* generated from fsr1.glsl (AMD FSR 1, MIT: LICENSE-FSR1.txt); see work-profiler/gen_spv_headers.py */
#define FSR1_GLSL \
  "#ifdef FSR_FP16\n" \
  "#define H float16_t\n" \
  "#define H2 f16vec2\n" \
  "#define H4 f16vec4\n" \
  "#else\n" \
  "#define H float\n" \
  "#define H2 vec2\n" \
  "#define H4 vec4\n" \
  "#endif\n" \
  "#define FSR_EVEN 0.05\n" \
  "H4 fsr_taps(H4 ox, H4 oy, H2 dir, H2 len, H lob, H clp){\n" \
  "  H4 vx=(ox*dir.x+oy*dir.y)*len.x, vy=(oy*dir.x-ox*dir.y)*len.y, d2=min(vx*vx+vy*vy,H4(clp));\n" \
  "  H4 wB=H(0.4)*d2-H(1.0), wA=lob*d2-H(1.0); wB*=wB; wA*=wA; wB=H(1.5625)*wB-H(0.5625); return wB*wA; }\n" \
  "vec3 fsr_easu(sampler2D t, vec2 ip, vec2 k, vec2 r){\n" \
  "  vec2 at=ip*k+(0.5*k-0.5), fp=floor(at), pp=at-fp, p0=fp*r+vec2(1.0,-1.0)*r;\n" \
  "  H4 bczz=H4(textureGather(t,p0,1)), ijfe=H4(textureGather(t,p0+vec2(-1.0,2.0)*r,1)), klhg=H4(textureGather(t,p0+vec2(1.0,2.0)*r,1)), zzon=H4(textureGather(t,p0+vec2(0.0,4.0)*r,1));\n" \
  "  vec3 lin=textureLod(t,(at+0.5)*r,0.0).rgb;\n" \
  "  H2 mn=min(min(bczz.xy,zzon.zw),min(min(ijfe.xy,ijfe.zw),min(klhg.xy,klhg.zw))), mx=max(max(bczz.xy,zzon.zw),max(max(ijfe.xy,ijfe.zw),max(klhg.xy,klhg.zw)));\n" \
  "  if(max(mx.x,mx.y)-min(mn.x,mn.y)<H(FSR_EVEN)) return lin;\n" \
  "  H2 p=H2(pp), q=H(1.0)-p; H4 w=H4(q.x*q.y,p.x*q.y,q.x*p.y,p.x*p.y);\n" \
  "  H4 mid=H4(ijfe.z,klhg.w,ijfe.y,klhg.x), left=H4(ijfe.w,ijfe.z,ijfe.x,ijfe.y), right=H4(klhg.w,klhg.z,klhg.x,klhg.y), up=H4(bczz.x,bczz.y,ijfe.z,klhg.w), down=H4(ijfe.y,klhg.x,zzon.w,zzon.z);\n" \
  "  H4 dx=right-left, dy=down-up, lx=min(abs(dx)/max(max(abs(right-mid),abs(mid-left)),H4(0.001)),H4(1.0)), ly=min(abs(dy)/max(max(abs(down-mid),abs(mid-up)),H4(0.001)),H4(1.0));\n" \
  "  H2 dir=H2(dot(dx,w),dot(dy,w)); H len=dot(lx*lx+ly*ly,w)*H(0.5); len*=len;\n" \
  "  H d=dot(dir,dir); dir= d<H(0.0001)? H2(1.0,0.0) : dir*inversesqrt(d);\n" \
  "  H stretch=H(1.0)/max(abs(dir.x),abs(dir.y)); H2 len2=H2(H(1.0)+(stretch-H(1.0))*len,H(1.0)-H(0.5)*len);\n" \
  "  H lob=H(0.5)-H(0.29)*len, clp=H(1.0)/lob;\n" \
  "  H4 wa=fsr_taps(H4(0.0,1.0,1.0,0.0)-p.x,H4(-1.0,-1.0,2.0,2.0)-p.y,dir,len2,lob,clp), wb=fsr_taps(H4(-1.0,0.0,0.0,-1.0)-p.x,H4(1.0,1.0,0.0,0.0)-p.y,dir,len2,lob,clp), wc=fsr_taps(H4(1.0,2.0,2.0,1.0)-p.x,H4(1.0,1.0,0.0,0.0)-p.y,dir,len2,lob,clp);\n" \
  "  H g=(dot(wa,H4(bczz.xy,zzon.zw))+dot(wb,ijfe)+dot(wc,klhg))/dot(wa+wb+wc,H4(1.0));\n" \
  "  g=clamp(g,min(min(mid.x,mid.y),min(mid.z,mid.w)),max(max(mid.x,mid.y),max(mid.z,mid.w)));\n" \
  "  return max(lin+(float(g)-lin.g),vec3(0.0)); }\n" \
  "vec3 fsr_rcas(sampler2D t, vec2 at, vec2 r, float sharp){\n" \
  "  vec3 e=texelFetch(t,ivec2(at),0).rgb; H4 lu=H4(textureGather(t,(at-0.5)*r,1)), dr=H4(textureGather(t,(at+0.5)*r,1));\n" \
  "  H g=H(e.g); H4 n=H4(lu.x,lu.z,dr.x,dr.z);\n" \
  "  H mn=min(min(n.x,n.y),min(n.z,n.w)), mx=max(max(n.x,n.y),max(n.z,n.w));\n" \
  "  H hitMin=min(mn,g)/max(H(4.0)*mx,H(0.001)), hitMax=(H(1.0)-max(mx,g))/min(H(4.0)*mn-H(4.0),H(-0.001));\n" \
  "  H lobe=max(H(-0.1875),min(max(-hitMin,hitMax),H(0.0)))*H(sharp);\n" \
  "  H o=(lobe*dot(n,H4(1.0))+g)/(H(4.0)*lobe+H(1.0));\n" \
  "  return max(e+(float(o)-e.g),vec3(0.0)); }\n"
