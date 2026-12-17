#include "cpu.h"
#include "simd.h"
void f_7000003084(Cpu *c) {
    FN_ENTER(0x7000003084ull);
L_7000003084:;
    c->x[0] = (uint64_t)(c->x[0] + c->x[1]);
    return;
}
