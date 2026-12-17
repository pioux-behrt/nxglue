// src/back/policy.c: the library output (audiohost_out.h ABI 2): the device rule, Volume, the profile table's knobs,
// the latency calibration and the underrun step, over a back end. SPDX-License-Identifier: MIT
//
// Threads: a stream's calls come from that stream's own thread (its timer); select / set_gain / devices / current from
// any thread. Shared state is under a small spin lock (no thread library: this file is in the core archive); the
// device list is re-read about once a second by whichever stream thread gets the lock first (trylock), as the ports'
// own sinks did. A stream reopens on its own thread when the target device or the period changed (generation).
#define _POSIX_C_SOURCE 200809L
#include "nxglue_envbool.h"
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include "audiohost_out.h"
#include "out_internal.h"
#include "nxglue_debug.h"

#define POLL_NS 1000000000ull
#define MAX_DEV 16
#define UNDERRUN_WINDOW_NS 10000000000ull
#define UNDERRUN_STEP 3                        // underruns in the window before one period step up
#define TRIAL_MS 200u

typedef struct OutStream {
    struct AudiohostOutput *o;
    char who[32];
    uint32_t rate, ch;
    void *bs;                                  // the back end's stream; NULL = no device now
    unsigned gen;
    FILE *wav;
    uint32_t wav_bytes, wav_frames;
    uint64_t last_submit, win_start;
    uint32_t last_q, primed, underruns, period_cache;
    void *period_for;
    float gain;
} OutStream;

struct AudiohostOutput {
    AudiohostOut out;                          // out.ctx = this
    AudiohostOutBackend be;
    int have_be;
    const char *driver;                        // what start answered (NULL = none)
    void *ctx;
    void (*log)(void *, int, const char *);
    const char *(*setting)(void *, const char *);
    char prefix[32];
    uint64_t (*mono)(void *);
    AudiohostOutFacts facts;
    AudiohostOutRules prof;
    char latency[8];                           // auto / low / safe
    char api_override[64];
    uint32_t target_override;
    uint32_t fixed_period;                     // an override: no calibration
    char cache[512];                           // the cache file ("" = none)
    atomic_flag lock;
    char want[AUDIOHOST_OUT_NAME];             // a device name; "" = a rule: the display's sink (default) or want_system
    int want_system;                           // the row's System default: the OS default
    char display[128];                         // the window's display (audiohost_out_set_display; "" = not known yet)
    char disp_key[1200];                       // display + device list the lookup last ran for
    char disp_dev[AUDIOHOST_OUT_NAME];         // its answer: the display's device ("" = none: the OS default)
    char disp_why[400];
    char target[AUDIOHOST_OUT_NAME];           // the device to open ("" = the OS default)
    char playing[AUDIOHOST_OUT_NAME];          // the resolved device name (the calibration key)
    char os_default[AUDIOHOST_OUT_NAME];
    int connected, ndev;
    _Atomic unsigned gen;
    _Atomic int dirty;
    _Atomic uint32_t period;                   // the device period in use (0 = the device's own)
    _Atomic uint32_t gain_pct;
    uint64_t last_poll, t0;
    char logged[3 * AUDIOHOST_OUT_NAME + 160], list_logged[1024];
    char names[MAX_DEV][AUDIOHOST_OUT_NAME];   // audiohost_out_devices' answer
    char wav_path[512];
    int wav_used;
    char test_switch[256];                     // NXGLUE_DEBUG_TEST=audio_test_switch
    int test_done;
};

static void lk(AudiohostOutput *o) {   // (a calibration may hold it for under a second: wait politely)
    for (unsigned i = 0; atomic_flag_test_and_set_explicit(&o->lock, memory_order_acquire); i++)
        if (i > 64) { struct timespec ts = {0, 100000}; nanosleep(&ts, NULL); }
}
static int trylk(AudiohostOutput *o) { return !atomic_flag_test_and_set_explicit(&o->lock, memory_order_acquire); }
static void unlk(AudiohostOutput *o) { atomic_flag_clear_explicit(&o->lock, memory_order_release); }

static void logf_(AudiohostOutput *o, int level, const char *fmt, ...) {
    if (!o->log) return;
    char t[1200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    o->log(o->ctx, level, t);
}
static uint64_t now(AudiohostOutput *o) {
    if (o->mono) return o->mono(o->ctx);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
// A setting: the embedder's hook, else AUDIOHOST_<X> then <prefix>_<X> from the environment (an NXGLUE_<X> name, a
// player setting: the environment alone).
static const char *setting(AudiohostOutput *o, const char *name) {
    if (nxglue_debug_is_key(name)) { const char *hv = o->setting ? o->setting(o->ctx, name) : NULL; return hv ? hv : nxglue_debug_key(name); }   // (developer lists; a test host may answer)
    if (o->setting) return o->setting(o->ctx, name);
    const char *v = getenv(name);
    if (v || !o->prefix[0] || strncmp(name, "AUDIOHOST_", 10) != 0) return v;
    char t[96];
    snprintf(t, sizeof t, "%s_%s", o->prefix, name + 10);   // (after "AUDIOHOST_")
    return getenv(t);
}
// The table's row for the facts now, then the overrides (environment / ini). The api is chosen once, at start.
static void rematch(AudiohostOutput *o) {
    char api[64];
    snprintf(api, sizeof api, "%s", o->prof.api);
    audiohost_out_rules_match(&o->facts, &o->prof);
    if (o->driver) snprintf(o->prof.api, sizeof o->prof.api, "%s", api);
    else if (o->api_override[0]) snprintf(o->prof.api, sizeof o->prof.api, "%s", o->api_override);
    if (o->target_override) o->prof.target = o->target_override;
}
// The row's two rules: "" / "display" = the display's sink (the default, owner 12-10); "system" = the OS default.
static int is_display(const char *s) { return !s || !*s || !strcasecmp(s, "display") || !strcasecmp(s, "Display (default)"); }
static int is_system(const char *s) {
    return s && (!strcasecmp(s, "system") || !strcasecmp(s, "default") || !strcasecmp(s, "System default"));
}
static void want_set(AudiohostOutput *o, const char *s) {   // (under the lock, or at create)
    o->want_system = is_system(s);
    snprintf(o->want, sizeof o->want, "%s", is_display(s) || o->want_system ? "" : s);
}
static AudiohostDisplayLookup g_lookup;
void audiohost__out_display_lookup_set(AudiohostDisplayLookup fn) { g_lookup = fn; }

// ---- the calibration cache: lines "<key>\t<period>"; key = back end + driver + device
static void cache_key(AudiohostOutput *o, const char *dev, char *k, size_t n) {
    snprintf(k, n, "%s:%s:%s", o->be.name ? o->be.name : "?", o->driver ? o->driver : "", dev);
}
static uint32_t cache_get(AudiohostOutput *o, const char *key) {
    if (!o->cache[0]) return 0;
    FILE *f = fopen(o->cache, "r");
    if (!f) return 0;
    char line[700];
    uint32_t v = 0;
    size_t kl = strlen(key);
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, key, kl) && line[kl] == '\t') v = (uint32_t)strtoul(line + kl + 1, NULL, 10);
    fclose(f);
    return v;
}
static void cache_put(AudiohostOutput *o, const char *key, uint32_t period) {
    if (!o->cache[0]) return;
    char tmp[530], line[700], *keep = NULL;
    size_t kl = strlen(key), len = 0;
    FILE *f = fopen(o->cache, "r");
    if (f) {   // (every other device's line is kept)
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, key, kl) && line[kl] == '\t') continue;
            size_t l = strlen(line);
            char *k2 = realloc(keep, len + l + 1);
            if (!k2) break;
            keep = k2, memcpy(keep + len, line, l + 1), len += l;
        }
        fclose(f);
    }
    snprintf(tmp, sizeof tmp, "%s.tmp", o->cache);
    f = fopen(tmp, "w");
    if (f) {
        if (keep) fputs(keep, f);
        fprintf(f, "%s\t%u\n", key, period);
        if (fclose(f) == 0) rename(tmp, o->cache);
    }
    free(keep);
}

// ---- calibration (#130): ascending periods, a short silent trial each; the smallest stable one is kept
uint32_t audiohost__out_pick(const AudiohostOutTrial *t, const uint32_t *req, int n, uint32_t fallback) {
    for (int i = 0; i < n; i++) {
        uint32_t p = t[i].period ? t[i].period : req[i];
        if (t[i].callbacks < 3 || t[i].late) continue;
        // stable: no late callback, and 99 % of the gaps within 1.5 periods (at 48 kHz: p frames = p / 48 ms)
        uint64_t lim_us = (uint64_t)p * 1500000ull / 48000ull;
        if (t[i].p99_gap_us <= lim_us) return p;
    }
    return fallback;
}
static uint32_t calibrate(AudiohostOutput *o, const char *dev, const char *shown) {
    static const uint32_t req[] = {256, 512, 1024};
    AudiohostOutTrial t[3];
    memset(t, 0, sizeof t);
    uint64_t t0 = now(o);
    int n = 0;
    uint32_t pick = 0;
    for (; n < 3; n++) {
        t[n].size = sizeof t[n];
        if (o->be.trial(o->be.ctx, dev, 48000, 2, req[n], TRIAL_MS, &t[n]) != 0) { t[n].callbacks = 0; continue; }
        pick = audiohost__out_pick(&t[n], &req[n], 1, 0);
        if (pick) { n++; break; }
    }
    uint32_t fallback = o->prof.period ? o->prof.period : 1024;
    if (!pick) pick = fallback;
    char tr[400] = "";
    for (int i = 0; i < n; i++)
        snprintf(tr + strlen(tr), sizeof tr - strlen(tr), "%s%u->%u cb %u late %u p99 %u us max %u us", i ? "; " : "",
                 req[i], t[i].period, t[i].callbacks, t[i].late, t[i].p99_gap_us, t[i].max_gap_us);
    logf_(o, 2, "[audio] calibration on \"%s\": %s; period %u frames (%.1f ms) in %llu ms", shown, tr, pick,
          pick / 48.0, (unsigned long long)((now(o) - t0) / 1000000ull));
    return pick;
}

// (a dummy driver - SDL's "dummy", SDL_AUDIO_DRIVER=dummy on headless benches - has only null devices: every one is
// a dummy sink, whatever its name, e.g. SDL's "System audio playback device")
static void transport_of(const AudiohostOutput *o, const char *name, char *out, size_t n) {
    if (!strcmp(o->facts.server, "dummy")) { snprintf(out, n, "dummy"); return; }
    static const struct { const char *needle, *t; } m[] = {
        {"Dummy", "dummy"}, {"auto_null", "dummy"}, {"Bluetooth", "bluetooth"}, {"bluez", "bluetooth"},
        {"AirPods", "bluetooth"}, {"AirPlay", "network"}, {"RAOP", "network"}, {"MacBook", "network"},
        {"HDMI", "hdmi"}, {"hdmi", "hdmi"}, {"DisplayPort", "hdmi"}, {"USB", "usb"}, {"usb", "usb"},
        {"Built-in", "analog"}, {"Speakers", "analog"}, {"Headphones", "analog"}, {"Analog", "analog"},
    };
    for (size_t i = 0; i < sizeof m / sizeof m[0]; i++)
        if (strstr(name, m[i].needle)) { snprintf(out, n, "%s", m[i].t); return; }
    snprintf(out, n, "unknown");
}

// The period for a device: the override, the cache, a calibration (auto; saved), else the table's.
static uint32_t period_for_device(AudiohostOutput *o, const char *shown) {
    if (o->fixed_period) return o->fixed_period;
    char tr[16];
    transport_of(o, shown, tr, sizeof tr);
    if (strcmp(o->latency, "auto") || !o->be.trial || !strcmp(tr, "dummy") || !shown[0]) {
        if (!strcmp(tr, "dummy") && !strcmp(o->latency, "auto"))
            logf_(o, 2, "[audio] calibration skipped: \"%s\" is a dummy sink (no hardware output)", shown);
        return o->prof.period;
    }
    char key[400];
    cache_key(o, shown, key, sizeof key);
    uint32_t p = cache_get(o, key);
    if (p) { logf_(o, 2, "[audio] calibration cached for \"%s\": period %u frames", shown, p); return p; }
    p = calibrate(o, o->target, shown);
    cache_put(o, key, p);
    return p;
}

// The device list now, the target for the choice, the log lines when something changed. Under the lock.
static void resolve_locked(AudiohostOutput *o) {
    if (!o->driver) return;
    char (*ids)[AUDIOHOST_OUT_NAME] = calloc(MAX_DEV, AUDIOHOST_OUT_NAME);
    if (!ids) return;
    int n = o->be.devices ? o->be.devices(o->be.ctx, ids, MAX_DEV) : -1;
    char osdef[AUDIOHOST_OUT_NAME] = "", list[1024] = "";
    if (!o->be.default_device || o->be.default_device(o->be.ctx, osdef, sizeof osdef) != 0) osdef[0] = 0;
    int found = 0;
    for (int i = 0; i < n; i++) {
        snprintf(list + strlen(list), sizeof list - strlen(list), "%s\"%s\"", i ? " | " : "", ids[i]);
        if (!found && o->want[0] && !strcmp(ids[i], o->want)) found = 1;
    }
    if (!found && o->want[0] && n > 0) {   // (then the older name rule: case-insensitive, then a prefix either way)
        for (int i = 0; i < n && !found; i++) if (!strcasecmp(ids[i], o->want)) snprintf(o->want, sizeof o->want, "%s", ids[i]), found = 1;
        for (int i = 0; i < n && !found; i++) {
            size_t a = strlen(ids[i]), b = strlen(o->want), m = a < b ? a : b;
            if (m >= 8 && !strncasecmp(ids[i], o->want, m)) snprintf(o->want, sizeof o->want, "%s", ids[i]), found = 1;
        }
    }
    const char *dsp = NULL;   // the display rule's device, when it is the choice and it is connected now
    if ((!o->want[0] || !found) && !o->want_system && o->display[0] && n > 0) {   // (also a saved device that is gone)
        char key[sizeof o->disp_key];
        snprintf(key, sizeof key, "%s\n%s", o->display, list);
        if (strcmp(key, o->disp_key)) {   // (the lookup reads the system: only when the display or the devices changed)
            snprintf(o->disp_key, sizeof o->disp_key, "%s", key);
            char dev[AUDIOHOST_OUT_NAME] = "", why[400] = "";
            int rc = (g_lookup ? g_lookup : audiohost__display_sink)(o->display, (const char (*)[AUDIOHOST_OUT_NAME])ids, n,
                                                                     dev, sizeof dev, why, sizeof why);
            snprintf(o->disp_dev, sizeof o->disp_dev, "%s", rc ? "" : dev);
            snprintf(o->disp_why, sizeof o->disp_why, "%s", why);
            if (rc) logf_(o, 2, "[audio] display \"%s\": no audio device found (%s): the system default", o->display, why);
            else logf_(o, 2, "[audio] display \"%s\": device \"%s\" (%s)", o->display, dev, why);
        }
        for (int i = 0; i < n && o->disp_dev[0] && !dsp; i++) if (!strcmp(ids[i], o->disp_dev)) dsp = o->disp_dev;
    }
    free(ids);
    o->ndev = n;
    if (strcmp(list, o->list_logged)) {
        snprintf(o->list_logged, sizeof o->list_logged, "%s", list);
        logf_(o, 2, "[audio] playback devices (%d): %s", n < 0 ? 0 : n, list);
    }
    char line[sizeof o->logged];
    if (!o->want[0] && o->want_system) snprintf(line, sizeof line, "setting system default, device \"%s\", OS default \"%s\"", osdef, osdef);
    else if (!o->want[0] && dsp) snprintf(line, sizeof line, "setting display (\"%s\"), device \"%s\", OS default \"%s\"", o->display, dsp, osdef);
    else if (!o->want[0]) snprintf(line, sizeof line, "setting display (%s%s%s: the system default), device \"%s\", OS default \"%s\"",
                                   o->display[0] ? "\"" : "not known yet", o->display, o->display[0] ? "\" has no audio device" : "", osdef, osdef);
    else if (found) snprintf(line, sizeof line, "setting \"%s\", device \"%s\", OS default \"%s\"", o->want, o->want, osdef);
    else if (dsp) snprintf(line, sizeof line, "setting \"%s\" (not connected: the display's device until it returns), device \"%s\", "
                           "OS default \"%s\"", o->want, dsp, osdef);
    else snprintf(line, sizeof line, "setting \"%s\" (not connected: the system default until it returns), device \"%s\", "
                  "OS default \"%s\"", o->want, osdef, osdef);
    if (strcmp(line, o->logged)) {
        snprintf(o->logged, sizeof o->logged, "%s", line);
        logf_(o, 2, "[audio] output: %s", line);
    }
    snprintf(o->os_default, sizeof o->os_default, "%s", osdef);
    o->connected = !o->want[0] || found;
    const char *t = found ? o->want : dsp ? dsp : "";
    const char *shown = t[0] ? t : osdef;
    int moved = strcmp(t, o->target) != 0, newdev = strcmp(shown, o->playing) != 0;
    snprintf(o->target, sizeof o->target, "%s", t);
    if (newdev) {
        snprintf(o->playing, sizeof o->playing, "%s", shown);
        char tr[16];
        transport_of(o, shown, tr, sizeof tr);
        if (strcmp(tr, o->facts.transport)) {
            snprintf(o->facts.transport, sizeof o->facts.transport, "%s", tr);
            rematch(o);
            logf_(o, 2, "[audio] profile for \"%s\" (%s): %s: period %u, target %u, grow %u, extra %u ms", shown, tr,
                  o->prof.row, o->prof.period, o->prof.target, o->prof.grow, o->prof.extra_ms);
        }
        uint32_t p = period_for_device(o, shown);   // (a new device: cached, or calibrated now: rerun on device change)
        if (p != o->period) { o->period = p; moved = 1; }
    }
    if (moved) o->gen++;
}

static int poll_dev(AudiohostOutput *o, int force) {   // 1 = the list was read now
    uint64_t t = now(o);
    if (!force && !o->dirty && t - o->last_poll < POLL_NS) return 0;
    if (!trylk(o)) return 0;
    int polled = 0;
    if (force || o->dirty || t - o->last_poll >= POLL_NS) {
        o->dirty = 0;
        o->last_poll = t, polled = 1;
        resolve_locked(o);
    }
    unlk(o);
    return polled;
}

// ---- WAV tee (NXGLUE_DEBUG_TEST=audio_wav: "%s" in the path = the stream's name; without it, the first stream only)
static void wav_header(OutStream *s) {
    uint32_t h[11] = {0x46464952, 36 + s->wav_bytes, 0x45564157, 0x20746d66, 16, 0x00000003 | s->ch << 16, s->rate,
                      s->rate * s->ch * 4, (s->ch * 4) | 32u << 16, 0x61746164, s->wav_bytes};
    fseek(s->wav, 0, SEEK_SET);
    fwrite(h, 4, 11, s->wav);
    fseek(s->wav, 0, SEEK_END);
}

static float gain_of(AudiohostOutput *o) { return (float)((double)o->gain_pct / 100.0); }   // (the Volume row, 0 .. 200 %)
static void reopen(OutStream *s) {
    AudiohostOutput *o = s->o;
    lk(o);
    char dev[AUDIOHOST_OUT_NAME];
    snprintf(dev, sizeof dev, "%s", o->target);
    unsigned g = o->gen;
    uint32_t period = o->period;
    unlk(o);
    if (s->bs) o->be.close(o->be.ctx, s->bs), s->bs = NULL;   // (the queued few ms are dropped: a short gap)
    s->gen = g, s->primed = 0, s->period_for = NULL;
    if (!o->driver) return;
    s->bs = o->be.open(o->be.ctx, dev, s->rate, s->ch, period);
    if (!s->bs && dev[0]) {
        logf_(o, 1, "[audio] %s: open on the chosen device failed: system default", s->who);
        s->bs = o->be.open(o->be.ctx, "", s->rate, s->ch, period);
    }
    if (!s->bs) { logf_(o, 1, "[audio] %s: no output device: real-time pacing, silent", s->who); return; }
    s->gain = -1;
    char nm[AUDIOHOST_OUT_NAME] = "";
    if (!o->be.device_of || o->be.device_of(o->be.ctx, s->bs, nm, sizeof nm) != 0) snprintf(nm, sizeof nm, "%s", dev[0] ? dev : o->os_default);
    logf_(o, 2, "[audio] %s stream on \"%s\"%s", s->who, nm, dev[0] ? "" : " (as the system default)");
}

static void *o_open(void *ctx, const char *who, uint32_t rate, uint32_t ch) {
    AudiohostOutput *o = ctx;
    OutStream *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->o = o, s->rate = rate, s->ch = ch;
    snprintf(s->who, sizeof s->who, "%s", who ? who : "stream");
    lk(o);
    if (!o->t0) o->t0 = now(o);
    int first_wav = o->wav_path[0] && !o->wav_used;
    if (first_wav || strstr(o->wav_path, "%s")) {
        char p[600];
        const char *pc = strstr(o->wav_path, "%s");
        if (pc) snprintf(p, sizeof p, "%.*s%s%s", (int)(pc - o->wav_path), o->wav_path, s->who, pc + 2);
        else snprintf(p, sizeof p, "%s", o->wav_path);
        o->wav_used = 1;
        if ((s->wav = fopen(p, "wb"))) wav_header(s);
    }
    unlk(o);
    if (!o->driver && !s->wav) { free(s); return NULL; }   // (no device and no tee: no stream: real-time pacing)
    poll_dev(o, 1);
    reopen(s);
    return s;
}
static int o_submit(void *ctx, void *st, const float *f, uint32_t n) {
    AudiohostOutput *o = ctx;
    OutStream *s = st;
    s->last_submit = now(o);
    if (s->bs) {
        float g = gain_of(o);
        if (g != s->gain && o->be.set_gain) o->be.set_gain(o->be.ctx, s->bs, g), s->gain = g;
        o->be.submit(o->be.ctx, s->bs, f, n);
    }
    if (s->wav) {
        fwrite(f, sizeof(float) * s->ch, n, s->wav);
        s->wav_bytes += n * s->ch * (uint32_t)sizeof(float);
        if ((++s->wav_frames & 255) == 0) { wav_header(s); fflush(s->wav); }
    }
    return 0;
}
// One period step up after UNDERRUN_STEP runtime underruns in the window (a drained queue while frames still came in
// lately), saved for the device (audio_latency = auto with grow on).
static void underrun(OutStream *s, uint64_t t) {
    AudiohostOutput *o = s->o;
    if (t - s->win_start > UNDERRUN_WINDOW_NS) s->win_start = t, s->underruns = 0;
    if (++s->underruns < UNDERRUN_STEP || !o->prof.grow || o->fixed_period || strcmp(o->latency, "auto")) return;
    s->underruns = 0;
    lk(o);
    uint32_t p = o->period ? o->period : 1024, np = p < 4096 ? p * 2 : p;
    if (np != p) {
        o->period = np;
        o->gen++;
        char key[400];
        cache_key(o, o->playing, key, sizeof key);
        cache_put(o, key, np);
    }
    unlk(o);
    if (np != p) logf_(o, 1, "[audio] underruns on \"%s\": period %u -> %u frames (saved)", o->playing, p, np);
}
// NXGLUE_DEBUG_TEST=audio_test_switch="<s>=<choice>;..." (headless gates): at <s> seconds after the first stream opened, the
// choice is stored as the menu stores it: a name, "system", "" (the display rule), or "#k" = device k of
// audiohost_out_devices' list (#0 = "": the default rule).
static void test_switch(AudiohostOutput *o) {
    if (!o->test_switch[0] || !o->t0) return;
    int k = 0;
    for (const char *p = o->test_switch; *p; k++) {
        const char *semi = strchr(p, ';'), *end = semi ? semi : p + strlen(p);
        char item[300];
        snprintf(item, sizeof item, "%.*s", (int)(end - p), p);
        p = semi ? semi + 1 : end;
        char *eq = strchr(item, '=');
        if (k < o->test_done || !eq) continue;
        if ((now(o) - o->t0) / 1000000000ull < (uint64_t)atoi(item)) return;
        o->test_done = k + 1;
        logf_(o, 2, "[audio] test switch at %ds: %s", atoi(item), eq + 1);
        if (eq[1] == '#') {
            const char *names[MAX_DEV];
            int i = atoi(eq + 2);
            uint32_t n = audiohost_out_devices(o, names, MAX_DEV);
            audiohost_out_select(o, i <= 0 || (uint32_t)i > n ? "" : names[i - 1]);
        } else audiohost_out_select(o, eq + 1);
    }
}
static uint32_t o_queued(void *ctx, void *st) {
    AudiohostOutput *o = ctx;
    OutStream *s = st;
    test_switch(o);
    int polled = poll_dev(o, 0);
    if (s->gen != o->gen) reopen(s);
    else if (!s->bs && polled && o->ndev > 0) reopen(s);   // (a device came: try again)
    if (!s->bs) return AUDIOHOST_OUT_NO_QUEUE;
    uint32_t q = o->be.queued(o->be.ctx, s->bs);
    uint64_t t = now(o);
    if (q) s->primed = 1;
    else if (s->primed && s->last_q && t - s->last_submit < 200000000ull) underrun(s, t);
    s->last_q = q;
    return q;
}
// The pacing unit the front sees: the front keeps 2 of these + 1 block queued (a buffer queue: 2), so the latency mode and
// the table's target are given through it: auto = the device period; low = half (1 period + 1 block); safe = double
// (4 periods + 1 block); a table target T = T / 2; extra_ms adds to it.
static uint32_t o_period(void *ctx, void *st) {
    AudiohostOutput *o = ctx;
    OutStream *s = st;
    if (!s->bs) return 0;
    if (s->period_for != s->bs) {
        s->period_for = s->bs;
        s->period_cache = o->be.period ? o->be.period(o->be.ctx, s->bs) : 0;
        if (!s->period_cache) s->period_cache = o->period;
    }
    uint32_t p = s->period_cache;
    if (!p) return 0;
    if (o->prof.target) p = o->prof.target / 2;
    if (!strcmp(o->latency, "low")) p = (p + 1) / 2;
    else if (!strcmp(o->latency, "safe")) p *= 2;
    p += (uint32_t)((uint64_t)o->prof.extra_ms * s->rate / 2000u);
    return p;
}
static void o_close(void *ctx, void *st) {
    AudiohostOutput *o = ctx;
    OutStream *s = st;
    if (s->bs) o->be.close(o->be.ctx, s->bs);
    if (s->wav) { wav_header(s); fclose(s->wav); }
    free(s);
}

// ---- the public calls
int audiohost_out_create(const AudiohostOutConfig *cfg, AudiohostOutput **out) {
    if (!cfg || !out || cfg->size < offsetof(AudiohostOutConfig, monotonic_ns) + sizeof cfg->monotonic_ns) return -1;
    if (!NXGLUE_ABI_OK(cfg->abi)) return -1;   // (the one library version, S2L F2)
    AudiohostOutput *o = calloc(1, sizeof *o);
    if (!o) return -1;
    atomic_flag_clear(&o->lock);
    o->ctx = cfg->ctx, o->log = cfg->log, o->setting = cfg->setting, o->mono = cfg->monotonic_ns;
    snprintf(o->prefix, sizeof o->prefix, "%s", cfg->settings_prefix ? cfg->settings_prefix : "");
    o->gain_pct = cfg->volume ? cfg->volume : 100;
    want_set(o, cfg->device);
    if (cfg->facts) memcpy(&o->facts, cfg->facts, sizeof o->facts);
    else audiohost_out_facts_read(&o->facts);
    o->facts.size = sizeof o->facts;
    const char *api = setting(o, "NXGLUE_AUDIO_API");
    if (cfg->backend && cfg->backend->size >= offsetof(AudiohostOutBackend, close) + sizeof cfg->backend->close &&
        cfg->backend->start && cfg->backend->open && cfg->backend->submit && cfg->backend->queued && cfg->backend->close) {
        memset(&o->be, 0, sizeof o->be);
        memcpy(&o->be, cfg->backend, cfg->backend->size < sizeof o->be ? cfg->backend->size : sizeof o->be);
        o->have_be = 1;
    }
    // the table's row for the facts known before start (os, id, soc); the server is the driver that comes up, the
    // transport the device in use (matched again then)
    if (api && *api) snprintf(o->api_override, sizeof o->api_override, "%s", api);
    const char *lat = setting(o, "NXGLUE_AUDIO_LATENCY");   // auto | low | safe | fixed:<period>[/<target>] (frames)
    if (lat && !strncmp(lat, "fixed:", 6)) {   // a fixed device period: no calibration; a target: the queue target
        char *end;
        long per = strtol(lat + 6, &end, 10), tgt = *end == '/' ? strtol(end + 1, NULL, 10) : 0;
        if (per > 0 && per <= 65536) o->fixed_period = (uint32_t)per;
        if (tgt > 0 && tgt <= 1048576) o->target_override = (uint32_t)tgt;
    }
    rematch(o);
    snprintf(o->latency, sizeof o->latency, "%s", lat && (!strcmp(lat, "low") || !strcmp(lat, "safe")) ? lat : "auto");
    if (!o->have_be || !strcmp(o->prof.api, "null")) {
        logf_(o, 2, "[audio] output: none (%s): real-time pacing, silent", !o->have_be ? "no back end" : "api null");
    } else {
        const char *colon = strchr(o->prof.api, ':');
        o->driver = o->be.start(o->be.ctx, colon ? colon + 1 : "");
        if (!o->driver) logf_(o, 1, "[audio] output: back end %s found no driver (%s): real-time pacing, silent", o->be.name ? o->be.name : "?", colon ? colon + 1 : "its own order");
        else snprintf(o->facts.server, sizeof o->facts.server, "%s", o->driver), rematch(o);
    }
    o->period = o->fixed_period ? o->fixed_period : o->prof.period;
    const char *cd = setting(o, "NXGLUE_AUDIO_CACHE");
    if (cd && *cd) snprintf(o->cache, sizeof o->cache, "%s", cd);
    else if (cfg->cache_dir && *cfg->cache_dir) snprintf(o->cache, sizeof o->cache, "%s/audio-latency.tsv", cfg->cache_dir);
    const char *ts = setting(o, "NXGLUE_DEBUG_TEST:audio_test_switch");
    if (ts && *ts) snprintf(o->test_switch, sizeof o->test_switch, "%s", ts);
    const char *wav = setting(o, "NXGLUE_DEBUG_TEST:audio_wav");
    if (wav && *wav) snprintf(o->wav_path, sizeof o->wav_path, "%s", wav);
    logf_(o, 2, "[audio] profile: %s (os %s, id %s, soc %s, server %s): api %s, period %u, target %u, grow %u, extra %u ms; latency %s%s",
          o->prof.row, o->facts.os, o->facts.id[0] ? o->facts.id : "-", o->facts.soc[0] ? o->facts.soc : "-",
          o->facts.server[0] ? o->facts.server : "-", o->prof.api, o->prof.period, o->prof.target, o->prof.grow,
          o->prof.extra_ms, o->latency, o->fixed_period ? " (period override)" : "");
    AudiohostOut *b = &o->out;
    b->ctx = o, b->open = o_open, b->submit = o_submit, b->queued = o_queued, b->period = o_period, b->close = o_close;
    lk(o);
    o->last_poll = now(o);
    resolve_locked(o);   // (at create, during boot: the first device's calibration runs here, under a second)
    unlk(o);
    *out = o;
    return 0;
}
void audiohost_out_destroy(AudiohostOutput *o) {
    if (!o) return;
    if (o->driver && o->be.stop) o->be.stop(o->be.ctx);
    free(o);
}
AudiohostOut *audiohost_out_get(AudiohostOutput *o) { return o ? &o->out : NULL; }
uint32_t audiohost_out_devices(AudiohostOutput *o, const char **names, uint32_t cap) {
    if (!o || !o->driver || !o->be.devices) return 0;
    char (*ids)[AUDIOHOST_OUT_NAME] = calloc(MAX_DEV, AUDIOHOST_OUT_NAME);
    if (!ids) return 0;
    int n = o->be.devices(o->be.ctx, ids, MAX_DEV);
    uint32_t k = 0;
    lk(o);
    for (int i = 0; i < n && k < cap && k < MAX_DEV; i++) {
        if (!ids[i][0]) continue;
        int dup = 0;
        for (uint32_t j = 0; j < k; j++) dup |= !strcmp(o->names[j], ids[i]);
        if (dup) continue;
        snprintf(o->names[k], sizeof o->names[k], "%s", ids[i]);
        names[k] = o->names[k], k++;
    }
    unlk(o);
    free(ids);
    return k;
}
void audiohost_out_select(AudiohostOutput *o, const char *name) {
    if (!o) return;
    lk(o);
    want_set(o, name);
    o->dirty = 1;
    int sys = o->want_system;
    char w[AUDIOHOST_OUT_NAME];
    snprintf(w, sizeof w, "%s", o->want);
    unlk(o);
    logf_(o, 2, "[audio] choice stored: %s%s%s", w[0] ? "\"" : sys ? "system default" : "display (default)", w, w[0] ? "\"" : "");
}
void audiohost_out_set_display(AudiohostOutput *o, const char *display) {
    if (!o) return;
    lk(o);
    int changed = strcmp(o->display, display ? display : "") != 0;
    if (changed) snprintf(o->display, sizeof o->display, "%s", display ? display : ""), o->dirty = 1;
    unlk(o);
    if (changed) logf_(o, 2, "[audio] the game window is on display \"%s\"", display ? display : "");
}
void audiohost_out_current(AudiohostOutput *o, AudiohostOutCurrent *c) {
    if (!o || !c) return;
    uint32_t size = c->size;
    memset(c, 0, size < sizeof *c ? size : sizeof *c);
    c->size = size;
    if (size < sizeof *c) return;
    lk(o);
    snprintf(c->setting, sizeof c->setting, "%s", o->want_system ? "system" : o->want);
    snprintf(c->device, sizeof c->device, "%s", o->driver ? o->playing : "");
    snprintf(c->os_default, sizeof c->os_default, "%s", o->os_default);
    c->connected = o->connected, c->period = o->period;
    snprintf(c->latency, sizeof c->latency, "%s", o->latency);
    snprintf(c->driver, sizeof c->driver, "%s", o->driver ? o->driver : "");
    unlk(o);
}
void audiohost_out_set_gain(AudiohostOutput *o, uint32_t percent) { if (o) o->gain_pct = percent > 200 ? 200 : percent; }
void audiohost_out_rules(AudiohostOutput *o, AudiohostOutRules *p, AudiohostOutFacts *f) {
    if (!o) return;
    lk(o);
    if (p) *p = o->prof;
    if (f) *f = o->facts;
    unlk(o);
}
