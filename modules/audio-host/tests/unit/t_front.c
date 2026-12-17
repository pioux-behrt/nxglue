// tests/unit/t_front.c: the front's services through the public calls (audren:u, audout:u, hwopus), the settings hook
// and the object table. SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"
#include <opus.h>
#include "front_internal.h"

#define REVW(n) (0x00564552u | (uint32_t)('0' + (n)) << 24)

static int req(AudiohostInstance *inst, uint32_t obj, AudiohostReq *q, AudiohostResp *r) {
    q->size = sizeof *q;
    memset(r, 0, sizeof *r);
    r->size = sizeof *r;
    return audiohost_object_request(inst, obj, q, r);
}
static uint32_t open_renderer(AudiohostInstance *inst, uint32_t svc, uint32_t rev, uint32_t samples, uint32_t effects, uint32_t *result) {
    uint32_t p[0x40 / 4] = { 0 };
    p[0] = 48000, p[1] = samples, p[2] = 2, p[5] = 1, p[6] = effects, p[12] = rev;
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 0, q.data = (const uint8_t *)p, q.data_size = sizeof p;
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_OK);
    *result = r.result;
    return r.nobjects ? r.objects[0] : 0;
}

static void t_services_and_ids(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t a = audiohost_service_open(inst, "audren:u"), b = audiohost_service_open(inst, "audout:u");
    uint32_t c = audiohost_service_open(inst, "hwopus");
    CHECK(a && b && c && a != b && b != c);
    CHECK_EQ(audiohost_service_open(inst, "time:u"), 0);   // not audio-host's
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    CHECK_EQ(req(inst, 9999, &q, &r), AUDIOHOST_E_NOT_FOUND);
    audiohost_object_release(inst, a);
    CHECK_EQ(req(inst, a, &q, &r), AUDIOHOST_E_NOT_FOUND);
    CHECK(audiohost_service_open(inst, "audren:u") > c);   // ids are never reused
    audiohost_destroy(inst);
    fake_host_free(&f);
}

static void t_oversize_sample_count_refused(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "audren:u"), rc;
    CHECK_EQ(open_renderer(inst, svc, REVW(8), 4097, 0, &rc), 0);
    CHECK_EQ(rc, 0x4F9);
    CHECK(open_renderer(inst, svc, REVW(8), 4096, 0, &rc) != 0);
    CHECK_EQ(rc, 0);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

static void t_work_buffer_and_settings_hook(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.size = sizeof cfg, cfg.abi = NXGLUE_ABI, cfg.host = &f.host, cfg.work_buffer = 0x10000;
    AudiohostInstance *inst = NULL;
    CHECK_EQ(audiohost_create(&cfg, &inst), AUDIOHOST_OK);
    uint32_t svc = audiohost_service_open(inst, "audren:u");
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 1;
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_OK);
    uint64_t wb;
    memcpy(&wb, r.data, 8);
    CHECK_EQ(wb, 0x10000);
    audiohost_destroy(inst);
    // the host's setting hook answers (and wins over the environment)
    setenv("AUDIOHOST_AUDREN_WORK_BUFFER", "0x30000", 1);
    fake_set(&f, "AUDIOHOST_AUDREN_WORK_BUFFER", "0x40000");
    CHECK_EQ(audiohost_create(&cfg, &inst), AUDIOHOST_OK);
    CHECK_EQ(inst->work_buffer, 0x40000);
    audiohost_destroy(inst);
    // no hook: the environment, AUDIOHOST_<X> then <prefix>_<X>
    f.host.setting = NULL;
    cfg.settings_prefix = "PFX";
    CHECK_EQ(audiohost_create(&cfg, &inst), AUDIOHOST_OK);
    CHECK_EQ(inst->work_buffer, 0x30000);
    audiohost_destroy(inst);
    unsetenv("AUDIOHOST_AUDREN_WORK_BUFFER");
    setenv("PFX_AUDREN_WORK_BUFFER", "0x50000", 1);
    CHECK_EQ(audiohost_create(&cfg, &inst), AUDIOHOST_OK);
    CHECK_EQ(inst->work_buffer, 0x50000);
    audiohost_destroy(inst);
    unsetenv("PFX_AUDREN_WORK_BUFFER");
    cfg.abi = NXGLUE_ABI + 1;
    CHECK_EQ(audiohost_create(&cfg, &inst), AUDIOHOST_E_ABI);
    fake_host_free(&f);
}

// the effect out-status stride: 0x90 per effect from REV9 on, 0x10 before
static uint32_t stride_seen(uint32_t rev) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    AudiohostInstance *inst = fake_instance(&f, NULL, &c.clock, NULL);
    uint32_t svc = audiohost_service_open(inst, "audren:u"), rc;
    uint32_t ren = open_renderer(inst, svc, rev, 240, 2, &rc);
    CHECK(ren);
    uint64_t in_ga, out_ga;
    uint8_t *in = (uint8_t *)fake_guest_alloc(&f, 0x40 + 2 * 0xC0, &in_ga), *out = (uint8_t *)fake_guest_alloc(&f, 0x400, &out_ga);
    uint32_t *h = (uint32_t *)in;
    memset(in, 0, 0x40 + 2 * 0xC0);
    h[0] = rev, h[5] = 2 * 0xC0, h[15] = 0x40 + 2 * 0xC0;
    in[0x40 + 2] = 1, in[0x40 + 0xC0 + 2] = 0;
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 4, q.a[0].addr = in_ga, q.a[0].size = 0x40 + 2 * 0xC0, q.na = 1, q.b[0].addr = out_ga, q.b[0].size = 0x400, q.nb = 1;
    CHECK_EQ(req(inst, ren, &q, &r), AUDIOHOST_OK);
    uint32_t effects_out = ((uint32_t *)out)[5];
    CHECK_EQ(out[0x40], 3);   // effect 0 enabled
    audiohost_destroy(inst);
    fake_host_free(&f);
    return effects_out / 2;
}
static void t_effect_out_status_stride(void) {
    CHECK_EQ(stride_seen(REVW(9)), 0x90);
    CHECK_EQ(stride_seen(REVW(8)), 0x10);
}

// VoiceInParameter from REV15: float biquads (0x18 each), 0x188 bytes, the later fields 0x18 on. The stride follows the
// section size per voice; voice 1 (not only voice 0) must come out right in both layouts.
static Renderer *renderer_of(AudiohostInstance *inst, uint32_t id) {
    for (int i = 0; i < AUDIOHOST_MAX_OBJECTS; i++)
        if (inst->obj[i].id == id && inst->obj[i].kind == AUDIOHOST_OBJ_RENDERER) return (Renderer *)inst->obj[i].p;
    return NULL;
}
static void voice_layout_case(uint32_t rev, uint32_t stride) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    AudiohostInstance *inst = fake_instance(&f, NULL, &c.clock, NULL);
    uint32_t svc = audiohost_service_open(inst, "audren:u");
    uint32_t p[0x40 / 4] = { 0 };
    p[0] = 48000, p[1] = 240, p[2] = 2, p[4] = 2, p[5] = 1, p[12] = rev;   // two voices
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 0, q.data = (const uint8_t *)p, q.data_size = sizeof p;
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_OK);
    CHECK_EQ(r.result, 0);
    uint32_t ren = r.nobjects ? r.objects[0] : 0;
    Renderer *rr = renderer_of(inst, ren);
    CHECK(rr != NULL);
    if (!rr) return;
    const uint32_t d = stride - 0x170, total = 0x40 + 2 * stride;
    uint64_t in_ga, out_ga;
    uint8_t *in = (uint8_t *)fake_guest_alloc(&f, total + 0x40, &in_ga), *out = (uint8_t *)fake_guest_alloc(&f, 0x400, &out_ga);
    memset(in, 0, total + 0x40);
    uint32_t *h = (uint32_t *)in;
    h[0] = rev, h[3] = 2 * stride, h[15] = total;
    uint8_t *v = in + 0x40 + stride;   // voice 1
    int32_t mix = 3, chans = 1;
    float pitch = 1.0f, vol = 0.5f;
    uint64_t wb_addr = 0x123450, wb_size = 0x800;
    v[8] = 1, v[9] = 1, v[10] = 1, v[11] = 1;    // new, in use, play, PCM16
    memcpy(v + 24, &chans, 4), memcpy(v + 28, &pitch, 4), memcpy(v + 32, &vol, 4);
    const float k[5] = { 0.25f, 0.5f, 0.25f, -0.125f, 0.0625f };
    v[36] = 1;   // biquad 0 on
    if (stride == 0x188) {
        memcpy(v + 36 + 4, k, sizeof k);
    } else {
        for (int i = 0; i < 5; i++) { int16_t s = (int16_t)(k[i] * 16384.0f); memcpy(v + 36 + 2 + 2 * i, &s, 2); }
    }
    memcpy(v + 88 + d, &mix, 4);
    memcpy(v + 96 + d, &wb_addr, 8), memcpy(v + 96 + d + 8, &wb_size, 8);   // wave buffer 0, not yet sent
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 4, q.a[0].addr = in_ga, q.a[0].size = total + 0x40, q.na = 1, q.b[0].addr = out_ga, q.b[0].size = 0x400, q.nb = 1;
    CHECK_EQ(req(inst, ren, &q, &r), AUDIOHOST_OK);
    const Voice *vo = &rr->g.voice[1];
    CHECK_EQ(rr->voice_stride, stride);
    CHECK_EQ(vo->in_use, 1);
    CHECK_EQ(vo->mix_id, 3);
    CHECK_EQ(vo->wb[0].addr, wb_addr);
    CHECK_EQ(vo->wb[0].size, wb_size);
    CHECK_EQ(vo->bq_on[0], 1);
    CHECK_EQ(vo->bq_on[1], 0);
    for (int i = 0; i < 5; i++) CHECK(vo->bq[0][i] == k[i]);   // (exact in both: the values are Q14-representable)
    CHECK_EQ(rr->g.voice[0].in_use, 0);                        // voice 0 sent with in_use 0
    CHECK_EQ(((uint32_t *)out)[3], 2 * 0x10);                   // VoiceOutStatus stays 0x10 per voice
    audiohost_destroy(inst);
    fake_host_free(&f);
}
static void t_voice_layout_rev15(void) {
    CHECK_EQ(audiohost__voice_stride(96 * 0x188, 96), 0x188);   // (one REV15 game's section: 0x9300 for 96 voices)
    CHECK_EQ(audiohost__voice_stride(96 * 0x170, 96), 0x170);
    CHECK_EQ(audiohost__voice_stride(0, 0), 0x170);
    CHECK_EQ(audiohost__voice_stride(0x188, 0), 0x170);
    voice_layout_case(REVW(15), 0x188);
    voice_layout_case(REVW(14), 0x170);
}

static void t_timer_frames_and_reset(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    FakeClock c;
    fake_clock_init(&c, 0, 0);
    AudiohostOutHash h;
    audiohost_out_hash_init(&h);
    AudiohostInstance *inst = fake_instance(&f, &h.out, &c.clock, NULL);
    uint32_t svc = audiohost_service_open(inst, "audren:u"), rc;
    uint32_t ren = open_renderer(inst, svc, REVW(8), 240, 0, &rc);
    CHECK(ren);
    fake_clock_advance(&c, 50 * 5000000ull);   // 50 frame periods (240 / 48000 = 5 ms)
    CHECK_EQ(h.frames, 50 * 240);
    CHECK_EQ(h.nonzero_frames, 0);              // (stopped: silence goes out)
    CHECK_STR(f.last_thread_name, "audren");
    CHECK(f.event_signals[1] >= 50);
    audiohost_reset(inst);
    CHECK_EQ(h.closed, 1);
    fake_clock_advance(&c, 10 * 5000000ull);
    CHECK_EQ(h.frames, 50 * 240);               // the timer stopped with the reset
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    CHECK_EQ(req(inst, ren, &q, &r), AUDIOHOST_E_NOT_FOUND);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

static void t_hwopus_decodes_as_libopus(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus");
    uint32_t prm[3] = { 48000, 2, 0x10000 };
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = 0, q.data = (const uint8_t *)prm, q.data_size = sizeof prm;
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_OK);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(r.nobjects, 1);
    uint32_t dec = r.objects[0];
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    OpusDecoder *ref = opus_decoder_create(48000, 2, &err);
    CHECK(enc && ref);
    for (int k = 0; k < 5; k++) {
        int16_t pcm[960 * 2], want[960 * 2];
        for (int i = 0; i < 960 * 2; i++) pcm[i] = (int16_t)((i * 37 + k * 1000) % 8000 - 4000);
        uint8_t pkt[1500];
        int len = opus_encode(enc, pcm, 960, pkt, sizeof pkt);
        CHECK(len > 0);
        int n = opus_decode(ref, pkt, len, want, 960, 0);
        uint64_t in_ga, out_ga;
        uint8_t *in = (uint8_t *)fake_guest_alloc(&f, 8 + (uint64_t)len, &in_ga);
        int16_t *out = (int16_t *)fake_guest_alloc(&f, sizeof want, &out_ga);
        opus_uint32 rng;
        opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rng));
        in[0] = (uint8_t)(len >> 24), in[1] = (uint8_t)(len >> 16), in[2] = (uint8_t)(len >> 8), in[3] = (uint8_t)len;
        in[4] = (uint8_t)(rng >> 24), in[5] = (uint8_t)(rng >> 16), in[6] = (uint8_t)(rng >> 8), in[7] = (uint8_t)rng;
        memcpy(in + 8, pkt, (size_t)len);
        memset(&q, 0, sizeof q);
        q.type = 4, q.cmd = 0, q.a[0].addr = in_ga, q.a[0].size = 8 + (uint64_t)len, q.na = 1;
        q.b[0].addr = out_ga, q.b[0].size = sizeof want, q.nb = 1;
        CHECK_EQ(req(inst, dec, &q, &r), AUDIOHOST_OK);
        CHECK_EQ(r.result, 0);
        uint32_t consumed, samples;
        memcpy(&consumed, r.data, 4), memcpy(&samples, r.data + 4, 4);
        CHECK_EQ(consumed, (uint32_t)len + 8);
        CHECK_EQ(samples, (uint32_t)n);
        CHECK(memcmp(out, want, (size_t)n * 4) == 0);
    }
    CHECK_EQ(fake_log_count(&f, "final range"), 0);
    opus_encoder_destroy(enc), opus_decoder_destroy(ref);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

static void t_reverb_switch(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    CHECK_EQ(atomic_load(&inst->reverb), 1);
    CHECK_EQ(audiohost_set(inst, AUDIOHOST_SET_REVERB, 0), AUDIOHOST_OK);
    CHECK_EQ(atomic_load(&inst->reverb), 0);
    int64_t v = -1;
    CHECK_EQ(audiohost_get(inst, AUDIOHOST_SET_REVERB, &v), AUDIOHOST_OK);
    CHECK_EQ(v, 0);
    CHECK_EQ(audiohost_set(inst, 99, 0), AUDIOHOST_E_INVALID);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_services_and_ids, "CONTRACTS 4 services, object ids"),
    TH_CASE(t_oversize_sample_count_refused, "CONTRACTS 4.1 audren; design 4.6"),
    TH_CASE(t_work_buffer_and_settings_hook, "CONTRACTS 4.1 work buffer; 6 settings"),
    TH_CASE(t_effect_out_status_stride, "CONTRACTS 4.1 audren"),
    TH_CASE(t_voice_layout_rev15, "CONTRACTS 4.1 audren"),
    TH_CASE(t_timer_frames_and_reset, "CONTRACTS 4.1 timer; reset"),
    TH_CASE(t_hwopus_decodes_as_libopus, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_reverb_switch, "CONTRACTS 4.1 audiohost_set"),
};
TH_MAIN(cases)
