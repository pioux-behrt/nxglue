// nx_sdk_row.h: the SDK table row that every -host library uses for its SDK API rows (one table per library). Source of
// record: shared/sdk/nx_sdk_row.h in the nxglue monorepo; each library keeps a
// byte-identical copy in its include/ (tools/sync_shared.sh, shared/sdk/COPIES.tsv). SPDX-License-Identifier: MIT
//
// A row says: "this library implements the SDK function with this mangled name, with these guest arguments".
// The port's build (tools/sdkbind) matches rows against the names the user's own dump exports and generates the
// thunks that call `fn`; nothing here is a list taken from a game: one row per function we implement, written by hand
// beside its implementation.
//
// The host function's C prototype follows from `sig` (NX_SDK_SIG_* below): first `const NxSdkEnv *env`, then one C
// parameter per guest argument, in order. Guest addresses are uint64_t; no Cpu, no port type.
#ifndef NX_SDK_ROW_H
#define NX_SDK_ROW_H
#include <stdint.h>


// tiers (what must be checked before a row binds in a player's build)
#define NX_SDK_L0 0u   // no state: a pure function of its arguments. Binds on the name alone.
#define NX_SDK_L1 1u   // host state behind an opaque guest handle. Name + the whole family present in the dump.
#define NX_SDK_L2 2u   // a guest-visible struct. Name + family + a layout variant confirmed for the sdk build.

// row flags
#define NX_SDK_F_PARTIAL_OK 1u   // (family flag) the family may bind with members missing (L2, shared guest bytes)

// Signature grammar (one letter per guest argument, then '>' and one result letter; no '>' = void):
//   p  a guest pointer or reference (uint64_t)          l  64-bit integer (uint64_t / int64_t), nn::TimeSpan
//   i  32-bit or smaller integer, bool, enum (int32_t)  f  float (v register)       d  double (v register)
//   L  128-bit value passed in two x registers (two uint64_t parameters, low then high)
// Result letters: i (int32_t, stored zero-extended: w0), l or p (uint64_t: x0), f / d (v0).
//   t  `this` of a member function (a guest pointer; first argument letter only, so the lint can tell members)
//   B  (prefix, first letter) the function can block the guest thread (thunk: unwind point + gate re-entry)
// Example: "pp>i" = int32_t fn(const NxSdkEnv *, uint64_t, uint64_t).
#define NX_SDK_SIG_MAX 16

// What a row function gets from the runtime: guest memory, through the library's host table.
typedef struct NxSdkEnv {
    uint32_t size;                    // sizeof(NxSdkEnv)
    void *ctx;                        // the host table's ctx
    void *(*g2h)(void *ctx, uint64_t guest_addr, uint64_t size, int write);   // NULL = not mapped
    void (*os_write)(void *ctx, uint64_t guest_addr, uint64_t size);         // optional (NULL)
    void *lib;                        // the library's instance (its own instance type), or NULL
} NxSdkEnv;

typedef void (*NxSdkFn)(void);        // the row's function, cast back to its sig's prototype by the thunk

typedef struct NxSdkRow {
    const char *family;               // "util", "os.mutex", "audio.renderer" ... (our names)
    uint32_t tier;                    // NX_SDK_L*
    uint32_t flags;                   // 0 (rows); see NxSdkFamily for family flags
    const char *mangled;              // the Itanium-mangled name the SDK exports
    const char *sig;                  // signature string (grammar above)
    NxSdkFn fn;
    const char *variants;             // L2: layout variant names ("v1 v2"); NULL otherwise
} NxSdkRow;

// A family (L1 / L2): its members in a dump are every exported function whose mangled name contains `type` (a
// mangled type fragment we write, e.g. "N2nn2os9MutexTypeE"). All members need a row unless NX_SDK_F_PARTIAL_OK.
typedef struct NxSdkFamily {
    const char *family;
    uint32_t tier, flags;
    const char *type;                 // NULL for L0 families (no closure)
} NxSdkFamily;

#define NX_SDK_ROW(family, tier, mangled, sig, fn) { family, tier, 0u, mangled, sig, (NxSdkFn)(fn), 0 }

#endif
