// src/front/front_internal.h: the front end's private state (white-box tests include it). SPDX-License-Identifier: MIT
#ifndef AUDIOHOST_FRONT_INTERNAL_H
#define AUDIOHOST_FRONT_INTERNAL_H
#include "nxglue_envbool.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "audiohost.h"
#include "../core/core_internal.h"

// Objects (IPC level): an audio-host object id names one of these. Kinds:
#define AUDIOHOST_OBJ_AUDREN_U   1   // audren:u
#define AUDIOHOST_OBJ_RENDERER   2   // IAudioRenderer (p = Renderer)
#define AUDIOHOST_OBJ_AUDIO_DEV  3   // IAudioDevice
#define AUDIOHOST_OBJ_AUDOUT_U   4   // audout:u
#define AUDIOHOST_OBJ_AUDIO_OUT  5   // IAudioOut (p = AudioOut)
#define AUDIOHOST_OBJ_HWOPUS     6   // hwopus
#define AUDIOHOST_OBJ_OPUS_DEC   7   // IHardwareOpusDecoder (p = OpusDec, svc/hwopus.c)
#define AUDIOHOST_MAX_OBJECTS 256
typedef struct AudiohostObject { uint32_t id; int kind; void *p; } AudiohostObject;
#define AUDIOHOST_AUD_MAX 8          // renderers and audio outs per instance
#define AUDREN_R_OPERATION_FAILED 0x4F9u    // (2 << 9) | 153
struct Renderer;
struct AudioOut;

struct AudiohostInstance {
    AudiohostHost host;                  // copied at create (the embedder's size, the rest zeroed)
    uint32_t guest_abi;
    char prefix[32];                     // the embedder's settings prefix, "" = none
    AudiohostOut null_out;
    AudiohostOut *sink;                  // the output in use (config.out, or null_out)
    const AudiohostClock *clock;
    uint32_t next_object;
    pthread_mutex_t obj_lock;            // services.c: the object table
    AudiohostObject obj[AUDIOHOST_MAX_OBJECTS];
    atomic_int reverb;                   // audiohost_set(AUDIOHOST_SET_REVERB)
    uint64_t work_buffer;                // GetWorkBufferSize (config profile value, AUDIOHOST_AUDREN_WORK_BUFFER wins)
    pthread_mutex_t lock;                // the two tables
    struct Renderer *ren[AUDIOHOST_AUD_MAX];
    struct AudioOut *out[AUDIOHOST_AUD_MAX];
    int rt;                              // NXGLUE_AUDIO_RT (default 1): the producers ask for real time (rt.c)
    int (*thread_rt)(uint64_t period_ns, int *err);   // audiohost__thread_rt; white-box tests put a fake here
    void (*thread_rt_drop)(void);        // audiohost__thread_rt_drop (the same)
    atomic_int rt_logged;                // the outcomes already logged (bit per AUDIOHOST_RT_*)
};

// A producer's real-time state (rt.c): granted real time, and its ticks in a row that ran a whole period or more.
typedef struct ProducerRt { int on; uint32_t over; } ProducerRt;

// The renderer: the core's graph plus the session around it (events, timer, output stream, lockstep, hash log).
typedef struct Renderer {
    Graph g;                         // the core's graph (DSP state)
    AudiohostInstance *inst;
    uint32_t object;                 // audio-host object id (IAudioRenderer)
    uint32_t mix_buffers, submixes, sinks, perf_frames;
    uint32_t splitters, revision;
    uint32_t voices_open;            // the voice count the guest opened with (before the 1024 clamp)
    uint32_t voice_stride;           // the VoiceInParameter size last seen (0: none yet; logged when it changes)
    int split_logged;                // (the splitter section line, once)
    uint32_t event_id, event_r;      // the host's event (port kernel) and its readable handle
    uint32_t state;  // 0 started, 1 stopped
    pthread_mutex_t lock;
    void *stream;                    // the output's stream (NULL: none: real-time pacing)
    uint32_t timer, target;          // the audren timer; frames to keep queued ahead of the device
    int lockstep, hash_log;
    uint64_t hash, hashed_frames;    // NXGLUE_DEBUG_LOG=audio_hash: FNV-1a 64 of the submitted frames
    float out[8 * 4096];             // (out_ch channels a frame: 2, or 6 / 8 with NXGLUE_AUDIO_SURROUND)
    uint32_t out_ch;
    int named, rt;                   // rt: ask for real time on the first tick (off in lockstep: no deadline)
    ProducerRt prt;
    uint32_t ticks, underruns;       // device queue found empty (after the first frame), per 10 s window
    uint64_t underruns_total, submitted;
} Renderer;

// services.c
uint32_t audiohost__object_new(AudiohostInstance *inst, int kind, void *p);   // 0 = table full
void audiohost__log(AudiohostInstance *inst, int level, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
// A setting by its AUDIOHOST_<X> name: the host's setting hook when it has one, else AUDIOHOST_<X> then <prefix>_<X>
// from the environment; NULL = unset. Every name read must be a row of src/settings/settings.tsv (make settings-check).
const char *audiohost__setting(const AudiohostInstance *inst, const char *name);
int audiohost__track(AudiohostInstance *inst, Renderer *r, struct AudioOut *a);
int audiohost__untrack(AudiohostInstance *inst, void *p);
// session.c (the renderer's frames and timer)
void audiohost__renderer_frame(Renderer *r);
void audiohost__renderer_tick(void *user);
void audiohost__renderer_free(Renderer *r);
void audiohost__renderer_bind(Renderer *r);   // the graph's callbacks (memory, aux insert, log)
// rt.c: the producers' scheduling. audiohost__thread_rt asks for it on the calling thread and answers what it got
// (*err: the refusal's errno); audiohost__thread_rt_drop goes back to the normal policy. audiohost__producer_rt calls
// inst->thread_rt and logs each outcome once; audiohost__producer_rt_tick (after every tick: its busy time) drops real
// time when AUDIOHOST_RT_OVER ticks in a row each ran a whole period or more (a producer that cannot keep up must not
// hold a core: some systems run without real-time throttling).
#define AUDIOHOST_RT_NONE 0   // refused: normal priority
#define AUDIOHOST_RT_NICE 1   // real time refused, nice -10 granted (Linux)
#define AUDIOHOST_RT_FIFO 2   // real time: SCHED_FIFO 1 (Linux), time constraint (macOS)
int audiohost__thread_rt(uint64_t period_ns, int *err);
#define AUDIOHOST_RT_OVER 8
void audiohost__thread_rt_drop(void);
void audiohost__producer_rt(AudiohostInstance *inst, ProducerRt *p, const char *who, uint64_t period_ns);
void audiohost__producer_rt_tick(AudiohostInstance *inst, ProducerRt *p, const char *who, uint64_t busy_ns, uint64_t period_ns);
// svc/audren.c, svc/audren_wire.c, aux_ring.c
int audiohost__audren_request(AudiohostInstance *inst, AudiohostObject *o, const AudiohostReq *req, AudiohostResp *resp);
void audiohost__effect_update(Graph *r, Effect *fx, const uint8_t *e);
// VoiceInParameter sizes: Q14 biquads (to REV14) and float biquads (REV15+); the stride a voices section uses
enum { AUDREN_VOICE_IN = 0x170, AUDREN_VOICE_IN_FBQ = 0x188 };
uint32_t audiohost__voice_stride(uint32_t voices_sz, uint32_t voices);
void audiohost__update_voice(Graph *r, Voice *v, const uint8_t *p, uint8_t *out, uint32_t revision, uint32_t stride);
void audiohost__update_mix(Graph *r, const uint8_t *p, int id);
uint32_t audiohost__update_splitters(Graph *r, const uint8_t *p, const uint8_t *end, uint32_t revision);
void audiohost__aux_process(Graph *r, Effect *fx, Mix *m, uint32_t N);
// svc/audout.c
int audiohost__audout_request(AudiohostInstance *inst, AudiohostObject *o, const AudiohostReq *req, AudiohostResp *resp);
void audiohost__audout_free(struct AudioOut *a);
// svc/hwopus.c
int audiohost__hwopus_request(AudiohostInstance *inst, AudiohostObject *o, const AudiohostReq *req, AudiohostResp *resp);
void audiohost__hwopus_release(AudiohostInstance *inst, AudiohostObject *o);
void audiohost__hwopus_reset(AudiohostInstance *inst);

// ---- small helpers shared by the services
#define LOGI(r, ...) audiohost__log((r)->inst, AUDIOHOST_LOG_INFO, __VA_ARGS__)
#define OUTW(type, off) (*(type *)(resp->data + (off)))
static inline void *GI(AudiohostInstance *inst, uint64_t ga, uint64_t size, int write) {
    return ga ? inst->host.g2h(inst->host.ctx, ga, size, write) : NULL;
}
static inline int flag(const char *v) { return nxglue_env_bool(v, 0); }   // a bool setting: 0/1/on/off/true/false/yes/no; unset = off
static inline long num(const char *v, long dflt) { return v && *v ? strtol(v, NULL, 0) : dflt; }
static inline void event_signal(AudiohostInstance *inst, uint32_t id) {
    if (id && inst->host.event_signal) inst->host.event_signal(inst->host.ctx, id);
}
static inline uint32_t event_new(AudiohostInstance *inst, uint32_t *readable) {
    *readable = 0;
    return inst->host.event_create ? inst->host.event_create(inst->host.ctx, readable) : 0;
}
static inline void resp_size(AudiohostResp *resp, uint32_t n) { if (n > resp->data_size) resp->data_size = n; }
static inline void resp_copy(AudiohostResp *resp, uint32_t h) { if (resp->ncopy < 8) resp->copy_handles[resp->ncopy++] = h; }
static inline void resp_object(AudiohostInstance *inst, AudiohostResp *resp, int kind, void *p) {
    uint32_t id = audiohost__object_new(inst, kind, p);
    if (id && resp->nobjects < 8) resp->objects[resp->nobjects++] = id;
}
// Buffers may be sent as a pair (auto-select): use whichever one is non-empty.
static inline const AudiohostBuf *req_out_buf(const AudiohostReq *q, int i) {
    if (i < q->nb && q->b[i].size) return &q->b[i];
    if (i < q->nc && q->c[i].size) return &q->c[i];
    return i < q->nb ? &q->b[i] : i < q->nc ? &q->c[i] : NULL;
}
static inline const AudiohostBuf *req_in_buf(const AudiohostReq *q, int i) {
    if (i < q->na && q->a[i].size) return &q->a[i];
    if (i < q->nx && q->x[i].size) return &q->x[i];
    return i < q->na ? &q->a[i] : i < q->nx ? &q->x[i] : NULL;
}
#endif
