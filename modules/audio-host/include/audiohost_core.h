// audio-host core: the mixer graph, DSP kernels, effects and codecs (CONTRACTS.md section 2). SPDX-License-Identifier: MIT
//
// No console words, no threads, no device: the core renders blocks of float frames from a graph a caller fills. AH2
// moved the kernels here unchanged; the graph is still driven through the front end's internal header
// (src/core/core_internal.h). The stable graph API of design section 3.1 (objects by index, update transactions, the
// pacer object) lands with AH4 and raises AUDIOHOST_CORE_ABI then.
#ifndef AUDIOHOST_CORE_H
#define AUDIOHOST_CORE_H
#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#  define AUDIOHOST_CORE_API
#else
#  define AUDIOHOST_CORE_API __attribute__((visibility("default")))
#endif
#ifdef __cplusplus
extern "C" {
#endif

#include "nxglue_abi.h"   // the library version, NXGLUE_ABI (S2L F2: the core has no version of its own)

// ---- Opus decoding (libopus, vendored, symbols hidden). rate 8000 / 12000 / 16000 / 24000 / 48000.
typedef struct AudiohostCoreOpus AudiohostCoreOpus;
#define AUDIOHOST_CORE_OPUS_OK 0
#define AUDIOHOST_CORE_OPUS_BAD_ARG -1          // (the libopus codes, unchanged)
#define AUDIOHOST_CORE_OPUS_BUFFER_TOO_SMALL -2
#define AUDIOHOST_CORE_OPUS_INVALID_PACKET -4
#define AUDIOHOST_CORE_OPUS_ALLOC_FAIL -7
// streams 0 = a mono / stereo decoder (coupled and map unused); else a multistream decoder. *err = a code above.
AUDIOHOST_CORE_API AudiohostCoreOpus *audiohost_core_opus_create(uint32_t rate, uint32_t channels, int32_t streams,
                                                                 int32_t coupled, const uint8_t *map, int *err);
AUDIOHOST_CORE_API void audiohost_core_opus_destroy(AudiohostCoreOpus *d);
AUDIOHOST_CORE_API void audiohost_core_opus_reset(AudiohostCoreOpus *d);
// samples per channel of a packet at the rate (< 0 = a code above)
AUDIOHOST_CORE_API int audiohost_core_opus_packet_samples(const uint8_t *pkt, int32_t len, uint32_t rate);
// decodes one packet to s16 interleaved; returns samples per channel or a code above
AUDIOHOST_CORE_API int audiohost_core_opus_decode(AudiohostCoreOpus *d, const uint8_t *pkt, int32_t len, int16_t *pcm, int frame_size);
AUDIOHOST_CORE_API uint32_t audiohost_core_opus_final_range(AudiohostCoreOpus *d);
AUDIOHOST_CORE_API const char *audiohost_core_opus_strerror(int err);

// ---- the CTR voice engine and mixer (AUDIOHOST_CORE_ABI 2; CONTRACTS section 4.1). 24 voices play PCM8, PCM16 or
// DSP-ADPCM buffers, mono or stereo, from a queue (lowest id first, looping, ADPCM context reload) at a rate multiplier
// with no / linear / polyphase interpolation, through an optional one-pole and biquad filter, into 3 intermediate mixes
// of 4 channels (0, 2 left; 1, 3 right). Mix 0 goes to the master; mixes 1 and 2 are the AUX A / B buses (straight
// through, a caller's hook, or the core's reverb / delay) and come back at their return volumes. One call renders one
// frame: AUDIOHOST_CTR_FRAME stereo samples at AUDIOHOST_CTR_RATE Hz (open the AudiohostOut stream at that rate, 2
// channels: the output resamples to the device). Plain structs only: a caller's front decodes its own wire layout.
// One instance is used from one thread at a time.
#define AUDIOHOST_CTR_VOICES 24
#define AUDIOHOST_CTR_FRAME 160          // samples a frame (about 4.89 ms)
#define AUDIOHOST_CTR_RATE 32728         // Hz, the master rate
#define AUDIOHOST_CTR_MIXES 3
#define AUDIOHOST_CTR_QUEUE_MAX 32       // buffers a voice holds waiting
#define AUDIOHOST_CTR_PCM8 0
#define AUDIOHOST_CTR_PCM16 1
#define AUDIOHOST_CTR_ADPCM 2
#define AUDIOHOST_CTR_INTERP_POLYPHASE 0
#define AUDIOHOST_CTR_INTERP_LINEAR 1
#define AUDIOHOST_CTR_INTERP_NONE 2
#define AUDIOHOST_CTR_AUX_OFF 0          // the bus mix goes on to the master unchanged
#define AUDIOHOST_CTR_AUX_HOOK 1         // the caller's aux hook processes it (no hook: unchanged)
#define AUDIOHOST_CTR_AUX_REVERB 2       // the core's reverb (4 channels)
#define AUDIOHOST_CTR_AUX_DELAY 3        // the core's delay (4 channels)
typedef struct AudiohostCtr AudiohostCtr;

typedef struct AudiohostCtrConfig {
    uint32_t size;                       // sizeof(AudiohostCtrConfig); fields past it read as 0
    // sample memory: len bytes at addr, or NULL when not all of them are readable. Required.
    const uint8_t *(*mem)(void *user, uint32_t addr, uint32_t len);
    void *user;
    // the AUX_HOOK buses: send = the bus mix of this frame, ret = what goes on to the master (both 4 channels of
    // AUDIOHOST_CTR_FRAME samples, channel after channel). ret starts as a copy of send. Optional.
    void (*aux)(void *user, uint32_t bus, const int32_t *send, int32_t *ret);
    void (*log)(void *user, const char *msg);   // optional
} AudiohostCtrConfig;

typedef struct AudiohostCtrBuffer {
    uint32_t addr;                       // read with its low 2 bits clear
    uint32_t length;                     // samples (a sample = both channels of a stereo buffer)
    uint32_t play_position;              // where its first pass starts (clamped to length)
    uint16_t id;                         // the queue plays the lowest id waiting first
    uint8_t looping;                     // stays queued after it starts: plays again until a lower id or a clear
    uint8_t from_queue;                  // 1 = a queued buffer (its start sets the status' buffer_update), 0 = embedded
    uint8_t has_adpcm;                   // 1 = the ADPCM history starts from adpcm_yn when the buffer starts
    uint8_t pad_;
    int16_t adpcm_yn[2];                 // yn1, yn2
} AudiohostCtrBuffer;

typedef struct AudiohostCtrStatus {
    uint8_t enabled;                     // the voice switches itself off when its queue runs out
    uint8_t buffer_update;               // a queued buffer started, or the voice ran out (reading clears it)
    uint16_t sync_count;
    uint32_t position;                   // samples into its buffer at the start of the frame
    uint16_t current_buffer_id;          // 0 = none
    uint16_t last_buffer_id;             // set when the voice ran out
} AudiohostCtrStatus;

typedef struct AudiohostCtrAux {
    uint32_t size;                       // sizeof(AudiohostCtrAux); fields past it read as 0
    uint32_t mode;                       // AUDIOHOST_CTR_AUX_*
    // REVERB (the core's reverb, CONTRACTS 4.1): early / late mode 0-4; gains linear; times in ms / s
    uint32_t early_mode, late_mode;
    float early_gain, late_gain, pre_delay_ms, decay_time_s, hf_decay_ratio, coloration, reverb_gain, out_gain, dry_gain;
    // DELAY (the core's delay): delay_ms of at most delay_max_ms (<= 10000); gains linear; spread and lowpass 0..1
    float delay_ms, delay_max_ms, in_gain, feedback, delay_out_gain, delay_dry_gain, spread, lowpass;
} AudiohostCtrAux;

// 0 = ok, -1 = a bad argument (no config, no mem callback), -2 = out of memory
AUDIOHOST_CORE_API int audiohost_ctr_create(const AudiohostCtrConfig *cfg, AudiohostCtr **out);
AUDIOHOST_CORE_API void audiohost_ctr_destroy(AudiohostCtr *c);
// Voice parameters (v < AUDIOHOST_CTR_VOICES; others are ignored). A front applies one frame's changes in this order:
// reset, clear_queue, enable, sync, rate, interp, adpcm_coefs, gain, filters / simple / biquad, format, extend, queue.
AUDIOHOST_CORE_API void audiohost_ctr_voice_reset(AudiohostCtr *c, uint32_t v);        // every field to its default
AUDIOHOST_CORE_API void audiohost_ctr_voice_clear_queue(AudiohostCtr *c, uint32_t v);  // drops the waiting buffers
AUDIOHOST_CORE_API void audiohost_ctr_voice_enable(AudiohostCtr *c, uint32_t v, int on);
AUDIOHOST_CORE_API void audiohost_ctr_voice_sync(AudiohostCtr *c, uint32_t v, uint16_t sync_count);
AUDIOHOST_CORE_API void audiohost_ctr_voice_rate(AudiohostCtr *c, uint32_t v, float rate);  // <= 0 / not finite = 1
AUDIOHOST_CORE_API void audiohost_ctr_voice_interp(AudiohostCtr *c, uint32_t v, uint32_t mode);
AUDIOHOST_CORE_API void audiohost_ctr_voice_adpcm_coefs(AudiohostCtr *c, uint32_t v, const int16_t coefs[16]);
// the voice's gains into one mix (4 channels; not finite = 0); a change fades from the old gains over the next frame
AUDIOHOST_CORE_API void audiohost_ctr_voice_gain(AudiohostCtr *c, uint32_t v, uint32_t mix, const float gain[4]);
// bit 0 = the one-pole filter, bit 1 = the biquad; a filter switched off forgets its state and coefficients
AUDIOHOST_CORE_API void audiohost_ctr_voice_filters(AudiohostCtr *c, uint32_t v, uint32_t enabled);
// y = (b0 x + a1 y1) >> 15 (switches the filter on)
AUDIOHOST_CORE_API void audiohost_ctr_voice_simple(AudiohostCtr *c, uint32_t v, int16_t b0, int16_t a1);
// y = (b0 x + b1 x1 + b2 x2 + a1 y1 + a2 y2) >> 14, the feedback already negated (switches the filter on)
AUDIOHOST_CORE_API void audiohost_ctr_voice_biquad(AudiohostCtr *c, uint32_t v, const int16_t b[3], const int16_t a[2]);
// the format (AUDIOHOST_CTR_PCM8 / PCM16 / ADPCM) and channels of the buffers queued from now on
AUDIOHOST_CORE_API void audiohost_ctr_voice_format(AudiohostCtr *c, uint32_t v, uint32_t format, int stereo);
// the buffer at hand grows or shrinks (never below what it played)
AUDIOHOST_CORE_API void audiohost_ctr_voice_extend(AudiohostCtr *c, uint32_t v, uint32_t length);
// queues a buffer in the voice's current format; 0 = ok, -1 = the queue is full or a bad voice
AUDIOHOST_CORE_API int audiohost_ctr_voice_queue(AudiohostCtr *c, uint32_t v, const AudiohostCtrBuffer *b);
// the voice's status after the last frame (clears buffer_update)
AUDIOHOST_CORE_API void audiohost_ctr_voice_status(AudiohostCtr *c, uint32_t v, AudiohostCtrStatus *st);
// Mixer: mix 0 = the master volume, 1 / 2 = the AUX A / B return volumes (default 0; not finite = 0)
AUDIOHOST_CORE_API void audiohost_ctr_mix_volume(AudiohostCtr *c, uint32_t mix, float volume);
// mono output: (sum of the 4 channels) / 2 on both sides; default stereo (left = 0 + 2, right = 1 + 3)
AUDIOHOST_CORE_API void audiohost_ctr_mix_mono(AudiohostCtr *c, int mono);
// bus 0 = AUX A (mix 1), 1 = AUX B (mix 2); 0 = ok, -1 = bad bus / mode / parameters (the bus is then OFF)
AUDIOHOST_CORE_API int audiohost_ctr_aux(AudiohostCtr *c, uint32_t bus, const AudiohostCtrAux *aux);
// One frame: every enabled voice plays, the mixes come down to stereo. s16 and / or f32 (NULL = not wanted) get
// AUDIOHOST_CTR_FRAME interleaved stereo samples (f32 = s16 / 32768).
AUDIOHOST_CORE_API void audiohost_ctr_frame(AudiohostCtr *c, int16_t *s16, float *f32);
// mix m (0-2), channel ch (0-3) of the last frame as it reached the master (after its AUX processing):
// AUDIOHOST_CTR_FRAME samples; NULL for a bad index
AUDIOHOST_CORE_API const int32_t *audiohost_ctr_mix_samples(const AudiohostCtr *c, uint32_t mix, uint32_t ch);

#ifdef __cplusplus
}
#endif
#endif
