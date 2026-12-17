// src/guest/npad_rows.h: the Npad layer's rows (src/guest/npad.c) for the one table in hid.c (CONTRACTS 7 r7).
// Internal to libinputhost.a (hidden). SPDX-License-Identifier: MIT
#ifndef IH_NPAD_ROWS_H
#define IH_NPAD_ROWS_H
#include <stdint.h>
#include "nx_sdk_row.h"

void ih_npad_state(const NxSdkEnv *e, uint64_t st, uint64_t id);
int32_t ih_npad_states(const NxSdkEnv *e, uint64_t st, int32_t count, uint64_t id);
void ih_npad_set_supported(const NxSdkEnv *e, int32_t mask);
int32_t ih_npad_style_set(const NxSdkEnv *e, uint64_t id_addr);
void ih_npad_bind_style_event(const NxSdkEnv *e, uint64_t id_addr, uint64_t event_addr, int32_t clear_mode);
void ih_npad_set_hold(const NxSdkEnv *e, int32_t hold);
int32_t ih_npad_get_hold(const NxSdkEnv *e);
int32_t ih_npad_show_support(const NxSdkEnv *e, uint64_t out, uint64_t arg);
int32_t ih_npad_show_support_noinfo(const NxSdkEnv *e, uint64_t arg);
int32_t ih_npad_show_strap_guide(const NxSdkEnv *e);
void ih_vib_init(const NxSdkEnv *e, uint64_t handle);
int32_t ih_vib_handles(const NxSdkEnv *e, uint64_t out, int32_t count, uint64_t id_addr, int32_t styles);
void ih_vib_info(const NxSdkEnv *e, uint64_t info, uint64_t handle);
void ih_vib_send(const NxSdkEnv *e, uint64_t handle, uint64_t value);
void ih_vib_send_n(const NxSdkEnv *e, uint64_t handles, uint64_t values, int32_t count);
void ih_six_state(const NxSdkEnv *e, uint64_t st, uint64_t handle);
int32_t ih_six_states(const NxSdkEnv *e, uint64_t st, int32_t count, uint64_t handle);
int32_t ih_six_handles(const NxSdkEnv *e, uint64_t out, int32_t count, uint64_t id_addr, int32_t styles);
void ih_six_nop(const NxSdkEnv *e, uint64_t handle);
int32_t ih_six_at_rest(const NxSdkEnv *e, uint64_t handle);
void ih_six_fusion_enable(const NxSdkEnv *e, uint64_t handle, int32_t on);
int32_t ih_six_fusion_enabled(const NxSdkEnv *e, uint64_t handle);
int32_t ih_six_drift_get(const NxSdkEnv *e, uint64_t handle);
void ih_six_drift_set(const NxSdkEnv *e, uint64_t handle, uint64_t mode_addr);
void ih_six_drift_reset(const NxSdkEnv *e, uint64_t handle);
int32_t ih_seven_init(const NxSdkEnv *e, uint64_t work, uint64_t size);
int32_t ih_seven_ok(const NxSdkEnv *e);
int32_t ih_seven_at_rest(const NxSdkEnv *e);
int32_t ih_seven_states(const NxSdkEnv *e, uint64_t st, int32_t count);

#define IH_NPAD_ROW2(family, mangled, sig, fn) { family, NX_SDK_L2, 0u, mangled, sig, (NxSdkFn)(fn), "v1" }
#define IH_NPAD_STATE(T) \
    IH_NPAD_ROW2("hid.npad.state", "_ZN2nn3hid12GetNpadStateEPNS0_" T "ERKj", "pp", ih_npad_state), \
    IH_NPAD_ROW2("hid.npad.states", "_ZN2nn3hid13GetNpadStatesEPNS0_" T "EiRKj", "pip>i", ih_npad_states)
#define IH_NPAD_ROWS \
    IH_NPAD_STATE("16NpadFullKeyState"), IH_NPAD_STATE("16NpadJoyDualState"), IH_NPAD_STATE("16NpadJoyLeftState"), \
    IH_NPAD_STATE("17NpadJoyRightState"), IH_NPAD_STATE("17NpadHandheldState"), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, \
               "_ZN2nn3hid24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", "i", \
               ih_npad_set_supported), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, "_ZN2nn3hid15GetNpadStyleSetERKj", "p>i", ih_npad_style_set), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, \
               "_ZN2nn3hid27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE", "ppi", \
               ih_npad_bind_style_event), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, "_ZN2nn3hid18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE", "i", \
               ih_npad_set_hold), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, "_ZN2nn3hid18GetNpadJoyHoldTypeEv", ">i", ih_npad_get_hold), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, \
               "_ZN2nn3hid21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE", \
               "pp>i", ih_npad_show_support), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, "_ZN2nn3hid21ShowControllerSupportERKNS0_20ControllerSupportArgE", "p>i", \
               ih_npad_show_support_noinfo), \
    NX_SDK_ROW("hid.npad.style", NX_SDK_L1, "_ZN2nn3hid24ShowControllerStrapGuideEv", ">i", ih_npad_show_strap_guide), \
    NX_SDK_ROW("hid.vibration", NX_SDK_L0, "_ZN2nn3hid25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE", "p", \
               ih_vib_init), \
    NX_SDK_ROW("hid.vibration", NX_SDK_L0, \
               "_ZN2nn3hid25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", \
               "pipi>i", ih_vib_handles), \
    NX_SDK_ROW("hid.vibration", NX_SDK_L0, \
               "_ZN2nn3hid22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE", "pp", \
               ih_vib_info), \
    NX_SDK_ROW("hid.vibration", NX_SDK_L0, \
               "_ZN2nn3hid18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE", "pp", ih_vib_send), \
    NX_SDK_ROW("hid.vibration", NX_SDK_L0, \
               "_ZN2nn3hid19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi", "ppi", \
               ih_vib_send_n), \
    IH_SIX_ROWS
// the six-axis rows (hid.sixaxis L2 states, hid.sixaxis.ctl L1 handles and controls; proposal 20261202-virtual-motion)
#define IH_SIX_H "RKNS0_19SixAxisSensorHandleE"
#define IH_SIX_ROWS \
    IH_NPAD_ROW2("hid.sixaxis", "_ZN2nn3hid21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateE" IH_SIX_H, "pp", ih_six_state), \
    IH_NPAD_ROW2("hid.sixaxis", "_ZN2nn3hid22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEi" IH_SIX_H, "pip>i", \
                 ih_six_states), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, \
               "_ZN2nn3hid23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE", \
               "pipi>i", ih_six_handles), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, "_ZN2nn3hid18StartSixAxisSensorE" IH_SIX_H, "p", ih_six_nop), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, "_ZN2nn3hid17StopSixAxisSensorE" IH_SIX_H, "p", ih_six_nop), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, "_ZN2nn3hid21IsSixAxisSensorAtRestE" IH_SIX_H, "p>i", ih_six_at_rest), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, "_ZN2nn3hid25EnableSixAxisSensorFusionE" IH_SIX_H "b", "pi", \
               ih_six_fusion_enable), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, "_ZN2nn3hid28IsSixAxisSensorFusionEnabledE" IH_SIX_H, "p>i", \
               ih_six_fusion_enabled), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, "_ZN2nn3hid25GetGyroscopeZeroDriftModeE" IH_SIX_H, "p>i", ih_six_drift_get), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, \
               "_ZN2nn3hid25SetGyroscopeZeroDriftModeE" IH_SIX_H "RKNS0_22GyroscopeZeroDriftModeE", "pp", ih_six_drift_set), \
    NX_SDK_ROW("hid.sixaxis.ctl", NX_SDK_L1, "_ZN2nn3hid27ResetGyroscopeZeroDriftModeE" IH_SIX_H, "p", ih_six_drift_reset), \
    IH_SEVEN_ROWS
// the console's own sensor (hid.sevensixaxis L1; proposal 20261206-sdkrow-hid-motion): docked play, so none. The rows
// answer as the 12 port copies did: every call succeeds, the sensor is at rest, no states.
#define IH_SEVEN_ROWS \
    NX_SDK_ROW("hid.sevensixaxis", NX_SDK_L1, "_ZN2nn3hid28InitializeSevenSixAxisSensorEPvm", "pl>i", ih_seven_init), \
    NX_SDK_ROW("hid.sevensixaxis", NX_SDK_L1, "_ZN2nn3hid23StartSevenSixAxisSensorEv", ">i", ih_seven_ok), \
    NX_SDK_ROW("hid.sevensixaxis", NX_SDK_L1, "_ZN2nn3hid22StopSevenSixAxisSensorEv", ">i", ih_seven_ok), \
    NX_SDK_ROW("hid.sevensixaxis", NX_SDK_L1, "_ZN2nn3hid32ResetSevenSixAxisSensorTimestampEv", ">i", ih_seven_ok), \
    NX_SDK_ROW("hid.sevensixaxis", NX_SDK_L1, "_ZN2nn3hid26IsSevenSixAxisSensorAtRestEv", ">i", ih_seven_at_rest), \
    NX_SDK_ROW("hid.sevensixaxis", NX_SDK_L1, "_ZN2nn3hid27GetSevenSixAxisSensorStatesEPNS0_23SevenSixAxisSensorStateEi", \
               "pi>i", ih_seven_states)
// state / states members: every GetNpadState(s) export (other style types, e.g. NpadGcState, are not rows yet:
// partial). The style rows share no type fragment (type NULL); vibration is stateless for the guest (L0).
#define IH_NPAD_FAMILIES \
    { "hid.npad.state", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "12GetNpadStateE" }, \
    { "hid.npad.states", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "13GetNpadStatesE" }, \
    { "hid.npad.style", NX_SDK_L1, 0u, NULL }, \
    { "hid.vibration", NX_SDK_L0, 0u, NULL }, \
    { "hid.sixaxis", NX_SDK_L2, NX_SDK_F_PARTIAL_OK, "18SixAxisSensorStateE" }, \
    { "hid.sixaxis.ctl", NX_SDK_L1, 0u, NULL }, \
    { "hid.sevensixaxis", NX_SDK_L1, 0u, NULL }
#endif
