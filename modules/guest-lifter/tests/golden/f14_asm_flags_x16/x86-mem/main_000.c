#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    c->v[0] = c->x[1];
    c->v[1] = c->x[2];
    c->v[2] = c->x[3];
    c->v[3] = c->x[4];
    c->v[4] = c->x[5];
    c->v[5] = c->x[6];
    c->v[6] = c->x[7];
    c->nzcv = COND_NE(c) ? cmp_d(c, VSF64(5), VSF64(6)) : 0x40000000ull;
    c->v[0] = COND_GT(c) ? VS64(6) : VS64(5);
    c->x[7] = (uint64_t)(VS64(0));
    return;
}
void f_700000003c(Cpu *c) {
    FN_ENTER(0x700000003cull);
L_700000003c:;
    c->v[0] = c->x[1];
    c->v[1] = c->x[2];
    c->v[2] = c->x[3];
    c->v[3] = c->x[4];
    c->v[4] = c->x[5];
    c->v[5] = c->x[6];
    c->v[6] = c->x[7];
    c->v[7] = c->x[8];
    c->nzcv = COND_NE(c) ? cmp_d(c, VSF64(6), VSF64(7)) : 0x40000000ull;
    c->v[0] = COND_GT(c) ? VS64(7) : VS64(6);
    c->x[8] = (uint64_t)(VS64(0));
    return;
}
void f_700000006c(Cpu *c) {
    FN_ENTER(0x700000006cull);
L_700000006c:;
    c->v[0] = c->x[1];
    c->v[1] = c->x[2];
    c->v[2] = c->x[3];
    c->v[3] = c->x[4];
    c->v[4] = c->x[5];
    c->v[5] = c->x[6];
    c->v[6] = c->x[7];
    c->v[7] = c->x[8];
    c->nzcv = COND_EQ(c) ? cmp_d(c, VSF64(6), VSF64(7)) : 0x80000000ull;
    c->v[0] = COND_LT(c) ? VS64(7) : VS64(6);
    c->x[9] = (uint64_t)(VS64(0));
    c->x[8] = (uint64_t)(VS64(6));
    return;
}
