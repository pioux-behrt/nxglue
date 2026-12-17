#include "cpu32.h"
__attribute__((optnone, noinline)) void f_400008(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400054(Cpu32 *c);
__attribute__((optnone, noinline)) void f_4000ac(Cpu32 *c);
__attribute__((optnone, noinline)) void f_4000e4(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400128(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400168(Cpu32 *c);
__attribute__((optnone, noinline)) void f_400188(Cpu32 *c);
void f_400000(Cpu32 *c);
void f_400008(Cpu32 *c);
void f_400054(Cpu32 *c);
void f_4000ac(Cpu32 *c);
void f_4000e4(Cpu32 *c);
void f_400128(Cpu32 *c);
void f_400168(Cpu32 *c);
void f_400188(Cpu32 *c);
void f_4001a8(Cpu32 *c);
void f_4001b0(Cpu32 *c);
void f_4001bc(Cpu32 *c);
void f_4001c4(Cpu32 *c);
void f_4001cc(Cpu32 *c);
void f_400000(Cpu32 *c) {
    FN_ENTER(0x400000u);
L_400000:;
    __attribute__((musttail)) return f_400008(c);
}
void f_400008(Cpu32 *c) {
    FN_ENTER(0x400008u);
L_400008:;
    { uint32_t b_ = c->r[13]; ST32(b_ + -16, c->r[4]); ST32(b_ + -12, c->r[5]); ST32(b_ + -8, c->r[11]); ST32(b_ + -4, c->r[14]); c->r[13] = b_ - 16; }
    c->r[11] = c->r[13] + 0x8u;
    c->r[4] = c->r[0];
    c->r[14] = 0x400018u; f_400054(c);
    c->r[14] = 0x40001cu; f_4000ac(c);
    c->r[0] = c->r[4];
    c->r[14] = 0x400024u; f_4000e4(c);
    c->r[14] = 0x400028u; f_400128(c);
    c->r[14] = 0x40002cu; f_400168(c);
    c->r[14] = 0x400030u; f_400188(c);
    c->r[14] = 0x400034u; f_4001a8(c);
    c->r[14] = 0x400038u; f_4001b0(c);
    c->r[3] = 0x400040u + 0x178u;
    c->pc = c->r[3]; c->r[14] = 0x400040u; GL_IC32_CALL(c);
    c->r[0] = c->r[13];
    c->r[14] = 0x400048u; RT32_SETJMP(c);
    rt32_svc(c, 38, 0x400048u);
    c->r[0] = c->tpidruro;
    { uint32_t b_ = c->r[13]; uint32_t v0_ = LD32(b_ + 0); uint32_t v1_ = LD32(b_ + 4); uint32_t v2_ = LD32(b_ + 8); c->r[13] = b_ + 16; c->r[4] = v0_; c->r[5] = v1_; c->r[11] = v2_; } return;
}
void f_400054(Cpu32 *c) {
    FN_ENTER(0x400054u);
L_400054:;
    c->r[0] = adds32(c, c->r[0], c->r[1]);
    c->r[2] = adcs32(c, c->r[2], c->r[3]);
    c->r[1] = logic_c(c, (c->r[1] << 3), ((c->r[1] >> 29) & 1));
    if (COND_NE(c)) { c->r[0] = c->r[0] - 0x1u; }
    c->r[2] = subs32(c, 0x0u, c->r[0]);
    (void)subs32(c, c->r[0], c->r[1]);
    if (COND_GT(c)) { c->r[0] = c->r[1]; }
    if (COND_LE(c)) { c->r[0] = ~c->r[2]; }
    c->r[2] = c->r[0] * c->r[1];
    { uint64_t r_ = (uint64_t)c->r[2] * c->r[3]; r_ = r_; c->r[0] = (uint32_t)r_; c->r[1] = (uint32_t)(r_ >> 32); }
    c->r[3] = clz32(c->r[0]);
    c->r[1] = ubfx32(c->r[0], 4, 8);
    c->r[0] = bfi32(c->r[0], c->r[1], 8, 4);
    c->r[2] = (uint32_t)(int32_t)(int8_t)c->r[1];
    c->r[3] = (uint32_t)(uint16_t)c->r[0];
    c->r[0] = __builtin_bswap32(c->r[0]);
    c->r[1] = qadd32(c, c->r[0], c->r[2]);
    c->r[2] = uadd8(c, c->r[0], c->r[1]);
    c->r[3] = sel32(c, c->r[0], c->r[1]);
L_4000a0:;
    c->r[2] = subs32(c, c->r[2], 0x1u);
    if (COND_NE(c)) { goto L_4000a0; }
    return;
}
void f_4000ac(Cpu32 *c) {
    FN_ENTER(0x4000acu);
L_4000ac:;
    { uint32_t b_ = c->r[13]; ST32(b_ + -20, c->r[4]); ST32(b_ + -16, c->r[5]); ST32(b_ + -12, c->r[6]); ST32(b_ + -8, c->r[7]); ST32(b_ + -4, c->r[14]); c->r[13] = b_ - 20; }
    c->r[4] = LD32((c->r[0] + 4));
    { c->r[0] = (c->r[0] + 8); c->r[5] = LD32(c->r[0]); }
    { uint32_t v_ = LD8(c->r[0]); c->r[0] = (c->r[0] + 1); c->r[6] = v_; }
    ST16((c->r[0] + 2), c->r[6]);
    c->r[7] = LDS8((c->r[0] + c->r[1]));
    ST32((c->r[0] + (c->r[1] << 2)), c->r[4]);
    { uint32_t a_ = c->r[0]; uint32_t v0_ = LD32(a_), v1_ = LD32(a_ + 4);  c->r[4] = v0_; c->r[5] = v1_; }
    { uint32_t b_ = c->r[0]; ST32(b_ + 0, c->r[4]); ST32(b_ + 4, c->r[5]); ST32(b_ + 8, c->r[6]); ST32(b_ + 12, c->r[7]); c->r[0] = b_ + 16; }
    { uint32_t b_ = c->r[0]; uint32_t v0_ = LD32(b_ + -8); uint32_t v1_ = LD32(b_ + -4); c->r[4] = v0_; c->r[5] = v1_; }
    c->r[1] = LD32(0x4000e0u);
    c->r[0] = c->r[0] + c->r[1];
    { uint32_t b_ = c->r[13]; uint32_t v0_ = LD32(b_ + 0); uint32_t v1_ = LD32(b_ + 4); uint32_t v2_ = LD32(b_ + 8); uint32_t v3_ = LD32(b_ + 12); c->r[13] = b_ + 20; c->r[4] = v0_; c->r[5] = v1_; c->r[6] = v2_; c->r[7] = v3_; } return;
}
void f_4000e4(Cpu32 *c) {
    FN_ENTER(0x4000e4u);
L_4000e4:;
    (void)subs32(c, c->r[0], 0x3u);
    if (COND_LS(c)) { switch (c->r[0]) { case 0: goto L_4000f0; case 1: goto L_4000f4; case 2: goto L_4000f8; case 3: goto L_4000fc; default: break; } rt32_udf(c, 0x4000e8u); }
    goto L_400120;
L_4000f0:;
    goto L_400100;
L_4000f4:;
    goto L_400108;
L_4000f8:;
    goto L_400110;
L_4000fc:;
    goto L_400118;
L_400100:;
    c->r[0] = 0xau;
    return;
L_400108:;
    c->r[0] = 0xbu;
    return;
L_400110:;
    c->r[0] = 0xcu;
    return;
L_400118:;
    c->r[0] = 0xdu;
    return;
L_400120:;
    c->r[0] = 0x0u;
    return;
}
void f_400128(Cpu32 *c) {
    FN_ENTER(0x400128u);
L_400128:;
    c->v.s[0] = c->r[0];
    c->v.f[0] = (float)(int32_t)c->v.s[0];
    c->v.s[1] = LD32(0x400164u);
    c->v.f[2] = c->v.f[0] + c->v.f[1];
    c->v.f[3] = c->v.f[2] * c->v.f[2];
    c->v.df[2] = (double)c->v.f[3];
    c->v.df[3] = vsqrt64(c->v.df[2]);
    vfp_cmp(c, c->v.df[3], c->v.df[2]);
    c->nzcv = c->fpscr & 0xF0000000u;
    if (COND_GT(c)) { c->v.d[3] = c->v.d[2]; }
    c->v.s[0] = (uint32_t)f2s32((double)c->v.df[3]);
    c->r[0] = c->v.s[0];
    { uint32_t b_ = c->r[13] - 8; ST64(b_ + 0, c->v.d[8]); c->r[13] = b_; }
    { uint32_t b_ = c->r[13]; c->v.d[8] = LD64(b_ + 0); c->r[13] = b_ + 8; }
    return;
}
void f_400168(Cpu32 *c) {
    FN_ENTER(0x400168u);
L_400168:;
    { uint32_t b_ = c->r[0]; memcpy(VB(0), (void *)GP(b_ + 0), 8); memcpy(VB(8), (void *)GP(b_ + 8), 8); }
    { uint32_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = VU32(0)[i] + VU32(0)[i]; memcpy(VB(16), t_, 16); }
    { float t_[4]; for (int i = 0; i < 4; i++) t_[i] = neon_f(neon_mulf(neon_z(VF32(16)[i]), neon_z(VF32(0)[i]))); memcpy(VB(32), t_, 16); }
    { uint32_t t_ = (uint32_t)c->r[1]; for (int i = 0; i < 4; i++) VU32(48)[i] = t_; }
    { uint8_t s_[32], t_[16]; memcpy(s_, VB(32), 16); memcpy(s_ + 16, VB(48), 16); memcpy(t_, s_ + 4, 16); memcpy(VB(16), t_, 16); }
    { uint32_t b_ = c->r[0]; memcpy((void *)GP(b_ + 0), VB(16), 8); memcpy((void *)GP(b_ + 8), VB(24), 8); c->r[0] = b_ + 16; }
    { uint32_t t_[4]; for (int i = 0; i < 4; i++) t_[i] = (uint32_t)0ull; memcpy(VB(0), t_, 16); }
    return;
}
void f_400188(Cpu32 *c) {
    FN_ENTER(0x400188u);
L_400188:;
    c->r[2] = ldrex32(c, c->r[0]);
    c->r[2] = c->r[2] + 0x1u;
    c->r[3] = strex32(c, c->r[0], c->r[2]);
    (void)subs32(c, c->r[3], 0x0u);
    if (COND_NE(c)) { goto L_400188; }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    c->r[0] = c->r[2];
    return;
}
void f_4001a8(Cpu32 *c) {
    FN_ENTER(0x4001a8u);
L_4001a8:;
    c->r[0] = 0x7u;
    return;
}
void f_4001b0(Cpu32 *c) {
    FN_ENTER(0x4001b0u);
L_4001b0:;
    c->r[0] = 0x8u;
    return;
}
void f_4001bc(Cpu32 *c) {
    FN_ENTER(0x4001bcu);
L_4001bc:;
    c->r[0] = 0x9u;
    return;
}
void f_4001c4(Cpu32 *c) {
    FN_ENTER(0x4001c4u);
L_4001c4:;
    rt32_udf(c, 0x4001c4u); /* blx imm (Thumb interworking) */
}
void f_4001cc(Cpu32 *c) {
    FN_ENTER(0x4001ccu);
L_4001cc:;
    c->r[0] = 0x0u;
    return;
}
