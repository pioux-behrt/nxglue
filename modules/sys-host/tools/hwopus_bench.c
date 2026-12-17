// tools/hwopus_bench.c: the CPU cost of hwopus decoding (make tools -> build/hwopusbench). SPDX-License-Identifier: MIT
//
// Encodes a synthetic signal (tones + chirp; no game data) with the vendored libopus, then decodes it through the
// library's IPC path (syshost_object_request -> IHardwareOpusDecoder DecodeInterleaved, fake host memory) and prints
// the time per packet and the share of one core that real-time playback costs. Run it pinned to the core to measure:
//   taskset -c 4 build/hwopusbench [seconds] [bitrate per channel]
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <opus.h>
#include <opus_multistream.h>
#include "fake.h"
#include "syshost.h"

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec * 1e-9;
}

typedef struct Case { const char *name; int ch, streams, coupled, frame, ms; } Case;

static void run(const Case *c, int seconds, int kbps_ch) {
    const int rate = 48000, n = seconds * rate / c->frame;
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 256u << 20);
    SyshostInstance *inst = fake_instance(&f, NULL);
    uint32_t svc = syshost_service_open(inst, "hwopus");
    int err;
    OpusEncoder *enc = NULL;
    OpusMSEncoder *ms = NULL;
    uint8_t map[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };
    if (c->ms) ms = opus_multistream_encoder_create(rate, c->ch, c->streams, c->coupled, map, OPUS_APPLICATION_AUDIO, &err);
    else enc = opus_encoder_create(rate, c->ch, OPUS_APPLICATION_AUDIO, &err);
    if (enc) opus_encoder_ctl(enc, OPUS_SET_BITRATE(kbps_ch * 1000 * c->ch));
    if (ms) opus_multistream_encoder_ctl(ms, OPUS_SET_BITRATE(kbps_ch * 1000 * c->ch));
    // packets in guest memory, each with its 8-byte header
    uint64_t *ga = calloc((size_t)n, sizeof *ga);
    uint32_t *sz = calloc((size_t)n, sizeof *sz);
    int16_t pcm[5760 * 8];
    uint64_t bytes = 0;
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < c->frame; i++)
            for (int ch = 0; ch < c->ch; ch++) {
                double t = (double)(k * c->frame + i) / rate;
                pcm[i * c->ch + ch] = (int16_t)(9000 * sin(2 * M_PI * (220 + 70 * ch) * t) + 4000 * sin(2 * M_PI * (300 + 900 * fmod(t, 3)) * t));
            }
        uint8_t pkt[4000];
        int len = enc ? opus_encode(enc, pcm, c->frame, pkt, sizeof pkt) : opus_multistream_encode(ms, pcm, c->frame, pkt, sizeof pkt);
        if (len <= 0) { fprintf(stderr, "encode failed %d\n", len); exit(1); }
        opus_uint32 rng = 0;
        if (enc) opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rng));
        else opus_multistream_encoder_ctl(ms, OPUS_GET_FINAL_RANGE(&rng));
        uint8_t *b = fake_guest_alloc(&f, (uint64_t)len + 8, &ga[k]);
        b[0] = (uint8_t)(len >> 24), b[1] = (uint8_t)(len >> 16), b[2] = (uint8_t)(len >> 8), b[3] = (uint8_t)len;
        b[4] = (uint8_t)(rng >> 24), b[5] = (uint8_t)(rng >> 16), b[6] = (uint8_t)(rng >> 8), b[7] = (uint8_t)rng;
        memcpy(b + 8, pkt, (size_t)len);
        sz[k] = (uint32_t)len + 8, bytes += (uint64_t)len;
    }
    if (enc) opus_encoder_destroy(enc);
    if (ms) opus_multistream_encoder_destroy(ms);
    // open the decoder through the service
    SyshostReq q;
    SyshostResp r;
    memset(&q, 0, sizeof q), memset(&r, 0, sizeof r);
    q.size = sizeof q, r.size = sizeof r, q.type = 4;
    uint32_t raw[5] = { (uint32_t)rate, (uint32_t)c->ch, 0x40000, 0, 0 };
    if (c->ms) {
        uint64_t pga;
        uint8_t *p = fake_guest_alloc(&f, 0x110, &pga);
        memset(p, 0, 0x110);
        uint32_t hd[4] = { (uint32_t)rate, (uint32_t)c->ch, (uint32_t)c->streams, (uint32_t)c->coupled };
        memcpy(p, hd, 16), memcpy(p + 16, map, (size_t)c->ch);
        q.cmd = 2, q.data = (const uint8_t *)raw, q.data_size = 4, q.x[0].addr = pga, q.x[0].size = 0x110, q.nx = 1;
    } else
        q.cmd = 0, q.data = (const uint8_t *)raw, q.data_size = 12;
    if (syshost_object_request(inst, svc, &q, &r) || r.result || r.nobjects != 1) { fprintf(stderr, "open failed 0x%x\n", r.result); exit(1); }
    uint32_t dec = r.objects[0];
    uint64_t out_ga;
    fake_guest_alloc(&f, 5760 * 8 * 2, &out_ga);
    uint8_t reset = 0;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = 4, q.cmd = c->ms ? 9 : 8, q.data = &reset, q.data_size = 1, q.na = 1, q.nb = 1;
    q.b[0].addr = out_ga, q.b[0].size = 5760 * 8 * 2;
    double best = 1e9;
    for (int pass = 0; pass < 3; pass++) {   // (best of 3: the first pass warms the caches)
        reset = 1;
        double t0 = now_s();
        for (int k = 0; k < n; k++) {
            q.a[0].addr = ga[k], q.a[0].size = sz[k];
            memset(&r, 0, sizeof r);
            r.size = sizeof r;
            if (syshost_object_request(inst, dec, &q, &r) || r.result) { fprintf(stderr, "decode %d failed 0x%x\n", k, r.result); exit(1); }
            reset = 0;
        }
        double dt = now_s() - t0;
        if (dt < best) best = dt;
    }
    printf("%-26s %3d s audio, %6d packets, %5.1f kbit/s: %7.2f us/packet, %6.3f %% of one core for real time\n", c->name, seconds,
           n, bytes * 8.0 / seconds / 1000, best / n * 1e6, best / seconds * 100);
    syshost_object_release(inst, dec);
    syshost_destroy(inst);
    fake_host_free(&f);
    free(ga), free(sz);
}

int main(int argc, char **argv) {
    int seconds = argc > 1 ? atoi(argv[1]) : 20, kbps = argc > 2 ? atoi(argv[2]) : 48;
    static const Case cases[] = {
        { "mono 20 ms", 1, 1, 0, 960, 0 },
        { "stereo 20 ms", 2, 1, 1, 960, 0 },
        { "stereo 10 ms", 2, 1, 1, 480, 0 },
        { "multistream 6 ch 20 ms", 6, 4, 2, 960, 1 },
    };
    printf("hwopusbench: libopus %s, %d kbit/s per channel\n", opus_get_version_string(), kbps);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) run(&cases[i], seconds, kbps);
    return 0;
}
