// tests/unit/t_script_capture.c: paths the other T0 files leave out (coverage 12-15): the host script's event forms
// (keyev / padev / type), inputhost_keys_state, key capture's reserved keys, a trigger captured from its axis,
// inputhost_capture_cancel, and the bind_test script (capture by script, esc, wait, reset).
// SPDX-License-Identifier: MIT
#include <string.h>
#include "tu.h"
#include "../../src/core/nxglue_debug.h"

enum { SW_A = 0, SW_B = 1, SW_X = 2, SW_ZL = 8 };

static InputhostCapture cap(void) {
    InputhostCapture c = {sizeof c};
    CHECK_EQ(inputhost_capture_status(tu.ih, &c), INPUTHOST_OK);
    return c;
}
static int bound(int dev_class, int control) {
    int h = -1;
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, dev_class, control, &h), INPUTHOST_OK);
    return h;
}
static int key_bit(const uint8_t bits[32], int u) { return (bits[u >> 3] >> (u & 7)) & 1; }

// ---- host script: keyev / padev press at the start frame and release at start + len; triggers are not padev's;
// the script's keys are not the user's (keys_state); type pushes text, {Name} presses a named key and pushes none
static void t_host_script_events_and_type(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:host_input", "3:keyev:K:4,3:padev:south:4,4:padev:ltrigger:2,12:type:Hi 2!{Return}:1");
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:host_input", NULL);
    uint32_t r = 0;
    for (uint64_t f = 1; f <= 3; f++) r = inputhost_frame(tu.ih, f);
    CHECK(r & INPUTHOST_FRAME_UI_CHANGED);   // (padev moved the script's pad)
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST | INPUTHOST_BTN_SOUTH);   // K -> A (keyboard binding), south -> B
    uint8_t bits[32];
    CHECK_EQ(inputhost_keys_state(tu.ih, bits), INPUTHOST_OK);
    CHECK_EQ(key_bit(bits, 14), 0);          // (the script's key, not the user's)
    inputhost_frame(tu.ih, 4);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST | INPUTHOST_BTN_SOUTH);   // (ltrigger: not a padev control)
    for (uint64_t f = 5; f <= 7; f++) inputhost_frame(tu.ih, f);
    CHECK_EQ(tu_st().buttons, 0);            // released at 3 + 4
    char t[64], all[64] = "";
    for (uint64_t f = 8; f <= 12; f++) inputhost_frame(tu.ih, f);
    while (inputhost_text_next(tu.ih, t, sizeof t) == INPUTHOST_OK) strncat(all, t, sizeof all - strlen(all) - 1);
    CHECK_STR(all, "Hi 2!");                 // ('!' has no key on the US map: its text still goes; {Return} pushes none)
    CHECK(tu_logged("script: typing \"Hi 2!{Return}\""));
    CHECK_EQ(inputhost_text_next(tu.ih, t, sizeof t), (uint64_t)(int64_t)INPUTHOST_E_NO_DEVICE);
    CHECK_EQ(tu_st().buttons, 0);            // (typed keys go down and up in one frame)
    tu_close();
}

// ---- keys_state: the user's held keys as usage bits
static void t_keys_state(void) {
    (void)tu_frame, (void)tu_rumble;   // (tu.h helpers not used here)
    tu_open(1);
    uint8_t bits[32];
    CHECK_EQ(inputhost_keys_state(NULL, bits), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_keys_state(tu.ih, NULL), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    inputhost_fake_key(tu.fk, 14, 1);
    inputhost_fake_key(tu.fk, 225, 1);       // (Left Shift: past the first 28 bytes' worth of letters)
    memset(bits, 0xff, sizeof bits);
    CHECK_EQ(inputhost_keys_state(tu.ih, bits), INPUTHOST_OK);
    int n = 0;
    for (int u = 0; u < 256; u++) n += key_bit(bits, u);
    CHECK_EQ(n, 2);
    CHECK(key_bit(bits, 14) && key_bit(bits, 225));
    inputhost_fake_key(tu.fk, 14, 0);
    inputhost_keys_state(tu.ih, bits);
    CHECK(!key_bit(bits, 14) && key_bit(bits, 225));
    tu_close();
}

// ---- capture: F1 / F9 / F11 stay the overlay's, a keyboard capture ignores pads and a pad capture ignores keys;
// a trigger is captured from its axis past the threshold; capture_cancel ends a wait and is harmless otherwise
static void t_capture_reserved_axis_cancel(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    CHECK_EQ(inputhost_capture_cancel(NULL), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    CHECK_EQ(inputhost_capture_cancel(tu.ih), INPUTHOST_OK);   // (nothing waiting)
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_NONE);
    CHECK_EQ(inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, SW_A, 5000), INPUTHOST_OK);
    static const int fkeys[3] = {58, 66, 68};
    for (int i = 0; i < 3; i++) { inputhost_fake_key(tu.fk, fkeys[i], 1); inputhost_fake_key(tu.fk, fkeys[i], 0); }
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 1);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_WEST, 0);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_WAITING);
    CHECK_EQ(bound(INPUTHOST_DEV_KEYBOARD, SW_A), 14);
    CHECK_EQ(inputhost_capture_cancel(tu.ih), INPUTHOST_OK);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_CANCELLED);
    CHECK_EQ(bound(INPUTHOST_DEV_KEYBOARD, SW_A), 14);
    // pad capture: keys are ignored, the left trigger's axis binds it (ZL had it: swapped)
    CHECK_EQ(inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, 5000), INPUTHOST_OK);
    inputhost_fake_key(tu.fk, 16, 1);
    inputhost_fake_key(tu.fk, 16, 0);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_WAITING);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 8000);    // (under the threshold)
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_WAITING);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 30000);
    InputhostCapture c = cap();
    CHECK_EQ(c.state, INPUTHOST_CAPTURE_SWAPPED);
    CHECK_EQ(c.other, SW_ZL);
    CHECK_EQ(bound(INPUTHOST_DEV_PAD, SW_A), INPUTHOST_PADH_LTRIGGER);
    CHECK_EQ(bound(INPUTHOST_DEV_PAD, SW_ZL), INPUTHOST_PADH_EAST);
    CHECK_EQ(tu_st().buttons, 0);            // (the pull that bound it is not a game press)
    tu_close();
}

// ---- bind_test: "frame:key|pad:<control>:<host|esc|wait>" begins a capture at the frame and answers it 90 frames
// later; "frame:reset:key|pad" puts player 1's bindings back
static void t_bind_test_script(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:bind_test",
                        "5:key:a:M,100:pad:a:north,200:key:b:esc,300:pad:b:wait,400:reset:key,500:key:nosuch:M");
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:bind_test", NULL);
    CHECK(tu_logged("scripted run"));        // (a bind test blocks the user's input)
    inputhost_frame(tu.ih, 5);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_WAITING);
    CHECK(tu_logged("script: capture key a"));
    inputhost_frame(tu.ih, 95);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_SET);
    CHECK_EQ(bound(INPUTHOST_DEV_KEYBOARD, SW_A), 16);   // M
    inputhost_frame(tu.ih, 100);
    inputhost_frame(tu.ih, 190);
    InputhostCapture c = cap();
    CHECK_EQ(c.state, INPUTHOST_CAPTURE_SWAPPED);
    CHECK_EQ(c.other, SW_X);
    CHECK_EQ(bound(INPUTHOST_DEV_PAD, SW_A), INPUTHOST_PADH_NORTH);
    inputhost_frame(tu.ih, 200);
    inputhost_frame(tu.ih, 290);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_CANCELLED);
    CHECK_EQ(bound(INPUTHOST_DEV_KEYBOARD, SW_B), 13);
    inputhost_frame(tu.ih, 300);
    inputhost_frame(tu.ih, 390);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_WAITING);   // (wait: nothing answers it)
    CHECK_EQ(inputhost_capture_cancel(tu.ih), INPUTHOST_OK);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_CANCELLED);
    inputhost_frame(tu.ih, 400);
    CHECK_EQ(bound(INPUTHOST_DEV_KEYBOARD, SW_A), 14);   // (reset: K again)
    CHECK_EQ(bound(INPUTHOST_DEV_PAD, SW_A), INPUTHOST_PADH_NORTH);   // (the pad's stay)
    CHECK(tu_logged("key bindings of player 1 reset to the defaults"));
    inputhost_frame(tu.ih, 500);
    CHECK_EQ(cap().state, INPUTHOST_CAPTURE_CANCELLED);   // (an unknown control starts nothing)
    tu_close();
}

static const th_case cases[] = {
    TH_CASE(t_host_script_events_and_type, "CONTRACTS 3 #11"),
    TH_CASE(t_keys_state, "CONTRACTS 3"),
    TH_CASE(t_capture_reserved_axis_cancel, "CONTRACTS 1.8"),
    TH_CASE(t_bind_test_script, "CONTRACTS 3 #11"),
};
TH_MAIN(cases)
