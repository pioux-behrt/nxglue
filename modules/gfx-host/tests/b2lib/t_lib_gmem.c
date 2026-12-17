// White-box tests of library-owned guest memory (src/api/gmem.c; CONTRACTS §1.3): commit
// reads 0, decommit makes pages inaccessible (a forked child faults), overlapping commits keep contents, zero; write
// tracking per host page through gfxhost_handle_fault from a SIGSEGV handler (in forked children); aliases share
// pages and their tracking; os_write pairs let the kernel write tracked pages; the chunk table backs chunks with
// pools when touched, never at commit; the call's errors.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

static const uint64_t MB2 = 2ull << 20;
#define PG 4096u

static GfxhostGuestRegion g_r[2];
static B2Env g_e;
// the fork-based tests track with mprotect: a forked child keeps no userfaultfd registration (D43)
static const char *g_track = "mprotect";
static GfxhostSetting g_set[2];
// the GPU backing the region asks for: NULL = auto (udmabuf where /dev/udmabuf exists, else import). guest_alias needs a memfd
// backing, so its test names shadow: the same result on every box (a container or a minimal build image has no /dev/udmabuf)
static const char *g_mem;
static GfxhostInstance *env(uint32_t flags0, uint64_t len0, int mapped) {
    b2_env_init(&g_e, B2_SYNC);
    memset(g_set, 0, sizeof g_set);
    g_set[0].size = (uint32_t)sizeof g_set[0], g_set[0].origin = GFXHOST_SETTING_ORIGIN_USER;
    g_set[0].key = "GFXHOST_GUEST_TRACKING", g_set[0].value = g_track;
    g_set[1] = g_set[0], g_set[1].key = "GFXHOST_GUEST_MEMORY", g_set[1].value = g_mem;
    g_e.cfg.settings = g_set, g_e.cfg.setting_count = g_mem ? 2 : 1;
    b2_region(&g_r[0], 1, 0x80000000ull, len0);
    g_r[0].flags = flags0;
    if (mapped) {
        b2_region(&g_r[1], 2, 0x100000000ull, MB2);
        g_r[1].kind = GFXHOST_MEM_MAPPED;
    }
    g_e.cfg.regions = g_r, g_e.cfg.region_count = mapped ? 2 : 1;
    return b2_create(&g_e);
}

// a child that touches p: 0 it survived, else the signal it died of
static int child_touch(volatile uint8_t *p, int write) {
    pid_t c = fork();
    if (c == 0) {
        th_no_core();
        if (write) *p = 1;
        else (void)*p;
        _exit(0);
    }
    int st = 0;
    waitpid(c, &st, 0);
    return WIFSIGNALED(st) ? WTERMSIG(st) : 0;
}

static GfxhostInstance *g_fi;
static volatile sig_atomic_t g_faults;
static void on_segv(int sig, siginfo_t *si, void *uc) {
    (void)sig, (void)uc;
    g_faults++;
    if (gfxhost_handle_fault(g_fi, si->si_addr, 1, GFXHOST_GUEST_FAULT_ACCESS)) return;
    _exit(77);   // not the library's: the port would chain it
}
static void handler_on(GfxhostInstance *inst) {
    g_fi = inst;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_segv;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, NULL);
}
static int wait_child(pid_t c) {
    int st = 0;
    waitpid(c, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 100 + WTERMSIG(st);
}

static void t_lib_gmem_commit_decommit_zero(void) {   // §1.3 commit reads 0; decommit; overlap keeps contents; zero
    GfxhostInstance *inst = env(0, MB2, 0);
    uint8_t *b = g_r[0].host_base;
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 3 * PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    EXPECT_EQ(b[0] | b[PG] | b[2 * PG + 100], 0);
    memset(b, 0xab, 3 * PG);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 2 * PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    EXPECT_EQ(b[PG + 5], 0xab);   // overlapping: contents kept
    CHECK_RES(gfxhost_guest_decommit(inst, 1, PG, PG), GFXHOST_OK);
    EXPECT_EQ(child_touch(b + PG, 0), SIGSEGV);
    EXPECT_EQ(child_touch(b + 4 * PG, 0), SIGSEGV);   // never committed
    EXPECT_RES(gfxhost_guest_decommit(inst, 1, 8 * PG, PG), GFXHOST_OK);   // never committed: no-op
    CHECK_RES(gfxhost_guest_commit(inst, 1, PG, PG, GFXHOST_PROT_READ), GFXHOST_OK);
    EXPECT_EQ(b[PG + 5], 0);   // decommitted contents are gone
    EXPECT_EQ(child_touch(b + PG, 1), SIGSEGV);   // READ: a write faults (not tracked: the port's to handle)
    EXPECT_EQ(gfxhost_handle_fault(inst, b + PG, 1, GFXHOST_GUEST_FAULT_ACCESS), 0);
    CHECK_RES(gfxhost_guest_zero(inst, 1), GFXHOST_OK);
    EXPECT_EQ(b[0] | b[2 * PG + 7], 0);
    b[0] = 3;   // commits and protections stay
    EXPECT_EQ(b[0], 3);
    CHECK_RES(gfxhost_guest_protect(inst, 1, 0, PG, GFXHOST_PROT_NONE), GFXHOST_OK);
    EXPECT_EQ(child_touch(b, 0), SIGSEGV);
    b2_destroy(&g_e);
    EXPECT_EQ(child_touch(b + 2 * PG, 0), SIGSEGV);   // destroy: the reservation is inaccessible again
}

static void t_lib_gmem_errors(void) {   // §1.3 Results
    GfxhostInstance *inst = env(0, MB2, 0);
    EXPECT_RES(gfxhost_guest_commit(inst, 9, 0, PG, GFXHOST_PROT_READ), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_guest_commit(inst, 1, 0, 0, GFXHOST_PROT_READ), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_guest_commit(inst, 1, 100, PG, GFXHOST_PROT_READ), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_guest_commit(inst, 1, 0, PG + 1, GFXHOST_PROT_READ), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_guest_commit(inst, 1, MB2 - PG, 2 * PG, GFXHOST_PROT_READ), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_guest_protect(inst, 1, 0, PG, GFXHOST_PROT_READ), GFXHOST_E_INVALID);   // not committed
    EXPECT_RES(gfxhost_guest_decommit(inst, 9, 0, PG), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_guest_alias(inst, 1, 0, PG, 0x100000000ull), GFXHOST_E_INVALID);   // no MAPPED region there
    b2_destroy(&g_e);
    // a PORT_BACKED region: its pages are the port's
    inst = env(GFXHOST_MEM_PORT_BACKED, MB2, 0);
    EXPECT_RES(gfxhost_guest_commit(inst, 1, 0, PG, GFXHOST_PROT_READ), GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "PORT_BACKED") != NULL);
    EXPECT_EQ(gfxhost_handle_fault(inst, g_r[0].host_base, 1, GFXHOST_GUEST_FAULT_ACCESS), 0);
    b2_destroy(&g_e);
}

static void t_lib_gmem_tracking(void) {   //  tracking: a write marks its page; a take reports and re-protects it
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, MB2, 0);
    volatile uint8_t *b = g_r[0].host_base;
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4 * PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 4 * PG, PG, GFXHOST_PROT_READ), GFXHOST_OK);
    pid_t c = fork();
    if (c == 0) {
        handler_on(inst);
        uint64_t bits[8];
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 0) _exit(1);   // fresh pages read 0: nothing to upload
        b[PG + 3] = 9;                                                // faults once, handled
        b[PG + 4] = 9;                                                // writable now: no fault
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 1 || bits[0] != 2u) _exit(2);
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 0) _exit(3);
        b[PG + 5] = 9, b[3 * PG] = 1;                                 // protected again by the take: two pages
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 2 || bits[0] != 0xau) _exit(4);
        if (b[PG + 3] != 9) _exit(5);
        if (gfxhost_guest_zero(inst, 1) || gfxhost__gmem_take(inst, 1, bits, 512) != 4) _exit(6);   // zeroed: written
        b[4 * PG] = 1;                                                // READ: not the library's
        _exit(8);
    }
    EXPECT_EQ(wait_child(c), 77);
    EXPECT_EQ(gfxhost_handle_fault(inst, (uint8_t *)b + 6 * PG, 1, GFXHOST_GUEST_FAULT_ACCESS), 0);   // not committed
    EXPECT_EQ(gfxhost_handle_fault(inst, (uint8_t *)b + PG, 1, 9), 0);                                 // unknown kind
    EXPECT_EQ(gfxhost_handle_fault(NULL, (uint8_t *)b + PG, 1, GFXHOST_GUEST_FAULT_ACCESS), 0);
    b2_destroy(&g_e);
}

static void t_lib_gmem_alias(void) {   //  aliases: one backing at two addresses; tracking per backing page
    g_mem = "shadow";
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, MB2, 1);
    g_mem = NULL;
    uint8_t *b = g_r[0].host_base, *m = g_r[1].host_base;
    const uint64_t at = g_r[1].guest_base;
    EXPECT_RES(gfxhost_guest_alias(inst, 1, 0, 2 * PG, at), GFXHOST_E_INVALID);   // not committed
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 2 * PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    CHECK_RES(gfxhost_guest_alias(inst, 1, 0, 2 * PG, at), GFXHOST_OK);
    EXPECT_RES(gfxhost_guest_alias(inst, 1, 0, PG, at + PG), GFXHOST_E_INVALID);    // overlaps the first alias
    EXPECT_RES(gfxhost_guest_alias(inst, 1, 0, PG, at + 3), GFXHOST_E_INVALID);     // not page-aligned
    pid_t c = fork();
    if (c == 0) {
        handler_on(inst);
        uint64_t bits[8];
        gfxhost__gmem_take(inst, 1, bits, 512);
        m[PG + 1] = 5;                                   // through the alias: the backing's page 1
        if (b[PG + 1] != 5) _exit(1);
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 1 || bits[0] != 2u) _exit(2);
        b[1] = 6;                                        // through the region: the alias sees it
        if (m[1] != 6) _exit(3);
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 1 || bits[0] != 1u) _exit(4);
        m[1] = 7;                                        // the take protected the alias too
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 1) _exit(5);
        _exit(0);
    }
    EXPECT_EQ(wait_child(c), 0);
    b2_destroy(&g_e);
}

static void t_lib_gmem_os_write(void) {   // §1.3 os_write pairs: the kernel writes a tracked page, marked dirty
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, MB2, 0);
    uint8_t *b = g_r[0].host_base;
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 2 * PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, NULL, 0), 0);
    int fd[2];
    CHECK(pipe(fd) == 0);
    CHECK(write(fd[1], "hello", 5) == 5);
    errno = 0;
    EXPECT(read(fd[0], b + PG, 5) == -1 && errno == EFAULT);   // write-protected for tracking: the kernel fails it
    gfxhost_os_write_begin(inst, b + PG, 5);
    EXPECT(read(fd[0], b + PG, 5) == 5);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, NULL, 0), 1);         // inside the pair: reported, left writable
    gfxhost_os_write_end(inst);
    EXPECT(memcmp(b + PG, "hello", 5) == 0);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, NULL, 0), 1);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, NULL, 0), 0);
    close(fd[0]), close(fd[1]);
    b2_destroy(&g_e);
}

static void t_lib_gmem_chunks(void) {   //  chunks: GPU backing follows pools when touched, never the commit
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, 256ull << 20, 0);
    GfxhostGmem *g = &inst->gmem[0];
    const uint64_t base = g_r[0].guest_base, ch = 64ull << 20;
    CHECK_EQ(g->chunk, ch);
    CHECK_EQ(g->nchunks, 4);
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 256ull << 20, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    for (uint32_t k = 0; k < 4; k++) EXPECT_EQ(g->chunks[k].backed, 0);   // the commit backs nothing on the GPU
    CHECK_EQ(gfxhost__gmem_pool_add(inst, base + ch + 4096, 1u << 20), 0);   // a pool in chunk 1
    EXPECT_EQ(g->chunks[1].pools, 1);
    EXPECT_EQ(g->chunks[1].backed, 0);                                       // registered, not touched
    EXPECT_EQ(gfxhost__gmem_touch(inst, base + 2 * ch, 4096), 0);            // chunk 2: no pool, never backed
    EXPECT_EQ(gfxhost__gmem_touch(inst, base + ch + 8192, 4096), 1);
    EXPECT_EQ(g->chunks[1].backed, 1);
    EXPECT_EQ(g->chunks[2].backed, 0);
    uint32_t c = 0;
    uint64_t co = 0;
    EXPECT_EQ(g->layout->locate(g, ch + 4096, 4096, &c, &co), 0);
    EXPECT_EQ(c, 1);
    EXPECT_EQ(co, 4096);
    EXPECT_EQ(g->layout->locate(g, ch - 4096, 8192, &c, &co), -1);   // straddles: shadowed
    gfxhost__gmem_pool_remove(inst, base + ch + 4096, 1u << 20);
    EXPECT_EQ(g->chunks[1].backed, 0);
    EXPECT_EQ(gfxhost__gmem_pool_add(inst, base + (256ull << 20), 4096), -1);   // outside the region
    b2_destroy(&g_e);
}

static void t_lib_gmem_pool_limit(void) {   // CONTRACTS §1.14 r15: one pool region <= 1 GiB with the whole heap off
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, 2048ull << 20, 0);
    const uint64_t base = g_r[0].guest_base;
    EXPECT_EQ(gfxhost__gmem_pool_add(inst, base, GFXHOST_MAX_POOL_REGION_BYTES + 4096), -1);   // refused
    EXPECT_EQ(gfxhost__gmem_pool_add(inst, base, GFXHOST_MAX_POOL_REGION_BYTES), 0);           // at the limit: fine
    gfxhost__gmem_pool_remove(inst, base, GFXHOST_MAX_POOL_REGION_BYTES);
    b2_destroy(&g_e);
}

static void t_lib_gmem_hot_pages(void) {   //  tracking, D42: pages written every frame stay writable, always dirty
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, MB2, 0);
    volatile uint8_t *b = g_r[0].host_base;
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4 * PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    pid_t c = fork();
    if (c == 0) {
        handler_on(inst);
        uint64_t bits[8], hot = 0, heated = 0, cooled = 0;
        for (unsigned f = 0; f < GFXHOST__HOT_AFTER; f++) {   // page 0 every frame, page 2 every other frame
            g_faults = 0;
            b[0] = (uint8_t)f;
            if (f % 2 == 0) b[2 * PG] = 1;
            if (g_faults != 1 + (f % 2 == 0)) _exit(10 + (int)f);   // each write faults: protected again by the take
            if (gfxhost__gmem_take(inst, 1, bits, 512) != 1 + (f % 2 == 0)) _exit(20 + (int)f);
        }
        gfxhost__gmem_hot(inst, 1, &hot, &heated, &cooled);
        if (hot != 1 || heated != 1) _exit(30);
        g_faults = 0;
        b[0] = 9;                                                     // hot: writable, no fault
        if (g_faults != 0) _exit(31);
        for (unsigned f = 0; f + 1 < GFXHOST__HOT_HOLD; f++)          // reported by every take, written or not
            if (gfxhost__gmem_take(inst, 1, bits, 512) != 1 || bits[0] != 1u) _exit(32);
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 1) _exit(33);   // the hold's last take: protected again
        gfxhost__gmem_hot(inst, 1, &hot, &heated, &cooled);
        if (hot != 0 || cooled != 1) _exit(34);
        if (gfxhost__gmem_take(inst, 1, bits, 512) != 0) _exit(35);   // cold again: clean until written
        b[0] = 1;
        if (g_faults != 1) _exit(36);
        if (gfxhost_guest_decommit(inst, 1, 0, PG)) _exit(37);
        _exit(0);
    }
    EXPECT_EQ(wait_child(c), 0);
    b2_destroy(&g_e);
}

static void t_lib_gmem_uffd(void) {   //  tracking, D43: userfaultfd write-protect + PAGEMAP_SCAN, no faults at all
    g_track = "auto";
    g_mem = "shadow";   // memfd backing on every box: the alias leg below needs it (CI: no /dev/udmabuf, lavapipe imports)
    GfxhostInstance *inst = env(GFXHOST_MEM_GPU, MB2, 1);
    g_track = "mprotect";
    g_mem = NULL;
    volatile uint8_t *b = g_r[0].host_base, *m = g_r[1].host_base;
    GfxhostGmem *g = &inst->gmem[0];
    uint64_t bits[8];
    CHECK_RES(gfxhost_guest_commit(inst, 1, 0, 4 * PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    if (g->track != GFXHOST__TR_UFFD) {   // (a kernel without it: the fallback is mprotect, tested above)
        EXPECT_EQ(g->track, GFXHOST__TR_MPROTECT);
        b2_destroy(&g_e);
        return;
    }
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 0);
    b[PG + 1] = 1, b[3 * PG] = 2;                       // no handler installed: writes don't fault
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 2);
    EXPECT_EQ(bits[0], 0xau);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 0);
    b[PG + 2] = 3;                                      // protected again by the take
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 1);
    CHECK_RES(gfxhost_guest_zero(inst, 1), GFXHOST_OK);  // zeroed: written
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 4);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 0);
    int fd[2];                                          // the kernel writes too, without an os_write pair
    CHECK(pipe(fd) == 0);
    CHECK(write(fd[1], "hi", 2) == 2);
    EXPECT(read(fd[0], (uint8_t *)b + 2 * PG, 2) == 2);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 1);
    EXPECT_EQ(bits[0], 4u);
    close(fd[0]), close(fd[1]);
    CHECK_RES(gfxhost_guest_alias(inst, 1, 0, 2 * PG, g_r[1].guest_base), GFXHOST_OK);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 0);
    m[PG + 9] = 4;                                      // through the alias: the backing's page 1
    EXPECT_EQ(b[PG + 9], 4);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 1);
    EXPECT_EQ(bits[0], 2u);
    CHECK_RES(gfxhost_guest_decommit(inst, 1, 3 * PG, PG), GFXHOST_OK);   // recommitted: a new mapping, tracked
    CHECK_RES(gfxhost_guest_commit(inst, 1, 3 * PG, PG, GFXHOST_PROT_READ | GFXHOST_PROT_WRITE), GFXHOST_OK);
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 0);
    b[3 * PG + 1] = 5;
    EXPECT_EQ(gfxhost__gmem_take(inst, 1, bits, 512), 1);
    EXPECT_EQ(bits[0], 8u);
    EXPECT_EQ(g->track, GFXHOST__TR_UFFD);
    b2_destroy(&g_e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_gmem_commit_decommit_zero, "CONTRACTS §1.3 commit, decommit, protect, zero; H10 (white-box)"),
    TH_CASE(t_lib_gmem_errors, "CONTRACTS §1.3 Results; H10 (white-box)"),
    TH_CASE(t_lib_gmem_pool_limit, "CONTRACTS §1.14 r15 region limit (white-box)"),
    TH_CASE(t_lib_gmem_tracking, " write tracking, CONTRACTS §1.3 handle_fault; H10 (white-box, fork)"),
    TH_CASE(t_lib_gmem_alias, "CONTRACTS §1.3 guest_alias, aliases; H10 (white-box, fork)"),
    TH_CASE(t_lib_gmem_os_write, "CONTRACTS §1.3 os_write pairs; H10 (white-box)"),
    TH_CASE(t_lib_gmem_hot_pages, " tracking: hot pages (D42); B3 H10 (white-box, fork)"),
    TH_CASE(t_lib_gmem_uffd, " tracking: userfaultfd + PAGEMAP_SCAN (D43); B3 H10 (white-box)"),
    TH_CASE(t_lib_gmem_chunks, " chunks: GPU backing with pools; H10 (white-box)"),
};
TH_MAIN(cases)
