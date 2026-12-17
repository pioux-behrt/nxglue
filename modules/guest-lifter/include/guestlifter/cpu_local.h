// Helpers for code generated with gen.py --regs lazy|strict (tools/reglocal.py): flags live in a local.
#pragma once
#include "cpu.h"
typedef uint8_t V16 __attribute__((vector_size(16)));
// Function entry check (profiler / core-gate preemption flag) with its slow path out of line and preserving every
// register, so a leaf function needs no stack frame for it.
#if defined(__aarch64__) && defined(__clang__)
#define FN_SLOW_CC __attribute__((noinline, cold, preserve_most))
#else
#define FN_SLOW_CC __attribute__((noinline, cold))
#endif
static FN_SLOW_CC void fn_enter_slow(Cpu *c, uint64_t a) { fnprof_hit(a, c->x[30], c->x[0]); }
// glgen emits it only in functions that call, leave the function or loop (leaves have none) unless the profile sets
// fnprof = on (every function: complete entry counts)
#define FN_ENTER_L(a) do { if (__builtin_expect(GL_GATE(c), 0)) fn_enter_slow(c, a); } while (0)
// Loop back edge: the compiler barrier of every back edge (keeps guest loads of a spin-wait in the loop) plus a core-gate
// preemption point (bit 1: a higher-priority thread waits for this core; a spin loop has no function entry). glgen
// emits it on the back edges of functions that call (their leaf callees have no entry check, so a loop around a leaf
// call needs it: L2e), and on every back edge with --preempt loop_edge; elsewhere the plain barrier. +2 instructions.
void kernel_preempt_point(void);
static FN_SLOW_CC void loop_edge_slow(void) { kernel_preempt_point(); }
#define LOOP_EDGE() do { __asm__ volatile("" ::: "memory"); if (__builtin_expect(GL_GATE(c) & 2, 0)) loop_edge_slow(); } while (0)
#define LFLAG_N(f) (((f) >> 31) & 1)
#define LFLAG_Z(f) (((f) >> 30) & 1)
#define LFLAG_C(f) (((f) >> 29) & 1)
#define LFLAG_V(f) (((f) >> 28) & 1)
#define LCOND_EQ(f) (LFLAG_Z(f))
#define LCOND_NE(f) (!LFLAG_Z(f))
#define LCOND_CS(f) (LFLAG_C(f))
#define LCOND_CC(f) (!LFLAG_C(f))
#define LCOND_MI(f) (LFLAG_N(f))
#define LCOND_PL(f) (!LFLAG_N(f))
#define LCOND_VS(f) (LFLAG_V(f))
#define LCOND_VC(f) (!LFLAG_V(f))
#define LCOND_HI(f) (LFLAG_C(f) && !LFLAG_Z(f))
#define LCOND_LS(f) (!(LFLAG_C(f) && !LFLAG_Z(f)))
#define LCOND_GE(f) (LFLAG_N(f) == LFLAG_V(f))
#define LCOND_LT(f) (LFLAG_N(f) != LFLAG_V(f))
#define LCOND_GT(f) (!LFLAG_Z(f) && LFLAG_N(f) == LFLAG_V(f))
#define LCOND_LE(f) (!(!LFLAG_Z(f) && LFLAG_N(f) == LFLAG_V(f)))
#define L_ARITH(N)                                                                                        \
    static inline uint##N##_t l_adds##N(uint64_t *f, uint##N##_t a, uint##N##_t b) {                      \
        uint##N##_t r = a + b;                                                                            \
        *f = MKFLAGS(r >> (N - 1), r == 0, r < a, ((a ^ r) & (b ^ r)) >> (N - 1));                        \
        return r;                                                                                         \
    }                                                                                                     \
    static inline uint##N##_t l_subs##N(uint64_t *f, uint##N##_t a, uint##N##_t b) {                      \
        uint##N##_t r = a - b;                                                                            \
        *f = MKFLAGS(r >> (N - 1), r == 0, a >= b, ((a ^ b) & (a ^ r)) >> (N - 1));                       \
        return r;                                                                                         \
    }                                                                                                     \
    static inline uint##N##_t l_logic##N(uint64_t *f, uint##N##_t r) {                                    \
        *f = MKFLAGS(r >> (N - 1), r == 0, 0, 0);                                                         \
        return r;                                                                                         \
    }                                                                                                     \
    static inline uint##N##_t l_adc##N(uint64_t *f, uint##N##_t a, uint##N##_t b) {                       \
        return a + b + (uint##N##_t)LFLAG_C(*f);                                                          \
    }                                                                                                     \
    static inline uint##N##_t l_sbc##N(uint64_t *f, uint##N##_t a, uint##N##_t b) {                       \
        return a - b - 1 + (uint##N##_t)LFLAG_C(*f);                                                      \
    }                                                                                                     \
    static inline uint##N##_t l_adcs##N(uint64_t *f, uint##N##_t a, uint##N##_t b) {                      \
        uint##N##_t cin = LFLAG_C(*f), r = a + b + cin;                                                   \
        int carry = cin ? r <= a : r < a;                                                                 \
        *f = MKFLAGS(r >> (N - 1), r == 0, carry, ((a ^ r) & (b ^ r)) >> (N - 1));                        \
        return r;                                                                                         \
    }                                                                                                     \
    static inline uint##N##_t l_sbcs##N(uint64_t *f, uint##N##_t a, uint##N##_t b) {                      \
        return l_adcs##N(f, a, (uint##N##_t)~b);                                                          \
    }
L_ARITH(64)
L_ARITH(32)
