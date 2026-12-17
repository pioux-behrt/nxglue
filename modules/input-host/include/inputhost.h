// input-host: host input devices for static recompilations (pads, keyboard, mouse, touch, motion, players), with a
// console-neutral core. Public header. Contract: CONTRACTS.md (r1, M1; not frozen before v0.3.0).
// SPDX-License-Identifier: MIT
//
// M1: the core works for one player (policy single): device table, shaping, bindings, keyboard pad, gate, scripts,
// rumble router, settings with origins. r8: policy multi (setting players = multi): one pad per player for players
// 1..max_players, player 1 follows the controller in use, rumble and indicators per player. Calls marked "M2+" answer INPUTHOST_E_NOT_SUPPORTED with one log line.
// Back ends feed the core through inputhost_backend.h; the fake and replay back ends are in inputhost_test.h.
// This header and src/core/ name no back end and no console (make seam-check; tools/deny-words.txt).
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The library version is NXGLUE_ABI (nxglue_abi.h, S2L F2): InputhostConfig.abi and InputhostHost.abi carry it.
#include "nxglue_abi.h"
#define INPUTHOST_VERSION_MAJOR 0
#define INPUTHOST_VERSION_MINOR 2
#define INPUTHOST_VERSION_PATCH 3
#define INPUTHOST_MAX_PLAYERS 8

// A field is present in a caller's struct when its size covers it
#define INPUTHOST_HAS(s, T, field) ((s)->size >= offsetof(T, field) + sizeof(((T *)0)->field))

typedef enum InputhostErr {
    INPUTHOST_OK = 0,
    INPUTHOST_E_INVALID = -1,        // NULL argument, small struct size, bad value
    INPUTHOST_E_ABI = -2,            // abi is not NXGLUE_ABI
    INPUTHOST_E_NO_PLAYER = -3,      // player index out of range (the out struct is zeroed)
    INPUTHOST_E_NO_DEVICE = -4,
    INPUTHOST_E_NOT_SUPPORTED = -5,  // declared, not implemented yet (one log line)
    INPUTHOST_E_BUSY = -6,           // a capture is running
    INPUTHOST_E_LIMIT = -7,
    INPUTHOST_E_DENIED = -8          // user input is blocked, or a setting is locked by the environment
} InputhostErr;

// ---- vocabulary (design 3.4)

// Logical pad buttons, by position. Bits 0-14, 16 and 17 have the same numbers as the graphics library's menu pad
// bits (its contract says so too); neither header includes the other.
enum {
    INPUTHOST_BTN_SOUTH = 1u << 0, INPUTHOST_BTN_EAST = 1u << 1, INPUTHOST_BTN_WEST = 1u << 2, INPUTHOST_BTN_NORTH = 1u << 3,
    INPUTHOST_BTN_BACK = 1u << 4, INPUTHOST_BTN_GUIDE = 1u << 5, INPUTHOST_BTN_START = 1u << 6,
    INPUTHOST_BTN_LSTICK = 1u << 7, INPUTHOST_BTN_RSTICK = 1u << 8,
    INPUTHOST_BTN_LSHOULDER = 1u << 9, INPUTHOST_BTN_RSHOULDER = 1u << 10,
    INPUTHOST_BTN_DPAD_UP = 1u << 11, INPUTHOST_BTN_DPAD_DOWN = 1u << 12, INPUTHOST_BTN_DPAD_LEFT = 1u << 13,
    INPUTHOST_BTN_DPAD_RIGHT = 1u << 14,
    INPUTHOST_BTN_LTRIGGER = 1u << 16, INPUTHOST_BTN_RTRIGGER = 1u << 17,   // above the trigger threshold
    INPUTHOST_BTN_MISC1 = 1u << 20, INPUTHOST_BTN_PADDLE1 = 1u << 21, INPUTHOST_BTN_PADDLE2 = 1u << 22,
    INPUTHOST_BTN_PADDLE3 = 1u << 23, INPUTHOST_BTN_PADDLE4 = 1u << 24, INPUTHOST_BTN_TOUCHPAD = 1u << 25,
    INPUTHOST_BTN_MISC2 = 1u << 26, INPUTHOST_BTN_MISC3 = 1u << 27, INPUTHOST_BTN_MISC4 = 1u << 28,
    INPUTHOST_BTN_MISC5 = 1u << 29, INPUTHOST_BTN_MISC6 = 1u << 30
};

// Host pad controls (the "host code" of a pad binding). 0-25 are the back end's gamepad buttons by position
// (the gamepad button numbers of the M2 back end's library, which asserts it), 26 and 27 the analog triggers as buttons.
// Ini names: inputhost_pad_name(). Host codes 0-14 map to the INPUTHOST_BTN_ bit of the same number.
enum {
    INPUTHOST_PADH_SOUTH = 0, INPUTHOST_PADH_EAST, INPUTHOST_PADH_WEST, INPUTHOST_PADH_NORTH, INPUTHOST_PADH_BACK,
    INPUTHOST_PADH_GUIDE, INPUTHOST_PADH_START, INPUTHOST_PADH_LSTICK, INPUTHOST_PADH_RSTICK,
    INPUTHOST_PADH_LSHOULDER, INPUTHOST_PADH_RSHOULDER, INPUTHOST_PADH_DPAD_UP, INPUTHOST_PADH_DPAD_DOWN,
    INPUTHOST_PADH_DPAD_LEFT, INPUTHOST_PADH_DPAD_RIGHT, INPUTHOST_PADH_MISC1, INPUTHOST_PADH_RPADDLE1,
    INPUTHOST_PADH_LPADDLE1, INPUTHOST_PADH_RPADDLE2, INPUTHOST_PADH_LPADDLE2, INPUTHOST_PADH_TOUCHPAD,
    INPUTHOST_PADH_MISC2, INPUTHOST_PADH_MISC3, INPUTHOST_PADH_MISC4, INPUTHOST_PADH_MISC5, INPUTHOST_PADH_MISC6,
    INPUTHOST_PADH_LTRIGGER = 26, INPUTHOST_PADH_RTRIGGER = 27, INPUTHOST_PADH_COUNT = 28
};
// Raw pad axes, back-end units: sticks -32768..32767 with y DOWN (as the back end reports), triggers 0..32767
enum { INPUTHOST_AXIS_LX = 0, INPUTHOST_AXIS_LY, INPUTHOST_AXIS_RX, INPUTHOST_AXIS_RY, INPUTHOST_AXIS_LT,
       INPUTHOST_AXIS_RT, INPUTHOST_AXIS_COUNT };
// Key codes are USB usage numbers (page 7): 4 = A ... 231 = right GUI. Names: inputhost_key_name().
#define INPUTHOST_KEY_COUNT 256

// Device classes, families and capability bits
enum { INPUTHOST_DEV_PAD = 1, INPUTHOST_DEV_KEYBOARD, INPUTHOST_DEV_MOUSE, INPUTHOST_DEV_TOUCH, INPUTHOST_DEV_SENSOR,
       INPUTHOST_DEV_FAKE, INPUTHOST_DEV_REMOTE };
// Families pick the button-prompt words only (label tables, data); nothing else in the core depends on them
enum { INPUTHOST_FAMILY_GENERIC = 0, INPUTHOST_FAMILY_XBOX, INPUTHOST_FAMILY_PLAYSTATION, INPUTHOST_FAMILY_NINTENDO,
       INPUTHOST_FAMILY_HANDHELD_BUILTIN, INPUTHOST_FAMILY_STEAM };
enum { INPUTHOST_CAP_RUMBLE = 1u << 0, INPUTHOST_CAP_TRIGGER_RUMBLE = 1u << 1, INPUTHOST_CAP_GYRO = 1u << 2,
       INPUTHOST_CAP_ACCEL = 1u << 3, INPUTHOST_CAP_ANALOG_TRIGGERS = 1u << 4, INPUTHOST_CAP_TOUCHPAD = 1u << 5,
       INPUTHOST_CAP_LED = 1u << 6, INPUTHOST_CAP_PLAYER_INDICATOR = 1u << 7,
       INPUTHOST_CAP_AXIS_DPAD = 1u << 8 };   // device fact (back end): the D-pad is the left stick axes (no hat)

// ---- the port's layout: its names for the logical controls (design 3.4). NULL layout: position names.
enum { INPUTHOST_CTL_BUTTON = 0, INPUTHOST_CTL_STICK_DIR = 1 };
// Stick directions (INPUTHOST_CTL_STICK_DIR controls: keyboard-bound only; a pad's sticks stay its sticks)
enum { INPUTHOST_DIR_LS_UP = 0, INPUTHOST_DIR_LS_DOWN, INPUTHOST_DIR_LS_LEFT, INPUTHOST_DIR_LS_RIGHT,
       INPUTHOST_DIR_RS_UP, INPUTHOST_DIR_RS_DOWN, INPUTHOST_DIR_RS_LEFT, INPUTHOST_DIR_RS_RIGHT };
typedef struct InputhostControl {
    uint32_t kind;        // INPUTHOST_CTL_*
    uint32_t bit;         // BUTTON: one INPUTHOST_BTN_* bit; STICK_DIR: INPUTHOST_DIR_*
    const char *label;    // "A", "Left stick Up" (menu rows, logs)
    const char *ini;      // "a", "ls_up": bind_pad_<ini> / bind_key_<ini>, pointer_modifier = <ini>
    const char *script;   // "A", "STICK_UP": the script grammar (NULL: not scriptable)
    int16_t def_pad;      // default host pad code (INPUTHOST_PADH_*), -1 none
    int16_t def_key;      // default key (USB usage), 0 none
} InputhostControl;
typedef struct InputhostLayout {
    uint32_t size;
    const char *name;                    // logged, written in trace headers
    uint32_t count;                      // <= 32
    const InputhostControl *controls;    // index = the "control" argument of the binding calls
} InputhostLayout;
#define INPUTHOST_MAX_CONTROLS 32

// ---- host table and config
typedef struct InputhostHost {
    uint32_t size, abi;                                    // abi: NXGLUE_ABI
    void *ctx;
    void (*log)(void *ctx, int level, const char *msg);    // 0 error, 1 warning, 2 info, 3 debug; one line with '\n'
    uint64_t (*now_ns)(void *ctx);                         // monotonic; tests pass a virtual clock. NULL: CLOCK_MONOTONIC
    void (*notify)(void *ctx, uint32_t event_mask);        // INPUTHOST_EV_* bits: events are queued (inputhost_event_next)
    int (*mouse_grab)(void *ctx, int relative);            // optional (M5)
    void (*settings_dirty)(void *ctx);                     // optional: a value changed from the menu or a capture
} InputhostHost;

enum { INPUTHOST_CFG_UI_GATE = 1u << 0,   // the port's menu gates pad input: it calls inputhost_ui_result (5.1)
       INPUTHOST_CFG_POINTER = 1u << 1,   // the game has a motion pointer: the pointer_* settings act on the player state
       INPUTHOST_CFG_TOUCH = 1u << 2 };   // the game reads the touch screen (menu rows; the surface: inputhost_touch_surface)

typedef struct InputhostConfig {
    uint32_t size, abi;
    const InputhostHost *host;
    const InputhostLayout *layout;                         // NULL: position names; copied by pointer, must outlive the instance
    uint32_t max_players;                                  // 1..8 (policy single: player 0 only is driven; multi: all)
    const char *port_prefix;                               // the port's env prefix alias ("P_"), data only; NULL none
    uint32_t motion_rate_hz;                               // 0: samples as they come (M2)
    uint32_t flags;                                        // INPUTHOST_CFG_*
    // optional from here (INPUTHOST_HAS); with INPUTHOST_CFG_POINTER:
    uint32_t pointer_activity;                             // INPUTHOST_BTN_* bits that count as pointer use (pointer_hide)
    uint32_t pointer_recenter;                             // the INPUTHOST_BTN_* bit the game recentres on (pointer_recenter's target)
} InputhostConfig;

typedef struct InputhostInstance InputhostInstance;

// ---- states
// The per-player state: wait-free from any thread, the newest state (no frame latch). Design 4.5, CONTRACTS 3.
typedef struct InputhostPlayerState {
    uint32_t size;
    uint32_t connected;        // 0: slot empty (all else zero)
    uint32_t buttons;          // INPUTHOST_BTN_* after gate, bindings, merge and script
    int32_t lx, ly, rx, ry;    // -32767..32767, y up, after shaping
    int32_t lt, rt;            // 0..32767
    uint32_t caps;             // INPUTHOST_CAP_* of the device(s) behind the slot
    uint32_t family;           // INPUTHOST_FAMILY_*
    uint32_t builtin;          // 1: the machine's own controls
    uint64_t seq;              // bumps whenever any field changed
    uint64_t t_ns;             // host time of the newest event folded in
} InputhostPlayerState;

typedef struct InputhostPlayerInfo {
    uint32_t size;
    uint32_t connected;
    uint32_t device_id;        // the device that owns rumble, light and family (single: the last used pad); 0 keyboard only
    uint32_t device_count;     // pads driving the slot
    uint32_t family, caps, builtin;
    char name[64];             // that device's name, "Keyboard" when none
} InputhostPlayerInfo;

// A fixed-layout pad (the UI path): INPUTHOST_BTN_* bits, sticks y up after shaping
typedef struct InputhostPadState {
    uint32_t size;
    uint32_t buttons;
    int32_t lx, ly, rx, ry, lt, rt;
} InputhostPadState;
enum { INPUTHOST_UI_MASK_GAME = 1u << 0, INPUTHOST_UI_OPEN = 1u << 1 };   // inputhost_ui_result flags

enum { INPUTHOST_FOCUS_GAME = 0, INPUTHOST_FOCUS_UI, INPUTHOST_FOCUS_TEXT, INPUTHOST_FOCUS_NONE };

enum { INPUTHOST_EV_DEVICE_ADDED = 1u << 0, INPUTHOST_EV_DEVICE_REMOVED = 1u << 1, INPUTHOST_EV_PLAYER_CHANGED = 1u << 2,
       INPUTHOST_EV_CHORD = 1u << 3, INPUTHOST_EV_CAPTURE_DONE = 1u << 4, INPUTHOST_EV_FAMILY_CHANGED = 1u << 5 };
typedef struct InputhostEvent {
    uint32_t size;
    uint32_t type;             // one INPUTHOST_EV_* bit
    int32_t player;            // -1 none
    uint32_t device_id;
    int32_t a, b;              // CAPTURE_DONE: a = INPUTHOST_CAPTURE_* result, b = the control swapped with (-1)
} InputhostEvent;

typedef struct InputhostRumble {
    uint32_t size;
    float low, high;           // band amplitudes 0..1 (non-finite = 0), before the curve
    float reserved_low_hz, reserved_high_hz;   // ignored (lib-rename F6: were low_hz / high_hz, never read)
} InputhostRumble;

enum { INPUTHOST_CAPTURE_NONE = 0, INPUTHOST_CAPTURE_WAITING, INPUTHOST_CAPTURE_SET, INPUTHOST_CAPTURE_SWAPPED,
       INPUTHOST_CAPTURE_CANCELLED, INPUTHOST_CAPTURE_TIMEOUT, INPUTHOST_CAPTURE_RESET };
typedef struct InputhostCapture {
    uint32_t size;
    uint32_t state;            // INPUTHOST_CAPTURE_*: WAITING while running, else the last result
    int32_t player, dev_class, control, other;   // other: the control that swapped with it, -1
    int32_t ms_left;
    uint32_t serial;           // bumps on every result
} InputhostCapture;

// ---- settings (design 6, CONTRACTS 1.6)
enum { INPUTHOST_ORIGIN_DEFAULT = 0, INPUTHOST_ORIGIN_PORT, INPUTHOST_ORIGIN_INI, INPUTHOST_ORIGIN_MENU,
       INPUTHOST_ORIGIN_ENV };
enum { INPUTHOST_SET_BOOL = 1, INPUTHOST_SET_INT, INPUTHOST_SET_FLOAT, INPUTHOST_SET_CHOICE, INPUTHOST_SET_CONTROL,
       INPUTHOST_SET_STRING };
enum { INPUTHOST_AUD_PLAYER = 0, INPUTHOST_AUD_ADVANCED, INPUTHOST_AUD_DEBUG };
typedef struct InputhostSettingInfo {
    uint32_t size;
    const char *name;          // ini key ("stick_deadzone"); env NXGLUE_<NAME upper> (env_only: INPUTHOST_<ALIAS>, port <prefix><ALIAS>)
    const char *alias;         // env_only rows: the developer list key ("NXGLUE_DEBUG_SCRIPT:input" for script); NULL otherwise
    uint32_t type, audience;
    uint32_t live;             // 1: applies at once; 0: at the next start
    uint32_t env_only;         // 1: never in the ini (test controls)
    double min, max;           // INT / FLOAT bounds (values outside are clamped)
    const char *def;           // the default as text
    const char *const *choices;
    uint32_t choice_count;
    const char *desc;
} InputhostSettingInfo;
typedef struct InputhostSetting {
    uint32_t size;
    uint32_t origin;           // INPUTHOST_ORIGIN_*: ENV = locked for the menu
    int32_t i;                 // BOOL, INT, CHOICE index, CONTROL index (-1 none)
    double f;                  // FLOAT (and INT as a double)
    char text[192];            // the value as the ini writes it
} InputhostSetting;

// ---- calls
const char *inputhost_version_string(void);   // "input-host <major>.<minor>.<patch> abi <N> (<git rev>)"

// lifecycle: config-then-create; succeeds completely or leaves nothing (*out NULL). Logs the version string.
// The environment (INPUTHOST_*, <prefix>*) is read here; port defaults (ORIGIN_PORT) and ini keys come after.
// (3) the port profile file this run reads (framework CONTRACTS 3.1, shared/profile; an app of many port units gives
// the selected unit's). Call it before inputhost_create (the file is read there, once per process); NXGLUE_PROFILE
// (the player's or launcher's) still wins. path NULL = the default (nxglue.profile beside the executable), "none" =
// no profile. INPUTHOST_OK; INPUTHOST_E_DENIED the file was already read (nothing changes; logged on stderr);
// INPUTHOST_E_INVALID the path is too long.
InputhostErr inputhost_profile_use(const char *path);
InputhostErr inputhost_create(const InputhostConfig *cfg, InputhostInstance **out);
void inputhost_destroy(InputhostInstance *ih);   // stops every motor, detaches the back ends' devices

// time: once per presented frame (scripts, injected holds, capture timeout). Returns INPUTHOST_FRAME_* bits.
enum { INPUTHOST_FRAME_UI_CHANGED = 1u << 0 };   // the UI pad changed (host script): feed the menu again
uint32_t inputhost_frame(InputhostInstance *ih, uint64_t frame_no);

// the per-frame "player N state" query
InputhostErr inputhost_player_state(InputhostInstance *ih, int player, InputhostPlayerState *out);
InputhostErr inputhost_player_info(InputhostInstance *ih, int player, InputhostPlayerInfo *out);
InputhostErr inputhost_keys_state(InputhostInstance *ih, uint8_t usage_bits[32]);   // the user's keys (not the script's)
InputhostErr inputhost_text_next(InputhostInstance *ih, char *utf8, int cap);      // E_NO_DEVICE: queue empty
// Motion (M2, CONTRACTS 3 #20): a fixed-rate history (InputhostConfig.motion_rate_hz, default 200 per second) in the
// library's motion frame: x right, y away from the user, z up; gyro in turns per second about those axes, accel in G.
enum { INPUTHOST_MOTION_CONNECTED = 1u << 0,
       INPUTHOST_MOTION_STALE = 1u << 1,     // the pad's gyro gave no reading for 100 ms: zero angular velocity
       INPUTHOST_MOTION_HIDDEN = 1u << 2,    // no pointer input for pointer_hide seconds (set at read time)
       INPUTHOST_MOTION_VIRTUAL = 1u << 3 }; // a stick or the touchpad turned the (virtual) controller in this sample
typedef struct InputhostMotionSample {
    uint32_t size, flags;      // INPUTHOST_MOTION_*
    uint64_t seq;              // 1, 2, ...: one per sample
    uint64_t t_ns;             // the sample's time (host clock)
    uint32_t dt_ns, reserved;  // the sample period
    float gyro[3], accel[3];
    float angle[3];            // turns, integrated
    float dir[9];              // the controller's axes in the world, three rows
} InputhostMotionSample;
typedef struct InputhostPointer {
    uint32_t size;
    uint32_t source;           // 0 none, 1 the pad's gyro, 2 a stick, 3 the pad's touchpad
    uint32_t hidden;           // 1: no pointer input for pointer_hide seconds
    uint32_t modifier;         // 1: pointer_modifier is held
    float x, y;                // M5 (mouse, touch): 0
} InputhostPointer;
// ---- the guest touch surface (CONTRACTS 1.9, r11): one finger on a screen the game reads as w x h pixels
// The port declares the surface's size (a value of its console, e.g. its touch screen's pixels) and tells where the
// surface is drawn in the window each frame; input-host maps the mouse, a touch screen, a pad's touchpad and the
// virtual stylus (setting touch_stylus) into surface pixels. One point at a time: the first press inside the drawn
// surface owns it until its release; a drag past an edge stays on the edge pixel.
// The first 40 bytes of InputhostTouchPoint are the touch contract's (research android-touch-contract 3.3, owner
// 11-14); source, px and py are appended for the surface.
enum { INPUTHOST_TOUCH_SRC_MOUSE = 1,      // the window's mouse, left button (inputhost_be_touch id 0)
       INPUTHOST_TOUCH_SRC_SCREEN = 2,     // a touch screen's finger (inputhost_be_touch id != 0)
       INPUTHOST_TOUCH_SRC_TOUCHPAD = 3,   // a pad's touchpad, the whole pad = the whole surface (touch_stylus = touchpad)
       INPUTHOST_TOUCH_SRC_STYLUS = 4 };   // the virtual stylus: a stick or the gyro moves it, touch_stylus_button presses
// bit 0 is the touch contract's INPUTHOST_TOUCHF_POINTER (not built); the high byte its screen index (later)
enum { INPUTHOST_TOUCHF_HIDDEN = 1u << 1 };   // the surface is not drawn now: the point mapped through the last place
typedef struct InputhostTouchPoint {
    uint32_t size;             // in: sizeof(InputhostTouchPoint)
    uint32_t id;               // stable while the point is down (0: one finger)
    float x, y;                // 0..1 of the surface, from the top left, clamped (not rounded)
    float pressure;            // 0..1 (1: the source has none)
    uint32_t flags;            // INPUTHOST_TOUCHF_*
    uint64_t t_down_ns;        // host clock at the press
    uint64_t seq;              // +1 on every change of the point
    uint32_t source;           // INPUTHOST_TOUCH_SRC_*
    int32_t px, py;            // surface pixels: 0 .. w - 1, 0 .. h - 1 (floor of x * w, y * h)
    uint32_t reserved;         // 0
} InputhostTouchPoint;
// Where the surface is drawn, in window pixels (as a renderer's screen rectangles give it: the drawn rectangle,
// rotation included; letterbox bars are outside it). rot: quarter turns clockwise of the surface's image.
typedef struct InputhostTouchPlace {
    uint32_t size;             // sizeof(InputhostTouchPlace)
    uint32_t visible;          // 0: not drawn now; points still map through this rectangle (pass the last one drawn),
                               //    clamped to it, and carry INPUTHOST_TOUCHF_HIDDEN
    float x, y, w, h;          // the rectangle (w, h > 0)
    uint32_t rot;              // 0..3
    uint32_t reserved;         // 0
} InputhostTouchPlace;
// The virtual stylus's cursor (touch_stylus = left_stick, right_stick or gyro), for the port to draw
typedef struct InputhostTouchCursor {
    uint32_t size;             // in: sizeof(InputhostTouchCursor)
    uint32_t active;           // 1: the stylus is on and a surface is declared (else all below 0)
    uint32_t down;             // 1: the stylus presses now
    uint32_t reserved;         // 0
    int32_t x, y;              // surface pixels
    float wx, wy;              // the cursor's centre in window pixels through the last place, or on its inset (stylus
                               // INSETS); 0, 0 before one
} InputhostTouchCursor;
// Newest first, the samples with seq > after_seq (at most cap); makes the samples due on the host clock. sensor 0.
InputhostErr inputhost_motion_read(InputhostInstance *ih, int player, int sensor, uint64_t after_seq,
                                   InputhostMotionSample *out, int cap, int *count);
InputhostErr inputhost_pointer_state(InputhostInstance *ih, int player, InputhostPointer *out);
// The surface's size in pixels, any time (w = h = 0: no surface; presses are ignored, a held point is released).
// E_INVALID: only one of w, h is 0, or either is above 65535.
InputhostErr inputhost_touch_surface(InputhostInstance *ih, uint32_t w, uint32_t h);
// Where the surface is drawn now: once a frame, or when it moves (NULL: nowhere; presses on it are ignored, a point held
// through it is released; insets: inputhost_touch_insets). Any thread. E_INVALID: size, w or h not above 0, rot above
// 3, reserved not 0 (nothing changes).
InputhostErr inputhost_touch_place(InputhostInstance *ih, const InputhostTouchPlace *place);
// The points touching the surface now (0 or 1); each out[i].size is set by the caller. *count = the points written.
// E_INVALID: NULL, cap < 0, a small size.
InputhostErr inputhost_touch_state(InputhostInstance *ih, InputhostTouchPoint *out, int cap, int *count);
// The virtual stylus's cursor. E_INVALID: NULL or a small size.
InputhostErr inputhost_touch_cursor(InputhostInstance *ih, InputhostTouchCursor *out);
// ---- touch insets, tap rows, a stylus confined to the insets (CONTRACTS 1.10, r12; proposal
// input-host/20261215-screen-insets-touch). Additive: inputhost_touch_place keeps its meaning (the whole surface).
// Insets: parts of the surface drawn elsewhere in the window (a second screen's UI lifted into the main screen), each
// a window rectangle showing a source rectangle of the surface. A DOWN inside an inset (insets before the whole place,
// the last drawn first) starts the point at the mapped surface pixel; while held it follows the pointer at that
// inset's scale and may leave the crop (clamped to the surface). With insets that take touch, a hidden whole place
// no longer catches every press: a DOWN on no drawn place does nothing.
#define INPUTHOST_TOUCH_MAX_INSETS 32
enum { INPUTHOST_TOUCHF_INSET = 1u << 2 };     // InputhostTouchPoint.flags: the point started on an inset
enum { INPUTHOST_INSETF_NOTOUCH = 1u << 0 };   // display only: touch and the stylus pass it by
enum { INPUTHOST_STYLUS_WHOLE = 0,             // the stylus roams the whole surface (as before)
       INPUTHOST_STYLUS_INSETS = 1 };          // while the whole place is not shown: the cursor moves in window space
                                               // over the insets only and hops to the next inset at an edge
typedef struct InputhostTouchInset {
    float x, y, w, h;          // window pixels, drawn (w, h > 0)
    float sx, sy, sw, sh;      // the surface pixels it shows (sw, sh > 0)
    uint32_t rot;              // 0..3 quarter turns clockwise (as InputhostTouchPlace)
    uint32_t flags;            // INPUTHOST_INSETF_*
} InputhostTouchInset;
typedef struct InputhostTouchInsets {
    uint32_t size;             // sizeof(InputhostTouchInsets)
    uint32_t n;                // 0..INPUTHOST_TOUCH_MAX_INSETS, in drawing order
    uint32_t stylus;           // INPUTHOST_STYLUS_* (a port value, not a player row)
    uint32_t stylus_on;        // 1: the stylus is on now even with touch_stylus off (then the right stick); the
                               //    player's row is unchanged (a touch-only menu state). 0: the row decides
    InputhostTouchInset inset[INPUTHOST_TOUCH_MAX_INSETS];
} InputhostTouchInsets;
// Once a frame, beside inputhost_touch_place (NULL or n = 0: none, stylus whole, stylus_on 0). Any thread.
// E_INVALID: size, n, a rectangle, rot, flags or stylus out of range (nothing changes).
InputhostErr inputhost_touch_insets(InputhostInstance *ih, const InputhostTouchInsets *insets);
// Tap rows: a port action touches a surface point while it is pressed (pad-only play of touch-only UI), whether or
// not that part is drawn. A row starts on its action's press when the point is free; a real touch takes the point
// from a tap (the row is done until the next press).
#define INPUTHOST_TOUCH_MAX_TAPS 16
enum { INPUTHOST_TAP_TAP = 0,    // down for 2 presented frames from the action's press
       INPUTHOST_TAP_HOLD = 1 }; // down while the action is held
enum { INPUTHOST_TOUCH_SRC_TAP = 5 };   // InputhostTouchPoint.source: a tap row
typedef struct InputhostTouchTap {
    uint32_t action;           // port action index (0 .. INPUTHOST_MAX_ACTIONS - 1; its group must be on)
    uint32_t mode;             // INPUTHOST_TAP_*
    int32_t x, y;              // surface pixels (clamped to the surface)
    uint32_t active;           // 0: this row does nothing now (not in the current state)
    uint32_t reserved;         // 0
} InputhostTouchTap;
typedef struct InputhostTouchTaps {
    uint32_t size;             // sizeof(InputhostTouchTaps)
    uint32_t n;                // 0..INPUTHOST_TOUCH_MAX_TAPS
    InputhostTouchTap tap[INPUTHOST_TOUCH_MAX_TAPS];
} InputhostTouchTaps;
// Replaces the tap rows (NULL or n = 0: none; a tap holding the point lets go when its row goes or turns inactive).
// E_INVALID: size, n, action, mode, x or y (0..65535) or reserved out of range (nothing changes).
InputhostErr inputhost_touch_taps(InputhostInstance *ih, const InputhostTouchTaps *taps);

// menu / UI path (design 5.1): ui_state is never through bindings; ui_result says what the menu let through
InputhostErr inputhost_ui_state(InputhostInstance *ih, InputhostPadState *out);
InputhostErr inputhost_ui_result(InputhostInstance *ih, const InputhostPadState *game, uint32_t flags);
InputhostErr inputhost_focus_set(InputhostInstance *ih, uint32_t focus);
int inputhost_pad_masked(InputhostInstance *ih);   // 1 while the last inputhost_ui_result carried MASK_GAME (the game gets no pad), else 0
void inputhost_viewport(InputhostInstance *ih, int x, int y, int w, int h, int win_w, int win_h);   // M5 (stored)

int inputhost_event_next(InputhostInstance *ih, InputhostEvent *out);   // 1 = one event, 0 = none

// output
InputhostErr inputhost_rumble(InputhostInstance *ih, int player, int actuator, const InputhostRumble *r);   // actuator 0/1
void inputhost_rumble_stop_all(InputhostInstance *ih);
InputhostErr inputhost_light(InputhostInstance *ih, int player, uint8_t r, uint8_t g, uint8_t b);           // M5

// players. Single: granted 1, assign / swap E_NOT_SUPPORTED. Multi (r8): granted = the players with a pad (at least
// 1) clamped to min .. min(max, max_players); assign moves a pad to a player (that player's pad takes the pad's old
// player, or a free one, or waits); swap exchanges two players' pads. E_NO_DEVICE: not a driving pad.
InputhostErr inputhost_players_request(InputhostInstance *ih, int min, int max, int *granted);
InputhostErr inputhost_assign(InputhostInstance *ih, int player, uint32_t device_id);
InputhostErr inputhost_swap(InputhostInstance *ih, int player_a, int player_b);

// bindings (by role: per player and device class, any pad of the class) and capture
// host_code: INPUTHOST_DEV_PAD an INPUTHOST_PADH_* code, INPUTHOST_DEV_KEYBOARD a key usage; -1 / 0 = none
InputhostErr inputhost_bind_get(InputhostInstance *ih, int player, int dev_class, int control, int *host_code);
InputhostErr inputhost_bind_set(InputhostInstance *ih, int player, int dev_class, int control, int host_code);   // swaps on conflict
InputhostErr inputhost_bind_reset(InputhostInstance *ih, int player, int dev_class);
InputhostErr inputhost_capture_begin(InputhostInstance *ih, int player, int dev_class, int control, int timeout_ms);
InputhostErr inputhost_capture_cancel(InputhostInstance *ih);
InputhostErr inputhost_capture_status(InputhostInstance *ih, InputhostCapture *out);
// The host control now driving `control` for the player, in the family's words ("Cross", "B", "K"); "(none)"
const char *inputhost_label(InputhostInstance *ih, int player, int control);
const char *inputhost_pad_name(int host_code);        // ini name: "south" .. "rtrigger"; NULL out of range
int inputhost_pad_from_name(const char *name);        // -1 unknown
const char *inputhost_key_name(int usage);            // "K", "Keypad 0", "Return"; NULL unnamed
int inputhost_key_from_name(const char *name);        // 0 unknown (case-insensitive)
const char *inputhost_pad_label(int host_code, uint32_t family);   // "A" / "Cross" / "B" by family
int inputhost_control_from_name(InputhostInstance *ih, const char *ini_name);   // layout index, -1 unknown

// settings, ini, menu rows
int inputhost_setting_count(void);
InputhostErr inputhost_setting_info(int index, InputhostSettingInfo *out);
InputhostErr inputhost_setting_get(InputhostInstance *ih, const char *name, InputhostSetting *out);
InputhostErr inputhost_setting_set(InputhostInstance *ih, const char *name, const char *value, int origin);
int inputhost_config_kv(InputhostInstance *ih, const char *key, const char *value);   // 1 = the key was ours
// Emits every ini setting (its non-environment value) and the non-default bindings, in a fixed order
void inputhost_config_save(InputhostInstance *ih, void (*emit)(void *u, const char *key, const char *value), void *u);
// Menu rows (CONTRACTS 1.7, r3): the standard controller rows, the same wording and order in every port. A port puts
// them on its controls page (or converts them, as include/inputhost_setdesc.h does) and keeps its own rows apart.
enum { INPUTHOST_MENU_PAD = 0, INPUTHOST_MENU_VIBRATION, INPUTHOST_MENU_POINTER, INPUTHOST_MENU_ADVANCED,
       INPUTHOST_MENU_SECTIONS, INPUTHOST_MENU_ALL = -1 };
#define INPUTHOST_MENU_MAX_ROWS 32
typedef struct InputhostMenuRow {
    uint32_t size;
    uint32_t section;          // INPUTHOST_MENU_*
    uint32_t order;            // section * 100 + position: the sort key, equal in every port
    int32_t setting;           // the inputhost_setting_info index
    const char *name;          // the setting (ini key)
    const char *label;         // at most 26 printable ASCII characters
    const char *help;          // one line (the setting's description)
    const char *unit;          // "%", " s"; NULL none
    uint32_t type;             // INPUTHOST_SET_BOOL, _INT, _FLOAT, _CHOICE, _CONTROL
    uint32_t audience, live;   // INPUTHOST_AUD_*; live 1: applies at once
    // the menu's integer form: INT the value, FLOAT round(value * scale), BOOL 0 / 1, CHOICE the choice index,
    // CONTROL the layout control (-1 none); min, max, step and def are in that form
    int32_t min, max, step, def, scale;
    uint32_t choice_count;     // CHOICE, CONTROL (None, then the layout's buttons): inputhost_menu_choice
} InputhostMenuRow;
// The rows of one section (or INPUTHOST_MENU_ALL), in order, for this instance. The pointer section is listed only
// when the game uses a pointer-type input (INPUTHOST_CFG_POINTER or INPUTHOST_CFG_TOUCH) and pointer_rows = auto, or
// pointer_rows = on; never with pointer_rows = off. A row not listed keeps its setting valid (ini, environment).
// E_LIMIT: cap too small (*count = the number needed, nothing written past cap).
InputhostErr inputhost_menu_rows(InputhostInstance *ih, int section, InputhostMenuRow *out, int cap, int *count);
// The game's pointer-type inputs as the port found them after loading the game (its imports are bound only then):
// uses = INPUTHOST_CFG_POINTER (motion) | INPUTHOST_CFG_TOUCH, or 0. From this call on the pointer gate above reads
// these bits instead of the config's flags (which keep their meaning for the player state); a menu built before it
// follows, since a list's state asks inputhost_menu_rows again. Other bits: E_INVALID. One info line per call.
InputhostErr inputhost_menu_game_uses(InputhostInstance *ih, uint32_t uses);
// Every row, no gating: for a static settings list made before the instance. layout NULL: the position layout.
InputhostErr inputhost_menu_rows_all(const InputhostLayout *layout, int section, InputhostMenuRow *out, int cap,
                                     int *count);
// Choice k (0 .. choice_count - 1) of a CHOICE or CONTROL row: its menu value, label and ini text (a CONTROL
// label is the layout's, which may be longer than a menu's choice field). layout: the instance's (NULL: the position layout).
InputhostErr inputhost_menu_choice(const InputhostLayout *layout, const InputhostMenuRow *row, int k, int32_t *value,
                                   const char **label, const char **text);

// ---- port actions (ABI 2, CONTRACTS 1.8): named actions a port declares (warps, cheat toggles, a stand-in's
// controls). Each has a pad and a key binding per player; the binding, capture and label calls take
// control = INPUTHOST_ACTION(i) for action i (remap rows reuse the layout-control code), the ini keys are
// bind_pad_act_<id> / bind_key_act_<id> (declare before inputhost_config_kv). Groups (0..31, off at first) switch sets
// of actions: while off, their bindings do nothing and the controls reach the game untouched; while on, a WITHHOLD
// action's bound pad control and key are hidden from the game. Nothing changes for a port that declares none.
#define INPUTHOST_MAX_ACTIONS 32
#define INPUTHOST_ACTION_BASE 64
#define INPUTHOST_ACTION(i) (INPUTHOST_ACTION_BASE + (i))
enum { INPUTHOST_ACT_REPEAT = 1u << 0,     // one more press every 250 ms while held
       INPUTHOST_ACT_WITHHOLD = 1u << 1 }; // its bound controls do not reach the game while its group is on
typedef struct InputhostActionDesc {
    uint32_t size;        // sizeof(InputhostActionDesc)
    const char *id;       // [a-z0-9_], at most 23 characters, unique (copied)
    const char *label;    // the remap row's text, at most 26 printable ASCII characters (copied)
    int16_t def_pad;      // default host pad code (INPUTHOST_PADH_*), -1 none
    int16_t def_key;      // default key (USB usage), 0 none
    uint32_t flags;       // INPUTHOST_ACT_*
    uint32_t group;       // 0..31
} InputhostActionDesc;
// Screen actions (CONTRACTS 1.8; header only, no ABI step): the rows a port whose game shows several screens puts
// in its action table, in this order, from action index k: toggle the second screen, cycle the layouts, peek (held).
// Unbound by default (the renderer's own stick-click hotkeys stay the default); WITHHOLD, so a bound control does not
// reach the game while `group` is on. Each frame the port hands inputhost_action_poll's (pressed >> k) & 7 and
// (held >> k) & 7 to the renderer's screen-action call (bits: 1 toggle, 2 cycle, 4 peek held).
// Ini keys bind_pad_act_screen_toggle .. bind_key_act_screen_peek.
#define INPUTHOST_SCREEN_ACTIONS_N 3
#define INPUTHOST_SCREEN_ACTIONS(group)                                                                                \
    {sizeof(InputhostActionDesc), "screen_toggle", "Second screen on/off", -1, 0, INPUTHOST_ACT_WITHHOLD, (group)},    \
    {sizeof(InputhostActionDesc), "screen_cycle", "Next screen layout", -1, 0, INPUTHOST_ACT_WITHHOLD, (group)},       \
    {sizeof(InputhostActionDesc), "screen_peek", "Peek second screen", -1, 0, INPUTHOST_ACT_WITHHOLD, (group)}
// The screen-swap action (CONTRACTS 1.8 r11; header only): one row a port with a second screen puts right after its
// INPUTHOST_SCREEN_ACTIONS rows (action index k + 3): swap which screen is large. Unbound by default, WITHHOLD. The
// port hands (pressed >> (k + 3)) & 1 to the renderer's swap (the layout and the swap are the renderer's; input-host
// only names the control). Ini keys bind_pad_act_screen_swap / bind_key_act_screen_swap.
#define INPUTHOST_SCREEN_SWAP_ACTION(group)                                                                            \
    {sizeof(InputhostActionDesc), "screen_swap", "Swap screens", -1, 0, INPUTHOST_ACT_WITHHOLD, (group)}
typedef struct InputhostActionInfo {
    uint32_t size;        // in: sizeof(InputhostActionInfo)
    const char *id, *label;   // valid until the next inputhost_actions_declare
    uint32_t flags, group;
    uint32_t enabled;     // its group is on
    int32_t pad, key;     // the player's bindings (-1 / 0 none)
    int32_t control;      // INPUTHOST_ACTION(i): for inputhost_bind_*, inputhost_capture_begin, inputhost_label
} InputhostActionInfo;
// Replaces the table (n = 0 clears it); bindings go to the defaults. E_INVALID: a bad desc (nothing changed).
InputhostErr inputhost_actions_declare(InputhostInstance *ih, const InputhostActionDesc *actions, int n);
// A group comes on with its actions latched: one already held is pressed only after a release.
InputhostErr inputhost_action_group_enable(InputhostInstance *ih, uint32_t group, int on);
// Bit i = action i. pressed: presses (and repeats) since the last poll, then cleared; held: held now. Either may be NULL.
InputhostErr inputhost_action_poll(InputhostInstance *ih, int player, uint32_t *pressed, uint32_t *held);
// Action i (0 .. declared - 1) for the player's remap rows. E_LIMIT past the last.
InputhostErr inputhost_action_info(InputhostInstance *ih, int player, int i, InputhostActionInfo *out);
// test and automation: logical buttons held for `frames` presented frames (passes the gate, as scripts do)
InputhostErr inputhost_inject(InputhostInstance *ih, int player, uint32_t buttons, int frames);

#ifdef __cplusplus
}
#endif
