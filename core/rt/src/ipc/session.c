// Sessions: kernel objects that point at a service (or a domain of them), their handles, and the service
// references they hold. A service's last reference runs its on_close (or its provider's release) with no lock
// held: references dropped under the kernel lock (CloseHandle) are queued and run by nxrt_ipc_drain.
// SPDX-License-Identifier: MIT
#include "ipc_internal.h"

#define SVC_LIB_FREES 1u   // NxrtService.flags: made by the library for a provider object: freed at its release

volatile int nxrt_ipc_pending;
static uint64_t nsessions;          // (atomic)
static bool dropping;               // a reset: sessions die without releasing their services (kernel lock)

typedef struct Rel { NxrtService *s; Domain *d; struct Rel *next; } Rel;
static pthread_mutex_t relq_lock = PTHREAD_MUTEX_INITIALIZER;   // (leaf)
static Rel *relq;

uint64_t nxrt_ipc_sessions_live(void) { return __atomic_load_n(&nsessions, __ATOMIC_RELAXED); }

void nxrt_service_ref(NxrtService *s) { if (s) __atomic_add_fetch(&s->refs, 1, __ATOMIC_SEQ_CST); }

static void service_free(NxrtService *s) {
    free((char *)s->name);
    free(s);
}

void nxrt_service_release(NxrtService *s) {
    if (!s || __atomic_sub_fetch(&s->refs, 1, __ATOMIC_SEQ_CST) != 0) return;
    if (s->on_close) s->on_close(s);
    else if (s->provider && s->provider->release) s->provider->release(s->provider->ctx, s->object);
    if (s->flags & SVC_LIB_FREES) service_free(s);
    // (port services are not freed: port code may still hold the pointer, as with every port's own ipc.c)
}

static void queue(NxrtService *s, Domain *d) {
    Rel *r = malloc(sizeof *r);
    if (!r) FATAL("out of memory (ipc release)\n");
    r->s = s, r->d = d;
    pthread_mutex_lock(&relq_lock);
    r->next = relq;
    relq = r;
    __atomic_store_n(&nxrt_ipc_pending, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&relq_lock);
}

void nxrt_service_release_later_locked(NxrtService *s) {
    if (!s) return;
    if (dropping) {   // (a reset: no hook runs; the library's own provider objects of this boot are freed)
        if (__atomic_sub_fetch(&s->refs, 1, __ATOMIC_SEQ_CST) == 0 && (s->flags & SVC_LIB_FREES)) service_free(s);
        return;
    }
    queue(s, NULL);
}

void nxrt_ipc_drain(void) {
    for (;;) {
        pthread_mutex_lock(&relq_lock);
        Rel *r = relq;
        relq = NULL;
        __atomic_store_n(&nxrt_ipc_pending, 0, __ATOMIC_RELEASE);
        pthread_mutex_unlock(&relq_lock);
        if (!r) return;
        // oldest first (the list is newest first)
        Rel *rev = NULL;
        while (r) { Rel *n = r->next; r->next = rev; rev = r; r = n; }
        while (rev) {
            Rel *n = rev->next;
            if (rev->s) nxrt_service_release(rev->s);
            if (rev->d) {   // (a domain's last session went: every slot, then the domain)
                for (int i = 1; i < NXRT_IPC_DOMAIN_SLOTS; i++)
                    if (rev->d->objs[i]) nxrt_service_release(rev->d->objs[i]);
                pthread_mutex_destroy(&rev->d->lock);
                free(rev->d);
            }
            free(rev);
            rev = n;
        }
    }
}

static void session_destroy(KObject *o) {   // (kernel lock held: the last handle or reference went)
    Session *k = (Session *)o;
    NxrtService *s = __atomic_exchange_n(&k->svc, NULL, __ATOMIC_SEQ_CST);
    if (s) nxrt_service_release_later_locked(s);
    Domain *d = __atomic_load_n(&k->domain, __ATOMIC_ACQUIRE);
    if (d) nxrt_domain_unref_locked(d);
    __atomic_sub_fetch(&nsessions, 1, __ATOMIC_RELAXED);
}

// Domain teardown, queued by nxrt_domain_unref_locked: every slot's reference.
void nxrt_domain_release_slots_later_locked(Domain *d) {
    if (dropping) {
        for (int i = 1; i < NXRT_IPC_DOMAIN_SLOTS; i++)
            if (d->objs[i]) nxrt_service_release_later_locked(d->objs[i]);
        pthread_mutex_destroy(&d->lock);
        free(d);
        return;
    }
    queue(NULL, d);   // (nxrt_ipc_drain releases the slots one by one, then frees the domain)
}

static uint32_t session_make(NxrtService *svc, Domain *d) {
    Session *k = calloc(1, sizeof *k);
    if (!k) return 0;
    k->obj.type = KOBJ_SESSION;
    k->obj.destroy = session_destroy;
    k->svc = svc;
    k->named = svc;
    k->domain = d;
    nxrt_service_ref(svc);
    if (d) nxrt_domain_ref(d);
    __atomic_add_fetch(&nsessions, 1, __ATOMIC_RELAXED);
    klock();
    uint32_t h = nxrt_handle_new_locked(&k->obj);   // (the handle is the first reference)
    if (!h) { session_destroy(&k->obj); free(k); }
    kunlock();
    if (!h) { LOG("[ipc] handle table full: no session for %s\n", svc ? svc->name : "?"); nxrt_ipc_drain(); }
    return h;
}

uint32_t nxrt_session_new(NxrtService *s) { return s ? session_make(s, NULL) : 0; }
uint32_t nxrt_session_new_shared(NxrtService *svc, Domain *d) { return session_make(svc, d); }

Session *nxrt_session_get(uint32_t handle) {
    klock();
    Session *k = (Session *)nxrt_handle_get_type_locked(handle, KOBJ_SESSION);
    if (k) nxrt_obj_ref_locked(&k->obj);
    kunlock();
    return k;
}

void nxrt_session_put(Session *k) {
    if (!k) return;
    klock();
    nxrt_obj_unref_locked(&k->obj);
    kunlock();
    if (nxrt_ipc_pending) nxrt_ipc_drain();
}

uint32_t nxrt_ipc_connect_named_port(const char *name) {
    if (!strcmp(name, "sm:")) {
        NxrtService *s = nxrt_service_lookup("sm:");
        return session_make(s, NULL);
    }
    LOG("[ipc] ConnectToNamedPort('%s') unsupported\n", name);
    return 0;
}

// Reboot, kernel lock held, threads stopped. Sessions die with the handle table (nxrt_handle_reset_locked, next):
// their services are not released (no hook may run under the lock, and the reset hooks have already dropped the
// port's per-boot state); queued releases of this boot are dropped too.
void nxrt_ipc_reset_locked(void) {
    dropping = true;
    pthread_mutex_lock(&relq_lock);
    Rel *r = relq;
    relq = NULL;
    nxrt_ipc_pending = 0;
    pthread_mutex_unlock(&relq_lock);
    while (r) {
        Rel *n = r->next;
        if (r->s) nxrt_service_release_later_locked(r->s);
        if (r->d) nxrt_domain_release_slots_later_locked(r->d);
        free(r);
        r = n;
    }
}
void nxrt_ipc_reset_done_locked(void) { dropping = false; }
