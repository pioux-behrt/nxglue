// tests/difftest/harness.c: run-time differential test runner for lifted functions (roadmap H3, M5).
// SPDX-License-Identifier: MIT
//
// Linked with one generated module (gen.py output: chunks + <name>_table.c). For every function in the table and
// every case number it builds the same seeded guest state (integer-only PRNG, so x86 and aarch64 builds agree), runs
// the function, and prints one line of final state. tests/difftest/difftest.py runs this for a reference arm
// (--regs mem) and an arm under test and compares the lines field by field, minus the arm's declared dead set.
//
//   harness <image.bin> <cases> <seed>                   all functions x cases, one line each
//   harness <image.bin> <cases> <seed> <fn> <case> <out>  one case; write the guest memory regions to <out>
//
// Guest memory: the module image at DT_BASE (text, rodata, data, bss; read-write) and a 256 KiB buffer at DT_BUF:
// heap [0, 0x20000), stack [0x20000, 0x40000). The stack below the entry sp is dead at a return (its hash is printed
// apart as `dstk`). Calls that leave the module (rt_dispatch to an address with no lifted function), SVCs and the
// timer are deterministic stubs; every call/SVC folds its argument registers into `trace`.
//
// -DDT_NATIVE (arm a64-native, aarch64 host or qemu-aarch64; M17 step 2a): no lifted code. The module text is patched
// by src/nce (SVC, TPIDR, counter, CNTFRQ sites -> island trampolines, or the BRK trap form with DT_NCE_TRAP=1),
// sealed R-X, and each function runs natively through nce_enter. The harness models "outside the module" the way
// rt_dispatch does for lifted code: it also replaces every BLR/BR in text with BRK #DT_BR_IMM (harness only, not an
// NCE patch) and its SIGTRAP handler folds the call into `trace`, runs ext_call for targets that are not functions
// and resumes through the ucontext, so every register stays exact. A BR inside its own function is a plain jump (the
// lifted form's in-function switch). Host calls clobber caller-saved host registers on purpose (host_clobber), so
// a stub that fails to restore one is caught. Text hashes and dumps use the unpatched bytes.
// Step 2b: the site table is gen.py --nce-table's (<module>_nce.c). DT_NCE_HLE=1 maps an HLE island at DT_HLE and
// lets a BLR/BR to a fake HLE address run natively through its entry (rt_hle_call below = what rt_dispatch does for
// a non-function); --hle replace hooks (hle_hook.txt) are placed with nce_hook_replace. DT_NCE_COUNTER=2 gives the
// counter sites the native form. DT_NCE_LATE=1 leaves every SVC unpatched and runs them through the seccomp net
// (exit 77 when the net is not live here, e.g. qemu-user). DT_NCE_KICK=1 kicks the running thread every 100 us.
// Step 2c: DT_NCE_XC=1 turns the crossing counters on (nce_xc_kind, printed on the nce-run line).
#define _GNU_SOURCE
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

#include "cpu.h"
#ifndef DT_NATIVE
// the guest setjmp records of the runtime (CONTRACTS r20), compiled alone: rt_sj_begin for the lifted setjmp sites,
// rt_sj_find / rt_sj_jump for rt_dispatch below
#define GUESTLIFTER_RT_IMPLEMENTATION
#include "rt/sjlj_impl.h"
#undef GUESTLIFTER_RT_IMPLEMENTATION
#endif
#ifdef DT_NATIVE
#include <ucontext.h>

#include "nce.h"
#ifndef DT_TEXT_SIZE
#error "DT_NATIVE needs DT_TEXT_SIZE"
#endif
#define DT_BR_IMM 0xce01u
#endif

#ifndef DT_MOD
#define DT_MOD main
#endif
#define CAT_(a, b) a##b
#define CAT(a, b) CAT_(a, b)
extern const uint64_t CAT(DT_MOD, _fn_addrs)[];
#ifndef DT_NATIVE
extern const GuestFn CAT(DT_MOD, _fn_ptrs)[];
#endif
extern const uint64_t CAT(DT_MOD, _fn_count);
#define FN_ADDRS CAT(DT_MOD, _fn_addrs)
#define FN_PTRS CAT(DT_MOD, _fn_ptrs)
#define FN_COUNT CAT(DT_MOD, _fn_count)
#ifdef DT_NATIVE
extern const uint64_t CAT(DT_MOD, _nce_code)[], CAT(DT_MOD, _nce_ncode), CAT(DT_MOD, _nce_data)[], CAT(DT_MOD, _nce_ndata);
#define NCE_CODE CAT(DT_MOD, _nce_code)
#define NCE_NCODE CAT(DT_MOD, _nce_ncode)
#define NCE_DATA CAT(DT_MOD, _nce_data)
#define NCE_NDATA CAT(DT_MOD, _nce_ndata)
#endif

#define DT_BASE 0x7000000000ull
#define DT_BUF 0x7200000000ull
#define DT_BUF_SIZE 0x40000ull
#define DT_HEAP_END (DT_BUF + 0x20000ull)
#define DT_STACK_TOP (DT_BUF + DT_BUF_SIZE)
#define DT_EXT 0x7f00000000ull  // return address handed to the function under test (never dispatched)
#define DT_DEPTH 4000

volatile int g_fnprof;
#ifdef DT_FNDIFF
// -DDT_FNDIFF (tests/fndiff, research diffharness-20261201): the functions of the resolved spec $FD_SPEC run on typed
// inputs and print one "F" line each (fndiff.h); every lifted function entry (glgen --fnprof, gate bit 0) is checked
// against the spec's must-enter addresses.
#include "../fndiff/fndiff.h"
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0) {
    (void)lr, (void)x0;
    if (fd_cur)
        for (int j = 0; j < fd_cur->nmust; j++) if (fd_cur->must[j] == addr) fd_enter |= 1u << j;
}
#else
void fnprof_hit(uint64_t addr, uint64_t lr, uint64_t x0) { (void)addr; (void)lr; (void)x0; }
#endif
void kernel_preempt_point(void) {}

static sigjmp_buf g_jb;
static uint64_t g_trace, g_ticks, g_trapimm;
static int g_depth;
static uint64_t g_img_size, g_sp0;
static Cpu g_c;

static uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    h *= 0xff51afd7ed558ccdull;
    return h ^ (h >> 33);
}

static int g_verbose;  // DT_TRACE=1 (one-case mode): every call/SVC event on stderr
// DT_TRACEMASK (hex): which argument registers a call event folds into `trace`: bit i = x<i> (0-8), bit 9+i = v<i>
// (0-7), bit 17 = sp. difftest.py drops the registers an arm declares dead at a return: a caller that did not write
// them after its last call passes whatever that callee left, which differs between forms and no callee may read.
static uint64_t g_tmask = 0x3ffff;
static void trace_regs(Cpu *c, uint64_t tag) {
    if (g_verbose) {
        fprintf(stderr, "event %llx sp=%llx", (unsigned long long)tag, (unsigned long long)c->sp);
        for (int i = 0; i < 9; i++) fprintf(stderr, " x%d=%llx", i, (unsigned long long)c->x[i]);
        for (int i = 0; i < 8; i++)
            fprintf(stderr, " v%d=%016llx%016llx", i, (unsigned long long)(c->v[i] >> 64), (unsigned long long)c->v[i]);
        fprintf(stderr, "\n");
    }
    uint64_t h = mix(g_trace, tag);
    for (int i = 0; i < 9; i++) h = mix(h, g_tmask >> i & 1 ? c->x[i] : 0);
    h = mix(h, g_tmask >> 17 & 1 ? c->sp : 0);
    for (int i = 0; i < 8; i++)
        if (g_tmask >> (9 + i) & 1) h = mix(mix(h, (uint64_t)c->v[i]), (uint64_t)(c->v[i] >> 64));
    g_trace = h;
}

// A call that leaves the module: behaves like an AAPCS64 callee that clobbers every caller-saved register.
static void ext_call(Cpu *c) {
    uint64_t h = mix(g_trace, 0xe7);
    c->x[0] = h & 0xffffffffull;
    c->x[1] = DT_BUF + 0x1000 + (h >> 40 & 0x1eff8);  // a pointer, so callers that dereference a result keep going
    for (int i = 2; i < 18; i++) c->x[i] = h = mix(h, i);
    for (int i = 0; i < 8; i++) c->v[i] = (__uint128_t)(h = mix(h, 100 + i)) << 64 | mix(h, 200 + i);
    for (int i = 16; i < 32; i++) c->v[i] = (__uint128_t)(h = mix(h, 300 + i)) << 64 | mix(h, 400 + i);
    c->nzcv = (h & 0xf) << 28;
    g_trace = mix(g_trace, c->x[0]);
}

static void host_clobber(void);
// d07_hle's replace hook (hle_hook.txt): the host body of d07_hook_target (lifted: gen.py --hle; native: an NCE
// replace hook). A function call: x0/x1/v0 results, the rest as AAPCS64 allows a callee.
void hle_d07_hook_target(Cpu *c) {
    trace_regs(c, 0x400cull);
    c->x[0] = mix(g_trace, c->x[0]) & 0xffffffffull;
    c->x[1] ^= 0x55;
    c->v[0] = (__uint128_t)mix(g_trace, 7) << 64 | c->x[0];
    g_trace = mix(g_trace, c->x[0]);
    host_clobber();
}

void rt_dispatch(Cpu *c) {
    trace_regs(c, c->pc);
    uint64_t pc = c->pc;
    size_t lo = 0, hi = FN_COUNT;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (FN_ADDRS[m] < pc) lo = m + 1; else hi = m;
    }
    if (lo < FN_COUNT && FN_ADDRS[lo] == pc) {
        if (++g_depth > DT_DEPTH) siglongjmp(g_jb, 9);
#ifdef DT_NATIVE
        abort();  // native code calls in-module functions itself (branch_trap)
#else
        FN_PTRS[lo](c);
#endif
        g_depth--;
        return;
    }
#ifndef DT_NATIVE
    // a guest longjmp to a live setjmp site (rt/sjlj_impl.h): the event above and the clobber of the native arm's BR model
    // for a branch to no function entry (branch_trap), then the runtime's host jump into the setjmp caller (what the
    // dispatcher's miss path does with rt_sj_catch). The rt_dispatch frames it leaves keep their g_depth count (the case
    // limit only).
    GlSjRec *sj = rt_sj_find(c, __builtin_frame_address(0));
    if (sj) {
        ext_call(c);
        rt_sj_jump(sj);
    }
#endif
    ext_call(c);
}

#ifdef DT_NATIVE
// A hostile host: every caller-saved register a C callee may change gets junk (x9-x18, v0-v7, v16-v31, NZCV).
static void host_clobber(void) {
    __asm__ volatile("mov x9, #0x5a5a\n movk x9, #0xdead, lsl 16\n mov x10, x9\n mov x11, x9\n mov x12, x9\n"
                     "mov x13, x9\n mov x14, x9\n mov x15, x9\n mov x16, x9\n mov x17, x9\n mov x18, x9\n"
                     "movi v0.16b, #0xa5\n movi v1.16b, #0xa5\n movi v2.16b, #0xa5\n movi v3.16b, #0xa5\n"
                     "movi v4.16b, #0xa5\n movi v5.16b, #0xa5\n movi v6.16b, #0xa5\n movi v7.16b, #0xa5\n"
                     "movi v16.16b, #0x5a\n movi v17.16b, #0x5a\n movi v18.16b, #0x5a\n movi v19.16b, #0x5a\n"
                     "movi v20.16b, #0x5a\n movi v21.16b, #0x5a\n movi v22.16b, #0x5a\n movi v23.16b, #0x5a\n"
                     "movi v24.16b, #0x5a\n movi v25.16b, #0x5a\n movi v26.16b, #0x5a\n movi v27.16b, #0x5a\n"
                     "movi v28.16b, #0x5a\n movi v29.16b, #0x5a\n movi v30.16b, #0x5a\n movi v31.16b, #0x5a\n"
                     "cmp x9, #0\n"
                     ::: "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x16", "x17", "x18", "v0", "v1", "v2", "v3",
                       "v4", "v5", "v6", "v7", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25",
                       "v26", "v27", "v28", "v29", "v30", "v31", "cc");
}
#else
static void host_clobber(void) {}
#endif

#ifdef DT_NATIVE
#define DT_HLE 0x7080000000ull  // fake HLE addresses (the v021 import's layout): entries [DT_HLE, DT_HLE + 16 * DT_HLE_N)
#define DT_HLE_N 1024
#define DT_PROBE (DT_HLE + 0x20000)  // seccomp probe page (inside the filtered range)
static int g_hle_on;
extern const uint64_t CAT(DT_MOD, _nce_hook_addrs)[], CAT(DT_MOD, _nce_nhook);
extern const GuestFn CAT(DT_MOD, _nce_hook_fns)[];
// an HLE entry: what rt_dispatch does for a target with no function (c->pc = the fake address, set by nce)
void rt_hle_call(Cpu *c, uint32_t slot) {
    (void)slot;
    trace_regs(c, c->pc);
    ext_call(c);
}
void rt_hook_call(Cpu *c, uint32_t id) { CAT(DT_MOD, _nce_hook_fns)[id](c); }
static volatile unsigned long g_kick_points;
void rt_kick_point(void) {
    g_kick_points++;
    host_clobber();
}
#endif

void rt_svc(Cpu *c, uint32_t imm, uint64_t pc) {
    trace_regs(c, 0x5c000000ull | imm);
    (void)pc;
#ifdef DT_FNDIFF
    if (fd_k.on) {   // the os family (spec kind thr): the model kernel of fd_osk.h, the same answers the row arm gets
        int r = fdk_svc(imm, c->x);
        if (r == FDK_BLOCK) siglongjmp(g_jb, 10);   // a wait that never ends: outcome blk
        if (r == -2) siglongjmp(g_jb, 8);           // svcBreak: the SDK aborts (outcome abrt)
        host_clobber();
        return;
    }
#endif
    c->x[0] = mix(g_trace, imm) & 0xffff;
    c->x[1] = mix(g_trace, imm + 1);
    host_clobber();
}
void rt_brk(Cpu *c, uint32_t imm, uint64_t pc) { (void)c; (void)pc; g_trapimm = imm; siglongjmp(g_jb, 6); }
void rt_udf(Cpu *c, uint64_t pc) { (void)c; g_trapimm = pc; siglongjmp(g_jb, 7); }
uint64_t rt_ticks(void) {
    host_clobber();
#ifdef DT_FNDIFF
    if (fd_k.on) return fdk_ticks();   // (the model kernel's clock: the row arm reads the same one)
#endif
    return g_ticks += 1000;
}

static const char *const OUTCOME[] = {"ok", "segv", "bus", "ill", "fpe", "timeout", "brk", "udf", "abrt", "depth", "blk"};

static void on_signal(int sig) {
    int k = sig == SIGSEGV ? 1 : sig == SIGBUS ? 2 : sig == SIGILL ? 3 : sig == SIGFPE ? 4 : sig == SIGVTALRM ? 5 : 8;
    siglongjmp(g_jb, k);
}

static void map_fixed(uint64_t addr, uint64_t size);
#ifdef DT_NATIVE
static NceModule g_mod;
static uint64_t g_text_pages;  // [DT_BASE, DT_BASE + g_text_pages) is R-X text; the rest of the image is reset per case
static uint32_t *g_br_words;
static uint64_t *g_br_sites;
static size_t g_nbr;

static int in_text(uint64_t a) { return a >= DT_BASE && a < DT_BASE + DT_TEXT_SIZE; }
static size_t fn_index(uint64_t a) {  // last function starting at or before a
    size_t lo = 0, hi = FN_COUNT;
    while (lo < hi) {
        size_t m = (lo + hi) / 2;
        if (FN_ADDRS[m] <= a) lo = m + 1; else hi = m;
    }
    return lo ? lo - 1 : (size_t)-1;
}
static int is_fn(uint64_t a) { size_t i = fn_index(a); return i != (size_t)-1 && FN_ADDRS[i] == a; }

// harness BLR/BR model (see the header): same events, same ext_call as rt_dispatch gives lifted code
static void branch_trap(ucontext_t *uc, uint64_t pc, uint32_t w) {
    Cpu t;
    nce_uc_to_cpu(uc, &t);
    int call = (w & 0xfffffc1fu) == 0xd63f0000u;
    uint64_t target = t.x[w >> 5 & 31];
    if (!call) {
        size_t i = fn_index(pc);
        uint64_t lo = FN_ADDRS[i], hi = i + 1 < FN_COUNT ? FN_ADDRS[i + 1] : DT_BASE + DT_TEXT_SIZE;
        if (target >= lo && target < hi && target != lo) { t.pc = target; nce_cpu_to_uc(&t, uc); return; }
    }
    if (g_hle_on && target >= DT_HLE && target < DT_HLE + 16 * DT_HLE_N && !(target & 15)) {
        if (call) t.x[30] = pc + 4;  // the HLE entry runs natively (its stub's host call traces it)
        t.pc = target;
        nce_cpu_to_uc(&t, uc);
        return;
    }
    g_c.pc = target;  // as rt_dispatch's caller sets it (an in-function switch leaves it alone)
    if (call) t.x[30] = pc + 4;
    trace_regs(&t, target);
    if (is_fn(target)) {
        t.pc = target;
    } else {
        ext_call(&t);
        t.pc = call ? pc + 4 : t.x[30];
    }
    nce_cpu_to_uc(&t, uc);
}

static void on_native_signal(int sig, siginfo_t *si, void *ucv) {
    ucontext_t *uc = ucv;
    uint64_t pc = uc->uc_mcontext.pc;
    if (sig == SIGTRAP) {
        if (nce_trap(uc)) return;
        uint32_t w = in_text(pc) ? *(const uint32_t *)(uintptr_t)pc : 0;
        if (w == (0xd4200000u | DT_BR_IMM << 5)) {
            size_t lo = 0, hi = g_nbr;
            while (lo < hi) {
                size_t m = (lo + hi) / 2;
                if (g_br_sites[m] < pc) lo = m + 1; else hi = m;
            }
            if (lo < g_nbr && g_br_sites[lo] == pc) { branch_trap(uc, pc, g_br_words[lo]); return; }
        }
        if ((w & 0xffe0001fu) == 0xd4200000u) { g_trapimm = w >> 5 & 0xffff; siglongjmp(g_jb, 6); }
        siglongjmp(g_jb, 8);
    }
    if (sig == SIGSYS && nce_late_svc(si, uc)) return;
    if (sig == SIGILL && in_text(pc) && *(const uint32_t *)(uintptr_t)pc >> 16 == 0) {  // UDF #imm16
        g_trapimm = pc;
        siglongjmp(g_jb, 7);
    }
    on_signal(sig);
}

static uint8_t *g_view;  // image with the unpatched text, for hashes and dumps
static const uint8_t *g_img0;
static const uint8_t *image_view(void) {
    memcpy(g_view, (void *)DT_BASE, g_img_size);
    memcpy(g_view, g_img0, g_text_pages < g_img_size ? g_text_pages : g_img_size);
    return g_view;
}

static void native_load(const uint8_t *img0) {
    g_img0 = img0;
    g_view = malloc(g_img_size + 8);
    if (nce_init()) exit(2);
    if (getenv("NCE_BREAK")) nce_break = (unsigned)strtoul(getenv("NCE_BREAK"), 0, 0);
    if (getenv("DT_NCE_COUNTER")) nce_set_counter(atoi(getenv("DT_NCE_COUNTER")));
    if (getenv("DT_NCE_XC")) nce_xc_on = atoi(getenv("DT_NCE_XC"));  // (crossing counters, step 2c)
    memcpy((void *)DT_BASE, img0, g_img_size);
    // gen.py --nce-table's site table (<module>_nce.c): decoded-code and data ranges (step 2b)
    g_mod = (NceModule){.name = "main", .base = DT_BASE, .text_size = DT_TEXT_SIZE, .image_size = g_img_size,
                        .code = (const NceRange *)NCE_CODE, .ncode = NCE_NCODE,
                        .data = (const NceRange *)NCE_DATA, .ndata = NCE_NDATA,
                        .flags = (getenv("DT_NCE_TRAP") && atoi(getenv("DT_NCE_TRAP")) ? NCE_F_TRAP_ALL : 0) |
                                 (getenv("DT_NCE_LATE") && atoi(getenv("DT_NCE_LATE")) ? NCE_F_NO_SVC : 0),
                        .hook_room = (unsigned)CAT(DT_MOD, _nce_nhook)};
    if (nce_patch_module(&g_mod)) exit(2);
    for (uint64_t i = 0; i < CAT(DT_MOD, _nce_nhook); i++)
        if (nce_hook_replace(&g_mod, CAT(DT_MOD, _nce_hook_addrs)[i], (uint32_t)i)) exit(2);
    if (getenv("DT_NCE_HLE") && atoi(getenv("DT_NCE_HLE"))) {
        map_fixed(DT_HLE, 0x40000);
        if (nce_hle_island(DT_HLE, DT_HLE_N, 0x20000)) exit(2);
        g_hle_on = 1;
    }
    uint32_t *t = (uint32_t *)DT_BASE;
    size_t n = DT_TEXT_SIZE / 4;
    g_br_words = calloc(n + 1, 4);
    g_br_sites = calloc(n + 1, 8);
    for (size_t i = 0; i < n; i++) {
        uint32_t w = t[i];
        if ((w & 0xfffffc1fu) == 0xd63f0000u || (w & 0xfffffc1fu) == 0xd61f0000u) {  // BLR / BR
            g_br_sites[g_nbr] = DT_BASE + 4 * i;
            g_br_words[g_nbr++] = w;
            t[i] = 0xd4200000u | DT_BR_IMM << 5;
        }
    }
    if (nce_seal_module(&g_mod)) exit(2);
    // the return address every case is entered with: a copy of the return thunk at DT_EXT
    void *p = mmap((void *)DT_EXT, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void *)DT_EXT) { perror("difftest: mmap ext"); exit(2); }
    nce_place_return_thunk(p);
    mprotect(p, 0x10000, PROT_READ | PROT_EXEC);
    __builtin___clear_cache((char *)p, (char *)p + 0x10000);
    NceCensus *cs = &g_mod.census;
    fprintf(stderr, "nce-census");
    for (int k = 0; k < NCE_S_KINDS; k++) fprintf(stderr, " %s=%u", nce_site_names[k], cs->sites[k]);
    fprintf(stderr, " trap_form=%u unknown_range=%u unpatched_data=%u f3=%u island=%u branch_traps=%zu hooks=%u hook_fail=%u"
            " counter_light=%u %s\n", cs->trap_form, cs->unknown_range, cs->unpatched_data, cs->f3_excl, cs->island_bytes,
            g_nbr, cs->hooks, cs->hook_fail, cs->counter_light, nce_facts());
}

// after the signal handlers are in: the seccomp net (DT_NCE_LATE) and the kicker thread (DT_NCE_KICK)
static NceThread *g_main_tb;
static volatile int g_kick_stop;
static void *kicker(void *a) {
    (void)a;
    while (!g_kick_stop) {
        usleep(100);
        nce_kick(g_main_tb);
    }
    return 0;
}
static void native_late_setup(void) {
    if (getenv("DT_NCE_LATE") && atoi(getenv("DT_NCE_LATE"))) {
        if (!g_hle_on) map_fixed(DT_HLE, 0x40000);
        if (nce_seccomp_install(DT_BASE, DT_BASE + 0x100000000ull) || nce_seccomp_probe(DT_PROBE)) {
            fprintf(stderr, "nce-skip: the seccomp net is not live here (qemu-user?)\n");
            exit(77);
        }
    }
    if (getenv("DT_NCE_KICK") && atoi(getenv("DT_NCE_KICK"))) {
        if (nce_kick_install(SIGRTMIN + 1)) exit(2);
        g_main_tb = nce_thread();
        pthread_t t;
        pthread_create(&t, 0, kicker, 0);
    }
}
#endif

// ---- seeded state
static uint64_t g_rng;
static uint64_t rnd(void) {  // splitmix64
    uint64_t z = (g_rng += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}
static const uint64_t SPECIAL[] = {0, 1, 2, 3, 0xffffffffffffffffull, 0x7fffffffffffffffull, 0x8000000000000000ull,
                                   0xffffffffull, 0x7fffffffull, 0x80000000ull, 0x100000000ull, 0xfffffffeull,
                                   0x3f800000ull, 0x3ff0000000000000ull, 0xff, 0xffff, 63, 64, 31, 32, 0x80, 0x7f};
#define NSPECIAL (sizeof SPECIAL / sizeof SPECIAL[0])
static uint64_t heap_ptr(void) { return DT_BUF + 0x1000 + (rnd() % 0x1e000 & ~7ull); }
static uint64_t rval(uint64_t prev) {
    uint64_t k = rnd() % 100;
    if (k < 40) return heap_ptr();
    if (k < 55) return rnd() % 64;
    if (k < 72) return SPECIAL[rnd() % NSPECIAL];
    if (k < 80) return prev;  // equal operands (EQ / CS edges)
    if (k < 85) return -prev;
    return rnd();
}
static const uint32_t FSPECIAL[] = {0, 0x80000000u, 0x7f800000u, 0xff800000u, 0x7fc00000u, 0x7f800001u, 1, 0x3f800000u,
                                    0xbf800000u, 0x00800000u, 0x4f000000u, 0xcf000000u};
static __uint128_t rvec(void) {
    uint64_t k = rnd() % 4, lo, hi;
    if (k == 0) {  // four floats from a small range, some special
        uint32_t f[4];
        for (int i = 0; i < 4; i++)
            f[i] = rnd() % 8 == 0 ? FSPECIAL[rnd() % 12] : (uint32_t)(0x3c000000u + rnd() % 0x0a000000u) | (uint32_t)(rnd() & 1) << 31;
        lo = f[0] | (uint64_t)f[1] << 32, hi = f[2] | (uint64_t)f[3] << 32;
    } else if (k == 1) {  // two doubles in [2^-20, 2^20), random sign
        lo = (0x3eb0000000000000ull + rnd() % 0x0280000000000000ull) | (rnd() & 1) << 63;
        hi = (0x3eb0000000000000ull + rnd() % 0x0280000000000000ull) | (rnd() & 1) << 63;
    } else if (k == 2) {
        lo = rnd() % 256, hi = 0;
    } else {
        lo = rnd(), hi = rnd();
    }
    return (__uint128_t)hi << 64 | lo;
}

static void setup(Cpu *c, const uint8_t *img0, uint64_t seed, uint64_t fn, uint64_t cs) {
    g_rng = mix(mix(seed, fn), cs);
#ifdef DT_NATIVE
    if (g_text_pages < g_img_size) memcpy((void *)(DT_BASE + g_text_pages), img0 + g_text_pages, g_img_size - g_text_pages);
#else
    memcpy((void *)DT_BASE, img0, g_img_size);
#endif
    uint64_t *w = (uint64_t *)DT_BUF;
    for (uint64_t i = 0; i < DT_BUF_SIZE / 8; i++) {
        uint64_t k = rnd() % 16;
        w[i] = k < 4 ? heap_ptr() : k < 7 ? rnd() % 256 : k < 8 ? 0 : rnd();
    }
    memset(c, 0, sizeof *c);
    uint64_t prev = 0;
    for (int i = 0; i < 31; i++) c->x[i] = prev = rval(prev);
    g_sp0 = DT_STACK_TOP - 0x1000 - (rnd() % 64) * 16;
    c->sp = g_sp0;
    c->x[29] = g_sp0 + 0x40;
    c->x[30] = DT_EXT;
    c->x[16] = FN_ADDRS[fn];  // IP0 = the entry address, as after a veneer (the native entry branches through x16)
    c->nzcv = (rnd() & 0xf) << 28;
    for (int i = 0; i < 32; i++) c->v[i] = rvec();
    c->tpidr = DT_BUF + 0x200;
    c->tpidrro = DT_BUF + 0x400;  // apart from tpidr, so a read of the wrong slot shows
    c->excl_addr = ~0ull;
    c->fpcr = c->fpsr = 0;
    g_trace = 0x1234, g_ticks = 0, g_trapimm = 0, g_depth = 0;
#ifdef DT_FNDIFF
    FdFn *fx = fd_find_addr(FN_ADDRS[fn]);
    fd_cur = 0;
    if (fx) {
        FdRegs r;
        if (fd_gen(fx, seed, cs, &r)) exit(2);
        for (int i = 0; i < r.nx; i++) c->x[i] = r.x[i];
        for (int i = 0; i < r.nv; i++) c->v[i] = r.v[i];
#ifndef DT_NATIVE
        c->gate_flags = 1;   // FN_ENTER -> fnprof_hit (the must-enter record)
#endif
    }
#endif
}

static uint64_t hash_mem(uint64_t a, uint64_t n) {  // FNV-1a over 8-byte words
    uint64_t h = 0xcbf29ce484222325ull;
    const uint64_t *p = (const uint64_t *)a;
    for (uint64_t i = 0; i < n / 8; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

static void map_fixed(uint64_t addr, uint64_t size) {
    void *p = mmap((void *)addr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p != (void *)addr) { perror("difftest: mmap"); exit(2); }
}

static int run_one(Cpu *c, const uint8_t *img0, uint64_t seed, uint64_t fn, uint64_t cs) {
    setup(c, img0, seed, fn, cs);
#if defined(__aarch64__)
    rt_set_fpcr(0);
    rt_set_fpsr(0);
#endif
    struct itimerval it = {{0, 0}, {0, 300000}};  // 300 ms of CPU per case
    int k = sigsetjmp(g_jb, 1);
    if (k == 0) {
        setitimer(ITIMER_VIRTUAL, &it, 0);
#ifdef DT_NATIVE
        nce_thread_reset(c->tpidrro, c->tpidr);
        nce_enter(c, FN_ADDRS[fn]);
#else
        FN_PTRS[fn](c);
#endif
    }
    struct itimerval off = {{0, 0}, {0, 0}};
    setitimer(ITIMER_VIRTUAL, &off, 0);
#if defined(__aarch64__)
    c->fpsr = rt_get_fpsr();  // the asm FP path keeps FPSR in the host register
#endif
    return k;
}

#ifdef DT_FNDIFF
// F <name> <case> <outcome> ret= heap= chg= stk= img= abi= trace= enter=   (fndiff.sh compares the fields)
static void fd_line(const Cpu *c, FdFn *x, uint64_t cs, int k) {
    char ret[40], heap[96];
    fd_ret(x, c->x[0], c->v[0], ret, sizeof ret);
    if (k && fd_k.on) snprintf(ret, sizeof ret, "-");   // (os family: no result after an abort or a block; the row arm has none)
    fd_heap(heap, sizeof heap);
    uint64_t abi = 0;
    for (int i = 19; i < 30; i++) abi = mix(abi, c->x[i]);
    abi = mix(abi, c->sp);
    for (int i = 8; i < 16; i++) abi = mix(abi, (uint64_t)c->v[i]);   // (AAPCS64: the low 64 bits of v8-v15)
    // (os family: no abi either after an abort or a block: the callee-saved registers are mid-function there, and the
    // lifted Cpu and the native trap frame need not agree on them; run 2: 689 abrt/blk cases, stk/img/trace equal)
    char abis[24];
    snprintf(abis, sizeof abis, "%llx", (unsigned long long)abi);
    if (k && fd_k.on) snprintf(abis, sizeof abis, "-");
#ifdef DT_NATIVE
    uint64_t img = hash_mem((uint64_t)(uintptr_t)image_view(), g_img_size);
#else
    uint64_t img = hash_mem(DT_BASE, g_img_size);
#endif
    printf("F %s %llu %s ret=%s %s stk=%llx img=%llx abi=%s trace=%llx enter=%x\n", x->name, (unsigned long long)cs,
           OUTCOME[k], ret, heap, (unsigned long long)hash_mem(g_sp0, DT_STACK_TOP - g_sp0), (unsigned long long)img,
           abis, (unsigned long long)g_trace, fd_enter);
    for (int j = 0; j < x->nmust; j++) if (fd_enter >> j & 1) x->hit[j]++;
}
#endif
static void print_line(Cpu *cp, uint64_t fn, uint64_t cs, int k) {
#ifdef DT_FNDIFF
    {
        FdFn *fx = fd_find_addr(FN_ADDRS[fn]);
        if (fx) { fd_line(cp, fx, cs, k); return; }
    }
#endif
    Cpu c = *cp;
    printf("%llx %llu %s", (unsigned long long)FN_ADDRS[fn], (unsigned long long)cs, OUTCOME[k]);
    if (k == 6 || k == 7) printf(":%llx", (unsigned long long)g_trapimm);
    for (int i = 0; i < 31; i++) printf(" x%d=%llx", i, (unsigned long long)c.x[i]);
    printf(" sp=%llx pc=%llx nzcv=%llx fpcr=%llx fpsr=%llx tpidr=%llx", (unsigned long long)c.sp,
           (unsigned long long)c.pc, (unsigned long long)(c.nzcv & 0xf0000000ull), (unsigned long long)c.fpcr,
           (unsigned long long)c.fpsr, (unsigned long long)c.tpidr);
    for (int i = 0; i < 32; i++)
        printf(" v%d=%016llx%016llx", i, (unsigned long long)(c.v[i] >> 64), (unsigned long long)c.v[i]);
#ifdef DT_NATIVE
    uint64_t mh = hash_mem((uint64_t)(uintptr_t)image_view(), g_img_size);
#else
    uint64_t mh = hash_mem(DT_BASE, g_img_size);
#endif
    mh = mix(mh, hash_mem(DT_BUF, DT_HEAP_END - DT_BUF));
    mh = mix(mh, hash_mem(g_sp0, DT_STACK_TOP - g_sp0));
    printf(" trace=%llx mem=%llx dstk=%llx\n", (unsigned long long)g_trace, (unsigned long long)mh,
           (unsigned long long)hash_mem(DT_HEAP_END, g_sp0 - DT_HEAP_END));
}

int main(int argc, char **argv) {
    if (argc != 4 && argc != 7) {
        fprintf(stderr, "usage: harness <image.bin> <cases> <seed> [<fn> <case> <dump>]\n");
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END);
    g_img_size = (uint64_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *img0 = malloc(g_img_size + 8);
    if (fread(img0, 1, g_img_size, f) != g_img_size) { perror("read"); return 2; }
    fclose(f);
    g_img_size = (g_img_size + 7) & ~7ull;
    map_fixed(DT_BASE, (g_img_size + 0xffff) & ~0xffffull);
    map_fixed(DT_BUF, DT_BUF_SIZE);
#ifdef DT_NATIVE
    long pg = sysconf(_SC_PAGESIZE);
    g_text_pages = (DT_TEXT_SIZE + pg - 1) & ~(uint64_t)(pg - 1);
    native_load(img0);
    // wall-clock backstop: a broken stub can wreck the host frame so that no per-case timer gets out (BROKEN twins)
    // (per function: re-armed before each function below, so a long spec under qemu-aarch64 does not trip it)
    unsigned wall = getenv("DT_WALL") ? (unsigned)atoi(getenv("DT_WALL")) : 120;
    alarm(wall);
    setvbuf(stdout, 0, _IOLBF, 0);   // (a backstop kill keeps every finished line)
#endif

    stack_t ss = {.ss_sp = malloc(1 << 16), .ss_size = 1 << 16};
    sigaltstack(&ss, 0);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
#ifdef DT_NATIVE
    sa.sa_sigaction = on_native_signal;
    sa.sa_flags = SA_ONSTACK | SA_NODEFER | SA_SIGINFO;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGVTALRM, SIGABRT, SIGTRAP, SIGSYS};
#else
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_ONSTACK | SA_NODEFER;
    int sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGVTALRM, SIGABRT};
#endif
    for (unsigned i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, 0);
#ifdef DT_NATIVE
    native_late_setup();
#endif

    uint64_t cases = strtoull(argv[2], 0, 0), seed = strtoull(argv[3], 0, 0);
    if (getenv("DT_TRACEMASK")) g_tmask = strtoull(getenv("DT_TRACEMASK"), 0, 16);
#ifdef DT_FNDIFF
    if (!getenv("FD_SPEC") || fd_load(getenv("FD_SPEC")) <= 0) { fprintf(stderr, "fndiff: FD_SPEC: no functions\n"); return 2; }
#endif
    if (argc == 7) {
        uint64_t fn = strtoull(argv[4], 0, 0), cs = strtoull(argv[5], 0, 0);
        if (fn >= FN_COUNT) return 2;
        g_verbose = getenv("DT_TRACE") != 0;
        print_line(&g_c, fn, cs, run_one(&g_c, img0, seed, fn, cs));
        FILE *o = fopen(argv[6], "wb");
#ifdef DT_NATIVE
        fwrite(image_view(), 1, g_img_size, o);
#else
        fwrite((void *)DT_BASE, 1, g_img_size, o);
#endif
        fwrite((void *)DT_BUF, 1, DT_BUF_SIZE, o);
        fclose(o);
        return 0;
    }
    for (uint64_t fn = 0; fn < FN_COUNT; fn++) {
#ifdef DT_FNDIFF
        if (!fd_find_addr(FN_ADDRS[fn])) continue;
#endif
#ifdef DT_NATIVE
        alarm(wall);
#endif
        for (uint64_t cs = 0; cs < cases; cs++) {
            int k = run_one(&g_c, img0, seed, fn, cs);
            print_line(&g_c, fn, cs, k);
        }
    }
#ifdef DT_FNDIFF
    for (int i = 0; i < fd_nfn; i++) {
        if (!fd_fns[i].cases) printf("S %s %llx not-in-module\n", fd_fns[i].name, (unsigned long long)fd_fns[i].addr);
#ifndef DT_NATIVE
        for (int j = 0; j < fd_fns[i].nmust; j++)
            printf("M %s %llx %lu/%lu\n", fd_fns[i].name, (unsigned long long)fd_fns[i].must[j], fd_fns[i].hit[j], fd_fns[i].cases);
#endif
    }
#endif
#ifdef DT_NATIVE
    g_kick_stop = 1;
    fprintf(stderr, "nce-run late_svc=%u kicks_sent=%lu kicks_served=%lu kick_points=%lu xc_svc=%llu xc_counter=%llu "
            "xc_hle=%llu xc_hook=%llu\n", nce_late_svcs, nce_kicks_sent, nce_kicks_served, g_kick_points,
            (unsigned long long)nce_xc_kind[NCE_K_SVC], (unsigned long long)nce_xc_kind[NCE_K_COUNTER],
            (unsigned long long)nce_xc_kind[NCE_K_HLE], (unsigned long long)nce_xc_kind[NCE_K_HOOK]);
#endif
    return 0;
}

// (the per-site cache of cpu.h GL_IC_CALL / GL_IC_TAIL: here every site takes rt_dispatch)
const GlIcEnt rt_ic_none = {~0ull, rt_dispatch};
const GlIcEnt *rt_ic_miss(Cpu *c, const GlIcEnt **site) { (void)c; (void)site; return &rt_ic_none; }
