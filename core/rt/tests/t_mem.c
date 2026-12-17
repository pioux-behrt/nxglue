// The guest memory map. SPDX-License-Identifier: MIT
#include "tk.h"

typedef struct { uint64_t addr, size; uint32_t type, perm; } Q;
static Q query(uint64_t addr) {
    uint64_t info[5];
    CHECK_EQ(svc(0x06, (uint64_t)(uintptr_t)info, 0, addr, 0), 0);
    return (Q){info[0], info[1], (uint32_t)info[2], (uint32_t)info[3]};
}

static void t_heap(void) {
    tk_boot(0);
    CHECK_EQ(svc(0x01, 0, 0x400000, 0, 0), 0);
    CHECK_EQ(tk_x[1], W->layout.heap_base);
    CHECK_EQ(nxrt_heap_size(), 0x400000);
    Q q = query(W->layout.heap_base + 0x1000);
    CHECK(q.addr == W->layout.heap_base && q.size == 0x400000 && q.type == 5 && q.perm == 3);
    CHECK_EQ(svc(0x01, 0, 0x800000, 0, 0), 0);   // grows in place: still one region
    CHECK_EQ(tk_stats().regions, 1);
    CHECK_EQ(query(W->layout.heap_base).size, 0x800000);
    CHECK_EQ(svc(0x01, 0, W->layout.heap_max + 0x200000, 0, 0), NXRT_R_OUT_OF_RESOURCE);
    CHECK_EQ(nxrt_heap_size(), 0x800000);
    CHECK_EQ(svc(0x01, 0, 0, 0, 0), 0);
    CHECK_EQ(tk_stats().regions, 0);
    CHECK_EQ(svc(0x29, 0, 7, 0, 0), 0);          // GetInfo TotalMemoryUsed follows the heap
    CHECK_EQ(tk_x[1], 0x4000000);
}

// MapMemory / UnmapMemory: by copy (the source is inaccessible while mapped).
static void t_alias(void) {
    tk_boot(0);
    uint64_t src = G(SCRATCH), dst = W->layout.alias_base + 0x10000;
    memset(nxrt_g2h(src), 0xA5, 0x3000);
    CHECK_EQ(svc(0x04, dst, src, 0x3000, 0), 0);
    CHECK_EQ(((uint8_t *)nxrt_g2h(dst))[0x2FFF], 0xA5);
    Q q = query(dst + 0x100);
    CHECK(q.addr == dst && q.size == 0x3000 && q.type == 0xB && q.perm == 3);
    memset(nxrt_g2h(dst), 0x5A, 0x3000);
    memset(nxrt_g2h(src), 0, 0x3000);
    CHECK_EQ(svc(0x05, dst, src, 0x3000, 0), 0);
    CHECK_EQ(((uint8_t *)nxrt_g2h(src))[0x1234], 0x5A);
    CHECK_EQ(tk_stats().regions, 0);
}

// MapPhysicalMemory: page by page; mapped pages keep their contents, new pages are zero, neighbours join.
static void t_physical(void) {
    tk_boot(0);
    uint64_t a = W->layout.alias_base + 0x100000;
    uint8_t *p = nxrt_g2h(a);
    memset(p, 0xEE, 0x10000);                         // stale bytes: a new mapping must clear them
    CHECK_EQ(svc(0x2C, a, 0x1000, 0, 0), 0);          // the first page
    CHECK_EQ(p[0], 0); CHECK_EQ(p[0xFFF], 0); CHECK_EQ(p[0x1000], 0xEE);
    memcpy(p, "header", 6);                           // the SDK writes its headers into it
    CHECK_EQ(svc(0x2C, a, 0x8000, 0, 0), 0);          // ... then maps a larger range from the same start
    CHECK(!memcmp(p, "header", 6));                   // the overlap keeps its contents
    CHECK_EQ(p[0x1000], 0); CHECK_EQ(p[0x7FFF], 0); CHECK_EQ(p[0x8000], 0xEE);
    CHECK_EQ(tk_stats().regions, 1);                  // joined
    Q q = query(a + 0x4000);
    CHECK(q.addr == a && q.size == 0x8000 && q.type == 7 && q.perm == 3);
    // pages on both sides of a gap, then the gap
    CHECK_EQ(svc(0x2C, a + 0xA000, 0x1000, 0, 0), 0);
    CHECK_EQ(tk_stats().regions, 2);
    p[0xA000] = 7;
    CHECK_EQ(svc(0x2C, a + 0x6000, 0x6000, 0, 0), 0); // overlaps both, fills 0x8000-0xA000 and 0xB000-0xC000
    CHECK_EQ(p[0xA000], 7); CHECK_EQ(p[0x8000], 0); CHECK_EQ(p[0xB000], 0);
    CHECK_EQ(tk_stats().regions, 1);
    CHECK_EQ(query(a).size, 0xC000);
    // unmap from the middle: both sides stay
    CHECK_EQ(svc(0x2D, a + 0x4000, 0x2000, 0, 0), 0);
    CHECK_EQ(tk_stats().regions, 2);
    CHECK_EQ(query(a).size, 0x4000);
    q = query(a + 0x4000);
    CHECK(q.addr == a + 0x4000 && q.size == 0x2000 && q.type == 0);   // the hole
    q = query(a + 0x6000);
    CHECK(q.addr == a + 0x6000 && q.size == 0x6000 && q.type == 7);
    CHECK_EQ(svc(0x2D, a, 0xC000, 0, 0), 0);
    CHECK_EQ(tk_stats().regions, 0);
    // 300 single pages in a row are one region (the old list ran out at 1024 separate ones)
    for (int i = 0; i < 300; i++) CHECK_EQ(svc(0x2C, a + 0x1000ull * (unsigned)i, 0x1000, 0, 0), 0);
    CHECK_EQ(tk_stats().regions, 1);
}

// QueryMemory walk from the bottom of the window against a golden list.
static void t_query_walk(void) {
    tk_boot(0);
    uint64_t lo = W->layout.guest_lo, al = W->layout.alias_base, hb = W->layout.heap_base;
    CHECK_EQ(svc(0x01, 0, 0x200000, 0, 0), 0);
    CHECK_EQ(svc(0x2C, al, 0x2000, 0, 0), 0);
    uint32_t sh;
    NxrtShmem *s = nxrt_shmem_create(0x1000, NULL, NULL, &sh);
    CHECK_EQ(svc(0x13, sh, al + 0x10000, 0x1000, 3), 0);
    CHECK_EQ(svc(0x04, al + 0x20000, G(SCRATCH), 0x4000, 0), 0);
    const Q want[] = {
        {0, al, 0, 0},
        {al, 0x2000, 7, 3},
        {al + 0x2000, 0xE000, 0, 0},
        {al + 0x10000, 0x1000, 6, 3},
        {al + 0x11000, 0xF000, 0, 0},
        {al + 0x20000, 0x4000, 0xB, 3},
        {al + 0x24000, hb - al - 0x24000, 0, 0},
        {hb, 0x200000, 5, 3},
        {hb + 0x200000, (1ull << 48) - hb - 0x200000, 0, 0},
    };
    uint64_t at = 0;
    for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++) {
        Q q = query(i ? at : lo);   // (the first query is inside the leading gap)
        CHECKF(q.addr == want[i].addr && q.size == want[i].size && q.type == want[i].type && q.perm == want[i].perm,
               "region %u: %llx +%llx type %x perm %x", i, (unsigned long long)q.addr, (unsigned long long)q.size, q.type, q.perm);
        at = q.addr + q.size;
    }
    CHECK_EQ(svc(0x14, sh, al + 0x10000, 0x1000, 0), 0);   // UnmapSharedMemory
    CHECK_EQ(query(al + 0x10000).type, 0);
    uint64_t da[8], ds[8];
    CHECK_EQ(nxrt_data_regions(da, ds, 8), 2);            // physical + heap (not the alias map)
    CHECK(da[0] == al && da[1] == hb);
    nxrt_shmem_release(s);
}

// SetMemoryPermission: always OK; recorded for a whole region, counted and left alone for a part of one.
static void t_permission(void) {
    tk_boot(0);
    uint64_t al = W->layout.alias_base;
    CHECK_EQ(svc(0x2C, al, 0x4000, 0, 0), 0);
    CHECK_EQ(svc(0x02, al, 0x4000, 1, 0), 0);
    CHECK_EQ(query(al).perm, 1);
    CHECK_EQ(svc(0x02, al + 0x1000, 0x1000, 3, 0), 0);
    Q q = query(al + 0x1000);
    CHECK(q.addr == al && q.size == 0x4000 && q.perm == 1);   // not split
    CHECK_EQ(tk_stats().perm_ignored, 1);
    CHECK_EQ(svc(0x03, al, 0x4000, 0, 0), 0);                 // SetMemoryAttribute
    ((uint8_t *)nxrt_g2h(al))[0] = 1;                         // host protections never change
}

static void t_hle_heap(void) {
    tk_boot(0);
    uint8_t *a = nxrt_hle_alloc(24), *b = nxrt_hle_alloc(1);
    CHECK_EQ((uint64_t)(uintptr_t)a, W->layout.hle_heap);
    CHECK_EQ(b - a, 32);
    CHECK_EQ(a[0] | a[23] | b[0], 0);
    CHECK_EQ(tk_stats().hle_heap_bytes, 48);
    nxrt_reset();
    CHECK_EQ(tk_stats().hle_heap_bytes, 0);
    CHECK_EQ(tk_stats().regions, 0);
}

static const th_case cases[] = {
    TH_CASE(t_heap, "CONTRACTS 6"),
    TH_CASE(t_alias, "CONTRACTS 6"),
    TH_CASE(t_physical, "CONTRACTS 6 physical map"),
    TH_CASE(t_query_walk, "CONTRACTS 6 QueryMemory"),
    TH_CASE(t_permission, "CONTRACTS 6 permissions"),
    TH_CASE(t_hle_heap, "CONTRACTS 6 HLE heap"),
};
TH_MAIN(cases)
