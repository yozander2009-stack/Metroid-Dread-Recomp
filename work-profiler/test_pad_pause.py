"""Pause on controller loss (freeze_on_pad_loss), Windows: the real input poll (backend_win32.c) with the real
swr_autofreeze_poll (main.c). A lost controller pauses, one missed read does not, the click that ends the pause stays out
of the game, and a player 1 choice higher than the number of controllers still pauses.
Uses the stand-ins of test_window_input.py. Run: python -B work-profiler/test_pad_pause.py [--cc gcc]"""
import argparse, os, re, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
if os.name != 'nt':
    print('Windows only'); raise SystemExit(0)
sd = (ROOT / 'runtime/sdl3.c').read_bytes().decode('utf-8').replace('\r\n', '\n'); i = sd.index("player 1's controller"); i = sd.rindex('/* ---', 0, i)
player1 = sd[i:sd.index('/* ---------------------------------------------------------------- test: virtual', i)]
h = re.search(r"harness = r'''(.*?)'''", (ROOT / 'work-profiler/test_window_input.py').read_text(encoding='utf-8'), re.S).group(1).replace('@PLAYER1@', player1)
m = (ROOT / 'runtime/main.c').read_text(encoding='utf-8')
code = m[m.index('int g_opt_fz_focus, g_opt_fz_pad;'):m.index('/* real time without the freezes')]
h, n = re.subn(r'int swr_autofreeze_poll\(int f, int p, int d, int h\)\{.*?\}', 'int swr_autofreeze_poll(int,int,int,int);', h); assert n == 1
h = re.sub(r'int swr_test_frames\(void\)\{.*?\}', '', h); h = re.sub(r'void swr_freeze_toggle\(const char\* s\)\{.*?\}', '', h)
h = h[:h.index('int main(void){')] + 'static volatile int g_freeze_req;\n' + code + r'''
static int x_miss; static DWORD WINAPI xinput(DWORD i, XST* s){ memset(s,0,sizeof *s); if(i) return 1167; if(x_miss){ x_miss--; return 1167; } return 0; }
static void run(int k){ while(k--){ ms(4); video_poll(); } }
static void again(void){ g_freeze_req=0; g_fz_auto=0; }
int main(void){ g_opt_mouse_aim=1; g_opt_ctrl_api=0; g_opt_fz_pad=1; sdl_ok=1; strcpy(g_opt_mouse_buttons,"y,l,r,-,-");
  plug(0,1,NULL); ms(1500); run(50); CHECK(!g_freeze_req,"a controller is there"); unplug(0); ms(1500); run(100); CHECK(g_freeze_req,"the controller is lost: not paused");
  msg(WM_LBUTTONDOWN,0,0); msg(WM_LBUTTONUP,0,0); int leak=0; for(int i=0;i<20;i++){ run(1); leak+= g_pad.buttons!=0; }
  CHECK(!g_freeze_req,"a click ends the pause"); CHECK(!leak,"the click that ends the pause reaches the game in %d polls",leak);
  msg(WM_LBUTTONDOWN,0,0); msg(WM_LBUTTONUP,0,0); for(int i=0;i<20;i++){ run(1); leak+= g_pad.buttons!=0; } CHECK(leak,"the next click does not reach the game");
  again(); g_opt_ctrl_index=2; plug(0,1,NULL); ms(1500); run(50); CHECK(g_pad.buttons,"player 1 = 2 with one controller: it does not play"); unplug(0); ms(1500); run(200); CHECK(g_freeze_req,"that controller is lost: not paused");
  again(); g_opt_ctrl_index=0; xget=(void*)xinput; ms(3000); run(50); x_miss=1; int fr=0; for(int i=0;i<300;i++){ run(1); fr+=g_freeze_req; } CHECK(!fr,"one missed XInput read: paused for %d ms",fr*4);
  if(fails) return 1; printf("Pause on controller loss: %d checks PASS\n",n); return 0; }
'''
with tempfile.TemporaryDirectory() as tmp:
    c = Path(tmp) / 'p.c'; exe = Path(tmp) / 'p.exe'; c.write_text(h, encoding='utf-8')
    env = dict(os.environ); env['PATH'] = str(Path(a.cc).parent) + os.pathsep + env['PATH']
    for k in [k for k in env if k.startswith('SWR_')]: del env[k]
    subprocess.run([a.cc, '-O1', '-w', '-fno-strict-aliasing', '-I', str(ROOT / 'runtime'), str(c), '-o', str(exe), '-lopengl32', '-lgdi32', '-luser32', '-lwinmm', '-static'], check=True, env=env)
    r = subprocess.run([str(exe)], capture_output=True, text=True, env=env); print(r.stdout.strip()); raise SystemExit(r.returncode)
