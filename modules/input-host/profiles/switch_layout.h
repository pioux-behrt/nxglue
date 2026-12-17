// profiles/switch_layout.h: the Switch front end's layout for input-host (design 3.4). Data only: labels, ini
// names, script names and default bindings, the content of the first port's v0.2.1 runtime/hle/bindings.c (DEF_PAD, DEF_KEY,
// its ini and label tables). No guest structure. The control index is the Switch button bit (0 A .. 15 Down), then
// the keyboard's stick directions 16..23, as that port's BIND_* slots, so a port can keep its numbering.
// Include it in one file of the port: it defines a static table.
// SPDX-License-Identifier: MIT
#pragma once
#include "inputhost.h"

#define IHSW_B(bit, lab, ini, scr, pad, key) {INPUTHOST_CTL_BUTTON, bit, lab, ini, scr, pad, key}
#define IHSW_D(dir, lab, ini, key) {INPUTHOST_CTL_STICK_DIR, dir, lab, ini, NULL, -1, key}
// keys are USB usage numbers: K 14, J 13, L 15, I 12, F 9, Keypad 0 98, Q 20, E 8, 1 30, 3 32, Return 40,
// Backspace 42, arrows 80 82 79 81 (left up right down), W 26, S 22, A 4, D 7, Keypad 8 96 / 5 93 / 4 92 / 6 94
static const InputhostControl inputhost_switch_controls[24] = {
    IHSW_B(INPUTHOST_BTN_EAST, "A", "a", "A", INPUTHOST_PADH_EAST, 14),
    IHSW_B(INPUTHOST_BTN_SOUTH, "B", "b", "B", INPUTHOST_PADH_SOUTH, 13),
    IHSW_B(INPUTHOST_BTN_NORTH, "X", "x", "X", INPUTHOST_PADH_NORTH, 15),
    IHSW_B(INPUTHOST_BTN_WEST, "Y", "y", "Y", INPUTHOST_PADH_WEST, 12),
    IHSW_B(INPUTHOST_BTN_LSTICK, "Left stick press", "lstick", "LSTICK", INPUTHOST_PADH_LSTICK, 9),
    IHSW_B(INPUTHOST_BTN_RSTICK, "Right stick press", "rstick", "RSTICK", INPUTHOST_PADH_RSTICK, 98),
    IHSW_B(INPUTHOST_BTN_LSHOULDER, "L", "l", "L", INPUTHOST_PADH_LSHOULDER, 20),
    IHSW_B(INPUTHOST_BTN_RSHOULDER, "R", "r", "R", INPUTHOST_PADH_RSHOULDER, 8),
    IHSW_B(INPUTHOST_BTN_LTRIGGER, "ZL", "zl", "ZL", INPUTHOST_PADH_LTRIGGER, 30),
    IHSW_B(INPUTHOST_BTN_RTRIGGER, "ZR", "zr", "ZR", INPUTHOST_PADH_RTRIGGER, 32),
    IHSW_B(INPUTHOST_BTN_START, "Plus", "plus", "PLUS", INPUTHOST_PADH_START, 40),
    IHSW_B(INPUTHOST_BTN_BACK, "Minus", "minus", "MINUS", INPUTHOST_PADH_BACK, 42),
    IHSW_B(INPUTHOST_BTN_DPAD_LEFT, "D-pad Left", "left", "LEFT", INPUTHOST_PADH_DPAD_LEFT, 80),
    IHSW_B(INPUTHOST_BTN_DPAD_UP, "D-pad Up", "up", "UP", INPUTHOST_PADH_DPAD_UP, 82),
    IHSW_B(INPUTHOST_BTN_DPAD_RIGHT, "D-pad Right", "right", "RIGHT", INPUTHOST_PADH_DPAD_RIGHT, 79),
    IHSW_B(INPUTHOST_BTN_DPAD_DOWN, "D-pad Down", "down", "DOWN", INPUTHOST_PADH_DPAD_DOWN, 81),
    IHSW_D(INPUTHOST_DIR_LS_UP, "Left stick Up", "ls_up", 26),
    IHSW_D(INPUTHOST_DIR_LS_DOWN, "Left stick Down", "ls_down", 22),
    IHSW_D(INPUTHOST_DIR_LS_LEFT, "Left stick Left", "ls_left", 4),
    IHSW_D(INPUTHOST_DIR_LS_RIGHT, "Left stick Right", "ls_right", 7),
    IHSW_D(INPUTHOST_DIR_RS_UP, "Right stick Up", "rs_up", 96),
    IHSW_D(INPUTHOST_DIR_RS_DOWN, "Right stick Down", "rs_down", 93),
    IHSW_D(INPUTHOST_DIR_RS_LEFT, "Right stick Left", "rs_left", 92),
    IHSW_D(INPUTHOST_DIR_RS_RIGHT, "Right stick Right", "rs_right", 94),
};
static const InputhostLayout inputhost_switch_layout = {sizeof(InputhostLayout), "switch", 24, inputhost_switch_controls};
#undef IHSW_B
#undef IHSW_D
