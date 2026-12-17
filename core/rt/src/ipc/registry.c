// The service registry. A name is looked up in this order (CONTRACTS 7): the port's table (NxrtConfig.services),
// the port's linker-section entries (NXRT_SERVICE), the library's own services (sm:), the object providers
// (the sys-host bridge), then the logging stub, or a fatal error with the IPC_STRICT knob.
// SPDX-License-Identifier: MIT
#include "ipc_internal.h"

#if defined(__linux__) || defined(__FreeBSD__)
extern const NxrtServiceDef __start_nxrt_services[] __attribute__((weak));   // (ELF: the linker defines them when
extern const NxrtServiceDef __stop_nxrt_services[] __attribute__((weak));    //  any object has the section)
#elif defined(__APPLE__)
extern const NxrtServiceDef __start_nxrt_services[] __asm__("section$start$__DATA$__nxrt_svcs");
extern const NxrtServiceDef __stop_nxrt_services[] __asm__("section$end$__DATA$__nxrt_svcs");
#else
// PE/COFF: .nxsvc$a < .nxsvc$m (entries) < .nxsvc$z (the linker sorts by the text after '$')
__attribute__((section(".nxsvc$a"), used)) static const NxrtServiceDef __start_nxrt_services[1];
__attribute__((section(".nxsvc$z"), used)) static const NxrtServiceDef __stop_nxrt_services[1];
#endif

#define MAX_PROVIDERS 4
static NxrtProvider providers[MAX_PROVIDERS];
static int nproviders;
static pthread_mutex_t prov_lock = PTHREAD_MUTEX_INITIALIZER;

void nxrt_ipc_init(void) { nxrt_k.knob.ipc_strict = nxrt_env("NXGLUE_DEBUG_TEST:ipc_strict") && strcmp(nxrt_env("NXGLUE_DEBUG_TEST:ipc_strict"), "0"); }

void nxrt_ipc_shutdown(void) {
    pthread_mutex_lock(&prov_lock);
    __atomic_store_n(&nproviders, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&prov_lock);
}

NxrtErr nxrt_ipc_add_provider(const NxrtProvider *p) {
    if (!p || p->size < offsetof(NxrtProvider, release) + sizeof p->release || !p->open || !p->request) return NXRT_E_ARG;
    if (!NXGLUE_ABI_OK(p->abi)) return NXRT_E_ARG;   // (the one library version, S2L F2)
    pthread_mutex_lock(&prov_lock);
    NxrtErr e = NXRT_OK;
    if (nproviders == MAX_PROVIDERS) e = NXRT_E_NOMEM;
    else {
        NxrtProvider *d = &providers[nproviders];
        memset(d, 0, sizeof *d);
        memcpy(d, p, p->size < sizeof *d ? p->size : sizeof *d);
        __atomic_store_n(&nproviders, nproviders + 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&prov_lock);
    return e;
}

void nxrt_ipc_providers_reset(void) {
    int n = __atomic_load_n(&nproviders, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (providers[i].reset) providers[i].reset(providers[i].ctx);
}

NxrtService *nxrt_service_new(const char *name, NxrtServiceFn fn, void *state) {
    NxrtService *s = calloc(1, sizeof *s);
    if (!s || !(s->name = strdup(name ? name : "?"))) FATAL("out of memory (service)\n");
    s->handler = fn;
    s->state = state;
    // refs 0: each session and domain slot it goes into holds one (as every port's ipc.c counted)
    return s;
}

static void provider_fwd(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) { s->provider->request(s->provider->ctx, s, req, resp); }

NxrtService *nxrt_provider_object(const NxrtService *parent, uint32_t object, const char *name) {
    if (!parent || !parent->provider || !object) return NULL;
    NxrtService *s = nxrt_service_new(name, provider_fwd, NULL);
    s->provider = parent->provider;
    s->object = object;
    s->flags = 1;   // (SVC_LIB_FREES)
    return s;
}

void nxrt_ipc_stub(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) {
    LOG("[ipc] STUB %s cmd %u (in %u bytes, x%d a%d b%d c%d) -> ok\n", s->name, req->cmd, req->data_size, req->nx, req->na,
        req->nb, req->nc);
    resp->result = 0;
    nxrt_resp_size(resp, 0x40);   // zeroed outputs
}

static const NxrtServiceDef *find(const NxrtServiceDef *d, const NxrtServiceDef *end, const char *name) {
    for (; d < end; d++)
        if (d->name && d->handler && !strcmp(d->name, name)) return d;
    return NULL;
}

// "Served by" (dup_check, "all library methods executed, never local copies in ports"): the first lookup
// of each name logs who answers it, `[sm] GetService <name> -> port table | port section | core/rt | provider <name> |
// stub`, and a port entry that hides a provider's service gets one WARN (the port is looked up first, so its copy wins).
// Once per name per process (the names of a boot are a few dozen; past the table the lines stop).
#define SEEN_MAX 256
static char seen_names[SEEN_MAX][16];
static int nseen;
static pthread_mutex_t seen_lock = PTHREAD_MUTEX_INITIALIZER;
static bool first_lookup(const char *name) {
    bool first = false;
    pthread_mutex_lock(&seen_lock);
    int i = 0;
    while (i < nseen && strncmp(seen_names[i], name, sizeof seen_names[i] - 1)) i++;
    if (i == nseen && nseen < SEEN_MAX) {
        snprintf(seen_names[nseen++], sizeof seen_names[0], "%s", name);
        first = true;
    }
    pthread_mutex_unlock(&seen_lock);
    return first;
}
static void served_by_port(const char *name, const char *where) {
    LOG("[sm] GetService %s -> %s\n", name, where);
    int n = __atomic_load_n(&nproviders, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {   // (probe: open, and release at once; providers' open has no other effect)
        uint32_t obj = providers[i].open(providers[i].ctx, name);
        if (!obj) continue;
        if (providers[i].release) providers[i].release(providers[i].ctx, obj);
        LOG("[sm] WARN %s: the %s shadows provider %s (the port's copy answers, not the library)\n", name, where,
            providers[i].name ? providers[i].name : "?");
    }
}

NxrtService *nxrt_service_lookup(const char *name) {
    const NxrtConfig *c = &nxrt_k.cfg;
    bool first = first_lookup(name);
    const char *where = "port table";
    const NxrtServiceDef *d = c->services ? find(c->services, c->services + c->nservices, name) : NULL;
    if (!d) {
        const NxrtServiceDef *a = __start_nxrt_services, *b = __stop_nxrt_services;
        __asm__("" : "+r"(a), "+r"(b));   // (separate objects: keep the compiler from reasoning about them)
        if (a && b) d = find(a, b, name);
        where = "port section";
    }
    if (!d && !strcmp(name, nxrt_ipc_sm_def.name)) {
        d = &nxrt_ipc_sm_def;
        if (first) LOG("[sm] GetService %s -> core/rt\n", name);
        first = false;
    }
    if (d) {
        if (first) served_by_port(name, where);
        return nxrt_service_new(name, d->handler, NULL);
    }
    int n = __atomic_load_n(&nproviders, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) {
        uint32_t obj = providers[i].open(providers[i].ctx, name);
        if (!obj) continue;
        if (first) LOG("[sm] GetService %s -> provider %s\n", name, providers[i].name ? providers[i].name : "?");
        NxrtService *s = nxrt_service_new(name, provider_fwd, NULL);
        s->provider = &providers[i];
        s->object = obj;
        s->flags = 1;
        return s;
    }
    if (first) LOG("[sm] GetService %s -> stub\n", name);
    if (nxrt_k.knob.ipc_strict) FATAL("[ipc] no implementation for service '%s' (IPC_STRICT)\n", name);
    LOG("[ipc] no HLE implementation for service '%s', using logging stub\n", name);
    COUNT(n_ipc_stubbed);
    return nxrt_service_new(name, nxrt_ipc_stub, NULL);
}

void nxrt_ipc_return_object(NxrtIpcResp *resp, NxrtService *s) {   // (the session or slot made for it takes the reference)
    if (!s) return;
    if (resp->nobjects >= NXRT_IPC_MAX_OBJECTS) {
        LOG("[ipc] more than %d objects in one response: %s dropped\n", NXRT_IPC_MAX_OBJECTS, s->name);
        COUNT(n_ipc_limit);
        return;
    }
    resp->objects[resp->nobjects++] = s;
}
