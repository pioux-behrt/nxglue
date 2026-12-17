// tests/unit/t_out.c: the library output (audiohost_out.h ABI 2) on a fake back end and a fake clock: the device rule,
// the profile table, the latency calibration and its cache, the underrun step, the latency modes, Volume.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../th.h"
#include "audiohost_out.h"
#include "out_internal.h"

// ---- fakes
static uint64_t g_now;
static uint64_t f_now(void *ctx) { (void)ctx; return g_now; }
static const char *g_set[16][2];
static const char *f_setting(void *ctx, const char *name) {
    (void)ctx;
    for (int i = 0; i < 16 && g_set[i][0]; i++) if (!strcmp(g_set[i][0], name)) return g_set[i][1];
    return NULL;
}
static char g_log[64][400];
static int g_nlog;
static void f_log(void *ctx, int level, const char *m) {
    (void)ctx, (void)level;
    if (g_nlog < 64) snprintf(g_log[g_nlog++], sizeof g_log[0], "%s", m);
}
static int logged(const char *needle) { for (int i = 0; i < g_nlog; i++) if (strstr(g_log[i], needle)) return 1; return 0; }

typedef struct FS { char dev[AUDIOHOST_OUT_NAME]; uint32_t period; uint32_t q; float gain; } FS;
static struct {
    const char *driver;
    const char *devs[4]; int ndev;
    const char *osdef;
    int opens, closes, trials, fail_open;
    char last_dev[AUDIOHOST_OUT_NAME]; uint32_t last_period;
    uint32_t q;                         // what queued answers
    AudiohostOutTrial res[3];           // per requested 256 / 512 / 1024
    char last_drivers[64];
} F;
static const char *f_start(void *c, const char *d) { (void)c; snprintf(F.last_drivers, sizeof F.last_drivers, "%s", d); return F.driver; }
static int f_devices(void *c, char (*n)[AUDIOHOST_OUT_NAME], int cap) {
    (void)c;
    int k = 0;
    for (int i = 0; i < F.ndev && k < cap; i++) snprintf(n[k++], AUDIOHOST_OUT_NAME, "%s", F.devs[i]);
    return k;
}
static int f_default(void *c, char *n, size_t sz) { (void)c; if (!F.osdef) return -1; snprintf(n, sz, "%s", F.osdef); return 0; }
static void *f_open(void *c, const char *d, uint32_t r, uint32_t ch, uint32_t p) {
    (void)c, (void)r, (void)ch;
    if (F.fail_open) return NULL;
    FS *s = calloc(1, sizeof *s);
    snprintf(s->dev, sizeof s->dev, "%s", d), s->period = p;
    snprintf(F.last_dev, sizeof F.last_dev, "%s", d), F.last_period = p, F.opens++;
    return s;
}
static int f_submit(void *c, void *st, const float *f, uint32_t n) { (void)c, (void)st, (void)f, (void)n; return 0; }
static uint32_t f_queued(void *c, void *st) { (void)c, (void)st; return F.q; }
static uint32_t f_period(void *c, void *st) { (void)c; return ((FS *)st)->period; }
static float g_gain;
static void f_gain(void *c, void *st, float g) { (void)c; ((FS *)st)->gain = g, g_gain = g; }
static void f_close(void *c, void *st) { (void)c; free(st); F.closes++; }
static int f_trial(void *c, const char *d, uint32_t r, uint32_t ch, uint32_t p, uint32_t ms, AudiohostOutTrial *t) {
    (void)c, (void)d, (void)r, (void)ch, (void)ms;
    F.trials++;
    int i = p == 256 ? 0 : p == 512 ? 1 : 2;
    *t = F.res[i];
    t->period = p;
    g_now += 250000000ull;
    return 0;
}
static const AudiohostOutBackend FB = {sizeof(AudiohostOutBackend), "fake", NULL, f_start, NULL, f_devices, f_default,
                                       f_open, f_submit, f_queued, f_period, f_gain, NULL, f_close, f_trial};
static const AudiohostOutTrial STABLE = {sizeof(AudiohostOutTrial), 0, 40, 0, 5000, 6000};
static const AudiohostOutTrial LATE = {sizeof(AudiohostOutTrial), 0, 40, 3, 9000, 30000};

static AudiohostOutFacts g_facts;
static void reset(void) {
    memset(&F, 0, sizeof F), memset(g_set, 0, sizeof g_set), g_nlog = 0, g_now = 1000000000ull;
    F.driver = "pipewire", F.devs[0] = "HDMI A", F.devs[1] = "USB B", F.ndev = 2, F.osdef = "HDMI A";
    F.res[0] = LATE, F.res[1] = STABLE, F.res[2] = STABLE;
    memset(&g_facts, 0, sizeof g_facts);
    g_facts.size = sizeof g_facts;
    snprintf(g_facts.os, sizeof g_facts.os, "linux");
}
static AudiohostOutput *mk(const char *device, const char *cache) {
    AudiohostOutConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI, c.backend = &FB, c.log = f_log, c.setting = f_setting;
    c.device = device, c.cache_dir = cache, c.facts = &g_facts, c.monotonic_ns = f_now;
    AudiohostOutput *o = NULL;
    CHECK(audiohost_out_create(&c, &o) == 0 && o);
    return o;
}

static void t_default_follows_the_os(void) {
    reset();
    AudiohostOutput *o = mk("system", NULL);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    CHECK(s && F.last_dev[0] == 0);   // "" = the OS default (the back end follows it)
    CHECK(logged("setting system default, device \"HDMI A\", OS default \"HDMI A\""));
    CHECK(logged("r stream on \"HDMI A\" (as the system default)"));
    CHECK(!strcmp(F.last_drivers, "pipewire,pulseaudio"));   // never SDL's alsa driver on Linux
    F.osdef = "USB B";                // the OS default moved: no reopen needed for "" (the back end follows)
    g_now += 2000000000ull;
    k->queued(k->ctx, s);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
}
static void t_saved_present_and_absent(void) {
    reset();
    AudiohostOutput *o = mk("USB B", NULL);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    CHECK(!strcmp(F.last_dev, "USB B"));
    F.ndev = 1;                       // unplugged
    g_now += 1100000000ull;
    k->queued(k->ctx, s);
    CHECK(F.last_dev[0] == 0);        // the system default until it returns
    CHECK(logged("setting \"USB B\" (not connected: the system default until it returns)"));
    AudiohostOutCurrent cur;
    memset(&cur, 0, sizeof cur), cur.size = sizeof cur;
    audiohost_out_current(o, &cur);
    CHECK(!cur.connected && !strcmp(cur.setting, "USB B") && !strcmp(cur.device, "HDMI A"));
    F.ndev = 2;                       // back
    g_now += 1100000000ull;
    k->queued(k->ctx, s);
    CHECK(!strcmp(F.last_dev, "USB B"));
    audiohost_out_select(o, "system");   // the row: system default, at the next tick
    k->queued(k->ctx, s);
    CHECK(F.last_dev[0] == 0);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
}
static void t_no_driver_and_no_device(void) {
    reset();
    F.driver = NULL;                  // no driver: no stream at all (the front paces in real time)
    AudiohostOutput *o = mk("", NULL);
    AudiohostOut *k = audiohost_out_get(o);
    CHECK(k->open(k->ctx, "r", 48000, 2) == NULL);
    audiohost_out_destroy(o);
    reset();
    F.fail_open = 1;                  // a driver but no device yet: NO_QUEUE, retried when the list has one
    o = mk("", NULL), k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    CHECK(s && k->queued(k->ctx, s) == AUDIOHOST_OUT_NO_QUEUE && k->period(k->ctx, s) == 0);
    F.fail_open = 0;
    g_now += 1100000000ull;
    F.q = 100;
    CHECK(k->queued(k->ctx, s) == 100 && F.opens == 1);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
}
static void t_profile_table(void) {
    AudiohostOutFacts f = {sizeof f, "linux", "rocknix", "rockchip,rk3588", "pipewire", "hdmi"};
    AudiohostOutRules p;
    audiohost_out_rules_match(&f, &p);
    CHECK(!strcmp(p.api, "sdl:pipewire,pulseaudio") && p.period == 1024 && p.grow == 1 && strstr(p.row, "PipeWire"));
    snprintf(f.transport, sizeof f.transport, "dummy");
    audiohost_out_rules_match(&f, &p);
    CHECK(p.grow == 0 && strstr(p.row, "dummy"));
    snprintf(f.transport, sizeof f.transport, "network");
    audiohost_out_rules_match(&f, &p);
    CHECK(p.extra_ms == 60);
    AudiohostOutFacts w = {sizeof w, "windows", "", "", "wasapi", "analog"};
    audiohost_out_rules_match(&w, &p);
    CHECK(!strcmp(p.api, "sdl") && p.period == 0);
    AudiohostOutFacts live;
    audiohost_out_facts_read(&live);
    CHECK(live.os[0]);
}
static void t_pick(void) {
    AudiohostOutTrial t[3] = {LATE, STABLE, STABLE};
    uint32_t req[3] = {256, 512, 1024};
    CHECK(audiohost__out_pick(t, req, 3, 2048) == 512);
    t[1].p99_gap_us = 20000;          // 512 frames = 10.7 ms: 20 ms p99 gaps are not stable
    CHECK(audiohost__out_pick(t, req, 3, 2048) == 1024);
    t[2].callbacks = 2;
    CHECK(audiohost__out_pick(t, req, 3, 2048) == 2048);
}
static void t_calibration_cache_and_device_change(void) {
    reset();
    const char *dir = th_tmpdir();
    char path[300];
    snprintf(path, sizeof path, "%s/audio-latency.tsv", dir);
    unlink(path);
    AudiohostOutput *o = mk("", dir);
    CHECK(F.trials == 2);             // 256 late, 512 stable: stops there
    CHECK(logged("[audio] calibration on \"HDMI A\"") && logged("period 512 frames"));
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    CHECK(F.last_period == 512 && k->period(k->ctx, s) == 512);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
    FILE *f = fopen(path, "r");
    char line[400] = "";
    CHECK(f && fgets(line, sizeof line, f));
    fclose(f);
    CHECK(!strcmp(line, "fake:pipewire:HDMI A\t512\n"));
    F.trials = 0;                     // second start: from the cache
    o = mk("", dir);
    CHECK(F.trials == 0 && logged("calibration cached for \"HDMI A\": period 512"));
    k = audiohost_out_get(o), s = k->open(k->ctx, "r", 48000, 2);
    F.res[0] = STABLE;                // a new device: calibrated again (256 now stable)
    audiohost_out_select(o, "USB B");
    k->queued(k->ctx, s);
    CHECK(F.trials == 1 && !strcmp(F.last_dev, "USB B") && F.last_period == 256);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
    f = fopen(path, "r");
    int n = 0;
    while (f && fgets(line, sizeof line, f)) n++;
    if (f) fclose(f);
    CHECK(n == 2);                    // both devices kept
}
static void t_dummy_sink_not_calibrated(void) {
    reset();
    F.devs[0] = F.osdef = "Dummy Output", F.ndev = 1;
    AudiohostOutput *o = mk("", NULL);
    CHECK(F.trials == 0 && logged("calibration skipped: \"Dummy Output\" is a dummy sink"));
    AudiohostOutRules p;
    audiohost_out_rules(o, &p, NULL);
    CHECK(p.grow == 0 && p.period == 1024);
    audiohost_out_destroy(o);
}
static void t_dummy_driver_not_calibrated(void) {   // SDL's dummy driver: its one device has a plain name
    reset();
    F.driver = "dummy", F.devs[0] = F.osdef = "System audio playback device", F.ndev = 1;
    AudiohostOutput *o = mk("", NULL);
    CHECK(F.trials == 0 && logged("calibration skipped: \"System audio playback device\" is a dummy sink"));
    AudiohostOutRules p;
    audiohost_out_rules(o, &p, NULL);
    CHECK(p.grow == 0 && p.period == 1024);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    CHECK(F.last_period == 1024);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
}
static void t_underrun_step_up(void) {
    reset();
    const char *dir = th_tmpdir();
    AudiohostOutput *o = mk("", dir);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    uint32_t p0 = F.last_period;
    float buf[2 * 240] = {0};
    for (int i = 0; i < 3; i++) {     // primed, then drained while frames still come in: 3 underruns
        F.q = 500, k->queued(k->ctx, s);
        k->submit(k->ctx, s, buf, 240), g_now += 5000000ull;
        F.q = 0, k->queued(k->ctx, s);
    }
    CHECK(logged("[audio] underruns on \"HDMI A\""));
    k->queued(k->ctx, s);             // the stream reopens at the next tick with the longer period
    CHECK(F.last_period == 2 * p0);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
}
static void t_latency_modes_and_overrides(void) {
    reset();
    g_set[0][0] = "NXGLUE_AUDIO_LATENCY", g_set[0][1] = "safe";
    AudiohostOutput *o = mk("", NULL);
    CHECK(F.trials == 0);             // low / safe: no calibration
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    CHECK(F.last_period == 1024 && k->period(k->ctx, s) == 2048);   // the front keeps 2 of these + 1 block
    k->close(k->ctx, s), audiohost_out_destroy(o);
    reset();
    g_set[0][0] = "NXGLUE_AUDIO_LATENCY", g_set[0][1] = "low";
    o = mk("", NULL), k = audiohost_out_get(o), s = k->open(k->ctx, "r", 48000, 2);
    CHECK(k->period(k->ctx, s) == 512);
    k->close(k->ctx, s), audiohost_out_destroy(o);
    reset();
    g_set[0][0] = "NXGLUE_AUDIO_LATENCY", g_set[0][1] = "fixed:480/3000";
    g_set[1][0] = "NXGLUE_AUDIO_API", g_set[1][1] = "sdl:pulseaudio";
    o = mk("", NULL), k = audiohost_out_get(o), s = k->open(k->ctx, "r", 48000, 2);
    CHECK(F.trials == 0 && F.last_period == 480 && k->period(k->ctx, s) == 1500 && !strcmp(F.last_drivers, "pulseaudio"));
    k->close(k->ctx, s), audiohost_out_destroy(o);
    reset();
    g_set[0][0] = "NXGLUE_AUDIO_API", g_set[0][1] = "null";
    o = mk("", NULL), k = audiohost_out_get(o);
    CHECK(k->open(k->ctx, "r", 48000, 2) == NULL && logged("output: none (api null)"));
    audiohost_out_destroy(o);
}
static void t_volume_and_wav_tee(void) {
    reset();
    char wav[300];
    snprintf(wav, sizeof wav, "%s/cap-%%s.wav", th_tmpdir());
    g_set[0][0] = "NXGLUE_DEBUG_TEST:audio_wav", g_set[0][1] = wav;
    AudiohostOutput *o = mk("", NULL);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    float buf[2 * 256] = {0.25f};
    audiohost_out_set_gain(o, 40);
    k->submit(k->ctx, s, buf, 256);
    CHECK(g_gain > 0.399f && g_gain < 0.401f);   // Volume 40 %
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
    char path[320];
    snprintf(path, sizeof path, "%s/cap-r.wav", th_tmpdir());
    FILE *f = fopen(path, "rb");
    CHECK(f);
    fseek(f, 0, SEEK_END);
    CHECK(ftell(f) == 44 + 256 * 8);
    fclose(f);
}

static void t_test_switch(void) {
    reset();
    g_set[0][0] = "NXGLUE_DEBUG_TEST:audio_test_switch", g_set[0][1] = "1=#2;2=system";
    AudiohostOutput *o = mk("", NULL);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    k->queued(k->ctx, s);
    CHECK(F.last_dev[0] == 0);
    g_now += 1100000000ull;
    k->queued(k->ctx, s);
    CHECK(!strcmp(F.last_dev, "USB B") && logged("[audio] test switch at 1s: #2"));
    g_now += 1000000000ull;
    k->queued(k->ctx, s);
    CHECK(F.last_dev[0] == 0);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
}


// ---- the display rule (owner 12-10): the default plays on the display's device; System default = the OS default
static char g_disp_seen[128];
static int f_lookup(const char *display, const char (*devs)[AUDIOHOST_OUT_NAME], int ndev, char *out, size_t on, char *why, size_t wn) {
    (void)devs, (void)ndev;
    snprintf(g_disp_seen, sizeof g_disp_seen, "%s", display);
    if (strcmp(display, "HDMI-A-2")) { snprintf(why, wn, "connector %s carries no audio", display); return -1; }
    snprintf(out, on, "USB B"), snprintf(why, wn, "fake");
    return 0;
}
static void t_display_rule(void) {
    reset();
    audiohost__out_display_lookup_set(f_lookup);
    AudiohostOutput *o = mk("", NULL);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "r", 48000, 2);
    CHECK(s && F.last_dev[0] == 0);   // the display is not known yet: the OS default
    CHECK(logged("setting display (not known yet: the system default)"));
    audiohost_out_set_display(o, "HDMI-A-2");
    k->queued(k->ctx, s);
    CHECK(!strcmp(F.last_dev, "USB B") && !strcmp(g_disp_seen, "HDMI-A-2"));
    CHECK(logged("[audio] display \"HDMI-A-2\": device \"USB B\" (fake)"));
    CHECK(logged("setting display (\"HDMI-A-2\"), device \"USB B\", OS default \"HDMI A\""));
    AudiohostOutCurrent cur;
    memset(&cur, 0, sizeof cur), cur.size = sizeof cur;
    audiohost_out_current(o, &cur);
    CHECK(cur.connected && !strcmp(cur.setting, "") && !strcmp(cur.device, "USB B"));
    audiohost_out_select(o, "system");   // the row's System default: the OS default, whatever the display has
    k->queued(k->ctx, s);
    CHECK(F.last_dev[0] == 0 && logged("choice stored: system default"));
    audiohost_out_current(o, &cur);
    CHECK(!strcmp(cur.setting, "system"));
    audiohost_out_select(o, "");
    k->queued(k->ctx, s);
    CHECK(!strcmp(F.last_dev, "USB B") && logged("choice stored: display (default)"));
    audiohost_out_set_display(o, "DSI-1");   // a display without audio: the OS default
    k->queued(k->ctx, s);
    CHECK(F.last_dev[0] == 0 && logged("[audio] display \"DSI-1\": no audio device found (connector DSI-1 carries no audio)"));
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
    reset();   // a saved device that is gone falls back to the display rule, never silent
    o = mk("Gone Headset", NULL);
    audiohost_out_set_display(o, "HDMI-A-2");
    k = audiohost_out_get(o);
    s = k->open(k->ctx, "r", 48000, 2);
    k->queued(k->ctx, s);
    CHECK(s && !strcmp(F.last_dev, "USB B"));
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
    audiohost__out_display_lookup_set(NULL);
}

// rock5 ROCKNIX 12-10 (pactl list sinks, trimmed): four "Built-in Audio Stereo" sinks and the DualShock 4's jack
static const char k_rock5_pactl[] =
    "Sink #60\n\tName: alsa_output._sys_devices_platform_dp0-sound_sound_card5.stereo-fallback\n\tDescription: Built-in Audio Stereo\n"
    "\tProperties:\n\t\talsa.card = \"5\"\n\t\talsa.card_name = \"rockchip-dp0\"\n\t\talsa.device = \"0\"\n"
    "Sink #61\n\tDescription: Built-in Audio Stereo\n\tProperties:\n\t\talsa.card = \"1\"\n\t\talsa.card_name = \"rockchip-es8316\"\n\t\talsa.device = \"0\"\n"
    "Sink #63\n\tDescription: Built-in Audio Stereo\n\tProperties:\n\t\talsa.card = \"3\"\n\t\talsa.card_name = \"rockchip-hdmi0\"\n\t\talsa.device = \"0\"\n"
    "Sink #64\n\tDescription: Built-in Audio Stereo\n\tProperties:\n\t\tapi.alsa.pcm.card = \"4\"\n\t\talsa.card = \"4\"\n\t\talsa.card_name = \"rockchip-hdmi1\"\n\t\talsa.device = \"0\"\n"
    "Sink #403\n\tDescription: DualShock 4 [CUH-ZCT2x] Analog Stereo\n\tProperties:\n\t\talsa.card = \"2\"\n\t\talsa.card_name = \"Wireless Controller\"\n\t\talsa.device = \"0\"\n";
static void t_display_facts(void) {
    AudiohostSinkFact s[8];
    int ns = audiohost__pactl_parse(k_rock5_pactl, s, 8);
    CHECK(ns == 5 && s[3].serial == 64 && s[3].card == 4 && s[3].device == 0 && !strcmp(s[3].card_name, "rockchip-hdmi1"));
    CHECK(!strcmp(s[4].desc, "DualShock 4 [CUH-ZCT2x] Analog Stereo"));
    // the connector: by name in SDL's display name, by monitor name, else the only connected one
    AudiohostDisplayFact all[3] = {{"HDMI-A-1", "HDMI", 1, 0, ""}, {"HDMI-A-2", "HDMI", 2, 1, "KTC H27T22"}, {"DP-1", "DP", 1, 0, ""}}, d;
    CHECK(!audiohost__display_choose("HDMI-A-2", all, 3, &d) && !strcmp(d.conn, "HDMI-A-2") && d.connected == 1);
    CHECK(!audiohost__display_choose("Some Maker KTC H27T22", all, 3, &d) && !strcmp(d.conn, "HDMI-A-2"));
    CHECK(!audiohost__display_choose("H27T22", all, 3, &d) && !strcmp(d.conn, "HDMI-A-2"));   // (part of the EDID name)
    CHECK(!audiohost__display_choose("Dell Inc. U2720Q (DP-1)", all, 3, &d) && !strcmp(d.conn, "DP-1"));
    CHECK(!audiohost__display_choose("whatever", all, 3, &d) && !strcmp(d.conn, "HDMI-A-2"));   // (the only connected one)
    CHECK(!audiohost__display_choose("HDMI-A-22", all, 3, &d) && !strcmp(d.conn, "HDMI-A-2"));   // (not a token: only connected)
    // rock5: no ELD control, the hdmi1 card's jack is plugged, one display -> the hdmi1 sink
    audiohost__display_choose("HDMI-A-2", all, 3, &d);
    AudiohostCardFact c[3] = {{3, -1, 1, 0, 0, ""}, {4, -1, 1, 1, 0, ""}, {5, -1, 1, 0, 0, ""}};
    char why[200];
    int k = audiohost__display_pick(&d, c, 3, s, ns, why, sizeof why);
    CHECK(k == 3 && strstr(why, "plugged display jack"));
    const char devs[5][AUDIOHOST_OUT_NAME] = {"Built-in Audio Stereo", "Built-in Audio Stereo #2", "Built-in Audio Stereo #3",
                                              "Built-in Audio Stereo #4", "DualShock 4 [CUH-ZCT2x] Analog Stereo"};
    char out[AUDIOHOST_OUT_NAME];
    CHECK(!audiohost__sink_device(s, ns, k, devs, 5, out, sizeof out) && !strcmp(out, "Built-in Audio Stereo #4"));
    CHECK(audiohost__sink_device(s, ns, k, devs, 4, out, sizeof out) == -1);   // the lists differ: no name
    // no jack facts (two displays): the card named after the connector (HDMI-A-2 -> ...hdmi1)
    d.connected = 2;
    k = audiohost__display_pick(&d, c, 3, s, ns, why, sizeof why);
    CHECK(k == 3 && strstr(why, "card name rockchip-hdmi1"));
    // a desktop: the ELD's monitor name picks the PCM device of the window's monitor
    AudiohostSinkFact ds[2] = {{10, 0, 3, "HDMI / DisplayPort Digital Stereo", "HDA ATI HDMI"},
                               {11, 0, 7, "HDMI / DisplayPort 2 Digital Stereo", "HDA ATI HDMI"}};
    AudiohostCardFact dc[2] = {{0, 3, 1, -1, 1, "LG ULTRAGEAR"}, {0, 7, 1, -1, 1, "DELL U2720Q"}};
    AudiohostDisplayFact dd = {"DP-2", "DP", 2, 2, "DELL U2720Q"};
    CHECK(audiohost__display_pick(&dd, dc, 2, ds, 2, why, sizeof why) == 1 && strstr(why, "ELD monitor"));
    AudiohostDisplayFact dsi = {"DSI-1", "DSI", 1, 1, ""};
    CHECK(audiohost__display_pick(&dsi, dc, 2, ds, 2, why, sizeof why) == -1 && strstr(why, "carries no audio"));
    // EDID descriptor 0xFC and the ELD's monitor name
    unsigned char edid[128] = {0};
    static const unsigned char desc[18] = {0, 0, 0, 0xFC, 0, 'K', 'T', 'C', ' ', 'H', '2', '7', 'T', '2', '2', '\n', ' ', ' '};
    memcpy(edid + 72, desc, 18);
    audiohost__edid_name(edid, sizeof edid, out, sizeof out);
    CHECK(!strcmp(out, "KTC H27T22"));
    unsigned char eld[40] = {0};
    eld[4] = 11;
    memcpy(eld + 20, "DELL U2720Q", 11);
    audiohost__eld_name(eld, sizeof eld, out, sizeof out);
    CHECK(!strcmp(out, "DELL U2720Q"));
}

static const th_case cases[] = {
    TH_CASE(t_test_switch, "CONTRACTS 5.2: the gates' scripted switch"),
    TH_CASE(t_default_follows_the_os, "CONTRACTS 5.2: device rule 1"),
    TH_CASE(t_saved_present_and_absent, "CONTRACTS 5.2: device rule 2-3"),
    TH_CASE(t_no_driver_and_no_device, "CONTRACTS 5.2: device rule 4"),
    TH_CASE(t_profile_table, "CONTRACTS 5.3: profile table"),
    TH_CASE(t_pick, "CONTRACTS 5.4: calibration choice"),
    TH_CASE(t_calibration_cache_and_device_change, "CONTRACTS 5.4: cache, rerun on device change"),
    TH_CASE(t_dummy_sink_not_calibrated, "CONTRACTS 5.4: dummy sink"),
    TH_CASE(t_dummy_driver_not_calibrated, "CONTRACTS 5.3/5.4: every device of a dummy driver is a dummy sink"),
    TH_CASE(t_underrun_step_up, "CONTRACTS 5.4: one step up on underruns, saved"),
    TH_CASE(t_latency_modes_and_overrides, "CONTRACTS 5.3: low / safe / overrides"),
    TH_CASE(t_volume_and_wav_tee, "CONTRACTS 5.2: Volume, WAV tee"),
    TH_CASE(t_display_rule, "CONTRACTS 5.2: the display rule (owner 12-10)"),
    TH_CASE(t_display_facts, "CONTRACTS 5.2: display -> connector -> card -> sink -> device"),
};
TH_MAIN(cases)
