// The SVC entry and table. x[0..7] is the register view (CONTRACTS 2): arguments in, results out, in place.
// SPDX-License-Identifier: MIT
#include <unistd.h>

#include "internal.h"
#include "nxplat_proc.h"

static void debug_string(uint64_t p, uint64_t len) {
    const char *s = nxrt_g2h(p);
    LOG("[guest] %.*s%s", (int)(len > 900 ? 900 : len), s, len && s[len - 1] != '\n' ? "\n" : "");
}

// svcBreak: say what kind of stop it is and, for a failed Result (the SDK's abort hands a 4-byte info), which module and
// description failed. More often than not it is a check in the SDK on what one of our services answered. The guest call
// chain that led here comes from the host's fatal hook (the port's prints it, with symbols). Reason values: the public
// SVC description (Ryujinx BreakReason, MIT). Idea from shkankin/EoWRecomp c45ae525df (MIT).
static void break_report(uint64_t reason, uint64_t info, uint64_t size) {
    static const char *const kinds[] = {"panic", "assert", "user", "pre-load dll", "post-load dll", "pre-unload dll", "post-unload dll",
                                        "c++ exception"};
    uint32_t k = (uint32_t)reason & 0x7FFFFFFFu;
    LOG("[kernel] svcBreak: %s (reason %llx), info %llx size %llx\n", k < 8 ? kinds[k] : "unknown", U(reason), U(info), U(size));
    if (size == 4 && info >= LAY.guest_lo && info + 4 <= LAY.guest_hi && !(info & 3)) {
        uint32_t res = *(const uint32_t *)nxrt_g2h(info);
        LOG("[kernel] svcBreak result %#x (module %u, description %u)\n", res, res & 0x1FF, (res >> 9) & 0x1FFF);
    }
}
static uint64_t random64(void) {
    uint64_t v = 0;
    if (nxplat_random(&v, sizeof v)) v = nxrt_now() * 0x9E3779B97F4A7C15ull;
    return v;
}

static uint32_t get_info(uint32_t id0, uint64_t id1, uint64_t *out) {
    uint64_t v = 0;
    switch (id0) {
    case 0: v = 0xF; break;                                    // AllowedCpuIdBitmask
    case 1: v = 0xFFFFFFFFFFFFFFFFull; break;                  // AllowedThreadPrioBitmask
    case 2: v = LAY.alias_base; break;
    case 3: v = LAY.alias_size; break;
    case 4: v = LAY.heap_base; break;
    case 5: v = LAY.heap_max; break;
    case 6: case 21: v = nxrt_k.prof.app_memory_bytes; break;  // application memory (profile; default 3.2 GB, as on hardware)
    case 7: case 22: v = nxrt_heap_size() + 0x4000000; break;
    case 8: v = 0; break;
    case 9: v = 0; break;
    case 11: v = random64(); break;
    case 12: v = LAY.guest_lo; break;
    case 13: v = LAY.guest_hi - LAY.guest_lo; break;
    case 14: v = LAY.stack_base; break;
    case 15: v = LAY.stack_size; break;
    case 16: v = nxrt_k.system_resource_size; break;           // SystemResourceSizeTotal (main.npdm META + 0x14)
    case 17: v = 0; break;                                     // SystemResourceSizeUsed
    case 18: v = nxrt_k.prof.title_id; break;                  // ProgramId
    case 20: v = nxrt_mem_exc_page(); break;                   // UserExceptionContextAddress: a page of ours, per boot
    case 23: v = 1; break;                                     // IsApplication
    case 28: v = 0; break;                                     // AliasRegionExtraSize (18.0.0+ kernels): none
    default:
        LOG("[kernel] GetInfo unknown id %u/%llu\n", id0, U(id1));
        *out = 0;
        return NXRT_R_INVALID_ENUM;
    }
    *out = v;
    return NXRT_R_OK;
}

// SleepThread (in slices of at most 50 ms: a reboot does not wait out a long sleep); also nxrt_guest_sleep
static inline __attribute__((always_inline)) void sleep_current(KThread *cur, int64_t ns) {
    nxrt_gate_leave(cur);  // (a yield too: the core's other ready threads of this priority go first)
    if (ns <= 0) { nxplat_yield(); return; }
    nxrt_safe_enter(cur);
    for (uint64_t end = nxrt_now() + (uint64_t)ns, now; !__atomic_load_n(&nxrt_unwind_flag, __ATOMIC_RELAXED) && (now = nxrt_now()) < end;) {
        uint64_t d = end - now < 50000000 ? end - now : 50000000;
        nxplat_sleep_ns(d);
        nxrt_blocked += nxrt_now() - now;
    }
    nxrt_safe_leave(cur);
}
void nxrt_sleep_current(int64_t ns) { sleep_current(nxrt_cur, ns); }

static void svc_impl(uint64_t *x, uint32_t imm, uint64_t pc) {
    KThread *cur = nxrt_cur;
    switch (imm) {
    case 0x01: {  // SetHeapSize(_, size)
        uint32_t r = nxrt_set_heap_size(x[1]);
        x[0] = r;
        if (r == NXRT_R_OK) x[1] = LAY.heap_base;
        break;
    }
    case 0x02: x[0] = nxrt_set_memory_permission(x[0], x[1], (uint32_t)x[2]); break;
    case 0x03: x[0] = NXRT_R_OK; break;  // SetMemoryAttribute
    case 0x04:  // MapMemory(dst, src, size): src is inaccessible while mapped, so copying is equivalent
        memcpy(nxrt_g2h(x[0]), nxrt_g2h(x[1]), x[2]);
        nxrt_region_add(x[0], x[2], 0xB, 3);
        x[0] = NXRT_R_OK;
        break;
    case 0x05:  // UnmapMemory(dst, src, size): copy back
        memcpy(nxrt_g2h(x[1]), nxrt_g2h(x[0]), x[2]);
        nxrt_region_remove(x[0]);
        x[0] = NXRT_R_OK;
        break;
    case 0x06:  // QueryMemory(out_info, _, addr)
        nxrt_query_memory(x[2], x[0]);
        x[0] = NXRT_R_OK;
        x[1] = 0;
        break;
    case 0x07:  // ExitProcess: the host ends the process in order; the library never calls exit
        LOG("ExitProcess\n");
        if (nxrt_k.host.quit) nxrt_k.host.quit(nxrt_k.host.ctx, "ExitProcess");
        if (cur) nxrt_thread_exit();
        break;
    case 0x08: {  // CreateThread(_, entry, arg, stack_top, prio, core)
        uint64_t arg = x[2];
        KThread *t = nxrt_thread_new(x[1], &arg, 1, x[3], (int)x[4], (int)(int32_t)x[5]);
        if (!t) { x[0] = NXRT_R_OUT_OF_RESOURCE; break; }
        klock();
        t->handle = nxrt_handle_new_locked(&t->obj);
        uint32_t h = t->handle;
        uint64_t id = t->id;
        if (!h) nxrt_thread_maybe_free_locked(t);
        kunlock();
        if (!h) { x[0] = NXRT_R_OUT_OF_RESOURCE; break; }
        LOG("[kernel] CreateThread entry=%llx stack=%llx prio=%d core=%d -> %x (id %llu)\n", U(x[1]), U(x[3]), (int)x[4],
            (int)(int32_t)x[5], h, U(id));
        x[0] = NXRT_R_OK;
        x[1] = h;
        break;
    }
    case 0x09: x[0] = nxrt_guest_thread_start((uint32_t)x[0]); break;   // StartThread (kobj.c)
    case 0x0A: nxrt_thread_exit();  // ExitThread: back to thread_main, which signals the thread object
    case 0x0B: sleep_current(cur, (int64_t)x[0]); break;   // SleepThread
    case 0x0C: {  // GetThreadPriority(_, handle)
        klock();
        KThread *t = (KThread *)nxrt_handle_get_type_locked((uint32_t)x[1], KOBJ_THREAD);
        x[0] = t ? NXRT_R_OK : NXRT_R_INVALID_HANDLE;
        x[1] = t ? (uint64_t)t->prio : 0;
        kunlock();
        break;
    }
    case 0x0D: {  // SetThreadPriority
        klock();
        KThread *t = (KThread *)nxrt_handle_get_type_locked((uint32_t)x[0], KOBJ_THREAD);
        if (t) t->prio = (int)x[1];
        x[0] = t ? NXRT_R_OK : NXRT_R_INVALID_HANDLE;
        kunlock();
        break;
    }
    case 0x0E: {  // GetThreadCoreMask(_, _, handle): the mask that was set; the core follows it
        klock();
        KThread *t = (KThread *)nxrt_handle_get_type_locked((uint32_t)x[2], KOBJ_THREAD);
        x[0] = t ? NXRT_R_OK : NXRT_R_INVALID_HANDLE;
        x[1] = t ? (uint64_t)t->core : 0;
        x[2] = t && t->core_mask ? t->core_mask : 0xF;
        kunlock();
        break;
    }
    case 0x0F: {  // SetThreadCoreMask(handle, ideal core, mask): one core in the mask pins the thread there (gate)
        uint64_t mask = x[2] & ((1u << nxrt_k.prof.gate_cores) - 1);
        int ideal = (int)(int32_t)x[1];
        klock();
        KThread *th = (KThread *)nxrt_handle_get_type_locked((uint32_t)x[0], KOBJ_THREAD);
        if (th && mask) {
            th->gate_want = (mask & (mask - 1)) ? -1 : __builtin_ctzll(mask);
            // The core the thread reports (GetCurrentProcessorNumber): the ideal core, else the mask's lowest. A job
            // system with a queue per core goes by it: a worker moved to core 2 still saying 0 served core 0's
            // queue, and core 2's jobs never ran. A one-core mask runs the thread there whatever the ideal core.
            if (!(mask & (mask - 1))) th->core = __builtin_ctzll(mask);
            else if (ideal >= 0 && ideal < (int)nxrt_k.prof.gate_cores && (mask >> ideal & 1)) th->core = ideal;
            else if (!(mask >> th->core & 1)) th->core = __builtin_ctzll(mask);
            th->core_mask = mask;
            if (nxrt_k.knob.log_cores)
                LOG("[kernel] SetThreadCoreMask thread %llu (prio %d): ideal %d mask %llx\n", U(th->id), th->prio, ideal, U(x[2]));
        }
        kunlock();
        x[0] = NXRT_R_OK;
        break;
    }
    case 0x10: x[0] = cur ? (uint64_t)cur->core : 0; break;  // GetCurrentProcessorNumber
    case 0x11: case 0x12: case 0x17: {  // SignalEvent / ClearEvent / ResetSignal
        klock();
        KObject *ev = nxrt_handle_get_type_locked((uint32_t)x[0], KOBJ_EVENT);
        if (!ev) x[0] = NXRT_R_INVALID_HANDLE;
        else if (imm == 0x11) { nxrt_signal_locked(ev); x[0] = NXRT_R_OK; }
        else if (imm == 0x17 && !ev->signaled) x[0] = NXRT_R_INVALID_STATE;
        else { ev->signaled = false; x[0] = NXRT_R_OK; }
        kunlock();
        break;
    }
    case 0x13: {  // MapSharedMemory(handle, addr, size, perm)
        klock();
        NxrtShmem *s = (NxrtShmem *)nxrt_handle_get_type_locked((uint32_t)x[0], KOBJ_SHMEM);
        if (s) nxrt_obj_ref_locked(&s->obj);   // (kept over the hook, which runs with no lock held)
        kunlock();
        if (!s) { x[0] = NXRT_R_INVALID_HANDLE; break; }
        memset(nxrt_g2h(x[1]), 0, x[2]);
        nxrt_region_add(x[1], x[2], 6, 3);
        klock();
        s->guest_addr = x[1];  // host services write straight into the guest's mapping
        kunlock();
        if (s->on_map) s->on_map(s->user, x[1], x[2]);
        klock();
        nxrt_obj_unref_locked(&s->obj);
        kunlock();
        x[0] = NXRT_R_OK;
        break;
    }
    case 0x14: nxrt_region_remove(x[1]); x[0] = NXRT_R_OK; break;  // UnmapSharedMemory
    case 0x15: {  // CreateTransferMemory(_, addr, size, perm)
        KTransferMem *t = calloc(1, sizeof *t);
        if (!t) { x[0] = NXRT_R_OUT_OF_RESOURCE; break; }
        t->obj.type = KOBJ_TMEM;
        t->addr = x[1];
        t->size = x[2];
        klock();
        uint32_t h = nxrt_handle_new_locked(&t->obj);
        kunlock();
        if (!h) { free(t); x[0] = NXRT_R_OUT_OF_RESOURCE; break; }
        x[0] = NXRT_R_OK;
        x[1] = h;
        break;
    }
    case 0x16:  // CloseHandle (a handle that is not one: OK, as before)
        nxrt_handle_close((uint32_t)x[0]);
        x[0] = NXRT_R_OK;
        break;
    case 0x18: {  // WaitSynchronization(_, handles, count, timeout)
        int32_t idx = -1;
        x[0] = nxrt_svc_wait_synchronization(x[1], (int32_t)x[2], (int64_t)x[3], &idx);
        x[1] = (uint32_t)idx;
        break;
    }
    case 0x19: {  // CancelSynchronization
        klock();
        KThread *t = (KThread *)nxrt_handle_get_type_locked((uint32_t)x[0], KOBJ_THREAD);
        if (t) { t->cancel = true; nxrt_wake(t); }
        x[0] = t ? NXRT_R_OK : NXRT_R_INVALID_HANDLE;
        kunlock();
        break;
    }
    case 0x1A: x[0] = nxrt_svc_arbitrate_lock((uint32_t)x[0], x[1], (uint32_t)x[2]); break;
    case 0x1B: x[0] = nxrt_svc_arbitrate_unlock(x[0]); break;
    case 0x1C: x[0] = nxrt_svc_wait_process_wide_key(x[0], x[1], (uint32_t)x[2], (int64_t)x[3]); break;
    case 0x1D: nxrt_svc_signal_process_wide_key(x[0], (int32_t)x[1]); x[0] = NXRT_R_OK; break;
    case 0x1E: x[0] = nxrt_ticks(); break;
    case 0x1F: {  // ConnectToNamedPort(_, name)
        uint32_t h = nxrt_ipc_connect_named_port(nxrt_g2h(x[1]));
        x[0] = h ? NXRT_R_OK : NXRT_R_NOT_FOUND;
        x[1] = h;
        break;
    }
    case 0x21:  // SendSyncRequest (blocks the caller): the message is in the thread's TLS block
        nxrt_gate_leave(cur);
        x[0] = cur ? nxrt_ipc_handle_request(cur->tlr, 0x100, (uint32_t)x[0]) : NXRT_R_INVALID_STATE;
        break;
    case 0x22:  // SendSyncRequestWithUserBuffer(buf, size, handle)
        nxrt_gate_leave(cur);
        x[0] = nxrt_ipc_handle_request(x[0], x[1], (uint32_t)x[2]);
        break;
    case 0x24: x[0] = NXRT_R_OK; x[1] = 0x81; break;  // GetProcessId
    case 0x25: {  // GetThreadId(_, handle)
        klock();
        KThread *t = (KThread *)nxrt_handle_get_type_locked((uint32_t)x[1], KOBJ_THREAD);
        x[0] = t ? NXRT_R_OK : NXRT_R_INVALID_HANDLE;
        x[1] = t ? t->id : 0;
        kunlock();
        break;
    }
    case 0x26:  // Break
        if (x[0] & 0x80000000u) { LOG("[kernel] Break notification %llx\n", U(x[0])); x[0] = NXRT_R_OK; break; }
        break_report(x[0], x[1], x[2]);
        FATAL("svcBreak(reason=%llx, info=%llx, size=%llx) at %llx\n", U(x[0]), U(x[1]), U(x[2]), U(pc));
    case 0x27: debug_string(x[0], x[1]); x[0] = NXRT_R_OK; break;
    case 0x29: {  // GetInfo(_, id0, handle, id1)
        uint64_t v;
        x[0] = get_info((uint32_t)x[1], x[3], &v);
        x[1] = v;
        break;
    }
    case 0x2C: nxrt_map_physical(x[0], x[1]); x[0] = NXRT_R_OK; break;    // MapPhysicalMemory(addr, size)
    case 0x2D: nxrt_unmap_physical(x[0], x[1]); x[0] = NXRT_R_OK; break;  // UnmapPhysicalMemory
    case 0x32: x[0] = nxrt_svc_set_thread_activity((uint32_t)x[0], (uint32_t)x[1]); break;   // SetThreadActivity (suspend.c)
    case 0x33: x[0] = nxrt_svc_get_thread_context3(x[0], (uint32_t)x[1]); break;          // GetThreadContext3
    case 0x34: x[0] = nxrt_svc_wait_for_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int64_t)x[3]); break;
    case 0x35: x[0] = nxrt_svc_signal_to_address(x[0], (uint32_t)x[1], (int32_t)x[2], (int32_t)x[3]); break;
    case 0x45: {  // CreateEvent -> w1 writable, w2 readable
        KObject *ev = calloc(1, sizeof(NxrtEvent));
        if (!ev) { x[0] = NXRT_R_OUT_OF_RESOURCE; break; }
        ev->type = KOBJ_EVENT;
        klock();
        uint32_t w = nxrt_handle_new_locked(ev), r = w ? nxrt_handle_new_locked(ev) : 0;
        if (w && !r) nxrt_handle_close_locked(w);   // (frees it)
        kunlock();
        if (!w) free(ev);
        if (!r) { x[0] = NXRT_R_OUT_OF_RESOURCE; break; }
        x[0] = NXRT_R_OK;
        x[1] = w;
        x[2] = r;
        break;
    }
    case 0x5F: x[0] = NXRT_R_OK; break;  // FlushProcessDataCache: nothing to flush
    default:
        FATAL("unimplemented svc 0x%x at %llx (x0=%llx x1=%llx x2=%llx)\n", imm, U(pc), U(x[0]), U(x[1]), U(x[2]));
    }
}

// The port's SVC overrides: one 128-bit mask test when the table is empty for that number.
static uint64_t ovr_mask[2];
static const NxrtSvcOverride *ovr_cfg;

static bool overridden(uint64_t *x, uint32_t imm, uint64_t pc) {
    const NxrtConfig *c = &nxrt_k.cfg;
    if (__builtin_expect(ovr_cfg != c->svc_overrides, 0)) {   // (first SVC after nxrt_init)
        uint64_t m[2] = {0, 0};
        for (uint32_t i = 0; i < c->nsvc_overrides; i++)
            if (c->svc_overrides[i].imm < 128 && c->svc_overrides[i].fn) m[c->svc_overrides[i].imm >> 6] |= 1ull << (c->svc_overrides[i].imm & 63);
        __atomic_store_n(&ovr_mask[0], m[0], __ATOMIC_RELAXED);
        __atomic_store_n(&ovr_mask[1], m[1], __ATOMIC_RELAXED);
        __atomic_store_n(&ovr_cfg, c->svc_overrides, __ATOMIC_RELAXED);
    }
    if (imm >= 128 || !(__atomic_load_n(&ovr_mask[imm >> 6], __ATOMIC_RELAXED) >> (imm & 63) & 1)) return false;
    for (uint32_t i = 0; i < c->nsvc_overrides; i++)
        if (c->svc_overrides[i].imm == imm && c->svc_overrides[i].fn && c->svc_overrides[i].fn(x, pc)) return true;
    return false;
}

void nxrt_svc(uint64_t *x, uint32_t imm, uint64_t pc) {
    nxrt_unwind_point();
    if ((__atomic_load_n(nxrt_k.preempt_word, __ATOMIC_RELAXED) & 2) || (nxrt_k.prof.flags & NXRT_F_NO_PREEMPT_WORD)) nxrt_preempt_point();
    COUNT(n_svcs);
    if (!overridden(x, imm, pc)) {
        if (__builtin_expect(nxrt_k.knob.trace_svc, 0)) {
            uint64_t in[8];
            memcpy(in, x, sizeof in);
            if (nxrt_k.pers_on) nxrt_personality_svc(x, imm, pc);
            else svc_impl(x, imm, pc);
            if (nxrt_trace_on) nxrt_trace_svc(imm, pc, in, x);
            else LOG("[svc] %02x(%llx, %llx, %llx, %llx) -> %llx %llx %llx  @%llx\n", imm, U(in[0]), U(in[1]), U(in[2]), U(in[3]),
                     U(x[0]), U(x[1]), U(x[2]), U(pc));
        } else if (__builtin_expect(nxrt_k.pers_on, 0)) nxrt_personality_svc(x, imm, pc);   // (CONTRACTS 15)
        else svc_impl(x, imm, pc);
    }
    nxrt_unwind_point();
    nxrt_gate_sync(nxrt_cur);  // (a wait in the SVC handed the core on)
}
