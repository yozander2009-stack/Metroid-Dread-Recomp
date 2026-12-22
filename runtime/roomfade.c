/* Black out beyond the room ([Display] room_blackout, #151). A picture wider (or taller) than 16:9 shows past the edges
   of the room, where the game has only the backs of walls and half-drawn neighbours. This fades the scene to black there.

   The boundary is the game's own: every camera room (sub-area) has a polygon (collision_camera_NNN in the map's .bmscc,
   14 corners at most in all 448 rooms of v2.1.0) and CCameraBoundaryCtrl keeps a 16:9 picture inside it at the gameplay
   plane z=0, letting the picture reach at most 40 units past it (24 above and below). So anything up to there was always
   meant to be seen; the fade starts beyond it, and the middle 16:9 part of the picture is never touched at all.

   Layout (v2.1.0): game manager mgr = [[GOT 0x9CBF088]]; camera entity [[mgr+2024]+16]; its CCameraComponent [+584];
   the room's collider [[cam+0xC38]+0x10]; its shape [+0x158]; polygons [shape+0xA8], count [shape+0xB0], 0x48 bytes each;
   a polygon starts with its points (data pointer, u32 count), 12 bytes a point (x, y, not used here).

   roomfade_frame runs on the game's thread at each picture and copies the polygon; roomfade_eval runs on the renderer's
   thread at the scene point (gpu_gl.c dlg_eval, snxvk dlss.c evaluate: the lit scene before bloom, the post effects and
   the HUD) with the frame's camera, and gives the numbers both renderers' shaders take (gpu_gl.c RF_FS;
   shaders/room_fade.frag is the same code). */
#include "rt.h"
#include <math.h>
#include "roomfade.h"

int g_opt_room_fade=0;           /* [Display] room_blackout, live */
typedef struct { u64 id; int n, block; float p[RF_MAXPT][2]; } RfRoom;
static PMutex g_lk; static RfRoom g_pub; static int g_have;

static int readable(u64 a, u64 n){ if(!a || (a&3) || a>=AS_SIZE || n>AS_SIZE-a) return 0; MemBlock b; mem_query(a,&b);
  return (b.perm&PERM_R) && a>=b.addr && a-b.addr+n<=b.size; }
static u64 ptr(u64 a){ return readable(a,8)? gr64(a) : 0; }

int roomfade_on(void){ extern int g_opt_ultrawide; return g_opt_room_fade && g_opt_ultrawide; }

void roomfade_frame(void){
  if(!roomfade_on()){ g_have=0; return; }
  RfRoom r; memset(&r,0,sizeof r);
  { extern int photo_active(void), cheats_freecam_on(void); r.block= photo_active() || cheats_freecam_on(); }
  { u64 pl=ptr(ptr(ptr(0x9CBF0F0))+88); if(pl && readable(pl,1204) && gr32(pl+1200)==2) r.block=1; }   /* a cutscene plays */
  u64 mgr=ptr(ptr(0x9CBF088)), ent=ptr(ptr(mgr+2024)+16), cam= ent? ptr(ent+584) : 0;
  u64 area= cam? ptr(ptr(cam+0xC38)+0x10) : 0, shape= area? ptr(area+0x158) : 0;
  if(shape && readable(shape+0xA8,12) && gr32(shape+0xB0)>=1){
    u64 poly=gr64(shape+0xA8), pts=ptr(poly); u32 n= pts? gr32(poly+8) : 0;
    if(n>=3 && n<=RF_MAXPT && readable(pts,n*12)){
      r.id=area; r.n=(int)n;
      for(u32 i=0;i<n;i++) for(int k=0;k<2;k++){ u32 v=gr32(pts+i*12+k*4); float f; memcpy(&f,&v,4); if(!(fabsf(f)<1e6f)) r.n=0; else r.p[i][k]=f; } } }
  { static int tr=-1; static u64 last=1; if(tr<0) tr=getenv("SWR_TRACE_ROOMFADE")!=NULL;
    if(tr && (r.id^(u64)r.block)!=last){ last=r.id^(u64)r.block; char s[600]; int o=0; s[0]=0;
      for(int i=0;i<r.n && o<560;i++) o+=snprintf(s+o,sizeof s-o," %.0f,%.0f",r.p[i][0],r.p[i][1]);
      LOG("room fade: room %llx, %d corners, blocked %d:%s\n",(unsigned long long)r.id,r.n,r.block,s); } }
  pm_lock(&g_lk); g_pub=r; g_have=1; pm_unlock(&g_lk); }

/* distance outside the polygon, 0 inside */
static float outside(const RfRoom* r, float x, float y){
  float d=1e30f; int in=0;
  for(int i=0,j=r->n-1;i<r->n;j=i++){
    float ax=r->p[i][0], ay=r->p[i][1], bx=r->p[j][0], by=r->p[j][1], ex=bx-ax, ey=by-ay, wx=x-ax, wy=y-ay;
    float l=ex*ex+ey*ey, t= l>1e-6f? (wx*ex+wy*ey)/l : 0; t= t<0? 0 : t>1? 1 : t; wx-=ex*t; wy-=ey*t; if(wx*wx+wy*wy<d) d=wx*wx+wy*wy;
    if((ay>y)!=(by>y) && x<(bx-ax)*(y-ay)/(by-ay)+ax) in=!in; }
  return in? 0.f : sqrtf(d); }

static float toward(float v, float to, float step){ return v<to? (v+step>to? to : v+step) : (v-step<to? to : v-step); }

/* cam: the projection's then the view matrix's 16 numbers, row by row (vertex constant bank 3). 1 = draw, u filled */
int roomfade_eval(const float* cam, unsigned w, unsigned h, RoomFadeU* u){
  static RfRoom cur, prev; static float wc, wp, strength; static u64 last; static u64 t_room; static int bad;
  if(!roomfade_on() || !w || !h || !g_have) return 0;
  float ar=(float)w/(float)h; if(fabsf(ar-16.f/9.f)<0.02f) return 0;
  RfRoom r; pm_lock(&g_lk); r=g_pub; pm_unlock(&g_lk);
  u64 now=plat_ns(); float dt= last? (float)((now-last)/1e9) : 1.f; last=now; int fresh= dt>0.5f; if(dt>0.1f) dt=0.1f;
  static float T=-1, START, RANGE; static int DBG;   /* tests: SWR_ROOMFADE_START, _RANGE (units), _DEBUG=1 tints instead */
  if(T<0){ const char* e; T=0.3f; START=(e=getenv("SWR_ROOMFADE_START"))? (float)atof(e) : 40.f; RANGE=(e=getenv("SWR_ROOMFADE_RANGE"))? (float)atof(e) : 120.f; DBG=getenv("SWR_ROOMFADE_DEBUG")!=NULL; }
  /* the camera: position C, and the direction through a point of the picture D0 + nx*DX + ny*DY */
  float C[3]={0,0,0}, D0[3], DX[3], DY[3]; int ok= cam!=NULL;
  if(ok){ const float* v=cam+16;
    for(int k=0;k<3;k++){ C[k]=-(v[k]*v[3]+v[4+k]*v[7]+v[8+k]*v[11]); D0[k]=-v[8+k]; DX[k]=v[k]/cam[0]; DY[k]=v[4+k]/cam[5]; }
    ok= D0[2]<-0.5f && C[2]>50.f; }
  if(r.id && r.n && r.id!=cur.id){   /* a new room: the one left stays visible until the picture is inside the new one */
    if(r.id==prev.id && wp>0){ RfRoom t=cur; float x=wc; cur=prev; wc=wp; prev=t; wp=x; }
    else { prev=cur; wp= cur.n? wc : 0; wc= cur.n && !fresh? 0 : 1; }
    t_room=now; }
  if(r.id) cur=r;
  if(fresh){ wp=0; wc=1; }
  float cx=0, cy=0, hx=0, hy=0;
  if(ok){ float t=-C[2]/D0[2]; cx=C[0]+D0[0]*t; cy=C[1]+D0[1]*t; hy=t/cam[5]; hx=t/cam[0]; if(ar>16.f/9.f) hx=hy*16.f/9.f; else hy=hx*9.f/16.f; }
  wc=toward(wc,1,dt/T);
  if(wp>0){ int out=0;   /* the corners of the 16:9 part (less the game's own margin) all inside the new room, or 3 s */
    for(int i=0;i<4;i++) out|= outside(&cur,cx+(i&1? 1 : -1)*(hx-40.f),cy+(i&2? 1 : -1)*(hy-24.f))>30.f;
    if(!ok || !out || now-t_room>3000000000ull) wp=toward(wp,0,dt/T); }
  int on= ok && r.id && r.n && !r.block;
  if(on && outside(&cur,cx,cy)>80.f && !(wp>0 && outside(&prev,cx,cy)<=80.f)) on=0;   /* the camera is somewhere else */
  bad= on? 0 : bad+1;
  strength= fresh? (float)on : toward(strength,(float)(on || (bad<4 && strength>0)),dt/T);
  { static int tr=-1; static u64 t; if(tr<0) tr=getenv("SWR_TRACE_ROOMFADE")!=NULL;
    if(tr && now-t>500000000ull){ t=now; LOG("room fade: camera %.0f %.0f %.0f, 16:9 part %.0f x %.0f at %.0f %.0f, strength %.2f, rooms %.2f %.2f, outside %.0f\n",
      C[0],C[1],C[2],hx*2,hy*2,cx,cy,strength,wc,wp,cur.n? outside(&cur,cx,cy) : -1.f); } }
  { static int alt=-1; if(alt<0) alt=getenv("SWR_ROOMFADE_ALT")!=NULL; if(alt && (now/2000000000ull)&1) return 0; }   /* tests: off every other 2 s, for pairs of one scene */
  if(strength<=0 || !ok || !cur.n) return 0;
  memset(u,0,sizeof *u);
  for(int k=0;k<3;k++){ u->v[0][k]=C[k]; u->v[1][k]=D0[k]; u->v[2][k]=DX[k]; u->v[3][k]=DY[k]; }
  float s=strength*strength*(3-2*strength);
  u->v[0][3]=s; u->v[1][3]=wc; u->v[2][3]= prev.n? wp : 0; u->v[3][3]=START;
  float kx= ar>16.f/9.f? (16.f/9.f)/ar : 1.f, ky= ar<16.f/9.f? ar/(16.f/9.f) : 1.f;   /* the middle 16:9 part, in half pictures */
  u->v[4][0]=(float)cur.n; u->v[4][1]=(float)prev.n; u->v[4][2]=RANGE; u->v[4][3]=(float)DBG;
  u->v[5][0]=(float)w; u->v[5][1]=(float)h; u->v[5][2]=kx; u->v[5][3]=ky;
  for(int i=0;i<RF_MAXPT;i++) for(int k=0;k<2;k++){ u->v[6+i/2][(i&1)*2+k]=cur.p[i][k]; u->v[6+RF_MAXPT/2+i/2][(i&1)*2+k]=prev.p[i][k]; }
  /* only the strips outside the middle part are drawn */
  int sx=(int)((1.f-kx)*0.5f*(float)w), sy=(int)((1.f-ky)*0.5f*(float)h);
  if(kx<1.f){ int q[2][4]={{0,0,sx,(int)h},{(int)w-sx,0,sx,(int)h}}; memcpy(u->rect,q,sizeof q); }
  else { int q[2][4]={{0,0,(int)w,sy},{0,(int)h-sy,(int)w,sy}}; memcpy(u->rect,q,sizeof q); }
  return sx>0 || sy>0; }
