// tests/unit/t_sdk_codec.c: the nn::codec Opus rows (CONTRACTS 8) through a fake env whose guest addresses are host
// addresses. Packets are encoded here with the vendored libopus (third_party/opus, fixed-point); the rows decode with it too.
// SPDX-License-Identifier: MIT
#include <pthread.h>
#include <math.h>
#include <string.h>
#include <stdlib.h>
#include <opus.h>
#include "../th.h"
#include "audiohost_sdk.h"
#include "core_internal.h"

static void *id_g2h(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx; (void)n; (void)w; return (void *)(uintptr_t)a; }
static uint64_t g_written;
static void count_write(void *ctx, uint64_t a, uint64_t n) { (void)ctx; (void)a; g_written += n; }
static const NxSdkEnv ENV = { sizeof(NxSdkEnv), NULL, id_g2h, count_write, NULL };
#define A(p) ((uint64_t)(uintptr_t)(p))

typedef uint64_t (*FnPl)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*FnInit)(const NxSdkEnv *, uint64_t, int32_t, int32_t, uint64_t, uint64_t);
typedef void (*FnP)(const NxSdkEnv *, uint64_t);
typedef int32_t (*FnPi)(const NxSdkEnv *, uint64_t);
typedef int32_t (*FnDec)(const NxSdkEnv *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
static NxSdkFn row(const char *mangled) {
    uint32_t n = 0;
    const NxSdkRow *r = audiohost_sdk_table(&n);
    for (uint32_t i = 0; i < n; i++) if (!strcmp(r[i].mangled, mangled)) return r[i].fn;
    CHECKF(0, "no row %s", mangled);
    return NULL;
}
#define PSIZE ((FnPl)row("_ZN2nn5codec17GetOpusPacketSizeEPKhm"))
#define INIT ((FnInit)row("_ZN2nn5codec21InitializeOpusDecoderEPNS0_15OpusDecoderTypeEiiPvm"))
#define FINI ((FnP)row("_ZN2nn5codec19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE"))
#define RESET ((FnP)row("_ZN2nn5codec16ResetOpusDecoderEPNS0_15OpusDecoderTypeE"))
#define RATE ((FnPi)row("_ZN2nn5codec24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE"))
#define CHANS ((FnPi)row("_ZN2nn5codec26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE"))
#define DECODE ((FnDec)row("_ZN2nn5codec21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm"))

typedef struct { uint8_t b[0x40]; } DecType;   // the guest struct (0x21 bytes used) with guard bytes after it

// One stream: packets with the 8-byte header (big-endian size, final range), as the SDK's callers pass them.
typedef struct { uint8_t *buf; size_t n[400]; size_t off[400]; int count; int rate, ch; } Stream;
static void put_be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void encode(Stream *s, int rate, int ch, int app, int kbps, int frame_ms, int count) {
    int err;
    OpusEncoder *enc = opus_encoder_create(rate, ch, app, &err);
    CHECK(enc && err == OPUS_OK);
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(kbps * 1000));
    int fs = rate / 1000 * frame_ms;
    int16_t *pcm = calloc((size_t)fs * ch, 2);
    s->buf = malloc((size_t)count * 1508); s->count = count; s->rate = rate; s->ch = ch;
    size_t o = 0;
    for (int f = 0; f < count; f++) {
        for (int i = 0; i < fs; i++)
            for (int c = 0; c < ch; c++) {
                double t = (double)(f * fs + i) / rate;
                pcm[i * ch + c] = (int16_t)(9000 * sin(2 * M_PI * (220 + 110 * c) * t) + 3000 * sin(2 * M_PI * 3100 * t * (1 + f % 7)) +
                                            (int)(rand() % 1200) - 600);
            }
        int n = opus_encode(enc, pcm, fs, s->buf + o + 8, 1500);
        CHECK(n > 0);
        uint32_t rng = 0;
        opus_encoder_ctl(enc, OPUS_GET_FINAL_RANGE(&rng));
        put_be32(s->buf + o, (uint32_t)n); put_be32(s->buf + o + 4, rng);
        s->off[f] = o; s->n[f] = (size_t)n + 8; o += (size_t)n + 8;
    }
    free(pcm); opus_encoder_destroy(enc);
}
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static void t_table(void) {
    uint32_t n = 0, nf = 0;
    const NxSdkRow *r = audiohost_sdk_table(&n);
    const NxSdkFamily *f = audiohost_sdk_families(&nf);
    CHECK_EQ(n, 7); CHECK_EQ(nf, 2);
    for (uint32_t i = 0; i < n; i++) {
        int fam = 0;
        for (uint32_t j = 0; j < nf; j++) if (!strcmp(r[i].family, f[j].family)) { fam = 1; CHECK_EQ(r[i].tier, f[j].tier); }
        CHECKF(fam, "row %s: family %s not listed", r[i].mangled, r[i].family);
        for (uint32_t j = 0; j < i; j++) CHECK(strcmp(r[i].mangled, r[j].mangled));
        if (f[1].type && !strcmp(r[i].family, "codec.opus")) CHECK(strstr(r[i].mangled, f[1].type));
    }
    const char *v = audiohost_core_opus_version();
    CHECKF(strstr(v, "1.5.2") && strstr(v, "fixed"), "fixed libopus version %s", v);
}

static void t_packet_size(void) {
    uint8_t h[8] = { 0, 0, 0, 100, 1, 2, 3, 4 };
    CHECK_EQ(PSIZE(&ENV, A(h), 0), 108);          // the size argument is not used
    put_be32(h, 1500); CHECK_EQ(PSIZE(&ENV, A(h), 4), 1508);
    put_be32(h, 1501); CHECK_EQ(PSIZE(&ENV, A(h), 9999), 0);
    put_be32(h, 0); CHECK_EQ(PSIZE(&ENV, A(h), 8), 8);
    CHECK_EQ(PSIZE(&ENV, 0, 8), 0);
}

static void t_init_fields_and_validation(void) {
    DecType t; uint8_t work[64];
    memset(&t, 0x5a, sizeof t);
    CHECK_EQ(INIT(&ENV, A(&t), 44100, 2, A(work), sizeof work), 8);
    CHECK_EQ(INIT(&ENV, A(&t), 48000, 3, A(work), sizeof work), 8);
    CHECK_EQ(INIT(&ENV, A(&t), 48000, 0, A(work), sizeof work), 8);
    for (size_t i = 0; i < sizeof t; i++) CHECK_EQ(t.b[i], 0x5a);   // failures write nothing
    uint32_t live0 = audiohost_sdk_opus_decoders(NULL);
    static const int rates[] = { 8000, 12000, 16000, 24000, 48000 };
    for (int k = 0; k < 5; k++)
        for (int ch = 1; ch <= 2; ch++) {
            memset(&t, 0x5a, sizeof t);
            CHECK_EQ(INIT(&ENV, A(&t), rates[k], ch, A(work), 1234), 0);
            uint64_t a, b, sz; memcpy(&a, t.b, 8); memcpy(&b, t.b + 8, 8); memcpy(&sz, t.b + 16, 8);
            CHECK_EQ(a, A(work)); CHECK_EQ(b, A(work)); CHECK_EQ(sz, 1234);
            CHECK_EQ(RATE(&ENV, A(&t)), rates[k]); CHECK_EQ(CHANS(&ENV, A(&t)), ch);
            for (size_t i = 0x20; i < sizeof t; i++) CHECK_EQ(t.b[i], 0x5a);   // the reset byte and past it untouched
        }
    CHECK_EQ(audiohost_sdk_opus_decoders(NULL), live0 + 1);   // re-initialising one work buffer replaces its decoder
    for (size_t i = 0; i < sizeof work; i++) (void)work[i];
    FINI(&ENV, A(&t));
    for (int i = 0; i < 0x20; i++) CHECK_EQ(t.b[i], 0);
    CHECK_EQ(t.b[0x20], 0x5a);
    CHECK_EQ(audiohost_sdk_opus_decoders(NULL), live0);
}

static void decode_all(Stream *s, int use_rows, int16_t *out, size_t *nout) {
    DecType t; uint8_t work[16];
    memset(&t, 0, sizeof t);
    AudiohostCoreOpus *ref = NULL;
    if (use_rows) CHECK_EQ(INIT(&ENV, A(&t), s->rate, s->ch, A(work), sizeof work), 0);
    else { int e; ref = audiohost_core_opus_create((uint32_t)s->rate, (uint32_t)s->ch, 0, 0, NULL, &e); CHECK(ref); }
    size_t o = 0;
    for (int f = 0; f < s->count; f++) {
        const uint8_t *p = s->buf + s->off[f];
        int r;
        if (use_rows) {
            uint64_t used = 0; int32_t got = -1;
            CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(out + o), 5760 * 2 * 2, A(p), s->n[f] + 37), 0);
            CHECK_EQ(used, s->n[f]);
            r = got;
        } else {
            r = audiohost_core_opus_decode(ref, p + 8, (int32_t)be32(p), out + o, 5760);
            CHECK(r > 0);
            CHECKF(audiohost_core_opus_final_range(ref) == be32(p + 4), "final range differs at packet %d", f);
        }
        o += (size_t)r * s->ch;
    }
    if (use_rows) FINI(&ENV, A(&t)); else audiohost_core_opus_destroy(ref);
    *nout = o;
}

static void t_decode_equals_fixed_libopus(void) {
    static const struct { int rate, ch, app, kbps, ms; } cfg[] = {
        { 48000, 2, OPUS_APPLICATION_AUDIO, 96, 20 }, { 48000, 1, OPUS_APPLICATION_AUDIO, 48, 10 },
        { 48000, 2, OPUS_APPLICATION_AUDIO, 64, 60 }, { 16000, 1, OPUS_APPLICATION_VOIP, 16, 20 },
        { 24000, 1, OPUS_APPLICATION_VOIP, 24, 40 }, { 48000, 2, OPUS_APPLICATION_VOIP, 32, 20 },
        { 8000, 1, OPUS_APPLICATION_VOIP, 8, 20 }, { 12000, 2, OPUS_APPLICATION_AUDIO, 24, 20 },
    };
    for (size_t k = 0; k < sizeof cfg / sizeof cfg[0]; k++) {
        Stream s; encode(&s, cfg[k].rate, cfg[k].ch, cfg[k].app, cfg[k].kbps, cfg[k].ms, 120);
        size_t na, nb;
        int16_t *a = malloc(120 * 5760 * 2 * 2), *b = malloc(120 * 5760 * 2 * 2);
        decode_all(&s, 0, a, &na);
        decode_all(&s, 1, b, &nb);
        CHECK_EQ(na, nb);
        CHECKF(!memcmp(a, b, na * 2), "config %zu: row PCM differs from the fixed decoder", k);
        free(a); free(b); free(s.buf);
    }
}

static void t_decode_errors_and_reset(void) {
    Stream s; encode(&s, 48000, 2, OPUS_APPLICATION_AUDIO, 64, 20, 8);
    DecType t; uint8_t work[16]; memset(&t, 0, sizeof t);
    CHECK_EQ(INIT(&ENV, A(&t), 48000, 2, A(work), sizeof work), 0);
    int16_t pcm[5760 * 2]; uint64_t used = 77; int32_t got = 77;
    const uint8_t *p0 = s.buf + s.off[0];
    CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(pcm), sizeof pcm, A(p0), 7), 6);                 // under 8 bytes
    CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(pcm), sizeof pcm, A(p0), s.n[0] - 1), 6);        // payload past the end
    CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(pcm), 960 * 2 * 2 - 1, A(p0), s.n[0]), 7);       // 960 x 2 ch x 2 B needed
    uint8_t bad[16] = { 0, 0, 0, 2, 0, 0, 0, 0, 0xff, 0x00 };                                          // code 3, zero frames
    CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(pcm), sizeof pcm, A(bad), 10), 4);
    uint8_t empty[8] = { 0 };
    CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(pcm), sizeof pcm, A(empty), 8), 6);             // no TOC byte
    CHECK_EQ(used, 77); CHECK_EQ(got, 77);                                                              // errors write nothing
    // a reset decode equals a fresh decoder's first packet; the flag is cleared
    int16_t a[5760 * 2], b[5760 * 2];
    for (int f = 0; f < 4; f++) CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(a), sizeof a, A(s.buf + s.off[f]), s.n[f]), 0);
    RESET(&ENV, A(&t)); CHECK_EQ(t.b[0x20], 1);
    CHECK_EQ(DECODE(&ENV, A(&t), A(&used), A(&got), A(a), sizeof a, A(s.buf + s.off[5]), s.n[5]), 0);
    CHECK_EQ(t.b[0x20], 0);
    DecType u; uint8_t work2[16]; memset(&u, 0, sizeof u);
    CHECK_EQ(INIT(&ENV, A(&u), 48000, 2, A(work2), sizeof work2), 0);
    CHECK_EQ(DECODE(&ENV, A(&u), A(&used), A(&got), A(b), sizeof b, A(s.buf + s.off[5]), s.n[5]), 0);
    CHECK(!memcmp(a, b, (size_t)got * 2 * 2));
    // a decoder the rows never initialised: libopus error, nothing written
    DecType z; memset(&z, 0, sizeof z); RATE(&ENV, A(&z));
    memcpy(z.b + 0x18, (int32_t[]){ 48000 }, 4); memcpy(z.b + 0x1c, (int32_t[]){ 2 }, 4);
    used = 5; CHECK_EQ(DECODE(&ENV, A(&z), A(&used), A(&got), A(b), sizeof b, A(p0), s.n[0]), 4); CHECK_EQ(used, 5);
    FINI(&ENV, A(&t)); FINI(&ENV, A(&u)); free(s.buf);
}

static Stream g_s;
static int16_t g_ref[200 * 960 * 2];
static size_t g_nref;
static void *worker(void *arg) {
    int16_t *out = malloc(sizeof g_ref); size_t n;
    decode_all(&g_s, 1, out, &n);
    *(int *)arg = n == g_nref && !memcmp(out, g_ref, n * 2);
    free(out);
    return NULL;
}
static void t_threads(void) {
    encode(&g_s, 48000, 2, OPUS_APPLICATION_AUDIO, 96, 20, 200);
    decode_all(&g_s, 0, g_ref, &g_nref);
    pthread_t th[6]; int ok[6];
    for (int i = 0; i < 6; i++) pthread_create(&th[i], NULL, worker, &ok[i]);
    for (int i = 0; i < 6; i++) { pthread_join(th[i], NULL); CHECK(ok[i]); }
    free(g_s.buf);
}

static const th_case cases[] = {
    TH_CASE(t_table, "CONTRACTS 8: rows, families, fixed libopus version"),
    TH_CASE(t_packet_size, "CONTRACTS 8: GetOpusPacketSize"),
    TH_CASE(t_init_fields_and_validation, "CONTRACTS 8: OpusDecoderType fields, Initialize / Finalize"),
    TH_CASE(t_decode_equals_fixed_libopus, "CONTRACTS 8: decode = fixed libopus, final range"),
    TH_CASE(t_decode_errors_and_reset, "CONTRACTS 8: results, reset flag"),
    TH_CASE(t_threads, "CONTRACTS 8: concurrent decoders"),
};
TH_MAIN(cases)
