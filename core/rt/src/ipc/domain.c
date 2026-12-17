// Domains: one session carrying many service objects by id (1..255). Clones of a domain session share it, so it
// has its own lock and a count of the sessions on it. A full domain answers a result code (every port's copy wrote
// past the end of its 256-entry table).
// SPDX-License-Identifier: MIT
#include "ipc_internal.h"

Domain *nxrt_domain_new(NxrtService *root) {
    Domain *d = calloc(1, sizeof *d);
    if (!d) FATAL("out of memory (ipc domain)\n");
    pthread_mutex_init(&d->lock, NULL);
    d->objs[1] = root;
    nxrt_service_ref(root);
    return d;
}

void nxrt_domain_ref(Domain *d) { __atomic_add_fetch(&d->refs, 1, __ATOMIC_SEQ_CST); }

void nxrt_domain_unref_locked(Domain *d) {
    if (__atomic_sub_fetch(&d->refs, 1, __ATOMIC_SEQ_CST) == 0) nxrt_domain_release_slots_later_locked(d);
}

NxrtService *nxrt_domain_get(Domain *d, uint32_t id) {
    if (!id || id >= NXRT_IPC_DOMAIN_SLOTS) return NULL;
    pthread_mutex_lock(&d->lock);
    NxrtService *s = d->objs[id];
    nxrt_service_ref(s);
    pthread_mutex_unlock(&d->lock);
    return s;
}

int nxrt_domain_add(Domain *d, NxrtService *s) {
    pthread_mutex_lock(&d->lock);
    int id = 1;
    while (id < NXRT_IPC_DOMAIN_SLOTS && d->objs[id]) id++;   // (the lowest free id: what every port's copy gave)
    if (id < NXRT_IPC_DOMAIN_SLOTS) {
        d->objs[id] = s;
        nxrt_service_ref(s);
    } else id = 0;
    pthread_mutex_unlock(&d->lock);
    return id;
}

void nxrt_domain_close(Domain *d, uint32_t id) {
    if (!id || id >= NXRT_IPC_DOMAIN_SLOTS) return;
    pthread_mutex_lock(&d->lock);
    NxrtService *s = d->objs[id];
    d->objs[id] = NULL;
    pthread_mutex_unlock(&d->lock);
    if (s) nxrt_service_release(s);
}
