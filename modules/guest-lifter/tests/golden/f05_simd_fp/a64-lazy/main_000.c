#include "cpu_local.h"
#include "cpu.h"
void f_7000000010(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    V16 v0 = (V16)c->v[0], v1 = (V16)c->v[1], v2 = (V16)c->v[2], v3 = (V16)c->v[3], v4 = (V16)c->v[4], v5 = (V16)c->v[5], v6 = (V16)c->v[6];
L_7000000010:;
    { register uint64_t g9 __asm__("x9"); register uint64_t g10 __asm__("x10") = x1; register uint64_t g11 __asm__("x11"); register V16 q0 __asm__("v0") = v0; register V16 q1 __asm__("v1") = v1; register V16 q2 __asm__("v2"); register V16 q3 __asm__("v3"); register V16 q4 __asm__("v4"); register V16 q5 __asm__("v5"); register V16 q6 __asm__("v6"); register uint64_t fl __asm__("x16"); __asm__ volatile(".inst 0x1e212800\n\t.inst 0x1e610802\n\t.inst 0x1f010803\n\t.inst 0x1e202008\n\t.inst 0x1e23cc00\n\t.inst 0x1e380009\n\t.inst 0x9e620141\n\t.inst 0x1e624024\n\t.inst 0x1e61c025\n\t.inst 0x9e6600ab\n\t.inst 0x1e2e1006\n\t.inst 0x1e267800\n\tmrs x16, nzcv" : "=r"(g9), "=r"(g11), "+w"(q0), "+w"(q1), "=w"(q2), "=w"(q3), "=w"(q4), "=w"(q5), "=w"(q6), "=r"(fl) : "r"(g10) : "cc"); x0 = g9; x2 = g11; v0 = q0; v1 = q1; v2 = q2; v3 = q3; v4 = q4; v5 = q5; v6 = q6; nzcv = fl; }
    c->x[0] = x0; c->x[2] = x2; c->v[0] = (__uint128_t)v0; c->v[1] = (__uint128_t)v1; c->v[2] = (__uint128_t)v2; c->v[3] = (__uint128_t)v3; return;
}
void f_7000000044(Cpu *c) {
    FN_ENTER(0x7000000044ull);
L_7000000044:;
    __asm__ volatile("ldr x9, [%0, #0]\n\tldr x10, [%0, #8]\n\tldr x11, [%0, #16]\n\tldr q0, [%0, #512]\n\tldr q1, [%0, #528]\n\tldr q2, [%0, #544]\n\tldr q3, [%0, #560]\n\tldr q4, [%0, #576]\n\tldr q5, [%0, #592]\n\tldr q6, [%0, #608]\n\tldr q7, [%0, #624]\n\tldr q8, [%0, #640]\n\tldr q9, [%0, #656]\n\tldr q10, [%0, #672]\n\t.inst 0x4c40a920\n\t.inst 0x4ea18402\n\t.inst 0x4f819803\n\t.inst 0x4e020d44\n\t.inst 0x6e012005\n\t.inst 0x6eb0a846\n\t.inst 0x4e813807\n\t.inst 0x4e010008\n\t.inst 0x4ea09809\n\t.inst 0x4c9f7942\n\t.inst 0x3d800143\n\t.inst 0xfd40052a\n\t.inst 0x4e181d6a\n\t.inst 0x0e073d49\n\tstr q0, [%0, #512]\n\tstr q1, [%0, #528]\n\tstr q2, [%0, #544]\n\tstr q3, [%0, #560]\n\tstr q4, [%0, #576]\n\tstr q5, [%0, #592]\n\tstr q6, [%0, #608]\n\tstr q7, [%0, #624]\n\tstr q8, [%0, #640]\n\tstr q9, [%0, #656]\n\tstr q10, [%0, #672]\n\tstr x9, [%0, #0]\n\tstr x10, [%0, #8]\n\tstr x11, [%0, #16]" :: "r"(c) : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "x9", "x10", "x11", "cc", "memory");
    return;
}
