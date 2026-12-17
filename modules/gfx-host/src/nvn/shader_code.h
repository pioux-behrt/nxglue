// SPDX-License-Identifier: MIT
// shader_code.h: the file format of the player's shader code store, cache/shader_code.bin (shader_seen.c).
//
// The seen list (cache/shader_seen.txt) holds hashes and pipeline state only, so its replay (NXGLUE_DEBUG_TEST=shader_prep=2)
// needs each record's shader code from somewhere. The game files' index (shader_prep.c) finds it only for the archive
// kinds it can read, and a game whose shaders sit in another container finds nothing (every record "not found"). The
// store keeps the code of every stage this player's game built, as the game gave it, so the replay finds every record
// on any port with no reader for its game's archives. It is the player's own cache, made on their machine from their
// game, like the SPIR-V cache: never shipped, never committed.
//
// The file: an 8-byte magic, then records. A record: the stage's code hash (shader_code_hash over len bytes, the same
// hash the seen list's vs= / fs= / cs= hold), const_offset and const_size as NVN gave them, len = const_offset +
// const_size, a reserved word (0), then the len bytes (the code with its NVN headers and its constants). All words
// little-endian. A reader checks each record's hash against its bytes and stops at the first that does not match
// (a crash mid-write leaves a torn tail: the good part is kept, the rest is cut off on the next write).
// Header-only: tests/core/t_core_codestore.c builds it alone.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SCODE_MAGIC "NXSCODE1"
#define SCODE_MAGIC_LEN 8u
#define SCODE_HDR 24u                  // hash 8, const_offset 4, const_size 4, len 4, reserved 4
#define SCODE_MAX_LEN (1u << 20)       // one stage's code + constants at most (NVN: 64 KB of code, 64 KB of constants)

typedef struct { uint64_t hash; uint32_t const_offset, const_size, len; size_t off; } ScodeEnt;  // off: its bytes
typedef struct { ScodeEnt *e; size_t n, cap; } ScodeIdx;                                         // sorted by hash

static inline size_t scode_rec_size(uint32_t len) { return SCODE_HDR + len; }

// out: scode_rec_size(len) bytes
static inline void scode_rec_write(uint8_t *out, uint64_t hash, uint32_t const_offset, uint32_t const_size,
                                   const uint8_t *code) {
    uint32_t len = const_offset + const_size, zero = 0;
    memcpy(out, &hash, 8), memcpy(out + 8, &const_offset, 4), memcpy(out + 12, &const_size, 4);
    memcpy(out + 16, &len, 4), memcpy(out + 20, &zero, 4);
    memcpy(out + SCODE_HDR, code, len);
}

static int scode_ent_cmp(const void *a, const void *b) {
    uint64_t x = ((const ScodeEnt *)a)->hash, y = ((const ScodeEnt *)b)->hash;
    return x < y ? -1 : x > y;
}

// Reads buf[0, n): fills idx (sorted by hash; a hash written twice: the first) and returns the length of the good
// part: the magic and the records up to the first torn or wrong one (0: no magic, nothing usable). hash: the code hash
// (shader_code_hash). A file shorter than the magic, or empty, gives 0 and an empty idx.
static inline size_t scode_parse(const uint8_t *buf, size_t n, uint64_t (*hash)(const uint8_t *, size_t), ScodeIdx *idx) {
    idx->n = 0;
    if (n < SCODE_MAGIC_LEN || memcmp(buf, SCODE_MAGIC, SCODE_MAGIC_LEN)) return 0;
    size_t o = SCODE_MAGIC_LEN;
    while (o + SCODE_HDR <= n) {
        ScodeEnt e;
        uint32_t rsv;
        memcpy(&e.hash, buf + o, 8), memcpy(&e.const_offset, buf + o + 8, 4), memcpy(&e.const_size, buf + o + 12, 4);
        memcpy(&e.len, buf + o + 16, 4), memcpy(&rsv, buf + o + 20, 4);
        if (!e.hash || !e.const_offset || e.len != e.const_offset + e.const_size || e.len < e.const_offset ||
            e.len > SCODE_MAX_LEN || rsv || o + SCODE_HDR + e.len > n)
            break;
        e.off = o + SCODE_HDR;
        if (hash(buf + e.off, e.len) != e.hash) break;
        if (idx->n == idx->cap) {
            size_t c = idx->cap ? idx->cap * 2 : 256;
            ScodeEnt *t = (ScodeEnt *)realloc(idx->e, c * sizeof *t);
            if (!t) break;
            idx->e = t, idx->cap = c;
        }
        idx->e[idx->n++] = e;
        o += SCODE_HDR + e.len;
    }
    if (idx->n) {   // sorted; of a hash written twice (two processes at once) the first stays
        qsort(idx->e, idx->n, sizeof *idx->e, scode_ent_cmp);
        size_t w = 0;
        for (size_t i = 0; i < idx->n; i++) {
            if (w && idx->e[w - 1].hash == idx->e[i].hash) {
                if (idx->e[i].off < idx->e[w - 1].off) idx->e[w - 1] = idx->e[i];
                continue;
            }
            idx->e[w++] = idx->e[i];
        }
        idx->n = w;
    }
    return o;
}

static inline const ScodeEnt *scode_find(const ScodeIdx *idx, uint64_t hash) {
    size_t lo = 0, hi = idx->n;
    while (lo < hi) {
        size_t m = lo + (hi - lo) / 2;
        if (idx->e[m].hash == hash) return &idx->e[m];
        if (idx->e[m].hash < hash) lo = m + 1;
        else hi = m;
    }
    return NULL;
}
