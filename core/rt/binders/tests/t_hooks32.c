// binders/nxglue_rt_hooks.h on an A32 port (make binders-hooks): the AAPCS32 guest call (r0-r3, args 5..8 on the guest
// stack, r0-r3 / r12 / sp / lr kept), the safe guest peek below 4 GB (mapped, unmapped), and the hook table's A32 answer
// (rows checked, "off (A32: ...)"; hook + ctx rows too), nxrt_guest_adrp_ref 0. The guest window is a mapping below 4 GB. SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "rt.h"
static char g_log[512];
static void test_log(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    vsnprintf(g_log, sizeof g_log, f, ap);
    va_end(ap);
    fputs(g_log, stdout);
}
#undef LOG
#define LOG(...) test_log(__VA_ARGS__)
#include "nxglue_rt_hooks.h"
#include "hooks_catchup_stubs.h"

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

#define WIN 0x30000000u   // the test's guest window (3 pages; the third unmapped)
static NxrtModule g_main;
static NxrtBuildId g_build = {{1, 2, 3, 4, 5, 6, 7, 8}, "1.0.0", 0, 7};
const NxrtModule *nxrt_module(const char *name) { return !strcmp(name, "main") ? &g_main : NULL; }
uint64_t nxrt_symbol(const char *name) { (void)name; return 0; }
const NxrtBuildId *nxrt_build(void) { return &g_build; }
static void lifted(Cpu32 *c) { (void)c; }
GuestFn32 dispatch32_lookup(uint32_t addr) { return addr >= WIN && addr < WIN + 0x100 ? lifted : NULL; }
void rt_fatal_trace(void) { abort(); }
static uint32_t g_seen[8], g_called, g_sp;
void guest_call32(Cpu32 *c, uint32_t addr) {   // "guest code": AAPCS32 arguments, sums them, clobbers r0-r3, r12, sp, lr
    g_called = addr, g_sp = c->r[13];
    memcpy(g_seen, c->r, 16);
    for (int k = 0; k < 4; k++) memcpy(&g_seen[4 + k], (void *)(uintptr_t)(c->r[13] + 4u * k), 4);
    uint32_t s = 0;
    for (int i = 0; i < 4; i++) s += c->r[i];
    for (int i = 0; i < 4; i++) s += g_seen[4 + i];
    for (int i = 0; i < 4; i++) c->r[i] = 0xdead0000u + (uint32_t)i;
    c->r[12] = 0xdead12, c->r[13] = 0x1234, c->r[14] = 0xbad;
    c->r[0] = s;
}
static void hook(Cpu32 *c) { (void)c; }
static void hook_ctx(Cpu32 *c, GuestFn32 orig, void *ctx) { (void)c, (void)orig, (void)ctx; }

int main(void) {
    long pg = sysconf(_SC_PAGESIZE);
    uint8_t *m = mmap((void *)(uintptr_t)WIN, 3 * (size_t)pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (m != (uint8_t *)(uintptr_t)WIN) { printf("t_hooks32: SKIP (no mapping at %x)\n", WIN); return 0; }
    munmap(m + 2 * pg, (size_t)pg);
    memset(m, 0, 2 * (size_t)pg);

    // AAPCS32 call: 6 arguments (r0-r3 + 2 words on the stack), registers kept
    Cpu32 c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 16; i++) c.r[i] = 0x100u + (uint32_t)i;
    c.r[13] = WIN + 2 * (uint32_t)pg - 0x40 + 4;   // a caller sp that is only 4-byte aligned
    Cpu32 want = c;
    memset((void *)(uintptr_t)(WIN + 2 * (uint32_t)pg - 0x40 + 4), 0x77, 0x3c);
    uint64_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint64_t r = nxrt_guest_call(&c, 0x30000040, 6, a);
    CHECK(g_called == 0x30000040, "called %x", g_called);
    CHECK(g_seen[0] == 1 && g_seen[3] == 4 && g_seen[4] == 5 && g_seen[5] == 6, "args %u %u %u %u", g_seen[0], g_seen[3], g_seen[4], g_seen[5]);
    CHECK((g_sp & 7) == 0 && g_sp < want.r[13], "the call's sp 8-byte aligned below the caller's: %x", g_sp);
    CHECK(r == 1 + 2 + 3 + 4 + 5 + 6 + g_seen[6] + g_seen[7], "result %llu", (unsigned long long)r);
    CHECK(!memcmp(c.r, want.r, sizeof c.r), "r0-r15 restored");
    r = nxrt_guest_call(&c, 0x30000040, 8, a);
    CHECK(r == 36 && g_seen[7] == 8 && !memcmp(c.r, want.r, sizeof c.r), "8 arguments: %llu", (unsigned long long)r);
    r = nxrt_guest_call(&c, 0x30000040, 2, a);
    CHECK(g_seen[0] == 1 && g_seen[1] == 2 && g_seen[2] == 0x102 && g_sp == want.r[13], "2 arguments: no stack frame");

    // peek below 4 GB
    uint32_t w = 0;
    m[0x10] = 0x11, m[0x11] = 0x22, m[0x12] = 0x33, m[0x13] = 0x44;
    CHECK(nxrt_guest_peek(WIN + 0x10, &w, 4) && w == 0x44332211u, "peek mapped: %08x", w);
    w = 0x55555555u;
    CHECK(!nxrt_guest_peek(WIN + 2 * (uint32_t)pg, &w, 4) && w == 0x55555555u, "peek unmapped: false, out untouched");

    // hook table on A32: rows checked, nothing installed (no address override in guest-lifter a32)
    g_main.size = sizeof g_main, g_main.name = "main", g_main.base = WIN, g_main.bytes = 2 * (uint64_t)pg;
    NxrtHookSite s[] = {{.offset = 0x10, .expect = {0x44332211u}, .nexpect = 1, .fn = hook, .name = "x"}};
    CHECK(nxrt_hook_sites(s, 1, "a32") == 0 && strstr(g_log, "[hook] a32: off (A32: no address override"), "A32 table: %s", g_log);
    s[0].expect[0] = 1;
    CHECK(nxrt_hook_sites(s, 1, "a32") == 0 && strstr(g_log, "word 0 at main+0x10 is 44332211"), "A32 mismatch: %s", g_log);

    // the catch-up driver on A32: same shape; the tick row is checked, nothing installed (no address override yet)
    {
        static const NxrtHookSite tick[] = {{.offset = 0x10, .name = "tick"}};
        NxrtCatchup cfg = {.tick = tick, .ntick = 1};
        CHECK(!nxrt_catchup_install(&cfg) && strstr(g_log, "[catchup] off (no tick site"), "A32 catch-up: off (%s)", g_log);
    }
    // game-hooks-2 on A32: a hook + ctx row is checked like any row (fn and hook both set fails it); the adrp decoder
    // answers 0
    s[0].expect[0] = 0x44332211u, s[0].fn = NULL, s[0].hook = hook_ctx, s[0].ctx = (void *)1;
    CHECK(nxrt_hook_sites(s, 1, "a32h") == 0 && strstr(g_log, "[hook] a32h: off (A32: no address override"), "A32 hook row: %s", g_log);
    s[0].fn = hook;
    CHECK(nxrt_hook_sites(s, 1, "a32b") == 0 && strstr(g_log, "fn and hook both set"), "A32 both set: %s", g_log);
    CHECK(nxrt_guest_adrp_ref(WIN, 1, 0, 16) == 0, "A32 adrp ref: 0");

    printf("t_hooks32: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
