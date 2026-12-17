// nxglue_rt_hooks.h: the game hooks a port file installs, and the helpers its hooks use (core/rt binder; shapes
// game-hooks + game-hooks-2, port rebuild 12-07). Header only, compiled in the port's link like the other binders,
// outside every archive and outside the ABI (layer rt-binders). Include it after the compat rt.h (A64: dispatch_lookup,
// hle_override, guest_call; A32, with GUESTLIFTER_A32: dispatch32_lookup, guest_call32 from guest-lifter's hle32.h)
// and core/rt's loader (nxrt_module, nxrt_symbol, nxrt_build, nxrt_g2h). A64 and A32 guests use the same names:
//   - nxrt_hook_sites: a table of hook rows (by guest symbol or module offset, first words checked, gated by the build
//     tag), all-or-none, one log line per table. A row sets fn (a HostFn) OR hook + ctx (hook(c, orig, ctx) through
//     one of the library's 64 trampolines: one body for many rows).
//   - NXRT_HOOK_KEEP(sym): a kept body (a game function other game code calls DIRECTLY); a row naming it is installed
//     into its slot instead of the dispatch table.
//   - nxrt_guest_call: call guest code from a hook with the caller-visible registers kept.
//   - nxrt_guest_peek: a guest read that cannot fault (no signal games; one system call, no allocation).
//   - nxrt_guest_adrp_ref: the address an `adrp xR; add xR, xR, #imm` pair in a game function forms (A64).
// A port file holds its rows and hooks, nothing else:
//   static GuestFn g_step;
//   static void my_step(Cpu *c) { ... g_step(c); ... }
//   static void my_draw(Cpu *c, GuestFn orig, void *ctx) { int which = (int)(intptr_t)ctx; ... orig(c); ... }
//   static const NxrtHookSite k_sites[] = {
//       {.build_tag = GAME_V120, .offset = 0x418920, .expect = {0xf81e0ff3u, 0xa9017bfdu}, .nexpect = 2,
//        .fn = my_step, .orig = &g_step, .name = "world step"},
//       {.build_tag = GAME_V120, .offset = 0x51c000, .hook = my_draw, .ctx = (void *)0, .name = "drawer 0"},
//       {.build_tag = GAME_V120, .offset = 0x51c400, .hook = my_draw, .ctx = (void *)1, .name = "drawer 1"},
//   };
//   nxrt_hook_sites(k_sites, sizeof k_sites / sizeof k_sites[0], "catchup");   // (on_boot, kernel ready)
// A port's own HLE_FUNC still wins over a row (hle_override keeps the first registration of an address).
// A32: guest-lifter's a32 dispatch has no address override yet, so nxrt_hook_sites on an A32 port checks the rows
// and logs "off (A32: no address override)" (returns 0); nxrt_guest_call and nxrt_guest_peek work on both;
// nxrt_guest_adrp_ref returns 0.
//   - nxrt_catchup_install (shape catchup): the catch-up clock driver on the game's fixed logic tick (one row per
//     build); the port gives the rows and, where needed, active() / before_extra() / game_clock().
// The catch-up driver reads gfx-host (gfxhost_entry.h, gfxhost_catchup.h), input-host (inputhost.h), the port entry
// (nxglue_port.h) and sys-host's clock (syshost_plat.h): the include paths every port on the port entry has.
//
// Kept bodies (game-hooks-2 b). glgen --hle-keep (guest-lifter CONTRACTS r9) turns each name of the port's HLE list
// into hle_<sym>__lifted (the game's body) and routes every call of the function, direct bl and dispatch table alike,
// to hle_<sym>(Cpu *). The port defines hle_<sym> with one line in its game code library unit (tools/gamelib_entry.c,
// after gamelib.h), beside the name's line in the HLE list:
//   #include "gamelib.h"
//   #include "nxglue_rt_hooks.h"
//   NXRT_HOOK_KEEP(_ZN24CGameArchitectureSupport6UpdateEv)
// hle_<sym> runs the slot's hook, or the lifted body while the slot is empty. The library registers the slot by name
// when the game code library loads (a constructor: before on_boot); the app keeps the registry (link the app with
// -rdynamic, which the ports do already; without it the library logs one line per kept body and the game's body runs).
// Any NxrtHookSite row whose site is that function (by .symbol, or by .offset at the same address) is then installed
// into the slot (fn or hook; orig = hle_<sym>__lifted); nothing else changes in the row.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef GAMELIB_ABI
// ---- the game code library unit (gamelib.h included first): the kept-body slots only
#ifdef GUESTLIFTER_A32
typedef Cpu32 NxrtHookCpu;
typedef GuestFn32 NxrtHookHostFn;
typedef GuestFn32 NxrtHookGuestFn;
#else
typedef Cpu NxrtHookCpu;
typedef GuestFn NxrtHookHostFn;
typedef GuestFn NxrtHookGuestFn;
#endif
#else
#include "rt.h"
#include "nxglue_rt.h"
#include "gfxhost_entry.h"
#include "gfxhost_catchup.h"
#include "inputhost.h"
#include "nxglue_port.h"
#include "nxglue_wide.h"
#include "syshost_plat.h"
#include "gfxhost_drs.h"
#include "nxglue_hookrows.h"
#ifdef GUESTLIFTER_A32
#include "hle32.h"
#endif

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#else
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>
// (glibc and musl define it; declared here so the header does not need _GNU_SOURCE before the first include)
extern ssize_t process_vm_readv(pid_t pid, const struct iovec *local, unsigned long liovcnt, const struct iovec *remote,
                                unsigned long riovcnt, unsigned long flags);
#endif

// The register file a hook runs on and the function types of a row (A64: Cpu, HostFn, GuestFn; A32: Cpu32, HostFn32,
// GuestFn32).
#ifdef GUESTLIFTER_A32
typedef Cpu32 NxrtHookCpu;
typedef HostFn32 NxrtHookHostFn;
typedef GuestFn32 NxrtHookGuestFn;
#else
typedef Cpu NxrtHookCpu;
typedef HostFn NxrtHookHostFn;
typedef GuestFn NxrtHookGuestFn;
#endif
#endif   // GAMELIB_ABI

// ---- kept bodies: the slot of one kept game function (NXRT_HOOK_KEEP), and the app's registry of them
typedef struct NxrtHookKeep {
    const char *symbol;              // the guest symbol (its line in the HLE list)
    NxrtHookGuestFn lifted;          // hle_<symbol>__lifted: the game's body
    NxrtHookHostFn fn;               // the installed hook (nxrt_hook_sites), or NULL: the lifted body runs
    struct NxrtHookKeep *next;
} NxrtHookKeep;
// One registry per process, in the app (a weak definition merged over every unit that includes this header, exported
// by -rdynamic); the game code library refers to it weakly and finds the app's at load time.
#ifdef GAMELIB_ABI
extern NxrtHookKeep *nxrt_hook__keeps __attribute__((weak, visibility("default")));
#elif defined(_WIN32)
__declspec(selectany) NxrtHookKeep *nxrt_hook__keeps = NULL;
#else
__attribute__((weak, visibility("default"))) NxrtHookKeep *nxrt_hook__keeps = NULL;
#endif
static inline void nxrt_hook__keep_add(NxrtHookKeep *k) {
    NxrtHookKeep **head = &nxrt_hook__keeps;
    if (!head) {   // (the app does not export the registry: no row can reach this body)
        fprintf(stderr, "[hook] kept body %s: the app exports no hook registry (link it with -rdynamic); the game's body runs\n",
                k->symbol);
        return;
    }
    k->next = *head;
    *head = k;
}
// One line per kept function in the game code library unit. Defines hle_<sym> (the slot dispatch: the hook, or
// hle_<sym>__lifted while the slot is empty) and registers the slot by name when the library loads.
#define NXRT_HOOK_KEEP(sym)                                                                                    \
    void hle_##sym##__lifted(NxrtHookCpu *c);                                                                  \
    void hle_##sym(NxrtHookCpu *c);                                                                            \
    static NxrtHookKeep nxrt_hook__keep_##sym = {#sym, hle_##sym##__lifted, NULL, NULL};                       \
    void hle_##sym(NxrtHookCpu *c) {                                                                           \
        NxrtHookHostFn f_ = __atomic_load_n(&nxrt_hook__keep_##sym.fn, __ATOMIC_ACQUIRE);                      \
        if (f_) f_(c);                                                                                         \
        else hle_##sym##__lifted(c);                                                                           \
    }                                                                                                          \
    __attribute__((constructor)) static void nxrt_hook__keep_add_##sym(void) { nxrt_hook__keep_add(&nxrt_hook__keep_##sym); }

#ifndef GAMELIB_ABI
// ---- the app side: hook rows, the trampoline pool, the guest helpers
// A row's hook with context: one body for many rows. orig is what the row's .orig receives (the game's function).
typedef void (*NxrtHookFn)(NxrtHookCpu *c, NxrtHookGuestFn orig, void *ctx);

#define NXRT_HOOK_OPTIONAL 1u   // a missing / mismatching row is skipped, not the whole table
#define NXRT_HOOK_MAX_EXPECT 4

// One hook site. Rows are append-only (a later shape adds fields at the end; no trailing flexible data).
typedef struct NxrtHookSite {
    uint32_t build_tag;        // the NxrtBuildId.tag this row is for; 0: every build
    uint32_t flags;            // NXRT_HOOK_OPTIONAL: a missing / mismatching row is skipped, not the whole table
    const char *module;        // NULL: "main"
    const char *symbol;        // the site by guest symbol name, or NULL: offset
    uint64_t offset;           // from the module base
    uint32_t expect[NXRT_HOOK_MAX_EXPECT];   // the first instruction words there; nexpect 0: no check
    uint32_t nexpect;
    NxrtHookHostFn fn;         // the port's hook (or NULL with hook set)
    NxrtHookGuestFn *orig;     // out: the original (dispatch_lookup; a kept body: hle_<sym>__lifted), or NULL
    const char *name;          // log name
    // game-hooks-2: hook != NULL: the library installs one of its trampolines for the row, which calls
    // hook(c, orig, ctx); fn must be NULL then (both set: the row fails).
    NxrtHookFn hook;
    void *ctx;
} NxrtHookSite;

// ---- the trampoline pool: 64 per process (the pool and its use count are shared by every unit; each unit's copy of
// a trampoline reads the same pool entry). Exhausted: the table that needed it is off (one line).
#define NXRT_HOOK_POOL 64
typedef struct NxrtHookTramp {
    NxrtHookFn hook;
    NxrtHookGuestFn orig;
    void *ctx;
} NxrtHookTramp;
#if defined(_WIN32)
__declspec(selectany) NxrtHookTramp nxrt_hook__pool[NXRT_HOOK_POOL] = {{0}};
__declspec(selectany) uint32_t nxrt_hook__pool_used = 0;
#else
__attribute__((weak, visibility("hidden"))) NxrtHookTramp nxrt_hook__pool[NXRT_HOOK_POOL];
__attribute__((weak, visibility("hidden"))) uint32_t nxrt_hook__pool_used;
#endif
#define NXRT_HOOK__T(b, d) \
    static inline void nxrt_hook__t##b##d(NxrtHookCpu *c) { const NxrtHookTramp *t = &nxrt_hook__pool[(b) * 8 + (d)]; t->hook(c, t->orig, t->ctx); }
#define NXRT_HOOK__P(b, d) nxrt_hook__t##b##d,
#define NXRT_HOOK__ROW(X, b) X(b, 0) X(b, 1) X(b, 2) X(b, 3) X(b, 4) X(b, 5) X(b, 6) X(b, 7)
#define NXRT_HOOK__ALL(X) \
    NXRT_HOOK__ROW(X, 0) NXRT_HOOK__ROW(X, 1) NXRT_HOOK__ROW(X, 2) NXRT_HOOK__ROW(X, 3) \
    NXRT_HOOK__ROW(X, 4) NXRT_HOOK__ROW(X, 5) NXRT_HOOK__ROW(X, 6) NXRT_HOOK__ROW(X, 7)
NXRT_HOOK__ALL(NXRT_HOOK__T)
static inline NxrtHookHostFn nxrt_hook__tramp(uint32_t i) {
    static const NxrtHookHostFn k[NXRT_HOOK_POOL] = {NXRT_HOOK__ALL(NXRT_HOOK__P)};
    return k[i];
}
// The kept slot of a row's site (NULL: not a kept body): by name, or an offset row at the kept symbol's address.
static inline NxrtHookKeep *nxrt_hook__keep_find(const char *symbol, uint64_t addr) {
    for (NxrtHookKeep *k = nxrt_hook__keeps; k; k = k->next)
        if (symbol ? !strcmp(k->symbol, symbol) : nxrt_symbol(k->symbol) == addr) return k;
    return NULL;
}
// ---- nxrt_guest_peek: safe guest read (unmapped: false, out untouched). Guest address, any layout (nxrt_g2h).
// No allocation, no signal handler; callable every frame. Reads up to 256 bytes through one stack copy (one system
// call); longer reads check every page first (one byte each), then read into out.
static inline bool nxrt_hook__read(void *dst, const void *src, size_t n) {
#if defined(_WIN32)
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), src, dst, (SIZE_T)n, &got) && got == (SIZE_T)n;
#elif defined(__APPLE__)
    mach_vm_size_t got = 0;
    return mach_vm_read_overwrite(mach_task_self(), (mach_vm_address_t)(uintptr_t)src, (mach_vm_size_t)n,
                                  (mach_vm_address_t)(uintptr_t)dst, &got) == KERN_SUCCESS && got == n;
#else
    static pid_t pid;
    if (!pid) pid = getpid();
    struct iovec l = {dst, n}, r = {(void *)(uintptr_t)src, n};
    return process_vm_readv(pid, &l, 1, &r, 1, 0) == (ssize_t)n;
#endif
}
static inline bool nxrt_guest_peek(uint64_t guest_addr, void *out, size_t n) {
    if (!n) return true;
    if (!out || guest_addr + n < guest_addr) return false;
    const uint8_t *src = (const uint8_t *)nxrt_g2h(guest_addr);
    if (n <= 256) {
        uint8_t tmp[256];
        if (!nxrt_hook__read(tmp, src, n)) return false;
        memcpy(out, tmp, n);
        return true;
    }
    uint8_t b;
    for (uint64_t a = guest_addr; a < guest_addr + n; a = (a | 0xfffull) + 1)   // (4 KB steps: every host page size)
        if (!nxrt_hook__read(&b, nxrt_g2h(a), 1)) return false;
    if (!nxrt_hook__read(&b, src + n - 1, 1)) return false;
    return nxrt_hook__read(out, src, n);
}

// ---- nxrt_guest_call: call guest code from a hook. Saves and restores the caller-visible registers (A64 x0-x18 + lr;
// A32 r0-r3, r12, sp, lr), returns x0 / r0. nargs <= 8: A64 in x0-x7; A32 per AAPCS32 in r0-r3, args 5..8 as words on
// the guest stack below the caller's sp (8-byte aligned), sp restored after.
#ifdef GUESTLIFTER_A32
static inline uint64_t nxrt_guest_call(NxrtHookCpu *c, uint64_t fn, uint32_t nargs, const uint64_t *args) {
    if (nargs > 8) FATAL("nxrt_guest_call: %u arguments (at most 8)\n", nargs);
    uint32_t r0_3[4], r12 = c->r[12], sp = c->r[13], lr = c->r[14];
    memcpy(r0_3, c->r, sizeof r0_3);
    if (nargs > 4) {
        uint32_t nsp = (sp - 4u * (nargs - 4)) & ~7u;
        for (uint32_t k = 4; k < nargs; k++) {
            uint32_t w = (uint32_t)args[k];
            memcpy(nxrt_g2h(nsp + 4u * (k - 4)), &w, 4);
        }
        c->r[13] = nsp;
    }
    for (uint32_t i = 0; i < nargs && i < 4; i++) c->r[i] = (uint32_t)args[i];
    guest_call32(c, (uint32_t)fn);
    uint64_t r = c->r[0];
    memcpy(c->r, r0_3, sizeof r0_3);
    c->r[12] = r12, c->r[13] = sp, c->r[14] = lr;
    return r;
}
#else
static inline uint64_t nxrt_guest_call(NxrtHookCpu *c, uint64_t fn, uint32_t nargs, const uint64_t *args) {
    if (nargs > 8) FATAL("nxrt_guest_call: %u arguments (at most 8)\n", nargs);
    uint64_t save[19], lr = c->x[30];
    memcpy(save, c->x, sizeof save);
    for (uint32_t i = 0; i < nargs; i++) c->x[i] = args[i];
    guest_call(c, fn);
    uint64_t r = c->x[0];
    memcpy(c->x, save, sizeof save);
    c->x[30] = lr;
    return r;
}
#endif

// ---- nxrt_hook_sites
// One row's site (the only place a row is resolved): 1 = applies and resolved (*addr, *orig, *keep: its kept slot or
// NULL), 0 = a row for another build (ignored), -1 = failed (why).
static inline int nxrt_hook__site(const NxrtHookSite *s, const NxrtBuildId *build, uint64_t *addr,
                                  NxrtHookGuestFn *orig, NxrtHookKeep **keep, char *why, size_t why_size) {
    if (s->build_tag && (!build || build->tag != s->build_tag)) return 0;
    const char *mname = s->module ? s->module : "main";
    const NxrtModule *m = nxrt_module(mname);
    if (!m) { snprintf(why, why_size, "no module %s", mname); return -1; }
    uint64_t a;
    if (s->symbol) {
        a = nxrt_symbol(s->symbol);
        if (!a) { snprintf(why, why_size, "no symbol %s", s->symbol); return -1; }
        if (a < m->base || a - m->base >= m->bytes) { snprintf(why, why_size, "%s is not in %s", s->symbol, mname); return -1; }
    } else {
        if (s->offset >= m->bytes) { snprintf(why, why_size, "%s+0x%llx is past the module", mname, (unsigned long long)s->offset); return -1; }
        a = m->base + s->offset;
    }
    uint32_t n = s->nexpect < NXRT_HOOK_MAX_EXPECT ? s->nexpect : NXRT_HOOK_MAX_EXPECT, w[NXRT_HOOK_MAX_EXPECT];
    if (n && !nxrt_guest_peek(a, w, 4u * n)) { snprintf(why, why_size, "%s+0x%llx unreadable", mname, (unsigned long long)(a - m->base)); return -1; }
    for (uint32_t i = 0; i < n; i++)
        if (w[i] != s->expect[i]) {
            snprintf(why, why_size, "word %u at %s+0x%llx is %08x, expected %08x", i, mname,
                     (unsigned long long)(a - m->base), w[i], s->expect[i]);
            return -1;
        }
#ifdef GUESTLIFTER_A32
    NxrtHookGuestFn o = dispatch32_lookup((uint32_t)a);
#else
    NxrtHookGuestFn o = dispatch_lookup(a);
#endif
    if (!o) { snprintf(why, why_size, "no game function at %s+0x%llx", mname, (unsigned long long)(a - m->base)); return -1; }
    if (s->fn && s->hook) { snprintf(why, why_size, "fn and hook both set"); return -1; }
    if (!s->fn && !s->hook) { snprintf(why, why_size, "no hook function"); return -1; }
    NxrtHookKeep *k = nxrt_hook__keep_find(s->symbol, a);
    if (k) o = k->lifted;   // (the dispatch entry of a kept function calls its slot: the original is the body itself)
    *addr = a, *orig = o, *keep = k;
    return 1;
}

// All-or-none per table: rows for other builds are ignored; any required row that fails (no symbol, word mismatch,
// fn and hook both set) installs nothing, and so does a table whose hook rows need more trampolines than the pool has
// left. One line: "[hook] <group>: n sites" (", k kept" when rows went into kept slots) or "[hook] <group>: off
// (<row name>: <why>)". Returns sites installed. Call it once per table, before guest code runs (the port's on_boot at
// kernel ready).
static inline uint32_t nxrt_hook_sites(const NxrtHookSite *sites, uint32_t n, const char *group) {
    const NxrtBuildId *build = nxrt_build();
    char why[160], first_skip[200] = "";
    uint32_t applies = 0, nskip = 0, ntramp = 0;
    for (uint32_t i = 0; i < n; i++) {   // pass 1: every applying row resolves, or the table is off
        uint64_t a;
        NxrtHookGuestFn o;
        NxrtHookKeep *k;
        int r = nxrt_hook__site(&sites[i], build, &a, &o, &k, why, sizeof why);
        if (r == 0) continue;
        if (r < 0 && (sites[i].flags & NXRT_HOOK_OPTIONAL)) {
            if (!nskip++) snprintf(first_skip, sizeof first_skip, "%s: %s", sites[i].name ? sites[i].name : "?", why);
            continue;
        }
        if (r < 0) {
            LOG("[hook] %s: off (%s: %s)\n", group, sites[i].name ? sites[i].name : "?", why);
            return 0;
        }
        applies++;
        ntramp += sites[i].hook != NULL;
    }
    if (!applies) {
        LOG("[hook] %s: off (no row for this build%s)\n", group, nskip ? ", optional rows failed" : "");
        return 0;
    }
#ifdef GUESTLIFTER_A32
    (void)ntramp;
    LOG("[hook] %s: off (A32: no address override in guest-lifter a32; %u sites checked)\n", group, applies);
    return 0;
#else
    if (ntramp > NXRT_HOOK_POOL - nxrt_hook__pool_used) {
        LOG("[hook] %s: off (trampoline pool: %u hook rows, %u of %u left)\n", group, ntramp,
            NXRT_HOOK_POOL - nxrt_hook__pool_used, NXRT_HOOK_POOL);
        return 0;
    }
    uint32_t installed = 0, kept = 0;
    for (uint32_t i = 0; i < n; i++) {   // pass 2: install (the same resolution)
        const NxrtHookSite *s = &sites[i];
        uint64_t a;
        NxrtHookGuestFn o;
        NxrtHookKeep *k;
        if (nxrt_hook__site(s, build, &a, &o, &k, why, sizeof why) != 1) continue;
        NxrtHookHostFn f = s->fn;
        if (s->hook) {
            uint32_t t = nxrt_hook__pool_used++;
            nxrt_hook__pool[t] = (NxrtHookTramp){s->hook, o, s->ctx};
            f = nxrt_hook__tramp(t);
        }
        if (s->orig) *s->orig = o;
        if (!k) hle_override(a, f, s->name ? s->name : group);
        else if (k->fn) LOG("[hook] %s: %s: kept body %s already hooked (the first hook stays)\n", group, s->name ? s->name : "?", k->symbol);
        else __atomic_store_n(&k->fn, f, __ATOMIC_RELEASE), kept++;
        installed += !k || k->fn == f;
    }
    char extra[24] = "";
    if (kept) snprintf(extra, sizeof extra, ", %u kept", kept);
    if (nskip) LOG("[hook] %s: %u sites%s (%u optional skipped; %s)\n", group, installed, extra, nskip, first_skip);
    else LOG("[hook] %s: %u sites%s\n", group, installed, extra);
    return installed;
#endif
}

// ---- nxrt_guest_adrp_ref (A64): the address formed by the nth (0..) `adrp xR; add xR, xR, #imm` pair (two adjacent
// instructions, R = reg, add unshifted) in the first max_insns instructions of the function at fn; 0: not found, or
// the code is unreadable before it. For the objects a game function refers to (nerves, name strings). Reads through
// nxrt_guest_peek (never faults). A32: 0.
static inline uint64_t nxrt_guest_adrp_ref(uint64_t fn, uint32_t reg, uint32_t nth, uint32_t max_insns) {
#ifdef GUESTLIFTER_A32
    (void)fn, (void)reg, (void)nth, (void)max_insns;
    return 0;
#else
    if (!fn || reg > 30 || max_insns < 2) return 0;
    const uint32_t adrp = 0x90000000u | reg, add = 0x91000000u | reg << 5 | reg;
    uint32_t w[65];
    for (uint32_t base = 0; base + 1 < max_insns; base += 64) {   // 64 pairs per read; the next chunk's first word overlaps
        uint32_t cnt = max_insns - base < 65 ? max_insns - base : 65;
        if (!nxrt_guest_peek(fn + 4ull * base, w, 4u * cnt)) {   // (the end of the code mapping: what is readable)
            uint32_t ok = 0;
            while (ok < cnt && nxrt_guest_peek(fn + 4ull * (base + ok), &w[ok], 4)) ok++;
            cnt = ok;
        }
        for (uint32_t i = 0; i + 1 < cnt && i < 64; i++) {
            if ((w[i] & 0x9f00001fu) != adrp || (w[i + 1] & 0xffc003ffu) != add) continue;
            if (nth--) continue;
            uint64_t pc = fn + 4ull * (base + i);
            int64_t hi = (int64_t)((((w[i] >> 5) & 0x7ffffu) << 2) | ((w[i] >> 29) & 3u));   // immhi:immlo, 21 bits signed
            if (hi & 0x100000) hi -= 0x200000;
            return (pc & ~0xfffull) + (uint64_t)(hi * 4096) + ((w[i + 1] >> 10) & 0xfffu);
        }
        if (cnt < 65 && base + cnt < max_insns) return 0;   // unreadable past this point
    }
    return 0;
#endif
}
// ---- nxrt_catchup_install: the catch-up clock driver (shape catchup, port rebuild 12-07). A game that runs one fixed
// logic tick per loop plays in slow motion below its native rate; the driver runs the tick gfxhost_catchup_steps()
// times per loop (gfx-host gfxhost_catchup.h: whole ticks owed since the last loop, 1..max, debt clamped, reset after
// a 100 ms gap) while the loop still draws once. Tick period = gfxhost_game_present_interval x 1/60 s.
//   - Off conditions, read inside gfx-host (gfxhost_catchup_allowed): render skip, frame skip, bench uncap: one tick per
//     loop while one is in effect. Its first call adds GFXHOST_FR_CATCHUP to the port's frame-rate declaration.
//   - Inactive (one tick, the debt forgotten) while active(c) says so; active NULL: while the host menu or a port UI
//     masks the pad (inputhost_pad_masked). With active set it is asked again before each extra tick (with the tick's
//     arguments in the registers): false ends the loop's extra ticks (counted as "cut": the tick ended the scene).
//   - Knob <P>_CATCHUP (nxglue_port_env "CATCHUP", the settings layer over the environment): off (or 0): no hook, the
//     game's own one tick per loop | on (default): max_steps | <n>: at most n ticks per loop (1: the hook and the
//     [catchup] line, never an extra tick: the slow-motion baseline; at most NXRT_CATCHUP_KNOB_MAX).
//   - One "[catchup]" line per 5 s: loops and ticks per second, extra, cut, active share, max, refused.
// The tick rows: fn and orig are the driver's (left NULL in the port's rows); exactly one row may apply to a build. The
// original tick runs with its argument registers (A64 x0-x7, A32 r0-r3) and lr restored before each run.
// game_clock (REQ catchup-game-clock): for a game that pays its own time debt (it has an accumulator). Then the
// driver never repeats the tick: at each tick it calls game_clock(c, max_steps, orig), max_steps = the ticks the game
// may run this loop (1 while catch-up is inactive or refused; else the knob / max_steps value); the port sets the
// game's own limit from it and calls orig once, and returns the ticks the game ran (for the [catchup] line).
// before_extra is not used in that mode. Install from hooks.on_boot (NXRT_BOOT_KERNEL_READY), each boot: the clock
// and the line start over; the hook goes in once. Returns true with the hook in.
typedef struct NxrtCatchup {
    const NxrtHookSite *tick; uint32_t ntick;   // the game's fixed logic tick (one row per build); fn / orig are the library's
    uint32_t max_steps;                         // 0: GFXHOST_CATCHUP_MAX_STEPS
    bool (*active)(NxrtHookCpu *c);             // NULL: active whenever the host menu does not mask the pad
    void (*before_extra)(NxrtHookCpu *c, uint32_t k);   // optional, before extra tick k (1..): replay what the game captured once per loop
    // pass 2 (REQ catchup-game-clock), optional: the game pays its own time debt (see above)
    uint32_t (*game_clock)(NxrtHookCpu *c, uint32_t max_steps, NxrtHookGuestFn orig);
} NxrtCatchup;

#define NXRT_CATCHUP_MAX_ROWS 16            // tick rows per table
#define NXRT_CATCHUP_KNOB_MAX 8u            // <P>_CATCHUP=<n> is clamped to this
#define NXRT_CATCHUP_TICK_NS 16666667ull    // one Switch vsync (60 Hz): the tick at present interval 1
#define NXRT_CATCHUP_LINE_NS 5000000000ull  // the [catchup] line's window

#ifdef GUESTLIFTER_A32
typedef uint32_t NxrtCatchupReg;
#define NXRT_CATCHUP__ARGS(c) ((c)->r)      // r0-r3
#define NXRT_CATCHUP__LR(c) ((c)->r[14])
#else
typedef uint64_t NxrtCatchupReg;
#define NXRT_CATCHUP__ARGS(c) ((c)->x)      // x0-x7
#define NXRT_CATCHUP__LR(c) ((c)->x[30])
#endif
#define NXRT_CATCHUP__NARGS (sizeof(NxrtCatchupReg) == 4 ? 4u : 8u)

typedef struct NxrtCatchupState {
    NxrtCatchup cfg;
    NxrtHookSite rows[NXRT_CATCHUP_MAX_ROWS];
    NxrtHookGuestFn orig;                   // the game's tick (set by nxrt_hook_sites)
    GfxhostCatchup clock;
    uint32_t max;                           // the per-loop limit in effect (1: never an extra tick)
    struct { uint64_t t0, last, loops, ticks, extra, cut, active_ns, refused; } win;
    uint64_t total;                         // ticks run since the boot
} NxrtCatchupState;
static inline NxrtCatchupState *nxrt_catchup__st(void) { static NxrtCatchupState s; return &s; }

// <P>_CATCHUP: off | on | <max steps>; returns 0 (off) or the limit
static inline uint32_t nxrt_catchup__knob(uint32_t dflt) {
    const char *e = nxglue_port_env("CATCHUP");
    if (!e || !*e || !strcmp(e, "on")) return dflt;
    if (!strcmp(e, "off")) return 0;
    char *end = NULL;
    long v = strtol(e, &end, 10);
    if (!end || *end || v < 0) { LOG("[catchup] CATCHUP knob \"%s\" is not off | on | <max steps>: on\n", e); return dflt; }
    return v > (long)NXRT_CATCHUP_KNOB_MAX ? NXRT_CATCHUP_KNOB_MAX : (uint32_t)v;
}

static inline void nxrt_catchup__line(NxrtCatchupState *s, uint64_t now, uint32_t n, bool active, bool refused) {
    if (!s->win.t0) s->win.t0 = s->win.last = now;
    s->win.loops++, s->win.ticks += n, s->win.extra += n > 1 ? n - 1 : 0, s->win.refused += refused;
    if (active) s->win.active_ns += now - s->win.last;
    s->win.last = now, s->total += n;
    uint64_t dt = now - s->win.t0;
    if (dt < NXRT_CATCHUP_LINE_NS) return;
    double sec = (double)dt / 1e9;
    LOG("[catchup] %.2f s: %llu loops (%.1f/s), %llu ticks (%.1f/s), %llu extra, %llu cut, active %.0f%%, max %u%s%s, "
        "total %llu ticks\n", sec, (unsigned long long)s->win.loops, (double)s->win.loops / sec,
        (unsigned long long)s->win.ticks, (double)s->win.ticks / sec, (unsigned long long)s->win.extra,
        (unsigned long long)s->win.cut, 100.0 * (double)s->win.active_ns / (double)dt, s->max,
        s->cfg.game_clock ? ", game clock" : "", s->win.refused ? ", refused (render skip, frame skip or bench uncap)" : "",
        (unsigned long long)s->total);
    memset(&s->win, 0, sizeof s->win);
    s->win.t0 = s->win.last = now;
}

// the tick hook: once per game loop
static inline void nxrt_catchup__tick(NxrtHookCpu *c) {
    NxrtCatchupState *s = nxrt_catchup__st();
    uint64_t now = syshost_plat_now_ns();
    struct GfxhostInstance *gi = nxglue_port_gfxhost();
    bool allowed = s->max > 1 && gfxhost_catchup_allowed(gi), active = false;
    if (allowed) {
        if (s->cfg.active) active = s->cfg.active(c);
        else { struct InputhostInstance *ih = nxglue_port_inputhost(); active = !ih || !inputhost_pad_masked(ih); }
    }
    uint32_t n;
    if (s->cfg.game_clock) {
        n = s->cfg.game_clock(c, active ? s->max : 1, s->orig);
    } else {
        uint32_t iv = gfxhost_game_present_interval(gi);
        iv = iv < 1 ? 1 : iv > 4 ? 4 : iv;
        uint32_t want = gfxhost_catchup_steps(&s->clock, now, NXRT_CATCHUP_TICK_NS * iv, s->max, active);
        NxrtCatchupReg args[NXRT_CATCHUP__NARGS], lr = NXRT_CATCHUP__LR(c);
        memcpy(args, NXRT_CATCHUP__ARGS(c), sizeof args);
        s->orig(c);
        n = 1;
        for (uint32_t k = 1; k < want; k++) {
            memcpy(NXRT_CATCHUP__ARGS(c), args, sizeof args), NXRT_CATCHUP__LR(c) = lr;
            if (s->cfg.active && !s->cfg.active(c)) { s->win.cut++; break; }
            if (s->cfg.before_extra) {
                s->cfg.before_extra(c, k);
                memcpy(NXRT_CATCHUP__ARGS(c), args, sizeof args), NXRT_CATCHUP__LR(c) = lr;
            }
            s->orig(c);
            n++;
        }
        NXRT_CATCHUP__LR(c) = lr;
    }
    nxrt_catchup__line(s, now, n, active, s->max > 1 && !allowed);
}

static inline bool nxrt_catchup_install(const NxrtCatchup *cfg) {
    NxrtCatchupState *s = nxrt_catchup__st();
    s->clock = (GfxhostCatchup){0};
    memset(&s->win, 0, sizeof s->win), s->total = 0;
    if (s->orig) return true;   // (an earlier boot put the hook in; hle_override keeps the first registration)
    if (!cfg || !cfg->tick || !cfg->ntick || cfg->ntick > NXRT_CATCHUP_MAX_ROWS) {
        LOG("[catchup] off (%s)\n", !cfg || !cfg->tick || !cfg->ntick ? "no tick row" : "too many tick rows");
        return false;
    }
    uint32_t mx = nxrt_catchup__knob(cfg->max_steps ? cfg->max_steps : GFXHOST_CATCHUP_MAX_STEPS);
    if (!mx) { LOG("[catchup] off (CATCHUP knob off): the game's own one tick per loop\n"); return false; }
    const NxrtBuildId *build = nxrt_build();
    uint32_t applies = 0;
    for (uint32_t i = 0; i < cfg->ntick; i++)
        applies += !cfg->tick[i].build_tag || (build && build->tag == cfg->tick[i].build_tag);
    if (applies > 1) { LOG("[catchup] off (%u tick rows apply to this build; one per build)\n", applies); return false; }
    s->cfg = *cfg;
    for (uint32_t i = 0; i < cfg->ntick; i++) {
        s->rows[i] = cfg->tick[i];
        s->rows[i].fn = nxrt_catchup__tick, s->rows[i].orig = &s->orig;
        if (!s->rows[i].name) s->rows[i].name = "catch-up tick";
    }
    if (!nxrt_hook_sites(s->rows, cfg->ntick, "catchup") || !s->orig) {
        s->orig = NULL;
        LOG("[catchup] off (no tick site for this build): the game's own one tick per loop\n");
        return false;
    }
    s->max = mx;
    if (cfg->game_clock) LOG("[catchup] on (game clock): the game may run up to %u ticks per loop\n", mx);
    else if (mx == 1) LOG("[catchup] on, counting only (CATCHUP knob 1): one game tick per loop, never an extra one\n");
    else LOG("[catchup] on: up to %u game ticks per loop (tick = present interval x 1/60 s)\n", mx);
    return true;
}

// ---- nxrt_hook_rows_install (ports-as-data S1, core/rt CONTRACTS 16): the unit's hook rows (nxglue_hookrows.h, parsed
// by core/rt from NxgluePort.hook_table at settings init) into hook sites. The entry calls it through
// NxgluePortLink.hooks_install at NXRT_BOOT_KERNEL_READY, after the values gate and before the port's on_boot, each boot:
//   - catchup_tick: the row for the running build is the catch-up driver's tick (nxrt_catchup_install, every boot),
//     with the port's NxgluePortCatchup callbacks (NULL: the driver's own); more than one row for a build: off
//   - skip_if / write_while / field_writer (hook form): one hook table per row (a failing row leaves the others in), once
//     per process; each goes through one of the library's trampolines with the row as its context (nothing parsed at
//     call time). field_writer runs the body first, then nxrt_game_size_after (CONTRACTS 16.1)
//   - the game size rows (S2): level_table rows rewritten through the bound pick (every boot: the main is fresh);
//     field_writer / scale_at_patch rows with site `-` are the patch rows' (no site)
// Returns the rows put in (sites + the tick).
typedef struct NxrtHookRowsState {
    const NxgluePortCatchup *cu;
    NxrtHookGuestFn cu_orig;
    bool sites_done;
    uint32_t sites, writes_logged;
    int ortho_mode;                                  // <P>_WIDE_ORTHO: 0 all (default), 1 the caller= one only, 2 off
    uint32_t ortho_logged;
    uint64_t ortho_caller[NXRT_HOOKROWS_MAX_ROWS];   // per row: the main camera's return address (0: none)
} NxrtHookRowsState;
static inline NxrtHookRowsState *nxrt_hook__rows_st(void) { static NxrtHookRowsState s; return &s; }
static inline bool nxrt_hook__rows_active(NxrtHookCpu *c) { return nxrt_hook__rows_st()->cu->active(c); }
static inline void nxrt_hook__rows_extra(NxrtHookCpu *c, uint32_t k) { nxrt_hook__rows_st()->cu->before_extra(c, k); }
static inline void nxrt_hook__rows_body(void *c) { nxrt_hook__rows_st()->cu_orig((NxrtHookCpu *)c); }
static inline uint32_t nxrt_hook__rows_clock(NxrtHookCpu *c, uint32_t max_steps, NxrtHookGuestFn orig) {
    NxrtHookRowsState *s = nxrt_hook__rows_st();
    s->cu_orig = orig;
    return s->cu->game_clock(c, max_steps, nxrt_hook__rows_body);
}
static inline void nxrt_hook__row_skip(NxrtHookCpu *c, NxrtHookGuestFn orig, void *ctx) {
    if (nxrt_hookrow_value((const NxrtHookRow *)ctx)) return;   // on: the body is skipped
    orig(c);
}
// scale_arg (CONTRACTS 16.2): the argument register scaled by the values row's percent before the body (one load when off)
static inline void nxrt_hook__row_scale(NxrtHookCpu *c, NxrtHookGuestFn orig, void *ctx) {
    const NxrtHookRow *r = (const NxrtHookRow *)ctx;
    int32_t pct = nxrt_hookrow_value(r);
    if (pct > 0 && pct != 100 && r->arg_reg < NXRT_CATCHUP__NARGS) {
        NxrtCatchupReg *a = &NXRT_CATCHUP__ARGS(c)[r->arg_reg];
        *a = (NxrtCatchupReg)nxrt_hookrow_scale(r, (uint64_t)*a, pct);
    }
    orig(c);
}
static inline void nxrt_hook__row_write(NxrtHookCpu *c, NxrtHookGuestFn orig, void *ctx) {
    const NxrtHookRow *r = (const NxrtHookRow *)ctx;
    bool on = r->when == NXRT_HOOKROW_WHEN_DRS_OFF ? gfxhost_game_drs_off() : nxrt_hookrow_value(r) != 0;
    if (on) {
        uint64_t regs[8];
        for (uint32_t i = 0; i < NXRT_CATCHUP__NARGS; i++) regs[i] = NXRT_CATCHUP__ARGS(c)[i];
        uint32_t w = nxrt_hookrow_write(r, regs, NXRT_CATCHUP__NARGS);
        NxrtHookRowsState *s = nxrt_hook__rows_st();
        if (w && s->writes_logged < 4) s->writes_logged++, LOG("[hooks] %s: %u fields written\n", r->name, w);
    }
    orig(c);
}
// ortho_widen: before the game's orthographic projection update runs, a 16:9 projection is widened to the window's
// shape (core/port nxglue_wide_aspect); with <P>_WIDE_ORTHO=caller only the call from the row's caller= (the main camera)
static inline void nxrt_hook__row_ortho(NxrtHookCpu *c, NxrtHookGuestFn orig, void *ctx) {
    const NxrtHookRow *r = (const NxrtHookRow *)ctx;
    NxrtHookRowsState *s = nxrt_hook__rows_st();
    uint32_t n = 0;
    const NxrtHookRow *rows = nxrt_hookrows(&n);
    uint32_t i = rows && r >= rows && r < rows + n ? (uint32_t)(r - rows) : NXRT_HOOKROWS_MAX_ROWS;
    uint64_t from = i < NXRT_HOOKROWS_MAX_ROWS ? s->ortho_caller[i] : 0;
    bool main_cam = from && (uint64_t)NXRT_CATCHUP__LR(c) == from;
    if (s->ortho_mode == 0 || (s->ortho_mode == 1 && main_cam)) {
        uint64_t regs[8];
        for (uint32_t k = 0; k < NXRT_CATCHUP__NARGS; k++) regs[k] = NXRT_CATCHUP__ARGS(c)[k];
        float want = nxglue_wide_aspect(), info[3];
        if (nxrt_hookrow_ortho(r, regs, NXRT_CATCHUP__NARGS, want, info) && s->ortho_logged < 8) {
            s->ortho_logged++;
            LOG("[wide] %s: %llx%s aspect %.5f -> %.5f (%.3f..%.3f)\n", r->name, (unsigned long long)regs[r->from],
                main_cam ? " (main camera)" : "", (double)info[0], (double)want, (double)info[1], (double)info[2]);
        }
    }
    orig(c);
}
// field_writer (hook form, CONTRACTS 16.1): the body first, then the written size goes through the pick
static inline void nxrt_hook__row_size(NxrtHookCpu *c, NxrtHookGuestFn orig, void *ctx) {
    uint64_t regs[8];
    for (uint32_t i = 0; i < NXRT_CATCHUP__NARGS; i++) regs[i] = NXRT_CATCHUP__ARGS(c)[i];
    orig(c);
    nxrt_game_size_after((const NxrtHookRow *)ctx, regs, NXRT_CATCHUP__NARGS);
}
static inline NxrtHookSite nxrt_hook__row_site(const NxrtHookRow *r) {
    NxrtHookSite s = {.module = r->module, .symbol = r->symbol, .offset = r->offset, .nexpect = r->nexpect, .name = r->name};
    memcpy(s.expect, r->expect, sizeof s.expect);
    return s;
}
static inline uint32_t nxrt_hook_rows_install(const NxgluePortCatchup *cu) {
    uint32_t n = 0, in = 0;
    const NxrtHookRow *rows = nxrt_hookrows(&n);
    if (!rows) return 0;
    const NxrtBuildId *b = nxrt_build();
    const uint8_t *id = b ? b->id : NULL;
    NxrtHookRowsState *st = nxrt_hook__rows_st();
    in += nxrt_game_size_install(id);   // S2: the level tables now, each boot (gfx-host's pick bound by core/port before)
    NxrtHookSite tick[1];
    uint32_t nt = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (rows[i].kind != NXRT_HOOKROW_CATCHUP_TICK || !nxrt_hookrow_applies(&rows[i], id)) continue;
        if (nt++) continue;
        tick[0] = nxrt_hook__row_site(&rows[i]);
    }
    bool cb = cu && (cu->active || cu->before_extra || cu->game_clock);
    if (nt > 1) LOG("[catchup] off (%u catchup_tick rows apply to this build; one per build)\n", nt);
    else if (nt) {
        st->cu = cu;
        NxrtCatchup cfg = {.tick = tick, .ntick = 1, .max_steps = cu ? cu->max_steps : 0,
                           .active = cu && cu->active ? nxrt_hook__rows_active : NULL,
                           .before_extra = cu && cu->before_extra ? nxrt_hook__rows_extra : NULL,
                           .game_clock = cu && cu->game_clock ? nxrt_hook__rows_clock : NULL};
        in += nxrt_catchup_install(&cfg);
    } else if (cb) LOG("[catchup] off (the port's catch-up callbacks have no catchup_tick row for this build)\n");
    if (!st->sites_done) {
        st->sites_done = true;
        for (uint32_t i = 0; i < n; i++) {
            const NxrtHookRow *r = &rows[i];
            if (r->kind == NXRT_HOOKROW_CATCHUP_TICK || r->kind == NXRT_HOOKROW_LEVEL_TABLE || r->patch || !nxrt_hookrow_applies(r, id)) continue;
            NxrtHookSite s = nxrt_hook__row_site(r);
            s.hook = r->kind == NXRT_HOOKROW_SKIP_IF ? nxrt_hook__row_skip
                   : r->kind == NXRT_HOOKROW_SCALE_ARG ? nxrt_hook__row_scale
                   : r->kind == NXRT_HOOKROW_ORTHO_WIDEN ? nxrt_hook__row_ortho
                   : r->kind == NXRT_HOOKROW_FIELD_WRITER ? nxrt_hook__row_size : nxrt_hook__row_write;
            if (r->kind == NXRT_HOOKROW_ORTHO_WIDEN) {   // (the player knob <P>_WIDE_ORTHO: all | caller | off)
                const char *e = nxglue_port_env("WIDE_ORTHO");
                st->ortho_mode = e && !strcmp(e, "caller") ? 1 : e && !strcmp(e, "off") ? 2 : 0;
                if (st->ortho_mode == 2) { LOG("[wide] %s: off (WIDE_ORTHO knob)\n", r->name); continue; }
                const NxrtModule *m = r->has_caller ? nxrt_module(r->module ? r->module : "main") : NULL;
                st->ortho_caller[i] = m ? m->base + r->caller : 0;
            }
            s.ctx = (void *)(uintptr_t)r;
            st->sites += nxrt_hook_sites(&s, 1, r->name);
        }
    }
    return in + st->sites;
}
#endif   // !GAMELIB_ABI
