/* Screen-space global illumination on OpenGL ([Graphics] ssgi 0..100): part of gpu_gl.c. The passes are in ssgi.glsl; the
   native Vulkan renderer runs the same ones (dlss.c, ssgi_vk.inc).
   Where it goes: Dread's G-buffer draws write the surface's ambient light (rt4) already fogged and keep the fog amounts in
   the albedo's and the normals' alpha. The bounce is added there, right after AO and before the lighting pass reads it,
   times what the fog lets through: a surface behind fog is lit through the fog like everything else on it.
   The light that bounces is last frame's lit scene (captured at the scene point: no post effects, no HUD) moved along with
   the camera, less what this pass had added to it: one bounce, no feedback, nothing builds up over frames. */
#include "ssgi.h"
static struct { GLuint p[7], smp[2], vao, fbo, hist, rad, gi[2], add; GLint u[7]; u32 w, h, lv; int age, captured, ran; float cam[32]; } g_gi;   /* age: frames since hist was captured, 0 = none */
static float gi_env(const char* n, float d){ const char* e=getenv(n); return e && *e? (float)atof(e) : d; }
static int gi_setup(void){
  if(g_gi.p[1]) return 1;
  char err[1024]; size_t n=strlen(SSGI_GLSL)+64; char* s=malloc(n); if(!s) return 0;
  GLuint vs=compile(GL_VERTEX_SHADER,TAA_VS,err,sizeof err);
  for(int i=6;i>=1;i--){ snprintf(s,n,"#version 430 core\n#define SSGI_PASS %d\n%s",i,SSGI_GLSL);
    if(i==5){ err[0]=0; GLuint f=compile(GL_FRAGMENT_SHADER,s,err,sizeof err); g_gi.p[i]= vs&&f? link2(vs,f,0) : 0; if(!g_gi.p[i]) LOG("ssgi: apply program failed: %s\n",err); }
    else g_gi.p[i]=ao_cs(s);
    if(!g_gi.p[i]){ free(s); g_gi_failed=1; LOG("ssgi: programs failed: off\n"); return 0; }
    g_gi.u[i]=glGetUniformLocation(g_gi.p[i],"u"); }
  free(s); glGenVertexArrays(1,&g_gi.vao); glGenFramebuffers(1,&g_gi.fbo); glGenSamplers(2,g_gi.smp);
  for(int i=0;i<2;i++){ GLuint m=g_gi.smp[i]; glSamplerParameteri(m,GL_TEXTURE_MIN_FILTER,i? GL_LINEAR_MIPMAP_LINEAR : GL_NEAREST_MIPMAP_NEAREST); glSamplerParameteri(m,GL_TEXTURE_MAG_FILTER,i? GL_LINEAR : GL_NEAREST);
    glSamplerParameteri(m,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE); glSamplerParameteri(m,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE); }
  LOG("ssgi: on (OpenGL)\n"); return 1; }
static void gi_tex(u32 unit, GLuint t, int linear){ glActiveTexture(GL_TEXTURE0+unit); glBindTexture(GL_TEXTURE_2D,t); glBindSampler(unit,g_gi.smp[linear]); }
static void gi_go(int pass, const float* u, int vecs, GLuint out){   /* a compute pass at the light's size */
  glUseProgram(g_gi.p[pass]); glUniform4fv(g_gi.u[pass],vecs,u); if(out) glBindImageTexture(4,out,0,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA16F);
  u32 g= pass==1? 16 : 8; glDispatchCompute((g_gi.w+g-1)/g,(g_gi.h+g-1)/g,1);
  glMemoryBarrier(GL_TEXTURE_FETCH_BARRIER_BIT|GL_SHADER_IMAGE_ACCESS_BARRIER_BIT|GL_FRAMEBUFFER_BARRIER_BIT); }
static void gi_done(void){ for(u32 i=0;i<4;i++) glBindSampler(i,0); state_dirty(); g_fb_sig_ok=0; g_clip_mode=-1; g_pipe_on=0; mb_reset(); }
/* the bounce, added to the ambient target t; z, w, h: the scene's depth and size */
static int gi_pass(Tex* t, Tex* z, u32 w, u32 h){
  Tex* al= g_ao_alb? dlg_find(g_ao_alb,0) : NULL; Tex* nr= g_ao_nrm? dlg_find(g_ao_nrm,0) : NULL; u32 c=g_dmv.cur; float iv[16];
  if(!g_proj.ok || !al || !nr || al->target!=GL_TEXTURE_2D || nr->target!=GL_TEXTURE_2D || RW(al)!=w || RH(al)!=h || RW(nr)!=w || RH(nr)!=h || !g_dmv.camok[c] || !inv4(g_dmv.cam[c]+16,iv)) return 0;
  if(!gi_setup() || !ao_depth(z,w,h)) return 0;
  gp_mark("ours: SSGI");
  static int cfg; static float rad, slices, steps; static int flv;
  if(!cfg){ cfg=1; flv=(int)gi_env("SWR_GI_LV",-1); rad=gi_env("SWR_GI_RADIUS",SSGI_RADIUS); slices=gi_env("SWR_GI_SLICES",2.f); steps=gi_env("SWR_GI_STEPS",g_gl_igpu? 4.f : 6.f); }   /* tests */
  u32 lv= flv>=0? (u32)flv : g_gl_igpu || w>2600? 2 : 1, gw=(w+(1u<<lv)-1)>>lv, gh=(h+(1u<<lv)-1)>>lv;
  if(g_gi.w!=gw || g_gi.h!=gh || g_gi.lv!=lv){
    ao_tex(&g_gi.hist,GL_RGBA16F,gw,gh,1); ao_tex(&g_gi.rad,GL_RGBA16F,gw,gh,4); ao_tex(&g_gi.gi[0],GL_RGBA16F,gw,gh,1); ao_tex(&g_gi.gi[1],GL_RGBA16F,gw,gh,1); ao_tex(&g_gi.add,GL_RGBA16F,gw,gh,1);
    g_gi.w=gw; g_gi.h=gh; g_gi.lv=lv; g_gi.age=0; LOG("ssgi: %ux%u for a %ux%u scene\n",gw,gh,w,h); }
  float tx=1.f/g_proj.p00, ty=1.f/g_proj.p11, u[8][4]={{(float)gw,(float)gh,1.f/(float)gw,1.f/(float)gh},{tx*2.f,ty*-2.f,-tx,ty}};
  /* 1: last frame's light where this frame shows it */
  { const float *P=g_gi.cam, *V=g_gi.cam+16; float T[16];
    for(int i=0;i<4;i++) for(int j=0;j<4;j++){ float s=0; for(int k=0;k<4;k++) s+=V[i*4+k]*iv[k*4+j]; T[i*4+j]=s; }
    for(int j=0;j<4;j++){ u[2][j]=P[0]*T[j]; u[3][j]=P[5]*T[4+j]; u[4][j]=-T[8+j]; }
    u[5][0]=(float)lv; u[5][1]= g_gi.age? 1.f : 0.f; u[5][2]=u[5][3]=0; }
  gi_tex(0,g_ao.vz,0); gi_tex(1,g_gi.hist,1);
  for(int l=0;l<4;l++) glBindImageTexture(4+l,g_gi.rad,l,GL_FALSE,0,GL_WRITE_ONLY,GL_RGBA16F);
  gi_go(1,u[0],6,0);
  /* 2: what each pixel sees of it */
  gp_mark("ours: SSGI gather");
  gi_tex(1,nr->id,0); gi_tex(2,g_gi.rad,1);
  u[2][0]=rad; u[2][1]=slices; u[2][2]=steps; u[2][3]=1.f; u[3][0]=(float)lv; u[3][1]=u[3][2]=u[3][3]=0;
  gi_go(2,u[0],4,g_gi.gi[0]);
  /* 3: denoise */
  gp_mark("ours: SSGI denoise");
  gi_tex(1,g_ao.vz,0); gi_tex(2,nr->id,0);
  for(int i=0;i<4;i++){ u[2][0]=(float)(1<<i); u[2][1]=(float)lv; u[2][2]=1.f; u[2][3]=0; gi_tex(0,g_gi.gi[i&1],0); gi_go(3,u[0],3,g_gi.gi[!(i&1)]); }
  /* 4: what the capture takes off again */
  float k=(float)g_opt_gi/100.f*SSGI_GAIN;
  gi_tex(0,g_gi.gi[0],0); gi_tex(1,al->id,1); gi_tex(2,nr->id,1); u[1][0]=k; u[1][1]=u[1][2]=u[1][3]=0;
  for(int i=0;i<2;i++) for(int j=0;j<4;j++) u[2+i][j]= g_ao_fog_ok && j<3? g_ao_fog[i][j] : 0.f;
  gi_go(4,u[0],4,g_gi.add);
  /* 5: added to the ambient light */
  gp_mark("ours: SSGI apply");
  gi_tex(1,g_ao.vz,0); gi_tex(2,nr->id,0); gi_tex(3,al->id,0);
  glBindFramebuffer(GL_FRAMEBUFFER,g_gi.fbo); glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,t->id,0);
  { GLenum b0=GL_COLOR_ATTACHMENT0; glDrawBuffers(1,&b0); }
  glDisable(GL_SCISSOR_TEST); glDisable(GL_STENCIL_TEST); glDisable(GL_CULL_FACE); glDisable(GL_DEPTH_TEST); glDisable(GL_FRAMEBUFFER_SRGB);
  glDisable(GL_POLYGON_OFFSET_FILL); glColorMaski(0,1,1,1,0); glViewportIndexedf(0,0,0,(float)w,(float)h);
  glEnablei(GL_BLEND,0); glBlendEquationSeparatei(0,GL_FUNC_ADD,GL_FUNC_ADD); glBlendFuncSeparatei(0,GL_ONE,GL_ONE,GL_ZERO,GL_ONE);
  { float a[4][4]={{k,(float)lv,0,0},{tx*2.f,ty*-2.f,-tx,ty}}; ao_plane(a[2],a[3]); glUseProgram(g_gi.p[5]); glUniform4fv(g_gi.u[5],4,a[0]); }
  glBindVertexArray(g_gi.vao); glDrawArrays(GL_TRIANGLES,0,3);
  glDisablei(GL_BLEND,0); glColorMaski(0,1,1,1,1); gi_done(); t->wgen++; g_tmap_gen++; g_gi.ran=1;
  return 1; }
/* the scene point, before TAA / DLAA: this frame's lit scene for the next one */
static void gi_capture(Tex* t, u32 w, u32 h){ u32 c=g_dmv.cur;
  if(!g_gi.ran || g_gi.captured || t->target!=GL_TEXTURE_2D || !g_dmv.camok[c] || (w+(1u<<g_gi.lv)-1)>>g_gi.lv!=g_gi.w || (h+(1u<<g_gi.lv)-1)>>g_gi.lv!=g_gi.h) return;
  gp_mark("ours: SSGI capture");
  float u[2][4]={{(float)g_gi.w,(float)g_gi.h,1.f/(float)g_gi.w,1.f/(float)g_gi.h},{(float)g_gi.lv,16.f,0,0}};
  gi_tex(0,t->id,0); gi_tex(1,g_gi.add,0); gi_go(6,u[0],2,g_gi.hist); gi_done();
  memcpy(g_gi.cam,g_dmv.cam[c],sizeof g_gi.cam); g_gi.captured=1; }
static void gi_frame(void){   /* each present */
  if(g_gi.captured) g_gi.age=1; else if(g_gi.age && ++g_gi.age>4) g_gi.age=0;   /* a frame or two without a scene point: the light before it stays */
  g_gi.captured=g_gi.ran=0; }
