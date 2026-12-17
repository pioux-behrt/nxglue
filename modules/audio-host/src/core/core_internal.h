// src/core/core_internal.h: the mixer graph and its kernels, as the front end drives them (white-box tests include it).
// SPDX-License-Identifier: MIT
//
// SEAM RULE (make seam-check): src/core compiles with only src/core and include/ on its include path, uses no threads,
// no device, and contains none of the words of tools/deny-words-core.txt. Memory the graph reads (wave data, codec
// contexts, aux rings) comes through resolve(), set by the caller; the core never learns where it lives.
//
// Moved from the service library's renderer (AH2, a pure move: same arithmetic in the same order; the mixer is modelled
// on Ryujinx's AudioRenderer, MIT: VoiceState / DataSourceHelper / ReverbState / DelayCommand). The kernels keep their
// short names in the source; the macros below give their symbols the module prefix.
#ifndef AUDIOHOST_CORE_INTERNAL_H
#define AUDIOHOST_CORE_INTERNAL_H

// ---- the libopus build string (src/core/codec_opus.c): "libopus 1.5.2-fixed"; for tests and logs
const char *audiohost_core_opus_version(void);
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "audiohost_core.h"

#define WB_COUNT 4
#define MIXBUF_MAX 24
#define AUDIOHOST_BLOCK_MAX 4096u   // samples per block the render buffers hold
#define HIST 4

typedef struct {
    uint64_t addr, size, ctx;
    uint32_t start, end, loop_start, loop_end;
    int32_t loop_count;
    uint8_t loop, eos, sent;  // sent = handed to the renderer
} WaveBuf;

typedef struct {  // per channel resource state
    uint8_t valid[WB_COUNT];
    uint32_t wb_index, consumed;
    uint64_t played;
    int32_t offset, loop_count;
    float fraction;
    int16_t hist[HIST];
    int16_t pred_scale, h0, h1;
    float bq[2][2];  // biquad filter state per voice filter
} ChanState;

typedef struct {
    float mix[MIXBUF_MAX], prev[MIXBUF_MAX];
    uint8_t used;
} ChanRes;

typedef struct {
    uint8_t in_use, is_new, play_state;  // play_state: 0 started, 1 stopped, 2 stopping, 3 paused
    uint8_t fmt, chans, drop;
    uint32_t rate, wb_count, flush;
    float pitch, volume, prev_volume;
    int32_t mix_id;
    uint32_t splitter_id;
    uint32_t chan_ids[6];
    uint64_t ds_addr;
    uint16_t behaviour;
    uint8_t bq_on[2], bq_reset[2];
    float bq[2][5];  // a0 a1 a2 b1 b2
    WaveBuf wb[WB_COUNT];
} Voice;

typedef struct {
    uint8_t used;
    float volume;
    uint32_t bufs;
    int32_t dest;
    uint32_t dest_splitter;
    float vol[MIXBUF_MAX * MIXBUF_MAX];
    float *buf;  // bufs * sample_count
} Mix;

// ---- splitters (modelled on Ryujinx's SplitterContext / SplitterState / SplitterDestination, MIT). A voice or a sub mix
// whose mix id is unused (AUDIOHOST_MIX_UNUSED) and whose splitter id names a splitter plays into each of that splitter's
// destinations: a voice's channel c goes to destinations c, c + channels, c + 2 * channels ... (with ramped per-buffer
// volumes, like a channel resource); a sub mix's k-th destination takes its buffer k % buffers (no ramp).
#define AUDIOHOST_MIX_UNUSED 0x7FFFFFFF
#define AUDIOHOST_SPLITTER_NONE 0xFFFFFFFFu
typedef struct {
    int32_t mix_id;               // the destination mix (AUDIOHOST_MIX_UNUSED: none)
    int32_t next;                 // the next destination of its splitter's list, -1 = the end
    uint8_t used, need_update;    // need_update: played this block, so its volumes become the previous ones
    uint8_t bq_on;                // (the newer layout's destination biquads: parsed, not applied)
    float vol[MIXBUF_MAX], prev[MIXBUF_MAX];
} SplitDest;
typedef struct { int32_t head; uint32_t sample_rate, count; } Splitter;

// ---- delay lines and the reverb (port of Ryujinx ReverbState / Command)
typedef struct { float *buf; uint32_t sr, cur, last, count, max; } DelayLine;
typedef struct { DelayLine dl; float rate; } DecayDelay;

typedef struct {
    uint8_t input[6], output[6];
    uint16_t ch_max, ch;
    int32_t sample_rate, early_mode, early_gain, pre_delay, late_mode, late_gain, decay_time, hf_decay_ratio,
        coloration, reverb_gain, out_gain, dry_gain;
} ReverbParam;

typedef struct {
    int ready;
    uint8_t raw[0x44];  // last parameter bytes seen
    ReverbParam p;
    DelayLine fdn[4], pre, fc;
    DecayDelay decay[4];
    uint32_t early_time[10], pre_time;
    float early_gain[10], hf_direct[4], hf_prev[4], prev_fb[4];
} Reverb;

typedef struct Effect {
    uint8_t type, enabled;
    int32_t mix_id;
    uint32_t order;
    Reverb rv;
    // Aux (type 2): the mix's channels go out through a send ring and come back from a return ring; the insert
    // callback of the graph (Graph.aux) does the ring layout.
    uint8_t aux_in[24], aux_out[24];
    uint32_t aux_ch, aux_count;
    uint64_t aux_send, aux_ret;
    // Delay (type 3, Ryujinx DelayCommand / DelayState): the parameter bytes, then the host's delay lines and gains.
    uint8_t dl_raw[0x34], dl_in[6], dl_out[6];
    int dl_ch;
    bool dl_ready;
    DelayLine dl[6];
    float dl_z[6];  // the low pass filters' last outputs
    float dl_in_gain, dl_fb, dl_fb_raw, dl_base, dl_cross, dl_out_gain, dl_dry, dl_lp_fb, dl_lp_base;
} Effect;

// The graph: voices -> channel resources -> mixes (with effect chains) -> the device sink -> stereo.
typedef struct Graph Graph;
struct Graph {
    uint32_t sample_rate, sample_count, voices, effects;
    uint64_t elapsed_frames;
    Voice *voice;
    ChanRes *chres;
    ChanState *chst;
    Mix *mix;
    uint32_t nmix;
    uint8_t sink_used, sink_inputs, sink_input[6];
    Effect *fx;
    uint32_t nsplit, nsdest;         // splitters and splitter destinations (0 = none)
    Splitter *split;
    SplitDest *sdest;
    int log, no_aux, no_delay, solo;
    int reverb_on;                   // the live reverb switch (copied in before each block)
    int out_ch;                      // render_frame's output channels: 6 (5.1) / 8 (7.1) (NXGLUE_AUDIO_SURROUND), else stereo
    uint32_t reverb_toggle;
    double aux_si, aux_so;           // (the log setting: aux levels sent / returned)
    uint32_t aux_n;
    // the caller's memory: NULL = not mapped
    void *(*resolve)(void *user, uint64_t addr, uint64_t size, int write);
    void *user;
    // the aux insert (type 2 effects): the caller's ring layout
    void (*aux)(Graph *r, Effect *fx, Mix *m, uint32_t n);
    void (*logf)(void *user, const char *msg);
};

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline void *G(const Graph *r, uint64_t ga, uint64_t size, int write) {
    if (!ga) return NULL;
    return r->resolve(r->user, ga, size, write);
}
void audiohost__core_log(const Graph *r, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;
#define LOGR(r, ...) audiohost__core_log((r), __VA_ARGS__)

#define decode_voice audiohost__core_decode_voice
#define voice_prepare audiohost__core_voice_prepare
#define adpcm_next audiohost__core_adpcm_next
#define find_mix audiohost__core_find_mix
#define dl_set audiohost__core_dl_set
#define dl_init audiohost__core_dl_init
#define dl_read audiohost__core_dl_read
#define dl_update audiohost__core_dl_update
#define dl_tap audiohost__core_dl_tap
#define dl_tap_unsafe audiohost__core_dl_tap_unsafe
#define dd_update audiohost__core_dd_update
#define reverb_update audiohost__core_reverb_update
#define reverb_init audiohost__core_reverb_init
#define reverb_process audiohost__core_reverb_process
#define delay_gains audiohost__core_delay_gains
#define delay_process audiohost__core_delay_process
#define apply_effects audiohost__core_apply_effects
#define render_frame audiohost__core_render_frame
#define graph_alloc audiohost__core_graph_alloc
#define graph_free audiohost__core_graph_free

// voice.c
int16_t adpcm_next(const uint8_t *data, uint64_t size, uint32_t s, const int16_t *coefs, ChanState *cs);
int decode_voice(Graph *r, Voice *v, int ch, ChanState *cs, int16_t *out, int need);
int voice_prepare(Graph *r, Voice *v);
// fx_delay.c
void dl_set(DelayLine *d, float ms);
void dl_init(DelayLine *d, uint32_t sr, float ms_max);
float dl_read(DelayLine *d);
float dl_update(DelayLine *d, float v);
float dl_tap_unsafe(DelayLine *d, uint32_t idx, int off);
float dl_tap(DelayLine *d, uint32_t idx);
float dd_update(DecayDelay *d, float v);
void delay_gains(Effect *fx);
void delay_process(Graph *r, Effect *fx, Mix *m, uint32_t N);
// fx_reverb.c
void reverb_update(Reverb *rv);
void reverb_init(Reverb *rv);
void reverb_process(Reverb *rv, float *const *in, float *const *out, uint32_t n);
// mix.c
Mix *find_mix(Graph *r, int32_t id);
void apply_effects(Graph *r, int32_t mix_id, Mix *m);
// graph.c: the splitter a voice / sub mix routes through (NULL: none, or out of range)
#define split_get audiohost__core_split_get
Splitter *split_get(Graph *r, uint32_t id);
// render.c: one block of r->sample_count frames (at most AUDIOHOST_BLOCK_MAX) into interleaved stereo
void render_frame(Graph *r, float *stereo);   // (interleaved; r->out_ch channels a frame: 2, 6 or 8)
// graph.c: the tables for the limits in r (voices, nmix, effects, nsplit / nsdest), zeroed; 0 = ok. graph_free frees every buffer.
int graph_alloc(Graph *r);
void graph_free(Graph *r);
#endif
