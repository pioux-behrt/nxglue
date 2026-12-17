// The neutral kernel (CONTRACTS 15): library object kinds, the personality (its SVC table and gate values), guest threads
// from a start context, the gate values in force. Wait-N is waitsync.c's loop. Nothing here is on an NX path unless a
// library calls it; the NX SVC entry tests one flag (svc.c). SPDX-License-Identifier: MIT
#include <stddef.h>

#include "internal.h"

// A library object: the kernel header, then the library's payload (16-aligned, zeroed).
typedef struct KLib {
    KObject obj;
    uint32_t kind, reserved0;
    _Alignas(16) unsigned char payload[];
} KLib;
static inline KLib *lib_of(void *payload) { return (KLib *)(void *)((unsigned char *)payload - offsetof(KLib, payload)); }

static NxrtKobjKind kinds[NXRT_KOBJ_MAX_KINDS];   // (kernel lock) id = index + 1
static uint32_t nkinds;

static const NxrtKobjKind *kind_locked(uint32_t id) { return id && id <= nkinds ? &kinds[id - 1] : NULL; }

NxrtErr nxrt_kobj_kind_register(const NxrtKobjKind *k, uint32_t *id) {
    if (!k || !id || k->size < 8 || !NXGLUE_ABI_OK(k->abi)) return NXRT_E_ARG;
    NxrtKobjKind c;
    memset(&c, 0, sizeof c);
    memcpy(&c, k, k->size < sizeof c ? k->size : sizeof c);
    klock();
    if (nkinds >= NXRT_KOBJ_MAX_KINDS) { kunlock(); return NXRT_E_NOMEM; }
    kinds[nkinds++] = c;
    *id = nkinds;
    kunlock();
    return NXRT_OK;
}

// (kernel lock, from nxrt_obj_unref_locked) the last reference: the kind's destroy, then the header's free
static void lib_destroy(KObject *o) {
    KLib *l = (KLib *)o;
    const NxrtKobjKind *k = kind_locked(l->kind);
    if (k && k->destroy) k->destroy(l->payload);
}

void *nxrt_kobj_create(uint32_t kind, uint64_t bytes, uint32_t *handle) {
    if (!handle || bytes > (1ull << 30)) return NULL;
    KLib *l = calloc(1, sizeof *l + (size_t)bytes);
    if (!l) return NULL;
    l->obj.type = KOBJ_LIB;
    l->obj.destroy = lib_destroy;
    l->kind = kind;
    klock();
    const NxrtKobjKind *k = kind_locked(kind);
    uint32_t h = k ? nxrt_handle_new_locked(&l->obj) : 0;   // (refs 1: the handle)
    if (h) l->obj.hooked = k->ready || k->acquire;
    kunlock();
    if (!h) { free(l); return NULL; }   // (no reference was taken: no destroy)
    *handle = h;
    return l->payload;
}

NxrtErr nxrt_kobj_handle_new(void *obj, uint32_t *handle) {
    if (!obj || !handle) return NXRT_E_ARG;
    klock();
    uint32_t h = nxrt_handle_new_locked(&lib_of(obj)->obj);
    kunlock();
    if (!h) return NXRT_E_NOMEM;
    *handle = h;
    return NXRT_OK;
}

void *nxrt_kobj_get(uint32_t handle, uint32_t kind) {
    klock();
    KLib *l = (KLib *)nxrt_handle_get_type_locked(handle, KOBJ_LIB);
    if (l && kind && l->kind != kind) l = NULL;
    if (l) nxrt_obj_ref_locked(&l->obj);
    kunlock();
    return l ? l->payload : NULL;
}

void nxrt_kobj_put(void *obj) {
    if (!obj) return;
    klock();
    nxrt_obj_unref_locked(&lib_of(obj)->obj);
    kunlock();
}

uint32_t nxrt_kobj_kind_of(uint32_t handle) {
    klock();
    KLib *l = (KLib *)nxrt_handle_get_type_locked(handle, KOBJ_LIB);
    uint32_t k = l ? l->kind : 0;
    kunlock();
    return k;
}

bool nxrt_kobj_update(void *obj, bool (*fn)(void *obj, void *arg), void *arg) {
    if (!obj || !fn) return false;
    KObject *o = &lib_of(obj)->obj;
    klock();
    bool s = fn(obj, arg);
    if (s) nxrt_signal_locked(o);
    else o->signaled = false;
    kunlock();
    return s;
}
static bool set_on(void *obj, void *arg) { (void)obj; (void)arg; return true; }
static bool set_off(void *obj, void *arg) { (void)obj; (void)arg; return false; }
void nxrt_kobj_signal(void *obj) { nxrt_kobj_update(obj, set_on, NULL); }
void nxrt_kobj_clear(void *obj) { nxrt_kobj_update(obj, set_off, NULL); }

// (kernel lock; waitsync.c, for objects with o->hooked: only library kinds set it)
bool nxrt_kobj_ready_locked(KObject *o, KThread *t) {
    KLib *l = (KLib *)o;
    const NxrtKobjKind *k = kind_locked(l->kind);
    return k && k->ready ? k->ready(l->payload, t) : o->signaled;
}
void nxrt_kobj_acquire_locked(KObject *o, KThread *t) {
    KLib *l = (KLib *)o;
    const NxrtKobjKind *k = kind_locked(l->kind);
    if (k && k->acquire) o->signaled = k->acquire(l->payload, t);
}

// ---- the personality
NxrtErr nxrt_personality_set(const NxrtPersonality *p) {
    if (!nxrt_k.inited) return NXRT_E_STATE;
    if (!p || p->size < 8 || !NXGLUE_ABI_OK(p->abi)) return NXRT_E_ARG;
    NxrtPersonality c;
    memset(&c, 0, sizeof c);
    memcpy(&c, p, p->size < sizeof c ? p->size : sizeof c);
    if (c.nfns > 256 || (c.nfns && !c.fns) || c.gate_cores > MAX_GATES) return NXRT_E_ARG;
    klock();
    if (nxrt_threads || nxrt_k.pers_on) { kunlock(); return NXRT_E_STATE; }
    nxrt_k.pers = c;
    if (c.gate_cores) nxrt_k.prof.gate_cores = c.gate_cores;
    if (c.gate_give_up_ms) nxrt_k.prof.gate_give_up_ms = c.gate_give_up_ms;
    nxrt_k.pers_on = true;
    kunlock();
    LOG("[kernel] personality %s: %u SVCs, %u core gates, give-up %u ms\n", c.name ? c.name : "?", c.nfns, nxrt_k.prof.gate_cores,
        nxrt_k.prof.gate_give_up_ms);
    return NXRT_OK;
}

const char *nxrt_personality_name(void) { return nxrt_k.pers_on ? (nxrt_k.pers.name ? nxrt_k.pers.name : "?") : NULL; }

void nxrt_personality_svc(uint64_t *x, uint32_t imm, uint64_t pc) {
    const NxrtPersonality *p = &nxrt_k.pers;
    NxrtSvcFn fn = imm < p->nfns ? p->fns[imm] : NULL;
    if (!fn) fn = p->unknown;
    if (!fn) FATAL("personality %s: unimplemented svc 0x%x at %llx (x0=%llx x1=%llx x2=%llx)\n", p->name ? p->name : "?", imm, U(pc),
                   U(x[0]), U(x[1]), U(x[2]));
    fn(x, imm, pc);
}

void nxrt_gate_info(NxrtGateInfo *out) {
    if (!out) return;
    out->size = sizeof *out;
    out->cores = nxrt_k.prof.gate_cores;
    out->give_up_ms = nxrt_k.prof.gate_give_up_ms;
    out->on = nxrt_gates_on != 0;
}

void nxrt_kobj_shutdown(void) {
    klock();
    nkinds = 0;
    memset(kinds, 0, sizeof kinds);
    nxrt_k.pers_on = false;
    memset(&nxrt_k.pers, 0, sizeof nxrt_k.pers);
    kunlock();
}

// ---- guest threads from a start context
NxrtErr nxrt_guest_thread_create(const NxrtThreadSpec *s, uint32_t *handle) {
    if (!s || !handle || s->size < sizeof *s || s->nargs > 5) return NXRT_E_ARG;
    if (!nxrt_k.inited) return NXRT_E_STATE;
    KThread *t = nxrt_thread_new(s->entry, s->args, s->nargs, s->stack_top, s->prio, s->core);
    if (!t) return NXRT_E_NOMEM;
    klock();
    uint32_t h = t->handle = nxrt_handle_new_locked(&t->obj);
    if (!h) nxrt_thread_maybe_free_locked(t);
    kunlock();
    if (!h) return NXRT_E_NOMEM;
    *handle = h;
    return NXRT_OK;
}

uint32_t nxrt_guest_thread_start(uint32_t handle) {
    klock();
    KThread *t = (KThread *)nxrt_handle_get_type_locked(handle, KOBJ_THREAD);
    if (t) nxrt_obj_ref_locked(&t->obj);   // (kept over the start: another thread may close the handle)
    kunlock();
    if (!t) return NXRT_R_INVALID_HANDLE;
    uint32_t r = nxrt_thread_start(t);
    klock();
    t->obj.refs--;
    nxrt_thread_maybe_free_locked(t);
    kunlock();
    return r;
}

void nxrt_guest_thread_exit(void) { nxrt_thread_exit(); }

NxrtErr nxrt_guest_thread_info(uint32_t handle, NxrtThreadInfo *out) {
    if (!out) return NXRT_E_ARG;
    klock();
    KThread *t = (KThread *)nxrt_handle_get_type_locked(handle, KOBJ_THREAD);
    if (t) {
        memset(out, 0, sizeof *out);
        out->size = sizeof *out;
        out->id = t->id;
        out->tls = t->tlr;
        out->prio = t->prio;
        out->core = t->core;
        out->started = t->started;
        out->finished = t->finished;
    }
    kunlock();
    return t ? NXRT_OK : NXRT_E_NOT_FOUND;
}

NxrtErr nxrt_guest_thread_set_prio(uint32_t handle, int32_t prio) {
    klock();
    KThread *t = (KThread *)nxrt_handle_get_type_locked(handle, KOBJ_THREAD);
    if (t) t->prio = prio;
    kunlock();
    return t ? NXRT_OK : NXRT_E_NOT_FOUND;
}

void nxrt_guest_sleep(int64_t ns) { nxrt_sleep_current(ns); }
