// input-host back-end seam: how a back end (M2: the real one, the fake and replay ones in inputhost_test.h) feeds raw
// device events into the core and receives output commands. CONTRACTS section 2.2. Recording taps in here, so a
// trace is back-end-independent (NXGLUE_DEBUG_SCRIPT=record).
// SPDX-License-Identifier: MIT
#pragma once
#include "inputhost.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { INPUTHOST_DEVF_SYNTHETIC = 1u << 0,   // a test/replay device: exempt from the user-input block (rule 11)
       INPUTHOST_DEVF_BUILTIN = 1u << 1 };   // the machine's own controls

typedef struct InputhostDeviceInfo {
    uint32_t size;
    uint32_t id;               // set by the core on add (stable for the process, never reused)
    uint32_t dev_class;        // INPUTHOST_DEV_*
    uint32_t family, caps, flags;
    uint16_t vendor, product;
    char name[64];
    char identity[96];         // unit identity: GUID + serial, else GUID + port path (design 7.4.1, amendment)
    char model[48];            // model key: GUID or vendor:product
} InputhostDeviceInfo;

// Output to a device. Called with the core's device lock held (rule 9: a close waits for a rumble in flight), from
// any thread that asked for output. Must not call back into the core.
typedef struct InputhostDeviceOps {
    uint32_t size;
    int (*rumble)(void *dev, uint16_t low, uint16_t high, uint32_t ms);   // 0 ok
    int (*player_index)(void *dev, int index);                          // -1 off
    void (*close)(void *dev);                                           // the device was removed; last call
} InputhostDeviceOps;

// The calls a back end makes, on the event thread (one at a time per instance). t_ns: event time (0 = now).
InputhostErr inputhost_be_add(InputhostInstance *ih, InputhostDeviceInfo *info, const InputhostDeviceOps *ops, void *dev,
                              uint32_t *id_out);
InputhostErr inputhost_be_remove(InputhostInstance *ih, uint32_t id);
// Pad: a host control (INPUTHOST_PADH_ 0..25; triggers come as axes) and an axis (INPUTHOST_AXIS_*, raw units)
InputhostErr inputhost_be_button(InputhostInstance *ih, uint32_t id, int host_code, int down, uint64_t t_ns);
InputhostErr inputhost_be_axis(InputhostInstance *ih, uint32_t id, int axis, int value, uint64_t t_ns);
// Sensors of a pad (INPUTHOST_CAP_GYRO / _ACCEL), in the library's motion frame (inputhost.h): gyro turns/s, accel G
enum { INPUTHOST_SENSOR_GYRO = 0, INPUTHOST_SENSOR_ACCEL = 1 };
InputhostErr inputhost_be_sensor(InputhostInstance *ih, uint32_t id, int kind, const float v[3], uint64_t t_ns);
// A pad's touchpad (INPUTHOST_CAP_TOUCHPAD): one finger went down, moved or lifted. touchpad = 0 .. ntouchpads - 1 (with
// two, 0 is the left pad and 1 the right), x, y normalized 0..1 from the top left. The pointer uses finger 0 of one pad.
InputhostErr inputhost_be_touchpad(InputhostInstance *ih, uint32_t id, int touchpad, int ntouchpads, int finger, int down,
                                   float x, float y, uint64_t t_ns);
// Touch on the window (CONTRACTS 1.9; the touch contract's call, research android-touch-contract 3.2): id 0 = the
// window's mouse (finger 0, the left button), any other id = a touch screen (a device added as INPUTHOST_DEV_TOUCH,
// or the back end's own nonzero number). x, y in window pixels (the back end multiplies by the pixel density or
// the window's pixel size). DOWN starts a point, MOVE moves it (a mouse moves are sent only while the button is held),
// UP / CANCEL end it; CANCEL with finger -1 ends every finger of the id. pressure 0..1 (1: none). E_INVALID: a phase
// outside 1..4, finger < -1 (or -1 without CANCEL), a non-finite point.
enum { INPUTHOST_TOUCH_DOWN = 1, INPUTHOST_TOUCH_MOVE = 2, INPUTHOST_TOUCH_UP = 3, INPUTHOST_TOUCH_CANCEL = 4 };
InputhostErr inputhost_be_touch(InputhostInstance *ih, uint32_t id, int32_t finger, int phase, float x, float y,
                                float pressure, uint64_t t_ns);
// Keyboard: a key by USB usage; repeat = an auto-repeat (ignored by the pad, kept for text); id 0 = the user's keyboard
InputhostErr inputhost_be_key(InputhostInstance *ih, uint32_t id, int usage, int down, int repeat, uint64_t t_ns);
InputhostErr inputhost_be_text(InputhostInstance *ih, uint32_t id, const char *utf8);
// One log line from a back end (level as InputhostHost.log: 0 error .. 3 debug; "\n" added when missing). Queued, delivered to the
// host log by the core outside its locks; safe from the device ops (they run under the device lock) and from the event thread.
void inputhost_be_log(InputhostInstance *ih, int level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
// 1: the core consumed the last event (a capture took it): the back end must not hand it to anyone else
int inputhost_be_consumed(InputhostInstance *ih);

#ifdef __cplusplus
}
#endif
