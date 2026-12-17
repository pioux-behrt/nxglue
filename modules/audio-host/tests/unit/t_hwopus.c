// tests/unit/t_hwopus.c: the hardware Opus decoder service (src/front/svc/hwopus.c, CONTRACTS 4.3 / 4.5) beyond the
// one stereo decode in t_front.c: open validation and its per-command order, work-buffer sizes, the multistream
// decoder, every decode error, the perf / reset commands, final-range mismatches, the silence debug mode and the
// reset / release paths. SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"
#include <opus.h>
#include <opus_multistream.h>
#include "front_internal.h"

#define R_INVALID_LENGTH      0x66fu
#define R_OPUS_BAD_ARG        0x1046fu
#define R_OPUS_INVALID_PACKET 0x10a6fu
#define R_INVALID_STREAMS     0x7d06fu
#define R_INVALID_SAMPLE_RATE 0x7d26fu
#define R_INVALID_CHANNELS    0x7d46fu

static int req(AudiohostInstance *inst, uint32_t obj, AudiohostReq *q, AudiohostResp *r) {
    q->size = sizeof *q;
    memset(r, 0, sizeof *r);
    r->size = sizeof *r;
    return audiohost_object_request(inst, obj, q, r);
}
static uint32_t u32at(const AudiohostResp *r, int off) { uint32_t v; memcpy(&v, r->data + off, 4); return v; }
static uint64_t u64at(const AudiohostResp *r, int off) { uint64_t v; memcpy(&v, r->data + off, 8); return v; }

// a service command with raw in-arguments; returns nn result, the response in *r
static uint32_t svc_cmd(AudiohostInstance *inst, uint32_t svc, uint32_t cmd, const uint32_t *args, uint32_t nargs, AudiohostResp *r) {
    AudiohostReq q;
    memset(&q, 0, sizeof q);
    q.type = 4, q.cmd = cmd, q.data = (const uint8_t *)args, q.data_size = nargs * 4;
    CHECK_EQ(req(inst, svc, &q, r), AUDIOHOST_OK);
    return r->result;
}
static uint32_t open_dec(AudiohostInstance *inst, uint32_t svc, uint32_t rate, uint32_t ch, uint32_t *result) {
    uint32_t a[3] = {rate, ch, 0x10000};
    AudiohostResp r;
    *result = svc_cmd(inst, svc, 0, a, 3, &r);
    return r.nobjects ? r.objects[0] : 0;
}

// the multistream parameter block in guest memory: 0x110 (or Ex 0x118) bytes
static uint64_t ms_block(FakeHost *f, int ex, uint32_t rate, uint32_t ch, int32_t streams, int32_t coupled, const uint8_t *map, uint32_t flags) {
    uint64_t ga;
    uint8_t *d = (uint8_t *)fake_guest_alloc(f, 0x118, &ga);
    memset(d, 0, 0x118);
    memcpy(d, &rate, 4), memcpy(d + 4, &ch, 4), memcpy(d + 8, &streams, 4), memcpy(d + 12, &coupled, 4);
    if (ex) memcpy(d + 16, &flags, 4);
    memcpy(d + (ex ? 0x18 : 0x10), map, ch);
    return ga;
}
static uint32_t ms_cmd(AudiohostInstance *inst, uint32_t svc, uint32_t cmd, uint64_t ga, uint64_t size, AudiohostResp *r) {
    AudiohostReq q;
    memset(&q, 0, sizeof q);
    uint32_t work = 0x40000;
    q.type = 4, q.cmd = cmd, q.data = (const uint8_t *)&work, q.data_size = 4;
    q.x[0].addr = ga, q.x[0].size = size, q.nx = 1;
    CHECK_EQ(req(inst, svc, &q, r), AUDIOHOST_OK);
    return r->result;
}

// one packet as the guest gives it: big-endian length and final range, then the payload
static uint64_t put_packet(FakeHost *f, const uint8_t *pkt, int len, uint32_t rng, uint64_t *size) {
    uint64_t ga;
    uint8_t *in = (uint8_t *)fake_guest_alloc(f, 8 + (uint64_t)len, &ga);
    in[0] = (uint8_t)(len >> 24), in[1] = (uint8_t)(len >> 16), in[2] = (uint8_t)(len >> 8), in[3] = (uint8_t)len;
    in[4] = (uint8_t)(rng >> 24), in[5] = (uint8_t)(rng >> 16), in[6] = (uint8_t)(rng >> 8), in[7] = (uint8_t)rng;
    if (len > 0) memcpy(in + 8, pkt, (size_t)len);
    *size = 8 + (uint64_t)len;
    return ga;
}
static uint32_t dec_cmd(AudiohostInstance *inst, uint32_t dec, uint32_t cmd, uint64_t in_ga, uint64_t in_size, uint64_t out_ga,
                        uint64_t out_size, int reset, AudiohostResp *r) {
    AudiohostReq q;
    memset(&q, 0, sizeof q);
    uint8_t rs = (uint8_t)reset;
    q.type = 4, q.cmd = cmd, q.data = &rs, q.data_size = 1;
    if (in_size) q.a[0].addr = in_ga, q.a[0].size = in_size, q.na = 1;
    if (out_size) q.b[0].addr = out_ga, q.b[0].size = out_size, q.nb = 1;
    CHECK_EQ(req(inst, dec, &q, r), AUDIOHOST_OK);
    return r->result;
}

static void stereo_pcm(int16_t *pcm, int k) { for (int i = 0; i < 960 * 2; i++) pcm[i] = (int16_t)((i * 37 + k * 1000) % 8000 - 4000); }

// ---- open: the result codes and Ryujinx' order per command (Open checks the rate first, OpenEx the channels first)
static void t_open_validation_order(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus"), rc;
    CHECK_EQ(open_dec(inst, svc, 44100, 2, &rc), 0);
    CHECK_EQ(rc, R_INVALID_SAMPLE_RATE);
    CHECK_EQ(open_dec(inst, svc, 48000, 3, &rc), 0);
    CHECK_EQ(rc, R_INVALID_CHANNELS);
    CHECK_EQ(open_dec(inst, svc, 48000, 0, &rc), 0);
    CHECK_EQ(rc, R_INVALID_CHANNELS);
    CHECK_EQ(open_dec(inst, svc, 44100, 3, &rc), 0);
    CHECK_EQ(rc, R_INVALID_SAMPLE_RATE);                       // Open: rate first
    AudiohostResp r;
    uint32_t ex[5] = {44100, 3, 0, 0, 0x10000};
    CHECK_EQ(svc_cmd(inst, svc, 4, ex, 5, &r), R_INVALID_CHANNELS);   // OpenEx: channels first
    CHECK_EQ(r.nobjects, 0);
    ex[1] = 1;
    CHECK_EQ(svc_cmd(inst, svc, 4, ex, 5, &r), R_INVALID_SAMPLE_RATE);
    static const uint32_t rates[5] = {8000, 12000, 16000, 24000, 48000};
    for (int i = 0; i < 5; i++) {
        uint32_t d = open_dec(inst, svc, rates[i], 1 + (uint32_t)(i & 1), &rc);
        CHECK_EQ(rc, 0);
        CHECK(d != 0);
        audiohost_object_release(inst, d);
    }
    ex[0] = 24000, ex[1] = 2;
    CHECK_EQ(svc_cmd(inst, svc, 4, ex, 5, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    CHECK_EQ(svc_cmd(inst, svc, 0, NULL, 0, &r), R_INVALID_SAMPLE_RATE);   // (a short request reads zeros)
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- work-buffer sizes: Get / Ex (large frames) / ExEx (no decoder part), and their validation
static void t_work_buffer_sizes(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus");
    AudiohostResp r;
    uint32_t a[4] = {48000, 2, 0, 0};
    CHECK_EQ(svc_cmd(inst, svc, 1, a, 2, &r), 0);
    CHECK_EQ(r.data_size, 4);
    uint32_t base = u32at(&r, 0);
    CHECK_EQ(base, 0xd474u);   // pinned: decoder part 0xbf74 + 1536 + frame part 2 x 1920 (Ryujinx' sum, in its units)
    CHECK_EQ(svc_cmd(inst, svc, 5, a, 4, &r), 0);
    CHECK_EQ(u32at(&r, 0), base);   // Ex, flags 0: the same
    a[2] = 1;                       // LargeFrameSize: 120 ms frames (5760 per channel at 48 kHz)
    CHECK_EQ(svc_cmd(inst, svc, 5, a, 4, &r), 0);
    CHECK_EQ(u32at(&r, 0), base + 2u * (5760 - 1920));
    CHECK_EQ(svc_cmd(inst, svc, 8, a, 4, &r), 0);   // ExEx: no decoder part
    CHECK_EQ(u32at(&r, 0), base + 2u * (5760 - 1920) - 0xbf74u);
    a[2] = 0;
    a[1] = 1;
    CHECK_EQ(svc_cmd(inst, svc, 1, a, 2, &r), 0);
    uint32_t mono = u32at(&r, 0);
    CHECK(mono < base);
    a[0] = 8000;   // frame part 1920 / 6 = 320 (64-aligned)
    CHECK_EQ(svc_cmd(inst, svc, 1, a, 2, &r), 0);
    CHECK_EQ(u32at(&r, 0), mono - 1920 + 320);
    a[0] = 44100;
    CHECK_EQ(svc_cmd(inst, svc, 1, a, 2, &r), R_INVALID_SAMPLE_RATE);
    CHECK_EQ(u32at(&r, 0), 0);
    a[0] = 48000, a[1] = 6;
    CHECK_EQ(svc_cmd(inst, svc, 1, a, 2, &r), R_INVALID_CHANNELS);
    CHECK_EQ(r.data_size, 4);
    CHECK_EQ(u32at(&r, 0), 0);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- multistream: 4 channels as 2 stereo streams decode as libopus' multistream decoder does
static void t_multistream_decodes_as_libopus(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 21);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus");
    static const uint8_t map[4] = {0, 1, 2, 3};
    AudiohostResp r;
    // sizes: both commands, the Ex flag adds the large frames
    uint64_t ga = ms_block(&f, 0, 48000, 4, 2, 2, map, 0);
    CHECK_EQ(ms_cmd(inst, svc, 3, ga, 0x110, &r), 0);
    uint32_t ms_size = u32at(&r, 0);
    CHECK(ms_size > 0);
    uint64_t gx = ms_block(&f, 1, 48000, 4, 2, 2, map, 1);
    CHECK_EQ(ms_cmd(inst, svc, 7, gx, 0x118, &r), 0);
    CHECK_EQ(u32at(&r, 0), ms_size + 4u * (5760 - 1920));
    CHECK_EQ(ms_cmd(inst, svc, 9, gx, 0x118, &r), 0);
    CHECK(u32at(&r, 0) < ms_size + 4u * (5760 - 1920));
    CHECK_EQ(ms_cmd(inst, svc, 2, ga, 0x110, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    uint32_t dec = r.objects[0];
    CHECK(fake_log_count(&f, "multistream decoder 48000 Hz, 4 ch, 2 streams (2 stereo)") == 1);
    int err;
    OpusMSEncoder *enc = opus_multistream_encoder_create(48000, 4, 2, 2, map, OPUS_APPLICATION_AUDIO, &err);
    OpusMSDecoder *ref = opus_multistream_decoder_create(48000, 4, 2, 2, map, &err);
    CHECK(enc && ref);
    for (int k = 0; k < 4; k++) {
        int16_t pcm[960 * 4], want[960 * 4];
        for (int i = 0; i < 960 * 4; i++) pcm[i] = (int16_t)((i * 53 + k * 777) % 9000 - 4500);
        uint8_t pkt[4000];
        int len = opus_multistream_encode(enc, pcm, 960, pkt, sizeof pkt);
        CHECK(len > 0);
        int n = opus_multistream_decode(ref, pkt, len, want, 960, 0);
        CHECK_EQ(n, 960);
        opus_uint32 rng;
        opus_multistream_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rng));
        uint64_t in_size, out_ga;
        uint64_t in_ga = put_packet(&f, pkt, len, rng, &in_size);
        int16_t *out = (int16_t *)fake_guest_alloc(&f, sizeof want, &out_ga);
        CHECK_EQ(dec_cmd(inst, dec, 2, in_ga, in_size, out_ga, sizeof want, 0, &r), 0);   // DecodeInterleavedForMultiStreamOld
        CHECK_EQ(u32at(&r, 0), (uint32_t)len + 8);
        CHECK_EQ(u32at(&r, 4), 960);
        CHECK(memcmp(out, want, sizeof want) == 0);
    }
    CHECK_EQ(fake_log_count(&f, "final range"), 0);
    opus_multistream_encoder_destroy(enc), opus_multistream_decoder_destroy(ref);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- multistream validation: block too short, rate, channels, streams (and GetWorkBufferSize's InvalidSampleRate quirk),
// a mapping libopus refuses
static void t_multistream_validation(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus");
    static const uint8_t map[6] = {0, 1, 2, 3, 4, 5};
    AudiohostResp r;
    uint64_t ga = ms_block(&f, 0, 48000, 2, 1, 1, map, 0);
    CHECK_EQ(ms_cmd(inst, svc, 2, ga, 0x10f, &r), R_INVALID_LENGTH);   // (one byte short)
    CHECK_EQ(ms_cmd(inst, svc, 3, ga, 0x10f, &r), R_INVALID_LENGTH);
    CHECK_EQ(ms_cmd(inst, svc, 6, ga, 0x110, &r), R_INVALID_LENGTH);   // (Ex needs 0x118)
    CHECK_EQ(ms_cmd(inst, svc, 2, ms_block(&f, 0, 22050, 2, 1, 1, map, 0), 0x110, &r), R_INVALID_SAMPLE_RATE);
    CHECK_EQ(ms_cmd(inst, svc, 2, ms_block(&f, 0, 48000, 0, 1, 0, map, 0), 0x110, &r), R_INVALID_CHANNELS);
    CHECK_EQ(ms_cmd(inst, svc, 3, ms_block(&f, 0, 48000, 0, 1, 0, map, 0), 0x110, &r), R_INVALID_CHANNELS);
    // streams: none, coupled above streams, streams + coupled above the channels
    uint64_t bad[3] = {ms_block(&f, 0, 48000, 2, 0, 0, map, 0), ms_block(&f, 0, 48000, 4, 1, 2, map, 0),
                       ms_block(&f, 0, 48000, 2, 2, 1, map, 0)};
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(ms_cmd(inst, svc, 2, bad[i], 0x110, &r), R_INVALID_STREAMS);
        CHECK_EQ(r.nobjects, 0);
        CHECK_EQ(ms_cmd(inst, svc, 3, bad[i], 0x110, &r), R_INVALID_SAMPLE_RATE);   // (Ryujinx' code for GetWorkBufferSize, kept)
        CHECK_EQ(u32at(&r, 0), 0);
    }
    static const uint8_t badmap[2] = {0, 7};   // (7 >= channels and not 255)
    CHECK_EQ(ms_cmd(inst, svc, 2, ms_block(&f, 0, 48000, 2, 2, 0, badmap, 0), 0x110, &r), R_OPUS_BAD_ARG);
    CHECK_EQ(r.nobjects, 0);
    CHECK(fake_log_count(&f, "libopus says") == 1);
    static const uint8_t silent[2] = {0, 255};   // (255: a silent channel, allowed)
    CHECK_EQ(ms_cmd(inst, svc, 2, ms_block(&f, 0, 48000, 2, 1, 0, silent, 0), 0x110, &r), 0);
    CHECK_EQ(r.nobjects, 1);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- decode errors: each answers its code with nothing consumed, and is counted (the first few logged)
static void t_decode_errors(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus"), rc;
    uint32_t dec = open_dec(inst, svc, 48000, 2, &rc);
    CHECK(dec);
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    int16_t pcm[960 * 2];
    stereo_pcm(pcm, 0);
    uint8_t pkt[1500];
    int len = opus_encode(enc, pcm, 960, pkt, sizeof pkt);
    CHECK(len > 8);
    opus_uint32 rng;
    opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rng));
    uint64_t in_size, out_ga;
    uint64_t in_ga = put_packet(&f, pkt, len, rng, &in_size);
    fake_guest_alloc(&f, 960 * 4, &out_ga);
    AudiohostResp r;
    CHECK_EQ(dec_cmd(inst, dec, 0, in_ga, 7, out_ga, 960 * 4, 0, &r), R_INVALID_LENGTH);           // under the 8-byte header
    CHECK_EQ(u32at(&r, 0), 0);
    CHECK_EQ(u32at(&r, 4), 0);
    CHECK_EQ(r.data_size, 8);
    CHECK_EQ(dec_cmd(inst, dec, 0, in_ga, in_size - 1, out_ga, 960 * 4, 0, &r), R_INVALID_LENGTH); // payload past the buffer
    CHECK_EQ(dec_cmd(inst, dec, 0, in_ga, in_size, out_ga, 960 * 4 - 1, 0, &r), R_INVALID_LENGTH); // output too small
    CHECK_EQ(dec_cmd(inst, dec, 0, in_ga, in_size, 0, 0, 0, &r), R_INVALID_LENGTH);                // no output buffer
    CHECK_EQ(dec_cmd(inst, dec, 0, 0, 0, out_ga, 960 * 4, 0, &r), R_INVALID_LENGTH);               // no input buffer
    uint64_t e_size, e_ga = put_packet(&f, pkt, 0, 0, &e_size);
    CHECK_EQ(dec_cmd(inst, dec, 0, e_ga, e_size, out_ga, 960 * 4, 0, &r), R_OPUS_BAD_ARG);         // empty payload
    static const uint8_t code3_none[2] = {0xFB, 0x00};   // (TOC code 3, frame count 0)
    uint64_t z_size, z_ga = put_packet(&f, code3_none, 2, 0, &z_size);
    CHECK_EQ(dec_cmd(inst, dec, 0, z_ga, z_size, out_ga, 960 * 4, 0, &r), R_OPUS_INVALID_PACKET);
    static const uint8_t code3_long[2] = {0xFB, 0x3F};   // (63 frames of 20 ms: over 120 ms)
    uint64_t l_size, l_ga = put_packet(&f, code3_long, 2, 0, &l_size);
    CHECK_EQ(dec_cmd(inst, dec, 0, l_ga, l_size, out_ga, 960 * 4, 0, &r), R_OPUS_INVALID_PACKET);
    CHECK_EQ(fake_log_count(&f, "result 0x"), 4);   // (the first four errors are logged)
    // the decoder still works after them
    CHECK_EQ(dec_cmd(inst, dec, 0, in_ga, in_size, out_ga, 960 * 4, 0, &r), 0);
    CHECK_EQ(u32at(&r, 4), 960);
    CHECK_EQ(fake_log_count(&f, "first packet"), 1);
    audiohost_object_release(inst, dec);
    CHECK_EQ(fake_log_count(&f, "decoder closed: 1 packets, 960 samples, 8 errors"), 1);
    opus_encoder_destroy(enc);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- the perf commands answer 16 bytes (time 0); the reset ones decode as a fresh decoder when the flag is set;
// SetContext and unknown commands are accepted
static void t_perf_and_reset_commands(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 21);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus"), rc;
    uint32_t dec = open_dec(inst, svc, 48000, 2, &rc);
    CHECK(dec);
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    uint8_t pkts[4][1500];
    int lens[4];
    opus_uint32 rngs[4];
    for (int k = 0; k < 4; k++) {
        int16_t pcm[960 * 2];
        stereo_pcm(pcm, k);
        lens[k] = opus_encode(enc, pcm, 960, pkts[k], sizeof pkts[k]);
        CHECK(lens[k] > 0);
        opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rngs[k]));
    }
    AudiohostResp r;
    uint64_t out_ga;
    int16_t *out = (int16_t *)fake_guest_alloc(&f, 960 * 4, &out_ga);
    static const uint32_t perf_cmds[6] = {4, 5, 6, 7, 8, 9};
    for (int i = 0; i < 6; i++) {
        uint64_t in_size, in_ga = put_packet(&f, pkts[i % 2], lens[i % 2], rngs[i % 2], &in_size);
        CHECK_EQ(dec_cmd(inst, dec, perf_cmds[i], in_ga, in_size, out_ga, 960 * 4, 0, &r), 0);
        CHECK_EQ(r.data_size, 16);
        CHECK_EQ(u32at(&r, 4), 960);
        CHECK_EQ(u64at(&r, 8), 0);
    }
    // packet 3 after packets 0..2 vs packet 3 after a reset: the reset run equals a fresh libopus decoder on packet 3
    OpusDecoder *fresh = opus_decoder_create(48000, 2, &err);
    int16_t want_fresh[960 * 2];
    CHECK_EQ(opus_decode(fresh, pkts[3], lens[3], want_fresh, 960, 0), 960);
    uint64_t in_size, in_ga = put_packet(&f, pkts[3], lens[3], rngs[3], &in_size);
    CHECK_EQ(dec_cmd(inst, dec, 8, in_ga, in_size, out_ga, 960 * 4, 1, &r), 0);   // DecodeInterleaved, reset
    CHECK(memcmp(out, want_fresh, sizeof want_fresh) == 0);
    CHECK_EQ(fake_log_count(&f, "(reset)"), 0);   // (only with hwopus_log or on an error)
    // a reset flag on a command without one is ignored: Old after the same history differs from the fresh decode
    for (int k = 0; k < 3; k++) {
        uint64_t s, g = put_packet(&f, pkts[k], lens[k], rngs[k], &s);
        CHECK_EQ(dec_cmd(inst, dec, 0, g, s, out_ga, 960 * 4, 0, &r), 0);
    }
    CHECK_EQ(dec_cmd(inst, dec, 4, in_ga, in_size, out_ga, 960 * 4, 1, &r), 0);
    CHECK(memcmp(out, want_fresh, sizeof want_fresh) != 0);
    // SetContext / SetContextForMultiStream and an unknown command: accepted, nothing written
    AudiohostReq q;
    memset(&q, 0, sizeof q);
    q.cmd = 1;
    CHECK_EQ(req(inst, dec, &q, &r), AUDIOHOST_OK);
    CHECK_EQ(r.result, 0);
    q.cmd = 3;
    CHECK_EQ(req(inst, dec, &q, &r), AUDIOHOST_OK);
    CHECK_EQ(r.result, 0);
    q.cmd = 42;
    CHECK_EQ(req(inst, dec, &q, &r), AUDIOHOST_OK);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(fake_log_count(&f, "IHardwareOpusDecoder cmd 42 (ok)"), 1);
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_OK);
    CHECK_EQ(fake_log_count(&f, "[hwopus] cmd 42 (ok)"), 1);
    opus_encoder_destroy(enc), opus_decoder_destroy(fresh);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- a wrong final range in the header is counted and logged (the first four), never an error
static void t_final_range_mismatch(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 21);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus"), rc;
    uint32_t dec = open_dec(inst, svc, 48000, 2, &rc);
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    AudiohostResp r;
    uint64_t out_ga;
    fake_guest_alloc(&f, 960 * 4, &out_ga);
    for (int k = 0; k < 6; k++) {
        int16_t pcm[960 * 2];
        stereo_pcm(pcm, k);
        uint8_t pkt[1500];
        int len = opus_encode(enc, pcm, 960, pkt, sizeof pkt);
        opus_uint32 rng;
        opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rng));
        uint64_t s, g = put_packet(&f, pkt, len, rng ^ 0x5a5a5a5au, &s);
        CHECK_EQ(dec_cmd(inst, dec, 0, g, s, out_ga, 960 * 4, 0, &r), 0);
        CHECK_EQ(u32at(&r, 4), 960);
    }
    CHECK_EQ(fake_log_count(&f, "final range"), 4);
    audiohost_object_release(inst, dec);
    CHECK_EQ(fake_log_count(&f, "6 final-range mismatches"), 1);
    opus_encoder_destroy(enc);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- NXGLUE_DEBUG_TEST=hwopus=silence: zeros of the packet's length, consumed as a real decode
static void t_silence_mode(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    fake_set(&f, "NXGLUE_DEBUG_TEST:hwopus", "silence");
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus"), rc;
    uint32_t dec = open_dec(inst, svc, 48000, 2, &rc);
    CHECK(dec);
    CHECK_EQ(fake_log_count(&f, "packets decode to zeros"), 1);
    int err;
    OpusEncoder *enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    int16_t pcm[960 * 2];
    stereo_pcm(pcm, 1);
    uint8_t pkt[1500];
    int len = opus_encode(enc, pcm, 960, pkt, sizeof pkt);
    uint64_t s, g = put_packet(&f, pkt, len, 0, &s), out_ga;
    int16_t *out = (int16_t *)fake_guest_alloc(&f, 960 * 4, &out_ga);
    memset(out, 0x55, 960 * 4);
    AudiohostResp r;
    CHECK_EQ(dec_cmd(inst, dec, 0, g, s, out_ga, 960 * 4, 0, &r), 0);
    CHECK_EQ(u32at(&r, 0), (uint32_t)len + 8);
    CHECK_EQ(u32at(&r, 4), 960);
    for (int i = 0; i < 960 * 2; i++) CHECK_EQ(out[i], 0);
    CHECK_EQ(fake_log_count(&f, "final range"), 0);   // (no decode: no range check)
    opus_encoder_destroy(enc);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

// ---- audiohost_reset closes every decoder and the service objects; release frees one decoder
static void t_reset_and_release(void) {
    FakeHost f;
    fake_host_init(&f, 1u << 20);
    AudiohostInstance *inst = fake_instance(&f, NULL, NULL, NULL);
    uint32_t svc = audiohost_service_open(inst, "hwopus"), rc;
    uint32_t d1 = open_dec(inst, svc, 48000, 2, &rc), d2 = open_dec(inst, svc, 16000, 1, &rc), d3 = open_dec(inst, svc, 24000, 2, &rc);
    CHECK(d1 && d2 && d3 && d1 != d2 && d2 != d3);
    audiohost_object_release(inst, d2);
    AudiohostReq q;
    AudiohostResp r;
    memset(&q, 0, sizeof q);
    CHECK_EQ(req(inst, d2, &q, &r), AUDIOHOST_E_NOT_FOUND);
    CHECK_EQ(fake_log_count(&f, "decoder closed"), 0);   // (no packets: closed quietly)
    audiohost_reset(inst);
    CHECK_EQ(fake_log_count(&f, "reboot: 2 decoders closed"), 1);
    CHECK_EQ(req(inst, d1, &q, &r), AUDIOHOST_E_NOT_FOUND);
    CHECK_EQ(req(inst, d3, &q, &r), AUDIOHOST_E_NOT_FOUND);
    CHECK_EQ(req(inst, svc, &q, &r), AUDIOHOST_E_NOT_FOUND);
    uint32_t svc2 = audiohost_service_open(inst, "hwopus");   // (the next boot opens it again)
    CHECK(svc2);
    CHECK(open_dec(inst, svc2, 48000, 2, &rc) != 0);
    audiohost_destroy(inst);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_open_validation_order, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_work_buffer_sizes, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_multistream_decodes_as_libopus, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_multistream_validation, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_decode_errors, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_perf_and_reset_commands, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_final_range_mismatch, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_silence_mode, "CONTRACTS 4.3 hwopus"),
    TH_CASE(t_reset_and_release, "CONTRACTS 4.3 hwopus"),
};
TH_MAIN(cases)
