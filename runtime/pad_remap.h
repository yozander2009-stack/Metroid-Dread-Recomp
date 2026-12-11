/* SwitchRecomp - Copyright 2026 MZ Labs. Apache-2.0; see LICENSE.txt and NOTICE.txt. */
#ifndef SWR_PAD_REMAP_H
#define SWR_PAD_REMAP_H
#include <stdlib.h>
#include <string.h>
extern char g_opt_pad_map[128];
extern int g_opt_remap_in_menus; extern volatile int g_pad_menu_now;   /* main.c */
int swr_game_menu(void); void swr_pad_menu_map(const int map[16], int out[16]);
/* Physical Switch-position bits 0..15 -> guest bits. Empty/malformed = identity.
   Read once per poll, not per button. Never remap keyboard, replay or analog axes. */
static unsigned long long swr_pad_remap(unsigned long long buttons){
  static char previous[128]; static int map[16], ready, ident;
  if(!g_opt_pad_map[0]) return buttons;
  if(!ready || strcmp(previous,g_opt_pad_map)){
    const char*p=g_opt_pad_map;int ok=1;
    for(int i=0;i<16;i++){
      char*end;long n=strtol(p,&end,10);
      if(end==p || n< -1 || n>15 || (i<15? *end!=',' : *end!=0)){ok=0;break;}
      map[i]=(int)n;p=end+(i<15);
    }
    if(!ok)for(int i=0;i<16;i++)map[i]=i;
    ident=1;for(int i=0;i<16;i++)if(map[i]!=i)ident=0;
    memcpy(previous,g_opt_pad_map,sizeof previous);previous[127]=0;ready=1;
  }
  if(ident){ g_pad_menu_now=0; return buttons; }   /* every button sends itself (also in menus): nothing to do */
  /* #129: in the game's menus (remap_in_menus=0) the right and bottom buttons stay A and B. Checked only while no
     button is held, so a press never changes meaning halfway */
  if(!(buttons&65535ull)) g_pad_menu_now= !g_opt_remap_in_menus && swr_game_menu();
  const int* m=map; int mm[16];
  if(g_pad_menu_now){ swr_pad_menu_map(map,mm); m=mm; }
  unsigned long long out=buttons&~65535ull;
  for(int i=0;i<16;i++)if((buttons&(1ull<<i))&&m[i]>=0)out|=1ull<<m[i];
  return out;
}
#endif
