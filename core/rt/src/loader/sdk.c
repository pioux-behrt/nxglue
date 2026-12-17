// SDK API rows (CONTRACTS 9): the libraries' row tables, a hash index over them, and the binding of the game code
// library's bind plan (written by tools/sdkbind). SPDX-License-Identifier: MIT
#include "../kernel/internal.h"

#define SDK_MAX_TABLES 8
#define SDK_MAX_ROWS 8192
#define SDK_HASH_SIZE 16384   // (power of two, at least 2x the rows)
typedef struct { const NxrtSdkRow *row; const void *env; } SdkEntry;
static SdkEntry g_rows[SDK_MAX_ROWS];
static uint32_t g_nrows, g_ntables;
static int32_t g_index[SDK_HASH_SIZE];   // row index + 1; 0 = empty
static const NxrtSdkPlan *g_plan;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

uint64_t nxrt_sdk_hash(const char *s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; s && *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}

static int32_t find_locked(uint64_t hash) {
    for (uint32_t i = (uint32_t)hash & (SDK_HASH_SIZE - 1);; i = (i + 1) & (SDK_HASH_SIZE - 1)) {
        int32_t k = g_index[i];
        if (!k) return -1;
        if (g_rows[k - 1].row->name_hash == hash) return k - 1;
    }
}

NxrtErr nxrt_sdk_register(const NxrtSdkRow *rows, uint32_t n, const void *env) {
    if (!rows && n) return NXRT_E_ARG;
    pthread_mutex_lock(&g_lock);
    if (g_ntables == SDK_MAX_TABLES || g_nrows + n > SDK_MAX_ROWS) { pthread_mutex_unlock(&g_lock); return NXRT_E_NOMEM; }
    g_ntables++;
    uint32_t dup = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (!rows[i].fn || !rows[i].sig) continue;
        if (find_locked(rows[i].name_hash) >= 0) { dup++; continue; }
        g_rows[g_nrows] = (SdkEntry){&rows[i], env};
        uint32_t j = (uint32_t)rows[i].name_hash & (SDK_HASH_SIZE - 1);
        while (g_index[j]) j = (j + 1) & (SDK_HASH_SIZE - 1);
        g_index[j] = (int32_t)++g_nrows;
    }
    pthread_mutex_unlock(&g_lock);
    if (dup) LOG("[sdk] %u row(s) of a table were already registered: the first one kept\n", dup);
    return NXRT_OK;
}

const NxrtSdkRow *nxrt_sdk_find(uint64_t hash, const void **env) {
    pthread_mutex_lock(&g_lock);
    int32_t k = find_locked(hash);
    const NxrtSdkRow *r = k >= 0 ? g_rows[k].row : NULL;
    if (env) *env = k >= 0 ? g_rows[k].env : NULL;
    pthread_mutex_unlock(&g_lock);
    return r;
}

void nxrt_sdk_clear(void) {
    pthread_mutex_lock(&g_lock);
    g_nrows = g_ntables = 0;
    memset(g_index, 0, sizeof g_index);
    g_plan = NULL;
    pthread_mutex_unlock(&g_lock);
}

const NxrtSdkPlan *nxrt_sdk_plan(void) { return g_plan; }

// "a,b,c" contains family (or "all")
static bool listed(const char *list, const char *family) {
    if (!list || !*list || !family) return false;
    size_t fl = strlen(family);
    for (const char *p = list; *p;) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if ((n == 3 && !strncmp(p, "all", 3)) || (n == fl && !strncmp(p, family, n))) return true;
        p += n + (e ? 1 : 0);
    }
    return false;
}

NxrtErr nxrt_sdk_bind(const NxrtSdkPlan *plan, char *why, size_t why_size) {
    if (!plan) return NXRT_OK;
    if (plan->abi != NXRT_SDK_PLAN_ABI || (plan->n && (!plan->entries || !plan->slots))) {
        snprintf(why, why_size, "the game code's SDK bind plan has format %u (this runtime reads %u): rebuild the game code", plan->abi, NXRT_SDK_PLAN_ABI);
        return NXRT_E_FORMAT;
    }
    const char *skip = nxrt_env("NXGLUE_DEBUG_TEST:sdkbind_skip");
    const char *log = nxrt_env("NXGLUE_DEBUG_LOG:sdkbind_log");
    const char *diff = nxrt_env("NXGLUE_DEBUG_TEST:sdkdiff"), *every_s = nxrt_env("NXGLUE_DEBUG_TEST:sdkdiff_every"), *fuzz_s = nxrt_env("NXGLUE_DEBUG_TEST:sdkdiff_fuzz");
    long every = every_s ? strtol(every_s, NULL, 10) : 1, fuzz = fuzz_s ? strtol(fuzz_s, NULL, 10) : 0;
    every = every < 1 ? 1 : every > 0xFFFF ? 0xFFFF : every;
    fuzz = fuzz < 0 ? 0 : fuzz > 0x3FFF ? 0x3FFF : fuzz;
    bool verbose = log && *log && *log != '0';
    uint32_t skipped = 0, nolift = 0, diffed = 0;
    for (uint32_t i = 0; i < plan->n; i++) {
        const NxrtSdkPlanEntry *pe = &plan->entries[i];
        const void *env = NULL;
        const NxrtSdkRow *r = nxrt_sdk_find(pe->name_hash, &env);
        const char *bad = !r ? "is not in the linked libraries" : r->tier != pe->tier ? "has another tier there"
                        : nxrt_sdk_hash(r->sig) != pe->sig_hash ? "has another signature there" : NULL;
        if (bad) {
            snprintf(why, why_size, "the game code was generated with SDK row %016llx (family %s) that %s: rebuild "
                     "the game code (regen) against these libraries, or build it with sdk_bind = off", U(pe->name_hash),
                     pe->family ? pe->family : "?", bad);
            for (uint32_t k = 0; k < i; k++) plan->slots[k].fn = NULL;
            return NXRT_E_NOT_FOUND;
        }
        plan->slots[i].fn = r->fn;
        plan->slots[i].env = env;
        bool want = listed(skip, pe->family);
        plan->slots[i].skip = want && plan->slots[i].twin;   // (a player build's thunk has no lifted twin to run)
        skipped += plan->slots[i].skip ? 1u : 0u;
        nolift += want && !plan->slots[i].twin ? 1u : 0u;
        if (!want && plan->slots[i].twin && listed(diff, pe->family)) {   // (mode F: both sides, compared; SKIP wins)
            plan->slots[i].skip = (int32_t)(NXRT_SDK_DIFF | (uint32_t)fuzz << 16 | (uint32_t)every);
            diffed++;
        }
        if (verbose) LOG("[sdk] bound %s (%s, L%u, %s)%s\n", r->name ? r->name : "?", r->family ? r->family : "?", r->tier,
                         r->sig, plan->slots[i].skip ? " skipped: lifted body" : want ? " (SDKBIND_SKIP: a player build has no lifted twin, stays bound)" : "");
    }
    pthread_mutex_lock(&g_lock);
    g_plan = plan;
    pthread_mutex_unlock(&g_lock);
    LOG("[sdk] %u SDK row(s) bound from the game code's plan (%s)%s\n", plan->n, plan->generator ? plan->generator : "?",
        skipped ? " (some skipped: SDKBIND_SKIP)" : "");
    if (diffed) LOG("[sdk] SDKDIFF (mode F): %u row(s) run both sides and compared, every %ld call(s), %ld synthetic input(s) each\n", diffed, every, fuzz);
    else if (diff && *diff) LOG("[sdk] SDKDIFF names no row of this build that has a lifted twin (a dual build, sdkbind --keep, is needed)\n");
    if (nolift) LOG("[sdk] SDKBIND_SKIP names %u row(s) of a player build (no lifted twin, sdkbind without --keep): they stay bound\n", nolift);
    return NXRT_OK;
}
