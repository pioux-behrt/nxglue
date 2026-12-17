// IPC: golden message bytes (CMIF request, control, domain, clone, close, TIPC), the limits, the registry order,
// provider objects, 300 domain objects (H7), the stub and strict mode, sessions across a reset.
// SPDX-License-Identifier: MIT
#include "tk.h"

#define MSG G(SCRATCH + 0x10000)          // a 16-aligned message buffer in the window (SVC 0x22)
static uint32_t *M(void) { return (uint32_t *)(uintptr_t)MSG; }
static uint64_t ipc(uint32_t h) { return svc(0x22, MSG, 0x100, h, 0); }   // SendSyncRequestWithUserBuffer

// A CMIF request: type, command, data words; the raw area as the SDK lays it out (16 bytes of padding room, SFCI).
static void cmif(uint32_t type, uint32_t cmd, const uint32_t *data, int ndata) {
    uint32_t *m = M();
    memset(m, 0xEE, 0x100);
    m[0] = type;
    m[1] = (uint32_t)(4 + 4 + ndata);   // raw words: padding 4 + SFCI 4 + data
    uint32_t *p = m + 4;                 // (m + 2 rounded up to 16 bytes)
    memcpy(p, "SFCI", 4); p[1] = 0; p[2] = cmd; p[3] = 0;
    for (int i = 0; i < ndata; i++) p[4 + i] = data[i];
}
// A domain request on object obj (dcmd 1 = send, 2 = close).
static void dom(uint32_t dcmd, uint32_t obj, uint32_t cmd, const uint32_t *data, int ndata) {
    uint32_t *m = M();
    memset(m, 0xEE, 0x100);
    m[0] = 4;
    m[1] = (uint32_t)(4 + 4 + 4 + ndata);
    uint32_t *p = m + 4;
    p[0] = dcmd | 0u << 8 | (uint32_t)(16 + 4 * ndata) << 16; p[1] = obj; p[2] = 0; p[3] = 0;
    memcpy(p + 4, "SFCI", 4); p[5] = 0; p[6] = cmd; p[7] = 0;
    for (int i = 0; i < ndata; i++) p[8 + i] = data[i];
}
static void expect_words(const uint32_t *want, int n) {
    for (int i = 0; i < n; i++)
        if (M()[i] != want[i]) { fprintf(stdout, "    word %d: %08x, want %08x\n", i, M()[i], want[i]); CHECK(0); }
}

// ---- the port's services
static _Atomic int closes, children_made;
static void close_count(NxrtService *s) { (void)s; atomic_fetch_add(&closes, 1); }
static void tst_handler(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) {
    switch (req->cmd) {
    case 7:   // echo + 1, result 0
        for (uint32_t i = 0; i < req->data_size / 4 && i < 4; i++) ((uint32_t *)resp->data)[i] = ((const uint32_t *)req->data)[i] + 1;
        nxrt_resp_size(resp, req->data_size < 16 ? req->data_size : 16);
        break;
    case 8: {   // a new object
        NxrtService *c = nxrt_service_new("tst-child", tst_handler, NULL);
        c->on_close = close_count;
        atomic_fetch_add(&children_made, 1);
        nxrt_ipc_return_object(resp, c);
        break;
    }
    case 9:   // a copy handle and a result code
        resp->copy_handles[resp->ncopy++] = 0x1234;
        resp->result = 0x2A2;
        break;
    case 10:   // too much data for the message buffer
        memset(resp->data, 0x5A, NXRT_IPC_MAX_DATA);
        nxrt_resp_size(resp, NXRT_IPC_MAX_DATA);
        break;
    default:
        (void)s;
    }
}
static void ovr_handler(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) { (void)s, (void)req; resp->result = 0x77; }
NXRT_SERVICE("sec:", sec_handler) { (void)s, (void)req; resp->result = 0x55; }

static const NxrtServiceDef port_table[] = {{"tst:", tst_handler}, {"sec2:", ovr_handler}, {"shd:", ovr_handler}};
static void boot_ipc(void) {
    tk_world(0);
    W->config.services = port_table;
    W->config.nservices = 3;
    tk_init();
}
static uint32_t sm_open(void) {
    static const char name[] = "sm:";
    char *g = (char *)(uintptr_t)G(SCRATCH + 0x11000);
    memcpy(g, name, sizeof name);
    CHECK_EQ(svc(0x1F, 0, (uint64_t)(uintptr_t)g, 0, 0), 0);
    return (uint32_t)tk_x[1];
}
static uint32_t get_service(uint32_t sm, const char *name) {
    uint32_t d[2] = {0, 0};
    memcpy(d, name, strlen(name));
    cmif(4, 1, d, 2);
    CHECK_EQ(ipc(sm), 0);
    CHECK_EQ(M()[1] & 0x80000000u, 0x80000000u);
    CHECK_EQ(M()[2], 1u << 5);
    return M()[3];
}

static void t_sm_get_service(void) {
    boot_ipc();
    uint32_t sm = sm_open();
    CHECK(sm >= 0x101);
    uint32_t h = get_service(sm, "tst:");
    // golden: type 0, raw 8 words + handles, one move handle; SFCO at the next 16 bytes, result 0, no data
    uint32_t want[] = {0, 0x80000008u, 1u << 5, h, 0x4F434653u, 0, 0, 0};
    expect_words(want, 8);
    CHECK_EQ(tk_stats().sessions_live, 2);
}

static void t_cmif_golden(void) {
    boot_ipc();
    uint32_t h = get_service(sm_open(), "tst:");
    uint32_t d[2] = {41, 99};
    cmif(4, 7, d, 2);
    CHECK_EQ(ipc(h), 0);
    uint32_t want[] = {0, 0x0000000Au, 0, 0, 0x4F434653u, 0, 0, 0, 42, 100};
    expect_words(want, 10);
    for (int i = 10; i < 64; i++) CHECK_EQ(M()[i], 0);   // (the rest of the first 0x100 bytes is zeroed)
    cmif(4, 9, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    uint32_t want9[] = {0, 0x80000008u, 1u << 1, 0x1234, 0x4F434653u, 0, 0x2A2, 0};
    expect_words(want9, 8);
    // QueryPointerBufferSize (control 3)
    cmif(5, 3, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    uint32_t want3[] = {0, 0x09, 0, 0, 0x4F434653u, 0, 0, 0, 0x8000};
    expect_words(want3, 9);
}

static void t_registry_order(void) {
    boot_ipc();
    uint32_t sm = sm_open();
    uint32_t h = get_service(sm, "sec:");   // the linker-section form
    cmif(4, 1, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[6], 0x55);
    h = get_service(sm, "sec2:");           // the config table
    cmif(4, 1, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[6], 0x77);
    CHECK_EQ(tk_stats().ipc_stubbed, 0);
    h = get_service(sm, "nope:");           // the logging stub: ok, 0x40 zero bytes
    cmif(4, 3, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[1], 4 + 16 + 4);
    CHECK_EQ(M()[6], 0);
    CHECK_EQ(tk_stats().ipc_stubbed, 1);
    CHECK(strstr(W->log, "STUB nope: cmd 3"));
}

static void t_strict(void) {
    pid_t p = fork();
    if (p == 0) {
        tk_world(0);
        nxrt_test_knob("NXGLUE_DEBUG_TEST:ipc_strict", "1");
        tk_init();
        (void)get_service(sm_open(), "nope:");
        _exit(0);   // (not reached: the lookup is fatal)
    }
    int st = 0;
    CHECK_EQ(waitpid(p, &st, 0), p);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT);
}

static void t_domain_and_clone(void) {
    boot_ipc();
    uint32_t h = get_service(sm_open(), "tst:");
    cmif(5, 0, NULL, 0);   // ConvertCurrentObjectToDomain -> object 1
    CHECK_EQ(ipc(h), 0);
    uint32_t want0[] = {0, 0x09, 0, 0, 0x4F434653u, 0, 0, 0, 1};
    expect_words(want0, 9);
    dom(1, 1, 8, NULL, 0);   // a new object in the domain: id 2
    CHECK_EQ(ipc(h), 0);
    // domain response: count 1 at the aligned start, then SFCO, then the ids after the data
    uint32_t want1[] = {0, 4 + 4 + 1 + 4, 0, 0, 1, 0, 0, 0, 0x4F434653u, 0, 0, 0, 2};
    expect_words(want1, 13);
    uint32_t d[1] = {5};
    dom(1, 2, 7, d, 1);
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[8], 0x4F434653u);
    CHECK_EQ(M()[12], 6);
    dom(1, 9, 7, d, 1);   // a missing object
    CHECK_EQ(ipc(h), NXRT_R_INVALID_HANDLE);
    cmif(5, 2, NULL, 0);   // CloneCurrentObject: shares the domain
    CHECK_EQ(ipc(h), 0);
    uint32_t c = M()[3];
    CHECK(c && c != h);
    dom(1, 2, 7, d, 1);
    CHECK_EQ(ipc(c), 0);
    CHECK_EQ(M()[12], 6);
    dom(2, 2, 0, NULL, 0);   // close object 2: its on_close
    CHECK_EQ(ipc(c), 0);
    CHECK_EQ(atomic_load(&closes), 1);
    dom(1, 2, 7, d, 1);
    CHECK_EQ(ipc(h), NXRT_R_INVALID_HANDLE);
    // a second child, then both sessions closed: the domain goes with the last, and its objects
    dom(1, 1, 8, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[12], 2);
    CHECK_EQ(svc(0x16, h, 0, 0, 0), 0);
    CHECK_EQ(atomic_load(&closes), 1);
    CHECK_EQ(svc(0x16, c, 0, 0, 0), 0);
    CHECK_EQ(atomic_load(&closes), 2);
}

static void t_domain_300(void) {   // H7: ids 1..255, then a result code; nothing written past the table
    boot_ipc();
    uint32_t h = get_service(sm_open(), "tst:");
    cmif(5, 0, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    int ok = 0, full = 0;
    for (int i = 0; i < 300; i++) {
        dom(1, 1, 8, NULL, 0);
        CHECK_EQ(ipc(h), 0);
        if (M()[10] == 0 && M()[4] == 1) { ok++; CHECK_EQ(M()[12], (uint32_t)(i + 2)); }
        else { full++; CHECK_EQ(M()[10], NXRT_R_OUT_OF_RESOURCE); CHECK_EQ(M()[4], 0); }
    }
    CHECK_EQ(ok, 254);
    CHECK_EQ(full, 46);
    CHECK_EQ(tk_stats().ipc_limit_errors, 46);
    CHECK_EQ(svc(0x16, h, 0, 0, 0), 0);   // the domain's 254 children + the root go
    CHECK_EQ(atomic_load(&closes), 254);
}

static void t_close_message(void) {
    boot_ipc();
    uint32_t sm = sm_open();
    uint32_t h = get_service(sm, "tst:");
    cmif(4, 8, NULL, 0);   // a child as a move handle
    CHECK_EQ(ipc(h), 0);
    uint32_t c = M()[3];
    CHECK_EQ(M()[2], 1u << 5);
    M()[0] = 2; M()[1] = 0;   // close message on the child: on_close now
    CHECK_EQ(ipc(c), 0);
    CHECK_EQ(atomic_load(&closes), 1);
    CHECK_EQ(svc(0x16, c, 0, 0, 0), 0);   // then the handle: not twice
    CHECK_EQ(atomic_load(&closes), 1);
    cmif(4, 8, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    c = M()[3];
    CHECK_EQ(svc(0x16, c, 0, 0, 0), 0);   // a handle closed with no close message: on_close too (after the lock)
    CHECK_EQ(atomic_load(&closes), 2);
    CHECK_EQ(ipc(c), NXRT_R_INVALID_HANDLE);
    CHECK_EQ(ipc(0x999), NXRT_R_INVALID_HANDLE);
}

static void t_tipc(void) {
    boot_ipc();
    uint32_t sm = sm_open();
    uint32_t *m = M();
    memset(m, 0xEE, 0x100);
    m[0] = 16 + 1;   // TIPC GetServiceHandle
    m[1] = 2;
    memcpy(m + 2, "tst:\0\0\0\0", 8);
    CHECK_EQ(ipc(sm), 0);
    uint32_t h = m[3];
    uint32_t want[] = {17, 0x80000001u, 1u << 5, h, 0};
    expect_words(want, 5);
    m[0] = 16 + 7; m[1] = 1; m[2] = 9;   // TIPC on a CMIF service: the handler sees cmd 7, data = raw words
    CHECK_EQ(ipc(h), 0);
    uint32_t want7[] = {23, 2, 0, 10};
    expect_words(want7, 4);
    m[0] = 15; m[1] = 0;   // TIPC close
    CHECK_EQ(ipc(h), 0);
}

static void t_limits(void) {
    boot_ipc();
    uint32_t h = get_service(sm_open(), "tst:");
    uint32_t base = (uint32_t)tk_stats().ipc_limit_errors;
    cmif(4, 7, NULL, 0);
    M()[0] |= 9u << 16;   // 9 X descriptors
    CHECK_EQ(ipc(h), NXRT_R_OUT_OF_RESOURCE);
    cmif(4, 7, NULL, 0);
    M()[1] |= 0x80000000u; M()[2] = 9u << 1;   // 9 copy handles
    CHECK_EQ(ipc(h), NXRT_R_OUT_OF_RESOURCE);
    cmif(4, 7, NULL, 0);
    M()[1] |= 15u << 10;   // 13 receive-list entries
    CHECK_EQ(ipc(h), NXRT_R_OUT_OF_RESOURCE);
    // a response larger than the buffer: cut to it, the bytes after it untouched
    uint8_t *after = (uint8_t *)(uintptr_t)(MSG + 0x100);
    memset(after, 0xC3, 64);
    cmif(4, 10, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    for (int i = 0; i < 64; i++) CHECK_EQ(after[i], 0xC3);
    CHECK_EQ(M()[4], 0x4F434653u);
    CHECK_EQ(tk_stats().ipc_limit_errors, base + 4);
    CHECK_EQ(svc(0x22, MSG, 16, h, 0), NXRT_R_OUT_OF_RESOURCE);   // (a buffer too small for any message)
    // review F12 (11-21): descriptors within the counts but past a small message buffer are refused before a read
    uint32_t b2 = (uint32_t)tk_stats().ipc_limit_errors;
    cmif(4, 7, NULL, 0);
    M()[0] |= 8u << 16;   // 8 X descriptors: 2 + 16 words in a 16-word buffer
    CHECK_EQ(svc(0x22, MSG, 0x40, h, 0), NXRT_R_OUT_OF_RESOURCE);
    cmif(4, 7, NULL, 0);
    M()[1] |= 0x80000000u; M()[2] = 1u | 8u << 1 | 8u << 5;   // pid + 8 copy + 8 move handles: 21 words
    CHECK_EQ(svc(0x22, MSG, 0x40, h, 0), NXRT_R_OUT_OF_RESOURCE);
    CHECK_EQ(tk_stats().ipc_limit_errors, b2 + 2);
}

// ---- provider objects
static _Atomic int prov_released[16], prov_requests, prov_resets;
static uint32_t p_open(void *ctx, const char *name) { (void)ctx; return !strcmp(name, "prv:") ? 7 : 0; }
static void p_request(void *ctx, NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) {
    CHECK_EQ((uintptr_t)ctx, 0x5150);
    atomic_fetch_add(&prov_requests, 1);
    resp->result = s->object * 100 + req->cmd;
    if (req->cmd == 1) nxrt_ipc_return_object(resp, nxrt_provider_object(s, s->object + 1, "prv-child"));
}
static void p_release(void *ctx, uint32_t obj) { (void)ctx; if (obj < 16) atomic_fetch_add(&prov_released[obj], 1); }
static void p_reset(void *ctx) { (void)ctx; atomic_fetch_add(&prov_resets, 1); }
static const NxrtProvider prov = {sizeof(NxrtProvider), NXGLUE_ABI, (void *)0x5150, "test", p_open, p_request, p_release, p_reset};

static void t_provider(void) {
    boot_ipc();
    CHECK_EQ(nxrt_ipc_add_provider(&prov), NXRT_OK);
    NxrtProvider bad = prov;
    bad.open = NULL;
    CHECK_EQ(nxrt_ipc_add_provider(&bad), NXRT_E_ARG);
    uint32_t sm = sm_open();
    uint32_t h = get_service(sm, "prv:");
    cmif(4, 3, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[6], 703);
    cmif(4, 1, NULL, 0);   // a child object (8) as a session
    CHECK_EQ(ipc(h), 0);
    uint32_t c = M()[3];
    cmif(4, 4, NULL, 0);
    CHECK_EQ(ipc(c), 0);
    CHECK_EQ(M()[6], 804);
    CHECK_EQ(svc(0x16, c, 0, 0, 0), 0);
    CHECK_EQ(atomic_load(&prov_released[8]), 1);
    CHECK_EQ(svc(0x16, h, 0, 0, 0), 0);
    CHECK_EQ(atomic_load(&prov_released[7]), 1);
    CHECK_EQ(tk_stats().sessions_live, 1);   // (sm:)
    CHECK_EQ(tk_stats().ipc_stubbed, 0);
    // a reset: provider reset once, sessions gone, no release call for objects of the dead boot
    h = get_service(sm, "prv:");
    nxrt_teardown(NULL);
    CHECK_EQ(atomic_load(&prov_resets), 1);
    CHECK_EQ(atomic_load(&prov_released[7]), 1);
    CHECK_EQ(tk_stats().sessions_live, 0);
}

// ---- SendSyncRequest from a guest thread: the message in its TLS block
static uint32_t g_h;
static void body_tls(TkThread *t) {
    uint32_t *m = (uint32_t *)(uintptr_t)t->tls;
    memset(m, 0, 0x100);
    m[0] = 4; m[1] = 4 + 4 + 1;
    memcpy(m + 4, "SFCI", 4); m[6] = 7; m[8] = 1000;
    t->result = svc(0x21, g_h, 0, 0, 0);
    t->n = m[8];
}
static void t_tls_path(void) {
    boot_ipc();
    g_h = get_service(sm_open(), "tst:");
    TkThread a = {0};
    tk_start(&a, body_tls, 44, 0);
    CHECK(tk_wait_done(&a, 2000));
    CHECK_EQ(a.result, 0);
    CHECK_EQ(a.n, 1001);
    CHECK_EQ(svc(0x21, g_h, 0, 0, 0), NXRT_R_INVALID_STATE);   // (not a guest thread: no TLS message)
    tk_stop_all();
}

static void t_reset_sessions(void) {   // a reboot closes every session without running a hook; the next boot starts clean
    boot_ipc();
    uint32_t sm = sm_open();
    for (int i = 0; i < 20; i++) {
        uint32_t h = get_service(sm, "tst:");
        cmif(4, 8, NULL, 0);
        CHECK_EQ(ipc(h), 0);
    }
    CHECK_EQ(tk_stats().sessions_live, 41);
    nxrt_teardown(NULL);
    CHECK_EQ(tk_stats().sessions_live, 0);
    CHECK_EQ(atomic_load(&closes), 0);
    CHECK_EQ(tk_stats().handles_live, 0);
    sm = sm_open();
    CHECK_EQ(sm, 0x101);   // (slot numbering from 1 again)
    uint32_t h = get_service(sm, "tst:");
    CHECK_EQ(svc(0x16, h, 0, 0, 0), 0);
}

// "served by" (dup_check): a port table entry that hides a provider's service. The port's handler answers; the
// provider is probed once (its probe object released at once), on the first lookup of the name only.
static _Atomic int shd_opens, shd_released;
static uint32_t p2_open(void *ctx, const char *name) { (void)ctx; if (strcmp(name, "shd:")) return 0; atomic_fetch_add(&shd_opens, 1); return 9; }
static void p2_request(void *ctx, NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) { (void)ctx, (void)s, (void)req; resp->result = 0x99; }
static void p2_release(void *ctx, uint32_t obj) { (void)ctx; if (obj == 9) atomic_fetch_add(&shd_released, 1); }
static const NxrtProvider prov2 = {sizeof(NxrtProvider), NXGLUE_ABI, NULL, "shadowed", p2_open, p2_request, p2_release, NULL};
static void t_served_by_shadow(void) {
    boot_ipc();
    CHECK_EQ(nxrt_ipc_add_provider(&prov2), NXRT_OK);
    uint32_t sm = sm_open();
    uint32_t h = get_service(sm, "shd:");
    cmif(4, 1, NULL, 0);
    CHECK_EQ(ipc(h), 0);
    CHECK_EQ(M()[6], 0x77);                    // (the port's handler, not the provider's 0x99)
    CHECK_EQ(atomic_load(&shd_opens), 1);      // (the probe)
    CHECK_EQ(atomic_load(&shd_released), 1);   // (released at once)
    uint32_t h2 = get_service(sm, "shd:");
    CHECK_EQ(atomic_load(&shd_opens), 1);      // (once per name)
    CHECK_EQ(svc(0x16, h2, 0, 0, 0), 0);
    CHECK_EQ(svc(0x16, h, 0, 0, 0), 0);
    CHECK_EQ(tk_stats().ipc_stubbed, 0);
}

static const th_case cases[] = {
    TH_CASE(t_sm_get_service, "CONTRACTS 7 sm:"),
    TH_CASE(t_cmif_golden, "CONTRACTS 7 message forms"),
    TH_CASE(t_registry_order, "CONTRACTS 7 registry"),
    TH_CASE(t_strict, "CONTRACTS 7 strict"),
    TH_CASE(t_domain_and_clone, "CONTRACTS 7 domains"),
    TH_CASE(t_domain_300, "H7"),
    TH_CASE(t_close_message, "CONTRACTS 7 session lifetime"),
    TH_CASE(t_tipc, "CONTRACTS 7 TIPC"),
    TH_CASE(t_limits, "CONTRACTS 7 limits"),
    TH_CASE(t_provider, "CONTRACTS 7 providers"),
    TH_CASE(t_served_by_shadow, "CONTRACTS 7 served by"),
    TH_CASE(t_tls_path, "CONTRACTS 7 SendSyncRequest"),
    TH_CASE(t_reset_sessions, "CONTRACTS 7, 8 reset"),
};
TH_MAIN(cases)
