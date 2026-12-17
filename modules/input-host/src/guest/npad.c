// src/guest/npad.c: the guest Npad layer (CONTRACTS 7 r7, INPUTHOST_SDK_VERSION 2). SPDX-License-Identifier: MIT
//
// The nn::hid Npad calls every port answered with its own copy (runtime/input/hid_guest.c, hid_guest32.c), now once:
//   hid.npad.state   (L2 v1) GetNpadState for the five style types (FullKey, JoyDual, JoyLeft, JoyRight, Handheld)
//   hid.npad.states  (L2 v1) GetNpadStates for the same five: the newest state only (count < 1: none)
//   hid.npad.style   (L1)    SetSupportedNpadStyleSet, GetNpadStyleSet, BindNpadStyleSetUpdateEvent,
//                            Set/GetNpadJoyHoldType, ShowControllerSupport (with and without the result-info pointer)
//   hid.vibration    (L0)    InitializeVibrationDevice, GetVibrationDeviceHandles, GetVibrationDeviceInfo,
//                            SendVibrationValue(s); inputhost_guest_vibration() for a port's hid service
// The state: {s64 sampling, u64 buttons, s32 lx, ly, rx, ry, u32 attributes} = 0x28 bytes, the same for every style
// type; buttons: control i of profiles/switch_layout.h -> bit i, the stick directions as bits 16-23 (beyond +-16000);
// attributes bit 0 = connected. Layouts and the NpadStyleTag bits after Ryujinx (MIT, Ryujinx.HLE Hid types).
//
// Style rule (owner 11-28, default for all ports): the game's SetSupportedNpadStyleSet mask is recorded on every call
// (games change it at run time). The answer for a connected player is Pro (FullKey) while the mask holds FullKey;
// otherwise the best accepted style: Handheld for the machine's own controls, then JoyDual, JoyLeft, JoyRight, and
// Handheld last. Handheld answers on npad id 0x20 (No1 then reads empty), every other style on the player's id. Until
// the game sets a mask, all five are accepted (Pro). The style-set update event is signalled at bind, on every mask
// change and whenever an answer changes (hotplug, pad swap, inputhost_guest_style_changed). M2: every style type gets
// the same state (the single Joy-Con remap, SL/SR and a per-player controller_style override enter at style_for()).
// Player 1 is always connected (as every port answered); players 2-8 follow inputhost_player_state (M3 drives them).
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "inputhost.h"
#include "switch_layout.h"
#include "inputhost_sdk.h"
#include "npad_rows.h"

#define NPAD_BYTES 0x28
#define SLOTS 9
#define SLOT_HANDHELD 8
#define KNOWN (1u << 31)
#define MASK_SET (1u << 31)
#define STYLES_OURS 0x1Fu

static InputhostGuestHost g_host;   // set once at the port's init (inputhost_guest_set_host)
static _Atomic int g_host_set;
static _Atomic int64_t g_sampling;
static _Atomic uint32_t g_mask;            // MASK_SET | the game's mask; 0: never set
static _Atomic uint32_t g_hold;            // NpadJoyHoldType: 0 vertical (the console's default), 1 horizontal
static _Atomic uint32_t g_bound;           // bit per slot: the game bound its style-set update event
static _Atomic uint32_t g_answer[SLOTS];   // KNOWN | the last style answered for the slot
static _Atomic int g_logs, g_fallback_logged, g_rumble_logged;

static const InputhostGuestHost *host(void) { return atomic_load(&g_host_set) ? &g_host : NULL; }
static void hlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void hlog(const char *fmt, ...) {
    const InputhostGuestHost *h = host();
    if (!h || !h->log) return;
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    h->log(h->ctx, line);
}

static void *g2h(const NxSdkEnv *e, uint64_t a, uint64_t n, int w) {
    return (e && e->g2h && a) ? e->g2h(e->ctx, a, n, w) : NULL;
}
static void announce(const NxSdkEnv *e, uint64_t a, uint64_t n) { if (e && e->os_write) e->os_write(e->ctx, a, n); }
static InputhostInstance *inst(const NxSdkEnv *e) {
    if (e && e->lib) return (InputhostInstance *)e->lib;
    const InputhostGuestHost *h = host();
    return h ? h->ih : NULL;
}
static int read_u32(const NxSdkEnv *e, uint64_t a, uint32_t *v) {
    const uint32_t *p = g2h(e, a, 4, 0);
    if (!p) return 0;
    memcpy(v, p, 4);
    return 1;
}

// NpadId -> slot: No1..No8 = 0..7, Handheld (0x20) = 8; -1 for the others (Other 0x10 and unknown)
static int slot_of(uint32_t id) { if (id < 8) return (int)id;
    return id == INPUTHOST_NPAD_HANDHELD_ID ? SLOT_HANDHELD : -1; }
static uint32_t id_of(int slot) { return slot == SLOT_HANDHELD ? INPUTHOST_NPAD_HANDHELD_ID : (uint32_t)slot; }
static int player_of(int slot) { return slot == SLOT_HANDHELD ? 0 : slot; }

static uint32_t accepted(void) {
    uint32_t m = atomic_load(&g_mask);
    return (m & MASK_SET) ? m & ~MASK_SET : STYLES_OURS;
}
// The one choke point between "what the game accepts" and "what the player is" (the per-player controller_style
// setting of the 20261115 proposal becomes an override here; no row changes).
static uint32_t style_for(int player, uint32_t mask, int builtin) {
    (void)player;
    mask &= STYLES_OURS;
    if (mask & INPUTHOST_NPAD_FULLKEY) return INPUTHOST_NPAD_FULLKEY;
    if (builtin && (mask & INPUTHOST_NPAD_HANDHELD)) return INPUTHOST_NPAD_HANDHELD;
    static const uint32_t order[] = {INPUTHOST_NPAD_JOYDUAL, INPUTHOST_NPAD_JOYLEFT, INPUTHOST_NPAD_JOYRIGHT,
                                     INPUTHOST_NPAD_HANDHELD};
    for (unsigned i = 0; i < sizeof order / sizeof order[0]; i++)
        if (mask & order[i]) return order[i];
    return 0;   // (only styles we do not answer: GameCube, Palma, ...)
}
// the style the slot answers now; st (optional) gets the player's state
static uint32_t answer(InputhostInstance *ih, int slot, InputhostPlayerState *st_out) {
    int player = player_of(slot);
    InputhostPlayerState st = {sizeof st};
    int ok = ih && inputhost_player_state(ih, player, &st) == INPUTHOST_OK;
    if (st_out) *st_out = st;
    int connected = player == 0 ? 1 : ok && st.connected;
    if (!connected) return 0;
    uint32_t s = style_for(player, accepted(), ok && st.builtin);
    if (s != INPUTHOST_NPAD_FULLKEY && s && !atomic_exchange(&g_fallback_logged, 1))
        hlog("[input-host] npad: the game accepts no Pro controller (mask %#x): answering style %#x with the Pro "
             "state (no Joy-Con remap yet)\n", accepted(), s);
    if (slot == SLOT_HANDHELD) return s == INPUTHOST_NPAD_HANDHELD ? s : 0;
    return s == INPUTHOST_NPAD_HANDHELD ? 0 : s;
}
static void signal_slot(int slot) {
    const InputhostGuestHost *h = host();
    if (h && h->signal_style_event) h->signal_style_event(h->ctx, id_of(slot));
}
// record the slot's answer; a changed answer of a bound slot signals its event (hotplug, swap)
static uint32_t note_answer(int slot, uint32_t a) {
    uint32_t old = atomic_exchange(&g_answer[slot], KNOWN | a);
    if ((old & KNOWN) && (old & ~KNOWN) != a && (atomic_load(&g_bound) >> slot & 1)) signal_slot(slot);
    return a;
}

// ---- state rows
static void fill(const NxSdkEnv *e, uint64_t st_addr, uint64_t id_addr) {
    uint8_t *s = g2h(e, st_addr, NPAD_BYTES, 1);
    if (!s) return;
    uint32_t id = 0xFFFFFFFFu;
    read_u32(e, id_addr, &id);
    announce(e, st_addr, NPAD_BYTES);
    memset(s, 0, NPAD_BYTES);
    int64_t smp = atomic_fetch_add(&g_sampling, 1) + 1;
    memcpy(s, &smp, 8);
    int slot = slot_of(id);
    if (slot < 0) return;
    InputhostInstance *ih = inst(e);
    if (!note_answer(slot, answer(ih, slot, NULL))) return;   // not connected (or the other id of the pad)
    const InputhostGuestHost *h = host();
    if (h && h->on_state) h->on_state(h->ctx, id, id_addr);   // (port glue: injected holds, debug watches)
    InputhostPlayerState st = {sizeof st};
    if (!ih || inputhost_player_state(ih, player_of(slot), &st) != INPUTHOST_OK) return;
    uint64_t b = 0;
    for (int i = 0; i < 16; i++)
        if (st.buttons & inputhost_switch_controls[i].bit) b |= 1ull << i;
    int32_t v[4] = {st.lx, st.ly, st.rx, st.ry};
    if (v[0] < -16000) b |= 1ull << 16;
    if (v[1] > 16000) b |= 1ull << 17;
    if (v[0] > 16000) b |= 1ull << 18;
    if (v[1] < -16000) b |= 1ull << 19;
    if (v[2] < -16000) b |= 1ull << 20;
    if (v[3] > 16000) b |= 1ull << 21;
    if (v[2] > 16000) b |= 1ull << 22;
    if (v[3] < -16000) b |= 1ull << 23;
    uint32_t attr = 1;   // connected
    memcpy(s + 8, &b, 8);
    memcpy(s + 16, v, 16);
    memcpy(s + 32, &attr, 4);
}
void ih_npad_state(const NxSdkEnv *e, uint64_t st, uint64_t id) { fill(e, st, id); }
int32_t ih_npad_states(const NxSdkEnv *e, uint64_t st, int32_t count, uint64_t id) {
    if (count < 1) return 0;
    fill(e, st, id);
    return 1;
}

// ---- style rows
void ih_npad_set_supported(const NxSdkEnv *e, int32_t mask) {
    uint32_t m = (uint32_t)mask & ~MASK_SET;
    uint32_t old = atomic_exchange(&g_mask, MASK_SET | m);
    if (old == (MASK_SET | m)) return;
    if (atomic_fetch_add(&g_logs, 1) < 16) hlog("[input-host] npad: supported styles %#x\n", m);
    InputhostInstance *ih = inst(e);
    uint32_t bound = atomic_load(&g_bound);
    for (int k = 0; k < SLOTS; k++) {   // a new mask: every bound event once, the answers refreshed
        atomic_store(&g_answer[k], KNOWN | answer(ih, k, NULL));
        if (bound >> k & 1) signal_slot(k);
    }
}
int32_t ih_npad_style_set(const NxSdkEnv *e, uint64_t id_addr) {
    uint32_t id;
    if (!read_u32(e, id_addr, &id)) return 0;
    int slot = slot_of(id);
    return slot < 0 ? 0 : (int32_t)note_answer(slot, answer(inst(e), slot, NULL));
}
void ih_npad_bind_style_event(const NxSdkEnv *e, uint64_t id_addr, uint64_t event_addr, int32_t clear_mode) {
    uint32_t id = 0;
    read_u32(e, id_addr, &id);
    const InputhostGuestHost *h = host();
    if (!h || !h->bind_style_event || h->bind_style_event(h->ctx, e, id, event_addr, (uint32_t)clear_mode) != 0) {
        hlog("[input-host] npad: no style-set event for id %#x (the port gave no bind hook)\n", id);
        return;
    }
    int slot = slot_of(id);
    if (slot >= 0) {
        atomic_fetch_or(&g_bound, 1u << slot);
        atomic_store(&g_answer[slot], KNOWN | answer(inst(e), slot, NULL));
    }
    if (h->signal_style_event) h->signal_style_event(h->ctx, id);   // (once at bind: the game sees its controller)
}
void ih_npad_set_hold(const NxSdkEnv *e, int32_t hold) { (void)e; atomic_store(&g_hold, (uint32_t)hold); }
int32_t ih_npad_get_hold(const NxSdkEnv *e) { (void)e; return (int32_t)atomic_load(&g_hold); }
// ShowControllerSupport: answered at once. The arg {s8 player count min, s8 max, ...}; the count is
// inputhost_players_request's (policy single: 1; multi: the players with a pad, clamped to min .. max); result info
// {s8 player count, 3 pad, u32 selected npad id}
static void support_result(const NxSdkEnv *e, uint64_t out, uint64_t arg) {
    uint8_t *p = g2h(e, out, 8, 1);
    if (!p) return;
    announce(e, out, 8);
    memset(p, 0, 8);
    const int8_t *a = arg ? g2h(e, arg, 2, 0) : NULL;
    int lo = a && a[0] > 0 ? a[0] : 0, hi = a ? a[1] : 1;
    if (hi < lo) hi = lo;
    if (hi < 1) hi = 1;
    if (hi > 8) hi = 8;
    if (lo > hi) lo = hi;
    int granted = 1;
    InputhostInstance *ih = inst(e);
    if (ih && inputhost_players_request(ih, lo, hi, &granted) != INPUTHOST_OK) granted = 1;
    p[0] = (uint8_t)(granted < 1 ? 1 : granted);
    uint32_t sel = answer(ih, 0, NULL) ? 0u : INPUTHOST_NPAD_HANDHELD_ID;
    memcpy(p + 4, &sel, 4);
}
int32_t ih_npad_show_support(const NxSdkEnv *e, uint64_t out, uint64_t arg) { support_result(e, out, arg); return 0; }
int32_t ih_npad_show_support_noinfo(const NxSdkEnv *e, uint64_t arg) { (void)e; (void)arg; return 0; }
// ShowControllerStrapGuide: the strap guide applet only shows how to attach the wrist straps; answered at once (0), no
// applet (a title that calls it at boot otherwise waits forever in CreateLibraryApplet)
int32_t ih_npad_show_strap_guide(const NxSdkEnv *e) { (void)e; return 0; }

// ---- vibration (handle: u32 = 0x03 << 24 | npad id << 8 | position, the encoding the ports' hid services decode)
void ih_vib_init(const NxSdkEnv *e, uint64_t handle) { (void)e; (void)handle; }
int32_t ih_vib_handles(const NxSdkEnv *e, uint64_t out, int32_t count, uint64_t id_addr, int32_t styles) {
    (void)styles;
    uint32_t id = 0;
    if (!read_u32(e, id_addr, &id)) return 0;
    int n = count < 0 ? 0 : count < 2 ? count : 2;
    uint32_t *o = g2h(e, out, (uint64_t)n * 4, 1);
    if (!o) return 0;
    announce(e, out, (uint64_t)n * 4);
    for (int i = 0; i < n; i++) {
        uint32_t h = (id & 0xFF) << 8 | (uint32_t)i | 0x03000000u;
        memcpy(o + i, &h, 4);
    }
    return n;
}
void ih_vib_info(const NxSdkEnv *e, uint64_t info, uint64_t handle) {
    uint32_t h = 0, v[2];
    read_u32(e, handle, &h);
    uint8_t *p = g2h(e, info, 8, 1);
    if (!p) return;
    announce(e, info, 8);
    v[0] = 1;       // LinearResonantActuator
    v[1] = h & 1;   // position: left / right
    memcpy(p, v, 8);
}
// VibrationValue {f32 amp low, freq low, amp high, freq high}
static void send_one(const NxSdkEnv *e, uint32_t h, const float *v) {
    InputhostInstance *ih = inst(e);
    if (!ih) return;
    if ((v[0] > 0.015f || v[2] > 0.015f) && !atomic_exchange(&g_rumble_logged, 1))
        hlog("[input-host] rumble: first vibration from the game (%.2f %.2f, actuator %u)\n", v[0], v[2], h & 1);
    InputhostRumble r = {sizeof r, v[0], v[2], v[1], v[3]};
    int player = (int)(h >> 8 & 0xFF);
    inputhost_rumble(ih, player < 8 ? player : 0, (int)(h & 1), &r);
}
void ih_vib_send(const NxSdkEnv *e, uint64_t handle, uint64_t value) {
    uint32_t h;
    const float *v = g2h(e, value, 16, 0);
    if (!read_u32(e, handle, &h) || !v) return;
    float f[4];
    memcpy(f, v, 16);
    send_one(e, h, f);
}
void ih_vib_send_n(const NxSdkEnv *e, uint64_t handles, uint64_t values, int32_t count) {
    for (int32_t i = 0; i < count && i < 256; i++) ih_vib_send(e, handles + 4u * (uint64_t)i, values + 16u * (uint64_t)i);
}

// ---- calls for the port
int inputhost_guest_set_host(const InputhostGuestHost *h) {
    if (!h) { atomic_store(&g_host_set, 0); return 0; }
    if (h->size < sizeof(InputhostGuestHost)) return -1;
    atomic_store(&g_host_set, 0);
    g_host = *h;
    atomic_store(&g_host_set, 1);
    return 0;
}
int inputhost_guest_npad_style_mask(uint32_t *mask) {
    uint32_t m = atomic_load(&g_mask);
    if (mask) *mask = (m & MASK_SET) ? m & ~MASK_SET : STYLES_OURS;
    return (m & MASK_SET) ? 1 : 0;
}
uint32_t inputhost_guest_npad_style(InputhostInstance *ih, uint32_t npad_id) {
    int slot = slot_of(npad_id);
    if (!ih) { const InputhostGuestHost *h = host(); ih = h ? h->ih : NULL; }
    return slot < 0 ? 0 : answer(ih, slot, NULL);
}
uint32_t inputhost_guest_npad_hold(void) { return atomic_load(&g_hold); }
void inputhost_guest_style_changed(InputhostInstance *ih) {
    if (!ih) { const InputhostGuestHost *h = host(); ih = h ? h->ih : NULL; }
    for (int k = 0; k < SLOTS; k++) note_answer(k, answer(ih, k, NULL));
}
void inputhost_guest_npad_reset(void) {
    atomic_store(&g_mask, 0);
    atomic_store(&g_hold, 0);
    atomic_store(&g_bound, 0);
    for (int k = 0; k < SLOTS; k++) atomic_store(&g_answer[k], 0);
}
void inputhost_guest_vibration(InputhostInstance *ih, uint32_t handle, float amp_low, float amp_high) {
    NxSdkEnv e = {sizeof e, NULL, NULL, NULL, ih};
    float v[4] = {amp_low, 160.0f, amp_high, 320.0f};
    send_one(&e, handle, v);
}

// ---- six-axis sensor (proposal input-host/20261202-virtual-motion): the game's motion reads from
// inputhost_motion_read (a pad's gyro, the stick / touchpad pointer, the gestures of motion_buttons).
//   hid.sixaxis      (L2 v1) GetSixAxisSensorState, GetSixAxisSensorStates (newest first)
//   hid.sixaxis.ctl  (L1)    GetSixAxisSensorHandles, Start/StopSixAxisSensor, IsSixAxisSensorAtRest,
//                            EnableSixAxisSensorFusion, IsSixAxisSensorFusionEnabled, Get/Set/ResetGyroscopeZeroDriftMode
// SixAxisSensorState 0x60 = {s64 delta time, s64 sampling number, float3 acceleration (G), float3 angular velocity
// (turns/s), float3 angle (turns), float3x3 direction, u32 attributes (bit 0 connected), u32 reserved}: the library's
// motion frame is the one the game reads, so a sample copies field for field. SixAxisSensorHandle = {u8 style index
// + 3, u8 npad id, u8 device (0 left, 1 right, 2 a full controller), u8 0}. A hidden pointer (pointer_hide) reads
// not connected. Layouts after Ryujinx (MIT, Ryujinx.HLE Hid types); the handle form is the one the ports used.
#define SIX_BYTES 0x60
#define SIX_MAX 32
static _Atomic int g_six_logged;
static _Atomic uint32_t g_drift = 1;   // GyroscopeZeroDriftMode Standard
static _Atomic uint32_t g_fusion = 1;

// handle -> player and sensor (0 the left / single controller, 1 the right)
static int six_player(uint32_t h, int *sensor) {
    uint32_t id = h >> 8 & 0xFF, dev = h >> 16 & 0xFF;
    int slot = slot_of(id);
    if (sensor) *sensor = dev == 1 ? 1 : 0;
    return slot < 0 ? -1 : player_of(slot);
}
static int six_read(const NxSdkEnv *e, uint64_t handle_addr, InputhostMotionSample *s, int n) {
    uint32_t h = 0;
    int sensor = 0, got = 0;
    if (!read_u32(e, handle_addr, &h)) return 0;
    int player = six_player(h, &sensor);
    InputhostInstance *ih = inst(e);
    if (player < 0 || !ih || inputhost_motion_read(ih, player, sensor, 0, s, n, &got) != INPUTHOST_OK) return 0;
    if (got && !atomic_exchange(&g_six_logged, 1))
        hlog("[input-host] six-axis: the game reads motion (handle %#x, %d samples a call) from input-host\n", h, n);
    return got;
}
static void six_put(uint8_t *p, const InputhostMotionSample *s) {
    int64_t dt = (int64_t)s->dt_ns, seq = (int64_t)s->seq;
    uint32_t attr = (s->flags & INPUTHOST_MOTION_CONNECTED) && !(s->flags & INPUTHOST_MOTION_HIDDEN) ? 1u : 0u;
    memset(p, 0, SIX_BYTES);
    // The HID acceleration is the negative of the library's (the library's reads the push back, +1 G on z at rest, as
    // SDL does; HID reads gravity, -1 G on z for a controller lying flat; Ryujinx NpadController / MotionInput, MIT).
    // With the library's sign a game sees the controller upside down and an up flick as a down flick.
    float acc[3] = {-s->accel[0], -s->accel[1], -s->accel[2]};
    memcpy(p, &dt, 8), memcpy(p + 8, &seq, 8);
    memcpy(p + 0x10, acc, 12), memcpy(p + 0x1C, s->gyro, 12), memcpy(p + 0x28, s->angle, 12);
    memcpy(p + 0x34, s->dir, 36), memcpy(p + 0x58, &attr, 4);
}
void ih_six_state(const NxSdkEnv *e, uint64_t st, uint64_t handle) {
    uint8_t *p = g2h(e, st, SIX_BYTES, 1);
    if (!p) return;
    InputhostMotionSample s[1];
    memset(s, 0, sizeof s);
    announce(e, st, SIX_BYTES);
    if (six_read(e, handle, s, 1)) six_put(p, s);
    else memset(p, 0, SIX_BYTES);
}
int32_t ih_six_states(const NxSdkEnv *e, uint64_t st, int32_t count, uint64_t handle) {
    if (count < 1) return 0;
    int n = count > SIX_MAX ? SIX_MAX : count;
    uint8_t *p = g2h(e, st, (uint64_t)n * SIX_BYTES, 1);
    if (!p) return 0;
    InputhostMotionSample s[SIX_MAX];
    int got = six_read(e, handle, s, n);
    if (!got) return 0;
    announce(e, st, (uint64_t)got * SIX_BYTES);
    for (int i = 0; i < got; i++) six_put(p + (size_t)i * SIX_BYTES, &s[i]);
    return got;
}
// GetSixAxisSensorHandles(handle *out, int count, const NpadId &, NpadStyleSet style) -> int
int32_t ih_six_handles(const NxSdkEnv *e, uint64_t out, int32_t count, uint64_t id_addr, int32_t styles) {
    uint32_t id = 0;
    if (count < 1 || !read_u32(e, id_addr, &id)) return 0;
    uint32_t st = (uint32_t)styles;
    int idx = st ? __builtin_ctz(st) : 0;              // 0 FullKey, 1 Handheld, 2 JoyDual, 3 Left, 4 Right
    int want = idx == 1 || idx == 2 ? 2 : 1;           // Handheld / JoyDual: a left and a right sensor
    int n = count < want ? count : want;
    uint32_t *o = g2h(e, out, (uint64_t)n * 4, 1);
    if (!o) return 0;
    announce(e, out, (uint64_t)n * 4);
    for (int i = 0; i < n; i++) {
        uint32_t dev = want == 2 ? (uint32_t)i : idx == 3 ? 0u : idx == 4 ? 1u : 2u, h = (uint32_t)(idx + 3) | (id & 0xFF) << 8 | dev << 16;
        memcpy(&o[i], &h, 4);
    }
    return n;
}
void ih_six_nop(const NxSdkEnv *e, uint64_t handle) { (void)e; (void)handle; }
// at rest: angular velocity under 0.005 turns/s (about 2 degrees/s) and acceleration within 0.1 G of 1 G
int32_t ih_six_at_rest(const NxSdkEnv *e, uint64_t handle) {
    InputhostMotionSample s[1];
    if (!six_read(e, handle, s, 1)) return 1;
    float w2 = s->gyro[0] * s->gyro[0] + s->gyro[1] * s->gyro[1] + s->gyro[2] * s->gyro[2];
    float a2 = s->accel[0] * s->accel[0] + s->accel[1] * s->accel[1] + s->accel[2] * s->accel[2];
    return w2 < 0.005f * 0.005f && a2 > 0.81f && a2 < 1.21f;
}
void ih_six_fusion_enable(const NxSdkEnv *e, uint64_t handle, int32_t on) { (void)e; (void)handle; atomic_store(&g_fusion, on ? 1u : 0u); }
int32_t ih_six_fusion_enabled(const NxSdkEnv *e, uint64_t handle) { (void)e; (void)handle; return (int32_t)atomic_load(&g_fusion); }
int32_t ih_six_drift_get(const NxSdkEnv *e, uint64_t handle) { (void)e; (void)handle; return (int32_t)atomic_load(&g_drift); }
void ih_six_drift_set(const NxSdkEnv *e, uint64_t handle, uint64_t mode_addr) {
    (void)handle;
    uint32_t m = 1;
    if (read_u32(e, mode_addr, &m)) atomic_store(&g_drift, m);
}
void ih_six_drift_reset(const NxSdkEnv *e, uint64_t handle) { (void)e; (void)handle; atomic_store(&g_drift, 1u); }

// ---- the console's own six-axis sensor (hid.sevensixaxis, proposal 20261206-sdkrow-hid-motion): handheld play only;
// docked there is none. Initialize / Start / Stop / ResetTimestamp succeed (nn::Result 0), the sensor is at rest and
// GetSevenSixAxisSensorStates returns no states (nothing written).
int32_t ih_seven_init(const NxSdkEnv *e, uint64_t work, uint64_t size) { (void)e; (void)work; (void)size; return 0; }
int32_t ih_seven_ok(const NxSdkEnv *e) { (void)e; return 0; }
int32_t ih_seven_at_rest(const NxSdkEnv *e) { (void)e; return 1; }
int32_t ih_seven_states(const NxSdkEnv *e, uint64_t st, int32_t count) { (void)e; (void)st; (void)count; return 0; }
