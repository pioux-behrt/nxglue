// tests/abi/layout.c: prints the size and field offsets of every public struct; `make abi-check` compares the output
// with tests/abi/layout_<model>.txt (lp64 pinned; ilp32 / llp64 when a cross compiler makes them: make abi-update).
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include "inputhost_test.h"

#define S(T) printf("%s size %zu align %zu\n", #T, sizeof(T), _Alignof(T))
#define F(T, f) printf("  %s.%s %zu\n", #T, #f, offsetof(T, f))
int main(void) {
    printf("# input-host (NXGLUE_ABI %d) layout, pointer %zu long %zu\n", NXGLUE_ABI, sizeof(void *), sizeof(long));
    S(InputhostControl); F(InputhostControl, kind); F(InputhostControl, bit); F(InputhostControl, label); F(InputhostControl, ini);
    F(InputhostControl, script); F(InputhostControl, def_pad); F(InputhostControl, def_key);
    S(InputhostLayout); F(InputhostLayout, name); F(InputhostLayout, count); F(InputhostLayout, controls);
    S(InputhostHost); F(InputhostHost, abi); F(InputhostHost, ctx); F(InputhostHost, log); F(InputhostHost, now_ns);
    F(InputhostHost, notify); F(InputhostHost, mouse_grab); F(InputhostHost, settings_dirty);
    S(InputhostConfig); F(InputhostConfig, abi); F(InputhostConfig, host); F(InputhostConfig, layout); F(InputhostConfig, max_players);
    F(InputhostConfig, port_prefix); F(InputhostConfig, motion_rate_hz); F(InputhostConfig, flags);
    F(InputhostConfig, pointer_activity); F(InputhostConfig, pointer_recenter);
    S(InputhostPlayerState); F(InputhostPlayerState, connected); F(InputhostPlayerState, buttons); F(InputhostPlayerState, lx);
    F(InputhostPlayerState, lt); F(InputhostPlayerState, caps); F(InputhostPlayerState, family); F(InputhostPlayerState, builtin);
    F(InputhostPlayerState, seq); F(InputhostPlayerState, t_ns);
    S(InputhostPlayerInfo); F(InputhostPlayerInfo, device_id); F(InputhostPlayerInfo, device_count); F(InputhostPlayerInfo, family);
    F(InputhostPlayerInfo, name);
    S(InputhostPadState); F(InputhostPadState, buttons); F(InputhostPadState, lx); F(InputhostPadState, rt);
    S(InputhostEvent); F(InputhostEvent, type); F(InputhostEvent, player); F(InputhostEvent, device_id); F(InputhostEvent, a);
    S(InputhostRumble); F(InputhostRumble, low); F(InputhostRumble, reserved_low_hz);
    S(InputhostCapture); F(InputhostCapture, state); F(InputhostCapture, player); F(InputhostCapture, ms_left); F(InputhostCapture, serial);
    S(InputhostActionDesc); F(InputhostActionDesc, id); F(InputhostActionDesc, label); F(InputhostActionDesc, def_pad);
    F(InputhostActionDesc, def_key); F(InputhostActionDesc, flags); F(InputhostActionDesc, group);
    S(InputhostActionInfo); F(InputhostActionInfo, id); F(InputhostActionInfo, label); F(InputhostActionInfo, flags);
    F(InputhostActionInfo, group); F(InputhostActionInfo, enabled); F(InputhostActionInfo, pad); F(InputhostActionInfo, key);
    F(InputhostActionInfo, control);
    S(InputhostMotionSample); F(InputhostMotionSample, flags); F(InputhostMotionSample, seq); F(InputhostMotionSample, t_ns);
    F(InputhostMotionSample, dt_ns); F(InputhostMotionSample, gyro); F(InputhostMotionSample, accel); F(InputhostMotionSample, angle);
    F(InputhostMotionSample, dir);
    S(InputhostPointer); F(InputhostPointer, source); F(InputhostPointer, hidden); F(InputhostPointer, modifier); F(InputhostPointer, x);
    S(InputhostSettingInfo); F(InputhostSettingInfo, name); F(InputhostSettingInfo, alias); F(InputhostSettingInfo, type);
    F(InputhostSettingInfo, live); F(InputhostSettingInfo, min); F(InputhostSettingInfo, def); F(InputhostSettingInfo, choices);
    F(InputhostSettingInfo, choice_count); F(InputhostSettingInfo, desc);
    S(InputhostSetting); F(InputhostSetting, origin); F(InputhostSetting, i); F(InputhostSetting, f); F(InputhostSetting, text);
    S(InputhostDeviceInfo); F(InputhostDeviceInfo, id); F(InputhostDeviceInfo, dev_class); F(InputhostDeviceInfo, caps);
    F(InputhostDeviceInfo, vendor); F(InputhostDeviceInfo, name); F(InputhostDeviceInfo, identity); F(InputhostDeviceInfo, model);
    S(InputhostDeviceOps); F(InputhostDeviceOps, rumble); F(InputhostDeviceOps, player_index); F(InputhostDeviceOps, close);
    S(InputhostMenuRow); F(InputhostMenuRow, section); F(InputhostMenuRow, order); F(InputhostMenuRow, setting);
    F(InputhostMenuRow, name); F(InputhostMenuRow, label); F(InputhostMenuRow, help); F(InputhostMenuRow, unit);
    F(InputhostMenuRow, type); F(InputhostMenuRow, audience); F(InputhostMenuRow, live); F(InputhostMenuRow, min);
    F(InputhostMenuRow, def); F(InputhostMenuRow, scale); F(InputhostMenuRow, choice_count);
    S(InputhostTouchPoint); F(InputhostTouchPoint, id); F(InputhostTouchPoint, x); F(InputhostTouchPoint, pressure);
    F(InputhostTouchPoint, flags); F(InputhostTouchPoint, t_down_ns); F(InputhostTouchPoint, seq); F(InputhostTouchPoint, source);
    F(InputhostTouchPoint, px); F(InputhostTouchPoint, reserved);
    S(InputhostTouchPlace); F(InputhostTouchPlace, visible); F(InputhostTouchPlace, x); F(InputhostTouchPlace, h);
    F(InputhostTouchPlace, rot); F(InputhostTouchPlace, reserved);
    S(InputhostTouchCursor); F(InputhostTouchCursor, active); F(InputhostTouchCursor, down); F(InputhostTouchCursor, x);
    F(InputhostTouchCursor, wx);
    S(InputhostTouchInset); F(InputhostTouchInset, sx); F(InputhostTouchInset, rot); F(InputhostTouchInset, flags);
    S(InputhostTouchInsets); F(InputhostTouchInsets, n); F(InputhostTouchInsets, stylus); F(InputhostTouchInsets, stylus_on);
    F(InputhostTouchInsets, inset);
    S(InputhostTouchTap); F(InputhostTouchTap, mode); F(InputhostTouchTap, x); F(InputhostTouchTap, active);
    F(InputhostTouchTap, reserved);
    S(InputhostTouchTaps); F(InputhostTouchTaps, n); F(InputhostTouchTaps, tap);
    return 0;
}
