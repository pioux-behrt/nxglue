// nxglue port entry, AArch32 guests: the library's SDK functions on the AArch32 register file (the shared parts:
// nxglue_port_sdk.h). Included by nxglue_port_a32.h only (compiled in the port's link, layer port-binders). Was each A32
// port's hle/vi.c A32 bindings and input/hid_guest32.c's Npad thunks.
//  - nn::vi / nv:: / nn::pl / nn::time: the A32 flavours of the AArch64 header's host functions (4-byte guest pointers;
//    nv::'s allocator names mangle size_t as unsigned int)
//  - the offline applets and network: a console with one local user and no network (nn::account user picker / creator:
//    the local user, sys-host syshost_account_applet; nn::err ShowError: logged; nn::web offline pages: closed; nn::nifm:
//    requests decided at once, never available), the A32 manglings (was each A32 port's hle/nifm.c + applets.c rows)
//  - nn::swkbd ShowKeyboard (the library on-screen keyboard) and the InlineKeyboard rows (no-ops): core/rt binders/
//    nxglue_rt_swkbd.h in its table mode, A32 rows (ILP32 manglings; the initial text is not read on A32 yet)
//  - nn::hid: input-host's guest SDK rows bound by their sig (nx_sdk_row.h grammar), with no hand thunk per row: the
//    AAPCS32 words (r0-r3, then the stack; a 64-bit 'l' in an even register pair or an 8-aligned stack slot) are widened
//    to the row's parameters ('p' / 't' a zero-extended 64-bit guest address, 'i' int32_t, 'l' 64 bits) and the result
//    goes back to r0 ('i') or r0:r1 ('l' / 'p'). Each row gets a numbered trampoline at its first import. A row whose sig
//    has a float, a 128-bit value or a shape this table cannot call is refused with a FATAL line naming it.
// SPDX-License-Identifier: MIT
#pragma once
#include "nxglue_port_sdk.h"
#include "nxglue_port_aapcs32.h"
#include "syshost_account.h"
// nn::swkbd (ShowKeyboard: the library on-screen keyboard; InlineKeyboard: no-ops), core/rt binder rows in table mode
#define NXRT_SWKBD_ROWS_TABLE 1
#include "nxglue_rt_swkbd.h"
// nn::os thread names on the host threads (core/rt binder nxglue_rt_threadname.h, shape sdk-rows-2 f)
#include "nxglue_rt_threadname.h"

static void nxglue_port__attach(Cpu32 *c, uint64_t event, uint32_t handle, uint32_t clear_mode) {
    uint32_t args[4] = {(uint32_t)event, handle, 0, clear_mode};
    guest_call32_args(c, (uint32_t)guest_sym(nxglue_port__attach_sym), args, 4);
}

// ---- nn::vi / nv::
static void nxglue_port__vi32_nop(Cpu32 *c) { (void)c; }
static void nxglue_port__vi32_ok(Cpu32 *c) { c->r[0] = 0; }   // (also ListFrameHistory: no history kept, 0 frames)
static void nxglue_port__vi32_new(Cpu32 *c) {                 // OpenDefaultDisplay / CreateLayer: an opaque object
    if (c->r[0]) *(uint32_t *)G2H(c->r[0]) = H2G(hle32_alloc(0x100));
    c->r[0] = 0;
}
static void nxglue_port__vi32_display(Cpu32 *c) {   // OpenDefaultDisplay
    nxglue_port__vi_vsync_on();
    nxglue_port__vi32_new(c);
}
static void nxglue_port__vi32_native_window(Cpu32 *c) {
    uint32_t w = (uint32_t)nxglue_port__vi_native();
    if (c->r[0]) *(uint32_t *)G2H(c->r[0]) = w;
    c->r[0] = 0;
}
static void nxglue_port__vi32_vsync_event(Cpu32 *c) {   // GetDisplayVsyncEvent(SystemEventType *, Display *)
    uint32_t rd = 0;
    if (syshost_vsync_event(nxglue_port_hos(), &rd) != SYSHOST_OK) { LOG("[vi] no vsync event\n"); c->r[0] = 0; return; }
    nxglue_port__attach(c, c->r[0], rd, 1);   // (auto clear)
    c->r[0] = 0;
}

// ---- nn::pl
static void nxglue_port__pl32_state(Cpu32 *c) { c->r[0] = 1; }   // loaded
static void nxglue_port__pl32_addr(Cpu32 *c) { uint64_t s; c->r[0] = (uint32_t)nxglue_port__pl_font(c->r[0], &s); }
static void nxglue_port__pl32_size(Cpu32 *c) { uint64_t s; nxglue_port__pl_font(c->r[0], &s); c->r[0] = (uint32_t)s; }

// ---- nn::time
static void nxglue_port__time32_now(Cpu32 *c) {
    if (c->r[0]) { int64_t t = (int64_t)time(NULL); memcpy(G2H(c->r[0]), &t, 8); }
    c->r[0] = 0;
}

// ---- nn::hid: input-host's rows, widened from AAPCS32 by their sig
#define NXGLUE_PORT__W32_SLOTS 32   // rows bound at once (the table below has 21)
typedef struct NxgluePortW32 {
    const char *name;   // the mangled name (the table's string: identity is enough)
    NxSdkFn fn;
    char shape[NX_SDK_SIG_MAX + 2];   // the sig with 't' -> 'p' and no 'B' ("pip>i")
} NxgluePortW32;
static NxgluePortW32 nxglue_port__w32[NXGLUE_PORT__W32_SLOTS];
static uint32_t nxglue_port__w32_n;
// The shapes the table's rows have (each a typed call: the row's own prototype). A row of another shape: add it here.
typedef void (*nxglue_port__w32_v)(const NxSdkEnv *);
typedef void (*nxglue_port__w32_vp)(const NxSdkEnv *, uint64_t);
typedef void (*nxglue_port__w32_vi)(const NxSdkEnv *, int32_t);
typedef void (*nxglue_port__w32_vpp)(const NxSdkEnv *, uint64_t, uint64_t);
typedef void (*nxglue_port__w32_vppi)(const NxSdkEnv *, uint64_t, uint64_t, int32_t);
typedef int32_t (*nxglue_port__w32_i)(const NxSdkEnv *);
typedef int32_t (*nxglue_port__w32_ip)(const NxSdkEnv *, uint64_t);
typedef int32_t (*nxglue_port__w32_ipp)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*nxglue_port__w32_ipip)(const NxSdkEnv *, uint64_t, int32_t, uint64_t);
typedef int32_t (*nxglue_port__w32_ipipi)(const NxSdkEnv *, uint64_t, int32_t, uint64_t, int32_t);
#define NXGLUE_PORT__W32_R0 c->r[0] = (uint32_t)
#define NXGLUE_PORT__W32_SHAPES(X) \
    X("", v, (e), ) X("p", vp, (e, a[0]), ) X("i", vi, (e, (int32_t)a[0]), ) X("pp", vpp, (e, a[0], a[1]), ) \
    X("ppi", vppi, (e, a[0], a[1], (int32_t)a[2]), ) X(">i", i, (e), NXGLUE_PORT__W32_R0) \
    X("p>i", ip, (e, a[0]), NXGLUE_PORT__W32_R0) X("pp>i", ipp, (e, a[0], a[1]), NXGLUE_PORT__W32_R0) \
    X("pip>i", ipip, (e, a[0], (int32_t)a[1], a[2]), NXGLUE_PORT__W32_R0) \
    X("pipi>i", ipipi, (e, a[0], (int32_t)a[1], a[2], (int32_t)a[3]), NXGLUE_PORT__W32_R0)
static int nxglue_port__w32_known(const char *shape) {
#define NXGLUE_PORT__W32_IS(s, t, call, store) if (!strcmp(shape, s)) return 1;
    NXGLUE_PORT__W32_SHAPES(NXGLUE_PORT__W32_IS)
#undef NXGLUE_PORT__W32_IS
    return 0;
}
static void nxglue_port__w32_go(Cpu32 *c, uint32_t k) {
    const NxgluePortW32 *w = &nxglue_port__w32[k];
    uint64_t a[NX_SDK_SIG_MAX] = {0};
    nxglue_port_aapcs32_widen(w->shape, c->r, (const uint32_t *)G2H(c->r[13]), a, NX_SDK_SIG_MAX);   // (shape checked at the binding)
    NxSdkEnv env = nxglue_port__ih_env(c);
    const NxSdkEnv *e = &env;
#define NXGLUE_PORT__W32_CALL(s, t, call, store) \
    if (!strcmp(w->shape, s)) { store ((nxglue_port__w32_##t)w->fn) call; return; }
    NXGLUE_PORT__W32_SHAPES(NXGLUE_PORT__W32_CALL)
#undef NXGLUE_PORT__W32_CALL
}
// the trampolines: slot a * 8 + b
#define NXGLUE_PORT__W32_T(a, b) static void nxglue_port__w32_t##a##b(Cpu32 *c) { nxglue_port__w32_go(c, (a) * 8u + (b)); }
#define NXGLUE_PORT__W32_T8(a) NXGLUE_PORT__W32_T(a, 0) NXGLUE_PORT__W32_T(a, 1) NXGLUE_PORT__W32_T(a, 2) NXGLUE_PORT__W32_T(a, 3) \
    NXGLUE_PORT__W32_T(a, 4) NXGLUE_PORT__W32_T(a, 5) NXGLUE_PORT__W32_T(a, 6) NXGLUE_PORT__W32_T(a, 7)
NXGLUE_PORT__W32_T8(0)
NXGLUE_PORT__W32_T8(1)
NXGLUE_PORT__W32_T8(2)
NXGLUE_PORT__W32_T8(3)
#define NXGLUE_PORT__W32_R(a, b) nxglue_port__w32_t##a##b,
#define NXGLUE_PORT__W32_R8(a) NXGLUE_PORT__W32_R(a, 0) NXGLUE_PORT__W32_R(a, 1) NXGLUE_PORT__W32_R(a, 2) NXGLUE_PORT__W32_R(a, 3) \
    NXGLUE_PORT__W32_R(a, 4) NXGLUE_PORT__W32_R(a, 5) NXGLUE_PORT__W32_R(a, 6) NXGLUE_PORT__W32_R(a, 7)
static const HostFn32 nxglue_port__w32_t[NXGLUE_PORT__W32_SLOTS] = {
    NXGLUE_PORT__W32_R8(0) NXGLUE_PORT__W32_R8(1) NXGLUE_PORT__W32_R8(2) NXGLUE_PORT__W32_R8(3)};
// the row's trampoline (the same one at every boot: imports are bound again after a reboot)
static HostFn32 nxglue_port__w32_bind(const char *mangled) {
    for (uint32_t k = 0; k < nxglue_port__w32_n; k++)
        if (!strcmp(nxglue_port__w32[k].name, mangled)) return nxglue_port__w32_t[k];
    uint32_t n = 0;
    const NxSdkRow *rows = inputhost_sdk_table(&n), *r = NULL;
    for (uint32_t i = 0; rows && i < n && !r; i++)
        if (rows[i].mangled && !strcmp(rows[i].mangled, mangled)) r = &rows[i];
    if (!r || !r->fn || !r->sig) FATAL("input-host has no SDK row %s\n", mangled);
    if (nxglue_port__w32_n >= NXGLUE_PORT__W32_SLOTS) FATAL("core/port A32: more than %u SDK rows bound\n", NXGLUE_PORT__W32_SLOTS);
    NxgluePortW32 *w = &nxglue_port__w32[nxglue_port__w32_n];
    size_t o = 0;
    for (const char *s = r->sig + (r->sig[0] == 'B'); *s && o + 1 < sizeof w->shape; s++) w->shape[o++] = *s == 't' ? 'p' : *s;
    w->shape[o] = 0;
    if (!nxglue_port__w32_known(w->shape))   // (every known shape has only p / i / l letters)
        FATAL("core/port A32: SDK row %s has sig \"%s\", which the AAPCS32 widening cannot call\n", mangled, r->sig);
    w->name = r->mangled, w->fn = r->fn;
    return nxglue_port__w32_t[nxglue_port__w32_n++];
}


// ---- the offline applets and network (4-byte guest pointers; results in r0)
static void nxglue_port__acc32_log(void *user, const char *line) { (void)user; LOG("[applet] %s\n", line); }
static void nxglue_port__acc32_selector(Cpu32 *c) {   // ShowUserSelector(Uid *out, const UserSelectionSettings &)
    c->r[0] = syshost_account_applet(SYSHOST_ACCOUNT_USER_SELECTOR, c->r[0] ? (uint8_t *)G2H(c->r[0]) : NULL,
                                     nxglue_port__acc32_log, NULL);
}
static void nxglue_port__acc32_creator(Cpu32 *c) {
    c->r[0] = syshost_account_applet(SYSHOST_ACCOUNT_USER_CREATOR, NULL, nxglue_port__acc32_log, NULL);
}
static void nxglue_port__err32_show(Cpu32 *c) {       // ShowError(nn::Result): the error applet, logged; the game goes on
    uint32_t r = c->r[0];
    LOG("[applet] error applet: result %#x (module %u, description %u, lr %x)\n", r, r & 0x1ff, (r >> 9) & 0x1fff, c->r[14]);
}
static void nxglue_port__err32_show_code(Cpu32 *c) {  // ShowError(nn::err::ErrorCode {category, number})
    LOG("[applet] error applet: error code %u-%04u (lr %x)\n", c->r[0], c->r[1], c->r[14]);
}
static void nxglue_port__web32_offline(Cpu32 *c) {    // ShowOfflineHtmlPage(ReturnValue *out, const Arg &): closed at once
    LOG("[applet] web: offline HTML page requested (lr %x): not available, closed\n", c->r[14]);
    if (c->r[0]) { uint64_t one = 1; memcpy(G2H(c->r[0]), &one, sizeof one); }   // (exit reason 1: the back button)
    c->r[0] = 0;
}
// nn::nifm: the SDK client's service object never exists here (no nifm:u), so its calls crashed on a null pointer
#define NXGLUE_PORT__NIFM32_NO_NETWORK ((110u & 0x1ffu) | (3400u << 9))   // (any failure: games only test for success)
static void nxglue_port__nifm32_zero(Cpu32 *c) { c->r[0] = 0; }   // (Initialize ok; on hold / available: false)
static void nxglue_port__nifm32_none(Cpu32 *c) { c->r[0] = NXGLUE_PORT__NIFM32_NO_NETWORK; }
static void nxglue_port__nifm32_nop(Cpu32 *c) { (void)c; }

// ---- the table (a few dozen names, looked up once per import at load): host functions, or NULL = input-host's row
#define NXGLUE_PORT__VI(x) "_ZN2nn2vi" x
static const struct { const char *name; HostFn32 fn; } nxglue_port__sdk_rows[] = {
    {NXGLUE_PORT__VI("10InitializeEv"), nxglue_port__vi32_nop},
    {NXGLUE_PORT__VI("8FinalizeEv"), nxglue_port__vi32_nop},
    {NXGLUE_PORT__VI("18OpenDefaultDisplayEPPNS0_7DisplayE"), nxglue_port__vi32_display},
    {NXGLUE_PORT__VI("12CloseDisplayEPNS0_7DisplayE"), nxglue_port__vi32_nop},
    {NXGLUE_PORT__VI("11CreateLayerEPPNS0_5LayerEPNS0_7DisplayE"), nxglue_port__vi32_new},
    {NXGLUE_PORT__VI("12DestroyLayerEPNS0_5LayerE"), nxglue_port__vi32_nop},
    {NXGLUE_PORT__VI("16ListFrameHistoryEPNS0_9FrameInfoEiPKNS0_5LayerE"), nxglue_port__vi32_ok},
    {NXGLUE_PORT__VI("12SetLayerCropEPNS0_5LayerEiiii"), nxglue_port__vi32_ok},
    {NXGLUE_PORT__VI("19SetLayerScalingModeEPNS0_5LayerENS0_11ScalingModeE"), nxglue_port__vi32_ok},
    {NXGLUE_PORT__VI("15GetNativeWindowEPPvPNS0_5LayerE"), nxglue_port__vi32_native_window},
    {NXGLUE_PORT__VI("20GetDisplayVsyncEventEPNS_2os15SystemEventTypeEPNS0_7DisplayE"), nxglue_port__vi32_vsync_event},
    {"_ZN2nv18InitializeGraphicsEPvj", nxglue_port__vi32_nop},
    {"_ZN2nv16FinalizeGraphicsEv", nxglue_port__vi32_nop},
    {"_ZN2nv20SetGraphicsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", nxglue_port__vi32_nop},
    {"_ZN2nv28SetGraphicsDevtoolsAllocatorEPFPvjjS0_EPFvS0_S0_EPFS0_S0_jS0_ES0_", nxglue_port__vi32_nop},
    {"_ZN2nn2pl22GetSharedFontLoadStateENS0_14SharedFontTypeE", nxglue_port__pl32_state},
    {"_ZN2nn2pl20GetSharedFontAddressENS0_14SharedFontTypeE", nxglue_port__pl32_addr},
    {"_ZN2nn2pl17GetSharedFontSizeENS0_14SharedFontTypeE", nxglue_port__pl32_size},
    {"_ZN2nn4time23StandardUserSystemClock14GetCurrentTimeEPNS0_9PosixTimeE", nxglue_port__time32_now},
    {SYSHOST_ACCOUNT_SYM_SHOW_USER_SELECTOR, nxglue_port__acc32_selector},
    {SYSHOST_ACCOUNT_SYM_SHOW_USER_CREATOR, nxglue_port__acc32_creator},
    {"_ZN2nn3err9ShowErrorENS_6ResultE", nxglue_port__err32_show},
    {"_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", nxglue_port__err32_show_code},
    {"_ZN2nn3web19ShowOfflineHtmlPageEPNS0_26OfflineHtmlPageReturnValueERKNS0_22ShowOfflineHtmlPageArgE", nxglue_port__web32_offline},
    {"_ZN2nn4nifm10InitializeEv", nxglue_port__nifm32_zero},
    {"_ZN2nn4nifm19SetLocalNetworkModeEb", nxglue_port__nifm32_nop},
    {"_ZN2nn4nifm20SubmitNetworkRequestEv", nxglue_port__nifm32_nop},
    {"_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", nxglue_port__nifm32_nop},
    {"_ZN2nn4nifm22IsNetworkRequestOnHoldEv", nxglue_port__nifm32_zero},
    {"_ZN2nn4nifm18IsNetworkAvailableEv", nxglue_port__nifm32_zero},
    {"_ZN2nn4nifm26HandleNetworkRequestResultEv", nxglue_port__nifm32_none},
    {"_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", nxglue_port__nifm32_none},
    {"_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", nxglue_port__nifm32_none},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEPNS_6socket6InAddrE", nxglue_port__nifm32_none},
    {"_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", nxglue_port__nifm32_none},
#define NXGLUE_PORT__IH32_ROWS(T, nm) {NXGLUE_PORT__HID("12GetNpadStateEPNS0_" T "ERKj"), NULL}, \
    {NXGLUE_PORT__HID("13GetNpadStatesEPNS0_" T "EiRKj"), NULL},
    NXGLUE_PORT__IH_STYLES(NXGLUE_PORT__IH32_ROWS)
    {NXGLUE_PORT__S_SETSTYLES, NULL}, {NXGLUE_PORT__S_GETSTYLE, NULL}, {NXGLUE_PORT__S_BINDSTYLE, NULL},
    {NXGLUE_PORT__S_SETHOLD, NULL}, {NXGLUE_PORT__S_GETHOLD, NULL}, {NXGLUE_PORT__S_SHOWCS, NULL},
    {NXGLUE_PORT__HID("21ShowControllerSupportERKNS0_20ControllerSupportArgE"), NULL},   // (the SDK's one-argument overload)
    {NXGLUE_PORT__S_STRAP, NULL},
    {NXGLUE_PORT__S_VIBINIT, NULL}, {NXGLUE_PORT__S_VIBHANDLES, NULL}, {NXGLUE_PORT__S_VIBINFO, NULL},
    {NXGLUE_PORT__S_VIBSEND, NULL}, {NXGLUE_PORT__S_VIBSENDN, NULL},
};
static HostFn32 nxglue_port__sdk_symbol(const char *name) {
    for (size_t i = 0; i < sizeof nxglue_port__sdk_rows / sizeof nxglue_port__sdk_rows[0]; i++)
        if (!strcmp(nxglue_port__sdk_rows[i].name, name))
            return nxglue_port__sdk_rows[i].fn ? nxglue_port__sdk_rows[i].fn : nxglue_port__w32_bind(name);
    HostFn32 f = nxrt_swkbd__symbol(name);
    return f ? f : nxrt_threadname__symbol(name);
}
