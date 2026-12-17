// nxglue port entry, AArch64 guests, r2: the library's SDK functions for a port without service copies of its own
// (CONTRACTS core/port 2.2; sys-host syshost_services.h), on the AArch64 register file; the shared parts (vsync timer,
// fonts, input-host's events and hooks, reset): nxglue_port_sdk.h. Included by nxglue_port_a64.h only (it needs the
// guest CPU: compiled in the port's link, layer port-binders). Was every port's hle/vi.c, hos/pl.c and
// input/hid_guest.c (the Npad layer):
//  - nn::vi (the display and layer a game opens; the vsync event: sys-host's 60 Hz timer, syshost_vsync_event) and
//    nv:: (graphics driver set-up: nothing to do on the host)
//  - nn::pl shared fonts (syshost_pl_font: a console dump in fonts/, the OS fonts, the embedded font), with the SDK 13+
//    GetSharedFont (core/rt binders/nxglue_rt_plfont.h; was a port's runtime/pl_font.c)
//  - glslc, the NVN SDK's online GLSL compiler module, for a port that does not load it: set-up calls succeed, Compile*
//    is the library FATAL naming the caller (core/rt binders/nxglue_rt_glslc.h; was a port's runtime/glslc.c)
//  - nn::swkbd ShowKeyboard (the library's on-screen keyboard) and the InlineKeyboard rows (no-ops): core/rt's
//    binders/nxglue_rt_swkbd.h in its table mode (was every port's hle/swkbd.c)
//  - nn::os SetThreadName / SetThreadNamePointer / nnosSetThreadNamePointer: the SDK's own body, then the host thread is
//    named (core/rt binders/nxglue_rt_threadname.h; was each port's runtime/threadname.c)
//  - nn::time::StandardUserSystemClock::GetCurrentTime (the host clock; the SDK's shared-memory path can abort)
//  - the offline applets (nn::account user picker / creator: the local user; nn::err ShowError: logged; nn::web offline
//    pages: closed) and nn::nifm as a console without a network (was each port's hle/applets.c, hle/nifm.c)
//  - nn::hid Npad state, style set and its update event, hold type, ShowControllerSupport, ShowControllerStrapGuide, vibration: input-host's
//    guest SDK rows (include/guest/inputhost_sdk.h) over the bridge's guest memory, and their style-event hooks
// SPDX-License-Identifier: MIT
#pragma once
#include "nxglue_port_sdk.h"
#include "syshost_account.h"
// nn::swkbd (ShowKeyboard: the library's on-screen keyboard; InlineKeyboard: no-ops), core/rt's binder as table rows
#define NXRT_SWKBD_ROWS_TABLE 1
#include "nxglue_rt_swkbd.h"
// nn::os thread names on the host threads (core/rt binder nxglue_rt_threadname.h, shape sdk-rows-2 f)
#include "nxglue_rt_threadname.h"
// glslc (shape sdk-rows-3 i: rows only for names no loaded module defines) and nn::pl::GetSharedFont (j: a table row)
#include "nxglue_rt_glslc.h"
#define NXRT_PLFONT_INST nxglue_port_hos()
#include "nxglue_rt_plfont.h"

static void nxglue_port__attach(Cpu *c, uint64_t event, uint32_t handle, uint32_t clear_mode) {
    c->x[0] = event, c->x[1] = handle, c->x[2] = 0, c->x[3] = clear_mode;
    guest_call(c, guest_sym(nxglue_port__attach_sym));
}

// ---- nn::vi / nv::
static void nxglue_port__vi_nop(Cpu *c) { (void)c; }
static void nxglue_port__vi_ok(Cpu *c) { c->x[0] = 0; }
static void nxglue_port__vi_zero(Cpu *c) { c->x[0] = 0; }   // (ListFrameHistory: no history kept)
static void nxglue_port__vi_new(Cpu *c) {                    // OpenDefaultDisplay / CreateLayer: an opaque object
    uint64_t *out = (uint64_t *)nxrt_g2h(c->x[0]);
    if (out) *out = (uint64_t)(uintptr_t)hle_alloc(0x100);
    c->x[0] = 0;
}
static void nxglue_port__vi_display(Cpu *c) {   // OpenDefaultDisplay
    nxglue_port__vi_vsync_on();
    nxglue_port__vi_new(c);
}
static void nxglue_port__vi_native_window(Cpu *c) {
    uint64_t w = nxglue_port__vi_native();
    uint64_t *out = (uint64_t *)nxrt_g2h(c->x[0]);
    if (out) *out = w;
    c->x[0] = 0;
}
static void nxglue_port__vi_vsync_event(Cpu *c) {   // GetDisplayVsyncEvent(SystemEventType *, Display *)
    uint32_t rd = 0;
    if (syshost_vsync_event(nxglue_port_hos(), &rd) != SYSHOST_OK) { LOG("[vi] no vsync event\n"); c->x[0] = 0; return; }
    nxglue_port__attach(c, c->x[0], rd, 1);   // (auto clear)
    c->x[0] = 0;
}

// ---- nn::pl
static void nxglue_port__pl_state(Cpu *c) { c->x[0] = 1; }   // loaded
static void nxglue_port__pl_addr(Cpu *c) { uint64_t s; c->x[0] = nxglue_port__pl_font(c->x[0], &s); }
static void nxglue_port__pl_size(Cpu *c) { uint64_t s; nxglue_port__pl_font(c->x[0], &s); c->x[0] = s; }

// ---- nn::time
static void nxglue_port__time_now(Cpu *c) {
    int64_t *out = (int64_t *)nxrt_g2h(c->x[0]);
    if (out) *out = (int64_t)time(NULL);
    c->x[0] = 0;
}

// ---- nn::hid: input-host's rows on the AAPCS64 registers
static NxSdkFn nxglue_port__ih_fn(const char *mangled) {
    NxSdkFn f = inputhost_sdk_row(mangled);
    if (!f) FATAL("input-host has no SDK row %s\n", mangled);
    return f;
}
#define NXGLUE_PORT__IHR(sym, name, FT, call, store) static void name(Cpu *c) { \
        static FT f; \
        if (!f) f = (FT)nxglue_port__ih_fn(sym); \
        NxSdkEnv e = nxglue_port__ih_env(c); \
        store f call; }
typedef void (*nxglue_port__ih_pp)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*nxglue_port__ih_pip)(const NxSdkEnv *, uint64_t, int32_t, uint64_t);
typedef void (*nxglue_port__ih_i)(const NxSdkEnv *, int32_t);
typedef int32_t (*nxglue_port__ih_p_i)(const NxSdkEnv *, uint64_t);
typedef void (*nxglue_port__ih_ppi)(const NxSdkEnv *, uint64_t, uint64_t, int32_t);
typedef int32_t (*nxglue_port__ih_v_i)(const NxSdkEnv *);
typedef int32_t (*nxglue_port__ih_pp_i)(const NxSdkEnv *, uint64_t, uint64_t);
typedef void (*nxglue_port__ih_p)(const NxSdkEnv *, uint64_t);
typedef int32_t (*nxglue_port__ih_pipi)(const NxSdkEnv *, uint64_t, int32_t, uint64_t, int32_t);
#define NXGLUE_PORT__IH_STATE(T, nm) NXGLUE_PORT__IHR(NXGLUE_PORT__HID("12GetNpadStateEPNS0_" T "ERKj"), nxglue_port__ih_state_##nm, \
        nxglue_port__ih_pp, (&e, c->x[0], c->x[1]), )
#define NXGLUE_PORT__IH_STATES(T, nm) NXGLUE_PORT__IHR(NXGLUE_PORT__HID("13GetNpadStatesEPNS0_" T "EiRKj"), nxglue_port__ih_states_##nm, \
        nxglue_port__ih_pip, (&e, c->x[0], (int32_t)c->x[1], c->x[2]), c->x[0] = (uint32_t))
NXGLUE_PORT__IH_STYLES(NXGLUE_PORT__IH_STATE)
NXGLUE_PORT__IH_STYLES(NXGLUE_PORT__IH_STATES)
NXGLUE_PORT__IHR(NXGLUE_PORT__S_SETSTYLES, nxglue_port__ih_set_styles, nxglue_port__ih_i, (&e, (int32_t)c->x[0]), )
NXGLUE_PORT__IHR(NXGLUE_PORT__S_GETSTYLE, nxglue_port__ih_style, nxglue_port__ih_p_i, (&e, c->x[0]), c->x[0] = (uint32_t))
NXGLUE_PORT__IHR(NXGLUE_PORT__S_BINDSTYLE, nxglue_port__ih_bind_style, nxglue_port__ih_ppi, (&e, c->x[0], c->x[1], (int32_t)c->x[2]), )
NXGLUE_PORT__IHR(NXGLUE_PORT__S_SETHOLD, nxglue_port__ih_set_hold, nxglue_port__ih_i, (&e, (int32_t)c->x[0]), )
NXGLUE_PORT__IHR(NXGLUE_PORT__S_GETHOLD, nxglue_port__ih_get_hold, nxglue_port__ih_v_i, (&e), c->x[0] = (uint32_t))
NXGLUE_PORT__IHR(NXGLUE_PORT__S_SHOWCS, nxglue_port__ih_show_cs, nxglue_port__ih_pp_i, (&e, c->x[0], c->x[1]), c->x[0] = (uint32_t))
NXGLUE_PORT__IHR(NXGLUE_PORT__S_STRAP, nxglue_port__ih_strap, nxglue_port__ih_v_i, (&e), c->x[0] = (uint32_t))
NXGLUE_PORT__IHR(NXGLUE_PORT__S_VIBINIT, nxglue_port__ih_vib_init, nxglue_port__ih_p, (&e, c->x[0]), )
NXGLUE_PORT__IHR(NXGLUE_PORT__S_VIBHANDLES, nxglue_port__ih_vib_handles, nxglue_port__ih_pipi,
                 (&e, c->x[0], (int32_t)c->x[1], c->x[2], (int32_t)c->x[3]), c->x[0] = (uint32_t))
NXGLUE_PORT__IHR(NXGLUE_PORT__S_VIBINFO, nxglue_port__ih_vib_info, nxglue_port__ih_pp, (&e, c->x[0], c->x[1]), )
NXGLUE_PORT__IHR(NXGLUE_PORT__S_VIBSEND, nxglue_port__ih_vib_send, nxglue_port__ih_pp, (&e, c->x[0], c->x[1]), )
NXGLUE_PORT__IHR(NXGLUE_PORT__S_VIBSENDN, nxglue_port__ih_vib_send_n, nxglue_port__ih_ppi, (&e, c->x[0], c->x[1], (int32_t)c->x[2]), )

// ---- the offline applets and network (was each port's hle/applets.c + hle/nifm.c, Odyssey lineage): a console with
// one local user and no network. A game that opens the user picker at its title (a first-party game on "Press A") gets
// the local user at once (sys-host syshost_account_applet); the SDK bodies wait forever on applets that never answer.
static void nxglue_port__acc_log(void *user, const char *line) { (void)user; LOG("[applet] %s\n", line); }
static void nxglue_port__acc_selector(Cpu *c) {
    c->x[0] = syshost_account_applet(SYSHOST_ACCOUNT_USER_SELECTOR, (uint8_t *)nxrt_g2h(c->x[0]), nxglue_port__acc_log, NULL);
}
static void nxglue_port__acc_creator(Cpu *c) {
    c->x[0] = syshost_account_applet(SYSHOST_ACCOUNT_USER_CREATOR, NULL, nxglue_port__acc_log, NULL);
}
// nn::err::ShowError (the error applet, a message box on the Switch): logged; the game goes on
static void nxglue_port__err_show(Cpu *c) {
    uint32_t r = (uint32_t)c->x[0];
    LOG("[applet] error applet: result %#x (module %u, description %u, lr %llx)\n", r, r & 0x1ff, (r >> 9) & 0x1fff,
        (unsigned long long)c->x[30]);
}
static void nxglue_port__err_show_variant(Cpu *c) {
    LOG("[applet] error applet (result variant at %llx, lr %llx)\n", (unsigned long long)c->x[0], (unsigned long long)c->x[30]);
}
// nn::web::ShowOfflineHtmlPage(OfflineHtmlPageReturnValue *out, const ShowOfflineHtmlPageArg &): a page of the game's
// own HTML manual, which is not in the exefs / romfs a player dumps: closed at once (exit reason 1, the back button)
static void nxglue_port__web_offline(Cpu *c) {
    LOG("[applet] web: offline HTML page requested (lr %llx): not available, closed\n", (unsigned long long)c->x[30]);
    uint64_t *out = (uint64_t *)nxrt_g2h(c->x[0]);
    if (out) *out = 1;
    c->x[0] = 0;
}
// nn::nifm: the SDK client's service object never exists here (no nifm:u), so its calls crashed on a null pointer.
// Answered at the API level as a console without a network: requests are decided at once, never available.
#define NXGLUE_PORT__NIFM_NO_NETWORK ((110u & 0x1ffu) | (3400u << 9))   // (any failure: games only test for success)
static void nxglue_port__nifm_ok(Cpu *c) { c->x[0] = 0; }
static void nxglue_port__nifm_none(Cpu *c) { c->x[0] = NXGLUE_PORT__NIFM_NO_NETWORK; }
static void nxglue_port__nifm_false(Cpu *c) { c->x[0] = 0; }
static void nxglue_port__nifm_nop(Cpu *c) { (void)c; }

// ---- the table (sorted by nothing: a few dozen names, looked up once per import at load)
#define NXGLUE_PORT__VI(x) "_ZN2nn2vi" x
static const struct { const char *name; HostFn fn; } nxglue_port__sdk_rows[] = {
    {NXGLUE_PORT__VI("10InitializeEv"), nxglue_port__vi_nop},
    {NXGLUE_PORT__VI("8FinalizeEv"), nxglue_port__vi_nop},
    {NXGLUE_PORT__VI("18OpenDefaultDisplayEPPNS0_7DisplayE"), nxglue_port__vi_display},
    {NXGLUE_PORT__VI("12CloseDisplayEPNS0_7DisplayE"), nxglue_port__vi_nop},
    {NXGLUE_PORT__VI("11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE"), nxglue_port__vi_new},
    {NXGLUE_PORT__VI("12DestroyLayerEPNS0_5LayerE"), nxglue_port__vi_nop},
    {NXGLUE_PORT__VI("16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE"), nxglue_port__vi_zero},
    {NXGLUE_PORT__VI("12SetLayerCropEPNS0_5LayerEiiii"), nxglue_port__vi_ok},
    {NXGLUE_PORT__VI("19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE"), nxglue_port__vi_ok},
    {NXGLUE_PORT__VI("15GetNativeWindowEPPvPNS0_5LayerE"), nxglue_port__vi_native_window},
    {NXGLUE_PORT__VI("20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE"), nxglue_port__vi_vsync_event},
    {"_ZN2nv18InitializeGraphicsEPvm", nxglue_port__vi_nop},
    {"_ZN2nv16FinalizeGraphicsEv", nxglue_port__vi_nop},
    {"_ZN2nv20SetGraphicsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nxglue_port__vi_nop},
    {"_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvmmS0_EPFvS0_S0_EPFS0_S0_mS0_ES0_", nxglue_port__vi_nop},
    {"_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", nxglue_port__pl_state},
    {"_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", nxglue_port__pl_addr},
    {"_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", nxglue_port__pl_size},
#define NXGLUE_PORT__ROW(name, fn) {name, fn},
    NXRT_PLFONT_ROWS(NXGLUE_PORT__ROW)
#undef NXGLUE_PORT__ROW
    {"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", nxglue_port__time_now},
    {SYSHOST_ACCOUNT_SYM_SHOW_USER_SELECTOR, nxglue_port__acc_selector},
    {SYSHOST_ACCOUNT_SYM_SHOW_USER_CREATOR, nxglue_port__acc_creator},
    {"_ZN2nn3err9ShowErrorENS_6ResultE", nxglue_port__err_show},
    {"_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", nxglue_port__err_show_variant},
    {"_ZN2nn3web19ShowOfflineHtmlPageEPNS0_26OfflineHtmlPageReturnValueERKNS0_22ShowOfflineHtmlPageArgE", nxglue_port__web_offline},
    {"_ZN2nn4nifm10InitializeEv", nxglue_port__nifm_ok},
    {"_ZN2nn4nifm19SetLocalNetworkModeEb", nxglue_port__nifm_nop},
    {"_ZN2nn4nifm20SubmitNetworkRequestEv", nxglue_port__nifm_nop},
    {"_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", nxglue_port__nifm_nop},
    {"_ZN2nn4nifm22IsNetworkRequestOnHoldEv", nxglue_port__nifm_false},
    {"_ZN2nn4nifm18IsNetworkAvailableEv", nxglue_port__nifm_false},
    {"_ZN2nn4nifm26HandleNetworkRequestResultEv", nxglue_port__nifm_none},
    {"_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", nxglue_port__nifm_none},
    {"_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", nxglue_port__nifm_none},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", nxglue_port__nifm_none},
    {"_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", nxglue_port__nifm_none},
#define NXGLUE_PORT__IH_ROWS(T, nm) {NXGLUE_PORT__HID("12GetNpadStateEPNS0_" T "ERKj"), nxglue_port__ih_state_##nm}, \
    {NXGLUE_PORT__HID("13GetNpadStatesEPNS0_" T "EiRKj"), nxglue_port__ih_states_##nm},
    NXGLUE_PORT__IH_STYLES(NXGLUE_PORT__IH_ROWS)
    {NXGLUE_PORT__S_SETSTYLES, nxglue_port__ih_set_styles}, {NXGLUE_PORT__S_GETSTYLE, nxglue_port__ih_style},
    {NXGLUE_PORT__S_BINDSTYLE, nxglue_port__ih_bind_style}, {NXGLUE_PORT__S_SETHOLD, nxglue_port__ih_set_hold},
    {NXGLUE_PORT__S_GETHOLD, nxglue_port__ih_get_hold}, {NXGLUE_PORT__S_SHOWCS, nxglue_port__ih_show_cs},
    {NXGLUE_PORT__S_STRAP, nxglue_port__ih_strap},
    {NXGLUE_PORT__S_VIBINIT, nxglue_port__ih_vib_init}, {NXGLUE_PORT__S_VIBHANDLES, nxglue_port__ih_vib_handles},
    {NXGLUE_PORT__S_VIBINFO, nxglue_port__ih_vib_info}, {NXGLUE_PORT__S_VIBSEND, nxglue_port__ih_vib_send},
    {NXGLUE_PORT__S_VIBSENDN, nxglue_port__ih_vib_send_n},
};
static HostFn nxglue_port__sdk_symbol(const char *name) {
    for (size_t i = 0; i < sizeof nxglue_port__sdk_rows / sizeof nxglue_port__sdk_rows[0]; i++)
        if (!strcmp(nxglue_port__sdk_rows[i].name, name)) return nxglue_port__sdk_rows[i].fn;
    HostFn f = nxrt_swkbd__symbol(name);
    if (!f) f = nxrt_threadname__symbol(name);
    return f ? f : nxrt_glslc__symbol(name);   // (sdk-rows-3 i: only names no loaded module defines)
}
