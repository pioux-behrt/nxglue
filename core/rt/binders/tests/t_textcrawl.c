// binders/nxglue_rt_textcrawl.h on a synthetic A64 module (make binders-textcrawl): the resolver (the class-name string,
// its getter, the vtables, the body check, a wrapper, an other update, an unhooked direct call), the three modes on the
// hook body (normal untouched, fast dt x3, instant = state 2 while a page crawls; the wrapper applies them too), the
// page log, and the not-found paths (no string, no getter, a layout the body does not load, no main). The loader,
// dispatch and the values row are stand-ins over one host buffer ("main"). SPDX-License-Identifier: MIT
#include <stdarg.h>
#include <stdlib.h>
#include "rt.h"
static char g_log[4096];
static void test_log(const char *f, ...) {
    va_list ap;
    va_start(ap, f);
    size_t at = strlen(g_log);
    vsnprintf(g_log + at, sizeof g_log - at, f, ap);
    va_end(ap);
    fputs(g_log + at, stdout);
}
#undef LOG
#define LOG(...) test_log(__VA_ARGS__)
#include "nxglue_rt_textcrawl.h"

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

// ---- the module: text 0x0000-0x1000, ro 0x1000-0x2000, data 0x2000-0x3000
static uint8_t g_img[0x3000] __attribute__((aligned(4096)));
static NxrtModule g_main;
static int g_have_main = 1;
static NxrtBuildId g_build = {{1, 2, 3, 4, 5, 6, 7, 8}, "1.0.0", 0, 7};
const NxrtModule *nxrt_module(const char *name) { return g_have_main && !strcmp(name, "main") ? &g_main : NULL; }
uint64_t nxrt_symbol(const char *name) { (void)name; return 0; }
const NxrtBuildId *nxrt_build(void) { return &g_build; }
// the game's Update: one letter per accumulated 1.0 of dt; state 2 shows the page at once
static float g_dt_seen;
static void lifted(Cpu *c) {
    float dt;
    memcpy(&dt, &c->v[0], sizeof dt);
    g_dt_seen = dt;
    uint8_t *o = (uint8_t *)(uintptr_t)c->x[0];
    uint16_t shown, total;
    memcpy(&shown, o + 88, 2), memcpy(&total, o + 92, 2);
    static float acc;
    if (o[94] && shown < total) {
        if (o[96] == 2) shown = total;
        else for (acc += dt; acc >= 1.0f && shown < total; acc -= 1.0f) shown++;
        memcpy(o + 88, &shown, 2);
    }
}
GuestFn dispatch_lookup(uint64_t addr) { return addr >= g_main.base && addr < g_main.base + 0x1000 ? lifted : NULL; }
static struct { uint64_t addr; HostFn fn; } g_ov[16];
static int g_nov;
void hle_override(uint64_t addr, HostFn fn, const char *name) { (void)name; g_ov[g_nov].addr = addr, g_ov[g_nov++].fn = fn; }
void rt_fatal_trace(void) { abort(); }
void guest_call(Cpu *c, uint64_t addr) { (void)c, (void)addr; }
// the values row (core/rt cheats): handle 5 = text_speed
static int32_t g_mode;
int32_t nxrt_cheat_get(int32_t h) { return h == 5 ? g_mode : 0; }

static uint32_t *W(uint32_t off) { return (uint32_t *)(g_img + off); }
static uint64_t A(uint32_t off) { return (uint64_t)(uintptr_t)(g_img + off); }
static uint32_t adrp(uint32_t rd, uint64_t pc, uint64_t to) {
    int64_t d = (int64_t)(to >> 12) - (int64_t)(pc >> 12);
    return 0x90000000u | ((uint32_t)d & 3u) << 29 | ((uint32_t)(d >> 2) & 0x7ffffu) << 5 | rd;
}
static uint32_t addi(uint32_t rd, uint32_t rn, uint32_t imm) { return 0x91000000u | imm << 10 | rn << 5 | rd; }
static uint32_t bl(uint64_t pc, uint64_t to) { return 0x94000000u | ((uint32_t)((int64_t)(to - pc) / 4) & 0x3ffffffu); }
#define RET 0xD65F03C0u
#define NOP 0xD503201Fu

static void build(int with_string, int with_getter) {
    memset(g_img, 0, sizeof g_img);
    g_main = (NxrtModule){.size = sizeof g_main, .name = "main", .base = A(0), .bytes = sizeof g_img, .text_off = 0,
                          .text_size = 0x1000, .ro_off = 0x1000, .ro_size = 0x1000, .data_off = 0x2000, .data_size = 0x1000};
    for (uint32_t o = 0; o < 0x1000; o += 4) *W(o) = NOP;
    if (with_string) memcpy(g_img + 0x1010, "\0LetterAnimControl\0", 19);   // the name at ro+0x11
    if (with_getter) *W(0x100) = adrp(0, A(0x100), A(0x1011)), *W(0x104) = addi(0, 0, 0x11), *W(0x108) = RET;
    // a decoy getter for another string (adrp to the right page, wrong low bits)
    *W(0x140) = adrp(0, A(0x140), A(0x1011)), *W(0x144) = addi(0, 0, 0x30), *W(0x148) = RET;
    // the base Update at 0x200: ldrb w8, [x0, #96]; ldrh w9, [x0, #92]; ret
    *W(0x200) = 0x39400000u | 96u << 10 | 0u << 5 | 8u, *W(0x204) = 0x79400000u | 46u << 10 | 0u << 5 | 9u, *W(0x208) = RET;
    *W(0x300) = NOP, *W(0x304) = bl(A(0x304), A(0x200)), *W(0x308) = RET;   // a wrapper: calls the base directly
    *W(0x400) = RET;                                                      // an other update (no call into a base)
    *W(0x500) = bl(A(0x500), A(0x200));                                   // a direct call elsewhere: not hooked
    // vtables (slot 0 = the getter, slot 4 = Update) in .data and .rodata; one with the decoy getter
    uint64_t vt[3][5] = {{A(0x100), 0, 0, 0, A(0x200)}, {A(0x100), 0, 0, 0, A(0x300)}, {A(0x100), 0, 0, 0, A(0x400)}};
    memcpy(g_img + 0x2000, vt[0], 40), memcpy(g_img + 0x2040, vt[1], 40), memcpy(g_img + 0x1100, vt[2], 40);
    uint64_t decoy[5] = {A(0x140), 0, 0, 0, A(0x600)};
    memcpy(g_img + 0x2100, decoy, 40);
}
static void reset(void) {
    memset(&nxrt_text__g.l, 0, sizeof nxrt_text__g.l);
    nxrt_text__g.done = nxrt_text__g.nsites = 0, nxrt_text__g.handle = -1, nxrt_text__g.log = 0, nxrt_text__g.nseen = 0;
    memset(nxrt_text__g.track, 0, sizeof nxrt_text__g.track);
    nxrt_hook__pool_used = 0, g_nov = 0, g_log[0] = 0, g_mode = 0, g_have_main = 1;
}
static HostFn ov(uint64_t addr) {
    for (int i = 0; i < g_nov; i++) if (g_ov[i].addr == addr) return g_ov[i].fn;
    return NULL;
}
// one Update call on controller o through fn with dt 1.0
static void call(HostFn fn, uint8_t *o) {
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = (uint64_t)(uintptr_t)o;
    float dt = 1.0f;
    memcpy(&c.v[0], &dt, sizeof dt);
    fn(&c);
}
static void page(uint8_t *o, uint16_t total) {
    memset(o, 0, 128);
    memcpy(o + 92, &total, 2);
    o[94] = 1;
}
static uint32_t crawl(HostFn fn, uint8_t *o, uint16_t total) {   // Update calls until the page is shown (cap 100)
    page(o, total);
    uint32_t n = 0;
    uint16_t shown = 0;
    while (shown < total && n < 100) { call(fn, o); n++; memcpy(&shown, o + 88, 2); }
    return n;
}

static void t_resolve_and_modes(void) {
    build(1, 1);
    reset();
    uint32_t n = nxrt_textcrawl__install(1, NULL, 5, 1);
    CHECK(n == 2 && g_nov == 2, "install: %u sites, %d overrides", n, g_nov);
    CHECK(strstr(g_log, "[hook] text-speed: 2 sites"), "hook line: %s", g_log);
    CHECK(strstr(g_log, "[text] letter-anim: 2 site(s) (1 base at main+200, 1 wrapper(s); 1 other update(s) left, 1 unhooked direct call(s)); 3 vtable(s)"),
          "summary line: %s", g_log);
    CHECK(strstr(g_log, "a direct call to the crawl update at main+500 is not hooked"), "direct call line: %s", g_log);
    HostFn base = ov(A(0x200)), wrap = ov(A(0x300));
    CHECK(base && wrap && !ov(A(0x400)), "overrides at the base and the wrapper only");
    if (!base || !wrap) return;
    static uint8_t o[128];
    // normal: untouched (dt 1.0, 30 letters = 30 calls)
    g_mode = NXRT_TEXT_NORMAL;
    uint32_t calls = crawl(base, o, 30);
    CHECK(calls == 30 && g_dt_seen == 1.0f && o[96] == 0, "normal: %u calls, dt %g, state %u", calls, g_dt_seen, o[96]);
    CHECK(strstr(g_log, "page done") && strstr(g_log, "30 letters in 30 update calls (mode 0"), "normal page line: %s", g_log);
    // fast: dt x3 (30 letters in 10 calls), the speed fields untouched
    g_mode = NXRT_TEXT_FAST;
    g_log[0] = 0;
    calls = crawl(base, o, 30);
    CHECK(calls == 10 && g_dt_seen == 3.0f, "fast: %u calls, dt %g", calls, g_dt_seen);
    CHECK(strstr(g_log, "30 letters in 10 update calls (mode 1"), "fast page line: %s", g_log);
    // instant: state 2 before the call while a page crawls: one call
    g_mode = NXRT_TEXT_INSTANT;
    g_log[0] = 0;
    calls = crawl(base, o, 30);
    CHECK(calls == 1 && o[96] == 2 && g_dt_seen == 1.0f, "instant: %u calls, state %u, dt %g", calls, o[96], g_dt_seen);
    CHECK(strstr(g_log, "30 letters in 1 update calls (mode 2"), "instant page line: %s", g_log);
    // instant on a page already shown / an inactive control: state untouched
    page(o, 30);
    uint16_t full = 30;
    memcpy(o + 88, &full, 2);
    call(base, o);
    CHECK(o[96] == 0, "instant, page shown: state %u", o[96]);
    page(o, 30);
    o[94] = 0;
    call(base, o);
    CHECK(o[96] == 0, "instant, inactive: state %u", o[96]);
    // the wrapper applies the mode too, and never logs
    g_mode = NXRT_TEXT_FAST;
    g_log[0] = 0;
    calls = crawl(wrap, o, 30);
    CHECK(calls == 10 && g_dt_seen == 3.0f && !strstr(g_log, "page"), "wrapper fast: %u calls, dt %g, log %s", calls, g_dt_seen, g_log);
    // once per process: a second install (an in-place reboot) hooks nothing more
    n = nxrt_textcrawl__install(1, NULL, 5, 1);
    CHECK(n == 2 && g_nov == 2, "second install: %u, %d overrides", n, g_nov);
}
static void t_layout(void) {   // a port's own layout: the body check uses it
    build(1, 1);
    reset();
    const NxrtTextLayout other = {.shown = 88, .total = 92, .active = 94, .state = 97, .slot = 4};
    uint32_t n = nxrt_textcrawl__install(1, &other, 5, 0);
    CHECK(n == 0 && g_nov == 0, "layout state 97: %u sites", n);
    CHECK(strstr(g_log, "[text] letter-anim: 1 getter(s), 3 vtable(s), 3 update(s), none with the layout's fields (+97/+92): text speed off"),
          "body mismatch line: %s", g_log);
    reset();
    const NxrtTextLayout slot3 = {.shown = 88, .total = 92, .active = 94, .state = 96, .slot = 3};
    n = nxrt_textcrawl__install(1, &slot3, 5, 0);
    CHECK(n == 0 && strstr(g_log, "0 update(s)"), "slot 3: %u sites, %s", n, g_log);
}
static void t_not_found(void) {
    build(0, 1);
    reset();
    uint32_t n = nxrt_textcrawl__install(1, NULL, 5, 0);
    CHECK(n == 0 && g_nov == 0 && strstr(g_log, "[text] letter-anim: the crawl class was not found in main: text speed off"),
          "no string: %u, %s", n, g_log);
    build(1, 0);
    reset();
    n = nxrt_textcrawl__install(1, NULL, 5, 0);
    CHECK(n == 0 && g_nov == 0 && strstr(g_log, "was not found in main"), "no getter: %u, %s", n, g_log);
    build(1, 1);
    reset();
    g_have_main = 0;
    n = nxrt_textcrawl__install(1, NULL, 5, 0);
    CHECK(n == 0 && strstr(g_log, "[text] letter-anim: no main module: text speed off"), "no main: %u, %s", n, g_log);
}

int main(void) {
    t_resolve_and_modes();
    t_layout();
    t_not_found();
    printf("%s t_textcrawl\n", fails ? "FAIL" : "PASS");
    return fails != 0;
}
