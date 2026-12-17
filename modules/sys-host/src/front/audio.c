// src/front/audio.c: audren:u, audout:u and hwopus, forwarded to audio-host (modules/audio-host; CONTRACTS 4.2, 4.5).
// SPDX-License-Identifier: MIT
//
// The audio services moved to audio-host (AH2). Calls go one way: sys-host's service dispatch calls
// audio-host's front API (audiohost.h); audio-host never includes or calls sys-host. What is left here:
//   - the forwarder: the three service names open an audio-host root, every audio-host object id is wrapped in a
//     sys-host object (kind SYSHOST_OBJ_AUDIO), so the ids a port sees stay sys-host ids, in the same order as before;
//     requests and responses are copied across (the same layout, pinned below), releases and resets forwarded;
//   - the instance: SyshostConfig.audio (the embedder made it: core/rt's bridge), else an instance made here with an
//     AudiohostHost filled from the port's SyshostHost, on SyshostConfig.audio_out (audio-host's library output; NULL =
//     silent). audio-host reads its own settings (AUDIOHOST_<X>, then <prefix>_<X>; lib-rename F5 deleted the SYSHOST_ twins);
//   - the menu's reverb switch as audiohost_set.
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"

// The request / response / buffer shapes are the framework's: copied with memcpy, so they must match field for field.
#define SAME(A, B, f) _Static_assert(offsetof(A, f) == offsetof(B, f) && sizeof(((A *)0)->f) == sizeof(((B *)0)->f), #A "." #f)
SAME(SyshostReq, AudiohostReq, size); SAME(SyshostReq, AudiohostReq, cmd); SAME(SyshostReq, AudiohostReq, data);
SAME(SyshostReq, AudiohostReq, data_size); SAME(SyshostReq, AudiohostReq, pid); SAME(SyshostReq, AudiohostReq, copy_handles);
SAME(SyshostReq, AudiohostReq, move_handles); SAME(SyshostReq, AudiohostReq, ncopy); SAME(SyshostReq, AudiohostReq, nmove);
SAME(SyshostReq, AudiohostReq, x); SAME(SyshostReq, AudiohostReq, a); SAME(SyshostReq, AudiohostReq, b); SAME(SyshostReq, AudiohostReq, c);
SAME(SyshostReq, AudiohostReq, nx); SAME(SyshostReq, AudiohostReq, nc);
_Static_assert(sizeof(SyshostReq) == sizeof(AudiohostReq), "SyshostReq");
SAME(SyshostResp, AudiohostResp, result); SAME(SyshostResp, AudiohostResp, data); SAME(SyshostResp, AudiohostResp, data_size);
SAME(SyshostResp, AudiohostResp, copy_handles); SAME(SyshostResp, AudiohostResp, move_handles); SAME(SyshostResp, AudiohostResp, ncopy);
SAME(SyshostResp, AudiohostResp, nmove); SAME(SyshostResp, AudiohostResp, objects); SAME(SyshostResp, AudiohostResp, nobjects);
_Static_assert(sizeof(SyshostResp) == sizeof(AudiohostResp), "SyshostResp");
// the port's sink is audio-host's legacy table; the back end's sink and clock are audio-host's output and clock
SAME(SyshostAudioSink, AudiohostOutTable, size); SAME(SyshostAudioSink, AudiohostOutTable, ctx); SAME(SyshostAudioSink, AudiohostOutTable, open);
SAME(SyshostAudioSink, AudiohostOutTable, submit); SAME(SyshostAudioSink, AudiohostOutTable, queued);
SAME(SyshostAudioSink, AudiohostOutTable, period); SAME(SyshostAudioSink, AudiohostOutTable, close);
_Static_assert(sizeof(SyshostAudioSink) == sizeof(AudiohostOutTable), "SyshostAudioSink");
SAME(SyshostBackSink, AudiohostOut, ctx); SAME(SyshostBackSink, AudiohostOut, open); SAME(SyshostBackSink, AudiohostOut, submit);
SAME(SyshostBackSink, AudiohostOut, queued); SAME(SyshostBackSink, AudiohostOut, period); SAME(SyshostBackSink, AudiohostOut, close);
_Static_assert(sizeof(SyshostBackSink) == sizeof(AudiohostOut), "SyshostBackSink");
SAME(SyshostBackClock, AudiohostClock, ctx); SAME(SyshostBackClock, AudiohostClock, monotonic_ns); SAME(SyshostBackClock, AudiohostClock, wall_s);
SAME(SyshostBackClock, AudiohostClock, sleep_until); SAME(SyshostBackClock, AudiohostClock, timer_start); SAME(SyshostBackClock, AudiohostClock, timer_stop);
_Static_assert(sizeof(SyshostBackClock) == sizeof(AudiohostClock), "SyshostBackClock");
_Static_assert(SYSHOST_SINK_NO_QUEUE == AUDIOHOST_OUT_NO_QUEUE && SYSHOST_BACK_SINK_NO_QUEUE == AUDIOHOST_OUT_NO_QUEUE, "no queue");
_Static_assert(SYSHOST_LOG_ERROR == AUDIOHOST_LOG_ERROR && SYSHOST_LOG_DEBUG == AUDIOHOST_LOG_DEBUG, "log levels");

// ---- the AudiohostHost of an instance made here: the port's SyshostHost behind it
static void a_log(void *ctx, int level, const char *msg) {
    SyshostInstance *inst = (SyshostInstance *)ctx;
    if (inst->host.log) inst->host.log(inst->host.ctx, level, msg);
}
static void *a_g2h(void *ctx, uint64_t ga, uint64_t size, int write) {
    SyshostInstance *inst = (SyshostInstance *)ctx;
    return inst->host.g2h(inst->host.ctx, ga, size, write);
}
static void a_os_write(void *ctx, uint64_t ga, uint64_t size) {
    SyshostInstance *inst = (SyshostInstance *)ctx;
    if (inst->host.os_write) inst->host.os_write(inst->host.ctx, ga, size);
}
static uint32_t a_event_create(void *ctx, uint32_t *readable) {
    SyshostInstance *inst = (SyshostInstance *)ctx;
    *readable = 0;
    return inst->host.event_create ? inst->host.event_create(inst->host.ctx, readable) : 0;
}
static void a_event_signal(void *ctx, uint32_t id) {
    SyshostInstance *inst = (SyshostInstance *)ctx;
    if (inst->host.event_signal) inst->host.event_signal(inst->host.ctx, id);
}
static void a_thread_name(void *ctx, const char *name) {
    SyshostInstance *inst = (SyshostInstance *)ctx;
    if (inst->host.thread_name) inst->host.thread_name(inst->host.ctx, name);
}
int syshost__audio_init(SyshostInstance *inst, const SyshostConfig *cfg) {
    AudiohostInstance *given = SYSHOST_HAS(cfg, SyshostConfig, audio) ? cfg->audio : NULL;
    if (given) { inst->audio.inst = given; return SYSHOST_OK; }
    AudiohostHost *h = &inst->audio.host;
    memset(h, 0, sizeof *h);
    h->size = sizeof *h, h->abi = NXGLUE_ABI, h->ctx = inst;
    h->log = a_log, h->g2h = a_g2h, h->os_write = a_os_write, h->event_create = a_event_create;
    h->event_signal = a_event_signal, h->thread_name = a_thread_name;   // (no setting hook: audio-host reads AUDIOHOST_<X>, then <prefix>_<X>)
    AudiohostOut *out = SYSHOST_HAS(cfg, SyshostConfig, audio_out) ? cfg->audio_out : NULL;   // (NULL: silent)
    AudiohostConfig ac;
    memset(&ac, 0, sizeof ac);
    ac.size = sizeof ac, ac.abi = NXGLUE_ABI, ac.host = h, ac.guest_abi = cfg->guest_abi;
    ac.settings_prefix = inst->prefix[0] ? inst->prefix : NULL;
    ac.out = out;
    ac.clock = (const AudiohostClock *)inst->back.clock;   // (the same timer threads as before the move)
    ac.work_buffer = 0;   // (audio-host's default; AUDIOHOST_AUDREN_WORK_BUFFER / <prefix>_AUDREN_WORK_BUFFER win)
    if (audiohost_create(&ac, &inst->audio.inst) != AUDIOHOST_OK) {
        syshost__log(inst, SYSHOST_LOG_ERROR, "[syshost] audio-host: create failed (audio services off)");
        return SYSHOST_E_NO_MEMORY;
    }
    inst->audio.owned = 1;
    return SYSHOST_OK;
}

void syshost__audio_test_set_back(SyshostInstance *inst) {   // (the test seam: the swapped sink and clock reach audio-host)
    if (inst->audio.owned)
        audiohost_test_set_out(inst->audio.inst, (AudiohostOut *)inst->back.sink, (const AudiohostClock *)inst->back.clock);
}

uint32_t syshost__audio_open(SyshostInstance *inst, const char *name) {
    if (!inst->audio.inst) return 0;
    uint32_t id = audiohost_service_open(inst->audio.inst, name);
    if (!id) return 0;
    uint32_t mine = syshost__object_new(inst, SYSHOST_OBJ_AUDIO, (void *)(uintptr_t)id);
    if (!mine) audiohost_object_release(inst->audio.inst, id);
    return mine;
}

int syshost__audio_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *req, SyshostResp *resp) {
    AudiohostReq q;
    AudiohostResp r;
    memcpy(&q, req, sizeof q);
    q.size = sizeof q;
    memcpy(&r, resp, sizeof r);
    r.size = sizeof r;
    int rc = audiohost_object_request(inst->audio.inst, (uint32_t)(uintptr_t)o->p, &q, &r);
    if (rc == AUDIOHOST_E_NOT_FOUND) return SYSHOST_E_NOT_FOUND;
    if (rc != AUDIOHOST_OK) return SYSHOST_E_INVALID;
    uint32_t size = resp->size;
    memcpy(resp, &r, sizeof r);
    resp->size = size;
    resp->nobjects = 0;
    for (int i = 0; i < r.nobjects && i < 8; i++) {   // (each new audio-host object becomes a sys-host object)
        uint32_t mine = syshost__object_new(inst, SYSHOST_OBJ_AUDIO, (void *)(uintptr_t)r.objects[i]);
        if (mine) resp->objects[resp->nobjects++] = mine;
        else audiohost_object_release(inst->audio.inst, r.objects[i]);
    }
    return SYSHOST_OK;
}

void syshost__audio_release(SyshostInstance *inst, SyshostObject *o) {
    if (inst->audio.inst) audiohost_object_release(inst->audio.inst, (uint32_t)(uintptr_t)o->p);
}

// Reset and destroy: audio-host stops every renderer, audio out and decoder (before the guest memory goes: they read
// it) and empties its table; the wrapping sys-host objects leave sys-host's table (a later release is a no-op).
void syshost__audio_reset(SyshostInstance *inst) {
    if (inst->audio.inst) audiohost_reset(inst->audio.inst);
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; i < SYSHOST_MAX_OBJECTS; i++)
        if (inst->obj[i].kind == SYSHOST_OBJ_AUDIO) memset(&inst->obj[i], 0, sizeof inst->obj[i]);
    pthread_mutex_unlock(&inst->obj_lock);
}
void syshost__audio_destroy(SyshostInstance *inst) {
    syshost__audio_reset(inst);
    if (inst->audio.owned) audiohost_destroy(inst->audio.inst);
    inst->audio.inst = NULL, inst->audio.owned = 0;
}

void syshost__audio_reverb(SyshostInstance *inst, int on) {
    if (inst->audio.inst) audiohost_set(inst->audio.inst, AUDIOHOST_SET_REVERB, on);
}
