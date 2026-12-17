// tests/core/t_core_keytab.c: the backend's growable object caches (src/nvn/vulkan/keytab.h) filled well past the
// fixed sizes they replace (compute programs 256, programs 4096, pipelines 8192, clear pipelines 256): every entry
// is still found, the table doubles before it is half full (a probe always ends), a capped table refuses instead of
// looping, and a clear keeps the slots. No GPU.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include "vulkan/keytab.h"

static void *val(uint64_t i) { return (void *)(uintptr_t)(i * 16 + 8); }

// the longest probe from a key's home slot to its entry (or the empty slot that ends a miss)
static uint32_t probe_len(const KeyTab *t, uint64_t key) {
    key = kt_key_(key);
    uint32_t s = kt_slot_(key, t->cap), p = 0;
    while (t->keys[s] && t->keys[s] != key) s = (s + 1) & (t->cap - 1), p++;
    return p;
}

static void fill_past(uint32_t old_size, uint64_t stride) {
    KeyTab t = KEYTAB_INIT("test", old_size, 1u << 22);
    uint32_t n = old_size * 5 + 3, grew = 0;
    for (uint64_t i = 1; i <= n; i++) {
        int rc = kt_put(&t, 0x7100000000ull + i * stride, val(i));
        CHECK(rc != KT_FULL);
        grew += rc == KT_GREW;
        CHECK(t.n * 2 <= t.cap);
    }
    CHECK(t.n == n && t.peak == n && grew >= 3 && t.grows == grew);
    uint32_t worst = 0;
    for (uint64_t i = 1; i <= n; i++) {
        CHECK(kt_get(&t, 0x7100000000ull + i * stride) == val(i));
        uint32_t p = probe_len(&t, 0x7100000000ull + i * stride);
        if (p > worst) worst = p;
    }
    CHECK(worst < 64);  // (code addresses step by 0x100: the slot hash mixes them)
    CHECK(!kt_get(&t, 0x7100000000ull + (n + 1) * stride) && !kt_get(&t, 0x42));
    kt_free(&t);
}

static void t_compute_past_256(void) { fill_past(256, 0x100); }
static void t_programs_past_4096(void) { fill_past(4096, 0x9E3779B97F4A7C15ull); }
static void t_pipelines_past_8192(void) { fill_past(8192, 0xBF58476D1CE4E5B9ull); }

static void t_replace_keeps_count(void) {
    KeyTab t = KEYTAB_INIT("test", 16, 1u << 10);
    for (uint64_t i = 1; i <= 100; i++) CHECK(kt_put(&t, i, val(i)) != KT_FULL);
    for (uint64_t i = 1; i <= 100; i++) CHECK(kt_put(&t, i, val(i + 1000)) == KT_OK);
    CHECK(t.n == 100);
    for (uint64_t i = 1; i <= 100; i++) CHECK(kt_get(&t, i) == val(i + 1000));
    kt_free(&t);
}

static void t_zero_key(void) {
    KeyTab t = KEYTAB_INIT("test", 16, 1u << 10);
    CHECK(!kt_get(&t, 0));  // (no table yet)
    CHECK(kt_put(&t, 0, val(7)) == KT_OK);
    CHECK(kt_get(&t, 0) == val(7) && t.n == 1);
    kt_free(&t);
}

// at the cap: fills to 3/4, then refuses new keys (no endless probe); known keys still found and replaced
static void t_cap_refuses(void) {
    KeyTab t = KEYTAB_INIT("test", 64, 256);
    uint32_t stored = 0, full = 0;
    for (uint64_t i = 1; i <= 1000; i++) {
        int rc = kt_put(&t, i * 0x100, val(i));
        if (rc == KT_FULL) full++; else stored++;
    }
    CHECK(t.cap == 256 && stored == 192 && full == 1000 - 192 && t.n == 192);
    uint32_t found = 0;
    for (uint64_t i = 1; i <= 1000; i++) found += kt_get(&t, i * 0x100) == val(i);
    CHECK(found == 192);
    CHECK(!kt_get(&t, 0x5555));  // (a miss ends at an empty slot)
    CHECK(kt_put(&t, 1 * 0x100, val(99)) == KT_OK && kt_get(&t, 0x100) == val(99) && t.n == 192);
    kt_free(&t);
}

static void t_clear_keeps_slots(void) {
    KeyTab t = KEYTAB_INIT("test", 256, 1u << 20);
    for (uint64_t i = 1; i <= 5000; i++) kt_put(&t, i, val(i));
    uint32_t cap = t.cap;
    kt_clear(&t);
    CHECK(t.n == 0 && t.cap == cap && t.peak == 5000);
    for (uint64_t i = 1; i <= 5000; i++) CHECK(!kt_get(&t, i));
    for (uint64_t i = 1; i <= 5000; i++) CHECK(kt_put(&t, i, val(i)) == KT_OK);  // (no growth the second time)
    CHECK(t.cap == cap && kt_get(&t, 4321) == val(4321));
    kt_free(&t);
}

static const th_case cases[] = {
    TH_CASE(t_compute_past_256, ""),
    TH_CASE(t_programs_past_4096, ""),
    TH_CASE(t_pipelines_past_8192, ""),
    TH_CASE(t_replace_keeps_count, ""),
    TH_CASE(t_zero_key, ""),
    TH_CASE(t_cap_refuses, ""),
    TH_CASE(t_clear_keeps_slots, ""),
};
TH_MAIN(cases)
