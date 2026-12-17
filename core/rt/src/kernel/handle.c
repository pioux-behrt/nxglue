// Handle table, object lifetime, events, shared and transfer memory. SPDX-License-Identifier: MIT
#include "internal.h"

pthread_mutex_t nxrt_klock = PTHREAD_MUTEX_INITIALIZER;
__thread int nxrt_klock_depth;
__thread KThread *nxrt_cur;
KThread *nxrt_syncwaiters;

static KObject *handles[MAX_HANDLES];
static uint64_t nlive;
static KObject *host_objs;   // objects host code holds a pointer to (kernel lock)

uint64_t nxrt_handles_live(void) { return nlive; }
// (the bridge's event and shared memory tables, core/rt/bridge/bridge_internal.h; not public) does handle h name obj?
bool nxrt__host_obj_named(const void *obj, uint32_t h) {
    klock();
    bool named = h && nxrt_handle_get_locked(h) == (const KObject *)obj;
    kunlock();
    return named;
}
// ... and closes h if it still names obj (no IPC drain: the caller holds the bridge's table lock)
void nxrt__host_handle_close_if(const void *obj, uint32_t h) {
    klock();
    if (h && nxrt_handle_get_locked(h) == (const KObject *)obj) nxrt_handle_close_locked(h);
    kunlock();
}

// The first free slot, from 1: the numbering every port's kernel had (traces compare).
uint32_t nxrt_handle_new_locked(KObject *o) {
    for (int i = 1; i < MAX_HANDLES; i++)
        if (!handles[i]) {
            handles[i] = o;
            o->refs++;
            nlive++;
            return 0x100 + (uint32_t)i;
        }
    return 0;
}

KObject *nxrt_handle_get_locked(uint32_t h) {
    if (h == PSEUDO_THREAD) return nxrt_cur ? &nxrt_cur->obj : NULL;
    if (h < 0x101 || h >= 0x100 + MAX_HANDLES) return NULL;
    return handles[h - 0x100];
}

KObject *nxrt_handle_get_type_locked(uint32_t h, uint32_t type) {
    KObject *o = nxrt_handle_get_locked(h);
    return o && o->type == type ? o : NULL;
}

void nxrt_obj_ref_locked(KObject *o) { o->refs++; }

void nxrt_obj_unref_locked(KObject *o) {
    KASSERT(o->refs > 0);
    if (--o->refs > 0) return;
    if (o->type == KOBJ_THREAD) return;   // (threads go through nxrt_thread_maybe_free_locked: the list holds them)
    if (o->host_owned)
        for (KObject **p = &host_objs; *p; p = &(*p)->hnext)
            if (*p == o) { *p = o->hnext; break; }
    if (o->destroy) o->destroy(o);
    free(o);
}

uint32_t nxrt_handle_close_locked(uint32_t h) {
    if (h == PSEUDO_THREAD || h == PSEUDO_PROCESS) return NXRT_R_OK;
    KObject *o = nxrt_handle_get_locked(h);
    if (!o) return NXRT_R_INVALID_HANDLE;
    handles[h - 0x100] = NULL;
    nlive--;
    if (o->type == KOBJ_THREAD) {
        o->refs--;
        nxrt_thread_maybe_free_locked((KThread *)o);
    } else nxrt_obj_unref_locked(o);
    return NXRT_R_OK;
}

uint32_t nxrt_handle_close(uint32_t h) {
    klock();
    uint32_t r = nxrt_handle_close_locked(h);
    kunlock();
    if (nxrt_ipc_pending) nxrt_ipc_drain();   // (a session's last handle: its service releases run here, unlocked)
    return r;
}

// Object signals wake only the threads in WaitSynchronization.
void nxrt_signal_locked(KObject *o) {
    o->signaled = true;
    for (KThread *t = nxrt_syncwaiters; t; t = t->snext) nxrt_wake(t);
}

// Reboot (threads stopped): every handle is closed. Objects host code still points at stay allocated until their
// release call, marked dead: a late signal from a host timer thread then does nothing.
void nxrt_handle_reset_locked(void) {
    for (int i = 1; i < MAX_HANDLES; i++) {
        KObject *o = handles[i];
        if (!o) continue;
        handles[i] = NULL;
        if (o->type == KOBJ_THREAD) o->refs--;   // (the thread list frees them: nxrt_thread_reset_locked)
        else nxrt_obj_unref_locked(o);
    }
    nlive = 0;
    for (KObject *o = host_objs; o; o = o->hnext) {
        o->dead = true;
        o->signaled = false;
        if (o->type == KOBJ_SHMEM) ((NxrtShmem *)o)->guest_addr = 0;
    }
    nxrt_syncwaiters = NULL;
}

static void *host_obj_new(size_t bytes, uint32_t type) {
    KObject *o = calloc(1, bytes);
    if (!o) FATAL("out of memory (kernel object)\n");
    o->type = type;
    o->host_owned = true;
    o->refs = 1;   // the host's reference
    o->hnext = host_objs;
    host_objs = o;
    return o;
}

static uint32_t must_handle(KObject *o) {
    uint32_t h = nxrt_handle_new_locked(o);
    if (!h) { kunlock(); FATAL("out of handles\n"); }
    return h;
}

NxrtEvent *nxrt_event_create(uint32_t *writable, uint32_t *readable) {
    klock();
    NxrtEvent *e = host_obj_new(sizeof *e, KOBJ_EVENT);
    if (writable) *writable = must_handle(&e->obj);
    if (readable) *readable = must_handle(&e->obj);
    kunlock();
    return e;
}

void nxrt_event_signal(NxrtEvent *e) {
    if (!e) return;
    klock();
    if (e->obj.dead) COUNT(n_dead_signals);
    else nxrt_signal_locked(&e->obj);
    kunlock();
}

void nxrt_event_clear(NxrtEvent *e) {
    if (!e) return;
    klock();
    e->obj.signaled = false;
    kunlock();
}

bool nxrt_event_is_signaled(NxrtEvent *e) {
    if (!e) return false;
    klock();
    bool s = e->obj.signaled && !e->obj.dead;
    kunlock();
    return s;
}

void nxrt_event_release(NxrtEvent *e) {
    if (!e) return;
    klock();
    nxrt_obj_unref_locked(&e->obj);
    kunlock();
}

NxrtShmem *nxrt_shmem_create(uint64_t size, void (*on_map)(void *, uint64_t, uint64_t), void *user, uint32_t *handle) {
    klock();
    NxrtShmem *s = host_obj_new(sizeof *s, KOBJ_SHMEM);
    s->size = size;
    s->on_map = on_map;
    s->user = user;
    if (handle) *handle = must_handle(&s->obj);
    kunlock();
    return s;
}

uint64_t nxrt_shmem_addr(NxrtShmem *s) {
    if (!s) return 0;
    klock();
    uint64_t a = s->obj.dead ? 0 : s->guest_addr;
    kunlock();
    return a;
}

void nxrt_shmem_release(NxrtShmem *s) {
    if (!s) return;
    klock();
    nxrt_obj_unref_locked(&s->obj);
    kunlock();
}

bool nxrt_tmem_resolve(uint32_t handle, uint64_t *addr, uint64_t *size) {
    klock();
    KTransferMem *t = (KTransferMem *)nxrt_handle_get_type_locked(handle, KOBJ_TMEM);
    if (t) {
        if (addr) *addr = t->addr;
        if (size) *size = t->size;
    }
    kunlock();
    return t != NULL;
}
