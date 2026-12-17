// The module list, the name index, address lookup, build identification, and nxrt_load.
// SPDX-License-Identifier: MIT
#include "../kernel/internal.h"

// symbol i of a module: ELF64 or ELF32 by the profile's guest_bits (elf64.c, elf32.c)
static uint64_t elf_sym(const NxrtModule *m, uint64_t i, const char **name, bool *is_func) {
    return nxrt_k.prof.guest_bits == 32 ? nxrt_elf32_sym(m, i, name, is_func) : nxrt_elf64_sym(m, i, name, is_func);
}

static NxrtModule g_modules[NXRT_MAX_MODULES];
static uint32_t g_nmodules;
static const NxrtBuildId *g_build;

const NxrtModule *nxrt_modules(uint32_t *count) { if (count) *count = g_nmodules; return g_modules; }
NxrtModule *nxrt_loader_modules(uint32_t *count) { if (count) *count = g_nmodules; return g_modules; }
const NxrtModule *nxrt_module(const char *name) {
    for (uint32_t i = 0; i < g_nmodules; i++)
        if (!strcmp(g_modules[i].name, name)) return &g_modules[i];
    return NULL;
}

// ---- name -> address of every symbol the loaded modules define; the first module in lookup order defining a name
// wins. (One game's modules define 120k names: a linear search per relocation took minutes.) The names point into
// the modules' string tables.
typedef struct { const char *name; uint64_t addr; } SymSlot;
static SymSlot *g_symindex;
static uint64_t g_symmask;
// address order, functions only (nxrt_symbol_at: the profiler and crash traces); built on first use
typedef struct { uint64_t addr; const char *name; } AddrSlot;
static AddrSlot *g_addrindex;
static uint64_t g_naddr;
static bool g_addr_built;
static pthread_mutex_t g_addr_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t name_hash(const char *s) {  // FNV-1a
    uint64_t h = 0xcbf29ce484222325ull;
    while (*s) h = (h ^ (uint8_t)*s++) * 0x100000001b3ull;
    return h;
}

void nxrt_symbols_free(void) {
    free(g_symindex);
    g_symindex = NULL;
    pthread_mutex_lock(&g_addr_lock);
    free(g_addrindex);
    g_addrindex = NULL;
    g_naddr = 0;
    g_addr_built = false;
    pthread_mutex_unlock(&g_addr_lock);
}

void nxrt_symbols_build(void) {
    uint64_t n = 0, cap = 1;
    for (uint32_t mi = 0; mi < g_nmodules; mi++) n += g_modules[mi].nsyms;
    while (cap < 2 * n) cap <<= 1;
    g_symindex = calloc(cap, sizeof *g_symindex);
    if (!g_symindex) return;  // (the search below still works)
    g_symmask = cap - 1;
    for (uint32_t mi = 0; mi < g_nmodules; mi++) {
        const NxrtModule *m = &g_modules[mi];
        for (uint64_t i = 1; i < m->nsyms; i++) {
            const char *nm;
            bool fn;
            uint64_t a = elf_sym(m, i, &nm, &fn);
            if (!a) continue;
            uint64_t h = name_hash(nm) & g_symmask;
            while (g_symindex[h].name && strcmp(g_symindex[h].name, nm)) h = (h + 1) & g_symmask;
            if (!g_symindex[h].name) g_symindex[h] = (SymSlot){nm, a};
        }
    }
}

uint64_t nxrt_symbol(const char *name) {
    if (g_symindex) {
        for (uint64_t h = name_hash(name) & g_symmask; g_symindex[h].name; h = (h + 1) & g_symmask)
            if (!strcmp(g_symindex[h].name, name)) return g_symindex[h].addr;
        return 0;
    }
    for (uint32_t mi = 0; mi < g_nmodules; mi++) {
        const NxrtModule *m = &g_modules[mi];
        for (uint64_t i = 1; i < m->nsyms; i++) {
            const char *nm;
            bool fn;
            uint64_t a = elf_sym(m, i, &nm, &fn);
            if (a && !strcmp(nm, name)) return a;
        }
    }
    return 0;
}

static int addr_cmp(const void *a, const void *b) {
    const AddrSlot *x = a, *y = b;
    return x->addr < y->addr ? -1 : x->addr > y->addr;
}

static void addr_build(void) {
    uint64_t n = 0;
    for (uint32_t mi = 0; mi < g_nmodules; mi++) n += g_modules[mi].nsyms;
    AddrSlot *v = n ? malloc(n * sizeof *v) : NULL;
    uint64_t k = 0;
    for (uint32_t mi = 0; v && mi < g_nmodules; mi++) {
        const NxrtModule *m = &g_modules[mi];
        for (uint64_t i = 1; i < m->nsyms; i++) {
            const char *nm;
            bool fn;
            uint64_t a = elf_sym(m, i, &nm, &fn);
            if (a && fn) v[k++] = (AddrSlot){a, nm};
        }
    }
    if (k > 1) qsort(v, k, sizeof *v, addr_cmp);
    g_addrindex = v;
    g_naddr = k;
    g_addr_built = true;
}

const char *nxrt_symbol_at(uint64_t addr, uint64_t *offset) {
    const NxrtModule *in = NULL;
    for (uint32_t mi = 0; mi < g_nmodules && !in; mi++)
        if (addr >= g_modules[mi].base && addr < g_modules[mi].base + g_modules[mi].bytes) in = &g_modules[mi];
    const char *best = NULL;
    uint64_t best_addr = 0;
    if (in) {
        pthread_mutex_lock(&g_addr_lock);
        if (!g_addr_built) addr_build();
        uint64_t lo = 0, hi = g_naddr;
        while (lo < hi) {   // the last entry at or before addr
            uint64_t mid = (lo + hi) / 2;
            if (g_addrindex[mid].addr <= addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo && g_addrindex[lo - 1].addr >= in->base) { best = g_addrindex[lo - 1].name; best_addr = g_addrindex[lo - 1].addr; }
        pthread_mutex_unlock(&g_addr_lock);
    }
    if (offset) *offset = addr - best_addr;
    return best;
}

// ---- which build the files are: main's build id against the profile's table
static const NxrtBuildId *build_lookup(const uint8_t *id) {
    const NxrtGame *p = &nxrt_k.prof;
    for (uint32_t i = 0; i < p->nbuilds; i++)
        if (!memcmp(id, p->builds[i].id, 8) && (!(p->builds[i].flags & NXRT_BUILD_DEV) || nxrt_k.knob.dev_versions)) return &p->builds[i];
    return NULL;
}

const NxrtBuildId *nxrt_peek_build(const char *nso_path) {
    uint8_t h[0x48];
    FILE *f = nso_path ? fopen(nso_path, "rb") : NULL;
    if (!f) return NULL;
    size_t n = fread(h, 1, sizeof h, f);
    fclose(f);
    if (n != sizeof h || memcmp(h, "NSO0", 4)) return NULL;
    return build_lookup(h + 0x40);
}

const NxrtBuildId *nxrt_build(void) { return g_build; }

static bool module_lifted(const char *name) {
    const NxrtHost *h = &nxrt_k.host;
    if (h->module_lifted) return h->module_lifted(h->ctx, name);
    const NxrtGamelibTables *g = nxrt_gamelib_tables();
    if (!g) return true;  // (no game code library: as if it had every module)
    for (uint32_t k = 0; k < g->nmodules && k < NXRT_GAMELIB_MAX_MODULES; k++)
        if (!strcmp(g->modules[k].name, name)) return true;
    return false;
}

void nxrt_loader_reset(void) {   // (a reboot: the index names were in the wiped modules)
    nxrt_symbols_free();
    g_nmodules = 0;
    g_build = NULL;
}
void nxrt_loader_shutdown(void) { nxrt_loader_reset(); }

// rtld's hand-off to the SDK's nn::ro (rtld itself is never loaded): rtld points
// nn::ro::detail::g_pLookupGlobalManualFunctionPointer at its own lookup-function slot before the game starts, and
// nn::ro::Initialize stores LookupGlobalManual through it. Without rtld the pointer stays 0 and Initialize writes to
// address 0. Here: a zeroed slot of ours (HLE heap). A game whose SDK has no nn::ro does not define the name.
// (AArch64 only: a 32-bit SDK's pointer is 4 bytes and has not been seen to need it.)
static void rtld_ro_handoff(void) {
    uint64_t pp = nxrt_symbol("_ZN2nn2ro6detail36g_pLookupGlobalManualFunctionPointerE");
    if (!pp || *(uint64_t *)nxrt_g2h(pp)) return;
    void *slot = nxrt_hle_alloc(8);
    *(uint64_t *)nxrt_g2h(pp) = (uint64_t)(uintptr_t)slot;
    LOG("[loader] nn::ro: rtld lookup slot at %llx\n", U((uint64_t)(uintptr_t)slot));
}

// The profile's modules in order (rtld's load and symbol lookup order), at the bases the game code was generated for.
NxrtErr nxrt_load(const char *exefs) {
    const NxrtGame *p = &nxrt_k.prof;
    if (!nxrt_k.inited || !exefs) return NXRT_E_STATE;
    if (g_nmodules) return NXRT_E_STATE;   // (loaded: a reboot resets first)
    bool a32 = p->guest_bits == 32;   // (ELF32 modules: elf32.c)
    char path[1100];
    if (strlen(exefs) > 1000) return NXRT_E_ARG;
    for (uint32_t i = 0; i < p->nmodules; i++) {
        const NxrtModuleSpec *ms = &p->modules[i];
        snprintf(path, sizeof path, "%s/%s", exefs, ms->name);
        NxrtImage img;
        NxrtErr e = nxrt_nso_open(path, &img);
        if (e == NXRT_E_IO && (ms->flags & (NXRT_MODSPEC_OPTIONAL | NXRT_MODSPEC_ONLY_IF_LIFTED))) continue;
        if (e) {
            LOG("[loader] cannot load %s (%s)\n", path, e == NXRT_E_IO ? "missing or unreadable" : "not an NSO file");
            nxrt_loader_reset();
            return e;
        }
        if ((ms->flags & NXRT_MODSPEC_ONLY_IF_LIFTED) && !module_lifted(ms->name)) {
            LOG("loader: %s not in the game code: not loaded (its imports bind to the host)\n", ms->name);
            free(img.raw);
            continue;
        }
        NxrtModule *m = &g_modules[g_nmodules];
        e = nxrt_image_place(&img, ms->name, ms->base, m);
        free(img.raw);
        if (!e) e = a32 ? nxrt_elf32_scan(m) : nxrt_elf64_scan(m);
        if (e) {
            LOG("[loader] %s: bad module\n", path);
            nxrt_loader_reset();
            return e;
        }
        g_nmodules++;
    }
    if (!g_nmodules) return NXRT_E_NOT_FOUND;
    const uint8_t *b = g_modules[0].build_id;
    g_build = build_lookup(b);
    if (g_build) LOG("game: version %s\n", g_build->version ? g_build->version : "?");
    else LOG("game: unknown (main build id %02x%02x%02x%02x%02x%02x%02x%02x)\n", b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
    nxrt_symbols_build();
    const NxrtSdkPlan *plan = nxrt_gamelib_sdk_plan();   // (sdk_bind = off: no plan, nothing changes)
    if (plan) {
        char why[512];
        NxrtErr e = nxrt_sdk_bind(plan, why, sizeof why);
        if (e) { LOG("[loader] %s\n", why); nxrt_loader_reset(); return e; }
    }
    for (uint32_t i = 0; i < g_nmodules; i++) {
        NxrtErr e = a32 ? nxrt_elf32_relocate(&g_modules[i]) : nxrt_elf64_relocate(&g_modules[i]);
        if (e) { nxrt_loader_reset(); return e; }
    }
    if (!a32) rtld_ro_handoff();
    return NXRT_OK;
}
