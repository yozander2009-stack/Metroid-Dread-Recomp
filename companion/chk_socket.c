/* SPDX-License-Identifier: Apache-2.0
   Copyright 2026 Simon W. Jackson

   Companion hook, layer 1 (draft 0: every name may change): a game-agnostic companion module that serves guest
   memory reads on a local Unix socket. It uses only layer 0 (runtime/companion.h) and knows nothing about any game.

   Install: build it (companion/build.sh) and copy chk_socket.so into <data root>/companion/. The runtime loads it
   only when that folder exists. docs/companion-hook.md is the wire contract.

   - Socket: $XDG_RUNTIME_DIR/<runtime name>/<title id>.sock, folder 0700, socket 0600. No TCP, no /tmp fallback:
     without XDG_RUNTIME_DIR the module refuses to load.
   - Same user only: every connection's SO_PEERCRED uid must be ours, or it is closed at once.
   - Framing: a 4-byte little-endian length, then that many bytes of UTF-8 JSON. Bytes travel as base64.
   - The server thread does all socket I/O and JSON. chk_frame (the game's main thread) only copies the bytes each
     pending read asks for, and never waits for a lock: when the server thread holds it, the reads run next frame. */
#define _GNU_SOURCE 1
#include "../runtime/companion.h"
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define PROTO 0
#define MAX_CLIENTS 8
#define MAX_IN (64u << 10)          /* largest client message, bytes of JSON */
#define MAX_RANGES 256              /* ranges in one read */
#define MAX_READ_BYTES (1u << 20)   /* sum of the lengths in one read */
#define MAX_PENDING 8               /* reads per client waiting for a frame */
#define MAX_OUT_QUEUED (16u << 20)  /* unsent reply bytes per client before it is dropped as too slow */

static const struct chk_runtime_info *g_ri;
static char g_path[108];
static int g_listen = -1;

/* ---------------------------------------------------------------- reads waiting for a frame, and done ones */
typedef struct Req {
  struct Req *next;
  int client;                       /* slot; gen tells a reused slot apart */
  unsigned gen;
  uint64_t id;
  uint32_t n;
  uint64_t addr[MAX_RANGES];
  uint32_t len[MAX_RANGES];
  int rc[MAX_RANGES];
  uint8_t *data;                    /* the ranges' bytes, back to back */
  uint64_t frame, time_ns, psl, cost_ns, queued_ns;
} Req;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Req *g_pending;              /* reads waiting for a frame, in arrival order */
static Req *g_done, **g_done_tail = &g_done;   /* reads done, in order, for the server thread to answer */
static Req *g_hold;                 /* game thread only: done reads the lock was too busy to hand over */
static uint32_t g_stat[1000]; static uint64_t g_stat_frame; static int g_stat_ready;   /* CHK_SOCKET_STATS, under g_lock */

/* ---------------------------------------------------------------- game events (runtimes that offer chk_game_state) */
typedef const struct chk_game_state *(*GameStateFn)(void);
static GameStateFn g_gs;            /* NULL: this runtime has no game events; hello leaves "state" out of caps */
#define SNAP_EV 32
typedef struct {
  int ok; uint64_t frame; uint32_t run, splits, seq; uint64_t real_ns, game_ns; char area[64], room[64];
  struct { uint32_t seq; uint64_t frame; char kind[16], name[64]; } ev[SNAP_EV];
} Snap;
static pthread_mutex_t g_slock = PTHREAD_MUTEX_INITIALIZER;
static Snap g_snap;                 /* copied by chk_frame, read by the server thread; both under g_slock */
static void cpy(char *d, size_t n, const char *s) { snprintf(d, n, "%s", s ? s : ""); }

/* ---------------------------------------------------------------- clients (server thread only) */
typedef struct {
  int fd; unsigned gen;
  uint8_t *in; size_t in_n, in_cap;
  uint8_t *out; size_t out_n, out_off, out_cap;
  int pending;
} Client;
static Client g_cl[MAX_CLIENTS];

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }

/* ---------------------------------------------------------------- a growable string */
typedef struct { char *p; size_t n, cap; int bad; } Buf;
static void b_need(Buf *b, size_t k) {
  if (b->bad || b->n + k + 1 <= b->cap) return;
  size_t c = b->cap ? b->cap : 4096; while (c < b->n + k + 1) c *= 2;
  char *q = realloc(b->p, c); if (!q) { b->bad = 1; return; } b->p = q; b->cap = c; }
static void b_add(Buf *b, const char *s, size_t k) { b_need(b, k); if (b->bad) return; memcpy(b->p + b->n, s, k); b->n += k; b->p[b->n] = 0; }
#define B_LIT(b, lit) b_add(b, lit, sizeof(lit) - 1)   /* a string literal, its length counted by the compiler */
static void b_fmt(Buf *b, const char *f, ...) {
  va_list a; va_start(a, f); char t[512]; int k = vsnprintf(t, sizeof t, f, a); va_end(a);
  if (k > 0) b_add(b, t, (size_t)k < sizeof t ? (size_t)k : sizeof t - 1); }
static void b_str(Buf *b, const char *s) {   /* a JSON string */
  B_LIT(b, "\"");
  for (; s && *s; s++) { unsigned char c = (unsigned char)*s;
    if (c == '"' || c == '\\') { char e[2] = {'\\', (char)c}; b_add(b, e, 2); }
    else if (c < 0x20) b_fmt(b, "\\u%04x", c);
    else b_add(b, (const char *)&c, 1); }
  B_LIT(b, "\""); }
static void b_hex(Buf *b, const uint8_t *p, size_t n) { B_LIT(b, "\""); for (size_t i = 0; i < n; i++) b_fmt(b, "%02X", p[i]); B_LIT(b, "\""); }
static void b_b64(Buf *b, const uint8_t *p, size_t n) {
  static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  b_need(b, (n + 2) / 3 * 4 + 2); if (b->bad) return;
  char *o = b->p + b->n; *o++ = '"';
  size_t i = 0;
  for (; i + 2 < n; i += 3) { uint32_t v = (uint32_t)p[i] << 16 | (uint32_t)p[i + 1] << 8 | p[i + 2];
    *o++ = T[v >> 18]; *o++ = T[(v >> 12) & 63]; *o++ = T[(v >> 6) & 63]; *o++ = T[v & 63]; }
  if (i < n) { uint32_t v = (uint32_t)p[i] << 16 | (i + 1 < n ? (uint32_t)p[i + 1] << 8 : 0);
    *o++ = T[v >> 18]; *o++ = T[(v >> 12) & 63]; *o++ = i + 1 < n ? T[(v >> 6) & 63] : '='; *o++ = '='; }
  *o++ = '"'; b->n = (size_t)(o - b->p); b->p[b->n] = 0; }

/* ---------------------------------------------------------------- sending (server thread) */
static void cl_drop(int i) {
  Client *c = &g_cl[i]; if (c->fd < 0) return;
  close(c->fd); c->fd = -1; c->gen++; free(c->in); free(c->out); c->in = c->out = NULL;
  c->in_n = c->in_cap = c->out_n = c->out_off = c->out_cap = 0; c->pending = 0; }
static void cl_queue(int i, const Buf *m) {   /* one framed message */
  Client *c = &g_cl[i]; if (c->fd < 0) return;
  if (m->bad) { cl_drop(i); return; }
  size_t k = m->n + 4;
  if (c->out_n - c->out_off + k > MAX_OUT_QUEUED) { cl_drop(i); return; }   /* a client that does not read is dropped */
  if (c->out_off && c->out_off == c->out_n) c->out_off = c->out_n = 0;
  if (c->out_n + k > c->out_cap) { size_t cap = c->out_cap ? c->out_cap : 65536; while (cap < c->out_n + k) cap *= 2;
    uint8_t *q = realloc(c->out, cap); if (!q) { cl_drop(i); return; } c->out = q; c->out_cap = cap; }
  uint32_t L = (uint32_t)m->n; uint8_t h[4] = {(uint8_t)L, (uint8_t)(L >> 8), (uint8_t)(L >> 16), (uint8_t)(L >> 24)};
  memcpy(c->out + c->out_n, h, 4); memcpy(c->out + c->out_n + 4, m->p, m->n); c->out_n += k; }
static void cl_flush(int i) {
  Client *c = &g_cl[i];
  while (c->fd >= 0 && c->out_off < c->out_n) {
    ssize_t w = send(c->fd, c->out + c->out_off, c->out_n - c->out_off, MSG_NOSIGNAL | MSG_DONTWAIT);
    if (w > 0) c->out_off += (size_t)w;
    else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
    else if (w < 0 && errno == EINTR) continue;
    else { cl_drop(i); return; } } }
static void send_error(int i, int has_id, uint64_t id, const char *code, const char *msg) {
  Buf b = {0}; B_LIT(&b, "{\"type\":\"error\",\"id\":");
  if (has_id) b_fmt(&b, "%llu", (unsigned long long)id); else B_LIT(&b, "null");
  B_LIT(&b, ",\"code\":"); b_str(&b, code); B_LIT(&b, ",\"message\":"); b_str(&b, msg); B_LIT(&b, "}");
  cl_queue(i, &b); free(b.p); }
static void send_hello(int i) {
  const struct chk_runtime_info *r = g_ri; Buf b = {0};
  b_fmt(&b, "{\"type\":\"hello\",\"proto\":%d,\"runtime\":{\"name\":", PROTO); b_str(&b, r->runtime_name);
  B_LIT(&b, ",\"version\":"); b_str(&b, r->runtime_version); b_fmt(&b, ",\"abi\":%u}", r->abi_version);
  B_LIT(&b, ",\"game\":{\"title\":"); b_str(&b, r->game_title);
  b_fmt(&b, ",\"title_id\":\"%016llX\",\"build_id\":", (unsigned long long)r->title_id); b_hex(&b, r->build_id, 32);
  B_LIT(&b, "},\"modules\":[");
  for (uint32_t k = 0; k < r->module_count; k++) { const struct chk_module_base *m = &r->modules[k];
    if (k) B_LIT(&b, ",");
    B_LIT(&b, "{\"name\":"); b_str(&b, m->name);
    b_fmt(&b, ",\"base\":%llu,\"size\":%llu,\"build_id\":", (unsigned long long)m->base, (unsigned long long)m->size); b_hex(&b, m->build_id, 32); B_LIT(&b, "}"); }
  b_fmt(&b, "],\"guest_size\":%llu,\"caps\":[\"read\"%s],\"limits\":{\"max_message\":%u,\"max_ranges\":%u,\"max_read_bytes\":%u,\"max_pending\":%u,\"max_clients\":%u}}",
        (unsigned long long)r->guest_size, g_gs ? ",\"state\"" : "", MAX_IN, MAX_RANGES, MAX_READ_BYTES, MAX_PENDING, MAX_CLIENTS);
  cl_queue(i, &b); free(b.p); }
static void send_read(Req *q) {
  int i = q->client; if (g_cl[i].fd < 0 || g_cl[i].gen != q->gen) return;
  g_cl[i].pending--;
  Buf b = {0};
  b_fmt(&b, "{\"type\":\"read\",\"id\":%llu,\"frame\":%llu,\"time_ns\":%llu,\"presents_since_last\":%llu,\"frame_cost_ns\":%llu,\"wait_ns\":%llu,\"results\":[",
        (unsigned long long)q->id, (unsigned long long)q->frame, (unsigned long long)q->time_ns, (unsigned long long)q->psl,
        (unsigned long long)q->cost_ns, (unsigned long long)(q->time_ns - q->queued_ns));
  size_t off = 0;
  for (uint32_t k = 0; k < q->n; k++) {
    if (k) B_LIT(&b, ",");
    if (q->rc[k] == CHK_OK) { B_LIT(&b, "{\"ok\":true,\"data\":"); b_b64(&b, q->data + off, q->len[k]); B_LIT(&b, "}"); }
    else b_fmt(&b, "{\"ok\":false,\"error\":\"%s\"}", q->rc[k] == CHK_ERR_UNMAPPED ? "unmapped" : q->rc[k] == CHK_ERR_ARGS ? "bad_range" : "platform");
    off += q->len[k]; }
  B_LIT(&b, "]}"); cl_queue(i, &b); free(b.p); }

/* the game state as of the newest frame, and the events after seq `since` (server thread) */
static void send_state(int i, uint64_t id, uint64_t since) {
  static const char *RUN[] = {"idle", "running", "finished"};
  Snap s; pthread_mutex_lock(&g_slock); s = g_snap; pthread_mutex_unlock(&g_slock);
  Buf b = {0};
  b_fmt(&b, "{\"type\":\"state\",\"id\":%llu,\"frame\":%llu,\"run\":\"%s\",\"splits\":%u,\"real_ns\":%llu,\"game_ns\":%llu,\"area\":",
        (unsigned long long)id, (unsigned long long)s.frame, s.run < 3 ? RUN[s.run] : "idle", s.splits, (unsigned long long)s.real_ns, (unsigned long long)s.game_ns);
  b_str(&b, s.area); B_LIT(&b, ",\"room\":"); b_str(&b, s.room); b_fmt(&b, ",\"event_seq\":%u,\"events\":[", s.seq);
  int first = 1;
  for (uint32_t q = s.seq > SNAP_EV ? s.seq - SNAP_EV + 1 : 1; s.seq && q <= s.seq; q++) {
    if (q <= since) continue;
    if (s.ev[(q - 1) % SNAP_EV].seq != q) continue;
    if (!first) { B_LIT(&b, ","); }
    first = 0;
    b_fmt(&b, "{\"seq\":%u,\"frame\":%llu,\"kind\":", q, (unsigned long long)s.ev[(q - 1) % SNAP_EV].frame);
    b_str(&b, s.ev[(q - 1) % SNAP_EV].kind); B_LIT(&b, ",\"name\":"); b_str(&b, s.ev[(q - 1) % SNAP_EV].name); B_LIT(&b, "}"); }
  B_LIT(&b, "]}"); cl_queue(i, &b); free(b.p); }

/* ---------------------------------------------------------------- a small JSON reader, enough for requests */
typedef struct { const char *s, *e; int err; } J;
static void j_ws(J *j) { while (j->s < j->e && (*j->s == ' ' || *j->s == '\t' || *j->s == '\n' || *j->s == '\r')) j->s++; }
static int j_ch(J *j, char c) { j_ws(j); if (j->s < j->e && *j->s == c) { j->s++; return 1; } return 0; }
static int j_str(J *j, char *out, size_t cap) {   /* plain strings only: keys and type names */
  j_ws(j); if (j->s >= j->e || *j->s != '"') { j->err = 1; return 0; } j->s++;
  size_t k = 0; while (j->s < j->e && *j->s != '"') { if (*j->s == '\\' || (unsigned char)*j->s < 0x20) { j->err = 1; return 0; } if (k + 1 < cap) out[k++] = *j->s; j->s++; }
  if (j->s >= j->e) { j->err = 1; return 0; } j->s++; out[k] = 0; return 1; }
static int j_u64(J *j, uint64_t *v) {   /* a non-negative integer below 2^53 */
  j_ws(j); const char *p = j->s; uint64_t x = 0; int d = 0;
  while (p < j->e && *p >= '0' && *p <= '9') { x = x * 10 + (uint64_t)(*p - '0'); if (++d > 16) { j->err = 1; return 0; } p++; }
  if (!d || (p < j->e && (*p == '.' || *p == 'e' || *p == 'E')) || x >= (1ull << 53)) { j->err = 1; return 0; }
  j->s = p; *v = x; return 1; }
static void j_skip(J *j, int depth) {   /* any value */
  if (depth > 16) { j->err = 1; return; }
  j_ws(j); if (j->s >= j->e) { j->err = 1; return; }
  char c = *j->s;
  if (c == '"') { j->s++; while (j->s < j->e && *j->s != '"') { if (*j->s == '\\') j->s++; j->s++; } if (j->s >= j->e) { j->err = 1; return; } j->s++; }
  else if (c == '{' || c == '[') { char close = c == '{' ? '}' : ']'; j->s++;
    if (j_ch(j, close)) return;
    for (;;) { if (c == '{') { char k[64]; j_str(j, k, sizeof k); if (j->err || !j_ch(j, ':')) { j->err = 1; return; } }
      j_skip(j, depth + 1); if (j->err) return; if (j_ch(j, close)) return; if (!j_ch(j, ',')) { j->err = 1; return; } } }
  else { const char *p = j->s; while (p < j->e && (*p == '-' || *p == '+' || *p == '.' || (*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z'))) p++;
    if (p == j->s) { j->err = 1; return; } j->s = p; } }

/* one message from client i */
static void handle(int i, const char *m, size_t n) {
  J j = {m, m + n, 0}; char type[32] = ""; int has_id = 0; uint64_t id = 0; int has_ranges = 0; uint64_t since = 0;
  Req *q = calloc(1, sizeof *q); if (!q) { send_error(i, 0, 0, "busy", "out of memory"); return; }
  if (!j_ch(&j, '{')) { send_error(i, 0, 0, "bad_json", "a message is one JSON object"); free(q); return; }
  if (!j_ch(&j, '}')) for (;;) {
    char key[32]; j_str(&j, key, sizeof key); if (j.err || !j_ch(&j, ':')) { j.err = 1; break; }
    if (!strcmp(key, "type")) j_str(&j, type, sizeof type);
    else if (!strcmp(key, "id")) { if (j_u64(&j, &id)) has_id = 1; }
    else if (!strcmp(key, "since")) j_u64(&j, &since);
    else if (!strcmp(key, "ranges")) { has_ranges = 1;
      if (!j_ch(&j, '[')) { j.err = 1; break; }
      if (!j_ch(&j, ']')) for (;;) {
        uint64_t a, l; if (q->n >= MAX_RANGES) { q->n = MAX_RANGES + 1; j_skip(&j, 2); }
        else { if (!j_ch(&j, '[') || !j_u64(&j, &a) || !j_ch(&j, ',') || !j_u64(&j, &l) || !j_ch(&j, ']')) { j.err = 1; break; }
          q->addr[q->n] = a; q->len[q->n] = l > MAX_READ_BYTES ? MAX_READ_BYTES + 1 : (uint32_t)l; q->n++; }
        if (j.err) break;
        if (j_ch(&j, ']')) break;
        if (!j_ch(&j, ',')) { j.err = 1; break; } }
      if (j.err) break; }
    else j_skip(&j, 1);
    if (j.err) break;
    if (j_ch(&j, '}')) break;
    if (!j_ch(&j, ',')) { j.err = 1; break; } }
  j_ws(&j); if (!j.err && j.s != j.e) j.err = 1;
  if (j.err) { send_error(i, has_id, id, "bad_json", "not a JSON object of the expected shape"); free(q); return; }
  if (!strcmp(type, "state") && g_gs) {
    free(q); if (!has_id) { send_error(i, 0, 0, "bad_request", "state needs an integer id"); return; }
    send_state(i, id, since); return; }
  if (strcmp(type, "read")) { send_error(i, has_id, id, "unknown_type", type[0] ? (g_gs ? "this server knows read and state" : "this server knows only read") : "no type"); free(q); return; }
  if (!has_id) { send_error(i, 0, 0, "bad_request", "read needs an integer id"); free(q); return; }
  if (!has_ranges || !q->n) { send_error(i, 1, id, "bad_request", "read needs ranges: [[addr, len], ...], at least one"); free(q); return; }
  if (q->n > MAX_RANGES) { send_error(i, 1, id, "too_large", "more ranges than limits.max_ranges"); free(q); return; }
  uint64_t total = 0; for (uint32_t k = 0; k < q->n; k++) { if (!q->len[k]) { send_error(i, 1, id, "bad_request", "a range has length 0"); free(q); return; } total += q->len[k]; }
  if (total > MAX_READ_BYTES) { send_error(i, 1, id, "too_large", "the ranges add up to more than limits.max_read_bytes"); free(q); return; }
  if (g_cl[i].pending >= MAX_PENDING) { send_error(i, 1, id, "busy", "limits.max_pending reads already wait for a frame"); free(q); return; }
  q->data = malloc(total); if (!q->data) { send_error(i, 1, id, "busy", "out of memory"); free(q); return; }
  q->client = i; q->gen = g_cl[i].gen; q->id = id; q->queued_ns = now_ns(); g_cl[i].pending++;
  pthread_mutex_lock(&g_lock);
  Req **t = &g_pending; while (*t) t = &(*t)->next; *t = q;
  pthread_mutex_unlock(&g_lock); }

static void cl_read(int i) {
  Client *c = &g_cl[i];
  if (c->in_cap - c->in_n < 65536) { size_t cap = c->in_cap ? c->in_cap * 2 : 131072; if (cap > MAX_IN + 4 + 65536) cap = MAX_IN + 4 + 65536;
    if (cap > c->in_cap) { uint8_t *q = realloc(c->in, cap); if (!q) { cl_drop(i); return; } c->in = q; c->in_cap = cap; } }
  ssize_t r = recv(c->fd, c->in + c->in_n, c->in_cap - c->in_n, MSG_DONTWAIT);
  if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { cl_drop(i); return; }
  if (r < 0) return;
  c->in_n += (size_t)r;
  size_t off = 0;
  while (c->fd >= 0 && c->in_n - off >= 4) {
    uint32_t L = (uint32_t)c->in[off] | (uint32_t)c->in[off + 1] << 8 | (uint32_t)c->in[off + 2] << 16 | (uint32_t)c->in[off + 3] << 24;
    if (L > MAX_IN) { send_error(i, 0, 0, "too_large", "message longer than limits.max_message: closing"); cl_flush(i); cl_drop(i); return; }
    if (c->in_n - off - 4 < L) break;
    handle(i, (const char *)c->in + off + 4, L); off += 4 + L; }
  if (c->fd >= 0 && off) { memmove(c->in, c->in + off, c->in_n - off); c->in_n -= off; } }

static void accept_one(void) {
  int fd = accept4(g_listen, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK); if (fd < 0) return;
  struct ucred u; socklen_t ul = sizeof u;
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &u, &ul) || u.uid != geteuid()) { close(fd); return; }   /* same user only */
  int i; for (i = 0; i < MAX_CLIENTS && g_cl[i].fd >= 0; i++) {}
  if (i == MAX_CLIENTS) { static const char m[] = "{\"type\":\"error\",\"id\":null,\"code\":\"busy\",\"message\":\"limits.max_clients are connected\"}";
    Buf b = {0}; b_add(&b, m, sizeof m - 1);
    uint8_t h[4] = {(uint8_t)b.n, (uint8_t)(b.n >> 8), 0, 0}; (void)!send(fd, h, 4, MSG_NOSIGNAL | MSG_DONTWAIT); (void)!send(fd, b.p, b.n, MSG_NOSIGNAL | MSG_DONTWAIT); free(b.p); close(fd); return; }
  g_cl[i].fd = fd; send_hello(i); cl_flush(i); }

/* Answers the reads chk_frame has finished. The game thread never wakes this thread (a wake-up can hand the game
   thread's CPU to this one on a busy machine): while any client waits for a read, poll() wakes every millisecond to
   look, so an answer leaves at most 1 ms after its frame. */
static void drain_done(void) {
  static uint32_t w[1000]; uint64_t wf = 0; int ws = 0;
  pthread_mutex_lock(&g_lock); Req *d = g_done; g_done = NULL; g_done_tail = &g_done;
  if (g_stat_ready) { memcpy(w, g_stat, sizeof w); wf = g_stat_frame; g_stat_ready = 0; ws = 1; }
  pthread_mutex_unlock(&g_lock);
  if (!d && !ws) return;
  while (d) { Req *n = d->next; send_read(d); free(d->data); free(d); d = n; }
  if (ws) {
    for (int a = 1; a < 1000; a++) { uint32_t x = w[a]; int b = a; while (b && w[b - 1] > x) { w[b] = w[b - 1]; b--; } w[b] = x; }
    fprintf(stderr, "chk_socket: read service over 1000 frames (to frame %llu): median %.1f us, max %.1f us\n",
            (unsigned long long)wf, (w[499] + w[500]) / 2e3, w[999] / 1e3); }
  for (int i = 0; i < MAX_CLIENTS; i++) if (g_cl[i].fd >= 0) cl_flush(i); }

static void *server(void *u) {
  (void)u;
  for (;;) {
    struct pollfd p[MAX_CLIENTS + 1]; int idx[MAX_CLIENTS + 1], np = 0, waiting = 0;
    p[np].fd = g_listen; p[np].events = POLLIN; idx[np++] = -1;
    for (int i = 0; i < MAX_CLIENTS; i++) if (g_cl[i].fd >= 0) { p[np].fd = g_cl[i].fd; p[np].events = POLLIN | (g_cl[i].out_off < g_cl[i].out_n ? POLLOUT : 0); idx[np++] = i; waiting += g_cl[i].pending; }
    if (poll(p, (nfds_t)np, waiting ? 1 : -1) < 0 && errno != EINTR) return NULL;
    drain_done();
    for (int k = 0; k < np; k++) {
      if (!p[k].revents) continue;
      if (idx[k] == -1) accept_one();
      else { int i = idx[k];
        if (p[k].revents & (POLLERR | POLLHUP | POLLNVAL)) { if (!(p[k].revents & POLLIN)) { cl_drop(i); continue; } }
        if (p[k].revents & POLLIN) cl_read(i);
        if (g_cl[i].fd >= 0) cl_flush(i); } } } }

/* ---------------------------------------------------------------- layer 0 entry points */
static void cleanup(void) { if (g_listen >= 0 && g_path[0]) unlink(g_path); }
static int fail(const char *what) { fprintf(stderr, "chk_socket: %s (errno %d)\n", what, errno); return 1; }
int chk_module_load(const struct chk_runtime_info *info) {
  if (!info || info->abi_version < 1 || info->struct_size < sizeof(struct chk_runtime_info)) return 2;
  g_ri = info;
  g_gs = (GameStateFn)dlsym(RTLD_DEFAULT, "chk_game_state");   /* optional: a runtime without it has no game events */
  for (int i = 0; i < MAX_CLIENTS; i++) g_cl[i].fd = -1;
  const char *x = getenv("XDG_RUNTIME_DIR");
  if (!x || x[0] != '/') { fprintf(stderr, "chk_socket: XDG_RUNTIME_DIR is not set: no socket\n"); return 3; }
  char dir[96]; int k = snprintf(dir, sizeof dir, "%s/%s", x, info->runtime_name);
  if (k < 0 || (size_t)k >= sizeof dir) return 4;
  k = snprintf(g_path, sizeof g_path, "%s/%016llX.sock", dir, (unsigned long long)info->title_id);
  if (k < 0 || (size_t)k >= sizeof g_path) return 4;
  if (mkdir(dir, 0700) && errno != EEXIST) return fail("cannot make the socket folder");
  struct stat st;
  if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 0077)) {
    fprintf(stderr, "chk_socket: %s must be our own folder with mode 0700: no socket\n", dir); return 5; }
  struct sockaddr_un a; memset(&a, 0, sizeof a); a.sun_family = AF_UNIX; memcpy(a.sun_path, g_path, strlen(g_path) + 1);
  if (!lstat(g_path, &st)) {   /* a socket from an earlier run: in use (another game) or stale */
    if (!S_ISSOCK(st.st_mode)) { fprintf(stderr, "chk_socket: %s is not a socket: no socket\n", g_path); return 6; }
    int t = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (t >= 0 && !connect(t, (struct sockaddr *)&a, sizeof a)) { close(t); fprintf(stderr, "chk_socket: %s is in use: no socket\n", g_path); return 7; }
    if (t >= 0) close(t);
    unlink(g_path); }
  g_listen = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (g_listen < 0) return fail("socket");
  mode_t old = umask(0177);
  int rc = bind(g_listen, (struct sockaddr *)&a, sizeof a);
  umask(old);
  if (rc || listen(g_listen, 8)) { fail("bind/listen"); close(g_listen); g_listen = -1; return 8; }
  pthread_t th; pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
  if (pthread_create(&th, &at, server, NULL)) { fail("thread"); return 10; }
  atexit(cleanup);
  fprintf(stderr, "chk_socket: listening on %s\n", g_path);
  return 0; }

/* The game's main thread, once per frame: run every pending read here, so its bytes come from one finished frame.
   It never waits and never wakes another thread: when the server thread holds the lock, new reads wait for the next
   frame and finished ones are kept (g_hold) until a later frame can hand them over; the server thread looks for
   finished reads by itself (drain_done). */
static void hand_over(Req *q) { if (!q) return; *g_done_tail = q; while (q->next) q = q->next; g_done_tail = &q->next; }
static void snap_state(const struct chk_frame_info *f) {
  const struct chk_game_state *g = g_gs();
  if (!g || g->struct_size < sizeof *g || pthread_mutex_trylock(&g_slock)) return;   /* busy: the next frame copies */
  Snap *s = &g_snap; s->ok = 1; s->frame = f->frame; s->run = g->run; s->splits = g->splits;
  s->real_ns = g->real_ns; s->game_ns = g->game_ns; cpy(s->area, sizeof s->area, g->area); cpy(s->room, sizeof s->room, g->room);
  for (uint32_t q = s->seq + 1; g->events && g->event_ring && q <= g->event_seq; q++) {   /* only the new events */
    if (g->event_seq - q >= g->event_ring || g->event_seq - q >= SNAP_EV) continue;
    const struct chk_game_event *e = &g->events[(q - 1) % g->event_ring]; if (e->seq != q) continue;
    s->ev[(q - 1) % SNAP_EV].seq = q; s->ev[(q - 1) % SNAP_EV].frame = e->frame;
    cpy(s->ev[(q - 1) % SNAP_EV].kind, sizeof s->ev[0].kind, e->kind); cpy(s->ev[(q - 1) % SNAP_EV].name, sizeof s->ev[0].name, e->name); }
  s->seq = g->event_seq;
  pthread_mutex_unlock(&g_slock); }
void chk_frame(const struct chk_frame_info *f) {
  uint64_t t0 = now_ns();
  if (g_gs) snap_state(f);
  if (pthread_mutex_trylock(&g_lock)) return;
  Req *q = g_pending; g_pending = NULL;
  hand_over(g_hold); g_hold = NULL;
  pthread_mutex_unlock(&g_lock);
  if (q) {
    for (Req *r = q; r; r = r->next) { size_t off = 0;
      for (uint32_t k = 0; k < r->n; k++) { r->rc[k] = chk_guest_read(r->addr[k], r->data + off, r->len[k]); off += r->len[k]; } }
    uint64_t cost = now_ns() - t0;
    /* CHK_SOCKET_STATS=1: the read service time of each frame that had reads; every 1,000 such frames the server
       thread logs the median and max (the samples are handed over with the reads, or dropped when the lock is busy) */
    static int stats = -1; if (stats < 0) stats = getenv("CHK_SOCKET_STATS") != NULL;
    static uint32_t v[1000]; static int n; int full = 0;
    if (stats) { v[n++] = cost > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)cost; if (n == 1000) { n = 0; full = 1; } }
    for (Req *r = q; r; r = r->next) { r->frame = f->frame; r->time_ns = f->time_ns; r->psl = f->presents_since_last; r->cost_ns = cost; }
    if (!pthread_mutex_trylock(&g_lock)) {
      hand_over(q);
      if (full && !g_stat_ready) { memcpy(g_stat, v, sizeof v); g_stat_frame = f->frame; g_stat_ready = 1; }
      pthread_mutex_unlock(&g_lock); }
    else g_hold = q; } }
