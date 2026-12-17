// tests/unit/t_hwopus.c: hwopus, the hardware Opus decoder (CONTRACTS 4.5). SPDX-License-Identifier: MIT
//
// Every packet here is made in the test: a synthetic signal (sine tones, a chirp) encoded with the vendored libopus
// encoder, wrapped in the service's 8-byte header (big-endian size, the encoder's final range). Expected output is
// libopus's own decoder run on the same packets; no game or console data.
#include <math.h>
#include <opus.h>
#include <opus_multistream.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#include "../../src/front/nxglue_debug.h"

#define R_INVALID_LENGTH      0x66fu
#define R_OPUS_BAD_ARG        0x1046fu
#define R_OPUS_INVALID_PACKET 0x10a6fu
#define R_INVALID_STREAMS     0x7d06fu
#define R_INVALID_SAMPLE_RATE 0x7d26fu
#define R_INVALID_CHANNELS    0x7d46fu

typedef struct Rig { FakeHost f; SyshostInstance *inst; uint32_t svc; } Rig;

static void rig_open(Rig *g) {
    fake_host_init(&g->f, SYSHOST_GUEST_LP64, 8u << 20);
    g->inst = fake_instance(&g->f, NULL);
    g->svc = syshost_service_open(g->inst, "hwopus");
    CHECKF(g->svc != 0, "hwopus is not in sys-host");
}
static void rig_close(Rig *g) { syshost_destroy(g->inst); fake_host_free(&g->f); }

static void req_init(SyshostReq *q, uint32_t cmd, const void *data, uint32_t n) {
    memset(q, 0, sizeof *q);
    q->size = sizeof *q, q->type = 4, q->cmd = cmd, q->data = (const uint8_t *)data, q->data_size = n;
}
static void resp_init(SyshostResp *r) { memset(r, 0, sizeof *r); r->size = sizeof *r; }
static uint32_t u32at(const SyshostResp *r, uint32_t off) { uint32_t v; memcpy(&v, r->data + off, 4); return v; }

static uint32_t call(Rig *g, uint32_t obj, SyshostReq *q, SyshostResp *r) {
    resp_init(r);
    CHECK_EQ(syshost_object_request(g->inst, obj, q, r), SYSHOST_OK);
    return r->result;
}

// Open(Ex): returns the decoder object (0 + *result on failure)
static uint32_t open_dec(Rig *g, uint32_t cmd, uint32_t rate, uint32_t ch, uint32_t *result) {
    uint32_t p[5] = { rate, ch, 0, 0, 0 };
    p[cmd == 4 ? 4 : 2] = 0x10000;   // work size
    SyshostReq q;
    SyshostResp r;
    req_init(&q, cmd, p, cmd == 4 ? 20 : 12);
    q.copy_handles[0] = 0x1234, q.ncopy = 1;   // (the work buffer's transfer memory: accepted, not used)
    *result = call(g, g->svc, &q, &r);
    if (*result) { CHECK_EQ(r.nobjects, 0); return 0; }
    CHECK_EQ(r.nobjects, 1);
    return r.objects[0];
}
static uint32_t work_size(Rig *g, uint32_t cmd, uint32_t rate, uint32_t ch, uint32_t flags, uint32_t *result) {
    uint32_t p[4] = { rate, ch, flags, 0 };
    SyshostReq q;
    SyshostResp r;
    req_init(&q, cmd, p, cmd == 1 ? 8 : 16);
    *result = call(g, g->svc, &q, &r);
    CHECK(r.data_size >= 4);
    return u32at(&r, 0);
}

// a multistream parameter block in guest memory, sent as an X buffer
static void ms_req(Rig *g, SyshostReq *q, uint32_t cmd, int ex, uint32_t rate, uint32_t ch, int32_t streams, int32_t coupled,
                   const uint8_t *map, uint32_t *raw) {
    uint64_t ga;
    uint8_t *b = (uint8_t *)fake_guest_alloc(&g->f, 0x118, &ga);
    CHECK(b);
    memset(b, 0, 0x118);
    memcpy(b, &rate, 4), memcpy(b + 4, &ch, 4), memcpy(b + 8, &streams, 4), memcpy(b + 12, &coupled, 4);
    memcpy(b + (ex ? 0x18 : 0x10), map, ch);
    raw[0] = 0x20000;
    req_init(q, cmd, raw, 4);
    q->x[0].addr = ga, q->x[0].size = ex ? 0x118 : 0x110, q->nx = 1;
}

// ---- packets
typedef struct Pkt { uint8_t data[1500]; uint32_t len, range; } Pkt;
static float tone(int i, int c, int rate) {
    double t = (double)i / rate;
    return (float)(0.4 * sin(2 * M_PI * (220.0 + 110.0 * c) * t) + 0.2 * sin(2 * M_PI * (300.0 + 2000.0 * t) * t));
}
// n packets of frame samples each (per channel), from the encoder enc (mono / stereo) or msenc
static void encode(OpusEncoder *enc, OpusMSEncoder *msenc, int rate, int ch, int frame, Pkt *out, int n) {
    int16_t pcm[5760 * 8];
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < frame; i++)
            for (int c = 0; c < ch; c++) pcm[i * ch + c] = (int16_t)(tone(k * frame + i, c, rate) * 32767);
        int len = enc ? opus_encode(enc, pcm, frame, out[k].data, sizeof out[k].data)
                      : opus_multistream_encode(msenc, pcm, frame, out[k].data, sizeof out[k].data);
        CHECKF(len > 0, "opus encode: %d", len);
        out[k].len = (uint32_t)len;
        opus_uint32 rng = 0;
        if (enc) opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rng));
        else opus_multistream_encoder_ctl(msenc, OPUS_GET_FINAL_RANGE(&rng));
        out[k].range = rng;
    }
}
// the packet with its header in guest memory (header size given separately for the error tests)
static uint64_t put_packet(Rig *g, const Pkt *p, uint32_t hdr_len, uint32_t range, uint32_t *total) {
    uint64_t ga;
    uint8_t *b = (uint8_t *)fake_guest_alloc(&g->f, p->len + 8, &ga);
    CHECK(b);
    b[0] = (uint8_t)(hdr_len >> 24), b[1] = (uint8_t)(hdr_len >> 16), b[2] = (uint8_t)(hdr_len >> 8), b[3] = (uint8_t)hdr_len;
    b[4] = (uint8_t)(range >> 24), b[5] = (uint8_t)(range >> 16), b[6] = (uint8_t)(range >> 8), b[7] = (uint8_t)range;
    memcpy(b + 8, p->data, p->len);
    *total = p->len + 8;
    return ga;
}
// one DecodeInterleaved* call; returns the result, *consumed / *samples from the response
static uint32_t decode(Rig *g, uint32_t dec, uint32_t cmd, uint64_t in_ga, uint32_t in_size, uint64_t out_ga, uint32_t out_size,
                       int reset, uint32_t *consumed, uint32_t *samples, uint32_t *resp_bytes) {
    uint8_t raw[4] = { (uint8_t)(reset ? 1 : 0), 0, 0, 0 };
    SyshostReq q;
    SyshostResp r;
    req_init(&q, cmd, raw, cmd >= 6 ? 4 : 0);
    if (cmd < 6) q.data = NULL;
    q.a[0].addr = in_ga, q.a[0].size = in_size, q.na = 1;
    q.b[0].addr = out_ga, q.b[0].size = out_size, q.nb = 1;
    uint32_t rc = call(g, dec, &q, &r);
    *consumed = u32at(&r, 0), *samples = u32at(&r, 4);
    if (resp_bytes) *resp_bytes = r.data_size;
    return rc;
}

// ---- tests
static void t_service_opens(void) {
    Rig g;
    rig_open(&g);
    EXPECT(syshost_service_open(g.inst, "hwopus") != g.svc);   // (a new root object per session)
    rig_close(&g);
}

// Work-buffer sizes: the documented formula (Ryujinx GetWorkBufferSize*), worked out by hand for a few cases.
//   decoder(ch) = (ch*0x800 + 0x4800 | 0x50) + 0x2160 + (0x2030 + 480)*ch + 21*16 + 0x54
//   decoder(1) = 0x5050 + 0x2160 + 0x2210 + 0x150 + 0x54 = 38244; decoder(2) = 0x5850 + 0x2160 + 0x4420 + 0x150 + 0x54 = 49012
//   size = decoder(ch) + 1536 + align64(ch * 1920 / (48000 / rate))   (5760 instead of 1920 with LargeFrameSize)
static void t_work_buffer_sizes(void) {
    Rig g;
    rig_open(&g);
    uint32_t rc;
    EXPECT_EQ(work_size(&g, 1, 48000, 2, 0, &rc), 49012u + 1536 + 3840); EXPECT_EQ(rc, 0);
    EXPECT_EQ(work_size(&g, 1, 48000, 1, 0, &rc), 38244u + 1536 + 1920); EXPECT_EQ(rc, 0);
    EXPECT_EQ(work_size(&g, 1, 16000, 1, 0, &rc), 38244u + 1536 + 640); EXPECT_EQ(rc, 0);
    EXPECT_EQ(work_size(&g, 1, 24000, 2, 0, &rc), 49012u + 1536 + 1920); EXPECT_EQ(rc, 0);
    EXPECT_EQ(work_size(&g, 1, 12000, 1, 0, &rc), 38244u + 1536 + 512); EXPECT_EQ(rc, 0);   // 480 -> 512
    EXPECT_EQ(work_size(&g, 5, 48000, 2, 1, &rc), 49012u + 1536 + 11520); EXPECT_EQ(rc, 0);   // Ex, LargeFrameSize
    EXPECT_EQ(work_size(&g, 5, 48000, 2, 0, &rc), 49012u + 1536 + 3840); EXPECT_EQ(rc, 0);
    EXPECT_EQ(work_size(&g, 8, 48000, 2, 0, &rc), 1536u + 3840); EXPECT_EQ(rc, 0);            // ExEx: decoder part 0
    // multistream: align4(decoder(1) - alloc(1)) * (streams - coupled) + align4(decoder(2) - alloc(2)) * coupled + 0xb920
    //   + align64(streams * 1500) + frame: 4 streams, 2 coupled, 6 channels, 48 kHz:
    //   (38244 - 20480) * 2 + (49012 - 22528) * 2 + 47392 + 6016 + 11520 = 35528 + 52968 + 47392 + 6016 + 11520
    uint8_t map[6] = { 0, 1, 2, 3, 4, 5 };
    uint32_t raw[1];
    SyshostReq q;
    SyshostResp r;
    ms_req(&g, &q, 3, 0, 48000, 6, 4, 2, map, raw);
    EXPECT_EQ(call(&g, g.svc, &q, &r), 0);
    EXPECT_EQ(u32at(&r, 0), 35528u + 52968 + 47392 + 6016 + 11520);
    rig_close(&g);
}

static void t_validation(void) {
    Rig g;
    rig_open(&g);
    uint32_t rc;
    EXPECT_EQ(open_dec(&g, 0, 44100, 2, &rc), 0); EXPECT_EQ(rc, R_INVALID_SAMPLE_RATE);
    EXPECT_EQ(open_dec(&g, 0, 48000, 3, &rc), 0); EXPECT_EQ(rc, R_INVALID_CHANNELS);
    EXPECT_EQ(open_dec(&g, 0, 48000, 0, &rc), 0); EXPECT_EQ(rc, R_INVALID_CHANNELS);
    EXPECT_EQ(open_dec(&g, 0, 44100, 3, &rc), 0); EXPECT_EQ(rc, R_INVALID_SAMPLE_RATE);   // Open: rate first
    EXPECT_EQ(open_dec(&g, 4, 44100, 3, &rc), 0); EXPECT_EQ(rc, R_INVALID_CHANNELS);      // OpenEx: channels first
    work_size(&g, 1, 44100, 3, 0, &rc); EXPECT_EQ(rc, R_INVALID_CHANNELS);                  // GetWorkBufferSize: channels first
    work_size(&g, 1, 22050, 1, 0, &rc); EXPECT_EQ(rc, R_INVALID_SAMPLE_RATE);
    static const uint32_t ok_rates[] = { 8000, 12000, 16000, 24000, 48000 };
    for (int i = 0; i < 5; i++) {
        uint32_t d = open_dec(&g, 0, ok_rates[i], 1 + (uint32_t)(i & 1), &rc);
        EXPECT_EQ(rc, 0); EXPECT(d != 0);
        syshost_object_release(g.inst, d);
    }
    uint8_t map[4] = { 0, 1, 2, 3 };
    uint32_t raw[1];
    SyshostReq q;
    SyshostResp r;
    ms_req(&g, &q, 2, 0, 48000, 4, 3, 2, map, raw);   // 3 + 2 > 4 channels
    EXPECT_EQ(call(&g, g.svc, &q, &r), R_INVALID_STREAMS); EXPECT_EQ(r.nobjects, 0);
    ms_req(&g, &q, 2, 0, 48000, 4, 2, 3, map, raw);   // coupled > streams
    EXPECT_EQ(call(&g, g.svc, &q, &r), R_INVALID_STREAMS);
    ms_req(&g, &q, 2, 0, 48000, 0, 1, 0, map, raw);
    EXPECT_EQ(call(&g, g.svc, &q, &r), R_INVALID_CHANNELS);
    ms_req(&g, &q, 6, 1, 32000, 4, 2, 2, map, raw);
    EXPECT_EQ(call(&g, g.svc, &q, &r), R_INVALID_SAMPLE_RATE);
    ms_req(&g, &q, 3, 0, 48000, 4, 3, 2, map, raw);   // GetWorkBufferSizeForMultiStream: InvalidSampleRate for bad streams (Ryujinx)
    EXPECT_EQ(call(&g, g.svc, &q, &r), R_INVALID_SAMPLE_RATE);
    req_init(&q, 2, raw, 4);                          // no parameter buffer
    EXPECT_EQ(call(&g, g.svc, &q, &r), R_INVALID_LENGTH);
    rig_close(&g);
}

// The decoded samples equal a reference libopus decoder's, for each rate / channel count / frame size, through every
// DecodeInterleaved command; consumed = header + payload; the final range matches (no mismatch logged).
static void check_stream(Rig *g, uint32_t cmd, int rate, int ch, int frame) {
    enum { N = 12 };
    static Pkt pk[N];
    int err;
    OpusEncoder *enc = opus_encoder_create(rate, ch, OPUS_APPLICATION_AUDIO, &err);
    CHECK(enc && err == OPUS_OK);
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(ch * 48000));
    encode(enc, NULL, rate, ch, frame, pk, N);
    opus_encoder_destroy(enc);
    OpusDecoder *ref = opus_decoder_create(rate, ch, &err);
    CHECK(ref && err == OPUS_OK);
    uint32_t rc, dec = open_dec(g, cmd == 0 || cmd == 4 ? 0 : 4, (uint32_t)rate, (uint32_t)ch, &rc);
    CHECK_EQ(rc, 0);
    uint64_t out_ga;
    int16_t *out = (int16_t *)fake_guest_alloc(&g->f, 5760 * 2 * 2, &out_ga);
    int16_t want[5760 * 2];
    for (int k = 0; k < N; k++) {
        uint32_t total, consumed, samples, rb;
        uint64_t in_ga = put_packet(g, &pk[k], pk[k].len, pk[k].range, &total);
        memset(out, 0x55, 5760 * 4);
        rc = decode(g, dec, cmd, in_ga, total, out_ga, 5760 * 4, 0, &consumed, &samples, &rb);
        CHECKF(rc == 0, "cmd %u rate %d ch %d frame %d packet %d: result 0x%x", cmd, rate, ch, frame, k, rc);
        EXPECT_EQ(consumed, total);
        EXPECT_EQ(samples, (uint32_t)frame);
        EXPECT_EQ(rb, cmd == 0 ? 8u : 16u);
        int n = opus_decode(ref, pk[k].data, (opus_int32)pk[k].len, want, 5760, 0);
        CHECK_EQ(n, frame);
        EXPECT(memcmp(out, want, (size_t)n * ch * 2) == 0);
        EXPECT_EQ((uint16_t)out[n * ch], 0x5555);   // nothing written past the samples
    }
    opus_decoder_destroy(ref);
    EXPECT(!fake_host_log_has(&g->f, "final range"));
    syshost_object_release(g->inst, dec);
}
static void t_decode_matches_libopus(void) {
    Rig g;
    rig_open(&g);
    static const uint32_t cmds[] = { 0, 4, 6, 8 };
    for (int c = 0; c < 4; c++) {
        check_stream(&g, cmds[c], 48000, 2, 960);
        check_stream(&g, cmds[c], 48000, 1, 480);
    }
    check_stream(&g, 8, 48000, 2, 2880);   // 60 ms
    check_stream(&g, 8, 24000, 2, 480);
    check_stream(&g, 8, 16000, 1, 320);
    check_stream(&g, 8, 12000, 1, 240);
    check_stream(&g, 8, 8000, 1, 160);
    rig_close(&g);
}

// A decoder at 24 kHz decodes a 48 kHz-encoded packet into 24 kHz samples (Opus decodes at any rate)
static void t_decode_rate_conversion(void) {
    Rig g;
    rig_open(&g);
    static Pkt pk[1];
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    encode(enc, NULL, 48000, 2, 960, pk, 1);
    opus_encoder_destroy(enc);
    uint32_t rc, dec = open_dec(&g, 0, 24000, 2, &rc), total, consumed, samples;
    uint64_t out_ga, in_ga = put_packet(&g, &pk[0], pk[0].len, pk[0].range, &total);
    fake_guest_alloc(&g.f, 4096, &out_ga);
    EXPECT_EQ(decode(&g, dec, 8, in_ga, total, out_ga, 4096, 0, &consumed, &samples, NULL), 0);
    EXPECT_EQ(samples, 480u);
    rig_close(&g);
}

// Reset: decoding packet k after a reset equals a fresh decoder's output for packet k alone
static void t_reset_flag(void) {
    Rig g;
    rig_open(&g);
    static Pkt pk[4];
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    encode(enc, NULL, 48000, 2, 960, pk, 4);
    opus_encoder_destroy(enc);
    uint32_t rc, dec = open_dec(&g, 0, 48000, 2, &rc), total, consumed, samples;
    uint64_t out_ga;
    int16_t *out = (int16_t *)fake_guest_alloc(&g.f, 960 * 4, &out_ga);
    for (int k = 0; k < 3; k++) {
        uint64_t in_ga = put_packet(&g, &pk[k], pk[k].len, pk[k].range, &total);
        CHECK_EQ(decode(&g, dec, 8, in_ga, total, out_ga, 960 * 4, 0, &consumed, &samples, NULL), 0);
    }
    uint64_t in_ga = put_packet(&g, &pk[3], pk[3].len, pk[3].range, &total);
    CHECK_EQ(decode(&g, dec, 8, in_ga, total, out_ga, 960 * 4, 1, &consumed, &samples, NULL), 0);
    int16_t fresh[960 * 2], carried[960 * 2];
    OpusDecoder *ref = opus_decoder_create(48000, 2, &err);
    CHECK_EQ(opus_decode(ref, pk[3].data, (opus_int32)pk[3].len, fresh, 960, 0), 960);
    EXPECT(memcmp(out, fresh, sizeof fresh) == 0);
    opus_decoder_ctl(ref, OPUS_RESET_STATE);
    for (int k = 0; k < 4; k++) CHECK_EQ(opus_decode(ref, pk[k].data, (opus_int32)pk[k].len, carried, 960, 0), 960);
    EXPECT(memcmp(fresh, carried, sizeof fresh) != 0);   // (the state matters, so the test can tell)
    opus_decoder_destroy(ref);
    rig_close(&g);
}

// Multistream: 6 channels (5.1: 4 streams, 2 coupled), Open and OpenEx, DecodeInterleavedForMultiStream* commands
static void t_multistream(void) {
    Rig g;
    rig_open(&g);
    enum { N = 6, CH = 6 };
    static Pkt pk[N];
    uint8_t map[CH] = { 0, 4, 1, 2, 3, 5 };
    int err;
    OpusMSEncoder *enc = opus_multistream_encoder_create(48000, CH, 4, 2, map, OPUS_APPLICATION_AUDIO, &err);
    CHECK(enc && err == OPUS_OK);
    encode(NULL, enc, 48000, CH, 960, pk, N);
    opus_multistream_encoder_destroy(enc);
    static const struct { uint32_t open, dec; int ex; } v[] = { { 2, 2, 0 }, { 2, 5, 0 }, { 6, 7, 1 }, { 6, 9, 1 } };
    for (int t = 0; t < 4; t++) {
        uint32_t raw[1];
        SyshostReq q;
        SyshostResp r;
        ms_req(&g, &q, v[t].open, v[t].ex, 48000, CH, 4, 2, map, raw);
        CHECK_EQ(call(&g, g.svc, &q, &r), 0);
        CHECK_EQ(r.nobjects, 1);
        uint32_t dec = r.objects[0];
        OpusMSDecoder *ref = opus_multistream_decoder_create(48000, CH, 4, 2, map, &err);
        uint64_t out_ga;
        int16_t *out = (int16_t *)fake_guest_alloc(&g.f, 960 * CH * 2, &out_ga);
        int16_t want[960 * CH];
        for (int k = 0; k < N; k++) {
            uint32_t total, consumed, samples;
            uint64_t in_ga = put_packet(&g, &pk[k], pk[k].len, pk[k].range, &total);
            CHECK_EQ(decode(&g, dec, v[t].dec, in_ga, total, out_ga, 960 * CH * 2, 0, &consumed, &samples, NULL), 0);
            EXPECT_EQ(consumed, total); EXPECT_EQ(samples, 960u);
            CHECK_EQ(opus_multistream_decode(ref, pk[k].data, (opus_int32)pk[k].len, want, 960, 0), 960);
            EXPECT(memcmp(out, want, sizeof want) == 0);
        }
        opus_multistream_decoder_destroy(ref);
        syshost_object_release(g.inst, dec);
    }
    EXPECT(!fake_host_log_has(&g.f, "final range"));
    rig_close(&g);
}

static void t_decode_errors(void) {
    Rig g;
    rig_open(&g);
    static Pkt pk[1];
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    encode(enc, NULL, 48000, 2, 960, pk, 1);
    opus_encoder_destroy(enc);
    uint32_t rc, dec = open_dec(&g, 0, 48000, 2, &rc), total, consumed, samples;
    uint64_t out_ga;
    fake_guest_alloc(&g.f, 960 * 4, &out_ga);
    uint64_t in_ga = put_packet(&g, &pk[0], pk[0].len, pk[0].range, &total);
    // input shorter than the header
    EXPECT_EQ(decode(&g, dec, 8, in_ga, 7, out_ga, 960 * 4, 0, &consumed, &samples, NULL), R_INVALID_LENGTH);
    EXPECT_EQ(consumed, 0); EXPECT_EQ(samples, 0);
    // header size past the buffer
    EXPECT_EQ(decode(&g, dec, 8, in_ga, total - 1, out_ga, 960 * 4, 0, &consumed, &samples, NULL), R_INVALID_LENGTH);
    // output too small for the packet's samples (one sample short)
    EXPECT_EQ(decode(&g, dec, 8, in_ga, total, out_ga, 960 * 4 - 4, 0, &consumed, &samples, NULL), R_INVALID_LENGTH);
    // empty payload: bad argument
    Pkt empty = { .len = 0 };
    uint64_t e_ga = put_packet(&g, &empty, 0, 0, &total);
    EXPECT_EQ(decode(&g, dec, 8, e_ga, total, out_ga, 960 * 4, 0, &consumed, &samples, NULL), R_OPUS_BAD_ARG);
    // invalid packet: code 3 (arbitrary frame count) with 0 frames
    Pkt bad = { .data = { 0xFB, 0x00 }, .len = 2 };
    uint64_t b_ga = put_packet(&g, &bad, 2, 0, &total);
    EXPECT_EQ(decode(&g, dec, 8, b_ga, total, out_ga, 960 * 4, 0, &consumed, &samples, NULL), R_OPUS_INVALID_PACKET);
    // invalid packet: code 3 with 63 frames of 20 ms (over the 120 ms limit)
    Pkt big = { .data = { 0x0B, 0x3F }, .len = 2 };
    b_ga = put_packet(&g, &big, 2, 0, &total);
    EXPECT_EQ(decode(&g, dec, 8, b_ga, total, out_ga, 960 * 4, 0, &consumed, &samples, NULL), R_OPUS_INVALID_PACKET);
    // a corrupt final range is decoded, counted and logged, not refused
    in_ga = put_packet(&g, &pk[0], pk[0].len, pk[0].range ^ 1u, &total);
    EXPECT_EQ(decode(&g, dec, 8, in_ga, total, out_ga, 960 * 4, 0, &consumed, &samples, NULL), 0);
    EXPECT(fake_host_log_has(&g.f, "final range"));
    // unmapped buffers
    EXPECT_EQ(decode(&g, dec, 8, 0x10, 64, out_ga, 960 * 4, 0, &consumed, &samples, NULL), R_INVALID_LENGTH);
    // the decoder still works after the errors
    in_ga = put_packet(&g, &pk[0], pk[0].len, pk[0].range, &total);
    EXPECT_EQ(decode(&g, dec, 8, in_ga, total, out_ga, 960 * 4, 1, &consumed, &samples, NULL), 0);
    EXPECT_EQ(samples, 960u);
    // SetContext is accepted
    SyshostReq q;
    SyshostResp r;
    req_init(&q, 1, NULL, 0);
    EXPECT_EQ(call(&g, dec, &q, &r), 0);
    rig_close(&g);
}

// Output writes are announced through os_write (soft write tracking); reset and destroy free the decoders
static void t_os_write_and_reset(void) {
    Rig g;
    rig_open(&g);
    static Pkt pk[1];
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_AUDIO, &err);
    encode(enc, NULL, 48000, 1, 960, pk, 1);
    opus_encoder_destroy(enc);
    uint32_t rc, dec = open_dec(&g, 0, 48000, 1, &rc), total, consumed, samples;
    uint32_t dec2 = open_dec(&g, 4, 48000, 2, &rc);
    CHECK(dec && dec2);
    uint64_t out_ga, in_ga = put_packet(&g, &pk[0], pk[0].len, pk[0].range, &total);
    fake_guest_alloc(&g.f, 960 * 2, &out_ga);
    uint64_t w0 = g.f.os_write_bytes;
    EXPECT_EQ(decode(&g, dec, 0, in_ga, total, out_ga, 960 * 2, 0, &consumed, &samples, NULL), 0);
    EXPECT_EQ(g.f.os_write_bytes - w0, 960u * 2);
    CHECK_EQ(syshost_reset(g.inst), SYSHOST_OK);
    EXPECT(fake_host_log_has(&g.f, "reboot: 2 decoders closed"));
    SyshostReq q;
    SyshostResp r;
    req_init(&q, 1, NULL, 0);
    resp_init(&r);
    EXPECT_EQ(syshost_object_request(g.inst, dec, &q, &r), SYSHOST_E_NOT_FOUND);
    EXPECT_EQ(syshost_object_request(g.inst, g.svc, &q, &r), SYSHOST_E_NOT_FOUND);
    syshost_object_release(g.inst, dec);   // (a no-op now)
    uint32_t svc = syshost_service_open(g.inst, "hwopus");
    EXPECT(svc != 0);
    g.svc = svc;
    EXPECT(open_dec(&g, 0, 48000, 2, &rc) != 0);   // left open: destroy frees it
    rig_close(&g);
}

// NXGLUE_DEBUG_TEST=hwopus=silence: the packet's length in zeros, same consumed / samples (the debug switch)
static void t_silence_switch(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:hwopus", "silence");
    Rig g;
    rig_open(&g);
    static Pkt pk[1];
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    encode(enc, NULL, 48000, 2, 960, pk, 1);
    opus_encoder_destroy(enc);
    uint32_t rc, dec = open_dec(&g, 0, 48000, 2, &rc), total, consumed, samples;
    uint64_t out_ga, in_ga = put_packet(&g, &pk[0], pk[0].len, pk[0].range, &total);
    int16_t *out = (int16_t *)fake_guest_alloc(&g.f, 960 * 4 + 2, &out_ga);
    memset(out, 0x55, 960 * 4 + 2);
    EXPECT_EQ(decode(&g, dec, 8, in_ga, total, out_ga, 960 * 4 + 2, 0, &consumed, &samples, NULL), 0);
    EXPECT_EQ(consumed, total);
    EXPECT_EQ(samples, 960u);
    int zero = 1;
    for (int i = 0; i < 960 * 2; i++) zero &= out[i] == 0;
    EXPECT(zero);
    EXPECT_EQ((uint16_t)out[960 * 2], 0x5555);
    EXPECT(fake_host_log_has(&g.f, "hwopus=silence"));
    rig_close(&g);
}

static const th_case cases[] = {
    TH_CASE(t_service_opens, "CONTRACTS 4.5 hwopus"),
    TH_CASE(t_work_buffer_sizes, "CONTRACTS 4.5 work buffer"),
    TH_CASE(t_validation, "CONTRACTS 4.5 validation"),
    TH_CASE(t_decode_matches_libopus, "CONTRACTS 4.5 decode"),
    TH_CASE(t_decode_rate_conversion, "CONTRACTS 4.5 decode"),
    TH_CASE(t_reset_flag, "CONTRACTS 4.5 reset"),
    TH_CASE(t_multistream, "CONTRACTS 4.5 multistream"),
    TH_CASE(t_decode_errors, "CONTRACTS 4.5 errors"),
    TH_CASE(t_os_write_and_reset, "CONTRACTS 4.5; 2.3 reset"),
    TH_CASE(t_silence_switch, "CONTRACTS 4.5 NXGLUE_DEBUG_TEST=hwopus"),
};
TH_MAIN(cases)
