#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    c->x[1] = (uint64_t)(0x0ull);
L_7000000014:;
    if ((uint32_t)c->x[0] == 0) { goto L_7000000024; }
    c->x[1] = (uint64_t)(c->x[1] + (uint64_t)(uint32_t)c->x[0]);
    c->x[0] = (uint32_t)((uint32_t)c->x[0] - 0x1ull);
    goto L_7000000014;
L_7000000024:;
    c->x[0] = (uint64_t)(0ull | c->x[1]);
    return;
}
void f_700000002c(Cpu *c) {
    FN_ENTER(0x700000002cull);
L_700000002c:;
    c->x[2] = (uint64_t)(adds64(c, c->x[0], (uint64_t)(c->x[1])));
    c->x[3] = (uint32_t)((COND_CC(c)) ? 0u : (uint32_t)(0u + 1));
    c->x[4] = (uint32_t)(subs32(c, (uint32_t)c->x[0], (uint32_t)((uint32_t)c->x[1])));
    c->x[0] = (uint64_t)((COND_GT(c)) ? c->x[2] : (uint64_t)(c->x[4]));
    c->x[1] = (uint64_t)((COND_EQ(c)) ? c->x[0] : (uint64_t)(c->x[1] + 1));
    if (COND_NE(c)) (void)subs64(c, c->x[0], 0x5ull); else c->nzcv = 0x40000000ull;
    c->x[0] = (uint64_t)((COND_PL(c)) ? c->x[0] : (uint64_t)(-c->x[0]));
    c->x[0] = (uint64_t)(adc64(c, c->x[0], c->x[3]));
    c->x[1] = (uint32_t)(sbcs32(c, (uint32_t)c->x[1], (uint32_t)c->x[4]));
    (void)(logic64(c, c->x[0] & 0xff00ull));
    if (COND_NE(c)) { goto L_700000005c; }
    c->x[0] = (uint64_t)(0ull - c->x[0]);
L_700000005c:;
    return;
}
