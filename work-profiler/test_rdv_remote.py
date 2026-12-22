# Copyright 2026 SwitchRecomp contributors. Apache-2.0; see LICENSE.txt.
"""Randovania's game connection (runtime/rdv_remote.c): the production network thread over real loopback sockets,
without the game. A stand-in game thread takes the Lua through Poll / Reply and answers "R:<the code>" ("hold..." after
1.5 s), so nothing is run.

Checks the protocol Randovania uses, that a web request, code before the handshake, unknown packets and idle
connections are closed without touching the connected client, and that a client never gets an earlier client's reply.
Run: python work-profiler/test_rdv_remote.py --cc gcc   (about 15 s; --src FILE tests another copy of the source)
"""
from pathlib import Path
import argparse
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument('--cc', default=os.environ.get('CC', 'gcc'))
ap.add_argument('--src', default=str(ROOT / 'runtime/rdv_remote.c'))
a = ap.parse_args()

HARNESS = r'''
#include "rdv_under_test.c"
u8* g_mem; int g_verbose; void* g_code_mod; GuestFn* g_disp; u64 g_code_lo, g_code_hi; const SwrModule* g_mod;
void logf_(int lv, const char* f, ...){ va_list v; va_start(v,f); vfprintf(stderr,f,v); va_end(v); fflush(stderr); }
u64 kmem_alloc(u64 n, u32 t, u32 p){ return 0; }
void* plat_dl_sym(void* m, const char* n){ return 0; }
#ifdef _WIN32
void pm_init(PMutex* m){ InitializeSRWLock(&m->l); } void pm_lock(PMutex* m){ AcquireSRWLockExclusive(&m->l); } void pm_unlock(PMutex* m){ ReleaseSRWLockExclusive(&m->l); }
void plat_sleep_ns(i64 ns){ Sleep((DWORD)(ns/1000000)); }
u64 plat_ns(void){ LARGE_INTEGER t,f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return (u64)((double)t.QuadPart*1e9/(double)f.QuadPart); }   /* as the game: a coarse one gives equal times */
static DWORD WINAPI tmain(void* p){ ((PThreadFn)p)(NULL); return 0; }
int plat_thread(PThreadFn f, void* arg, size_t st){ return CreateThread(NULL,st,tmain,(void*)f,0,NULL)!=NULL; }
#else
#include <time.h>
void pm_init(PMutex* m){ pthread_mutex_init(&m->l,NULL); } void pm_lock(PMutex* m){ pthread_mutex_lock(&m->l); } void pm_unlock(PMutex* m){ pthread_mutex_unlock(&m->l); }
void plat_sleep_ns(i64 ns){ usleep((unsigned)(ns/1000)); }
u64 plat_ns(void){ struct timespec t; clock_gettime(CLOCK_MONOTONIC,&t); return (u64)t.tv_sec*1000000000ull+(u64)t.tv_nsec; }
static void* tmain(void* p){ ((PThreadFn)p)(NULL); return NULL; }
int plat_thread(PThreadFn f, void* arg, size_t st){ pthread_t t; return pthread_create(&t,NULL,tmain,(void*)f)==0; }
#endif
/* the game's Lua, as far as Poll and Reply use it */
static i64 a_int; static int a_bool, got_nil; static u64 a_len; static char piece[RL_PIECE+1]; static u32 piece_n;
#define TEXT 0x100000
static void lua(CPU* c, u64 pc){
  if(pc==G_LUA_TOINTEGER) c->x[0]=(u64)a_int;
  else if(pc==G_LUA_TOBOOLEAN) c->x[0]=(u64)a_bool;
  else if(pc==G_LUA_TOLSTRING){ *(u64*)GP(c->x[2])=a_len; c->x[0]=TEXT; }
  else if(pc==G_LUA_PUSHNIL) got_nil=1;
  else if(pc==G_LUA_PUSHLSTR){ piece_n=(u32)c->x[2]; memcpy(piece,GP(c->x[1]),piece_n); }
  else abort();
  c->pc=c->x[30]; }
GuestFn swr_interp_entry=lua;
static CPU cpu;
int main(void){
  g_mem=calloc(1,0x400000); g_slot[N_RET]=0x500000; cpu.x[31]=0x80000; cpu.x[30]=0x500004;
  pm_init(&g_lk); g_started=1; plat_thread(net_thread,NULL,256*1024);
  for(;;){ plat_sleep_ns(2000000);
    char* text=(char*)GP(TEXT); u32 n=2; memcpy(text,"R:",2);
    for(a_int=0;;a_int++){ got_nil=0; n_poll(&cpu,0); if(got_nil) break; memcpy(text+n,piece,piece_n); n+=piece_n; }
    if(a_int==0) continue;
    if(n>=6 && !memcmp(text+2,"hold",4)) plat_sleep_ns(1500000000ll);
    a_bool=1; a_len=n; n_reply(&cpu,0); evq_add(2,(const u8*)"log",3); evq_add(5,(const u8*)"{}",2); } }
'''

fails = 0


def check(name, ok):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + name, flush=True)
    fails += not ok


def free_port():
    s = socket.socket(); s.bind(('127.0.0.1', 0)); p = s.getsockname()[1]; s.close(); return p


def conn(host='127.0.0.1', t=5):
    end = time.time() + 5
    while True:
        try: s = socket.create_connection((host, PORT), 2); break
        except OSError:
            if time.time() > end: raise
            time.sleep(0.05)
    s.settimeout(t); return s


def rd(s, n):
    b = b''
    while len(b) < n:
        k = s.recv(n - len(b))
        if not k: raise ConnectionError('closed')
        b += k
    return b


def closed(s, t=3.0):
    """the other end closed it (a plain close or a reset); False when it is still open after t seconds"""
    s.settimeout(t)
    try: return s.recv(1) == b''
    except socket.timeout: return False
    except OSError: return True


def lua(code): return b'\x03' + struct.pack('<I', len(code)) + code


def reply(s):
    """the next Lua reply: (request number, success, text)"""
    h = rd(s, 6); assert h[0] == 3, h
    return h[1], h[2], rd(s, h[3] | h[4] << 8 | h[5] << 16)


def events(s):
    """the game events the stand-in sends after each reply: only the ones the handshake asked for"""
    h = rd(s, 5); return h[0], rd(s, struct.unpack('<I', h[1:])[0])


def hello(s, interests=0): s.sendall(bytes([1, interests])); return rd(s, 2)


PORT = free_port()
with tempfile.TemporaryDirectory(prefix='rdv_remote_') as td:
    src = Path(a.src).read_text(encoding='utf-8')
    assert src.count('#define RL_PORT 6969') == 1
    Path(td, 'rdv_under_test.c').write_text(src.replace('#define RL_PORT 6969', '#define RL_PORT %d' % PORT), encoding='utf-8')
    Path(td, 'harness.c').write_text(HARNESS, encoding='utf-8')
    exe = str(Path(td, 'rdv_remote_test.exe' if os.name == 'nt' else 'rdv_remote_test'))
    subprocess.run([a.cc, '-O1', '-w', '-I', str(ROOT / 'runtime'), '-I', td, str(Path(td, 'harness.c')), '-o', exe]
                   + ([] if os.name == 'nt' else ['-lpthread']), check=True)
    log = open(Path(td, 'log.txt'), 'w+')
    p = subprocess.Popen([exe], stderr=log)
    try:
        # what Randovania does: handshake, Lua (more than one piece too), keep-alive, events
        r = conn()
        check('handshake: 01 00', hello(r, 2) == b'\x01\x00')
        r.sendall(lua(b'return 1'))
        check('Lua reply with the next request number', reply(r) == (1, 1, b'R:return 1'))
        check('game events, no log messages', events(r) == (5, b'{}'))
        big = bytes(range(32, 127)) * 60
        r.sendall(b'\x04' + lua(big))
        check('Lua in several pieces after a keep-alive', reply(r) == (2, 1, b'R:' + big)); events(r)
        s = conn()   # the handshake in two parts
        s.sendall(b'\x01'); time.sleep(0.2)
        r.sendall(lua(b'still')); check('half a handshake does not replace the client', reply(r)[2] == b'R:still'); events(r)
        s.close()

        # everything else is closed, and the connected client doesn't notice
        for name, data in (('web request (GET)', b'GET / HTTP/1.1\r\nHost: localhost:6969\r\n\r\n'),
                           ('web request with Lua in it', b'POST / HTTP/1.1\r\nContent-Length: 30\r\n\r\n\x01\x00' + lua(b'web')),
                           ('TLS hello', b'\x16\x03\x01\x02\x00\x01\x00\x01\xfc\x03\x03' + bytes(500)),
                           ('Lua before the handshake', lua(b'early')), ('keep-alive before the handshake', b'\x04')):
            s = conn(); s.sendall(data)
            check(name + ': closed', closed(s)); s.close()
            r.sendall(lua(b'alive')); check('  the client stays', reply(r)[2] == b'R:alive'); events(r)
        idle = [conn() for i in range(6)]; t0 = time.time(); time.sleep(0.3)
        r.sendall(lua(b'alive')); check('6 silent connections: the client stays', reply(r)[2] == b'R:alive'); events(r)
        check('  the oldest are closed at once', closed(idle[0]) and closed(idle[1]))

        # a new handshake replaces the client, also while its Lua is held up; the late reply is dropped
        r.sendall(lua(b'hold old')); time.sleep(0.3)
        n = conn(); check('second client: 01 00', hello(n) == b'\x01\x00')
        check('  the first one is closed', closed(r)); r.close()
        n.sendall(lua(b'new')); check("  it gets its own reply, not the first client's", reply(n) == (1, 1, b'R:new'))
        try:
            v6 = conn('::1'); check('IPv6 handshake', hello(v6, 1) == b'\x01\x00'); n.close(); n = v6
            n.sendall(lua(b'x')); check('  Lua and a log message', reply(n)[2] == b'R:x' and events(n) == (2, b'log'))
        except OSError: print('skip  no IPv6 here')
        n.sendall(b'\x07'); check('unknown packet after the handshake: closed', closed(n)); n.close()
        n = conn(); hello(n); n.sendall(b'\x03' + struct.pack('<I', 1 << 21))
        check('Lua over 1 MB: malformed packet, closed', rd(n, 10)[:2] == b'\x09\x03' and closed(n)); n.close()

        while time.time() < t0 + 9.5: time.sleep(0.1)
        n = conn(); hello(n); t1 = time.time()
        check('silent connections are closed after 10 s', all(closed(s) for s in idle[2:]) and 9 < time.time() - t0 < 13)
        while time.time() < t1 + 12:
            if (time.time() - t1) % 2 < 0.05: n.sendall(b'\x04')
            time.sleep(0.05)
        n.sendall(lua(b'late')); check('keep-alives keep a client past 10 s', reply(n)[2] == b'R:late')
        check('still running', p.poll() is None)
    except Exception as e:
        check('no exception (%s: %s)' % (type(e).__name__, e), False)
    finally:
        p.kill(); p.wait(); log.seek(0)
        if fails: print(log.read())
        log.close()
print('%d failure(s)' % fails)
sys.exit(fails != 0)
