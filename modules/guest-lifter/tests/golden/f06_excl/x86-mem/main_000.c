#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    c->x[2] = (uint64_t)(ldx32(c, c->x[0]));
    c->x[2] = (uint32_t)((uint32_t)c->x[2] + (uint32_t)c->x[1]);
    { uint32_t st = stx32(c, c->x[0], c->x[2]); c->x[3] = (uint32_t)(st); }
    if ((uint32_t)c->x[3] != 0) { goto L_7000000010; }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    c->x[0] = (uint32_t)(0u | (uint32_t)c->x[2]);
    return;
}
void f_700000002c(Cpu *c) {
    FN_ENTER(0x700000002cull);
L_700000002c:;
    c->x[2] = (uint64_t)(ldx64(c, c->x[0]));
    { uint32_t st = stx64(c, c->x[0], c->x[1]); c->x[3] = (uint32_t)(st); }
    c->excl_addr = ~0ull;
    c->x[4] = (uint64_t)(lda64(c->x[0]));
    stl64(c->x[0], c->x[1]);
    return;
}
void f_7000000044(Cpu *c) {
    FN_ENTER(0x7000000044ull);
L_7000000044:;
    { __uint128_t pv = ldx128(c, c->x[0]); c->x[2] = (uint64_t)((uint64_t)pv); c->x[3] = (uint64_t)((uint64_t)(pv >> 64)); }
    { uint32_t st = stx128(c, c->x[0], (((__uint128_t)c->x[3] << 64) | c->x[2])); c->x[4] = (uint32_t)(st); }
    c->x[1] = (uint64_t)(cas64(c->x[0], c->x[1], c->x[2]));
    { uint64_t pv = ldx64(c, c->x[0]); c->x[2] = (uint32_t)(pv); c->x[3] = (uint32_t)(pv >> 32); }
    { uint32_t st = stx64(c, c->x[0], (((uint64_t)(uint32_t)c->x[3] << 32) | (uint32_t)c->x[2])); c->x[4] = (uint32_t)(st); }
    { __uint128_t ov = cas128(c->x[0], (((__uint128_t)c->x[3] << 64) | c->x[2]), (((__uint128_t)c->x[5] << 64) | c->x[4])); c->x[2] = (uint64_t)((uint64_t)ov); c->x[3] = (uint64_t)((uint64_t)(ov >> 64)); }
    { uint64_t ov = cas64(c->x[0], (((uint64_t)(uint32_t)c->x[7] << 32) | (uint32_t)c->x[6]), (((uint64_t)(uint32_t)c->x[9] << 32) | (uint32_t)c->x[8])); c->x[6] = (uint32_t)(ov); c->x[7] = (uint32_t)(ov >> 32); }
    c->x[1] = (uint32_t)(cas32(c->x[0], c->x[1], c->x[2]));
    c->x[1] = (uint32_t)(cas8(c->x[0], c->x[1], c->x[2]));
    return;
}
