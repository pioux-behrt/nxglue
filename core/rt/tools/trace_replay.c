// trace_replay: the SVC / IPC record (include/nxglue_rt_trace.h, CONTRACTS 11) read back.
//   trace_replay dump <trace>          one line per record
//   trace_replay A <trace>             replay the deterministic classes against the library, single threaded:
//                                      memory SVCs, the handle life cycle, GetInfo, and every IPC message (the
//                                      services answer what the record says they answered); outputs must match
//   trace_replay B <trace1> <trace2>   compare two runs per guest thread: the SVC number sequence and the IPC
//                                      (service, command) sequence, handles / addresses / times masked
// Exit status: 0 = no difference, 1 = differences (listed), 2 = cannot read. Traces stay local (game addresses).
// SPDX-License-Identifier: MIT
#include "nxglue_rt_testing.h"
#include "nxglue_rt_trace.h"
#include <errno.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <unistd.h>

typedef struct Trace {
    NxrtTraceHeader h;
    uint8_t *buf; size_t len;
} Trace;

static int trace_read(const char *path, Trace *t) {
    memset(t, 0, sizeof *t);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "trace_replay: cannot open %s\n", path); return 2; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    t->buf = malloc(n > 0 ? (size_t)n : 1);
    t->len = t->buf && n > 0 ? fread(t->buf, 1, (size_t)n, f) : 0;
    fclose(f);
    if (t->len < sizeof t->h || memcmp(t->buf, NXRT_TRACE_MAGIC, 8)) { fprintf(stderr, "trace_replay: %s is not a trace\n", path); return 2; }
    memcpy(&t->h, t->buf, sizeof t->h);
    if (t->h.version < NXRT_TRACE_VERSION_OLDEST || t->h.version > NXRT_TRACE_VERSION || t->h.header_size < sizeof t->h) { fprintf(stderr, "trace_replay: %s: version %u\n", path, t->h.version); return 2; }
    return 0;
}
// the next record at *off (NULL at the end or on a torn record)
static const NxrtTraceRec *trace_next(const Trace *t, size_t *off) {
    if (*off == 0) *off = t->h.header_size;
    if (*off + sizeof(NxrtTraceRec) > t->len) return NULL;
    const NxrtTraceRec *r = (const NxrtTraceRec *)(t->buf + *off);
    if (r->len < sizeof *r || *off + r->len > t->len) return NULL;
    *off += r->len;
    return r;
}

// The (type, command) of a raw request: CMIF (domain or not), TIPC, control, close.
static void ipc_cmd(const uint8_t *m, uint32_t n, uint32_t *type, uint32_t *cmd) {
    const uint32_t *w = (const uint32_t *)m;
    *type = n >= 8 ? (w[0] & 0xFFFF) : 0;
    *cmd = 0;
    if (n < 8) return;
    if (*type >= 16) { *cmd = *type - 16; return; }
    if (*type == 2 || *type == 15) return;
    uint32_t i = 2;
    if (w[1] & 0x80000000u) { uint32_t hd = w[i++]; i += (hd & 1) * 2 + ((hd >> 1) & 0xF) + ((hd >> 5) & 0xF); }
    i += ((w[0] >> 16) & 0xF) * 2 + ((w[0] >> 20) & 0xF) * 3 + ((w[0] >> 24) & 0xF) * 3;
    i = (i + 3) & ~3u;   // (the message buffer is 16-aligned)
    if (i + 8 > n / 4) return;
    if (memcmp(&w[i], "SFCI", 4)) i += 4;   // a domain header first
    if (i + 3 <= n / 4) *cmd = w[i + 2];
}

__attribute__((unused)) static void dump(const Trace *t) {
    printf("trace: title %016llx, guest %u-bit, flags %x\n", (unsigned long long)t->h.title_id, t->h.guest_bits, t->h.flags);
    size_t off = 0;
    for (const NxrtTraceRec *r; (r = trace_next(t, &off));) {
        if (r->kind == NXRT_TRACE_SVC) {
            const NxrtTraceSvc *s = (const NxrtTraceSvc *)r;
            printf("%10.3f ms t%-3llu svc %02x (%llx %llx %llx %llx) -> %llx %llx %llx\n", r->t_ns / 1e6, (unsigned long long)r->thread, s->imm,
                   (unsigned long long)s->in[0], (unsigned long long)s->in[1], (unsigned long long)s->in[2], (unsigned long long)s->in[3],
                   (unsigned long long)s->out[0], (unsigned long long)s->out[1], (unsigned long long)s->out[2]);
        } else if (r->kind == NXRT_TRACE_IPC) {
            const NxrtTraceIpc *p = (const NxrtTraceIpc *)r;
            uint32_t ty, cmd;
            ipc_cmd((const uint8_t *)(p + 1), p->req_len, &ty, &cmd);
            printf("%10.3f ms t%-3llu ipc %s type %u cmd %u (handle %x) -> %x\n", r->t_ns / 1e6, (unsigned long long)r->thread, p->name, ty, cmd,
                   p->handle, p->result);
        } else if (r->kind == NXRT_TRACE_SDK && r->len >= sizeof(NxrtTraceSdk)) {
            const NxrtTraceSdk *p = (const NxrtTraceSdk *)r;
            printf("%10.3f ms t%-3llu sdk %016llx %.16s (%llx %llx %llx %llx) -> %llx, in %u out %u bytes\n", r->t_ns / 1e6,
                   (unsigned long long)r->thread, (unsigned long long)p->name_hash, p->sig, (unsigned long long)p->x[0],
                   (unsigned long long)p->x[1], (unsigned long long)p->x[2], (unsigned long long)p->x[3],
                   (unsigned long long)p->result, p->in_len, p->out_len);
        }
    }
}

// ---- mode A
typedef struct Replay {
    const Trace *t;
    const NxrtTraceIpc *ipc;   // the IPC record of the request being replayed (it precedes its SVC record)
    int diffs, svcs, ipcs, skipped;
    char first[256];
} Replay;
static Replay *g_rp;

static void diff(Replay *rp, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void diff(Replay *rp, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char b[256];
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (!rp->diffs) snprintf(rp->first, sizeof rp->first, "%s", b);
    if (rp->diffs < 20) printf("  diff: %s\n", b);
    rp->diffs++;
}

// The replay provider: every service exists; a request is answered with what the recorded response holds.
static uint32_t rp_open(void *ctx, const char *name) { (void)ctx, (void)name; return 1; }
static void rp_request(void *ctx, NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) {
    (void)ctx, (void)req;
    const NxrtTraceIpc *p = g_rp ? g_rp->ipc : NULL;
    if (!p || p->resp_len < 16) return;
    const uint32_t *w = (const uint32_t *)((const uint8_t *)(p + 1) + p->req_len);
    uint32_t nw = p->resp_len / 4, i = 2, nmove = 0;
    if (w[1] & 0x80000000u) {
        uint32_t hd = w[i++];
        uint32_t nc = (hd >> 1) & 0xF;
        nmove = (hd >> 5) & 0xF;
        for (uint32_t k = 0; k < nc && k < 8 && i < nw; k++) {   // copy handles: an event pair each, as the services make them
            uint32_t wr = 0, rd = 0;
            nxrt_event_create(&wr, &rd);
            if (rd != w[i]) diff(g_rp, "%s: copy handle %x, recorded %x", s->name, rd, w[i]);
            resp->copy_handles[resp->ncopy++] = w[i++];
        }
        i += nmove;
    }
    if (w[0] >= 16) {   // TIPC: result, then the data
        resp->result = i < nw ? w[i] : 0;
        uint32_t dw = (w[1] & 0x3FF) - 1;
        for (uint32_t k = 0; k < dw && i + 1 + k < nw && k < 0x80; k++) ((uint32_t *)resp->data)[k] = w[i + 1 + k];
        resp->data_size = dw * 4;
    } else {
        i = (i + 3) & ~3u;
        bool dom = i + 4 < nw && memcmp(&w[i], "SFCO", 4) != 0;
        uint32_t nd = dom ? w[i] : 0;
        if (dom) i += 4;
        if (i + 4 > nw) return;
        resp->result = w[i + 2];
        int64_t dw = (int64_t)(w[1] & 0x3FF) - 8 - (dom ? 4 + nd : 0);
        for (int64_t k = 0; k < dw && i + 4 + k < nw && k < 0x80; k++) ((uint32_t *)resp->data)[k] = w[i + 4 + k];
        resp->data_size = dw > 0 ? (uint32_t)dw * 4 : 0;
        nmove = dom ? nd : nmove;   // (new objects: the domain ids, or the move handles)
    }
    for (uint32_t k = 0; k < nmove && k < 8; k++) nxrt_ipc_return_object(resp, nxrt_provider_object(s, 1, "replay"));
}
static const NxrtProvider rp_provider = {sizeof(NxrtProvider), NXGLUE_ABI, NULL, "replay", rp_open, rp_request, NULL, NULL};

static bool replayable(uint32_t imm, const NxrtTraceSvc *s) {
    switch (imm) {
    case 0x01: case 0x02: case 0x03: case 0x04: case 0x05: case 0x06: case 0x08: case 0x15: case 0x16: case 0x1F:
    case 0x21: case 0x22: case 0x2C: case 0x2D: case 0x45: return true;
    case 0x29: return s->in[1] != 11;   // GetInfo (11: random)
    default: return false;
    }
}
static int outs(uint32_t imm) {   // result registers compared
    switch (imm) {
    case 0x01: case 0x06: case 0x08: case 0x1F: case 0x29: return 2;
    case 0x45: return 3;
    default: return 1;
    }
}
static atomic_int rp_done;
static void rp_thread(NxrtTestCtx *c) {
    Replay *rp = g_rp;
    size_t off = 0;
    for (const NxrtTraceRec *r; (r = trace_next(rp->t, &off));) {
        if (r->kind == NXRT_TRACE_IPC) { rp->ipc = (const NxrtTraceIpc *)r; continue; }
        if (r->kind != NXRT_TRACE_SVC) continue;
        const NxrtTraceSvc *s = (const NxrtTraceSvc *)r;
        if (!r->thread || !replayable(s->imm, s)) { rp->skipped++; continue; }   // (thread 0: host code, not the guest)
        uint64_t x[8];
        memcpy(x, s->in, sizeof x);
        if (s->imm == 0x1F) { static char sm[] = "sm:"; x[1] = (uint64_t)(uintptr_t)sm; }   // (the name is not in the record)
        uint8_t *msg = NULL;
        uint32_t n = 0;
        if (s->imm == 0x21 || s->imm == 0x22) {
            if (!rp->ipc) { rp->skipped++; continue; }
            msg = (uint8_t *)(uintptr_t)(s->imm == 0x21 ? c->tls : s->in[0]);
            n = rp->ipc->req_len;
            memcpy(msg, rp->ipc + 1, n);
            rp->ipcs++;
        }
        nxrt_svc(x, s->imm, s->pc);
        rp->svcs++;
        for (int k = 0; k < outs(s->imm); k++)
            if (x[k] != s->out[k]) diff(rp, "svc %02x at %.3f ms: x%d %llx, recorded %llx", s->imm, r->t_ns / 1e6, k, (unsigned long long)x[k], (unsigned long long)s->out[k]);
        if (msg && rp->ipc->resp_len == n && memcmp(msg, (const uint8_t *)(rp->ipc + 1) + n, n)) {
            uint32_t k = 0;
            while (k < n && msg[k] == ((const uint8_t *)(rp->ipc + 1))[n + k]) k++;
            diff(rp, "ipc %s at %.3f ms: response byte %u differs", rp->ipc->name, r->t_ns / 1e6, k);
        }
        if (msg) rp->ipc = NULL;
    }
    atomic_store(&rp_done, 1);
}

static int replay_a(const Trace *t, Replay *rp) {
    memset(rp, 0, sizeof *rp);
    rp->t = t;
    g_rp = rp;
    const NxrtLayout *l = &t->h.layout;
    void *want = (void *)(uintptr_t)l->guest_lo;
    void *p = mmap(want, l->guest_hi - l->guest_lo, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED && errno != EEXIST) { fprintf(stderr, "trace_replay: cannot map the guest window\n"); return 2; }
    if (p != MAP_FAILED && p != want) { munmap(p, l->guest_hi - l->guest_lo); fprintf(stderr, "trace_replay: guest window taken\n"); return 2; }
    nxrt_tw.base = (uint8_t *)want;   // (EEXIST: the caller's window, e.g. a test that recorded in this process)
    if (!nxrt_test_world(t->h.flags)) return 2;
    nxrt_tw.layout = *l;
    nxrt_tw.profile.layout = *l;
    nxrt_tw.profile.title_id = t->h.title_id;
    nxrt_tw.profile.guest_bits = t->h.guest_bits;
    if (nxrt_init(&nxrt_tw.config) != NXRT_OK) return 2;
    nxrt_ipc_add_provider(&rp_provider);
    void (*e)(NxrtTestCtx *) = rp_thread;
    uint64_t entry, x[8];
    memcpy(&entry, &e, sizeof entry);
    atomic_store(&rp_done, 0);
    if (nxrt_test_svc(x, 0x08, 0, entry, 0, l->stack_base + 0x100000, 44, 0) || nxrt_test_svc(x, 0x09, x[1], 0, 0, 0, 0, 0)) return 2;
    while (!atomic_load(&rp_done)) usleep(1000);
    nxrt_stop_threads(NULL);
    nxrt_shutdown();
    g_rp = NULL;
    return rp->diffs ? 1 : 0;
}

// ---- mode B: per guest thread, the SVC numbers and the IPC (name, command) in order
typedef struct Seq { uint64_t thread; char **ev; int n, cap; } Seq;
typedef struct Seqs { Seq *s; int n; } Seqs;
static void seq_add(Seqs *ss, uint64_t thread, const char *ev) {
    Seq *q = NULL;
    for (int i = 0; i < ss->n && !q; i++) if (ss->s[i].thread == thread) q = &ss->s[i];
    if (!q) {
        ss->s = realloc(ss->s, sizeof *ss->s * (size_t)(ss->n + 1));
        q = &ss->s[ss->n++];
        memset(q, 0, sizeof *q);
        q->thread = thread;
    }
    if (q->n == q->cap) { q->cap = q->cap ? q->cap * 2 : 64; q->ev = realloc(q->ev, sizeof *q->ev * (size_t)q->cap); }
    q->ev[q->n++] = strdup(ev);
}
static void seqs_of(const Trace *t, Seqs *ss) {
    memset(ss, 0, sizeof *ss);
    size_t off = 0;
    char b[96];
    for (const NxrtTraceRec *r; (r = trace_next(t, &off));) {
        if (r->kind == NXRT_TRACE_SVC) snprintf(b, sizeof b, "svc %02x", ((const NxrtTraceSvc *)r)->imm);
        else if (r->kind == NXRT_TRACE_IPC) {
            const NxrtTraceIpc *p = (const NxrtTraceIpc *)r;
            uint32_t ty, cmd;
            ipc_cmd((const uint8_t *)(p + 1), p->req_len, &ty, &cmd);
            snprintf(b, sizeof b, "ipc %s %u/%u", p->name, ty, cmd);
        } else continue;
        seq_add(ss, r->thread, b);
    }
}
// Threads are matched by the order they first appear in (thread ids differ between runs).
static int compare_b(const Trace *a, const Trace *b) {
    Seqs x, y;
    seqs_of(a, &x);
    seqs_of(b, &y);
    int diffs = 0;
    for (int i = 0; i < x.n || i < y.n; i++) {
        if (i >= x.n || i >= y.n) { printf("  thread #%d: only in trace %d\n", i, i < x.n ? 1 : 2); diffs++; continue; }
        Seq *p = &x.s[i], *q = &y.s[i];
        int k = 0;
        while (k < p->n && k < q->n && !strcmp(p->ev[k], q->ev[k])) k++;
        if (k < p->n || k < q->n) {
            printf("  thread #%d (ids %llu / %llu): event %d: %s vs %s (%d / %d events)\n", i, (unsigned long long)p->thread,
                   (unsigned long long)q->thread, k, k < p->n ? p->ev[k] : "(end)", k < q->n ? q->ev[k] : "(end)", p->n, q->n);
            diffs++;
        }
    }
    printf("trace B: %d thread%s differ (%d / %d threads)\n", diffs, diffs == 1 ? "" : "s", x.n, y.n);
    return diffs ? 1 : 0;
}

#ifndef NXRT_TRACE_NO_MAIN
int main(int argc, char **argv) {
    Trace a, b;
    if (argc == 3 && !strcmp(argv[1], "dump")) { if (trace_read(argv[2], &a)) return 2; dump(&a); return 0; }
    if (argc == 3 && !strcmp(argv[1], "A")) {
        if (trace_read(argv[2], &a)) return 2;
        Replay rp;
        int r = replay_a(&a, &rp);
        printf("trace A: %d SVCs replayed (%d IPC), %d skipped, %d differences%s%s\n", rp.svcs, rp.ipcs, rp.skipped, rp.diffs,
               rp.diffs ? "; first: " : "", rp.first);
        return r;
    }
    if (argc == 4 && !strcmp(argv[1], "B")) {
        if (trace_read(argv[2], &a) || trace_read(argv[3], &b)) return 2;
        return compare_b(&a, &b);
    }
    fprintf(stderr, "usage: trace_replay dump <trace> | A <trace> | B <trace1> <trace2>   (F <trace>: SDK rows, step S2)\n");
    return 2;
}
#endif
