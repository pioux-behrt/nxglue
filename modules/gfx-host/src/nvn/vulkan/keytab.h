// SPDX-License-Identifier: MIT
// keytab.h: a growable open-addressing table from a 64-bit key to a pointer, for the backend's object caches
// (programs, pipelines, compute programs, clear pipelines: exec.c). Those were fixed-size arrays: the compute table
// (256 entries, a linear scan) stopped caching once full, so every dispatch of a new program built it again and leaked
// it, and the program / pipeline probe loops never ended once every slot was taken. The same bug class was found
// and fixed in SavageWind Recomp (Revivedx/SavageWindRecomp 0a5f9fd, 94acc5b: 120 -> 70 fps after ~2 h); this is our
// own version of the idea.
//
// The table doubles before it is half full, so a probe always ends at an empty slot. It never grows past max_cap
// slots: past that kt_put refuses (KT_FULL) and the caller uses the object uncached. Key 0 marks an empty slot: a
// zero key is stored as 1. Not thread-safe (the callers own the render thread). Header-only, so the unit test
// (tests/core/t_core_keytab.c) builds it without the backend.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *name;   // for the logs ("program", "pipeline", ...)
    uint64_t *keys;
    void **vals;
    uint32_t cap;       // slots (a power of two; 0 before the first put)
    uint32_t n;         // entries
    uint32_t init_cap;  // the first allocation
    uint32_t max_cap;   // never more slots than this (a power of two)
    uint32_t peak;      // the most entries seen (kt_clear keeps it)
    uint32_t grows;     // doublings so far
    uint8_t full_told;  // (the caller logs KT_FULL once)
} KeyTab;

#define KEYTAB_INIT(nm, init, max) { .name = (nm), .init_cap = (init), .max_cap = (max) }

enum { KT_OK = 0, KT_GREW = 1, KT_FULL = -1 };

static inline uint64_t kt_key_(uint64_t k) { return k ? k : 1; }
static inline uint32_t kt_slot_(uint64_t k, uint32_t cap) {
    k ^= k >> 33; k *= 0xff51afd7ed558ccdull; k ^= k >> 33;  // (code addresses are aligned: mix the low bits)
    return (uint32_t)k & (cap - 1);
}

static inline void *kt_get(const KeyTab *t, uint64_t key) {
    if (!t->cap) return NULL;
    key = kt_key_(key);
    for (uint32_t s = kt_slot_(key, t->cap), p = 0; p < t->cap; p++, s = (s + 1) & (t->cap - 1)) {
        if (t->keys[s] == key) return t->vals[s];
        if (!t->keys[s]) return NULL;
    }
    return NULL;
}

static inline void kt_place_(uint64_t *keys, void **vals, uint32_t cap, uint64_t key, void *val) {
    uint32_t s = kt_slot_(key, cap);
    while (keys[s] && keys[s] != key) s = (s + 1) & (cap - 1);
    keys[s] = key, vals[s] = val;
}

// Doubles the table (or makes the first one). false: at max_cap already, or out of memory (the old table stays).
static inline int kt_grow_(KeyTab *t) {
    uint32_t nc = t->cap ? t->cap * 2 : (t->init_cap ? t->init_cap : 64);
    if (nc > t->max_cap || nc < t->cap) return 0;
    uint64_t *k = calloc(nc, sizeof *k);
    void **v = calloc(nc, sizeof *v);
    if (!k || !v) { free(k); free(v); return 0; }
    for (uint32_t i = 0; i < t->cap; i++)
        if (t->keys[i]) kt_place_(k, v, nc, t->keys[i], t->vals[i]);
    free(t->keys); free(t->vals);
    t->keys = k, t->vals = v;
    if (t->cap) t->grows++;
    t->cap = nc;
    return 1;
}

// Adds or replaces key. KT_GREW: added, and the table doubled first (the caller logs it); KT_FULL: not stored.
static inline int kt_put(KeyTab *t, uint64_t key, void *val) {
    key = kt_key_(key);
    int grew = 0;
    if (!t->cap || (t->n + 1) * 2 > t->cap) {  // (at most half full after this put)
        uint32_t before = t->cap;
        if (!kt_grow_(t) && (!t->cap || (t->n + 1) * 4 > t->cap * 3)) {  // (can't grow: fill to 3/4, then refuse)
            if (t->cap && kt_get(t, key)) { kt_place_(t->keys, t->vals, t->cap, key, val); return KT_OK; }
            return KT_FULL;
        }
        grew = before && t->cap != before;
    }
    uint32_t s = kt_slot_(key, t->cap);
    while (t->keys[s] && t->keys[s] != key) s = (s + 1) & (t->cap - 1);
    if (!t->keys[s]) { t->n++; if (t->n > t->peak) t->peak = t->n; }
    t->keys[s] = key, t->vals[s] = val;
    return grew ? KT_GREW : KT_OK;
}

// Forgets every entry; keeps the slots (an in-place reboot fills the table again).
static inline void kt_clear(KeyTab *t) {
    if (t->cap) { memset(t->keys, 0, (size_t)t->cap * sizeof *t->keys); memset(t->vals, 0, (size_t)t->cap * sizeof *t->vals); }
    t->n = 0, t->full_told = 0;
}

static inline void kt_free(KeyTab *t) {
    free(t->keys); free(t->vals);
    t->keys = NULL, t->vals = NULL, t->cap = t->n = 0;
}
