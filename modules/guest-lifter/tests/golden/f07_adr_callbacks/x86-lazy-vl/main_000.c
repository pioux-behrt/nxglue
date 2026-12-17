#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1];
    uint64_t nzcv = c->nzcv; (void)nzcv;
L_7000000010:;
    x0 = (uint64_t)(0x7000000020ull);
    x1 = (uint64_t)(0x7000000000ull);
    x1 = (uint64_t)(x1 + 0x28ull);
    c->x[0] = x0; c->x[1] = x1; return;
}
void f_7000000020(Cpu *c) {
    FN_ENTER(0x7000000020ull);
L_7000000020:;
    c->x[0] = (uint32_t)(0x1ull);
    return;
}
void f_7000000028(Cpu *c) {
    FN_ENTER(0x7000000028ull);
L_7000000028:;
    c->x[0] = (uint32_t)(0x2ull);
    return;
}
