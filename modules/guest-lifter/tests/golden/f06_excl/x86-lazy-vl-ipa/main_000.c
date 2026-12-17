#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER_L(0x7000000010ull);
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000010:;
    x2 = (uint64_t)(ldx32(c, x0));
    x2 = (uint32_t)((uint32_t)x2 + (uint32_t)x1);
    { uint32_t st = stx32(c, x0, x2); x3 = (uint32_t)(st); }
    if ((uint32_t)x3 != 0) { { __asm__ volatile("" ::: "memory"); goto L_7000000010; } }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    x0 = (uint32_t)(0u | (uint32_t)x2);
    c->x[0] = x0; c->x[2] = x2; c->x[3] = x3; return;
}
void f_700000002c(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_700000002c:;
    x2 = (uint64_t)(ldx64(c, x0));
    { uint32_t st = stx64(c, x0, x1); x3 = (uint32_t)(st); }
    c->excl_addr = ~0ull;
    x4 = (uint64_t)(lda64(x0));
    stl64(x0, x1);
    c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; return;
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
