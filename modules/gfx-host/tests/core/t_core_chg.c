// tests/core/t_core_chg.c: the upload change oracle's page table (src/nvn/vulkan/chg.h): a mark makes its pages
// dirty for every consumer that looked before it and clean for one that looks after; a stamp never lowers a page's
// generation; GPU-written pages answer unknown; a first look counts never-stamped pages as written; ranges are clipped
// to the table; marks from other threads while a consumer looks and records are never lost (the consumer records the
// generation of its own look). No GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "vulkan/chg.h"
#include <pthread.h>
#include <stdlib.h>

#define NP 64
static ChgTab mk(void) {
    ChgTab t = {0};
    t.gen = calloc(NP, sizeof *t.gen);
    t.gpu = calloc(NP, 1);
    t.npages = NP;
    t.cur = 1;
    return t;
}

static void t_mark_then_span(void) {
    ChgTab t = mk();
    uint32_t seen = chg_next(&t);  // (a consumer's look)
    CHECK(chg_span(&t, 0, NP * CHG_PAGE, seen, true) == CHG_CLEAN);
    uint32_t g = chg_mark(&t, 5 * CHG_PAGE + 100, 10);  // (inside page 5 only)
    CHECK(g > seen);
    CHECK(chg_span(&t, 5 * CHG_PAGE, CHG_PAGE, seen, true) == CHG_DIRTY);
    CHECK(chg_span(&t, 4 * CHG_PAGE, CHG_PAGE, seen, true) == CHG_CLEAN);
    CHECK(chg_span(&t, 6 * CHG_PAGE, CHG_PAGE, seen, true) == CHG_CLEAN);
    CHECK(chg_span(&t, 5 * CHG_PAGE, CHG_PAGE, g, true) == CHG_CLEAN);  // (a look after the mark)
    CHECK(t.marks == 1 && t.mark_pages == 1);
    chg_mark(&t, 7 * CHG_PAGE - 1, 2);  // (straddles pages 6 and 7)
    CHECK(t.mark_pages == 3);
    CHECK(chg_span(&t, 6 * CHG_PAGE, CHG_PAGE, g, true) == CHG_DIRTY && chg_span(&t, 7 * CHG_PAGE, 1, g, true) == CHG_DIRTY);
}

static void t_stamp_keeps_newest(void) {
    ChgTab t = mk();
    chg_stamp(&t, 3, 10);
    chg_stamp(&t, 3, 7);  // (an older look's stamp landing late)
    CHECK(chg_gen(&t, 3) == 10);
    chg_stamp(&t, 3, 12);
    CHECK(chg_gen(&t, 3) == 12);
}

static void t_gpu_pages_unknown(void) {
    ChgTab t = mk();
    t.gpu[9] = 1;
    CHECK(chg_span(&t, 8 * CHG_PAGE, 3 * CHG_PAGE, 0, true) == CHG_UNKNOWN);
    CHECK(chg_span(&t, 8 * CHG_PAGE, 3 * CHG_PAGE, 0, false) == CHG_CLEAN);  // (the storage write watch: CPU only)
}

static void t_first_look_and_no_table(void) {
    ChgTab t = mk();
    chg_stamp(&t, 2, 50);
    t.cur = 60;
    uint32_t g = chg_next(&t);
    chg_first_look(&t, 0, 4 * CHG_PAGE, g);
    CHECK(chg_gen(&t, 0) == g && chg_gen(&t, 1) == g && chg_gen(&t, 3) == g && chg_gen(&t, 2) == 50);  // (stamped one kept)
    CHECK(chg_span(&t, 0, 4 * CHG_PAGE, g - 1, true) == CHG_DIRTY && chg_span(&t, 0, 4 * CHG_PAGE, g, true) == CHG_CLEAN);
    ChgTab none = {0};
    CHECK(chg_mark(&none, 0, 100) == 0);
    CHECK(chg_span(&none, 0, 100, 0, true) == CHG_UNKNOWN);
}

static void t_clip(void) {
    ChgTab t = mk();
    chg_mark(&t, (NP - 1) * CHG_PAGE, 8 * CHG_PAGE);  // (runs past the end)
    CHECK(t.mark_pages == 1 && chg_gen(&t, NP - 1) > 0);
    chg_mark(&t, (NP + 5) * CHG_PAGE, CHG_PAGE);  // (wholly outside)
    CHECK(t.mark_pages == 1);
    CHECK(chg_span(&t, (NP + 5) * CHG_PAGE, CHG_PAGE, 0, true) == CHG_CLEAN);  // (no page in range)
    CHECK(chg_span(&t, 0, 0, 0, true) == CHG_UNKNOWN);
}

// A consumer's loop as exec.c runs it: look (g = chg_next, stamp what the tracking reported), copy the pages newer than
// its record, record g. Marks from another thread at any point must make the next look copy the page again.
static ChgTab tc;
static volatile int stop;
static uint64_t marked_after[NP];  // per page: the latest generation a marker handed out (written by the marker)
static void *marker(void *arg) {
    (void)arg;
    unsigned s = 1;
    while (!stop) {
        s = s * 1103515245u + 12345u;
        uint64_t p = (s >> 8) % NP;
        uint32_t g = chg_mark(&tc, p * CHG_PAGE, 8);
        __atomic_store_n(&marked_after[p], g, __ATOMIC_RELEASE);
    }
    return NULL;
}
static void t_concurrent_marks_not_lost(void) {
    tc = mk();
    uint32_t rec = 0;  // (one consumer over the whole table)
    pthread_t th;
    CHECK(pthread_create(&th, NULL, marker, NULL) == 0);
    for (int round = 0; round < 200000; round++) {
        uint32_t g = chg_next(&tc);
        chg_stamp(&tc, (uint64_t)round % NP, g);  // (the tracking reports one page: its stamp races the marks)
        rec = g;  // (the record is the look's own generation)
        if (round % 1000 == 999) {  // check: every mark handed out before this look is newer than an older record
            for (uint64_t p = 0; p < NP; p++) {
                uint32_t m = (uint32_t)__atomic_load_n(&marked_after[p], __ATOMIC_ACQUIRE);
                CHECK(chg_gen(&tc, p) >= m);  // (never lowered below a mark)
            }
        }
    }
    stop = 1;
    pthread_join(th, NULL);
    // a mark after the last record is seen by the next look
    uint32_t g = chg_mark(&tc, 0, 1);
    CHECK(g > rec && chg_span(&tc, 0, 1, rec, true) == CHG_DIRTY);
}

static void t_win_range(void) {  // (chg_win_range: the second table over a tracked region outside the heap)
    const uint64_t W = 0x100000, HL = W + 32 * CHG_PAGE, HH = HL + 16 * CHG_PAGE;  // (region 64 pages, heap pages 32..47 of it)
    uint64_t off = 99;
    CHECK(chg_win_range(W, NP, HL, HH, W + 5 * CHG_PAGE + 8, 100, &off) && off == 5 * CHG_PAGE + 8);  // (below the heap)
    CHECK(chg_win_range(W, NP, HL, HH, HH, CHG_PAGE, &off) && off == 48 * CHG_PAGE);  // (just above it)
    CHECK(chg_win_range(W, NP, HL, HH, W, NP * CHG_PAGE, &off) == false);  // (covers the heap)
    CHECK(chg_win_range(W, NP, HL, HH, HL - 1, 2, &off) == false);  // (straddles its start)
    CHECK(chg_win_range(W, NP, HL, HH, HH - 1, 2, &off) == false);  // (straddles its end)
    CHECK(chg_win_range(W, NP, HL, HH, HL + 4, 4, &off) == false);  // (inside: the heap table's)
    CHECK(chg_win_range(W, NP, HL, HH, W - 1, 2, &off) == false);  // (starts below the region)
    CHECK(chg_win_range(W, NP, HL, HH, W + NP * CHG_PAGE - 4, 8, &off) == false);  // (runs past its end)
    CHECK(chg_win_range(W, NP, HL, HH, UINT64_MAX - 4, 8, &off) == false);  // (wraps)
    CHECK(chg_win_range(W, 0, HL, HH, W, 1, &off) == false);  // (no table)
    CHECK(chg_win_range(W, NP, HL, HH, W + NP * CHG_PAGE - 8, 8, &off) && off == NP * CHG_PAGE - 8);  // (last bytes)
}

static void t_two_tables_one_counter(void) {  // (the outside table stamps with the heap table's generations)
    ChgTab heap = mk(), out = mk();
    out.cur = 0;  // (never used: no counter of its own)
    uint32_t rec_h = chg_next(&heap);  // (a consumer looks at a heap range)
    uint32_t g = chg_next(&heap);  // (a tracking query outside the heap reports page 3 written)
    chg_stamp(&out, 3, g);
    uint32_t rec_o = g;  // (the outside consumer records its own look)
    CHECK(chg_span(&out, 3 * CHG_PAGE, CHG_PAGE, rec_h, true) == CHG_DIRTY);  // (newer than an older record of either table)
    CHECK(chg_span(&out, 3 * CHG_PAGE, CHG_PAGE, rec_o, true) == CHG_CLEAN);
    uint32_t m = chg_mark(&heap, 0, 1);  // (a heap mark after: newer than the outside record)
    CHECK(m > rec_o && chg_span(&heap, 0, 1, rec_o, true) == CHG_DIRTY);
    uint32_t g2 = chg_next(&heap);  // (a second outside query: newer again)
    chg_stamp(&out, 3, g2);
    CHECK(g2 > m && chg_span(&out, 3 * CHG_PAGE, CHG_PAGE, m, true) == CHG_DIRTY);
    out.gpu[7] = 1;  // (a GPU write the library made outside the heap)
    CHECK(chg_span(&out, 7 * CHG_PAGE, 1, g2, true) == CHG_UNKNOWN);
    CHECK(out.cur == 0 && out.marks == 0);
}

static const th_case cases[] = {
    TH_CASE(t_mark_then_span, "upload spec §2.1 Stage 1"),
    TH_CASE(t_stamp_keeps_newest, ""),
    TH_CASE(t_gpu_pages_unknown, ""),
    TH_CASE(t_first_look_and_no_table, ""),
    TH_CASE(t_clip, ""),
    TH_CASE(t_concurrent_marks_not_lost, ""),
    TH_CASE(t_win_range, "wt-untracked 12-05"),
    TH_CASE(t_two_tables_one_counter, ""),
};
TH_MAIN(cases)
