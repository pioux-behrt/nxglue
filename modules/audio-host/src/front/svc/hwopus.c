// src/front/svc/hwopus.c: hwopus, the hardware Opus decoder (nn::codec::HardwareOpusDecoder; CONTRACTS 4.5).
// SPDX-License-Identifier: MIT
//
// The service and its IHardwareOpusDecoder objects: command ids, parameter layouts, work-buffer sizes, validation order
// and result codes follow Ryujinx (MIT: Ryujinx.Horizon Sdk/Codec/Detail HardwareOpusDecoderManager and
// HardwareOpusDecoder, CodecResult) and the public Switchbrew service list; written in C here, no Ryujinx file copied.
// The decoding is libopus (BSD-3-Clause, third_party/opus) on the host CPU, into host memory: the guest's work buffer
// (transfer memory) is accepted and not used, as on Ryujinx.
//
// Packets: DecodeInterleaved* read one packet from the input buffer: an 8-byte header (big-endian payload size, then
// the encoder's final range, big-endian) and the Opus payload (for a multistream decoder, the multistream packet).
// Out: s16 interleaved samples, the bytes consumed (header + payload) and the samples per channel; the *WithPerf*
// commands add a u64 time, which is 0 (as on Ryujinx). The payload's final range is checked against the decoder's
// after each packet: a mismatch is counted and logged (the first few), never an error.
#define _POSIX_C_SOURCE 200809L
#include <stdlib.h>
#include <string.h>
#include "../front_internal.h"

// Results (module 111, nn::codec): description << 9 | module
#define CODEC_RESULT(desc) ((uint32_t)(desc) << 9 | 111u)
#define R_INVALID_LENGTH        CODEC_RESULT(3)      // 0x66f
#define R_OPUS_BAD_ARG          CODEC_RESULT(130)    // 0x1046f
#define R_OPUS_INVALID_PACKET   CODEC_RESULT(133)    // 0x10a6f
#define R_INVALID_STREAMS       CODEC_RESULT(1000)   // 0x7d06f
#define R_INVALID_SAMPLE_RATE   CODEC_RESULT(1001)   // 0x7d26f
#define R_INVALID_CHANNELS      CODEC_RESULT(1002)   // 0x7d46f

#define FLAG_LARGE_FRAME 1u      // OpusDecoderFlags.LargeFrameSize (Ex parameters): frames up to 120 ms
#define RANGE_LOGS 4             // final-range mismatches logged per decoder (all are counted)

typedef struct OpusDec {
    AudiohostInstance *inst;
    pthread_mutex_t lock;        // one guest session may be used from two threads
    AudiohostCoreOpus *dec;      // a mono / stereo or a multistream decoder (the core's libopus)
    uint32_t rate, channels, streams, coupled;
    uint64_t packets, samples, errors, range_bad;
    int log;                     // NXGLUE_DEBUG_LOG=hwopus_log
    int silence;                 // NXGLUE_DEBUG_TEST=hwopus=silence: zeros of the packet's length, no decoding (debug)
} OpusDec;

static uint32_t rd32(const AudiohostReq *q, uint32_t off) {   // a raw in-argument (0 when the request is short)
    uint32_t v = 0;
    if (q->data && q->data_size >= off + 4) memcpy(&v, q->data + off, 4);
    return v;
}
static uint32_t u32out(const AudiohostResp *resp) { uint32_t v; memcpy(&v, resp->data, 4); return v; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

// The buffers: in = the first non-empty A (map alias) or X (pointer) buffer, out = the first non-empty B or C buffer
// (the ports' ipc.h in_buf / out_buf, as audren.c).
static const AudiohostBuf *in_buf(const AudiohostReq *q) {
    if (q->na && q->a[0].size) return &q->a[0];
    if (q->nx && q->x[0].size) return &q->x[0];
    return NULL;
}
static const AudiohostBuf *out_buf(const AudiohostReq *q) {
    if (q->nb && q->b[0].size) return &q->b[0];
    if (q->nc && q->c[0].size) return &q->c[0];
    return NULL;
}
// The multistream parameter block comes as an X (pointer) buffer; an A buffer is accepted too.
static const AudiohostBuf *param_buf(const AudiohostReq *q) {
    if (q->nx && q->x[0].size) return &q->x[0];
    if (q->na && q->a[0].size) return &q->a[0];
    return NULL;
}

// ------------------------------------------------------------------ validation and work-buffer sizes (Ryujinx)
static int valid_rate(uint32_t r) { return r == 8000 || r == 12000 || r == 16000 || r == 24000 || r == 48000; }
static int valid_channels(uint32_t c) { return c >= 1 && c <= 2; }
static int valid_ms_channels(uint32_t c) { return c >= 1 && c <= 255; }
static int valid_streams(int32_t streams, int32_t coupled, uint32_t channels) {
    return streams > 0 && coupled >= 0 && coupled <= streams && (int64_t)streams + coupled <= (int64_t)channels;
}
static uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) & ~(a - 1); }
static uint32_t alloc_size(uint32_t ch) { return ch * 0x800 + 0x4800; }
static uint32_t celt_size(uint32_t ch) { return (0x2030 + 120 * 4) * ch + 21 * 16 + 0x54; }
static uint32_t decoder_size(uint32_t ch) {
    if (ch < 1 || ch > 2) return 0;
    return (alloc_size(ch) | 0x50) + 0x2160 + celt_size(ch);
}
static uint32_t ms_decoder_size(int32_t streams, int32_t coupled) {
    if (streams < 1 || coupled > streams || coupled < 0) return 0;
    return align_up(decoder_size(1) - alloc_size(1), 4) * (uint32_t)(streams - coupled) +
           align_up(decoder_size(2) - alloc_size(2), 4) * (uint32_t)coupled + 0xb920;
}
// samples per channel of the largest frame at the rate, times the channels, 64-byte aligned
static uint32_t frame_bytes(uint32_t rate, uint32_t ch, uint32_t flags) {
    uint32_t mono48 = flags & FLAG_LARGE_FRAME ? 5760 : 1920;
    uint32_t ratio = rate ? 48000 / rate : 0;
    return align_up(ratio ? ch * mono48 / ratio : 0, 64);
}
// dsp: GetWorkBufferSizeExEx (16.0.0+): the decoder part is 0 (unknown; a smaller answer is safe: the buffer is unused)
static uint32_t work_size(uint32_t rate, uint32_t ch, uint32_t flags, int dsp) {
    return (dsp ? 0 : decoder_size(ch)) + 1536 + frame_bytes(rate, ch, flags);
}
static uint32_t work_size_ms(uint32_t rate, uint32_t ch, int32_t streams, int32_t coupled, uint32_t flags, int dsp) {
    return (dsp ? 0 : ms_decoder_size(streams, coupled)) + align_up((uint32_t)streams * 1500, 64) + frame_bytes(rate, ch, flags);
}

// ------------------------------------------------------------------ the multistream parameter block
typedef struct MsParam { uint32_t rate, channels, flags; int32_t streams, coupled; uint8_t map[256]; } MsParam;
// 0x110 bytes: rate, channels, streams, stereo streams, mapping[256]; Ex 0x118: ..., flags, reserved, mapping[256]
static int ms_param(AudiohostInstance *inst, const AudiohostReq *q, int ex, MsParam *p) {
    const AudiohostBuf *b = param_buf(q);
    uint32_t need = ex ? 0x118 : 0x110;
    const uint8_t *d = b && b->size >= need ? (const uint8_t *)inst->host.g2h(inst->host.ctx, b->addr, need, 0) : NULL;
    if (!d) return 0;
    memcpy(&p->rate, d, 4), memcpy(&p->channels, d + 4, 4), memcpy(&p->streams, d + 8, 4), memcpy(&p->coupled, d + 12, 4);
    p->flags = 0;
    if (ex) memcpy(&p->flags, d + 16, 4);
    memcpy(p->map, d + (ex ? 0x18 : 0x10), 256);
    return 1;
}

// ------------------------------------------------------------------ decoders
static void dec_free(OpusDec *d) {
    if (!d) return;
    if (d->packets || d->errors)
        audiohost__log(d->inst, AUDIOHOST_LOG_INFO, "[hwopus] decoder closed: %llu packets, %llu samples, %llu errors, %llu final-range mismatches",
                     (unsigned long long)d->packets, (unsigned long long)d->samples, (unsigned long long)d->errors,
                     (unsigned long long)d->range_bad);
    audiohost_core_opus_destroy(d->dec);
    pthread_mutex_destroy(&d->lock);
    free(d);
}

static void dec_new(AudiohostInstance *inst, AudiohostResp *resp, uint32_t rate, uint32_t ch, const MsParam *ms) {
    OpusDec *d = (OpusDec *)calloc(1, sizeof *d);
    int err = AUDIOHOST_CORE_OPUS_ALLOC_FAIL;
    if (d) {
        d->inst = inst, d->rate = rate, d->channels = ch;
        pthread_mutex_init(&d->lock, NULL);
        d->log = flag(audiohost__setting(inst, "NXGLUE_DEBUG_LOG:hwopus_log"));
        const char *mode = audiohost__setting(inst, "NXGLUE_DEBUG_TEST:hwopus");
        d->silence = mode && !strcmp(mode, "silence");
        if (ms) {
            d->streams = (uint32_t)ms->streams, d->coupled = (uint32_t)ms->coupled;
            d->dec = audiohost_core_opus_create(rate, ch, ms->streams, ms->coupled, ms->map, &err);
        } else
            d->dec = audiohost_core_opus_create(rate, ch, 0, 0, NULL, &err);
    }
    if (!d || err != AUDIOHOST_CORE_OPUS_OK) {   // (libopus refuses a mapping entry >= channels and not 255)
        audiohost__log(inst, AUDIOHOST_LOG_WARN, "[hwopus] decoder %u Hz, %u ch: libopus says %s", rate, ch, audiohost_core_opus_strerror(err));
        dec_free(d);
        resp->result = err == AUDIOHOST_CORE_OPUS_BAD_ARG ? R_OPUS_BAD_ARG : R_INVALID_LENGTH;
        return;
    }
    uint32_t id = audiohost__object_new(inst, AUDIOHOST_OBJ_OPUS_DEC, d);
    if (!id) { dec_free(d); resp->result = R_INVALID_LENGTH; return; }
    if (resp->nobjects < 8) resp->objects[resp->nobjects++] = id;
    if (ms)
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[hwopus] multistream decoder %u Hz, %u ch, %u streams (%u stereo)", rate, ch,
                     d->streams, d->coupled);
    else
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[hwopus] decoder %u Hz, %u ch", rate, ch);
    if (d->silence) audiohost__log(inst, AUDIOHOST_LOG_WARN, "[hwopus] NXGLUE_DEBUG_TEST=hwopus=silence: packets decode to zeros");
}

static uint32_t opus_result(int e) {
    switch (e) {
    case AUDIOHOST_CORE_OPUS_BAD_ARG: return R_OPUS_BAD_ARG;
    case AUDIOHOST_CORE_OPUS_INVALID_PACKET: return R_OPUS_INVALID_PACKET;
    default: return R_INVALID_LENGTH;   // OPUS_BUFFER_TOO_SMALL and the rest
    }
}

// One packet: header + payload from the input buffer, s16 interleaved into the output buffer.
static uint32_t decode(OpusDec *d, const AudiohostReq *q, int reset, uint32_t *consumed, uint32_t *samples) {
    AudiohostInstance *inst = d->inst;
    const AudiohostBuf *in = in_buf(q), *out = out_buf(q);
    if (!in || in->size < 8) return R_INVALID_LENGTH;
    const uint8_t *p = (const uint8_t *)inst->host.g2h(inst->host.ctx, in->addr, in->size, 0);
    if (!p) return R_INVALID_LENGTH;
    uint32_t len = be32(p), range = be32(p + 4);
    if ((uint64_t)len + 8 > in->size) return R_INVALID_LENGTH;
    const uint8_t *pkt = p + 8;
    int nb = audiohost_core_opus_packet_samples(pkt, (int32_t)len, d->rate);
    if (nb < 0) return opus_result(nb);
    if (nb == 0) return R_OPUS_INVALID_PACKET;   // (code 3 with no frames)
    uint64_t bytes = (uint64_t)nb * d->channels * sizeof(int16_t);
    if (!out || bytes > out->size) return R_INVALID_LENGTH;
    int16_t *pcm = bytes ? (int16_t *)inst->host.g2h(inst->host.ctx, out->addr, bytes, 1) : NULL;
    if (bytes && !pcm) return R_INVALID_LENGTH;
    if (bytes && inst->host.os_write) inst->host.os_write(inst->host.ctx, out->addr, bytes);
    if (d->silence) {
        if (bytes) memset(pcm, 0, bytes);
        *consumed = len + 8, *samples = (uint32_t)nb;
        return 0;
    }
    if (reset) audiohost_core_opus_reset(d->dec);
    int n = audiohost_core_opus_decode(d->dec, pkt, (int32_t)len, pcm, nb);
    if (n < 0) return opus_result(n);
    uint32_t got = audiohost_core_opus_final_range(d->dec);
    if (got != range && d->range_bad++ < RANGE_LOGS)
        audiohost__log(inst, AUDIOHOST_LOG_WARN, "[hwopus] packet %llu: final range %08x, header says %08x (corrupt input?)",
                     (unsigned long long)d->packets, (unsigned)got, (unsigned)range);
    *consumed = len + 8, *samples = (uint32_t)n;
    return 0;
}

// DecodeInterleaved*: out consumed u32 @0, samples u32 @4, [time u64 @8]; in: [reset u8 @0]
static void decode_cmd(OpusDec *d, const AudiohostReq *q, AudiohostResp *resp, int perf, int has_reset) {
    uint32_t consumed = 0, samples = 0;
    int reset = has_reset && q->data && q->data_size >= 1 && (q->data[0] & 1);
    pthread_mutex_lock(&d->lock);
    uint32_t rc = decode(d, q, reset, &consumed, &samples);
    if (!rc && !d->packets)
        audiohost__log(d->inst, AUDIOHOST_LOG_INFO, "[hwopus] first packet: cmd %u, %u bytes, %u samples per channel", q->cmd, consumed, samples);
    if (rc) d->errors++;
    else d->packets++, d->samples += samples;
    if (d->log || (rc && d->errors <= RANGE_LOGS))
        audiohost__log(d->inst, rc ? AUDIOHOST_LOG_WARN : AUDIOHOST_LOG_INFO, "[hwopus] cmd %u%s: consumed %u, samples %u, result 0x%x",
                     q->cmd, reset ? " (reset)" : "", consumed, samples, rc);
    pthread_mutex_unlock(&d->lock);
    resp->result = rc;
    OUTW(uint32_t, 0) = consumed;
    OUTW(uint32_t, 4) = samples;
    if (perf) { OUTW(uint64_t, 8) = 0; resp_size(resp, 16); }
    else resp_size(resp, 8);
}

static void decoder_request(OpusDec *d, const AudiohostReq *q, AudiohostResp *resp) {
    switch (q->cmd) {
    case 0: case 2: decode_cmd(d, q, resp, 0, 0); break;   // DecodeInterleavedOld, ...ForMultiStreamOld
    case 1: case 3: break;                                  // SetContext, SetContextForMultiStream: accepted, unused
    case 4: case 5: decode_cmd(d, q, resp, 1, 0); break;   // DecodeInterleaved(ForMultiStream)WithPerfOld (4.0.0+)
    case 6: case 7: case 8: case 9: decode_cmd(d, q, resp, 1, 1); break;   // ...WithPerfAndResetOld (6.0.0+), DecodeInterleaved(ForMultiStream) (7.0.0+)
    default: audiohost__log(d->inst, AUDIOHOST_LOG_INFO, "[hwopus] IHardwareOpusDecoder cmd %u (ok)", q->cmd);
    }
}

// ------------------------------------------------------------------ the service
static void service_request(AudiohostInstance *inst, const AudiohostReq *q, AudiohostResp *resp) {
    switch (q->cmd) {
    case 0: case 4: {   // OpenHardwareOpusDecoder(rate, channels, work size) / ...Ex(rate, channels, flags, reserved, work size)
        uint32_t rate = rd32(q, 0), ch = rd32(q, 4);
        if (q->cmd == 0 && !valid_rate(rate)) { resp->result = R_INVALID_SAMPLE_RATE; break; }   // (Ryujinx's order per command)
        if (!valid_channels(ch)) { resp->result = R_INVALID_CHANNELS; break; }
        if (!valid_rate(rate)) { resp->result = R_INVALID_SAMPLE_RATE; break; }
        dec_new(inst, resp, rate, ch, NULL);
        break;
    }
    case 1: case 5: case 8: {   // GetWorkBufferSize(rate, channels) / ...Ex(rate, channels, flags, reserved) / ...ExEx (16.0.0+)
        uint32_t rate = rd32(q, 0), ch = rd32(q, 4), flags = q->cmd == 1 ? 0 : rd32(q, 8);
        OUTW(uint32_t, 0) = 0;
        resp_size(resp, 4);
        if (!valid_channels(ch)) { resp->result = R_INVALID_CHANNELS; break; }
        if (!valid_rate(rate)) { resp->result = R_INVALID_SAMPLE_RATE; break; }
        OUTW(uint32_t, 0) = work_size(rate, ch, flags, q->cmd == 8);
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[hwopus] GetWorkBufferSize%s %u Hz, %u ch, flags %u: %u bytes", q->cmd == 1 ? "" : q->cmd == 5 ? "Ex" : "ExEx",
                     rate, ch, flags, u32out(resp));
        break;
    }
    case 2: case 6: {   // OpenHardwareOpusDecoderForMultiStream(work size; X: parameters) / ...Ex (12.0.0+)
        MsParam p;
        if (!ms_param(inst, q, q->cmd == 6, &p)) { resp->result = R_INVALID_LENGTH; break; }
        if (!valid_rate(p.rate)) { resp->result = R_INVALID_SAMPLE_RATE; break; }
        if (!valid_ms_channels(p.channels)) { resp->result = R_INVALID_CHANNELS; break; }
        if (!valid_streams(p.streams, p.coupled, p.channels)) { resp->result = R_INVALID_STREAMS; break; }
        dec_new(inst, resp, p.rate, p.channels, &p);
        break;
    }
    case 3: case 7: case 9: {   // GetWorkBufferSizeForMultiStream(X: parameters) / ...Ex / ...ExEx
        MsParam p;
        OUTW(uint32_t, 0) = 0;
        resp_size(resp, 4);
        if (!ms_param(inst, q, q->cmd != 3, &p)) { resp->result = R_INVALID_LENGTH; break; }
        if (!valid_ms_channels(p.channels)) { resp->result = R_INVALID_CHANNELS; break; }
        if (!valid_rate(p.rate)) { resp->result = R_INVALID_SAMPLE_RATE; break; }
        // (bad stream counts answer InvalidSampleRate here, not InvalidNumberOfStreams: Ryujinx's code, kept)
        if (!valid_streams(p.streams, p.coupled, p.channels)) { resp->result = R_INVALID_SAMPLE_RATE; break; }
        OUTW(uint32_t, 0) = work_size_ms(p.rate, p.channels, p.streams, p.coupled, p.flags, q->cmd == 9);
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[hwopus] GetWorkBufferSizeForMultiStream%s %u Hz, %u ch, %d streams (%d stereo): %u bytes",
                     q->cmd == 3 ? "" : q->cmd == 7 ? "Ex" : "ExEx", p.rate, p.channels, p.streams, p.coupled, u32out(resp));
        break;
    }
    default: audiohost__log(inst, AUDIOHOST_LOG_INFO, "[hwopus] cmd %u (ok)", q->cmd);
    }
}

// ------------------------------------------------------------------ object entry points (services.c)
int audiohost__hwopus_request(AudiohostInstance *inst, AudiohostObject *o, const AudiohostReq *req, AudiohostResp *resp) {
    switch (o->kind) {
    case AUDIOHOST_OBJ_HWOPUS: service_request(inst, req, resp); break;
    case AUDIOHOST_OBJ_OPUS_DEC: decoder_request((OpusDec *)o->p, req, resp); break;
    default: return AUDIOHOST_E_NOT_FOUND;
    }
    return AUDIOHOST_OK;
}

void audiohost__hwopus_release(AudiohostInstance *inst, AudiohostObject *o) {
    (void)inst;
    if (o->kind == AUDIOHOST_OBJ_OPUS_DEC) dec_free((OpusDec *)o->p);
}

// Reset and destroy: every decoder of this boot is freed and every hwopus object leaves the table (as audio_reset).
void audiohost__hwopus_reset(AudiohostInstance *inst) {
    OpusDec *dec[AUDIOHOST_MAX_OBJECTS];
    int n = 0;
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; i < AUDIOHOST_MAX_OBJECTS; i++) {
        if (inst->obj[i].kind == AUDIOHOST_OBJ_OPUS_DEC) dec[n++] = (OpusDec *)inst->obj[i].p;
        if (inst->obj[i].kind == AUDIOHOST_OBJ_HWOPUS || inst->obj[i].kind == AUDIOHOST_OBJ_OPUS_DEC) memset(&inst->obj[i], 0, sizeof inst->obj[i]);
    }
    pthread_mutex_unlock(&inst->obj_lock);
    for (int i = 0; i < n; i++) dec_free(dec[i]);
    if (n) audiohost__log(inst, AUDIOHOST_LOG_INFO, "[hwopus] reboot: %d decoders closed", n);
}
