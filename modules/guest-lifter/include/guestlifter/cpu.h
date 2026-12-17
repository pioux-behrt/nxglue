// Guest CPU state and helpers used by recompiled code.
#pragma once
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct __attribute__((aligned(16))) Cpu {
    uint64_t x[32];          // x0-x30 (x[31] unused; sp is separate)
    uint64_t sp;             // 256
    uint64_t pc;             // 264: target for indirect dispatch
    uint64_t nzcv;           // 272: flags in bits 31..28
    uint64_t tpidr;          // 280
    uint64_t tpidrro;        // 288
    uint64_t excl_addr;      // 296
    uint64_t excl_val;       // 304
    void *thread;            // 312: runtime thread object
    uint64_t fpcr;           // 320: guest FPCR/FPSR (portable FP/SIMD lowering only; the asm path uses the host's)
    uint64_t fpsr;           // 328
    uint64_t excl_val_hi;    // 336: high half of a 128-bit exclusive (LDXP/LDAXP X pair)
    uint32_t gate_flags;     // 344 (ABI 2): this thread's copy of g_fnprof (bit 0 profiling, bit 1 preemption), read by
                             // FN_ENTER / FN_ENTER_L / LOOP_EDGE; written by the runtime (rt_gate_*), never by generated code
    uint8_t _pad[512 - 348];
    __uint128_t v[32];       // 512
} Cpu;

_Static_assert(offsetof(Cpu, sp) == 256, "sp");
_Static_assert(offsetof(Cpu, pc) == 264, "pc");
_Static_assert(offsetof(Cpu, nzcv) == 272, "nzcv");
_Static_assert(offsetof(Cpu, fpcr) == 320, "fpcr");
_Static_assert(offsetof(Cpu, fpsr) == 328, "fpsr");
_Static_assert(offsetof(Cpu, gate_flags) == 344, "gate_flags");
_Static_assert(offsetof(Cpu, v) == 512, "v");

typedef void (*GuestFn)(Cpu *);

// ---- runtime services (runtime/*.c)
void rt_dispatch(Cpu *c);                 // call function at c->pc
void rt_svc(Cpu *c, uint32_t imm, uint64_t pc);
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) __attribute__((noreturn));
void rt_udf(Cpu *c, uint64_t pc) __attribute__((noreturn));
uint64_t rt_ticks(void);

// ---- guest setjmp (CONTRACTS r20; rt/sjlj_impl.h): glgen follows every lifted call to a function named setjmp with
// a site record and a host setjmp in the caller's frame, where the guest's longjmp comes back to (rt_sj_catch, from
// the dispatcher's miss path). The caller's register locals the guest's setjmp keeps are a volatile snapshot there.
#if defined(_WIN32)
typedef jmp_buf gl_sj_buf;
#define GL_SJ_SET(p) setjmp(*(p))
#define GL_SJ_JUMP(b) longjmp((b), 1)
#else
typedef sigjmp_buf gl_sj_buf;
#define GL_SJ_SET(p) sigsetjmp(*(p), 0)
#define GL_SJ_JUMP(b) siglongjmp((b), 1)
#endif
// the record of the setjmp call returning to ret (guest sp gsp at the call) made in host frame hframe
// (__builtin_frame_address(0) of the lifted caller); the caller host-setjmps into the returned buffer
gl_sj_buf *rt_sj_begin(Cpu *c, uint64_t ret, uint64_t gsp, const void *hframe);
void rt_sj_catch(Cpu *c);  // a live setjmp site at c->pc (guest sp c->sp): host-longjmps there; else returns

// ---- indirect branches: a per-site last-target cache in front of rt_dispatch (prop/guest-lifter/i4-dispatch-cache)
// Every BR / BLR on a register gets its own static word pointing at an entry {guest pc, function}. An entry never changes
// while guest code runs (rt/dispatch_impl.h builds them before any guest thread starts; a reboot that changes the
// module map turns the old ones into misses, pc = ~0), so one relaxed load of the word gives a pair that belongs
// together: no torn {pc, fn}, from any thread. A hit calls the function from the site itself (the host predicts each
// site on its own; the shared jump in rt_dispatch was one prediction for every indirect branch of the game). A miss
// asks rt_ic_miss, which does what rt_dispatch does (the table, then the slow lookup) and returns the entry to call;
// targets it does not cache (table off, unimplemented HLE, no function) come back as rt_ic_none = {~0, rt_dispatch},
// so they take exactly the old path. The word's low 4 bits count the site's refills: at 15 the site keeps its entry
// (a megamorphic site stops writing a shared line on every miss; its misses still go to the right target).
typedef struct __attribute__((aligned(16))) GlIcEnt { uint64_t pc; GuestFn fn; } GlIcEnt;
extern const GlIcEnt rt_ic_none;
const GlIcEnt *rt_ic_miss(Cpu *c, const GlIcEnt **site);
#define GL_IC_ENT_(s) ((const GlIcEnt *)((uintptr_t)__atomic_load_n(&(s), __ATOMIC_RELAXED) & ~(uintptr_t)15))
// BLR (c->pc and x30 set before): call, then continue
#define GL_IC_CALL(c) do { static const GlIcEnt *gl_ic_ = &rt_ic_none; const GlIcEnt *gl_e_ = GL_IC_ENT_(gl_ic_); \
    if (__builtin_expect(gl_e_->pc != (c)->pc, 0)) { gl_e_ = rt_ic_miss((c), &gl_ic_); } gl_e_->fn(c); } while (0)
// BR (c->pc set before): tail call
#define GL_IC_TAIL(c) { static const GlIcEnt *gl_ic_ = &rt_ic_none; const GlIcEnt *gl_e_ = GL_IC_ENT_(gl_ic_); \
    if (__builtin_expect(gl_e_->pc != (c)->pc, 0)) { gl_e_ = rt_ic_miss((c), &gl_ic_); } __attribute__((musttail)) return gl_e_->fn(c); }

#if defined(__aarch64__)
static inline uint64_t rt_get_fpcr(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
static inline uint64_t rt_get_fpsr(void) { uint64_t v; __asm__ volatile("mrs %0, fpsr" : "=r"(v)); return v; }
static inline void rt_set_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
static inline void rt_set_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" :: "r"(v)); }
#endif
// rt_host_fz(fpcr): the host's own flush-to-zero follows the guest FPCR.FZ (bit 24), nothing else changes (rounding
// mode, other control bits). fp_exact = relaxed (simd.h GL_FPCR_HOST, owner 11-29): relaxed functions run the bare
// host op, so the host flushes for them. x86-64: MXCSR.FTZ (bit 15) + DAZ (bit 6); AArch64: host FPCR.FZ. The
// control word is written only when it changes. Thread start (rt_set_fpcr(0)) and every guest MSR FPCR of a relaxed
// module call it; the mode is the host thread's, as on the asm path (fibers carry it: CONTRACTS 10, ctx_inherit).
#if defined(__x86_64__)
static inline void rt_host_fz(uint64_t fpcr) {
    uint32_t w, n;
    __asm__ volatile("stmxcsr %0" : "=m"(w));
    n = (fpcr & (1u << 24)) ? (w | 0x8040u) : (w & ~0x8040u);
    if (n != w) __asm__ volatile("ldmxcsr %0" : : "m"(n) : "memory");
}
#elif defined(__aarch64__)
static inline void rt_host_fz(uint64_t fpcr) {
    uint64_t w = rt_get_fpcr(), n = (w & ~(1ull << 24)) | (fpcr & (1ull << 24));
    if (n != w) __asm__ volatile("msr fpcr, %0" : : "r"(n) : "memory");
}
#else
static inline void rt_host_fz(uint64_t fpcr) { (void)fpcr; }
#endif
#if !defined(__aarch64__)
// Host FP state is not the guest's here: code lifted with --simd=c keeps FPCR/FPSR in Cpu (c->fpcr, zeroed
// with the Cpu). The host-side reset in thread start-up (rt_set_fpcr(0)) only clears the host flush-to-zero a host
// thread may inherit from its creator (a relaxed guest thread with FZ set, see rt_host_fz); exact code never sets it.
static inline uint64_t rt_get_fpcr(void) { return 0; }
static inline uint64_t rt_get_fpsr(void) { return 0; }
static inline void rt_set_fpcr(uint64_t v) { rt_host_fz(v); }
static inline void rt_set_fpsr(uint64_t v) { (void)v; }
#endif

// ---- memory: guest addresses are host addresses
typedef uint16_t __attribute__((aligned(1), may_alias)) u16u;
typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
typedef uint64_t __attribute__((aligned(1), may_alias)) u64u;
typedef uint8_t __attribute__((may_alias)) u8a;

// Function-entry profiler (runtime/fnprof.c, <PREFIX>_FNPROF) and core-gate preemption: one predictable branch per
// call when off. g_fnprof is the process-wide word (core/rt's preempt word); generated code reads the calling thread's
// copy in its Cpu (ABI 2: a load off c, no GOT access from the game code library), which the runtime keeps in step
// (rt/fnprof_impl.h rt_gate_publish; a stale value lasts until the next publish or context switch, as a relaxed read did).
extern volatile int g_fnprof;
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0);
#define GL_GATE(c) __atomic_load_n(&(c)->gate_flags, __ATOMIC_RELAXED)
#define FN_ENTER(a) do { if (__builtin_expect(GL_GATE(c), 0)) fnprof_hit(a, c->x[30], c->x[0]); } while (0)

#define LD8(a)  (*(const u8a *)(uintptr_t)(a))
#define LD16(a) (*(const u16u *)(uintptr_t)(a))
#define LD32(a) (*(const u32u *)(uintptr_t)(a))
#define LD64(a) (*(const u64u *)(uintptr_t)(a))
#define ST8(a, v)  (*(u8a *)(uintptr_t)(a) = (uint8_t)(v))
#define ST16(a, v) (*(u16u *)(uintptr_t)(a) = (uint16_t)(v))
#define ST32(a, v) (*(u32u *)(uintptr_t)(a) = (uint32_t)(v))
#define ST64(a, v) (*(u64u *)(uintptr_t)(a) = (uint64_t)(v))

// ---- exclusive monitor (emulated with compare-and-swap)
#define EXCL(N, T)                                                                         \
    static inline uint64_t ldx##N(Cpu *c, uint64_t a) {                                    \
        T v = __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_ACQUIRE);                        \
        c->excl_addr = a;                                                                  \
        c->excl_val = v;                                                                   \
        return v;                                                                          \
    }                                                                                      \
    static inline uint32_t stx##N(Cpu *c, uint64_t a, uint64_t v) {                        \
        if (c->excl_addr != a) return 1;                                                   \
        c->excl_addr = ~0ull;                                                              \
        T expected = (T)c->excl_val;                                                       \
        return !__atomic_compare_exchange_n((T *)(uintptr_t)a, &expected, (T)v, 0,         \
                                            __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);           \
    }                                                                                      \
    static inline uint64_t lda##N(uint64_t a) {                                            \
        return __atomic_load_n((T *)(uintptr_t)a, __ATOMIC_ACQUIRE);                       \
    }                                                                                      \
    static inline void stl##N(uint64_t a, uint64_t v) {                                    \
        __atomic_store_n((T *)(uintptr_t)a, (T)v, __ATOMIC_RELEASE);                       \
    }
EXCL(8, uint8_t)
EXCL(16, uint16_t)
EXCL(32, uint32_t)
EXCL(64, uint64_t)
// Compare-and-swap (CAS*, CASP W pair): returns the value memory held.
#define CASN(N, T)                                                                         \
    static inline uint64_t cas##N(uint64_t a, uint64_t expect, uint64_t v) {               \
        T e = (T)expect;                                                                   \
        __atomic_compare_exchange_n((T *)(uintptr_t)a, &e, (T)v, 0, __ATOMIC_SEQ_CST,      \
                                    __ATOMIC_SEQ_CST);                                     \
        return e;                                                                          \
    }
CASN(8, uint8_t)
CASN(16, uint16_t)
CASN(32, uint32_t)
CASN(64, uint64_t)
// 128-bit: LDXP/LDAXP = two plain loads (a torn read only makes the paired store fail, and the guest retries);
// STXP/STLXP and CASP X pair = a 16-byte compare-and-swap (cmpxchg16b on x86-64: x86-64-v3 has it; AArch64 inline).
static inline __uint128_t cas128(uint64_t a, __uint128_t expect, __uint128_t v) {
    __uint128_t e = expect;
    __atomic_compare_exchange_n((__uint128_t *)(uintptr_t)a, &e, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    return e;
}
static inline __uint128_t ldx128(Cpu *c, uint64_t a) {
    uint64_t lo = __atomic_load_n((uint64_t *)(uintptr_t)a, __ATOMIC_ACQUIRE);
    uint64_t hi = __atomic_load_n((uint64_t *)(uintptr_t)(a + 8), __ATOMIC_ACQUIRE);
    c->excl_addr = a;
    c->excl_val = lo;
    c->excl_val_hi = hi;
    return ((__uint128_t)hi << 64) | lo;
}
static inline uint32_t stx128(Cpu *c, uint64_t a, __uint128_t v) {
    if (c->excl_addr != a) return 1;
    c->excl_addr = ~0ull;
    __uint128_t e = ((__uint128_t)c->excl_val_hi << 64) | c->excl_val;
    return !__atomic_compare_exchange_n((__uint128_t *)(uintptr_t)a, &e, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
}

// ---- flags (packed NZCV in bits 31..28)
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
    (((uint64_t)(n) << 31) | ((uint64_t)(z) << 30) | ((uint64_t)(cy) << 29) | ((uint64_t)(v) << 28))

static inline uint64_t adds64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a + b;
    c->nzcv = MKFLAGS(r >> 63, r == 0, r < a, ((a ^ r) & (b ^ r)) >> 63);
    return r;
}
static inline uint64_t subs64(Cpu *c, uint64_t a, uint64_t b) {
    uint64_t r = a - b;
    c->nzcv = MKFLAGS(r >> 63, r == 0, a >= b, ((a ^ b) & (a ^ r)) >> 63);
    return r;
}
static inline uint32_t adds32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    c->nzcv = MKFLAGS(r >> 31, r == 0, r < a, ((a ^ r) & (b ^ r)) >> 31);
    return r;
}
static inline uint32_t subs32(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    c->nzcv = MKFLAGS(r >> 31, r == 0, a >= b, ((a ^ b) & (a ^ r)) >> 31);
    return r;
}
static inline uint64_t logic64(Cpu *c, uint64_t r) { c->nzcv = MKFLAGS(r >> 63, r == 0, 0, 0); return r; }
static inline uint32_t logic32(Cpu *c, uint32_t r) { c->nzcv = MKFLAGS(r >> 31, r == 0, 0, 0); return r; }

#define ADC_IMPL(N, S)                                                                     \
    static inline uint##N##_t adc##N(Cpu *c, uint##N##_t a, uint##N##_t b) {               \
        return a + b + (uint##N##_t)FLAG_C(c);                                             \
    }                                                                                      \
    static inline uint##N##_t sbc##N(Cpu *c, uint##N##_t a, uint##N##_t b) {               \
        return a - b - 1 + (uint##N##_t)FLAG_C(c);                                         \
    }                                                                                      \
    static inline uint##N##_t adcs##N(Cpu *c, uint##N##_t a, uint##N##_t b) {              \
        uint##N##_t cin = FLAG_C(c), r = a + b + cin;                                      \
        int carry = cin ? r <= a : r < a;                                                  \
        c->nzcv = MKFLAGS(r >> (N - 1), r == 0, carry, ((a ^ r) & (b ^ r)) >> (N - 1));    \
        return r;                                                                          \
    }                                                                                      \
    static inline uint##N##_t sbcs##N(Cpu *c, uint##N##_t a, uint##N##_t b) {              \
        return adcs##N(c, a, (uint##N##_t)~b);                                             \
    }
ADC_IMPL(64, )
ADC_IMPL(32, )

// ---- bit ops
#define ROR64(v, r) ((uint64_t)(v) >> ((r) & 63) | (uint64_t)(v) << ((64 - ((r) & 63)) & 63))
#define ROR32(v, r) ((uint32_t)(v) >> ((r) & 31) | (uint32_t)(v) << ((32 - ((r) & 31)) & 31))
static inline uint64_t clz64(uint64_t v) { return v ? __builtin_clzll(v) : 64; }
static inline uint32_t clz32(uint32_t v) { return v ? __builtin_clz(v) : 32; }
static inline uint64_t cls64(uint64_t v) { return clz64(v ^ (uint64_t)((int64_t)v >> 1)) - 1; }
static inline uint32_t cls32(uint32_t v) { return clz32(v ^ (uint32_t)((int32_t)v >> 1)) - 1; }
static inline uint64_t rbit64(uint64_t v) { return __builtin_bitreverse64(v); }
static inline uint32_t rbit32(uint32_t v) { return __builtin_bitreverse32(v); }
static inline uint32_t rev16_32(uint32_t v) { return ((v & 0x00ff00ffu) << 8) | ((v >> 8) & 0x00ff00ffu); }
static inline uint64_t rev16_64(uint64_t v) {
    return ((v & 0x00ff00ff00ff00ffull) << 8) | ((v >> 8) & 0x00ff00ff00ff00ffull);
}
static inline uint64_t rev32_64(uint64_t v) {
    return ((uint64_t)__builtin_bswap32((uint32_t)v)) | ((uint64_t)__builtin_bswap32((uint32_t)(v >> 32)) << 32);
}
static inline uint64_t udiv64(uint64_t a, uint64_t b) { return b ? a / b : 0; }
static inline uint32_t udiv32(uint32_t a, uint32_t b) { return b ? a / b : 0; }
static inline uint64_t sdiv64(uint64_t a, uint64_t b) {
    if (!b) return 0;
    if ((int64_t)a == INT64_MIN && (int64_t)b == -1) return a;
    return (uint64_t)((int64_t)a / (int64_t)b);
}
static inline uint32_t sdiv32(uint32_t a, uint32_t b) {
    if (!b) return 0;
    if ((int32_t)a == INT32_MIN && (int32_t)b == -1) return a;
    return (uint32_t)((int32_t)a / (int32_t)b);
}

// Portable FP/SIMD helpers for code lifted with --simd=c (default off AArch64; gen.py includes simd.h itself
// in that mode, so AArch64 hosts can build it too).
#if !defined(__cplusplus) && !defined(__aarch64__)
#include "simd.h"
#endif
