// input-host test support: the fake back end and the replay back end (design 3.1, 9.1 T0/T1). Both live in the core
// library (no back-end header), so every tier below the real-device one needs no back end at all.
// SPDX-License-Identifier: MIT
#pragma once
#include "inputhost_backend.h"
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- fake back end: pads and a keyboard driven by calls; records every output command
typedef struct InputhostFake InputhostFake;
typedef struct InputhostFakePad {
    uint32_t size;
    uint32_t family, caps, flags;   // INPUTHOST_DEVF_SYNTHETIC: a test device (exempt from the user-input block)
    uint16_t vendor, product;
    const char *name, *serial, *path;   // identity = "<vendor:product>/<serial or path>"
} InputhostFakePad;
// on_rumble / on_index: optional observers (the harness prints legacy-format lines from them)
typedef struct InputhostFakeHooks {
    void *ctx;
    void (*on_rumble)(void *ctx, uint32_t fake_id, uint16_t low, uint16_t high, uint32_t ms);
    void (*on_index)(void *ctx, uint32_t fake_id, int index);
} InputhostFakeHooks;

InputhostFake *inputhost_fake_create(InputhostInstance *ih, const InputhostFakeHooks *hooks);   // hooks may be NULL
void inputhost_fake_destroy(InputhostFake *f);      // removes its devices
// fake_id: the caller's number for the pad (1, 2, ...); returns the core device id, 0 on failure
uint32_t inputhost_fake_pad_add(InputhostFake *f, uint32_t fake_id, const InputhostFakePad *desc);
int inputhost_fake_pad_remove(InputhostFake *f, uint32_t fake_id);
int inputhost_fake_button(InputhostFake *f, uint32_t fake_id, int host_code, int down);   // triggers move their axis
int inputhost_fake_axis(InputhostFake *f, uint32_t fake_id, int axis, int value);
int inputhost_fake_key(InputhostFake *f, int usage, int down);   // the user's keyboard
int inputhost_fake_sensor(InputhostFake *f, uint32_t fake_id, int kind, const float v[3]);   // INPUTHOST_SENSOR_*
int inputhost_fake_touch(InputhostFake *f, uint32_t id, int finger, int phase, float x, float y);   // inputhost_be_touch (id 0: the mouse)
int inputhost_fake_touchpad(InputhostFake *f, uint32_t fake_id, int touchpad, int ntouchpads, int finger, int down, float x, float y);
// motion counters: samples made from the pad's gyro, those that reused a reading (held), those flagged stale
void inputhost_test_motion_stats(InputhostInstance *ih, uint64_t *slots, uint64_t *held, uint64_t *stale);
uint32_t inputhost_fake_device_id(InputhostFake *f, uint32_t fake_id);
// what the core sent: rumble calls, the last low/high/ms per pad, the player index per pad (-1 never set)
typedef struct InputhostFakeStats {
    int device_stops, last_stop_pad;   // device-level stops: the pair (1, 1, 0) (0, 0, 0), not counted in rumble_calls
    int rumble_calls, rumble_bad;   // bad: a rumble on a closed pad, or a close during a rumble on another thread
    int last_low, last_high, last_ms;
} InputhostFakeStats;
void inputhost_fake_stats(InputhostFake *f, InputhostFakeStats *out);
int inputhost_fake_index(InputhostFake *f, uint32_t fake_id);
// The next rumble on that pad waits (up to wait_ms) inside the device call, for a removal to be requested: the
// "rumble while the event thread closes the pad" race (b01). fake_race_entered: 1 when that call is in flight.
void inputhost_fake_race_arm(InputhostFake *f, uint32_t fake_id, int wait_ms);
int inputhost_fake_race_entered(InputhostFake *f, int timeout_ms);

// ---- recording and replay (design 9.4). Trace text: "# inputhost-trace 1" header, then one event per line:
//   dev <n> <class> <family> <caps> <vvvv:pppp> <name>   a device (n: the trace's number)
//   <t_ms> add <n> | remove <n> | btn <n> <code> <0|1> | axis <n> <axis> <value> | key <usage> <0|1> | frame <f>
//   | tpad <n> <touchpad> <ntouchpads> <finger> <0|1> <x> <y>   (sens lines are written but not replayed)
// NXGLUE_DEBUG_SCRIPT=record=<file> writes it at the seam; inputhost_replay_* reads one back on a virtual clock.
typedef struct InputhostReplay InputhostReplay;
InputhostReplay *inputhost_replay_open(InputhostInstance *ih, const char *text);   // NULL: malformed (logged)
// Feeds the events up to and including the next "frame" line; returns its frame number, -1 at the end
long inputhost_replay_step(InputhostReplay *r, uint64_t *t_ms_out);
void inputhost_replay_close(InputhostReplay *r);

#ifdef __cplusplus
}
#endif
