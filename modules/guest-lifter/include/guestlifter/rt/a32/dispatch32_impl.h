// guestlifter/rt/a32/dispatch32_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/a32/dispatch32.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_DISPATCH32_IMPL_)
#define GUESTLIFTER_RT_DISPATCH32_IMPL_
// guest-lifter src/a32 (arch = a32, CONTRACTS r5 draft): guest address -> recompiled A32 function, and the host
// functions bound to guest symbols (HLE32_FUNC). Origin: MANIFEST.sha256 (MIT).
// SPDX-License-Identifier: MIT
//
// One process-wide table with a slot per instruction over the game code's text, filled at the first call through it
// (as src/dispatch.c does for AArch64). Host functions sit at fake addresses HLE32_BASE + 16 * i: an import the port's
// loader binds to one (hle32_register), or a function gen32.py replaced (the profile's hle list). They take the A32
// register file directly (AAPCS32: arguments in r0-r3, then the stack; results in r0 / r1), so nothing is marshalled.
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "hle.h"
#include "hle32.h"
// (header-only runtime, CONTRACTS r13: one TU with rt/dispatch_impl.h and rt/fnprof_impl.h, whose file-scope names these were too)
#define FnTable gl_rt32_FnTable
#define tables gl_rt32_tables
#define ntables gl_rt32_ntables
#define g_disp gl_rt32_g_disp
#define slots gl_rt32_slots

// rt32_hle_trace_hook (hle32.h) is optional: a port that traces HLE calls sets the pointer
__attribute__((weak)) void (*rt32_hle_trace_hook)(Cpu32 *c, const char *name) = NULL;

// ents: the module's {pc, fn} entries (cpu32_state.h GlIcEnt32), what the table and the per-site caches point at; built
// by dispatch32_init before any guest thread starts, never written while guest code runs
typedef struct { const uint32_t *addrs; const GuestFn32 *fns; uint32_t count, lo, hi; GlIcEnt32 *ents; } FnTable;
static FnTable tables[GAMELIB_MAX_MODULES];
static int ntables;

#define MAX_HLE32 4096
typedef struct { const char *name; HostFn32 fn; } Hle32Slot;
static Hle32Slot slots[MAX_HLE32];
static int nslots;
static pthread_mutex_t slots_mu = PTHREAD_MUTEX_INITIALIZER;

#ifdef __APPLE__
extern const Hle32Impl __start_hle32_impls[] __asm__("section$start$__DATA$__hle32_impls");
extern const Hle32Impl __stop_hle32_impls[] __asm__("section$end$__DATA$__hle32_impls");
#elif defined(__linux__)
// (weak: every row may sit in a port unit's own section, r17)
extern const Hle32Impl __start_hle32_impls[] __attribute__((weak)), __stop_hle32_impls[] __attribute__((weak));
#else
__attribute__((section(".h32$a"), used)) static const Hle32Impl __start_hle32_impls[1];
__attribute__((section(".h32$z"), used)) static const Hle32Impl __stop_hle32_impls[1];
#endif

// r17: the selected port unit's own rows (hle32_impls_<code>), as hle_impl_rows for A64
static const Hle32Impl *g_unit_rows32, *g_unit_rows32_end;
void hle32_impl_rows(const void *start, const void *stop) {
    g_unit_rows32 = (const Hle32Impl *)start, g_unit_rows32_end = (const Hle32Impl *)stop;
}

HostFn32 hle32_lookup_impl(const char *name) {
    const char *skip = ct_env("HLE_SKIP");  // debugging: no host function for names containing this
    if (skip && *skip && strstr(name, skip)) return NULL;
    for (const Hle32Impl *p = g_unit_rows32; p && p < g_unit_rows32_end; p++)
        if (p->name && !strcmp(p->name, name)) return p->fn;
    const Hle32Impl *start = __start_hle32_impls, *stop = __stop_hle32_impls;
    __asm__("" : "+r"(start), "+r"(stop));
    for (const Hle32Impl *p = start; p < stop; p++)
        if (p->name && !strcmp(p->name, name)) return p->fn;
    return NULL;
}

uint32_t hle32_register(const char *name, HostFn32 fn) {
    gl_rt32_active = true;   // (r21: the loader binds an A32 game's imports first: from here the process runs A32 code)
    pthread_mutex_lock(&slots_mu);
    for (int i = 0; i < nslots; i++)
        if (!strcmp(slots[i].name, name)) {
            if (fn && !slots[i].fn) slots[i].fn = fn;
            pthread_mutex_unlock(&slots_mu);
            return (uint32_t)(HLE32_BASE + 16u * i);
        }
    if (nslots == MAX_HLE32) FATAL("too many HLE stubs\n");
    slots[nslots].name = strdup(name);
    slots[nslots].fn = fn;
    uint32_t a = (uint32_t)(HLE32_BASE + 16u * nslots++);
    pthread_mutex_unlock(&slots_mu);
    return a;
}

const char *hle32_slot_name(uint64_t addr) {
    if (addr < HLE32_BASE || addr >= HLE32_BASE + HLE32_SIZE) return NULL;
    int i = (int)((addr - HLE32_BASE) / 16);
    return i < nslots ? slots[i].name : NULL;
}

// The A32 HLE heap (r21: the A64 hle_alloc's is the A64 layout's; one runtime holds both): guest-visible memory owned
// by host code, below 4 GB. Given back by a reset only (guest memory, wiped by the reboot).
static uint64_t hle32_next = HLE32_HEAP;
RT_ON_RESET(hle32_heap_reset) { hle32_next = HLE32_HEAP; }
void *hle32_alloc(uint64_t size) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    uint64_t a = hle32_next;
    hle32_next += (size + 63) & ~63ull;
    if (hle32_next > HLE32_HEAP + HLE32_HEAP_SIZE) FATAL("HLE heap exhausted\n");
    pthread_mutex_unlock(&m);
    plat_commit(a, size);
    memset((void *)(uintptr_t)a, 0, size);
    return (void *)(uintptr_t)a;
}

static void hle32_unimplemented(Cpu32 *c, int i) {
    static int counts[MAX_HLE32];
    if (counts[i]++ < 3)
        LOG("[hle] UNIMPLEMENTED %s (r0=%x r1=%x r2=%x lr=%x) -> returning 0\n", slots[i].name, c->r[0], c->r[1],
            c->r[2], c->r[14]);
    c->r[0] = 0;
    c->r[1] = 0;
}

// ---- the function table (entries: tables[].ents, the same pointers a site caches)
static struct { uint32_t lo, slots; const GlIcEnt32 **tab; } g_disp;
static bool ic32_on;  // the per-site caches; <PREFIX>_DISPATCH_IC=0: off (every site misses into rt32_dispatch's path)
static void hle32_call(Cpu32 *c, uint32_t pc);
// HLE stubs as entries {HLE32_BASE + 16 i, ic32_hle_entry}: the call dispatch32_miss makes for them (hle32_call)
static GlIcEnt32 ic32_hle[MAX_HLE32];
static void ic32_hle_entry(Cpu32 *c) { hle32_call(c, c->pc); }
static void ic32_invalidate(GlIcEnt32 *e, uint32_t n);
// A module's entries: the last dispatch32_init's when its tables are the same (a reboot keeps the game code), else new;
// old sets not reused become misses (ic32_invalidate; kept allocated: a site may still point at one)
static FnTable ic32_old[GAMELIB_MAX_MODULES];
static int ic32_nold;
static GlIcEnt32 *ic32_ents_for(const GameLibModule32 *gm, uint32_t n) {
    for (int i = 0; i < ic32_nold; i++)
        if (ic32_old[i].ents && ic32_old[i].addrs == gm->addrs && ic32_old[i].fns == gm->fns && ic32_old[i].count == n) {
            GlIcEnt32 *e = ic32_old[i].ents;
            ic32_old[i].ents = NULL;
            return e;
        }
    GlIcEnt32 *e = malloc((size_t)n * sizeof *e);  // (malloc's alignment is 16 on our 64-bit hosts: the site word's low bits)
    if (!e || ((uintptr_t)e & 15)) FATAL("no memory for %u dispatch entries (or not 16-byte aligned)\n", n);
    for (uint32_t i = 0; i < n; i++) e[i].pc = gm->addrs[i], e[i].fn = gm->fns[i];
    return e;
}

void dispatch32_init(void) {  // (after gamelib_load and loader_load)
    gl_rt32_active = true;
    const GameLibTables32 *g = gamelib32_tables();
    memcpy(ic32_old, tables, sizeof tables);
    ic32_nold = ntables;
    ntables = 0;
    uint32_t lo = UINT32_MAX, hi = 0;
    for (uint32_t i = 0; i < g->nmodules; i++) {
        const GameLibModule32 *gm = &g->modules[i];
        uint32_t n = *gm->count;
        Module *m = loader_module(gm->name);
        if (!m) FATAL("the game code has a module %s that isn't in exefs/\n", gm->name);
        if (!n || gm->addrs[0] < m->base + m->text_off || gm->addrs[n - 1] >= m->base + m->text_off + m->text_size)
            FATAL("the game code's %s isn't from the loaded %s (rebuild it: make gen && make)\n", gm->name, m->name);
        tables[ntables++] = (FnTable){gm->addrs, gm->fns, n, gm->addrs[0], gm->addrs[n - 1], ic32_ents_for(gm, n)};
        if (gm->addrs[0] < lo) lo = gm->addrs[0];
        if (gm->addrs[n - 1] + 4 > hi) hi = gm->addrs[n - 1] + 4;
    }
    for (int i = 0; i < g_nmodules; i++) {
        bool found = false;
        for (uint32_t k = 0; k < g->nmodules; k++) found |= !strcmp(g->modules[k].name, g_modules[i].name);
        if (!found) FATAL("no game code for exefs/%s (make gen && make)\n", g_modules[i].name);
    }
    for (int i = 0; i < ic32_nold; i++)
        if (ic32_old[i].ents) {
            LOG("[dispatch] module map changed: %u cached entries of the old code invalidated\n", ic32_old[i].count);
            ic32_invalidate(ic32_old[i].ents, ic32_old[i].count);
        }
    ic32_nold = 0;
    for (int i = 0; i < MAX_HLE32; i++) ic32_hle[i].pc = (uint32_t)(HLE32_BASE + 16u * i), ic32_hle[i].fn = ic32_hle_entry;
    free(g_disp.tab);
    g_disp.tab = calloc((hi - lo) / 4, sizeof *g_disp.tab);  // (a fresh mapping: pages committed where touched)
    if (!g_disp.tab) FATAL("no memory for the dispatch table\n");
    g_disp.lo = lo, g_disp.slots = (hi - lo) / 4;
    const char *ic = ct_env("DISPATCH_IC");
    ic32_on = !(ic && *ic == '0');
    LOG("[dispatch] table over %x..%x (%u MB virtual), per-site caches %s\n", lo, hi,
        (unsigned)(((uint64_t)(hi - lo) / 4 * sizeof(void *)) >> 20), ic32_on ? "on" : "off (DISPATCH_IC=0)");
}

static const GlIcEnt32 *dispatch32_lookup_ent(uint32_t addr) {
    for (int t = 0; t < ntables; t++) {
        FnTable *ft = &tables[t];
        if (addr < ft->lo || addr > ft->hi) continue;
        uint32_t lo = 0, hi = ft->count;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if (ft->addrs[mid] < addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < ft->count && ft->addrs[lo] == addr) return &ft->ents[lo];
    }
    return NULL;
}
GuestFn32 dispatch32_lookup(uint32_t addr) {
    const GlIcEnt32 *e = dispatch32_lookup_ent(addr);
    return e ? e->fn : NULL;
}
// The entry for a guest code address, remembered in the table; NULL: no function there
static const GlIcEnt32 *dispatch32_fill(uint32_t pc) {
    const GlIcEnt32 *e = dispatch32_lookup_ent(pc);
    uint32_t o = pc - g_disp.lo;
    if (e && o / 4 < g_disp.slots && !(o & 3)) __atomic_store_n(&g_disp.tab[o >> 2], e, __ATOMIC_RELEASE);
    return e;
}

// An HLE call: the host function may wait in host code and hand its core on (kernel_block_begin); the thread takes
// it back before returning to guest code (kernel.c core gates). Every one passes the reboot's unwind point.
static void hle32_call(Cpu32 *c, uint32_t pc) {  // (declared above)
    uint32_t i = (pc - (uint32_t)HLE32_BASE) >> 4;
    rt_unwind_point();
    HostFn32 fn = i < (uint32_t)nslots ? slots[i].fn : NULL;
    if (__builtin_expect(rt32_hle_trace_hook != NULL, 0) && i < (uint32_t)nslots) rt32_hle_trace_hook(c, slots[i].name);
    if (fn) fn(c);
    else if (i < (uint32_t)nslots) hle32_unimplemented(c, (int)i);
    else FATAL("call to %x in the HLE page past its %d stubs (lr %x)\n", pc, nslots, c->r[14]);
    kernel_gate_reenter();
}

__attribute__((noinline)) static void dispatch32_miss(Cpu32 *c) {
    uint32_t pc = c->pc;
    if (pc - (uint32_t)HLE32_BASE < HLE32_SIZE && !(pc & 15)) return hle32_call(c, pc);
    const GlIcEnt32 *e = dispatch32_fill(pc);
    if (!e) {
        uint64_t off;
        const char *s = loader_symbol_at(c->r[14], &off);
        FATAL("no function at %x (lr=%x %s+%llx)\n", pc, c->r[14], s ? s : "?", (unsigned long long)off);
    }
    __attribute__((musttail)) return e->fn(c);
}

// Always tail-calls, so chains of indirect jumps don't grow the host stack.
void rt32_dispatch(Cpu32 *c) {
    uint32_t o = c->pc - g_disp.lo, k = (o >> 2) | (o << 30);  // (rotated: a misaligned pc lands out of range)
    if (__builtin_expect(k < g_disp.slots, 1)) {
        const GlIcEnt32 *e = __atomic_load_n(&g_disp.tab[k], __ATOMIC_RELAXED);
        if (__builtin_expect(e != NULL, 1)) __attribute__((musttail)) return e->fn(c);
    }
    __attribute__((musttail)) return dispatch32_miss(c);
}

// What a site's miss resolves to (rt32_ic_miss): the target rt32_dispatch would call, or NULL for the targets that keep
// its own path (no function: its fatal message; an HLE address past the entry array)
static const GlIcEnt32 *ic32_resolve(uint32_t pc) {
    if (pc - (uint32_t)HLE32_BASE < HLE32_SIZE) {  // (dispatch32_miss's HLE test, in the same order)
        uint32_t i = (pc - (uint32_t)HLE32_BASE) >> 4;
        return !(pc & 15) && i < MAX_HLE32 ? &ic32_hle[i] : NULL;
    }
    uint32_t o = pc - g_disp.lo, k = (o >> 2) | (o << 30);
    if (k >= g_disp.slots) return NULL;
    const GlIcEnt32 *e = __atomic_load_n(&g_disp.tab[k], __ATOMIC_ACQUIRE);
    return e ? e : dispatch32_fill(pc);
}

// ---- inline cache32 (begin: tests/test_dispatch_ic.sh compiles this part alone, with its own ic32_resolve)
// cpu32_state.h GL_IC32_CALL / GL_IC32_TAIL. rt32_ic_none never matches (pc ~0 is wider than any A32 pc) and calls
// rt32_dispatch, so a site that holds it, or gets it back, takes the old path.
const GlIcEnt32 rt32_ic_none = {~0ull, rt32_dispatch};
static void ic32_site_put(const GlIcEnt32 **site, const GlIcEnt32 *e) {  // (refill count in the low bits; 15: keep)
    uintptr_t w = (uintptr_t)__atomic_load_n(site, __ATOMIC_RELAXED);
    unsigned n = (unsigned)(w & 15);
    if (n < 15 && (const GlIcEnt32 *)(w & ~(uintptr_t)15) != e)
        __atomic_store_n(site, (const GlIcEnt32 *)((uintptr_t)e | (n + 1)), __ATOMIC_RELEASE);
}
const GlIcEnt32 *rt32_ic_miss(Cpu32 *c, const GlIcEnt32 **site) {
    const GlIcEnt32 *e = ic32_on ? ic32_resolve(c->pc) : NULL;
    if (!e) return &rt32_ic_none;
    ic32_site_put(site, e);
    return e;
}
static void ic32_invalidate(GlIcEnt32 *e, uint32_t n) {  // (dispatch32_init with another module map; no guest thread runs)
    for (uint32_t i = 0; i < n; i++) {
        __atomic_store_n(&e[i].fn, rt32_dispatch, __ATOMIC_RELAXED);
        __atomic_store_n(&e[i].pc, ~0ull, __ATOMIC_RELAXED);
    }
}
// ---- inline cache32 (end)

// Calls the guest function at addr with the registers as they are (arguments set by the caller); lr is kept.
void guest_call32(Cpu32 *c, uint32_t addr) {
    uint32_t lr = c->r[14];
    c->r[14] = 0;
    c->pc = addr;
    rt32_dispatch(c);
    c->r[14] = lr;
}

// up to 4 word arguments, r0 back
uint32_t guest_call32_args(Cpu32 *c, uint32_t addr, const uint32_t *args, uint32_t n) {
    for (uint32_t i = 0; i < n && i < 4; i++) c->r[i] = args[i];
    guest_call32(c, addr);
    return c->r[0];
}

void rt32_udf(Cpu32 *c, uint32_t pc) {
    (void)c;
    FATAL("undefined instruction / trap at %x\n", pc);
}

void rt32_brk(Cpu32 *c, uint32_t imm, uint32_t pc) {
    (void)c;
    FATAL("bkpt #%u at %x\n", imm, pc);
}

// The guest's call chain: lr, then the frame records {previous r11, return address} r11 links (clang's A32 frames).
void rt32_print_guest_chain(const Cpu32 *c) {
    uint64_t off;
    const char *s = loader_symbol_at(c->r[14], &off);
    fprintf(stderr, "  lr  %x %s+%llx\n", c->r[14], s ? s : "?", (unsigned long long)off);
    uint32_t fp = c->r[11];
    for (int i = 0; i < 24 && fp >= GUEST32_LO && fp < GUEST32_HI - 8 && !(fp & 3); i++) {
        uint32_t next = LD32(fp), ret = LD32(fp + 4);
        if (!ret) break;
        s = loader_symbol_at(ret, &off);
        fprintf(stderr, "  #%-2d %x %s+%llx\n", i, ret, s ? s : "?", (unsigned long long)off);
        if (next <= fp) break;
        fp = next;
    }
}
#undef FnTable
#undef tables
#undef ntables
#undef g_disp
#undef slots
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
