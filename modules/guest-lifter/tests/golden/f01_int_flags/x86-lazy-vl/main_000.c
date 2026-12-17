#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER_L(0x7000000010ull);
    uint64_t x0 = c->x[0], x1 = c->x[1];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000010:;
    x1 = (uint64_t)(0x0ull);
L_7000000014:;
    if ((uint32_t)x0 == 0) { goto L_7000000024; }
    x1 = (uint64_t)(x1 + (uint64_t)(uint32_t)x0);
    x0 = (uint32_t)((uint32_t)x0 - 0x1ull);
    { __asm__ volatile("" ::: "memory"); goto L_7000000014; }
L_7000000024:;
    x0 = (uint64_t)(0ull | x1);
    c->x[0] = x0; c->x[1] = x1; return;
}
void f_700000002c(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_700000002c:;
    x2 = (uint64_t)(l_adds64(&nzcv, x0, (uint64_t)(x1)));
    x3 = (uint32_t)((LCOND_CC(nzcv)) ? 0u : (uint32_t)(0u + 1));
    x4 = (uint32_t)(l_subs32(&nzcv, (uint32_t)x0, (uint32_t)((uint32_t)x1)));
    x0 = (uint64_t)((LCOND_GT(nzcv)) ? x2 : (uint64_t)(x4));
    x1 = (uint64_t)((LCOND_EQ(nzcv)) ? x0 : (uint64_t)(x1 + 1));
    if (LCOND_NE(nzcv)) (void)l_subs64(&nzcv, x0, 0x5ull); else nzcv = 0x40000000ull;
    x0 = (uint64_t)((LCOND_PL(nzcv)) ? x0 : (uint64_t)(-x0));
    x0 = (uint64_t)(l_adc64(&nzcv, x0, x3));
    x1 = (uint32_t)(l_sbcs32(&nzcv, (uint32_t)x1, (uint32_t)x4));
    (void)(l_logic64(&nzcv, x0 & 0xff00ull));
    if (LCOND_NE(nzcv)) { goto L_700000005c; }
    x0 = (uint64_t)(0ull - x0);
L_700000005c:;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; return;
}
