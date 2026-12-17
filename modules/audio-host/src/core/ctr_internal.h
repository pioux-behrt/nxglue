// src/core/ctr_internal.h: the CTR voice engine and mixer's state (ctr_voice.c, ctr_mix.c; white-box tests include it).
// SPDX-License-Identifier: MIT
//
// Design after zakuro-core's dsp_voices.rs / dsp_mixer.rs (UprisingRecompiled, MIT, (c) 2026 fearkov), re-implemented in
// C: the same arithmetic (f64 rate and fraction, the truncating linear step, f32 gains truncated into i32 mixes, the
// frame fade), plain structs in place of its shared-memory parsing. The polyphase filter is ours (zakuro played it
// as linear).
#ifndef AUDIOHOST_CTR_INTERNAL_H
#define AUDIOHOST_CTR_INTERNAL_H
#include <stdint.h>
#include "core_internal.h"

#define CTR_N AUDIOHOST_CTR_FRAME
#define CTR_TAPS 8                       // the polyphase filter: 8 taps (inputs at -3 .. +4) ...
#define CTR_PHASES 256                   // ... in 256 phases (+1: the last is a whole sample on)
#define CTR_TAIL 3                       // the samples before a buffer's first, for the polyphase taps

typedef struct {
    uint32_t addr, length, play_position;
    uint16_t id;
    uint8_t format, stereo, looping, from_queue, has_adpcm, has_played;
    int16_t adpcm_yn[2];
} CtrBuf;

typedef struct {
    // parameters
    uint8_t enabled, format, stereo, interp;
    uint8_t simple_on, biquad_on;
    uint16_t sync_count;
    double rate;
    float gain[AUDIOHOST_CTR_MIXES][4], ramp_from[AUDIOHOST_CTR_MIXES][4];
    uint8_t ramp[AUDIOHOST_CTR_MIXES];
    int16_t coefs[16];
    int32_t s_b0, s_a1, s_y1[2];                          // the one-pole filter (Q15)
    int32_t b_b[3], b_a[2], b_x[2][2], b_y[2][2];         // the biquad (Q14): [age][channel]
    // the queue and the buffer at hand
    CtrBuf queue[AUDIOHOST_CTR_QUEUE_MAX];
    uint32_t nqueue;
    CtrBuf playing;
    uint8_t has_playing;
    uint32_t remaining, length;
    double fraction;
    // ADPCM: the history, the buffer decoded when it started, and what it was decoded from (a looping buffer that
    // comes around with the same bytes, coefficients and starting history is not decoded again)
    int16_t hist[2];                                      // yn1, yn2
    int16_t *decoded;
    uint32_t ndecoded, decoded_cap;
    uint8_t *src_bytes;
    uint32_t src_len, src_cap, src_count;
    int16_t src_coefs[16], src_start[2], src_end[2];
    uint8_t src_valid;
    int16_t tail[2][CTR_TAIL];                            // [channel][-3, -2, -1]
    // status
    uint16_t current_id, last_id;
    uint8_t buffer_update, ran_out_at_frame_end;
    uint32_t position;
    int16_t frame[CTR_N][2];
} CtrVoice;

typedef struct {
    uint32_t mode;
    Reverb rv;                                            // AUX_REVERB
    Effect dl;                                            // AUX_DELAY (its delay fields)
} CtrAux;

struct AudiohostCtr {
    AudiohostCtrConfig cfg;
    CtrVoice v[AUDIOHOST_CTR_VOICES];
    int32_t mixes[AUDIOHOST_CTR_MIXES][4][CTR_N];         // this frame's, as the voices made them
    int32_t out[AUDIOHOST_CTR_MIXES][4][CTR_N];           // as they reach the master (after AUX)
    float volume[AUDIOHOST_CTR_MIXES];
    uint8_t mono;
    CtrAux aux[2];
    int32_t poly[CTR_PHASES + 1][CTR_TAPS];               // Q15, each phase sums to 32768
};

#define ctr_log audiohost__ctr_log
#define ctr_voice_frame audiohost__ctr_voice_frame
#define ctr_voice_mix audiohost__ctr_voice_mix
#define ctr_voice_default audiohost__ctr_voice_default
#define ctr_poly_init audiohost__ctr_poly_init
#define ctr_poly_tap audiohost__ctr_poly_tap
#define ctr_aux_free audiohost__ctr_aux_free
void ctr_log(const AudiohostCtr *c, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
// ctr_voice.c
void ctr_voice_default(CtrVoice *v);
void ctr_voice_frame(AudiohostCtr *c, CtrVoice *v);       // plays one frame into v->frame
void ctr_voice_mix(CtrVoice *v, int32_t mixes[AUDIOHOST_CTR_MIXES][4][CTR_N]);
// the polyphase table (ctr_voice.c) and its tap formula (the double the table rounds; the tests' float reference)
void ctr_poly_init(int32_t poly[CTR_PHASES + 1][CTR_TAPS]);
double ctr_poly_tap(double t);                             // t = the tap's distance from the output point, in samples
// ctr_mix.c
void ctr_aux_free(CtrAux *a);
#endif
