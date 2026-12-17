// nxglue_rt_hid.h: the game's nn::hid calls answered by input-host's guest SDK rows (input-host CONTRACTS 7), for every
// AArch64 port with its own entry: one copy instead of each port's runtime/input/hid_guest.c binding block (proposal
// input-host/20261206-sdkrow-hid-motion). Header only, for ONE .c file of the port, after the port's own hle.h and
// kernel.h (the runtime names: Cpu, HLE_FUNC, RT_ON_RESET, LOG, FATAL, ENV, KEvent, kernel_create_event_pair,
// guest_call, guest_sym). Layer rt-binders; needs input-host's include/ and core/rt/bridge (nxrt_bridge_sys_host).
//
// What it binds (HLE_FUNC, so a game import of the name reaches the row; a name the game lacks binds nothing):
//   - the Npad layer: GetNpadState(s) for the five style types, SetSupportedNpadStyleSet, GetNpadStyleSet,
//     BindNpadStyleSetUpdateEvent, Set/GetNpadJoyHoldType, ShowControllerSupport, the vibration rows
//   - the six-axis sensor (hid.sixaxis, hid.sixaxis.ctl) and the console's own sensor (hid.sevensixaxis)
//   - InitializeTouchScreen / Mouse / Keyboard, GetTouchScreenState<1> and <16>, GetMouseState, GetKeyboardState
// and gives the rows their kernel (InputhostGuestHost): one guest system event per npad id for the style-set update
// event (AttachReadableHandleToSystemEvent on the calling guest thread), released at a reboot with the rows' state.
// Guest memory and the soft write tracking come from the bridge's host table (nxrt_bridge_sys_host); before the
// bridge exists guest addresses are host addresses.
//
// Generic per-poll work every old port carried (before each connected Npad state fill, player 1 only):
//   - the game's controller object (the npad id's address - 8): nxrt_hid_pad_obj() (the port's pad dump reads it)
//   - the pad-object watch: <NXRT_HID_WATCH_ENV>=lo,hi (hex offsets from the controller manager, default 0xa8,0xe0)
//     arms the dispatcher's write watch (g_watch_lo / g_watch_hi) over that range once
//   - the movie hook's Plus press: nxrt_hid_press_plus() holds Plus for ~10 presented frames at the next poll
//
// The port's file:
//   #include "hle.h"
//   #include "kernel.h"
//   #define NXRT_HID_WATCH_ENV "<PORT>_WATCH_PAD"                 // optional: the port's name for the watch knob
//   #define NXRT_HID_INSTANCE() my_ih()                           // optional: the instance a row uses (a port that
//                                                                 // makes it on first use); default: nxrt_hid_attach's
//   #define NXRT_HID_ON_STATE(c, npad_id, id_addr) my_poll(c, npad_id, id_addr)   // optional: the ONE game-unique hook
//   #include "nxglue_rt_hid.h"
// and, once the window's input-host instance exists, nxrt_hid_attach(ih). Other files of the port include it with
// NXRT_HID_PROTOTYPES_ONLY for the three calls. NXRT_HID_ON_STATE runs on the polling guest thread (c is its Cpu)
// before the generic work above, for every connected npad id (a port that wants player 1 tests npad_id == 0).
// Optional, to leave a group to the lifted SDK: NXRT_HID_NO_SIXAXIS (six-axis + seven-six-axis), NXRT_HID_NO_TOUCH,
// NXRT_HID_NO_MOUSE_KEYBOARD, NXRT_HID_NO_VIBRATION_SEND (SendVibrationValue(s): the hid service's vibration hook
// answers them instead).
// SPDX-License-Identifier: MIT
// (No #pragma once: the prototypes and the body have their own guards, so a file may include it for the prototypes
// first, through a port header, and then for the body.)
#ifndef NXRT_HID_PROTOS_
#define NXRT_HID_PROTOS_
#include <stdint.h>
struct InputhostInstance;
void nxrt_hid_attach(struct InputhostInstance *ih);   // once the instance exists (the rows' hooks and instance)
void nxrt_hid_press_plus(void);                       // the movie hook: hold Plus for the game at its next poll
uint64_t nxrt_hid_pad_obj(void);                      // the game's controller object (0 before the first poll)
#endif

#if !defined(NXRT_HID_PROTOTYPES_ONLY) && !defined(NXRT_HID_BODY_)
#define NXRT_HID_BODY_
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "inputhost.h"
#include "guest/inputhost_sdk.h"
#include "nxglue_rt_bridge.h"

#ifndef NXRT_HID_WATCH_ENV
#define NXRT_HID_WATCH_ENV "NXRT_HID_WATCH_PAD"
#endif

static struct InputhostInstance *nxrt_hid__ih;
static __thread Cpu *nxrt_hid__cpu;   // the calling guest thread's Cpu (the hooks run inside a row, with none of their own)
static uint64_t nxrt_hid__obj;
static volatile int nxrt_hid__plus;
uint64_t nxrt_hid_pad_obj(void) { return __atomic_load_n(&nxrt_hid__obj, __ATOMIC_ACQUIRE); }
void nxrt_hid_press_plus(void) { nxrt_hid__plus = 1; }

static void *nxrt_hid__g2h_id(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx, (void)n, (void)w; return (void *)(uintptr_t)a; }
static NxSdkEnv nxrt_hid__env(Cpu *c) {
    nxrt_hid__cpu = c;
    const SyshostHost *h = nxrt_bridge_sys_host();
#ifdef NXRT_HID_INSTANCE
    NxSdkEnv e = {sizeof(NxSdkEnv), NULL, nxrt_hid__g2h_id, NULL, NXRT_HID_INSTANCE()};
#else
    NxSdkEnv e = {sizeof(NxSdkEnv), NULL, nxrt_hid__g2h_id, NULL, nxrt_hid__ih};
#endif
    if (h && h->g2h) e.ctx = h->ctx, e.g2h = h->g2h, e.os_write = h->os_write;
    return e;
}
static NxSdkFn nxrt_hid__fn(const char *mangled) {
    NxSdkFn f = inputhost_sdk_row(mangled);
    if (!f) FATAL("input-host has no SDK row %s\n", mangled);
    return f;
}

// ---- the hooks the rows ask of the port (InputhostGuestHost)
#define NXRT_HID__EVENTS 9   // npad No1..No8, Handheld
static KEvent *nxrt_hid__ev[NXRT_HID__EVENTS];
static pthread_mutex_t nxrt_hid__mu = PTHREAD_MUTEX_INITIALIZER;
static int nxrt_hid__slot(uint32_t id) { return id < 8 ? (int)id : id == INPUTHOST_NPAD_HANDHELD_ID ? 8 : -1; }
static int nxrt_hid__bind(void *ctx, const NxSdkEnv *e, uint32_t npad_id, uint64_t event_addr, uint32_t clear_mode) {
    (void)ctx, (void)e;
    Cpu *c = nxrt_hid__cpu;
    int k = nxrt_hid__slot(npad_id);
    if (!c || k < 0) return -1;
    uint32_t w, r;
    KEvent *ev = kernel_create_event_pair(&w, &r);   // (our reference stays: the library signals it later)
    pthread_mutex_lock(&nxrt_hid__mu);
    KEvent *old = nxrt_hid__ev[k];
    nxrt_hid__ev[k] = ev;
    pthread_mutex_unlock(&nxrt_hid__mu);
    if (old) nxrt_event_release(old);
    // nn::os::AttachReadableHandleToSystemEvent(event, handle, managed = false, clear_mode)
    c->x[0] = event_addr, c->x[1] = r, c->x[2] = 0, c->x[3] = clear_mode;
    guest_call(c, guest_sym("_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE"));
    return 0;
}
static void nxrt_hid__signal(void *ctx, uint32_t npad_id) {
    (void)ctx;
    int k = nxrt_hid__slot(npad_id);
    if (k < 0) return;
    pthread_mutex_lock(&nxrt_hid__mu);
    if (nxrt_hid__ev[k]) nxrt_event_signal(nxrt_hid__ev[k]);
    pthread_mutex_unlock(&nxrt_hid__mu);
}
static void nxrt_hid__on_state(void *ctx, uint32_t npad_id, uint64_t id_addr) {
    (void)ctx;
#ifdef NXRT_HID_ON_STATE
    if (nxrt_hid__cpu) NXRT_HID_ON_STATE(nxrt_hid__cpu, npad_id, id_addr);
#endif
    if (npad_id != 0) return;
    if (!nxrt_hid__obj) __atomic_store_n(&nxrt_hid__obj, id_addr - 8, __ATOMIC_RELEASE);
    extern uint64_t g_watch_lo, g_watch_hi;   // (guest-lifter's dispatcher: the soft write watch)
    const char *w = ENV(NXRT_HID_WATCH_ENV);
    if (!g_watch_lo && w) {
        unsigned lo = 0x98 + 0x10, hi = 0x98 + 0x48;   // offsets from the controller manager
        sscanf(w, "%x,%x", &lo, &hi);
        g_watch_lo = id_addr - 8 - 0x98 + lo;
        g_watch_hi = id_addr - 8 - 0x98 + hi;
        LOG("[input] watching controller object %llx\n", (unsigned long long)(id_addr - 8));
    }
    if (nxrt_hid__plus > 0 && nxrt_hid__ih) {   // (held for ~10 presented frames: games poll several times a frame)
        inputhost_inject(nxrt_hid__ih, 0, INPUTHOST_BTN_START, 10);
        nxrt_hid__plus = 0;
    }
}
static void nxrt_hid__log(void *ctx, const char *line) { (void)ctx; LOG("%s%s", line, line[0] && line[strlen(line) - 1] == '\n' ? "" : "\n"); }
void nxrt_hid_attach(struct InputhostInstance *ih) {
    nxrt_hid__ih = ih;
    InputhostGuestHost h = {sizeof h, NULL, ih, nxrt_hid__bind, nxrt_hid__signal, nxrt_hid__on_state, nxrt_hid__log};
    inputhost_guest_set_host(&h);
}
// a reboot: the guest's events, its controller object and the rows' mask / hold / bound events start over
RT_ON_RESET(nxrt_hid__reset) {
    pthread_mutex_lock(&nxrt_hid__mu);
    for (int k = 0; k < NXRT_HID__EVENTS; k++) {
        if (nxrt_hid__ev[k]) nxrt_event_release(nxrt_hid__ev[k]);
        nxrt_hid__ev[k] = NULL;
    }
    pthread_mutex_unlock(&nxrt_hid__mu);
    __atomic_store_n(&nxrt_hid__obj, 0, __ATOMIC_RELEASE);
    nxrt_hid__plus = 0;
    inputhost_guest_npad_reset();
}

// ---- the rows (each looks its row up once)
#define NXRT_HID__ROW(sym, name, FT, call, store) HLE_FUNC(sym, name) { \
        static FT f; \
        if (!f) f = (FT)nxrt_hid__fn(sym); \
        NxSdkEnv e = nxrt_hid__env(c); \
        store f call; }
typedef void (*nxrt_hid__v)(const NxSdkEnv *);
typedef void (*nxrt_hid__p)(const NxSdkEnv *, uint64_t);
typedef void (*nxrt_hid__i)(const NxSdkEnv *, int32_t);
typedef void (*nxrt_hid__pp)(const NxSdkEnv *, uint64_t, uint64_t);
typedef void (*nxrt_hid__pi)(const NxSdkEnv *, uint64_t, int32_t);
typedef void (*nxrt_hid__ppi)(const NxSdkEnv *, uint64_t, uint64_t, int32_t);
typedef int32_t (*nxrt_hid__v_i)(const NxSdkEnv *);
typedef int32_t (*nxrt_hid__p_i)(const NxSdkEnv *, uint64_t);
typedef int32_t (*nxrt_hid__pp_i)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*nxrt_hid__pi_i)(const NxSdkEnv *, uint64_t, int32_t);
typedef int32_t (*nxrt_hid__pip_i)(const NxSdkEnv *, uint64_t, int32_t, uint64_t);
typedef int32_t (*nxrt_hid__pipi_i)(const NxSdkEnv *, uint64_t, int32_t, uint64_t, int32_t);
#define NXRT_HID__S(x) "_ZN2nn3hid" x
#define NXRT_HID__RET c->x[0] = (uint32_t)

#define NXRT_HID__STATE(T, nm) NXRT_HID__ROW(NXRT_HID__S("12GetNpadStateEPNS0_" T "ERKj"), nxrt_hid__state_##nm, \
        nxrt_hid__pp, (&e, c->x[0], c->x[1]), )
#define NXRT_HID__STATES(T, nm) NXRT_HID__ROW(NXRT_HID__S("13GetNpadStatesEPNS0_" T "EiRKj"), nxrt_hid__states_##nm, \
        nxrt_hid__pip_i, (&e, c->x[0], (int32_t)c->x[1], c->x[2]), NXRT_HID__RET)
// (one row a line: HLE_FUNC names its table entry by __LINE__)
NXRT_HID__STATE("16NpadFullKeyState", fullkey)
NXRT_HID__STATE("16NpadJoyDualState", dual)
NXRT_HID__STATE("16NpadJoyLeftState", left)
NXRT_HID__STATE("17NpadHandheldState", handheld)
NXRT_HID__STATE("17NpadJoyRightState", right)
NXRT_HID__STATES("16NpadFullKeyState", fullkey)
NXRT_HID__STATES("16NpadJoyDualState", dual)
NXRT_HID__STATES("16NpadJoyLeftState", left)
NXRT_HID__STATES("17NpadHandheldState", handheld)
NXRT_HID__STATES("17NpadJoyRightState", right)
NXRT_HID__ROW(NXRT_HID__S("24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"), nxrt_hid__set_styles,
              nxrt_hid__i, (&e, (int32_t)c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("15GetNpadStyleSetERKj"), nxrt_hid__style, nxrt_hid__p_i, (&e, c->x[0]), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE"),
              nxrt_hid__bind_style, nxrt_hid__ppi, (&e, c->x[0], c->x[1], (int32_t)c->x[2]), )
NXRT_HID__ROW(NXRT_HID__S("18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE"), nxrt_hid__set_hold, nxrt_hid__i, (&e, (int32_t)c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("18GetNpadJoyHoldTypeEv"), nxrt_hid__get_hold, nxrt_hid__v_i, (&e), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE"),
              nxrt_hid__show_cs, nxrt_hid__pp_i, (&e, c->x[0], c->x[1]), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE"), nxrt_hid__vib_init, nxrt_hid__p,
              (&e, c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"),
              nxrt_hid__vib_handles, nxrt_hid__pipi_i, (&e, c->x[0], (int32_t)c->x[1], c->x[2], (int32_t)c->x[3]), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE"), nxrt_hid__vib_info,
              nxrt_hid__pp, (&e, c->x[0], c->x[1]), )
#ifndef NXRT_HID_NO_VIBRATION_SEND
NXRT_HID__ROW(NXRT_HID__S("18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE"), nxrt_hid__vib_send,
              nxrt_hid__pp, (&e, c->x[0], c->x[1]), )
NXRT_HID__ROW(NXRT_HID__S("19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi"), nxrt_hid__vib_send_n,
              nxrt_hid__ppi, (&e, c->x[0], c->x[1], (int32_t)c->x[2]), )
#endif

#ifndef NXRT_HID_NO_SIXAXIS
#define NXRT_HID__SIXH "RKNS0_19SixAxisSensorHandleE"
NXRT_HID__ROW(NXRT_HID__S("21GetSixAxisSensorStateEPNS0_18SixAxisSensorStateE" NXRT_HID__SIXH), nxrt_hid__six_state, nxrt_hid__pp,
              (&e, c->x[0], c->x[1]), )
NXRT_HID__ROW(NXRT_HID__S("22GetSixAxisSensorStatesEPNS0_18SixAxisSensorStateEi" NXRT_HID__SIXH), nxrt_hid__six_states,
              nxrt_hid__pip_i, (&e, c->x[0], (int32_t)c->x[1], c->x[2]), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("23GetSixAxisSensorHandlesEPNS0_19SixAxisSensorHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE"),
              nxrt_hid__six_handles, nxrt_hid__pipi_i, (&e, c->x[0], (int32_t)c->x[1], c->x[2], (int32_t)c->x[3]), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("18StartSixAxisSensorE" NXRT_HID__SIXH), nxrt_hid__six_start, nxrt_hid__p, (&e, c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("17StopSixAxisSensorE" NXRT_HID__SIXH), nxrt_hid__six_stop, nxrt_hid__p, (&e, c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("21IsSixAxisSensorAtRestE" NXRT_HID__SIXH), nxrt_hid__six_rest, nxrt_hid__p_i, (&e, c->x[0]), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("25EnableSixAxisSensorFusionE" NXRT_HID__SIXH "b"), nxrt_hid__six_fusion_on, nxrt_hid__pi,
              (&e, c->x[0], (int32_t)(c->x[1] & 0xFF)), )
NXRT_HID__ROW(NXRT_HID__S("28IsSixAxisSensorFusionEnabledE" NXRT_HID__SIXH), nxrt_hid__six_fusion, nxrt_hid__p_i, (&e, c->x[0]),
              NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("25GetGyroscopeZeroDriftModeE" NXRT_HID__SIXH), nxrt_hid__drift_get, nxrt_hid__p_i, (&e, c->x[0]),
              NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("25SetGyroscopeZeroDriftModeE" NXRT_HID__SIXH "RKNS0_22GyroscopeZeroDriftModeE"), nxrt_hid__drift_set,
              nxrt_hid__pp, (&e, c->x[0], c->x[1]), )
NXRT_HID__ROW(NXRT_HID__S("27ResetGyroscopeZeroDriftModeE" NXRT_HID__SIXH), nxrt_hid__drift_reset, nxrt_hid__p, (&e, c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("28InitializeSevenSixAxisSensorEPvm"), nxrt_hid__seven_init, nxrt_hid__pp_i, (&e, c->x[0], c->x[1]),
              NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("23StartSevenSixAxisSensorEv"), nxrt_hid__seven_start, nxrt_hid__v_i, (&e), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("22StopSevenSixAxisSensorEv"), nxrt_hid__seven_stop, nxrt_hid__v_i, (&e), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("32ResetSevenSixAxisSensorTimestampEv"), nxrt_hid__seven_reset, nxrt_hid__v_i, (&e), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("26IsSevenSixAxisSensorAtRestEv"), nxrt_hid__seven_rest, nxrt_hid__v_i, (&e), NXRT_HID__RET)
NXRT_HID__ROW(NXRT_HID__S("27GetSevenSixAxisSensorStatesEPNS0_23SevenSixAxisSensorStateEi"), nxrt_hid__seven_states,
              nxrt_hid__pi_i, (&e, c->x[0], (int32_t)c->x[1]), NXRT_HID__RET)
#endif

#ifndef NXRT_HID_NO_TOUCH
NXRT_HID__ROW(NXRT_HID__S("21InitializeTouchScreenEv"), nxrt_hid__touch_init, nxrt_hid__v, (&e), )
NXRT_HID__ROW(NXRT_HID__S("19GetTouchScreenStateILm1EEEvPNS0_16TouchScreenStateIXT_EEE"), nxrt_hid__touch1, nxrt_hid__p, (&e, c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE"), nxrt_hid__touch16, nxrt_hid__p, (&e, c->x[0]), )
#endif
#ifndef NXRT_HID_NO_MOUSE_KEYBOARD
NXRT_HID__ROW(NXRT_HID__S("15InitializeMouseEv"), nxrt_hid__mouse_init, nxrt_hid__v, (&e), )
NXRT_HID__ROW(NXRT_HID__S("18InitializeKeyboardEv"), nxrt_hid__kbd_init, nxrt_hid__v, (&e), )
NXRT_HID__ROW(NXRT_HID__S("13GetMouseStateEPNS0_10MouseStateE"), nxrt_hid__mouse, nxrt_hid__p, (&e, c->x[0]), )
NXRT_HID__ROW(NXRT_HID__S("16GetKeyboardStateEPNS0_13KeyboardStateE"), nxrt_hid__kbd, nxrt_hid__p, (&e, c->x[0]), )
#endif
#endif   // NXRT_HID_BODY_
