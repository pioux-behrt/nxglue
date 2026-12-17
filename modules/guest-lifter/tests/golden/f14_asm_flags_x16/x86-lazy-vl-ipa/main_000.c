#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    Cpu L_; L_.fpcr = c->fpcr; L_.v[0] = c->v[0]; L_.v[1] = c->v[1]; L_.v[2] = c->v[2]; L_.v[3] = c->v[3]; L_.v[4] = c->v[4]; L_.v[5] = c->v[5]; L_.v[6] = c->v[6];
L_7000000010:;
    { Cpu *const c = &L_; c->v[0] = x1; }
    { Cpu *const c = &L_; c->v[1] = x2; }
    { Cpu *const c = &L_; c->v[2] = x3; }
    { Cpu *const c = &L_; c->v[3] = x4; }
    { Cpu *const c = &L_; c->v[4] = x5; }
    { Cpu *const c = &L_; c->v[5] = x6; }
    { Cpu *const c = &L_; c->v[6] = x7; }
    { Cpu *const c = &L_; nzcv = LCOND_NE(nzcv) ? cmp_d(c, VSF64(5), VSF64(6)) : 0x40000000ull; }
    { Cpu *const c = &L_; c->v[0] = LCOND_GT(nzcv) ? VS64(6) : VS64(5); }
    { Cpu *const c = &L_; x7 = (uint64_t)(VS64(0)); }
    c->x[7] = x7; c->v[0] = L_.v[0]; c->v[1] = L_.v[1]; c->v[2] = L_.v[2]; c->v[3] = L_.v[3]; return;
}
void f_700000003c(Cpu *c) {
    uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7], x8 = c->x[8];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    Cpu L_; L_.fpcr = c->fpcr; L_.v[0] = c->v[0]; L_.v[1] = c->v[1]; L_.v[2] = c->v[2]; L_.v[3] = c->v[3]; L_.v[4] = c->v[4]; L_.v[5] = c->v[5]; L_.v[6] = c->v[6]; L_.v[7] = c->v[7];
L_700000003c:;
    { Cpu *const c = &L_; c->v[0] = x1; }
    { Cpu *const c = &L_; c->v[1] = x2; }
    { Cpu *const c = &L_; c->v[2] = x3; }
    { Cpu *const c = &L_; c->v[3] = x4; }
    { Cpu *const c = &L_; c->v[4] = x5; }
    { Cpu *const c = &L_; c->v[5] = x6; }
    { Cpu *const c = &L_; c->v[6] = x7; }
    { Cpu *const c = &L_; c->v[7] = x8; }
    { Cpu *const c = &L_; nzcv = LCOND_NE(nzcv) ? cmp_d(c, VSF64(6), VSF64(7)) : 0x40000000ull; }
    { Cpu *const c = &L_; c->v[0] = LCOND_GT(nzcv) ? VS64(7) : VS64(6); }
    { Cpu *const c = &L_; x8 = (uint64_t)(VS64(0)); }
    c->v[0] = L_.v[0]; c->v[1] = L_.v[1]; c->v[2] = L_.v[2]; c->v[3] = L_.v[3]; return;
}
void f_700000006c(Cpu *c) {
    uint64_t x1 = c->x[1], x2 = c->x[2], x3 = c->x[3], x4 = c->x[4], x5 = c->x[5], x6 = c->x[6], x7 = c->x[7], x8 = c->x[8], x9 = c->x[9];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    Cpu L_; L_.fpcr = c->fpcr; L_.v[0] = c->v[0]; L_.v[1] = c->v[1]; L_.v[2] = c->v[2]; L_.v[3] = c->v[3]; L_.v[4] = c->v[4]; L_.v[5] = c->v[5]; L_.v[6] = c->v[6]; L_.v[7] = c->v[7];
L_700000006c:;
    { Cpu *const c = &L_; c->v[0] = x1; }
    { Cpu *const c = &L_; c->v[1] = x2; }
    { Cpu *const c = &L_; c->v[2] = x3; }
    { Cpu *const c = &L_; c->v[3] = x4; }
    { Cpu *const c = &L_; c->v[4] = x5; }
    { Cpu *const c = &L_; c->v[5] = x6; }
    { Cpu *const c = &L_; c->v[6] = x7; }
    { Cpu *const c = &L_; c->v[7] = x8; }
    { Cpu *const c = &L_; nzcv = LCOND_EQ(nzcv) ? cmp_d(c, VSF64(6), VSF64(7)) : 0x80000000ull; }
    { Cpu *const c = &L_; c->v[0] = LCOND_LT(nzcv) ? VS64(7) : VS64(6); }
    { Cpu *const c = &L_; x9 = (uint64_t)(VS64(0)); }
    { Cpu *const c = &L_; x8 = (uint64_t)(VS64(6)); }
    c->v[0] = L_.v[0]; c->v[1] = L_.v[1]; c->v[2] = L_.v[2]; c->v[3] = L_.v[3]; return;
}
