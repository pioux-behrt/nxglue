#include "cpu_local.h"
#include "cpu.h"
#include "simd.h"
void f_7000000010(Cpu *c) {
    uint64_t x0 = c->x[0], x1 = c->x[1], x2 = c->x[2];
    uint64_t nzcv = c->nzcv; (void)nzcv;
    Cpu L_; L_.fpcr = c->fpcr; L_.v[0] = c->v[0]; L_.v[1] = c->v[1]; L_.v[2] = c->v[2]; L_.v[3] = c->v[3]; L_.v[4] = c->v[4]; L_.v[5] = c->v[5]; L_.v[6] = c->v[6];
L_7000000010:;
    { Cpu *const c = &L_; fp_op_s(c, FOP_ADD, 0, 0, 1); }
    { Cpu *const c = &L_; fp_op_d(c, FOP_MUL, 2, 0, 1); }
    { Cpu *const c = &L_; fp_fma_s(c, 0, 0, 3, 0, 1, 2); }
    { Cpu *const c = &L_; nzcv = cmp_s(c, VSF32(0), 0); }
    { Cpu *const c = &L_; c->v[0] = LCOND_GT(nzcv) ? VS32(0) : VS32(3); }
    { Cpu *const c = &L_; x0 = (uint32_t)(toint_s(c, VSF32(0), 3, 0, 32, 0)); }
    { Cpu *const c = &L_; FP_SETD(1, fromint_d(c, x1, 64, 0, 0)); }
    { Cpu *const c = &L_; FP_SETS(4, simd_d2s(c, VSF64(1))); }
    { Cpu *const c = &L_; fp_op_d(c, FOP_SQRT, 5, 1, 1); }
    { Cpu *const c = &L_; x2 = (uint64_t)(VS64(5)); }
    { Cpu *const c = &L_; c->v[6] = 0x3f800000ull; }
    { Cpu *const c = &L_; fp_op_s(c, FOP_MINNM, 0, 0, 6); }
    c->x[0] = x0; c->x[2] = x2; c->v[0] = L_.v[0]; c->v[1] = L_.v[1]; c->v[2] = L_.v[2]; c->v[3] = L_.v[3]; return;
}
void f_7000000044(Cpu *c) {
    FN_ENTER(0x7000000044ull);
L_7000000044:;
    { uint64_t ea = c->x[0]; c->v[0] = LD128(ea + 0); c->v[1] = LD128(ea + 16); }
    VW(vu32, 1, 2, VREG(vu32, 0) + VREG(vu32, 1));
    SV_FOP_S(FOP_MUL, 1, 3, VREG(vf32, 0), vsplat_s(VREG(vf32, 1), 2, 1), (vf32){});
    VW(vu16, 1, 4, (vu16){} + (uint16_t)c->x[1]);
    VW(vu8, 1, 5, SHUF(VREG(vu8, 0), VREG(vu8, 1), 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19));
    sl_across(c, 2, 1, 1, 2, 6, 2);
    VW(vu32, 1, 7, SHUF(VREG(vu32, 0), VREG(vu32, 1), 0, 4, 1, 5));
    sv_tbl(c, 1, 0, 0, 8, 0, 1);
    VW(vu32, 1, 9, (vu32)(VREG(vs32, 0) == 0));
    { uint64_t ea = c->x[1]; ST128(ea + 0, c->v[2]); c->x[1] = ea + 16; }
    { uint64_t ea = c->x[1] + 0x0ull; ST128(ea, c->v[3]); }
    { uint64_t ea = c->x[0] + 0x8ull; c->v[10] = LD64(ea); }
    ((sa64 *)&c->v[10])[1] = (uint64_t)c->x[2];
    c->x[0] = (uint32_t)(((uint8_t *)&c->v[10])[3]);
    return;
}
