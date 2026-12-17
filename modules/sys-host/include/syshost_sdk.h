// sys-host: the SDK API table (CONTRACTS 4.9, SYSHOST_ABI 5). SPDX-License-Identifier: MIT
//
// Rows (include/nx_sdk_row.h, shared with the other -host libraries) for the SDK functions sys-host implements at
// the API level: the port's build binds them in place of the lifted SDK code (tools/sdkbind), the runtime calls
// `fn` through a thunk generated from the row's sig. No Cpu and no port type: guest addresses are uint64_t and memory
// goes through NxSdkEnv (the bridge fills it from SyshostHost).
#ifndef SYSHOST_SDK_H
#define SYSHOST_SDK_H
#include "syshost.h"
#include "nx_sdk_row.h"
#ifdef __cplusplus
extern "C" {
#endif

// A row beside its implementation (one per implemented function, by hand; CONTRACTS 4.9 "names").
#define SYSHOST_SDK_FN(family, tier, mangled, sig, fn) NX_SDK_ROW(family, tier, mangled, sig, fn)

// The rows and the families sys-host implements (static storage; the same pointers on every call).
SYSHOST_API const NxSdkRow *syshost_sdk_table(uint32_t *count);
SYSHOST_API const NxSdkFamily *syshost_sdk_families(uint32_t *count);
// (nn::audio rows live in modules/audio-host's own table, not here.)

// The guest thread services the nn::os rows (src/sdk/os.c) call. Each entry has exactly the semantics of the
// matching SVC (arb_lock = ArbitrateLock 0x1A, arb_unlock 0x1B, wait_key = WaitProcessWideKeyAtomic 0x1C,
// signal_key 0x1D, wait_addr = WaitForAddress 0x34, signal_addr = SignalToAddress 0x35; results are the kernel's).
// The kernel stays the only place a guest thread blocks: core/rt/bridge fills this table with its SVC entry
// (nxrt_bridge_sync), so unwind points, core gates and the SVC trace are those of the lifted path. cur_tls: the
// calling guest thread's TLS block (TPIDRRO_EL0); the rows read the SDK's thread pointer from it, as the SDK does.
// syshost_set_sync(inst, s) sets the instance's table; inst NULL sets the process default, which rows use when
// their env has no instance (a port that registers the rows without a sys-host instance).
typedef struct SyshostSync {
    uint32_t size;                                              // sizeof(SyshostSync)
    void *ctx;
    uint32_t (*cur_thread_handle)(void *ctx);
    int (*arb_lock)(void *ctx, uint64_t addr, uint32_t owner_handle, uint32_t self_handle);
    int (*arb_unlock)(void *ctx, uint64_t addr);
    int (*wait_key)(void *ctx, uint64_t addr, uint64_t key, uint32_t self_handle, int64_t timeout_ns);
    int (*signal_key)(void *ctx, uint64_t key, int32_t count);
    int (*wait_addr)(void *ctx, uint64_t addr, uint32_t type, int32_t value, int64_t timeout_ns);
    int (*signal_addr)(void *ctx, uint64_t addr, uint32_t type, int32_t value, int32_t count);
    int (*wait_sync)(void *ctx, const uint32_t *handles, int32_t n, int64_t timeout_ns, int32_t *index);
    void (*sleep)(void *ctx, int64_t ns);
    uint64_t (*ticks)(void *ctx);                               // the 19.2 MHz system tick (the guest CNTPCT_EL0)
    uint64_t (*cur_tls)(void *ctx);                             // the calling guest thread's TLS block address
} SyshostSync;
SYSHOST_API int syshost_set_sync(SyshostInstance *inst, const SyshostSync *sync);   // NULL sync clears; copied

#ifdef __cplusplus
}
#endif
#endif
