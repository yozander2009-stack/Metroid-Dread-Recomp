/* Which copy of a mesh is which, from one frame to the next, for the motion vectors of DLAA, DLSS and FSR 3 (#182).
   Included by both renderers: gpu_gl.c and snxvk's gpu/vk/dlss.c.

   Dread draws all visible copies of a mesh (wall pieces, props, creatures) in one instanced draw. Each copy's world matrix
   is vertex data that advances once a copy: attributes 13, 14 and 15, three rows of four floats, the position in w. When a
   copy enters or leaves the view the others change places, or only their number changes. The n-th copy was paired with
   last frame's n-th, so for one frame whole wall pieces had motion vectors of hundreds of pixels (MEASURED 2027-01-02: 302
   of 302 draws off by more than 64 pixels were instanced ones) and the picture showed dotted lines along their edges.
   Here a copy is paired with the one that had the same matrix, wherever that stood in the draw. One without such a
   partner has moved, or is new: it takes the nearest copy nobody has claimed, within a distance that one frame allows. */
#ifndef DRAWCOPIES_H
#define DRAWCOPIES_H
#include <string.h>
#include <math.h>
#define DC_MAX 8192       /* copies a frame; further ones keep the camera's motion */
#define DC_GROUPS 2048    /* draws a frame */
#define DC_REACH 200.f    /* world units (2 m) a moving copy may go in a frame */
#define DC_REACH_STILL 10.f /* one that stood still until now: it starts slowly, or it is another copy of the scenery */
typedef struct { float m[12]; unsigned char still, used; } DcCopy;
typedef struct { unsigned long long key; unsigned first, n, rec; } DcGroup;
typedef struct { DcCopy copy[2][DC_MAX]; DcGroup group[2][DC_GROUPS]; unsigned ncopy[2], ngroup[2]; int match[DC_MAX], from[DC_MAX]; } DrawCopies;

static void dc_clear(DrawCopies* s, unsigned c){ s->ncopy[c]=s->ngroup[c]=0; }

/* the copies of draw number rec, from the 3D engine's registers; 0 = their matrices can't be read. key: the mesh, without
   the number of copies. in_mask: the attributes the vertex shader reads */
static int dc_note(DrawCopies* s, unsigned c, const unsigned* r, unsigned in_mask, unsigned long long key, unsigned rec,
                   unsigned base_instance, unsigned instances){
  unsigned n=instances? instances : 1, stride[3], div[3]; unsigned long long at[3];
  if((in_mask>>13&7)!=7 || n>DC_MAX-s->ncopy[c] || s->ngroup[c]>=DC_GROUPS) return 0;
  for(int k=0;k<3;k++){ unsigned a=r[0x458+13+k], t=a&31;   /* stream 0-4, constant 6, offset 7-20, size 21-26 (1: 32_32_32_32), type 27-29 (7: float) */
    if(t>15 || (a>>6&1) || (a>>21&0x3F)!=1 || (a>>27&7)!=7) return 0;
    const unsigned* va=&r[0x700+t*4];
    if(!(va[0]&0x1000) || !r[0x620+t]) return 0;
    stride[k]=va[0]&0xFFF; div[k]=va[3]? va[3] : 1; at[k]=((unsigned long long)va[1]<<32|va[2])+(a>>7&0x3FFF);
    if(n>1 && !stride[k]) return 0; }
  DcCopy* o=&s->copy[c][s->ncopy[c]];
  for(unsigned i=0;i<n;i++,o++){
    for(int k=0;k<3;k++) gmem_read(at[k]+(unsigned long long)(base_instance+i/div[k])*stride[k],o->m+k*4,16);
    o->still=o->used=0; }
  s->group[c][s->ngroup[c]++]=(DcGroup){key,s->ncopy[c],n,rec}; s->ncopy[c]+=n;
  return 1; }

/* match[i]: last frame's copy that copy i of frame c is, -1 = none; from[i]: that one's group */
static void dc_pair(DrawCopies* s, unsigned c){
  unsigned p=c^1; DcCopy *now=s->copy[c], *was=s->copy[p];
  for(unsigned i=0;i<s->ncopy[c];i++) s->match[i]=-1;
  for(unsigned g=0;g<s->ngroup[c];g++){ const DcGroup* a=&s->group[c][g];   /* the same matrix */
    for(unsigned h=0;h<s->ngroup[p];h++){ const DcGroup* b=&s->group[p][h]; if(b->key!=a->key) continue;
      unsigned at=0;   /* mostly the same order: the one after the last find is tried first */
      for(unsigned i=a->first;i<a->first+a->n;i++){ if(s->match[i]>=0) continue;
        for(unsigned k=0;k<b->n;k++,at++){ if(at>=b->n) at=0; DcCopy* q=&was[b->first+at];
          if(q->used || memcmp(q->m,now[i].m,sizeof q->m)) continue;
          q->used=now[i].still=1; s->match[i]=(int)(b->first+at); s->from[i]=(int)h; at++; break; } } } }
  for(unsigned g=0;g<s->ngroup[c];g++){ const DcGroup* a=&s->group[c][g];   /* moved: the nearest one left */
    for(unsigned i=a->first;i<a->first+a->n;i++){ if(s->match[i]>=0) continue;
      float best=DC_REACH*DC_REACH; const float* m=now[i].m;
      for(unsigned h=0;h<s->ngroup[p];h++){ const DcGroup* b=&s->group[p][h]; if(b->key!=a->key) continue;
        for(unsigned j=b->first;j<b->first+b->n;j++){ if(was[j].used) continue; const float* q=was[j].m;
          float x=m[3]-q[3], y=m[7]-q[7], z=m[11]-q[11], d=x*x+y*y+z*z;
          if(d<best && (!was[j].still || d<DC_REACH_STILL*DC_REACH_STILL)){ best=d; s->match[i]=(int)j; s->from[i]=(int)h; } } }
      if(s->match[i]>=0) was[s->match[i]].used=1; } } }

/* from copy i on, how many in a row also stood in a row last frame (one draw for them); end: the group's last + 1 */
static unsigned dc_run(const DrawCopies* s, unsigned i, unsigned end){
  unsigned n=1; while(i+n<end && s->match[i+n]==s->match[i]+(int)n && s->from[i+n]==s->from[i]) n++; return n; }
#endif
