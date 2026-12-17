// src/core/names.c: data. The position layout (a NULL layout), pad control ini names, key names (USB usage
// numbers; the same names the M2 back end's scancode table uses, asserted by tests/sdl t_keynames), and the
// button-prompt words per pad family (label tables: the only place family words live).
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <ctype.h>
#include <string.h>
#include <strings.h>

#include "internal.h"

static const char *const k_pad_ini[INPUTHOST_PADH_COUNT] = {
    "south", "east", "west", "north", "back", "guide", "start", "lstick", "rstick", "lshoulder", "rshoulder",
    "dpad_up", "dpad_down", "dpad_left", "dpad_right", "misc1", "rpaddle1", "lpaddle1", "rpaddle2", "lpaddle2",
    "touchpad", "misc2", "misc3", "misc4", "misc5", "misc6", "ltrigger", "rtrigger",
};

API const char *inputhost_pad_name(int h) { return h >= 0 && h < INPUTHOST_PADH_COUNT ? k_pad_ini[h] : NULL; }
API int inputhost_pad_from_name(const char *name) {
    if (!name) return -1;
    for (int i = 0; i < INPUTHOST_PADH_COUNT; i++) if (!strcmp(name, k_pad_ini[i])) return i;
    return -1;
}

// Position layout: one control per pad position, keyboard defaults as the common PC layout
#define B(bit, lab, ini, scr, pad, key) {INPUTHOST_CTL_BUTTON, bit, lab, ini, scr, pad, key}
#define D(dir, lab, ini, key) {INPUTHOST_CTL_STICK_DIR, dir, lab, ini, NULL, -1, key}
static const InputhostControl k_pos[] = {
    B(INPUTHOST_BTN_SOUTH, "South", "south", "SOUTH", INPUTHOST_PADH_SOUTH, 13),
    B(INPUTHOST_BTN_EAST, "East", "east", "EAST", INPUTHOST_PADH_EAST, 14),
    B(INPUTHOST_BTN_WEST, "West", "west", "WEST", INPUTHOST_PADH_WEST, 12),
    B(INPUTHOST_BTN_NORTH, "North", "north", "NORTH", INPUTHOST_PADH_NORTH, 15),
    B(INPUTHOST_BTN_BACK, "Back", "back", "BACK", INPUTHOST_PADH_BACK, 42),
    B(INPUTHOST_BTN_START, "Start", "start", "START", INPUTHOST_PADH_START, 40),
    B(INPUTHOST_BTN_LSTICK, "Left stick press", "lstick", "LSTICK", INPUTHOST_PADH_LSTICK, 9),
    B(INPUTHOST_BTN_RSTICK, "Right stick press", "rstick", "RSTICK", INPUTHOST_PADH_RSTICK, 98),
    B(INPUTHOST_BTN_LSHOULDER, "Left shoulder", "lshoulder", "LSHOULDER", INPUTHOST_PADH_LSHOULDER, 20),
    B(INPUTHOST_BTN_RSHOULDER, "Right shoulder", "rshoulder", "RSHOULDER", INPUTHOST_PADH_RSHOULDER, 8),
    B(INPUTHOST_BTN_LTRIGGER, "Left trigger", "ltrigger", "LTRIGGER", INPUTHOST_PADH_LTRIGGER, 30),
    B(INPUTHOST_BTN_RTRIGGER, "Right trigger", "rtrigger", "RTRIGGER", INPUTHOST_PADH_RTRIGGER, 32),
    B(INPUTHOST_BTN_DPAD_UP, "D-pad Up", "dpad_up", "DPAD_UP", INPUTHOST_PADH_DPAD_UP, 82),
    B(INPUTHOST_BTN_DPAD_DOWN, "D-pad Down", "dpad_down", "DPAD_DOWN", INPUTHOST_PADH_DPAD_DOWN, 81),
    B(INPUTHOST_BTN_DPAD_LEFT, "D-pad Left", "dpad_left", "DPAD_LEFT", INPUTHOST_PADH_DPAD_LEFT, 80),
    B(INPUTHOST_BTN_DPAD_RIGHT, "D-pad Right", "dpad_right", "DPAD_RIGHT", INPUTHOST_PADH_DPAD_RIGHT, 79),
    D(INPUTHOST_DIR_LS_UP, "Left stick Up", "ls_up", 26), D(INPUTHOST_DIR_LS_DOWN, "Left stick Down", "ls_down", 22),
    D(INPUTHOST_DIR_LS_LEFT, "Left stick Left", "ls_left", 4), D(INPUTHOST_DIR_LS_RIGHT, "Left stick Right", "ls_right", 7),
    D(INPUTHOST_DIR_RS_UP, "Right stick Up", "rs_up", 96), D(INPUTHOST_DIR_RS_DOWN, "Right stick Down", "rs_down", 93),
    D(INPUTHOST_DIR_RS_LEFT, "Right stick Left", "rs_left", 92), D(INPUTHOST_DIR_RS_RIGHT, "Right stick Right", "rs_right", 94),
};
const InputhostLayout ih__position_layout = {sizeof(InputhostLayout), "position", sizeof k_pos / sizeof k_pos[0], k_pos};

// Key names by USB usage (keyboard page)
static const char *const k_keys[INPUTHOST_KEY_COUNT] = {
    [4] = "A", "B", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N", "O", "P", "Q", "R", "S", "T", "U", "V",
    "W", "X", "Y", "Z", "1", "2", "3", "4", "5", "6", "7", "8", "9", "0",
    [40] = "Return", "Escape", "Backspace", "Tab", "Space", "-", "=", "[", "]", "\\", "#", ";", "'", "`", ",", ".", "/",
    "CapsLock", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", "PrintScreen",
    "ScrollLock", "Pause", "Insert", "Home", "PageUp", "Delete", "End", "PageDown", "Right", "Left", "Down", "Up",
    "Numlock", "Keypad /", "Keypad *", "Keypad -", "Keypad +", "Keypad Enter", "Keypad 1", "Keypad 2", "Keypad 3",
    "Keypad 4", "Keypad 5", "Keypad 6", "Keypad 7", "Keypad 8", "Keypad 9", "Keypad 0", "Keypad .",
    [101] = "Application", "Power", "Keypad =", "F13", "F14", "F15", "F16", "F17", "F18", "F19", "F20", "F21", "F22",
    "F23", "F24",
    // (the rest of the keyboard page, named as the M2 back end names it: any bind_key_* line a v0.2.1 ini holds reads back)
    [100] = "NonUSBackslash", [116] = "Execute", [117] = "Help", [118] = "Menu", [119] = "Select", [120] = "Stop",
    [121] = "Again", [122] = "Undo", [123] = "Cut", [124] = "Copy", [125] = "Paste", [126] = "Find", [127] = "Mute",
    [128] = "VolumeUp", [129] = "VolumeDown", [133] = "Keypad ,", [134] = "Keypad = (AS400)",
    [135] = "International 1", [136] = "International 2", [137] = "International 3", [138] = "International 4",
    [139] = "International 5", [140] = "International 6", [141] = "International 7", [142] = "International 8",
    [143] = "International 9", [144] = "Language 1", [145] = "Language 2", [146] = "Language 3",
    [147] = "Language 4", [148] = "Language 5", [149] = "Language 6", [150] = "Language 7", [151] = "Language 8",
    [152] = "Language 9", [153] = "AltErase", [154] = "SysReq", [155] = "Cancel", [156] = "Clear", [157] = "Prior",
    [158] = "Return", [159] = "Separator", [160] = "Out", [161] = "Oper", [162] = "Clear / Again", [163] = "CrSel",
    [164] = "ExSel", [176] = "Keypad 00", [177] = "Keypad 000", [178] = "ThousandsSeparator",
    [179] = "DecimalSeparator", [180] = "CurrencyUnit", [181] = "CurrencySubUnit", [182] = "Keypad (",
    [183] = "Keypad )", [184] = "Keypad {", [185] = "Keypad }", [186] = "Keypad Tab", [187] = "Keypad Backspace",
    [188] = "Keypad A", [189] = "Keypad B", [190] = "Keypad C", [191] = "Keypad D", [192] = "Keypad E",
    [193] = "Keypad F", [194] = "Keypad XOR", [195] = "Keypad ^", [196] = "Keypad %", [197] = "Keypad <",
    [198] = "Keypad >", [199] = "Keypad &", [200] = "Keypad &&", [201] = "Keypad |", [202] = "Keypad ||",
    [203] = "Keypad :", [204] = "Keypad #", [205] = "Keypad Space", [206] = "Keypad @", [207] = "Keypad !",
    [208] = "Keypad MemStore", [209] = "Keypad MemRecall", [210] = "Keypad MemClear", [211] = "Keypad MemAdd",
    [212] = "Keypad MemSubtract", [213] = "Keypad MemMultiply", [214] = "Keypad MemDivide", [215] = "Keypad +/-",
    [216] = "Keypad Clear", [217] = "Keypad ClearEntry", [218] = "Keypad Binary", [219] = "Keypad Octal",
    [220] = "Keypad Decimal", [221] = "Keypad Hexadecimal",
    [224] = "Left Ctrl", "Left Shift", "Left Alt", "Left GUI", "Right Ctrl", "Right Shift", "Right Alt", "Right GUI",
};
API const char *inputhost_key_name(int u) { return u > 0 && u < INPUTHOST_KEY_COUNT && k_keys[u] ? k_keys[u] : NULL; }
API int inputhost_key_from_name(const char *name) {
    if (!name || !*name) return 0;
    for (int i = 1; i < INPUTHOST_KEY_COUNT; i++) if (k_keys[i] && !strcasecmp(name, k_keys[i])) return i;
    return 0;
}

// Button prompts per family. Generic pads and unknown families use the Nintendo words (the v0.2.1 behaviour,
// pinned by the c31 golden; a neutral set is a later choice).
static const char *const k_nin[INPUTHOST_PADH_COUNT] = {
    "B", "A", "Y", "X", "Minus", "Home", "Plus", "Left stick press", "Right stick press", "L", "R",
    "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right", "Capture", "Right paddle 1", "Left paddle 1",
    "Right paddle 2", "Left paddle 2", "Touchpad", "Misc 2", "Misc 3", "Misc 4", "Misc 5", "Misc 6", "ZL", "ZR",
};
static const char *const k_xb[INPUTHOST_PADH_COUNT] = {
    "A", "B", "X", "Y", "View", "Xbox", "Menu", "LS (press)", "RS (press)", "LB", "RB",
    "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right", "Share", "Paddle P1", "Paddle P3",
    "Paddle P2", "Paddle P4", "Touchpad", "Misc 2", "Misc 3", "Misc 4", "Misc 5", "Misc 6", "LT", "RT",
};
static const char *const k_ps[INPUTHOST_PADH_COUNT] = {
    "Cross", "Circle", "Square", "Triangle", "Create", "PS", "Options", "L3", "R3", "L1", "R1",
    "D-pad Up", "D-pad Down", "D-pad Left", "D-pad Right", "Mute", "Right back button", "Left back button",
    "Right Fn", "Left Fn", "Touchpad", "Misc 2", "Misc 3", "Misc 4", "Misc 5", "Misc 6", "L2", "R2",
};
API const char *inputhost_pad_label(int h, uint32_t family) {
    if (h < 0 || h >= INPUTHOST_PADH_COUNT) return "(none)";
    return family == INPUTHOST_FAMILY_XBOX ? k_xb[h] : family == INPUTHOST_FAMILY_PLAYSTATION ? k_ps[h] : k_nin[h];
}
