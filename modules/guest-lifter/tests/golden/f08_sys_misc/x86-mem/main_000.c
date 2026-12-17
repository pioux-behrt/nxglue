#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    c->x[0] = (uint64_t)(c->tpidrro);
    c->x[1] = (uint64_t)(c->tpidr);
    c->tpidr = c->x[1];
    c->x[2] = (uint64_t)(rt_ticks());
    c->x[3] = (uint64_t)(19200000ull);
    c->x[4] = (uint64_t)(c->fpcr);
    c->fpcr = c->x[4] & 0x7c00000ull;
    rt_svc(c, 31, 0x700000002cull);
    return;
}
void f_7000000034(Cpu *c) {
    FN_ENTER(0x7000000034ull);
L_7000000034:;
    c->x[0] = (uint64_t)(clz64(c->x[0]));
    c->x[1] = (uint32_t)(rbit32((uint32_t)c->x[1]));
    c->x[2] = (uint64_t)(__builtin_bswap64(c->x[2]));
    c->x[3] = (uint64_t)(ROR64(c->x[0], 4) & 0xffull);
    c->x[1] = (uint32_t)(((uint32_t)c->x[1] & 0xfffff000ull) | ((((uint32_t)c->x[1] & 0xfffff0ffull) | (ROR32((uint32_t)c->x[0], 24) & 0xf00ull)) & 0xfffull));
    c->x[4] = (uint64_t)(((uint64_t)(-(int64_t)((c->x[1] >> 15) & 1)) & 0xfffffffffffc0000ull) | (ROR64(c->x[1], 62) & 0x3fffcull));
    c->x[5] = (uint64_t)((c->x[1] >> 12) | ((uint64_t)c->x[0] << 52));
    c->x[6] = (uint64_t)(c->x[2] + c->x[0] * c->x[1]);
    c->x[7] = (uint64_t)((uint64_t)(((unsigned __int128)c->x[0] * c->x[1]) >> 64));
    c->x[8] = (uint32_t)(udiv32((uint32_t)c->x[0], (uint32_t)c->x[1]));
    c->x[9] = (uint64_t)(sdiv64(c->x[0], c->x[1]));
    return;
}
void f_7000000064(Cpu *c) {
    FN_ENTER(0x7000000064ull);
L_7000000064:;
    if (c->x[0] == 0) { goto L_700000006c; }
    rt_brk(c, 16, 0x7000000068ull);
L_700000006c:;
    rt_udf(c, 0x700000006cull);
}
