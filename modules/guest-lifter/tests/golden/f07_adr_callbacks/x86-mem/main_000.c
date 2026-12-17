#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    c->x[0] = (uint64_t)(0x7000000020ull);
    c->x[1] = (uint64_t)(0x7000000000ull);
    c->x[1] = (uint64_t)(c->x[1] + 0x28ull);
    return;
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
