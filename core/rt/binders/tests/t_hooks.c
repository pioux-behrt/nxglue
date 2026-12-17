// binders/nxglue_rt_hooks.h on an A64 port (make binders-hooks): hook-site tables (a good table, a word mismatch, an
// OPTIONAL miss, rows for another build), hook + ctx rows (one body, the trampoline pool, exhaustion), a kept body
// (NXRT_HOOK_KEEP: empty slot, installed by name and by offset), the adrp+add decoder on a hand-built function, the
// register-saving guest call, the safe guest peek (mapped, unmapped,
// across pages). The loader and dispatch names are stand-ins over one host buffer ("main"). SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "rt.h"
static char g_log[512];
static void test_log(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    size_t at = strlen(g_log);   // (appends: reset clears)
    vsnprintf(g_log + at, sizeof g_log - at, f, ap);
    va_end(ap);
    fputs(g_log + at, stdout);
}
#undef LOG
#define LOG(...) test_log(__VA_ARGS__)
#include "nxglue_rt_hooks.h"
#include "hooks_catchup_stubs.h"
#include "nxglue_rt_al.h"

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// ---- stand-ins: the loader (one module "main" over g_text), its build (tag 7), dispatch, overrides, guest calls
static uint32_t g_text[0x400] __attribute__((aligned(16)));
static NxrtModule g_main;
static NxrtBuildId g_build = {{1, 2, 3, 4, 5, 6, 7, 8}, "1.0.0", 0, 7};
const NxrtModule *nxrt_module(const char *name) { return !strcmp(name, "main") ? &g_main : NULL; }
uint64_t nxrt_symbol(const char *name) {
    return !strcmp(name, "_ZN4Game4stepEv") ? g_main.base + 0x100 : !strcmp(name, "_ZN4Game4keptEv") ? g_main.base + 0x200 : 0;
}
const NxrtBuildId *nxrt_build(void) { return &g_build; }
static void lifted(Cpu *c) { (void)c; }
static void game_tick(Cpu *c);   // (the catch-up tests' game tick at main+0x240)
GuestFn dispatch_lookup(uint64_t addr) {
    if (addr == g_main.base + 0x240) return game_tick;
    return addr >= g_main.base && addr < g_main.base + 0x800 ? lifted : NULL;
}
static struct { uint64_t addr; HostFn fn; } g_ov[128];
static int g_nov;
void hle_override(uint64_t addr, HostFn fn, const char *name) { (void)name; g_ov[g_nov].addr = addr, g_ov[g_nov++].fn = fn; }
void rt_fatal_trace(void) { abort(); }
static uint64_t g_seen[8], g_called;
void guest_call(Cpu *c, uint64_t addr) {   // "guest code": sums its arguments, clobbers every caller-saved register
    g_called = addr;
    memcpy(g_seen, c->x, sizeof g_seen);
    uint64_t s = 0;
    for (int i = 0; i < 8; i++) s += c->x[i];
    for (int i = 0; i <= 18; i++) c->x[i] = 0xdead0000u + (uint64_t)i;
    c->x[30] = 0xbad;
    c->x[0] = s;
}
static void hook_a(Cpu *c) { (void)c; }
static void hook_b(Cpu *c) { (void)c; }

static void reset(void) { g_nov = 0, g_log[0] = 0; }

static void t_sites(void) {
    g_main.size = sizeof g_main, g_main.name = "main", g_main.base = (uint64_t)(uintptr_t)g_text, g_main.bytes = sizeof g_text;
    g_text[0x10] = 0xa9be4ff4u, g_text[0x11] = 0xa9017bfdu;   // main+0x40
    g_text[0x40] = 0xf81e0ff3u;                                // main+0x100 (_ZN4Game4stepEv)
    GuestFn oa = NULL, ob = NULL;
    // a good table: one row by offset (words checked), one by symbol, one for another build (ignored)
    NxrtHookSite good[] = {
        {.build_tag = 7, .offset = 0x40, .expect = {0xa9be4ff4u, 0xa9017bfdu}, .nexpect = 2, .fn = hook_a, .orig = &oa, .name = "frame"},
        {.symbol = "_ZN4Game4stepEv", .expect = {0xf81e0ff3u}, .nexpect = 1, .fn = hook_b, .orig = &ob, .name = "step"},
        {.build_tag = 9, .offset = 0x7f0, .expect = {1}, .nexpect = 1, .fn = hook_b, .name = "other build"},
    };
    reset();
    uint32_t n = nxrt_hook_sites(good, 3, "good");
    CHECK(n == 2 && g_nov == 2, "good table: %u sites, %d overrides", n, g_nov);
    CHECK(oa == lifted && ob == lifted, "good table: orig out");
    CHECK(g_ov[0].addr == g_main.base + 0x40 && g_ov[0].fn == hook_a && g_ov[1].addr == g_main.base + 0x100, "good table: addresses");
    CHECK(!strcmp(g_log, "[hook] good: 2 sites\n"), "good table line: %s", g_log);

    // a word mismatch in a required row: nothing installed
    NxrtHookSite bad[] = {
        {.offset = 0x100, .fn = hook_a, .name = "fine"},
        {.offset = 0x40, .expect = {0xa9be4ff4u, 0x12345678u}, .nexpect = 2, .fn = hook_b, .name = "frame"},
    };
    reset();
    n = nxrt_hook_sites(bad, 2, "bad");
    CHECK(n == 0 && g_nov == 0, "word mismatch: %u sites, %d overrides", n, g_nov);
    CHECK(strstr(g_log, "[hook] bad: off (frame: word 1 at main+0x40 is a9017bfd, expected 12345678)"), "mismatch line: %s", g_log);

    // an OPTIONAL row that misses (no symbol): skipped, the rest installs
    NxrtHookSite opt[] = {
        {.flags = NXRT_HOOK_OPTIONAL, .symbol = "_ZN4Game7missingEv", .fn = hook_a, .name = "extra"},
        {.offset = 0x40, .fn = hook_b, .name = "frame"},
    };
    reset();
    n = nxrt_hook_sites(opt, 2, "opt");
    CHECK(n == 1 && g_nov == 1 && g_ov[0].fn == hook_b, "optional miss: %u sites", n);
    CHECK(strstr(g_log, "[hook] opt: 1 sites (1 optional skipped; extra: no symbol _ZN4Game7missingEv)"), "optional line: %s", g_log);
    // the same row without OPTIONAL turns the table off
    opt[0].flags = 0;
    reset();
    CHECK(nxrt_hook_sites(opt, 2, "req") == 0 && g_nov == 0, "required miss installs nothing");

    // a wrong build tag: every row is for another build
    NxrtHookSite other[] = {{.build_tag = 3, .offset = 0x40, .fn = hook_a, .name = "frame"}};
    reset();
    CHECK(nxrt_hook_sites(other, 1, "v3") == 0 && g_nov == 0, "wrong build tag installs nothing");
    CHECK(strstr(g_log, "[hook] v3: off (no row for this build)"), "build line: %s", g_log);
    // unknown build (nxrt_build NULL is not reachable here: tag 0 rows still apply)
    NxrtHookSite any[] = {{.offset = 0x40, .fn = hook_a, .name = "frame"}};
    reset();
    CHECK(nxrt_hook_sites(any, 1, "any") == 1, "tag 0 row applies to every build");
    // other failures: no module, offset past the module, not a game function
    NxrtHookSite nomod[] = {{.module = "subsdk9", .offset = 0, .fn = hook_a, .name = "m"}};
    reset();
    CHECK(nxrt_hook_sites(nomod, 1, "nm") == 0 && strstr(g_log, "no module subsdk9"), "no module: %s", g_log);
    NxrtHookSite past[] = {{.offset = 0x10000, .fn = hook_a, .name = "p"}};
    reset();
    CHECK(nxrt_hook_sites(past, 1, "past") == 0 && strstr(g_log, "past the module"), "past: %s", g_log);
    NxrtHookSite nofn[] = {{.offset = 0x900, .fn = hook_a, .name = "d"}};
    reset();
    CHECK(nxrt_hook_sites(nofn, 1, "nofn") == 0 && strstr(g_log, "no game function at main+0x900"), "no fn: %s", g_log);
}

// ---- game-hooks-2: hook + ctx rows, the trampoline pool, kept bodies
static int g_body;
void hle__ZN4Game4keptEv__lifted(Cpu *c) { (void)c; g_body++; }   // (glgen --hle-keep: the game's body)
NXRT_HOOK_KEEP(_ZN4Game4keptEv)
static struct { GuestFn orig; void *ctx; int n; } g_hc;
static void hook_ctx(Cpu *c, GuestFn orig, void *ctx) { g_hc.orig = orig, g_hc.ctx = ctx, g_hc.n++; orig(c); }

static void t_ctx(void) {
    Cpu c;
    memset(&c, 0, sizeof c);
    // two rows, one body, distinct ctx: each row gets its own trampoline, the hook sees the row's ctx and orig
    GuestFn o0 = NULL;
    NxrtHookSite two[] = {
        {.offset = 0x40, .hook = hook_ctx, .ctx = (void *)10, .orig = &o0, .name = "d0"},
        {.symbol = "_ZN4Game4stepEv", .hook = hook_ctx, .ctx = (void *)11, .name = "d1"},
    };
    reset();
    uint32_t used = nxrt_hook__pool_used;
    CHECK(nxrt_hook_sites(two, 2, "ctx") == 2 && g_nov == 2 && nxrt_hook__pool_used == used + 2, "ctx table: %s", g_log);
    CHECK(o0 == lifted && g_ov[0].fn != g_ov[1].fn && g_ov[0].fn != NULL, "ctx table: two trampolines, orig out");
    memset(&g_hc, 0, sizeof g_hc);
    g_ov[1].fn(&c);
    CHECK(g_hc.n == 1 && g_hc.ctx == (void *)11 && g_hc.orig == lifted, "trampoline 1: ctx %p", g_hc.ctx);
    g_ov[0].fn(&c);
    CHECK(g_hc.n == 2 && g_hc.ctx == (void *)10 && g_hc.orig == lifted, "trampoline 0: ctx %p", g_hc.ctx);

    // fn and hook both set: the row fails, the table is off, no trampoline taken
    NxrtHookSite both[] = {{.offset = 0x40, .fn = hook_a, .hook = hook_ctx, .name = "both"}};
    reset();
    used = nxrt_hook__pool_used;
    CHECK(nxrt_hook_sites(both, 1, "both") == 0 && g_nov == 0 && nxrt_hook__pool_used == used, "both set installs nothing");
    CHECK(strstr(g_log, "[hook] both: off (both: fn and hook both set)"), "both line: %s", g_log);
    NxrtHookSite none[] = {{.offset = 0x40, .name = "none"}};
    reset();
    CHECK(nxrt_hook_sites(none, 1, "none") == 0 && strstr(g_log, "no hook function"), "neither set: %s", g_log);

    // a kept body: the empty slot runs the lifted body; a row by symbol goes into the slot (no override), orig = the body
    g_body = 0;
    hle__ZN4Game4keptEv(&c);
    CHECK(g_body == 1, "empty kept slot runs the lifted body");
    CHECK(nxrt_hook__keeps && !strcmp(nxrt_hook__keeps->symbol, "_ZN4Game4keptEv"), "kept slot registered by name");
    GuestFn ok = NULL;
    NxrtHookSite keep[] = {{.symbol = "_ZN4Game4keptEv", .hook = hook_ctx, .ctx = (void *)7, .orig = &ok, .name = "kept"}};
    reset();
    CHECK(nxrt_hook_sites(keep, 1, "keep") == 1 && g_nov == 0, "kept row: no override: %s", g_log);
    CHECK(!strcmp(g_log, "[hook] keep: 1 sites, 1 kept\n"), "kept line: %s", g_log);
    CHECK(ok == hle__ZN4Game4keptEv__lifted, "kept row: orig = the lifted body");
    memset(&g_hc, 0, sizeof g_hc);
    hle__ZN4Game4keptEv(&c);   // (a direct call in game code)
    CHECK(g_hc.n == 1 && g_hc.ctx == (void *)7 && g_hc.orig == hle__ZN4Game4keptEv__lifted && g_body == 2,
          "kept slot runs the hook, which runs the body");
    // an offset row at the same address finds the slot too; the first hook stays
    NxrtHookSite again[] = {{.offset = 0x200, .fn = hook_a, .name = "by offset"}};
    reset();
    CHECK(nxrt_hook_sites(again, 1, "again") == 0 && g_nov == 0 && strstr(g_log, "already hooked") && strstr(g_log, "[hook] again: 0 sites"), "offset row on a kept body: %s", g_log);

    // pool exhaustion: a table needing more trampolines than are left is off; one that fits takes the rest
    static NxrtHookSite many[NXRT_HOOK_POOL + 1];
    for (int i = 0; i <= NXRT_HOOK_POOL; i++)
        many[i] = (NxrtHookSite){.offset = 0x40, .hook = hook_ctx, .ctx = (void *)(intptr_t)i, .name = "m"};
    uint32_t left = NXRT_HOOK_POOL - nxrt_hook__pool_used;
    reset();
    CHECK(nxrt_hook_sites(many, left + 1, "many") == 0 && g_nov == 0, "pool: %u rows with %u left installs nothing", left + 1, left);
    CHECK(strstr(g_log, "[hook] many: off (trampoline pool:"), "pool line: %s", g_log);
    reset();
    CHECK(nxrt_hook_sites(many, left, "fit") == left && nxrt_hook__pool_used == NXRT_HOOK_POOL, "pool: %u rows fit", left);
    memset(&g_hc, 0, sizeof g_hc);
    g_ov[left - 1].fn(&c);
    CHECK(g_hc.ctx == (void *)(intptr_t)(left - 1), "last trampoline: ctx %p", g_hc.ctx);
    reset();
    CHECK(nxrt_hook_sites(many, 1, "full") == 0 && strstr(g_log, "0 of 64 left"), "full pool: %s", g_log);
    // fn rows need no trampoline: they still install with the pool full
    NxrtHookSite plain[] = {{.offset = 0x40, .fn = hook_a, .name = "plain"}};
    reset();
    CHECK(nxrt_hook_sites(plain, 1, "plain") == 1, "fn row with the pool full");
}

// ---- nxrt_guest_adrp_ref on a hand-built function
static uint32_t enc_adrp(uint32_t rd, int64_t pages) {
    uint32_t imm = (uint32_t)pages & 0x1fffffu;
    return 0x90000000u | (imm & 3u) << 29 | (imm >> 2) << 5 | rd;
}
static uint32_t enc_add(uint32_t rd, uint32_t rn, uint32_t lo) { return 0x91000000u | lo << 10 | rn << 5 | rd; }
static uint64_t want_ref(const uint32_t *at, int64_t pages, uint32_t lo) {
    return ((uint64_t)(uintptr_t)at & ~0xfffull) + (uint64_t)(pages * 4096) + lo;
}
static void t_adrp(void) {
    static uint32_t fn[200] __attribute__((aligned(4096)));
    for (int i = 0; i < 200; i++) fn[i] = 0xd503201fu;   // nop
    fn[3] = enc_adrp(1, 5), fn[4] = enc_add(1, 1, 0x123);        // x1 pair 0
    fn[6] = enc_adrp(2, 9), fn[7] = enc_add(2, 2, 0x10);         // an x2 pair
    fn[9] = enc_adrp(1, 3), fn[10] = enc_add(1, 2, 0x10);        // add x1, x2: not a pair
    fn[12] = enc_adrp(1, -7), fn[13] = enc_add(1, 1, 0xff8);     // x1 pair 1 (negative page delta)
    fn[63] = enc_adrp(1, 0x80), fn[64] = enc_add(1, 1, 0x4);     // x1 pair 2, across the first 64-word read
    fn[150] = enc_adrp(1, 1), fn[151] = enc_add(1, 1, 0x8);      // x1 pair 3
    uint64_t g = (uint64_t)(uintptr_t)fn;
    CHECK(nxrt_guest_adrp_ref(g, 1, 0, 96) == want_ref(&fn[3], 5, 0x123), "adrp x1 pair 0");
    CHECK(nxrt_guest_adrp_ref(g, 1, 1, 96) == want_ref(&fn[12], -7, 0xff8), "adrp x1 pair 1 (negative)");
    CHECK(nxrt_guest_adrp_ref(g, 2, 0, 96) == want_ref(&fn[6], 9, 0x10), "adrp x2 pair 0");
    CHECK(nxrt_guest_adrp_ref(g, 2, 1, 96) == 0, "adrp x2 pair 1: none");
    CHECK(nxrt_guest_adrp_ref(g, 1, 2, 96) == want_ref(&fn[63], 0x80, 4), "adrp x1 pair 2 across a read");
    CHECK(nxrt_guest_adrp_ref(g, 1, 3, 96) == 0, "adrp x1 pair 3 past max_insns");
    CHECK(nxrt_guest_adrp_ref(g, 1, 3, 200) == want_ref(&fn[150], 1, 8), "adrp x1 pair 3 in 200");
    CHECK(nxrt_guest_adrp_ref(g, 1, 0, 4) == 0 && nxrt_guest_adrp_ref(g, 1, 0, 5) != 0, "max_insns bounds the pair");
    CHECK(nxrt_guest_adrp_ref(0, 1, 0, 96) == 0 && nxrt_guest_adrp_ref(g, 31, 0, 96) == 0, "bad arguments: 0");
    // code that ends in an unmapped page: what is readable is searched, then 0
    long pg = sysconf(_SC_PAGESIZE);
    uint8_t *m = mmap(NULL, 2 * (size_t)pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    munmap(m + pg, (size_t)pg);
    uint32_t *e = (uint32_t *)(m + pg) - 4;
    e[0] = enc_adrp(1, 2), e[1] = enc_add(1, 1, 0x40);
    CHECK(nxrt_guest_adrp_ref((uint64_t)(uintptr_t)e, 1, 0, 96) == want_ref(e, 2, 0x40), "adrp before an unmapped page");
    CHECK(nxrt_guest_adrp_ref((uint64_t)(uintptr_t)e, 1, 1, 96) == 0, "adrp: unreadable rest: 0");
    munmap(m, (size_t)pg);
}

// ---- nxglue_rt_al.h: the nerve execute thunk search, the nerve after a call, the missing engine functions
static uint32_t enc_b(const uint32_t *at, const uint32_t *to, uint32_t op) {
    return op | ((uint32_t)(((intptr_t)to - (intptr_t)at) / 4) & 0x3ffffffu);
}
static void t_al(void) {
    static uint32_t code[0x2000] __attribute__((aligned(4096)));
    for (int i = 0; i < 0x2000; i++) code[i] = 0xd503201fu;   // nop
    uint32_t *exe = &code[0x1000], *other = &code[0x1800];
    code[0x20] = 0xF9400020u, code[0x21] = enc_b(&code[0x21], other, 0x14000000u);   // a thunk of another state
    code[0x40] = 0xF9400020u, code[0x41] = enc_b(&code[0x41], exe, 0x14000000u);     // exe's thunk
    CHECK(nxrt_al_nerve_execute_of((uint64_t)(uintptr_t)exe) == (uint64_t)(uintptr_t)&code[0x40], "the exe's nerve execute thunk");
    CHECK(nxrt_al_nerve_execute_of((uint64_t)(uintptr_t)&code[0x1001]) == 0, "no thunk: 0");
    uint32_t *fn = &code[0x100], *callee = &code[0x1c00];
    fn[2] = enc_adrp(1, 4), fn[3] = enc_add(1, 1, 0x10);          // before the call: not this one
    fn[6] = enc_b(&fn[6], callee, 0x94000000u);                    // bl callee
    fn[8] = enc_adrp(1, 6), fn[9] = enc_add(1, 1, 0x28);          // the nerve after it
    CHECK(nxrt_al_nerve_after_call((uint64_t)(uintptr_t)fn, (uint64_t)(uintptr_t)callee, 64) == want_ref(&fn[8], 6, 0x28),
          "the nerve after the call");
    CHECK(nxrt_al_nerve_after_call((uint64_t)(uintptr_t)fn, (uint64_t)(uintptr_t)callee, 6) == 0, "the call past max_insns: 0");
    CHECK(nxrt_al_nerve_ref((uint64_t)(uintptr_t)fn, 0, 64) == want_ref(&fn[2], 4, 0x10), "nerve_ref = the x1 pair");
    reset();
    CHECK(!nxrt_al_ready() && strstr(g_log, "[al] engine functions missing"), "no engine functions: not ready (%s)", g_log);
    CHECK(!nxrt_al_is_nerve(NULL, 1, 2) && !nxrt_al_set_nerve(NULL, 1, 2) && !nxrt_al_is_active_demo(NULL, 1), "missing: false");
}

static void t_call(void) {
    Cpu c;
    memset(&c, 0, sizeof c);
    for (int i = 0; i < 31; i++) c.x[i] = 0x1000u + (uint64_t)i;
    Cpu want = c;
    uint64_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    uint64_t r = nxrt_guest_call(&c, 0x71000040, 3, a);
    CHECK(r == 6 + 0x1003 + 0x1004 + 0x1005 + 0x1006 + 0x1007, "guest call result %llu", (unsigned long long)r);
    CHECK(g_called == 0x71000040 && g_seen[0] == 1 && g_seen[2] == 3 && g_seen[3] == 0x1003, "guest saw its arguments");
    CHECK(!memcmp(c.x, want.x, sizeof c.x), "guest call: x0-x30 restored");
    r = nxrt_guest_call(&c, 0x71000080, 8, a);
    CHECK(r == 36 && g_seen[7] == 8 && !memcmp(c.x, want.x, sizeof c.x), "guest call 8 arguments");
}

static void t_peek(void) {
    long pg = sysconf(_SC_PAGESIZE);
    uint8_t *m = mmap(NULL, 3 * (size_t)pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(m != MAP_FAILED, "mmap");
    for (long i = 0; i < 2 * pg; i++) m[i] = (uint8_t)i;
    munmap(m + 2 * pg, (size_t)pg);   // the third page: unmapped
    uint64_t g = (uint64_t)(uintptr_t)m;
    uint32_t w = 0;
    CHECK(nxrt_guest_peek(g + 4, &w, 4) && w == 0x07060504u, "peek mapped: %08x", w);
    w = 0x55555555u;
    CHECK(!nxrt_guest_peek(g + 2 * (uint64_t)pg, &w, 4) && w == 0x55555555u, "peek unmapped: false, out untouched");
    CHECK(!nxrt_guest_peek(g + 2 * (uint64_t)pg - 2, &w, 4) && w == 0x55555555u, "peek straddling into unmapped: false, out untouched");
    CHECK(!nxrt_guest_peek(0, &w, 4) && w == 0x55555555u, "peek at 0: false");
    static uint8_t big[8192];
    memset(big, 0xee, sizeof big);
    CHECK(nxrt_guest_peek(g + 100, big, (size_t)pg) && big[0] == 100 && big[pg - 1] == (uint8_t)(100 + pg - 1), "peek long mapped");
    memset(big, 0xee, sizeof big);
    CHECK(!nxrt_guest_peek(g + (uint64_t)pg + 8, big, (size_t)pg) && big[0] == 0xee && big[pg - 1] == 0xee,
          "peek long into unmapped: false, out untouched");
    CHECK(nxrt_guest_peek(g, &w, 0), "peek 0 bytes");
    munmap(m, 2 * (size_t)pg);
}

// ---- the catch-up driver (shape catchup): step counts on the fake clock, the off conditions, the knob, active /
// before_extra / cut, game_clock, the [catchup] line
#define P 16666667ull   // one tick at present interval 1
static uint64_t g_ticks, g_bad, g_loop_ticks;
static void game_tick(Cpu *c) {   // the game's tick: checks its arguments and lr, clobbers every caller-saved register
    g_ticks++, g_loop_ticks++;
    if (c->x[0] != 0x5000 || c->x[1] != 0x5001 || c->x[7] != 0x5007 || c->x[30] != 0x777) g_bad++;
    for (int i = 0; i <= 18; i++) c->x[i] = 0xdead0000u + (uint64_t)i;
    c->x[30] = 0xbad;
}
static Cpu g_cpu;
static HostFn g_hook;
static uint64_t loops(uint32_t n, uint64_t dt) {   // n game loops dt apart; returns the ticks run
    uint64_t t0 = g_ticks;
    for (uint32_t i = 0; i < n; i++) {
        g_now += dt, g_loop_ticks = 0;
        g_cpu.x[0] = 0x5000, g_cpu.x[1] = 0x5001, g_cpu.x[7] = 0x5007, g_cpu.x[30] = 0x777;
        g_hook(&g_cpu);
        if (g_cpu.x[30] != 0x777) g_bad++;
    }
    return g_ticks - t0;
}
static const NxrtHookSite k_tick[] = {
    {.build_tag = 7, .offset = 0x240, .expect = {0xd503201fu}, .nexpect = 1, .name = "tick"},
    {.build_tag = 9, .offset = 0x300, .name = "tick (another build)"},
};
static bool cu_install(const NxrtCatchup *cfg) {   // a fresh driver (each test is a new process for it)
    memset(nxrt_catchup__st(), 0, sizeof(NxrtCatchupState));
    reset();
    g_allowed_calls = 0;
    bool ok = nxrt_catchup_install(cfg);
    g_hook = ok && g_nov ? g_ov[g_nov - 1].fn : NULL;
    if (ok) loops(1, P);   // (the first loop: one tick, the clock starts)
    return ok && g_hook;
}
static uint32_t g_extra_k, g_extra_calls, g_cut_mode, g_clock_max, g_clock_calls, g_clock_ret;
static bool cu_active(Cpu *c) { return c->x[0] == 0x5000 && (!g_cut_mode || g_loop_ticks == 0); }
static void cu_before(Cpu *c, uint32_t k) {
    g_extra_calls++, g_extra_k = k;
    if (c->x[0] != 0x5000) g_bad++;
    c->x[0] = 0x666;   // (a replay that clobbers: the driver puts the tick's arguments back)
}
static uint32_t cu_clock(Cpu *c, uint32_t max_steps, GuestFn orig) {
    g_clock_calls++, g_clock_max = max_steps;
    orig(c);
    return g_clock_ret ? g_clock_ret : max_steps;
}
static void t_catchup(void) {
    g_main.base = (uint64_t)(uintptr_t)g_text, g_main.bytes = sizeof g_text;
    g_text[0x90] = 0xd503201fu;   // main+0x240
    CHECK(nxrt_catchup__knob(3) == 3, "knob unset: default");
    g_knob = "on"; CHECK(nxrt_catchup__knob(3) == 3, "knob on");
    g_knob = "off"; CHECK(nxrt_catchup__knob(3) == 0, "knob off");
    g_knob = "0"; CHECK(nxrt_catchup__knob(3) == 0, "knob 0");
    g_knob = "5"; CHECK(nxrt_catchup__knob(3) == 5, "knob 5");
    g_knob = "99"; CHECK(nxrt_catchup__knob(3) == NXRT_CATCHUP_KNOB_MAX, "knob clamped");
    g_knob = "fast"; CHECK(nxrt_catchup__knob(3) == 3, "knob junk: default");
    g_knob = NULL;

    // the default driver: max 3, active while the pad is not masked
    NxrtCatchup cfg = {.tick = k_tick, .ntick = 2};
    CHECK(cu_install(&cfg), "install");
    CHECK(g_nov == 1 && g_ov[0].addr == g_main.base + 0x240, "one hook at the tick row of this build");
    CHECK(strstr(g_log, "[catchup] on: up to 3 game ticks per loop"), "on line: %s", g_log);
    CHECK(loops(10, P) == 10, "at rate: 1 tick per loop");
    CHECK(loops(10, 2 * P) == 20, "half rate: 2 ticks per loop");
    CHECK(loops(10, 80000000) == 30, "slow loops: clamped to max 3");
    g_masked = 1;
    CHECK(loops(10, 2 * P) == 10, "inactive (pad masked): 1 tick per loop");
    g_masked = 0;
    CHECK(loops(1, 2 * P) == 2 && loops(10, 2 * P) == 20, "active again");
    g_allowed = false;
    CHECK(loops(10, 2 * P) == 10, "refused (render skip / frame skip / bench uncap): 1 tick per loop");
    g_allowed = true;
    g_iv = 2;
    CHECK(loops(10, 2 * P) == 10, "present interval 2: one tick per 33 ms");
    g_iv = 1;
    CHECK(loops(5, 150000000) == 5, "stalls (100 ms+): no burst");
    CHECK(g_bad == 0, "arguments and lr restored for each tick (%llu bad)", (unsigned long long)g_bad);
    CHECK(g_allowed_calls > 0, "gfx-host asked each loop");
    reset();
    loops(320, 2 * P);
    CHECK(strstr(g_log, "[catchup] ") && strstr(g_log, "loops (30.0/s)") && strstr(g_log, "ticks (60.0/s)") && strstr(g_log, "max 3"),
          "[catchup] line at half rate: %s", g_log);
    g_allowed = false;
    loops(320, 2 * P);
    CHECK(strstr(g_log, "ticks (30.0/s)") && strstr(g_log, "refused"), "[catchup] line, refused: %s", g_log);
    g_allowed = true;

    // the knob: 2 = at most 2; 1 = the hook, never an extra tick, gfx-host not asked (no catch-up declared); off = no hook
    g_knob = "2";
    CHECK(cu_install(&cfg) && loops(10, 80000000) == 20, "knob 2: at most 2 per loop");
    g_knob = "1";
    CHECK(cu_install(&cfg) && loops(10, 2 * P) == 10 && g_allowed_calls == 0, "knob 1: one tick, gfx-host not asked");
    g_knob = "off";
    CHECK(!cu_install(&cfg) && g_nov == 0 && strstr(g_log, "[catchup] off (CATCHUP knob off)"), "knob off: no hook (%s)", g_log);
    g_knob = NULL;

    // active() + before_extra(): asked once per loop and before each extra tick (false there: cut)
    NxrtCatchup cfg2 = {.tick = k_tick, .ntick = 2, .active = cu_active, .before_extra = cu_before};
    CHECK(cu_install(&cfg2), "install with active / before_extra");
    g_bad = 0;
    CHECK(loops(10, 2 * P) == 20 && g_extra_calls == 10 && g_extra_k == 1 && g_bad == 0,
          "before_extra once per extra tick, k = 1, arguments back for the tick (%u calls, %llu bad)", g_extra_calls, (unsigned long long)g_bad);
    g_cut_mode = 1;
    CHECK(loops(10, 2 * P) == 10 && nxrt_catchup__st()->win.cut == 10, "active false before an extra tick: cut");
    g_cut_mode = 0;

    // game_clock: the tick runs exactly once per loop; max_steps 1 when inactive / refused / knob 1, else the knob value
    NxrtCatchup cfg3 = {.tick = k_tick, .ntick = 2, .game_clock = cu_clock};
    CHECK(cu_install(&cfg3) && strstr(g_log, "[catchup] on (game clock)"), "install with game_clock: %s", g_log);
    g_clock_calls = 0;
    CHECK(loops(10, 2 * P) == 10 && g_clock_calls == 10 && g_clock_max == 3, "game_clock: once per loop, max 3 (%u)", g_clock_max);
    CHECK(loops(10, 80000000) == 10, "game_clock: never repeated by the driver");
    g_masked = 1;
    CHECK(loops(1, 2 * P) == 1 && g_clock_max == 1, "game_clock inactive: max 1");
    g_masked = 0, g_allowed = false;
    CHECK(loops(1, 2 * P) == 1 && g_clock_max == 1, "game_clock under render skip: max 1");
    g_allowed = true;
    g_knob = "5";
    CHECK(cu_install(&cfg3) && loops(1, 2 * P) == 1 && g_clock_max == 5, "game_clock, knob 5: max 5");
    g_knob = "1";
    CHECK(cu_install(&cfg3) && loops(1, 2 * P) == 1 && g_clock_max == 1 && g_allowed_calls == 0, "game_clock, knob 1: max 1");
    g_knob = NULL;
    g_clock_ret = 4;   // the game ran 4 ticks each loop: the [catchup] line counts them
    CHECK(cu_install(&cfg3), "install game_clock again");
    reset();
    loops(300, P);
    CHECK(strstr(g_log, "1204 ticks (") && strstr(g_log, "game clock") && strstr(g_log, "total 1204 ticks"),
          "game_clock return feeds the line: %s", g_log);
    g_clock_ret = 0;

    // rows: two rows for this build, or none: off
    NxrtHookSite two[] = {{.offset = 0x240, .name = "a"}, {.build_tag = 7, .offset = 0x240, .name = "b"}};
    NxrtCatchup cfg4 = {.tick = two, .ntick = 2};
    CHECK(!cu_install(&cfg4) && g_nov == 0 && strstr(g_log, "2 tick rows apply"), "two rows apply: off (%s)", g_log);
    NxrtHookSite none[] = {{.build_tag = 9, .offset = 0x240, .name = "v9"}};
    NxrtCatchup cfg5 = {.tick = none, .ntick = 1};
    CHECK(!cu_install(&cfg5) && g_nov == 0 && strstr(g_log, "[catchup] off (no tick site"), "no row for this build: off (%s)", g_log);
    CHECK(!nxrt_catchup_install(NULL), "NULL: off");
}
#undef P

int main(void) {
    t_sites();
    t_ctx();
    t_adrp();
    t_al();
    t_call();
    t_peek();
    t_catchup();
    printf("t_hooks: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
