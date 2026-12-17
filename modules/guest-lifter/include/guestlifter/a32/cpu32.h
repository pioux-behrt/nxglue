// Guest CPU state and helpers for code recompiled from AArch32 (A32) modules (tools/a32/gen32.py).
// Guest addresses are 32-bit and identity-mapped: the runtime reserves the guest's 4 GB window at host address 0
// (mmap with MAP_FIXED_NOREPLACE above vm.mmap_min_addr), so a guest pointer is a host pointer.
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "cpu32_state.h"  // Cpu32, GuestFn32, rt32_*

extern volatile int g_fnprof;
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0);
#define FN_ENTER(a) do { if (__builtin_expect(g_fnprof, 0)) fnprof_hit(a, c->r[14], c->r[0]); } while (0)

// A call to the guest's setjmp (gen32.py): a host setjmp in this lifted function's frame and a snapshot of the guest
// registers setjmp keeps (runtime/a32/sjlj32.c); the guest's longjmp restores them and comes back here with r0 set.
// The guest registers must be in *c at the call (full sync: REGS=lazy flushes before and reloads after it).
#include <setjmp.h>
jmp_buf *rt32_setjmp_begin(Cpu32 *c);
#define RT32_SETJMP(c) do { if (!setjmp(*rt32_setjmp_begin(c))) (c)->r[0] = 0; } while (0)

// ---- memory
typedef uint16_t __attribute__((aligned(1), may_alias)) u16u;
typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
typedef uint64_t __attribute__((aligned(1), may_alias)) u64u;
typedef uint8_t __attribute__((may_alias)) u8a;
#include "guest32.h"  // GP / G2H / H2G
#define LD8(a)  (*(const u8a *)GP(a))
#define LD16(a) (*(const u16u *)GP(a))
#define LD32(a) (*(const u32u *)GP(a))
#define LD64(a) (*(const u64u *)GP(a))
#define LDS8(a)  ((uint32_t)(int32_t)(int8_t)LD8(a))
#define LDS16(a) ((uint32_t)(int32_t)(int16_t)LD16(a))
#define ST8(a, v)  (*(u8a *)GP(a) = (uint8_t)(v))
#define ST16(a, v) (*(u16u *)GP(a) = (uint16_t)(v))
#define ST32(a, v) (*(u32u *)GP(a) = (uint32_t)(v))
#define ST64(a, v) (*(u64u *)GP(a) = (uint64_t)(v))

// ---- exclusive monitor (compare-and-swap, as in the A64 runtime)
#define EXCL(N, T)                                                                         \
    static inline uint32_t ldrex##N(Cpu32 *c, uint32_t a) {                                  \
        T v = __atomic_load_n((T *)GP(a), __ATOMIC_ACQUIRE);                               \
        c->excl_addr = a; c->excl_val = v; return (uint32_t)v;                             \
    }                                                                                      \
    static inline uint32_t strex##N(Cpu32 *c, uint32_t a, uint32_t v) {                      \
        if (c->excl_addr != a) return 1;                                                   \
        c->excl_addr = ~0u;                                                                \
        T expected = (T)c->excl_val;                                                       \
        return !__atomic_compare_exchange_n((T *)GP(a), &expected, (T)v, 0,                \
                                            __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);           \
    }
EXCL(8, uint8_t)
EXCL(16, uint16_t)
EXCL(32, uint32_t)
static inline uint64_t ldrexd(Cpu32 *c, uint32_t a) {
    uint64_t v = __atomic_load_n((uint64_t *)GP(a), __ATOMIC_ACQUIRE);
    c->excl_addr = a; c->excl_val = v; return v;
}
static inline uint32_t strexd(Cpu32 *c, uint32_t a, uint64_t v) {
    if (c->excl_addr != a) return 1;
    c->excl_addr = ~0u;
    uint64_t expected = c->excl_val;
    return !__atomic_compare_exchange_n((uint64_t *)GP(a), &expected, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}
// LDA / STL are RCsc (an STL then an LDA to another address stay in order), which C's acquire / release allows to
// reorder; sequentially consistent accesses keep that (the A64 lineage's LDAR / STLR fix)
#define LDA(N, T, a) ((uint32_t)__atomic_load_n((T *)GP(a), __ATOMIC_SEQ_CST))
#define STL(T, a, v) __atomic_store_n((T *)GP(a), (T)(v), __ATOMIC_SEQ_CST)

// ---- flags
#define FLAG_N(c) (((c)->nzcv >> 31) & 1)
#define FLAG_Z(c) (((c)->nzcv >> 30) & 1)
#define FLAG_C(c) (((c)->nzcv >> 29) & 1)
#define FLAG_V(c) (((c)->nzcv >> 28) & 1)
#define COND_EQ(c) (FLAG_Z(c))
#define COND_NE(c) (!FLAG_Z(c))
#define COND_CS(c) (FLAG_C(c))
#define COND_CC(c) (!FLAG_C(c))
#define COND_MI(c) (FLAG_N(c))
#define COND_PL(c) (!FLAG_N(c))
#define COND_VS(c) (FLAG_V(c))
#define COND_VC(c) (!FLAG_V(c))
#define COND_HI(c) (FLAG_C(c) && !FLAG_Z(c))
#define COND_LS(c) (!(FLAG_C(c) && !FLAG_Z(c)))
#define COND_GE(c) (FLAG_N(c) == FLAG_V(c))
#define COND_LT(c) (FLAG_N(c) != FLAG_V(c))
#define COND_GT(c) (!FLAG_Z(c) && FLAG_N(c) == FLAG_V(c))
#define COND_LE(c) (!(!FLAG_Z(c) && FLAG_N(c) == FLAG_V(c)))
#define MKFLAGS(n, z, cy, v) \
    (((uint32_t)(n) << 31) | ((uint32_t)(z) << 30) | ((uint32_t)(cy) << 29) | ((uint32_t)(v) << 28))

static inline uint32_t adds32(Cpu32 *c, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    c->nzcv = MKFLAGS(r >> 31, r == 0, r < a, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}
static inline uint32_t subs32(Cpu32 *c, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    c->nzcv = MKFLAGS(r >> 31, r == 0, a >= b, ((a ^ b) & (a ^ r)) >> 31);
    return r;
}
static inline uint32_t adc32(Cpu32 *c, uint32_t a, uint32_t b) { return a + b + FLAG_C(c); }
static inline uint32_t sbc32(Cpu32 *c, uint32_t a, uint32_t b) { return a - b - 1 + FLAG_C(c); }
static inline uint32_t adcs32(Cpu32 *c, uint32_t a, uint32_t b) {
    uint32_t cin = FLAG_C(c), r = a + b + cin;
    int carry = cin ? r <= a : r < a;
    c->nzcv = MKFLAGS(r >> 31, r == 0, carry, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}
static inline uint32_t sbcs32(Cpu32 *c, uint32_t a, uint32_t b) { return adcs32(c, a, ~b); }
// logical ops with S: N, Z from the result, C from the shifter, V kept
static inline uint32_t logic_c(Cpu32 *c, uint32_t r, uint32_t carry) {
    c->nzcv = (c->nzcv & 0x10000000u) | MKFLAGS(r >> 31, r == 0, carry & 1, 0);
    return r;
}
static inline uint32_t logic_nz(Cpu32 *c, uint32_t r) {  // carry unchanged
    c->nzcv = (c->nzcv & 0x30000000u) | MKFLAGS(r >> 31, r == 0, 0, 0);
    return r;
}
static inline uint64_t logic_nz64(Cpu32 *c, uint64_t r) {
    c->nzcv = (c->nzcv & 0x30000000u) | MKFLAGS(r >> 63, r == 0, 0, 0);
    return r;
}

// ---- shifts (register amounts use the bottom byte; A32 semantics for amounts >= 32)
#define ROR32(v, r) ((uint32_t)(v) >> ((r) & 31) | (uint32_t)(v) << ((32 - ((r) & 31)) & 31))
static inline uint32_t sh_lsl(uint32_t v, uint32_t n) { n &= 0xFF; return n >= 32 ? 0 : v << n; }
static inline uint32_t sh_lsr(uint32_t v, uint32_t n) { n &= 0xFF; return n >= 32 ? 0 : v >> n; }
static inline uint32_t sh_asr(uint32_t v, uint32_t n) { n &= 0xFF; return (uint32_t)((int32_t)v >> (n >= 32 ? 31 : n)); }
static inline uint32_t sh_ror(uint32_t v, uint32_t n) { return ROR32(v, n & 0xFF); }
// carry-out variants: *co gets the shifter carry (cin when the amount is 0)
static inline uint32_t sh_lsl_c(uint32_t v, uint32_t n, uint32_t cin, uint32_t *co) {
    n &= 0xFF;
    if (!n) { *co = cin; return v; }
    if (n < 32) { *co = (v >> (32 - n)) & 1; return v << n; }
    *co = n == 32 ? v & 1 : 0; return 0;
}
static inline uint32_t sh_lsr_c(uint32_t v, uint32_t n, uint32_t cin, uint32_t *co) {
    n &= 0xFF;
    if (!n) { *co = cin; return v; }
    if (n < 32) { *co = (v >> (n - 1)) & 1; return v >> n; }
    *co = n == 32 ? v >> 31 : 0; return 0;
}
static inline uint32_t sh_asr_c(uint32_t v, uint32_t n, uint32_t cin, uint32_t *co) {
    n &= 0xFF;
    if (!n) { *co = cin; return v; }
    if (n < 32) { *co = (v >> (n - 1)) & 1; return (uint32_t)((int32_t)v >> n); }
    *co = v >> 31; return (uint32_t)((int32_t)v >> 31);
}
static inline uint32_t sh_ror_c(uint32_t v, uint32_t n, uint32_t cin, uint32_t *co) {
    n &= 0xFF;
    if (!n) { *co = cin; return v; }
    uint32_t r = ROR32(v, n);
    *co = r >> 31; return r;
}

// ---- bit ops
static inline uint32_t clz32(uint32_t v) { return v ? __builtin_clz(v) : 32; }
static inline uint32_t rbit32(uint32_t v) { return __builtin_bitreverse32(v); }
static inline uint32_t rev16_32(uint32_t v) { return ((v & 0x00ff00ffu) << 8) | ((v >> 8) & 0x00ff00ffu); }
static inline uint32_t revsh32(uint32_t v) { return (uint32_t)(int32_t)(int16_t)__builtin_bswap16((uint16_t)v); }
static inline uint32_t udiv32(uint32_t a, uint32_t b) { return b ? a / b : 0; }
static inline uint32_t sdiv32(uint32_t a, uint32_t b) {
    if (!b) return 0;
    if ((int32_t)a == INT32_MIN && (int32_t)b == -1) return a;
    return (uint32_t)((int32_t)a / (int32_t)b);
}
static inline uint32_t ubfx32(uint32_t v, uint32_t lsb, uint32_t w) { return w >= 32 ? v : (v >> lsb) & ((1u << w) - 1); }
static inline uint32_t sbfx32(uint32_t v, uint32_t lsb, uint32_t w) {
    return (uint32_t)((int32_t)(v << (32 - lsb - w)) >> (32 - w));
}
static inline uint32_t bfi32(uint32_t d, uint32_t s, uint32_t lsb, uint32_t w) {
    uint32_t m = (w >= 32 ? ~0u : ((1u << w) - 1)) << lsb;
    return (d & ~m) | ((s << lsb) & m);
}
static inline uint32_t ssat32(Cpu32 *c, int64_t v, uint32_t bits) {
    int64_t hi = ((int64_t)1 << (bits - 1)) - 1, lo = -((int64_t)1 << (bits - 1));
    if (v > hi) { c->q = 1; return (uint32_t)hi; }
    if (v < lo) { c->q = 1; return (uint32_t)lo; }
    return (uint32_t)v;
}
static inline uint32_t usat32(Cpu32 *c, int64_t v, uint32_t bits) {
    int64_t hi = bits >= 32 ? 0xFFFFFFFFll : ((int64_t)1 << bits) - 1;
    if (v > hi) { c->q = 1; return (uint32_t)hi; }
    if (v < 0) { c->q = 1; return 0; }
    return (uint32_t)v;
}
static inline uint32_t qadd32(Cpu32 *c, uint32_t a, uint32_t b) { return ssat32(c, (int64_t)(int32_t)a + (int32_t)b, 32); }
static inline uint32_t qsub32(Cpu32 *c, uint32_t a, uint32_t b) { return ssat32(c, (int64_t)(int32_t)a - (int32_t)b, 32); }
static inline uint32_t sel32(Cpu32 *c, uint32_t a, uint32_t b) {
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) r |= (((c->ge >> (16 + i)) & 1) ? a : b) & (0xFFu << (8 * i));
    return r;
}
// parallel add / subtract (uadd8, usub8, uqadd8 ... as used by the SDK's string / memory routines)
static inline uint32_t uadd8(Cpu32 *c, uint32_t a, uint32_t b) {
    uint32_t r = 0, ge = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t s = ((a >> 8 * i) & 0xFF) + ((b >> 8 * i) & 0xFF);
        r |= (s & 0xFF) << 8 * i; ge |= (s >= 0x100) << i;
    }
    c->ge = ge << 16; return r;
}
static inline uint32_t usub8(Cpu32 *c, uint32_t a, uint32_t b) {
    uint32_t r = 0, ge = 0;
    for (int i = 0; i < 4; i++) {
        int32_t s = (int32_t)((a >> 8 * i) & 0xFF) - (int32_t)((b >> 8 * i) & 0xFF);
        r |= ((uint32_t)s & 0xFF) << 8 * i; ge |= (s >= 0) << i;
    }
    c->ge = ge << 16; return r;
}
// Parallel add / subtract, all six prefixes (A32 media op1 1-3 signed, 5-7 unsigned; op2 0 add16, 1 asx, 2 sax,
// 3 sub16, 4 add8, 7 sub8). kind: 0 plain (sets GE), 1 saturating, 2 halving.
static inline uint32_t par_addsub(Cpu32 *c, uint32_t a, uint32_t b, int is_signed, int kind, int op) {
    int w = op >= 4 ? 8 : 16, lanes = 32 / w;
    uint32_t r = 0, ge = 0;
    for (int i = 0; i < lanes; i++) {
        int sh = i * w;
        int64_t x, y;
        int bi = i;
        if (op == 1 || op == 2) bi = i ^ 1;  // asx / sax: exchange the halves of b
        uint32_t ua = (a >> sh) & ((1u << w) - 1), ub = (b >> (bi * w)) & ((1u << w) - 1);
        if (is_signed) { x = (int64_t)(int32_t)(ua << (32 - w)) >> (32 - w); y = (int64_t)(int32_t)(ub << (32 - w)) >> (32 - w); }
        else { x = ua; y = ub; }
        int add = op == 0 || op == 4 || (op == 1 && i == 1) || (op == 2 && i == 0);
        int64_t v = add ? x + y : x - y;
        if (kind == 0) {
            if (is_signed) ge |= (uint32_t)(v >= 0) << i;
            else ge |= (uint32_t)(add ? v >= (1ll << w) : v >= 0) << i;
        } else if (kind == 1) {
            int64_t lo = is_signed ? -(1ll << (w - 1)) : 0, hi = is_signed ? (1ll << (w - 1)) - 1 : (1ll << w) - 1;
            v = v < lo ? lo : v > hi ? hi : v;
        } else {
            v >>= 1;
        }
        r |= ((uint32_t)v & ((1u << w) - 1)) << sh;
    }
    if (kind == 0) c->ge = (w == 16 ? ((ge & 1) * 3 | (ge & 2) * 6) : ge) << 16;
    return r;
}
static inline uint32_t uqadd8(uint32_t a, uint32_t b) {
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) { uint32_t s = ((a >> 8 * i) & 0xFF) + ((b >> 8 * i) & 0xFF); r |= (s > 0xFF ? 0xFF : s) << 8 * i; }
    return r;
}
static inline uint32_t uqsub8(uint32_t a, uint32_t b) {
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) { int32_t s = (int32_t)((a >> 8 * i) & 0xFF) - (int32_t)((b >> 8 * i) & 0xFF); r |= (uint32_t)(s < 0 ? 0 : s) << 8 * i; }
    return r;
}
static inline uint32_t usad8(uint32_t a, uint32_t b) {
    uint32_t r = 0;
    for (int i = 0; i < 4; i++) { int32_t x = (int32_t)((a >> 8 * i) & 0xFF) - (int32_t)((b >> 8 * i) & 0xFF); r += x < 0 ? -x : x; }
    return r;
}
static inline uint32_t crc32_le(uint32_t crc, uint32_t v, int bytes, uint32_t poly) {
    for (int i = 0; i < bytes * 8; i++) {
        uint32_t bit = (crc ^ (v >> i)) & 1;
        crc = (crc >> 1) ^ (bit ? poly : 0);
    }
    return crc;
}
// MRS APSR / MSR APSR_nzcvq,g
static inline uint32_t rd_apsr(Cpu32 *c) { return c->nzcv | (c->q ? 1u << 27 : 0) | c->ge | 0x10; }
static inline void wr_apsr(Cpu32 *c, uint32_t v, int mask) {  // mask bit 3: nzcvq, bit 2: g
    if (mask & 8) { c->nzcv = v & 0xF0000000u; c->q = (v >> 27) & 1; }
    if (mask & 4) c->ge = v & 0x000F0000u;
}

// ---- VFP
// compare result into FPSCR.NZCV (vmrs APSR_nzcv, fpscr copies it to the flags): = 0110, < 1000, > 0010, unordered 0011
static inline void vfp_cmp(Cpu32 *c, double a, double b) {
    uint32_t f = (a == b) ? 0x6u : (a < b) ? 0x8u : (a > b) ? 0x2u : 0x3u;
    c->fpscr = (c->fpscr & 0x0FFFFFFFu) | (f << 28);
}
static inline float vfp_nan32(float x) { return x; }
static inline int32_t f2s32(double v) {  // round toward zero, saturating, NaN -> 0 (vcvt.s32.f32)
    if (v != v) return 0;
    if (v >= 2147483647.0) return INT32_MAX;
    if (v <= -2147483648.0) return INT32_MIN;
    return (int32_t)v;
}
static inline uint32_t f2u32(double v) {
    if (v != v || v <= 0) return 0;
    if (v >= 4294967295.0) return UINT32_MAX;
    return (uint32_t)v;
}
static inline int32_t f2s32_rn(double v) { return f2s32(nearbyint(v)); }  // vcvtr (FPSCR rounding = nearest)
static inline uint32_t f2u32_rn(double v) { return f2u32(nearbyint(v)); }
static inline float fmaxnm32(float a, float b) { return fmaxf(a, b); }
static inline float fminnm32(float a, float b) { return fminf(a, b); }
static inline float h2f(uint16_t h) {
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (h >> 10) & 0x1F, m = h & 0x3FF, u;
    if (e == 0) {
        if (!m) u = s;
        else { e = 127 - 15 + 1; while (!(m & 0x400)) { m <<= 1; e--; } m &= 0x3FF; u = s | (e << 23) | (m << 13); }
    } else if (e == 31) u = s | 0x7F800000u | ((m ? m | 0x200 : 0) << 13);  // (a signalling NaN comes out quiet)
    else u = s | ((e + 127 - 15) << 23) | (m << 13);
    float f; memcpy(&f, &u, 4); return f;
}
static inline uint16_t f2h(float f) {
    uint32_t u; memcpy(&u, &f, 4);
    uint32_t s = (u >> 16) & 0x8000; int32_t e = (int32_t)((u >> 23) & 0xFF) - 127 + 15; uint32_t m = u & 0x7FFFFF;
    if (((u >> 23) & 0xFF) == 0xFF) return (uint16_t)(s | 0x7C00 | (m ? 0x200 : 0));
    if (e >= 31) return (uint16_t)(s | 0x7C00);
    if (e <= 0) {
        if (e < -10) return (uint16_t)s;
        m |= 0x800000; uint32_t sh = (uint32_t)(14 - e), r = m >> sh, rem = m & ((1u << sh) - 1), half = 1u << (sh - 1);
        if (rem > half || (rem == half && (r & 1))) r++;
        return (uint16_t)(s | r);
    }
    uint32_t r = (uint32_t)(e << 10) | (m >> 13), rem = m & 0x1FFF;
    if (rem > 0x1000 || (rem == 0x1000 && (r & 1))) r++;
    return (uint16_t)(s | r);
}
// reciprocal / reciprocal square root estimates and steps (NEON / VFP vrecpe, vrsqrte, vrecps, vrsqrts)
// NEON float results: the default NaN for any NaN, denormals flushed to a signed zero (the standard FPSCR's DN, FZ)
static inline float neon_f(float x) {
    uint32_t b;
    memcpy(&b, &x, 4);
    uint32_t e = b & 0x7F800000u;
    if (e == 0x7F800000u) {
        if (b & 0x7FFFFFu) b = 0x7FC00000u;
    } else if (!e) {
        b &= 0x80000000u;
    }
    memcpy(&x, &b, 4);
    return x;
}
// NEON float inputs: a denormal operand is a signed zero (Advanced SIMD in AArch32 always runs with the standard FPSCR,
// FZ = 1: FPUnpack flushes single-precision denormal inputs); NaNs and every other value pass unchanged. Only the
// arithmetic and compare lowerings flush their inputs: VMAX / VMIN / VPMAX / VPMIN / VMAXNM / VMINNM commute with the
// flush (it is monotonic), so their output flush (neon_f) is enough; VNEG / VABS are sign-bit operations (no flush)
static inline float neon_z(float x) {
    uint32_t b;
    memcpy(&b, &x, 4);
    if (!(b & 0x7F800000u)) b &= 0x80000000u;
    memcpy(&x, &b, 4);
    return x;
}
// NEON f32 multiply / fused multiply-add: FZ tests tininess BEFORE rounding (FPRound), so an exact result just below
// 2^-126 that rounds up to the smallest normal is a signed zero on the CPU. Only a result of exactly +-2^-126 is in
// doubt (with flushed operands a sum is exact there): recheck it exactly (the product in double; the fused form with
// TwoSum). The rare branch keeps the common path at one compare.
static inline float neon_mulf(float a, float b) {
    float r = a * b;
    if (__builtin_expect(fabsf(r) == 0x1p-126f, 0) && fabs((double)a * b) < 0x1p-126) r = copysignf(0.0f, r);
    return r;
}
static inline int neon_fma_tiny(float a, float b, float d) {  // exact a * b + d below 2^-126 in magnitude?
    double p = (double)a * b, s = p + d, v = s - p, err = (p - (s - v)) + ((double)d - v);  // (TwoSum: s + err exact)
    return fabs(s) < 0x1p-126 || (fabs(s) == 0x1p-126 && err != 0 && signbit(err) != signbit(s));
}
static inline float neon_fmaf(float a, float b, float d) {
    float r = fmaf(a, b, d);
    if (__builtin_expect(fabsf(r) == 0x1p-126f, 0) && neon_fma_tiny(a, b, d)) r = copysignf(0.0f, r);
    return r;
}
// VRECPE / VRSQRTE .F32: the architecture's 8-bit estimates (FPRecipEstimate / FPRSqrtEstimate with FZ and DN set),
// bit for bit, so the Newton steps games run after them give the same results as on the console
static inline float neon_bits_f(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline float frecpe32(float x) {
    uint32_t b;
    memcpy(&b, &x, 4);
    uint32_t sign = b & 0x80000000u, e = (b >> 23) & 0xFF, f = b & 0x7FFFFFu;
    if (e == 0xFF) return f ? neon_bits_f(0x7FC00000u) : neon_bits_f(sign);       // NaN; +-inf -> +-0
    if (e == 0) return neon_bits_f(sign | 0x7F800000u);                           // +-0 and (flushed) denormals
    if (e >= 253) return neon_bits_f(sign);                                       // |x| >= 2^126: the result underflows
    uint32_t a = 256 + (f >> 15);                                                 // '1':fraction<22:15>
    a = a * 2 + 1;
    uint32_t r = ((1u << 19) / a + 1) / 2;                                        // 256..511
    return neon_bits_f(sign | (uint32_t)(253 - e) << 23 | (r & 0xFF) << 15);
}
static inline float frsqrte32(float x) {
    uint32_t b;
    memcpy(&b, &x, 4);
    uint32_t e = (b >> 23) & 0xFF, f = b & 0x7FFFFFu;
    if (e == 0xFF && f) return neon_bits_f(0x7FC00000u);                          // NaN
    if (e == 0) return neon_bits_f((b & 0x80000000u) | 0x7F800000u);              // +-0, denormals: +-inf
    if (b & 0x80000000u) return neon_bits_f(0x7FC00000u);                         // negative
    if (e == 0xFF) return 0.0f;                                                   // +inf
    uint32_t a = (e & 1) ? 128 + (f >> 16) : 256 + (f >> 15);                     // odd: '01':frac<22:16>; even: '1':frac<22:15>
    if (a < 256) a = a * 2 + 1;
    else a = ((a >> 1) << 1), a = (a + 1) * 2;
    uint32_t bb = 512;
    while ((uint64_t)a * (bb + 1) * (bb + 1) < (1ull << 28)) bb++;
    uint32_t r = (bb + 1) / 2;                                                    // 256..511
    return neon_bits_f((uint32_t)((380 - e) / 2) << 23 | (r & 0xFF) << 15);
}
// VRECPS / VRSQRTS (AArch32: FPRecipStep / FPRSqrtStep, not fused as the A64 FRECPS / FRSQRTS are): the product is
// rounded and flushed first, then 2 - p / (3 - p) / 2; inf * 0 gives 2.0 / 1.5 (the operands are already flushed)
static inline float frecps32(float a, float b) {
    if ((isinf(a) && b == 0) || (a == 0 && isinf(b))) return 2.0f;
    return 2.0f - neon_f(neon_mulf(a, b));
}
static inline float frsqrts32(float a, float b) {
    if ((isinf(a) && b == 0) || (a == 0 && isinf(b))) return 1.5f;
    return (3.0f - neon_f(neon_mulf(a, b))) * 0.5f;  // (the halving is exact above the flushed range)
}

// NEON register views: byte offsets into c->v (d n = 8n, q n = 16n, s n = 4n)
#define VB(o)  ((uint8_t *)&c->v.b[(o)])
#define VU8(o) ((uint8_t *)&c->v.b[(o)])
#define VS8(o) ((int8_t *)&c->v.b[(o)])
#define VU16(o) ((uint16_t *)&c->v.b[(o)])
#define VS16(o) ((int16_t *)&c->v.b[(o)])
#define VU32(o) ((uint32_t *)&c->v.b[(o)])
#define VS32(o) ((int32_t *)&c->v.b[(o)])
#define VU64(o) ((uint64_t *)&c->v.b[(o)])
#define VS64(o) ((int64_t *)&c->v.b[(o)])
#define VF32(o) ((float *)&c->v.b[(o)])
#define VF64(o) ((double *)&c->v.b[(o)])

// smlaxy / smlawy accumulate: Q set on signed overflow, no saturation
// VSQRT of a negative number gives the default NaN (positive; x86's sqrt gives a negative one)
static inline float vsqrt32(float x) { return x < 0 ? __builtin_nanf("") : sqrtf(x); }
static inline double vsqrt64(double x) { return x < 0 ? __builtin_nan("") : sqrt(x); }
// NEON VMAX / VMIN / VPMAX / VPMIN (.f32): a NaN operand gives the default NaN (Advanced SIMD runs with DN set);
// -0 is below +0
static inline float neon_maxf(float x, float y) {
    if (x != x || y != y) return __builtin_nanf("");
    if (x == 0 && y == 0) return signbit(x) ? y : x;
    return x > y ? x : y;
}
static inline float neon_minf(float x, float y) {
    if (x != x || y != y) return __builtin_nanf("");
    if (x == 0 && y == 0) return signbit(x) ? x : y;
    return x < y ? x : y;
}
// VMULL.P8: carry-less product, 16 bits
static inline uint16_t pmull8(uint16_t a, uint16_t b) {
    uint16_t r = 0;
    for (int i = 0; i < 8; i++)
        if (b & (1u << i)) r ^= (uint16_t)(a << i);
    return r;
}
// VRECPE / VRSQRTE .U32: 9-bit fixed-point estimates (UnsignedRecipEstimate / UnsignedRSqrtEstimate)
static inline uint32_t urecpe32(uint32_t x) {
    if (!(x >> 31)) return 0xFFFFFFFFu;
    uint32_t a = (x >> 23) * 2 + 1;                                               // 256..511 -> units of 1/512
    return (((1u << 19) / a + 1) / 2) << 23;
}
static inline uint32_t ursqrte32(uint32_t x) {
    if (!(x >> 30)) return 0xFFFFFFFFu;
    uint32_t a = x >> 23;                                                         // 128..511
    if (a < 256) a = a * 2 + 1;
    else a = ((a >> 1) << 1), a = (a + 1) * 2;
    uint32_t b = 512;
    while ((uint64_t)a * (b + 1) * (b + 1) < (1ull << 28)) b++;
    return ((b + 1) / 2) << 23;
}
// VMUL.P8: carry-less product, low 8 bits
static inline uint8_t pmul8(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    for (int i = 0; i < 8; i++)
        if (b & (1u << i)) r ^= (uint8_t)(a << i);
    return r;
}

static inline uint32_t acc_q(Cpu32 *c, uint32_t p, uint32_t a) {
    int64_t r = (int64_t)(int32_t)p + (int32_t)a;
    if (r != (int32_t)r) c->q = 1;
    return (uint32_t)r;
}
static inline void rt_yield_hint(void) {}
static inline int64_t sat_i64(int64_t v, int64_t lo, int64_t hi) { return v < lo ? lo : v > hi ? hi : v; }
// vshl (register): shift by the signed bottom byte of the other operand's lane (negative = right)
static inline uint64_t vshl_lane(uint64_t v, int8_t sh, int bits, int is_signed) {
    uint64_t m = bits == 64 ? ~0ull : ((1ull << bits) - 1);
    if (sh >= 0) return sh >= bits ? 0 : (v << sh) & m;
    int r = -sh;
    if (is_signed) {
        int64_t sv = (int64_t)(v << (64 - bits)) >> (64 - bits);
        return (uint64_t)(sv >> (r >= bits ? bits - 1 : r)) & m;
    }
    return r >= bits ? 0 : (v & m) >> r;
}

// VRSHL: as vshl_lane, a right shift (negative amount) rounding to nearest (adds 1 << (r - 1) first)
static inline uint64_t vrshl_lane(uint64_t v, int8_t sh, int bits, int is_signed) {
    uint64_t m = bits == 64 ? ~0ull : ((1ull << bits) - 1);
    if (sh >= 0) return sh >= bits ? 0 : (v << sh) & m;
    int r = -sh;
    if (r > bits) return 0;
    if (is_signed) {
        __int128 x = (int64_t)(v << (64 - bits)) >> (64 - bits);
        return (uint64_t)((x + ((__int128)1 << (r - 1))) >> r) & m;
    }
    unsigned __int128 x = v & m;
    return (uint64_t)((x + ((unsigned __int128)1 << (r - 1))) >> r) & m;
}

#include "crypto32.h"  // (AES / SHA for vfp32.py; static inline, costs nothing unused)
