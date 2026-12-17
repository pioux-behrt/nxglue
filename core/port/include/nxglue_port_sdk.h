// nxglue port entry, r2: the library's SDK functions for a port without service copies of its own (CONTRACTS
// core/port 2.2; sys-host syshost_services.h), the parts both guest widths share. Included by nxglue_port_a64_sdk.h and
// nxglue_port_a32_sdk.h only (compiled in the port's link, layer port-binders); each width's header holds the host
// functions on its register file and the name table. An import nothing in the port defines (no HLE_FUNC / HLE32_FUNC of
// that name) and that the table names binds there while the library services are on (nxglue_port_lib_services); a
// port's own host function always wins. Shared here:
//  - nn::vi's vsync timer (sys-host's 60 Hz timer, syshost_vsync_event) and the native window object
//  - nn::pl shared fonts (syshost_pl_font: a console dump in fonts/, the OS fonts, the embedded font)
//  - nn::hid: input-host's guest SDK rows (include/guest/inputhost_sdk.h) over the bridge's guest memory, their
//    style-event hooks (the update event per Npad id) and the rows' names
//  - the reboot reset, and the count of the port's own services (NxgluePortLink.port_services)
// SPDX-License-Identifier: MIT
#pragma once
#include <pthread.h>
#include <time.h>
#include "syshost_services.h"
#include "kernel.h"                 // (core/rt binders/compat: KEvent, kernel_create_event_pair)
#include "guest/inputhost_sdk.h"
#ifndef NXGLUE_PORT__ARCH
#error "nxglue_port_sdk.h: include nxglue_port_a64.h or nxglue_port_a32.h, not this header"
#endif

static __thread NXGLUE_PORT__CPU *nxglue_port__sdk_cpu;   // the calling guest thread's (the style-event hook has none)
static const char nxglue_port__attach_sym[] =
    "_ZN2nn2os33AttachReadableHandleToSystemEventEPNS0_15SystemEventTypeEjbNS0_14EventClearModeE";
// nn::os::AttachReadableHandleToSystemEvent(event, handle, managed = false, clear_mode) on the calling guest thread
// (the width's header: its call convention)
static void nxglue_port__attach(NXGLUE_PORT__CPU *c, uint64_t event, uint32_t handle, uint32_t clear_mode);

// ---- nn::vi
static uint64_t nxglue_port__vi_window;
// The 60 Hz vsync timer starts at the display open / native window, not only at GetDisplayVsyncEvent: a game that never
// asks for the event (it paces on NVN's present) still has the display timer, so the bench uncap's proof line
// ("[bench] uncap vsync-event:", sys-host) is logged for every port. Asking for the event later gets the same one.
static void nxglue_port__vi_vsync_on(void) {
    uint32_t rd = 0;
    (void)syshost_vsync_event(nxglue_port_hos(), &rd);   // (once: the event + timer are made at the first call)
}
static uint64_t nxglue_port__vi_native(void) {
    nxglue_port__vi_vsync_on();
    if (!nxglue_port__vi_window) nxglue_port__vi_window = (uint64_t)(uintptr_t)nxrt_hle_alloc(0x100);   // (the unit's own HLE heap: A64 or A32)
    return nxglue_port__vi_window;
}

// ---- nn::pl
static uint64_t nxglue_port__pl_font(uint64_t type, uint64_t *size) {
    uint64_t ga = 0;
    *size = 0;
    if (type > 5 || syshost_pl_font(nxglue_port_hos(), (uint32_t)type, &ga, size) != SYSHOST_OK) { *size = 0; return 0; }
    return ga;
}

// ---- nn::hid: input-host's rows (each looks its row up once), the style-set update events
#define NXGLUE_PORT__IH_EVENTS 9   // npad No1..No8, Handheld
static KEvent *nxglue_port__ih_ev[NXGLUE_PORT__IH_EVENTS];
static pthread_mutex_t nxglue_port__ih_mu = PTHREAD_MUTEX_INITIALIZER;
static int nxglue_port__ih_slot(uint32_t npad_id) { return npad_id < 8 ? (int)npad_id : npad_id == INPUTHOST_NPAD_HANDHELD_ID ? 8 : -1; }
static int nxglue_port__ih_bind(void *ctx, const NxSdkEnv *e, uint32_t npad_id, uint64_t event_addr, uint32_t clear_mode) {
    (void)ctx, (void)e;
    NXGLUE_PORT__CPU *c = nxglue_port__sdk_cpu;
    int k = nxglue_port__ih_slot(npad_id);
    if (!c || k < 0) return -1;
    uint32_t w, r;
    KEvent *ev = kernel_create_event_pair(&w, &r);   // (our reference stays: the library signals it later)
    pthread_mutex_lock(&nxglue_port__ih_mu);
    KEvent *old = nxglue_port__ih_ev[k];
    nxglue_port__ih_ev[k] = ev;
    pthread_mutex_unlock(&nxglue_port__ih_mu);
    if (old) nxrt_event_release(old);
    nxglue_port__attach(c, event_addr, r, clear_mode);
    return 0;
}
static void nxglue_port__ih_signal(void *ctx, uint32_t npad_id) {
    (void)ctx;
    int k = nxglue_port__ih_slot(npad_id);
    if (k < 0) return;
    pthread_mutex_lock(&nxglue_port__ih_mu);
    if (nxglue_port__ih_ev[k]) nxrt_event_signal(nxglue_port__ih_ev[k]);
    pthread_mutex_unlock(&nxglue_port__ih_mu);
}
static void nxglue_port__ih_log(void *ctx, const char *line) { (void)ctx; LOG("%s%s", line, line[0] && line[strlen(line) - 1] == '\n' ? "" : "\n"); }
// NxgluePort.on_game_tick (CONTRACTS core/port 6.5): input-host's on_state slot (the polling guest thread, before each
// connected npad's state fill) -> the archive's gate, which ticks the port at most once per presented frame. Only for
// a port that set the field or NxgluePort.values (6.6: the table's write rows tick there; neither: the slot stays
// empty, as before).
static void nxglue_port__ih_on_state(void *ctx, uint32_t npad_id, uint64_t id_addr) {
    (void)ctx, (void)npad_id, (void)id_addr;
    NXGLUE_PORT__CPU *c = nxglue_port__sdk_cpu;
    if (c) nxglue_port__game_tick((void *)c);
}
static NxSdkEnv nxglue_port__ih_env(NXGLUE_PORT__CPU *c) {
    static int attached;   // (the hooks, once the window's input-host instance exists)
    nxglue_port__sdk_cpu = c;
    if (!__atomic_exchange_n(&attached, 1, __ATOMIC_ACQ_REL)) {
        InputhostGuestHost h = {sizeof h, NULL, nxglue_port_inputhost(), nxglue_port__ih_bind, nxglue_port__ih_signal,
                                NXGLUE_PORT.on_game_tick || NXGLUE_PORT.values.table ? nxglue_port__ih_on_state : NULL,
                                nxglue_port__ih_log};
        inputhost_guest_set_host(&h);
    }
    NxSdkEnv e;
    nxglue_port_sdk_env(&e, nxglue_port_inputhost());
    return e;
}
#define NXGLUE_PORT__HID(x) "_ZN2nn3hid" x
#define NXGLUE_PORT__IH_STYLES(X) X("16NpadFullKeyState", fullkey) X("16NpadJoyDualState", dual) X("16NpadJoyLeftState", left) \
        X("17NpadHandheldState", handheld) X("17NpadJoyRightState", right)
#define NXGLUE_PORT__S_SETSTYLES NXGLUE_PORT__HID("24SetSupportedNpadStyleSetENS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE")
#define NXGLUE_PORT__S_GETSTYLE NXGLUE_PORT__HID("15GetNpadStyleSetERKj")
#define NXGLUE_PORT__S_BINDSTYLE NXGLUE_PORT__HID("27BindNpadStyleSetUpdateEventERKjPNS_2os15SystemEventTypeENS3_14EventClearModeE")
#define NXGLUE_PORT__S_SETHOLD NXGLUE_PORT__HID("18SetNpadJoyHoldTypeENS0_15NpadJoyHoldTypeE")
#define NXGLUE_PORT__S_GETHOLD NXGLUE_PORT__HID("18GetNpadJoyHoldTypeEv")
#define NXGLUE_PORT__S_SHOWCS NXGLUE_PORT__HID("21ShowControllerSupportEPNS0_27ControllerSupportResultInfoERKNS0_20ControllerSupportArgE")
#define NXGLUE_PORT__S_STRAP NXGLUE_PORT__HID("24ShowControllerStrapGuideEv")
#define NXGLUE_PORT__S_VIBINIT NXGLUE_PORT__HID("25InitializeVibrationDeviceERKNS0_21VibrationDeviceHandleE")
#define NXGLUE_PORT__S_VIBHANDLES NXGLUE_PORT__HID("25GetVibrationDeviceHandlesEPNS0_21VibrationDeviceHandleEiRKjNS_4util10BitFlagSetILi32ENS0_12NpadStyleTagEEE")
#define NXGLUE_PORT__S_VIBINFO NXGLUE_PORT__HID("22GetVibrationDeviceInfoEPNS0_19VibrationDeviceInfoERKNS0_21VibrationDeviceHandleE")
#define NXGLUE_PORT__S_VIBSEND NXGLUE_PORT__HID("18SendVibrationValueERKNS0_21VibrationDeviceHandleERKNS0_14VibrationValueE")
#define NXGLUE_PORT__S_VIBSENDN NXGLUE_PORT__HID("19SendVibrationValuesEPKNS0_21VibrationDeviceHandleEPKNS0_14VibrationValueEi")

// a reboot: the guest's events and the Npad answers start over (only while the library services are on)
RT_ON_RESET(nxglue_port__sdk_reset) {
    if (!nxglue_port_lib_services()) return;
    pthread_mutex_lock(&nxglue_port__ih_mu);
    for (int k = 0; k < NXGLUE_PORT__IH_EVENTS; k++) {
        if (nxglue_port__ih_ev[k]) nxrt_event_release(nxglue_port__ih_ev[k]);
        nxglue_port__ih_ev[k] = NULL;
    }
    pthread_mutex_unlock(&nxglue_port__ih_mu);
    inputhost_guest_npad_reset();
    nxglue_port__vi_window = 0;   // (HLE heap)
}

// ---- the port's own services (NXRT_SERVICE entries in this link): NxgluePortLink.port_services
#if defined(__APPLE__)
extern const NxrtServiceDef nxglue_port__svc_a[] __asm__("section$start$__DATA$__nxrt_svcs");
extern const NxrtServiceDef nxglue_port__svc_z[] __asm__("section$end$__DATA$__nxrt_svcs");
#elif defined(__linux__) || defined(__FreeBSD__)
extern const NxrtServiceDef __start_nxrt_services[] __attribute__((weak));
extern const NxrtServiceDef __stop_nxrt_services[] __attribute__((weak));
#define nxglue_port__svc_a __start_nxrt_services
#define nxglue_port__svc_z __stop_nxrt_services
#else
__attribute__((section(".nxsvc$a"), used)) static const NxrtServiceDef nxglue_port__svc_a[1];
__attribute__((section(".nxsvc$z"), used)) static const NxrtServiceDef nxglue_port__svc_z[1];
#endif
static uint32_t nxglue_port__port_services(void) {
    const NxrtServiceDef *a = nxglue_port__svc_a, *z = nxglue_port__svc_z;
    __asm__("" : "+r"(a), "+r"(z));   // (separate objects: keep the compiler from reasoning about them)
    uint32_t n = 0;
    for (; a && z && a < z; a++) n += a->name && a->handler;   // (PE: the bounds' own empty entries count 0)
    return n;
}
