/* Reflections on surfaces with some roughness, OpenGL ([Graphics] rough_ssr 0..100): part of gpu_gl.c, passes in ssr.glsl.
   Dread adds its cube-map reflection inside the G-buffer materials and the deferred IBL pass, in the same output as the rest of
   the ambient light. sr_fs_spec makes those shaders write two more targets: the cube map's part as it went into the light (s[0]:
   factor, AO and fog included) and the same for a cube map of plain 1.0 (s[1]: the factor). So the reflection can be taken out of
   the light exactly and the traced one put in its place with the game's own Fresnel, AO and fog, where the ray found something.
   The traced light is last frame's lit scene less what this pass had changed in it (SSGI's reprojection and capture). */
static void sr_tex(u32 unit, GLuint t, int linear){ glActiveTexture(GL_TEXTURE0+unit); glBindTexture(GL_TEXTURE_2D,t); glBindSampler(unit,g_sr.smp[linear]); }
static int sr_setup(void){
  if(g_sr.p[1]) return 1;
  char err[1024]; size_t n=strlen(SSR_GLSL)+strlen(SSGI_GLSL)+64; char* s=malloc(n); if(!s) return 0;
  GLuint vs=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err);
  for(int i=7;i>=1;i--){ int gi= i==5 || i==6; snprintf(s,n,"#version 430 core\n#define %s %d\n%s",gi? "SSGI_PASS" : "SSR_PASS",gi? (i==5? 1 : 6) : i,gi? SSGI_GLSL : SSR_GLSL);   /* 5, 6: SSGI's reprojection and capture */
    if(i==3){ err[0]=0; GLuint f=compile(GL_FRAGMENT_SHADER,s,err,sizeof err); g_sr.p[i]= vs&&f? link2(vs,f,0) : 0; if(!g_sr.p[i]) LOG("rough_ssr: apply program failed: %s\n",err); }
    else g_sr.p[i]=ao_cs(s);
    if(!g_sr.p[i]){ free(s); g_sr_failed=1; LOG("rough_ssr: programs failed: off\n"); return 0; }
    g_sr.u[i]=glGetUniformLocation(g_sr.p[i],"u"); }
  free(s); glGenVertexArrays(1,&g_sr.vao); glGenFramebuffers(1,&g_sr.fbo); glGenSamplers(2,g_sr.smp);
  for(int i=0;i<2;i++){ GLuint m=g_sr.smp[i]; glSamplerParameteri(m,GL_TEXTURE_MIN_FILTER,i? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST); glSamplerParameteri(m,GL_TEXTURE_MAG_FILTER,i? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(m,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glSamplerParameteri(m,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE); }
  LOG("rough_ssr: on (OpenGL)\n"); return 1; }
static void sr_go(int pass, const float* u, int vecs, GLuint out){
  glUseProgram(g_sr.p[pass]); glUniform4fv(g_sr.u[pass],vecs,u); if(out) glBindImageTexture(4,out,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA16F);
  u32 g= pass==5? 16 : 8; glDispatchCompute((g_sr.w+g-1)/g,(g_sr.h+g-1)/g,1);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT|GL_FRAMEBUFFER_BARRIER_BIT); }
static void sr_done(void){ for(u32 i=0;i<6;i++) glBindSampler(i,0); state_dirty(); g_fb_sig_ok=0; g_clip_mode=-1; g_pipe_on=0; mb_reset(); }
static void sr_clear(void){ if(!g_sr.fbo) return;   /* the two targets, for the next frame */
  static const float zero[4]; glBindFramebuffer(GL_FRAMEBUFFER,g_sr.fbo); GLenum b[2]={GL_COLOR_ATTACHMENT0,GL_COLOR_ATTACHMENT0+1};
  for(int i=0;i<2;i++) glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,GL_TEXTURE_2D,g_sr.s[i],0);
  glDrawBuffers(2,b); glDisable(GL_SCISSOR_TEST); for(int i=0;i<2;i++){ glColorMaski(i,1,1,1,1); glClearBufferfv(GL_COLOR,i,zero); }
  glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+1,GL_TEXTURE_2D,0,0); glDrawBuffers(1,b); }
/* t: the ambient target; z, w, h: the scene's depth and size */
static int sr_pass(Tex* t, Tex* z, u32 w, u32 h){
  Tex* rg= g_sr.rgh? dlg_find(g_sr.rgh,0) : NULL; Tex* nr= g_ao_nrm? dlg_find(g_ao_nrm,0) : NULL; u32 c=g_dmv.cur; float iv[16];
  g_sr.over=1;
  if(!g_sr.s[0] || g_sr.sw!=w || g_sr.sh!=h || !g_sr.drawn) return 0;
  g_sr.drawn=0;
  if(!g_proj.ok || !rg || !nr || rg->target!=GL_TEXTURE_2D || nr->target!=GL_TEXTURE_2D || RW(rg)!=w || RH(rg)!=h || RW(nr)!=w || RH(nr)!=h || !g_dmv.camok[c] || !inv4(g_dmv.cam[c]+16,iv)
     || !sr_setup() || !ao_depth(z,w,h)){ sr_clear(); sr_done(); return 1; }
  gp_mark("ours: SSR");
  static int flv=-2; if(flv<-1) flv=(int)gi_env("SWR_SR_LV",-1);   /* tests */
  u32 lv= flv>=0? (u32)flv : g_gl_igpu || w>SSR_WIDE? 2 : 1, gw=(w+(1u<<lv)-1)>>lv, gh=(h+(1u<<lv)-1)>>lv;
  if(g_sr.w!=gw || g_sr.h!=gh || g_sr.lv!=lv){
    ao_tex(&g_sr.hist,GL_RGBA16F,gw,gh,1); ao_tex(&g_sr.rad,GL_RGBA16F,gw,gh,4); for(int i=0;i<2;i++) ao_tex(&g_sr.r[i],GL_RGBA16F,gw,gh,1); ao_tex(&g_sr.d,GL_RGBA16F,gw,gh,1); ao_tex(&g_sr.add,GL_RGBA16F,gw,gh,1); ao_tex(&g_sr.cal,GL_RGBA16F,1,1,1); g_sr.calok=0;
    g_sr.w=gw; g_sr.h=gh; g_sr.lv=lv; g_sr.age=0; LOG("rough_ssr: %ux%u for a %ux%u scene\n",gw,gh,w,h); }
  float tx=1.f/g_proj.p00, ty=1.f/g_proj.p11, k=(float)g_opt_ssr/100.f, u[8][4]={{(float)gw,(float)gh,1.f/(float)gw,1.f/(float)gh},{tx*2.f,ty*-2.f,-tx,ty}};
  /* last frame's light where this frame shows it */
  { const float *P=g_sr.cam, *V=g_sr.cam+16; float T[16];
    for(int i=0;i<4;i++) for(int j=0;j<4;j++){ float s=0; for(int q=0;q<4;q++) s+=V[i*4+q]*iv[q*4+j]; T[i*4+j]=s; }
    for(int j=0;j<4;j++){ u[2][j]=P[0]*T[j]; u[3][j]=P[5]*T[4+j]; u[4][j]=-T[8+j]; }
    u[5][0]=(float)lv; u[5][1]= g_sr.age? 1.f : 0.f; u[5][2]=u[5][3]=0; }
  sr_tex(0,g_ao.vz,0); sr_tex(1,g_sr.hist,1);
  for(int l=0;l<4;l++) glBindImageTexture(4+l,g_sr.rad,l,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA16F);
  sr_go(5,u[0],6,0);
  gp_mark("ours: SSR trace");
  sr_tex(1,nr->id,0); sr_tex(2,g_sr.rad,1); sr_tex(3,rg->id,0);
  { static const float q[3][4]=SSR_TRACE; memcpy(u[2],q,sizeof q); u[2][0]=(float)lv; }
  glBindImageTexture(5,g_sr.d,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA16F); sr_go(1,u[0],5,g_sr.r[0]);
  gp_mark("ours: SSR filter");
  sr_tex(1,g_sr.d,0); static const float blur[3][2]=SSR_BLUR;
  for(int i=0;i<3;i++){ u[2][0]=blur[i][0]; u[2][1]=blur[i][1]; u[2][2]=u[2][3]=0; sr_tex(0,g_sr.r[i&1],0); sr_go(2,u[0],3,g_sr.r[!(i&1)]); }
  sr_tex(0,g_sr.r[1],0); sr_tex(1,g_sr.s[0],1); sr_tex(2,g_sr.s[1],1);
  { float c7[4]={g_sr.calok? 0.f : 1.f,SSR_CALMAX,ssr_share(plat_ns()),0}; glUseProgram(g_sr.p[7]); glUniform4fv(g_sr.u[7],1,c7); glBindImageTexture(4,g_sr.cal,0,GL_FALSE,0,GL_READ_WRITE,GL_RGBA16F); glDispatchCompute(1,1,1);
    glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT); g_sr.calok= g_sr.age!=0; }   /* the first frame has no light to compare with: the next one starts afresh */
  sr_tex(5,g_sr.cal,0); sr_tex(1,g_sr.s[0],1); sr_tex(2,g_sr.s[1],1); u[1][0]=k; u[1][1]=u[1][2]=u[1][3]=0; sr_go(4,u[0],2,g_sr.add);
  gp_mark("ours: SSR apply");
  sr_tex(1,g_ao.vz,0); sr_tex(2,nr->id,0); sr_tex(3,g_sr.s[0],0); sr_tex(4,g_sr.s[1],0);
  glBindFramebuffer(GL_FRAMEBUFFER,g_sr.fbo); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0);
  { GLenum b0=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b0); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_FRAMEBUFFER_SRGB);
  glDisable(GL_POLYGON_OFFSET_FILL); glColorMaski(0,1,1,1,0); glViewportIndexedf(0,0,0,(float)w,(float)h);
  glEnablei(GL_BLEND,0); glBlendEquationSeparatei(0,GL_FUNC_ADD,GL_FUNC_ADD); glBlendFuncSeparatei(0,GL_ONE,GL_ONE,GL_ZERO,GL_ONE);
  { float a[4]={k,(float)lv,0,0}; glUseProgram(g_sr.p[3]); glUniform4fv(g_sr.u[3],1,a); }
  { glBindVertexArray(g_sr.vao); glDrawArrays(GL_TRIANGLES,0,3); }
  glDisablei(GL_BLEND,0); sr_clear(); sr_done(); t->wgen++; g_tmap_gen++; g_sr.ran=1;
  return 1; }
static void sr_capture(Tex* t, u32 w, u32 h){ u32 c=g_dmv.cur;
  if(!g_sr.ran || g_sr.captured || t->target!=GL_TEXTURE_2D || !g_dmv.camok[c] || (w+(1u<<g_sr.lv)-1)>>g_sr.lv!=g_sr.w || (h+(1u<<g_sr.lv)-1)>>g_sr.lv!=g_sr.h) return;
  gp_mark("ours: SSR capture");
  float u[2][4]={{(float)g_sr.w,(float)g_sr.h,1.f/(float)g_sr.w,1.f/(float)g_sr.h},{(float)g_sr.lv,16.f,0,0}};
  sr_tex(0,t->id,0); sr_tex(1,g_sr.add,0); sr_go(6,u[0],2,g_sr.hist); sr_done();
  memcpy(g_sr.cam,g_dmv.cam[c],sizeof g_sr.cam); g_sr.captured=1; }
static void sr_frame(void){   /* each present */
  if(g_sr.captured) g_sr.age=1; else if(g_sr.age && ++g_sr.age>4) g_sr.age=g_sr.calok=0;
  g_sr.captured=g_sr.ran=g_sr.over=0; }
