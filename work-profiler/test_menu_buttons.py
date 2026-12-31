# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Confirm / back swap in menus (menu_buttons=swap): the production code of runtime/main.c with made-up game memory. A and B
change places in every menu, in conversations, on Boss Rush's screens (#12), and never in play. No game files.
Run: python -B work-profiler/test_menu_buttons.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
s = (ROOT / 'runtime/main.c').read_text(encoding='utf-8')
def part(first, last):
    i = s.index(first)
    return s[i:s.index(last, i)]
code = part('static const char* game_mode(void){', '\n/* The game\'s GUI root') + part('\nint g_opt_menu_swap;', '\n/* a save has been loaded')
harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef unsigned char u8; typedef unsigned u32; typedef unsigned long long u64;
#define LOG(...) ((void)0)
/* guest memory in two pieces: everything the test makes up, and the page of the Boss Rush global */
static u8 lo[0x9D00000-0x9A00000+0x100000], rush[4096]; static u64 rush_global;
static u8* gp(u64 a){ static u8 none[0x3000];
  if(a==0x7A6C1570ull) return (u8*)&rush_global;
  if(a>=0x1000 && a<0x1000+sizeof rush) return rush+(a-0x1000);
  if(a>=0x9A00000 && a<0x9A00000+sizeof lo) return lo+(a-0x9A00000);
  return none; }
#define GP(a) gp(a)
static int guest_readable(u64 a, u64 n){ (void)n; return a>=0x1000 && a<(1ull<<40); }
int g_menu_swap_now; int photo_active(void){ return 0; }
''' + code + r'''
static int fails, ncase;
static void w8(u64 a, u64 v){ memcpy(GP(a),&v,8); }
#define OBJ 0x9D00000ull
#define MODE 0x9D10000ull
#define TEXT 0x9D11000ull
#define REF 0x9D12000ull
#define DLG 0x9D13000ull
#define STATE 0x1800ull
static void mode(const char* m){ memset(GP(TEXT),0,32); strcpy((char*)GP(TEXT),m); }
static void state(int n){ memcpy(GP(STATE+0x10),&n,4); }
static void expect(const char* what, int swapped){ ncase++;
  swr_menu_buttons(0);   /* nothing held: the menu check runs */
  u64 a=swr_menu_buttons(1|0x40), b=swr_menu_buttons(2), both=swr_menu_buttons(3);
  if(a!=(swapped? 0x42u : 0x41u) || b!=(swapped? 1u : 2u) || both!=3 || (g_opt_menu_swap && g_menu_swap_now)!=swapped){
    printf("FAIL %s: A gives %llx, B gives %llx, prompts %d\n",what,a,b,g_menu_swap_now); fails++; }
  swr_menu_buttons(0); }
int main(void){
  g_opt_menu_swap=1; expect("before the game has its manager",1);
  w8(0x9CBF088,0x9CBF100); w8(0x9CBF100,OBJ); w8(OBJ+1176,MODE); w8(MODE+8,TEXT); mode("MAINMENU");
  expect("title, nothing loaded",1);
  mode("INGAME"); expect("the first loading screen",1);
  w8(OBJ+0x220,OBJ); expect("play",0);
  *GP(OBJ+0x231c)=1; expect("pause menu, map, Game Over",1); *GP(OBJ+0x231c)=0; expect("play again",0);
  w8(OBJ+0x2260,REF); w8(REF+0x10,DLG); w8(DLG,0x9A9EF28); expect("conversation closed",0);
  *GP(DLG+0xb4)=1; expect("conversation open",1); *GP(DLG+0xb4)=0; expect("conversation over",0);
  mode("CREDITS"); expect("credits with the finished scenario still there",1);
  mode("REWARDS"); expect("clear screens",1);
  mode("MAINMENU"); expect("title after the credits",1);
  mode("BOSSRUSHREWARDS"); expect("Boss Rush results",1);
  mode(""); expect("no mode known",0);
  /* Boss Rush: the last fight's scenario is still there from the second run on */
  mode("INGAME"); rush_global=0x1000; rush[0xb8]=1; w8(0x1018,STATE);
  state(3); expect("Boss Rush: Start / Quit before a fight",1);
  state(2); expect("Boss Rush: the fight",0);
  state(1); expect("Boss Rush: leaving",0);
  state(3); rush[0xb8]=0; expect("no run going",0); rush[0xb8]=1;
  w8(0x1018,0); expect("no state yet",0); rush_global=0; expect("outside Boss Rush",0);
  /* a press keeps its meaning until A and B are both up */
  swr_menu_buttons(0); swr_menu_buttons(1); *GP(OBJ+0x231c)=1; ncase++;
  if(swr_menu_buttons(1)!=1){ printf("FAIL A turned into B while held\n"); fails++; }
  swr_menu_buttons(0); ncase++; if(swr_menu_buttons(1)!=2){ printf("FAIL no swap after letting go\n"); fails++; }
  *GP(OBJ+0x231c)=0; ncase++; if(swr_menu_buttons(1)!=2){ printf("FAIL the confirm press changed as the menu closed\n"); fails++; }
  *GP(OBJ+0x231c)=1; g_opt_menu_swap=0; expect("setting off, in a menu",0);
  if(fails) return 1;
  printf("Confirm / back in menus: %d cases PASS\n",ncase); return 0; }
'''
with tempfile.TemporaryDirectory() as d:
    c = os.path.join(d, 't.c'); exe = os.path.join(d, 't.exe' if os.name == 'nt' else 't')
    open(c, 'w', encoding='utf-8').write(harness)
    subprocess.run([a.cc, '-O1', '-w', c, '-o', exe], check=True)
    raise SystemExit(subprocess.run([exe]).returncode)
