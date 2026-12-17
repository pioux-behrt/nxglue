// src/core/internal.h: the core's private state (one InputhostInstance) and the helpers its files share.
// Locks (CONTRACTS 3 #9, #10): dev_mu (device table and every output call) before st_mu (pipeline, bindings,
// settings, events); q_mu (log and notify queue) is a leaf. Callbacks run only from ih__flush, with no lock held.
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>

#include "inputhost_test.h"

#define API __attribute__((visibility("default")))
#define IH_MAX_DEV 16
#define IH_LOGQ 64
#define IH_EVQ 32
#define IH_NCTL INPUTHOST_MAX_CONTROLS

// ---- settings (settings.c); the order is the table's (settings.tsv)
enum {
    S_VIBRATION, S_VIBRATION_STRENGTH, S_VIBRATION_CURVE, S_VIBRATION_CURVE_EXP, S_VIBRATION_CURVE_MIX, S_VIBRATION_FLOOR,
    S_STICK_DEADZONE, S_TRIGGER_THRESHOLD, S_AXIS_DPAD,
    S_POINTER_SOURCE, S_POINTER_STICK, S_POINTER_MODIFIER, S_POINTER_RECENTER, S_POINTER_SPEED, S_POINTER_ACCEL,
    S_POINTER_HIDE, S_POINTER_TOUCHPAD, S_POINTER_TOUCHPAD_CLICK,
    S_PLAYERS, S_ASSIGN_RECLAIM, S_RECLAIM_IDLE_S, S_PLAYER_LEDS, S_KEYBOARD_PLAYER, S_POINTER_ROWS,
    S_SCRIPT, S_HOST_SCRIPT, S_BIND_TEST, S_NO_USER_INPUT, S_LOG_RUMBLE, S_LOG_ASSIGN, S_PAD_TYPE, S_RECORD, S_GYRO_TEST,
    S_SCRIPT_LOG,
    // motion gestures on buttons (proposal 20261202-virtual-motion; appended: the older indices stay)
    S_MOTION_BUTTONS, S_MOTION_SHAKE, S_MOTION_FLICK_UP, S_MOTION_FLICK_DOWN, S_MOTION_FLICK_FORWARD, S_MOTION_TILT,
    S_MOTION_STRENGTH, S_MOTION_GESTURES,
    // the guest touch surface's virtual stylus (proposal input-host/20261214-screen-touch; appended)
    S_TOUCH_STYLUS, S_TOUCH_STYLUS_SPEED, S_TOUCH_STYLUS_BUTTON,
    S_COUNT
};
enum { CURVE_LINEAR, CURVE_BOOST, CURVE_STRONG, CURVE_CUSTOM };
enum { PROWS_AUTO, PROWS_ON, PROWS_OFF };
enum { ADPAD_AUTO, ADPAD_ON, ADPAD_OFF };
enum { PLAYERS_SINGLE, PLAYERS_AUTO, PLAYERS_FIXED, PLAYERS_MULTI };   // (the players row's choices, settings.c k_players)

typedef struct SetVal {
    uint32_t origin;
    int32_t i;
    double f;
    char text[192];
    char *big;                   // STRING: the whole value (scripts run to kilobytes); text holds its start
} SetVal;
static inline const char *ih__str(const struct InputhostInstance *ih, int idx);

typedef struct Dev {
    int used, removed;
    InputhostDeviceInfo info;
    InputhostDeviceOps ops;
    void *ctx;
    int blocked;                 // user input is off and the device is not synthetic: it drives nothing
    int raw_sticks;              // the host script's pad: sticks given y up, unshaped
    uint32_t host;               // host pad controls held, INPUTHOST_PADH_ bits 0..25 (triggers: from the axes)
    int32_t axis[INPUTHOST_AXIS_COUNT];
    uint8_t seen_mid, ext_jumps, in_ext;  // left stick axes: seen part-way (15..85 %); jumps to the end (>= 85 %) counted (saturating); axis x at the end (bit x): digital-axis detection
    uint64_t active_ns;          // last press or stick past the deadzone (policy single: the last used owns output)
    int led_slot;                // multi: the player index last sent to the pad's indicator (-1 none)
    uint64_t added_order;
} Dev;

// motion (motion.c)
#define IH_MOTION_HIST 32
#define IH_MOTION_RQ 64
#define IH_GESTURES 4   // shake, flick up / down / forward (motion.c)
typedef struct MotionReading { uint64_t t; float v[3]; int used; } MotionReading;
typedef struct Motion {
    uint64_t slot_ns, last_ns, seq, active_ns;
    InputhostMotionSample hist[IH_MOTION_HIST];   // ring, hist[head] newest
    int head, count;
    float angle[3], dir[9];
    MotionReading gq[IH_MOTION_RQ];               // the pad's gyro readings, gq[gh] newest
    int gh, gn;
    uint32_t read_dev;
    float acc[3];
    int have_acc;
    float ramp_t, px, py;                         // the stick's roll-on ramp
    int rest;
    uint32_t tp_dev;                              // the touchpad (finger 0 of the chosen pad): its device,
    int tp_pad, tp_down;                          //   its pad index, held, the last position, the motion not yet in a sample
    float tp_x, tp_y, tp_dx, tp_dy;
    int mode_logged, hidden_logged;
    uint64_t slots, held, stale;
    uint64_t g_t0[IH_GESTURES];                   // the gestures (motion_buttons): start of the running one, 0 none
    uint32_t g_held, g_logged;                    //   bit per gesture: its control held at the last sample; logged once
    float tilt[2];                                // the tilt gesture's applied pitch, roll (turns)
} Motion;

typedef struct IhAction { char id[24]; char label[28]; int16_t def_pad, def_key; uint32_t flags, group; } IhAction;
typedef struct Published {      // one seqlock slot per player (CONTRACTS 3 #1)
    _Atomic uint32_t seq;
    _Atomic uint32_t w[16];
} Published;

struct InputhostInstance {
    InputhostHost host;
    const InputhostLayout *layout;
    uint32_t max_players, flags;
    char prefix[32];
    pthread_mutex_t dev_mu, st_mu, q_mu;

    // log + notify queue (q_mu)
    char logq[IH_LOGQ][240];
    int loglevel[IH_LOGQ];
    int logn, logdrop;
    uint32_t notify_pending;

    // devices (dev_mu + st_mu to change the table; st_mu for their input state)
    Dev dev[IH_MAX_DEV];
    uint32_t next_id;
    uint64_t add_counter;
    uint32_t script_dev;         // the host script's synthetic pad (core-owned), 0 none
    uint32_t hs_pad, ev_pad;     // its held controls ("pad:") and its button events ("sdlpad:")
    int32_t hs_rx, hs_ry;        // its right stick ("rstick:")
    int32_t hs_lx, hs_ly;        // its left stick ("lstick:", y up, unshaped)
    uint32_t unsupported_logged; // one log line per unimplemented call
    int menu_logged;             // the menu rows' pointer line was logged (st_mu)
    uint32_t game_uses;          // inputhost_menu_game_uses: INPUTHOST_CFG_POINTER | _TOUCH seen in the game (st_mu)
    int game_uses_known;         // set by inputhost_menu_game_uses: the gate reads game_uses, not flags (st_mu)
    int dirty_pending;           // settings_dirty after the lock (a capture changed a binding)
    uint64_t last_t_ns;
    int consumed;                // the last back-end event was taken by a capture

    // keyboard: the user's keys, the host script's held keys, its key events
    uint8_t keys[INPUTHOST_KEY_COUNT], skeys[INPUTHOST_KEY_COUNT], evkeys[INPUTHOST_KEY_COUNT];
    char textq[8][64];
    int textn;

    // gate (5.1, rules 3 6 7)
    uint32_t focus;
    int ui_have, ui_mask, ui_open;
    InputhostPadState ui_game;
    uint32_t ui_keys_at_feed;
    uint32_t latch_host;         // library focus: held when focus came back, withheld until released
    uint8_t latch_keys[INPUTHOST_KEY_COUNT];
    int latch_any;

    // bindings, per player
    int16_t bind_pad[INPUTHOST_MAX_PLAYERS][IH_NCTL];
    int16_t bind_key[INPUTHOST_MAX_PLAYERS][IH_NCTL];

    // port actions (actions.c, st_mu)
    IhAction act[INPUTHOST_MAX_ACTIONS];
    int nact;
    uint32_t act_groups, act_held, act_edges, act_latch;
    int16_t act_pad[INPUTHOST_MAX_PLAYERS][INPUTHOST_MAX_ACTIONS];
    int16_t act_key[INPUTHOST_MAX_PLAYERS][INPUTHOST_MAX_ACTIONS];
    uint64_t act_rep[INPUTHOST_MAX_ACTIONS];
    uint8_t act_whk[INPUTHOST_KEY_COUNT];   // keys withheld from the game now (WITHHOLD actions of groups that are on)
    int act_whk_any;
    // capture
    InputhostCapture cap;
    uint64_t cap_deadline;

    // scripts and injection
    uint64_t frame_count, frame_no;
    uint32_t script_btn;
    int32_t script_ax[4];
    uint32_t inject_btn;
    uint64_t inject_until;
    int user_blocked;
    struct IhWaits *waits;       // script.c: the scripts' state waits (W: tokens) and their log reader; NULL none
    int waits_checked;           // the scripts were scanned for W: tokens (0 W: tokens: no further cost)

    // players. Policy single: every pad drives player 0, owner = the last used pad (rumble, light, family; 0 keyboard
    // only). Policy multi (r8): slot_dev[p] is player p's one pad (0 none), owner == slot_dev[0], the keyboard drives
    // player 0; a pad with no slot (more pads than players) drives nothing until a slot frees.
    uint32_t owner;              // device id that owns rumble, light and family; 0 keyboard only
    uint32_t last_family;
    int rumble_off;              // inputhost_rumble_stop_all ran (quit / fatal): later rumble calls send zero until destroy (rule 8b)
    int multi;                   // policy multi (players = multi and max_players > 1; read at create: a restart row)
    uint32_t slot_dev[INPUTHOST_MAX_PLAYERS];
    uint32_t last_family_p[INPUTHOST_MAX_PLAYERS];   // players 1..7 (player 0: last_family)
    int p1_touched;              // multi: player 1's pad was pressed this session (the P1-follows-controller swap)
    int coop;                    // multi: local co-op seen (two pads used within 1 s, or 2+ players granted): no swaps
    int leds_due;                // multi: a slot changed, the indicators and the swapped players' motors follow (dev_mu)
    uint32_t stop_players;       // multi: players whose motors stop after a slot change (bit per player)
    InputhostPlayerState st[INPUTHOST_MAX_PLAYERS];
    uint64_t st_seq[INPUTHOST_MAX_PLAYERS];
    Published pub[INPUTHOST_MAX_PLAYERS];
    uint32_t raw_host;           // the merged pad, for the UI
    int32_t raw_ax[6];
    uint32_t menu_keys;

    // rumble (rule 8), per player (policy single: player 0 only)
    struct IhRumble {
        float rlo[2], rhi[2];
        uint16_t last_l, last_h;
        uint64_t last_rumble_ns;
        uint32_t rumble_dev;
        int rumble_dirty;            // a nonzero value went to a pad since the last device-level stop
        uint64_t rumble_call_ns;     // the port's last inputhost_rumble (0: none yet)
        uint64_t rumble_resend_ns;   // when the stop goes again at device level (0: not due)
    } rum[INPUTHOST_MAX_PLAYERS];

    // events
    InputhostEvent evq[IH_EVQ];
    int evh, evn;

    // pointer (motion.c): the player's buttons and sticks before the pointer rewrite
    uint32_t ptr_btn, ptr_activity, ptr_recenter;
    int32_t ptr_ax[4];
    Motion mo;

    SetVal set[S_COUNT];
    FILE *record;
    int viewport[6];
    struct IhTouch {             // the guest touch surface (touch.c, st_mu)
        uint32_t w, h;           // its pixels (0: none)
        InputhostTouchPlace place;   // where it is drawn (place.size 0: nowhere)
        int down;                // a point is down: its source, id, position 0..1, flags, time
        uint32_t src, dev, id, flags;   // the owner: source, device id (0: the mouse, the stylus), finger
        float pressure;
        uint64_t t_down_ns, seq;
        float fx, fy;
        uint64_t t_ns;
        float cx, cy;            // the stylus cursor, 0..1 (starts at the centre)
        int sbtn;                // the stylus button is held (st_mu, set by player_recompute)
        uint64_t step_ns;        // the stylus's last move (0: none yet)
        int logged;              // the stylus mode was logged (-1 none)
        // insets, tap rows, stylus INSETS (proposal input-host/20261215-screen-insets-touch; appended)
        InputhostTouchInsets ins;    // the insets now (ins.n 0: none)
        InputhostTouchInset held;    // the inset the held point started on (flags & INPUTHOST_TOUCHF_INSET)
        int si, sconf;               // stylus INSETS: the cursor's inset; it was confined at the last look
        float srx, sry;              // ... its place, 0..1 of that inset's window rectangle
        InputhostTouchTaps taps;     // the tap rows
        uint32_t tap_prev;           // the actions held at the last sync (press edges)
        int tap_on, tap_left;        // the row pressing now (index + 1, 0 none); a TAP row's frames left
    } tc;
};

// instance.c
void ih__log(InputhostInstance *ih, int level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void ih__notify(InputhostInstance *ih, uint32_t ev);
void ih__flush(InputhostInstance *ih);           // log lines and notify, outside every lock
void ih__lock(pthread_mutex_t *m);
void ih__unlock(pthread_mutex_t *m);
uint64_t ih__now(InputhostInstance *ih);
void ih__event(InputhostInstance *ih, uint32_t type, int player, uint32_t dev, int a, int b);   // st_mu held
int inputhost__locks_held(void);                 // this thread's input-host locks (tests: 0 inside callbacks)

// settings.c (st_mu held for the ih ones)
void ih__settings_defaults(InputhostInstance *ih);
void ih__settings_profile(InputhostInstance *ih);   // the port profile [input] (ORIGIN_PORT)
const char *ih__profile_prefix(void);
void ih__settings_env(InputhostInstance *ih);
InputhostErr ih__setting_set_locked(InputhostInstance *ih, int idx, const char *value, int origin);
int ih__setting_index(const char *name);
const InputhostSettingInfo *ih__setting_row(int idx);
float ih__rumble_curve(const InputhostInstance *ih, float a);

// names.c
extern const InputhostLayout ih__position_layout;

// core.c (st_mu held)
void ih__recompute(InputhostInstance *ih);
void ih__user_block(InputhostInstance *ih);   // no_user_input -> user_blocked + every device's blocked
void ih__slots_follow(InputhostInstance *ih, int due);   // st_mu not held: after a slot change (policy multi)
void ih__bindings_reset(InputhostInstance *ih, int player, int dev_class);
const InputhostControl *ih__ctl(const InputhostInstance *ih, int c);
int ih__script_names_bit(const InputhostInstance *ih, const char *name);
void ih__capture_take(InputhostInstance *ih, int kind, int code);   // kind 0 key down, 1 pad button down, 2 trigger
int ih__synthetic_button(InputhostInstance *ih, int host_code, int down);
void ih__synthetic_key(InputhostInstance *ih, int usage, int down);
void ih__text_push(InputhostInstance *ih, const char *utf8);

// actions.c (st_mu held)
int ih__action_index(const InputhostInstance *ih, int c);           // control -> action index, -1 not an action
int ih__action_from_id(const InputhostInstance *ih, const char *id);
void ih__actions_reset(InputhostInstance *ih, int player, int dev_class);
void ih__actions_apply(InputhostInstance *ih, uint32_t *ghost, int masked, int (*key_on)(const InputhostInstance *, int));
// motion.c (st_mu held)
void ih__motion_init(InputhostInstance *ih, uint32_t rate_hz);
void ih__motion_reading(InputhostInstance *ih, uint32_t dev, int kind, const float v[3], uint64_t t);
int ih__pointer_source(InputhostInstance *ih);   // 0 none, 1 the pad's gyro, 2 a stick, 3 the pad's touchpad
int ih__pointer_stick_adds(InputhostInstance *ih);   // 1: pointer_source gyro_stick (pointer_stick adds to the gyro, no modifier)
void ih__motion_touchpad(InputhostInstance *ih, uint32_t dev, int touchpad, int ntouchpads, int finger, int down, float x, float y);
uint32_t ih__pointer_click_bit(const InputhostInstance *ih);
uint32_t ih__pointer_modifier_bit(const InputhostInstance *ih);
uint32_t ih__pointer_recenter_bit(const InputhostInstance *ih);

// script.c (st_mu held)
int ih__scripts_frame(InputhostInstance *ih, uint64_t frame);   // 1: the UI pad changed
void ih__scripts_free(InputhostInstance *ih);

static inline const char *ih__str(const struct InputhostInstance *ih, int idx) {
    return ih->set[idx].big ? ih->set[idx].big : ih->set[idx].text;
}
static inline int32_t ih__clamp_axis(int64_t v) { return v > 32767 ? 32767 : v < -32767 ? -32767 : (int32_t)v; }

// touch.c (st_mu held)
void ih__touch_init(InputhostInstance *ih);
int ih__stylus_mode(InputhostInstance *ih);   // 0 off, 1 right stick, 2 left stick, 3 gyro, 4 touchpad (with a surface)
int ih__stylus_host_bit(const InputhostInstance *ih);   // the stylus button's host pad code, -1 none
void ih__stylus_sync(InputhostInstance *ih);  // after player 0's state: the stylus press follows ih->tc.sbtn
void ih__stylus_step(InputhostInstance *ih);  // once a frame: the stick / gyro moves the cursor
int ih__touchpad_touch(InputhostInstance *ih, uint32_t dev, int touchpad, int ntouchpads, int finger, int down, float x, float y, uint64_t t);
