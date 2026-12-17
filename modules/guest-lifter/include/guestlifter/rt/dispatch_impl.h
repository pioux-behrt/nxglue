// guestlifter/rt/dispatch_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/dispatch.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_DISPATCH_IMPL_)
#define GUESTLIFTER_RT_DISPATCH_IMPL_
// Guest address -> recompiled function lookup, and host (HLE) function registry.
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "hooks.h"   // (ct_env: the port entry defines it; was the port's ct_env.h)
#include "gamelib.h"
#include "hle.h"
#include "modalias.h"
#include "hle32.h"  // (the A32 layer, in every runtime since r21: rt_fatal_trace's A32 view; its slots are hle32_slot_name's)
// r21: the process runs an A32 game (rt/a32 hle32_register and dispatch32_init set it; one guest kind per process)
static bool gl_rt32_active;
// The A32 binder's (hooks.h): weak, an app with no A32 unit has none (and the A32 layer never runs there)
extern Cpu32 *kernel_current_cpu32(void) __attribute__((weak));
#ifdef GUESTLIFTER_NCE
#include "nce.h"  // (src/nce: aarch64 Linux, exec = native; mk/guestlifter.mk EXEC=native)
#endif

// rt_rumble_stop_hook (hooks.h) is optional: a port that stops rumble on a fatal error defines the pointer itself
// (the port's runtime) and its definition wins at link time; without one this weak definition keeps it NULL.
__attribute__((weak)) void (*rt_rumble_stop_hook)(bool fatal) = NULL;
// rt_thread_name_hook (hooks.h) is optional: a port that names its threads defines the pointer; the debug watch thread passes "watch"
__attribute__((weak)) void (*rt_thread_name_hook)(const char *name) = NULL;

// ents: the module's {pc, fn} entries (cpu.h GlIcEnt), one per function, what the dispatch table and the per-site caches
// point at. Built by dispatch_init before any guest thread starts, never written while guest code runs.
typedef struct { const uint64_t *addrs; const GuestFn *fns; uint64_t count, lo, hi; GlIcEnt *ents; } FnTable;
static FnTable tables[GAMELIB_MAX_MODULES];  // one per module of the game code library
static int ntables;
static void ic_invalidate(GlIcEnt *e, uint64_t n);

// HLE stubs live at fake addresses HLE_BASE + 16*i
#define MAX_HLE 4096
typedef struct { const char *name; HostFn fn; } HleSlot;
static HleSlot hle_slots[MAX_HLE];
static int hle_count;


// Host implementations registered by name (runtime/hle/*.c fill this via HLE_FUNC)
typedef struct { const char *name; HostFn fn; } HleImpl;
#ifdef __APPLE__
extern const HleImpl __start_hle_impls[] __asm__("section$start$__DATA$__hle_impls");
extern const HleImpl __stop_hle_impls[] __asm__("section$end$__DATA$__hle_impls");
#elif defined(__linux__)
// (ELF: defined by the linker; weak: every row may sit in a port unit's own section, r17)
extern const HleImpl __start_hle_impls[] __attribute__((weak)), __stop_hle_impls[] __attribute__((weak));
#else
// PE/COFF: the linker sorts .hle$a < .hle$m (entries, hle.h) < .hle$z by the text after '$'.
__attribute__((section(".hle$a"), used)) static const HleImpl __start_hle_impls[1];
__attribute__((section(".hle$z"), used)) static const HleImpl __stop_hle_impls[1];
#endif

// r17: the rows of the app's selected port unit (its own section, hle_impls_<code>), set once before boot by the unit's
// entry; looked up before the link-wide section. NULL: none (a link without units, or a unit with no rows of its own).
static const HleImpl *g_unit_rows, *g_unit_rows_end;
void hle_impl_rows(const void *start, const void *stop) {
    g_unit_rows = (const HleImpl *)start, g_unit_rows_end = (const HleImpl *)stop;
}

HostFn hle_lookup_impl(const char *name) {
    const char *skip = ct_env("HLE_SKIP");  // debugging: disable HLE for names containing this
    if (skip && strstr(name, skip)) return NULL;
    for (const HleImpl *p = g_unit_rows; p && p < g_unit_rows_end; p++)
        if (p->name && !strcmp(p->name, name)) return p->fn;
    const HleImpl *start = __start_hle_impls, *stop = __stop_hle_impls;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    for (const HleImpl *p = start; p < stop; p++)
        if (p->name && !strcmp(p->name, name)) return p->fn;
    return NULL;
}

static void hle_unimplemented(Cpu *c);

uint64_t hle_register(const char *name, HostFn fn) {
    for (int i = 0; i < hle_count; i++)
        if (!strcmp(hle_slots[i].name, name)) return HLE_BASE + 16ull * i;
    if (hle_count == MAX_HLE) FATAL("too many HLE stubs\n");
    hle_slots[hle_count].name = strdup(name);
    hle_slots[hle_count].fn = fn;
    return HLE_BASE + 16ull * hle_count++;
}

// ---- overrides (begin: tests/test_override.sh compiles this part alone)
// Overrides of recompiled guest functions (by address). Any number: an array in registration order (rt_override_get)
// and an open-addressing hash over it, so dispatch_slow finds one with a probe or two instead of a scan (a port may
// register a scan's worth, e.g. every copy of one inlined routine). Registered before guest code runs (constructors,
// the port's boot hooks; the old fixed table had the same rule): the read side takes no lock. The first registration
// of an address wins, as the old linear scan did; a later one for the same address is dropped with a log line.
typedef struct { uint64_t addr; HostFn fn; const char *name; } GlOverride;
static GlOverride *overrides;
static int override_count, override_cap;
static int32_t *override_hash;  // index + 1 into overrides, 0 = empty; size override_hmask + 1 (a power of two)
static uint32_t override_hmask;

static uint32_t override_slot(uint64_t addr) { return (uint32_t)(((addr >> 2) * 0x9e3779b97f4a7c15ull) >> 32); }
static int override_index(uint64_t addr) {  // -1: none
    if (!override_hash) return -1;
    for (uint32_t h = override_slot(addr) & override_hmask;; h = (h + 1) & override_hmask) {
        int32_t i = override_hash[h];
        if (!i) return -1;
        if (overrides[i - 1].addr == addr) return i - 1;
    }
}
static void override_hash_put(int i) {
    uint32_t h = override_slot(overrides[i].addr) & override_hmask;
    while (override_hash[h]) h = (h + 1) & override_hmask;
    override_hash[h] = i + 1;
}
static HostFn override_find(uint64_t addr) {
    int i = override_index(addr);
    return i < 0 ? NULL : overrides[i].fn;
}

void hle_override(uint64_t addr, HostFn fn, const char *name) {
    int had = override_index(addr);
    if (had >= 0) {
        if (overrides[had].fn != fn)
            LOG("[dispatch] override %llx (%s): %s already overrides it, kept\n", (unsigned long long)addr,
                name ? name : "?", overrides[had].name ? overrides[had].name : "?");
        return;
    }
    if (override_count == override_cap) {
        int cap = override_cap ? 2 * override_cap : 64;
        GlOverride *o = realloc(overrides, (size_t)cap * sizeof *o);
        if (!o) FATAL("no memory for %d overrides\n", cap);
        overrides = o, override_cap = cap;
    }
    if (2u * (uint32_t)(override_count + 1) > override_hmask) {  // (load factor at most 1/2)
        uint32_t size = override_hmask ? 2 * (override_hmask + 1) : 128;
        int32_t *h = calloc(size, sizeof *h);
        if (!h) FATAL("no memory for the override hash (%u slots)\n", size);
        free(override_hash);
        override_hash = h, override_hmask = size - 1;
        for (int i = 0; i < override_count; i++) override_hash_put(i);
    }
    overrides[override_count].addr = addr;
    overrides[override_count].fn = fn;
    overrides[override_count].name = name;
    override_hash_put(override_count++);
}
// ---- overrides (end)

static __thread uint64_t unimpl_pc;
static int unimpl_counts[MAX_HLE];
static void hle_unimplemented(Cpu *c) {
    int i = (int)((unimpl_pc - HLE_BASE) / 16);
    if (unimpl_counts[i]++ < 3)
        LOG("[hle] UNIMPLEMENTED %s (x0=%llx x1=%llx lr=%llx) -> returning 0\n", hle_slots[i].name, c->x[0],
            c->x[1], c->x[30]);
    c->x[0] = 0;
}

uint64_t guest_sym(const char *name) {
    // small cache: callers pass string literals, so pointer identity is a good key
    static struct { const char *name; uint64_t addr; } cache[64];
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64 && cache[i].name; i++)
        if (cache[i].name == name) { uint64_t a = cache[i].addr; pthread_mutex_unlock(&m); return a; }
    pthread_mutex_unlock(&m);
    uint64_t a = loader_find_symbol(name);
    if (!a) FATAL("guest symbol %s not found\n", name);
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64; i++) if (!cache[i].name) { cache[i].name = name; cache[i].addr = a; break; }
    pthread_mutex_unlock(&m);
    return a;
}

static uint64_t hle_next = HLE_HEAP;
RT_ON_RESET(hle_heap_reset) { hle_next = HLE_HEAP; }  // (guest memory, wiped by the reboot)

void *hle_alloc(uint64_t size) {
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    uint64_t a = hle_next;
    hle_next += (size + 63) & ~63ull;
    if (hle_next > HLE_HEAP + HLE_HEAP_SIZE) FATAL("HLE heap exhausted\n");
    pthread_mutex_unlock(&m);
    plat_commit(a, size);
    memset((void *)a, 0, size);
    return (void *)a;
}

static void dispatch_table_init(void);

// module_alias (CONTRACTS r10, r17): "<alias>=<target> ..." (mk/guestlifter.mk GUESTLIFTER_ALIAS_PAIRS), handed in at
// run time by gl_module_alias_set (the port unit's field; one runtime serves every unit of an app); none: no aliases
#ifdef GUESTLIFTER_ALIASES
#error "GUESTLIFTER_ALIASES (compile-time module aliases) is gone (r17): the runtime takes them from gl_module_alias_set"
#endif
static const char *g_alias_pairs = "";
static int g_alias_n = -1;
void gl_module_alias_set(const char *pairs) {   // (before dispatch_init: main thread, before any guest thread)
    g_alias_pairs = pairs ? pairs : "", g_alias_n = -1;
}
const char *gl_module_alias(const char *name) {
    static char buf[256];
    static const char *pair[16][2];
    int npair = g_alias_n;
    if (npair < 0) {  // (first call after a set: dispatch_init, main thread, before any guest thread)
        npair = 0;
        snprintf(buf, sizeof buf, "%s", g_alias_pairs);
        for (char *p = buf; *p && npair < 16;) {  // (no strtok_r: MSVCRT has none)
            while (*p == ' ') *p++ = 0;
            char *w = p, *eq = NULL;
            for (; *p && *p != ' '; p++)
                if (*p == '=' && !eq) eq = p;
            if (*p) *p++ = 0;
            if (!eq) continue;
            *eq = 0;
            pair[npair][0] = w;
            pair[npair++][1] = eq + 1;
        }
        g_alias_n = npair;
    }
    for (int i = 0; name && i < npair; i++)
        if (!strcmp(pair[i][0], name)) return pair[i][1];
    return NULL;
}

// (the A64 game code's tables; an A32 game's are rt/a32/dispatch32_impl.h's, from gamelib32_tables)
// A module's entries: the ones of the last dispatch_init when its tables are the same (a reboot keeps the game code:
// per-site caches that point at them stay right), else new ones; ic_reuse_end turns every old set that was not reused
// into misses (pc = ~0; kept allocated, a site may still point at it) - the module map changed.
static FnTable old_tables[GAMELIB_MAX_MODULES];
static int old_ntables;
static GlIcEnt *ic_ents_for(const GameLibModule *gm, uint64_t n) {
    for (int i = 0; i < old_ntables; i++)
        if (old_tables[i].ents && old_tables[i].addrs == gm->addrs && old_tables[i].fns == gm->fns && old_tables[i].count == n) {
            GlIcEnt *e = old_tables[i].ents;
            old_tables[i].ents = NULL;  // (reused)
            return e;
        }
    GlIcEnt *e = malloc(n * sizeof *e);  // (malloc's alignment is 16 on every 64-bit host we build for; the low 4 bits of a site's word need it)
    if (!e || ((uintptr_t)e & 15)) FATAL("no memory for %llu dispatch entries (or not 16-byte aligned)\n", (unsigned long long)n);
    for (uint64_t i = 0; i < n; i++) e[i].pc = gm->addrs[i], e[i].fn = gm->fns[i];
    return e;
}
static void ic_reuse_end(void) {
    for (int i = 0; i < old_ntables; i++)
        if (old_tables[i].ents) {
            LOG("[dispatch] module map changed: %llu cached entries of the old code invalidated\n", (unsigned long long)old_tables[i].count);
            ic_invalidate(old_tables[i].ents, old_tables[i].count);
        }
    old_ntables = 0;
}

void dispatch_init(void) {  // (after gamelib_load and loader_load; an A32 game: dispatch32_init instead)
    const GameLibTables *g = gamelib_tables();
    memcpy(old_tables, tables, sizeof tables);
    old_ntables = ntables;
    ntables = 0;
    for (uint32_t i = 0; i < g->nmodules; i++) {
        const GameLibModule *gm = &g->modules[i];
        uint64_t n = *gm->count;
        // the code must have been generated from this module at the base it was loaded at (Makefile `gen`, loader.c)
        Module *m = loader_module(gm->name);
        if (!m) FATAL("the game code has a module %s that isn't in exefs/\n", gm->name);
        if (!n || gm->addrs[0] < m->base + m->text_off || gm->addrs[n - 1] >= m->base + m->text_off + m->text_size)
            FATAL("the game code's %s isn't from the loaded %s (rebuild it: make gen && make)\n", gm->name, m->name);
        tables[ntables++] = (FnTable){gm->addrs, gm->fns, n, gm->addrs[0], gm->addrs[n - 1], ic_ents_for(gm, n)};
    }
    ic_reuse_end();
    for (int i = 0; i < g_nmodules; i++) {
        bool found = false;
        for (uint32_t k = 0; k < g->nmodules; k++) found |= !strcmp(g->modules[k].name, g_modules[i].name);
        const char *to = gl_module_alias(g_modules[i].name);
        if (!found && to) {  // (an alias has no code of its own; its target must have)
            for (uint32_t k = 0; k < g->nmodules; k++) found |= !strcmp(g->modules[k].name, to);
            if (!found) FATAL("module_alias %s=%s: no game code for %s (make gen && make)\n", g_modules[i].name, to, to);
            LOG("[dispatch] %s: alias of %s (module_alias): mapped, not lifted, never entered\n", g_modules[i].name, to);
            continue;
        }
        if (found && to) FATAL("module_alias %s=%s: the game code has code for %s (make gen && make)\n", g_modules[i].name, to, g_modules[i].name);
        if (!found) FATAL("no game code for exefs/%s (make gen && make)\n", g_modules[i].name);
    }
    dispatch_table_init();
}

static const GlIcEnt *dispatch_lookup_ent(uint64_t addr) {
    for (int t = 0; t < ntables; t++) {
        FnTable *ft = &tables[t];
        if (addr < ft->lo || addr > ft->hi) continue;
        uint64_t lo = 0, hi = ft->count;
        while (lo < hi) {
            uint64_t mid = (lo + hi) / 2;
            if (ft->addrs[mid] < addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < ft->count && ft->addrs[lo] == addr) return &ft->ents[lo];
    }
    return NULL;
}
GuestFn dispatch_lookup(uint64_t addr) {
    const GlIcEnt *e = dispatch_lookup_ent(addr);
    return e ? e->fn : NULL;
}

// An override's entry, made at its first dispatch (overrides may be registered after dispatch_init; the entry then
// reaches other threads through the table's / a site's release store, and they read it through that pointer)
static GlIcEnt **ov_ents;
static int ov_ents_cap;
static pthread_mutex_t ov_ents_mu = PTHREAD_MUTEX_INITIALIZER;
static const GlIcEnt *override_ent(uint64_t pc) {
    int i = override_index(pc);
    if (i < 0) return NULL;
    pthread_mutex_lock(&ov_ents_mu);
    if (i >= ov_ents_cap) {
        int cap = ov_ents_cap ? ov_ents_cap : 64;
        while (cap <= i) cap *= 2;
        GlIcEnt **v = realloc(ov_ents, (size_t)cap * sizeof *v);
        if (!v) FATAL("no memory for %d override entries\n", cap);
        memset(v + ov_ents_cap, 0, (size_t)(cap - ov_ents_cap) * sizeof *v);
        ov_ents = v, ov_ents_cap = cap;
    }
    if (!ov_ents[i]) {
        GlIcEnt *e = malloc(sizeof *e);
        if (!e || ((uintptr_t)e & 15)) FATAL("no memory for an override entry (or not 16-byte aligned)\n");
        e->pc = overrides[i].addr, e->fn = overrides[i].fn;
        ov_ents[i] = e;
    }
    const GlIcEnt *e = ov_ents[i];
    pthread_mutex_unlock(&ov_ents_mu);
    return e;
}

// Indirect calls and jumps (c->pc = target; rt_dispatch(c)).
//
// The table (default): one process-wide array with a slot per instruction over the game code's text, from the first
// function to the last of every module (the mapping is the same for every thread). A slot is filled at the first
// call through it and never changes after (relaxed atomics: a racing thread at worst looks the target up again).
// Untouched pages of the array are never committed: One game's main + sdk span ~70 MB of guest addresses, a
// 138 MB virtual reservation of which a few MB are ever touched. HLE targets (fake addresses at HLE_BASE) are an
// index into hle_slots, no lookup: they take the out-of-line path, which keeps the reboot's unwind point and hands
// the core back after the call (kernel.c core gates).
//
// <PREFIX>_DISPATCH_TABLE=0: the old per-thread 4096-entry direct-mapped cache in front of the binary search, HLE
// calls never cached (for A/B runs).
static struct {
    uint64_t lo, slots;  // first address, slots (span / 4); 0 slots: the table is off (every call takes dispatch_miss)
    const GlIcEnt **tab;  // (an entry of tables[].ents or an override's: {pc, fn}, the same pointer a site caches)
} g_disp;  // (one object: rt_dispatch's hit path addresses it once)
static uint64_t g_disp_span;
static bool g_disp_table_on;
// The per-site caches (cpu.h GL_IC_CALL / GL_IC_TAIL): on with the table; <PREFIX>_DISPATCH_IC=0 turns them off (every
// site then misses into rt_ic_miss, which hands back rt_ic_none = rt_dispatch: for A/B runs)
static bool g_ic_on;
// HLE slots as entries: {HLE_BASE + 16 i, ic_hle_entry}, the call dispatch_miss makes for them (rt_hle_call)
static GlIcEnt g_ic_hle[MAX_HLE];
void rt_hle_call(Cpu *c, uint32_t slot);
static void ic_hle_entry(Cpu *c) { rt_hle_call(c, (uint32_t)((c->pc - HLE_BASE) >> 4)); }

static void dispatch_table_init(void) {
    const char *e = ct_env("DISPATCH_TABLE");
    free(g_disp.tab);  // (a reboot runs dispatch_init again: every guest thread is stopped and joined by then)
    memset(&g_disp, 0, sizeof g_disp);
    g_disp_span = 0;
    g_disp_table_on = false;
    g_ic_on = false;
    for (int i = 0; i < MAX_HLE; i++) g_ic_hle[i].pc = HLE_BASE + 16ull * i, g_ic_hle[i].fn = ic_hle_entry;
    if (e && *e == '0') {
        LOG("[dispatch] per-thread cache (DISPATCH_TABLE=0)\n");
        return;
    }
    uint64_t lo = UINT64_MAX, hi = 0;
    for (int t = 0; t < ntables; t++) {
        if (tables[t].lo < lo) lo = tables[t].lo;
        if (tables[t].hi + 4 > hi) hi = tables[t].hi + 4;
    }
    if (!ntables || hi <= lo || hi - lo > (1ull << 30)) {
        LOG("[dispatch] per-thread cache (the game code's modules span %llx..%llx: no table)\n",
            (unsigned long long)lo, (unsigned long long)hi);
        return;
    }
    // (calloc of this size is a fresh mmap: zero pages, committed only where touched)
    const GlIcEnt **tab = calloc((hi - lo) / 4, sizeof *tab);
    if (!tab) {
        LOG("[dispatch] per-thread cache (no memory for a %llu MB table)\n", (unsigned long long)((hi - lo) / 4 * sizeof *tab) >> 20);
        return;
    }
    g_disp.tab = tab;
    g_disp.lo = lo;
    g_disp.slots = (hi - lo) / 4;
    g_disp_span = hi - lo;
    g_disp_table_on = true;
    const char *ic = ct_env("DISPATCH_IC");
    g_ic_on = !(ic && *ic == '0');
    LOG("[dispatch] process-wide table over %llx..%llx (%llu MB virtual), HLE calls direct, per-site caches %s\n",
        (unsigned long long)lo, (unsigned long long)hi, (unsigned long long)((hi - lo) / 4 * sizeof *tab) >> 20,
        g_ic_on ? "on" : "off (DISPATCH_IC=0)");
}

// The old way's per-thread cache (<PREFIX>_DISPATCH_TABLE=0 only)
#define DCACHE 4096
static __thread struct { uint64_t addr; GuestFn fn; } dcache[DCACHE];

// The HLE function at a fake address of the A64 layout (debug output), NULL if none
const char *hle_slot_name(uint64_t addr) {
    if (addr < HLE_BASE || addr >= HLE_BASE + HLE_SIZE) return NULL;
    int i = (int)((addr - HLE_BASE) / 16);
    return i < hle_count ? hle_slots[i].name : NULL;
}

// HLE calls go through here: the HLE function may wait in host code (vsync, GPU) and hand its core on
// (kernel_block_begin); the thread takes it back before it returns to guest code (kernel.c core gates)
static __thread GuestFn t_hle_fn;
static void hle_tramp(Cpu *c) {
    GuestFn f = t_hle_fn;
    f(c);
    kernel_gate_reenter();
}

// Resolves c->pc (HLE stub, override, recompiled function) and remembers it: in the table, or (table off) in the
// thread's cache - HLE targets only in the table's way, as a direct call (dispatch_miss)
// A trap stub of a pruned function (gen.py --prune, CONTRACTS r9; emitted from step S3): the function was left out
// because only bound SDK code reaches it, and something reached it anyway. Stops with its address and name.
void rt_cold_miss(Cpu *c, uint64_t addr) {
    uint64_t off = 0, loff = 0;
    const char *s = loader_symbol_at(addr, &off), *l = loader_symbol_at(c->x[30], &loff);
    FATAL("pruned function %llx (%s+%llx) entered from lr=%llx (%s+%llx): rebuild the game code with sdk_prune = 0, "
          "or add %llx to the profile's prune_keep list\n", (unsigned long long)addr, s ? s : "?", (unsigned long long)off,
          (unsigned long long)c->x[30], l ? l : "?", (unsigned long long)loff, (unsigned long long)addr);
}

// The entry for a guest code address (an override first, then the lifted function), remembered in the table (when on);
// NULL: no function there. HLE addresses are the callers' (dispatch_slow, ic_resolve).
static const GlIcEnt *dispatch_fill(uint64_t pc) {
    const GlIcEnt *e = override_find(pc) ? override_ent(pc) : NULL;  // (slow path: the lock only for an override)
    if (!e) e = dispatch_lookup_ent(pc);
    if (e && g_disp_table_on) {
        uint64_t o = pc - g_disp.lo;
        if (o < g_disp_span && !(o & 3)) __atomic_store_n(&g_disp.tab[o >> 2], e, __ATOMIC_RELEASE);
    }
    return e;
}

static GuestFn dispatch_slow(Cpu *c) {
    uint64_t pc = c->pc;
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        rt_unwind_point();  // (HLE calls aren't cached below, so every one passes here: a reboot's safe point)
        int i = (int)((pc - HLE_BASE) / 16);
#ifdef GUESTLIFTER_NCE
        if (__builtin_expect(nce_xc_on, 0) && i < NCE_XC_HLE_SLOTS) nce_xc_add(&nce_xc_hle[i]);  // (src/nce counters)
#endif
        if (i < hle_count) {
            if (hle_slots[i].fn) { t_hle_fn = hle_slots[i].fn; return hle_tramp; }
            unimpl_pc = pc;
            return hle_unimplemented;
        }
    }
    const GlIcEnt *e = dispatch_fill(pc);
    if (!e) {
        rt_sj_catch(c);  // (a guest longjmp to a live setjmp site: rt/sjlj_impl.h; does not return then)
        for (int i = 0; i < g_nmodules; i++) {  // (module_alias: its text is never lifted)
            Module *m = &g_modules[i];
            const char *to = gl_module_alias(m->name);
            if (to && pc >= m->base + m->text_off && pc < m->base + m->text_off + m->text_size)
                FATAL("entry into %s+%llx (lr=%llx): %s is module_alias %s=%s, not lifted; its code may not run "
                      "(remove the key and make gen)\n", m->name, (unsigned long long)(pc - m->base), (unsigned long long)c->x[30],
                      m->name, m->name, to);
        }
        uint64_t off;
        const char *s = loader_symbol_at(c->x[30], &off);
        FATAL("no function at %llx (lr=%llx %s+%llx)\n", pc, c->x[30], s ? s : "?", off);
    }
    if (!g_disp_table_on) {
        unsigned h = (unsigned)(pc >> 2) & (DCACHE - 1);
        dcache[h].addr = pc;
        dcache[h].fn = e->fn;
    }
    return e->fn;
}

// A table miss, an HLE call, or (table off) the old cached path. Kept out of rt_dispatch so the table hit needs no
// stack frame (the lookup inlined made every indirect call save and restore registers on the way through).
// An HLE call (fake address HLE_BASE + 16 * slot), one definition for the lifted path (dispatch_miss below) and
// NCE's HLE entries (src/nce nce_host_call): a reboot's safe point, the host function, the core taken back after it
// (kernel.c core gates). A slot with no host function logs once and returns 0, as dispatch_slow's path does.
void rt_hle_call(Cpu *c, uint32_t slot) {
#ifdef GUESTLIFTER_NCE
    if (__builtin_expect(nce_xc_on, 0) && slot < NCE_XC_HLE_SLOTS) nce_xc_add(&nce_xc_hle[slot]);  // (src/nce counters)
#endif
    if (slot < (uint32_t)hle_count && hle_slots[slot].fn) {
        HostFn fn = hle_slots[slot].fn;
        rt_unwind_point();  // (a reboot's safe point, as on the old path)
        fn(c);
        kernel_gate_reenter();
        return;
    }
    if (slot >= (uint32_t)hle_count) FATAL("call of HLE slot %u (%d registered; lr=%llx)\n", slot, hle_count, c->x[30]);
    rt_unwind_point();
    unimpl_pc = HLE_BASE + 16ull * slot;
    hle_unimplemented(c);
}

__attribute__((noinline)) static void dispatch_miss(Cpu *c) {
    uint64_t pc = c->pc;
    if (g_disp_table_on) {
        uint64_t i = (pc - HLE_BASE) >> 4;
        if (pc - HLE_BASE < HLE_SIZE && !(pc & 15) && i < (uint64_t)hle_count && hle_slots[i].fn) {
            rt_hle_call(c, (uint32_t)i);
            return;
        }
    } else {
        unsigned h = (unsigned)(pc >> 2) & (DCACHE - 1);
        if (dcache[h].addr == pc) {
            GuestFn f = dcache[h].fn;
            __attribute__((musttail)) return f(c);
        }
    }
    GuestFn f = dispatch_slow(c);
    __attribute__((musttail)) return f(c);
}

// Always tail-calls, so chains of indirect jumps don't grow the host stack. The table hit is frameless: a subtract,
// a rotate, a compare, two loads and the jump.
void rt_dispatch(Cpu *c) {
    uint64_t o = c->pc - g_disp.lo, k = (o >> 2) | (o << 62);  // (rotated: a misaligned pc lands out of range)
    if (__builtin_expect(k < g_disp.slots, 1)) {
        const GlIcEnt *e = __atomic_load_n(&g_disp.tab[k], __ATOMIC_RELAXED);
        if (__builtin_expect(e != NULL, 1)) __attribute__((musttail)) return e->fn(c);
    }
    __attribute__((musttail)) return dispatch_miss(c);
}

// What a site's miss resolves to (rt_ic_miss): exactly the target rt_dispatch would call, or NULL for the targets that
// keep rt_dispatch's own path (table off, an HLE slot without a host function, no function: its fatal message).
static const GlIcEnt *ic_resolve(uint64_t pc) {
    if (pc - HLE_BASE < HLE_SIZE) {  // (dispatch_miss's HLE test, in the same order)
        uint64_t i = (pc - HLE_BASE) >> 4;
        return !(pc & 15) && i < (uint64_t)hle_count && i < MAX_HLE && hle_slots[i].fn ? &g_ic_hle[i] : NULL;
    }
    uint64_t o = pc - g_disp.lo, k = (o >> 2) | (o << 62);
    if (k >= g_disp.slots) return NULL;
    const GlIcEnt *e = __atomic_load_n(&g_disp.tab[k], __ATOMIC_ACQUIRE);
    return e ? e : dispatch_fill(pc);
}

// ---- inline cache (begin: tests/test_dispatch_ic.sh compiles this part alone, with its own ic_resolve)
// cpu.h GL_IC_CALL / GL_IC_TAIL: a site's word -> {pc, fn}. rt_ic_none never matches a pc (~0 is no instruction
// address) and calls rt_dispatch, so a site that holds it, or gets it back, takes the old path.
const GlIcEnt rt_ic_none = {~0ull, rt_dispatch};

// A refill: the new entry, the site's refill count + 1 in the low bits; at 15 the site keeps what it has
static void ic_site_put(const GlIcEnt **site, const GlIcEnt *e) {
    uintptr_t w = (uintptr_t)__atomic_load_n(site, __ATOMIC_RELAXED);
    unsigned n = (unsigned)(w & 15);
    if (n < 15 && (const GlIcEnt *)(w & ~(uintptr_t)15) != e)
        __atomic_store_n(site, (const GlIcEnt *)((uintptr_t)e | (n + 1)), __ATOMIC_RELEASE);
}

// A site's miss: c->pc is not its entry's. Returns what to call (the site calls it; GL_IC_TAIL tail-calls it).
const GlIcEnt *rt_ic_miss(Cpu *c, const GlIcEnt **site) {
    const GlIcEnt *e = g_ic_on ? ic_resolve(c->pc) : NULL;
    if (!e) return &rt_ic_none;
    ic_site_put(site, e);
    return e;
}

// Entries of code that is gone (dispatch_init with another module map; no guest thread runs then): every site that
// still points at one misses from now on, and a stray match (c->pc = ~0) goes to rt_dispatch
static void ic_invalidate(GlIcEnt *e, uint64_t n) {
    for (uint64_t i = 0; i < n; i++) {
        __atomic_store_n(&e[i].fn, rt_dispatch, __ATOMIC_RELAXED);
        __atomic_store_n(&e[i].pc, ~0ull, __ATOMIC_RELAXED);
    }
}
// ---- inline cache (end)

#ifdef GUESTLIFTER_NCE
// ---- NCE (exec = native, aarch64 Linux): host to guest in a native thread, replace hooks, the override list
__thread int rt_native_thread;  // set by the port for a thread whose guest code runs natively
uint64_t rt_nce_return;         // a return thunk (the port: nce_return_thunk of a patched module)

#define MAX_HOOK 256
static struct { uint64_t addr; HostFn fn; const char *name; } hooks[MAX_HOOK];
static int hook_count;
// A replace hook's id (src/nce nce_hook_replace): its host function replaces the guest function at addr, as gen.py
// --hle's lifted body `hle_<symbol>(c);` does (a direct call: no unwind point, no gate step, the same as lifted).
int rt_hook_register(uint64_t addr, HostFn fn, const char *name) {
    for (int i = 0; i < hook_count; i++)
        if (hooks[i].addr == addr) return i;
    if (hook_count == MAX_HOOK) return -1;
    hooks[hook_count].addr = addr, hooks[hook_count].fn = fn, hooks[hook_count].name = name;
    return hook_count++;
}
void rt_hook_call(Cpu *c, uint32_t id) {
    if (id >= (uint32_t)hook_count) FATAL("replace hook %u of %d (lr=%llx)\n", id, hook_count, c->x[30]);
    hooks[id].fn(c);
}
void rt_hook_reset(void) { hook_count = 0; }  // (a reboot: the port registers them again with the modules)
// hle_override entries, for the port to turn into replace hooks (a native BL never passes rt_dispatch)
int rt_override_get(int i, uint64_t *addr, HostFn *fn, const char **name) {
    if (i < 0 || i >= override_count) return 0;
    *addr = overrides[i].addr, *fn = overrides[i].fn, *name = overrides[i].name;
    return 1;
}
int rt_override_count(void) { return override_count; }
#endif

void guest_call(Cpu *c, uint64_t addr) {
#ifdef GUESTLIFTER_NCE
    if (rt_native_thread) {  // the guest runs natively and returns to a return thunk (src/nce nce_enter)
        uint64_t lr = c->x[30];
        c->x[30] = rt_nce_return;
        c->pc = addr;
        nce_enter(c, addr);
        c->x[30] = lr;
        return;
    }
#endif
    uint64_t lr = c->x[30];
    c->x[30] = 0;
    c->pc = addr;
    rt_dispatch(c);
    c->x[30] = lr;
}

// Host pc -> recompiled guest function containing it ("f_<addr>"), for hosts without symbol lookup.
static int cmp_host(const void *a, const void *b) {
    uint64_t x = ((const uint64_t *)a)[0], y = ((const uint64_t *)b)[0];
    return x < y ? -1 : x > y;
}
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset) {
    static uint64_t (*byhost)[2];  // {host address, guest address}, sorted by host address
    static uint64_t n;
    static __thread char name[32];
    if (!byhost) {
        uint64_t total = 0, k = 0;
        for (int t = 0; t < ntables; t++) total += tables[t].count;
        uint64_t (*v)[2] = malloc(total * sizeof *v);
        if (!v) return NULL;
        for (int t = 0; t < ntables; t++)
            for (uint64_t i = 0; i < tables[t].count; i++) {
                v[k][0] = (uint64_t)(uintptr_t)tables[t].fns[i];
                v[k++][1] = tables[t].addrs[i];
            }
        qsort(v, k, sizeof *v, cmp_host);
        n = k;
        byhost = v;
    }
    uint64_t lo = 0, hi = n;  // last entry with host address <= pc
    while (lo < hi) {
        uint64_t mid = (lo + hi) / 2;
        if (byhost[mid][0] <= pc) lo = mid + 1;
        else hi = mid;
    }
    if (!lo || pc - byhost[lo - 1][0] > 0x100000) return NULL;
    snprintf(name, sizeof name, "f_%llx", (unsigned long long)byhost[lo - 1][1]);
    if (offset) *offset = pc - byhost[lo - 1][0];
    return name;
}

static const char *host_sym(uint64_t pc, uint64_t *offset) {
    // (game functions first: they live in the port's game library (a .dll), which the OS lookup can only name as a whole)
    const char *s = rt_host_fn_name(pc, offset);
    return s ? s : plat_symbol(pc, offset);
}

// The guest's call chain: lr, then the frame records {previous x29, return address} that x29 links (mangled names).
void rt_print_guest_chain(const Cpu *c) {
    uint64_t off;
    const char *s = loader_symbol_at(c->x[30], &off);
    fprintf(stderr, "  lr  %llx %s+%llx\n", c->x[30], s ? s : "?", off);
    uint64_t fp = c->x[29];
    for (int i = 0; i < 24 && fp >= GUEST_LO && fp < GUEST_HI && !(fp & 7); i++) {
        uint64_t next = ((uint64_t *)(uintptr_t)fp)[0], ret = ((uint64_t *)(uintptr_t)fp)[1];
        if (!ret) break;
        s = loader_symbol_at(ret, &off);
        fprintf(stderr, "  #%-2d %llx %s+%llx\n", i, ret, s ? s : "?", off);
        if (next <= fp) break;
        fp = next;
    }
}

// r21 (one runtime for both guest kinds): the guest view of the thread that stopped. An A32 game (dispatch32_init or
// hle32_register ran: gl_rt32_active) shows its A32 register file, its HLE slot names and the r11 frame chain.
static void rt_fatal_trace32(Cpu32 *c) {
    const char *hn = hle32_slot_name(c->pc);
    fprintf(stderr, "guest: sp=%x lr=%x pc=%x%s%s%s\n", c->r[13], c->r[14], c->pc, hn ? " (last host call: " : "",
            hn ? hn : "", hn ? ")" : "");
    for (int i = 0; i < 16; i += 4)
        fprintf(stderr, "  r%-2d %08x  r%-2d %08x  r%-2d %08x  r%-2d %08x\n", i, c->r[i], i + 1, c->r[i + 1], i + 2,
                c->r[i + 2], i + 3, c->r[i + 3]);
    fprintf(stderr, "guest call chain:\n");
    rt32_print_guest_chain(c);
}
static void rt_fatal_trace64(Cpu *c) {
    // c->pc is the last indirect target (br / blr / ret through rt_dispatch, an import's PLT stub included): when it
    // is an HLE slot, the crash is inside or just after that host call, so the header names it (MANIFEST.sha256)
    const char *hn = hle_slot_name(c->pc);
    fprintf(stderr, "guest: sp=%llx lr=%llx pc=%llx%s%s%s\n", c->sp, c->x[30], c->pc, hn ? " (last host call: " : "",
            hn ? hn : "", hn ? ")" : "");
    for (int i = 0; i < 31; i += 4)
        fprintf(stderr, "  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx\n", i, c->x[i], i + 1,
                c->x[i + 1], i + 2, c->x[i + 2], i + 3, c->x[i + 3]);
    fprintf(stderr, "guest call chain:\n");
    rt_print_guest_chain(c);
}

void rt_fatal_trace(void) {
    fprintf(stderr, "host backtrace (guest functions are f_<addr>):\n");
    plat_print_backtrace();
    if (gl_rt32_active) {
        Cpu32 *c = kernel_current_cpu32 ? kernel_current_cpu32() : NULL;
        if (c) rt_fatal_trace32(c);
    } else {
        Cpu *c = kernel_current_cpu();
        if (c) rt_fatal_trace64(c);
    }
    if (rt_rumble_stop_hook) rt_rumble_stop_hook(true);
    plat_fatal_notice();
    // our crash handler also catches SIGABRT: without this abort() re-entered it forever (a 5 GB log)
    signal(SIGABRT, SIG_DFL);
    abort();
}

void rt_udf(Cpu *c, uint64_t pc) {
    (void)c;
    FATAL("undefined instruction / trap at %llx\n", pc);
}

void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) {
    (void)c;
    FATAL("brk #%u at %llx\n", imm, pc);
}

// ---- crash reporting

// Debug data watchpoint: the page is protected; accesses in [lo, hi) are attributed to the host
// function (f_<guest addr>) doing them, then the page is reopened until the next re-arm.
uint64_t g_watch_lo, g_watch_hi;
static uint64_t watch_page;
static void *watch_thread(void *a) {
    (void)a;
    if (rt_thread_name_hook) rt_thread_name_hook("watch");
    int r = plat_protect(watch_page, PLAT_PAGE, PLAT_PROT_NONE);
    fprintf(stderr, "[watch] page %llx protect -> %d\n", (unsigned long long)watch_page, r);
    for (;;) { plat_protect(watch_page, PLAT_PAGE, PLAT_PROT_NONE); usleep(100); }
    return NULL;
}
void watch_arm(void) {
    if (!g_watch_lo || watch_page) return;
    watch_page = g_watch_lo & ~(PLAT_PAGE - 1);
    pthread_t t;
    pthread_create(&t, NULL, watch_thread, NULL);
}

bool rt_fault_watch(uint64_t fa, uint64_t pc) {
    if (!watch_page || fa < watch_page || fa >= watch_page + PLAT_PAGE) return false;
    if (fa >= g_watch_lo && fa < g_watch_hi) {
        static char seen[64][48];
        static int nseen;
        const char *nm = host_sym(pc, NULL);
        if (!nm) nm = "?";
        char key[48];  // (each function + offset once)
        snprintf(key, sizeof key, "%.36s+%llx", nm, (unsigned long long)(fa - g_watch_lo));
        bool found = false;
        for (int i = 0; i < nseen; i++) found |= !strcmp(seen[i], key);
        if (!found && nseen < 64) {
            snprintf(seen[nseen++], 48, "%s", key);
            fprintf(stderr, "[watch] +%#llx by %s\n", fa - g_watch_lo, nm);
        }
    }
    plat_protect(watch_page, PLAT_PAGE, PLAT_PROT_RW);
    return true;
}

void rt_fault_report(const char *what, uint64_t fa, uint64_t pc, uint64_t lr) {
    uint64_t po = 0, lo = 0;
    const char *ps = host_sym(pc, &po), *ls = host_sym(lr, &lo);
    fprintf(stderr, "\n*** %s accessing %#llx\n    host pc %llx (%s+%llx)\n    host lr %llx (%s)\n", what,
            (unsigned long long)fa, (unsigned long long)pc, ps ? ps : "?", (unsigned long long)po,
            (unsigned long long)lr, ls ? ls : "?");
    rt_fatal_trace();
}

void crash_handler_install(void) { plat_crash_handler_install(); }
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
