/* roomfade.c <-> the renderers: see roomfade.c */
#ifndef ROOMFADE_H
#define ROOMFADE_H
#define RF_MAXPT 16
#define RF_VECS 22                /* 6 + RF_MAXPT/2 * 2 */
typedef struct { float v[RF_VECS][4]; int rect[2][4]; } RoomFadeU;   /* v: the shader's u[]; rect: x y w h of the two strips, row 0 = the top */
int roomfade_on(void);
int roomfade_eval(const float* cam, unsigned w, unsigned h, RoomFadeU* u);
#endif
