// tests/sdl/t_sdl.c: the SDL3 back end through the library output on SDL's dummy driver (SDL_AUDIO_DRIVER=dummy:
// no device, no sound): start, the device list, a stream, queued / period, gain, a calibration trial.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../th.h"
#include "audiohost_out.h"
#include "audiohost_out_sdl.h"

static char g_log[64][400];
static int g_nlog;
static void f_log(void *ctx, int level, const char *m) {
    (void)ctx, (void)level;
    if (g_nlog < 64) snprintf(g_log[g_nlog++], sizeof g_log[0], "%s", m);
}
static int logged(const char *needle) { for (int i = 0; i < g_nlog; i++) if (strstr(g_log[i], needle)) return 1; return 0; }
static const char *f_setting(void *ctx, const char *name) {
    (void)ctx;
    return !strcmp(name, "NXGLUE_AUDIO_API") ? "sdl:dummy" : NULL;
}

static void t_dummy_driver_stream(void) {
    AudiohostOutFacts f = {sizeof f, "linux", "test", "", "", ""};
    AudiohostOutConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI, c.backend = audiohost_out_backend_sdl(), c.log = f_log;
    c.setting = f_setting, c.facts = &f;
    AudiohostOutput *o = NULL;
    CHECK(audiohost_out_create(&c, &o) == 0);
    AudiohostOutCurrent cur;
    memset(&cur, 0, sizeof cur), cur.size = sizeof cur;
    audiohost_out_current(o, &cur);
    CHECKF(!strcmp(cur.driver, "dummy"), "driver %s", cur.driver);
    CHECK(logged("[audio] calibration on") || logged("calibration skipped"));
    const char *names[8];
    uint32_t n = audiohost_out_devices(o, names, 8);
    CHECK(n >= 1);
    AudiohostOut *k = audiohost_out_get(o);
    void *s = k->open(k->ctx, "t", 48000, 2);
    CHECK(s);
    CHECK(logged("t stream on"));
    float buf[2 * 480];
    for (int i = 0; i < 960; i++) buf[i] = 0.0f;
    CHECK(k->submit(k->ctx, s, buf, 480) == 0);
    uint32_t q = k->queued(k->ctx, s);
    CHECK(q != AUDIOHOST_OUT_NO_QUEUE && q <= 480);
    CHECK(k->period(k->ctx, s) > 0);
    audiohost_out_set_gain(o, 50);
    CHECK(k->submit(k->ctx, s, buf, 480) == 0);
    k->close(k->ctx, s);
    audiohost_out_destroy(o);
}

static const th_case cases[] = {
    TH_CASE(t_dummy_driver_stream, "CONTRACTS 5.6: SDL3 back end"),
};
TH_MAIN(cases)
