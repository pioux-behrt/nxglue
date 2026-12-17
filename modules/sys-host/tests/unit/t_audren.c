// tests/unit/t_audren.c: audio renderer regression tests, written before the module moves in (M2).
// SPDX-License-Identifier: MIT
//
// a77728a / cf9f2e2 (11-12, 11-13, every port): a REV9+ client uses EffectInfoVersion2, whose OutStatus is 0x90 bytes
// per effect (state, reserved, 0x80 result state); with a 0x10 stride every effect after slot 0 read its state from
// the wrong place and IsXxxRemovable never became true (one game's first course stalled on it). REV8 and older keep 0x10.
// Layout source: the ports' audio.c (which follows Ryujinx's AudioRenderer, MIT) and the stride the game's own SDK
// client walks (measured 11-12 on one game). Inputs here are synthetic.
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"

#define REV(n) (0x00564552u | (uint32_t)('0' + (n)) << 24)   // "REV<n>" as the client writes it (little-endian word)
#define IN_EFFECT 0xC0u

typedef struct Rig {
    FakeHost f;
    FakeClock clock;
    SyshostBackHashSink sink;
    SyshostInstance *inst;
    uint32_t renderer;
} Rig;

static void rig_open(Rig *g, uint32_t rev, uint32_t effects) {
    fake_host_init(&g->f, SYSHOST_GUEST_LP64, 4u << 20);
    fake_clock_init(&g->clock, 0, 1700000000);
    syshost__back_sink_hash_init(&g->sink);
    g->inst = fake_instance(&g->f, NULL);
    SyshostBack b;
    fake_back(&b, &g->clock, &g->sink.sink, NULL, NULL);
    syshost__test_set_back(g->inst, &b);
    uint32_t svc = syshost_service_open(g->inst, "audren:u");
    CHECKF(svc != 0, "audren:u is not in sys-host (M2)");
    // OpenAudioRenderer(AudioRendererParameter, work size, aruid; copy: transfer memory, process)
    uint32_t p[0x40 / 4] = { 0 };
    p[0] = 48000, p[1] = 240, p[2] = 2, p[3] = 0;   // rate, samples per frame, mix buffers, submixes
    p[4] = 0, p[5] = 1, p[6] = effects, p[7] = 0;   // voices, sinks, effects, performance frames
    p[9] = 0, p[12] = rev;                          // splitters, revision
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = 4, q.cmd = 0, q.data = (const uint8_t *)p, q.data_size = sizeof p;
    q.copy_handles[0] = fake_tmem_add(&g->f, 0x10000), q.copy_handles[1] = 0xFFFF8001u, q.ncopy = 2;
    SyshostResp r;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    CHECK_EQ(syshost_object_request(g->inst, svc, &q, &r), SYSHOST_OK);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nobjects, 1);
    g->renderer = r.objects[0];
}

// RequestUpdate with only the effects section filled: effect i enabled when enabled_mask bit i is set.
// Returns the out-buffer (host pointer) and its header words.
static uint8_t *request_update(Rig *g, uint32_t rev, uint32_t neffects, uint32_t enabled_mask, uint32_t out_size) {
    uint64_t in_ga, out_ga;
    uint32_t in_size = 0x40 + neffects * IN_EFFECT;
    uint8_t *in = (uint8_t *)fake_guest_alloc(&g->f, in_size, &in_ga);
    uint8_t *out = (uint8_t *)fake_guest_alloc(&g->f, out_size, &out_ga);
    CHECK(in && out);
    uint32_t *h = (uint32_t *)in;
    h[0] = rev;
    h[5] = neffects * IN_EFFECT;                    // effects section size (behavior, pools, voices, ... empty)
    h[9] = in_size;
    for (uint32_t i = 0; i < neffects; i++) {
        uint8_t *e = in + 0x40 + i * IN_EFFECT;
        e[0] = 3;                                   // (type: an aux / delay / reverb kind; content unused here)
        e[2] = (uint8_t)((enabled_mask >> i) & 1);
    }
    memset(out, 0xEE, out_size);
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = 4, q.cmd = 4;       // IAudioRenderer::RequestUpdate
    q.a[0].addr = in_ga, q.a[0].size = in_size, q.na = 1;
    q.b[0].addr = out_ga, q.b[0].size = out_size, q.nb = 1;
    SyshostResp r;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    CHECK_EQ(syshost_object_request(g->inst, g->renderer, &q, &r), SYSHOST_OK);
    CHECK_EQ(r.result, 0);
    return out;
}

static void t_rev9_effect_out_status_stride_0x90(void) {
    Rig g;
    rig_open(&g, REV(9), 3);
    uint8_t *out = request_update(&g, REV(9), 3, 0x5 /* 0 and 2 on, 1 off */, 0x400);
    const uint32_t *oh = (const uint32_t *)out;
    CHECK_EQ(oh[0], REV(9));
    CHECK_EQ(oh[5], 3 * 0x90);                      // effects out-status section size
    CHECK_EQ(out[0x40 + 0 * 0x90], 3);              // EffectState Enabled
    CHECK_EQ(out[0x40 + 1 * 0x90], 4);              // Disabled
    CHECK_EQ(out[0x40 + 2 * 0x90], 3);
    CHECK_EQ(out[0x40 + 0x10], 0);                  // (a 0x10 stride would have put effect 1 here)
    syshost_destroy(g.inst);
}
static void t_rev8_effect_out_status_stride_0x10(void) {   // the older clients keep EffectInfoVersion1
    Rig g;
    rig_open(&g, REV(8), 2);
    uint8_t *out = request_update(&g, REV(8), 2, 0x2, 0x400);
    const uint32_t *oh = (const uint32_t *)out;
    CHECK_EQ(oh[5], 2 * 0x10);
    CHECK_EQ(out[0x40], 4);
    CHECK_EQ(out[0x50], 3);
    syshost_destroy(g.inst);
}
static void t_effect_out_status_stops_at_buffer_end(void) {   // a short out-buffer is never overrun
    Rig g;
    rig_open(&g, REV(9), 4);
    uint8_t *out = request_update(&g, REV(9), 4, 0xF, 0x40 + 2 * 0x90);
    CHECK_EQ(out[0x40], 3);
    CHECK_EQ(out[0x40 + 0x90], 3);
    syshost_destroy(g.inst);
}


// The renderer thread is the audren timer: on a fake clock, one frame per period into the sink (no device queue),
// the event signalled per frame; a stopped renderer sends silence; reset stops the timer and closes the stream.
static uint32_t simple_cmd(Rig *g, uint32_t obj, uint32_t cmd, SyshostResp *r) {
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = 4, q.cmd = cmd;
    memset(r, 0, sizeof *r);
    r->size = sizeof *r;
    CHECK_EQ(syshost_object_request(g->inst, obj, &q, r), SYSHOST_OK);
    return r->result;
}
static void t_renderer_timer_frames_and_reset(void) {
    Rig g;
    rig_open(&g, REV(9), 0);
    CHECK_EQ(g.sink.opened, 1);
    CHECK_EQ(g.sink.channels, 2);
    SyshostResp r;
    simple_cmd(&g, g.renderer, 7, &r);                       // GetSystemEvent: a readable handle
    CHECK_EQ(r.ncopy, 1);
    fake_clock_advance(&g.clock, 10 * 5000000ull);           // 240 samples at 48 kHz = 5 ms
    CHECK_EQ(g.sink.frames, 10 * 240);
    CHECK_EQ(g.sink.nonzero_frames, 0);                      // (stopped: silence)
    CHECK_EQ(g.f.event_signals[1], 10);
    simple_cmd(&g, g.renderer, 5, &r);                       // Start
    fake_clock_advance(&g.clock, 5000000ull);
    CHECK_EQ(g.sink.frames, 11 * 240);
    CHECK_EQ(syshost_reset(g.inst), SYSHOST_OK);
    CHECK_EQ(g.sink.closed, 1);
    fake_clock_advance(&g.clock, 10 * 5000000ull);
    CHECK_EQ(g.sink.frames, 11 * 240);                       // (the timer is gone)
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = 4, q.cmd = 3;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    CHECK_EQ(syshost_object_request(g.inst, g.renderer, &q, &r), SYSHOST_E_NOT_FOUND);   // (its object left the table)
    syshost_object_release(g.inst, g.renderer);              // (a no-op)
    syshost_destroy(g.inst);
}
static void t_work_buffer_profile_value(void) {             // design appendix B: a named value, not a silent pick
    Rig g;
    rig_open(&g, REV(9), 0);
    uint32_t svc = syshost_service_open(g.inst, "audren:u");
    SyshostResp r;
    simple_cmd(&g, svc, 1, &r);
    uint64_t v;
    memcpy(&v, r.data, 8);
    CHECK_EQ(v, 0x200000);
    CHECK_EQ(r.data_size, 8);
    syshost_destroy(g.inst);
}

static void t_oversize_sample_count_refused(void) {         // a guest count above the render block must not reach render_frame
    Rig g;
    rig_open(&g, REV(9), 0);
    uint32_t svc = syshost_service_open(g.inst, "audren:u");
    uint32_t p[0x40 / 4] = { 0 };
    p[0] = 48000, p[1] = 100000, p[2] = 2, p[5] = 1, p[12] = REV(9);
    SyshostReq q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = 4, q.cmd = 0, q.data = (const uint8_t *)p, q.data_size = sizeof p;
    q.copy_handles[0] = fake_tmem_add(&g.f, 0x10000), q.copy_handles[1] = 0xFFFF8001u, q.ncopy = 2;
    SyshostResp r;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    CHECK_EQ(syshost_object_request(g.inst, svc, &q, &r), SYSHOST_OK);
    CHECK_EQ(r.result, 0x4F9);
    CHECK_EQ(r.nobjects, 0);
    p[1] = 4096;                                              // the limit itself is accepted
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    CHECK_EQ(syshost_object_request(g.inst, svc, &q, &r), SYSHOST_OK);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nobjects, 1);
    syshost_destroy(g.inst);
}

static const th_case cases[] = {
    TH_CASE(t_rev9_effect_out_status_stride_0x90, "CONTRACTS 4.2 audren; a77728a"),
    TH_CASE(t_rev8_effect_out_status_stride_0x10, "CONTRACTS 4.2 audren"),
    TH_CASE(t_effect_out_status_stops_at_buffer_end, "CONTRACTS 4.2 audren"),
    TH_CASE(t_renderer_timer_frames_and_reset, "CONTRACTS 4.2 audren timer; 2.3 reset"),
    TH_CASE(t_work_buffer_profile_value, "CONTRACTS 4.2 work buffer"),
    TH_CASE(t_oversize_sample_count_refused, "CONTRACTS 4.2 audren; audio-host design 4.6"),
};
TH_MAIN(cases)
