// nxglue port entry, AArch32 guests: the instantiation (header-only, compiled once, in the port's runtime/port.c,
// after its NxgluePort; layer port-binders, outside every archive). The same entry as nxglue_port_a64.h for a game
// whose code is 32-bit (guest-lifter arch = a32; NxgluePort.rt.guest_bits 32, NXRT_LAYOUT_A32: the 4 GB guest window
// at host address 0). It defines what must live in the port's link: core/rt's A32 guest-lifter binder
// (nxglue_rt_guestlifter32.h: NxrtCpuOps on Cpu32, AAPCS32 thread start, the SVC path through guest-lifter's svc32),
// the rtld start-up callbacks (4-byte init arrays), the import lookups (guest-lifter's HLE32 table, then the library's
// NVN entry points and SDK functions; a logging stub for the rest), the port unit and its entry (main() is the app's). Was each A32 port's main.c, nxrt_profile.c host half, a32/nvn32.c,
// gfxhost/<p>_host.c + the generated <p>_procs.c, hle/vi.c A32 bindings and input/hid_guest32.c's Npad thunks.
// What the entry does with it (arguments, settings, the setup, the bridges, the boot / reboot loop, the quit) is
// core/port's, the same for both widths; the sys-host and audio-host bridges get SYSHOST_GUEST_ILP32.
// Use (the port's build passes guest-lifter's GUESTLIFTER_RT_CFLAGS for arch = a32, as for its lifted code):
//     #define NXGLUE_PORT jt_port          // the port's `static const NxgluePort jt_port = {...};`
//     #include "nxglue_port_a32.h"
// NXGLUE_PORT_NVN_DEFAULTS: the port's gfx-host defaults (origin port), as for nxglue_port_a64.h.
// SPDX-License-Identifier: MIT
#pragma once
#ifndef NXGLUE_PORT
#error "nxglue_port_a32.h: #define NXGLUE_PORT <the port's NxgluePort> first"
#endif
#ifndef GUESTLIFTER_A32
#error "nxglue_port_a32.h: build with guest-lifter's GUESTLIFTER_RT_CFLAGS for arch = a32 (-DGUESTLIFTER_A32=1)"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nxglue_port.h"
#include "syshost.h"    // (SYSHOST_GUEST_ILP32)
#include "hle.h"        // (core/rt binders/compat: Module, loader_module, guest_sym, RT_ON_RESET, LOG, FATAL)
#define NXRT_GUESTLIFTER32_DEFINE
#include "nxglue_rt_guestlifter32.h"
#include "hle32.h"      // (guest-lifter rt/a32: HostFn32, hle32_register / _lookup_impl, guest_call32(_args), G2H)

// ---- this width's words for the shared headers: the guest register file, its host functions, argument / result
#define NXGLUE_PORT__ARCH 32
#define NXGLUE_PORT__CPU Cpu32
#define NXGLUE_PORT__HOSTFN HostFn32
#define NXGLUE_PORT__ARG(c, i) ((c)->r[i])
#define NXGLUE_PORT__SET_RET(c, v) ((c)->r[0] = (uint32_t)(v))
#define NXGLUE_PORT__HLE_REGISTER(name, fn) hle32_register((name), (fn))
#define NXGLUE_PORT__HLE_LOOKUP(name) hle32_lookup_impl(name)
#include "nxglue_port_a32_nvn.h"
#include "nxglue_port_a32_sdk.h"   // (the library SDK functions while the library services are on)
#include "nxglue_port_inst.h"

// ---- rtld's start-up callbacks (nn::init::Start's r2 / r3, fini on the stack): each runs the modules of the plan
static NxgluePortRtldPlan nxglue_port__rtld;
static void nxglue_port__run_array(Cpu32 *c, uint64_t arr, uint64_t size) {
    for (uint64_t i = 0; i < size / 4; i++) {   // (4-byte entries)
        uint32_t fn = LD32(arr + 4 * i);
        if (fn) guest_call32(c, fn);
    }
}
// rtld runs a module's DT_INIT (it registers the module and its TLS template with musl via __nnmusl_init_dso, then
// runs its init_array); else the array.
static void nxglue_port__module_init(Cpu32 *c, const Module *m) {
    if (!m) return;
    LOG("init %s (DT_INIT %llx, %llu init_array entries)\n", m->name, (unsigned long long)m->init,
        (unsigned long long)(m->init_array_sz / 4));
    if (m->init) guest_call32(c, (uint32_t)m->init);
    else nxglue_port__run_array(c, m->init_array, m->init_array_sz);
}
static void nxglue_port__x2(Cpu32 *c) {
    for (uint32_t i = 0; i < nxglue_port__rtld.n2; i++) nxglue_port__module_init(c, loader_module(nxglue_port__rtld.x2[i]));
}
static void nxglue_port__x3(Cpu32 *c) {
    for (uint32_t i = 0; i < nxglue_port__rtld.n3; i++) nxglue_port__module_init(c, loader_module(nxglue_port__rtld.x3[i]));
}
static void nxglue_port__fini(Cpu32 *c) { (void)c; LOG("[rtld] nnMain returned (fini callback)\n"); }
// (the AUTO order for 5 arguments, 32-bit: r2 the sdk's constructors, r3 the other modules then main, fini; derive.c)
static void nxglue_port__entry_args(uint32_t thread_handle, uint32_t nargs, uint64_t args[5]) {
    nxglue_port_rtld_plan(&NXGLUE_PORT, nargs, &nxglue_port__rtld);
    bool all = false;
    for (uint32_t i = 0; i < nxglue_port__rtld.n3; i++) all |= !strcmp(nxglue_port__rtld.x3[i], "sdk");
    args[0] = thread_handle, args[1] = 0;
    args[2] = hle32_register(nxglue_port__rtld.n2 ? "<rtld_init_sdk>" : "<rtld_mark>", nxglue_port__x2);
    args[3] = hle32_register(all ? "<rtld_init_all>" : "<rtld_init_main>", nxglue_port__x3);
    if (nxglue_port__rtld.fini) args[4] = hle32_register("<rtld_fini>", nxglue_port__fini);
}

// ---- imports: a host implementation wins over the guest SDK's; an import nothing defines gets a logging stub
static uint64_t nxglue_port__host_symbol(const char *name) {
    {   // (the library's gfx-host entry points and boot functions)
        HostFn32 d = nxglue_port__nvn_symbol(name);
        if (d) return hle32_register(name, d);
    }
    HostFn32 impl = hle32_lookup_impl(name);
    if (!impl && nxglue_port_lib_services()) impl = nxglue_port__sdk_symbol(name);   // (the port's own wins)
    return impl ? hle32_register(name, impl) : 0;
}
static uint64_t nxglue_port__stub_symbol(const char *name) { return hle32_register(name, NULL); }

__attribute__((unused)) static int nxglue_port_main(const NxgluePort *port, int argc, char **argv) {
    static NxgluePortLink link;
    link = (NxgluePortLink){
        .cpu = nxrt_guestlifter32_cpu_ops(), .preempt_word = NXRT_GUESTLIFTER_PREEMPT_WORD,
        .hle_alloc = nxrt_guestlifter32_hle_alloc,
        .host_symbol = nxglue_port__host_symbol, .stub_symbol = nxglue_port__stub_symbol,
        .entry_args = nxglue_port__entry_args, .dispatch_init = nxglue_port__dispatch32_init, .guest_abi = SYSHOST_GUEST_ILP32,
    };
    nxglue_port__link_common(&link);
    return nxglue_port_run(port, &link, argc, argv);
}
// the unit's entry (NxglueUnit.run): its own HLE32 rows to guest-lifter's runtime, then the entry (the A32 runtime has
// no module aliases: .module_aliases is not used)
static int nxglue_port__unit_run(const NxglueUnit *u, int argc, char **argv) {
    nxglue_port__unit = u;
    hle32_impl_rows(NXGLUE_PORT__HLE_ROWS);
    return nxglue_port_main(nxglue_port__unit_port(u), argc, argv);
}
