// nxglue port entry, AArch64 guests: the instantiation (header-only, compiled once, in the port's runtime/port.c,
// after its NxgluePort; layer port-binders, outside every archive). It defines what must live in the port's link
// (guest-lifter's runtime is compiled there): the guest-lifter binder of core/rt, the rtld start-up callbacks, the
// import lookups, the port unit `nxglue_unit_<code>` (nxglue_port_inst.h) and its entry. main() is the app's (the port
// archive's src/app_main.c: --port / title id selection, then the unit's run).
// AArch32 guests: nxglue_port_a32.h, the same entry (the pieces both share: nxglue_port_inst.h, _nvn.h, _sdk.h).
// Use:
//     #define NXGLUE_PORT om_port          // the port's `static const NxgluePort om_port = {...};`
//     #include "nxglue_port_a64.h"
// NXGLUE_PORT_NVN_DEFAULTS: the port's gfx-host defaults (origin port) for the library's gfx-host instance, a
// comma-separated list of "GFXHOST_<X>=<value>" strings, e.g. `#define NXGLUE_PORT_NVN_DEFAULTS
// "GFXHOST_POOL_TEXTURES=1"` (a game with Tier C programs). Over the library defaults; the environment and the ini win, except for a port value (gfx-host settings port column 2:
// the profile [nvn] key or this list only, never the environment).
// SPDX-License-Identifier: MIT
#pragma once
#ifndef NXGLUE_PORT
#error "nxglue_port_a64.h: #define NXGLUE_PORT <the port's NxgluePort> first"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nxglue_port.h"
#include "syshost.h"    // (SYSHOST_GUEST_LP64)
#include "hle.h"        // (core/rt binders/compat: Cpu, Module, HostFn, guest_call, hle_register, loader_module, LOG)
#define NXRT_GUESTLIFTER_DEFINE
#include "nxglue_rt_guestlifter.h"

const char *gl_module_alias(const char *name);   // (guest-lifter's runtime: guestlifter.profile module_alias)
void gl_module_alias_set(const char *pairs);     // (r17: the unit's .module_aliases, before dispatch_init)

// ---- this width's words for the shared headers: the guest register file, its host functions, argument / result
#define NXGLUE_PORT__ARCH 64
#define NXGLUE_PORT__CPU Cpu
#define NXGLUE_PORT__HOSTFN HostFn
#define NXGLUE_PORT__ARG(c, i) ((c)->x[i])
#define NXGLUE_PORT__SET_RET(c, v) ((c)->x[0] = (uint64_t)(v))
#define NXGLUE_PORT__HLE_REGISTER(name, fn) hle_register((name), (fn))
#define NXGLUE_PORT__HLE_LOOKUP(name) hle_lookup_impl(name)
#include "nxglue_port_a64_nvn.h"
#include "nxglue_port_a64_sdk.h"   // (r2: the library SDK functions while the library services are on)
// shape sdk-rows e: the SDK diagnostics for every port (sys-host syshost_diag.h: nn::diag reports, sead halts, the heap
// wrappers), core/rt's binder in table mode: settings prefix = the port's names.env_prefix at run time; the heaps rows
// bound by name, the hle_<name> bodies weak (a port's own copy of the binder still wins). A64 guests only.
static const char *nxglue_port__diag_prefix(void) {
    const NxgluePort *p = nxglue_port_profile();
    return p ? p->names.env_prefix : NULL;
}
// shape sdk-rows-3 k: the port table's .stdalloc_cap_mb goes to sys-host heaps as a typed value (0 = none, as before)
static uint32_t nxglue_port__stdalloc_cap_mb(void) {
    const NxgluePort *p = nxglue_port_profile();
    return p && p->size >= offsetof(NxgluePort, stdalloc_cap_mb) + sizeof p->stdalloc_cap_mb ? p->stdalloc_cap_mb : 0;
}
#define NXRT_DIAG_PREFIX nxglue_port__diag_prefix()
#define NXRT_DIAG_STDALLOC_CAP_MB nxglue_port__stdalloc_cap_mb()
#define NXRT_DIAG_ROWS_TABLE 1
#include "nxglue_rt_diag.h"
// shape sdk-rows-2 g: the nn::os fiber rows (core/rt binder in table mode), bound only when .rt.flags has NXRT_F_FIBERS
#define NXRT_GL_FIBERS_ROWS_TABLE 1
#include "nxglue_rt_guestlifter_fibers.h"
#include "nxglue_port_inst.h"
#include "nxglue_rt_textcrawl.h"   // (NxgluePort.text_driver: the dialogue text driver, A64 only; NxgluePortLink.text_install)

// ---- rtld's start-up callbacks (nn::init::Start's x2 / x3 / x4): each runs the modules of the archive's plan
static NxgluePortRtldPlan nxglue_port__rtld;
static void nxglue_port__run_array(Cpu *c, uint64_t arr, uint64_t size) {
    for (uint64_t i = 0; i < size / 8; i++) {
        uint64_t fn = ((uint64_t *)arr)[i];
        if (fn) guest_call(c, fn);
    }
}
// rtld runs a module's DT_INIT (it registers the module and its TLS template with musl via __nnmusl_init_dso, then
// runs its init_array); else the array. A module_alias module (guestlifter.profile) is not lifted: its init never runs.
static void nxglue_port__module_init(Cpu *c, Module *m) {
    if (!m) return;
    const char *to = gl_module_alias(m->name);
    if (to) { LOG("init %s: skipped (module_alias of %s)\n", m->name, to); return; }
    LOG("init %s (DT_INIT %llx, %llu init_array entries)\n", m->name, (unsigned long long)m->init,
        (unsigned long long)(m->init_array_sz / 8));
    if (m->init) guest_call(c, m->init);
    else nxglue_port__run_array(c, m->init_array, m->init_array_sz);
}
static void nxglue_port__x2(Cpu *c) {
    for (uint32_t i = 0; i < nxglue_port__rtld.n2; i++) nxglue_port__module_init(c, loader_module(nxglue_port__rtld.x2[i]));
}
static void nxglue_port__x3(Cpu *c) {
    for (uint32_t i = 0; i < nxglue_port__rtld.n3; i++) nxglue_port__module_init(c, loader_module(nxglue_port__rtld.x3[i]));
}
static void nxglue_port__fini(Cpu *c) { (void)c; LOG("[rtld] nnMain returned (fini callback)\n"); }
static void nxglue_port__entry_args(uint32_t thread_handle, uint32_t nargs, uint64_t args[5]) {
    nxglue_port_rtld_plan(&NXGLUE_PORT, nargs, &nxglue_port__rtld);
    bool all = false;
    for (uint32_t i = 0; i < nxglue_port__rtld.n3; i++) all |= !strcmp(nxglue_port__rtld.x3[i], "sdk");
    args[0] = thread_handle, args[1] = 0;
    args[2] = hle_register(nxglue_port__rtld.n2 ? "<rtld_init_sdk>" : "<rtld_mark>", nxglue_port__x2);
    args[3] = hle_register(all ? "<rtld_init_all>" : "<rtld_init_main>", nxglue_port__x3);
    if (nxglue_port__rtld.fini) args[4] = hle_register("<rtld_fini>", nxglue_port__fini);
}

// ---- imports: a host implementation wins over the guest SDK's; an import nothing defines gets a logging stub
static uint64_t nxglue_port__host_symbol(const char *name) {
    {   // (r2: the library's gfx-host entry points and boot functions)
        HostFn d = nxglue_port__nvn_symbol(name);
        if (d) return hle_register(name, d);
    }
    HostFn impl = hle_lookup_impl(name);
    if (!impl) impl = nxrt_gl_fibers__row(NXGLUE_PORT.rt.flags, name);   // (sdk-rows-2 g: NXRT_F_FIBERS ports only)
    if (!impl && nxglue_port_lib_services()) impl = nxglue_port__sdk_symbol(name);   // (r2: the port's own wins)
    if (!impl) impl = nxrt_diag__symbol(name);   // (the heaps rows: the port's own wins)
    return impl ? hle_register(name, impl) : 0;
}
static uint64_t nxglue_port__stub_symbol(const char *name) { return hle_register(name, NULL); }

__attribute__((unused)) static int nxglue_port_main(const NxgluePort *port, int argc, char **argv) {
    static NxgluePortLink link;
    link = (NxgluePortLink){
        .cpu = nxrt_guestlifter_cpu_ops(), .preempt_word = NXRT_GUESTLIFTER_PREEMPT_WORD,
        .hle_alloc = nxrt_guestlifter_hle_alloc,
        .host_symbol = nxglue_port__host_symbol, .stub_symbol = nxglue_port__stub_symbol,
        .entry_args = nxglue_port__entry_args, .dispatch_init = dispatch_init, .guest_abi = SYSHOST_GUEST_LP64,
        .text_install = nxrt_textcrawl__install,
    };
    nxglue_port__link_common(&link);
    return nxglue_port_run(port, &link, argc, argv);
}
// the unit's entry (NxglueUnit.run): its own HLE rows and module aliases to guest-lifter's runtime, then the entry
static int nxglue_port__unit_run(const NxglueUnit *u, int argc, char **argv) {
    nxglue_port__unit = u;
    hle_impl_rows(NXGLUE_PORT__HLE_ROWS);
    gl_module_alias_set(u->module_aliases);
    return nxglue_port_main(nxglue_port__unit_port(u), argc, argv);
}
