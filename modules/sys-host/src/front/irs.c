// src/front/irs.c: the IR camera seam (include/syshost_irs.h, docs/IRS.md, CONTRACTS 4.10). SPDX-License-Identifier: MIT
//
// Service irs (IIrSensorServer). Answers 0 from syshost_service_open unless the port's profile value (syshost_irs_setup
// enable) or NXGLUE_DEBUG_TEST=irs=1 turns it on: off, the port keeps its own answers. Command ids and argument shapes follow
// Ryujinx's irs service (MIT, Ryujinx Team and Contributors), which stubs them all; new code, no file copied.
// Argument layout used here (CMIF natural alignment; Ryujinx reads the same fields): camera handle u32 at 0, applet
// resource user id u64 at 8, the processor config from 16. 311 takes a u32 npad id. UNVERIFIED against a console: the
// config bytes are handed to the provider as they are and never interpreted.
// The shared memory (304) is made once with the port's shmem_create and left zeroed, as Ryujinx does.
#include "nxglue_envbool.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "internal.h"
#include "syshost_irs.h"

#define IRS_RC(d) ((uint32_t)(205u | ((uint32_t)(d) << 9)))
#define RC_INVALID_CAMERA_HANDLE IRS_RC(204)
#define RC_INVALID_BUFFER_SIZE   IRS_RC(207)
#define RC_NPAD_OUT_OF_RANGE     IRS_RC(709)
#define IRS_SHMEM_SIZE 0x8000u

typedef struct IrsState { uint64_t sampling; uint32_t n; uint8_t b[SYSHOST_IRS_STATE_MAX]; } IrsState;
typedef struct IrsPad {
    SyshostIrProvider p;               // size 0 = none
    uint32_t kind;
    uint8_t config[SYSHOST_IRS_CONFIG_MAX];
    uint32_t config_size;
    uint64_t next_sampling;
    IrsState *ring;                    // SYSHOST_IRS_RING records, made on the first state; ring[head] newest
    uint32_t head, count;
} IrsPad;
struct SyshostIrs {
    pthread_mutex_t lock;
    int setup, enable;
    uint32_t shmem;                    // the copy handle (0 = not made yet)
    IrsPad pad[SYSHOST_IRS_NPADS];
    uint32_t unknown_logged[8];
    int nunknown;
};

static void lock(struct SyshostIrs *s) { pthread_mutex_lock(&s->lock); }
static void unlock(struct SyshostIrs *s) { pthread_mutex_unlock(&s->lock); }

static struct SyshostIrs *irs_get(SyshostInstance *inst) {
    pthread_mutex_lock(&inst->obj_lock);
    if (!inst->irs) {
        struct SyshostIrs *s = (struct SyshostIrs *)calloc(1, sizeof *s);
        if (s) pthread_mutex_init(&s->lock, NULL);
        inst->irs = s;
    }
    pthread_mutex_unlock(&inst->obj_lock);
    return inst->irs;
}
static int npad_ok(int npad) { return npad >= 0 && npad < SYSHOST_IRS_NPADS; }

// ------------------------------------------------------------------ the port side
int syshost_irs_setup(SyshostInstance *inst, const SyshostIrsConfig *cfg) {
    if (!inst || !cfg || cfg->size < sizeof(SyshostIrsConfig) || cfg->enable > 1) return SYSHOST_E_INVALID;
    struct SyshostIrs *s = irs_get(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    lock(s);
    s->setup = 1, s->enable = (int)cfg->enable;
    unlock(s);
    return SYSHOST_OK;
}

int syshost_irs_set_provider(SyshostInstance *inst, int npad, const SyshostIrProvider *p) {
    if (!inst || (npad != -1 && !npad_ok(npad)) || (p && p->size < sizeof(SyshostIrProvider))) return SYSHOST_E_INVALID;
    struct SyshostIrs *s = irs_get(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    lock(s);
    for (int i = npad < 0 ? 0 : npad; i < (npad < 0 ? SYSHOST_IRS_NPADS : npad + 1); i++) {
        memset(&s->pad[i].p, 0, sizeof s->pad[i].p);
        if (p) s->pad[i].p = *p, s->pad[i].p.size = sizeof(SyshostIrProvider);
    }
    unlock(s);
    syshost__log(inst, SYSHOST_LOG_INFO, "[irs] provider %s for npad %s%d", p ? "set" : "cleared (no camera)",
                 npad < 0 ? "all " : "", npad < 0 ? SYSHOST_IRS_NPADS : npad);
    return SYSHOST_OK;
}

uint32_t syshost_irs_status(SyshostInstance *inst, int npad) {
    if (!inst || !npad_ok(npad) || !inst->irs) return SYSHOST_IRS_UNSUPPORTED;
    struct SyshostIrs *s = inst->irs;
    lock(s);
    SyshostIrProvider p = s->pad[npad].p;
    unlock(s);
    if (!p.size) return SYSHOST_IRS_UNSUPPORTED;
    return p.status ? p.status(p.ctx, npad) : SYSHOST_IRS_AVAILABLE;
}

int syshost_irs_notify_mode(SyshostInstance *inst, int npad, uint32_t kind, const void *config, uint32_t size) {
    if (!inst || !npad_ok(npad) || kind >= SYSHOST_IRS_KINDS || (size && !config)) return SYSHOST_E_INVALID;
    struct SyshostIrs *s = irs_get(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    if (size > SYSHOST_IRS_CONFIG_MAX) size = SYSHOST_IRS_CONFIG_MAX;
    lock(s);
    IrsPad *d = &s->pad[npad];
    int changed = d->kind != kind || d->config_size != size || (size && memcmp(d->config, config, size));
    if (d->kind != kind) d->count = 0, d->head = 0;
    d->kind = kind, d->config_size = size;
    if (size) memcpy(d->config, config, size);
    SyshostIrProvider p = d->p;
    unlock(s);
    if (changed) {
        syshost__log(inst, SYSHOST_LOG_INFO, "[irs] npad %d mode %u (%u config bytes)", npad, kind, size);
        if (p.size && p.mode) p.mode(p.ctx, npad, kind, size ? config : NULL, size);
    }
    return SYSHOST_OK;
}

uint32_t syshost_irs_mode(SyshostInstance *inst, int npad) {
    if (!inst || !npad_ok(npad) || !inst->irs) return SYSHOST_IRS_NONE;
    lock(inst->irs);
    uint32_t k = inst->irs->pad[npad].kind;
    unlock(inst->irs);
    return k;
}

int syshost_irs_poll(SyshostInstance *inst, int npad, void *out, uint32_t cap, uint32_t *written, uint64_t *sampling) {
    if (written) *written = 0;
    if (sampling) *sampling = 0;
    if (!inst || !npad_ok(npad) || (cap && !out)) return SYSHOST_E_INVALID;
    struct SyshostIrs *s = irs_get(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    lock(s);
    IrsPad *d = &s->pad[npad];
    SyshostIrProvider p = d->p;
    uint32_t kind = d->kind;
    uint64_t sn = d->next_sampling + 1;
    if (!d->ring && p.size && p.state && kind != SYSHOST_IRS_NONE)
        d->ring = (IrsState *)calloc(SYSHOST_IRS_RING, sizeof(IrsState));
    int ok = d->ring && p.size && p.state && kind != SYSHOST_IRS_NONE;
    unlock(s);
    if (!ok) return SYSHOST_OK;
    IrsState *t = (IrsState *)malloc(sizeof *t);
    if (!t) return SYSHOST_E_NO_MEMORY;
    uint32_t n = p.state(p.ctx, npad, kind, t->b, SYSHOST_IRS_STATE_MAX, sn);
    if (n > SYSHOST_IRS_STATE_MAX) n = SYSHOST_IRS_STATE_MAX;
    if (n) {
        lock(s);
        if (d->kind == kind && d->ring) {   // (a stop in between drops it)
            d->next_sampling = sn;
            d->head = (d->head + 1) % SYSHOST_IRS_RING;
            d->ring[d->head].sampling = sn, d->ring[d->head].n = n;
            memcpy(d->ring[d->head].b, t->b, n);
            if (d->count < SYSHOST_IRS_RING) d->count++;
        } else n = 0;
        unlock(s);
    }
    if (n) {
        if (out) memcpy(out, t->b, n < cap ? n : cap);
        if (written) *written = n < cap ? n : cap;
        if (sampling) *sampling = sn;
    }
    free(t);
    return SYSHOST_OK;
}

int syshost_irs_states(SyshostInstance *inst, int npad, void *out, uint32_t stride, uint32_t max, uint64_t newer_than,
                       uint64_t *sampling, uint32_t *count) {
    if (count) *count = 0;
    if (!inst || !npad_ok(npad) || !count || (max && (!out || !stride))) return SYSHOST_E_INVALID;
    if (!inst->irs) return SYSHOST_OK;
    struct SyshostIrs *s = inst->irs;
    lock(s);
    IrsPad *d = &s->pad[npad];
    uint32_t k = 0;
    for (uint32_t i = 0; i < d->count && k < max; i++) {
        const IrsState *r = &d->ring[(d->head + SYSHOST_IRS_RING - i) % SYSHOST_IRS_RING];
        if (r->sampling <= newer_than) break;
        uint8_t *o = (uint8_t *)out + (size_t)k * stride;
        memset(o, 0, stride);
        memcpy(o, r->b, r->n < stride ? r->n : stride);
        if (sampling) sampling[k] = r->sampling;
        k++;
    }
    unlock(s);
    *count = k;
    return SYSHOST_OK;
}

// ------------------------------------------------------------------ IPC
uint32_t syshost__irs_open(SyshostInstance *inst, const char *name) {
    struct SyshostIrs *s = irs_get(inst);
    if (!s) return 0;
    lock(s);
    int on = nxglue_env_bool(syshost__setting(inst, "NXGLUE_DEBUG_TEST:irs"), s->setup ? s->enable : 0);
    unlock(s);
    if (!on) {
        syshost__log(inst, SYSHOST_LOG_DEBUG, "[syshost] service %s: off (profile value irs / NXGLUE_DEBUG_TEST=irs)", name);
        return 0;
    }
    return syshost__object_new(inst, SYSHOST_OBJ_IRS, NULL);
}

static uint32_t rd32(const SyshostReq *q, uint32_t off) {
    uint32_t v = 0;
    if (q->data && off + 4 <= q->data_size) memcpy(&v, q->data + off, 4);
    return v;
}
static void put(SyshostResp *r, const void *p, uint32_t n) {
    if (r->data_size + n <= sizeof r->data) memcpy(r->data + r->data_size, p, n), r->data_size += n;
}
// the camera handle's npad (player number, byte 0); device type 1 is not a camera handle
static int handle_npad(uint32_t h) {
    uint32_t player = h & 0xFFu, type = (h >> 8) & 0xFFu;
    return type == 1 || player >= SYSHOST_IRS_NPADS ? -1 : (int)player;
}
static void run(SyshostInstance *inst, const SyshostReq *q, SyshostResp *r, uint32_t kind, uint32_t config_size) {
    int npad = handle_npad(rd32(q, 0));
    if (npad < 0) { r->result = RC_INVALID_CAMERA_HANDLE; return; }
    const uint8_t *cfg = NULL;
    uint32_t n = 0;
    if (config_size && q->data && q->data_size >= 16) {
        n = q->data_size - 16 < config_size ? q->data_size - 16 : config_size;
        cfg = q->data + 16;
    }
    syshost_irs_notify_mode(inst, npad, kind, cfg, n);
    r->result = 0;
}
static void unknown(SyshostInstance *inst, struct SyshostIrs *s, uint32_t cmd) {
    lock(s);
    int seen = 0;
    for (int i = 0; i < s->nunknown; i++) seen |= s->unknown_logged[i] == cmd;
    if (!seen && s->nunknown < 8) s->unknown_logged[s->nunknown++] = cmd;
    unlock(s);
    if (!seen) syshost__log(inst, SYSHOST_LOG_WARN, "[irs] cmd %u: unknown (answered success)", cmd);
    if (inst->strict) {
        char m[64];
        snprintf(m, sizeof m, "[irs] cmd %u: unknown (NXGLUE_DEBUG_TEST=strict)", cmd);
        inst->host.fatal(inst->host.ctx, m);
    }
}

int syshost__irs_request(SyshostInstance *inst, SyshostObject *o, const SyshostReq *q, SyshostResp *r) {
    (void)o;
    struct SyshostIrs *s = irs_get(inst);
    if (!s) return SYSHOST_E_NO_MEMORY;
    r->result = 0;
    switch (q->cmd) {
    case 302: case 303: case 314: case 319: break;   // Activate, Deactivate, CheckFirmwareVersion, ActivateWithFunctionLevel
    case 304: {                                       // GetIrsensorSharedMemoryHandle -> copy handle
        lock(s);
        if (!s->shmem && inst->host.shmem_create) s->shmem = inst->host.shmem_create(inst->host.ctx, IRS_SHMEM_SIZE, NULL, NULL);
        uint32_t h = s->shmem;
        unlock(s);
        if (h && r->ncopy < 8) r->copy_handles[r->ncopy++] = h;
        else syshost__log(inst, SYSHOST_LOG_WARN, "[irs] shared memory: the port gave no shmem_create");
        break;
    }
    case 305: case 318: run(inst, q, r, SYSHOST_IRS_NONE, 0); break;          // StopImageProcessor(Async)
    case 306: run(inst, q, r, SYSHOST_IRS_MOMENT, 0x20); break;               // RunMomentProcessor
    case 307: run(inst, q, r, SYSHOST_IRS_CLUSTERING, 0x28); break;           // RunClusteringProcessor
    case 308: run(inst, q, r, SYSHOST_IRS_IMAGE, 0x18); break;                // RunImageTransferProcessor (+ tmem)
    case 310: run(inst, q, r, SYSHOST_IRS_PLUGIN, 0x8); break;                // RunTeraPluginProcessor
    case 309: {                                       // GetImageTransferProcessorState: B buffer <- image, data <- state
        int npad = handle_npad(rd32(q, 0));
        if (npad < 0) { r->result = RC_INVALID_CAMERA_HANDLE; break; }
        if (q->nb < 1 || !q->b[0].size) { r->result = RC_INVALID_BUFFER_SIZE; break; }
        uint64_t sn = 0;
        uint32_t n = 0;
        uint32_t cap = q->b[0].size > SYSHOST_IRS_STATE_MAX ? SYSHOST_IRS_STATE_MAX : (uint32_t)q->b[0].size;
        void *dst = inst->host.g2h ? inst->host.g2h(inst->host.ctx, q->b[0].addr, cap, 1) : NULL;
        if (dst && syshost_irs_mode(inst, npad) == SYSHOST_IRS_IMAGE) {
            if (inst->host.os_write) inst->host.os_write(inst->host.ctx, q->b[0].addr, cap);
            syshost_irs_poll(inst, npad, dst, cap, &n, &sn);
        }
        uint8_t st[16] = { 0 };                       // u64 sampling number, u32 ambient noise level, u32 reserved
        memcpy(st, &sn, 8);
        put(r, st, sizeof st);
        break;
    }
    case 311: {                                       // GetNpadIrCameraHandle(u32 npad id) -> handle
        uint32_t id = rd32(q, 0);
        int player = id <= 7 ? (int)id : id == 0x20 ? 8 : -1;
        if (player < 0) { r->result = RC_NPAD_OUT_OF_RANGE; break; }
        uint32_t h = (uint32_t)player;               // device type 0
        put(r, &h, 4);
        break;
    }
    default: unknown(inst, s, q->cmd); break;
    }
    return SYSHOST_OK;
}

void syshost__irs_reset(SyshostInstance *inst) {   // the guest restarted: every npad stops, the shared memory is gone
    struct SyshostIrs *s = inst->irs;
    if (!s) return;
    for (int i = 0; i < SYSHOST_IRS_NPADS; i++) syshost_irs_notify_mode(inst, i, SYSHOST_IRS_NONE, NULL, 0);
    lock(s);
    s->shmem = 0;
    for (int i = 0; i < SYSHOST_IRS_NPADS; i++) s->pad[i].next_sampling = 0, s->pad[i].count = 0;
    unlock(s);
}
void syshost__irs_destroy(SyshostInstance *inst) {
    struct SyshostIrs *s = inst->irs;
    if (!s) return;
    for (int i = 0; i < SYSHOST_IRS_NPADS; i++) free(s->pad[i].ring);
    pthread_mutex_destroy(&s->lock);
    free(s);
    inst->irs = NULL;
}
