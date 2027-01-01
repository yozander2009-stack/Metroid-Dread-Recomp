/* SwitchRecomp - Copyright 2026 MZ Labs
   Licensed under the Apache License 2.0. See LICENSE.txt and NOTICE.txt;
   any copy or derived work must keep the credit to SwitchRecomp by MZ Labs. */
/* HD rumble: the game's own vibration (svc_hid.c: per side {low amplitude, low Hz, high amplitude, high Hz}) played
   with its frequencies on controllers that can do that, instead of SDL's two fixed-frequency motor strengths:
   - Switch Pro Controller / Joy-Con: rumble-only output report 0x10 (packet counter, 4 bytes left, 4 bytes right),
     encoded as the Switch reverse-engineering notes document (dekuNukem, Nintendo_Switch_Reverse_Engineering,
     rumble_data_table.md: frequency 32*log2(f/10), the piecewise log amplitude curve).
   - DualSense (PS5): its voice coils are driven as sound, two sine waves per side. Over USB through the controller's
     4-channel 48 kHz audio device (channels 3 and 4); over Bluetooth through output report 0x32 (32 stereo frames of
     signed 8-bit samples at 3 kHz per report, CRC32 seeded with 0xA2; layout as documented by egormanga's SAxense).
   - Steam Deck, with [Input] deck_trackpad_rumble=1 (off by default): its trackpad actuators play tones on command
     (feature report 0xEA, MsgTriggerHaptic "tone", per side; SDL's steam/controller_structs.h), the stronger band of
     each side, on top of the grip motors, which keep SDL's normal rumble.
   Pacing, peak merging, the "crisp notes" accent and the DualSense synthesis (x^0.5 curve, 0.8 ceiling, 4 ms
   smoothing, 256-frame slots) follow the measurements and design of RenHDrum by Three-Dola
   (https://github.com/trzz1214/RenHDrum, research notes CC BY 4.0); this is our own C, no RenHDrum code is copied.
   Everything runs on one thread of its own (devices looked for every 5 s, so a controller plugged in later is used).
   With a chosen player 1 controller (controller_index) only that one vibrates (plays_update).
   Other pads keep SDL's rumble; hd_rumble_covers tells the backends which ones this plays. [Input] hd_rumble=0 = off.
   A DualSense is only played here while that can be heard (#43): SDL itself reads it (not Steam Input's stand-in), its
   sound device has 4 channels and isn't muted or turned far down, over Bluetooth it took the last reports. Otherwise it gets
   SDL's rumble, and the log says why (rumble_pad).
   Where RenHDrum itself runs (rumble_ren.c: its library is next to the game), Pro Controllers and DualSense are its, and
   this plays Joy-Con, the Steam Deck's trackpads and what comes through Steam Input. */
#include <math.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <wchar.h>
#include <stdbool.h>
#include "rt.h"
#include "sdl3.h"
#include "rumble_ren.h"

typedef struct HidInfo {   /* SDL_hid_device_info (SDL3) */
    char* path; unsigned short vendor_id, product_id; wchar_t* serial_number; unsigned short release_number;
    wchar_t* manufacturer_string; wchar_t* product_string; unsigned short usage_page, usage;
    int interface_number, interface_class, interface_subclass, interface_protocol;
    int bus_type;   /* SDL_hid_bus_type: 1 USB, 2 Bluetooth */
    struct HidInfo* next;
} HidInfo;
static HidInfo* (*hdr_enum)(unsigned short, unsigned short);
static void (*hdr_free)(HidInfo*);
static void* (*hdr_open)(const char*);
static int (*hdr_write)(void*, const unsigned char*, size_t);
static int (*hdr_feature)(void*, const unsigned char*, size_t);
static void (*hdr_close)(void*);
typedef struct { int format, channels, freq; } SdlSpec;   /* SDL_AudioSpec (SDL3) */
static bool (*sa_init)(u32);
static u32* (*sa_list)(int*);
static const char* (*sa_name)(u32);
static void* (*sa_open)(u32, const SdlSpec*, void (*)(void*, void*, int, int), void*);
static bool (*sa_resume)(void*);
static bool (*sa_put)(void*, const void*, int);
static void (*sa_free)(void*);
static bool (*sa_format)(u32, SdlSpec*, int*);

int g_opt_hd_rumble = 1;   /* ini [Input] hd_rumble */
int g_opt_deck_pads = 0;   /* ini [Input] deck_trackpad_rumble: Steam Deck trackpads on top of the grip motors */
typedef struct { float al, fl, ah, fh; } Side;
enum { K_SWITCH, K_DS_BT, K_DS_USB, K_DECK };
#define HD_MAX 6
typedef struct {
    void* h; int kind, bt, len, plays; unsigned short pid; char* path;
    u8 counter, last[8]; u64 sent_ns, tok_ns; float tokens; int sounding, crisp[2]; Side pend[2];   /* Switch */
    u64 next_ns, quiet_ns; u8 seq, cnt;                                                              /* DualSense BT */
    int fails;                                                                                       /* ... writes refused in a row */
    u64 deck_ns; int deck_f[2], deck_db[2];                                                          /* Steam Deck */
} Dev;
static Dev g_dev[HD_MAX];
static int g_ndev;
static volatile u32 g_cov[HD_MAX];   /* the DualSense that play, by path (path_hash) */
static volatile int g_cover;   /* 1 Nintendo, 2 DualSense, 4 Steam Deck: SDL rumble skipped on those pads */
static void* (*g_sym)(const char*);
static volatile int g_started;
static u64 g_sent;   /* reports / commands that went out (the log says it every 5 s while it changes) */

/* ------------------------------------------------------------------ Switch encoding */
/* one band pair (one side) -> 4 bytes. amp 0..1, frequencies in Hz */
static void hd_encode(const float* v, u8* o) {
    float al = v[0], fl = v[1], ah = v[2], fh = v[3];
    if (!(al > 0.001f) && !(ah > 0.001f)) { o[0] = 0x00; o[1] = 0x01; o[2] = 0x40; o[3] = 0x40; return; }   /* neutral */
    if (!(fl > 0)) fl = 160.f;
    if (!(fh > 0)) fh = 320.f;
    if (fl < 41.f) fl = 41.f; if (fl > 626.f) fl = 626.f;
    if (fh < 82.f) fh = 82.f; if (fh > 1252.f) fh = 1252.f;
    int el = (int)lrintf(log2f(fl / 10.f) * 32.f), eh = (int)lrintf(log2f(fh / 10.f) * 32.f);
    unsigned hf = (unsigned)(eh - 0x60) * 4u;   /* 9 bits */
    unsigned lf = (unsigned)(el - 0x40) & 0x7F; /* 7 bits */
    int a[2]; float in[2] = {ah, al};
    for (int k = 0; k < 2; k++) {
        float x = in[k] > 1.f ? 1.f : in[k];
        int e;
        if (!(x > 0.001f)) e = 0;
        else if (x > 0.23f) e = (int)lrintf(log2f(x * 8.7f) * 32.f);
        else if (x > 0.12f) e = (int)lrintf(log2f(x * 17.f) * 16.f);
        else e = (int)lrintf(4.f * log2f(x / 0.0085f));   /* the table's low end: code 1 ~ 0.010, code 16 ~ 0.117 */
        if (e < (x > 0.001f ? 1 : 0)) e = x > 0.001f ? 1 : 0;   /* a weak effect stays felt */
        if (e > 100) e = 100;
        a[k] = e;
    }
    unsigned hf_amp = (unsigned)a[0] * 2u;              /* high band amplitude: 7 bits, shifted */
    unsigned lf_amp = (unsigned)a[1] / 2u + 0x40u;      /* low band amplitude: its low bit goes to bit 7 of byte 2 */
    o[0] = (u8)(hf & 0xFF);
    o[1] = (u8)(hf_amp | ((hf >> 8) & 1));
    o[2] = (u8)(lf | ((a[1] & 1) ? 0x80 : 0));
    o[3] = (u8)(lf_amp & 0xFF);
}

static int side_silent(const Side* s) { return !(s->al > 0.001f) && !(s->ah > 0.001f); }
static float side_level(const Side* s) { return s->al + s->ah; }

/* crisp notes (RenHDrum): a note's start is played +3 dB for 10 ms, then -3 dB for `dip` 5 ms slots, then as the game
   sent it; an actuator at rest is slow to start, so this keeps short notes and clicks distinct. n = slots since the start */
static float crisp_gain(int n, int dip) { return n < 0 ? 1.f : n < 2 ? 1.41f : n < 2 + dip ? 0.71f : 1.f; }
static Side crisp_apply(const Side* s, float g) {
    Side r = *s; if (g == 1.f) return r;
    r.al = s->al * g > 1.f ? 1.f : s->al * g; r.ah = s->ah * g > 1.f ? 1.f : s->ah * g;
    if (g > 1.f) { float lim = s->al + s->ah > 1.f ? s->al + s->ah : 1.f, sum = r.al + r.ah; if (sum > lim) { r.al *= lim / sum; r.ah *= lim / sum; } }
    return r;
}
static int g_crisp = 1;

static int sw_write(Dev* d, const u8* data) {
    u8 r[64]; memset(r, 0, sizeof r);
    r[0] = 0x10; r[1] = (u8)(d->counter++ & 0x0F); g_sent++;
    if (d->pid == 0x2007) { memcpy(r + 2, data + 4, 4); memcpy(r + 6, data + 4, 4); }       /* right Joy-Con: the right side */
    else if (d->pid == 0x2006) { memcpy(r + 2, data, 4); memcpy(r + 6, data, 4); }          /* left Joy-Con: the left side */
    else memcpy(r + 2, data, 8);                                                             /* Pro Controller: both */
    if (!d->len) {   /* Bluetooth takes 49-byte reports, USB 64: whichever the device accepts */
        if (hdr_write(d->h, r, 49) >= 0) { d->len = 49; return 1; }
        if (hdr_write(d->h, r, 64) >= 0) { d->len = 64; return 1; }
        return 0;
    }
    return hdr_write(d->h, r, (size_t)d->len) >= 0;
}

/* pacing (RenHDrum's measurements): USB takes a report every 15 ms; refreshed every 50 ms while something plays.
   Bluetooth is half duplex, and a report per game frame crowds out the controller's input reports (input lag,
   disconnects): at most a 3-report burst refilled every 45 ms, 20 ms apart, a steady effect refreshed every 150 ms.
   A stop goes out at once. Between reports the strongest value per side is kept, so a short pulse is not lost */
static int sw_tick(Dev* d, const Side cur[2], u64 now) {
    for (int s = 0; s < 2; s++) if (side_level(&cur[s]) > side_level(&d->pend[s])) d->pend[s] = cur[s];
    u64 since = now - d->sent_ns;
    if (d->bt) { d->tokens += (float)(now - d->tok_ns) / 45e6f; if (d->tokens > 3.f) d->tokens = 3.f; d->tok_ns = now; }
    if (side_silent(&cur[0]) && side_silent(&cur[1]) && side_silent(&d->pend[0]) && side_silent(&d->pend[1])) {
        if (d->sounding == 1 || (d->sounding == 2 && since > 60000000ull)) {   /* neutral, and once more 60 ms later */
            static const u8 z[8] = {0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40};
            if (!sw_write(d, z)) return 0;
            memcpy(d->last, z, 8); d->sent_ns = now; d->sounding = d->sounding == 1 ? 2 : 0; d->crisp[0] = d->crisp[1] = -1;
        }
        return 1;
    }
    u8 data[8]; Side out[2];
    for (int s = 0; s < 2; s++) {
        int n = side_silent(&d->pend[s]) ? -1 : d->crisp[s] < 0 ? 0 : d->crisp[s];
        out[s] = g_crisp ? crisp_apply(&d->pend[s], crisp_gain(n < 0 ? -1 : n * 3, d->bt ? 0 : 6)) : d->pend[s];   /* a report = 3 slots */
        hd_encode(&out[s].al, data + 4 * s);
    }
    int changed = memcmp(data, d->last, 8) != 0 || d->sounding != 1;
    int due = changed ? since >= (d->bt ? 20000000ull : 15000000ull) && (!d->bt || d->tokens >= 1.f)
                      : since >= (d->bt ? 150000000ull : 50000000ull);
    if (!due) return 1;
    if (!sw_write(d, data)) return 0;
    if (d->bt && changed) d->tokens -= 1.f;
    memcpy(d->last, data, 8); d->sent_ns = now; d->sounding = 1;
    for (int s = 0; s < 2; s++) { d->crisp[s] = side_silent(&d->pend[s]) ? -1 : d->crisp[s] < 0 ? 1 : d->crisp[s] + (d->crisp[s] < 9); d->pend[s] = cur[s]; }
    return 1;
}

/* ------------------------------------------------------------------ DualSense synthesis */
typedef struct { double ph[2]; float a[2], f[2]; } Voice;
typedef struct { Voice v[2]; Side slot[2]; int crisp[2], left; } Dsp;
#define DS_RATE 48000
static const float k_ds_ceiling = 0.8f, k_ds_smooth = 0.0051948f;   /* 1 - exp(-1000 / (48000 * 4 ms)) */
static Side ds_shape(Side s) {   /* the game's amplitudes -> drive levels: x^0.5, both bands together at most 1 */
    s.al = s.al > 0 ? sqrtf(s.al > 1 ? 1 : s.al) : 0; s.ah = s.ah > 0 ? sqrtf(s.ah > 1 ? 1 : s.ah) : 0;
    if (s.al + s.ah > 1.f) { float k = 1.f / (s.al + s.ah); s.al *= k; s.ah *= k; }
    s.fl = s.fl > 0 ? (s.fl < 20 ? 20 : s.fl > 1000 ? 1000 : s.fl) : 160.f;
    s.fh = s.fh > 0 ? (s.fh < 20 ? 20 : s.fh > 1000 ? 1000 : s.fh) : 320.f;
    return s;
}
static void dsp_init(Dsp* d) { memset(d, 0, sizeof *d); for (int s = 0; s < 2; s++) { d->v[s].f[0] = 160; d->v[s].f[1] = 320; d->crisp[s] = -1; } }
/* frames of 48 kHz into out[frame*stride + ch[side]]; the targets are taken once per 256-frame slot (5.3 ms) */
static void dsp_fill(Dsp* d, const volatile Side* tgt, float* out, int frames, int stride, const int ch[2]) {
    for (int i = 0; i < frames; i++) {
        if (!d->left) {
            for (int s = 0; s < 2; s++) {
                Side raw = {tgt[s].al, tgt[s].fl, tgt[s].ah, tgt[s].fh};
                if (side_silent(&raw)) d->crisp[s] = -1;
                else { if (d->crisp[s] < 0) d->crisp[s] = 0;
                       if (g_crisp) raw = crisp_apply(&raw, crisp_gain(d->crisp[s], 6));
                       if (d->crisp[s] < 8) d->crisp[s]++; }
                d->slot[s] = ds_shape(raw);
            }
            d->left = 256;
        }
        d->left--;
        for (int s = 0; s < 2; s++) {
            Voice* v = &d->v[s]; const Side* t = &d->slot[s];
            v->a[0] += (t->al - v->a[0]) * k_ds_smooth; v->a[1] += (t->ah - v->a[1]) * k_ds_smooth;
            v->f[0] += (t->fl - v->f[0]) * k_ds_smooth; v->f[1] += (t->fh - v->f[1]) * k_ds_smooth;
            v->ph[0] += v->f[0] / (double)DS_RATE; if (v->ph[0] >= 1) v->ph[0] -= 1;
            v->ph[1] += v->f[1] / (double)DS_RATE; if (v->ph[1] >= 1) v->ph[1] -= 1;
            double x = v->a[0] * sin(6.283185307179586 * v->ph[0]) + v->a[1] * sin(6.283185307179586 * v->ph[1]);
            if (x > 1) x = 1; if (x < -1) x = -1;
            out[i * stride + ch[s]] = (float)(x * k_ds_ceiling);
        }
    }
}
static volatile Side g_ds_tgt[2]; static const Side g_none[2] = {{0, 160, 0, 320}, {0, 160, 0, 320}};
static volatile int g_ds_usb_on;   /* the USB DualSense is one that plays */
static Dsp g_ds_bt_dsp, g_ds_usb_dsp;

static u32 ds_crc(const u8* p, size_t n) {   /* CRC32 (0xEDB88320) seeded with the 0xA2 HID output header */
    u32 c = 0xFFFFFFFFu;
    for (size_t i = 0; i <= n; i++) { c ^= i == 0 ? 0xA2u : p[i - 1]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
/* one Bluetooth haptics report 0x32 (142 bytes): 10.667 ms of sound. 1 = not silent */
static int ds_bt_build(Dev* d, u8* r) {
    static float pcm[512 * 2]; static const int ch[2] = {0, 1};
    dsp_fill(&g_ds_bt_dsp, g_ds_tgt, pcm, 512, 2, ch);
    memset(r, 0, 142);
    r[0] = 0x32; r[1] = (u8)(d->seq << 4);
    r[2] = 0x11 | 0x80; r[3] = 7; r[4] = 0xFE; r[9] = 64; r[10] = d->cnt;   /* packet 0x11: microphone off, buffer length: 64, as RenHDrum (255 held every rumble back by 85 ms) */
    r[11] = 0x12 | 0x80; r[12] = 64;                                          /* packet 0x12: 32 stereo frames */
    int sig = 0;
    for (int f = 0; f < 32; f++) for (int s = 0; s < 2; s++) {
        float m = 0; for (int k = 0; k < 16; k++) m += pcm[(f * 16 + k) * 2 + s];
        long v = lrintf(m / 16.f * 127.f); if (v > 127) v = 127; if (v < -128) v = -128;
        r[13 + f * 2 + s] = (u8)(int8_t)v; sig |= v != 0;
    }
    u32 c = ds_crc(r, 138); r[138] = (u8)c; r[139] = (u8)(c >> 8); r[140] = (u8)(c >> 16); r[141] = (u8)(c >> 24);
    d->seq = (u8)((d->seq + 1) & 0x0F); d->cnt++;
    return sig;
}
static int ds_bt_stop(Dev* d) {   /* no longer player 1's: one silent report */
    if (!d->next_ns) return 1;
    u8 r[142]; ds_bt_build(d, r); memset(r + 13, 0, 64); d->next_ns = 0; g_sent++;
    u32 c = ds_crc(r, 138); r[138] = (u8)c; r[139] = (u8)(c >> 8); r[140] = (u8)(c >> 16); r[141] = (u8)(c >> 24);
    return hdr_write(d->h, r, sizeof r) >= 0;
}
static int ds_bt_tick(Dev* d, u64 now) {
    int on = !side_silent((const Side*)&g_ds_tgt[0]) || !side_silent((const Side*)&g_ds_tgt[1]);
    if (on) d->quiet_ns = now;
    else if (now - d->quiet_ns > 2000000000ull) { d->next_ns = 0; return 1; }   /* 2 s after the last sound: nothing sent */
    if (!d->next_ns || (now > d->next_ns && now - d->next_ns > 50000000ull)) d->next_ns = now;   /* start, or fell behind */
    if (now < d->next_ns) return 1;
    u8 r[142]; ds_bt_build(d, r);
    d->next_ns += 10666667ull; g_sent++;
    if (hdr_write(d->h, r, sizeof r) >= 0) { d->fails = 0; return 1; }
    return ++d->fails < 3;   /* one lost report is the radio's */
}
/* Bluetooth DualSense that refused reports: SDL's rumble for 10 s, doubled each time up to 5 min, forgotten once it is away */
static struct { char path[300]; u64 until; int n; } g_refused[4];
static int refused(const char* path, u64 now) { for (int i = 0; i < 4; i++) if (!strncmp(g_refused[i].path, path, sizeof g_refused[i].path - 1)) return now < g_refused[i].until; return 0; }
static void refuse(const char* path, u64 now) {
    int at = 0; for (int i = 0; i < 4; i++) { if (!strncmp(g_refused[i].path, path, sizeof g_refused[i].path - 1)) { at = i; break; } if (g_refused[i].until < g_refused[at].until) at = i; }
    if (strncmp(g_refused[at].path, path, sizeof g_refused[at].path - 1)) { snprintf(g_refused[at].path, sizeof g_refused[at].path, "%s", path); g_refused[at].n = 0; }
    int n = g_refused[at].n < 5 ? g_refused[at].n++ : 5; g_refused[at].until = now + (n < 5 ? 10000000000ull << n : 300000000000ull);
}
/* why a DualSense isn't played in HD: by USB [0], by Bluetooth [1]; written by this thread, read by the input poll */
static char g_why_buf[2][2][240]; static volatile int g_why_at[2];
static void why(int bt, const char* fmt, ...) {
    int at = !g_why_at[bt]; va_list ap; va_start(ap, fmt); vsnprintf(g_why_buf[bt][at], sizeof g_why_buf[bt][at], fmt, ap); va_end(ap);
    g_why_at[bt] = at;
}
static void ds_usb_cb(void* u, void* stream, int need, int total) {   /* SDL_AudioStreamCallback: SDL wants `need` more bytes */
    (void)u; (void)total; static const int ch[2] = {2, 3}; static float o[256 * 4];
    while (need > 0) {
        int frames = need / 16; if (frames > 256) frames = 256; if (frames < 1) frames = 1;
        for (int i = 0; i < frames * 4; i++) o[i] = 0;   /* channels 1-2: the speaker / headphones, silent */
        dsp_fill(&g_ds_usb_dsp, g_ds_usb_on ? g_ds_tgt : g_none, o, frames, 4, ch);
        sa_put(stream, o, frames * 16); need -= frames * 16;
    }
}
static void* g_ds_audio; static u32 g_ds_id;   /* the open stream, and SDL's id of its device (a new one after every plug) */
static void ds_usb_close(void) {
    void (*destroy)(void*); *(void**)&destroy = g_sym("SDL_DestroyAudioStream");
    if (g_ds_audio && destroy) destroy(g_ds_audio);
    g_ds_audio = NULL;
}
static int ds_usb_gone(void) {   /* unplugged, perhaps plugged in again: the stream's device is no longer listed */
    int n = 0, have = 0; if (!g_ds_audio) return 0;
    u32* ids = sa_list(&n); if (!ids) return 0;
    for (int i = 0; i < n; i++) if (ids[i] == g_ds_id) have = 1;
    sa_free(ids); return !have;
}
static int sa_ready(void) {
    static int ok; if (ok) return 1;
    *(void**)&sa_init = g_sym("SDL_InitSubSystem"); *(void**)&sa_list = g_sym("SDL_GetAudioPlaybackDevices");
    *(void**)&sa_name = g_sym("SDL_GetAudioDeviceName"); *(void**)&sa_open = g_sym("SDL_OpenAudioDeviceStream");
    *(void**)&sa_resume = g_sym("SDL_ResumeAudioStreamDevice"); *(void**)&sa_put = g_sym("SDL_PutAudioStreamData");
    *(void**)&sa_free = g_sym("SDL_free"); *(void**)&sa_format = g_sym("SDL_GetAudioDeviceFormat");
    return ok = sa_init && sa_list && sa_name && sa_open && sa_resume && sa_put && sa_free && sa_format && sa_init(0x10);
}
/* can a USB DualSense's sound device be felt? Its SDL id, or 0 and the reason (why). Fewer than 4 channels (set to stereo
   in Windows, a Linux profile without the back pair): SDL would mix the voice coils' sound into the speaker's. Muted or
   turned far down, on the device or for the game (Windows): the coils follow that volume, and below a quarter of full
   strength the game's weak effects can't be felt. RenHDrum checks the channels itself, not the volume: hd_ds_usb_silent is for it (rumble_ren.c) */
static volatile int g_ds_silent; int hd_ds_usb_silent(void) { return g_ds_silent; }
static u32 ds_usb_find(void) {
    extern int audio_device_gain(const char* name, float* gain);   /* audio.c, Windows: 1 = known; 0..1, 0 = muted */
    int n = 0, silent = 0; u32 id = 0, *ids = sa_ready() ? sa_list(&n) : NULL;
    static float had = -1; static u32 had_id;
    why(0, ids ? "its sound device is not there (disabled, or not ready yet)" : "SDL can't list the sound devices");
    for (int i = 0; ids && i < n && !id; i++) {
        const char* nm = sa_name(ids[i]); SdlSpec f = {0, 0, 0}; float gain = 1;
        if (!nm || (!strstr(nm, "DualSense") && !strstr(nm, "Wireless Controller"))) continue;
        if (!sa_format(ids[i], &f, NULL) || f.channels < 4) { why(0, "its sound device \"%s\" is set to %d channels, HD rumble needs 4", nm, f.channels); continue; }
        int known_gain = audio_device_gain(nm, &gain);
        if (known_gain && gain < 0.25f) { silent = 1; why(0, gain > 0 ? "its sound device \"%s\" is turned down (%.0f%% of full strength)" : "its sound device \"%s\" is muted", nm, gain * 100); continue; }
        id = ids[i];
        if (known_gain && (id != had_id || fabsf(gain - had) > 0.1f)) { had = gain; had_id = id; LOG("input: the DualSense's sound device \"%s\": %d channels, at %.0f%% of full strength\n", nm, f.channels, gain * 100); }
    }
    if (ids) sa_free(ids);
    if (id) silent = 0, why(0, "not ready yet");
    g_ds_silent = silent; return id;
}
static int ds_usb_open(void) {   /* the controller's own audio device: 4 channels, voice coils on 3 and 4 */
    u32 id = ds_usb_find(); if (g_ds_audio && id == g_ds_id) return 1;   /* not there yet (Windows adds it after the controller): tried at every scan */
    if (g_ds_audio) ds_usb_close();
    if (!id) return 0;
    SdlSpec want = {0x8120, 4, DS_RATE};   /* SDL_AUDIO_F32 */
    dsp_init(&g_ds_usb_dsp);
    g_ds_audio = sa_open(id, &want, ds_usb_cb, NULL);
    if (!g_ds_audio) { const char* (*err)(void); *(void**)&err = g_sym("SDL_GetError"); why(0, "its sound device did not open (%s)", err ? err() : "?"); return 0; }
    sa_resume(g_ds_audio); g_ds_id = id;
    LOG("input: DualSense haptics through its sound device\n");
    return 1;
}

/* ------------------------------------------------------------------ Steam Deck trackpads */
static int deck_cmd(Dev* d, int side, int on, int freq, int db, int ms) {
    u8 r[65]; memset(r, 0, sizeof r);
    r[1] = 0xEA; r[2] = 19;   /* ID_TRIGGER_HAPTIC_CMD, sizeof MsgTriggerHaptic */
    r[3] = (u8)side; r[4] = on ? 3 : 0; r[5] = 0; r[6] = (u8)(int8_t)db;   /* side 1 L / 2 R, cmd 3 = tone, intensity, dB */
    r[7] = (u8)freq; r[8] = (u8)(freq >> 8); r[9] = (u8)ms; r[10] = (u8)(ms >> 8);
    g_sent++;
    return hdr_feature(d->h, r, sizeof r) >= 0;
}
/* each side plays its stronger band as a tone: sent when it changes (10 ms apart at most), refreshed every 100 ms with
   a 250 ms length, so it ends by itself if we stop; switched off when the game stops */
static int deck_tick(Dev* d, const Side cur[2], u64 now) {
    if (now - d->deck_ns < 10000000ull) return 1;
    for (int s = 0; s < 2; s++) {
        const Side* v = &cur[s]; float pl = v->al > 0 ? sqrtf(v->al) : 0, ph = v->ah > 0 ? sqrtf(v->ah) : 0;
        float p = pl > ph ? pl : ph, f = pl > ph ? (v->fl > 0 ? v->fl : 160) : (v->fh > 0 ? v->fh : 320);
        int fq = 0, db = 0;
        if (p > 0.03f) { fq = (int)(f < 40 ? 40 : f > 1000 ? 1000 : f); db = (int)lrintf(20.f * log10f(p > 1 ? 1 : p)); if (db < -30) db = -30; }
        if (fq == d->deck_f[s] && db == d->deck_db[s] && (!fq || now - d->deck_ns < 100000000ull)) continue;
        if (!deck_cmd(d, s + 1, fq != 0, fq, db, 250)) return 0;
        d->deck_f[s] = fq; d->deck_db[s] = db; d->deck_ns = now;
    }
    return 1;
}

/* ------------------------------------------------------------------ devices and the thread */
static int path_bt(const HidInfo* i) {
    if (i->bus_type == 2) return 1;   /* SDL_HID_API_BUS_BLUETOOTH */
#ifdef _WIN32
    return i->path && (strstr(i->path, "00001124-0000-1000-8000-00805f9b34fb") || strstr(i->path, "00001124-0000-1000-8000-00805F9B34FB"));
#else
    const char* b = i->path ? strrchr(i->path, '/') : NULL; if (!b) return i->interface_number < 0;
    char p[128]; snprintf(p, sizeof p, "/sys/class/hidraw/%s/device/uevent", b + 1);
    FILE* f = fopen(p, "r"); if (!f) return 0;
    char line[160]; int bt = 0; while (fgets(line, sizeof line, f)) if (!strncmp(line, "HID_ID=0005:", 12)) bt = 1;
    fclose(f); return bt;
#endif
}
static int known(const char* path) { for (int i = 0; i < g_ndev; i++) if (g_dev[i].path && !strcmp(g_dev[i].path, path)) return 1; return 0; }
/* player 1's controller (sdl3.c sdl3_player1): with one chosen only its device plays. SDL and this list name a device by
   the same HID path; where SDL reads the pad another way (Linux evdev, a Joy-Con pair) its model tells, if there is just
   one of it. Two USB DualSense: which sound device is whose isn't known. Those keep SDL's rumble */
static Sdl3Player1 g_p1; static int g_p1_ver;
static int same_path(const char* a, const char* b, int n) {   /* no case: Windows writes one path both ways */
    for (int i = 0; i < n; i++) { int x = (u8)a[i], y = (u8)b[i]; if (x >= 'A' && x <= 'Z') x += 32; if (y >= 'A' && y <= 'Z') y += 32; if (x != y) return 0; if (!x) break; }
    return 1;
}
static void plays_update(void) {
    int usb = 0; for (int i = 0; i < g_ndev; i++) usb += g_dev[i].kind == K_DS_USB;
    g_ds_usb_on = !g_p1.on && usb == 1;
    for (int i = 0; i < g_ndev; i++) {
        Dev* d = &g_dev[i]; unsigned v = g_p1.model >> 16, p = g_p1.model & 0xFFFF;
        if (!g_p1.on) { d->plays = d->kind != K_DS_USB || usb == 1; continue; }
        if (d->kind == K_DECK) { d->plays = v == 0x28DE; continue; }   /* the Deck's own controls, or Steam Input's pad for them */
        int same = d->kind == K_SWITCH ? v == 0x057E && (d->pid == p || (g_p1.type == 13 && d->pid != 0x2009)) : v == 0x054C && d->pid == p;
        if (same && same_path(g_p1.path, d->path, 8)) same = same_path(g_p1.path, d->path, sizeof g_p1.path);   /* both \\?\hid#... or /dev/hidraw...: exact */
        else for (int k = 0; k < g_ndev && same; k++) if (k != i && g_dev[k].pid == d->pid) same = 0;
        d->plays = same && (d->kind != K_DS_USB || usb == 1);
        if (d->plays && d->kind == K_DS_USB) g_ds_usb_on = 1;
    }
}
static u32 path_hash(const char* p) { u32 h = 2166136261u; for (; *p; p++) h = (h ^ (u8)(*p >= 'A' && *p <= 'Z' ? *p + 32 : *p)) * 16777619u; return h ? h : 1; }
static void cover_update(void) {
    plays_update();
    for (int i = 0; i < HD_MAX; i++) g_cov[i] = i < g_ndev && g_dev[i].plays && g_dev[i].kind <= K_DS_USB && g_dev[i].kind != K_SWITCH ? path_hash(g_dev[i].path) : 0;
    int c = 0; for (int i = 0; i < g_ndev; i++) if (g_dev[i].plays) c |= g_dev[i].kind == K_SWITCH ? 1 : g_dev[i].kind == K_DECK ? 4 : 2;
    g_cover = c;
}
static void drop(int i, const char* how);
static int ren_has(const Dev* d) { return rumble_ren_owns(d->kind == K_SWITCH ? 0x057E : d->kind == K_DECK ? 0x28DE : 0x054C, d->pid); }
/* a DualSense is HD's only where SDL reads it itself. Behind Steam Input, Steam writes to it as well, and its reports can
   switch the voice coils' sound off: the rumble goes to Steam's stand-in. SDL lists none (HidHide): the same */
static int ds_ours(void) {
    int seen = sdl3_dualsense(); if (seen & 1) return 1;
    for (int bt = 0; bt < 2; bt++) why(bt, seen & 2 ? "Steam Input has it" : "SDL does not list it as a controller");
    return 0;
}
/* one maker's devices only: listing every HID device asks each for its names, and this thread also plays the rumble */
static void scan(unsigned short vendor) {
    int ds = vendor == 0x054C && ds_ours(), bt_seen = 0;
    if (vendor == 0x054C && ds_usb_gone()) { for (int i = g_ndev - 1; i >= 0; i--) if (g_dev[i].kind == K_DS_USB) drop(i, "its sound device is gone"); ds_usb_close(); }
    HidInfo* list = hdr_enum(vendor, 0);
    for (int i = g_ndev - 1; i >= 0; i--) {   /* unplugged while nothing played: no failed write says so (USB DualSense: never) */
        int here = (g_dev[i].kind == K_SWITCH ? 0x057E : g_dev[i].kind == K_DECK ? 0x28DE : 0x054C) != vendor;
        for (HidInfo* k = list; k && !here; k = k->next) here = k->path && g_dev[i].path && !strcmp(k->path, g_dev[i].path);
        if (!here || ren_has(&g_dev[i])) drop(i, here ? "RenHDrum plays it" : "it is gone");
        else if (vendor == 0x054C && !ds) drop(i, g_why_buf[0][g_why_at[0]]);
    }
    if (vendor == 0x054C) {   /* a USB DualSense's sound device, whoever plays it: still loud enough? */
        int usb = 0; for (HidInfo* k = list; k; k = k->next) { int x = k->product_id == 0x0CE6 || k->product_id == 0x0DF2, b = x && path_bt(k); usb |= x && !b; bt_seen |= b; }
        if (!usb) g_ds_silent = 0;
        else if (ds && !ds_usb_find()) for (int i = g_ndev - 1; i >= 0; i--) if (g_dev[i].kind == K_DS_USB) drop(i, g_why_buf[0][g_why_at[0]]);
        if (!bt_seen) memset(g_refused, 0, sizeof g_refused);
    }
    if (vendor == 0x054C) { int usb = 0; for (int i = 0; i < g_ndev; i++) usb |= g_dev[i].kind == K_DS_USB; if (!usb && g_ds_audio) ds_usb_close(); }
    for (HidInfo* i = list; i && g_ndev < HD_MAX; i = i->next) {
        int kind = -1; unsigned short v = i->vendor_id, p = i->product_id;
        if (v == 0x057E && (p == 0x2009 || p == 0x2006 || p == 0x2007)) kind = K_SWITCH;            /* Pro Controller, Joy-Con L / R */
        else if (v == 0x054C && (p == 0x0CE6 || p == 0x0DF2)) kind = path_bt(i) ? K_DS_BT : K_DS_USB;   /* DualSense, DualSense Edge */
        else if (v == 0x28DE && p == 0x1205 && i->interface_number == 2 && hdr_feature && g_opt_deck_pads) kind = K_DECK;  /* Steam Deck */
        if (kind < 0 || !i->path || known(i->path) || (kind != K_DECK && !g_opt_hd_rumble)) continue;
        if (rumble_ren_owns(v, p)) continue;
        if ((kind == K_DS_USB || kind == K_DS_BT) && !ds) continue;
        if (kind == K_DS_USB && !ds_usb_open()) continue;
        if (kind == K_DS_BT && refused(i->path, plat_ns())) continue;
        void* h = kind == K_DS_USB ? NULL : hdr_open(i->path);
        if (kind == K_DS_BT && !h) why(1, "its device can't be opened (on Linux: no permission for /dev/hidraw)");
        if (kind != K_DS_USB && !h) continue;
        Dev* d = &g_dev[g_ndev++]; memset(d, 0, sizeof *d);
        d->h = h; d->kind = kind; d->pid = p; d->bt = kind == K_DS_BT || (kind == K_SWITCH && path_bt(i)); d->path = strdup(i->path);
        d->crisp[0] = d->crisp[1] = -1; d->tok_ns = plat_ns(); d->tokens = 3.f;
        if (kind == K_DS_BT) {   /* a silent report first: one that refuses it keeps SDL's rumble */
            dsp_init(&g_ds_bt_dsp); d->next_ns = 1;
            if (!ds_bt_stop(d)) { why(1, "it refused the Bluetooth report"); refuse(i->path, plat_ns()); hdr_close(h); free(d->path); g_ndev--; continue; }
        }
        LOG("input: HD rumble on %s%s\n", kind == K_SWITCH ? (p == 0x2009 ? "a Switch Pro Controller" : p == 0x2006 ? "a Joy-Con (L)" : "a Joy-Con (R)")
            : kind == K_DECK ? "the Steam Deck's trackpads" : "a DualSense", d->bt ? " (Bluetooth)" : kind == K_DECK ? "" : " (USB)");
    }
    if (list) hdr_free(list);
    cover_update();
}
static void drop(int i, const char* how) {
    LOG("input: HD rumble lets go of %s: %s\n", g_dev[i].kind == K_SWITCH ? "a Nintendo controller" : g_dev[i].kind == K_DECK ? "the trackpads" : "a DualSense", how);
    if (g_dev[i].h) hdr_close(g_dev[i].h);
    free(g_dev[i].path);
    g_dev[i] = g_dev[--g_ndev]; cover_update();
}
static void hd_thread(void* a) {
    (void)a; plat_diag_role("hd-rumble");
    static const unsigned short maker[3] = {0x057E, 0x054C, 0x28DE};   /* Nintendo, Sony, Valve (the Deck's trackpads) */
    u64 last_scan = 0, loud = 0; int next = 0;
    while (!rumble_ren_ready()) plat_sleep_ns(5000000);   /* who plays what is known after it loaded */
    for (;;) {
        u64 now = plat_ns();
        /* all makers at the start, then one every 2.5 s, not in the middle of a rumble (unless that lasts 15 s) */
        { static int seen; int k = sdl3_dualsense(); if (k != seen) { seen = k; last_scan = 0; next = 0; } }   /* a DualSense came or went */
        for (int i = 0; i < g_ndev; i++) if (ren_has(&g_dev[i])) { last_scan = 0; next = 0; }   /* RenHDrum plays it from now on: let go at once */
        if (!last_scan || (now - last_scan > 2500000000ull && (now - loud > 500000000ull || now - last_scan > 15000000000ull))) {
            int first = !last_scan; do { scan(maker[next]); next = (next + 1) % (g_opt_deck_pads ? 3 : 2); } while (first && next); last_scan = now;
            static u64 said; if (!next && g_sent != said) { LOG("hd rumble: %llu reports sent so far\n", (unsigned long long)g_sent); said = g_sent; } }
        { int v = sdl3_player1_info(g_p1_ver, &g_p1); if (v != g_p1_ver) { g_p1_ver = v; cover_update(); } }
        extern int hid_rumble_hd(float v[2][4]);
        float v[2][4]; hid_rumble_hd(v);
        Side cur[2]; for (int s = 0; s < 2; s++) { cur[s].al = v[s][0]; cur[s].fl = v[s][1]; cur[s].ah = v[s][2]; cur[s].fh = v[s][3]; }
        for (int s = 0; s < 2; s++) g_ds_tgt[s] = cur[s];
        if (!side_silent(&cur[0]) || !side_silent(&cur[1])) loud = now;
        for (int i = 0; i < g_ndev; i++) {
            Dev* d = &g_dev[i]; int ok = 1; const Side* c = d->plays ? cur : g_none;   /* not player 1's: a stop, then nothing */
            if (!d->plays) memset(d->pend, 0, sizeof d->pend);
            if (d->kind == K_SWITCH) ok = sw_tick(d, c, now);
            else if (d->kind == K_DS_BT) ok = d->plays ? ds_bt_tick(d, now) : ds_bt_stop(d);
            else if (d->kind == K_DECK) ok = deck_tick(d, c, now);
            if (!ok) { if (d->kind == K_DS_BT) { refuse(d->path, now); why(1, "it refused the Bluetooth reports"); } drop(i, "it did not take a report"); i--; }
        }
        plat_sleep_ns(g_ndev ? 1000000 : 20000000);
    }
}

/* the backend's SDL3 symbol lookup (sdl3_sym); starts the thread once */
int hd_rumble_open(void* (*sym)(const char*)) {
    if (g_started) return g_cover != 0;
    g_started = 1;
    rumble_ren_start();
    if ((!g_opt_hd_rumble && !g_opt_deck_pads) || getenv("SWR_NO_HD_RUMBLE")) return 0;   /* the trackpads have a setting of their own */
    if (getenv("SWR_HD_NO_CRISP")) g_crisp = 0;
    g_sym = sym;
    *(void**)&hdr_enum = sym("SDL_hid_enumerate"); *(void**)&hdr_free = sym("SDL_hid_free_enumeration");
    *(void**)&hdr_open = sym("SDL_hid_open_path"); *(void**)&hdr_write = sym("SDL_hid_write"); *(void**)&hdr_close = sym("SDL_hid_close");
    *(void**)&hdr_feature = sym("SDL_hid_send_feature_report");
    if (!hdr_enum || !hdr_free || !hdr_open || !hdr_write || !hdr_close) return 0;
    plat_thread(hd_thread, NULL, 256 * 1024);
    return 0;
}
void hd_rumble_send(void) {}   /* the thread does it */
int hd_rumble_active(void) { return g_cover != 0; }
/* 1 = HD rumble plays this SDL pad (SDL_GameControllerType), so the backend sends it no SDL rumble. The Steam Deck's
   grip motors always keep SDL's rumble: its trackpads only add to it */
int hd_rumble_covers(int type, const char* name) {
    (void)name; int c = g_cover;
    if ((c & 1) && ((type == 5 && !rumble_ren_owns(0x057E, 0x2009)) || type == 11 || type == 12 || type == 13)) return 1;
    if ((c & 2) && type == 7) return 1;
    return 0;
}

/* the backends' rumble for one pad: SDL's, unless HD rumble plays it. What each pad gets is in the log at its first rumble
   and when it changes, with the reason a DualSense isn't in HD: one log answers "it doesn't rumble" (#43) */
void rumble_pad(SdlPad* g, unsigned short lo, unsigned short hi) {
    int t = sdl3_type(g), steam = sdl3_via_steam(g), on = lo || hi;
    int how = rumble_ren_covers(g) ? 2 : hd_rumble_covers(t, NULL) && !(t == 7 && steam) ? 1 : 0;
    if (how == 1 && t == 7) {   /* this DualSense, not another one (SDL may read it through Linux's own driver: no HID path then) */
        const char* p = sdl3_path(g); int is = !p || !strncmp(p, "/dev/input", 10);
        for (int i = 0; i < HD_MAX && !is; i++) is = g_cov[i] && g_cov[i] == path_hash(p);
        how = is;
    }
    if (!how && !sdl3_rumble(g, lo, hi, on ? 250 : 0) && on) how = 3;
    static struct { SdlPad* g; unsigned id; int how; } was[8]; static int next, lines; int k = 0;
    if (!on || lines >= 40) return;
    unsigned id = sdl3_id(g); while (k < 8 && !(was[k].g == g && was[k].id == id)) k++;
    if (k < 8 && was[k].how == how) return;
    if (k == 8) { k = next; next = (next + 1) % 8; }
    was[k].g = g; was[k].id = id; was[k].how = how; lines++;
    const char* nm = sdl3_name(g); int c = sdl3_wireless(g), bt = c > 0 || (c < 0 && g_why_buf[1][g_why_at[1]][0]); char no[300] = "";
    if (how == 0 && t == 7) snprintf(no, sizeof no, ". Not HD: %s", !g_opt_hd_rumble ? "it is off in the settings" : steam ? "Steam Input has it" : g_why_buf[bt][g_why_at[bt]][0] ? g_why_buf[bt][g_why_at[bt]] : "not ready yet");
    if (how == 3) { const char* (*err)(void); *(void**)&err = sdl3_sym("SDL_GetError"); snprintf(no, sizeof no, " (%s)", err ? err() : "?"); }
    LOG("input: rumble on \"%s\" (%s%s): %s%s\n", nm ? nm : "?", c > 0 ? "wireless" : c ? "connection not known" : "USB", steam ? ", through Steam Input" : "",
        how == 2 ? "HD, by RenHDrum" : how == 1 ? "HD, built in" : how == 3 ? "SDL could not play it" : "normal", no);
}

/* test: SWR_TEST_HD_RUMBLE=1 logs a few encodings and DualSense reports (no controller needed) */
void hd_rumble_selftest(void) {
    if (!getenv("SWR_TEST_HD_RUMBLE")) return;
    static const float t[5][4] = {{0, 160, 0, 320}, {1, 160, 1, 320}, {0.5f, 80, 0.3f, 640}, {0.1f, 41, 0.05f, 1252}, {0.8f, 626, 0, 82}};
    for (int i = 0; i < 5; i++) { u8 o[4]; hd_encode(t[i], o);
        LOG("hd rumble test: low %.2f @ %.0f Hz, high %.2f @ %.0f Hz -> %02x %02x %02x %02x\n", t[i][0], t[i][1], t[i][2], t[i][3], o[0], o[1], o[2], o[3]); }
    Dev d; memset(&d, 0, sizeof d); u8 r[142];
    Side z = {0, 160, 0, 320}, a = {1, 160, 0, 320}, b = {0, 160, 0.5f, 320};
    dsp_init(&g_ds_bt_dsp); g_ds_tgt[0] = z; g_ds_tgt[1] = z;
    ds_bt_build(&d, r);
    LOG("hd rumble test: DualSense silent report crc %02x%02x%02x%02x (expect 26e20c96)\n", r[141], r[140], r[139], r[138]);
    g_ds_tgt[0] = a; g_ds_tgt[1] = b;
    int peak = 0; for (int k = 0; k < 20; k++) { ds_bt_build(&d, r); for (int j = 13; j < 77; j++) { int s = (int8_t)r[j]; if (s < 0) s = -s; if (s > peak) peak = s; } }
    LOG("hd rumble test: DualSense loud reports peak %d (ceiling 102), seq %d\n", peak, r[1] >> 4);
    g_ds_tgt[0] = z; g_ds_tgt[1] = z;
}
