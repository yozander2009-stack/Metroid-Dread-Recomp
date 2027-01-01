/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
/* HD rumble through RenHDrum (rumble_ren.c). Everything here does nothing in a build without it. */
#ifndef SWR_RUMBLE_REN_H
#define SWR_RUMBLE_REN_H
#include "sdl3.h"
int  rumble_ren_start(void);      /* the input poll, once SDL's controllers run; starts the thread once */
int  rumble_ren_ready(void);      /* 0 = still loading, 1 = RenHDrum plays, -1 = it doesn't (rumble_hd.c plays instead) */
void rumble_ren_pads(SdlPad* const* g, int n, int one);   /* the input poll: the open pads, and which one plays (-1 = all) */
int  rumble_ren_closing(SdlPad* g);   /* before SDL_CloseGamepad: takes the pad from RenHDrum; 0 = still in use, a later rumble_ren_pads closes it */
int  rumble_ren_owns(unsigned vid, unsigned pid);   /* 1 = RenHDrum plays this model (DualSense, Switch Pro): rumble_hd.c leaves it alone */
int  rumble_ren_covers(SdlPad* g);    /* 1 = RenHDrum plays this pad: no SDL rumble for it */
int  rumble_ren_xbox(void);           /* 1 = it plays an Xbox pad: no XInput rumble either */
void rumble_ren_stop(void);           /* a normal exit (not a crash): every pad silent and released */
#endif
