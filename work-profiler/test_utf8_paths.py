# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Folders and files with names outside the system's code page (Windows): a small EXE linked with the game's own resources
(runtime/app.rc: icon and manifest) and its real folder functions (plat.c) runs from a folder with Cyrillic and Japanese
letters. argv, the module's path, fopen, the ...A functions, LoadLibrary, listing a folder with a very long name in it, and a
window title must all work. No game files; only a temporary folder is written.
Run: python -B work-profiler/test_utf8_paths.py --cc C:/path/to/gcc.exe
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = ap.parse_args()
if os.name != 'nt': raise SystemExit('Windows only')
cc = shutil.which(a.cc) or a.cc
plat = (ROOT / 'runtime/plat.c').read_text(encoding='latin-1')
i = plat.index('int plat_mkdir(const char* p){ return CreateDirectoryA')
dirs = plat[i:plat.index('int plat_pread(', i)]
harness = r'''
#include "rt.h"
#include <ctype.h>
#include <direct.h>
#include <sys/stat.h>
void logf_(int l, const char* f, ...){ (void)l; (void)f; }
''' + dirs + r'''
static int bad; static void t(const char* w, int ok){ printf("%s %s\n",ok? "ok  " : "FAIL",w); bad|=!ok; }
int main(int argc, char** argv){
  char b[2048], self[1024]; t("UTF-8 code page",GetACP()==65001);
  const char* want=argv[2]; t("argv[1]",!strcmp(argv[1],"\xD1\x82\xE6\x97\xA5"));   /* te, sun */
  t("argv[0]",strstr(argv[0],want)!=NULL); GetModuleFileNameA(NULL,self,sizeof self); t("module path",strstr(self,want)!=NULL);
  snprintf(b,sizeof b,"%s/\xE6\x9C\xAC.txt",want); FILE* f=fopen(b,"wb"); t("fopen w",f!=NULL); if(f){ fputs("x",f); fclose(f); }
  f=fopen(b,"rb+"); t("fopen rb+",f!=NULL); if(f) fclose(f); struct stat st; t("stat",!stat(b,&st) && st.st_size==1);
  t("GetFileAttributesA",GetFileAttributesA(b)!=INVALID_FILE_ATTRIBUTES); t("plat_file_size",plat_file_size(b)==1);
  char c[2048]; snprintf(c,sizeof c,"%s/\xD0\x96",want); t("plat_mkdir",!plat_mkdir(c)); t("plat_is_dir",plat_is_dir(c)); snprintf(c+strlen(c),64,"/a.txt"); t("rename",!rename(b,c)); t("remove",!remove(c));
  WIN32_FIND_DATAA fd; snprintf(b,sizeof b,"%s/*.exe",want); HANDLE h=FindFirstFileA(b,&fd); t("FindFirstFileA",h!=INVALID_HANDLE_VALUE);
  snprintf(b,sizeof b,"%s/t.dll",want); t("LoadLibraryA",LoadLibraryA(b)!=NULL);
  PDir d; int n=0, lng=0, last=0; if(!plat_dir_open(&d,want)){ while(plat_dir_next(&d)){ n++; if(strlen(d.name)>300) lng=1; if(d.name[0]=='z') last=1; } plat_dir_close(&d); } t("folder list goes past a very long name",n==5 && lng && last);
  t("icon resource",FindResourceA(NULL,MAKEINTRESOURCEA(1),(LPCSTR)RT_GROUP_ICON)!=NULL);
  WNDCLASSA wc={0}; wc.lpfnWndProc=DefWindowProcA; wc.lpszClassName="swrt"; wc.hInstance=GetModuleHandleA(NULL); RegisterClassA(&wc);
  HWND w=CreateWindowA("swrt",want,0,0,0,10,10,NULL,NULL,wc.hInstance,NULL); WCHAR x[256]={0}, y[256]={0}; GetWindowTextW(w,x,256); MultiByteToWideChar(CP_UTF8,0,want,-1,y,256); t("window title",!wcscmp(x,y));
  return bad; }
'''
with tempfile.TemporaryDirectory() as td:
    td = Path(td)
    env = dict(os.environ, PATH=os.path.dirname(cc) + os.pathsep + os.environ['PATH']); os.environ['PATH'] = env['PATH']
    name = 'тест 日本語 é'
    d = td / name; d.mkdir()
    (td / 't.c').write_text(harness, encoding='latin-1', newline='\n'); (td / 'd.c').write_text('int x(void){ return 1; }\n')
    rt = str(ROOT / 'runtime')
    subprocess.check_call([os.path.join(os.path.dirname(cc), 'windres.exe'), '-i', os.path.join(rt, 'app.rc'), '-o', str(td / 'r.o'), '-O', 'coff', '--include-dir', rt], cwd=td)
    subprocess.check_call([cc, '-O1', '-w', '-I' + rt, str(td / 't.c'), str(td / 'r.o'), '-o', str(td / 't.exe'), '-lgdi32'], cwd=td)   # GCC itself can't write to such a folder
    subprocess.check_call([cc, '-shared', str(td / 'd.c'), '-o', str(td / 't.dll')], cwd=td)
    for n in ('t.exe', 't.dll'): shutil.copy(td / n, d / n)
    (d / ('長' * 110 + '.txt')).write_text('x'); (d / 'zz.txt').write_text('x')
    r = subprocess.run([str(d / 't.exe'), 'т日', name], cwd=td, capture_output=True, text=True, timeout=60)
    print(r.stdout, end='')
raise SystemExit(r.returncode)
