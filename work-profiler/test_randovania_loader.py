"""Compile and exercise the actual runtime activation guard without game files."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
    args = ap.parse_args()
    repo = Path(__file__).resolve().parents[1]
    source = (repo / 'runtime/loader.c').read_text()
    start = source.index('void loader_enable_randovania(void){')
    end = source.index('\nint loader_load(void){', start)
    harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
typedef uint8_t u8; typedef uint32_t u32; typedef uint64_t u64;
typedef struct {const char* name; u64 base,size; u8 build_id[32];} SwrModInfo;
typedef struct {u32 nmods; const SwrModInfo* mods;} SwrModule;
static SwrModule module;
static SwrModule* g_mod=&module;
static u8* memory;
static unsigned enabled;
static int exported;
static jmp_buf failed;
void* g_code_mod=(void*)1;
#define GP(a) (memory+(a))
#define LOG(...) ((void)0)
static void fatal(const char* fmt,...){(void)fmt;longjmp(failed,1);}
enum { MS_NORMAL=1, PERM_R=1 };
static u64 guest_top;
static u64 kmem_alloc(u64 size,u32 state,u32 perm){(void)state;(void)perm;u64 a=guest_top;guest_top+=(size+0xFFF)&~0xFFFull;return a;}
static u64 (*path_hook)(u64);
static int path_exported;
static int link_on;
void rdv_remote_enable(void){link_on++;}                            /* the game connection (rdv_remote.c) */
static void* plat_dl_sym(void* module,const char* name){
 assert(module==g_code_mod);
 if(!strcmp(name,"swr_randovania_path")) return path_exported? (void*)&path_hook : NULL;
 assert(!strcmp(name,"swr_randovania_enabled"));
 return exported? &enabled : NULL;
}
'''
    harness += source[start:end]
    harness += r'''
static SwrModInfo main_mod;
static const u64 offset=0x15D9780;
static const char original[]="IsInSTEAM_PC_FINAL_RETAIL";
static void reset(void){
 const u8 id[]={0x64,0x67,0x61,0xF6,0x43,0xAF,0xEB,0xB3,0x79,0xED,0xD5,0xE6,0xA5,0x15,0x1A,0xF2,0xCE,0xF9,0x3D,0xC1};
 memset(&main_mod,0,sizeof main_mod);main_mod.name="main";
 main_mod.base=16;main_mod.size=offset+sizeof original;
 memcpy(main_mod.build_id,id,sizeof id);memcpy(GP(main_mod.base+offset),original,sizeof original);
 module.nmods=1;module.mods=&main_mod;exported=1;enabled=0;
}
static void reject(void){
 if(!setjmp(failed)){loader_enable_randovania();assert(!"expected rejection");}
 assert(enabled==0);assert(link_on==1);
}
static char json_path[1024];
static void put_json(const char* text){FILE* f=fopen(json_path,"wb");assert(f);fputs(text,f);fclose(f);}
static u64 guest_str(const char* s){u64 a=guest_top;strcpy((char*)GP(a),s);guest_top+=strlen(s)+1;return a;}
static const char* redirect(const char* s){u64 r=path_hook(guest_str(s));return r? (const char*)GP(r) : NULL;}
static void replacements(void){
 path_exported=1;path_hook=NULL;
 put_json("{\n \"replacements\": [\n  \"system/scripts/init.lc\",\n  \"a/b.bmsad\",\n  {\"a/b.bmsad\": \"rom:/x/y.bmsad\"}\n ]\n}\n");
 assert(loader_randovania_replacements(json_path)==2);assert(path_hook);
 assert(!strcmp(redirect("system/scripts/init.lc"),"rom:/system/scripts/init.lc"));
 assert(!strcmp(redirect("a/b.bmsad"),"rom:/x/y.bmsad"));          /* a later entry wins, as in Exlaunch */
 assert(!redirect("SYSTEM/SCRIPTS/INIT.LC"));                      /* exact bytes, as Exlaunch's crc64 */
 assert(!redirect("system/scripts/init.lc2"));assert(path_hook(0)==0);
 put_json("{\"replacements\": []}");assert(loader_randovania_replacements(json_path)==0);
 assert(loader_randovania_replacements("missing-replacements.json")==0);
 const char* bad[]={"{\"replacements\": [1]}","{\"other\": []}","{\"replacements\": [\"unterminated]}"};
 for(int i=0;i<3;i++){put_json(bad[i]);if(!setjmp(failed)){loader_randovania_replacements(json_path);assert(!"expected rejection");}}
 path_exported=0;put_json("{\"replacements\": [\"a\"]}");
 if(!setjmp(failed)){loader_randovania_replacements(json_path);assert(!"expected rejection");}
}
int main(int argc,char** argv){
 assert(argc==2);snprintf(json_path,sizeof json_path,"%s",argv[1]);
 memory=calloc(1,offset+(1<<20));assert(memory);guest_top=(offset+4096)&~0xFFFull;
 reset();loader_enable_randovania();assert(enabled==1);assert(link_on==1);
 assert(!strcmp((char*)GP(main_mod.base+offset),"HasRandomizerPatches"));
 reset();exported=0;reject();assert(!memcmp(GP(main_mod.base+offset),original,sizeof original));
 reset();main_mod.build_id[0]^=1;reject();assert(!memcmp(GP(main_mod.base+offset),original,sizeof original));
 reset();module.nmods=0;reject();
 reset();main_mod.size=offset;reject();
 reset();GP(main_mod.base+offset)[0]='?';reject();
 replacements();
 free(memory);puts("Randovania loader: six activation/rejection cases + replacements.json PASS");return 0;
}
'''
    with tempfile.TemporaryDirectory(prefix='dread-rando-loader-') as tmp:
        c = Path(tmp) / 'loader_test.c'
        exe = Path(tmp) / ('loader_test.exe' if os.name == 'nt' else 'loader_test')
        c.write_text(harness)
        env = dict(os.environ, PATH=os.path.dirname(args.cc) + os.pathsep + os.environ.get('PATH', '')) if os.path.dirname(args.cc) else None
        subprocess.run([args.cc, '-std=c11', '-O2', '-Wall', '-Wextra', str(c), '-o', str(exe)], check=True, env=env)
        subprocess.run([str(exe), str(Path(tmp) / 'replacements.json')], check=True, env=env, cwd=tmp)


if __name__ == '__main__':
    main()
