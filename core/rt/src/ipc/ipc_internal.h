// core/rt IPC private declarations: sessions, domains, the registry. Not installed; nothing here is ABI.
// Locks (CONTRACTS 7): the kernel lock guards the handle table only; a domain has its own lock (its clones share it);
// the release queue has a leaf lock. No handler, on_close or provider call runs with any of them held.
// SPDX-License-Identifier: MIT
#pragma once
#include "../kernel/internal.h"

typedef struct Domain {
    pthread_mutex_t lock;
    int refs;                                    // sessions sharing it (atomic)
    NxrtService *objs[NXRT_IPC_DOMAIN_SLOTS];    // ids 1..255 (slot 0 unused)
} Domain;

typedef struct Session {
    KObject obj;                                 // KOBJ_SESSION
    NxrtService *svc;                            // its reference (atomic; NULL once a close message released it)
    NxrtService *named;                          // (for log lines after a close)
    Domain *domain;                              // (atomic; set once by ConvertCurrentObjectToDomain, shared by clones)
} Session;

// session.c
Session *nxrt_session_get(uint32_t handle);      // a reference held for the request (NULL: not a session handle)
void nxrt_session_put(Session *s);
uint32_t nxrt_session_new_shared(NxrtService *svc, Domain *d);   // a clone (d may be NULL)
void nxrt_service_ref(NxrtService *s);
void nxrt_service_release(NxrtService *s);       // no lock held: on_close / the provider's release run here
void nxrt_service_release_later_locked(NxrtService *s);   // kernel lock held: queued for nxrt_ipc_drain
void nxrt_domain_release_slots_later_locked(Domain *d);

// domain.c
Domain *nxrt_domain_new(NxrtService *root);      // root in slot 1 (one more reference)
void nxrt_domain_ref(Domain *d);
void nxrt_domain_unref_locked(Domain *d);        // the last: every slot released later (kernel lock held)
NxrtService *nxrt_domain_get(Domain *d, uint32_t id);    // a reference held (NULL: empty or out of range)
int nxrt_domain_add(Domain *d, NxrtService *s);  // the new id (the slot takes a reference), 0: full
void nxrt_domain_close(Domain *d, uint32_t id);

// registry.c
NxrtService *nxrt_ipc_registry_lookup(const char *name);
void nxrt_ipc_stub(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp);
extern const NxrtServiceDef nxrt_ipc_sm_def;

// codec_tipc.c
uint32_t nxrt_ipc_tipc(Session *sess, uint32_t *msg, uint32_t cap_words, NxrtIpcReq *req, uint32_t *raw, uint32_t raw_words);
// codec_cmif.c: objects of a response that are not domain objects become sessions (move handles)
bool nxrt_ipc_objects_to_handles(NxrtIpcResp *resp, const char *who);
