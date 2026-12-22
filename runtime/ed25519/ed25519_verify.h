/* Ed25519 signature check (RFC 8032), checking only: no secret ever passes through here.
   Public domain. The field, group and scalar arithmetic is TweetNaCl's (https://tweetnacl.cr.yp.to, version 20140427, public
   domain: Daniel J. Bernstein, Bernard van Gastel, Wesley Janssen, Tanja Lange, Peter Schwabe, Sjaak Smetsers), written out
   again with longer names, with a SHA-512 that takes a message in parts and the S < L check RFC 8032 asks for.
   Used for the updates' signature (dread_ui/fe_sign.h); tested by work-profiler/test_update_sign.py. */
#pragma once
#include <stddef.h>
#include <string.h>

typedef long long ed_gf[16];   /* a number mod 2^255-19: 16 limbs of 16 bits */
typedef unsigned long long ed_u64;
typedef struct { ed_u64 h[8], len; unsigned char b[128]; size_t n; } ed_sha512;

static const ed_u64 ED_K[80]={
  0x428a2f98d728ae22ULL,0x7137449123ef65cdULL,0xb5c0fbcfec4d3b2fULL,0xe9b5dba58189dbbcULL,
  0x3956c25bf348b538ULL,0x59f111f1b605d019ULL,0x923f82a4af194f9bULL,0xab1c5ed5da6d8118ULL,
  0xd807aa98a3030242ULL,0x12835b0145706fbeULL,0x243185be4ee4b28cULL,0x550c7dc3d5ffb4e2ULL,
  0x72be5d74f27b896fULL,0x80deb1fe3b1696b1ULL,0x9bdc06a725c71235ULL,0xc19bf174cf692694ULL,
  0xe49b69c19ef14ad2ULL,0xefbe4786384f25e3ULL,0x0fc19dc68b8cd5b5ULL,0x240ca1cc77ac9c65ULL,
  0x2de92c6f592b0275ULL,0x4a7484aa6ea6e483ULL,0x5cb0a9dcbd41fbd4ULL,0x76f988da831153b5ULL,
  0x983e5152ee66dfabULL,0xa831c66d2db43210ULL,0xb00327c898fb213fULL,0xbf597fc7beef0ee4ULL,
  0xc6e00bf33da88fc2ULL,0xd5a79147930aa725ULL,0x06ca6351e003826fULL,0x142929670a0e6e70ULL,
  0x27b70a8546d22ffcULL,0x2e1b21385c26c926ULL,0x4d2c6dfc5ac42aedULL,0x53380d139d95b3dfULL,
  0x650a73548baf63deULL,0x766a0abb3c77b2a8ULL,0x81c2c92e47edaee6ULL,0x92722c851482353bULL,
  0xa2bfe8a14cf10364ULL,0xa81a664bbc423001ULL,0xc24b8b70d0f89791ULL,0xc76c51a30654be30ULL,
  0xd192e819d6ef5218ULL,0xd69906245565a910ULL,0xf40e35855771202aULL,0x106aa07032bbd1b8ULL,
  0x19a4c116b8d2d0c8ULL,0x1e376c085141ab53ULL,0x2748774cdf8eeb99ULL,0x34b0bcb5e19b48a8ULL,
  0x391c0cb3c5c95a63ULL,0x4ed8aa4ae3418acbULL,0x5b9cca4f7763e373ULL,0x682e6ff3d6b2b8a3ULL,
  0x748f82ee5defb2fcULL,0x78a5636f43172f60ULL,0x84c87814a1f0ab72ULL,0x8cc702081a6439ecULL,
  0x90befffa23631e28ULL,0xa4506cebde82bde9ULL,0xbef9a3f7b2c67915ULL,0xc67178f2e372532bULL,
  0xca273eceea26619cULL,0xd186b8c721c0c207ULL,0xeada7dd6cde0eb1eULL,0xf57d4f7fee6ed178ULL,
  0x06f067aa72176fbaULL,0x0a637dc5a2c898a6ULL,0x113f9804bef90daeULL,0x1b710b35131c471bULL,
  0x28db77f523047d84ULL,0x32caab7b40c72493ULL,0x3c9ebe0a15c9bebcULL,0x431d67c49c100d4cULL,
  0x4cc5d4becb3e42b6ULL,0x597f299cfc657e2aULL,0x5fcb6fab3ad6faecULL,0x6c44198c4a475817ULL};
/* the group's order, 2^252 + 27742317777372353535851937790883648493, low byte first */
static const unsigned char ED_L[32]={0xed,0xd3,0xf5,0x5c,0x1a,0x63,0x12,0x58,0xd6,0x9c,0xf7,0xa2,0xde,0xf9,0xde,0x14,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x10};
static const ed_gf ED_0={0}, ED_1={1},
  ED_D={0x78a3,0x1359,0x4dca,0x75eb,0xd8ab,0x4141,0x0a4d,0x0070,0xe898,0x7779,0x4079,0x8cc7,0xfe73,0x2b6f,0x6cee,0x5203},
  ED_D2={0xf159,0x26b2,0x9b94,0xebd6,0xb156,0x8283,0x149a,0x00e0,0xd130,0xeef3,0x80f2,0x198e,0xfce7,0x56df,0xd9dc,0x2406},
  ED_X={0xd51a,0x8f25,0x2d60,0xc956,0xa7b2,0x9525,0xc760,0x692c,0xdc5c,0xfdd6,0xe231,0xc0a4,0x53fe,0xcd6e,0x36d3,0x2169},
  ED_Y={0x6658,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666},
  ED_I={0xa0b0,0x4a0e,0x1b27,0xc4ee,0xe478,0xad2f,0x1806,0x2f43,0xd7a7,0x3dfb,0x0099,0x2b4d,0xdf0b,0x4fc1,0x2480,0x2b83};

/* ---- SHA-512 */
static ed_u64 ed_ror(ed_u64 x, int n){ return (x>>n)|(x<<(64-n)); }
static void ed_sha_block(ed_sha512* s, const unsigned char* p){
  ed_u64 w[80], a[8]; int i;
  for(i=0;i<16;i++,p+=8) w[i]=(ed_u64)p[0]<<56|(ed_u64)p[1]<<48|(ed_u64)p[2]<<40|(ed_u64)p[3]<<32|(ed_u64)p[4]<<24|(ed_u64)p[5]<<16|(ed_u64)p[6]<<8|p[7];
  for(;i<80;i++) w[i]=w[i-16]+(ed_ror(w[i-15],1)^ed_ror(w[i-15],8)^(w[i-15]>>7))+w[i-7]+(ed_ror(w[i-2],19)^ed_ror(w[i-2],61)^(w[i-2]>>6));
  memcpy(a,s->h,sizeof a);
  for(i=0;i<80;i++){
    ed_u64 t=a[7]+(ed_ror(a[4],14)^ed_ror(a[4],18)^ed_ror(a[4],41))+((a[4]&a[5])^(~a[4]&a[6]))+ED_K[i]+w[i];
    ed_u64 u=(ed_ror(a[0],28)^ed_ror(a[0],34)^ed_ror(a[0],39))+((a[0]&a[1])^(a[0]&a[2])^(a[1]&a[2]));
    a[7]=a[6]; a[6]=a[5]; a[5]=a[4]; a[4]=a[3]+t; a[3]=a[2]; a[2]=a[1]; a[1]=a[0]; a[0]=t+u; }
  for(i=0;i<8;i++) s->h[i]+=a[i];
}
static void ed_sha_init(ed_sha512* s){
  static const ed_u64 h[8]={0x6a09e667f3bcc908ULL,0xbb67ae8584caa73bULL,0x3c6ef372fe94f82bULL,0xa54ff53a5f1d36f1ULL,
                            0x510e527fade682d1ULL,0x9b05688c2b3e6c1fULL,0x1f83d9abfb41bd6bULL,0x5be0cd19137e2179ULL};
  memset(s,0,sizeof *s); memcpy(s->h,h,sizeof h);
}
static void ed_sha_add(ed_sha512* s, const void* data, size_t n){
  const unsigned char* p=(const unsigned char*)data; s->len+=n;
  while(n){ size_t k=128-s->n; if(k>n) k=n; memcpy(s->b+s->n,p,k); s->n+=k; p+=k; n-=k; if(s->n==128){ ed_sha_block(s,s->b); s->n=0; } }
}
static void ed_sha_end(ed_sha512* s, unsigned char out[64]){
  ed_u64 bits=s->len*8; int i;   /* messages here are far below 2^61 bytes: the length's upper half stays 0 */
  s->b[s->n++]=0x80;
  if(s->n>112){ memset(s->b+s->n,0,128-s->n); ed_sha_block(s,s->b); s->n=0; }
  memset(s->b+s->n,0,128-s->n);
  for(i=0;i<8;i++) s->b[120+i]=(unsigned char)(bits>>(56-8*i));
  ed_sha_block(s,s->b);
  for(i=0;i<64;i++) out[i]=(unsigned char)(s->h[i>>3]>>(56-8*(i&7)));
}

/* ---- numbers mod 2^255-19 */
static void ed_set(ed_gf r, const ed_gf a){ int i; for(i=0;i<16;i++) r[i]=a[i]; }
static void ed_add(ed_gf o, const ed_gf a, const ed_gf b){ int i; for(i=0;i<16;i++) o[i]=a[i]+b[i]; }
static void ed_sub(ed_gf o, const ed_gf a, const ed_gf b){ int i; for(i=0;i<16;i++) o[i]=a[i]-b[i]; }
static void ed_carry(ed_gf o){
  int i; for(i=0;i<16;i++){ long long c; o[i]+=65536; c=o[i]>>16; if(i<15) o[i+1]+=c-1; else o[0]+=38*(c-1); o[i]-=c*65536; }
}
static void ed_mul(ed_gf o, const ed_gf a, const ed_gf b){
  long long t[31]; int i, j;
  for(i=0;i<31;i++) t[i]=0;
  for(i=0;i<16;i++) for(j=0;j<16;j++) t[i+j]+=a[i]*b[j];
  for(i=0;i<15;i++) t[i]+=38*t[i+16];
  for(i=0;i<16;i++) o[i]=t[i];
  ed_carry(o); ed_carry(o);
}
static void ed_swap(ed_gf p, ed_gf q, int b){ int i; if(b) for(i=0;i<16;i++){ long long t=p[i]; p[i]=q[i]; q[i]=t; } }
static void ed_pack(unsigned char o[32], const ed_gf n){   /* the one value below 2^255-19 */
  ed_gf m, t; int i, j;
  ed_set(t,n); ed_carry(t); ed_carry(t); ed_carry(t);
  for(j=0;j<2;j++){
    m[0]=t[0]-0xffed;
    for(i=1;i<15;i++){ m[i]=t[i]-0xffff-((m[i-1]>>16)&1); m[i-1]&=0xffff; }
    m[15]=t[15]-0x7fff-((m[14]>>16)&1); i=(int)((m[15]>>16)&1); m[14]&=0xffff;
    if(!i) ed_set(t,m); }
  for(i=0;i<16;i++){ o[2*i]=(unsigned char)(t[i]&0xff); o[2*i+1]=(unsigned char)(t[i]>>8); }
}
static void ed_unpack(ed_gf o, const unsigned char n[32]){ int i; for(i=0;i<16;i++) o[i]=n[2*i]+((long long)n[2*i+1]<<8); o[15]&=0x7fff; }
static int ed_same(const ed_gf a, const ed_gf b){ unsigned char c[32], d[32]; ed_pack(c,a); ed_pack(d,b); return !memcmp(c,d,32); }
static int ed_odd(const ed_gf a){ unsigned char d[32]; ed_pack(d,a); return d[0]&1; }
static void ed_inv(ed_gf o, const ed_gf n){ ed_gf c; int a; ed_set(c,n); for(a=253;a>=0;a--){ ed_mul(c,c,c); if(a!=2 && a!=4) ed_mul(c,c,n); } ed_set(o,c); }
static void ed_pow2523(ed_gf o, const ed_gf n){ ed_gf c; int a; ed_set(c,n); for(a=250;a>=0;a--){ ed_mul(c,c,c); if(a!=1) ed_mul(c,c,n); } ed_set(o,c); }

/* ---- points (X, Y, Z, T) */
static void ed_padd(ed_gf p[4], ed_gf q[4]){   /* p += q; q may be p */
  ed_gf a, b, c, d, t, e, f, g, h;
  ed_sub(a,p[1],p[0]); ed_sub(t,q[1],q[0]); ed_mul(a,a,t);
  ed_add(b,p[0],p[1]); ed_add(t,q[0],q[1]); ed_mul(b,b,t);
  ed_mul(c,p[3],q[3]); ed_mul(c,c,ED_D2);
  ed_mul(d,p[2],q[2]); ed_add(d,d,d);
  ed_sub(e,b,a); ed_sub(f,d,c); ed_add(g,d,c); ed_add(h,b,a);
  ed_mul(p[0],e,f); ed_mul(p[1],h,g); ed_mul(p[2],g,f); ed_mul(p[3],e,h);
}
static void ed_ppack(unsigned char r[32], ed_gf p[4]){
  ed_gf tx, ty, zi; ed_inv(zi,p[2]); ed_mul(tx,p[0],zi); ed_mul(ty,p[1],zi); ed_pack(r,ty); r[31]^=(unsigned char)(ed_odd(tx)<<7);
}
static void ed_pmul(ed_gf p[4], ed_gf q[4], const unsigned char s[32]){   /* p = s*q; q is used up */
  int i, k; ed_set(p[0],ED_0); ed_set(p[1],ED_1); ed_set(p[2],ED_1); ed_set(p[3],ED_0);
  for(i=255;i>=0;i--){ int b=(s[i>>3]>>(i&7))&1;
    for(k=0;k<4;k++) ed_swap(p[k],q[k],b);
    ed_padd(q,p); ed_padd(p,p);
    for(k=0;k<4;k++) ed_swap(p[k],q[k],b); }
}
static int ed_unpack_neg(ed_gf r[4], const unsigned char p[32]){   /* the point -p; 0 when p is no point of the curve */
  ed_gf t, chk, num, den, den2, den4, den6;
  ed_set(r[2],ED_1); ed_unpack(r[1],p);
  ed_mul(num,r[1],r[1]); ed_mul(den,num,ED_D); ed_sub(num,num,r[2]); ed_add(den,r[2],den);
  ed_mul(den2,den,den); ed_mul(den4,den2,den2); ed_mul(den6,den4,den2); ed_mul(t,den6,num); ed_mul(t,t,den);
  ed_pow2523(t,t); ed_mul(t,t,num); ed_mul(t,t,den); ed_mul(t,t,den); ed_mul(r[0],t,den);
  ed_mul(chk,r[0],r[0]); ed_mul(chk,chk,den); if(!ed_same(chk,num)) ed_mul(r[0],r[0],ED_I);
  ed_mul(chk,r[0],r[0]); ed_mul(chk,chk,den); if(!ed_same(chk,num)) return 0;
  if(ed_odd(r[0])==(p[31]>>7)) ed_sub(r[0],ED_0,r[0]);
  ed_mul(r[3],r[0],r[1]); return 1;
}
static void ed_mod_l(unsigned char r[32], const unsigned char h[64]){   /* a 512-bit number mod the group's order */
  long long x[64], carry; int i, j;
  for(i=0;i<64;i++) x[i]=h[i];
  for(i=63;i>=32;i--){ carry=0;
    for(j=i-32;j<i-12;j++){ x[j]+=carry-16*x[i]*ED_L[j-(i-32)]; carry=(x[j]+128)>>8; x[j]-=carry*256; }
    x[j]+=carry; x[i]=0; }
  carry=0;
  for(j=0;j<32;j++){ x[j]+=carry-(x[31]>>4)*ED_L[j]; carry=x[j]>>8; x[j]&=255; }
  for(j=0;j<32;j++) x[j]-=carry*ED_L[j];
  for(i=0;i<32;i++){ x[i+1]+=x[i]>>8; r[i]=(unsigned char)(x[i]&255); }
}

/* 1 when sig is pk's signature over exactly these n bytes */
static int ed25519_verify(const unsigned char sig[64], const void* msg, size_t n, const unsigned char pk[32]){
  unsigned char d[64], h[32], r[32]; ed_gf p[4], q[4]; ed_sha512 s; int i;
  for(i=31;i>=0;i--) if(sig[32+i]!=ED_L[i]) break;   /* S < L: one signature has one form */
  if(i<0 || sig[32+i]>ED_L[i]) return 0;
  if(!ed_unpack_neg(q,pk)) return 0;
  ed_sha_init(&s); ed_sha_add(&s,sig,32); ed_sha_add(&s,pk,32); ed_sha_add(&s,msg,n); ed_sha_end(&s,d); ed_mod_l(h,d);
  ed_pmul(p,q,h);                                     /* R must be S*B - h*A */
  ed_set(q[0],ED_X); ed_set(q[1],ED_Y); ed_set(q[2],ED_1); ed_mul(q[3],ED_X,ED_Y);
  { ed_gf b[4]; ed_pmul(b,q,sig+32); ed_padd(p,b); }
  ed_ppack(r,p); return !memcmp(r,sig,32);
}
