# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Skipping the ride animations (runtime/rideskip.c): the production file, with main.c's own hold-to-skip filter, in a small C
harness that plays rides the way the game does (states of the usable component, use and finish events, the main loop standing
still during the load). Every sequence must end by itself at its full length in game time, whether it is seen or not. No game files.
Run: python -B work-profiler/test_ride_skip.py --cc /path/to/gcc
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
main_c = (ROOT / 'runtime/main.c').read_bytes().decode('utf-8').replace('\r\n', '\n')
filt = re.search(r'^u64 skip_hold_filter\(u64 b\)\{.*?^\}\n', main_c, re.M | re.S).group()

harness = r'''
#define LS_FLAG 0x150000ull
#include "rideskip.c"
u8* g_mem; int g_verbose; void* g_code_mod; volatile int g_photo_on; static u64 clock_ns=5000000000ull;
static f32 (*volatile p_step)(f32); static void (*volatile p_tick)(u64); static char logs[65536];
void logf_(int l, const char* f, ...){ (void)l; char b[512]; va_list v; va_start(v,f); vsnprintf(b,sizeof b,f,v); va_end(v); printf("     %s",b); if(strlen(logs)+strlen(b)<sizeof logs) strcat(logs,b); }
u64 plat_ns(void){ return clock_ns; } u64 swr_unfrozen_ns(void){ return clock_ns; }
void* plat_dl_sym(void* h, const char* n){ (void)h; return !strcmp(n,"swr_step_cb")? (void*)&p_step : !strcmp(n,"swr_ride_tick")? (void*)&p_tick : NULL; }
/* main.c's filter and what it needs */
int g_opt_skip_cut; volatile int g_skip_prompt; volatile float g_skip_hold;
static int cutscene_skippable_now(void){ return 0; } static int dialog_skippable_now(void){ return 0; } static void skip_trace(u64 b, int c){ (void)b;(void)c; }
static void env_switch(const char* n, int o){ (void)n;(void)o; } static u64 dialog_seq(void){ return 0; }
FILTER
static int fails; static void ok(int c, const char* w){ printf("%s %s\n",c?"ok  ":"FAIL",w); if(!c) fails++; }
#define W4(a,v) gw32(a,(u32)(v))
#define W8(a,v) do{ u64 v_=(v); memcpy(GP(a),&v_,8); }while(0)
static void str(u64 at, u64 s, const char* t){ W8(at,s); W8(s+16,s+0x100); W4(s+24,strlen(t)); strcpy((char*)GP(s+0x100),t); }
/* where a ride leads */
static void to(u64 c, const char* scen, const char* plat){ int o= gr64(c)==0x9A96590ull || gr64(c)==0x9A95780ull? 1376 : 1368; str(c+o,c+0xC000,scen); str(c+o+8,c+0xD000,plat); }
enum { C1=0x100000, C2=0x110000, C3=0x120000, ACT=0x130000, CUT=0x140000, PLAYER=0x141000, TR=0x160000, T2=0x170000, BB=0x180000, SEC=0x182000, MAN=0x183000 };
static void comp(u64 c, u64 vt, const char* name){ W8(c,vt); W8(c+48,c+0x8000); W8(c+0x8000+48,c+0x9000); W8(c+0x9000+16,c+0xA000); W4(c+0x9000+24,strlen(name)); strcpy((char*)GP(c+0xA000),name); W8(c+272,c+0xB000); W4(c+0xB000+16,1); to(c,"s030_baselab","some_platform"); }
/* the game's blackboard with the played cutscenes, as F_919D6E0 walks it. how: 0 the count in place, 1 elsewhere */
static void bb(const char* file, u32 count, int how, int x){ W8(0x9CBF088ull,BB+0x4000); W8(BB+0x4000,BB+0x5000); u64 b=BB+0x5000; W8(b+2744,BB+0x100); W8(b+2752,BB+0x200); W4(b+2760,2); GP(b+9282)[0]=x;
  W8(BB+0x200,0x1234000); W8(BB+0x208,BB+0x300); W8(BB+0x100,0); W8(BB+0x108,SEC); W8(MAN+2840,BB+0x300);
  W8(SEC+32,SEC+0x100); W8(SEC+40,SEC+0x200); W4(SEC+48,file? 2 : 0); str(SEC+0x200,SEC+0x300,"CutScenePlayed[cutscenes/0033x/0033x.bmscu]"); if(!file) return; str(SEC+0x208,SEC+0x600,file);
  u64 e=SEC+0x100+24; W8(e+8,SEC+0x900); W8(SEC+0x900+24,4); W4(e+20,how); if(how){ W8(e,SEC+0xA00); W4(SEC+0xA00,count); } else W4(e,count); }
#define ST(c,s) W4((c)+0xB000+16,s)
static double game; static f32 fps=144; static u64 pad, sent; static int blacks, seen, prompts, mixed; static float cov, covmax_step; static int lie; static f32 fast_seen; static f32 maxstep; static int paused;
/* one picture of the main loop: input, step, the usables update */
static f32 pic(u64 c){ clock_ns+=(u64)(1e9f/fps); sent=skip_hold_filter(pad); f32 dt=1.0f/fps; if(p_step) dt=p_step(dt); if(paused) dt=0; else if(p_tick) p_tick(c);
  { float c=ride_picture(); if(lie!=2) ride_shown(c>=1 && !lie); if(c>=1) blacks++; else { seen++; if(c>0) mixed++; if(dt>fast_seen) fast_seen=dt; } float d=c>cov? c-cov : cov-c; if(d>covmax_step) covmax_step=d; cov=c; } if(g_skip_prompt) prompts++; if(dt>maxstep) maxstep=dt; game+=dt; return dt; }
/* a state that lasts len seconds of game time; press: seconds after its start at which - goes down for 0.9 s */
static double run(u64 c, int st, double len, double press){ double t=0; u64 t0=clock_ns; ST(c,st);
  for(int n=0;t<len && n<200000;n++){ double r=(double)(clock_ns-t0)*1e-9; pad= press>=0 && r>=press && r<press+0.9? 1ull<<11 : 0; t+=pic(c); } pad=0; return t; }
static double walk, walkp=-1; typedef struct { double walk, board, arrive, real_b, real_a; int black_b, seen_b, black_a, seen_a, black_load, first; } Ride; static int late_flag;
static Ride ride(u64 from, u64 to, double pb, double pa, int fin){ Ride r; u64 t=clock_ns; memset(&r,0,sizeof r); maxstep=0; fast_seen=0; mixed=0; logs[0]=0;
  blacks=seen=0; if(walk>0) r.walk=run(from,4,walk,walkp); if(p_step) ride_event(2,from); r.board=run(from,5,6.5,pb); if(fin && p_step) ride_event(3,from); r.real_b=(double)(clock_ns-t)*1e-9; r.black_b=blacks; r.seen_b=seen;
  /* the load: the main loop stands, another thread draws; the flag is up from its first picture to its fade-out. Then the main loop
     ends its round with a picture of the new area, before its next step */
  int bl=0; ride_picture(); int early=g_pic>=1; GP(LS_FLAG)[0]=1; clock_ns+=10000000ull; if(g_skip && ride_picture()<1) early=0; for(int i=0;i<20;i++){ clock_ns+=100000000ull; ride_picture(); if(lie!=2) ride_shown(g_pic>=1); if(g_pic>0) bl++; } r.black_load=bl;
  GP(LS_FLAG)[0]=0; clock_ns+=400000000ull; r.first=1; for(int i=0;i<3;i++){ clock_ns+=30000000ull; float c=ride_picture(); if(lie!=2) ride_shown(c>=1 && !lie); if(c<1) r.first=0; } if(!early) r.first=0;
  blacks=seen=0; W8(from+272,0); ST(to,6); t=clock_ns; r.arrive=run(to,6,3.0,pa); ST(to,7); r.arrive+=run(to,7,4.4,pa>3? pa-3 : -1); if(p_step) ride_event(3,to); r.real_a=(double)(clock_ns-t)*1e-9; r.black_a=blacks; r.seen_a=seen;
  for(int i=0;i<40+(int)fps/2;i++) pic(to); ST(to,1); W8(from+272,from+0xB000); ST(from,1); return r; }
static int len_ok(double v, double w){ return v>=w-0.001 && v<w+0.11*2; }
static int has(const char* s){ return strstr(logs,s)!=NULL; }
int main(void){ g_mem=calloc(1,0x9E00000); Ride r;
  comp(C1,0x9A96590ull,"elevator_sanctuary_000"); comp(C2,0x9A96590ull,"elevator_baselab_000"); comp(C3,0x9A96590ull,"elevator_with_cutscene_aqua_000");
  rideskip_poll(); g_code_mod=(void*)1; rideskip_poll(); ok(!p_step && !p_tick,"off: the game patches' pointers stay NULL"); g_opt_skip_rides=1; rideskip_poll(); ok(p_step && p_tick,"on, live: they are set"); g_trace=1;
  ride_event(2,C1); ok(g_ph==NONE && has("not offered"),"a renderer that never asks for the black picture: no skip is offered"); logs[0]=0; ride_picture();
  puts("-- no button"); prompts=0; r=ride(C1,C2,-1,-1,1);
  ok(len_ok(r.board,6.5) && len_ok(r.arrive,7.4) && r.black_b+r.black_a==0 && maxstep<0.01f,"nothing pressed: the ride as always, no black picture, normal steps"); ok(prompts>1500,"the prompt shows during both parts"); ok(!g_skip_prompt && !ride_hidden(),"and is gone afterwards");
  puts("-- held while boarding"); r=ride(C1,C2,0.2,-1,1); printf("     real: boarding %.2f s, arrival %.2f s\n",r.real_b,r.real_a);
  ok(len_ok(r.board,6.5) && len_ok(r.arrive,7.4),"both sequences still run their full length for the game"); ok(maxstep<=0.1001f,"no step is longer than the game's own limit");
  ok(r.real_b<1.6 && r.real_a<0.7,"in a fraction of the time"); ok(r.seen_a==0,"nothing of the arrival is seen"); ok(r.first,"nor the picture the game draws after the load, before its next step"); ok(has("boarding: ") && has("arrival: ") && has("20 pictures shown") && !has("FAILED") && g_pics[0]>40 && g_pics[1]>70 && g_bright[0]+g_bright[1]==0,"the log counts both parts, none not black"); ok(fast_seen<0.01f,"no picture that shows anything moves faster than the game"); ok(mixed>40 && covmax_step<0.07f,"it fades out and in, without a jump"); ok(r.black_load==0,"the loading screen is seen"); ok(has("boarding skipped") && has("arrival skipped") && has("boarding and arrival skipped, control "),"logged"); ok(!ride_black() && !ride_hidden() && g_ph==NONE,"all back to normal");
  puts("-- the log as players get it"); g_trace=0; r=ride(C1,C2,0.2,-1,1); { int n=0; for(char* p=logs;(p=strstr(p,"skip rides"));p++) n++; ok(n==1 && has("boarding and arrival skipped, control "),"one line for a skipped ride"); } r=ride(C1,C2,-1,-1,1); ok(!logs[0],"none for one that is not skipped"); lie=1; r=ride(C1,C2,0.2,-1,1); ok(has("FAILED, it was seen"),"a failure is always told"); lie=0; g_trace=1;
  puts("-- held at the arrival only"); r=ride(C1,C2,-1,1.0,1); ok(len_ok(r.board,6.5) && r.black_b==0 && len_ok(r.arrive,7.4) && r.real_a<2.8 && has("boarding played") && has("arrival skipped") && has("arrival: ") && !has("boarding: 5") && !has("FAILED") && g_pics[1]>50 && fast_seen<0.01f && mixed>40,"only the arrival is skipped, revealed the same way");
  puts("-- the button at the last moment"); covmax_step=0; r=ride(C1,C2,-1,3.0+4.4-0.75,1); ok(has("arrival skipped") && covmax_step<0.07f && !ride_black() && g_ph==NONE,"the fade-out ends before the fade-in begins");
  puts("-- a renderer that draws nothing black, or tells nothing"); lie=1; r=ride(C1,C2,0.2,-1,1); ok(has("FAILED, it was seen") && g_bright[0]>40 && g_bright[1]>70,"not black: a failure, for each part"); lie=2; r=ride(C1,C2,0.2,-1,1); ok(has("FAILED, the renderer counted none") && has("FAILED, it was not seen"),"0 pictures: a failure too"); lie=0;
  puts("-- a train: Samus walks to the car before the use event"); comp(TR,0x9A986F0ull,"wagontrain_forest_000"); comp(T2,0x9A986F0ull,"wagontrain_shipyard_000");
  { ST(TR,3); logs[0]=0; for(int i=0;i<300;i++) pic(TR); ok(g_ph==NONE && !g_skip_prompt && !logs[0],"no prompt while the question is open"); ST(TR,1); ride_event(1,TR); for(int i=0;i<20;i++) pic(TR); ok(g_ph==NONE && !logs[0],"nor when it is declined");
    ST(TR,4); pic(TR); pic(TR); ok(g_skip_prompt==4 && has("boarding starts"),"accepted: the prompt shows with the first picture"); ST(TR,1); g_ph=NONE; g_early=0; g_no=0; pic(TR);
    walk=4.5; walkp=0.2; r=ride(TR,T2,-1,-1,1); printf("     real: walk and boarding %.2f s, arrival %.2f s\n",r.real_b,r.real_a);
    ok(len_ok(r.walk,4.5) && len_ok(r.board,6.5) && len_ok(r.arrive,7.4) && maxstep<=0.1001f,"pressed during the walk: all parts run their full length for the game"); ok(r.real_b<2.1 && r.first && r.seen_a==0 && fast_seen<0.01f && !has("FAILED") && g_pics[0]>90 && has("boarding skipped") && has("arrival skipped") && r.black_load==0,"one skip covers the walk, the boarding and the arrival, nothing sped up is seen"); char* p=strstr(logs,"boarding starts"); ok(p && !strstr(p+5,"boarding starts"),"it is one ride"); ok(!ride_hidden() && g_ph==NONE,"all back to normal");
    walkp=-1; r=ride(TR,T2,0.2,-1,1); ok(len_ok(r.walk,4.5) && len_ok(r.board,6.5) && r.seen_a==0 && !has("FAILED"),"pressed after the walk: as before"); walkp=4.0; r=ride(TR,T2,-1,-1,1); walkp=-1; ok(len_ok(r.board,6.5),"let go as the use event comes: no harm"); prompts=0; r=ride(TR,T2,-1,-1,1); ok(r.black_b+r.black_a==0 && maxstep<0.01f && prompts>2300,"nothing pressed: as always, the prompt shows all the time");
    logs[0]=0; ST(TR,4); pad=1ull<<11; for(int i=0;i<125;i++) pic(TR); pad=0; ok(ride_hidden(),"hidden"); ride_event(1,TR); ST(TR,1); for(int i=0;i<60;i++) pic(TR); ok(!ride_hidden() && ride_picture()==0 && g_ph==NONE && has("called off"),"a walk that is called off is shown again");
    logs[0]=0; ST(TR,4); pad=1ull<<11; for(int i=0;i<125;i++) pic(TR); pad=0; paused=1; for(int i=0;i<100;i++) pic(TR); paused=0; for(int i=0;i<60;i++) pic(TR); ok(!ride_hidden() && !g_skip_prompt && has("stands still"),"given up in a pause: not offered again in that walk"); ride_event(2,TR); ST(TR,5); pic(TR); ok(g_ph==NONE,"nor at its use"); ST(TR,1); pic(TR);
    walkp=0.2; r=ride(TR,T2,-1,-1,1); ok(!has("FAILED") && r.seen_a==0,"but the next ride is"); g_opt_skip_rides=2; walkp=-1; r=ride(TR,T2,-1,-1,1); ok(r.real_b<1.3 && r.seen_a==0,"by itself, from the walk on"); g_opt_skip_rides=1;
    #define P42 "CutScenePlayed[cutscenes/0042professorxpresentation/0042professorxpresentation.bmscu]"
    puts("-- story trains"); W8(0x9CBF0F0ull,MAN+0x800); W8(MAN+0x800,MAN); u64 GQ=T2; comp(TR,0x9A986F0ull,"wagontrain_forest_000"); comp(GQ,0x9A98AB0ull,"wagontrain_quarantine_with_cutscene_000"); to(TR,"s050_forest","wagontrain_quarantine_000_platform"); to(GQ,"s060_quarantine","wagontrain_forest_000_platform");
    walkp=0.2; prompts=0; bb(NULL,0,0,1); r=ride(TR,GQ,0.2,-1,1); ok(!prompts && r.black_b+r.black_a==0 && has("is still to come") && !strstr(strstr(logs,"still to come")+5,"still to come"),"to the car with a cutscene, not played yet: refused from the first moment, once, no black");
    bb(P42,0,0,1); r=ride(TR,GQ,0.2,-1,1); ok(has("is still to come"),"a count of 0: the same"); bb("CutScenePlayed[cutscenes/0042professorxpresentation/0042professorxpresentation.bmscX]",1,0,1); r=ride(TR,GQ,0.2,-1,1); ok(has("is still to come"),"another name: the same");
    for(int how=0;how<2;how++){ bb(P42,1,how,1); r=ride(TR,GQ,-1,-1,1); ok(has("boarding skipped") && has("arrival skipped") && !has("FAILED") && !has("no arrival") && r.seen_a==0 && len_ok(r.arrive,7.4),how? "the count kept elsewhere: the same" : "played: offered, and the arrival at that car is recognised"); }
    bb(NULL,0,0,0); r=ride(TR,GQ,-1,-1,1); ok(has("arrival skipped") && !has("FAILED"),"the X are not out yet, so none will play: offered"); bb(NULL,0,0,1); r=ride(GQ,TR,-1,-1,1); ok(has("boarding skipped") && has("arrival skipped") && !has("FAILED"),"away from that car: offered, no cutscene there"); g_opt_skip_rides=1;
    walkp=-1; bb(P42,1,0,1); r=ride(TR,GQ,-1,0.5,1); ok(has("boarding played") && has("arrival skipped") && !has("FAILED"),"only the arrival there"); u64 sv=gr64(0x9CBF088ull); W8(0x9CBF088ull,0); r=ride(TR,GQ,0.2,-1,1); ok(has("can't be read") && r.black_b==0,"the list can't be read: refused"); W8(0x9CBF088ull,sv);
    comp(TR,0x9A98E70ull,"wagontrain_with_portal_aqua_001"); comp(GQ,0x9A98E70ull,"wagontrain_with_portal_baselab_001"); walkp=0.2; r=ride(TR,GQ,-1,-1,1); ok(has("boarding skipped") && has("arrival skipped") && !has("FAILED"),"the trains through a portal: offered"); walk=0; walkp=-1; }
  puts("-- 30 and 60 pictures a second"); fps=60; r=ride(C1,C2,0.2,-1,1); ok(len_ok(r.arrive,7.4) && r.real_a<1.5,"60"); fps=30; r=ride(C1,C2,0.2,-1,1); ok(len_ok(r.arrive,7.4) && r.real_a<3.0,"30"); fps=5; r=ride(C1,C2,-1,-1,1); ok(maxstep>0.19f,"a longer own step is left alone"); fps=144;
  puts("-- a short press"); { ride_event(2,C1); ST(C1,5); int minus=0; for(int i=0;i<200;i++){ pad= i>10 && i<30? 1ull<<11 : 0; pic(C1); if(sent&(1ull<<11)) minus=1; } ok(!g_skip && minus,"a tap of - does not skip and reaches the game"); ride_event(3,C1); g_ph=NONE; }
  puts("-- buttons and sound"); { ride_event(2,C1); ST(C1,5); pad=1ull<<11; for(int i=0;i<125;i++) pic(C1); ok(ride_hidden(),"hidden"); pad=(1ull<<11)|(1ull<<10)|1; pic(C1); ok(sent==0,"no button reaches the game while hidden"); float v=1; for(int i=0;i<12;i++) v=ride_volume(); ok(v==0,"silent");
    pad=0; paused=1; for(int i=0;i<200;i++) pic(C1); paused=0; ok(!ride_hidden() && ride_picture()==0 && has("stands still"),"a ride that stands still (pause) is shown again"); for(int i=0;i<200;i++) v=ride_volume(); ok(v==1,"the sound is back"); g_ph=NONE; }
  puts("-- a pause while seen"); { ride_event(2,C1); ST(C1,5); for(int i=0;i<20;i++) pic(C1); paused=1; for(int i=0;i<60;i++) pic(C1); ok(!g_skip_prompt,"no prompt in a pause"); pad=1ull<<11; int m=0; for(int i=0;i<150;i++){ pic(C1); if(sent&pad) m=1; } pad=0; ok(!g_skip && m,"and - is the pause menu's"); pic(C1); paused=0; for(int i=0;i<5;i++) pic(C1); ok(g_ph==BOARDING && g_skip_prompt==4,"the ride goes on, the prompt is back"); ride_event(3,C1); g_ph=NONE; }
  puts("-- - kept down over the reveal"); { ride_event(2,C1); ST(C1,5); ride_event(3,C1); g_ph=ARRIVING; g_arr=clock_ns; g_comp=C1; ST(C1,6); pad=1ull<<11; int m=0; for(int i=0;i<200;i++){ pic(C1); if(sent&pad) m=1; } ride_event(3,C1); for(int i=0;i<100;i++){ pic(C1); if(sent&pad) m=1; } ok(!ride_hidden() && g_ph==NONE && !m,"the game does not get it: no map opens"); pad=0; for(int i=0;i<5;i++) pic(C1); pad=1ull<<11; pic(C1); ok(sent==pad,"the next press is the game's again"); pad=0; pic(C1); }
  puts("-- a load that leads nowhere"); { logs[0]=0; ride_event(2,C1); ST(C1,5); pad=1ull<<11; for(int i=0;i<125;i++) pic(C1); pad=0; ride_event(3,C1); ST(C1,1); for(int i=0;i<400;i++) pic(C2); ok(ride_picture()==0 && g_ph==NONE && has("no arrival"),"the picture is not left black"); ST(C2,1); }
  puts("-- a cutscene"); { logs[0]=0; ride_event(2,C1); ST(C1,5); pad=1ull<<11; for(int i=0;i<125;i++) pic(C1); pad=0; W8(0x9CBF0F0ull,CUT); W8(CUT,CUT+0x100); W8(CUT+0x100+88,PLAYER); W4(PLAYER+1200,2); pic(C1); pic(C1); ok(!ride_black() && has("a cutscene starts"),"stops the skip at once"); ok(!ride_skippable_now(),"no prompt");
    ride_event(2,C2); ok(g_ph==NONE,"a ride that starts in one is not offered"); W4(PLAYER+1200,0); }
  puts("-- photo mode, a cutscene on the music's clock: the main loop doesn't call the step"); for(int k=0;k<2;k++){ logs[0]=0; W4(PLAYER+1200,0); ride_event(2,C1); ST(C1,5); pad=1ull<<11; for(int i=0;i<125;i++) pic(C1); pad=0; ok(ride_hidden() && ride_picture()>=1,"hidden");
    if(k) W4(PLAYER+1200,2); else g_photo_on=1; clock_ns+=7000000; ok(ride_picture()==0 && !ride_hidden(),"the picture and the buttons are back at once"); clock_ns+=3000000000ull; ok(ride_picture()==0,"and stay"); ride_shown(0); W4(PLAYER+1200,0); g_photo_on=0; pic(C1);
    ok(ride_picture()==0 && !ride_hidden() && g_ph==NONE && has(k? "a cutscene starts" : "photo mode"),"after it the ride plays on, seen, without a flash of black"); ok(!has("FAILED"),"its pictures are not counted as seen by mistake"); }
  puts("-- the story elevator"); W8(0x9CBF0F0ull,MAN+0x800); W8(MAN+88,PLAYER); to(C1,"s010_cave","elevator_aqua_000_platform"); bb(NULL,0,0,0); r=ride(C1,C3,0.2,0.2,1); ok(r.black_b+r.black_a==0 && len_ok(r.arrive,7.4) && has("0007beginningofcooldown is still to come"),"to it, the cutscene still to come: not offered, nor its arrival");
  bb("CutScenePlayed[cutscenes/0007beginningofcooldown/0007beginningofcooldown.bmscu]",2,0,0); r=ride(C1,C3,0.2,-1,1); ok(has("boarding skipped") && has("arrival skipped") && !has("FAILED"),"played: offered"); r=ride(C3,C1,0.2,-1,1); ok(has("arrival skipped") && !has("FAILED"),"away from it: offered");
  to(C1,"s050_forest","elevator_aqua_000_platform"); bb(NULL,0,0,0); r=ride(C1,C2,0.2,-1,1); ok(has("arrival skipped"),"a platform of that name in another area: an ordinary ride"); to(C1,"s030_baselab","p");
  comp(C3,0x9A97310ull,"savestation_000"); logs[0]=0; ride_event(2,C3); ok(g_ph==NONE && !logs[0],"a save station: no word"); comp(C3,0x9A961D0ull,"commander_elevator"); ride_event(2,C3); ok(g_ph==NONE && has("the last boss"),"the elevator to the last boss: not offered, the log says why"); logs[0]=0; comp(C3,0x9A90000ull,"wagontrain_x_000"); ride_event(2,C3); ok(g_ph==NONE && has("no known kind"),"an unknown kind: the same"); logs[0]=0; W8(C1+1384,0); ride_event(2,C1); ok(g_ph==NONE && has("where it leads can't be read"),"an unknown destination: the same"); to(C1,"s030_baselab","p");
  puts("-- a load without a finish event"); r=ride(C1,C2,0.2,-1,0); ok(len_ok(r.arrive,7.4) && r.seen_a==0 && r.first && !has("FAILED") && has("boarding skipped") && has("arrival skipped"),"the arrival is still found and skipped");
  puts("-- by itself"); g_opt_skip_rides=2; r=ride(C1,C2,-1,-1,1); ok(r.real_b<0.6 && r.seen_a==0 && len_ok(r.arrive,7.4),"no button needed"); g_opt_skip_rides=1;
  puts("-- switched off in the middle"); { ride_event(2,C1); ST(C1,5); pad=1ull<<11; for(int i=0;i<110;i++) pic(C1); g_opt_skip_rides=0; pic(C1); pic(C1); pad=0; ok(!ride_black() && g_ph==NONE,"shown again"); r=ride(C1,C2,0.2,-1,1); ok(r.black_b+r.black_a==0 && maxstep<0.01f && !has("skip rides"),"then the ride as always"); }
  printf("%s\n",fails? "FAILED" : "all passed"); return fails!=0; }
'''.replace('FILTER', filt)

with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as t:
    src = Path(t) / 'harness.c'
    src.write_text(harness)
    exe = Path(t) / ('t.exe' if os.name == 'nt' else 't')
    subprocess.run([a.cc, '-O2', '-w', '-D_GNU_SOURCE', '-I', str(ROOT / 'runtime'), str(src), '-o', str(exe)], check=True)
    sys.exit(subprocess.run([str(exe)]).returncode)
