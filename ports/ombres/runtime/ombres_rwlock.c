// ombres (old runtime/hle/rwlock_giveup.c, game-unique: a lock-order inversion in the game's own code)
// The game's reader/writer lock, "lock for write if the object is alive", with a bounded wait: every copy of it in
// main, found by a load-time scan of main's code and routed here. SPDX-License-Identifier: MIT
//
// Why: the main thread holds one object of this lock family for write and spins (YieldThread) for a second one, which
// a worker thread holds for read while it spins for the first one for write. A lock-order inversion in the game's own
// code: neither thread ever lets go, the frame counter stops. On the console the window is a few microseconds; on a
// loaded host a worker preempted inside it widens it to milliseconds (smoke stalls at frames ~2000-3800 at host load
// 22-26). Fix item proposals/ombres/20261125-x86-smoke-stall-on-main.md.
//
// The lock is a template: the game has one copy of the routine per class (1622 in v1.1.0, all called through
// vtables), in two forms that differ only in where the owner comes from: the calling thread (nn::os::GetCurrentThread)
// or a global "main thread" word. Lock word at obj+0x10: bits 0-7 waiting readers, 8-15 readers, 16-23 waiting
// writers, 24-31 write levels (recursion), 32-43 references (0 = the object is going away); 56-58 the write state;
// owner at obj+0x18.
//
// What: the same algorithm as the guest routine (one waiting writer more, then compare-and-swap to the write state
// with a yield between tries, recursion for the owner, "no references left" = fail and return 0), plus one rule:
// after RW_GIVEUP_NS of waiting it backs out exactly like the "no references" path and returns 0 (not locked), but
// only when the caller tests the result: its next instruction is cbz/cbnz w0 or tbz/tbnz w0, #0 (it skips the object
// this time); the main thread goes on and releases the lock the worker waits for. Not every caller does: some turn the
// result into "object or null" (tst w0, #1; csel) and load through it at once, because on the console 0 only comes
// from an object that is already going away. A give-up there is a null load (gate nvn-train8r7, x86 at host load 29:
// caller lr 700281f8c0, signal 11 at 0x8), so those callers keep waiting like the game. A wait that long never happens
// without the inversion (a 60 fps frame is 16 ms).
//
// The scan (ombres_rwlock_scan, at boot once the kernel is ready, before any guest code runs): every function of main
// that is this routine by its shape - the operations in order (the masks and constants of the word above, the waiter
// add / back-out, the yield loop, the compare-and-swap, the owner store, the recursion add), no instruction outside
// the short list it uses, no call but the yield and the owner fetch, no store but its stack frame, the lock word and
// the owner. The addresses it finds stay in memory (never written out). Debug key rwlock_giveup = 0 (ini [debug] or
// OMBRES_RWLOCK_GIVEUP=0) leaves the game's routine alone.
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "hle.h"
#include "hooks.h"      // (ct_env: the OMBRES_<knob> dev knobs)
#include "ombres.h"

#define RW_GIVEUP_NS (100ull * 1000000ull)

#define RW_REFS   0x00000fff00000000ull  // references: none = the object is going away
#define RW_WAITER 0x0000000000010000ull  // one waiting writer
#define RW_LEVEL  0x0000000001000000ull  // one write level (recursion)
#define RW_FREE   0xfcffffff00ff0000ull  // bits kept when the lock is free for a writer (no readers, no writer)
#define RW_HELD   0x04000000ff000000ull  // write held: flag + levels
#define RW_PHASE  0x0600000000000000ull  // the write-state bits the guest flips around storing the owner

static uint64_t rw_yield_fn, rw_curthread_fn, rw_owner_global;  // (set by the scan: guest addresses)

static inline _Atomic uint64_t *rw_word(uint64_t a) { return (_Atomic uint64_t *)(uintptr_t)a; }
static uint64_t rw_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

// Does the caller test the result before it uses the object? The instruction at its return address: cbz/cbnz w0|x0,
// or tbz/tbnz w0, #0.
static bool rw_caller_tests_result(uint64_t lr) {
    const uint32_t w = *(const volatile uint32_t *)(uintptr_t)lr;
    if ((w & 0x7e00001f) == 0x34000000) return true;                     // cbz / cbnz w0|x0
    if ((w & 0xfef8001f) == 0x36000000) return true;                     // tbz / tbnz w0, #0 (b5 = 0, b40 = 0)
    return false;
}

static void rw_lock_write_if_alive(Cpu *c, bool global_owner) {
    const uint64_t obj = c->x[0], lr = c->x[30], fn = c->pc;
    _Atomic uint64_t *w = rw_word(obj + 0x10), *owner = rw_word(obj + 0x18);
#define RW_ME() (global_owner ? *(const volatile uint64_t *)(uintptr_t)rw_owner_global : (guest_call(c, rw_curthread_fn), c->x[0]))
    uint64_t v = atomic_load_explicit(w, memory_order_acquire);
    if ((v & RW_HELD) > 0x0400000000000000ull) {  // (held for write: by us?)
        uint64_t o = atomic_load_explicit(owner, memory_order_acquire);
        if (RW_ME() == o) {
            atomic_fetch_add(w, RW_LEVEL);  // (one level more)
            c->x[0] = 1;
            return;
        }
    }
    v = atomic_fetch_add(w, RW_WAITER) + RW_WAITER;
    uint64_t t0 = 0;
    for (;;) {
        if (!(v & RW_REFS)) break;  // (going away: not locked)
        uint64_t want = v & RW_FREE;
        if (atomic_compare_exchange_strong(w, &want, (want + 0xff0000ull) ^ RW_PHASE)) {  // (one waiter less, level 1)
            uint64_t me = RW_ME();
            atomic_store_explicit(owner, me, memory_order_release);
            atomic_fetch_xor(w, RW_PHASE);
            c->x[0] = 1;
            return;
        }
        v = want;  // (the value seen)
        guest_call(c, rw_yield_fn);
        uint64_t now = rw_now();
        if (!t0) t0 = now;
        else if (now - t0 > RW_GIVEUP_NS) {
            if (!rw_caller_tests_result(lr)) {  // (0 would be a null object there: wait on like the game)
                static atomic_int nkeep;
                if (atomic_fetch_add(&nkeep, 1) < 40)
                    LOG("[rwlock] kept waiting for a write lock on %llx after %llu ms (fn %llx, lr %llx: the caller does "
                        "not test the result)\n", (unsigned long long)obj, (unsigned long long)((now - t0) / 1000000),
                        (unsigned long long)fn, (unsigned long long)lr);
                t0 = now;
                continue;
            }
            static atomic_int nlog;
            if (atomic_fetch_add(&nlog, 1) < 40)
                LOG("[rwlock] gave up a write lock on %llx after %llu ms (word %016llx, owner %llx, fn %llx %s, lr %llx): "
                    "skipped once\n", (unsigned long long)obj, (unsigned long long)((now - t0) / 1000000),
                    (unsigned long long)v, (unsigned long long)atomic_load_explicit(owner, memory_order_relaxed),
                    (unsigned long long)fn, global_owner ? "global owner" : "thread owner", (unsigned long long)lr);
            break;
        }
    }
#undef RW_ME
    atomic_fetch_sub(w, RW_WAITER);
    c->x[0] = 0;
}
static void rw_thread_owner(Cpu *c) { rw_lock_write_if_alive(c, false); }
static void rw_global_owner(Cpu *c) { rw_lock_write_if_alive(c, true); }

// ---- the scan: an A64 decoder for the few instruction kinds the routine uses
static uint64_t ones(int n) { return n >= 64 ? ~0ull : (1ull << n) - 1; }
static uint64_t ror(uint64_t x, int r, int esize) {
    r %= esize;
    uint64_t m = ones(esize);
    x &= m;
    return r ? ((x >> r) | (x << (esize - r))) & m : x;
}
static bool bitmask_imm(uint32_t w, uint64_t *out) {  // 64-bit logical immediate (N:immr:imms)
    int n = (w >> 22) & 1, immr = (w >> 16) & 63, imms = (w >> 10) & 63;
    uint32_t v = ((uint32_t)n << 6) | (~(uint32_t)imms & 63);
    int len = 31 - __builtin_clz(v | 1);
    if (len < 1 || !(v >> len)) return false;
    int esize = 1 << len, levels = esize - 1, s = imms & levels, r = immr & levels;
    if (s == levels) return false;
    uint64_t e = ror(ones(s + 1), r, esize), x = 0;
    for (int i = 0; i < 64; i += esize) x |= e << i;
    *out = x;
    return true;
}
static int64_t sext(uint64_t x, int bits) { return (int64_t)(x << (64 - bits)) >> (64 - bits); }

enum {  // instruction kinds
    K_OTHER, K_NOP, K_PRO, K_EPI, K_RET, K_BL, K_B, K_BCOND, K_CBZ, K_TBZ, K_ADRP, K_LDRU, K_ADDI, K_SUBI, K_ANDI, K_EORI,
    K_TSTI, K_MOVZ, K_MOVK, K_MOVZW, K_MOVR, K_CMPR, K_ANDR, K_ADDR, K_LDAR, K_LDAXR, K_STLXR, K_STLR, K_CLREX, K_STP_SP, K_LDP_SP,
};
typedef struct { int k, rd, rn, rm; uint64_t imm; } Insn;
static Insn dec(uint32_t w, uint64_t pc) {
    Insn i = {K_OTHER, w & 31, (w >> 5) & 31, (w >> 16) & 31, 0};
    uint64_t m;
    if (w == 0xd503201f) i.k = K_NOP;
    else if (w == 0xd65f03c0) i.k = K_RET;
    else if ((w & 0xfffff0ff) == 0xd503305f) i.k = K_CLREX;
    else if ((w & 0xffc00000) == 0xa9800000 && i.rn == 31) {  // stp x, x, [sp, #-n]!
        i.k = (i.rd == 29 && ((w >> 10) & 31) == 30) ? K_PRO : K_OTHER;
        i.imm = (uint64_t)sext((w >> 15) & 0x7f, 7) * 8;
    } else if ((w & 0xffc00000) == 0xa8c00000 && i.rn == 31) i.k = (i.rd == 29 && ((w >> 10) & 31) == 30) ? K_EPI : K_OTHER;
    else if ((w & 0xffc00000) == 0xa9000000 && i.rn == 31) i.k = K_STP_SP;  // stp x, x, [sp, #n]
    else if ((w & 0xffc00000) == 0xa9400000 && i.rn == 31) i.k = K_LDP_SP;
    else if ((w & 0xfc000000) == 0x94000000) i.k = K_BL, i.imm = pc + (uint64_t)(sext(w & 0x3ffffff, 26) * 4);
    else if ((w & 0xfc000000) == 0x14000000) i.k = K_B, i.imm = pc + (uint64_t)(sext(w & 0x3ffffff, 26) * 4);
    else if ((w & 0xff000010) == 0x54000000) i.k = K_BCOND, i.imm = pc + (uint64_t)(sext((w >> 5) & 0x7ffff, 19) * 4), i.rd = w & 15;
    else if ((w & 0x7e000000) == 0x34000000) i.k = K_CBZ, i.imm = pc + (uint64_t)(sext((w >> 5) & 0x7ffff, 19) * 4);
    else if ((w & 0x7e000000) == 0x36000000) i.k = K_TBZ, i.imm = pc + (uint64_t)(sext((w >> 5) & 0x3fff, 14) * 4);
    else if ((w & 0x9f000000) == 0x90000000)
        i.k = K_ADRP, i.imm = (pc & ~0xfffull) + (uint64_t)(sext(((w >> 29) & 3) | (((w >> 5) & 0x7ffff) << 2), 21) << 12);
    else if ((w & 0xffc00000) == 0xf9400000) i.k = K_LDRU, i.imm = ((w >> 10) & 0xfff) * 8;
    else if ((w & 0xff800000) == 0x91000000) i.k = K_ADDI, i.imm = (uint64_t)((w >> 10) & 0xfff) << ((w >> 22) & 1 ? 12 : 0);
    else if ((w & 0xff800000) == 0xd1000000) i.k = K_SUBI, i.imm = (uint64_t)((w >> 10) & 0xfff) << ((w >> 22) & 1 ? 12 : 0);
    else if ((w & 0xff800000) == 0x92000000 && bitmask_imm(w, &m)) i.k = K_ANDI, i.imm = m;
    else if ((w & 0xff800000) == 0xd2000000 && bitmask_imm(w, &m)) i.k = K_EORI, i.imm = m;
    else if ((w & 0xff800000) == 0xf2000000 && i.rd == 31 && bitmask_imm(w, &m)) i.k = K_TSTI, i.imm = m;
    else if ((w & 0xff800000) == 0xd2800000) i.k = K_MOVZ, i.imm = (uint64_t)((w >> 5) & 0xffff) << (16 * ((w >> 21) & 3));
    else if ((w & 0xff800000) == 0xf2800000) i.k = K_MOVK, i.imm = (((w >> 21) & 3) << 16) | ((w >> 5) & 0xffff);  // (hw << 16 | imm16)
    else if ((w & 0xff800000) == 0x52800000) i.k = K_MOVZW, i.imm = (uint64_t)((w >> 5) & 0xffff) << (16 * ((w >> 21) & 1));
    else if ((w & 0x7fe0ffe0) == 0x2a0003e0) i.k = K_MOVR;  // mov Rd, Rm (orr, either width)
    else if ((w & 0xffe0fc1f) == 0xeb00001f) i.k = K_CMPR;
    else if ((w & 0xffe0fc00) == 0x8a000000) i.k = K_ANDR;
    else if ((w & 0xffe0fc00) == 0x8b000000) i.k = K_ADDR;
    else if ((w & 0xfffffc00) == 0xc8dffc00) i.k = K_LDAR;
    else if ((w & 0xfffffc00) == 0xc85ffc00) i.k = K_LDAXR;
    else if ((w & 0xffe0fc00) == 0xc800fc00) i.k = K_STLXR;
    else if ((w & 0xfffffc00) == 0xc89ffc00) i.k = K_STLR;
    return i;
}

// The routine's operations in order (a subsequence of its instructions; values the guest's own constants).
typedef struct { int k; uint64_t imm; } Step;
static const Step rw_steps[] = {
    {K_PRO, 0}, {K_ADDI, 0x10},                                   // the lock word pointer
    {K_MOVZ, 0x0400000000000000ull}, {K_LDAR, 0},                 // write held by someone?
    {K_ANDI, 0x7ffffffff000000ull}, {K_ANDI, 0xfc000000ffffffffull}, {K_CMPR, 0},
    {K_LDAXR, 0}, {K_ADDI, RW_WAITER}, {K_STLXR, 0},              // one waiting writer more
    {K_TSTI, RW_REFS},                                            // still referenced?
    {K_MOVZ, 0xff0000}, {K_MOVK, 0x2ffff}, {K_MOVK, 0x3fcff},     // RW_FREE
    {K_LDAXR, 0}, {K_SUBI, RW_WAITER}, {K_STLXR, 0},              // back out: not locked
    {K_CLREX, 0}, {K_BL, 0}, {K_TSTI, RW_REFS},                   // yield, still referenced?
    {K_ANDR, 0}, {K_ADDI, 0xff0000}, {K_EORI, RW_PHASE},          // free -> held, one waiter less
    {K_LDAXR, 0}, {K_CMPR, 0}, {K_STLXR, 0},                      // compare and swap
    {K_STLR, 0},                                                  // the owner
    {K_LDAXR, 0}, {K_EORI, RW_PHASE}, {K_STLXR, 0},
    {K_LDAXR, 0}, {K_SUBI, RW_WAITER}, {K_STLXR, 0},              // back out (yield path)
    {K_MOVZW, RW_LEVEL}, {K_LDAXR, 0}, {K_ADDR, 0}, {K_STLXR, 0}, // recursion: one level more
    {K_MOVZW, 1}, {K_EPI, 0}, {K_RET, 0},
};
enum { DEF_NONE, DEF_ARG0, DEF_WORD, DEF_OBJ, DEF_OWNERP, DEF_ME, DEF_PAGE, DEF_OWNERV };

typedef struct { int variant; uint64_t yield, curthread, global; } RwMatch;  // variant 1 thread owner, 2 global owner
// Is the function at f (n words, ending at its first ret) the routine? Tracks register contents linearly: the
// routine has no loop that redefines the registers it addresses through.
static bool rw_match(const uint32_t *f, uint64_t pc0, int n, RwMatch *out) {
    int def[32];
    uint64_t page[32] = {0};
    for (int r = 0; r < 32; r++) def[r] = DEF_NONE;
    def[0] = DEF_ARG0;
    int step = 0, nbl_yield = 0, nme = 0, nglob = 0, wreg = -1;
    uint64_t yield = 0, cur = 0, glob = 0;
    const int nsteps = (int)(sizeof rw_steps / sizeof rw_steps[0]);
    for (int k = 0; k < n; k++) {
        uint64_t pc = pc0 + 4ull * k;
        Insn i = dec(f[k], pc);
        switch (i.k) {  // what the routine may contain at all, and its register facts
        case K_OTHER: return false;
        case K_PRO: if (k || i.imm != (uint64_t)-48) return false; break;
        case K_STP_SP: case K_LDP_SP: case K_EPI: case K_NOP: case K_CLREX: case K_RET: break;
        case K_B: case K_BCOND: case K_CBZ: case K_TBZ:  // (branches stay inside the function)
            if (i.imm < pc0 || i.imm >= pc0 + 4ull * n) return false;
            break;
        case K_MOVR:
            if (i.rd == 31) return false;
            def[i.rd] = (i.rm == 31) ? DEF_NONE : (def[i.rm] == DEF_ARG0 ? DEF_OBJ : DEF_NONE);
            break;
        case K_ADDI:
            if (i.rn == 31 && i.rd == 29 && !i.imm) break;  // (mov x29, sp)
            if (i.rd == 31 || i.rn == 31) return false;
            if (i.imm == 0x10 && def[i.rn] == DEF_ARG0) def[i.rd] = DEF_WORD, wreg = i.rd;
            else if (i.imm == 0x18 && (def[i.rn] == DEF_OBJ || def[i.rn] == DEF_ARG0)) def[i.rd] = DEF_OWNERP;
            else def[i.rd] = DEF_NONE;
            break;
        case K_BL:
            if (step < nsteps && rw_steps[step].k == K_BL) {  // the yield
                if (yield && yield != i.imm) return false;
                yield = i.imm, nbl_yield++;
                for (int r = 0; r <= 18; r++) def[r] = DEF_NONE;
                def[30] = DEF_NONE;
            } else {  // the owner fetch (thread owner form)
                if (cur && cur != i.imm) return false;
                cur = i.imm, nme++;
                for (int r = 0; r <= 18; r++) def[r] = DEF_NONE;
                def[0] = DEF_ME;
            }
            break;
        case K_ADRP: def[i.rd] = DEF_PAGE, page[i.rd] = i.imm; break;
        case K_LDRU:  // (only the global owner: [page + off])
            if (def[i.rn] != DEF_PAGE) return false;
            if (glob && glob != page[i.rn] + i.imm) return false;
            glob = page[i.rn] + i.imm, nglob++;
            def[i.rd] = DEF_ME;
            break;
        case K_LDAR:
            if (def[i.rn] == DEF_OWNERP) def[i.rd] = DEF_OWNERV;
            else if (def[i.rn] == DEF_WORD) def[i.rd] = DEF_NONE;
            else return false;
            break;
        case K_LDAXR: if (def[i.rn] != DEF_WORD) return false; def[i.rd] = DEF_NONE; break;
        case K_STLXR: if (def[i.rn] != DEF_WORD) return false; def[i.rm] = DEF_NONE; break;  // (rm = the status register)
        case K_STLR: if (def[i.rn] != DEF_OWNERP || def[i.rd] != DEF_ME) return false; break;
        case K_CMPR: case K_TSTI: break;  // (flags only)
        default:  // (arithmetic into a scratch register: never sp / xzr)
            if (i.rd == 31) return false;
            def[i.rd] = DEF_NONE;
            break;
        }
        if (step < nsteps && rw_steps[step].k == i.k && (!rw_steps[step].imm || rw_steps[step].imm == i.imm)) step++;
    }
    if (step != nsteps || nbl_yield != 1 || wreg < 0) return false;
    if (nme == 2 && nglob == 0) *out = (RwMatch){1, yield, cur, 0};
    else if (nme == 0 && nglob == 2) *out = (RwMatch){2, yield, 0, glob};
    else return false;
    return true;
}


void ombres_rwlock_scan(void) {
    static bool done;  // (a reboot loads the same main at the same base: the overrides stay)
    if (done) return;
    done = true;
    const char *e = ct_env("RWLOCK_GIVEUP");
    if (e && *e == '0') { LOG("[rwlock] rwlock_giveup = 0: the game's write-if-alive lock routines are left alone\n"); return; }
    Module *m = loader_module("main");
    if (!m) { LOG("[rwlock] no main module: no scan\n"); return; }
    const uint64_t t0 = m->base + m->text_off, nw = m->text_size / 4;
    const uint32_t *t = (const uint32_t *)(uintptr_t)t0;
    uint64_t found[3] = {0}, yield = 0, cur = 0, glob = 0, firsts[3] = {0}, refused = 0;
    for (uint64_t k = 0; k + 8 < nw; k++) {
        // anchor: ldaxr; add #0x10000; stlxr; cbnz; tst #refs (one waiting writer more, then the references test)
        if ((t[k] & 0xfffffc00) != 0xc85ffc00 || (t[k + 1] & 0xfffffc00) != 0x91404000 || (t[k + 2] & 0xffe0fc00) != 0xc800fc00 ||
            (t[k + 3] & 0xff000000) != 0x35000000 || (t[k + 4] & 0xfffffc1f) != 0xf2602c1f)
            continue;
        uint64_t s = k, end;  // (the function's first instruction: its frame push, at most 40 before the anchor)
        while (s > 0 && k - s < 40 && dec(t[s], 0).k != K_PRO) s--;
        if (dec(t[s], 0).k != K_PRO) { refused++; continue; }
        for (end = k; end < nw && end - k < 200 && t[end] != 0xd65f03c0; end++) {}
        if (end >= nw || t[end] != 0xd65f03c0) { refused++; continue; }
        RwMatch r;
        if (!rw_match(t + s, t0 + 4 * s, (int)(end - s + 1), &r)) { refused++; continue; }
        if ((yield && r.yield != yield) || (r.curthread && cur && r.curthread != cur) || (r.global && glob && r.global != glob)) {
            refused++;  // (every copy must call the same yield / owner functions)
            continue;
        }
        yield = r.yield;
        if (r.curthread) cur = r.curthread;
        if (r.global) glob = r.global;
        uint64_t fn = t0 + 4 * s;
        if (!firsts[r.variant]) firsts[r.variant] = fn;
        hle_override(fn, r.variant == 1 ? rw_thread_owner : rw_global_owner,
                     r.variant == 1 ? "rwlock write-if-alive (bounded wait)" : "rwlock write-if-alive, global owner (bounded wait)");
        found[r.variant]++;
        k = end;
    }
    rw_yield_fn = yield, rw_curthread_fn = cur, rw_owner_global = glob;
    uint64_t off = 0;
    const char *ys = yield ? loader_symbol_at(yield, &off) : NULL;
    LOG("[rwlock] scan of main: %llu write-if-alive copies with the thread as owner (first %llx), %llu with a global "
        "owner %llx (first %llx), %llu anchors refused; yield %llx (%s), owner fetch %llx -> bounded wait\n",
        (unsigned long long)found[1], (unsigned long long)firsts[1], (unsigned long long)found[2], (unsigned long long)glob,
        (unsigned long long)firsts[2], (unsigned long long)refused, (unsigned long long)yield, ys ? ys : "?",
        (unsigned long long)cur);
}
