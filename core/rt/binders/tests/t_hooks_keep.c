// binders/nxglue_rt_hooks.h kept bodies across the app / game code library boundary (make binders-hooks): the
// library unit (t_hooks_keep_lib.c, loaded with dlopen RTLD_NOW | RTLD_LOCAL like core/rt's loader) registers its
// slot in the app's registry when it loads; a row by symbol goes into the slot, the library's direct call runs the hook
// with the lifted body as orig. Built twice: with -rdynamic (the registry is found) and without (NOEXPORT: the
// library logs one line, the game's body runs). SPDX-License-Identifier: MIT
#include <dlfcn.h>
#include <stdarg.h>
#include <stdlib.h>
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

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); fails++; } } while (0)

static uint32_t g_text[0x100];
static NxrtModule g_main;
const NxrtModule *nxrt_module(const char *name) { return !strcmp(name, "main") ? &g_main : NULL; }
uint64_t nxrt_symbol(const char *name) { return !strcmp(name, "_ZN4Game6updateEv") ? g_main.base + 0x80 : 0; }
const NxrtBuildId *nxrt_build(void) { return NULL; }
static void wrapper(Cpu *c) { (void)c; }   // (the dispatch entry, which calls hle_<sym> in generated code)
GuestFn dispatch_lookup(uint64_t addr) { return addr >= g_main.base && addr < g_main.base + sizeof g_text ? wrapper : NULL; }
static int g_nov;
void hle_override(uint64_t addr, HostFn fn, const char *name) { (void)addr, (void)fn, (void)name; g_nov++; }
void rt_fatal_trace(void) { abort(); }
void guest_call(Cpu *c, uint64_t addr) { (void)c, (void)addr; }
static struct { GuestFn orig; void *ctx; int n; } g_hc;
static void hook(Cpu *c, GuestFn orig, void *ctx) { g_hc.orig = orig, g_hc.ctx = ctx, g_hc.n++; orig(c); }

int main(int argc, char **argv) {
    if (argc < 2) { printf("usage: t_hooks_keep <lib.so>\n"); return 2; }
    g_main.size = sizeof g_main, g_main.name = "main", g_main.base = (uint64_t)(uintptr_t)g_text, g_main.bytes = sizeof g_text;
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    CHECK(h, "dlopen: %s", dlerror());
    if (!h) return 1;
    int (*game)(Cpu *) = (int (*)(Cpu *))dlsym(h, "t_keep_game_code");
    CHECK(game, "t_keep_game_code");
    Cpu c;
    memset(&c, 0, sizeof c);
    CHECK(game(&c) == 1, "before install: the lifted body runs");
    NxrtHookSite rows[] = {{.symbol = "_ZN4Game6updateEv", .hook = hook, .ctx = (void *)42, .name = "update"}};
    uint32_t n = nxrt_hook_sites(rows, 1, "keep");
#ifdef NOEXPORT
    CHECK(!nxrt_hook__keeps, "no export: the app's registry stays empty");
    CHECK(n == 1 && g_nov == 1, "no export: the row falls back to the dispatch entry (%u, %d)", n, g_nov);
    CHECK(game(&c) == 2 && g_hc.n == 0, "no export: the direct call runs the body only");
    printf("t_hooks_keep (no -rdynamic): %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
#else
    CHECK(nxrt_hook__keeps && !strcmp(nxrt_hook__keeps->symbol, "_ZN4Game6updateEv"), "the library's slot is in the app's registry");
    CHECK(n == 1 && g_nov == 0 && strstr(g_log, "[hook] keep: 1 sites, 1 kept"), "row into the slot: %s", g_log);
    CHECK(game(&c) == 2 && g_hc.n == 1 && g_hc.ctx == (void *)42, "the direct call runs the hook (ctx %p), the hook the body", g_hc.ctx);
    CHECK(g_hc.orig && g_hc.orig == nxrt_hook__keeps->lifted, "orig = the lifted body");
    printf("t_hooks_keep: %s (%d failures)\n", fails ? "FAIL" : "ok", fails);
#endif
    dlclose(h);
    return fails != 0;
}
