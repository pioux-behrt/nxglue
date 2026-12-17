// profiles/ctr_layout.h: the dual-screen handheld (CTR family) front end's layout for input-host (design 3.4). Data
// only: labels, ini names, script names and default bindings, from the console's public button set; no guest
// structure (the console's pad bits are the hid service's, sys-host). Buttons by position: A east, B south, X north,
// Y west, as on the console. ZL / ZR and the C-Stick are the later model's (and the Circle Pad Pro accessory's)
// controls: the hid service hands them to a game that reads the accessory (ir) as its inputs. The Circle Pad is the
// left stick, the C-Stick the right stick (a pad's sticks stay its sticks; the stick directions below are the
// keyboard's). HOME and POWER are the system's: no rows. The touch screen is not a control: the port declares it with
// inputhost_touch_surface (320 x 240 on this console).
// Include it in one file of the port: it defines a static table. The control index is this table's order.
// SPDX-License-Identifier: MIT
#pragma once
#include "inputhost.h"

#define IHCTR_B(bit, lab, ini, scr, pad, key) {INPUTHOST_CTL_BUTTON, bit, lab, ini, scr, pad, key}
#define IHCTR_D(dir, lab, ini, key) {INPUTHOST_CTL_STICK_DIR, dir, lab, ini, NULL, -1, key}
// keys are USB usage numbers, as the other layouts: K 14, J 13, L 15, I 12, Q 20, E 8, 1 30, 3 32, Return 40,
// Backspace 42, arrows 80 82 79 81 (left up right down), W 26, S 22, A 4, D 7, Keypad 8 96 / 5 93 / 4 92 / 6 94
static const InputhostControl inputhost_ctr_controls[22] = {
    IHCTR_B(INPUTHOST_BTN_EAST, "A", "a", "A", INPUTHOST_PADH_EAST, 14),
    IHCTR_B(INPUTHOST_BTN_SOUTH, "B", "b", "B", INPUTHOST_PADH_SOUTH, 13),
    IHCTR_B(INPUTHOST_BTN_NORTH, "X", "x", "X", INPUTHOST_PADH_NORTH, 15),
    IHCTR_B(INPUTHOST_BTN_WEST, "Y", "y", "Y", INPUTHOST_PADH_WEST, 12),
    IHCTR_B(INPUTHOST_BTN_LSHOULDER, "L", "l", "L", INPUTHOST_PADH_LSHOULDER, 20),
    IHCTR_B(INPUTHOST_BTN_RSHOULDER, "R", "r", "R", INPUTHOST_PADH_RSHOULDER, 8),
    IHCTR_B(INPUTHOST_BTN_LTRIGGER, "ZL", "zl", "ZL", INPUTHOST_PADH_LTRIGGER, 30),
    IHCTR_B(INPUTHOST_BTN_RTRIGGER, "ZR", "zr", "ZR", INPUTHOST_PADH_RTRIGGER, 32),
    IHCTR_B(INPUTHOST_BTN_START, "Start", "start", "START", INPUTHOST_PADH_START, 40),
    IHCTR_B(INPUTHOST_BTN_BACK, "Select", "select", "SELECT", INPUTHOST_PADH_BACK, 42),
    IHCTR_B(INPUTHOST_BTN_DPAD_LEFT, "D-pad Left", "left", "LEFT", INPUTHOST_PADH_DPAD_LEFT, 80),
    IHCTR_B(INPUTHOST_BTN_DPAD_UP, "D-pad Up", "up", "UP", INPUTHOST_PADH_DPAD_UP, 82),
    IHCTR_B(INPUTHOST_BTN_DPAD_RIGHT, "D-pad Right", "right", "RIGHT", INPUTHOST_PADH_DPAD_RIGHT, 79),
    IHCTR_B(INPUTHOST_BTN_DPAD_DOWN, "D-pad Down", "down", "DOWN", INPUTHOST_PADH_DPAD_DOWN, 81),
    IHCTR_D(INPUTHOST_DIR_LS_UP, "Circle Pad Up", "cp_up", 26),
    IHCTR_D(INPUTHOST_DIR_LS_DOWN, "Circle Pad Down", "cp_down", 22),
    IHCTR_D(INPUTHOST_DIR_LS_LEFT, "Circle Pad Left", "cp_left", 4),
    IHCTR_D(INPUTHOST_DIR_LS_RIGHT, "Circle Pad Right", "cp_right", 7),
    IHCTR_D(INPUTHOST_DIR_RS_UP, "C-Stick Up", "cs_up", 96),
    IHCTR_D(INPUTHOST_DIR_RS_DOWN, "C-Stick Down", "cs_down", 93),
    IHCTR_D(INPUTHOST_DIR_RS_LEFT, "C-Stick Left", "cs_left", 92),
    IHCTR_D(INPUTHOST_DIR_RS_RIGHT, "C-Stick Right", "cs_right", 94),
};
static const InputhostLayout inputhost_ctr_layout = {sizeof(InputhostLayout), "ctr", 22, inputhost_ctr_controls};
#undef IHCTR_B
#undef IHCTR_D
