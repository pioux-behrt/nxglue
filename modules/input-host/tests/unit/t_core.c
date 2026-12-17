// tests/unit/t_core.c: T0 unit tests of the M1 core on the fake back end and a virtual clock (design 9.1, 9.2;
// CONTRACTS r1 section 3: each case names its rule).
// SPDX-License-Identifier: MIT
#include "tu.h"
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include "../../src/core/nxglue_debug.h"

enum { SW_A = 0, SW_B = 1, SW_X = 2, SW_ZL = 8, SW_PLUS = 10, SW_LS_RIGHT = 19 };

// ---- shaping
static void t_deadzone_zero_is_identity(void) {
    setenv("NXGLUE_STICK_DEADZONE", "0", 1);
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 1234);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LY, 5678);
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.lx, 1234);
    CHECK_EQ((int64_t)s.ly, (uint64_t)(int64_t)-5678);   // (y up)
    tu_close();
}
static void t_deadzone_edges(void) {   // 10 %: 0.10 rests, 0.11 is small but not zero, full stays full, a diagonal keeps its direction
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 3276);
    CHECK_EQ(tu_st().lx, 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 3605);
    InputhostPlayerState s = tu_st();
    CHECKF(s.lx > 0 && s.lx < 1000, "0.11 tilt gave %d", s.lx);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);
    CHECK_EQ(tu_st().lx, 32767);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 20000);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LY, -20000);
    s = tu_st();
    CHECKF(s.lx == s.ly && s.lx > 19000, "diagonal %d,%d", s.lx, s.ly);
    tu_close();
}

// ---- proposal axis-dpad: idle jitter, digital axes as D-pad buttons, a real analog stick unchanged
static uint32_t tu_pad_caps(uint32_t id, uint32_t caps) {
    InputhostFakePad p = {sizeof p, INPUTHOST_FAMILY_GENERIC, caps, 0, 0x0583, 0x2060, "USB 2-axis 8-button gamepad", "s9", NULL};
    uint32_t dev = inputhost_fake_pad_add(tu.fk, id, &p);
    CHECK(dev);
    return dev;
}
// raw 0..255 scaled as SDL does (127.5 = rest): 126..129 -> about -0.7..+0.7 % of the range
static int raw8(int v) { return (v * 65535 / 255) - 32768; }
static void t_axis_jitter_idle_no_change(void) {   // 110 events/s of 126..129 on both axes: state never changes (also a plain stick)
    for (int mode = 0; mode < 2; mode++) {
        tu_open(0);
        tu_pad_caps(1, mode ? INPUTHOST_CAP_AXIS_DPAD : 0);
        uint64_t seq0 = tu_st().seq;
        for (int i = 0; i < 400; i++) {
            inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, raw8(126 + (i * 7) % 4));
            inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LY, raw8(126 + (i * 5) % 4));
        }
        InputhostPlayerState s = tu_st();
        CHECKF(s.seq == seq0, "mode %d: idle jitter changed the state (seq %llu -> %llu)", mode, (unsigned long long)seq0, (unsigned long long)s.seq);
        CHECK(s.buttons == 0 && s.lx == 0 && s.ly == 0);
        tu_close();
    }
}
static void t_axis_dpad_presses(void) {   // the device fact: full presses are D-pad buttons, the stick stays 0
    tu_open(0);
    tu_pad_caps(1, INPUTHOST_CAP_AXIS_DPAD);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, -32768);
    InputhostPlayerState s = tu_st();
    CHECK(s.buttons == INPUTHOST_BTN_DPAD_LEFT && s.lx == 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 20000);   // past 50 % of the half range
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_DPAD_RIGHT);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 12000);   // under it
    CHECK_EQ(tu_st().buttons, 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, raw8(128));
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LY, -32768);   // y down is negative from the device: up
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_DPAD_UP);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LY, 32767);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_DPAD_DOWN);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);   // a diagonal
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_DPAD_DOWN | INPUTHOST_BTN_DPAD_RIGHT);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LY, 0);
    CHECK_EQ(tu_st().buttons, 0);
    tu_close();
}
static void t_axis_dpad_detected_from_values(void) {   // no device fact: only rest/end values seen -> D-pad; a mid value -> stick
    tu_open(0);
    tu_pad_caps(1, 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, raw8(127));
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);   // the first jumps: still taken for a stick flick
    CHECK(tu_st().lx == 32767 && tu_st().buttons == 0);
    for (int i = 0; i < 3; i++) {
        inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, raw8(127));
        inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, i & 1 ? -32768 : 32767);
    }
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);
    InputhostPlayerState s = tu_st();
    CHECK(s.buttons == INPUTHOST_BTN_DPAD_RIGHT && s.lx == 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 15000);   // part-way: a real stick after all
    s = tu_st();
    CHECK(s.buttons == 0 && s.lx > 0);
    tu_close();
}
static void t_axis_analog_stick_keeps_deadzone(void) {   // smooth range: analog, deadzone applied, never D-pad buttons
    tu_open(0);
    tu_pad_caps(1, 0);
    for (int v = 0; v <= 32767; v += 1024) inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, v);
    InputhostPlayerState s = tu_st();
    CHECK(s.buttons == 0 && s.lx > 30000);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 3000);   // 9 %: inside the 10 % deadzone
    CHECK_EQ(tu_st().lx, 0);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 16000);
    s = tu_st();
    CHECKF(s.lx > 10000 && s.lx < 16000 && s.buttons == 0, "half tilt %d", s.lx);
    tu_close();
}
static void t_axis_dpad_setting_overrides(void) {   // off: the fact is ignored (a stick); on: a plain pad is a D-pad
    tu_open(0);
    CHECK_EQ(inputhost_config_kv(tu.ih, "axis_dpad", "off"), 1);
    tu_pad_caps(1, INPUTHOST_CAP_AXIS_DPAD);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);
    CHECK(tu_st().buttons == 0 && tu_st().lx == 32767);
    inputhost_config_kv(tu.ih, "axis_dpad", "on");
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32000);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_DPAD_RIGHT);
    tu_close();
}
static void t_trigger_threshold(void) {
    tu_open(0);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 16000);
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_LTRIGGER));
    CHECK_EQ(tu_st().lt, 16000);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 16001);
    CHECK(tu_st().buttons & INPUTHOST_BTN_LTRIGGER);
    tu_close();
}
static void t_merge_keyboard_pad_clamps(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 32767);
    inputhost_fake_key(tu.fk, 7, 1);   // D = left stick right
    CHECK_EQ(tu_st().lx, 32767);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    inputhost_fake_key(tu.fk, 13, 1);  // J = B
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST | INPUTHOST_BTN_SOUTH);
    tu_close();
}

// ---- bindings
typedef struct { char k[64][48], v[64][48]; int n; } Kv;
static void kv_emit(void *u, const char *k, const char *v) {
    Kv *kv = u;
    if (kv->n < 64) snprintf(kv->k[kv->n], 48, "%s", k), snprintf(kv->v[kv->n], 48, "%s", v), kv->n++;
}
static const char *kv_get(const Kv *kv, const char *k) {
    for (int i = 0; i < kv->n; i++) if (!strcmp(kv->k[i], k)) return kv->v[i];
    return NULL;
}
static int kv_binds(const Kv *kv) { int n = 0; for (int i = 0; i < kv->n; i++) n += !strncmp(kv->k[i], "bind_", 5); return n; }
static void t_bind_swap_reset_save(void) {
    tu_open(1);
    int h = -2;
    CHECK_EQ(inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, &h), INPUTHOST_OK);
    CHECK_EQ(h, INPUTHOST_PADH_EAST);
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, INPUTHOST_PADH_SOUTH), INPUTHOST_OK);
    inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, SW_B, &h);
    CHECK_EQ(h, INPUTHOST_PADH_EAST);   // (the conflict swapped)
    Kv kv = {0};
    inputhost_config_save(tu.ih, kv_emit, &kv);
    CHECK_EQ(kv_binds(&kv), 2);
    CHECK_STR(kv_get(&kv, "bind_pad_a"), "south");
    CHECK_STR(kv_get(&kv, "bind_pad_b"), "east");
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);   // (logical A sits on the east position bit)
    CHECK_EQ(inputhost_bind_reset(tu.ih, 0, INPUTHOST_DEV_PAD), INPUTHOST_OK);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_SOUTH);
    kv.n = 0;
    inputhost_config_save(tu.ih, kv_emit, &kv);
    CHECK_EQ(kv_binds(&kv), 0);   // (only non-default bindings are saved)
    tu_close();
}
// review F6 + F7 (11-21): clearing two pad controls leaves both cleared (no swap for none), and a cleared pad control is
// saved as none and read back as cleared after a restart.
static void t_bind_clear_two_save_load(void) {
    tu_open(1);
    int h = -2;
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, -1), INPUTHOST_OK);
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, SW_B, -1), INPUTHOST_OK);
    inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, &h);
    CHECK_EQ(h, -1);
    inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, SW_B, &h);
    CHECK_EQ(h, -1);
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, SW_A, 0), INPUTHOST_OK);   // (keys: the same rule)
    CHECK_EQ(inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, SW_B, 0), INPUTHOST_OK);
    inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, SW_A, &h);
    CHECK_EQ(h, 0);
    Kv kv = {0};
    inputhost_config_save(tu.ih, kv_emit, &kv);
    CHECK_STR(kv_get(&kv, "bind_pad_a"), "none");
    CHECK_STR(kv_get(&kv, "bind_pad_b"), "none");
    tu_close();
    tu_open(1);
    for (int i = 0; i < kv.n; i++) CHECK_EQ(inputhost_config_kv(tu.ih, kv.k[i], kv.v[i]), 1);
    inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, &h);
    CHECK_EQ(h, -1);
    inputhost_bind_get(tu.ih, 0, INPUTHOST_DEV_PAD, SW_B, &h);
    CHECK_EQ(h, -1);
    tu_close();
}
static void t_ini_round_trip(void) {
    tu_open(1);
    CHECK_EQ(inputhost_config_kv(tu.ih, "stick_deadzone", "55"), 1);
    CHECK_EQ(inputhost_config_kv(tu.ih, "bind_key_a", "Space"), 1);
    CHECK_EQ(inputhost_config_kv(tu.ih, "bind_pad_zl", "rshoulder"), 1);
    CHECK_EQ(inputhost_config_kv(tu.ih, "pointer_modifier", "ls_up"), 1);
    CHECK_EQ(inputhost_config_kv(tu.ih, "vibration_curve", "nonsense"), 1);
    CHECK_EQ(inputhost_config_kv(tu.ih, "fullscreen", "1"), 0);   // (not ours: the port keeps it)
    CHECK_EQ(inputhost_config_kv(tu.ih, "script", "1:A:1"), 0);   // (test controls are environment only)
    Kv kv = {0};
    inputhost_config_save(tu.ih, kv_emit, &kv);
    CHECK_STR(kv_get(&kv, "stick_deadzone"), "40");
    CHECK_STR(kv_get(&kv, "bind_key_a"), "Space");
    CHECK_STR(kv_get(&kv, "pointer_modifier"), "none");
    CHECK_STR(kv_get(&kv, "vibration_curve"), "boost");
    tu_close();
    tu_open(1);
    for (int i = 0; i < kv.n; i++) CHECK_EQ(inputhost_config_kv(tu.ih, kv.k[i], kv.v[i]), 1);
    Kv again = {0};
    inputhost_config_save(tu.ih, kv_emit, &again);
    CHECK_EQ(again.n, kv.n);
    for (int i = 0; i < kv.n; i++) CHECK_STR(again.v[i], kv.v[i]);
    tu_close();
}
// The port profile (framework CONTRACTS 5): [input] values are port defaults (the ini and the environment win), and
// [port] prefix is the env alias of the test controls when the port gave none (player rows: NXGLUE_<X> alone). Each test runs in its own process: the profile is read once.
static void t_settings_profile(void) {
    char path[400];
    snprintf(path, sizeof path, "%s/nxglue.profile", th_tmpdir());
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("[port]\nprefix = PROFQ\n[input]\nTrigger_Threshold = 20000\nstick_deadzone = 12\nno_such_row = 1\n", f);
    fclose(f);
    setenv("NXGLUE_PROFILE", path, 1);
    setenv("PROFQ_VIBRATION_STRENGTH", "40", 1);
    setenv("NXGLUE_STICK_DEADZONE", "20", 1);
    tu_open_cfg(1, 0, 1, NULL);
    InputhostSetting s = {sizeof s};
    CHECK_EQ(inputhost_setting_get(tu.ih, "trigger_threshold", &s), INPUTHOST_OK);
    CHECK_EQ(s.i, 20000);
    CHECK_EQ(s.origin, INPUTHOST_ORIGIN_PORT);
    inputhost_config_kv(tu.ih, "trigger_threshold", "10000");   // the player's ini wins
    inputhost_setting_get(tu.ih, "trigger_threshold", &s);
    CHECK_EQ(s.i, 10000);
    CHECK_EQ(s.origin, INPUTHOST_ORIGIN_INI);
    inputhost_setting_get(tu.ih, "stick_deadzone", &s);          // the environment wins
    CHECK_EQ(s.i, 20);
    CHECK_EQ(s.origin, INPUTHOST_ORIGIN_ENV);
    inputhost_setting_get(tu.ih, "vibration_strength", &s);      // a player row has no port spelling (NXGLUE_<X> alone)
    CHECK_EQ(s.i, 100);
    CHECK_EQ(s.origin, INPUTHOST_ORIGIN_DEFAULT);
    tu_close();
    unsetenv("NXGLUE_PROFILE");
    unsetenv("PROFQ_VIBRATION_STRENGTH");
    unsetenv("NXGLUE_STICK_DEADZONE");
}
static void t_settings_origins(void) {
    setenv("NXGLUE_STICK_DEADZONE", "20", 1);
    setenv("P_VIBRATION_STRENGTH", "50", 1);   // (a port spelling of a player row: not read)
    setenv("NXGLUE_VIBRATION_STRENGTH", "60", 1);
    tu_open(1);
    InputhostSetting s = {sizeof s};
    CHECK_EQ(inputhost_setting_get(tu.ih, "stick_deadzone", &s), INPUTHOST_OK);
    CHECK_EQ(s.i, 20);
    CHECK_EQ(s.origin, INPUTHOST_ORIGIN_ENV);
    CHECK_EQ(inputhost_setting_set(tu.ih, "stick_deadzone", "5", INPUTHOST_ORIGIN_MENU), (uint64_t)(int64_t)INPUTHOST_E_DENIED);
    inputhost_config_kv(tu.ih, "stick_deadzone", "5");
    inputhost_setting_get(tu.ih, "stick_deadzone", &s);
    CHECK_EQ(s.i, 20);
    inputhost_setting_get(tu.ih, "vibration_strength", &s);
    CHECK_EQ(s.i, 60);   // (NXGLUE_<X> alone: the port spelling P_VIBRATION_STRENGTH=50 is not read)
    CHECK_EQ(inputhost_setting_set(tu.ih, "trigger_threshold", "20000", INPUTHOST_ORIGIN_PORT), INPUTHOST_OK);
    inputhost_config_kv(tu.ih, "trigger_threshold", "10000");
    CHECK_EQ(inputhost_setting_set(tu.ih, "trigger_threshold", "30000", INPUTHOST_ORIGIN_PORT), (uint64_t)(int64_t)INPUTHOST_E_DENIED);
    inputhost_setting_get(tu.ih, "trigger_threshold", &s);
    CHECK_EQ(s.i, 10000);
    CHECK_EQ(s.origin, INPUTHOST_ORIGIN_INI);
    CHECK_EQ(tu.dirty, 0);
    CHECK_EQ(inputhost_setting_set(tu.ih, "vibration", "0", INPUTHOST_ORIGIN_MENU), INPUTHOST_OK);
    CHECK_EQ(tu.dirty, 1);   // (a menu change asks the port to save)
    InputhostSettingInfo info = {sizeof info};
    int n = inputhost_setting_count();
    CHECK(n > 20);
    CHECK_EQ(inputhost_setting_info(0, &info), INPUTHOST_OK);
    CHECK_STR(info.name, "vibration");
    CHECK_EQ(inputhost_setting_info(n, &info), (uint64_t)(int64_t)INPUTHOST_E_LIMIT);
    tu_close();
    unsetenv("NXGLUE_STICK_DEADZONE"), unsetenv("P_VIBRATION_STRENGTH"), unsetenv("NXGLUE_VIBRATION_STRENGTH");
}

// ---- gate (rules 3, 6, 7)
static void t_focus_release_latch(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_TEXT);
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.buttons, 0);
    CHECK_EQ(s.connected, 1);   // (connected but neutral)
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_GAME);
    CHECK_EQ(tu_st().buttons, 0);   // (still held: withheld until released)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    tu_close();
}
static void t_ui_gate_and_menu_keys(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", "1:X:100");
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:no_user_input", "0");
    tu_open_cfg(1, INPUTHOST_CFG_UI_GATE, 1, NULL);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_frame(1);
    inputhost_fake_key(tu.fk, 58, 1);   // F1
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);
    InputhostPadState ui = {sizeof ui};
    inputhost_ui_state(tu.ih, &ui);
    CHECK_EQ(ui.buttons, INPUTHOST_BTN_GUIDE | INPUTHOST_BTN_SOUTH);
    InputhostPadState g = {sizeof g};   // (the menu opened: nothing for the game)
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_MASK_GAME | INPUTHOST_UI_OPEN);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_NORTH);   // (only the script's X passes)
    inputhost_fake_key(tu.fk, 82, 1);   // Up: a menu key while open
    inputhost_ui_state(tu.ih, &ui);
    CHECK(ui.buttons & INPUTHOST_BTN_DPAD_UP);
    // (menu v2: Q / Page Up = L, E / Page Down = R, Space = A, F = Y (peek), R = X (restore defaults))
    static const struct { int key; uint32_t btn; } v2[] = {{20, INPUTHOST_BTN_LSHOULDER}, {75, INPUTHOST_BTN_LSHOULDER},
        {8, INPUTHOST_BTN_RSHOULDER}, {78, INPUTHOST_BTN_RSHOULDER}, {44, INPUTHOST_BTN_EAST}, {9, INPUTHOST_BTN_WEST},
        {21, INPUTHOST_BTN_NORTH}};
    for (size_t i = 0; i < sizeof v2 / sizeof v2[0]; i++) {
        inputhost_fake_key(tu.fk, v2[i].key, 1);
        inputhost_ui_state(tu.ih, &ui);
        CHECK(ui.buttons & v2[i].btn);
        inputhost_fake_key(tu.fk, v2[i].key, 0);
        inputhost_ui_state(tu.ih, &ui);
        CHECK(!(ui.buttons & v2[i].btn) || v2[i].btn == INPUTHOST_BTN_SOUTH);
    }
    inputhost_fake_key(tu.fk, 58, 0);
    inputhost_ui_state(tu.ih, &ui);
    g = ui;   // (the menu closes and hands its whole input back, menu keys included)
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_OPEN);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_NORTH | INPUTHOST_BTN_SOUTH);   // (Up was a menu key: not the game's d-pad)
    inputhost_ui_result(tu.ih, &g, 0);   // (closed: the arrow is the keyboard's d-pad binding again, as in v0.2.1)
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_NORTH | INPUTHOST_BTN_SOUTH | INPUTHOST_BTN_DPAD_UP);
    tu_close();
}

// rule 6b: with focus TEXT (an on-screen keyboard) Return, Escape, Backspace and Delete are text (control characters on
// the text queue, Backspace and Delete repeating), not the menu's A / B; Up / Down stay the UI d-pad and Left / Right
// are the shoulders (the text cursor); typed text queues as before; the game gets nothing, and a key held when focus
// returns is withheld (rule 7)
static void t_text_focus_keys(void) {
    tu_open_cfg(1, INPUTHOST_CFG_UI_GATE, 1, NULL);
    InputhostPadState ui = {sizeof ui};
    InputhostPadState g = {sizeof g};
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_MASK_GAME | INPUTHOST_UI_OPEN);   // (the menu is up too: text wins)
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_TEXT);
    char t[64];
    CHECK_EQ(inputhost_text_next(tu.ih, t, sizeof t), INPUTHOST_E_NO_DEVICE);
    inputhost_fake_key(tu.fk, 40, 1);   // Return
    inputhost_ui_state(tu.ih, &ui);
    CHECK_EQ(ui.buttons & INPUTHOST_BTN_EAST, 0);
    CHECK_EQ(inputhost_text_next(tu.ih, t, sizeof t), INPUTHOST_OK);
    CHECK(!strcmp(t, "\r"));
    inputhost_fake_key(tu.fk, 40, 0);
    inputhost_fake_key(tu.fk, 42, 1);   // Backspace, then two repeats
    inputhost_be_key(tu.ih, 0, 42, 1, 1, 0);
    inputhost_be_key(tu.ih, 0, 42, 1, 1, 0);
    inputhost_ui_state(tu.ih, &ui);
    CHECK_EQ(ui.buttons & INPUTHOST_BTN_SOUTH, 0);
    for (int i = 0; i < 3; i++) { CHECK_EQ(inputhost_text_next(tu.ih, t, sizeof t), INPUTHOST_OK); CHECK(!strcmp(t, "\b")); }
    inputhost_fake_key(tu.fk, 42, 0);
    inputhost_fake_key(tu.fk, 41, 1), inputhost_fake_key(tu.fk, 41, 0);   // Escape
    inputhost_fake_key(tu.fk, 76, 1), inputhost_fake_key(tu.fk, 76, 0);   // Delete
    inputhost_fake_key(tu.fk, 88, 1), inputhost_fake_key(tu.fk, 88, 0);   // keypad Enter
    CHECK_EQ(inputhost_be_text(tu.ih, 0, "\xc3\xa9" "a"), INPUTHOST_OK);       // (an IME's / SDL's text)
    const char *want[4] = {"\x1b", "\x7f", "\r", ("\xc3\xa9" "a")};
    for (int i = 0; i < 4; i++) { CHECK_EQ(inputhost_text_next(tu.ih, t, sizeof t), INPUTHOST_OK); CHECK(!strcmp(t, want[i])); }
    // the menu v2 keys (Space, Q / E, Page Up / Down, F, R) are no UI buttons under text focus (rule 6b)
    {
        static const uint8_t mv2[7] = {44, 20, 8, 75, 78, 9, 21};
        for (int i = 0; i < 7; i++) inputhost_fake_key(tu.fk, mv2[i], 1);
        inputhost_ui_state(tu.ih, &ui);
        CHECK_EQ(ui.buttons, 0);
        for (int i = 0; i < 7; i++) inputhost_fake_key(tu.fk, mv2[i], 0);
    }
    // the arrows
    inputhost_fake_key(tu.fk, 81, 1), inputhost_fake_key(tu.fk, 80, 1);   // Down, Left
    inputhost_ui_state(tu.ih, &ui);
    CHECK_EQ(ui.buttons, INPUTHOST_BTN_DPAD_DOWN | INPUTHOST_BTN_LSHOULDER);
    inputhost_fake_key(tu.fk, 81, 0), inputhost_fake_key(tu.fk, 80, 0), inputhost_fake_key(tu.fk, 79, 1);
    inputhost_ui_state(tu.ih, &ui);
    CHECK_EQ(ui.buttons, INPUTHOST_BTN_RSHOULDER);
    inputhost_fake_key(tu.fk, 79, 0);
    CHECK_EQ(tu_st().buttons, 0);
    // back to the game with Return still held: withheld until released (rule 7); not text any more
    inputhost_fake_key(tu.fk, 40, 1);
    CHECK_EQ(inputhost_text_next(tu.ih, t, sizeof t), INPUTHOST_OK);
    inputhost_ui_result(tu.ih, &g, 0);
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_GAME);
    inputhost_fake_key(tu.fk, 42, 1), inputhost_fake_key(tu.fk, 42, 0);
    CHECK_EQ(inputhost_text_next(tu.ih, t, sizeof t), INPUTHOST_E_NO_DEVICE);
    tu_close();
}

// ---- scripts and inject
static void t_script_grammar(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", "2:A:2,3:STICK_90:1,5:RSTICK_LEFT");
    tu_open(1);
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, 0);
    tu_frame(1);   // frame 2
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    tu_frame(1);   // frame 3
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.buttons, INPUTHOST_BTN_EAST);
    CHECK_EQ(s.ly, 32767);
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, 0);
    tu_frame(1);   // frame 5: default length 10
    CHECK_EQ((int64_t)tu_st().rx, (uint64_t)(int64_t)-32767);
    CHECK(tu_logged("scripted run"));   // (a script blocks user input by default: rule 11)
    tu_close();
}
static void t_inject_frames(void) {
    tu_open(1);
    CHECK_EQ(inputhost_inject(tu.ih, 0, INPUTHOST_BTN_START, 3), INPUTHOST_OK);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_START);
    tu_frame(2);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_START);
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, 0);
    tu_close();
}
static void t_user_input_block(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:host_input", "1:pad:east:5");
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    CHECK_EQ(inputhost_fake_key(tu.fk, 14, 1), (uint64_t)(int64_t)INPUTHOST_E_DENIED);
    CHECK_EQ(tu_st().buttons, 0);
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);   // (the host script's pad, through the bindings: A)
    InputhostFakePad sp = {sizeof sp, 0, 0, INPUTHOST_DEVF_SYNTHETIC, 1, 2, "test pad", NULL, NULL};
    inputhost_fake_pad_add(tu.fk, 2, &sp);
    inputhost_fake_button(tu.fk, 2, INPUTHOST_PADH_SOUTH, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST | INPUTHOST_BTN_SOUTH);   // (synthetic devices are exempt)
    tu_close();
}
// a port value set after create (core/port's warp rule, proposal core-rt/20261206-port-setenv-fields): the devices
// already there follow; the environment still wins
static void t_user_input_block_later(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_NORTH);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 0);
    CHECK_EQ(inputhost_setting_set(tu.ih, "no_user_input", "1", INPUTHOST_ORIGIN_PORT), INPUTHOST_OK);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);
    CHECK_EQ(tu_st().buttons, 0);   // (the pad that was there drives nothing now)
    CHECK(tu_logged("scripted run"));
    tu_close();
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:no_user_input", "0");
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:no_user_input", NULL);
    CHECK_EQ(inputhost_setting_set(tu.ih, "no_user_input", "1", INPUTHOST_ORIGIN_PORT), INPUTHOST_E_DENIED);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_SOUTH);
    tu_close();
}

// ---- state waits: W:<timeout>:log:<regex> (state-waits proposal)
static void tu_append(const char *path, const char *line) {
    FILE *f = fopen(path, "a");
    CHECK(f);
    if (f) fputs(line, f), fclose(f);
}
static void t_script_wait_log(void) {
    char path[256];
    snprintf(path, sizeof path, "%s/game.log", th_tmpdir());
    tu_append(path, "boot: stage 0 ready\n");   // (before the first frame: never read)
    nxglue_debug_setenv("NXGLUE_DEBUG_LOG:script_log", path);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", "2:A:100,W:0:log:stage [0-9]+ ready,3:B:2");
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", NULL), nxglue_debug_setenv("NXGLUE_DEBUG_LOG:script_log", NULL);
    tu_frame(1);   // frame 1: the reader starts at the end of the file
    CHECK_EQ(tu_st().buttons, 0);
    tu_frame(4);   // frames 2..5: A while the wait is open
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    tu_append(path, "[inputhost] script: stage 9 ready\n");   // (the library's own lines never match)
    tu_append(path, "loading stage 7 ready to play");          // (no newline yet: not a line)
    tu_frame(1);   // frame 6
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    tu_append(path, "\n");
    tu_frame(1);   // frame 7: met, its segment starts (A stops, B is 3 frames on)
    CHECK_EQ(tu_st().buttons, 0);
    CHECK(tu_logged("wait 1/1 /stage [0-9]+ ready/ met at frame 7"));
    tu_frame(2);   // frame 9
    CHECK_EQ(tu_st().buttons, 0);
    tu_frame(1);   // frame 10 = +3
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_SOUTH);
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_SOUTH);
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, 0);
    tu_close();
}
static void t_script_wait_timeout_chain(void) {
    char path[256];
    snprintf(path, sizeof path, "%s/game.log", th_tmpdir());
    tu_append(path, "");
    nxglue_debug_setenv("NXGLUE_DEBUG_LOG:script_log", path);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", "W:5:log:never,1:A:1,W:0:log:^one$,W:0:log:^two$,0:X:1");
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", NULL), nxglue_debug_setenv("NXGLUE_DEBUG_LOG:script_log", NULL);
    tu_frame(4);
    CHECK_EQ(tu_st().buttons, 0);
    tu_frame(1);   // frame 5: TIMEOUT (5 frames after frame 0), the next segment starts
    CHECK(tu_logged("wait 1/3 /never/ TIMEOUT at frame 5"));
    tu_frame(1);   // frame 6 = +1
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    tu_append(path, "one\ntwo\n");   // (two waits met by one read, in order)
    tu_frame(1);   // frame 7: both met, X at +0
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_NORTH);
    CHECK(tu_logged("wait 3/3 /^two$/ met at frame 7"));
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, 0);
    tu_close();
}
static void t_host_script_wait_stderr(void) {
    char path[256];
    snprintf(path, sizeof path, "%s/stderr.log", th_tmpdir());
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    CHECK(fd >= 0);
    int saved = dup(2);
    dup2(fd, 2), close(fd);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:host_input", "W:0:log:menu (up|open),2:pad:east:3");
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:host_input", NULL);
    tu_frame(3);
    CHECK_EQ(tu_st().buttons, 0);
    fprintf(stderr, "[ui] menu open\n");
    tu_frame(1);   // frame 4: met
    tu_frame(1);
    CHECK_EQ(tu_st().buttons, 0);
    tu_frame(1);   // frame 6 = +2
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);   // (the host script's pad, through the bindings: A)
    tu_frame(3);
    CHECK_EQ(tu_st().buttons, 0);
    CHECK(tu_logged("log /proc/self/fd/2"));
    dup2(saved, 2), close(saved);
    tu_close();
}
static void t_script_wait_bad_and_no_log(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", "W:x:log:a,W:3:log:(,W:2:log:fine,1:A:1");   // (stderr: the test runner's, not a file)
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:input", NULL);
    tu_frame(1);
    CHECK(tu_logged("not understood"));
    CHECK(tu_logged("(skipped)"));
    CHECK(tu_logged("3 state wait(s)"));
    tu_frame(2);   // frame 3: the two bad waits went at frame 1, fine times out 2 frames on
    CHECK(tu_logged("/fine/ TIMEOUT at frame 3"));
    tu_frame(1);   // frame 4 = +1
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    tu_close();
}

// ---- host script: the nav and rstick forms (port commit 9142363)
static void t_host_script_nav_rstick(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:host_input", "10:nav:OD.A,60:rstick:12000/-8000:5");
    tu_open(1);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:host_input", NULL);
    InputhostPadState ui = {sizeof ui};
    static const uint32_t want[4] = {INPUTHOST_BTN_LSTICK | INPUTHOST_BTN_RSTICK, INPUTHOST_BTN_DPAD_DOWN, 0, INPUTHOST_BTN_EAST};
    for (uint64_t f = 9; f < 44; f++) {
        uint32_t r = inputhost_frame(tu.ih, f);
        inputhost_ui_state(tu.ih, &ui);
        uint32_t w = f >= 10 && f < 42 && (f - 10) % 8 < 4 ? want[(f - 10) / 8] : 0;
        CHECKF(ui.buttons == w, "frame %d: ui buttons %#x, want %#x", (int)f, ui.buttons, w);
        if (f == 10) CHECK(r & INPUTHOST_FRAME_UI_CHANGED);
    }
    inputhost_frame(tu.ih, 60);
    inputhost_ui_state(tu.ih, &ui);
    CHECK_EQ(ui.rx, 12000);
    CHECK_EQ((int64_t)ui.ry, (uint64_t)(int64_t)-8000);
    inputhost_frame(tu.ih, 65);
    inputhost_ui_state(tu.ih, &ui);
    CHECK_EQ(ui.rx, 0);
    tu_close();
}

// ---- rumble (rule 8, 9, the curve amendment)
static int rumble_lo_for(float a) {
    tu.now += 200000000ull;
    tu_rumble(a, 0);
    return tu.last_lo;
}
static void t_rumble_curve_boost(void) {   // the v0.2.1 code, not its comment (M0 finding 4.2)
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    CHECK_EQ(rumble_lo_for(0.015f), 6599);
    CHECK_EQ(rumble_lo_for(0.04f), 10352);
    CHECK_EQ(rumble_lo_for(0.17f), 21700);
    CHECK_EQ(rumble_lo_for(1.0f), 65535);
    CHECK_EQ(rumble_lo_for(3.0f), 65535);
    CHECK_EQ(rumble_lo_for(0.01f), 0);
    CHECK_EQ(tu.last_ms, 0);
    CHECK_EQ(rumble_lo_for(0.5f), 41216);   // (c29: 0.5 -> 41216)
    CHECK_EQ(rumble_lo_for(NAN), 0);
    tu_close();
}
static void t_rumble_curve_presets(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_setting_set(tu.ih, "vibration_curve", "linear", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(rumble_lo_for(0.5f), 32767);
    inputhost_setting_set(tu.ih, "vibration_curve", "strong", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(rumble_lo_for(0.5f), (int)(powf(0.5f, 0.4f) * 65535.0f));
    inputhost_setting_set(tu.ih, "vibration_curve", "custom", INPUTHOST_ORIGIN_MENU);
    inputhost_setting_set(tu.ih, "vibration_curve_exp", "1.0", INPUTHOST_ORIGIN_MENU);
    inputhost_setting_set(tu.ih, "vibration_curve_mix", "100", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(rumble_lo_for(0.25f), 16383);
    inputhost_setting_set(tu.ih, "vibration_curve_exp", "0.01", INPUTHOST_ORIGIN_MENU);   // (clamped to 0.2)
    InputhostSetting s = {sizeof s};
    inputhost_setting_get(tu.ih, "vibration_curve_exp", &s);
    CHECK(fabs(s.f - 0.2) < 1e-6);
    inputhost_setting_set(tu.ih, "vibration_curve", "linear", INPUTHOST_ORIGIN_MENU);
    inputhost_setting_set(tu.ih, "vibration_strength", "200", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(rumble_lo_for(0.25f), 32767);
    CHECK_EQ(rumble_lo_for(0.8f), 65535);   // (gain clamps at 1)
    inputhost_setting_set(tu.ih, "vibration_floor", "0.3", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(rumble_lo_for(0.25f), 0);
    inputhost_setting_set(tu.ih, "vibration", "0", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(rumble_lo_for(0.9f), 0);
    tu_close();
}
static void t_rumble_resend_and_life(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_rumble(0.3f, 0.3f);
    CHECK_EQ(tu.rumbles, 1);
    CHECK_EQ(tu.last_ms, 250);
    tu.now += 50000000ull;
    tu_rumble(0.3f, 0.3f);
    CHECK_EQ(tu.rumbles, 1);   // (the same within 100 ms: not sent)
    tu.now += 60000000ull;
    tu_rumble(0.3f, 0.3f);
    CHECK_EQ(tu.rumbles, 2);
    InputhostRumble side1 = {sizeof side1, 0.6f, 0.1f, 0, 0};
    inputhost_rumble(tu.ih, 0, 1, &side1);
    CHECK(tu.last_lo > tu.last_hi);   // (the stronger side per band)
    CHECK_EQ(inputhost_rumble(tu.ih, 1, 0, &side1), (uint64_t)(int64_t)INPUTHOST_E_NO_PLAYER);
    tu_close();
}
static void t_rumble_stops_on_menu_and_focus(void) {
    tu_open_cfg(1, INPUTHOST_CFG_UI_GATE, 1, NULL);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_rumble(0.5f, 0.5f);
    CHECK(tu.last_lo > 0);
    InputhostPadState g = {sizeof g};
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_MASK_GAME | INPUTHOST_UI_OPEN);
    CHECK_EQ(tu.last_lo, 0);
    CHECK_EQ(tu.last_ms, 0);
    inputhost_ui_result(tu.ih, &g, 0);
    tu.now += 200000000ull;
    tu_rumble(0.5f, 0.5f);
    CHECK(tu.last_lo > 0);
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_NONE);
    CHECK_EQ(tu.last_lo, 0);
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_GAME);
    tu.now += 200000000ull;
    tu_rumble(0.5f, 0.5f);
    CHECK(tu.last_lo > 0);
    inputhost_rumble_stop_all(tu.ih);
    CHECK_EQ(tu.last_lo, 0);
    tu_close();
}
static int dstops(void) { InputhostFakeStats st; inputhost_fake_stats(tu.fk, &st); return st.device_stops; }
static int dstop_pad(void) { InputhostFakeStats st; inputhost_fake_stats(tu.fk, &st); return st.last_stop_pad; }
// Rule 8a (port commit a2e9f9d): stops go again at device level, as the pair (1, 1, 0) (0, 0, 0)
static void t_rumble_stop_resent_300ms(void) {
    tu_open_cfg(1, INPUTHOST_CFG_UI_GATE, 1, NULL);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    int base = dstops();
    tu_rumble(0.5f, 0.5f);
    tu.now += 50000000ull;
    tu_rumble(0, 0);   // (the game's own stop)
    CHECK_EQ(tu.last_lo, 0);
    tu.now += 290000000ull;
    inputhost_frame(tu.ih, 1);
    CHECK_EQ(dstops(), base);          // (not yet)
    tu.now += 20000000ull;
    inputhost_frame(tu.ih, 2);
    CHECK_EQ(dstops(), base + 1);      // (300 ms after the end)
    tu.now += 2000000000ull;
    inputhost_frame(tu.ih, 3);
    CHECK_EQ(dstops(), base + 1);      // (once: nothing nonzero since)
    tu_rumble(0.5f, 0.5f);
    tu.now += 10000000ull;
    tu_rumble(0, 0);
    tu.now += 100000000ull;
    tu_rumble(0.4f, 0.4f);             // (a new value cancels the pending resend)
    tu.now += 250000000ull;
    tu_rumble(0.4f, 0.4f);
    inputhost_frame(tu.ih, 4);
    CHECK_EQ(dstops(), base + 1);
    tu_close();
}
static void t_rumble_stop_silent_500ms(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    int base = dstops();
    tu_rumble(0.5f, 0.5f);             // (and the game never calls again)
    tu.now += 400000000ull;
    inputhost_frame(tu.ih, 1);
    CHECK_EQ(dstops(), base);
    tu.now += 150000000ull;
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_GAME);   // (the tick also runs from the focus call: no frame needed)
    CHECK_EQ(dstops(), base + 1);
    tu.now += 10000000ull;
    tu_rumble(0.5f, 0.5f);             // (the same value right after: sent anew, the device was stopped)
    CHECK(tu.last_lo > 0);
    tu_close();
}
static void t_rumble_stop_menu_focus_device_level(void) {
    tu_open_cfg(1, INPUTHOST_CFG_UI_GATE, 1, NULL);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    int base = dstops();
    InputhostPadState g = {sizeof g};
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_MASK_GAME | INPUTHOST_UI_OPEN);
    CHECK_EQ(dstops(), base);          // (nothing was sent: nothing to stop)
    inputhost_ui_result(tu.ih, &g, 0);
    tu_rumble(0.5f, 0.5f);
    tu.now += 20000000ull;
    tu_rumble(0, 0);                   // (stopped by the game just now: the resend is still pending)
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_MASK_GAME | INPUTHOST_UI_OPEN);
    CHECK_EQ(dstops(), base + 1);      // (the menu opening sends it now)
    tu.now += 400000000ull;
    inputhost_frame(tu.ih, 1);
    CHECK_EQ(dstops(), base + 1);      // (and not a second time)
    tu_rumble(0.9f, 0.9f);             // (menu open: the game's values stay 0)
    CHECK_EQ(tu.last_lo, 0);
    inputhost_ui_result(tu.ih, &g, 0);
    tu.now += 200000000ull;
    tu_rumble(0.5f, 0.5f);
    inputhost_focus_set(tu.ih, INPUTHOST_FOCUS_NONE);
    CHECK_EQ(tu.last_lo, 0);
    CHECK_EQ(dstops(), base + 2);      // (focus loss while buzzing: the plain stop and the device-level one)
    tu_close();
}
static void t_rumble_stop_on_add_remove_destroy(void) {
    tu_open(1);
    int base = dstops();
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    CHECK_EQ(dstops(), base + 1);      // (a pad left buzzing by an earlier run stops when it is added)
    CHECK_EQ(dstop_pad(), 1);
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    CHECK_EQ(dstops(), base + 2);
    CHECK_EQ(dstop_pad(), 2);
    tu_rumble(0.5f, 0.5f);
    inputhost_fake_pad_remove(tu.fk, 1);
    CHECK_EQ(dstops(), base + 3);      // (before the close)
    CHECK_EQ(dstop_pad(), 1);
    InputhostFakeStats st;
    inputhost_fake_stats(tu.fk, &st);
    CHECK_EQ(st.rumble_bad, 0);        // (never on a closed pad)
    tu_pad(3, INPUTHOST_FAMILY_XBOX, "s3");
    int before = dstops();
    inputhost_rumble_stop_all(tu.ih);  // (quit / fatal path of a port: every pad, whether or not anything was sent)
    CHECK_EQ(dstops(), before + 2);
    tu_close();
}
// Rule 8b (merveilles gaps item 4): after stop-all (quit / fatal) the game's rumble sends during the teardown stay zero
static void t_rumble_off_after_stop_all(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu.now += 200000000ull;
    tu_rumble(0.5f, 0.5f);
    CHECK(tu.last_lo > 0);
    inputhost_rumble_stop_all(tu.ih);
    CHECK_EQ(tu.last_lo, 0);
    tu.now += 200000000ull;
    tu_rumble(0.7f, 0.7f);             // (a vibration send in the window before the teardown)
    CHECK_EQ(tu.last_lo, 0);
    CHECK_EQ(tu.last_hi, 0);
    tu.now += 400000000ull;
    inputhost_frame(tu.ih, 1);
    CHECK_EQ(tu.last_lo, 0);
    tu_close();
}
static void *race_thread(void *a) { (void)a; tu_rumble(0.5f, 0.5f); return NULL; }
static void t_rumble_close_race(void) {   // b01: a close waits for a rumble call in flight (device lock)
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_race_arm(tu.fk, 1, 500);
    pthread_t t;
    pthread_create(&t, NULL, race_thread, NULL);
    CHECK(inputhost_fake_race_entered(tu.fk, 1000));
    inputhost_fake_pad_remove(tu.fk, 1);
    pthread_join(t, NULL);
    InputhostFakeStats st;
    inputhost_fake_stats(tu.fk, &st);
    CHECK_EQ(st.rumble_calls, 1);
    CHECK_EQ(st.rumble_bad, 0);
    tu_close();
}

// ---- players (policy single, 7.4.1)
static void t_single_every_pad_drives(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    inputhost_fake_button(tu.fk, 2, INPUTHOST_PADH_EAST, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    CHECK_EQ(tu_st().family, INPUTHOST_FAMILY_PLAYSTATION);   // (the last used owns family)
    tu_rumble(0.5f, 0);
    CHECK_EQ(tu.last_pad, 2);   // (and rumble)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST | INPUTHOST_BTN_SOUTH);
    CHECK_EQ(tu_st().family, INPUTHOST_FAMILY_XBOX);
    tu_close();
}
static void t_removed_while_held_never_keyboard_only(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    tu_pad(3, INPUTHOST_FAMILY_NINTENDO, "s3");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, 30000);
    inputhost_fake_pad_remove(tu.fk, 1);
    InputhostPlayerState s = tu_st();
    CHECK_EQ(s.buttons, 0);   // (released, not stuck)
    CHECK_EQ(s.lx, 0);
    inputhost_fake_pad_remove(tu.fk, 2);
    inputhost_fake_button(tu.fk, 3, INPUTHOST_PADH_EAST, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);
    InputhostPlayerInfo pi = {sizeof pi};
    inputhost_player_info(tu.ih, 0, &pi);
    CHECK_EQ(pi.device_id, inputhost_fake_device_id(tu.fk, 3));
    CHECK_EQ(pi.device_count, 1);
    inputhost_fake_pad_remove(tu.fk, 3);
    inputhost_player_info(tu.ih, 0, &pi);
    CHECK_STR(pi.name, "Keyboard");
    CHECK_EQ(tu_st().connected, 1);   // (the keyboard still drives player 1)
    CHECK(tu_logged("keyboard only"));
    tu_close();
}
static void t_noisy_stick_cannot_take_over(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    inputhost_fake_axis(tu.fk, 2, INPUTHOST_AXIS_LX, 2000);   // (inside the 10 % deadzone)
    CHECK_EQ(tu_st().family, INPUTHOST_FAMILY_XBOX);
    inputhost_fake_axis(tu.fk, 2, INPUTHOST_AXIS_LX, 9000);
    CHECK_EQ(tu_st().family, INPUTHOST_FAMILY_PLAYSTATION);
    tu_close();
}
static void t_assign_log_leds_events(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_NINTENDO, "s1");
    CHECK(tu_logged("[inputhost] assign added: player 1 <- Fake pad"));
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 0);
    inputhost_fake_pad_remove(tu.fk, 1);
    tu_pad(2, INPUTHOST_FAMILY_NINTENDO, "s2");
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 0);   // (the indicator follows the slot)
    CHECK(tu_logged("[inputhost] assign removed"));
    CHECK(tu.notified & INPUTHOST_EV_DEVICE_ADDED);
    InputhostEvent e = {sizeof e};
    int added = 0, removed = 0, changed = 0;
    while (inputhost_event_next(tu.ih, &e)) {
        added += e.type == INPUTHOST_EV_DEVICE_ADDED, removed += e.type == INPUTHOST_EV_DEVICE_REMOVED;
        changed += e.type == INPUTHOST_EV_PLAYER_CHANGED;
    }
    CHECK_EQ(added, 2);
    CHECK_EQ(removed, 1);
    CHECK_EQ(changed, 3);   // (pad 1, keyboard only, pad 2)
    inputhost_setting_set(tu.ih, "player_leds", "0", INPUTHOST_ORIGIN_MENU);
    tu_pad(3, INPUTHOST_FAMILY_NINTENDO, "s3");
    CHECK_EQ(inputhost_fake_index(tu.fk, 3), -1);
    tu_close();
}
static void t_players_out_of_range(void) {
    tu_open_cfg(1, 0, 2, NULL);
    InputhostPlayerState s = {sizeof s};
    s.buttons = 77;
    CHECK_EQ(inputhost_player_state(tu.ih, 2, &s), (uint64_t)(int64_t)INPUTHOST_E_NO_PLAYER);
    CHECK_EQ(s.buttons, 0);
    CHECK_EQ(s.size, sizeof s);
    CHECK_EQ(inputhost_player_state(tu.ih, 1, &s), INPUTHOST_OK);
    CHECK_EQ(s.connected, 0);   // (M1: only player 1 is driven)
    int g = -1;
    CHECK_EQ(inputhost_players_request(tu.ih, 1, 4, &g), INPUTHOST_OK);
    CHECK_EQ(g, 1);
    tu_close();
}

// ---- players (policy multi, r8)
static void tu_open_multi(uint32_t players) {
    setenv("NXGLUE_PLAYERS", "multi", 1);
    tu_open_cfg(1, 0, players, "P_");
    unsetenv("NXGLUE_PLAYERS");
}
static InputhostPlayerState tu_stp(int p) {
    InputhostPlayerState s = {sizeof s};
    CHECK_EQ(inputhost_player_state(tu.ih, p, &s), INPUTHOST_OK);
    return s;
}
static void tu_press(uint32_t pad, int code) {   // a press and its release
    inputhost_fake_button(tu.fk, pad, code, 1);
    inputhost_fake_button(tu.fk, pad, code, 0);
}
static int tu_events(uint32_t type, int player) {
    InputhostEvent e = {sizeof e};
    int n = 0;
    while (inputhost_event_next(tu.ih, &e)) n += e.type == type && (player < 0 || e.player == player);
    return n;
}
static void t_multi_slots_hotplug(void) {
    tu_open_multi(4);
    CHECK(tu_logged("policy multi"));
    CHECK_EQ(tu_stp(1).connected, 0);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    tu_pad(3, INPUTHOST_FAMILY_NINTENDO, "s3");
    CHECK(tu_logged("assign added: player 2 <- Fake pad"));
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 0);   // (rule 19: the indicator shows the player)
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 1);
    CHECK_EQ(inputhost_fake_index(tu.fk, 3), 2);
    CHECK_EQ(tu_stp(1).connected, 1);
    CHECK_EQ(tu_stp(1).family, INPUTHOST_FAMILY_PLAYSTATION);
    CHECK_EQ(tu_stp(3).connected, 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);   // (player 1 in use: no swap below)
    inputhost_fake_button(tu.fk, 2, INPUTHOST_PADH_SOUTH, 1);
    CHECK_EQ(tu_stp(0).buttons, INPUTHOST_BTN_EAST);
    CHECK_EQ(tu_stp(1).buttons, INPUTHOST_BTN_SOUTH);
    CHECK_EQ(tu_stp(2).buttons, 0);
    InputhostPlayerInfo pi = {sizeof pi};
    CHECK_EQ(inputhost_player_info(tu.ih, 1, &pi), INPUTHOST_OK);
    CHECK_EQ(pi.device_id, inputhost_fake_device_id(tu.fk, 2));
    CHECK_EQ(pi.device_count, 1);
    CHECK_EQ(pi.family, INPUTHOST_FAMILY_PLAYSTATION);
    inputhost_fake_key(tu.fk, 14, 1);   // (the keyboard drives player 1 only: K = A)
    CHECK_EQ(tu_stp(0).buttons, INPUTHOST_BTN_EAST);
    CHECK_EQ(tu_stp(1).buttons, INPUTHOST_BTN_SOUTH);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 0);
    CHECK_EQ(tu_stp(0).buttons, INPUTHOST_BTN_EAST);
    inputhost_fake_key(tu.fk, 14, 0);
    tu.now += 2000000000ull;
    tu_press(3, INPUTHOST_PADH_WEST);   // (player 3 used last)
    inputhost_fake_pad_remove(tu.fk, 1);   // player 1 empties: the most recently used pad moves in
    CHECK_EQ(inputhost_fake_index(tu.fk, 3), 0);
    CHECK_EQ(tu_stp(0).family, INPUTHOST_FAMILY_NINTENDO);
    CHECK_EQ(tu_stp(2).connected, 0);
    CHECK_EQ(tu_stp(1).buttons, INPUTHOST_BTN_SOUTH);   // (player 2 keeps its pad, held)
    tu_pad(4, INPUTHOST_FAMILY_XBOX, "s4");   // the lowest free player
    CHECK_EQ(inputhost_fake_index(tu.fk, 4), 2);
    inputhost_fake_pad_remove(tu.fk, 2);
    inputhost_fake_pad_remove(tu.fk, 3);
    CHECK_EQ(inputhost_fake_index(tu.fk, 4), 0);   // (never keyboard-only while a pad is there)
    inputhost_fake_pad_remove(tu.fk, 4);
    CHECK_EQ(tu_stp(0).connected, 1);
    CHECK(tu_logged("player 1 <- keyboard only"));
    tu_close();
}
static void t_multi_waiting_pad_and_request(void) {
    tu_open_multi(2);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    int g = -1;
    CHECK_EQ(inputhost_players_request(tu.ih, 1, 4, &g), INPUTHOST_OK);
    CHECK_EQ(g, 1);
    CHECK_EQ(inputhost_players_request(tu.ih, 2, 4, &g), INPUTHOST_OK);
    CHECK_EQ(g, 2);   // (at least min)
    tu_pad(2, INPUTHOST_FAMILY_XBOX, "s2");
    tu_pad(3, INPUTHOST_FAMILY_PLAYSTATION, "s3");   // (past the last player: waits)
    CHECK(tu_logged("waits, every player has a pad"));
    CHECK_EQ(inputhost_fake_index(tu.fk, 3), -1);
    inputhost_fake_button(tu.fk, 3, INPUTHOST_PADH_EAST, 1);
    CHECK_EQ(tu_stp(0).buttons, 0);
    CHECK_EQ(tu_stp(1).buttons, 0);
    CHECK_EQ(inputhost_players_request(tu.ih, 1, 8, &g), INPUTHOST_OK);
    CHECK_EQ(g, 2);   // (clamped to max_players)
    CHECK_EQ(inputhost_players_request(tu.ih, 1, 1, &g), INPUTHOST_OK);
    CHECK_EQ(g, 1);
    inputhost_fake_pad_remove(tu.fk, 2);   // the waiting pad takes the free player
    CHECK_EQ(inputhost_fake_index(tu.fk, 3), 1);
    CHECK_EQ(tu_stp(1).buttons, INPUTHOST_BTN_EAST);
    CHECK_EQ(tu_stp(1).family, INPUTHOST_FAMILY_PLAYSTATION);
    tu_close();
}
static void t_multi_bindings_rumble_per_player(void) {
    tu_open_multi(4);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_XBOX, "s2");
    CHECK_EQ(inputhost_bind_set(tu.ih, 1, INPUTHOST_DEV_PAD, SW_A, INPUTHOST_PADH_SOUTH), INPUTHOST_OK);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);
    inputhost_fake_button(tu.fk, 2, INPUTHOST_PADH_SOUTH, 1);
    CHECK_EQ(tu_stp(0).buttons, INPUTHOST_BTN_SOUTH);   // (player 1: the default B)
    CHECK_EQ(tu_stp(1).buttons, INPUTHOST_BTN_EAST);    // (player 2: its own binding, A)
    CHECK_STR(inputhost_label(tu.ih, 1, SW_A), "A");
    CHECK_STR(inputhost_label(tu.ih, 2, SW_A), "K");   // (player 3: no pad)
    InputhostRumble r = {sizeof r, 0.5f, 0, 160, 320};
    CHECK_EQ(inputhost_rumble(tu.ih, 1, 0, &r), INPUTHOST_OK);
    CHECK_EQ(tu.last_pad, 2);
    CHECK(tu.last_lo > 0);
    CHECK_EQ(tu.last_ms, 250);
    tu_rumble(0.3f, 0);
    CHECK_EQ(tu.last_pad, 1);
    InputhostFakeStats st;
    inputhost_fake_stats(tu.fk, &st);
    int stops = st.device_stops;
    tu.now += 600000000ull;   // (port silent 500 ms: both players' stops at device level)
    tu_frame(1);
    inputhost_fake_stats(tu.fk, &st);
    CHECK_EQ(st.device_stops, stops + 2);
    CHECK_EQ(inputhost_rumble(tu.ih, 2, 0, &r), INPUTHOST_OK);   // (player 3 has no pad: nothing sent)
    CHECK_EQ(tu.last_pad, 1);
    tu_close();
}
static void t_multi_p1_follows_controller(void) {
    tu_open_multi(4);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    tu_events(0, -1);   // (drain)
    InputhostRumble r = {sizeof r, 0.5f, 0, 160, 320};
    inputhost_rumble(tu.ih, 0, 0, &r);   // (player 1's motors run on pad 1)
    CHECK_EQ(tu.last_pad, 1);
    tu_press(2, INPUTHOST_PADH_EAST);   // player 1 untouched: pad 2 becomes player 1 at once
    CHECK(tu_logged("player 1 follows the controller in use"));
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 0);
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 1);   // (the replaced pad takes its number)
    CHECK_EQ(tu.last_lo, 0);   // (the old pad's motors stopped)
    CHECK_EQ(tu_stp(0).family, INPUTHOST_FAMILY_PLAYSTATION);
    CHECK_EQ(tu_stp(1).family, INPUTHOST_FAMILY_XBOX);
    int changed = 0, fam = 0;
    InputhostEvent e = {sizeof e};
    while (inputhost_event_next(tu.ih, &e)) changed += e.type == INPUTHOST_EV_PLAYER_CHANGED, fam += e.type == INPUTHOST_EV_FAMILY_CHANGED;
    CHECK_EQ(changed, 2);
    CHECK_EQ(fam, 2);
    tu.now += 5000000000ull;
    tu_press(1, INPUTHOST_PADH_EAST);   // player 1 in use (5 s ago): no swap
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 0);
    tu.now += 31000000000ull;
    tu_press(1, INPUTHOST_PADH_EAST);   // player 1 idle 36 s, no other player in use: swap
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 0);
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 1);
    tu_close();
}
static void t_multi_no_swap_in_coop(void) {
    tu_open_multi(4);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_XBOX, "s2");
    tu_press(1, INPUTHOST_PADH_EAST);
    tu.now += 500000000ull;
    tu_press(2, INPUTHOST_PADH_EAST);   // two players within 1 s: local co-op
    CHECK(tu_logged("local co-op"));
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 0);
    tu.now += 40000000000ull;
    tu_press(2, INPUTHOST_PADH_EAST);   // (player 1 idle 40 s: still no swap)
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 0);
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 1);
    tu_close();
    tu_open_multi(4);   // the game granted 2 players: co-op from the start
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_XBOX, "s2");
    int g = 0;
    inputhost_players_request(tu.ih, 1, 4, &g);
    CHECK_EQ(g, 2);
    tu_press(2, INPUTHOST_PADH_EAST);
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 1);
    tu_close();
}
static void t_multi_assign_swap(void) {
    tu_open_multi(4);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_pad(2, INPUTHOST_FAMILY_PLAYSTATION, "s2");
    uint32_t d2 = inputhost_fake_device_id(tu.fk, 2);
    CHECK_EQ(inputhost_assign(tu.ih, 3, d2), INPUTHOST_OK);   // (to a free player)
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 3);
    CHECK_EQ(tu_stp(1).connected, 0);
    CHECK_EQ(inputhost_assign(tu.ih, 0, d2), INPUTHOST_OK);   // (player 1's pad takes player 4)
    CHECK_EQ(inputhost_fake_index(tu.fk, 2), 0);
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 3);
    CHECK_EQ(inputhost_swap(tu.ih, 0, 3), INPUTHOST_OK);
    CHECK_EQ(inputhost_fake_index(tu.fk, 1), 0);
    CHECK_EQ(inputhost_assign(tu.ih, 0, 999), (uint64_t)(int64_t)INPUTHOST_E_NO_DEVICE);
    CHECK_EQ(inputhost_swap(tu.ih, 0, 4), (uint64_t)(int64_t)INPUTHOST_E_NO_PLAYER);
    tu_close();
}

// ---- capture
static void t_capture_swap_cancel_timeout(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    CHECK_EQ(inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, 5000), INPUTHOST_OK);
    CHECK_EQ(inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_PAD, SW_B, 5000), (uint64_t)(int64_t)INPUTHOST_E_BUSY);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_GUIDE, 1);   // (Guide is the menu's: ignored)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    CHECK(inputhost_be_consumed(tu.ih));
    InputhostCapture c = {sizeof c};
    inputhost_capture_status(tu.ih, &c);
    CHECK_EQ(c.state, INPUTHOST_CAPTURE_SWAPPED);
    CHECK_EQ(c.other, SW_X);
    CHECK_EQ(tu.dirty, 1);
    CHECK_EQ(tu_st().buttons, 0);   // (the press that bound it does not reach the game)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_EAST);   // (logical A)
    inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, SW_A, 5000);
    inputhost_fake_key(tu.fk, 41, 1);
    inputhost_capture_status(tu.ih, &c);
    CHECK_EQ(c.state, INPUTHOST_CAPTURE_CANCELLED);
    inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_KEYBOARD, SW_A, 1000);
    tu.now += 1100000000ull;
    inputhost_capture_status(tu.ih, &c);
    CHECK_EQ(c.state, INPUTHOST_CAPTURE_TIMEOUT);
    CHECK_EQ(inputhost_capture_begin(tu.ih, 0, INPUTHOST_DEV_PAD, 16 /* ls_up: keyboard only */, 0), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    tu_close();
}
static void t_labels_follow_family_and_binding(void) {
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_PLAYSTATION, "s1");
    CHECK_STR(inputhost_label(tu.ih, 0, SW_A), "Circle");
    inputhost_fake_pad_remove(tu.fk, 1);
    CHECK_STR(inputhost_label(tu.ih, 0, SW_A), "K");   // (keyboard only)
    tu_pad(2, INPUTHOST_FAMILY_XBOX, "s2");
    CHECK_STR(inputhost_label(tu.ih, 0, SW_A), "B");
    inputhost_bind_set(tu.ih, 0, INPUTHOST_DEV_PAD, SW_A, INPUTHOST_PADH_SOUTH);
    CHECK_STR(inputhost_label(tu.ih, 0, SW_A), "A");
    nxglue_debug_setenv("NXGLUE_DEBUG_FACT:pad_type", "ps");
    tu_close();
    tu_open(1);
    CHECK_EQ(tu_st().family, INPUTHOST_FAMILY_PLAYSTATION);
    tu_close();
}
static void t_key_and_pad_names(void) {
    CHECK_EQ(inputhost_key_from_name("keypad 0"), 98);
    CHECK_STR(inputhost_key_name(40), "Return");
    CHECK_STR(inputhost_key_name(229), "Right Shift");
    CHECK(inputhost_key_name(0) == NULL);
    CHECK_EQ(inputhost_pad_from_name("rtrigger"), INPUTHOST_PADH_RTRIGGER);
    CHECK_STR(inputhost_pad_name(INPUTHOST_PADH_DPAD_LEFT), "dpad_left");
    CHECK_STR(inputhost_pad_label(INPUTHOST_PADH_SOUTH, INPUTHOST_FAMILY_GENERIC), "B");
}

// ---- contract mechanics
static void t_callbacks_outside_locks_and_version_logged(void) {
    tu_open(1);
    CHECK(tu_logged(inputhost_version_string()));
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    tu_rumble(0.5f, 0.5f);
    inputhost_setting_set(tu.ih, "log_rumble", "1", INPUTHOST_ORIGIN_PORT);
    tu_close();   // (checks tu.locked_cb == 0)
}
static void t_unsupported_logs_once(void) {
    tu_open(1);
    // (touch_state is built since r11, proposal 20261214-screen-touch: light is the unbuilt call checked here)
    CHECK_EQ(inputhost_light(tu.ih, 0, 1, 2, 3), (uint64_t)(int64_t)INPUTHOST_E_NOT_SUPPORTED);
    CHECK_EQ(inputhost_light(tu.ih, 0, 1, 2, 3), (uint64_t)(int64_t)INPUTHOST_E_NOT_SUPPORTED);
    const char *a = strstr(tu.log, "light (M5)");
    CHECK(a && !strstr(a + 1, "light (M5)"));
    CHECK_EQ(inputhost_assign(tu.ih, 0, 1), (uint64_t)(int64_t)INPUTHOST_E_NOT_SUPPORTED);
    tu_close();
}
static void t_two_instances(void) {
    tu_open(1);
    InputhostInstance *a = tu.ih;
    InputhostHost h = {sizeof h, NXGLUE_ABI};
    InputhostConfig c = {sizeof c, NXGLUE_ABI, &h, &inputhost_switch_layout, 1, NULL, 0, 0};
    InputhostInstance *b = NULL;
    CHECK_EQ(inputhost_create(&c, &b), INPUTHOST_OK);
    inputhost_inject(a, 0, INPUTHOST_BTN_SOUTH, 5);
    InputhostPlayerState s = {sizeof s};
    inputhost_player_state(b, 0, &s);
    CHECK_EQ(s.buttons, 0);
    CHECK_EQ(tu_st().buttons, INPUTHOST_BTN_SOUTH);
    inputhost_destroy(b);
    tu_close();
}
static _Atomic int stop_writer;
static void *writer(void *a) {
    (void)a;
    for (int i = 0; !stop_writer; i++) {
        inputhost_inject(tu.ih, 0, (i & 1) ? 0x00FFu : 0xFF00u, 1000);
    }
    return NULL;
}
static void t_state_reads_never_torn(void) {   // rule 1: a reader on another thread sees whole states
    tu_open(1);
    pthread_t t;
    pthread_create(&t, NULL, writer, NULL);
    int torn = 0;
    for (int i = 0; i < 200000; i++) {
        InputhostPlayerState s = tu_st();
        if (s.buttons != 0 && s.buttons != 0x00FFu && s.buttons != 0xFF00u) torn++;
    }
    stop_writer = 1;
    pthread_join(t, NULL);
    CHECK_EQ(torn, 0);
    tu_close();
}
static void t_record_then_replay(void) {
    char path[300];
    snprintf(path, sizeof path, "%s/rec.trace", th_tmpdir());
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:record", path);
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LX, -20000);
    tu_frame(1);
    InputhostPlayerState want = tu_st();
    tu_close();
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:record", NULL);
    FILE *f = fopen(path, "r");
    CHECK(f);
    static char text[8192];
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    CHECKF(strstr(text, "btn 1 3 1"), "trace:\n%s", text);
    tu_open(1);
    InputhostReplay *r = inputhost_replay_open(tu.ih, text);
    CHECK(r);
    uint64_t t = 0;
    CHECK_EQ(inputhost_replay_step(r, &t), 1);
    InputhostPlayerState got = tu_st();
    CHECK_EQ(got.buttons, want.buttons);
    CHECK_EQ(got.lx, want.lx);
    CHECK_EQ((uint64_t)inputhost_replay_step(r, &t), (uint64_t)-1);
    inputhost_replay_close(r);
    CHECK(inputhost_replay_open(tu.ih, "nonsense") == NULL);
    tu_close();
}

// ---- motion and the pointer (M2)
static uint32_t tu_gyro_pad(uint32_t id) {
    InputhostFakePad p = {sizeof p, INPUTHOST_FAMILY_PLAYSTATION, INPUTHOST_CAP_RUMBLE | INPUTHOST_CAP_GYRO | INPUTHOST_CAP_ACCEL, 0,
                          0x054c, 0x0ce6, "Fake gyro pad", "g1", NULL};
    uint32_t dev = inputhost_fake_pad_add(tu.fk, id, &p);
    CHECK(dev);
    inputhost_fake_button(tu.fk, id, INPUTHOST_PADH_NORTH, 1), inputhost_fake_button(tu.fk, id, INPUTHOST_PADH_NORTH, 0);   // (used: owns the slot)
    return dev;
}
static void t_motion_readings_keep_their_time(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_gyro_pad(1);
    InputhostMotionSample s[16];
    int n = -1;
    float g[3] = {0.1f, 0, 0};
    inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, g);
    tu.now += 5000000ull;
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 0, 0, s, 16, &n), INPUTHOST_OK);
    CHECK_EQ(n, 1);
    CHECK(s[0].gyro[0] == 0.1f && (s[0].flags & INPUTHOST_MOTION_CONNECTED) && !(s[0].flags & INPUTHOST_MOTION_STALE));
    uint64_t seq = s[0].seq;
    for (int i = 2; i <= 9; i++) {   // 8 readings 5 ms apart, read late in one go
        g[0] = 0.1f * (float)i;
        inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, g);
        tu.now += 5000000ull;
    }
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 0, seq, s, 16, &n), INPUTHOST_OK);
    CHECK_EQ(n, 8);
    for (int i = 0; i < 8; i++) CHECKF(s[i].gyro[0] == 0.1f * (float)(9 - i), "sample %d: %f", i, (double)s[i].gyro[0]);
    CHECK_EQ(s[0].seq, seq + 8);
    CHECK_EQ(s[0].t_ns - s[1].t_ns, 5000000ull);
    uint64_t slots, held, stale;
    inputhost_test_motion_stats(tu.ih, &slots, &held, &stale);
    CHECK_EQ(slots, 9);
    CHECK_EQ(held, 0);
    CHECK_EQ(stale, 0);
    // a stalled source: zero angular velocity flagged stale, never the old reading again (rule 20)
    tu.now += 150000000ull;
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 0, 0, s, 4, &n), INPUTHOST_OK);
    CHECK_EQ(n, 4);
    CHECK((s[0].flags & INPUTHOST_MOTION_STALE) && s[0].gyro[0] == 0);
    // out of range and bad arguments
    CHECK_EQ(inputhost_motion_read(tu.ih, 9, 0, 0, s, 4, &n), (uint64_t)(int64_t)INPUTHOST_E_NO_PLAYER);
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 0, 0, NULL, 4, &n), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    tu_close();
}
static void t_pointer_stick_is_not_the_games(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_setting_set(tu.ih, "pointer_stick", "right", INPUTHOST_ORIGIN_PORT);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    InputhostPlayerState st = tu_st();
    CHECK_EQ(st.rx, 0);   // (auto, no gyro: the right stick is the pointer's)
    InputhostPointer p = {sizeof p};
    CHECK_EQ(inputhost_pointer_state(tu.ih, 0, &p), INPUTHOST_OK);
    CHECK_EQ(p.source, 2);
    InputhostMotionSample s[4];
    int n = 0;
    tu.now += 20000000ull;
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 0, 0, s, 4, &n), INPUTHOST_OK);
    CHECK(n >= 1 && (s[0].flags & INPUTHOST_MOTION_VIRTUAL) && s[0].gyro[2] < 0 && s[0].gyro[0] == 0);   // stick right = yaw right
    inputhost_setting_set(tu.ih, "pointer_source", "off", INPUTHOST_ORIGIN_MENU);
    st = tu_st();
    CHECK_EQ(st.rx, 32767);   // (off: the stick is the game's again, at once)
    // the modifier (default ZL): the game sees neither it nor the right stick; the recentre control becomes the game's
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 32767);
    st = tu_st();
    CHECK(!(st.buttons & INPUTHOST_BTN_LTRIGGER) && st.rx == 0);
    CHECK_EQ(inputhost_pointer_state(tu.ih, 0, &p), INPUTHOST_OK);
    CHECK_EQ(p.modifier, 1);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 0);
    inputhost_setting_set(tu.ih, "pointer_recenter", "x", INPUTHOST_ORIGIN_MENU);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    st = tu_st();
    CHECK((st.buttons & INPUTHOST_BTN_RSTICK) && !(st.buttons & INPUTHOST_BTN_NORTH));
    tu_close();
    // without INPUTHOST_CFG_POINTER nothing is rewritten
    tu_open(1);
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767), inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 32767);
    st = tu_st();
    CHECK(st.rx == 32767 && (st.buttons & INPUTHOST_BTN_LTRIGGER));
    tu_close();
}
static void t_pointer_hides_after_idle(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_setting_set(tu.ih, "pointer_hide", "1", INPUTHOST_ORIGIN_PORT);
    InputhostMotionSample s[2];
    int n = 0;
    tu.now += 5000000ull;
    inputhost_motion_read(tu.ih, 0, 0, 0, s, 1, &n);
    CHECK(n == 1 && !(s[0].flags & INPUTHOST_MOTION_HIDDEN));
    tu.now += 1500000000ull;
    inputhost_motion_read(tu.ih, 0, 0, 0, s, 1, &n);
    CHECK(n == 1 && (s[0].flags & INPUTHOST_MOTION_HIDDEN));
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RT, 32767);   // (an activity button of the port's config)
    tu.now += 5000000ull;
    inputhost_motion_read(tu.ih, 0, 0, 0, s, 1, &n);
    CHECK(n == 1 && !(s[0].flags & INPUTHOST_MOTION_HIDDEN));
    tu_close();
}

// ---- gestures on buttons (proposal input-host/20261202-virtual-motion)
static int tu_motion(InputhostMotionSample *s, int cap, uint64_t after) {
    int n = 0;
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 0, after, s, cap, &n), INPUTHOST_OK);
    return n;
}
static void t_motion_gestures_flick_shake_tilt(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_setting_set(tu.ih, "pointer_source", "off", INPUTHOST_ORIGIN_PORT);
    inputhost_setting_set(tu.ih, "motion_flick_forward", "a", INPUTHOST_ORIGIN_PORT);
    inputhost_setting_set(tu.ih, "motion_shake", "b", INPUTHOST_ORIGIN_PORT);
    InputhostMotionSample s[64];
    tu.now += 5000000ull;
    int n = tu_motion(s, 1, 0);
    CHECK(n == 1 && s[0].accel[2] == 1.0f && s[0].gyro[0] == 0 && !(s[0].flags & INPUTHOST_MOTION_VIRTUAL));
    // motion_buttons 0 (default): a bound control makes nothing
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    InputhostPlayerState st = tu_st();
    CHECK(st.buttons & INPUTHOST_BTN_EAST);   // (the game still sees the control)
    tu.now += 50000000ull;
    n = tu_motion(s, 10, 0);
    for (int i = 0; i < n; i++) CHECK(s[i].gyro[0] == 0 && s[i].accel[1] == 0 && !(s[i].flags & INPUTHOST_MOTION_VIRTUAL));
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 0);
    st = tu_st();
    // on: one flick forward per press, out (pitch down, push away) and back to where it started
    inputhost_setting_set(tu.ih, "motion_buttons", "1", INPUTHOST_ORIGIN_MENU);
    tu.now += 5000000ull;
    uint64_t seq = s[0].seq;
    n = tu_motion(s, 64, 0), seq = s[0].seq;
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 1);
    st = tu_st();
    tu.now += 50000000ull;
    n = tu_motion(s, 64, seq);
    CHECK(n == 10);
    float wmin = 0, amax = 0;
    for (int i = 0; i < n; i++) {
        CHECK(s[i].flags & INPUTHOST_MOTION_VIRTUAL);
        wmin = s[i].gyro[0] < wmin ? s[i].gyro[0] : wmin, amax = s[i].accel[1] > amax ? s[i].accel[1] : amax;
    }
    CHECKF(wmin < -2.9f && amax > 2.0f, "flick peak %f turns/s, push %f G", (double)wmin, (double)amax);
    for (int i = 0; i < 9; i++) tu.now += 50000000ull, n = tu_motion(s, 64, 0);   // (held on: still one flick; read as a game does)
    CHECK(s[0].gyro[0] == 0 && !(s[0].flags & INPUTHOST_MOTION_VIRTUAL));
    CHECKF(fabsf(s[0].dir[8] - 1.0f) < 2e-3f && fabsf(s[0].accel[2] - 1.0f) < 2e-3f, "back level: dir zz %f", (double)s[0].dir[8]);
    CHECK(tu_logged("motion gesture: flick forward (a)"));
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_EAST, 0);
    st = tu_st();
    // shake while held: acceleration along x swings both ways at about 4 G, with a yaw (z) turn both ways
    seq = s[0].seq;
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 1);
    st = tu_st();
    for (int i = 0; i < 4; i++) tu.now += 50000000ull, n = tu_motion(s, 64, seq);
    n = tu_motion(s, 40, seq);
    float lo = 0, hi = 0, wlo = 0, whi = 0;
    for (int i = 0; i < n; i++) {
        CHECK(s[i].gyro[0] == 0 && s[i].gyro[1] == 0);
        lo = s[i].accel[0] < lo ? s[i].accel[0] : lo, hi = s[i].accel[0] > hi ? s[i].accel[0] : hi;
        wlo = s[i].gyro[2] < wlo ? s[i].gyro[2] : wlo, whi = s[i].gyro[2] > whi ? s[i].gyro[2] : whi;
    }
    CHECKF(lo < -3.9f && hi > 3.9f, "shake %f..%f", (double)lo, (double)hi);
    CHECKF(wlo < -2.9f && whi > 2.9f, "shake yaw %f..%f", (double)wlo, (double)whi);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_SOUTH, 0);
    st = tu_st();
    tu.now += 200000000ull;
    n = tu_motion(s, 1, 0);
    CHECK(fabsf(s[0].accel[0]) < 1e-4f && !(s[0].flags & INPUTHOST_MOTION_VIRTUAL));
    // tilt on the right stick: full right = 30 degrees of roll, held; level again on release
    inputhost_setting_set(tu.ih, "motion_tilt", "right", INPUTHOST_ORIGIN_MENU);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    st = tu_st();
    for (int i = 0; i < 10; i++) tu.now += 50000000ull, n = tu_motion(s, 1, 0);
    CHECKF(fabsf(fabsf(s[0].accel[0]) - 0.5f) < 0.01f && s[0].gyro[1] == 0, "tilt: accel x %f", (double)s[0].accel[0]);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 0);
    st = tu_st();
    for (int i = 0; i < 10; i++) tu.now += 50000000ull, n = tu_motion(s, 1, 0);
    CHECKF(fabsf(s[0].accel[0]) < 1e-3f && fabsf(s[0].accel[2] - 1.0f) < 1e-3f, "level: %f %f", (double)s[0].accel[0], (double)s[0].accel[2]);
    // both sensors of a pair read the player's stream; a third does not exist
    int c = 0;
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 1, 0, s, 1, &c), INPUTHOST_OK);
    CHECK_EQ(c, 1);
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 2, 0, s, 1, &c), (uint64_t)(int64_t)INPUTHOST_E_INVALID);
    (void)st;
    tu_close();
}
// a pad's own gyro still passes through with motion_buttons on; a flick adds to it
static void t_motion_gestures_add_to_gyro(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_gyro_pad(1);
    inputhost_setting_set(tu.ih, "motion_buttons", "1", INPUTHOST_ORIGIN_PORT);
    inputhost_setting_set(tu.ih, "motion_flick_up", "x", INPUTHOST_ORIGIN_PORT);
    float g[3] = {0, 0, 0.25f};
    InputhostMotionSample s[8];
    inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, g);
    tu.now += 5000000ull;
    CHECK(tu_motion(s, 1, 0) == 1 && s[0].gyro[2] == 0.25f && s[0].gyro[0] == 0);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_NORTH, 1);
    InputhostPlayerState st = tu_st();
    (void)st;
    for (int i = 0; i < 4; i++) { inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, g); tu.now += 5000000ull; }
    int n = tu_motion(s, 4, s[0].seq);
    CHECK(n == 4 && s[0].gyro[2] == 0.25f && s[0].gyro[0] > 0.5f);
    tu_close();
}

// pointer_source gyro_stick (proposal flyboy/20261204-aim-layer): pointer_stick adds to the pad's gyro with no modifier
static void t_pointer_gyro_stick_adds(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_gyro_pad(1);
    inputhost_setting_set(tu.ih, "pointer_stick", "right", INPUTHOST_ORIGIN_PORT);
    inputhost_setting_set(tu.ih, "pointer_source", "gyro", INPUTHOST_ORIGIN_PORT);
    float g[3] = {0, 0, 0.25f};
    InputhostMotionSample s[8];
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    InputhostPlayerState st = tu_st();
    CHECK_EQ(st.rx, 32767);   // (gyro: the stick stays the game's)
    inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, g);
    tu.now += 5000000ull;
    CHECK(tu_motion(s, 1, 0) == 1 && s[0].gyro[2] == 0.25f && !(s[0].flags & INPUTHOST_MOTION_VIRTUAL));
    uint64_t seq = s[0].seq;
    inputhost_setting_set(tu.ih, "pointer_source", "gyro_stick", INPUTHOST_ORIGIN_MENU);
    st = tu_st();
    CHECK_EQ(st.rx, 0);   // (gyro_stick: the pointer's stick is not the game's)
    InputhostPointer p = {sizeof p};
    CHECK_EQ(inputhost_pointer_state(tu.ih, 0, &p), INPUTHOST_OK);
    CHECK_EQ(p.source, 1);
    for (int i = 0; i < 4; i++) { inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, g); tu.now += 5000000ull; }
    int n = tu_motion(s, 4, seq);
    CHECK(n == 4 && (s[0].flags & INPUTHOST_MOTION_VIRTUAL) && s[0].gyro[2] < 0.25f && s[0].gyro[0] == 0);   // stick right = yaw right
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 0);
    st = tu_st();
    seq = s[0].seq;
    for (int i = 0; i < 4; i++) { inputhost_fake_sensor(tu.fk, 1, INPUTHOST_SENSOR_GYRO, g); tu.now += 5000000ull; }
    n = tu_motion(s, 4, seq);
    CHECK(n == 4 && s[0].gyro[2] == 0.25f && s[0].gyro[0] == 0);   // (stick at rest: the gyro alone, to the bit)
    tu_close();
    // a pad without a gyro: the stick alone (source 2)
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_pad(1, INPUTHOST_FAMILY_XBOX, "s1");
    inputhost_setting_set(tu.ih, "pointer_source", "gyro_stick", INPUTHOST_ORIGIN_PORT);
    inputhost_setting_set(tu.ih, "pointer_stick", "right", INPUTHOST_ORIGIN_PORT);
    CHECK_EQ(inputhost_pointer_state(tu.ih, 0, &p), INPUTHOST_OK);
    CHECK_EQ(p.source, 2);
    tu_close();
}

// ---- the touchpad as the pointer (proposal 20261115-main-touchpad-pointer)
static uint32_t tu_caps_pad(uint32_t id, uint32_t caps, const char *serial) {
    InputhostFakePad p = {sizeof p, INPUTHOST_FAMILY_PLAYSTATION, caps, 0, 0x054c, 0x0ce6, "Fake touch pad", serial, NULL};
    uint32_t dev = inputhost_fake_pad_add(tu.fk, id, &p);
    CHECK(dev);
    inputhost_fake_button(tu.fk, id, INPUTHOST_PADH_NORTH, 1), inputhost_fake_button(tu.fk, id, INPUTHOST_PADH_NORTH, 0);   // (used: owns the slot)
    return dev;
}
static uint32_t tu_ptr_source(void) {
    InputhostPointer p = {sizeof p};
    CHECK_EQ(inputhost_pointer_state(tu.ih, 0, &p), INPUTHOST_OK);
    return p.source;
}
// the newest sample after 5 ms more on the clock (one sample per read)
static InputhostMotionSample tu_sample(void) {
    InputhostMotionSample s[1] = {{0}};
    int n = 0;
    tu.now += 5000000ull;
    CHECK_EQ(inputhost_motion_read(tu.ih, 0, 0, 0, s, 1, &n), INPUTHOST_OK);
    CHECK_EQ(n, 1);
    return s[0];
}
#define NEAR(a, b) ((a) - (b) < 1e-5f && (b) - (a) < 1e-5f)
static void t_touchpad_moves_the_pointer_relatively(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_caps_pad(1, INPUTHOST_CAP_TOUCHPAD | INPUTHOST_CAP_GYRO | INPUTHOST_CAP_ACCEL, "t1");
    CHECK_EQ(tu_ptr_source(), 3);   // (auto: the touchpad before the gyro)
    CHECK(tu_logged("pointer source: pad touchpad (setting auto)"));
    InputhostMotionSample s = tu_sample();
    float a0 = s.angle[2];
    // a touch moves nothing, wherever it lands
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.5f, 0.5f);
    s = tu_sample();
    CHECK(s.gyro[0] == 0 && s.gyro[2] == 0 && s.angle[2] == a0);
    // drag right by 0.1 of the pad: yaw right by 0.1 x 0.15 turns in one sample, flagged virtual
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.55f, 0.5f);
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.6f, 0.5f);
    s = tu_sample();
    CHECKF(s.gyro[2] < 0 && s.gyro[0] == 0 && (s.flags & INPUTHOST_MOTION_VIRTUAL), "gyro %f %f flags %x", (double)s.gyro[0],
           (double)s.gyro[2], s.flags);
    CHECKF(NEAR(s.angle[2] - a0, -0.015f), "yaw %f", (double)(s.angle[2] - a0));
    // held still: no drift
    float a1 = s.angle[2];
    s = tu_sample();
    CHECK(s.gyro[2] == 0 && s.angle[2] == a1);
    // lift, touch again far away: no jump; then drag up (y falls): pitch up, the height scaled by the pad's aspect
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 0, 0.6f, 0.5f);
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.05f, 0.95f);
    s = tu_sample();
    CHECK(s.gyro[0] == 0 && s.gyro[2] == 0 && s.angle[2] == a1);
    float p0 = s.angle[0];
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.05f, 0.75f);
    s = tu_sample();
    CHECKF(s.gyro[0] > 0 && s.gyro[2] == 0 && NEAR(s.angle[0] - p0, 0.2f * 0.48f * 0.15f), "pitch %f", (double)(s.angle[0] - p0));
    // a second finger moves nothing; nor does finger 0 lifted
    float p1 = s.angle[0];
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 1, 1, 0.9f, 0.1f);
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 1, 1, 0.1f, 0.9f);
    s = tu_sample();
    CHECK(s.gyro[0] == 0 && s.gyro[2] == 0 && s.angle[0] == p1);
    // pointer_speed scales it
    inputhost_setting_set(tu.ih, "pointer_speed", "2", INPUTHOST_ORIGIN_MENU);
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.15f, 0.75f);
    s = tu_sample();
    CHECKF(NEAR(s.angle[2] - a1, -0.1f * 0.15f * 2), "yaw %f", (double)(s.angle[2] - a1));
    // motion while another source is chosen is dropped, not saved up for a later switch
    inputhost_setting_set(tu.ih, "pointer_source", "stick", INPUTHOST_ORIGIN_MENU);
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.95f, 0.75f);
    s = tu_sample();
    float a2 = s.angle[2];
    inputhost_setting_set(tu.ih, "pointer_source", "touchpad", INPUTHOST_ORIGIN_MENU);
    s = tu_sample();
    CHECK(s.gyro[2] == 0 && s.angle[2] == a2);
    // the stick is still the game's with the touchpad (pointer_stick none), but the modifier's stick adds to the pointer
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_RX, 32767);
    CHECK_EQ(tu_st().rx, 32767);
    inputhost_fake_axis(tu.fk, 1, INPUTHOST_AXIS_LT, 32767);
    CHECK_EQ(tu_st().rx, 0);
    s = tu_sample();
    CHECK(s.gyro[2] < 0);
    tu_close();
}
static void t_touchpad_auto_order_and_two_pads(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_caps_pad(1, INPUTHOST_CAP_GYRO, "g1");
    CHECK_EQ(tu_ptr_source(), 1);   // gyro, no touchpad
    inputhost_setting_set(tu.ih, "pointer_source", "touchpad", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(tu_ptr_source(), 0);   // (asked for a touchpad the pad does not have: none, as gyro without a gyro)
    inputhost_setting_set(tu.ih, "pointer_source", "auto", INPUTHOST_ORIGIN_MENU);
    tu_caps_pad(2, INPUTHOST_CAP_RUMBLE, "p2");
    CHECK_EQ(tu_ptr_source(), 2);   // (the last used pad has neither: the stick)
    tu_caps_pad(3, INPUTHOST_CAP_TOUCHPAD | INPUTHOST_CAP_GYRO, "t3");
    CHECK_EQ(tu_ptr_source(), 3);
    inputhost_setting_set(tu.ih, "pointer_source", "gyro", INPUTHOST_ORIGIN_MENU);
    CHECK_EQ(tu_ptr_source(), 1);
    inputhost_setting_set(tu.ih, "pointer_source", "auto", INPUTHOST_ORIGIN_MENU);
    // a finger on a touchpad is use: that pad owns the slot (and its touchpad the pointer)
    inputhost_fake_button(tu.fk, 2, INPUTHOST_PADH_NORTH, 1), inputhost_fake_button(tu.fk, 2, INPUTHOST_PADH_NORTH, 0);
    CHECK_EQ(tu_ptr_source(), 2);
    inputhost_fake_touchpad(tu.fk, 3, 0, 1, 0, 1, 0.5f, 0.5f);
    CHECK_EQ(tu_ptr_source(), 3);
    tu_close();
    // two touchpads (Steam Deck): the right one by default, pointer_touchpad left picks the other
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_caps_pad(1, INPUTHOST_CAP_TOUCHPAD, "d1");
    InputhostMotionSample s = tu_sample();
    float a0 = s.angle[2];
    inputhost_fake_touchpad(tu.fk, 1, 0, 2, 0, 1, 0.2f, 0.5f), inputhost_fake_touchpad(tu.fk, 1, 0, 2, 0, 1, 0.6f, 0.5f);
    s = tu_sample();
    CHECK(s.angle[2] == a0);   // (the left pad: not the pointer's)
    inputhost_fake_touchpad(tu.fk, 1, 1, 2, 0, 1, 0.2f, 0.5f), inputhost_fake_touchpad(tu.fk, 1, 1, 2, 0, 1, 0.4f, 0.6f);
    s = tu_sample();
    CHECKF(NEAR(s.angle[2] - a0, -0.2f * 0.15f) && NEAR(s.angle[0], -0.1f * 0.15f), "yaw %f pitch %f", (double)(s.angle[2] - a0),
           (double)s.angle[0]);   // (square pads: no aspect)
    inputhost_setting_set(tu.ih, "pointer_touchpad", "left", INPUTHOST_ORIGIN_MENU);
    float a1 = s.angle[2];
    inputhost_fake_touchpad(tu.fk, 1, 1, 2, 0, 1, 0.9f, 0.6f);   // (the right pad: not the pointer's now)
    inputhost_fake_touchpad(tu.fk, 1, 0, 2, 0, 1, 0.5f, 0.5f);   // (the left finger, still down: its first event moves nothing)
    s = tu_sample();
    CHECK(s.angle[2] == a1);
    inputhost_fake_touchpad(tu.fk, 1, 0, 2, 0, 1, 0.4f, 0.5f);
    s = tu_sample();
    CHECKF(NEAR(s.angle[2] - a1, 0.1f * 0.15f), "yaw %f", (double)(s.angle[2] - a1));
    CHECK_EQ(inputhost_fake_touchpad(tu.fk, 1, 2, 2, 0, 1, 0.5f, 0.5f), INPUTHOST_E_INVALID);   // (no third pad)
    tu_close();
}
static void t_touchpad_click_and_hide(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    tu_caps_pad(1, INPUTHOST_CAP_TOUCHPAD | INPUTHOST_CAP_GYRO, "t1");
    // no pointer_touchpad_click (the default): the click is only a host button, bindable like any other
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_TOUCHPAD, 1);
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_RTRIGGER));
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_TOUCHPAD, 0);
    // the port names the pointer's press: the click presses it while the touchpad is the pointer
    CHECK_EQ(inputhost_setting_set(tu.ih, "pointer_touchpad_click", "zr", INPUTHOST_ORIGIN_PORT), INPUTHOST_OK);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_TOUCHPAD, 1);
    CHECK(tu_st().buttons & INPUTHOST_BTN_RTRIGGER);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_TOUCHPAD, 0);
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_RTRIGGER));
    inputhost_setting_set(tu.ih, "pointer_source", "gyro", INPUTHOST_ORIGIN_MENU);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_TOUCHPAD, 1);
    CHECK(!(tu_st().buttons & INPUTHOST_BTN_RTRIGGER));   // (the gyro is the pointer: the click is not its press)
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_TOUCHPAD, 0);
    inputhost_setting_set(tu.ih, "pointer_source", "auto", INPUTHOST_ORIGIN_MENU);
    // hide: idle hides the pointer, touchpad motion shows it, a resting finger keeps it shown
    inputhost_setting_set(tu.ih, "pointer_hide", "1", INPUTHOST_ORIGIN_PORT);
    InputhostMotionSample s = tu_sample();
    CHECK(!(s.flags & INPUTHOST_MOTION_HIDDEN));
    tu.now += 1500000000ull;
    s = tu_sample();
    CHECK(s.flags & INPUTHOST_MOTION_HIDDEN);
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.5f, 0.5f);
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 1, 0.52f, 0.5f);
    s = tu_sample();
    CHECK(!(s.flags & INPUTHOST_MOTION_HIDDEN));
    tu.now += 1500000000ull;
    s = tu_sample();
    CHECK(!(s.flags & INPUTHOST_MOTION_HIDDEN));   // (the finger is still down)
    inputhost_fake_touchpad(tu.fk, 1, 0, 1, 0, 0, 0.52f, 0.5f);
    tu.now += 1500000000ull;
    s = tu_sample();
    CHECK(s.flags & INPUTHOST_MOTION_HIDDEN);
    inputhost_fake_button(tu.fk, 1, INPUTHOST_PADH_TOUCHPAD, 1);   // (the click's control is pointer use too)
    s = tu_sample();
    CHECK(!(s.flags & INPUTHOST_MOTION_HIDDEN));
    tu_close();
}
static void t_touchpad_trace_replays(void) {
    tu_open_cfg(1, INPUTHOST_CFG_POINTER, 1, "P_");
    InputhostReplay *r = inputhost_replay_open(tu.ih, "# inputhost-trace 1\n"
                                                      "dev 1 1 2 32 054c:0ce6 Traced touch pad\n"
                                                      "0 add 1\n0 btn 1 3 1\n0 btn 1 3 0\n"
                                                      "1 tpad 1 0 1 0 1 0.25 0.5\n2 tpad 1 0 1 0 1 0.5 0.5\n3 tpad 1 0 1 0 0 0.5 0.5\n"
                                                      "4 frame 1\n");
    CHECK(r != NULL);
    InputhostMotionSample s = tu_sample();
    float a0 = s.angle[2];
    uint64_t t = 0;
    CHECK_EQ((uint64_t)inputhost_replay_step(r, &t), 1);
    CHECK_EQ(tu_ptr_source(), 3);
    s = tu_sample();
    CHECKF(NEAR(s.angle[2] - a0, -0.25f * 0.15f), "yaw %f", (double)(s.angle[2] - a0));
    inputhost_replay_close(r);
    tu_close();
}

static void t_pad_masked_follows_ui_result(void) {
    tu_open_cfg(1, INPUTHOST_CFG_UI_GATE, 1, NULL);
    InputhostPadState g = {sizeof g};
    CHECK_EQ(inputhost_pad_masked(NULL), 0);
    CHECK_EQ(inputhost_pad_masked(tu.ih), 0);
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_MASK_GAME | INPUTHOST_UI_OPEN);
    CHECK_EQ(inputhost_pad_masked(tu.ih), 1);
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_OPEN);   // (open, but the menu hands the pad back)
    CHECK_EQ(inputhost_pad_masked(tu.ih), 0);
    inputhost_ui_result(tu.ih, &g, INPUTHOST_UI_MASK_GAME);   // (a port settings UI: mask without the library menu)
    CHECK_EQ(inputhost_pad_masked(tu.ih), 1);
    inputhost_ui_result(tu.ih, &g, 0);
    CHECK_EQ(inputhost_pad_masked(tu.ih), 0);
    tu_close();
}
static const th_case cases[] = {
    TH_CASE(t_settings_profile, "framework CONTRACTS 5: the port profile [input] + [port] prefix"),
    TH_CASE(t_deadzone_zero_is_identity, "design 9.2 deadzone"),
    TH_CASE(t_deadzone_edges, "design 9.2 deadzone"),
    TH_CASE(t_axis_jitter_idle_no_change, "proposal axis-dpad jitter"),
    TH_CASE(t_axis_dpad_presses, "proposal axis-dpad presses"),
    TH_CASE(t_axis_dpad_detected_from_values, "proposal axis-dpad detection"),
    TH_CASE(t_axis_analog_stick_keeps_deadzone, "proposal axis-dpad analog"),
    TH_CASE(t_axis_dpad_setting_overrides, "proposal axis-dpad setting"),
    TH_CASE(t_trigger_threshold, "design 9.2 trigger"),
    TH_CASE(t_merge_keyboard_pad_clamps, "design 7.4 merge"),
    TH_CASE(t_bind_swap_reset_save, "CONTRACTS 3 #13, design 9.2 bindings"),
    TH_CASE(t_bind_clear_two_save_load, "CONTRACTS 3 #13; review F6 F7"),
    TH_CASE(t_ini_round_trip, "CONTRACTS 3 #12, design 6"),
    TH_CASE(t_settings_origins, "CONTRACTS 3 #12"),
    TH_CASE(t_focus_release_latch, "CONTRACTS 3 #3 #7"),
    TH_CASE(t_ui_gate_and_menu_keys, "CONTRACTS 3 #3 #6"),
    TH_CASE(t_text_focus_keys, "CONTRACTS 3 #6b #7"),
    TH_CASE(t_script_grammar, "CONTRACTS 3 #11, design C.11"),
    TH_CASE(t_inject_frames, "design 4.4 inject"),
    TH_CASE(t_user_input_block, "CONTRACTS 3 #11"), TH_CASE(t_user_input_block_later, "CONTRACTS 3 #11"),
    TH_CASE(t_host_script_nav_rstick, "v0.2.1 9142363 host script"),
    TH_CASE(t_script_wait_log, "state waits: log line"),
    TH_CASE(t_script_wait_timeout_chain, "state waits: timeout, two in one read"),
    TH_CASE(t_host_script_wait_stderr, "state waits: host script, stderr file"),
    TH_CASE(t_script_wait_bad_and_no_log, "state waits: bad tokens, no log"),
    TH_CASE(t_rumble_curve_boost, "rumble curve amendment"),
    TH_CASE(t_rumble_curve_presets, "rumble curve amendment"),
    TH_CASE(t_rumble_resend_and_life, "CONTRACTS 3 #8"),
    TH_CASE(t_rumble_stops_on_menu_and_focus, "CONTRACTS 3 #8"),
    TH_CASE(t_rumble_stop_resent_300ms, "CONTRACTS 3 #8a"),
    TH_CASE(t_rumble_stop_silent_500ms, "CONTRACTS 3 #8a"),
    TH_CASE(t_rumble_stop_menu_focus_device_level, "CONTRACTS 3 #8a"),
    TH_CASE(t_rumble_stop_on_add_remove_destroy, "CONTRACTS 3 #8a"),
    TH_CASE(t_rumble_off_after_stop_all, "CONTRACTS 3 #8b"),
    TH_CASE(t_rumble_close_race, "CONTRACTS 3 #9"),
    TH_CASE(t_single_every_pad_drives, "CONTRACTS 3 #18"),
    TH_CASE(t_removed_while_held_never_keyboard_only, "CONTRACTS 3 #14 #15 #16"),
    TH_CASE(t_noisy_stick_cannot_take_over, "CONTRACTS 3 #18"),
    TH_CASE(t_assign_log_leds_events, "CONTRACTS 3 #17 #19"),
    TH_CASE(t_players_out_of_range, "CONTRACTS 3 #2"),
    TH_CASE(t_multi_slots_hotplug, "3 r8 multi: slots, hotplug, rule 14 15 19"),
    TH_CASE(t_multi_waiting_pad_and_request, "3 r8 multi: waiting pad, players_request"),
    TH_CASE(t_multi_bindings_rumble_per_player, "3 r8 multi: bindings and rumble per player, rule 8"),
    TH_CASE(t_multi_p1_follows_controller, "3 r8 multi: player 1 follows the controller in use"),
    TH_CASE(t_multi_no_swap_in_coop, "3 r8 multi: no swap in local co-op"),
    TH_CASE(t_multi_assign_swap, "3 r8 multi: assign, swap"),
    TH_CASE(t_capture_swap_cancel_timeout, "design 4.4 capture"),
    TH_CASE(t_labels_follow_family_and_binding, "design 5.3 prompts"),
    TH_CASE(t_key_and_pad_names, "design 3.2 key codes"),
    TH_CASE(t_callbacks_outside_locks_and_version_logged, "CONTRACTS 1.1, 3 #10"),
    TH_CASE(t_unsupported_logs_once, "CONTRACTS 1.2"),
    TH_CASE(t_two_instances, "CONTRACTS 0"),
    TH_CASE(t_state_reads_never_torn, "CONTRACTS 3 #1"),
    TH_CASE(t_record_then_replay, "design 9.4"),
    TH_CASE(t_motion_readings_keep_their_time, "CONTRACTS 3 #20"),
    TH_CASE(t_motion_gestures_flick_shake_tilt, "proposal 20261202-virtual-motion"),
    TH_CASE(t_motion_gestures_add_to_gyro, "proposal 20261202-virtual-motion"),
    TH_CASE(t_pointer_gyro_stick_adds, "proposal flyboy/20261204-aim-layer"),
    TH_CASE(t_pointer_stick_is_not_the_games, "design 3.3 virtual sources, C.10"),
    TH_CASE(t_pointer_hides_after_idle, "design C.10 pointer_hide"),
    TH_CASE(t_touchpad_moves_the_pointer_relatively, "proposal touchpad pointer"),
    TH_CASE(t_touchpad_auto_order_and_two_pads, "proposal touchpad pointer"),
    TH_CASE(t_touchpad_click_and_hide, "proposal touchpad pointer"),
    TH_CASE(t_pad_masked_follows_ui_result, "CONTRACTS 6c"),
    TH_CASE(t_touchpad_trace_replays, "design 9.4, proposal touchpad pointer"),
};
TH_MAIN(cases)
