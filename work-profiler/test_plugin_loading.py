# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Code mods (runtime/plugin/plugin.c): the loader as it is, with small plugins built here, without the game.

Two plugins in one mod keep their own settings (settings-<file>.ini), start from the shared settings.ini and leave it
alone; a mod with one plugin uses settings.ini as before; a plugin that declines leaves no callback, hook, menu tab,
HUD keyboard or slot behind. A fan translation's plugin (runtime/lang_packs.h) loads last, and only with its language.
Run: python work-profiler/test_plugin_loading.py --cc gcc
"""
from pathlib import Path
import argparse
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
NT = os.name == 'nt'
EXT = '.dll' if NT else '.so'

HOST = r'''
#include "plugin/plugin.c"
#include <assert.h>
#ifndef _WIN32
#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#endif
u8* g_mem; char g_datadir[1024]; int g_opt_lang=1; static int code_; void* g_code_mod=&code_;
static int (*tab_[256])(CPU*); static const char* const names_[]={"a_two/one","b_declines/x","b_declines/y","c_one/x",0};
void* plat_dl_sym(void* h, const char* n){
  if(h==&code_) return !strcmp(n,"swr_hook_fn")? (void*)tab_ : !strcmp(n,"swr_hook_names")? (void*)names_ : NULL;
#ifdef _WIN32
  return (void*)GetProcAddress((HMODULE)h,n); }
void* plat_dl_open(const char* p){ return (void*)LoadLibraryA(p); }
int plat_is_dir(const char* p){ DWORD at=GetFileAttributesA(p); return at!=INVALID_FILE_ATTRIBUTES && (at&FILE_ATTRIBUTE_DIRECTORY); }
static WIN32_FIND_DATAA fd_;
int plat_dir_open(PDir* d, const char* p){ char q[1500]; snprintf(q,sizeof q,"%s/*",p); d->h=FindFirstFileA(q,&fd_); d->first=1; return d->h==INVALID_HANDLE_VALUE; }
int plat_dir_next(PDir* d){ if(!d->first && !FindNextFileA(d->h,&fd_)) return 0; d->first=0; snprintf(d->name,sizeof d->name,"%s",fd_.cFileName); d->is_dir=(fd_.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0; return 1; }
void plat_dir_close(PDir* d){ FindClose(d->h); }
#else
  return dlsym(h,n); }
void* plat_dl_open(const char* p){ return dlopen(p,RTLD_NOW|RTLD_LOCAL); }
int plat_is_dir(const char* p){ struct stat s; return !stat(p,&s) && S_ISDIR(s.st_mode); }
int plat_dir_open(PDir* d, const char* p){ d->h=opendir(p); return !d->h; }
int plat_dir_next(PDir* d){ struct dirent* e=readdir((DIR*)d->h); if(!e) return 0; snprintf(d->name,sizeof d->name,"%s",e->d_name); d->is_dir= e->d_type==DT_DIR; return 1; }
void plat_dir_close(PDir* d){ closedir((DIR*)d->h); }
#endif
void pm_init(PMutex* m){ (void)m; } void pm_lock(PMutex* m){ (void)m; } void pm_unlock(PMutex* m){ (void)m; }
void logf_(int l, const char* f, ...){ (void)l; va_list v; va_start(v,f); vprintf(f,v); va_end(v); }
const char* path_dir(int k){ (void)k; return "saves/"; }
int backend_window_focused(void){ return 1; } int ov_is_open(void){ return 0; } int ov_image_create(const unsigned char* r, int w, int h){ return 0; }
void ov_image_free(int i){} void ov_menu_open(const char* t, const char* p){} void ov_notice(const char* t, float s){ printf("notice: %s\n",t); }
int main(int argc, char** argv){
  snprintf(g_datadir,sizeof g_datadir,"%s",argv[1]); if(argc>3) g_opt_lang=atoi(argv[3]); plugins_load(); fflush(stdout);
  int want=atoi(argv[2]);
  assert(g_npl==want && g_nframe==want && g_ninput==want && g_nexit==want && g_ntab==want && g_nhud==want && g_nkey==want);
  for(int i=0;i<want;i++) assert(strcmp(g_tab_cb[i].title,"DECLINED"));
  assert(!plugin_hud_keyboard());                                  /* the declining plugin had taken it */
  assert(tab_[0] && !tab_[1] && !tab_[2] && tab_[3]);              /* hooks: only those of loaded plugins */
  plugins_frame(); return 0; }
'''
PLUG = r'''
#include "plugin/swr_plugin.h"
#include <stdio.h>
static const SwrPluginApi* A;
static void frame(void* u){ (void)u; A->setting_set("frame",NAME); }   /* the table is the plugin's own */
static void fn(void* u){ (void)u; } static int pad(SwrPad* p, void* u){ (void)p; (void)u; return 0; }
static void ui(const SwrUi* i, void* u){ (void)i; (void)u; } static int key(int k, void* u){ (void)k; (void)u; return 0; }
static int hook(struct CPU* c){ (void)c; return 0; }
SWR_PLUGIN_EXPORT int swr_plugin_init(const SwrPluginApi* api, uint32_t v, const char** msg){
  (void)v; A=api; api->on_frame(frame,0); api->on_input(pad,0); api->on_exit(fn,0); api->hud(ui,0); api->on_key(key,0);
  api->menu_tab(DECLINE? "DECLINED" : NAME,ui,0); api->hook(HOOK,hook); if(DECLINE){ api->hook("y",hook); api->hud_keyboard(1); }
  api->log("%s: shared=%s mine=%s",NAME,api->setting_get("shared","-"),api->setting_get("mine","-"));
  if(DECLINE){ *msg="not today"; return 1; }
  api->setting_set("mine",NAME); return 0; }
'''


def run(*args): return subprocess.run([str(x) for x in args], check=True, capture_output=True, text=True, timeout=120).stdout


def ini(p): return p.read_text().split() if p.exists() else None


with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    inc, host = ['-I', ROOT / 'runtime'], d / 'host.exe'
    (d / 'h.c').write_text(HOST); (d / 'p.c').write_text(PLUG)
    run(a.cc, '-O1', '-w', *inc, d / 'h.c', '-o', host, *([] if NT else ['-ldl', '-lpthread']))
    mods = d / 'data' / 'mods'

    def plug(mod, name, hook, decline=0):
        (mods / mod / 'plugin').mkdir(parents=True, exist_ok=True)
        run(a.cc, '-shared', '-fPIC', '-w', *inc, '-DNAME="%s"' % name, '-DHOOK="%s"' % hook, '-DDECLINE=%d' % decline, d / 'p.c',
            '-o', mods / mod / 'plugin' / (name + EXT))
    plug('a_two', 'left', 'one'); plug('a_two', 'right.v2', 'one')
    plug('b_declines', 'no', 'x', 1)
    plug('c_one', 'solo', 'x')
    two, one = mods / 'a_two', mods / 'c_one'
    for m in (two, one): (m / 'settings.ini').write_text('shared=1\nmine=old\n')
    out = run(host, str(d / 'data') + '/', 3)
    assert 'left: shared=1 mine=old' in out and 'right.v2: shared=1 mine=old' in out and 'solo: shared=1 mine=old' in out, out
    assert 'notice: not today' in out and 'plugins: 3 loaded' in out, out
    # each its own file with only what it set; the shared one as it was; one plugin: settings.ini as before
    assert ini(two / 'settings-left.ini') == ['mine=left', 'frame=left'], ini(two / 'settings-left.ini')
    assert ini(two / 'settings-right.v2.ini') == ['mine=right.v2', 'frame=right.v2']
    assert ini(two / 'settings.ini') == ['shared=1', 'mine=old']
    assert ini(one / 'settings.ini') == ['shared=1', 'mine=solo', 'frame=solo'] and not (one / 'settings-solo.ini').exists()
    assert not list((mods / 'b_declines').glob('*.ini'))
    # the next start: own values first, an option changed on the mod's page (settings.ini) still arrives
    (two / 'settings.ini').write_text('shared=2\nmine=old\n')
    out = run(host, str(d / 'data') + '/', 3)
    assert 'left: shared=2 mine=left' in out and 'right.v2: shared=2 mine=right.v2' in out, out
    # one of the two removed: the other keeps its own file
    (two / 'plugin' / ('left' + EXT)).unlink()
    out = run(host, str(d / 'data') + '/', 2)
    assert 'right.v2: shared=2 mine=right.v2' in out and ini(two / 'settings.ini') == ['shared=2', 'mine=old'], out
    # a fan translation's plugin: only while its language is chosen, listed or not; the others are as before
    plug('Arabic-fan-translation', 'ar', 'none')
    for lo in (None, 'c_one\nArabic-fan-translation\na_two\nb_declines\n'):
        if lo: (mods / 'load_order.txt').write_text(lo)
        out = run(host, str(d / 'data') + '/', 2)
        assert 'Arabic-fan-translation not loaded: its language' in out and 'ar: shared' not in out, out
        assert 'not loaded: its language' in run(host, str(d / 'data') + '/', 2, 9)
        out = run(host, str(d / 'data') + '/', 3, 100)
        assert 'ar: shared' in out and out.index('ar: shared') > out.index('solo: shared') and 'not loaded' not in out, out
print('plugins: own settings per plugin, nothing left of one that declines')
