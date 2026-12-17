// nxglue port entry: the instantiation pieces both guest widths share. Included by nxglue_port_a64.h and
// nxglue_port_a32.h (after their guest-lifter binder), never by a port (layer port-binders, outside every archive):
// guest-lifter's runtime hooks the archive is handed, the port's paths.c (weak, until H5 removes it), the knob hook,
// the port unit (NxglueUnit nxglue_unit_<code> in the link's unit section; its HLE / reset section bounds, module
// aliases, gfx-host defaults, values table) and the common half of NxgluePortLink. main() and the guest window's
// reservation are the app's (the port archive's src/app_main.c), once per link.
// SPDX-License-Identifier: MIT
#pragma once
#ifndef NXGLUE_PORT__ARCH
#error "nxglue_port_inst.h: include nxglue_port_a64.h or nxglue_port_a32.h, not this header"
#endif
#include "nxglue_rt_hooks.h"   // (NxgluePortLink.hooks_install: nxrt_hook_rows_install)

// guest-lifter's runtime (compiled in the port) and gfx-host's guest-heap step
const char *rt_host_fn_name(uint64_t pc, uint64_t *offset);
bool rt_fault_watch(uint64_t fault_addr, uint64_t host_pc);
void rt_fault_report(const char *what, uint64_t fault_addr, uint64_t host_pc, uint64_t host_lr);
void backend_guest_heap_prepare(void);   // (gfx-host, outside HOST_ABI)
// the port's gfx-host defaults (NXGLUE_PORT_NVN_DEFAULTS, see the width header; NxgluePortLink.nvn_defaults)
#ifdef NXGLUE_PORT_NVN_DEFAULTS
static const char *const nxglue_port__nvn_defaults[] = {NXGLUE_PORT_NVN_DEFAULTS, NULL};
#define NXGLUE_PORT__NVN_DEFAULTS nxglue_port__nvn_defaults
#else
#define NXGLUE_PORT__NVN_DEFAULTS NULL
#endif
// the port's runtime/paths.c, if it has one (r2: weak; absent = sys-host paths, the library default)
#if defined(_WIN32)
#define NXGLUE_PORT__PATHS(f) NULL
#else
#define NXGLUE_PORT__PATHS(f) f
#if !defined(_WIN32)
__attribute__((weak)) void rt_paths_init(void);
__attribute__((weak)) const char *rt_data_root(void);
__attribute__((weak)) bool rt_resource(const char *name, const char *dev_rel, char *out, size_t n);
#else
void rt_paths_init(void);
const char *rt_data_root(void);
bool rt_resource(const char *name, const char *dev_rel, char *out, size_t n);
#endif
#endif
// guest-lifter's knob hook (hooks.h): <P>_<suffix> through the entry's lookup (r2; weak: a port's own ct_env wins)
#if !defined(_WIN32)
__attribute__((weak)) const char *ct_env(const char *suffix);
__attribute__((weak)) const char *ct_env(const char *suffix) { return nxglue_port_env(suffix); }
#endif

// ---- the port unit (ports-in-monorepo U1, CONTRACTS core/port 2.4). NXGLUE_UNIT (the skeleton's -D, the port code as
// a C name) names the unit and its sections (compat/hle.h: hle_impls_<code>, resets_<code>; A32 hle32_impls_<code>);
// a build without it (a port's own Makefile) keeps the link-wide sections and names the unit after NXGLUE_PORT.
#define NXGLUE_PORT__CAT2(a, b) a##b
#define NXGLUE_PORT__CAT(a, b) NXGLUE_PORT__CAT2(a, b)
#define NXGLUE_PORT__STR2(a) #a
#define NXGLUE_PORT__STR(a) NXGLUE_PORT__STR2(a)
#ifndef NXGLUE_UNIT_MODULE_ALIASES
#define NXGLUE_UNIT_MODULE_ALIASES ""   // (the skeleton passes guestlifter.profile's module_alias pairs)
#endif
static int nxglue_port__unit_run(const NxglueUnit *u, int argc, char **argv);
#if defined(NXGLUE_UNIT)
// the unit code and its tables on every OS (W5 12-16: on Windows the unit had no code, so no profile folder, no
// nxglue.profile values (ctoad: NVN API_MINOR 312 -> the game never made sead::GraphicsNvn), no hooks / warps rows)
#define NXGLUE_PORT__UNIT NXGLUE_PORT__CAT(nxglue_unit_, NXGLUE_UNIT)
#define NXGLUE_PORT__UNIT_CODE NXGLUE_PORT__STR(NXGLUE_UNIT)
#endif
#if defined(NXGLUE_UNIT) && defined(__linux__)
// the unit's own sections (weak: a unit with no rows of its own has no section, the bounds are NULL)
#if NXGLUE_PORT__ARCH == 32
#define NXGLUE_PORT__HLE_SECT(edge) NXGLUE_PORT__CAT(NXGLUE_PORT__CAT(__, edge), NXGLUE_PORT__CAT(_hle32_impls_, NXGLUE_UNIT))
#else
#define NXGLUE_PORT__HLE_SECT(edge) NXGLUE_PORT__CAT(NXGLUE_PORT__CAT(__, edge), NXGLUE_PORT__CAT(_hle_impls_, NXGLUE_UNIT))
#endif
extern const char NXGLUE_PORT__HLE_SECT(start)[] __attribute__((weak));   // (the row type is the runtime's)
extern const char NXGLUE_PORT__HLE_SECT(stop)[] __attribute__((weak));
extern const ResetFn NXGLUE_PORT__CAT(__start_resets_, NXGLUE_UNIT)[] __attribute__((weak));
extern const ResetFn NXGLUE_PORT__CAT(__stop_resets_, NXGLUE_UNIT)[] __attribute__((weak));
#define NXGLUE_PORT__HLE_ROWS NXGLUE_PORT__HLE_SECT(start), NXGLUE_PORT__HLE_SECT(stop)
#define NXGLUE_PORT__RESETS_START NXGLUE_PORT__CAT(__start_resets_, NXGLUE_UNIT)
#define NXGLUE_PORT__RESETS_STOP NXGLUE_PORT__CAT(__stop_resets_, NXGLUE_UNIT)
#else
#define NXGLUE_PORT__HLE_ROWS NULL, NULL   // (the rows are in the link-wide section: no unit, or PE/COFF and Mach-O)
#define NXGLUE_PORT__RESETS_START __start_resets
#define NXGLUE_PORT__RESETS_STOP __stop_resets
#endif
#if defined(NXGLUE_UNIT)
// the unit's runtime/values.tsv (the skeleton's make rule names the array nxglue_values_tsv_<code>; weak: none; the objects
// are direct link inputs, never archive members, so a COFF weak default never hides them)
extern const char NXGLUE_PORT__CAT(nxglue_values_tsv_, NXGLUE_UNIT)[] __attribute__((weak));
#define NXGLUE_PORT__VALUES NXGLUE_PORT__CAT(nxglue_values_tsv_, NXGLUE_UNIT)
// the unit's runtime/hooks.tsv (array nxglue_hooks_tsv_<code>; weak: none)
extern const char NXGLUE_PORT__CAT(nxglue_hooks_tsv_, NXGLUE_UNIT)[] __attribute__((weak));
#define NXGLUE_PORT__HOOKS NXGLUE_PORT__CAT(nxglue_hooks_tsv_, NXGLUE_UNIT)
// the unit's runtime/warps.tsv (array nxglue_warps_tsv_<code>; weak: none)
extern const char NXGLUE_PORT__CAT(nxglue_warps_tsv_, NXGLUE_UNIT)[] __attribute__((weak));
#define NXGLUE_PORT__WARPS NXGLUE_PORT__CAT(nxglue_warps_tsv_, NXGLUE_UNIT)
#else
#define NXGLUE_PORT__UNIT NXGLUE_PORT__CAT(nxglue_unit_, NXGLUE_PORT)
#define NXGLUE_PORT__UNIT_CODE NULL     // (matched by names.exe_label)
#define NXGLUE_PORT__VALUES NULL
#define NXGLUE_PORT__HOOKS NULL
#define NXGLUE_PORT__WARPS NULL
#endif
const NxglueUnit NXGLUE_PORT__UNIT = {
    .size = sizeof(NxglueUnit), .abi = NXGLUE_ABI, .code = NXGLUE_PORT__UNIT_CODE, .port = &NXGLUE_PORT,
    .run = nxglue_port__unit_run, .module_aliases = NXGLUE_UNIT_MODULE_ALIASES,
    .nvn_defaults = NXGLUE_PORT__NVN_DEFAULTS, .values_tsv = NXGLUE_PORT__VALUES,
    .hooks_tsv = NXGLUE_PORT__HOOKS, .warps_tsv = NXGLUE_PORT__WARPS,
};
__attribute__((used, NX_SECTION_RETAIN_ section(NXGLUE_UNIT_SECTION))) static const NxglueUnit *const nxglue_port__unit_ref =
    &NXGLUE_PORT__UNIT;
static const NxglueUnit *nxglue_port__unit;   // (this unit while it runs)

// ---- the reset hooks (RT_ON_RESET, compat/hle.h): per-boot host state, run by nxrt_teardown
#ifdef __APPLE__
extern const ResetFn __start_resets[] __asm__("section$start$__DATA$__rt_reset");
extern const ResetFn __stop_resets[] __asm__("section$end$__DATA$__rt_reset");
#elif defined(__linux__) && !defined(NXGLUE_UNIT)
extern const ResetFn __start_resets[], __stop_resets[];  // (ELF: defined by the linker)
#elif defined(__linux__)
// (a unit: its own section, declared with the unit above)
#else
// PE/COFF: .rst$a < .rst$m (entries, compat/hle.h) < .rst$z (the linker sorts by the text after '$')
__attribute__((section(".rst$a"), used)) static const ResetFn __start_resets[1];
__attribute__((section(".rst$z"), used)) static const ResetFn __stop_resets[1];
#endif

// The width-independent half of the link (the width's header sets cpu, preempt_word, hle_alloc, host_symbol,
// stub_symbol, entry_args, dispatch_init and guest_abi, then calls this)
// NxgluePortLink.hooks_install: the hook rows' sites live in the link (the dispatcher's override is the width's)
static uint32_t nxglue_port__hooks_install(const NxgluePort *p) {
    const NxgluePortCatchup *cu = p && p->size >= offsetof(NxgluePort, catchup) + sizeof p->catchup ? &p->catchup : NULL;
    return nxrt_hook_rows_install(cu);
}
static void nxglue_port__link_common(NxgluePortLink *l) {
    const ResetFn *start = NXGLUE_PORT__RESETS_START, *stop = NXGLUE_PORT__RESETS_STOP;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    l->size = sizeof(NxgluePortLink), l->abi = NXGLUE_ABI;
    l->guest_heap_prepare = backend_guest_heap_prepare, l->fatal_trace = rt_fatal_trace;
    l->fault_watch = rt_fault_watch, l->fault_report = rt_fault_report, l->host_fn_name = rt_host_fn_name;
    l->resets = (const NxrtResetFn *)start, l->nresets = (uint32_t)(stop - start);
    l->paths_init = NXGLUE_PORT__PATHS(rt_paths_init), l->data_root = NXGLUE_PORT__PATHS(rt_data_root);
    l->resource = NXGLUE_PORT__PATHS(rt_resource);
    l->gfxhost_default = nxglue_port__nvn_default;
    l->port_services = nxglue_port__port_services();
    l->nvn_defaults = nxglue_port__unit ? nxglue_port__unit->nvn_defaults : NXGLUE_PORT__NVN_DEFAULTS;
    l->hooks_install = nxglue_port__hooks_install;
}
// The unit's values, hook and level tables fill .values.table / .hook_table / .warp_levels when the port left them NULL (the port table is
// const: a copy runs)
static const NxgluePort *nxglue_port__unit_port(const NxglueUnit *u) {
    static NxgluePort with_tables;
    const NxgluePort *p = u->port;
    bool v = u->values_tsv && p->size >= offsetof(NxgluePort, values) + sizeof p->values && !p->values.table;
    bool h = u->size >= offsetof(NxglueUnit, hooks_tsv) + sizeof u->hooks_tsv && u->hooks_tsv &&
             p->size >= offsetof(NxgluePort, hook_table) + sizeof p->hook_table && !p->hook_table;
    bool w = u->size >= offsetof(NxglueUnit, warps_tsv) + sizeof u->warps_tsv && u->warps_tsv &&
             p->size >= offsetof(NxgluePort, warp_levels) + sizeof p->warp_levels && !p->warp_levels;
    if (!v && !h && !w) return p;
    with_tables = *p;
    if (v) with_tables.values.table = u->values_tsv;
    if (h) with_tables.hook_table = u->hooks_tsv;
    if (w) with_tables.warp_levels = u->warps_tsv;
    return &with_tables;
}

