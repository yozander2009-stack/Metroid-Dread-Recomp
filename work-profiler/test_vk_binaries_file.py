#!/usr/bin/env python3
"""Offline test of the Native Vulkan pipeline binaries file (runtime/snxvk/src_new/nx/gpu/vk/pipeline.c, pb_*):
what pb_save writes is read back by pb_init, entries the driver refused are left out, a pipeline made while the file is
being written neither waits for the disk nor gets lost, and a write that fails is tried again by the next save.
Run: python work-profiler/test_vk_binaries_file.py --cc /path/to/gcc
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
a = parser.parse_args()
source = (ROOT / 'runtime/snxvk/src_new/nx/gpu/vk/pipeline.c').read_text(encoding='utf-8')


def cut(first, last):
    s = source.index(first)
    return source[s:source.index(last, s)]


head = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint64_t u64; typedef uint32_t u32; typedef uint8_t u8;
#define LOG(...) ((void)0)
#define VK_MAX_PIPELINE_BINARY_KEY_SIZE_KHR 32
#define VK_STRUCTURE_TYPE_PIPELINE_BINARY_KEY_KHR 0
#define VK_SUCCESS 0
typedef struct { int sType; u32 keySize; u8 key[32]; } VkPipelineBinaryKeyKHR;
static int vkGetPipelineKeyKHR(int d, void* i, VkPipelineBinaryKeyKHR* k){ (void)d; (void)i; k->keySize=4; memcpy(k->key,"gkey",4); return 0; }
static struct { int has_pbin, dev; struct { u32 driverVersion, deviceID; } props; } g_vk={1,0,{7,9}};
static u64 vk_hash(const void* p, size_t n){ const u8* b=p; u64 h=1; while(n--) h=h*31+*b++; return h; }
static void snx_path_native(char* p){ (void)p; }
/* the lock must never be held while the file is written */
typedef int PMutex;
#define PMUTEX_INIT 0
static int held; static void pm_lock(PMutex* m){ (void)m; assert(!held); held=1; } static void pm_unlock(PMutex* m){ (void)m; assert(held); held=0; }
typedef struct { u8* data; size_t size; } PFileMap;
static int plat_file_map(PFileMap* m, const char* p){ FILE* f=fopen(p,"rb"); m->data=NULL; m->size=0; if(!f) return 1; fseek(f,0,SEEK_END); m->size=(size_t)ftell(f); rewind(f);
  m->data=malloc(m->size+1); m->size=fread(m->data,1,m->size,f); fclose(f); return 0; }
static void plat_file_unmap(PFileMap* m){ free(m->data); }
static int fail_replace; static void (*during)(void);
static int plat_replace_file(const char* a, const char* b){ assert(!held); if(during) during(); if(fail_replace) return -1; remove(b); return rename(a,b); }
static FILE* t_fopen(const char* p, const char* m){ assert(!held); return fopen(p,m); }
'''
body = r'''
static int there(const char* p){ FILE* f=fopen(p,"rb"); if(!f) return 0; fclose(f); return 1; }
static void add(int i){ u8 key[32], b[600]; memset(key,i,sizeof key); memset(b,i*7,sizeof b); pm_lock(&g_pb.lock); assert(pb_add(key,(u32)(4+i%29),b,(u32)(1+i*13%600))); g_pb.dirty=1; g_pb.stored++; pm_unlock(&g_pb.lock); }
static void restart(void){ free(g_pb.data); free(g_pb.ent); memset(&g_pb,0,sizeof g_pb); pb_init(".",42); }
static void has(int i, int want){ u8 key[32]; memset(key,i,sizeof key); int k=pb_find(key,(u32)(4+i%29)); assert((k>=0)==want);
  if(k>=0){ const PbEnt* e=&g_pb.ent[k]; assert(e->len==(u32)(1+i*13%600)); for(u32 j=0;j<e->len;j++) assert(g_pb.data[e->off+j]==(u8)(i*7)); } }
static void late(void){ during=NULL; add(200); }
int main(void){
  pb_init(".",42); assert(!g_pb.n); pb_save(); assert(!there("vk_binaries.bin"));        /* nothing to write */
  for(int i=1;i<=100;i++) add(i);
  g_pb.ent[4].bad=1;                                                                     /* 5: refused by the driver */
  pb_save(); assert(!g_pb.dirty && there("vk_binaries.bin") && !there("vk_binaries.bin.42.tmp"));
  restart(); assert(g_pb.n==99); for(int i=1;i<=100;i++) has(i,i!=5);
  add(5); fail_replace=1; pb_save(); assert(g_pb.dirty && !there("vk_binaries.bin.42.tmp")); fail_replace=0;   /* a failed write */
  during=late; pb_save(); assert(g_pb.dirty);                                            /* 200 comes in during the write */
  pb_save(); assert(!g_pb.dirty); restart(); assert(g_pb.n==101); has(5,1); has(200,1);
  g_vk.props.driverVersion=8; restart(); assert(!g_pb.n);                                /* another driver: dropped */
  puts("vk_binaries.bin: PASS"); return 0; }
'''
with tempfile.TemporaryDirectory() as t:
    c = Path(t) / 't.c'
    exe = Path(t) / 't.exe'
    c.write_text(head + cut('#define PB_MAGIC', '/* the pipeline gi describes, made from stored binaries')
                 + cut('static void pb_save(void) {', '#if defined(SNX_TRACY)').replace('fopen(', 't_fopen(')
                 + body, encoding='utf-8')
    subprocess.run([a.cc, '-O1', '-g', '-w', '-o', str(exe), str(c)], check=True)
    r = subprocess.run([str(exe)], cwd=t, capture_output=True, text=True)
    print((r.stdout + r.stderr).strip())
    raise SystemExit(r.returncode)
