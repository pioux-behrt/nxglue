// core/rt bridge, audio side (NXRT_BRIDGE_ABI 2): nxrt_bridge_audio_init makes the audio-host instance on the kernel
// and nxrt_bridge_hos_init hands it to sys-host (here the fake: it records the config). SPDX-License-Identifier: MIT
#include "th.h"   // (first: it sets _GNU_SOURCE)
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "nxglue_rt.h"
#include "nxglue_rt_testing.h"
#include "nxglue_rt_bridge.h"
#include "fake_syshost.h"
#include "bridge_internal.h"
#define W (&nxrt_tw)

static void t_audio_instance_handed_to_hos(void) {
    CHECK(nxrt_test_world(0));
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    AudiohostOutHash h;
    audiohost_out_hash_init(&h);
    NxrtAudioBridgeConfig a;
    memset(&a, 0, sizeof a);
    a.size = sizeof a, a.abi = NXGLUE_ABI, a.settings_prefix = "TEST", a.out = &h.out, a.work_buffer = 0x80000;
    a.abi = 5;   // a former NXRT_BRIDGE_ABI number: one library version now (S2L F2)
    CHECK_EQ(nxrt_bridge_audio_init(&a), NXRT_E_ARG);
    a.abi = NXGLUE_ABI;
    CHECK_EQ(nxrt_bridge_audio_init(&a), NXRT_OK);
    CHECK(nxrt_bridge_audio() != NULL);
    CHECK_EQ(nxrt_bridge_audio_init(&a), NXRT_E_STATE);
    uint32_t root = audiohost_service_open(nxrt_bridge_audio(), "audren:u");
    CHECK(root != 0);                                     // (the real audio-host answers its services)
    NxrtHosBridgeConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI, c.settings_prefix = "TEST";
    CHECK_EQ(nxrt_bridge_hos_init(&c), NXRT_OK);
    CHECK(fake_hos.cfg.audio == nxrt_bridge_audio());     // handed over: sys-host forwards, makes none
    nxrt_bridge_hos_shutdown();
    nxrt_bridge_audio_shutdown();
    CHECK(nxrt_bridge_audio() == NULL);
}

// The audio-port config (additive by size): the bridge makes the library output on the port's back end and applies
// the port's getters (device, Volume, reverb) at create, at nxrt_bridge_audio_apply and before RequestUpdate.
static int fk_starts, vol_calls, g_rev = 1;
static uint32_t g_vol;
static const char *g_dev = "Headset";
static const char *fk_start(void *ctx, const char *drivers) { (void)ctx, (void)drivers; fk_starts++; return "fake"; }
static int fk_devices(void *ctx, char (*names)[AUDIOHOST_OUT_NAME], int cap) {
    (void)ctx;
    static const char *const d[] = {"Speakers", "Headset"};
    int n = 0;
    for (; n < 2 && n < cap; n++) snprintf(names[n], AUDIOHOST_OUT_NAME, "%s", d[n]);
    return n;
}
static int fk_default(void *ctx, char *name, size_t n) { (void)ctx; snprintf(name, n, "Speakers"); return 0; }
static void *fk_open(void *ctx, const char *dev, uint32_t rate, uint32_t ch, uint32_t period) {
    (void)ctx, (void)dev, (void)rate, (void)ch, (void)period;
    return (void *)&fk_starts;
}
static int fk_submit(void *ctx, void *st, const float *f, uint32_t n) { (void)ctx, (void)st, (void)f, (void)n; return 0; }
static uint32_t fk_queued(void *ctx, void *st) { (void)ctx, (void)st; return 0; }
static void fk_close(void *ctx, void *st) { (void)ctx, (void)st; }
static const char *get_dev(void *ctx) { CHECK(ctx == (void *)0xA0); return g_dev; }
static uint32_t get_vol(void *ctx) { CHECK(ctx == (void *)0xA0); vol_calls++; return g_vol; }
static int get_rev(void *ctx) { CHECK(ctx == (void *)0xA0); return g_rev; }
static const char *current(void) {
    static AudiohostOutCurrent c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c;
    audiohost_out_current(nxrt_bridge_audio_output(), &c);
    return c.setting;
}

static void t_audio_port_config(void) {
    CHECK(nxrt_test_world(0));
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    AudiohostOutBackend be;
    memset(&be, 0, sizeof be);
    be.size = sizeof be, be.name = "fake", be.start = fk_start, be.devices = fk_devices, be.default_device = fk_default;
    be.open = fk_open, be.submit = fk_submit, be.queued = fk_queued, be.close = fk_close;   // (all five required)
    NxrtAudioBridgeConfig a;
    memset(&a, 0, sizeof a);
    a.size = sizeof a, a.abi = NXGLUE_ABI, a.settings_prefix = "TEST", a.work_buffer = 0x10000;
    a.backend = &be, a.port_ctx = (void *)0xA0, a.audio_device = get_dev, a.volume_percent = get_vol, a.reverb = get_rev;
    AudiohostOutHash h;
    audiohost_out_hash_init(&h);
    a.out = &h.out;
    CHECK_EQ(nxrt_bridge_audio_init(&a), NXRT_E_ARG);     // (one output: the port's or the bridge's, not both)
    CHECK(nxrt_bridge_audio() == NULL);
    a.out = NULL;
    CHECK(nxrt_bridge_audio_devices(NULL, 0) == 0);       // (no output yet)
    g_vol = 0;                                            // (a muted menu)
    CHECK_EQ(nxrt_bridge_audio_init(&a), NXRT_OK);
    CHECK(nxrt_bridge_audio() != NULL);
    CHECK(nxrt_bridge_audio_output() != NULL);
    CHECK_EQ(fk_starts, 1);                               // (the back end was taken and started)
    CHECK(vol_calls >= 1);
    CHECK(!strcmp(current(), "Headset"));                // the saved choice at create
    const char *names[4] = {0};
    uint32_t n = nxrt_bridge_audio_devices(names, 4);
    CHECK_EQ(n, 2u);
    CHECK(!strcmp(names[0], "Speakers") && !strcmp(names[1], "Headset"));
    nxrt_bridge_audio_select("");                         // the Audio output row: the system default
    CHECK(!strcmp(current(), ""));
    g_dev = "Speakers", g_vol = 80;
    int before = vol_calls;
    nxrt_bridge_audio_apply();                            // (NXRT_BOOT_LOADED: the port's settings are read)
    CHECK(!strcmp(current(), "Speakers"));
    CHECK_EQ(vol_calls, before + 1);
    // before each RequestUpdate (IAudioRenderer cmd 4 / 10): the reverb switch and Volume, live; nothing else
    int64_t r = -1;
    g_rev = 0, before = vol_calls;
    nxrt_bridge__audio_before_request("IAudioDevice", 4);
    nxrt_bridge__audio_before_request("IAudioRenderer", 5);
    CHECK_EQ(vol_calls, before);
    nxrt_bridge__audio_before_request("IAudioRenderer", 4);
    CHECK_EQ(vol_calls, before + 1);
    CHECK_EQ(audiohost_get(nxrt_bridge_audio(), AUDIOHOST_SET_REVERB, &r), AUDIOHOST_OK);
    CHECK_EQ(r, 0);
    g_rev = 1;
    nxrt_bridge__audio_before_request("IAudioRenderer", 10);
    CHECK_EQ(audiohost_get(nxrt_bridge_audio(), AUDIOHOST_SET_REVERB, &r), AUDIOHOST_OK);
    CHECK_EQ(r, 1);
    CHECK_EQ(vol_calls, before + 2);
    nxrt_bridge_audio_shutdown();
    CHECK(nxrt_bridge_audio() == NULL && nxrt_bridge_audio_output() == NULL);
    nxrt_bridge_audio_apply();                            // (no output: no-ops)
    nxrt_bridge_audio_select("x");
    nxrt_bridge__audio_before_request("IAudioRenderer", 4);
}

// A config that ends at work_buffer (an older port, built before the audio-port config) is as before.
static void t_audio_short_config(void) {
    CHECK(nxrt_test_world(0));
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    AudiohostOutHash h;
    audiohost_out_hash_init(&h);
    NxrtAudioBridgeConfig a;
    memset(&a, 0xEE, sizeof a);                           // (the new fields are garbage: past the given size)
    a.size = (uint32_t)(offsetof(NxrtAudioBridgeConfig, work_buffer) + sizeof a.work_buffer);
    a.abi = NXGLUE_ABI, a.settings_prefix = "TEST", a.guest_abi = 0, a.reserved0 = 0, a.out = &h.out, a.work_buffer = 0;
    CHECK_EQ(nxrt_bridge_audio_init(&a), NXRT_OK);
    CHECK(nxrt_bridge_audio_output() == NULL);            // (the port's output; nothing made here)
    CHECK(nxrt_bridge_audio_devices(NULL, 0) == 0);
    nxrt_bridge_audio_shutdown();
}

static const th_case cases[] = {
    TH_CASE(t_audio_instance_handed_to_hos, "core/rt CONTRACTS 7 (bridge ABI 2: audio-host)"),
    TH_CASE(t_audio_port_config, "core/rt CONTRACTS 7 (the audio-port config: the bridge's library output)"),
    TH_CASE(t_audio_short_config, "core/rt CONTRACTS 7 (the audio-port config is additive by size)"),
};
TH_MAIN(cases)
