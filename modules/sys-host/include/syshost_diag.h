// sys-host: SDK diagnostics as ONE shared implementation for every port (proposal
// proposals/sys-host/20261122-sdk-diag-heaps.md; until 11-22 each port kept runtime/hle/diag.c and heaps.c):
//   diag   nn::diag assertion / abort reports (the condition, function, file:line, Result, the printf text with its
//          guest arguments) and sead's halts and debug output, then the game stops;
//   heaps  wrappers of the SDK's heaps (nn::lmem unit / frame heaps, nn::mem::StandardAllocator) that call the SDK's
//          OWN body and add: a log of heap creation, one line per caller for an allocation that fails, bigger unit
//          heaps (profile value UNIT_HEAP_SCALE) and a cap on a null-address standard allocator (STDALLOC_CAP_MB).
//
// Not part of SYSHOST_ABI: its own version below; the code is in libsyshost.a (no dependency). A port binds it through
// core/rt's header-only binder core/rt/binders/nxglue_rt_diag.h (the HLE functions, the call of the SDK's own body,
// the guest calls); the library sees no Cpu and no port type: guest registers come in as an array, the SDK body and
// guest calls go out through SyshostDiagHost. Why not SDK rows (CONTRACTS 4.9): a row replaces a function and gets
// at most 8 register arguments, no stack, no Cpu and no way to run the SDK's own body; heaps must call through and
// diag reads stack arguments, so both bind like the movie HLE (4.14) does.
//
// Library invariant: no library lock is held while the library runs guest code (call_orig, guest_call).
// Per-game behaviour is profile values (CONTRACTS 4.19), never port names. SPDX-License-Identifier: MIT
#ifndef SYSHOST_DIAG_H
#define SYSHOST_DIAG_H
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)

#ifdef __cplusplus
extern "C" {
#endif

#ifndef SYSHOST_DIAG_API
#define SYSHOST_DIAG_API __attribute__((visibility("default")))
#endif


// ---- diag: SDK functions called from INSIDE the SDK (an import binding never sees them). The generator replaces
// each one's body with a call to hle_<mangled name> (the port's runtime/hle/hle_symbols.txt lists them; the binder
// defines the functions). X(entry id, mangled name as a bare token: the binder pastes it after hle_)
#define SYSHOST_DIAG_NAMES(X) \
    X(ASSERT_FMT, _ZN2nn4diag6detail18OnAssertionFailureENS0_13AssertionTypeEPKcS4_S4_iS4_z) \
    X(ASSERT, _ZN2nn4diag6detail18OnAssertionFailureENS0_13AssertionTypeEPKcS4_S4_i) \
    X(ABORT, _ZN2nn4diag6detail9AbortImplEPKcS3_S3_i) \
    X(ABORT_FMT, _ZN2nn4diag6detail9AbortImplEPKcS3_S3_iS3_z) \
    X(ABORT_RES_FMT, _ZN2nn4diag6detail9AbortImplEPKcS3_S3_iPKNS_6ResultES3_z) \
    X(ABORT_RES_UEI_FMT, _ZN2nn4diag6detail9AbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_z) \
    X(VABORT, _ZN2nn4diag6detail10VAbortImplEPKcS3_S3_iPKNS_6ResultEPKNS_2os17UserExceptionInfoES3_St9__va_list) \
    /* sead (the engine library, in main): halts with their message, debug output */ \
    X(SEAD_HALT_DETAIL, _ZN4sead6system14HaltWithDetailEPKciS2_z) \
    X(SEAD_HALT, _ZN4sead6system4HaltEv) \
    X(SEAD_PRINT, _ZN4sead6system15PrintStringImplEPKci)

// ---- heaps: SDK functions bound by name (import bindings: a row binds where the dump's main imports the name).
// X(entry id, mangled name as a bare token)
#define SYSHOST_HEAPS_NAMES(X) \
    X(CREATE_UNIT, _ZN2nn4lmem14CreateUnitHeapEPvmmiiPNS0_6detail8HeapHeadE) \
    X(DESTROY_UNIT, _ZN2nn4lmem15DestroyUnitHeapEPNS0_6detail8HeapHeadE) \
    X(ALLOC_UNIT, _ZN2nn4lmem20AllocateFromUnitHeapEPNS0_6detail8HeapHeadE) \
    X(CREATE_FRAME, _ZN2nn4lmem15CreateFrameHeapEPvmi) \
    X(ALLOC_FRAME, _ZN2nn4lmem21AllocateFromFrameHeapEPNS0_6detail8HeapHeadEmi) \
    X(STD_INIT, _ZN2nn3mem17StandardAllocator10InitializeEPvm) \
    X(STD_INIT_B, _ZN2nn3mem17StandardAllocator10InitializeEPvmb) \
    X(STD_ALLOC, _ZN2nn3mem17StandardAllocator8AllocateEm) \
    X(STD_ALLOC_A, _ZN2nn3mem17StandardAllocator8AllocateEmm)

enum {
#define SYSHOST_DIAG_ENUM_(id, sym) SYSHOST_DIAG_##id,
    SYSHOST_DIAG_NAMES(SYSHOST_DIAG_ENUM_)
#undef SYSHOST_DIAG_ENUM_
    SYSHOST_DIAG_N_ENTRIES
};
enum {
#define SYSHOST_HEAPS_ENUM_(id, sym) SYSHOST_HEAPS_##id,
    SYSHOST_HEAPS_NAMES(SYSHOST_HEAPS_ENUM_)
#undef SYSHOST_HEAPS_ENUM_
    SYSHOST_HEAPS_N_ENTRIES
};

// One entry call: the guest's integer registers x[0..30] (x[29] the frame pointer, x[30] the return address; the
// library may change argument registers before the SDK's own body runs and reads the result from x[0]), the stack
// pointer (stack arguments of a printf-style call) and the runtime's cpu pointer, passed back unchanged.
typedef struct SyshostDiagCall {
    uint64_t *x;
    uint64_t sp;
    void *cpu;
} SyshostDiagCall;

// What the runtime gives the library (size-gated: fields past `size` are absent). Guest addresses go through g2h.
typedef struct SyshostDiagHost {
    uint32_t size;          // sizeof(SyshostDiagHost)
    void *ctx;
    void (*log)(void *ctx, const char *text);   // text as is (has its own '\n'); NULL = stderr
    // the port's own lookup of a profile value X (its environment prefix and ini): NULL = not set (see 4.19 order)
    const char *(*setting)(void *ctx, const char *x);
    // guest -> host pointer for n bytes; NULL = not mapped (required)
    void *(*g2h)(void *ctx, uint64_t addr, uint64_t n);
    // heaps: run the SDK's own body of `entry` on the cpu with the registers the library left in call->x (the return
    // address is kept); the result is in call->x[0] afterwards. A preemption point (no library lock is held).
    void (*call_orig)(void *ctx, const SyshostDiagCall *call, uint32_t entry);
    // diag: the guest address of an exported function (0 = absent) and a call of it (args in x0..x(n-1), n <= 8;
    // returns x0; the caller's x0..x7 are kept). Optional: the sead heap queries are skipped without them.
    uint64_t (*guest_sym)(void *ctx, const char *mangled);
    uint64_t (*guest_call)(void *ctx, void *cpu, uint64_t fn, const uint64_t *args, int n);
    // the main module's address range [main_lo, main_hi) (a sead heap's vtable is in main); 0, 0 = unknown
    uint64_t main_lo, main_hi;
    // the port's compiled defaults of profile values, "X=v;Y=w" (below the profile file, above the library's); NULL none
    const char *defaults;
    // (appended, size-gated: a host table without it reads 0) the port's typed default of STDALLOC_CAP_MB (its port
    // table's NxgluePort.stdalloc_cap_mb): at the place of the compiled defaults, above `defaults`; 0 = none
    uint32_t stdalloc_cap_mb;
} SyshostDiagHost;

// The host table (copied). Call before the first entry; again = replaced. NULL resets to "none" (entries log to
// stderr, heaps cannot call the SDK: see syshost_heaps_entry).
SYSHOST_DIAG_API void syshost_diag_init(const SyshostDiagHost *host);

// A diag entry. Logs the [diag] / [sead] lines. Returns 1 when the game must stop: `why` then holds the one-line
// reason ("SDK abort (see [diag] lines)"); the binder dumps the guest threads and stops the game with it. 0: go on
// (sead's debug output).
SYSHOST_DIAG_API int syshost_diag_entry(uint32_t entry, const SyshostDiagCall *call, char *why, size_t why_size);

// A heaps entry: the SDK's own body runs exactly once (call_orig) between the library's before and after steps.
// Without call_orig the entry only logs and leaves x[0] = 0 (an allocation failure for the game).
SYSHOST_DIAG_API void syshost_heaps_entry(uint32_t entry, const SyshostDiagCall *call);

// The game restarts (reboot): the library's unit-heap buffers go with the game that made them.
SYSHOST_DIAG_API void syshost_heaps_reset(void);

// Tests and logs: the profile values in force (read once, at the first heaps entry or this call).
typedef struct SyshostHeapsValues {
    uint32_t size;          // sizeof(SyshostHeapsValues)
    int unit_heap_scale;    // UNIT_HEAP_SCALE (default 4; 1 = the game's own sizes)
    long long stdalloc_cap_mb;   // STDALLOC_CAP_MB (default 0 = off)
    int log_heaps;          // LOG_HEAPS (default 0)
    uint32_t unit_buffers;  // unit-heap buffers of ours live now
} SyshostHeapsValues;
SYSHOST_DIAG_API void syshost_heaps_values(SyshostHeapsValues *out);
SYSHOST_DIAG_API void syshost_diag__test_reload(void);   // tests: read the profile values again

#ifdef __cplusplus
}
#endif
#endif
