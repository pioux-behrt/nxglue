// SPDX-License-Identifier: MIT
// shader_code.h: the player's shader code store (cache/shader_code.bin): records round-trip, a torn or wrong tail is
// cut off at the last good record, a hash written twice keeps the first, lookups by hash
#include "shader_code.h"
#include <assert.h>
#include <stdio.h>

static uint64_t fnv(const uint8_t *p, size_t n) {   // (any code hash: the store only checks it matches)
    uint64_t h = 0xcbf29ce484222325ull;
    for (size_t i = 0; i < n; i++) h ^= p[i], h *= 0x100000001B3ull;
    return h;
}

static size_t put(uint8_t *buf, size_t o, const uint8_t *code, uint32_t co, uint32_t cs, uint64_t *h) {
    *h = fnv(code, co + cs);
    scode_rec_write(buf + o, *h, co, cs, code);
    return o + scode_rec_size(co + cs);
}

int main(void) {
    static uint8_t buf[1 << 16], a[300], b[120], c[64];
    for (size_t i = 0; i < sizeof a; i++) a[i] = (uint8_t)(i * 7 + 1);
    for (size_t i = 0; i < sizeof b; i++) b[i] = (uint8_t)(i * 13 + 5);
    for (size_t i = 0; i < sizeof c; i++) c[i] = (uint8_t)(i * 3 + 2);
    ScodeIdx idx = {0};
    // no magic, too short: nothing
    assert(scode_parse(buf, 0, fnv, &idx) == 0 && idx.n == 0);
    memcpy(buf, "NXSCODE0", 8);
    assert(scode_parse(buf, 8, fnv, &idx) == 0 && idx.n == 0);
    memcpy(buf, SCODE_MAGIC, SCODE_MAGIC_LEN);
    assert(scode_parse(buf, SCODE_MAGIC_LEN, fnv, &idx) == SCODE_MAGIC_LEN && idx.n == 0);
    // three records round-trip
    uint64_t ha, hb, hc, hd;
    size_t o = SCODE_MAGIC_LEN;
    o = put(buf, o, a, 256, 44, &ha);
    o = put(buf, o, b, 100, 20, &hb);
    o = put(buf, o, c, 64, 0, &hc);
    assert(scode_parse(buf, o, fnv, &idx) == o && idx.n == 3);
    const ScodeEnt *e = scode_find(&idx, hb);
    assert(e && e->const_offset == 100 && e->const_size == 20 && e->len == 120 && !memcmp(buf + e->off, b, 120));
    assert(scode_find(&idx, ha) && scode_find(&idx, hc) && !scode_find(&idx, ha ^ 1));
    // a torn tail (a crash mid-write): the good part, the torn record gone
    size_t full = o;
    o = put(buf, o, a, 200, 80, &hd);   // (280 bytes: not the first record's 300, so another hash)
    assert(scode_parse(buf, o - 7, fnv, &idx) == full && idx.n == 3 && !scode_find(&idx, hd));
    // a wrong byte in the last record: cut there
    assert(scode_parse(buf, o, fnv, &idx) == o && idx.n == 4);
    buf[o - 1] ^= 0x40;
    assert(scode_parse(buf, o, fnv, &idx) == full && idx.n == 3);
    buf[o - 1] ^= 0x40;
    // a wrong length field: cut there
    uint32_t bad = 1;
    memcpy(buf + full + 16, &bad, 4);
    assert(scode_parse(buf, o, fnv, &idx) == full);
    uint32_t len = 280;
    memcpy(buf + full + 16, &len, 4);
    // a hash written twice (two processes at once): one entry, the first's bytes
    o = put(buf, o, b, 100, 20, &hd);
    assert(hd == hb && scode_parse(buf, o, fnv, &idx) == o && idx.n == 4);
    e = scode_find(&idx, hb);
    assert(e && e->off == SCODE_MAGIC_LEN + scode_rec_size(300) + SCODE_HDR);
    free(idx.e);
    printf("t_core_codestore: ok\n");
    return 0;
}
