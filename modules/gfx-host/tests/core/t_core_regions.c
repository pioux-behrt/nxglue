// tests/core/t_core_regions.c: the pool region table (src/nvn/regions.c) when pools nest: a game may make small
// pools over storage inside a big pool of its own (one game: dozens of shader-code pools inside its 810 MB data pool),
// so an address in the big pool can lie many entries after its region's start. The lookup still finds it; an address
// in a nested pool gets the nested (newer) one; an address in no pool gets none. No GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "regions.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define BIG 0x7249a00000ull
static void t_nested_pools_found(void) {
    gfxhost__region_add(BIG, 810ull << 20, 0x64);  // (CPU_CACHED | GPU_CACHED | SHADER_CODE)
    for (int i = 0; i < 40; i++) gfxhost__region_add(BIG + (uint64_t)i * (1u << 20), 64u << 10, 0x61);  // (nested code pools)
    GfxhostRegion r;
    uint64_t a = BIG + (100ull << 20);  // (past every nested pool: 41 entries after the big one's start)
    CHECK(gfxhost__region_at(a, &r));
    CHECK(r.lo == BIG && r.hi == BIG + (810ull << 20) && r.flags == 0x64);
    CHECK(gfxhost__region_at(BIG + (39ull << 20) + 4096, &r) && r.flags == 0x61 && r.lo == BIG + (39ull << 20));  // (nested: its own)
    CHECK(gfxhost__region_at(BIG + (39ull << 20) + (128u << 10), &r) && r.flags == 0x64);  // (between nested ones: the big one)
    CHECK(!gfxhost__region_at(BIG + (810ull << 20), &r));  // (just past the end)
    CHECK(!gfxhost__region_at(BIG - 1, &r));
}

static void t_retired_big_pool_after_nested(void) {
    gfxhost__region_add(BIG, 64u << 20, 0x4);
    for (int i = 0; i < 20; i++) gfxhost__region_add(BIG + (uint64_t)i * (1u << 20), 4096, 0x2);
    gfxhost__region_retire(BIG, 64u << 20);
    GfxhostRegion r;
    CHECK(gfxhost__region_at(BIG + (40ull << 20), &r) && !r.live && r.flags == 0x4);  // (a retired one still answers)
}

// ---- the leaf index against the old lookup (cache-audit-20261125 fix 3): a reference table kept here the way regions.c
// kept it before (sorted by start, equal starts in order of adding, retired ones over a new pool's range dropped) and
// looked up with the old backward walk bounded by the largest size. Random pools in their own address range (no other
// case's pools there), nested, overlapping, equal ranges, retired and made again, past the table's first growth (256).
typedef struct { uint64_t lo, hi; uint32_t flags; bool live; uint64_t id; } Ref;
static Ref ref[2048];
static int nref;
static uint64_t ref_id, ref_span;
static void ref_add(uint64_t lo, uint64_t size, uint32_t flags) {
    int w = 0;
    for (int i = 0; i < nref; i++) if (ref[i].live || ref[i].hi <= lo || ref[i].lo >= lo + size) ref[w++] = ref[i];
    nref = w;
    int at = 0;
    while (at < nref && ref[at].lo <= lo) at++;
    memmove(&ref[at + 1], &ref[at], (size_t)(nref - at) * sizeof *ref);
    ref[at] = (Ref){lo, lo + size, flags, true, ref_id++};
    nref++;
    if (size > ref_span) ref_span = size;
}
static void ref_retire(uint64_t lo, uint64_t size) {
    for (int i = 0; i < nref; i++) if (ref[i].live && ref[i].lo == lo && ref[i].hi == lo + size) { ref[i].live = false; break; }
}
static const Ref *ref_at(uint64_t addr) {
    int top = -1;
    for (int i = 0; i < nref; i++) if (ref[i].lo <= addr) top = i;
    const Ref *best = NULL;
    for (int i = top; i >= 0 && addr - ref[i].lo < ref_span; i--) {
        if (addr >= ref[i].hi) continue;
        if (!best || (ref[i].live && (!best->live || ref[i].id > best->id))) best = &ref[i];
    }
    return best;
}
static uint64_t rng = 0x9e3779b97f4a7c15ull;
static uint64_t rnd(uint64_t n) { rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17; return rng % n; }
#define RBASE 0x100000000000ull   // (no other case's pools up here)
static bool same(uint64_t a) {
    GfxhostRegion r;
    bool got = gfxhost__region_at(a, &r);
    const Ref *e = ref_at(a);
    if (got != (e != NULL)) return false;
    return !got || (r.lo == e->lo && r.hi == e->hi && r.flags == e->flags && r.live == e->live);
}
static void t_leaf_index_matches_old_lookup(void) {
    struct { uint64_t lo, size; } made[700];
    int nmade = 0, bad = 0;
    for (int step = 0; step < 700; step++) {
        uint64_t lo, size;
        int kind = (int)rnd(10);
        if (kind < 2 && nmade) {   // (a pool over the same storage as an earlier one, or inside it)
            int j = (int)rnd((uint64_t)nmade);
            lo = made[j].lo, size = made[j].size;
            if (kind == 1 && size >= 0x2000) {   // (inside it)
                uint64_t pages = size / 0x1000, off = rnd(pages);
                lo += off * 0x1000, size = (1 + rnd(pages - off)) * 0x1000;
            }
        } else if (kind < 3) lo = RBASE + rnd(64) * (16ull << 20), size = (1 + rnd(32)) * (1ull << 20);   // (big ones)
        else lo = RBASE + rnd(1u << 18) * 0x1000, size = (1 + rnd(64)) * 0x1000;
        uint32_t flags = (uint32_t)(step & 0xff) | 0x100;   // (each pool its own flags: tells them apart)
        gfxhost__region_add(lo, size, flags), ref_add(lo, size, flags);
        made[nmade++] = (typeof(made[0])){lo, size};
        if (rnd(4) == 0) {   // (retire one made before)
            int j = (int)rnd((uint64_t)nmade);
            gfxhost__region_retire(made[j].lo, made[j].size), ref_retire(made[j].lo, made[j].size);
        }
        if (step % 50 == 49 || step < 8)
            for (int q = 0; q < 4000; q++) {
                uint64_t a = RBASE + rnd(1ull << 30);
                if (q % 4 == 0 && nmade) { int j = (int)rnd((uint64_t)nmade); a = made[j].lo + (q & 8 ? made[j].size - 1 : 0) + (q & 16 ? made[j].size : 0); }
                if (!same(a)) bad++;
            }
    }
    CHECK(bad == 0);
    if (bad) fprintf(stderr, "  %d lookups differ from the old walk\n", bad);
}

// ---- uses through the per-thread cache: a use bit set once is not set again through the lock, but a table change
// (a nested pool made, a pool retired, a pool made again) is seen at once: the use goes to the region that answers now.
#define UBASE 0x200000000000ull
static uint32_t uses_at(uint64_t a) { GfxhostRegion r; return gfxhost__region_at(a, &r) ? r.uses : 0xffffffffu; }
static void t_use_cache_sees_table_changes(void) {
    gfxhost__region_add(UBASE, 64u << 20, 0x4);
    gfxhost__region_use(UBASE + 0x5000, RGN_USE_TEXTURE);
    gfxhost__region_use(UBASE + 0x5000, RGN_USE_TEXTURE);   // (a cache hit)
    CHECK(uses_at(UBASE + 0x5000) == RGN_USE_TEXTURE);
    gfxhost__region_use(UBASE + 0x9000, RGN_USE_VERTEX);    // (same leaf, a new bit: through the lock)
    CHECK(uses_at(UBASE) == (RGN_USE_TEXTURE | RGN_USE_VERTEX));
    gfxhost__region_add(UBASE + 0x4000, 0x4000, 0x2);       // (nested over the cached address)
    gfxhost__region_use(UBASE + 0x5000, RGN_USE_UNIFORM);
    CHECK(uses_at(UBASE + 0x5000) == RGN_USE_UNIFORM);      // (the nested one, not the cached outer one)
    CHECK(uses_at(UBASE) == (RGN_USE_TEXTURE | RGN_USE_VERTEX));
    gfxhost__region_use(UBASE + 0x5000, RGN_USE_TEXTURE);
    CHECK(uses_at(UBASE + 0x5000) == (RGN_USE_UNIFORM | RGN_USE_TEXTURE));
    gfxhost__region_retire(UBASE + 0x4000, 0x4000);         // (retired: the outer live one answers again)
    gfxhost__region_use(UBASE + 0x5000, RGN_USE_INDEX);
    CHECK(uses_at(UBASE + 0x5000) == (RGN_USE_TEXTURE | RGN_USE_VERTEX | RGN_USE_INDEX));
    gfxhost__region_add(UBASE + 0x4000, 0x4000, 0x2);       // (made again over the same storage: a fresh region)
    gfxhost__region_use(UBASE + 0x5000, RGN_USE_STORAGE);
    CHECK(uses_at(UBASE + 0x5000) == RGN_USE_STORAGE);
    // the five cached leaves of a thread that uses more pools than the cache holds: each still gets its bits
    for (int i = 0; i < 12; i++) gfxhost__region_add(UBASE + (128ull << 20) + (uint64_t)i * 0x10000, 0x10000, 0x4);
    for (int round = 0; round < 3; round++)
        for (int i = 0; i < 12; i++) gfxhost__region_use(UBASE + (128ull << 20) + (uint64_t)i * 0x10000 + 8, 1u << (round + (i & 3)));
    bool ok = true;
    for (int i = 0; i < 12; i++) ok &= uses_at(UBASE + (128ull << 20) + (uint64_t)i * 0x10000) == (7u << (i & 3));
    CHECK(ok);
    CHECK(!gfxhost__region_at(UBASE + (128ull << 20) + 12 * 0x10000, NULL));   // (just past the last: none)
}

// ---- threads: four threads set bits through their caches while another makes and retires pools; every bit a thread
// set is on its region at the end.
#define TBASE 0x300000000000ull
static void *use_thread(void *arg) {
    int t = (int)(intptr_t)arg;
    for (int n = 0; n < 200000; n++) gfxhost__region_use(TBASE + (uint64_t)(n % 16) * 0x100000 + 64, 1u << ((t + n / 16) % RGN_USES));
    return NULL;
}
static void t_use_cache_threads(void) {
    for (int i = 0; i < 16; i++) gfxhost__region_add(TBASE + (uint64_t)i * 0x100000, 0x100000, 0x4);
    pthread_t th[4];
    for (int t = 0; t < 4; t++) pthread_create(&th[t], NULL, use_thread, (void *)(intptr_t)t);
    for (int n = 0; n < 2000; n++) {   // (other pools come and go: every change invalidates the caches)
        gfxhost__region_add(TBASE + (64ull << 20) + (uint64_t)(n % 32) * 0x1000, 0x1000, 0x2);
        gfxhost__region_retire(TBASE + (64ull << 20) + (uint64_t)(n % 32) * 0x1000, 0x1000);
    }
    for (int t = 0; t < 4; t++) pthread_join(th[t], NULL);
    bool ok = true;
    for (int i = 0; i < 16; i++) ok &= uses_at(TBASE + (uint64_t)i * 0x100000) == (1u << RGN_USES) - 1;
    CHECK(ok);
}

static const th_case cases[] = {
    TH_CASE(t_nested_pools_found, "upload stage 1 (nested pools 'outside every memory pool')"),
    TH_CASE(t_retired_big_pool_after_nested, ""),
    TH_CASE(t_leaf_index_matches_old_lookup, "cache-audit-20261125 fix 3: one binary search, same answers"),
    TH_CASE(t_use_cache_sees_table_changes, "cache-audit-20261125 fix 3: per-thread use cache"),
    TH_CASE(t_use_cache_threads, ""),
};
TH_MAIN(cases)
