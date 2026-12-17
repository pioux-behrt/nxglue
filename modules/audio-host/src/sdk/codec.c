// src/sdk/codec.c: nn::codec Opus decoder rows (CONTRACTS 8). SPDX-License-Identifier: MIT
//
// Families: "codec.packet" (L0, GetOpusPacketSize) and "codec.opus" (L1, the OpusDecoderType functions). The host
// decoder (the core's fixed-point libopus, src/core/codec_opus.c) lives in a side table keyed by the guest work buffer; the
// guest work buffer itself is never read or written (only the SDK's own libopus used it). The OpusDecoderType fields
// are written exactly as the SDK's functions write them, so a game or lifted reader of them sees the same bytes:
//   +0x00 u64 decoder (the work buffer)  +0x08 u64 work buffer  +0x10 u64 work size
//   +0x18 s32 sample rate                +0x1c s32 channels      +0x20 u8 reset pending (ResetOpusDecoder sets it,
//   the next decode resets the decoder and clears it; InitializeOpusDecoder leaves it as it is).
// Results (nn::Result descriptions of module codec, as the SDK returns them): 0 ok, 4 libopus error (invalid packet,
// reset failed), 5 unimplemented, 6 invalid packet size, 7 output buffer too small, 8 initialize failed, 9 internal.
// The behaviour, quirks included, was observed on the user's own executable; the mode-F harness (tools/sdkbind,
// SDKDIFF) checks every row against the lifted SDK code.
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include "audiohost_sdk.h"
#include "core_internal.h"

enum { R_OK = 0, R_OPUS = 4, R_UNIMPL = 5, R_PACKET_SIZE = 6, R_OUT_SMALL = 7, R_INIT = 8, R_INTERNAL = 9 };
enum { OD_DEC = 0x00, OD_WORK = 0x08, OD_SIZE = 0x10, OD_RATE = 0x18, OD_CH = 0x1c, OD_RESET = 0x20, OD_BYTES = 0x21 };
#define MAX_FRAME 5760   // 120 ms at 48 kHz: the most samples per channel one packet can give

static void *g2h(const NxSdkEnv *e, uint64_t a, uint64_t n, int w) {
    return (e && e->g2h && a) ? e->g2h(e->ctx, a, n, w) : NULL;
}
static void announce(const NxSdkEnv *e, uint64_t a, uint64_t n) { if (e && e->os_write) e->os_write(e->ctx, a, n); }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// ---- the side table: guest work buffer -> host decoder. One lock for the table and every decode: the SDK holds one
// global mutex around each libopus call too.
typedef struct { uint64_t key; AudiohostCoreOpus *dec; } Ent;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static Ent *g_ent;
static uint32_t g_n, g_cap;
static uint64_t g_created;
static int16_t g_pcm[MAX_FRAME * 2];

static Ent *find(uint64_t key) {
    for (uint32_t i = 0; i < g_n; i++) if (g_ent[i].key == key) return &g_ent[i];
    return NULL;
}
static void drop(uint64_t key) {
    Ent *x = find(key);
    if (!x) return;
    audiohost_core_opus_destroy(x->dec);
    *x = g_ent[--g_n];
}
static int put(uint64_t key, AudiohostCoreOpus *dec) {
    drop(key);
    if (g_n == g_cap) {
        uint32_t c = g_cap ? g_cap * 2 : 8;
        Ent *n = (Ent *)realloc(g_ent, c * sizeof *n);
        if (!n) return 0;
        g_ent = n; g_cap = c;
    }
    g_ent[g_n].key = key; g_ent[g_n].dec = dec; g_n++; g_created++;
    return 1;
}
uint32_t audiohost_sdk_opus_decoders(uint64_t *created_total) {
    pthread_mutex_lock(&g_lock);
    uint32_t n = g_n;
    if (created_total) *created_total = g_created;
    pthread_mutex_unlock(&g_lock);
    return n;
}

// nn::codec::GetOpusPacketSize(unsigned char const*, unsigned long): the packet's 8-byte header (big-endian payload
// size, final range) + its payload size, or 0 when the payload size is over 1500. The size argument is not used.
static uint64_t codec_packet_size(const NxSdkEnv *e, uint64_t pkt, uint64_t size) {
    (void)size;
    const uint8_t *h = (const uint8_t *)g2h(e, pkt, 8, 0);
    if (!h) return 0;
    uint32_t n = be32(h);
    return n > 1500 ? 0 : (uint64_t)n + 8;
}

// nn::codec::InitializeOpusDecoder(OpusDecoderType*, int rate, int channels, void* work, unsigned long size)
static int32_t codec_init(const NxSdkEnv *e, uint64_t t, int32_t rate, int32_t ch, uint64_t work, uint64_t size) {
    uint8_t *p = (uint8_t *)g2h(e, t, OD_BYTES, 1);
    if (!p) return R_INIT;
    int err = 0;
    AudiohostCoreOpus *dec = audiohost_core_opus_create((uint32_t)rate, (uint32_t)ch, 0, 0, NULL, &err);   // libopus's checks
    if (!dec) return R_INIT;
    pthread_mutex_lock(&g_lock);
    int ok = put(work, dec);
    pthread_mutex_unlock(&g_lock);
    if (!ok) { audiohost_core_opus_destroy(dec); return R_INIT; }
    announce(e, t, 0x20);
    memcpy(p + OD_DEC, &work, 8);
    memcpy(p + OD_WORK, &work, 8);
    memcpy(p + OD_SIZE, &size, 8);
    memcpy(p + OD_RATE, &rate, 4);
    memcpy(p + OD_CH, &ch, 4);
    return R_OK;
}

// nn::codec::FinalizeOpusDecoder(OpusDecoderType*): zeroes +0x00..+0x1f (not the reset byte) and frees the decoder.
static void codec_fini(const NxSdkEnv *e, uint64_t t) {
    uint8_t *p = (uint8_t *)g2h(e, t, 0x20, 1);
    if (!p) return;
    uint64_t key;
    memcpy(&key, p + OD_DEC, 8);
    pthread_mutex_lock(&g_lock);
    drop(key);
    pthread_mutex_unlock(&g_lock);
    announce(e, t, 0x20);
    memset(p, 0, 0x20);
}

// nn::codec::ResetOpusDecoder(OpusDecoderType*): only marks the reset; the next decode does it.
static void codec_reset(const NxSdkEnv *e, uint64_t t) {
    uint8_t *p = (uint8_t *)g2h(e, t + OD_RESET, 1, 1);
    if (!p) return;
    announce(e, t + OD_RESET, 1);
    *p = 1;
}

static int32_t rd32(const NxSdkEnv *e, uint64_t a) {
    const uint8_t *p = (const uint8_t *)g2h(e, a, 4, 0);
    int32_t v = 0;
    if (p) memcpy(&v, p, 4);
    return v;
}
static int32_t codec_rate(const NxSdkEnv *e, uint64_t t) { return rd32(e, t + OD_RATE); }
static int32_t codec_channels(const NxSdkEnv *e, uint64_t t) { return rd32(e, t + OD_CH); }

// nn::codec::DecodeOpusInterleaved(OpusDecoderType*, unsigned long* consumed, int* samples, short* pcm,
//   unsigned long pcm_size, void const* packet, unsigned long size): one packet with its 8-byte header.
static int32_t codec_decode(const NxSdkEnv *e, uint64_t t, uint64_t consumed, uint64_t samples, uint64_t pcm,
                            uint64_t pcm_size, uint64_t pkt, uint64_t size) {
    if (size < 8) return R_PACKET_SIZE;
    const uint8_t *h = (const uint8_t *)g2h(e, pkt, 8, 0);
    uint8_t *p = (uint8_t *)g2h(e, t, OD_BYTES, 1);
    if (!h || !p) return R_PACKET_SIZE;
    uint32_t payload = be32(h);
    if ((uint64_t)payload + 8 > size) return R_PACKET_SIZE;
    // map the packet only (the buffer may run on past it), and at least the 2 TOC bytes the sample count may read
    uint64_t m = (uint64_t)payload + 8;
    if (m < 10) m = size < 10 ? size : 10;
    const uint8_t *in = (const uint8_t *)g2h(e, pkt, m, 0);
    if (!in) return R_PACKET_SIZE;
    int32_t rate, ch;
    memcpy(&rate, p + OD_RATE, 4);
    memcpy(&ch, p + OD_CH, 4);
    // the sample count from the TOC; the SDK passes the whole buffer after the header (size - 8, as a 32-bit int)
    int n = audiohost_core_opus_packet_samples(in + 8, (int32_t)((uint32_t)size - 8u), (uint32_t)rate);
    if (n == -1) return R_PACKET_SIZE;      // OPUS_BAD_ARG
    if (n == -4) return R_OPUS;             // OPUS_INVALID_PACKET
    uint64_t need = (uint64_t)((int64_t)(int32_t)((uint32_t)ch * (uint32_t)n) << 1);
    if (pcm_size < need) return R_OUT_SMALL;
    int32_t r;
    pthread_mutex_lock(&g_lock);
    uint64_t key;
    memcpy(&key, p + OD_DEC, 8);
    Ent *x = find(key);
    if (p[OD_RESET]) {
        announce(e, t + OD_RESET, 1);
        p[OD_RESET] = 0;
        if (!x) { pthread_mutex_unlock(&g_lock); return R_OPUS; }
        audiohost_core_opus_reset(x->dec);       // OPUS_RESET_STATE cannot fail on a live decoder
    }
    // no Initialize seen for this buffer, or a channel count no decoder has: libopus would refuse (OPUS_BAD_ARG)
    if (!x || ch < 1 || ch > 2) { pthread_mutex_unlock(&g_lock); return R_OPUS; }
    uint64_t frame = (pcm_size >> 1) / (uint64_t)(int64_t)ch;
    int fs = (int)(uint32_t)frame;                 // the SDK passes the low 32 bits
    if (fs > MAX_FRAME) fs = MAX_FRAME;            // libopus never gives more than 120 ms; <= 0 stays (OPUS_BAD_ARG)
    r = audiohost_core_opus_decode(x->dec, in + 8, (int32_t)payload, g_pcm, fs);
    if (r >= 0) {
        uint64_t bytes = (uint64_t)r * (uint64_t)ch * 2u;
        uint8_t *out = bytes ? (uint8_t *)g2h(e, pcm, bytes, 1) : NULL;
        uint8_t *oc = (uint8_t *)g2h(e, consumed, 8, 1);
        uint8_t *os = (uint8_t *)g2h(e, samples, 4, 1);
        if ((bytes && !out) || !oc || !os) { pthread_mutex_unlock(&g_lock); return R_INTERNAL; }
        if (bytes) { announce(e, pcm, bytes); memcpy(out, g_pcm, (size_t)bytes); }
        uint64_t used = (uint64_t)payload + 8;
        announce(e, consumed, 8); memcpy(oc, &used, 8);
        announce(e, samples, 4); memcpy(os, &r, 4);
        pthread_mutex_unlock(&g_lock);
        return R_OK;
    }
    pthread_mutex_unlock(&g_lock);
    return r == -3 ? R_INTERNAL : r == -5 ? R_UNIMPL : R_OPUS;
}

static const NxSdkRow rows[] = {
    AUDIOHOST_SDK_FN("codec.packet", NX_SDK_L0, "_ZN2nn5codec17GetOpusPacketSizeEPKhm", "pl>l", codec_packet_size),
    AUDIOHOST_SDK_FN("codec.opus", NX_SDK_L1, "_ZN2nn5codec21InitializeOpusDecoderEPNS0_15OpusDecoderTypeEiiPvm", "piipl>i", codec_init),
    AUDIOHOST_SDK_FN("codec.opus", NX_SDK_L1, "_ZN2nn5codec19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE", "p", codec_fini),
    AUDIOHOST_SDK_FN("codec.opus", NX_SDK_L1, "_ZN2nn5codec16ResetOpusDecoderEPNS0_15OpusDecoderTypeE", "p", codec_reset),
    AUDIOHOST_SDK_FN("codec.opus", NX_SDK_L1, "_ZN2nn5codec24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE", "p>i", codec_rate),
    AUDIOHOST_SDK_FN("codec.opus", NX_SDK_L1, "_ZN2nn5codec26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE", "p>i", codec_channels),
    AUDIOHOST_SDK_FN("codec.opus", NX_SDK_L1, "_ZN2nn5codec21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm", "pppplpl>i", codec_decode),
};
const NxSdkRow *audiohost_sdk_table(uint32_t *count) { if (count) *count = sizeof rows / sizeof rows[0]; return rows; }

// codec.opus members in a dump: every export whose mangled name holds the decoder type. GetOpusDecoderWorkBufferSize
// is not a member and stays lifted on purpose: it answers the SDK libopus's own state size, which the lifted twin of a
// mode-F build writes into.
static const NxSdkFamily families[] = {
    { "codec.packet", NX_SDK_L0, 0u, NULL },
    { "codec.opus", NX_SDK_L1, 0u, "15OpusDecoderTypeE" },
};
const NxSdkFamily *audiohost_sdk_families(uint32_t *count) { if (count) *count = sizeof families / sizeof families[0]; return families; }
