// Thread dump: every guest thread's wait state and call chain into the log. SPDX-License-Identifier: MIT
#include <unistd.h>

#include "internal.h"

// Without the kernel lock when it cannot be had (a fatal error inside the kernel): the chains of running threads
// are a snapshot either way.
void nxrt_dump_threads(void) {
    bool locked = pthread_mutex_trylock(&nxrt_klock) == 0;
    for (KThread *t = nxrt_threads; t; t = t->anext) {
        static const char *const kinds[] = {"running", "mutex", "condvar", "arbiter"};
        LOG("[threads] thread %llu \"%s\" (handle %x, prio %d, core %d, gate %d%s%s)%s%s %s%s wait %llx\n", U(t->id), t->name,
            t->handle, t->prio, t->core, t->gate, t->gate_held ? " held" : "", t->gate_queued ? " queued" : "",
            t == nxrt_cur ? " CURRENT" : "", t->finished ? " finished" : "",
            t->wait_kind < 4 ? kinds[t->wait_kind] : "?", t->in_sync_wait ? " +WaitSynchronization" : "", U(t->wait_addr));
        if (t->in_sync_wait && t->sync_handles) {
            char b[256]; int n = 0;
            for (int i = 0; i < t->sync_count && i < 16 && n < 200; i++) {
                KObject *o = locked ? nxrt_handle_get_locked(t->sync_handles[i]) : NULL;
                n += snprintf(b + n, sizeof b - (size_t)n, " %x(type %d)", t->sync_handles[i], o ? (int)o->type : -1);
            }
            LOG("[threads]   handles%s\n", n ? b : " -");
        }
        if (t->wait_kind == WAIT_MUTEX && t->wait_addr) {  // the word: owner tag | waiters bit; and who that is
            uint32_t w = __atomic_load_n(nxrt_u32p(t->wait_addr), __ATOMIC_RELAXED);
            const KThread *owner = NULL;
            for (const KThread *o = nxrt_threads; o && !owner; o = o->anext)
                if (o->handle == (w & ~WAITERS_BIT)) owner = o;
            if (owner) LOG("[threads]   mutex word %08x: owner thread %llu \"%s\"%s\n", w, U(owner->id), owner->name, owner == t ? " (itself)" : "");
            else LOG("[threads]   mutex word %08x: owner unknown\n", w);
        }
        if (!t->finished && t != nxrt_cur && nxrt_k.cpu.ctx_print_chain) nxrt_k.cpu.ctx_print_chain(__atomic_load_n(&t->run_ctx, __ATOMIC_ACQUIRE));

    }
    if (locked) { nxrt_klock_depth++; kunlock(); }
}

// The THREAD_DUMP knob: "<seconds>[,<seconds>...]" since the first boot.
static void *dump_main(void *arg) {
    const char *spec = arg;
    uint64_t t0 = nxrt_now();
    for (const char *p = spec; p && *p;) {
        char *end;
        long at = strtol(p, &end, 10);
        if (end == p) break;
        p = end;
        while (nxrt_now() < t0 + (uint64_t)at * 1000000000ull) nxplat_sleep_ns(20000000);
        LOG("[threads] at %lds:\n", at);
        nxrt_dump_threads();
        if (*p == ',') p++;
    }
    return NULL;
}

void nxrt_dump_start(void) {
    static bool started;
    if (started || !nxrt_k.knob.thread_dump) return;
    started = true;
    pthread_t th;
    if (!pthread_create(&th, NULL, dump_main, (void *)(uintptr_t)nxrt_k.knob.thread_dump)) pthread_detach(th);
}
