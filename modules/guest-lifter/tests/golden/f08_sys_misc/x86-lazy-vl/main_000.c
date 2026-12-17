#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000010:;
    x0 = (uint64_t)(c->tpidrro);
    x1 = (uint64_t)(c->tpidr);
    c->tpidr = x1;
    x2 = (uint64_t)(rt_ticks());
    x3 = (uint64_t)(19200000ull);
    x4 = (uint64_t)(c->fpcr);
    c->fpcr = x4 & 0x7c00000ull;
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->nzcv = nzcv; rt_svc(c, 31, 0x700000002cull); x0 = c->x[0]; x1 = c->x[1]; x2 = c->x[2]; x3 = c->x[3]; x4 = c->x[4]; nzcv = c->nzcv;
     return;
}
void f_7000000034(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7], x8 = c->x[8], x9 = c->x[9];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000034:;
    x0 = (uint64_t)(clz64(x0));
    x1 = (uint32_t)(rbit32((uint32_t)x1));
    x2 = (uint64_t)(__builtin_bswap64(x2));
    x3 = (uint64_t)(ROR64(x0, 4) & 0xffull);
    x1 = (uint32_t)(((uint32_t)x1 & 0xfffff000ull) | ((((uint32_t)x1 & 0xfffff0ffull) | (ROR32((uint32_t)x0, 24) & 0xf00ull)) & 0xfffull));
    x4 = (uint64_t)(((uint64_t)(-(int64_t)((x1 >> 15) & 1)) & 0xfffffffffffc0000ull) | (ROR64(x1, 62) & 0x3fffcull));
    x5 = (uint64_t)((x1 >> 12) | ((uint64_t)x0 << 52));
    x6 = (uint64_t)(x2 + x0 * x1);
    x7 = (uint64_t)((uint64_t)(((unsigned __int128)x0 * x1) >> 64));
    x8 = (uint32_t)(udiv32((uint32_t)x0, (uint32_t)x1));
    x9 = (uint64_t)(sdiv64(x0, x1));
    c->x[0] = x0; c->x[1] = x1; c->x[2] = x2; c->x[3] = x3; c->x[4] = x4; c->x[5] = x5; c->x[6] = x6; c->x[7] = x7; return;
}
void f_7000000064(Cpu *c) {
    uint64_t x0 = c->x[0];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000064:;
    if (x0 == 0) { goto L_700000006c; }
     c->nzcv = nzcv; rt_brk(c, 16, 0x7000000068ull);
L_700000006c:;
     c->nzcv = nzcv; rt_udf(c, 0x700000006cull);
}
