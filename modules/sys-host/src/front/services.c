// src/front/services.c: the service table and the object table (IPC level). SPDX-License-Identifier: MIT
//
// Modules land per milestone (CONTRACTS section 4): pl (M1, symbol level, src/front/pl.c); audren:u, audout:u (M2) and hwopus
// (CONTRACTS 4.5): forwarded to audio-host (src/front/audio.c); csrng (CONTRACTS 4.8, src/front/csrng.c); prepo:u / prepo:a / prepo:a2 (CONTRACTS 4.13, src/front/prepo.c: play reports accepted and dropped); nfp:user and nfc:user (the amiibo reader, src/front/nfp.c: when the port's profile value or services list turns it on; off, a console with no reader while the library services are on, else 0 as before); irs (the IR camera seam, src/front/irs.c: likewise, profile value irs or NXGLUE_DEBUG_TEST=irs). The other names answer 0 (the port keeps its own service); time, acc, set, am, ... come in M3.
// An object id names one object of the table (a service root or a sub-object such as IAudioRenderer); ids are never
// reused within an instance. The port wraps each id in its own session object and releases it when the guest closes it.
#include <string.h>
#include "internal.h"
#ifdef SYSHOST_REC_TAP
#include "../../tools/rec/hhrec_tap.h"
#endif

static const struct { const char *name; int kind; } services[] = {
    { "csrng", SYSHOST_OBJ_CSRNG },
    { "prepo:u", SYSHOST_OBJ_PREPO },
    { "prepo:a", SYSHOST_OBJ_PREPO },
    { "prepo:a2", SYSHOST_OBJ_PREPO },
};

uint32_t syshost__object_new(SyshostInstance *inst, int kind, void *p) {
    uint32_t id = 0;
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; i < SYSHOST_MAX_OBJECTS; i++)
        if (!inst->obj[i].id) {
            id = inst->next_object++;
            inst->obj[i].id = id, inst->obj[i].kind = kind, inst->obj[i].p = p;
            break;
        }
    pthread_mutex_unlock(&inst->obj_lock);
    if (!id) syshost__log(inst, SYSHOST_LOG_ERROR, "[syshost] object table full (%d)", SYSHOST_MAX_OBJECTS);
    return id;
}

// a copy of the entry (the table may change while a request runs; the object itself lives until released)
static int object_get(SyshostInstance *inst, uint32_t id, SyshostObject *out) {
    int found = 0;
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; id && i < SYSHOST_MAX_OBJECTS; i++)
        if (inst->obj[i].id == id) { *out = inst->obj[i]; found = 1; break; }
    pthread_mutex_unlock(&inst->obj_lock);
    return found;
}

static uint32_t open_real(SyshostInstance *inst, const char *name) {
    if (!inst || !name) return 0;
    if (!strcmp(name, "irs")) return syshost__irs_open(inst, name);
    if (!strcmp(name, "nfp:user") || !strcmp(name, "nfc:user")) return syshost__nfp_open(inst, name);
    if (!strcmp(name, "audren:u") || !strcmp(name, "audout:u") || !strcmp(name, "hwopus")) return syshost__audio_open(inst, name);
    uint32_t lib = syshost__svc_open(inst, name);   // (syshost_services.h: 0 while the services are off)
    if (lib) return lib;
    for (size_t i = 0; i < sizeof services / sizeof services[0]; i++)
        if (!strcmp(services[i].name, name)) return syshost__object_new(inst, services[i].kind, NULL);
    syshost__log(inst, SYSHOST_LOG_DEBUG, "[syshost] service %s: not in the library yet", name);
    return 0;
}

static int request_real(SyshostInstance *inst, uint32_t object, const SyshostReq *req, SyshostResp *resp) {
    if (!inst || !req || !resp || req->size < sizeof(SyshostReq) || resp->size < sizeof(SyshostResp)) return SYSHOST_E_INVALID;
    SyshostObject o;
    if (!object_get(inst, object, &o)) return SYSHOST_E_NOT_FOUND;
    if (o.kind == SYSHOST_OBJ_CSRNG) return syshost__csrng_request(inst, &o, req, resp);
    if (o.kind >= SYSHOST_OBJ_NFP_U && o.kind <= SYSHOST_OBJ_NFC) return syshost__nfp_request(inst, &o, req, resp);
    if (o.kind == SYSHOST_OBJ_IRS) return syshost__irs_request(inst, &o, req, resp);
    if (o.kind == SYSHOST_OBJ_PREPO) return syshost__prepo_request(inst, &o, req, resp);
    if (o.kind == SYSHOST_OBJ_AUDIO) return syshost__audio_request(inst, &o, req, resp);
    if (o.kind == SYSHOST_OBJ_SVC) return syshost__svc_request(inst, &o, req, resp);
    return SYSHOST_E_NOT_FOUND;
}

#ifdef SYSHOST_REC_TAP
// The recorder tap (tools/rec/hhrec_tap.c; scratch builds only, off in every shipped library): records IPC and the guest
// memory the audio services read, for a replay (hhreplay golden --pcm). Compiled in only with -DSYSHOST_REC_TAP.
uint32_t syshost_service_open(SyshostInstance *inst, const char *name) {
    uint32_t id = open_real(inst, name);
    if (id) syshost__tap_open(id, name);
    return id;
}
int syshost_object_request(SyshostInstance *inst, uint32_t object, const SyshostReq *req, SyshostResp *resp) {
    return syshost__tap_request(inst, object, req, resp, request_real);
}
#else
uint32_t syshost_service_open(SyshostInstance *inst, const char *name) { return open_real(inst, name); }
int syshost_object_request(SyshostInstance *inst, uint32_t object, const SyshostReq *req, SyshostResp *resp) {
    return request_real(inst, object, req, resp);
}
#endif

void syshost_object_release(SyshostInstance *inst, uint32_t object) {
    if (!inst || !object) return;
    SyshostObject o = { 0, 0, NULL };
    pthread_mutex_lock(&inst->obj_lock);
    for (int i = 0; i < SYSHOST_MAX_OBJECTS; i++)
        if (inst->obj[i].id == object) { o = inst->obj[i]; memset(&inst->obj[i], 0, sizeof inst->obj[i]); break; }
    pthread_mutex_unlock(&inst->obj_lock);
    if (o.id && o.kind == SYSHOST_OBJ_AUDIO) syshost__audio_release(inst, &o);
    if (o.id && o.kind == SYSHOST_OBJ_SVC) syshost__svc_release(inst, &o);
}
