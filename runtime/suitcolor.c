/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* Suit colours ([Graphics] suit_power / suit_varia / suit_gravity / suit_metroid, default empty = the game's colours).

   Samus's suit textures (textures/actors/characters/{samus,morphball}/models/textures/*_bc.bctex) are recoloured at
   start from the player's own RomFS; nothing of the game ships. Each suit has a few paint zones, found by hue in its
   textures (Power: blue, red; Varia: orange, red, yellow; Gravity: purple, salmon, magenta; Metroid: green, brown,
   red). A setting gives each zone a colour ("RRGGBB" or "-" = keep), e.g. suit_varia=1E64DC,-,-.

   The textures are BC3: every 4x4 block holds two RGB565 colour end points and 2-bit weights between them, plus an
   alpha half (Dread's _bc alpha is the glow mask: where the material glows). Only the two end points are rewritten:
   each moves by its zone's hue offset and saturation / brightness ratio, blended by how surely it belongs to the zone;
   greys, the undersuit and the lights stay. The weights and the alpha half are kept as they are, so the shading
   inside a block, the glow mask and the texture's size are exactly the game's, and nothing is encoded again.

   svc_fs.c suit_apply runs after the mods: a file a mod replaced is the mod's (its skin wins). The result goes to
   the cache folder (suit_colours/), reused while the game's file, the setting and this code's version are the same */
#include "rt.h"
#include <math.h>

typedef struct { float hue, half, fall, vmin, vmax; float s, v; const char* name; } Zone;
typedef struct { const char* key; const char* label; int nz; Zone z[4]; const char* files[6]; } Suit;
/* zone centres and reference saturation / brightness: the means of each hue cluster in the game's own textures */
static const Suit SUITS[4]={
  {"suit_power","Power Suit",2,{{198,12,8,0,1,0.62f,0.67f,"Main"},{5,10,8,0,1,0.66f,0.78f,"Trim"}},
   {"samus/models/textures/powerbody_bc.bctex","samus/models/textures/powerhead_bc.bctex","morphball/models/textures/morphball_power_bc.bctex"}},
  {"suit_varia","Varia Suit",3,{{28,7,6,0,1,0.85f,0.92f,"Main"},{5,9,6,0,1,0.66f,0.85f,"Trim"},{50,10,8,0,1,0.98f,0.95f,"Accent"}},
   {"samus/models/textures/varia_body_bc.bctex","samus/models/textures/varia_head_bc.bctex","morphball/models/textures/morphballvaria_bc.bctex"}},
  {"suit_gravity","Gravity Suit",3,{{266,14,8,0,1,0.58f,0.71f,"Main"},{6,10,8,0,1,0.65f,0.86f,"Trim"},{302,12,10,0,1,0.86f,0.75f,"Accent"}},
   {"samus/models/textures/gravity_body_bc.bctex","samus/models/textures/gravity_head_bc.bctex","samus/models/textures/gravity_hand_bc.bctex",
    "morphball/models/textures/morphballgravity_bc.bctex"}},
  {"suit_metroid","Metroid Suit",3,{{100,48,12,0,1,0.60f,0.55f,"Main"},{355,15,8,0,0.40f,0.47f,0.30f,"Trim"},{0,10,6,0.46f,1,0.65f,0.55f,"Accent"}},
   {"samus/models/textures/hyper_body_bc.bctex","samus/models/textures/hyper_head_bc.bctex","samus/models/textures/hyper_cannon_bc.bctex",
    "morphball/models/textures/morphballhyper_bc.bctex","samus_facial/models/textures/hyper_helmet_bc.bctex"}},
};
/* Cutscene close-ups draw Samus's head with samus_facial's helmet: one texture for the Power, Varia and Gravity Suits
   (all three helmets are the same red; its colours sit in their Trim zones), so it follows one of them:
   [Graphics] suit_helmet = auto (the first of Power, Varia, Gravity with colours) | power | varia | gravity.
   The Metroid Suit has its own (hyper_helmet_bc, in its list above). */
#define SUIT_HELMET "samus_facial/models/textures/samus_helmet_bc.bctex"
const char* suit_helmet_file(int s){ return s>=0 && s<3? SUIT_HELMET : NULL; }
char g_opt_suit_helmet[16];
/* the suit the shared helmet follows: -1 = none (no Power, Varia or Gravity colours) */
int suit_helmet_follows(const char* setting, const char* const colours[3]){
  if(setting && !strcmp(setting,"power")) return colours[0][0]? 0 : -1;
  if(setting && !strcmp(setting,"varia")) return colours[1][0]? 1 : -1;
  if(setting && !strcmp(setting,"gravity")) return colours[2][0]? 2 : -1;
  for(int s=0;s<3;s++) if(colours[s][0]) return s;
  return -1; }
#define SUIT_VERSION 2   /* bump when the recolour changes: cached files are made again */

int suit_count(void){ return 4; }
const char* suit_key(int s){ return s>=0 && s<4? SUITS[s].key : ""; }
const char* suit_label(int s){ return s>=0 && s<4? SUITS[s].label : ""; }
int suit_zones(int s){ return s>=0 && s<4? SUITS[s].nz : 0; }
const char* suit_zone_name(int s, int z){ return s>=0 && s<4 && z>=0 && z<SUITS[s].nz? SUITS[s].z[z].name : ""; }
const char* suit_file(int s, int i){ return s>=0 && s<4 && i>=0 && i<6? SUITS[s].files[i] : NULL; }

/* ------------------------------------------------------------------ colour maths */
static void rgb2hsv(float r, float g, float b, float* h, float* s, float* v){
  float mx=r>g?(r>b?r:b):(g>b?g:b), mn=r<g?(r<b?r:b):(g<b?g:b), d=mx-mn;
  *v=mx; *s= mx>0? d/mx : 0;
  if(d<=1e-6f){ *h=0; return; }
  float x= mx==r? (g-b)/d : mx==g? 2+(b-r)/d : 4+(r-g)/d;
  x*=60; if(x<0) x+=360; *h=x; }
static void hsv2rgb(float h, float s, float v, float* r, float* g, float* b){
  h=fmodf(h,360); if(h<0) h+=360; h/=60; int i=(int)h; float f=h-i, p=v*(1-s), q=v*(1-s*f), t=v*(1-s*(1-f));
  switch(i){ case 0: *r=v; *g=t; *b=p; break; case 1: *r=q; *g=v; *b=p; break; case 2: *r=p; *g=v; *b=t; break;
    case 3: *r=p; *g=q; *b=v; break; case 4: *r=t; *g=p; *b=v; break; default: *r=v; *g=p; *b=q; } }
static float clamp01(float x){ return x<0? 0 : x>1? 1 : x; }
static float hue_dist(float a, float b){ float d=fabsf(a-b); return d>180? 360-d : d; }
/* the game's colour of a zone, for the menus ("RRGGBB") */
void suit_zone_default(int s, int z, char out[8]){
  out[0]=0; if(s<0 || s>=4 || z<0 || z>=SUITS[s].nz) return;
  const Zone* Z=&SUITS[s].z[z]; float r,g,b; hsv2rgb(Z->hue,Z->s,Z->v,&r,&g,&b);
  snprintf(out,8,"%02X%02X%02X",(int)(r*255+0.5f),(int)(g*255+0.5f),(int)(b*255+0.5f)); }

/* a setting: up to 4 zone colours, comma- or space-separated, "RRGGBB" (a leading # is fine) or "-" = the game's */
typedef struct { int on[4]; float h[4], s[4], v[4]; int any; } Want;
static int hexv(int c){ return c>='0'&&c<='9'? c-'0' : c>='a'&&c<='f'? c-'a'+10 : c>='A'&&c<='F'? c-'A'+10 : -1; }
static int parse(int s, const char* str, Want* w){
  memset(w,0,sizeof *w); if(!str) return 0;
  const char* p=str;
  for(int z=0; z<4 && *p; z++){
    while(*p==' '||*p==','||*p=='\t') p++;
    if(!*p) break;
    if(*p=='#') p++;
    int ok=1, c[6]; for(int k=0;k<6;k++){ c[k]=hexv((u8)p[k]); if(c[k]<0){ ok=0; break; } }
    if(ok && z<SUITS[s].nz){ float r=(c[0]*16+c[1])/255.f, g=(c[2]*16+c[3])/255.f, b=(c[4]*16+c[5])/255.f;
      rgb2hsv(r,g,b,&w->h[z],&w->s[z],&w->v[z]); w->on[z]=1; w->any=1; p+=6; }
    while(*p && *p!=',' && *p!=' ' && *p!='\t') p++; }
  return w->any; }

/* one RGB565 end point through the zones */
static u16 map565(int s, const Want* w, u16 c){
  float r=((c>>11)&31)/31.f, g=((c>>5)&63)/63.f, b=(c&31)/31.f, h, sa, v;
  rgb2hsv(r,g,b,&h,&sa,&v);
  float ws= clamp01((sa-0.12f)/0.13f) * clamp01((v-0.06f)/0.08f);   /* greys and near-black stay */
  if(ws<=0) return c;
  float wt[4]={0}, sum=0;
  for(int z=0; z<SUITS[s].nz; z++){ if(!w->on[z]) continue; const Zone* Z=&SUITS[s].z[z];
    float d=hue_dist(h,Z->hue), wh= d<=Z->half? 1 : d>=Z->half+Z->fall? 0 : 1-(d-Z->half)/Z->fall;
    float wv=1;   /* a brightness range, with a 0.05 soft edge below vmin and above vmax */
    if(Z->vmin>0) wv*=clamp01((v-Z->vmin)/0.05f+1);
    if(Z->vmax<1) wv*=clamp01((Z->vmax-v)/0.05f+1);
    wt[z]=wh*wv*ws; sum+=wt[z]; }
  if(sum<=0) return c;
  float k= sum>1? 1/sum : 1, R=r*(1-sum*k), G=g*(1-sum*k), B=b*(1-sum*k);
  for(int z=0; z<SUITS[s].nz; z++){ if(wt[z]<=0) continue; const Zone* Z=&SUITS[s].z[z];
    /* the new hue: the target plus 30% of this colour's distance from the zone's centre (a plain shift would keep a
       wide zone's whole spread, e.g. the Metroid Suit's greens from 60 to 120, and turn it into a rainbow) */
    float sd=fmodf(h-Z->hue+540,360)-180, dh=w->h[z]+sd*0.3f-h, ns=clamp01(sa*w->s[z]/Z->s), nv=clamp01(v*w->v[z]/Z->v), rr,gg,bb;
    hsv2rgb(h+dh,ns,nv,&rr,&gg,&bb);
    R+=rr*wt[z]*k; G+=gg*wt[z]*k; B+=bb*wt[z]*k; }
  int ri=(int)(clamp01(R)*31+0.5f), gi=(int)(clamp01(G)*63+0.5f), bi=(int)(clamp01(B)*31+0.5f);
  return (u16)(ri<<11 | gi<<5 | bi); }

/* every BC3 block of data: end points rewritten (memoised: textures reuse few distinct colours) */
static void recolour_bc3(int s, const Want* w, u8* d, u64 n){
  u16* memo_v=malloc(65536*2); u8* seen= memo_v? calloc(65536,1) : NULL;
  for(u64 o=0; o+16<=n; o+=16){
    for(int e=0;e<2;e++){ u8* p=d+o+8+e*2; u16 c=(u16)(p[0]|p[1]<<8), m;
      if(seen && seen[c]) m=memo_v[c]; else { m=map565(s,w,c); if(seen){ seen[c]=1; memo_v[c]=m; } }
      p[0]=(u8)m; p[1]=(u8)(m>>8); } }
  free(memo_v); free(seen); }

/* ------------------------------------------------------------------ .bctex: "MTXT", 4 bytes, gzip(XTX) */
typedef struct { const u8* next_in; unsigned avail_in; unsigned long total_in; u8* next_out; unsigned avail_out; unsigned long total_out;
  const char* msg; void* state; void* zalloc; void* zfree; void* opaque; int data_type; unsigned long adler; unsigned long reserved; } SZ;
static void* zsym(const char* name){
  static void* z; static int tried;
  if(!tried){ tried=1; z=plat_dl_open(
#ifdef _WIN32
      "zlib1.dll"
#else
      "libz.so.1"
#endif
      ); }
  return z? plat_dl_sym(z,name) : NULL; }
static u32 ld32(const u8* p){ u32 v; memcpy(&v,p,4); return v; }
typedef struct { u8* x; size_t n; u32 w, h, fmt, bh; size_t d; u64 dn; } Tex;
static int tex_unpack(const u8* mt, size_t an, Tex* t){
  memset(t,0,sizeof *t);
  if(!mt || an<16 || memcmp(mt,"MTXT",4)) return 0;
  int (*init)(SZ*,int,const char*,int)=(int(*)(SZ*,int,const char*,int))zsym("inflateInit2_");
  int (*inf)(SZ*,int)=(int(*)(SZ*,int))zsym("inflate"); int (*end)(SZ*)=(int(*)(SZ*))zsym("inflateEnd");
  if(!init || !inf || !end) return 0;
  size_t cap=48u<<20; u8* x=malloc(cap); if(!x) return 0;
  SZ s; memset(&s,0,sizeof s); s.next_in=mt+8; s.avail_in=(unsigned)(an-8); s.next_out=x; s.avail_out=(unsigned)cap;
  if(init(&s,31,"1.2.11",(int)sizeof s)!=0){ free(x); return 0; }
  int r=inf(&s,4); size_t got=s.total_out; end(&s); if(r!=1){ free(x); return 0; }
  t->x=x; t->n=got; int heads=0, datas=0;
  for(size_t i=0;i+0x24<=got;i++) if(!memcmp(x+i,"HBvN",4)){ u64 ds,doff; u32 ty; memcpy(&ds,x+i+8,8); memcpy(&doff,x+i+16,8); memcpy(&ty,x+i+24,4);
      if(doff<36 || i+doff+ds>got) break;
      if(ty==2 && ds>=0x70){ const u8* b=x+i+doff; t->w=ld32(b+12); t->h=ld32(b+16); t->fmt=ld32(b+28); t->bh=1u<<ld32(b+0x6C); heads++; }
      if(ty==3){ t->d=i+doff; t->dn=ds; datas++; }
      i+=doff+ds-1; }
  if(heads!=1 || datas!=1 || t->fmt!=0x44 || !t->dn || (u64)((t->w+3)/4)*((t->h+3)/4)*16>t->dn){ free(x); t->x=NULL; return 0; }   /* BC3 only */
  return 1; }
static u8* tex_pack(const u8* hdr8, const Tex* t, size_t* outn){
  int (*init)(SZ*,int,int,int,int,int,const char*,int)=(int(*)(SZ*,int,int,int,int,int,const char*,int))zsym("deflateInit2_");
  int (*def)(SZ*,int)=(int(*)(SZ*,int))zsym("deflate"); int (*end)(SZ*)=(int(*)(SZ*))zsym("deflateEnd");
  if(!init || !def || !end) return NULL;
  size_t cap=t->n+t->n/8+4096; u8* gz=malloc(cap+8); if(!gz) return NULL; memcpy(gz,hdr8,8);
  SZ s; memset(&s,0,sizeof s); s.next_in=t->x; s.avail_in=(unsigned)t->n; s.next_out=gz+8; s.avail_out=(unsigned)cap;
  if(init(&s,6,8,31,8,0,"1.2.11",(int)sizeof s)!=0){ free(gz); return NULL; }   /* gzip, as the game's own files */
  int r=def(&s,4); size_t got=s.total_out; end(&s); if(r!=1){ free(gz); return NULL; }
  *outn=got+8; return gz; }

/* ------------------------------------------------------------------ the front end's preview */
static u64 bl_off(u32 bx, u32 by, u32 w, u32 bhg){   /* byte offset of BC block (bx,by) in mip 0: GOBs of 64x8 bytes */
  u64 X=(u64)bx*16, Y=by, bh=bhg, wg=((u64)((w+3)/4)*16+63)/64;
  return (Y/(8*bh))*512*bh*wg + (X/64)*512*bh + (Y%(8*bh)/8)*512 + ((X%64)/32)*256 + ((Y%8)/2)*64 + ((X%32)/16)*32 + (Y%2)*16 + (X%16); }
/* a suit texture's mip 0, recoloured by setting (NULL or "" = the game's), as RGBA at half size (alpha 255; glow = where
   the game's alpha is high, drawn a little brighter so the lights show). host = the file. Returns malloc'd pixels */
u8* suit_preview_rgba(const char* host, int s, const char* setting, int* ow, int* oh){
  *ow=*oh=0; if(s<0 || s>=4) return NULL;
  FILE* f=fopen(host,"rb"); if(!f) return NULL;
  fseek(f,0,SEEK_END); long l=ftell(f); fseek(f,0,SEEK_SET);
  u8* mt= l>16? malloc((size_t)l) : NULL; if(mt && fread(mt,1,(size_t)l,f)!=(size_t)l){ free(mt); mt=NULL; } fclose(f);
  Tex t; if(!mt || !tex_unpack(mt,(size_t)l,&t)){ free(mt); return NULL; }
  free(mt);
  Want w; u8* d=t.x+t.d;
  if(parse(s,setting,&w)) recolour_bc3(s,&w,d,t.dn);
  u32 W=t.w/2, H=t.h/2; u8* px=malloc((size_t)W*H*4); if(!px){ free(t.x); return NULL; }
  for(u32 by=0; by<t.h/4; by++) for(u32 bx=0; bx<t.w/4; bx++){
    u64 o=bl_off(bx,by,t.w,t.bh); if(o+16>t.dn) continue;
    const u8* b=d+o; u16 c0=(u16)(b[8]|b[9]<<8), c1=(u16)(b[10]|b[11]<<8); u32 cb=ld32(b+12);
    int p[4][3]={{(c0>>11)*255/31,((c0>>5)&63)*255/63,(c0&31)*255/31},{(c1>>11)*255/31,((c1>>5)&63)*255/63,(c1&31)*255/31}};
    for(int k=0;k<3;k++){ p[2][k]=(2*p[0][k]+p[1][k])/3; p[3][k]=(p[0][k]+2*p[1][k])/3; }
    int a0=b[0], a1=b[1]; u64 ab=0; for(int k=0;k<6;k++) ab|=(u64)b[2+k]<<(8*k);
    for(int yy=0; yy<4; yy+=2) for(int xx=0; xx<4; xx+=2){   /* every other pixel: half size */
      int i=yy*4+xx, ci=(int)((cb>>(2*i))&3), ai=(int)((ab>>(3*i))&7), a;
      if(ai==0) a=a0; else if(ai==1) a=a1; else if(a0>a1) a=((8-ai)*a0+(ai-1)*a1)/7; else a= ai==6? 0 : ai==7? 255 : ((6-ai)*a0+(ai-1)*a1)/5;
      u32 x=(bx*4+xx)/2, y=(by*4+yy)/2; if(x>=W || y>=H) continue;
      u8* q=px+((size_t)y*W+x)*4; float gl=1+0.35f*a/255.f;
      for(int k=0;k<3;k++){ int v=(int)(p[ci][k]*gl); q[k]=(u8)(v>255? 255 : v); }
      q[3]=255; } }
  free(t.x); *ow=(int)W; *oh=(int)H; return px; }

/* ------------------------------------------------------------------ at start (svc_fs.c) */
static u64 fnv(u64 h, const void* p, size_t n){ const u8* b=p; for(size_t i=0;i<n;i++){ h^=b[i]; h*=1099511628211ull; } return h; }
static u8* rd(const char* p, size_t* n){
  FILE* f=fopen(p,"rb"); if(!f) return NULL; fseek(f,0,SEEK_END); long l=ftell(f); fseek(f,0,SEEK_SET);
  u8* d= l>0? malloc((size_t)l) : NULL; if(d && fread(d,1,(size_t)l,f)!=(size_t)l){ free(d); d=NULL; } fclose(f); *n= d? (size_t)l : 0; return d; }
/* host = the game's file; out = where the recoloured one goes. Returns its size, 0 = not made (the game's file stays) */
static u64 make_one(int s, const Want* w, const char* setting, const char* host, const char* out){
  size_t n=0; u8* in=rd(host,&n); u64 size=0; Tex t={0}; u8* gz=NULL; size_t gn=0;
  char kp[1300], key[40], rec[80]; FILE* f;
  if(!in) return 0;
  { u64 h=fnv(1469598103934665603ull,"suit",4); int v=SUIT_VERSION; h=fnv(h,&v,sizeof v); h=fnv(h,&s,sizeof s);
    h=fnv(h,setting,strlen(setting)); h=fnv(h,in,n); snprintf(key,sizeof key,"%016llx",(unsigned long long)h); }
  snprintf(kp,sizeof kp,"%s.key",out);
  if((f=fopen(kp,"rb"))){ char k[80]={0}; size_t got=fread(k,1,sizeof k-1,f); fclose(f); k[got]=0;
    size_t on=0; u8* od= !strncmp(k,key,16) && k[16]==' '? rd(out,&on) : NULL;
    if(od && on>16){ snprintf(rec,sizeof rec,"%s %016llx",key,(unsigned long long)fnv(1469598103934665603ull,od,on)); if(!strcmp(k,rec)) size=on; }
    free(od);
    if(size){ free(in); return size; } }
  if(!tex_unpack(in,n,&t)){ WARN("suit colours: %s is not a BC3 texture this version can recolour: left as it is\n",host); free(in); return 0; }
  recolour_bc3(s,w,t.x+t.d,t.dn);
  gz=tex_pack(in,&t,&gn); free(t.x); free(in);
  if(!gz){ WARN("suit colours: zlib could not pack %s: left as it is\n",out); return 0; }
  char tmp[1300]; snprintf(tmp,sizeof tmp,"%s.tmp",out);
  FILE* o=fopen(tmp,"wb"); int ok= o!=NULL;
  if(o){ ok= fwrite(gz,1,gn,o)==gn; ok= fclose(o)==0 && ok; }
  remove(kp); remove(out);
  if(!ok || rename(tmp,out)){ remove(tmp); free(gz); WARN("suit colours: could not write %s\n",out); return 0; }
  snprintf(rec,sizeof rec,"%s %016llx",key,(unsigned long long)fnv(1469598103934665603ull,gz,gn));
  if((o=fopen(kp,"wb"))){ fputs(rec,o); fclose(o); }
  free(gz); return gn; }

/* svc_fs.c: host/redirect of a RomFS file (path from the RomFS root); is_mod: a mod's file */
extern const char* romfs_host_of(const char* path, int* is_mod);
extern void romfs_redirect(const char* path, const char* host, u64 size);
char g_opt_suit[4][64];   /* [Graphics] suit_power, suit_varia, suit_gravity, suit_metroid (main.c) */
static int suit_one(int s, const Want* w, const char* setting, const char* dir, const char* file, int* mods){
  char rp[300]; snprintf(rp,sizeof rp,"textures/actors/characters/%s",file);
  int is_mod=0; const char* host=romfs_host_of(rp,&is_mod);
  if(!host) return 0;
  if(is_mod){ (*mods)++; LOG("suit colours: %s comes from a mod: the mod's colours are kept\n",rp); return -1; }
  const char* base=strrchr(rp,'/')+1; char out[1400]; snprintf(out,sizeof out,"%s/%s",dir,base);
  u64 n=make_one(s,w,setting,host,out);
  if(!n) return 0;
  romfs_redirect(rp,out,n); return 1; }
void suit_apply(void){
  for(int s=0;s<4;s++){
    Want w; if(!parse(s,g_opt_suit[s],&w)) continue;
    u64 t0=plat_ns(); int made=0, mods=0, failed=0;
    char dir[1300]; path_in(dir,sizeof dir,SP_CACHE,g_exedir,"suit_colours"); plat_mkdir(dir);
    const char* const col[3]={g_opt_suit[0],g_opt_suit[1],g_opt_suit[2]};
    int helmet= s<3 && suit_helmet_follows(g_opt_suit_helmet,col)==s;
    for(int i=0;i<6;i++){
      if(!SUITS[s].files[i]) continue;
      int r=suit_one(s,&w,g_opt_suit[s],dir,SUITS[s].files[i],&mods);
      if(r>0) made++; else if(!r) failed++; }
    /* the shared cutscene helmet: not when this suit's own textures all come from a mod (a skin of another colour) */
    if(helmet && !made && mods){ helmet=0;
      LOG("suit colours: the cutscene helmet keeps its colours: the %s comes from a mod\n",SUITS[s].label); }
    if(helmet){ int r=suit_one(s,&w,g_opt_suit[s],dir,SUIT_HELMET,&mods); if(r>0) made++; else if(!r) failed++;
      LOG("suit colours: the cutscene helmet follows the %s\n",SUITS[s].label); }
    LOG("suit colours: %s %s: %d textures recoloured, %d from mods kept, %d left as they are (%.0f ms)\n",SUITS[s].label,
        g_opt_suit[s],made,mods,failed,(plat_ns()-t0)/1e6); } }
