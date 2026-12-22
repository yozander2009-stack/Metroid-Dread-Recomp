# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""svc_launcher.c ini_edit (one key of a game's .ini): the production code in a small C harness. The other lines keep their
bytes, and a full disk, a locked file or one that can't be read leaves the old file as it was. No game files, and only a
temporary folder is written. Run: python -B work-profiler/test_launcher_ini_edit.py --cc /path/to/gcc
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
def part(f, b, e):
    s = (ROOT / 'runtime' / f).read_text(encoding='latin-1'); i = s.index(b); return s[i:s.index(e, i)] + '\n'
code = (part('main.c', 'int file_replace(const char* from', 'static int ini_not_saved(')
        + part('svc_launcher.c', 'static u8* slurp(', 'static void played_path(')
        + part('svc_launcher.c', 'static void ini_path(', 'static int ini_read(')
        + part('svc_launcher.c', 'static void ini_edit(', 'static int spawn'))
harness = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#endif
typedef unsigned char u8; typedef unsigned long long u64;
typedef struct { char dir[1024], name[256]; } Game;
static int nwarn;
#define WARN(...) (nwarn++)
u64 plat_file_size(const char* p){ struct stat s; if(stat(p,&s)) return 0; return (u64)s.st_size; }
static int full; static int t_ferror(FILE* f){ return full? 1 : ferror(f); }
#undef ferror
#define ferror(f) t_ferror(f)
''' + code + r'''
static int fails, ncase;
static void expect(const char* what, long got, long want){ ncase++; if(got!=want){ printf("FAIL %s: got %ld want %ld\n",what,got,want); fails++; } }
static void put(const char* p, const char* t){ FILE* f=fopen(p,"wb"); fwrite(t,1,strlen(t),f); fclose(f); }
static int is(const char* p, const char* t){ char b[4096]; FILE* f=fopen(p,"rb"); if(!f) return -1; size_t n=fread(b,1,sizeof b-1,f); b[n]=0; fclose(f); return !strcmp(b,t); }
int main(int argc, char** argv){ (void)argc;
  Game g; snprintf(g.dir,sizeof g.dir,"%s",argv[1]); strcpy(g.name,"game"); char p[1400], tmp[1450]; ini_path(&g,p,sizeof p); snprintf(tmp,sizeof tmp,"%s.tmp",p);
  struct stat st;
  ini_edit(&g,"continue","1"); expect("no file yet: made",is(p,"continue=1\n"),1);
  put(p,"; settings\r\nfps_limit=60\r\ncontinue=0\r\n\r\nother=x"); ini_edit(&g,"continue","1");
  expect("a key replaced, the rest kept",is(p,"; settings\r\nfps_limit=60\r\ncontinue=1\n\r\nother=x\n"),1);
  ini_edit(&g,"new_key","2"); expect("a key added",is(p,"; settings\r\nfps_limit=60\r\ncontinue=1\n\r\nother=x\nnew_key=2\n"),1);
  expect("no warning so far",nwarn,0);
  put(p,"a=1\n"); full=1; ini_edit(&g,"a","2"); full=0;
  expect("full disk: the old file is untouched",is(p,"a=1\n"),1); expect("full disk: a warning",nwarn,1); expect("full disk: no .tmp left",stat(tmp,&st)!=0,1);
#ifdef _WIN32
  HANDLE h=CreateFileA(p,GENERIC_READ,FILE_SHARE_READ,NULL,OPEN_EXISTING,0,NULL); ini_edit(&g,"a","2"); CloseHandle(h);
  expect("locked: the old file is untouched",is(p,"a=1\n"),1); expect("locked: a warning",nwarn,2); expect("locked: no .tmp left",stat(tmp,&st)!=0,1);
  h=CreateFileA(p,GENERIC_READ,FILE_SHARE_DELETE,NULL,OPEN_EXISTING,0,NULL); ini_edit(&g,"a","2"); CloseHandle(h);   /* could be replaced, but not read */
  expect("unreadable: not replaced by one key",is(p,"a=1\n"),1); expect("unreadable: a warning",nwarn,3);
#endif
  ini_edit(&g,"a","2"); expect("then it works again",is(p,"a=2\n"),1);
  if(!fails) printf("Launcher .ini edit: %d cases PASS\n",ncase);
  return fails!=0; }
'''
cc = Path(a.cc)
env = dict(os.environ)
if cc.parent != Path('.'): env['PATH'] = str(cc.parent) + os.pathsep + env['PATH']
with tempfile.TemporaryDirectory(prefix='mdr-launcher-ini-') as d:
    src = Path(d) / 'harness.c'
    exe = Path(d) / ('harness.exe' if os.name == 'nt' else 'harness')
    src.write_text(harness, encoding='latin-1')
    subprocess.run([a.cc, '-O2', '-w', str(src), '-o', str(exe), *(['-static'] if os.name == 'nt' else [])], check=True, env=env)
    r = subprocess.run([str(exe), d + os.sep], capture_output=True, text=True, timeout=30)
    print(r.stdout, end='')
    if r.returncode: raise SystemExit('exit code 0x%x' % (r.returncode & 0xffffffff))
