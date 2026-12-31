# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Space on the keyboard (#172): it jumps in play and confirms in the game's menus, on both backends (backend_win32.c,
backend_linux.c keymap, main.c swr_kb_space), and the key prompts follow (prompts.c prompts_kb_now). The production code in a
small C harness; also that the default keys are the same everywhere. No game files.
Run: python -B work-profiler/test_space_key.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
rd = lambda p: (ROOT / 'runtime' / p).read_text(encoding='utf-8', errors='replace').replace('\r\n', '\n')
win, x11, main, prompts, fe = rd('backend_win32.c'), rd('backend_linux.c'), rd('main.c'), rd('prompts.c'), rd('dread_ui/fe.cpp')
defaults = {n: re.search(r'KB_DEF(?:AULT)?\[\]\s*=\s*"([^"]+)"', s).group(1) for n, s in (('win32', win), ('x11', x11), ('prompts', prompts), ('fe', fe))}
if len(set(defaults.values())) != 1: raise SystemExit('FAIL the default keys differ: %s' % defaults)
cut = lambda s, a0, b0: s[s.index(a0):s.index(b0, s.index(a0))]
kw = cut(win, 'static const char KB_DEFAULT[]', '\n/* mouse buttons in keyboard_map').replace('keymap(', 'keymap_win(').replace('KB_DEFAULT', 'KBD_W')
kx = cut(x11, 'static const char KB_DEFAULT[]', '\nstatic u64 keymap(KeySym').replace('KB_DEFAULT', 'KBD_X')
kp = cut(prompts, 'static const char KB_DEF[]', '\n/* the key that does console button btn') + '\n' + cut(prompts, 'void prompts_kb_now(', '\nstatic void tick_font')
sp = cut(main, '#define KB_SPACE', '\nu64 swr_menu_buttons(')
harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned long long u64; typedef unsigned long long WPARAM;
#define LOG(...) (void)0
char g_opt_kb_map[256]; int g_opt_menu_swap; static int menu, dialog, photo;
int swr_game_menu(void){ return menu; } static int swr_game_dialog(void){ return dialog; } int photo_active(void){ return photo; }
''' + sp + kw + kx + kp + r'''
static int fails, n;
#define CK(c,...) do{ n++; if(!(c)){ fails++; printf("FAIL " __VA_ARGS__); printf("\n"); } }while(0)
static u64 hit(int w, int vk){ swr_kb_space(0); u64 k= w? keymap_win(vk) : keymap_vk(vk); u64 r=swr_kb_space(k); swr_kb_space(0); return r; }
int main(void){
  for(int w=0;w<2;w++){
    g_opt_kb_map[0]=0; menu=dialog=photo=g_opt_menu_swap=0;
    CK(hit(w,32)==2,"%d play: Space = %llx, not B",w,hit(w,32)); CK(hit(w,'Z')==2,"%d play: Z",w); CK(hit(w,'X')==1,"%d play: X",w); CK(hit(w,'W')==1ull<<41,"%d W",w);
    for(int m=0;m<3;m++){ menu=m==0; dialog=m==1; photo=m==2;
      CK(hit(w,32)==1,"%d menu %d: Space = %llx, not A",w,m,hit(w,32)); CK(hit(w,'Z')==2,"%d menu %d: Z",w,m); CK(hit(w,'X')==1,"%d menu %d: X",w,m); }
    menu=1; g_opt_menu_swap=1; CK(hit(w,32)==2,"%d swap: Space stays B (swr_menu_buttons turns it)",w); g_opt_menu_swap=0;
    /* a press keeps its meaning until it is let go */
    menu=dialog=photo=0; u64 k=w? keymap_win(32) : keymap_vk(32);
    swr_kb_space(0); CK(swr_kb_space(k)==2,"%d hold: B",w); menu=1; CK(swr_kb_space(k)==2,"%d hold into a menu: still B",w); swr_kb_space(0);
    CK(swr_kb_space(k)==1,"%d hold: A",w); menu=0; CK(swr_kb_space(k)==1,"%d hold out of a menu: still A",w); swr_kb_space(0);
    CK(swr_kb_space(k|8)==(2|8),"%d with another key",w); swr_kb_space(0);
    /* the player's own maps */
    menu=1; strcpy(g_opt_kb_map,"88+32,90,67,86,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75");   /* the old default, saved with a change elsewhere */
    CK(hit(w,32)==1 && hit(w,'Z')==2,"%d old map, menu",w); menu=0; CK(hit(w,32)==1 && hit(w,'Z')==2,"%d old map, play",w);
    strcpy(g_opt_kb_map,"88,32,67,86,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75");   /* Space is Back's only key: it stays Back */
    menu=1; CK(hit(w,32)==2,"%d only key, menu",w); menu=0; CK(hit(w,32)==2,"%d only key, play",w);
    strcpy(g_opt_kb_map,"88,90,67,32,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75"); menu=1; CK(hit(w,32)==8,"%d Space = Y",w); }
  /* what the prompts show */
  int key[16]; g_opt_kb_map[0]=0; keymap_win(1); keymap_vk(1);
  menu=0; swr_kb_space(0); prompts_kb_now(key); CK(key[1]==32 && key[0]=='X',"prompts, play: B %d A %d",key[1],key[0]);
  menu=1; swr_kb_space(0); prompts_kb_now(key); CK(key[1]=='Z' && key[0]=='X',"prompts, menu: B %d A %d",key[1],key[0]);
  g_opt_menu_swap=1; swr_kb_space(0); prompts_kb_now(key); CK(key[1]==32,"prompts, swap: B %d",key[1]); g_opt_menu_swap=0;
  strcpy(g_opt_kb_map,"88,32,67,86,16,70,81,69,49,51,13,8,37,38,39,40,65,87,68,83,74,73,76,75"); keymap_win(1); swr_kb_space(0); prompts_kb_now(key); CK(key[1]==32,"prompts, only key: B %d",key[1]);
  if(fails) return 1;
  printf("Space key: %d cases PASS (jump in play, confirm in menus, own maps kept, prompts, both backends)\n",n); return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w', encoding='utf-8').write(harness.replace('extern char g_opt_kb_map[256];', '').replace('extern char g_opt_kb_map[];', ''))
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
