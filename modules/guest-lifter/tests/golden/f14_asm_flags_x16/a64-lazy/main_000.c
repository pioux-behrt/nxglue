#include "cpu_local.h"
#include "cpu.h"
void f_7000000010(Cpu *c) {
    uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    V16 v0 = (V16)c->v[0], v1 = (V16)c->v[1], v2 = (V16)c->v[2], v3 = (V16)c->v[3], v4 = (V16)c->v[4], v5 = (V16)c->v[5], v6 = (V16)c->v[6];
L_7000000010:;
    { register uint64_t g9 __asm__("x9") = x1; register uint64_t g10 __asm__("x10") = x2; register uint64_t g11 __asm__("x11") = x3; register uint64_t g12 __asm__("x12") = x4; register uint64_t g13 __asm__("x13") = x5; register uint64_t g14 __asm__("x14") = x6; register uint64_t g15 __asm__("x15") = x7; register V16 q0 __asm__("v0"); register V16 q1 __asm__("v1"); register V16 q2 __asm__("v2"); register V16 q3 __asm__("v3"); register V16 q4 __asm__("v4"); register V16 q5 __asm__("v5"); register V16 q6 __asm__("v6"); register uint64_t fl __asm__("x16") = nzcv; __asm__ volatile("msr nzcv, x16\n\t.inst 0x9e670120\n\t.inst 0x9e670141\n\t.inst 0x9e670162\n\t.inst 0x9e670183\n\t.inst 0x9e6701a4\n\t.inst 0x9e6701c5\n\t.inst 0x9e6701e6\n\t.inst 0x1e6614a4\n\t.inst 0x1e65ccc0\n\t.inst 0x9e66000f\n\tmrs x16, nzcv" : "+r"(g15), "=w"(q0), "=w"(q1), "=w"(q2), "=w"(q3), "=w"(q4), "=w"(q5), "=w"(q6), "+r"(fl) : "r"(g9), "r"(g10), "r"(g11), "r"(g12), "r"(g13), "r"(g14) : "cc"); x7 = g15; v0 = q0; v1 = q1; v2 = q2; v3 = q3; v4 = q4; v5 = q5; v6 = q6; nzcv = fl; }
    c->x[7] = x7; c->v[0] = (__uint128_t)v0; c->v[1] = (__uint128_t)v1; c->v[2] = (__uint128_t)v2; c->v[3] = (__uint128_t)v3; return;
}
void f_700000003c(Cpu *c) {
    uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7], x8 = c->x[8];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    V16 v0 = (V16)c->v[0], v1 = (V16)c->v[1], v2 = (V16)c->v[2], v3 = (V16)c->v[3], v4 = (V16)c->v[4], v5 = (V16)c->v[5], v6 = (V16)c->v[6], v7 = (V16)c->v[7];
L_700000003c:;
    { register uint64_t g9 __asm__("x9") = x1; register uint64_t g10 __asm__("x10") = x2; register uint64_t g11 __asm__("x11") = x3; register uint64_t g12 __asm__("x12") = x4; register uint64_t g13 __asm__("x13") = x5; register uint64_t g14 __asm__("x14") = x6; register uint64_t g15 __asm__("x15") = x7; register uint64_t g16 __asm__("x16") = x8; register V16 q0 __asm__("v0"); register V16 q1 __asm__("v1"); register V16 q2 __asm__("v2"); register V16 q3 __asm__("v3"); register V16 q4 __asm__("v4"); register V16 q5 __asm__("v5"); register V16 q6 __asm__("v6"); register V16 q7 __asm__("v7"); register uint64_t fl __asm__("x8") = nzcv; __asm__ volatile("msr nzcv, x8\n\t.inst 0x9e670120\n\t.inst 0x9e670141\n\t.inst 0x9e670162\n\t.inst 0x9e670183\n\t.inst 0x9e6701a4\n\t.inst 0x9e6701c5\n\t.inst 0x9e6701e6\n\t.inst 0x9e670207\n\t.inst 0x1e6714c4\n\t.inst 0x1e66cce0\n\t.inst 0x9e660010\n\tmrs x8, nzcv" : "+r"(g16), "=w"(q0), "=w"(q1), "=w"(q2), "=w"(q3), "=w"(q4), "=w"(q5), "=w"(q6), "=w"(q7), "+r"(fl) : "r"(g9), "r"(g10), "r"(g11), "r"(g12), "r"(g13), "r"(g14), "r"(g15) : "cc"); x8 = g16; v0 = q0; v1 = q1; v2 = q2; v3 = q3; v4 = q4; v5 = q5; v6 = q6; v7 = q7; nzcv = fl; }
    c->v[0] = (__uint128_t)v0; c->v[1] = (__uint128_t)v1; c->v[2] = (__uint128_t)v2; c->v[3] = (__uint128_t)v3; return;
}
void f_700000006c(Cpu *c) {
    uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7], x8 = c->x[8], x9 = c->x[9];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    V16 v0 = (V16)c->v[0], v1 = (V16)c->v[1], v2 = (V16)c->v[2], v3 = (V16)c->v[3], v4 = (V16)c->v[4], v5 = (V16)c->v[5], v6 = (V16)c->v[6], v7 = (V16)c->v[7];
L_700000006c:;
    { register uint64_t g9 __asm__("x9") = x1; register uint64_t g10 __asm__("x10") = x2; register uint64_t g11 __asm__("x11") = x3; register uint64_t g12 __asm__("x12") = x4; register uint64_t g13 __asm__("x13") = x5; register uint64_t g14 __asm__("x14") = x6; register uint64_t g15 __asm__("x15") = x7; register uint64_t g16 __asm__("x16") = x8; register uint64_t g17 __asm__("x17"); register V16 q0 __asm__("v0"); register V16 q1 __asm__("v1"); register V16 q2 __asm__("v2"); register V16 q3 __asm__("v3"); register V16 q4 __asm__("v4"); register V16 q5 __asm__("v5"); register V16 q6 __asm__("v6"); register V16 q7 __asm__("v7"); register uint64_t fl __asm__("x8") = nzcv; __asm__ volatile("msr nzcv, x8\n\t.inst 0x9e670120\n\t.inst 0x9e670141\n\t.inst 0x9e670162\n\t.inst 0x9e670183\n\t.inst 0x9e6701a4\n\t.inst 0x9e6701c5\n\t.inst 0x9e6701e6\n\t.inst 0x9e670207\n\t.inst 0x1e6704c8\n\t.inst 0x1e66bce0\n\t.inst 0x9e660011\n\t.inst 0x9e6600d0\n\tmrs x8, nzcv" : "+r"(g16), "=r"(g17), "=w"(q0), "=w"(q1), "=w"(q2), "=w"(q3), "=w"(q4), "=w"(q5), "=w"(q6), "=w"(q7), "+r"(fl) : "r"(g9), "r"(g10), "r"(g11), "r"(g12), "r"(g13), "r"(g14), "r"(g15) : "cc"); x8 = g16; x9 = g17; v0 = q0; v1 = q1; v2 = q2; v3 = q3; v4 = q4; v5 = q5; v6 = q6; v7 = q7; nzcv = fl; }
    c->v[0] = (__uint128_t)v0; c->v[1] = (__uint128_t)v1; c->v[2] = (__uint128_t)v2; c->v[3] = (__uint128_t)v3; return;
}
