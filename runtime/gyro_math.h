/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* Gyro aim's arithmetic (gyro.c), on its own so tests can check it without SDL or the runtime.
   The controller works like a pointer, the same way mouse free aim does: turning it (yaw) moves an aim point left and
   right, tilting it (pitch) up and down. The point lives in a circle of radius 1; once it is a quarter of the way out
   the game's left stick is pushed fully that way, so Samus's 360-degree free aim points where the controller points
   (relative to where it was when free aim started). An aim starts at the circle's edge: gyro_point_begin. */
#ifndef SWR_GYRO_MATH_H
#define SWR_GYRO_MATH_H
#include <math.h>

#define GYRO_FULL_DEG   20.0f   /* controller rotation (degrees) from the centre to the circle's edge at 100% */
#define GYRO_AIM_MIN    0.25f   /* the point must be this far out before it aims (5 degrees at 100%) */
#define GYRO_STILL_DPS  1.0f    /* slower turns than this (degrees per second) count as none: sensor noise and drift */
#define GYRO_RAMP_DPS   3.0f    /* between STILL and RAMP the turn is let through gradually (no jump at the threshold) */

typedef struct { float vx, vy; } GyroPoint;

/* SDL's gyro (radians per second, right-hand rule, +X right +Y up +Z towards the player): values[0] around X = pitch,
   positive when the far end tilts up; values[1] around Y = yaw, positive when the controller turns left. */
static inline void gyro_point_step(GyroPoint* p, float pitch_rad, float yaw_rad, float dt, int sens_pct, int inv_x, int inv_y){
  if(!(dt>0.0f)) return;
  if(dt>0.05f) dt=0.05f;   /* a stalled poll does not turn into a jump */
  if(sens_pct<10) sens_pct=10;
  float yd=yaw_rad*57.2957795f, pd=pitch_rad*57.2957795f;
  float r=sqrtf(yd*yd+pd*pd);
  if(!(r>GYRO_STILL_DPS)) return;   /* also NaN */
  if(r<GYRO_RAMP_DPS){ float k=(r-GYRO_STILL_DPS)/(GYRO_RAMP_DPS-GYRO_STILL_DPS); yd*=k; pd*=k; }
  float full=GYRO_FULL_DEG*100.0f/(float)sens_pct;
  float dx=-yd*dt/full, dy=pd*dt/full;   /* turn left -> aim left; far end up -> aim up (stick y up = +) */
  if(inv_x) dx=-dx;
  if(inv_y) dy=-dy;
  p->vx+=dx; p->vy+=dy;
  float m=sqrtf(p->vx*p->vx+p->vy*p->vy);
  if(m>1.0f){ p->vx/=m; p->vy/=m; } }

static inline float gyro_point_mag(const GyroPoint* p){ return sqrtf(p->vx*p->vx+p->vy*p->vy); }

/* the start of an aim (#177), once the controller has turned GYRO_AIM_MIN away from where it was when free aim started: the
   point moves out to the circle's edge, so from the first moment turning glides the aim round, as it does after a push of the
   stick. Near the centre small turns carried it through the middle, and the aim jumped between left, right, up and down. The
   side: the way the controller turned, or, for a turn within 22.5 degrees of straight up or down, where Samus faces (face:
   -1 left, 1 right; 0 unknown, the point stays) */
static inline void gyro_point_begin(GyroPoint* p, int face){
  float side= fabsf(p->vx)>0.41421356f*fabsf(p->vy)? (p->vx<0.0f? -1.0f : 1.0f) : (float)face;
  if(side==0.0f) return;
  p->vx+=side;
  float m=gyro_point_mag(p);
  if(m>1.0f){ p->vx/=m; p->vy/=m; } }

/* the stick the game gets from the point: full tilt its way, or 0 (nothing) when it is still near the centre */
static inline int gyro_point_stick(const GyroPoint* p, int* sx, int* sy){
  float m=gyro_point_mag(p);
  if(m<GYRO_AIM_MIN) return 0;
  *sx=(int)lrintf(p->vx/m*32767.0f); *sy=(int)lrintf(p->vy/m*32767.0f);
  return 1; }

/* the left stick pushed past half while aiming takes over, and the point jumps to its direction so the gyro carries on
   from where the stick left the aim */
static inline int gyro_point_follow_stick(GyroPoint* p, int sx, int sy){
  float fx=(float)sx/32767.0f, fy=(float)sy/32767.0f, m=sqrtf(fx*fx+fy*fy);
  if(m<0.5f) return 0;
  p->vx=fx/m; p->vy=fy/m;
  return 1; }
#endif
