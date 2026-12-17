// sys-host: the IR camera seam (service irs), proposal prop/main/ir-part-a (2026-11-19). docs/IRS.md, CONTRACTS 4.10.
// The library moves bytes: it never interprets a processor config or a state. A port that stands in for a camera
// registers a provider per npad; with none, every npad answers "no IR camera" (SYSHOST_IRS_UNSUPPORTED, what a
// controller without a camera gives) and processor runs succeed with no data.
// Two seams, one provider:
//   - IPC: the irs object (cmd 302-319). Off by default, like nfp: a port turns it on with its profile value (irs=1)
//     through syshost_irs_setup; NXGLUE_DEBUG_TEST=irs wins. Off, syshost_service_open answers 0 for "irs" and the port keeps
//     its own answers, exactly as before. Run / stop commands call the provider's mode callback.
//   - Port hook: a port that hooks the guest's own IR getters (a decoded result struct, not the IPC packet) calls
//     syshost_irs_notify_mode / syshost_irs_poll / syshost_irs_states from its hook. Works with the object off.
// Not part of SYSHOST_ABI (its own version below), like syshost_nfp.h. Any thread; provider callbacks run with no
// sys-host lock held, so a provider may call these functions.
// Design reference: the irs command ids and argument shapes follow Ryujinx's irs service (MIT, Ryujinx Team and
// Contributors), which stubs every command. New code, no file copied (THIRD_PARTY.md).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "nxglue_abi.h"   // NXGLUE_ABI, the one library version (S2L F2)
#include "syshost.h"

#ifdef __cplusplus
extern "C" {
#endif


// npads: the camera handle's player number. 0..7 players 1-8, 8 handheld.
#define SYSHOST_IRS_NPADS 9

// camera status (the provider's status(); the guest's camera status values)
#define SYSHOST_IRS_AVAILABLE   0u
#define SYSHOST_IRS_UNSUPPORTED 1u        // the default: no camera on this controller
#define SYSHOST_IRS_UNCONNECTED 2u

// processor kinds (mode callback and the state calls)
#define SYSHOST_IRS_NONE        0u        // stopped
#define SYSHOST_IRS_MOMENT      1u
#define SYSHOST_IRS_CLUSTERING  2u
#define SYSHOST_IRS_IMAGE       3u        // image transfer
#define SYSHOST_IRS_PLUGIN      4u        // the plug-in processor (hand analysis on the IPC seam)
#define SYSHOST_IRS_POINTING    5u
#define SYSHOST_IRS_HAND        6u        // hand analysis as a port's guest-function hook reports it
#define SYSHOST_IRS_KINDS       7u

#define SYSHOST_IRS_STATE_MAX   0x2000u   // largest state record the library keeps (bytes)
#define SYSHOST_IRS_RING        5u        // states kept per npad (newest first in syshost_irs_states)
#define SYSHOST_IRS_CONFIG_MAX  0x40u     // config bytes kept per npad

typedef struct SyshostIrProvider {
    uint32_t size;                                                   // sizeof(SyshostIrProvider)
    void *ctx;
    uint32_t (*status)(void *ctx, int npad);                         // SYSHOST_IRS_*; NULL = AVAILABLE
    // kind SYSHOST_IRS_NONE = stopped. config: the guest's raw config bytes (not interpreted; may be NULL, size 0).
    void (*mode)(void *ctx, int npad, uint32_t kind, const void *config, uint32_t config_size);   // optional
    // Fill one state record for `kind` at `sampling_number`; return the bytes written (<= cap), 0 = no new state.
    uint32_t (*state)(void *ctx, int npad, uint32_t kind, void *out, uint32_t cap, uint64_t sampling_number);   // optional
} SyshostIrProvider;

// The port's profile value for the IPC object. Call after syshost_create (any thread).
typedef struct SyshostIrsConfig {
    uint32_t size;                        // sizeof(SyshostIrsConfig)
    uint32_t enable;                      // profile value irs: 0 off (the default), 1 on. NXGLUE_DEBUG_TEST=irs wins
} SyshostIrsConfig;
SYSHOST_API int syshost_irs_setup(SyshostInstance *inst, const SyshostIrsConfig *cfg);

// One provider per npad (npad -1: all). NULL = back to "no camera". The provider struct is copied.
SYSHOST_API int syshost_irs_set_provider(SyshostInstance *inst, int npad, const SyshostIrProvider *p);

// The camera status the guest should see for npad: the provider's, else SYSHOST_IRS_UNSUPPORTED.
SYSHOST_API uint32_t syshost_irs_status(SyshostInstance *inst, int npad);

// Mode notification (A4): the IPC run / stop commands call it; a port's guest hook calls it too. Calls the provider's
// mode callback when the kind or the config bytes change. A new kind clears the npad's state ring.
SYSHOST_API int syshost_irs_notify_mode(SyshostInstance *inst, int npad, uint32_t kind, const void *config, uint32_t size);
// The npad's current kind (SYSHOST_IRS_NONE when stopped or unknown npad).
SYSHOST_API uint32_t syshost_irs_mode(SyshostInstance *inst, int npad);

// Ask the provider for one new state of the current kind at the next sampling number (1, 2, ...). On a state it is
// kept in the ring and copied to out (cap bytes at most; out may be NULL). *written: bytes (0 = none: no provider,
// stopped, or the provider had none); *sampling: its number (may be NULL).
SYSHOST_API int syshost_irs_poll(SyshostInstance *inst, int npad, void *out, uint32_t cap, uint32_t *written,
                                 uint64_t *sampling);
// Newest first, the kept states with a sampling number above `newer_than`, at most max, each copied into out at
// out + i * stride (stride bytes each; a longer state is cut); sampling[i] gets its number (may be NULL).
SYSHOST_API int syshost_irs_states(SyshostInstance *inst, int npad, void *out, uint32_t stride, uint32_t max,
                                   uint64_t newer_than, uint64_t *sampling, uint32_t *count);

#ifdef __cplusplus
}
#endif
