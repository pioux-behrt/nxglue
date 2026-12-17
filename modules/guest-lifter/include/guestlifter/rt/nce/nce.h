// src/nce/nce.h: native code execution (NCE) of guest AArch64 text on an aarch64 Linux host (M17).
// SPDX-License-Identifier: MIT
//
// Design after Ryujinx NCE (MIT, Copyright (c) Ryujinx Team
// and Contributors), as carried in Kenji-NX libryujinx_bionic 280c427 (MIT, Copyright (c) Kenji-NX Team and
// Contributors): the ideas of patch-with-branch, one trampoline per site, a host-stack switch and an in-host flag.
// No code is copied (theirs is C# emitting through its own assembler); everything here is our own.
//
// Status (step 2b): not yet part of CONTRACTS (r3 draft lists it; bumped when step 2 lands, owner O2). Used by
// tests/difftest (a64-native*) and, opt-in (exec = native, O4), by a port's aarch64 Linux build.
//
// Model: guest addresses are host addresses. At load the scanner replaces each instruction that cannot run as-is
// at EL0 on Linux (SVC, MRS/MSR TPIDRRO_EL0/TPIDR_EL0, MRS CNTPCT/CNTVCT/CNTFRQ) with `B trampoline`; trampolines
// and the shared stubs live in one island per module after its end. Guest to host goes through one shared stub that
// fills the Cpu struct, switches to the host stack and calls nce_host_call(); host to guest is nce_enter().
// HLE (step 2b): the port's fake HLE addresses (16-byte stride) get an entry each in an HLE island
// (nce_hle_island), and replace hooks branch a guest function's first instruction to the host; both go through the
// HLE stub, which hands the whole register file over in Cpu (a function call: the host may call guest code again).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "cpu.h"

// Per-thread block, in the executable's static TLS (initial-exec): its offset from TPIDR_EL0 is a start-up constant
// baked into the trampolines, so the host thread pointer is never swapped. Offsets are used by nce_a64.S.
typedef struct NceThread {
    uint64_t tpidrro;     // 0   guest TPIDRRO_EL0 (read by the patched MRS)
    uint64_t tpidr;       // 8   guest TPIDR_EL0
    Cpu *cpu;             // 16  the thread's Cpu (the view SVC/HLE code reads)
    uint64_t host_sp;     // 24  host SP to switch to (innermost nce_enter frame)
    uint64_t state;       // 32  bit 0 = in host code, bit 1 = kick pending (atomic: ldaxr/stlxr in the stubs)
    uint64_t ret;         // 40  last SVC stub return point (diagnosis; the stub keeps its own copy on the host stack)
    uint64_t gframe;      // 48  last guest SP inside the SVC stub (diagnosis, as ret)
    uint64_t code;        // 56  kind << 16 | immediate of the current crossing
    int32_t tid;          // 64  kernel thread id (the kick's tgkill target), set by nce_thread_reset
    int32_t _pad0;
    uint64_t _pad[1];     // 72
    __uint128_t vsave[24];  // 80  (unused since step 2b: the SVC stub saves v8-v31 on the host stack, so it nests)
} NceThread;
#define NCE_TB_TPIDRRO 0
#define NCE_TB_TPIDR 8
#define NCE_TB_CPU 16
#define NCE_TB_HOSTSP 24
#define NCE_TB_STATE 32
#define NCE_TB_RET 40
#define NCE_TB_GFRAME 48
#define NCE_TB_CODE 56
#define NCE_TB_TID 64
#define NCE_TB_VSAVE 80

// Crossing kinds (code = kind << 16 | imm)
enum { NCE_K_SVC = 1, NCE_K_COUNTER = 2 /* imm = Rd */, NCE_K_HLE = 3 /* imm = HLE slot */, NCE_K_HOOK = 4 /* imm = hook id */ };

// Site kinds in the census
enum {
    NCE_S_SVC, NCE_S_TPIDRRO, NCE_S_TPIDR, NCE_S_MSR_TPIDR, NCE_S_CNTPCT, NCE_S_CNTVCT, NCE_S_CNTFRQ,
    NCE_S_DCZVA, NCE_S_DCZID,  // only when the host's DC ZVA block is not the Switch's 64 bytes (device fact)
    NCE_S_KINDS
};
extern const char *const nce_site_names[NCE_S_KINDS];

typedef struct { uint64_t lo, hi; } NceRange;  // [lo, hi) guest addresses

typedef struct NceCensus {
    unsigned sites[NCE_S_KINDS];
    unsigned trap_form;       // sites given the BRK form (no island in reach, or NCE_F_TRAP_ALL)
    unsigned unknown_range;   // matches outside every decoded-code and data range (patched anyway)
    unsigned unpatched_data;  // matches inside a known-data range (left alone)
    unsigned f3_excl;         // F3: a storing trampoline between a load-exclusive and its store-exclusive
    unsigned island_bytes;
    unsigned hooks, hook_fail;  // replace hooks placed / refused (nce_hook_replace)
    unsigned counter_light;   // counter sites given the native `mrs cntvct` form (nce_set_counter)
} NceCensus;

enum {
    NCE_F_TRAP_ALL = 1,  // every site through the BRK form (stress / test mode)
    NCE_F_NO_SVC = 2,    // SVC sites are left alone (test of the seccomp net: every SVC is a late SVC)
};

typedef struct NceModule {
    const char *name;
    uint64_t base, text_size, image_size;  // text = [base, base + text_size); image ends at base + image_size
    const NceRange *code; size_t ncode;    // lifter's decoded-instruction ranges (gen.py --nce-table; NULL = unknown)
    const NceRange *data; size_t ndata;    // known data inside text (literal pools, the module header)
    unsigned flags;
    // island placement (step 2b): island_at != 0 = caller-owned, already writable memory [island_at, +island_room)
    // in branch reach of the text (a port carves it from its guest window); 0 = map one after the module
    uint64_t island_at, island_room;
    unsigned hook_room;  // replace hooks the caller will place with nce_hook_replace (16 bytes each)
    // filled by nce_patch_module
    NceCensus census;
    uint64_t island, island_size, island_used;
    uint64_t hle_stub;  // this island's copy of the HLE stub (replace hooks branch to it)
    uint32_t *trap_words; uint64_t *trap_sites; size_t ntrap;  // original word per BRK-form site, sorted by site
    uint32_t *hook_words; uint64_t *hook_sites; size_t nhook;  // original first word per replace hook
} NceModule;

// Deliberate breaks for the difftest's BROKEN twins (never set outside tests). Applied at patch time.
enum {
    NCE_BREAK_TPIDR_SLOT = 1,  // MRS TPIDRRO reads the TPIDR slot
    NCE_BREAK_X18 = 2,         // the shared stub does not restore x18
    NCE_BREAK_V16 = 4,         // the shared stub does not restore v16-v19
    NCE_BREAK_SP = 8,          // the shared stub skips the guest SP restore
    NCE_BREAK_HLE_LR = 16,     // the HLE stub returns through x29's slot instead of x30's
    NCE_BREAK_HOOK_SITE = 32,  // a replace hook is placed one instruction late (the first one runs)
};
extern unsigned nce_break;

#define NCE_TRAP_IMM 0xce00u  // BRK immediate of the trap form

extern unsigned nce_host_dczid;   // DCZID_EL0 read live at nce_init (the Switch: 4 = 64-byte blocks)
extern uint64_t nce_host_cntfrq;  // CNTFRQ_EL0 read live at nce_init (the Switch: 19200000)
int nce_init(void);  // 0 ok; -1 (message on stderr) if this host cannot run NCE (page size, TLS offset, hwcaps)
// One line of device facts for the port's start-up log: "dczid=4 zva=native cntfrq=19200000 counter=native ..."
const char *nce_facts(void);
// Counter sites (CNTVCT/CNTPCT): 0 (default) = a host call to rt_ticks() (any host rate, any tick scale); 1 = a
// native `mrs xd, cntvct_el0` when the host counter runs at the Switch's 19.2 MHz (the port then reads the same
// counter in rt_ticks, so host and guest agree; no scale); 2 = native whatever the rate (tests). Before patching.
// Returns the form in effect (0 or 1).
int nce_set_counter(int mode);
// Island bytes for nsites sites and hooks replace hooks (a port sizes its carve with the site census).
uint64_t nce_island_size(uint64_t nsites, unsigned hooks);
// Scan + patch a module whose text is still writable; build its island. 0 ok.
int nce_patch_module(NceModule *m);
// Replace hook: guest function at addr enters the host (rt_hook_call(c, id)) instead of running; its body is never
// run. After nce_patch_module, before nce_seal_module, within m->hook_room. -1 (census.hook_fail) if addr is not
// in text, its first word is a patched site, or the island is out of reach or full.
int nce_hook_replace(NceModule *m, uint64_t addr, uint32_t id);
// Text and island to R-X, flush the icache. After this nothing in text is written again.
int nce_seal_module(NceModule *m);
// Forget every module (a port's reboot: the guest window is wiped and loaded again). Does not unmap anything.
void nce_reset(void);
// Copy the position-independent return thunk to dst (at least nce_return_thunk_size() bytes; caller makes it RX).
void nce_place_return_thunk(void *dst);
size_t nce_return_thunk_size(void);
uint64_t nce_return_thunk(const NceModule *m);  // the copy in m's island

// HLE island: n entries at base + 16 * i (str x16, [sp, #-16]! ; movz/movk w16, #(NCE_K_HLE << 16 | i) ; b stub)
// and one HLE stub copy after them, in caller-owned writable memory [base, base + bytes) (the port's fake HLE
// address range). Made R-X here. An entry runs rt_hle_call(c, i) with c->pc = base + 16 * i, as a lifted call does.
int nce_hle_island(uint64_t base, size_t n, size_t bytes);

// Thread block of the calling thread.
NceThread *nce_thread(void);
void nce_thread_reset(uint64_t tpidrro, uint64_t tpidr);  // fresh block (thread start; the difftest per case)

// Host to guest: run guest code at pc with every register from c (x16 = pc on entry, as after a veneer; x30 from
// c->x[30], normally a return thunk). Returns when the guest returns to a return thunk; c then holds x0-x30, sp,
// nzcv, v0-v31 and tpidr as the guest left them. Nests (guest -> HLE -> guest ...).
void nce_enter(Cpu *c, uint64_t pc);

// Guest to host (called by the shared stubs on the host stack; c holds the guest registers).
void nce_host_call(Cpu *c, uint32_t code, uint64_t site);

// SIGTRAP helper for the trap form: returns 1 if uc stopped at an NCE BRK site of a module (and emulates it),
// else 0. Call it from the port's SIGTRAP handler.
int nce_trap(void *ucontext);
// ucontext <-> Cpu (x0-x30, sp, pc, nzcv, v0-v31)
void nce_uc_to_cpu(const void *ucontext, Cpu *c);
void nce_cpu_to_uc(const Cpu *c, void *ucontext);

// ---- safety net and preemption (step 2b; aarch64 Linux)
// Seccomp net: a filter (installed once per process, all threads, irremovable, inherited by children; sets
// NO_NEW_PRIVS) that turns every syscall made from an instruction in [lo, hi) - the guest window - into SIGSYS.
// Guest code makes none once patched; a late one (an SVC the scanner missed) is run by nce_late_svc. 0 ok, -1 if
// the kernel (or qemu-user) refuses it (errno kept).
int nce_seccomp_install(uint64_t lo, uint64_t hi);
// SIGSYS handler body (SA_SIGINFO): 1 if it ran a late guest SVC (rt_svc), 0 if the signal is not one.
int nce_late_svc(void *siginfo, void *ucontext);
// Proves the net is live (qemu-user may take the filter and not apply it): a getpid SVC at `page` (one writable
// page inside [lo, hi), left R-X) must reach nce_late_svc. SIGSYS handler installed first. 0 = it did.
int nce_seccomp_probe(uint64_t page);
extern unsigned nce_late_svcs;  // count (census)
// Kick: make a native thread run rt_kick_point() soon. A thread in host code (state bit 0) gets bit 1 only and
// services it when its stub returns to guest code; a thread in guest code also gets signal `sig` (tgkill), whose
// handler services it at once when the PC is in guest text (or an island's trampolines). nce_kick_install(sig)
// installs the handler (SA_SIGINFO | SA_ONSTACK | SA_RESTART); -1 if sig already has a handler (kick stays off).
int nce_kick_install(int sig);
int nce_kick(NceThread *t);  // 1 if a signal was sent, 0 if only marked, -1 if kick is off
void nce_kick_service(void);  // (stub return path, in host) clear bit 1, run rt_kick_point()
extern unsigned long nce_kicks_sent, nce_kicks_served;

// ---- crossing counters (step 2c; a debug switch, off by default: one load and branch per crossing when off)
// The port sets nce_xc_on = 1 before guest threads start. Counted with relaxed atomic adds; the port reads deltas
// over a window of frames. nce_xc_kind[NCE_K_*]: host calls from native guest code by kind (nce_host_call).
// nce_xc_hle[slot]: calls of each HLE slot from lifted and native code alike (dispatch.c rt_hle_call and its
// slow path; the difftest harness has its own rt_hle_call and counts nothing there).
#define NCE_XC_KINDS 8
#define NCE_XC_HLE_SLOTS 4096
extern int nce_xc_on;
extern uint64_t nce_xc_kind[NCE_XC_KINDS];
extern uint64_t nce_xc_hle[NCE_XC_HLE_SLOTS];
static inline void nce_xc_add(uint64_t *p) { __atomic_fetch_add(p, 1, __ATOMIC_RELAXED); }

// ---- provided by the port (weak defaults in nce.c abort, except rt_kick_point which does nothing)
void rt_hle_call(Cpu *c, uint32_t slot);  // the HLE function of slot (dispatch.c: same path as a lifted HLE call)
void rt_hook_call(Cpu *c, uint32_t id);   // the replace hook id (dispatch.c)
void rt_kick_point(void);                 // preemption / reboot safe point (kernel_preempt_point + rt_unwind_point)
