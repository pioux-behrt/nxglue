#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c);
void f_7000000010(Cpu *c) {
    FN_ENTER(0x7000000010ull);
L_7000000010:;
    c->x[0] = (uint64_t)(c->x[0] + 0x1ull);
    return;
}
void f_7000000018(Cpu *c) {
    FN_ENTER(0x7000000018ull);
L_7000000018:;
    { uint64_t ea = c->sp - 16; ST64(ea, c->x[29]); ST64(ea + 8, c->x[30]); c->sp = ea; }
    c->x[29] = (uint64_t)(c->sp + 0x0ull);
    c->x[30] = 0x7000000024ull; f_7000000010(c);
    c->x[30] = 0x7000000028ull; f_7000000010(c);
    { uint64_t ea = c->sp; uint64_t a = LD64(ea), b = LD64(ea + 8); c->sp = ea + 16; c->x[29] = (uint64_t)(a); c->x[30] = (uint64_t)(b); }
    return;
}
void f_7000000030(Cpu *c) {
    FN_ENTER(0x7000000030ull);
L_7000000030:;
    c->x[1] = (uint64_t)(0x0ull);
L_7000000034:;
    c->x[1] = (uint64_t)(c->x[1] + 0x1ull);
    (void)(subs64(c, c->x[1], (uint64_t)(c->x[0])));
    if (COND_LT(c)) { goto L_7000000034; }
    c->x[0] = (uint64_t)(0ull | c->x[1]);
    return;
}
