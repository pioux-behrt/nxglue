// B2: the OS-neutral parts of the API (CONTRACTS r10): the library's own protection values, guest fault kinds,
// the region reservation kind and gfxhost_guest_reserve, neutral thread placement and its failure report, and the
// point after which the port may destroy a detached surface. Values and validation run in B2; what needs a region
// with a backing, library threads or a surface is B3 (CONTRACTS §1.12) and skips.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

// ---- protections (gfxhost_next.h GFXHOST_PROT_*, CONTRACTS §1.3 r10)
#ifdef GFXHOST_PROT_EXEC
#  error "GFXHOST_PROT_EXEC must not exist: guest memory is never executed (CONTRACTS §1.3 r10)"
#endif
static void t_prot_values(void) {   // §1.3 r10: the library's values, single bits, NONE = 0
    CHECK_EQ(GFXHOST_PROT_NONE, 0);
    CHECK(GFXHOST_PROT_READ != 0 && (GFXHOST_PROT_READ & (GFXHOST_PROT_READ - 1)) == 0);
    CHECK(GFXHOST_PROT_WRITE != 0 && (GFXHOST_PROT_WRITE & (GFXHOST_PROT_WRITE - 1)) == 0);
    CHECK(GFXHOST_PROT_READ != GFXHOST_PROT_WRITE);
}

// §1.3 r10: WRITE alone, unknown bits and an EXEC-like bit are refused; NONE / READ / READ|WRITE are accepted
static void t_guest_prot_refused(void) {
    const uint64_t mb2 = 2ull << 20;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostGuestRegion r;
    b2_region(&r, 1, 0x80000000ull, mb2);
    e.cfg.regions = &r;
    e.cfg.region_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4096, GFXHOST_PROT_WRITE), GFXHOST_E_INVALID);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4096, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE | (1u << 2)), GFXHOST_E_INVALID);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4096, 1u << 31), GFXHOST_E_INVALID);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4096, GFXHOST_PROT_NONE), GFXHOST_OK);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 4096, 4096, GFXHOST_PROT_READ), GFXHOST_OK);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 8192, 4096, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    CHECK_RES(gfxhost_guest_protect(inst, 1, 8192, 4096, GFXHOST_PROT_WRITE), GFXHOST_E_INVALID);
    CHECK_RES(gfxhost_guest_protect(inst, 1, 8192, 4096, GFXHOST_PROT_READ), GFXHOST_OK);
    b2_destroy(&e);
}

// ---- guest faults (gfxhost_next.h GFXHOST_GUEST_FAULT_*, CONTRACTS §1.3 r10): a neutral kind, not a signal number
static void t_fault_kind_values(void) {   // §1.3 r10: two distinct nonzero kinds
    CHECK(GFXHOST_GUEST_FAULT_ACCESS != 0 && GFXHOST_GUEST_FAULT_NO_BACKING != 0);
    CHECK(GFXHOST_GUEST_FAULT_ACCESS != GFXHOST_GUEST_FAULT_NO_BACKING);
}

static int g_probe;
// §1.3 r10: either kind outside every region is 0; an unknown kind is 0; none of them touches the last error
static void t_handle_fault_kinds(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    const uint32_t kinds[] = { GFXHOST_GUEST_FAULT_ACCESS, GFXHOST_GUEST_FAULT_NO_BACKING, 0u, 3u, 0xffffffffu };
    b2_leave_error();
    uint32_t before = b2_err_len(inst);
    for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0]; i++)
        for (uint32_t w = 0; w < 2; w++) {
            EXPECT_EQ(gfxhost_handle_fault(inst, &g_probe, w, kinds[i]), 0);
            EXPECT_EQ(gfxhost_handle_fault(NULL, &g_probe, w, kinds[i]), 0);
        }
    EXPECT_EQ(b2_err_len(inst), before);
    b2_destroy(&e);
}

// §1.3 r10 lane H: callable from a thread other than the faulting one (a Mach exception thread)
typedef struct FaultArg { GfxhostInstance *inst; uint32_t result; } FaultArg;
static void *fault_from_other_thread(void *p) {
    FaultArg *a = p;
    a->result = gfxhost_handle_fault(a->inst, &g_probe, 1, GFXHOST_GUEST_FAULT_ACCESS);
    return NULL;
}
static void t_handle_fault_other_thread(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    FaultArg a = { b2_create(&e), 7 };
    pthread_t t;
    CHECK_EQ(pthread_create(&t, NULL, fault_from_other_thread, &a), 0);
    CHECK_EQ(pthread_join(t, NULL), 0);
    EXPECT_EQ(a.result, 0);                               // outside every region, from any thread
    b2_destroy(&e);
}

// §1.3 r10: inside a region, a page the guest never committed is not the library's, whatever the kind
static void t_handle_fault_uncommitted(void) {
    const uint64_t mb2 = 2ull << 20;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostGuestRegion r;
    b2_region(&r, 1, 0x80000000ull, mb2);
    e.cfg.regions = &r;
    e.cfg.region_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    uint8_t *page = (uint8_t *)r.host_base + 65536;
    EXPECT_EQ(gfxhost_handle_fault(inst, page, 0, GFXHOST_GUEST_FAULT_ACCESS), 0);
    EXPECT_EQ(gfxhost_handle_fault(inst, page, 1, GFXHOST_GUEST_FAULT_ACCESS), 0);
    EXPECT_EQ(gfxhost_handle_fault(inst, page, 1, GFXHOST_GUEST_FAULT_NO_BACKING), 0);
    b2_destroy(&e);
}

// ---- the region's reservation (GfxhostGuestRegion.reserve_kind / os_reserved, gfxhost_guest_reserve; CONTRACTS r10)
static void lib_region(GfxhostGuestRegion *r, uint32_t id, uint64_t guest_base, uint64_t len) {
    memset(r, 0, sizeof *r);
    r->size = (uint32_t)sizeof *r;
    r->id = id;
    r->kind = GFXHOST_MEM_HEAP;
    r->guest_base = guest_base;
    r->reserved_len = len;
    r->page = 4096;
}

// §1.3 r10 guest_reserve: anywhere, 2 MB-aligned, inaccessible; LIBRARY with os data; release gives it back
static void t_guest_reserve_anywhere(void) {
    const uint64_t len = 4ull << 20;
    GfxhostGuestRegion r;
    lib_region(&r, 1, 0x80000000ull, len);
    b2_leave_error();
    CHECK_RES(gfxhost_guest_reserve(&r, 0), GFXHOST_OK);
    EXPECT_EQ(b2_err_len(NULL), 0);                                  // success clears the last error (§0)
    CHECK(r.host_base != NULL);
    EXPECT_EQ((uintptr_t)r.host_base % (2u << 20), 0);
    EXPECT_EQ(r.reserve_kind, GFXHOST_RESERVE_LIBRARY);
    EXPECT(r.os_reserved[0] != 0 || r.os_reserved[1] != 0);         // the OS data the library recorded
    EXPECT_EQ(r.size, sizeof r);                                    // nothing else changed
    EXPECT_EQ(r.reserved_len, len);
    EXPECT_EQ(r.guest_base, 0x80000000ull);
    unsigned char vec[2];
    EXPECT_EQ(mincore(r.host_base, 8192, vec), 0);                  // mapped (ENOMEM if it weren't)
    pid_t pid = fork();                                              // and inaccessible: a read faults
    CHECK(pid >= 0);
    if (pid == 0) {
        signal(SIGSEGV, SIG_DFL);
        signal(SIGBUS, SIG_DFL);
        th_no_core();
        volatile uint8_t v = *(volatile uint8_t *)r.host_base;
        (void)v;
        _exit(0);
    }
    int st = 0;
    CHECK_EQ(waitpid(pid, &st, 0), pid);
    EXPECT(WIFSIGNALED(st) && (WTERMSIG(st) == SIGSEGV || WTERMSIG(st) == SIGBUS));
    CHECK_RES(gfxhost_guest_release(&r), GFXHOST_OK);
    EXPECT(r.host_base == NULL);
    EXPECT_EQ(r.reserve_kind, GFXHOST_RESERVE_PORT);
    EXPECT_EQ(r.os_reserved[0], 0);
    EXPECT_EQ(r.os_reserved[1], 0);
    CHECK_RES(gfxhost_guest_release(&r), GFXHOST_E_INVALID);            // twice: no longer the library's
}

// §1.3 r10 guest_reserve at an address: exactly there; a range in use is never replaced (E_NO_MEMORY)
static void t_guest_reserve_fixed_no_replace(void) {
    const uint64_t len = 2ull << 20;
    GfxhostGuestRegion a, b;
    lib_region(&a, 1, 0x80000000ull, len);
    CHECK_RES(gfxhost_guest_reserve(&a, 0), GFXHOST_OK);
    void *at = a.host_base;
    CHECK_RES(gfxhost_guest_release(&a), GFXHOST_OK);                   // now free: ask for it by address
    lib_region(&a, 1, 0x80000000ull, len);
    a.host_base = at;
    CHECK_RES(gfxhost_guest_reserve(&a, 0), GFXHOST_OK);
    EXPECT(a.host_base == at);
    lib_region(&b, 2, 0x80000000ull, len);
    b.host_base = at;                                                // taken by a
    CHECK_RES(gfxhost_guest_reserve(&b, 0), GFXHOST_E_NO_MEMORY);
    EXPECT(b.host_base == at);                                       // C5: nothing written on error
    EXPECT_EQ(b.reserve_kind, GFXHOST_RESERVE_PORT);
    CHECK(b2_err_len(NULL) > 0);
    CHECK_RES(gfxhost_guest_release(&a), GFXHOST_OK);
}

// §1.3 r10 guest_reserve / release refusals
static void t_guest_reserve_invalid(void) {
    GfxhostGuestRegion r;
    CHECK_RES(gfxhost_guest_reserve(NULL, 0), GFXHOST_E_INVALID);
    lib_region(&r, 1, 0, 0);
    CHECK_RES(gfxhost_guest_reserve(&r, 0), GFXHOST_E_INVALID);         // length 0
    lib_region(&r, 1, 0, (2ull << 20) + 4096);
    CHECK_RES(gfxhost_guest_reserve(&r, 0), GFXHOST_E_INVALID);         // not a multiple of 2 MB
    lib_region(&r, 1, 0, 2ull << 20);
    r.host_base = (void *)(uintptr_t)((2u << 20) + 4096);
    CHECK_RES(gfxhost_guest_reserve(&r, 0), GFXHOST_E_INVALID);         // misaligned address
    lib_region(&r, 1, 0, 2ull << 20);
    r.size = 8;
    CHECK_RES(gfxhost_guest_reserve(&r, 0), GFXHOST_E_INVALID);         // C1
    CHECK_RES(gfxhost_guest_release(NULL), GFXHOST_E_INVALID);
    lib_region(&r, 1, 0, 2ull << 20);
    r.host_base = b2_reserve(2ull << 20);                            // the port's own reservation
    CHECK_RES(gfxhost_guest_release(&r), GFXHOST_E_INVALID);
    r.reserve_kind = GFXHOST_RESERVE_LIBRARY;                          // claimed, but not the library's
    CHECK_RES(gfxhost_guest_release(&r), GFXHOST_E_INVALID);
}

// §1.2 r10: create refuses an unknown reserve_kind, os_reserved with PORT, and a LIBRARY claim it didn't make
static void t_create_region_reserve_kind(void) {
    const uint64_t mb2 = 2ull << 20;
    B2Env e;
    GfxhostGuestRegion r;
    b2_env_init(&e, B2_SYNC);
    e.cfg.regions = &r;
    e.cfg.region_count = 1;
    b2_region(&r, 1, 0x80000000ull, mb2);
    r.reserve_kind = 2;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    r.reserve_kind = GFXHOST_RESERVE_PORT;
    r.os_reserved[1] = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    r.os_reserved[1] = 0;
    r.reserve_kind = GFXHOST_RESERVE_LIBRARY;                          // the port's mmap, claimed as the library's
    b2_create_fails(&e, GFXHOST_E_INVALID);
    r.size = (uint32_t)sizeof r - 16;                                // C1: an array element of another size
    r.reserve_kind = GFXHOST_RESERVE_PORT;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

// §1.2 r10: a region gfxhost_guest_reserve made is accepted, and released after destroy
static void t_create_region_library_reserved(void) {
    const uint64_t mb2 = 2ull << 20;
    B2Env e;
    GfxhostGuestRegion r;
    lib_region(&r, 1, 0x80000000ull, mb2);
    CHECK_RES(gfxhost_guest_reserve(&r, 0), GFXHOST_OK);
    b2_env_init(&e, B2_SYNC);
    e.cfg.regions = &r;
    e.cfg.region_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
    CHECK_RES(gfxhost_guest_release(&r), GFXHOST_OK);
}

// ---- neutral thread placement (GfxhostThreadPlacement.cpu_kind / prio_class, GfxhostThreadInfo.placement; r10)
static GfxhostThreadPlacement place(uint32_t role) {
    GfxhostThreadPlacement p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    p.role = role;
    p.priority = GFXHOST_PRIO_INHERIT;
    return p;
}

static void t_placement_kind_values(void) {   // header: ANY and INHERIT are 0 (a zeroed struct asks for nothing)
    CHECK_EQ(GFXHOST_CPU_ANY, 0);
    CHECK_EQ(GFXHOST_PRIO_CLASS_INHERIT, 0);
    CHECK(GFXHOST_CPU_PERF != GFXHOST_CPU_EFFICIENT && GFXHOST_CPU_PERF != 0 && GFXHOST_CPU_EFFICIENT != 0);
    CHECK(GFXHOST_PRIO_CLASS_BACKGROUND < GFXHOST_PRIO_CLASS_NORMAL && GFXHOST_PRIO_CLASS_NORMAL < GFXHOST_PRIO_CLASS_HIGH &&
          GFXHOST_PRIO_CLASS_HIGH < GFXHOST_PRIO_CLASS_LATENCY);
    CHECK((GFXHOST_PLACED_CPU_FAILED & GFXHOST_PLACED_PRIO_FAILED) == 0);
}

// §1.2 r10: cpu_kind and prio_class are selectors: an unknown value is E_INVALID; every known one is accepted
static void t_placement_unknown_kind_refused(void) {
    B2Env e;
    GfxhostThreadPlacement p[2] = { place(GFXHOST_ROLE_RENDER), place(GFXHOST_ROLE_SHADER_WORKER) };
    b2_env_init(&e, B2_SYNC);
    e.cfg.threads = p;
    e.cfg.thread_count = 2;
    p[1].cpu_kind = GFXHOST_CPU_EFFICIENT + 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    p[1].cpu_kind = GFXHOST_CPU_ANY;
    p[1].prio_class = GFXHOST_PRIO_CLASS_LATENCY + 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    p[0].cpu_kind = GFXHOST_CPU_PERF;
    p[0].prio_class = GFXHOST_PRIO_CLASS_LATENCY;
    p[1].cpu_kind = GFXHOST_CPU_EFFICIENT;
    p[1].prio_class = GFXHOST_PRIO_CLASS_BACKGROUND;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

// §1.2 r10 / header: placement is best effort, so a placement no OS could honour (only CPU 255, nice -20) is not a
// create error
static void t_placement_unsatisfiable_accepted(void) {
    B2Env e;
    GfxhostThreadPlacement p[1] = { place(GFXHOST_ROLE_RENDER) };
    p[0].cpu_mask[3] = 1ull << 63;                                   // CPU 255
    p[0].priority = -20;
    b2_env_init(&e, B2_SYNC);
    e.cfg.threads = p;
    e.cfg.thread_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

// §1.4 r10: what didn't take effect is reported per thread (GfxhostThreadInfo.placement) and logged
static void t_placement_failure_reported(void) {
    B2Env e;
    GfxhostThreadPlacement p[1] = { place(GFXHOST_ROLE_RENDER) };
    p[0].cpu_mask[3] = 1ull << 63;                                   // CPU 255: not in any test machine's set
    p[0].priority = -20;                                             // needs CAP_SYS_NICE / RLIMIT_NICE
    b2_env_init(&e, 0);
    e.cfg.threads = p;
    e.cfg.thread_count = 1;
    unsigned warns = b2_log_count[GFXHOST_LOG_WARN];
    GfxhostInstance *inst = b2_create(&e);
    GfxhostThreadInfo t[64];
    memset(t, 0, sizeof t);
    for (unsigned i = 0; i < 64; i++) t[i].size = (uint32_t)sizeof t[i];
    uint32_t n = gfxhost_threads(inst, t, 64);
    unsigned render = 0;
    for (uint32_t i = 0; i < n && i < 64; i++) {
        if (t[i].role != GFXHOST_ROLE_RENDER) continue;
        render++;
        EXPECT(t[i].placement & GFXHOST_PLACED_CPU_FAILED);
        if (geteuid() != 0) EXPECT(t[i].placement & GFXHOST_PLACED_PRIO_FAILED);
    }
    EXPECT(render > 0);
    EXPECT(b2_log_count[GFXHOST_LOG_WARN] > warns);                    // logged
    b2_destroy(&e);
}

// §1.4 r10: a placement the OS honours reports nothing
static void t_placement_success_reports_nothing(void) {
    B2Env e;
    GfxhostThreadPlacement p[1] = { place(GFXHOST_ROLE_RENDER) };
    p[0].cpu_kind = GFXHOST_CPU_PERF;                                  // all cores where they are alike (CI)
    p[0].prio_class = GFXHOST_PRIO_CLASS_BACKGROUND;                   // lowering is always allowed
    int creator = getpriority(PRIO_PROCESS, 0);
    if (creator > 10) p[0].priority = creator;   // (a build slot at nice 19: BACKGROUND's 10 would be a raise; D6)
    b2_env_init(&e, 0);
    e.cfg.threads = p;
    e.cfg.thread_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostThreadInfo t[64];
    memset(t, 0, sizeof t);
    for (unsigned i = 0; i < 64; i++) t[i].size = (uint32_t)sizeof t[i];
    uint32_t n = gfxhost_threads(inst, t, 64);
    for (uint32_t i = 0; i < n && i < 64; i++)
        if (t[i].role == GFXHOST_ROLE_RENDER) EXPECT_EQ(t[i].placement, 0);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_prot_values, "CONTRACTS §1.3 r10; header GFXHOST_PROT_*"),
    TH_CASE(t_guest_prot_refused, "CONTRACTS §1.3 r10 (B3)"),
    TH_CASE(t_fault_kind_values, "CONTRACTS §1.3 r10; header GFXHOST_GUEST_FAULT_*"),
    TH_CASE(t_handle_fault_kinds, "CONTRACTS §0 table, §1.3 r10"),
    TH_CASE(t_handle_fault_other_thread, "CONTRACTS §0 lane H, §1.3 r10"),
    TH_CASE(t_handle_fault_uncommitted, "CONTRACTS §1.3 r10 (B3)"),
    TH_CASE(t_guest_reserve_anywhere, "CONTRACTS §1.3 r10 guest_reserve / release"),
    TH_CASE(t_guest_reserve_fixed_no_replace, "CONTRACTS §1.3 r10 guest_reserve"),
    TH_CASE(t_guest_reserve_invalid, "CONTRACTS §1.3 r10 guest_reserve / release; §0 C1"),
    TH_CASE(t_create_region_reserve_kind, "CONTRACTS §1.2 r10; header GfxhostGuestRegion"),
    TH_CASE(t_create_region_library_reserved, "CONTRACTS §1.2 r10, §1.3 r10"),
    TH_CASE(t_placement_kind_values, "header GfxhostThreadPlacement r10; "),
    TH_CASE(t_placement_unknown_kind_refused, "CONTRACTS §1.2 r10; F5.15"),
    TH_CASE(t_placement_unsatisfiable_accepted, "CONTRACTS §1.2 r10 (best effort); F5.15"),
    TH_CASE(t_placement_failure_reported, "CONTRACTS §1.4 r10; F5.15 (B3)"),
    TH_CASE(t_placement_success_reports_nothing, "CONTRACTS §1.4 r10; F5.15 (B3)"),
};
TH_MAIN(cases)
