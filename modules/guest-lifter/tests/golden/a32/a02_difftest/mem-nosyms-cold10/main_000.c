#include "cpu32.h"
__attribute__((optnone, noinline)) void f_400000(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400048(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400078(Cpu32 *c);
__attribute__((optnone, noinline)) void f_4000a4(Cpu32 *c);
__attribute__((optnone, noinline)) void f_4000f0(Cpu32 *c);
__attribute__((optnone, noinline)) void f_40011c(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400170(Cpu32 *c);
__attribute__((optnone, noinline)) void f_4001d0(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400220(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400284(Cpu32 *c);
__attribute__((optnone, noinline)) void f_4002d0(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400340(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400364(Cpu32 *c);
__attribute__((optnone, noinline)) void f_40038c(Cpu32 *c);
__attribute__((optnone, noinline)) void f_4003b8(Cpu32 *c);
void f_400000(Cpu32 *c);
void f_400048(Cpu32 *c);
void f_400078(Cpu32 *c);
void f_4000a4(Cpu32 *c);
void f_4000f0(Cpu32 *c);
void f_400110(Cpu32 *c);
void f_40011c(Cpu32 *c);
void f_400170(Cpu32 *c);
void f_4001d0(Cpu32 *c);
void f_400220(Cpu32 *c);
void f_400284(Cpu32 *c);
void f_4002d0(Cpu32 *c);
void f_40033c(Cpu32 *c);
void f_400340(Cpu32 *c);
void f_400364(Cpu32 *c);
void f_40038c(Cpu32 *c);
void f_4003b8(Cpu32 *c);
void f_400000(Cpu32 *c) {
    FN_ENTER(0x400000u);
L_400000:;
    goto L_400008;
L_400008:;
    { uint32_t b_ = c->r[13]; ST32(b_ + -8, c->r[4]); ST32(b_ + -4, c->r[14]); c->r[13] = b_ - 8; }
    c->r[14] = 0x400010u; f_400048(c);
    c->r[14] = 0x400014u; f_400078(c);
    c->r[14] = 0x400018u; f_4000a4(c);
    c->r[14] = 0x40001cu; f_4000f0(c);
    c->r[14] = 0x400020u; f_40011c(c);
    c->r[14] = 0x400024u; f_400170(c);
    c->r[14] = 0x400028u; f_4001d0(c);
    c->r[14] = 0x40002cu; f_400220(c);
    c->r[14] = 0x400030u; f_400284(c);
    c->r[14] = 0x400034u; f_4002d0(c);
    c->r[14] = 0x400038u; f_40033c(c);
    c->r[14] = 0x40003cu; f_400364(c);
    c->r[14] = 0x400040u; f_40038c(c);
    c->r[14] = 0x400044u; f_4003b8(c);
    { uint32_t b_ = c->r[13]; uint32_t v0_ = LD32(b_ + 0); c->r[13] = b_ + 8; c->r[4] = v0_; } return;
}
void f_400048(Cpu32 *c) {
    FN_ENTER(0x400048u);
L_400048:;
    c->r[0] = adds32(c, c->r[0], c->r[1]);
    c->r[1] = adcs32(c, c->r[1], c->r[2]);
    c->r[2] = sbcs32(c, c->r[2], c->r[3]);
    c->r[3] = sbc32(c, c->r[0], c->r[3]);
    c->r[12] = c->r[0] * c->r[1] + c->r[2];
    { uint64_t r_ = (uint64_t)c->r[0] * c->r[1]; r_ = r_; c->r[4] = (uint32_t)r_; c->r[5] = (uint32_t)(r_ >> 32); }
    { uint64_t r_ = (uint64_t)((int64_t)(int32_t)c->r[2] * (int32_t)c->r[3]) + ((uint64_t)c->r[5] << 32 | c->r[4]); r_ = r_; c->r[4] = (uint32_t)r_; c->r[5] = (uint32_t)(r_ >> 32); }
    { uint64_t r_ = (uint64_t)((int64_t)(int32_t)c->r[3] * (int32_t)c->r[12]); r_ = r_; c->r[6] = (uint32_t)r_; c->r[7] = (uint32_t)(r_ >> 32); }
    c->r[8] = ~c->r[6];
    { uint64_t r_ = (uint64_t)c->r[4] * c->r[7] + ((uint64_t)c->r[9] << 32 | c->r[8]); r_ = r_; c->r[8] = (uint32_t)r_; c->r[9] = (uint32_t)(r_ >> 32); }
    c->r[10] = subs32(c, c->r[4], c->r[6]);
    return;
}
void f_400078(Cpu32 *c) {
    FN_ENTER(0x400078u);
L_400078:;
    c->r[2] = c->r[2] & 0x1fu;
    c->r[3] = 0x0u;
L_400080:;
    c->r[2] = subs32(c, c->r[2], 0x1u);
    if (COND_LT(c)) { goto L_40009c; }
    c->r[3] = c->r[3] + c->r[0];
    if (COND_GE(c)) { c->r[0] = c->r[0] ^ ROR32(c->r[1], 7); }
    (void)subs32(c, c->r[3], c->r[1]);
    if (COND_LT(c)) { c->r[3] = c->r[3] + 0x1u; }
    goto L_400080;
L_40009c:;
    c->r[0] = c->r[3];
    return;
}
void f_4000a4(Cpu32 *c) {
    FN_ENTER(0x4000a4u);
L_4000a4:;
    { uint32_t b_ = c->r[13]; ST32(b_ + -20, c->r[4]); ST32(b_ + -16, c->r[5]); ST32(b_ + -12, c->r[6]); ST32(b_ + -8, c->r[7]); ST32(b_ + -4, c->r[14]); c->r[13] = b_ - 20; }
    c->r[1] = c->r[1] & 0x3cu;
    c->r[4] = LD32((c->r[0] + 4));
    { c->r[0] = (c->r[0] + 8); c->r[5] = LD32(c->r[0]); }
    { uint32_t v_ = LD8(c->r[0]); c->r[0] = (c->r[0] + 1); c->r[6] = v_; }
    ST16((c->r[0] + 2), c->r[6]);
    c->r[7] = LDS8((c->r[0] + c->r[1]));
    c->r[2] = LDS16((c->r[0] + 6));
    ST32((c->r[0] + (c->r[1] << 1)), c->r[4]);
    c->r[3] = LD16((c->r[0] - 2));
    ST8((c->r[0] - 7), c->r[5]);
    c->r[0] = c->r[0] & ~0x7u;
    { uint32_t a_ = (c->r[0] + 16); uint32_t v0_ = LD32(a_), v1_ = LD32(a_ + 4);  c->r[4] = v0_; c->r[5] = v1_; }
    c->r[4] = c->r[4] + c->r[6];
    { uint32_t a_ = (c->r[0] + 24); ST32(a_, c->r[4]); ST32(a_ + 4, c->r[5]);  }
    c->r[1] = LD32(0x4000ecu);
    c->r[0] = c->r[1] ^ c->r[7];
    { uint32_t b_ = c->r[13]; uint32_t v0_ = LD32(b_ + 0); uint32_t v1_ = LD32(b_ + 4); uint32_t v2_ = LD32(b_ + 8); uint32_t v3_ = LD32(b_ + 12); c->r[13] = b_ + 20; c->r[4] = v0_; c->r[5] = v1_; c->r[6] = v2_; c->r[7] = v3_; } return;
}
void f_4000f0(Cpu32 *c) {
    FN_ENTER(0x4000f0u);
L_4000f0:;
    { uint32_t b_ = c->r[13]; ST32(b_ + -12, c->r[4]); ST32(b_ + -8, c->r[11]); ST32(b_ + -4, c->r[14]); c->r[13] = b_ - 12; }
    c->r[11] = c->r[13] + 0x4u;
    c->r[4] = c->r[0];
    c->r[14] = 0x400100u; f_400110(c);
    c->r[0] = c->r[0] + c->r[4];
    c->r[14] = 0x400108u; f_400110(c);
    { uint32_t b_ = c->r[13]; uint32_t v0_ = LD32(b_ + 0); uint32_t v1_ = LD32(b_ + 4); uint32_t v2_ = LD32(b_ + 8); c->r[13] = b_ + 12; c->r[4] = v0_; c->r[11] = v1_; c->r[14] = v2_; }
    __attribute__((musttail)) return f_400110(c);
}
void f_400110(Cpu32 *c) {
    FN_ENTER(0x400110u);
L_400110:;
    c->r[0] = c->r[0] * c->r[1];
    c->r[0] = c->r[0] + 0x3u;
    return;
}
void f_40011c(Cpu32 *c) {
    FN_ENTER(0x40011cu);
L_40011c:;
    c->r[0] = c->r[0] & 0x7u;
    (void)subs32(c, c->r[0], 0x4u);
    if (COND_LS(c)) { switch (c->r[0]) { case 0: goto L_40012c; case 1: goto L_400130; case 2: goto L_400134; case 3: goto L_400138; case 4: goto L_40013c; default: break; } rt32_udf(c, 0x400124u); }
    goto L_400168;
L_40012c:;
    goto L_400140;
L_400130:;
    goto L_400148;
L_400134:;
    goto L_400150;
L_400138:;
    goto L_400158;
L_40013c:;
    goto L_400160;
L_400140:;
    c->r[0] = c->r[1] + 0xau;
    return;
L_400148:;
    c->r[0] = c->r[1] - 0xbu;
    return;
L_400150:;
    c->r[0] = c->r[1] ^ 0xcu;
    return;
L_400158:;
    c->r[0] = c->r[1] | 0xdu;
    return;
L_400160:;
    c->r[0] = 0xeu - c->r[1];
    return;
L_400168:;
    c->r[0] = 0x0u;
    return;
}
void f_400170(Cpu32 *c) {
    FN_ENTER(0x400170u);
L_400170:;
    c->v.s[0] = c->r[0];
    c->v.f[0] = (float)(int32_t)c->v.s[0];
    c->v.f[4] = c->v.f[2] + c->v.f[3];
    c->v.f[5] = c->v.f[4] * c->v.f[0];
    c->v.f[6] = c->v.f[6] + (c->v.f[4] * c->v.f[5]);
    c->v.df[4] = c->v.df[5] - c->v.df[6];
    c->v.df[7] = fabs(c->v.df[4]);
    c->v.df[7] = vsqrt64(c->v.df[7]);
    c->v.df[8] = c->v.df[7] / c->v.df[6];
    c->v.f[1] = -c->v.f[5];
    c->v.df[9] = (double)c->v.f[6];
    vfp_cmp(c, c->v.df[9], c->v.df[8]);
    c->nzcv = c->fpscr & 0xF0000000u;
    if (COND_GE(c)) { c->v.d[10] = c->v.d[9]; }
    if (COND_LT(c)) { c->v.d[10] = c->v.d[8]; }
    c->v.s[0] = (uint32_t)f2s32((double)c->v.df[10]);
    c->v.s[1] = (uint32_t)f2u32((double)c->v.f[4]);
    c->r[0] = c->v.s[0];
    c->r[1] = c->v.s[1];
    c->v.d[11] = LD64(0x4001c8u);
    c->v.df[12] = c->v.df[11] + c->v.df[4];
    return;
}
void f_4001d0(Cpu32 *c) {
    FN_ENTER(0x4001d0u);
L_4001d0:;
    c->r[0] = c->r[0] & ~0x7u;
    { uint32_t b_ = c->r[0]; memcpy(VB(0), (void *)GP(b_ + 0), 8); memcpy(VB(8), (void *)GP(b_ + 8), 8); }
    { uint32_t b_ = c->r[0]; memcpy(VB(16), (void *)GP(b_ + 0), 8); c->r[0] = b_ + 8; }
    { uint32_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = VU32(0)[i] + VU32(16)[i]; memcpy(VB(16), t_, 16); }
    { uint16_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = VU16(16)[i] - VU16(0)[i]; memcpy(VB(24), t_, 8); }
    { uint16_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = VU16(24)[i] * VU16(16)[i]; memcpy(VB(32), t_, 8); }
    { int32_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = (VS32(0)[i] > VS32(16)[i] ? VS32(0)[i] : VS32(16)[i]); memcpy(VB(32), t_, 16); }
    { uint8_t t_[8]; for (int i = 0; i < 8; i++) t_[i] = (VU8(0)[i] < VU8(16)[i] ? VU8(0)[i] : VU8(16)[i]); memcpy(VB(48), t_, 8); }
    { uint32_t t_[2]; for (int i = 0; i < 2; i++) { const uint32_t *s_ = i < 1 ? VU32(32) : VU32(40); int j = (i % 1) * 2; uint32_t x_ = s_[j], y_ = s_[j + 1]; t_[i] = x_ + y_; } memcpy(VB(56), t_, 8); }
    { uint8_t s_[32], t_[16]; memcpy(s_, VB(32), 16); memcpy(s_ + 16, VB(48), 16); memcpy(t_, s_ + 5, 16); memcpy(VB(64), t_, 16); }
    { uint16_t a_[4], b_[4], x_[4], y_[4]; memcpy(a_, VB(64), 8); memcpy(b_, VB(72), 8); for (int i = 0; i < 2; i++) { x_[2 * i] = a_[i]; x_[2 * i + 1] = b_[i]; y_[2 * i] = a_[i + 2]; y_[2 * i + 1] = b_[i + 2]; } memcpy(VB(64), x_, 8); memcpy(VB(72), y_, 8); }
    { uint32_t t_ = (uint32_t)c->r[1]; for (int i = 0; i < 4; i++) VU32(80)[i] = t_; }
    { uint32_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = (uint32_t)(VU32(80)[i] << 3); memcpy(VB(96), t_, 16); }
    { uint16_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = (uint16_t)(((uint64_t)VU16(64)[i]) >> 2); memcpy(VB(112), t_, 8); }
    { uint16_t t_[8]; for (int i = 0; i < 8; i++) t_[i] = (uint16_t)((uint16_t)VU8(48)[i]); memcpy(VB(112), t_, 16); }
    { uint16_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = (uint16_t)(int64_t)(((uint64_t)VU32(112)[i]) >> 0); memcpy(VB(128), t_, 8); }
    { uint64_t t_[1]; for (int i = 0; i < 1; i++) t_[i] = (VU64(136)[i] & VU64(128)[i]) | (~VU64(136)[i] & VU64(112)[i]); memcpy(VB(136), t_, 8); }
    { float t_[4]; for (int i = 0; i < 4; i++) t_[i] = neon_f(neon_mulf(neon_z(VF32(80)[i]), neon_z(VF32(0)[i]))); memcpy(VB(144), t_, 16); }
    { uint32_t b_ = c->r[0]; memcpy((void *)GP(b_ + 0), VB(64), 8); memcpy((void *)GP(b_ + 8), VB(72), 8); }
    return;
}
void f_400220(Cpu32 *c) {
    FN_ENTER(0x400220u);
L_400220:;
    { float t_[4]; for (int i = 0; i < 4; i++) t_[i] = neon_f(neon_z(VF32(0)[i]) + neon_z(VF32(16)[i])); memcpy(VB(128), t_, 16); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(neon_z(VF32(16)[i]) - neon_z(VF32(24)[i])); memcpy(VB(144), t_, 8); }
    { float t_[4]; for (int i = 0; i < 4; i++) t_[i] = neon_f(neon_mulf(neon_z(VF32(32)[i]), neon_z(VF32(48)[i]))); memcpy(VB(160), t_, 16); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(neon_mulf(neon_z(VF32(32)[i]), neon_z(VF32(40)[1]))); memcpy(VB(176), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(frsqrts32(neon_z(VF32(112)[i]), neon_z(VF32(120)[i]))); memcpy(VB(184), t_, 8); }
    { float t_[4]; for (int i = 0; i < 4; i++) t_[i] = neon_f(neon_z(VF32(192)[i]) + neon_f(neon_mulf(neon_z(VF32(64)[i]), neon_z(VF32(80)[i])))); memcpy(VB(192), t_, 16); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(neon_z(VF32(208)[i]) - neon_f(neon_mulf(neon_z(VF32(48)[i]), neon_z(VF32(56)[i])))); memcpy(VB(208), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(frecps32(neon_z(VF32(96)[i]), neon_z(VF32(104)[i]))); memcpy(VB(216), t_, 8); }
    { float t_[4]; for (int i = 0; i < 4; i++) t_[i] = neon_f(neon_fmaf(neon_z(VF32(96)[i]), neon_z(VF32(112)[i]), neon_z(VF32(224)[i]))); memcpy(VB(224), t_, 16); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(neon_fmaf(-neon_z(VF32(64)[i]), neon_z(VF32(72)[i]), neon_z(VF32(240)[i]))); memcpy(VB(240), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(fabsf(neon_z(VF32(80)[i]) - neon_z(VF32(88)[i]))); memcpy(VB(248), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) { const float *s_ = i < 1 ? VF32(0) : VF32(8); int j = (i % 1) * 2; float x_ = s_[j], y_ = s_[j + 1]; t_[i] = neon_f(neon_z(x_) + neon_z(y_)); } memcpy(VB(0), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) { const float *s_ = i < 1 ? VF32(16) : VF32(32); int j = (i % 1) * 2; float x_ = s_[j], y_ = s_[j + 1]; t_[i] = neon_f(neon_maxf(x_, y_)); } memcpy(VB(8), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) { const float *s_ = i < 1 ? VF32(24) : VF32(40); int j = (i % 1) * 2; float x_ = s_[j], y_ = s_[j + 1]; t_[i] = neon_f(neon_minf(x_, y_)); } memcpy(VB(16), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(neon_maxf(VF32(48)[i], VF32(64)[i])); memcpy(VB(24), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = neon_f(neon_minf(VF32(56)[i], VF32(72)[i])); memcpy(VB(32), t_, 8); }
    { uint32_t t_[2]; for (int i = 0; i < 2; i++) t_[i] = (neon_z(VF32(80)[i]) == neon_z(VF32(96)[i]) ? (uint32_t)~0ull : 0); memcpy(VB(40), t_, 8); }
    { uint32_t t_[2]; for (int i = 0; i < 2; i++) t_[i] = (neon_z(VF32(88)[i]) >= neon_z(VF32(104)[i]) ? (uint32_t)~0ull : 0); memcpy(VB(48), t_, 8); }
    { uint32_t t_[2]; for (int i = 0; i < 2; i++) t_[i] = (neon_z(VF32(112)[i]) > 0 ? (uint32_t)~0ull : 0); memcpy(VB(56), t_, 8); }
    { uint32_t t_[2]; for (int i = 0; i < 2; i++) t_[i] = (neon_z(VF32(120)[i]) == 0 ? (uint32_t)~0ull : 0); memcpy(VB(64), t_, 8); }
    { uint32_t t_[2]; for (int i = 0; i < 2; i++) t_[i] = (neon_z(VF32(96)[i]) < 0 ? (uint32_t)~0ull : 0); memcpy(VB(72), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = fabsf(VF32(104)[i]); memcpy(VB(80), t_, 8); }
    { float t_[2]; for (int i = 0; i < 2; i++) t_[i] = -VF32(112)[i]; memcpy(VB(88), t_, 8); }
    { uint32_t t_[2]; for (int i = 0; i < 2; i++) t_[i] = (uint32_t)f2s32((double)VF32(120)[i]); memcpy(VB(96), t_, 8); }
    return;
}
void f_400284(Cpu32 *c) {
    FN_ENTER(0x400284u);
L_400284:;
    c->r[2] = clz32(c->r[0]);
    c->r[3] = rbit32(c->r[1]);
    c->r[4] = __builtin_bswap32(c->r[0]);
    c->r[5] = rev16_32(c->r[1]);
    c->r[6] = ubfx32(c->r[0], 3, 9);
    c->r[7] = sbfx32(c->r[1], 5, 11);
    c->r[8] = bfi32(c->r[8], c->r[0], 4, 12);
    c->r[9] = bfi32(c->r[9], 0u, 2, 6);
    c->r[10] = c->r[0] + (uint32_t)(uint8_t)c->r[1];
    c->r[12] = c->r[1] + (uint32_t)(int32_t)(int16_t)ROR32(c->r[0], 8);
    c->r[2] = uadd8(c, c->r[0], c->r[1]);
    c->r[3] = sel32(c, c->r[0], c->r[1]);
    c->r[4] = par_addsub(c, c->r[1], c->r[0], 0, 0, 3);
    c->r[5] = sel32(c, c->r[1], c->r[0]);
    c->r[6] = (uint32_t)((int32_t)(int16_t)(c->r[0] >> 0) * (int32_t)(int16_t)(c->r[1] >> 0));
    c->r[7] = (uint32_t)((int32_t)(int16_t)(c->r[0] >> 16) * (int32_t)(int16_t)(c->r[1] >> 0));
    c->r[8] = (uint32_t)((uint64_t)(((int64_t)(int32_t)c->r[0] * (int32_t)c->r[1])) >> 32);
    c->r[9] = (c->r[0] & 0xFFFFu) | ((c->r[1] << 8) & 0xFFFF0000u);
    return;
}
void f_4002d0(Cpu32 *c) {
    FN_ENTER(0x4002d0u);
L_4002d0:;
    c->r[5] = c->r[1] & 0x3u;
    c->r[6] = c->r[3] & 0x3u;
    (void)subs32(c, c->r[5], c->r[6]);
    if (COND_GE(c)) { c->r[12] = 0x1u; }
    if (COND_LT(c)) { c->r[12] = 0x2u; }
    (void)subs32(c, c->r[0], c->r[1]);
    if (COND_GE(c)) { c->r[2] = 0x1u; }
    if (COND_LT(c)) { c->r[2] = 0x2u; }
    (void)adds32(c, c->r[1], c->r[3]);
    if (COND_GT(c)) { c->r[2] = c->r[2] + 0x4u; }
    if (COND_LE(c)) { c->r[2] = c->r[2] - 0x8u; }
    (void)logic_nz(c, (c->r[0] & 0x80u));
    if (COND_NE(c)) { c->r[2] = c->r[2] | 0x10u; }
    (void)logic_nz(c, (c->r[1] ^ c->r[3]));
    if (COND_MI(c)) { c->r[2] = c->r[2] ^ 0x20u; }
    (void)subs32(c, c->r[3], c->r[0]);
    if (COND_HI(c)) { c->r[2] = c->r[2] + 0x40u; }
    if (COND_LS(c)) { c->r[2] = c->r[2] + 0x80u; }
    if (COND_CS(c)) { c->r[2] = c->r[2] + 0x100u; }
    if (COND_VS(c)) { c->r[2] = c->r[2] + 0x200u; }
    if (COND_VC(c)) { c->r[2] = c->r[2] + 0x400u; }
    c->r[4] = 0xbeefu;
    c->r[4] = (c->r[4] & 0xFFFFu) | 0xdead0000u;
    (void)subs32(c, c->r[2], c->r[4]);
    if (COND_GE(c)) { c->r[0] = c->r[2]; }
    if (COND_LT(c)) { c->r[0] = c->r[4]; }
    return;
}
void f_40033c(Cpu32 *c) {
    FN_ENTER(0x40033cu);
L_40033c:;
    c->r[0] = c->r[0] & 0x7u;
    __attribute__((musttail)) return f_400340(c);
}
void f_400340(Cpu32 *c) {
    FN_ENTER(0x400340u);
L_400340:;
    (void)subs32(c, c->r[0], 0x1u);
    if (COND_LE(c)) { c->r[0] = 0x1u; }
    if (COND_LE(c)) { return; }
    { uint32_t b_ = c->r[13]; ST32(b_ + -8, c->r[0]); ST32(b_ + -4, c->r[14]); c->r[13] = b_ - 8; }
    c->r[0] = c->r[0] - 0x1u;
    c->r[14] = 0x400358u; f_400340(c);
    { uint32_t b_ = c->r[13]; uint32_t v0_ = LD32(b_ + 0); uint32_t v1_ = LD32(b_ + 4); c->r[13] = b_ + 8; c->r[1] = v0_; c->r[14] = v1_; }
    c->r[0] = c->r[0] * c->r[1];
    return;
}
void f_400364(Cpu32 *c) {
    FN_ENTER(0x400364u);
L_400364:;
    c->r[3] = c->r[3] & 0x3fu;
    { uint32_t sc_, sv_ = sh_lsl_c(c->r[0], c->r[3], FLAG_C(c), &sc_); c->r[4] = logic_c(c, sv_, sc_); }
    { uint32_t sc_, sv_ = sh_lsr_c(c->r[1], c->r[3], FLAG_C(c), &sc_); c->r[5] = logic_c(c, sv_, sc_); }
    c->r[4] = adc32(c, c->r[4], c->r[5]);
    { uint32_t sc_, sv_ = sh_asr_c(c->r[0], c->r[3], FLAG_C(c), &sc_); c->r[6] = logic_c(c, sv_, sc_); }
    { uint32_t sc_, sv_ = sh_ror_c(c->r[1], c->r[3], FLAG_C(c), &sc_); c->r[7] = logic_c(c, sv_, sc_); }
    c->r[8] = logic_c(c, ((FLAG_C(c) << 31) | (c->r[0] >> 1)), (c->r[0] & 1));
    c->r[9] = adds32(c, c->r[4], sh_lsl(c->r[1], c->r[3]));
    c->r[10] = sbcs32(c, c->r[5], (uint32_t)((int32_t)c->r[0] >> 31));
    return;
}
void f_40038c(Cpu32 *c) {
    FN_ENTER(0x40038cu);
L_40038c:;
    { uint32_t b_ = c->r[13]; ST32(b_ + -36, c->r[4]); ST32(b_ + -32, c->r[5]); ST32(b_ + -28, c->r[6]); ST32(b_ + -24, c->r[7]); ST32(b_ + -20, c->r[8]); ST32(b_ + -16, c->r[9]); ST32(b_ + -12, c->r[10]); ST32(b_ + -8, c->r[11]); ST32(b_ + -4, c->r[14]); c->r[13] = b_ - 36; }
    c->r[0] = c->r[0] & ~0x3u;
    { uint32_t b_ = c->r[0]; uint32_t v0_ = LD32(b_ + 0); uint32_t v1_ = LD32(b_ + 4); uint32_t v2_ = LD32(b_ + 8); uint32_t v3_ = LD32(b_ + 12); c->r[0] = b_ + 16; c->r[4] = v0_; c->r[5] = v1_; c->r[6] = v2_; c->r[7] = v3_; }
    { uint32_t b_ = c->r[0]; ST32(b_ + -8, c->r[5]); ST32(b_ + -4, c->r[6]); c->r[0] = b_ - 8; }
    { uint32_t b_ = c->r[0]; uint32_t v0_ = LD32(b_ + 4); uint32_t v1_ = LD32(b_ + 8); c->r[8] = v0_; c->r[9] = v1_; }
    { uint32_t b_ = c->r[0]; ST32(b_ + -4, c->r[4]); ST32(b_ + 0, c->r[7]); }
    c->r[4] = c->r[4] + c->r[8];
    c->r[5] = c->r[5] + c->r[9];
    { uint32_t b_ = c->r[0]; ST32(b_ + 0, c->r[4]); ST32(b_ + 4, c->r[5]); }
    c->r[1] = c->r[0];
    { uint32_t b_ = c->r[13]; uint32_t v0_ = LD32(b_ + 0); uint32_t v1_ = LD32(b_ + 4); uint32_t v2_ = LD32(b_ + 8); uint32_t v3_ = LD32(b_ + 12); uint32_t v4_ = LD32(b_ + 16); uint32_t v5_ = LD32(b_ + 20); uint32_t v6_ = LD32(b_ + 24); uint32_t v7_ = LD32(b_ + 28); c->r[13] = b_ + 36; c->r[4] = v0_; c->r[5] = v1_; c->r[6] = v2_; c->r[7] = v3_; c->r[8] = v4_; c->r[9] = v5_; c->r[10] = v6_; c->r[11] = v7_; } return;
}
void f_4003b8(Cpu32 *c) {
    FN_ENTER(0x4003b8u);
L_4003b8:;
    c->r[2] = qadd32(c, c->r[0], c->r[1]);
    c->r[3] = qsub32(c, c->r[1], c->r[0]);
    c->r[4] = qadd32(c, c->r[0], qadd32(c, c->r[1], c->r[1]));
    c->r[5] = usat32(c, (int64_t)(int32_t)(c->r[0] << 0), 8);
    c->r[6] = ssat32(c, (int64_t)((int32_t)c->r[1] >> 3), 12);
    c->r[7] = acc_q(c, (uint32_t)((int32_t)(int16_t)(c->r[0] >> 0) * (int32_t)(int16_t)(c->r[1] >> 0)), c->r[2]);
    c->r[8] = acc_q(c, (uint32_t)(((int64_t)(int32_t)c->r[1] * (int16_t)(c->r[0] >> 16)) >> 16), c->r[3]);
    c->r[9] = uqadd8(c->r[0], c->r[1]);
    c->r[10] = par_addsub(c, c->r[0], c->r[1], 1, 2, 0);
    return;
}
