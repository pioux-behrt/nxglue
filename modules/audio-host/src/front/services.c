// src/front/services.c: the instance, the service table and the object table (IPC level). SPDX-License-Identifier: MIT
//
// Services: audren:u and audout:u (svc/audren.c, svc/audout.c), hwopus (svc/hwopus.c). An object id names one object
// of the table (a service root or a sub-object such as IAudioRenderer); ids are never reused within an instance. The
// embedder wraps each id in its own object and releases it when the guest closes it.
#define _POSIX_C_SOURCE 200809L
#include <stdarg.h>
#include <stdio.h>
#include "front_internal.h"
#include "nxglue_debug.h"

#ifndef AUDIOHOST_GIT_REV
#define AUDIOHOST_GIT_REV "unknown"
#endif
#define S_(x) #x
#define S(x) S_(x)
const char *audiohost_version_string(void) {
    return "audio-host " S(AUDIOHOST_VERSION_MAJOR) "." S(AUDIOHOST_VERSION_MINOR) "." S(AUDIOHOST_VERSION_PATCH) " abi " S(NXGLUE_ABI)
           " (" AUDIOHOST_GIT_REV ")";
}

// The build id as an ELF note: core/rt names it in the run-ident line, read from the running process.
#if defined(__ELF__)
#include <stdint.h>
#define AUDIOHOST__ID_NOTE "audio-host=" S(AUDIOHOST_VERSION_MAJOR) "." S(AUDIOHOST_VERSION_MINOR) "." S(AUDIOHOST_VERSION_PATCH) "+g" AUDIOHOST_GIT_REV
__attribute__((section(".note.nxglue"), used, aligned(4))) static const struct {
    uint32_t namesz, descsz, type; char name[8]; char desc[(sizeof AUDIOHOST__ID_NOTE + 3) & ~3u];
} audiohost__id_note = {7, sizeof AUDIOHOST__ID_NOTE, 1, "nxglue", AUDIOHOST__ID_NOTE};
#endif

void audiohost__log(AudiohostInstance *inst, int level, const char *fmt, ...) {
    if (!inst || !inst->host.log) return;
    char msg[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    inst->host.log(inst->host.ctx, level, msg);
}

const char *audiohost__setting(const AudiohostInstance *inst, const char *name) {
    if (nxglue_debug_is_key(name)) { const char *hv = inst && inst->host.setting ? inst->host.setting(inst->host.ctx, name) : NULL; return hv ? hv : nxglue_debug_key(name); }   // (developer lists; a test host may answer)
    if (inst && inst->host.setting) return inst->host.setting(inst->host.ctx, name);
    const char *v = getenv(name);
    if (v) return v;
    if (!inst || !inst->prefix[0] || strncmp(name, "AUDIOHOST_", 10) != 0) return NULL;
    char alias[128];
    snprintf(alias, sizeof alias, "%s_%s", inst->prefix, name + 10);
    return getenv(alias);
}

#define AUDIOHOST_HOST_V1_SIZE (offsetof(AudiohostHost, setting) + sizeof(void *))
#define AUDIOHOST_CONFIG_V1_SIZE (offsetof(AudiohostConfig, work_buffer) + sizeof(uint64_t))

int audiohost_create(const AudiohostConfig *cfg, AudiohostInstance **out) {
    if (out) *out = NULL;
    if (!cfg || !out || cfg->size < AUDIOHOST_CONFIG_V1_SIZE) return AUDIOHOST_E_INVALID;
    if (!NXGLUE_ABI_OK(cfg->abi)) return AUDIOHOST_E_ABI;   // (the one library version, S2L F2)
    const AudiohostHost *h = cfg->host;
    if (!h || h->size < AUDIOHOST_HOST_V1_SIZE) return AUDIOHOST_E_INVALID;
    if (!NXGLUE_ABI_OK(h->abi)) return AUDIOHOST_E_ABI;
    if (!h->g2h || cfg->flags || cfg->guest_abi > 1) return AUDIOHOST_E_INVALID;
    AudiohostInstance *inst = (AudiohostInstance *)calloc(1, sizeof *inst);
    if (!inst) return AUDIOHOST_E_NO_MEMORY;
    memcpy(&inst->host, h, h->size < sizeof inst->host ? h->size : sizeof inst->host);
    inst->guest_abi = cfg->guest_abi;
    if (cfg->settings_prefix) snprintf(inst->prefix, sizeof inst->prefix, "%s", cfg->settings_prefix);
    audiohost_out_null(&inst->null_out);
    inst->sink = cfg->out ? cfg->out : &inst->null_out;
    inst->clock = cfg->clock ? cfg->clock : audiohost_out_clock_posix();
    inst->next_object = 1;
    pthread_mutex_init(&inst->obj_lock, NULL);
    pthread_mutex_init(&inst->lock, NULL);
    atomic_store(&inst->reverb, 1);
    uint64_t wb = cfg->work_buffer;
    inst->work_buffer = (uint64_t)num(audiohost__setting(inst, "AUDIOHOST_AUDREN_WORK_BUFFER"), (long)(wb ? wb : 0x200000));
    inst->rt = (int)num(audiohost__setting(inst, "NXGLUE_AUDIO_RT"), 1) != 0;   // (default on; "0" = off)
    inst->thread_rt = audiohost__thread_rt, inst->thread_rt_drop = audiohost__thread_rt_drop;
    *out = inst;
    return AUDIOHOST_OK;
}

void audiohost_test_set_out(AudiohostInstance *inst, AudiohostOut *out, const AudiohostClock *clock) {
    if (!inst) return;
    inst->sink = out ? out : &inst->null_out;
    inst->clock = clock ? clock : audiohost_out_clock_posix();
}

int audiohost_set(AudiohostInstance *inst, uint32_t what, int64_t value) {
    if (!inst) return AUDIOHOST_E_INVALID;
    if (what != AUDIOHOST_SET_REVERB) return AUDIOHOST_E_INVALID;
    atomic_store(&inst->reverb, value != 0);
    return AUDIOHOST_OK;
}

int audiohost_get(AudiohostInstance *inst, uint32_t what, int64_t *value) {
    if (!inst || !value || what != AUDIOHOST_SET_REVERB) return AUDIOHOST_E_INVALID;
    *value = atomic_load(&inst->reverb);
    return AUDIOHOST_OK;
}

uint32_t audiohost__object_new(AudiohostInstance *inst, int kind, void *p) {
    uint32_t id = 0;
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; i < AUDIOHOST_MAX_OBJECTS; i++)
        if (!inst->obj[i].id) {
            id = inst->next_object++;
            inst->obj[i].id = id, inst->obj[i].kind = kind, inst->obj[i].p = p;
            break;
        }
    pthread_mutex_unlock(&inst->obj_lock);
    if (!id) audiohost__log(inst, AUDIOHOST_LOG_ERROR, "[audiohost] object table full (%d)", AUDIOHOST_MAX_OBJECTS);
    return id;
}

// a copy of the entry (the table may change while a request runs; the object itself lives until released)
static int object_get(AudiohostInstance *inst, uint32_t id, AudiohostObject *out) {
    int found = 0;
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; id && i < AUDIOHOST_MAX_OBJECTS; i++)
        if (inst->obj[i].id == id) { *out = inst->obj[i]; found = 1; break; }
    pthread_mutex_unlock(&inst->obj_lock);
    return found;
}

int audiohost__track(AudiohostInstance *inst, Renderer *r, struct AudioOut *a) {
    int ok = 0;
    pthread_mutex_lock(&inst->lock);
    for (int i = 0; i < AUDIOHOST_AUD_MAX && !ok; i++) {
        if (r && !inst->ren[i]) inst->ren[i] = r, ok = 1;
        if (a && !inst->out[i]) inst->out[i] = a, ok = 1;
    }
    pthread_mutex_unlock(&inst->lock);
    return ok;
}
int audiohost__untrack(AudiohostInstance *inst, void *p) {
    int mine = 0;
    pthread_mutex_lock(&inst->lock);
    for (int i = 0; i < AUDIOHOST_AUD_MAX; i++) {
        if (inst->ren[i] == p) inst->ren[i] = NULL, mine = 1;
        if ((void *)inst->out[i] == p) inst->out[i] = NULL, mine = 1;
    }
    pthread_mutex_unlock(&inst->lock);
    return mine;
}

static const struct { const char *name; int kind; } services[] = {
    { "audren:u", AUDIOHOST_OBJ_AUDREN_U },
    { "audout:u", AUDIOHOST_OBJ_AUDOUT_U },
    { "hwopus", AUDIOHOST_OBJ_HWOPUS },
};

uint32_t audiohost_service_open(AudiohostInstance *inst, const char *name) {
    if (!inst || !name) return 0;
    for (size_t i = 0; i < sizeof services / sizeof services[0]; i++)
        if (!strcmp(services[i].name, name)) return audiohost__object_new(inst, services[i].kind, NULL);
    return 0;
}

int audiohost_object_request(AudiohostInstance *inst, uint32_t object, const AudiohostReq *req, AudiohostResp *resp) {
    if (!inst || !req || !resp || req->size < sizeof(AudiohostReq) || resp->size < sizeof(AudiohostResp)) return AUDIOHOST_E_INVALID;
    AudiohostObject o;
    if (!object_get(inst, object, &o)) return AUDIOHOST_E_NOT_FOUND;
    if (o.kind == AUDIOHOST_OBJ_HWOPUS || o.kind == AUDIOHOST_OBJ_OPUS_DEC) return audiohost__hwopus_request(inst, &o, req, resp);
    if (o.kind == AUDIOHOST_OBJ_AUDOUT_U || o.kind == AUDIOHOST_OBJ_AUDIO_OUT) return audiohost__audout_request(inst, &o, req, resp);
    return audiohost__audren_request(inst, &o, req, resp);
}

// The guest closed the object: a renderer or an audio out stops (timer, stream) and is freed; a decoder is freed.
// (A game may close its IAudioOut after every movie: a title's attract loop can open one per showing.)
void audiohost_object_release(AudiohostInstance *inst, uint32_t object) {
    if (!inst || !object) return;
    AudiohostObject o = { 0, 0, NULL };
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; i < AUDIOHOST_MAX_OBJECTS; i++)
        if (inst->obj[i].id == object) { o = inst->obj[i]; memset(&inst->obj[i], 0, sizeof inst->obj[i]); break; }
    pthread_mutex_unlock(&inst->obj_lock);
    if (!o.id) return;
    if (o.kind == AUDIOHOST_OBJ_HWOPUS || o.kind == AUDIOHOST_OBJ_OPUS_DEC) audiohost__hwopus_release(inst, &o);
    else if (o.kind == AUDIOHOST_OBJ_RENDERER && audiohost__untrack(inst, o.p)) {
        audiohost__renderer_free((Renderer *)o.p);
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audren] renderer closed");
    } else if (o.kind == AUDIOHOST_OBJ_AUDIO_OUT && audiohost__untrack(inst, o.p)) {
        audiohost__audout_free((struct AudioOut *)o.p);
        audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audout] closed");
    }
}

// Reset (in-place reboot) and destroy: every renderer and audio out of this boot stops (they read guest memory and
// signal this boot's kernel events), every decoder is freed, and every object leaves the table, the service roots too
// (the guest's sessions went with the boot; a later release of an old id is a no-op).
void audiohost_reset(AudiohostInstance *inst) {
    if (!inst) return;
    Renderer *ren[AUDIOHOST_AUD_MAX];
    struct AudioOut *out[AUDIOHOST_AUD_MAX];
    pthread_mutex_lock(&inst->lock);
    memcpy(ren, inst->ren, sizeof ren), memcpy(out, inst->out, sizeof out);
    memset(inst->ren, 0, sizeof inst->ren), memset(inst->out, 0, sizeof inst->out);
    pthread_mutex_unlock(&inst->lock);
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; i < AUDIOHOST_MAX_OBJECTS; i++)
        if (inst->obj[i].kind >= AUDIOHOST_OBJ_AUDREN_U && inst->obj[i].kind <= AUDIOHOST_OBJ_AUDIO_OUT) memset(&inst->obj[i], 0, sizeof inst->obj[i]);
    pthread_mutex_unlock(&inst->obj_lock);
    int n = 0;
    for (int i = 0; i < AUDIOHOST_AUD_MAX; i++) {
        if (ren[i]) audiohost__renderer_free(ren[i]), n++;
        if (out[i]) audiohost__audout_free(out[i]), n++;
    }
    if (n) audiohost__log(inst, AUDIOHOST_LOG_INFO, "[audio] reboot: %d outputs closed", n);
    audiohost__hwopus_reset(inst);
}

void audiohost_destroy(AudiohostInstance *inst) {
    if (!inst) return;
    audiohost_reset(inst);
    pthread_mutex_destroy(&inst->lock);
    pthread_mutex_destroy(&inst->obj_lock);
    free(inst);
}
