// src/guest/hid.c: the guest input layer's state rows (CONTRACTS 7, INPUTHOST_SDK_VERSION 2)
// The table also lists the Npad layer (src/guest/npad.c, npad_rows.h).. SPDX-License-Identifier: MIT
//
// Families:
//   hid.init      (L0) InitializeTouchScreen, InitializeMouse, InitializeKeyboard: nothing to do.
//   hid.touch     (L2, variant v1) GetTouchScreenState<1> and <16>: {u64 sampling number, s32 count, s32 reserved,
//                 TouchState[N] of 0x28 bytes}. No touches: input-host reads no touch screen yet (inputhost_touch_state
//                 is M5); the sampling number counts on per call, as the console's does.
//   hid.mouse     (L2, v1) GetMouseState: MouseState {u64 sampling, s32 x, y, dx, dy, wheel dx, wheel dy, u32 buttons,
//                 u32 attributes} = 0x28 bytes, all zero but the sampling number (no mouse connected for the game).
//   hid.keyboard  (L2, v1) GetKeyboardState: KeyboardState {u64 sampling, u32 modifiers, u32 attributes, u32 keys[8]}
//                 = 0x30 bytes, all zero but the sampling number (no keyboard connected for the game).
// Layouts after Ryujinx (MIT, Ryujinx.HLE Hid shared memory types). The sampling counters are process-wide, one per state
// type and size (a game polls one of each); they are not reset at a reboot (the game only compares consecutive values).
#include <stdatomic.h>
#include <string.h>
#include "inputhost_sdk.h"
#include "npad_rows.h"

enum { TOUCH_HEAD = 0x10, TOUCH_ONE = 0x28, MOUSE_BYTES = 0x28, KEYBOARD_BYTES = 0x30 };

static void *g2h(const NxSdkEnv *e, uint64_t a, uint64_t n) {
    return (e && e->g2h && a) ? e->g2h(e->ctx, a, n, 1) : NULL;
}
static void announce(const NxSdkEnv *e, uint64_t a, uint64_t n) { if (e && e->os_write) e->os_write(e->ctx, a, n); }

// a zeroed state of n bytes at guest address a whose first u64 is the next sampling number of *counter
static void put_state(const NxSdkEnv *e, uint64_t a, uint64_t n, _Atomic uint64_t *counter) {
    uint8_t *p = g2h(e, a, n);
    if (!p) return;
    announce(e, a, n);
    memset(p, 0, (size_t)n);
    uint64_t s = atomic_fetch_add(counter, 1) + 1;
    memcpy(p, &s, sizeof s);
}

static _Atomic uint64_t g_touch1, g_touch16, g_mouse, g_keyboard;

static void hid_init_nop(const NxSdkEnv *e) { (void)e; }
static void hid_touch1(const NxSdkEnv *e, uint64_t st) { put_state(e, st, TOUCH_HEAD + 1 * TOUCH_ONE, &g_touch1); }
static void hid_touch16(const NxSdkEnv *e, uint64_t st) { put_state(e, st, TOUCH_HEAD + 16 * TOUCH_ONE, &g_touch16); }
static void hid_mouse(const NxSdkEnv *e, uint64_t st) { put_state(e, st, MOUSE_BYTES, &g_mouse); }
static void hid_keyboard(const NxSdkEnv *e, uint64_t st) { put_state(e, st, KEYBOARD_BYTES, &g_keyboard); }

#define ROW2(family, mangled, sig, fn) { family, NX_SDK_L2, 0u, mangled, sig, (NxSdkFn)(fn), "v1" }
static const NxSdkRow rows[] = {
    NX_SDK_ROW("hid.init", NX_SDK_L0, "_ZN2nn3hid21InitializeTouchScreenEv", "", hid_init_nop),
    NX_SDK_ROW("hid.init", NX_SDK_L0, "_ZN2nn3hid15InitializeMouseEv", "", hid_init_nop),
    NX_SDK_ROW("hid.init", NX_SDK_L0, "_ZN2nn3hid18InitializeKeyboardEv", "", hid_init_nop),
    ROW2("hid.touch", "_ZN2nn3hid19GetTouchScreenStateILm1EEEvPNS0_16TouchScreenStateIXT_EEE", "p", hid_touch1),
    ROW2("hid.touch", "_ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE", "p", hid_touch16),
    ROW2("hid.mouse", "_ZN2nn3hid13GetMouseStateEPNS0_10MouseStateE", "p", hid_mouse),
    ROW2("hid.keyboard", "_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE", "p", hid_keyboard),
    IH_NPAD_ROWS,
};
const NxSdkRow *inputhost_sdk_table(uint32_t *count) { if (count) *count = sizeof rows / sizeof rows[0]; return rows; }

// Members in a dump: every export whose mangled name holds the state type. The touch, mouse and keyboard families may
// bind with members missing (a game polls GetTouchScreenState of one size; the other sizes and GetMouseStates are
// not rows yet).
static const NxSdkFamily families[] = {
    { "hid.init", NX_SDK_L0, 0u, NULL },
    { "hid.touch", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "16TouchScreenState" },
    { "hid.mouse", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "10MouseState" },
    { "hid.keyboard", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "13KeyboardState" },
    IH_NPAD_FAMILIES,
};
const NxSdkFamily *inputhost_sdk_families(uint32_t *count) { if (count) *count = sizeof families / sizeof families[0]; return families; }

NxSdkFn inputhost_sdk_row(const char *mangled) {
    for (uint32_t i = 0; mangled && i < sizeof rows / sizeof rows[0]; i++)
        if (!strcmp(rows[i].mangled, mangled)) return rows[i].fn;
    return NULL;
}
