// bench_svc: ns per call of the SVC hot paths on the fake CPU (G4's library side: run it old vs new on each board).
//   GetSystemTick, ArbitrateUnlock with no waiter, SignalProcessWideKey with no waiter, WaitSynchronization with
//   timeout 0, SendSyncRequest to a service that does nothing; the HLE call through the dispatcher needs a port
//   (its row is filled by the port's bench, R3g). Best of 5 rounds of N calls on one guest thread; core gates on.
// usage: bench_svc [N]   (default 200000). Output: one row per path, ns/call in its own column.
// SPDX-License-Identifier: MIT
#include "nxglue_rt_testing.h"
#include <stdatomic.h>
#include <unistd.h>

static uint64_t N = 200000;
static uint64_t x[8];
static uint64_t sv(uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) { return nxrt_test_svc(x, imm, a0, a1, a2, a3, 0, 0); }
static void nop(NxrtService *s, NxrtIpcReq *req, NxrtIpcResp *resp) { (void)s, (void)req, (void)resp; }
static const NxrtServiceDef table[] = {{"nop:", nop}};
static uint32_t h_nop, h_ev;
static uint64_t tls, word, key;

static double round_ns(int which) {
    uint32_t *m = (uint32_t *)(uintptr_t)tls;
    uint32_t hs[1] = {h_ev};
    uint64_t t0 = nxrt_test_real_ns();
    for (uint64_t i = 0; i < N; i++) {
        switch (which) {
        case 0: sv(0x1E, 0, 0, 0, 0); break;
        case 1: sv(0x1B, word, 0, 0, 0); break;
        case 2: sv(0x1D, key, 1, 0, 0); break;
        case 3: sv(0x18, 0, (uint64_t)(uintptr_t)hs, 1, 0); break;
        case 4:
            m[0] = 4; m[1] = 8; memcpy(m + 4, "SFCI", 4); m[6] = 1;
            sv(0x21, h_nop, 0, 0, 0);
            break;
        }
    }
    return (double)(nxrt_test_real_ns() - t0) / (double)N;
}
static const char *names[] = {"GetSystemTick", "ArbitrateUnlock (no waiter)", "SignalProcessWideKey (no waiter)",
                              "WaitSynchronization (timeout 0)", "SendSyncRequest (empty service)"};
static atomic_int done;
static void body(NxrtTestCtx *c) {
    tls = c->tls;
    for (int w = 0; w < 5; w++) {
        double best = 1e30;
        for (int r = 0; r < 5; r++) { double ns = round_ns(w); if (ns < best) best = ns; }
        printf("| %-34s | %8.1f |\n", names[w], best);
    }
    printf("| %-34s | %8s |\n", "HLE call through dispatch", "(port)");
    atomic_store(&done, 1);
}

int main(int argc, char **argv) {
    if (argc > 1) N = strtoull(argv[1], NULL, 0);
    if (!nxrt_test_world(NXRT_F_CORE_GATES)) return 2;
    nxrt_tw.config.services = table;
    nxrt_tw.config.nservices = 1;
    if (nxrt_init(&nxrt_tw.config) != NXRT_OK) return 2;
    word = (uint64_t)(uintptr_t)nxrt_tw.base + 0x7000000;
    key = word + 64;
    sv(0x45, 0, 0, 0, 0);
    h_ev = (uint32_t)x[2];
    // a session on nop: (from sm:)
    char *nm = (char *)(uintptr_t)(word + 0x1000);
    memcpy(nm, "sm:", 4);
    sv(0x1F, 0, (uint64_t)(uintptr_t)nm, 0, 0);
    uint32_t sm = (uint32_t)x[1], *m = (uint32_t *)(uintptr_t)(word + 0x2000);
    memset(m, 0, 0x100);
    m[0] = 4; m[1] = 10; memcpy(m + 4, "SFCI", 4); m[6] = 1; memcpy(m + 8, "nop:", 4);
    sv(0x22, (uint64_t)(uintptr_t)m, 0x100, sm, 0);
    h_nop = m[3];
    printf("bench_svc: %llu calls per round, best of 5, core gates on\n| %-34s | %8s |\n|---|---|\n", (unsigned long long)N, "path", "ns/call");
    void (*e)(NxrtTestCtx *) = body;
    uint64_t entry;
    memcpy(&entry, &e, sizeof entry);
    if (nxrt_test_svc(x, 0x08, 0, entry, 0, nxrt_tw.layout.stack_base + 0x100000, 44, 0) || sv(0x09, x[1], 0, 0, 0)) return 2;
    while (!atomic_load(&done)) usleep(1000);
    nxrt_stop_threads(NULL);
    return 0;
}
