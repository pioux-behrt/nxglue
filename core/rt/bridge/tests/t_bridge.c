// The sys-host bridge against a fake sys-host: open, request, release; the field-by-field copy both ways; the host
// table on the kernel; events signalled from a foreign thread across reboots (H12).
// SPDX-License-Identifier: MIT
#include "th.h"   // (first: it sets _GNU_SOURCE)
#include <pthread.h>
#include <stdatomic.h>
#include "nxglue_rt.h"
#include "nxglue_rt_testing.h"
#include "nxglue_rt_bridge.h"
#include "fake_syshost.h"

#define W (&nxrt_tw)
#define G(off) ((uint64_t)(uintptr_t)W->base + (off))
#define MSG G(0x7010000)
static uint64_t x[8];
static uint64_t svc(uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) { return nxrt_test_svc(x, imm, a0, a1, a2, a3, 0, 0); }
static uint32_t *M(void) { return (uint32_t *)(uintptr_t)MSG; }
static void cmif(uint32_t cmd, const uint32_t *data, int n) {
    uint32_t *m = M();
    memset(m, 0, 0x100);
    m[0] = 4;
    m[1] = (uint32_t)(8 + n);
    memcpy(m + 4, "SFCI", 4); m[6] = cmd;
    for (int i = 0; i < n; i++) m[8 + i] = data[i];
}
static uint64_t ipc(uint32_t h) { return svc(0x22, MSG, 0x100, h, 0); }

static int before_calls;
static char before_obj[32];
static void before(void *ctx, SyshostInstance *inst, const char *obj, uint32_t cmd) {
    (void)cmd;
    CHECK_EQ((uintptr_t)ctx, 0xB0);
    CHECK(inst == nxrt_bridge_hos());
    before_calls++;
    snprintf(before_obj, sizeof before_obj, "%s", obj);
}
static void boot(void) {
    CHECK(nxrt_test_world(0));
    CHECK_EQ(nxrt_init(&W->config), NXRT_OK);
    NxrtHosBridgeConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI, c.settings_prefix = "TEST";
    c.ctx = (void *)0xB0, c.before_request = before;
    c.services = "acc,nfp", c.nfp = 1;   // (ABI 5: the port profile values reach sys-host once)
    CHECK_EQ(nxrt_bridge_hos_init(&c), NXRT_OK);
    CHECK_EQ(nxrt_bridge_hos_init(&c), NXRT_E_STATE);
    CHECK_EQ(fake_hos.creates, 1);
    CHECK_EQ(fake_hos.selects, 1);
    CHECK(!strcmp(fake_hos.services, "acc,nfp"));
    CHECK_EQ(fake_hos.nfp_setups, 1);
    CHECK_EQ(fake_hos.nfp_enable, 1);
    CHECK(!strcmp(fake_hos.cfg.settings_prefix, "TEST"));
}
static uint32_t open_service(const char *name) {
    static const char sm[] = "sm:";
    memcpy((void *)(uintptr_t)G(0x7011000), sm, sizeof sm);
    CHECK_EQ(svc(0x1F, 0, G(0x7011000), 0, 0), 0);
    uint32_t smh = (uint32_t)x[1];
    uint32_t d[2] = {0, 0};
    memcpy(d, name, strlen(name));
    cmif(1, d, 2);
    CHECK_EQ(ipc(smh), 0);
    return M()[3];
}

static void t_open_request_release(void) {
    boot();
    uint32_t h = open_service("audren:u");
    CHECK_EQ(fake_hos.opens, 1);
    cmif(0, NULL, 0);   // a new object: IAudioRenderer
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[2], 1u << 5);
    uint32_t r = M()[3];
    uint32_t d[3] = {1, 2, 3};
    cmif(2, d, 3);
    CHECK_EQ(ipc(r), 0);
    CHECK(!strcmp(before_obj, "IAudioRenderer"));
    CHECK_EQ(M()[2], 1u << 5);
    CHECK_EQ(M()[3], 0x77);
    CHECK_EQ(M()[6], 0x1A);
    CHECK_EQ(M()[8], 1); CHECK_EQ(M()[10], 3);
    cmif(3, NULL, 0);   // sys-host answers an error: the guest sees ok (as the ports' adapters did)
    CHECK_EQ(ipc(r), 0);
    CHECK_EQ(M()[6], 0);
    CHECK(strstr(W->log, "SYSHOST_E_UNIMPLEMENTED (answered ok)"));
    CHECK_EQ(svc(0x16, r, 0, 0, 0), 0);
    CHECK_EQ(fake_hos.released[2], 1);
    CHECK_EQ(svc(0x16, h, 0, 0, 0), 0);
    CHECK_EQ(fake_hos.released[1], 1);
    CHECK(before_calls >= 3);
    nxrt_bridge_hos_shutdown();
    CHECK_EQ(fake_hos.destroys, 1);
}

static void t_field_copy(void) {   // every request field reaches sys-host, every response field comes back
    boot();
    NxrtService *s = nxrt_service_lookup("audout:u");
    CHECK(s && s->provider && s->object == 1);
    uint8_t data[24];
    for (int i = 0; i < 24; i++) data[i] = (uint8_t)(i * 7);
    NxrtIpcReq q;
    memset(&q, 0, sizeof q);
    q.size = sizeof q, q.type = 6, q.cmd = 2, q.data = data, q.data_size = 24, q.pid = 0x1122334455ull;
    q.ncopy = 3, q.nmove = 2;
    for (int i = 0; i < 8; i++) {
        q.copy_handles[i] = 0x200 + i, q.move_handles[i] = 0x300 + i;
        q.x[i] = (NxrtIpcBuf){0x1000 + i, 10 + i}, q.a[i] = (NxrtIpcBuf){0x2000 + i, 20 + i};
        q.b[i] = (NxrtIpcBuf){0x3000 + i, 30 + i}, q.c[i] = (NxrtIpcBuf){0x4000 + i, 40 + i};
    }
    q.nx = 1, q.na = 2, q.nb = 3, q.nc = 4;
    NxrtIpcResp r;
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    s->handler(s, &q, &r);
    const SyshostReq *h = &fake_hos.last_req;
    CHECK_EQ(h->type, 6); CHECK_EQ(h->cmd, 2); CHECK_EQ(h->data_size, 24); CHECK_EQ(h->pid, 0x1122334455ull);
    CHECK(!memcmp(h->data, data, 24));
    CHECK_EQ(h->ncopy, 3); CHECK_EQ(h->nmove, 2);
    CHECK(!memcmp(h->copy_handles, q.copy_handles, sizeof q.copy_handles));
    CHECK(!memcmp(h->move_handles, q.move_handles, sizeof q.move_handles));
    CHECK_EQ(h->nx, 1); CHECK_EQ(h->na, 2); CHECK_EQ(h->nb, 3); CHECK_EQ(h->nc, 4);
    for (int i = 0; i < 4; i++) {
        if (i < 1) { CHECK_EQ(h->x[i].addr, q.x[i].addr); CHECK_EQ(h->x[i].size, q.x[i].size); }
        if (i < 2) { CHECK_EQ(h->a[i].addr, q.a[i].addr); CHECK_EQ(h->a[i].size, q.a[i].size); }
        if (i < 3) { CHECK_EQ(h->b[i].addr, q.b[i].addr); CHECK_EQ(h->b[i].size, q.b[i].size); }
        CHECK_EQ(h->c[i].addr, q.c[i].addr); CHECK_EQ(h->c[i].size, q.c[i].size);
    }
    CHECK_EQ(h->x[1].addr, 0); CHECK_EQ(h->a[2].size, 0);   // (only the counted descriptors)
    CHECK_EQ(r.result, 0x1A); CHECK_EQ(r.data_size, 24); CHECK(!memcmp(r.data, data, 24));
    CHECK_EQ(r.nmove, 1); CHECK_EQ(r.move_handles[0], 0x77); CHECK_EQ(r.ncopy, 0); CHECK_EQ(r.nobjects, 0);
    q.cmd = 0;   // a new object comes back as a provider object of the same provider
    memset(&r, 0, sizeof r);
    r.size = sizeof r;
    s->handler(s, &q, &r);
    CHECK_EQ(r.nobjects, 1);
    CHECK(r.objects[0]->provider == s->provider);
    CHECK_EQ(r.objects[0]->object, 2);
    CHECK(!strcmp(r.objects[0]->name, "IAudioOut"));
}

// WaitSynchronization(handles, 1, timeout 0) on a guest thread (a C function on the fake CPU)
static uint32_t *wait_hs;
static atomic_ullong wait_result;
static atomic_int wait_done;
static void wait_body(NxrtTestCtx *c) {
    (void)c;
    uint64_t y[8];
    atomic_store(&wait_result, nxrt_test_svc(y, 0x18, 0, (uint64_t)(uintptr_t)wait_hs, 1, 0, 0, 0));
    atomic_store(&wait_done, 1);
}
static uint64_t guest_wait0(uint32_t *hs) {
    void (*e)(NxrtTestCtx *) = wait_body;
    uint64_t entry;
    memcpy(&entry, &e, sizeof entry);
    wait_hs = hs;
    atomic_store(&wait_done, 0);
    uint64_t y[8];
    CHECK_EQ(nxrt_test_svc(y, 0x08, 0, entry, 0, G(0x6010000), 44, 0), 0);
    uint32_t th = (uint32_t)y[1];
    CHECK_EQ(svc(0x09, th, 0, 0, 0), 0);
    for (int i = 0; i < 4000 && !atomic_load(&wait_done); i++) usleep(500);
    CHECK(atomic_load(&wait_done));
    usleep(2000);
    CHECK_EQ(svc(0x16, th, 0, 0, 0), 0);
    return atomic_load(&wait_result);
}

static void t_host_table(void) {
    boot();
    const SyshostHost *h = &fake_hos.host;
    uint64_t ga = 0;
    void *p = h->guest_alloc(h->ctx, 100, 0x1000, &ga);
    CHECK(p && ga && !(ga & 0xFFF));
    CHECK(ga >= W->layout.hle_heap && ga + 100 <= W->layout.hle_heap + W->layout.hle_heap_size);
    CHECK(h->g2h(h->ctx, ga, 100, 1) == p);
    CHECK(h->g2h(h->ctx, 0, 1, 0) == NULL);
    uint64_t a, sz;
    CHECK_EQ(h->tmem_resolve(h->ctx, 0x999, &a, &sz), SYSHOST_E_NOT_FOUND);
    CHECK(h->log && h->fatal && h->event_signal && h->event_clear && h->block_begin && h->block_end && h->thread_name);
    // an event: sys-host signals it, the guest's WaitSynchronization sees it; clear resets it
    uint32_t rd = 0, id = h->event_create(h->ctx, &rd);
    CHECK(id == 1 && rd >= 0x101);
    uint32_t *hs = (uint32_t *)(uintptr_t)G(0x7012000);
    hs[0] = rd;
    CHECK_EQ(guest_wait0(hs), NXRT_R_TIMEOUT);
    h->event_signal(h->ctx, id);
    CHECK_EQ(guest_wait0(hs), 0);
    h->event_clear(h->ctx, id);
    CHECK_EQ(guest_wait0(hs), NXRT_R_TIMEOUT);
    h->event_signal(h->ctx, 999);   // (no such id: nothing)
    CHECK(nxrt_stop_threads(NULL));   // (join the waiters)
}

static atomic_int stop_sig;
static void *signaller(void *arg) {
    (void)arg;
    while (!atomic_load(&stop_sig)) {
        uint32_t n = __atomic_load_n(&fake_hos.nevents, __ATOMIC_SEQ_CST);
        for (uint32_t i = 0; i < n && i < 16; i++) fake_hos.host.event_signal(fake_hos.host.ctx, fake_hos.events[i]);
        fake_hos.host.event_signal(fake_hos.host.ctx, 1);
    }
    return NULL;
}
static void t_events_across_reboots(void) {   // H12: a sys-host timer thread signals while the game is torn down
    boot();
    pthread_t th;
    pthread_create(&th, NULL, signaller, NULL);
    for (int round = 0; round < 50; round++) {
        uint32_t h = open_service("audren:u");
        for (int k = 0; k < 3; k++) {
            cmif(1, NULL, 0);
            CHECK_EQ(ipc(h), 0);
            CHECK_EQ(M()[2], 1u << 1);   // one copy handle: the event's readable side
        }
        nxrt_teardown(NULL);
        CHECK_EQ(fake_hos.resets, round + 1);
    }
    atomic_store(&stop_sig, 1);
    pthread_join(th, NULL);
    NxrtStats s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s;
    nxrt_stats(&s);
    CHECK_EQ(s.handles_live, 0);
    CHECK_EQ(s.sessions_live, 0);
}

static int mapped;
static void on_map(void *user, void *host, uint64_t size) { CHECK_EQ((uintptr_t)user, 0x5E); CHECK(host && size == 0x4000); memset(host, 0xAB, 16); mapped++; }
static void t_shared_memory(void) {
    boot();
    const SyshostHost *h = &fake_hos.host;
    uint32_t sh = h->shmem_create(h->ctx, 0x4000, on_map, (void *)0x5E);
    CHECK(sh >= 0x101);
    uint64_t at = W->layout.alias_base;
    CHECK_EQ(svc(0x13, sh, at, 0x4000, 3), 0);   // MapSharedMemory
    CHECK_EQ(mapped, 1);
    CHECK_EQ(*(uint8_t *)(uintptr_t)at, 0xAB);
    nxrt_teardown(NULL);   // (released with the boot)
}

static void t_sync_table(void) {   // hos.c gives sys-host the kernel's sync services (bridge/sync.c) at init
    boot();
    CHECK(fake_sync_sets >= 1);
    CHECK_EQ(fake_sync.size, sizeof(SyshostSync));
    CHECK(fake_sync.arb_lock && fake_sync.arb_unlock && fake_sync.wait_key && fake_sync.signal_key && fake_sync.wait_addr);
    CHECK(fake_sync.signal_addr && fake_sync.wait_sync && fake_sync.sleep && fake_sync.ticks && fake_sync.cur_tls && fake_sync.cur_thread_handle);
    uint64_t t0 = fake_sync.ticks(fake_sync.ctx), t1 = nxrt_ticks();
    CHECK(t1 >= t0 && t1 - t0 < 19200000u);
    EXPECT_EQ(fake_sync.cur_tls(fake_sync.ctx), 0);   // (not a guest thread)
    CHECK(nxrt_stop_threads(NULL));
}
static void t_sdk_rows(void) {   // the bridge registers sys-host's SDK rows with core/rt, the env on its host table
    boot();
    const void *env = NULL;
    const NxrtSdkRow *r = nxrt_sdk_find(nxrt_sdk_hash("_ZN4fake3addEii"), &env);
    CHECK(r && !strcmp(r->sig, "ii>i") && !strcmp(r->family, "util"));
    const NxSdkEnv *e = env;
    CHECK(e && e->size == sizeof *e && e->g2h == fake_hos.host.g2h && e->lib == nxrt_bridge_hos());
    CHECK_EQ(((int32_t (*)(const NxSdkEnv *, uint64_t, uint64_t))r->fn)(e, 40, 2), 42);
    CHECK(nxrt_stop_threads(NULL));
}
static void t_fault_note(void) {   // sys-host's crash handler gets core/rt's fiber guard-page note; shutdown takes it back
    boot();
    CHECK(fake_hos.fault_note == nxrt_fiber_fault_note);
    CHECK(!fake_hos.fault_note(0x10));   // (no fiber running: not a guard page)
    CHECK(nxrt_stop_threads(NULL));
    nxrt_bridge_hos_shutdown();
    CHECK(fake_hos.fault_note == NULL);
}
uint64_t nxrt_bridge__events_live(void);   // (bridge_internal.h)
// census 11-27 #10: the event table (1024) reuses the slots of events the guest closed; a stale id finds nothing
static void t_event_ids(void) {
    boot();
    const SyshostHost *h = &fake_hos.host;
    static uint32_t id[1024], rd[1024];
    for (int i = 0; i < 1024; i++) { id[i] = h->event_create(h->ctx, &rd[i]); CHECK_EQ(id[i], (uint32_t)i + 1); }   // (ids as before)
    uint32_t r = 0;
    CHECK_EQ(h->event_create(h->ctx, &r), 0);   // full, every readable handle still open: refused, as before
    nxrt_handle_close(r);
    for (int i = 0; i < 10; i++) CHECK_EQ(nxrt_handle_close(rd[i]), 0);   // the guest closes ten
    uint32_t nid = h->event_create(h->ctx, &r);
    CHECK(nid && nid % 2048 >= 1 && nid % 2048 <= 10 && nid > 1024);   // a freed slot, a new generation
    CHECK_EQ(nxrt_bridge__events_live(), 1024 - 10 + 1);
    uint32_t *hs = (uint32_t *)(uintptr_t)G(0x7012000);
    hs[0] = r;
    h->event_signal(h->ctx, nid % 2048);   // (the slot's old id: nothing)
    CHECK_EQ(guest_wait0(hs), NXRT_R_TIMEOUT);
    h->event_signal(h->ctx, nid);
    CHECK_EQ(guest_wait0(hs), 0);
    CHECK_EQ(nxrt_handle_close(r), 0);
    // a long session: 5000 more creates, each closed by the guest before the next; the table never stays full
    for (int k = 0; k < 5000; k++) {
        uint32_t x2 = 0, n2 = h->event_create(h->ctx, &x2);
        CHECK(n2 != 0);
        CHECK_EQ(nxrt_handle_close(x2), 0);
    }
    CHECK(nxrt_bridge__events_live() <= 1024);
    // shared memory (64): the same, for blocks the guest closed
    uint32_t sh[64];
    for (int i = 0; i < 64; i++) { sh[i] = h->shmem_create(h->ctx, 0x1000, NULL, NULL); CHECK(sh[i] != 0); }
    CHECK_EQ(h->shmem_create(h->ctx, 0x1000, NULL, NULL), 0);   // full, all open
    CHECK_EQ(nxrt_handle_close(sh[3]), 0);
    CHECK(h->shmem_create(h->ctx, 0x1000, NULL, NULL) != 0);
    CHECK(nxrt_stop_threads(NULL));
    nxrt_teardown(NULL);
}

static const th_case cases[] = {
    TH_CASE(t_open_request_release, "CONTRACTS 7 providers: sys-host"),
    TH_CASE(t_field_copy, "CONTRACTS 7 bridge copy"),
    TH_CASE(t_host_table, "CONTRACTS 7 bridge host table"),
    TH_CASE(t_events_across_reboots, "H12"),
    TH_CASE(t_shared_memory, "CONTRACTS 7 bridge shared memory"),
    TH_CASE(t_event_ids, "CONTRACTS 7 bridge host table: event / shared memory ids reused (census 11-27 #10)"),
    TH_CASE(t_sdk_rows, "CONTRACTS 9 SDK rows (bridge)"),
    TH_CASE(t_fault_note, "CONTRACTS 10 fibers (bridge: sys-host fault note)"),
    TH_CASE(t_sync_table, "sys-host CONTRACTS 4.9 SyshostSync (bridge)"),
};
TH_MAIN(cases)
