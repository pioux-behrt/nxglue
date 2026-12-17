// The trace harness on a synthetic run: record (TRACE_SVC=<file>) a scenario on the fake CPU, replay it in mode A
// (outputs and IPC bytes reproduce), see a seeded change reported, compare two runs in mode B.
// SPDX-License-Identifier: MIT
#include "tk.h"
#define NXRT_TRACE_NO_MAIN
#include "../tools/trace_replay.c"

extern int nxrt_trace_sdk_records;
void nxrt_trace_sdk(uint64_t name_hash, const char *sig, const uint64_t x[8], const uint64_t v[8], uint64_t result,
                    const void *in, uint32_t in_len, const void *out, uint32_t out_len);
static int sdk_rec;   // a run that also writes one SDK record (version 2)
#define MSG G(SCRATCH + 0x10000)
static uint32_t *M(void) { return (uint32_t *)(uintptr_t)MSG; }
static void cmif(uint32_t type, uint32_t cmd, const uint32_t *d, int n) {
    uint32_t *m = M();
    memset(m, 0, 0x100);
    m[0] = type;
    m[1] = (uint32_t)(8 + n);
    memcpy(m + 4, "SFCI", 4); m[6] = cmd;
    for (int i = 0; i < n; i++) m[8 + i] = d[i];
}
static void dom(uint32_t obj, uint32_t cmd) {
    uint32_t *m = M();
    memset(m, 0, 0x100);
    m[0] = 4; m[1] = 12;
    m[4] = 1 | 16u << 16; m[5] = obj;
    memcpy(m + 8, "SFCI", 4); m[10] = cmd;
}
static uint64_t ipc(uint32_t h) { return svc(0x22, MSG, 0x100, h, 0); }

static void tst(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) {
    switch (req->cmd) {
    case 7: ((uint32_t *)resp->data)[0] = ((const uint32_t *)req->data)[0] + 1; nxrt_resp_size(resp, 4); break;
    case 8: nxrt_ipc_return_object(resp, nxrt_service_new("child", tst, NULL)); break;
    case 9: { uint32_t w, r; nxrt_event_create(&w, &r); resp->copy_handles[resp->ncopy++] = r; resp->result = 0x3C; break; }
    default: (void)s;
    }
}
static const NxrtServiceDef table[] = {{"tst:", tst}};
static int close_req;   // a run whose guest closes a session with a CMIF close request while tracing
static int extra;   // a run with one more SVC (mode B must see it)
static void scenario(TkThread *t) {
    (void)t;
    svc(0x01, 0, 0x200000, 0, 0);                        // SetHeapSize
    svc(0x06, G(SCRATCH + 0x12000), 0, W->layout.heap_base, 0);   // QueryMemory
    svc(0x45, 0, 0, 0, 0);                               // CreateEvent
    svc(0x16, tk_x[1], 0, 0, 0);
    svc(0x29, 0, 18, 0, 0); svc(0x29, 0, 16, 0, 0); svc(0x29, 0, 6, 0, 0); svc(0x29, 0, 11, 0, 0);
    if (extra) svc(0x29, 0, 23, 0, 0);
    if (sdk_rec) {
        uint64_t x[8] = {1, 2, 3, 4, 5, 6, 7, 8}, v[8] = {0};
        nxrt_trace_sdk(0x1122334455667788ull, "pp>i", x, v, 0, "in!", 3, "out-bytes", 9);
    }
    svc(0x2C, G(0x9000000), 0x10000, 0, 0);              // MapPhysicalMemory
    char *nm = (char *)(uintptr_t)G(SCRATCH + 0x11000);
    memcpy(nm, "sm:", 4);
    svc(0x1F, 0, (uint64_t)(uintptr_t)nm, 0, 0);
    uint32_t sm = (uint32_t)tk_x[1];
    uint32_t d[2] = {0, 0};
    memcpy(d, "tst:", 4);
    cmif(4, 1, d, 2); ipc(sm);
    uint32_t h = M()[3];
    uint32_t v = 41;
    cmif(4, 7, &v, 1); ipc(h);
    cmif(4, 9, NULL, 0); ipc(h);
    cmif(4, 8, NULL, 0); ipc(h);
    uint32_t c = M()[3];
    cmif(5, 0, NULL, 0); ipc(c);                          // the child becomes a domain
    dom(1, 8); ipc(c);                                    // an object in it
    dom(2, 7); ipc(c);
    if (close_req) {   // a provider object (the library frees its service with its last session): closed by a request, the close frees the name the trace record wants
        uint32_t g[2] = {0, 0};
        memcpy(g, "prv:", 4);
        cmif(4, 1, g, 2); ipc(sm);
        uint32_t k = M()[3];
        cmif(2, 0, NULL, 0); ipc(k);
    }
    svc(0x16, c, 0, 0, 0);
    svc(0x16, h, 0, 0, 0);
}
static void record(const char *path) {
    tk_world(0);
    W->config.services = table;
    W->config.nservices = 1;
    nxrt_test_knob("NXGLUE_DEBUG_LOG:trace_svc", path);
    tk_init();
    TkThread a = {0};
    tk_start(&a, scenario, 44, 0);
    CHECK(tk_wait_done(&a, 3000));
    tk_stop_all();
    nxrt_shutdown();   // (closes the record)
}
static char *tpath(const char *name) {
    static char b[4][300];
    static int i;
    char *p = b[i++ & 3];
    snprintf(p, 300, "%s/%s", th_tmpdir(), name);
    return p;
}

static void t_trace_roundtrip(void) {
    char *p = tpath("a.trc");
    record(p);
    Trace t;
    CHECK_EQ(trace_read(p, &t), 0);
    int nsvc = 0, nipc = 0;
    size_t off = 0;
    for (const NxrtTraceRec *r; (r = trace_next(&t, &off));) nsvc += r->kind == NXRT_TRACE_SVC, nipc += r->kind == NXRT_TRACE_IPC;
    CHECK(nsvc >= 20);
    CHECK_EQ(nipc, 7);
    CHECK_EQ(t.h.title_id, 0x0100000000001000ull);
    CHECK_EQ(t.h.version, 1);   // (no SDK records: a version-1 file, as before the SDK records)
    Replay rp;
    CHECK_EQ(replay_a(&t, &rp), 0);
    fprintf(stdout, "    replay A: %d SVCs (%d IPC), %d skipped, %d differences %s\n", rp.svcs, rp.ipcs, rp.skipped, rp.diffs, rp.first);
    CHECK_EQ(rp.ipcs, 7);
    CHECK(rp.svcs >= 17);
}

static void t_trace_seeded(void) {   // a changed response byte and a changed result register are reported
    char *p = tpath("b.trc");
    record(p);
    Trace t;
    CHECK_EQ(trace_read(p, &t), 0);
    size_t off = 0;
    int seen = 0;
    for (const NxrtTraceRec *r; (r = trace_next(&t, &off));) {
        if (r->kind == NXRT_TRACE_IPC && ++seen == 1) {   // GetService: the session handle the library writes
            NxrtTraceIpc *q = (NxrtTraceIpc *)(uintptr_t)r;
            uint8_t *resp = (uint8_t *)(q + 1) + q->req_len;
            resp[3 * 4] ^= 0x10;
        }
        if (r->kind == NXRT_TRACE_SVC && ((const NxrtTraceSvc *)r)->imm == 0x29 && ((const NxrtTraceSvc *)r)->in[1] == 18)
            ((NxrtTraceSvc *)(uintptr_t)r)->out[1] ^= 1;
    }
    Replay rp;
    CHECK_EQ(replay_a(&t, &rp), 1);
    CHECK_EQ(rp.diffs, 2);
    CHECK(strstr(rp.first, "svc 29"));
}

static void t_trace_compare(void) {
    char *a = tpath("1.trc"), *b = tpath("2.trc"), *c = tpath("3.trc");
    record(a);
    record(b);
    extra = 1;
    record(c);
    Trace x, y, z;
    CHECK_EQ(trace_read(a, &x), 0); CHECK_EQ(trace_read(b, &y), 0); CHECK_EQ(trace_read(c, &z), 0);
    CHECK_EQ(compare_b(&x, &y), 0);   // two runs of the same program: equal once handles, addresses, times are masked
    CHECK_EQ(compare_b(&x, &z), 1);   // one more SVC on the guest thread
}

static void t_trace_sdk_record(void) {   // version 2: an SDK record round trip; replay A and B skip it
    char *a = tpath("s.trc"), *b = tpath("p.trc");
    record(b);
    nxrt_trace_sdk_records = 1;
    sdk_rec = 1;
    record(a);
    nxrt_trace_sdk_records = 0;
    sdk_rec = 0;
    Trace t, u;
    CHECK_EQ(trace_read(a, &t), 0);
    CHECK_EQ(trace_read(b, &u), 0);
    CHECK_EQ(t.h.version, 2);
    size_t off = 0;
    int n = 0;
    for (const NxrtTraceRec *r; (r = trace_next(&t, &off));) {
        if (r->kind != NXRT_TRACE_SDK) continue;
        const NxrtTraceSdk *s = (const NxrtTraceSdk *)r;
        n++;
        CHECK_EQ(s->name_hash, 0x1122334455667788ull);
        CHECK(!strcmp(s->sig, "pp>i"));
        CHECK_EQ(s->x[7], 8);
        CHECK_EQ(s->in_len, 3);
        CHECK_EQ(s->out_len, 9);
        CHECK(!memcmp(s + 1, "in!out-bytes", 12));
        CHECK_EQ(r->len, sizeof *s + 16);
    }
    CHECK_EQ(n, 1);
    Replay rp;
    CHECK_EQ(replay_a(&t, &rp), 0);
    CHECK_EQ(compare_b(&t, &u), 0);   // (an SDK record is not an SVC / IPC event)
}

static uint32_t p_open(void *ctx, const char *name) { (void)ctx; return !strcmp(name, "prv:") ? 7 : 0; }
static void p_request(void *ctx, NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) { (void)ctx; (void)s; (void)req; resp->result = 0; }
static void p_release(void *ctx, uint32_t obj) { (void)ctx; (void)obj; }
static void p_reset(void *ctx) { (void)ctx; }
static const NxrtProvider prov = {sizeof(NxrtProvider), NXGLUE_ABI, NULL, "trace-test", p_open, p_request, p_release, p_reset};
static void t_trace_close_name(void) {   // use-after-free of the session name when the traced request closes the session (run under ASan: make test-asan)
    char *p = tpath("c.trc");
    close_req = 1;
    tk_world(0);
    CHECK_EQ(nxrt_ipc_add_provider(&prov), NXRT_OK);
    record(p);
    close_req = 0;
    Trace t;
    CHECK_EQ(trace_read(p, &t), 0);
    size_t off = 0;
    int closed = 0;
    for (const NxrtTraceRec *r; (r = trace_next(&t, &off));) {
        if (r->kind != NXRT_TRACE_IPC) continue;
        const NxrtTraceIpc *q = (const NxrtTraceIpc *)r;
        if (q->req_len >= 4 && ((const uint32_t *)(q + 1))[0] == 2) { closed++; CHECK(!strcmp(q->name, "prv:")); }
    }
    CHECK_EQ(closed, 1);
}

static const th_case cases[] = {
    TH_CASE(t_trace_close_name, "CONTRACTS 11 trace of a closing request (session name owned)"),
    TH_CASE(t_trace_sdk_record, "CONTRACTS 11 SDK record (version 2)"),
    TH_CASE(t_trace_roundtrip, "CONTRACTS 11 record + replay A"),
    TH_CASE(t_trace_seeded, "CONTRACTS 11 replay A reports"),
    TH_CASE(t_trace_compare, "CONTRACTS 11 replay B"),
};
TH_MAIN(cases)
