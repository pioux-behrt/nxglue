// src/core/codec_opus.c: Opus decoding through the vendored libopus (BSD-3-Clause, third_party/opus: 1.5.2, a plain C
// fixed-point build, the console SDK copy's arithmetic; symbols hidden: -fvisibility=hidden, OPUS_EXPORT empty).
// Thin: the one decoder of audio-host, for the front decoder service and for the API rows (src/sdk/codec.c).
// SPDX-License-Identifier: MIT
#include <stdlib.h>
#include <opus.h>
#include <opus_multistream.h>
#include "core_internal.h"

struct AudiohostCoreOpus { OpusDecoder *one; OpusMSDecoder *ms; };

AudiohostCoreOpus *audiohost_core_opus_create(uint32_t rate, uint32_t channels, int32_t streams, int32_t coupled,
                                              const uint8_t *map, int *err) {
    int e = OPUS_ALLOC_FAIL;
    AudiohostCoreOpus *d = (AudiohostCoreOpus *)calloc(1, sizeof *d);
    if (d) {
        if (streams) d->ms = opus_multistream_decoder_create((opus_int32)rate, (int)channels, streams, coupled, map, &e);
        else d->one = opus_decoder_create((opus_int32)rate, (int)channels, &e);
    }
    if (e != OPUS_OK) { audiohost_core_opus_destroy(d); d = NULL; }
    if (err) *err = e;
    return d;
}
void audiohost_core_opus_destroy(AudiohostCoreOpus *d) {
    if (!d) return;
    if (d->one) opus_decoder_destroy(d->one);
    if (d->ms) opus_multistream_decoder_destroy(d->ms);
    free(d);
}
void audiohost_core_opus_reset(AudiohostCoreOpus *d) {
    if (d->one) opus_decoder_ctl(d->one, OPUS_RESET_STATE);
    else opus_multistream_decoder_ctl(d->ms, OPUS_RESET_STATE);
}
int audiohost_core_opus_packet_samples(const uint8_t *pkt, int32_t len, uint32_t rate) {
    return opus_packet_get_nb_samples(pkt, (opus_int32)len, (opus_int32)rate);
}
int audiohost_core_opus_decode(AudiohostCoreOpus *d, const uint8_t *pkt, int32_t len, int16_t *pcm, int frame_size) {
    return d->one ? opus_decode(d->one, pkt, (opus_int32)len, pcm, frame_size, 0)
                  : opus_multistream_decode(d->ms, pkt, (opus_int32)len, pcm, frame_size, 0);
}
uint32_t audiohost_core_opus_final_range(AudiohostCoreOpus *d) {
    opus_uint32 got = 0;
    if (d->one) opus_decoder_ctl(d->one, OPUS_GET_FINAL_RANGE(&got));
    else opus_multistream_decoder_ctl(d->ms, OPUS_GET_FINAL_RANGE(&got));
    return (uint32_t)got;
}
const char *audiohost_core_opus_strerror(int err) { return opus_strerror(err); }
const char *audiohost_core_opus_version(void) { return opus_get_version_string(); }
