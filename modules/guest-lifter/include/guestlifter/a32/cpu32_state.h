// The A32 guest register file and the runtime calls generated code makes. Separate from cpu32.h (the helpers of
// generated code) so the runtime, which keeps cpu.h's AAPCS64-shaped Cpu as the view SVC / HLE code reads, can name
// Cpu32 next to it.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct __attribute__((aligned(16))) Cpu32 {
    uint32_t r[16];          // r0-r14 (r[15] unused: the PC is a constant in generated code)
    uint32_t nzcv;           // 64: flags in bits 31..28
    uint32_t q;              // 68: sticky saturation (APSR.Q)
    uint32_t ge;             // 72: APSR.GE in bits 19..16
    uint32_t pc;             // 76: target for indirect dispatch
    uint32_t tpidruro;       // 80: TLS (thread local region), read with mrc p15, 0, rX, c13, c0, 3
    uint32_t tpidrurw;       // 84
    uint32_t fpscr;          // 88: guest FPSCR (flags of the last VFP compare in bits 31..28)
    uint32_t excl_addr;      // 92
    uint64_t excl_val;       // 96
    void *thread;            // 104: runtime thread object
    uint8_t _pad[256 - 112];
    union {                  // 256: VFP / NEON register file: s0-s31 = d0-d15, q0-q15 = d0-d31
        uint8_t b[256];
        uint32_t s[64];
        float f[64];
        uint64_t d[32];
        double df[32];
    } v;
} Cpu32;

_Static_assert(offsetof(Cpu32, nzcv) == 64, "nzcv");
_Static_assert(offsetof(Cpu32, v) == 256, "v");

typedef void (*GuestFn32)(Cpu32 *);

// ---- runtime services
void rt32_dispatch(Cpu32 *c);                                   // call the function at c->pc
void rt32_svc(Cpu32 *c, uint32_t imm, uint32_t pc);
void rt32_brk(Cpu32 *c, uint32_t imm, uint32_t pc) __attribute__((noreturn));
void rt32_udf(Cpu32 *c, uint32_t pc) __attribute__((noreturn));
uint64_t rt_ticks(void);

// ---- indirect branches (BX / BLX on a register): the per-site last-target cache of cpu.h (GL_IC_CALL / GL_IC_TAIL),
// A32 form. Entries {pc, fn} are built before guest threads run and never change while they do (rt/a32/dispatch32_impl.h);
// rt32_ic_none = {~0, rt32_dispatch} takes the old path; the word's low 4 bits count refills (15: the site keeps its entry).
typedef struct __attribute__((aligned(16))) GlIcEnt32 { uint64_t pc; GuestFn32 fn; } GlIcEnt32;
extern const GlIcEnt32 rt32_ic_none;
const GlIcEnt32 *rt32_ic_miss(Cpu32 *c, const GlIcEnt32 **site);
#define GL_IC32_ENT_(s) ((const GlIcEnt32 *)((uintptr_t)__atomic_load_n(&(s), __ATOMIC_RELAXED) & ~(uintptr_t)15))
#define GL_IC32_CALL(c) do { static const GlIcEnt32 *gl_ic_ = &rt32_ic_none; const GlIcEnt32 *gl_e_ = GL_IC32_ENT_(gl_ic_); \
    if (__builtin_expect(gl_e_->pc != (c)->pc, 0)) { gl_e_ = rt32_ic_miss((c), &gl_ic_); } gl_e_->fn(c); } while (0)
#define GL_IC32_TAIL(c) { static const GlIcEnt32 *gl_ic_ = &rt32_ic_none; const GlIcEnt32 *gl_e_ = GL_IC32_ENT_(gl_ic_); \
    if (__builtin_expect(gl_e_->pc != (c)->pc, 0)) { gl_e_ = rt32_ic_miss((c), &gl_ic_); } __attribute__((musttail)) return gl_e_->fn(c); }
