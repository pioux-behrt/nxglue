// Library state, configuration, logging. SPDX-License-Identifier: MIT
#include <stdarg.h>

#include "kernel/internal.h"

NxrtKernel nxrt_k;

const char *nxrt_version_string(void) { return NXGLUE_RT_VERSION_STRING; }
const NxrtGame *nxrt_game(void) { return nxrt_k.inited ? &nxrt_k.prof : NULL; }

void nxrt_log(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (nxrt_k.host.log) nxrt_k.host.log(nxrt_k.host.ctx, b);
    else fputs(b, stderr);
}

void nxrt_fatal(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (nxrt_k.host.fatal) nxrt_k.host.fatal(nxrt_k.host.ctx, b);
    else fprintf(stderr, "FATAL: %s", b);
    abort();   // (the host's fatal must not return)
}

uint64_t nxrt_now(void) {
    if (nxrt_k.host.now_ns) return nxrt_k.host.now_ns(nxrt_k.host.ctx);
    return nxplat_now_ns();
}

const char *nxrt_env(const char *suffix) { return nxrt_k.host.env ? nxrt_k.host.env(nxrt_k.host.ctx, suffix) : NULL; }

// A size-prefixed struct from the port: a shorter one (an older port) is accepted, the rest reads as zero.
static bool take(void *dst, size_t cap, const void *src, uint32_t size, uint32_t abi, bool has_abi) {
    if (!src || size < 8 || (has_abi && !NXGLUE_ABI_OK(abi))) return false;
    memset(dst, 0, cap);
    memcpy(dst, src, size < cap ? size : cap);
    return true;
}

NxrtErr nxrt_init(const NxrtConfig *cfg) {
    NxrtKernel *k = &nxrt_k;
    if (k->inited) return NXRT_E_STATE;
    if (!cfg) return NXRT_E_ARG;
    NxrtKernel n;
    memset(&n, 0, sizeof n);
    if (!take(&n.cfg, sizeof n.cfg, cfg, cfg->size, cfg->abi, true)) return NXRT_E_ARG;
    const NxrtGame *p = n.cfg.profile;
    const NxrtCpuOps *c = n.cfg.cpu;
    const NxrtHost *h = n.cfg.host;
    if (!p || !take(&n.prof, sizeof n.prof, p, p->size, p->abi, true)) return NXRT_E_ARG;
    if (!c || !take(&n.cpu, sizeof n.cpu, c, c->size, c->abi, true)) return NXRT_E_ARG;
    if (h && !take(&n.host, sizeof n.host, h, h->size, h->abi, true)) return NXRT_E_ARG;
    if (!n.cpu.ctx_size || !n.cpu.ctx_init || !n.cpu.ctx_run) return NXRT_E_ARG;
    if (!n.cpu.ctx_align) n.cpu.ctx_align = 16;
    if (n.cpu.ctx_align & (n.cpu.ctx_align - 1)) return NXRT_E_ARG;
    if (n.prof.guest_bits != 64 && n.prof.guest_bits != 32) return NXRT_E_ARG;
    if (n.prof.nmodules > NXRT_MAX_MODULES) return NXRT_E_ARG;
    const NxrtLayout *l = &n.prof.layout;
    if (l->guest_hi <= l->guest_lo || l->tls_size < TLS_SLOT || !l->addr_bits || l->addr_bits > 63) return NXRT_E_ARG;
    if (!n.prof.gate_cores) n.prof.gate_cores = 4;
    if (n.prof.gate_cores > MAX_GATES) return NXRT_E_ARG;
    if (!n.prof.gate_give_up_ms) n.prof.gate_give_up_ms = 250;
    if (!n.prof.host_stack_bytes) n.prof.host_stack_bytes = 256ull << 20;
    if (!n.prof.fiber_host_stack_bytes) n.prof.fiber_host_stack_bytes = 1ull << 20;   // (1 MB + guard; a game that needs more sets its profile value)
    if (!n.prof.entry_nargs) n.prof.entry_nargs = 4;
    if (!n.prof.app_memory_bytes) n.prof.app_memory_bytes = 0xCD500000ull;
    if (!n.prof.thread_name_prefix) n.prof.thread_name_prefix = "g";
    if (!n.prof.main_thread_name) n.prof.main_thread_name = "g-main";
    if (n.prof.entry_nargs > 5) return NXRT_E_ARG;
    static volatile int own_word;   // (no word from the port: nothing reads the bit, SVCs test the gate itself)
    n.preempt_word = n.cfg.preempt_word ? n.cfg.preempt_word : &own_word;
    *k = n;
    // The debug knobs, read once. The library reads no environment itself.
    const char *e;
    k->knob.tick_scale = (e = nxrt_env("NXGLUE_DEBUG_TEST:tick_scale")) ? atof(e) : 1.0;
    k->knob.no_reap = (k->prof.flags & NXRT_F_THREAD_REAP_OFF) || nxrt_env("NXGLUE_DEBUG_TEST:no_thread_reap");
    // TRACE_SVC=1: one log line per SVC; any other value (not 0): the path of a binary record (CONTRACTS 11)
    e = nxrt_env("NXGLUE_DEBUG_LOG:trace_svc");
    k->knob.trace_svc = e && strcmp(e, "0");
    if (k->knob.trace_svc && strcmp(e, "1")) nxrt_trace_open(e);
    k->knob.log_cores = nxrt_env("NXGLUE_DEBUG_LOG:log_cores") != NULL;
    k->knob.dev_versions = nxrt_env("NXGLUE_DEBUG_TEST:dev_versions") != NULL;
    k->knob.thread_dump = nxrt_env("NXGLUE_DEBUG_LOG:thread_dump");
    e = nxrt_env("NXGLUE_DEBUG_TEST:core_gates");
    nxrt_gates_on = (k->prof.flags & NXRT_F_CORE_GATES) && (!e || atoi(e) != 0);
    nxrt_time_init();
    nxrt_gate_init();
    nxrt_ipc_init();
    if ((k->prof.flags & NXRT_F_NO_PREEMPT_WORD) && nxrt_gates_on) LOG("[kernel] no preempt word: core gates preempt at SVCs only\n");
    k->inited = true;
    return NXRT_OK;
}

void nxrt_shutdown(void) {
    if (!nxrt_k.inited) return;
    nxrt_reset();
    nxrt_loader_shutdown();
    nxrt_gamelib_shutdown();
    nxrt_mods_shutdown();
    nxrt_trace_close();
    nxrt_ipc_shutdown();
    nxrt_kobj_shutdown();   // (the library kinds and the personality: CONTRACTS 15)
    memset(&nxrt_k, 0, sizeof nxrt_k);
    nxrt_gates_on = 0;
}

void nxrt_set_system_resource_size(uint64_t bytes) { nxrt_k.system_resource_size = bytes; }

void nxrt_stats(NxrtStats *out) {
    if (!out || out->size < 8) return;
    NxrtStats s;
    memset(&s, 0, sizeof s);
    NxrtKernel *k = &nxrt_k;
    s.svcs = __atomic_load_n(&k->n_svcs, __ATOMIC_RELAXED);
    s.threads_created = __atomic_load_n(&k->n_created, __ATOMIC_RELAXED);
    s.threads_reaped = __atomic_load_n(&k->n_reaped, __ATOMIC_RELAXED);
    s.threads_freed = __atomic_load_n(&k->n_freed, __ATOMIC_RELAXED);
    s.gate_give_ups = __atomic_load_n(&k->n_give_ups, __ATOMIC_RELAXED);
    s.perm_ignored = __atomic_load_n(&k->n_perm_ignored, __ATOMIC_RELAXED);
    s.dead_signals = __atomic_load_n(&k->n_dead_signals, __ATOMIC_RELAXED);
    s.boots = __atomic_load_n(&k->n_boots, __ATOMIC_RELAXED);
    s.ipc_requests = __atomic_load_n(&k->n_ipc, __ATOMIC_RELAXED);
    s.ipc_stubbed = __atomic_load_n(&k->n_ipc_stubbed, __ATOMIC_RELAXED);
    s.ipc_limit_errors = __atomic_load_n(&k->n_ipc_limit, __ATOMIC_RELAXED);
    s.fibers_live = nxrt_fibers_live();

    klock();
    for (KThread *t = nxrt_threads; t; t = t->anext) s.threads_live += t->started && !t->finished;
    s.handles_live = nxrt_handles_live();
    s.sessions_live = nxrt_ipc_sessions_live();
    kunlock();
    s.regions = nxrt_mem_regions();
    s.tls_slots_live = nxrt_mem_tls_live();
    s.hle_heap_bytes = nxrt_mem_hle_bytes();
    uint32_t n = out->size < sizeof s ? out->size : (uint32_t)sizeof s;
    s.size = n;
    memcpy(out, &s, n);
}

void nxrt_host_log(const char *text) { if (text) nxrt_log("%s", text); }
void nxrt_host_fatal(const char *text) { nxrt_fatal("%s", text ? text : "(fatal)\n"); }
void nxrt_host_thread_name(const char *name) { if (name && nxrt_k.host.thread_name) nxrt_k.host.thread_name(nxrt_k.host.ctx, name); }
