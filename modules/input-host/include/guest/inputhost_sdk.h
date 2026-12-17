// input-host: the guest SDK table (CONTRACTS 7 r7). SPDX-License-Identifier: MIT
// Rows (nx_sdk_row.h beside this header, the format every -host library shares) for the console SDK input functions
// input-host answers at the API level (the guest input layer; owner 11-21: input-host owns it). A port's build binds
// them in place of the lifted SDK code (tools/sdkbind), or, until it does, its import bindings call the row's function.
// Guest memory is reached only through NxSdkEnv. This header and src/guest/ sit outside the core's seam (CONTRACTS 2):
// they name guest shapes, the core never does. The rows are in libinputhost.a; INPUTHOST_ABI is unchanged (additive).
#ifndef INPUTHOST_SDK_H
#define INPUTHOST_SDK_H
#include <stdint.h>
#include "nx_sdk_row.h"
#ifdef __cplusplus
extern "C" {
#endif
#ifndef INPUTHOST_SDK_API
#define INPUTHOST_SDK_API __attribute__((visibility("default")))
#endif
INPUTHOST_SDK_API const NxSdkRow *inputhost_sdk_table(uint32_t *count);
INPUTHOST_SDK_API const NxSdkFamily *inputhost_sdk_families(uint32_t *count);
// The row with this mangled name, or NULL (an import binding looks its row up once).
INPUTHOST_SDK_API NxSdkFn inputhost_sdk_row(const char *mangled);
// ---- the Npad layer (SDK version 2, CONTRACTS 7 r7). NpadStyleTag bits (after Ryujinx, MIT):
enum { INPUTHOST_NPAD_FULLKEY = 1u << 0, INPUTHOST_NPAD_HANDHELD = 1u << 1, INPUTHOST_NPAD_JOYDUAL = 1u << 2,
       INPUTHOST_NPAD_JOYLEFT = 1u << 3, INPUTHOST_NPAD_JOYRIGHT = 1u << 4 };
#define INPUTHOST_NPAD_HANDHELD_ID 0x20u   // NpadId Handheld (No1..No8 = 0..7)
struct InputhostInstance;
// What the rows need from the port, set once at init (copied). The library has no kernel: the port creates the guest
// event and signals it. All hooks may be called from any guest thread.
typedef struct InputhostGuestHost {
    uint32_t size;                    // sizeof(InputhostGuestHost)
    void *ctx;                        // passed to every hook
    struct InputhostInstance *ih;     // the instance a row uses when its NxSdkEnv.lib is NULL
    // BindNpadStyleSetUpdateEvent: make a readable event for the guest's SystemEventType at event_addr (the
    // AttachReadableHandleToSystemEvent call with clear_mode) and keep its writable side for npad_id. 0 = bound.
    int (*bind_style_event)(void *ctx, const NxSdkEnv *e, uint32_t npad_id, uint64_t event_addr, uint32_t clear_mode);
    void (*signal_style_event)(void *ctx, uint32_t npad_id);   // signal the event bound for npad_id (none: no-op)
    void (*on_state)(void *ctx, uint32_t npad_id, uint64_t id_addr);   // optional: before each connected state fill
    void (*log)(void *ctx, const char *line);                          // optional: info lines (a few per run)
} InputhostGuestHost;
INPUTHOST_SDK_API int inputhost_guest_set_host(const InputhostGuestHost *h);   // 0; -1 bad size; NULL clears
// The game's SetSupportedNpadStyleSet mask: 1 = set (mask = it), 0 = never set (mask = the five styles answered)
INPUTHOST_SDK_API int inputhost_guest_npad_style_mask(uint32_t *mask);
// The style GetNpadStyleSet answers for npad_id now (one INPUTHOST_NPAD_* bit, 0 = none). ih NULL: the host's.
INPUTHOST_SDK_API uint32_t inputhost_guest_npad_style(struct InputhostInstance *ih, uint32_t npad_id);
INPUTHOST_SDK_API uint32_t inputhost_guest_npad_hold(void);   // the game's NpadJoyHoldType (0 vertical)
// Devices changed (INPUTHOST_EV_DEVICE_ADDED / _REMOVED / PLAYER_CHANGED): re-answer, signal the bound events whose
// answer changed. (The state and style rows also notice a change when the game polls.)
INPUTHOST_SDK_API void inputhost_guest_style_changed(struct InputhostInstance *ih);
INPUTHOST_SDK_API void inputhost_guest_npad_reset(void);   // guest reboot: mask, hold and bound events forgotten
// A vibration value from the port's hid service (its SendVibrationValue(s)): the handle as GetVibrationDeviceHandles
// encodes it (0x03 << 24 | npad id << 8 | position). ih NULL: the host's.
INPUTHOST_SDK_API void inputhost_guest_vibration(struct InputhostInstance *ih, uint32_t handle, float amp_low,
                                                 float amp_high);
#ifdef __cplusplus
}
#endif
#endif
