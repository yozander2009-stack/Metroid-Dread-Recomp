/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* Gyro aim (gyro.c): the backends hand it each SDL pad they poll, then let it aim after mouse free aim. */
#ifndef SWR_GYRO_H
#define SWR_GYRO_H
#include <stdint.h>
#include "sdl3.h"
#ifdef __cplusplus
extern "C" {
#endif
extern int g_opt_gyro_aim, g_opt_gyro_sens, g_opt_gyro_inv_x, g_opt_gyro_inv_y;   /* [Input] gyro_* (main.c) */
void gyro_pad_read(SdlPad* g);     /* in the pad poll: the pad's gyro (turned on the first time, while gyro_aim is set) */
void gyro_pad_closed(void* g);     /* before sdl3_close */
/* after mouse free aim: with free aim (bit 6, the game's L) held, the left stick follows the controller. blocked: the in-game menu or photo mode has the controls */
void gyro_apply(uint64_t* b, int32_t* lx, int32_t* ly, int blocked);
void gyro_reset(void);
#ifdef __cplusplus
}
#endif
#endif
