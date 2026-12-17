// guestlifter/rt/nce/nce_impl.h: implementation part of the header-only lifter runtime (CONTRACTS r13).
// Was src/nce/nce.c (same code). Compiled only in the port's ONE file that defines GUESTLIFTER_RT_IMPLEMENTATION and
// includes guestlifter_rt.h (CONTRACTS r13); everywhere else this file is empty. SPDX-License-Identifier: MIT
#if defined(GUESTLIFTER_RT_IMPLEMENTATION) && !defined(GUESTLIFTER_RT_NCE_IMPL_)
#define GUESTLIFTER_RT_NCE_IMPL_
// src/nce/nce.c: NCE scanner, patcher, islands, trap form, HLE entries, seccomp net and kick (aarch64 Linux host).
// SPDX-License-Identifier: MIT
//
// Design after Ryujinx NCE (MIT, Copyright (c) Ryujinx Team
// and Contributors), as carried in Kenji-NX libryujinx_bionic 280c427 (MIT, Copyright (c) Kenji-NX Team and
// Contributors; NcePatcher: linear word scan, `B` to one trampoline per site, `B site+4` back). Our own code; no
// code is copied. Differences from theirs (design 1.1/1.2): the thread block sits at a fixed static-TLS offset (no
// table scan, host TPIDR_EL0 never swapped), the SVC trampoline pushes 16 bytes instead of ~700, CNTVCT and CNTFRQ
// are patched too, matches in known data are left alone, and an out-of-reach site gets the BRK trap form.
// Step 2b: islands may be caller memory (a port's guest window is one mapping), the counter may run native
// (`mrs cntvct` when the host counts at 19.2 MHz), HLE entries and replace hooks, a seccomp net for missed SVCs,
// and the kick (preempting a thread in guest code).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE  // (guestlifter_rt.h defines it first for an NCE build)
#endif
#include "nce.h"

#include <errno.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef SYS_SECCOMP
#define SYS_SECCOMP 1  // si_code of a seccomp SIGSYS (asm-generic/siginfo.h)
#endif

#if !defined(__aarch64__)
#error "src/nce is aarch64-host only"
#endif

__thread NceThread nce_tb __attribute__((tls_model("initial-exec"), aligned(16)));
uint64_t nce_tb_off;  // &nce_tb - TPIDR_EL0 (read by nce_a64.S)
unsigned nce_break;

const char *const nce_site_names[NCE_S_KINDS] = {"svc", "tpidrro", "tpidr", "msr_tpidr", "cntpct", "cntvct",
                                                 "cntfrq", "dczva", "dczid"};
unsigned nce_host_dczid;
uint64_t nce_host_cntfrq;
static int g_zva_patch;       // host DC ZVA block != 64 bytes: DC ZVA and MRS DCZID_EL0 are patched
static int g_counter_native;  // counter sites as `mrs xd, cntvct_el0` (nce_set_counter)

extern const uint8_t nce_blob_stub[], nce_blob_stub_end[], nce_stub_lit_tboff[], nce_stub_lit_call[], nce_stub_lit_kick[];
extern const uint8_t nce_stub_brk_sp[], nce_stub_brk_v16[], nce_stub_brk_x18[];
extern const uint8_t nce_blob_hle[], nce_blob_hle_end[], nce_hle_lit_tboff[], nce_hle_lit_call[], nce_hle_lit_kick[];
extern const uint8_t nce_hle_brk_lr[];
extern const uint8_t nce_blob_ret[], nce_blob_ret_end[], nce_ret_lit_tboff[], nce_ret_lit_exit[];
extern void nce_enter_exit(void);

static long g_page;

#define NCE_MAX_MODULES 16
static NceModule *g_mods[NCE_MAX_MODULES];
static uint64_t g_tramp_lo[NCE_MAX_MODULES];  // first trampoline of each island (after the shared blobs)
static int g_nmods;
static uint64_t g_hle_base, g_hle_n;  // HLE island entries [base, base + 16 * n)

// ---- port hooks: weak defaults (a port's dispatch.c defines the real ones)
#ifndef GUESTLIFTER_RT_WITH_DISPATCH  // (guestlifter_rt.h: the dispatcher's definitions are in this TU)
__attribute__((weak)) void rt_hle_call(Cpu *c, uint32_t slot) {
    (void)c;
    fprintf(stderr, "nce: HLE slot %u called with no rt_hle_call\n", slot);
    abort();
}
__attribute__((weak)) void rt_hook_call(Cpu *c, uint32_t id) {
    (void)c;
    fprintf(stderr, "nce: hook %u called with no rt_hook_call\n", id);
    abort();
}
#endif
__attribute__((weak)) void rt_kick_point(void) {}

// ---- encodings
#define A64_NOP 0xd503201fu
static uint32_t enc_b(uint64_t from, uint64_t to) { return 0x14000000u | (uint32_t)(((int64_t)(to - from) >> 2) & 0x3ffffff); }
static uint32_t enc_bl(uint64_t from, uint64_t to) { return 0x94000000u | (uint32_t)(((int64_t)(to - from) >> 2) & 0x3ffffff); }
static int in_b_range(uint64_t from, uint64_t to) {
    int64_t d = (int64_t)(to - from);
    return d >= -(1ll << 27) && d < (1ll << 27);
}
static uint32_t enc_mrs_tpidr(unsigned rt) { return 0xd53bd040u | rt; }
static uint32_t enc_mrs_cntvct(unsigned rt) { return 0xd53be040u | rt; }
static uint32_t enc_ldr_x(unsigned rt, unsigned rn, uint64_t off) { return 0xf9400000u | (uint32_t)(off / 8) << 10 | rn << 5 | rt; }
static uint32_t enc_str_x(unsigned rt, unsigned rn, uint64_t off) { return 0xf9000000u | (uint32_t)(off / 8) << 10 | rn << 5 | rt; }
static uint32_t enc_add_hi(unsigned rd, unsigned rn, uint64_t imm12) { return 0x91400000u | (uint32_t)imm12 << 10 | rn << 5 | rd; }
static uint32_t enc_movz_x(unsigned rd, unsigned imm, unsigned sh) { return 0xd2800000u | sh / 16 << 21 | imm << 5 | rd; }
static uint32_t enc_movk_x(unsigned rd, unsigned imm, unsigned sh) { return 0xf2800000u | sh / 16 << 21 | imm << 5 | rd; }
static uint32_t enc_movz_w(unsigned rd, unsigned imm) { return 0x52800000u | imm << 5 | rd; }
static uint32_t enc_movk_w16(unsigned rd, unsigned imm) { return 0x72a00000u | imm << 5 | rd; }
#define ENC_PUSH_X16_X30 0xa9bf7bf0u  // stp x16, x30, [sp, #-16]!
#define ENC_POP_X16_X30 0xa8c17bf0u   // ldp x16, x30, [sp], #16
static uint32_t enc_push1(unsigned rt) { return 0xf81f0fe0u | rt; }  // str xt, [sp, #-16]!
static uint32_t enc_pop1(unsigned rt) { return 0xf84107e0u | rt; }   // ldr xt, [sp], #16
static uint32_t enc_and_not63(unsigned rd, unsigned rn) { return 0x927ae400u | rn << 5 | rd; }  // and xd, xn, #~63
static uint32_t enc_stp_zr(unsigned rn, unsigned off) { return 0xa9000000u | (off / 8) << 15 | 31u << 10 | rn << 5 | 31u; }
#define ENC_BRK_TRAP (0xd4200000u | NCE_TRAP_IMM << 5)

// ---- matches (design 1.2)
enum { M_NONE = -1 };
static int classify(uint32_t w, unsigned *reg) {
    *reg = w & 0x1f;
    if ((w & 0xffe0001fu) == 0xd4000001u) { *reg = w >> 5 & 0xffff; return NCE_S_SVC; }
    switch (w & ~0x1fu) {
    case 0xd53bd060u: return NCE_S_TPIDRRO;
    case 0xd53bd040u: return NCE_S_TPIDR;
    case 0xd51bd040u: return NCE_S_MSR_TPIDR;
    case 0xd53be020u: return NCE_S_CNTPCT;
    case 0xd53be040u: return NCE_S_CNTVCT;
    case 0xd53be000u: return NCE_S_CNTFRQ;
    case 0xd50b7420u: return g_zva_patch ? NCE_S_DCZVA : M_NONE;
    case 0xd53b00e0u: return g_zva_patch ? NCE_S_DCZID : M_NONE;
    }
    return M_NONE;
}
static int counter_kind(int kind) { return kind == NCE_S_CNTPCT || kind == NCE_S_CNTVCT; }
static int stores_memory(int kind) {
    return kind == NCE_S_SVC || kind == NCE_S_MSR_TPIDR || (counter_kind(kind) && !g_counter_native) || kind == NCE_S_DCZVA;
}
static int is_ldx(uint32_t w) { return (w & 0x3fc00000u) == 0x08400000u; }
static int is_stx(uint32_t w) { return (w & 0x3fc00000u) == 0x08000000u; }
static int is_clrex(uint32_t w) { return (w & 0xfffff0ffu) == 0xd503305fu; }
// F3: a storing trampoline between a load-exclusive and its store-exclusive clears the monitor every time (design
// section 6). Heuristic: a load-exclusive within 16 words before with no store-exclusive/CLREX between, and a
// store-exclusive within 16 words after.
static int in_exclusive(const uint32_t *t, size_t n, size_t i) {
    int back = 0;
    for (size_t j = i; j-- > 0 && i - j <= 16;) {
        if (is_stx(t[j]) || is_clrex(t[j])) return 0;
        if (is_ldx(t[j])) { back = 1; break; }
    }
    if (!back) return 0;
    for (size_t j = i + 1; j < n && j - i <= 16; j++)
        if (is_stx(t[j])) return 1;
    return 0;
}
static int in_ranges(const NceRange *r, size_t n, uint64_t a) {  // r sorted, disjoint (gen.py --nce-table)
    size_t lo = 0, hi = n;
    while (lo < hi) {  // last range with r.lo <= a
        size_t mid = (lo + hi) / 2;
        if (r[mid].lo <= a) lo = mid + 1; else hi = mid;
    }
    return lo && a < r[lo - 1].hi;
}

int nce_init(void) {
    g_page = sysconf(_SC_PAGESIZE);
    if (g_page <= 0 || (g_page & (g_page - 1))) { fprintf(stderr, "nce: bad page size %ld\n", g_page); return -1; }
    uint64_t tp;
    __asm__ volatile("mrs %0, tpidr_el0" : "=r"(tp));
    nce_tb_off = (uint64_t)(uintptr_t)&nce_tb - tp;
    if (nce_tb_off >= (1ull << 24) || nce_tb_off % 16) {  // trampolines use add #hi, lsl 12 + an 8-byte-scaled ldr
        fprintf(stderr, "nce: thread block at TP+%#llx is not a static-TLS offset (dlopen'd?)\n", (unsigned long long)nce_tb_off);
        return -1;
    }
    // F4 device facts: the Switch's ARMv8.0 + CRC + crypto set (design 5.6). A missing one would force its users lifted.
    unsigned long hw = getauxval(AT_HWCAP);
    const unsigned long need = HWCAP_FP | HWCAP_ASIMD | HWCAP_AES | HWCAP_PMULL | HWCAP_SHA1 | HWCAP_SHA2 | HWCAP_CRC32;
    if ((hw & need) != need) fprintf(stderr, "nce: hwcaps %#lx lack %#lx (F4)\n", hw, need & ~hw);
    // DC ZVA block: left native when it is 64 bytes (design 1.2); otherwise a raw `dc zva` (Horizon code may assume
    // 64 without reading DCZID) would zero the wrong amount, so ZVA and the DCZID read are patched (qemu max: 512).
    uint64_t dz, fq;
    __asm__ volatile("mrs %0, dczid_el0" : "=r"(dz));
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(fq));
    nce_host_dczid = (unsigned)dz;
    nce_host_cntfrq = fq;
    g_zva_patch = (dz & 0x1f) != 4;
    nce_thread_reset(0, 0);
    return 0;
}

int nce_set_counter(int mode) {
    if (!g_page) nce_init();
    g_counter_native = mode == 2 || (mode == 1 && nce_host_cntfrq == 19200000);
    return g_counter_native;
}

const char *nce_facts(void) {
    static char buf[160];
    snprintf(buf, sizeof buf, "page=%ld dczid=%u zva=%s cntfrq=%llu counter=%s", g_page, nce_host_dczid,
             g_zva_patch ? "patched" : "native", (unsigned long long)nce_host_cntfrq,
             g_counter_native ? "native" : "host-call");
    return buf;
}

NceThread *nce_thread(void) { return &nce_tb; }
void nce_thread_reset(uint64_t tpidrro, uint64_t tpidr) {
    memset(&nce_tb, 0, sizeof nce_tb);
    nce_tb.tpidrro = tpidrro, nce_tb.tpidr = tpidr, nce_tb.state = 1;
    nce_tb.tid = (int32_t)syscall(SYS_gettid);
}

// ---- island emitter
typedef struct { uint8_t *buf; uint64_t addr, size, used; } Island;
static uint64_t isl_word(Island *is, uint32_t w) {
    uint64_t a = is->addr + is->used;
    memcpy(is->buf + is->used, &w, 4);
    is->used += 4;
    return a;
}
static uint64_t isl_blob(Island *is, const uint8_t *b, const uint8_t *e) {
    is->used = (is->used + 15) & ~15ull;
    uint64_t a = is->addr + is->used;
    memcpy(is->buf + is->used, b, (size_t)(e - b));
    is->used += (uint64_t)(e - b);
    return a;
}
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

// TLS slot address into Xd: mrs Xd, tpidr_el0 ; [add Xd, Xd, #hi, lsl 12] ; then the caller's ldr/str uses lo.
static uint64_t emit_tb(Island *is, unsigned rd, uint64_t slot) {
    uint64_t off = nce_tb_off + slot;
    isl_word(is, enc_mrs_tpidr(rd));
    if (off >> 12) isl_word(is, enc_add_hi(rd, rd, off >> 12));
    return off & 0xfff;
}

static void fill_blob_ret(uint8_t *dst) {
    put64(dst + (nce_ret_lit_tboff - nce_blob_ret), nce_tb_off);
    put64(dst + (nce_ret_lit_exit - nce_blob_ret), (uint64_t)(uintptr_t)nce_enter_exit);
}
static void fill_blob_hle(uint8_t *dst) {
    put64(dst + (nce_hle_lit_tboff - nce_blob_hle), nce_tb_off);
    put64(dst + (nce_hle_lit_call - nce_blob_hle), (uint64_t)(uintptr_t)nce_host_call);
    put64(dst + (nce_hle_lit_kick - nce_blob_hle), (uint64_t)(uintptr_t)nce_kick_service);
    if (nce_break & NCE_BREAK_HLE_LR) {  // ldr x30, [x16, #232] (x29's slot)
        uint32_t w = enc_ldr_x(30, 16, 232);
        memcpy(dst + (nce_hle_brk_lr - nce_blob_hle), &w, 4);
    }
}
size_t nce_return_thunk_size(void) { return (size_t)(nce_blob_ret_end - nce_blob_ret); }
void nce_place_return_thunk(void *dst) {
    memcpy(dst, nce_blob_ret, nce_return_thunk_size());
    fill_blob_ret(dst);
}
uint64_t nce_return_thunk(const NceModule *m) { return m->island; }  // first blob of every island

// HLE entry / replace-hook thunk: str x16, [sp, #-16]! ; movz w16, #imm ; movk w16, #kind, lsl 16 ; b stub
static void emit_hle_entry(Island *is, unsigned kind, unsigned imm, uint64_t stub) {
    isl_word(is, enc_push1(16));
    isl_word(is, enc_movz_w(16, imm & 0xffff));
    isl_word(is, enc_movk_w16(16, kind));
    uint64_t a = is->addr + is->used;
    isl_word(is, enc_b(a, stub));
}

static uint64_t emit_trampoline(Island *is, uint64_t site, int kind, unsigned reg, uint64_t stub) {
    uint64_t t = is->addr + is->used, back = site + 4;
    if (counter_kind(kind) && g_counter_native) {  // mrs xd, cntvct_el0 ; b back (CNTPCT too: not readable at EL0 everywhere)
        if (reg != 31) isl_word(is, enc_mrs_cntvct(reg));
        uint64_t a = is->addr + is->used;
        isl_word(is, enc_b(a, back));
        return t;
    }
    switch (kind) {
    case NCE_S_SVC:
    case NCE_S_CNTPCT:
    case NCE_S_CNTVCT: {  // full crossing: push x16/x30, code in w16, bl stub, pop, b back, .quad site
        unsigned k = kind == NCE_S_SVC ? NCE_K_SVC : NCE_K_COUNTER;
        isl_word(is, ENC_PUSH_X16_X30);
        isl_word(is, enc_movz_w(16, reg & 0xffff));
        isl_word(is, enc_movk_w16(16, k));
        uint64_t a = is->addr + is->used;
        isl_word(is, enc_bl(a, stub));
        isl_word(is, ENC_POP_X16_X30);
        a = is->addr + is->used;
        isl_word(is, enc_b(a, back));
        isl_word(is, (uint32_t)site);  // little-endian .quad site
        isl_word(is, (uint32_t)(site >> 32));
        break;
    }
    case NCE_S_TPIDRRO:
    case NCE_S_TPIDR: {  // mrs Xd, tpidr_el0 ; ldr Xd, [Xd, #slot] ; b back (no stores, no scratch)
        if (reg != 31) {
            uint64_t slot = kind == NCE_S_TPIDRRO && !(nce_break & NCE_BREAK_TPIDR_SLOT) ? NCE_TB_TPIDRRO : NCE_TB_TPIDR;
            uint64_t lo = emit_tb(is, reg, slot);
            isl_word(is, enc_ldr_x(reg, reg, lo));
        }
        uint64_t a = is->addr + is->used;
        isl_word(is, enc_b(a, back));
        break;
    }
    case NCE_S_MSR_TPIDR: {  // str s, [sp,#-16]! ; mrs s, tpidr_el0 ; str Xt, [s, #slot] ; ldr s, [sp], #16 ; b back
        unsigned s = reg == 16 ? 17 : 16;
        isl_word(is, enc_push1(s));
        uint64_t lo = emit_tb(is, s, NCE_TB_TPIDR);
        isl_word(is, enc_str_x(reg, s, lo));  // Rt = 31 stores xzr
        isl_word(is, enc_pop1(s));
        uint64_t a = is->addr + is->used;
        isl_word(is, enc_b(a, back));
        break;
    }
    case NCE_S_DCZVA: {  // str s, [sp,#-16]! ; and s, Xt, #~63 ; 4 x stp xzr, xzr, [s, #16k] ; ldr s, [sp], #16 ; b back
        unsigned s = reg == 16 ? 17 : 16;
        isl_word(is, enc_push1(s));
        isl_word(is, enc_and_not63(s, reg));
        for (unsigned o = 0; o < 64; o += 16) isl_word(is, enc_stp_zr(s, o));
        isl_word(is, enc_pop1(s));
        uint64_t a = is->addr + is->used;
        isl_word(is, enc_b(a, back));
        break;
    }
    case NCE_S_DCZID: {  // movz Xd, #4 ; b back
        if (reg != 31) isl_word(is, enc_movz_x(reg, 4, 0));
        uint64_t a = is->addr + is->used;
        isl_word(is, enc_b(a, back));
        break;
    }
    case NCE_S_CNTFRQ: {  // the Switch's 19.2 MHz, whatever the host's rate (rt_ticks rescales counter reads)
        if (reg != 31) {
            isl_word(is, enc_movz_x(reg, 0xf800, 0));
            isl_word(is, enc_movk_x(reg, 0x0124, 16));
        }
        uint64_t a = is->addr + is->used;
        isl_word(is, enc_b(a, back));
        break;
    }
    }
    return t;
}

static uint64_t round_up(uint64_t v, uint64_t a) { return (v + a - 1) & ~(a - 1); }

static uint64_t blobs_size(void) {
    return round_up(nce_return_thunk_size(), 16) + round_up((uint64_t)(nce_blob_stub_end - nce_blob_stub), 16) +
           round_up((uint64_t)(nce_blob_hle_end - nce_blob_hle), 16);
}

uint64_t nce_island_size(uint64_t nsites, unsigned hooks) {  // (also used by ports to size their carve)
    if (!g_page) nce_init();
    return round_up(blobs_size() + nsites * 48 + hooks * 16ull + 64, (uint64_t)g_page);
}

int nce_patch_module(NceModule *m) {
    if (!g_page && nce_init()) return -1;
    if (g_nmods >= NCE_MAX_MODULES) return -1;
    memset(&m->census, 0, sizeof m->census);
    uint32_t *t = (uint32_t *)(uintptr_t)m->base;
    size_t n = m->text_size / 4;
    // pass 1: count sites (island size is known before it is mapped)
    size_t nsites = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned r;
        if (classify(t[i], &r) != M_NONE) nsites++;
    }
    m->island_size = nce_island_size(nsites, m->hook_room);
    m->island = 0;
    if (m->island_at) {  // caller memory (a port's guest window): already writable
        if (m->island_size > m->island_room) {
            fprintf(stderr, "nce: %s: island needs %#llx bytes, %#llx given\n", m->name,
                    (unsigned long long)m->island_size, (unsigned long long)m->island_room);
            return -1;
        }
        m->island = m->island_at;
    } else {  // one island after the module's end (design 1.6); host-owned memory, may lie past the guest window
        uint64_t hint = round_up(m->base + m->image_size, 0x10000);
        for (int k = 0; k < 4096 && !m->island; k++, hint += 0x10000) {
            void *p = mmap((void *)(uintptr_t)hint, m->island_size, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
            if (p == (void *)(uintptr_t)hint) m->island = hint;
            else if (p != MAP_FAILED) munmap(p, m->island_size);
        }
    }
    if (!m->island) { fprintf(stderr, "nce: %s: no island near %#llx\n", m->name, (unsigned long long)m->base); return -1; }
    Island is = {(uint8_t *)(uintptr_t)m->island, m->island, m->island_size, 0};
    uint64_t ret = isl_blob(&is, nce_blob_ret, nce_blob_ret_end);
    fill_blob_ret(is.buf + (ret - is.addr));
    uint64_t stub = isl_blob(&is, nce_blob_stub, nce_blob_stub_end);
    uint8_t *sb = is.buf + (stub - is.addr);
    put64(sb + (nce_stub_lit_tboff - nce_blob_stub), nce_tb_off);
    put64(sb + (nce_stub_lit_call - nce_blob_stub), (uint64_t)(uintptr_t)nce_host_call);
    put64(sb + (nce_stub_lit_kick - nce_blob_stub), (uint64_t)(uintptr_t)nce_kick_service);
    if (nce_break & NCE_BREAK_SP) memcpy(sb + (nce_stub_brk_sp - nce_blob_stub), &(uint32_t){A64_NOP}, 4);
    if (nce_break & NCE_BREAK_V16) memcpy(sb + (nce_stub_brk_v16 - nce_blob_stub), &(uint32_t){A64_NOP}, 4);
    if (nce_break & NCE_BREAK_X18) memcpy(sb + (nce_stub_brk_x18 - nce_blob_stub), &(uint32_t){A64_NOP}, 4);
    m->hle_stub = isl_blob(&is, nce_blob_hle, nce_blob_hle_end);
    fill_blob_hle(is.buf + (m->hle_stub - is.addr));
    is.used = (is.used + 15) & ~15ull;
    g_tramp_lo[g_nmods] = is.addr + is.used;

    m->trap_words = calloc(nsites + 1, 4);
    m->trap_sites = calloc(nsites + 1, 8);
    m->ntrap = 0;
    m->hook_words = calloc(m->hook_room + 1u, 4);
    m->hook_sites = calloc(m->hook_room + 1u, 8);
    m->nhook = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned reg;
        int kind = classify(t[i], &reg);
        if (kind == M_NONE) continue;
        uint64_t site = m->base + 4 * i;
        if (m->data && in_ranges(m->data, m->ndata, site)) { m->census.unpatched_data++; continue; }
        if (kind == NCE_S_SVC && (m->flags & NCE_F_NO_SVC)) { m->census.unpatched_data++; continue; }
        if (!m->code || !in_ranges(m->code, m->ncode, site)) m->census.unknown_range++;  // patched anyway (1.3)
        m->census.sites[kind]++;
        if (counter_kind(kind) && g_counter_native) m->census.counter_light++;
        if (stores_memory(kind) && in_exclusive(t, n, i)) m->census.f3_excl++;
        is.used = (is.used + 7) & ~7ull;  // the SVC literal is 8-aligned when the trampoline starts 8-aligned
        uint64_t tr = is.addr + is.used;
        if (!(m->flags & NCE_F_TRAP_ALL) && in_b_range(site, tr) && in_b_range(tr + 40, site + 4)) {
            emit_trampoline(&is, site, kind, reg, stub);
            t[i] = enc_b(site, tr);
        } else {  // trap form (design 1.5, 2): BRK #NCE_TRAP_IMM, emulated by nce_trap()
            m->trap_sites[m->ntrap] = site;
            m->trap_words[m->ntrap++] = t[i];
            t[i] = ENC_BRK_TRAP;
            m->census.trap_form++;
        }
    }
    m->island_used = is.used;
    m->census.island_bytes = (unsigned)is.used;
    g_mods[g_nmods++] = m;
    return 0;
}

int nce_hook_replace(NceModule *m, uint64_t addr, uint32_t id) {
    if (nce_break & NCE_BREAK_HOOK_SITE) addr += 4;
    uint32_t *w = (uint32_t *)(uintptr_t)addr;
    int bad = addr < m->base || addr >= m->base + m->text_size || (addr & 3) || id > 0xffff || m->nhook >= m->hook_room ||
              m->island_used + 16 > m->island_size;
    if (!bad) {  // a patched site (its B into this island, or the trap form) cannot take a hook too
        uint32_t cur = *w;
        int64_t d = (int64_t)((int32_t)(cur << 6) >> 4);  // imm26 * 4, sign-extended
        bad = cur == ENC_BRK_TRAP || ((cur & 0xfc000000u) == 0x14000000u && addr + (uint64_t)d >= m->island &&
                                      addr + (uint64_t)d < m->island + m->island_size);
    }
    Island is = {(uint8_t *)(uintptr_t)m->island, m->island, m->island_size, m->island_used};
    is.used = (is.used + 15) & ~15ull;
    uint64_t th = is.addr + is.used;
    if (!bad && (!in_b_range(addr, th) || !in_b_range(th + 12, m->hle_stub))) bad = 1;
    if (bad) {
        m->census.hook_fail++;
        fprintf(stderr, "nce: %s: replace hook %u at %#llx refused\n", m->name, id, (unsigned long long)addr);
        return -1;
    }
    emit_hle_entry(&is, NCE_K_HOOK, id, m->hle_stub);
    m->hook_sites[m->nhook] = addr;
    m->hook_words[m->nhook++] = *w;
    *w = enc_b(addr, th);
    m->island_used = is.used;
    m->census.island_bytes = (unsigned)is.used;
    m->census.hooks++;
    return 0;
}

int nce_seal_module(NceModule *m) {
    uint64_t lo = m->base & ~(uint64_t)(g_page - 1), hi = round_up(m->base + m->text_size, (uint64_t)g_page);
    if (mprotect((void *)(uintptr_t)lo, hi - lo, PROT_READ | PROT_EXEC)) { perror("nce: mprotect text"); return -1; }
    if (mprotect((void *)(uintptr_t)m->island, m->island_size, PROT_READ | PROT_EXEC)) { perror("nce: mprotect island"); return -1; }
    // the whole text was written as data (segment copy), not only the patched words (design 2)
    __builtin___clear_cache((char *)(uintptr_t)lo, (char *)(uintptr_t)hi);
    __builtin___clear_cache((char *)(uintptr_t)m->island, (char *)(uintptr_t)(m->island + m->island_size));
    return 0;
}

void nce_reset(void) {
    for (int k = 0; k < g_nmods; k++) {
        NceModule *m = g_mods[k];
        free(m->trap_words), free(m->trap_sites), free(m->hook_words), free(m->hook_sites);
        m->trap_words = 0, m->trap_sites = 0, m->hook_words = 0, m->hook_sites = 0, m->ntrap = m->nhook = 0;
    }
    g_nmods = 0;
    g_hle_base = g_hle_n = 0;
}

int nce_hle_island(uint64_t base, size_t n, size_t bytes) {
    if (!g_page && nce_init()) return -1;
    uint64_t stub = round_up(base + 16 * n, 64), blob = (uint64_t)(nce_blob_hle_end - nce_blob_hle);
    if (n > 0x10000 || (base & 15) || stub + blob > base + bytes) {
        fprintf(stderr, "nce: HLE island: %zu entries + stub do not fit %#zx bytes at %#llx\n", n, bytes, (unsigned long long)base);
        return -1;
    }
    Island is = {(uint8_t *)(uintptr_t)base, base, bytes, stub - base};
    isl_blob(&is, nce_blob_hle, nce_blob_hle_end);
    fill_blob_hle((uint8_t *)(uintptr_t)stub);
    is.used = 0;
    for (size_t i = 0; i < n; i++) emit_hle_entry(&is, NCE_K_HLE, (unsigned)i, stub);
    uint64_t hi = round_up(stub + blob, (uint64_t)g_page);
    if (mprotect((void *)(uintptr_t)base, hi - base, PROT_READ | PROT_EXEC)) { perror("nce: mprotect HLE island"); return -1; }
    __builtin___clear_cache((char *)(uintptr_t)base, (char *)(uintptr_t)hi);
    g_hle_base = base, g_hle_n = n;
    return 0;
}

// ---- guest to host
extern uint64_t rt_ticks(void);
int nce_xc_on;
uint64_t nce_xc_kind[NCE_XC_KINDS];
uint64_t nce_xc_hle[NCE_XC_HLE_SLOTS];
void nce_host_call(Cpu *c, uint32_t code, uint64_t site) {
    unsigned kind = code >> 16, imm = code & 0xffff;
    if (__builtin_expect(nce_xc_on, 0)) nce_xc_add(&nce_xc_kind[kind & (NCE_XC_KINDS - 1)]);
    if (kind == NCE_K_SVC) rt_svc(c, imm, site);
    else if (kind == NCE_K_COUNTER) {
        uint64_t v = rt_ticks();
        if (imm != 31) c->x[imm] = v;
    } else if (kind == NCE_K_HLE) {
        c->pc = g_hle_base + 16ull * imm;  // as a lifted call through the fake address leaves it
        rt_hle_call(c, imm);
    } else if (kind == NCE_K_HOOK) {
        rt_hook_call(c, imm);
    }
}

// ---- trap form and ucontext helpers
struct nce_ctx_head { uint32_t magic, size; };
struct nce_fpsimd { struct nce_ctx_head head; uint32_t fpsr, fpcr; __uint128_t vregs[32]; };
#define NCE_FPSIMD_MAGIC 0x46508001u
#define NCE_SVE_MAGIC 0x53564501u
// Signal-frame records (Linux uapi asm/sigcontext.h). When the thread has live SVE state the kernel restores the
// vector registers from the SVE record (Z0-Z31, vl bytes each at +16), not from the FP/SIMD record; qemu-user always
// writes one when its CPU has SVE. So both are read and written; a V write zeroes the rest of its Z register.
static struct nce_ctx_head *uc_rec(const ucontext_t *uc, uint32_t magic) {
    const uint8_t *p = (const uint8_t *)uc->uc_mcontext.__reserved;
    for (size_t off = 0; off + 8 <= sizeof uc->uc_mcontext.__reserved;) {
        const struct nce_ctx_head *h = (const void *)(p + off);
        if (h->magic == magic) return (struct nce_ctx_head *)(uintptr_t)h;
        if (!h->magic || !h->size) break;
        off += h->size;
    }
    return 0;
}
static uint8_t *uc_zregs(const ucontext_t *uc, unsigned *vl) {
    struct nce_ctx_head *h = uc_rec(uc, NCE_SVE_MAGIC);
    if (!h) return 0;
    *vl = *(const uint16_t *)(h + 1);
    if (!*vl || h->size < 16 + 32u * *vl) return 0;  // header only: no live SVE state
    return (uint8_t *)h + 16;
}
void nce_uc_to_cpu(const void *ucv, Cpu *c) {
    const ucontext_t *uc = ucv;
    for (int i = 0; i < 31; i++) c->x[i] = uc->uc_mcontext.regs[i];
    c->sp = uc->uc_mcontext.sp;
    c->pc = uc->uc_mcontext.pc;
    c->nzcv = uc->uc_mcontext.pstate & 0xf0000000ull;
    unsigned vl;
    uint8_t *z = uc_zregs(uc, &vl);
    struct nce_fpsimd *f = (struct nce_fpsimd *)uc_rec(uc, NCE_FPSIMD_MAGIC);
    for (int i = 0; i < 32; i++) {
        if (z) memcpy(&c->v[i], z + (size_t)vl * i, 16);
        else if (f) c->v[i] = f->vregs[i];
    }
}
void nce_cpu_to_uc(const Cpu *c, void *ucv) {
    ucontext_t *uc = ucv;
    for (int i = 0; i < 31; i++) uc->uc_mcontext.regs[i] = c->x[i];
    uc->uc_mcontext.sp = c->sp;
    uc->uc_mcontext.pc = c->pc;
    uc->uc_mcontext.pstate = (uc->uc_mcontext.pstate & ~0xf0000000ull) | (c->nzcv & 0xf0000000ull);
    unsigned vl;
    uint8_t *z = uc_zregs(uc, &vl);
    struct nce_fpsimd *f = (struct nce_fpsimd *)uc_rec(uc, NCE_FPSIMD_MAGIC);
    for (int i = 0; i < 32; i++) {
        if (f) f->vregs[i] = c->v[i];
        if (z) {
            memset(z + (size_t)vl * i, 0, vl);
            memcpy(z + (size_t)vl * i, &c->v[i], 16);
        }
    }
}

static int find_trap(uint64_t pc, uint32_t *word) {
    for (int k = 0; k < g_nmods; k++) {
        NceModule *m = g_mods[k];
        size_t lo = 0, hi = m->ntrap;
        while (lo < hi) {
            size_t mid = (lo + hi) / 2;
            if (m->trap_sites[mid] < pc) lo = mid + 1; else hi = mid;
        }
        if (lo < m->ntrap && m->trap_sites[lo] == pc) { *word = m->trap_words[lo]; return 1; }
    }
    return 0;
}

// in-host bit set / cleared from C (bit 1 kept)
static uint64_t state_enter_host(void) { return __atomic_fetch_or(&nce_tb.state, 1, __ATOMIC_ACQ_REL); }
static void state_restore(uint64_t old) {
    if (!(old & 1)) __atomic_fetch_and(&nce_tb.state, ~1ull, __ATOMIC_ACQ_REL);
}

// An SVC run from a signal handler (trap form: SIGTRAP; late SVC: SIGSYS) runs with that signal blocked, and every
// thread the SVC creates inherits the mask. A trap site in such a thread (or a nested one: an SVC whose host code runs
// guest code again) then raises a blocked synchronous signal, which the kernel turns into a silent kill of the
// process (seen on a Dragon Q6A, 2c: trap form with every thread native, dead at the first worker thread). So the
// NCE signals are unblocked for the host call; sigreturn puts the handler's mask back.
static int g_kick_sig;
static void host_call_from_signal(Cpu *c, uint32_t code, uint64_t site) {
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGTRAP);
    sigaddset(&m, SIGSYS);
    if (g_kick_sig) sigaddset(&m, g_kick_sig);
    pthread_sigmask(SIG_UNBLOCK, &m, NULL);
    nce_host_call(c, code, site);
}

int nce_trap(void *ucv) {
    ucontext_t *uc = ucv;
    uint64_t pc = uc->uc_mcontext.pc;
    uint32_t w;
    if (*(const uint32_t *)(uintptr_t)pc != ENC_BRK_TRAP || !find_trap(pc, &w)) return 0;
    unsigned reg;
    int kind = classify(w, &reg);
    Cpu tmp, *c = nce_tb.cpu ? nce_tb.cpu : &tmp;  // SVC code gets the thread's own Cpu (ports embed it in KThread)
    uint64_t keep_pc = c->pc;  // c->pc is the indirect-dispatch target, not the guest PC: leave it as it was
    nce_uc_to_cpu(uc, c);
    if (counter_kind(kind) && g_counter_native) {
        uint64_t v;
        __asm__ volatile("mrs %0, cntvct_el0" : "=r"(v));
        if (reg != 31) c->x[reg] = v;
    } else switch (kind) {
    case NCE_S_SVC: {
        uint64_t st = state_enter_host();
        host_call_from_signal(c, NCE_K_SVC << 16 | reg, pc);
        state_restore(st);
        break;
    }
    case NCE_S_CNTPCT:
    case NCE_S_CNTVCT: nce_host_call(c, NCE_K_COUNTER << 16 | reg, pc); break;
    case NCE_S_TPIDRRO: if (reg != 31) { c->x[reg] = nce_tb.tpidrro; } break;
    case NCE_S_TPIDR: if (reg != 31) { c->x[reg] = nce_tb.tpidr; } break;
    case NCE_S_MSR_TPIDR: nce_tb.tpidr = reg == 31 ? 0 : c->x[reg]; break;
    case NCE_S_CNTFRQ: if (reg != 31) { c->x[reg] = 19200000; } break;
    case NCE_S_DCZVA: memset((void *)(uintptr_t)((reg == 31 ? 0 : c->x[reg]) & ~63ull), 0, 64); break;
    case NCE_S_DCZID: if (reg != 31) { c->x[reg] = 4; } break;
    default: return 0;
    }
    c->pc = pc + 4;
    nce_cpu_to_uc(c, uc);
    c->pc = keep_pc;
    return 1;
}

// ---- seccomp net (design 5.6, plan 2b 1.1)
unsigned nce_late_svcs;
static uint64_t g_probe;           // the start-up probe's SVC address (not a guest SVC)
static volatile unsigned g_probe_hits;
static int g_seccomp_on;

static const char *where(uint64_t a, uint64_t *off) {
    for (int k = 0; k < g_nmods; k++)
        if (a >= g_mods[k]->base && a < g_mods[k]->base + g_mods[k]->image_size) {
            *off = a - g_mods[k]->base;
            return g_mods[k]->name;
        }
    *off = a;
    return "?";
}

int nce_late_svc(void *siv, void *ucv) {
    siginfo_t *si = siv;
    ucontext_t *uc = ucv;
    if (si->si_code != SYS_SECCOMP) return 0;
    uint64_t pc = uc->uc_mcontext.pc, at = pc - 4;  // the kernel reports the PC after the SVC
    if (at == g_probe) {
        g_probe_hits++;
        uc->uc_mcontext.regs[0] = 0;
        return 1;
    }
    uint32_t w = *(const uint32_t *)(uintptr_t)at;
    if ((w & 0xffe0001fu) != 0xd4000001u) return 0;
    unsigned imm = w >> 5 & 0xffff;
    Cpu tmp, *c = nce_tb.cpu ? nce_tb.cpu : &tmp;
    uint64_t keep_pc = c->pc;
    nce_uc_to_cpu(uc, c);  // (x0 is the guest's: the kernel rolls the skipped syscall back before SIGSYS)
    if (nce_late_svcs++ < 16) {
        uint64_t off;
        const char *mn = where(at, &off);
        fprintf(stderr, "nce: late SVC #%#x at %#llx (%s+%#llx): run through the seccomp net\n", imm,
                (unsigned long long)at, mn, (unsigned long long)off);
    }
    uint64_t st = state_enter_host();
    host_call_from_signal(c, NCE_K_SVC << 16 | imm, at);
    state_restore(st);
    c->pc = pc;
    nce_cpu_to_uc(c, uc);
    c->pc = keep_pc;
    return 1;
}

int nce_seccomp_install(uint64_t lo, uint64_t hi) {
    if (g_seccomp_on) return 0;  // once per process (irremovable)
    uint32_t lh = (uint32_t)(lo >> 32), ll = (uint32_t)lo, hh = (uint32_t)(hi >> 32), hl = (uint32_t)hi;
    enum { IP_LO = offsetof(struct seccomp_data, instruction_pointer), IP_HI = IP_LO + 4 };
    struct sock_filter f[] = {
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch)),  // 0
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 0, 11),          // 1: other arch -> allow
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, IP_HI),                               // 2
        BPF_JUMP(BPF_JMP | BPF_JGT | BPF_K, lh, 3, 0),                            // 3: ip.hi > lo.hi -> 7
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, lh, 0, 8),                            // 4: ip.hi < lo.hi -> allow
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, IP_LO),                               // 5
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, ll, 0, 6),                            // 6: ip < lo -> allow
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, IP_HI),                               // 7: ip >= lo
        BPF_JUMP(BPF_JMP | BPF_JGT | BPF_K, hh, 4, 0),                            // 8: ip.hi > hi.hi -> allow
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, hh, 0, 2),                            // 9: ip.hi < hi.hi -> trap
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, IP_LO),                               // 10
        BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, hl, 1, 0),                            // 11: ip >= hi -> allow
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRAP),                              // 12
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),                             // 13
    };
    struct sock_fprog prog = {(unsigned short)(sizeof f / sizeof f[0]), f};
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return -1;
    long r = syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &prog);
    if (r) { if (r > 0) errno = EBUSY; return -1; }
    g_seccomp_on = 1;
    return 0;
}

// Proves the net works (qemu-user may accept the filter and never apply it): a getpid SVC placed at `page` (one
// page of caller memory inside the filtered range, writable) must arrive in nce_late_svc. The SIGSYS handler must
// be installed. 0 = it did; -1 = it did not (do not rely on the net).
int nce_seccomp_probe(uint64_t page) {
    static const uint32_t code[] = {0xd2801588u /* mov x8, #172 */, 0xd4000001u /* svc #0 */, 0xd65f03c0u /* ret */};
    memcpy((void *)(uintptr_t)page, code, sizeof code);
    if (mprotect((void *)(uintptr_t)page, (size_t)g_page, PROT_READ | PROT_EXEC)) return -1;
    __builtin___clear_cache((char *)(uintptr_t)page, (char *)(uintptr_t)page + sizeof code);
    g_probe = page + 4;
    unsigned before = g_probe_hits;
    long r = ((long (*)(void))(uintptr_t)page)();
    g_probe = 0;
    (void)r;
    return g_probe_hits == before + 1 ? 0 : -1;
}

// ---- kick (design section 4)
unsigned long nce_kicks_sent, nce_kicks_served;

static int guest_pc(uint64_t pc) {  // guest text, an island's trampolines / hook thunks, HLE entries (not the stubs)
    for (int k = 0; k < g_nmods; k++) {
        const NceModule *m = g_mods[k];
        if (pc >= m->base && pc < m->base + m->text_size) return 1;
        if (pc >= g_tramp_lo[k] && pc < m->island + m->island_size) return 1;
    }
    return g_hle_n && pc >= g_hle_base && pc < g_hle_base + 16 * g_hle_n;
}

void nce_kick_service(void) {
    __atomic_fetch_and(&nce_tb.state, ~2ull, __ATOMIC_ACQ_REL);
    __atomic_fetch_add(&nce_kicks_served, 1, __ATOMIC_RELAXED);
    rt_kick_point();
}

static void kick_handler(int sig, siginfo_t *si, void *ucv) {
    (void)sig, (void)si;
    ucontext_t *uc = ucv;
    if (!guest_pc(uc->uc_mcontext.pc)) return;  // host code or a stub: the stub's way back serves bit 1
    int e = errno;
    Cpu t;  // the interrupted guest state round trip (what a sampler or a future fallback reads)
    nce_uc_to_cpu(uc, &t);
    uint64_t old = state_enter_host();
    for (;;) {
        uint64_t s = __atomic_load_n(&nce_tb.state, __ATOMIC_ACQUIRE);
        if (s & 2) { nce_kick_service(); continue; }
        if (old & 1) break;  // (was already in host: cannot happen for a guest PC, kept for safety)
        if (__atomic_compare_exchange_n(&nce_tb.state, &s, s & ~1ull, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    }
    nce_cpu_to_uc(&t, uc);
    errno = e;
}

int nce_kick_install(int sig) {
    struct sigaction cur;
    if (sigaction(sig, 0, &cur) || cur.sa_handler != SIG_DFL) {
        fprintf(stderr, "nce: signal %d is taken: kick off\n", sig);
        return -1;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = kick_handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(sig, &sa, 0)) return -1;
    g_kick_sig = sig;
    return 0;
}

int nce_kick(NceThread *t) {
    if (!g_kick_sig || !t || !t->tid) return -1;
    uint64_t old = __atomic_fetch_or(&t->state, 2, __ATOMIC_ACQ_REL);
    if (old & 1) return 0;  // in host: served on its way back to guest code
    __atomic_fetch_add(&nce_kicks_sent, 1, __ATOMIC_RELAXED);
    syscall(SYS_tgkill, getpid(), t->tid, g_kick_sig);
    return 1;
}
#endif  // GUESTLIFTER_RT_IMPLEMENTATION
