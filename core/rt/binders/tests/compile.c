// Compile-only check of the binder and the compat headers against guest-lifter's headers (make binders-check):
// one file that defines the binder, uses every compat name a port service uses, and an HLE function.
// SPDX-License-Identifier: MIT
#define NXRT_GUESTLIFTER_DEFINE
#include "nxglue_rt_guestlifter.h"
#include "gamelib.h"
#include "hle.h"
#include "ipc.h"
#include "kernel.h"
#include "rt.h"
#include "nxglue_rt_guestlifter_fibers.h"
#include "nxglue_rt_swkbd.h"   // (the software keyboard rows: HLE_FUNC, ENV, LOG, the block hooks)
#include "nxglue_rt_hooks.h"   // (the game hooks: hook tables, guest call, safe peek)
#include "nxglue_rt_al.h"      // (the al:: engine helpers: nerves, demo probe, nerve execute thunks)
#include "nxglue_rt_threadname.h"   // (the thread-name rows, table form: shape sdk-rows-2 f)


static KEvent *ev;
static KSharedMem *shm;
static void shm_map(KSharedMem *s) { memset((void *)(uintptr_t)s->guest_addr, 0, s->size); }
SERVICE("tst:", tst_handler) {
    (void)s;
    switch (req->cmd) {
    case 0: {
        uint32_t w, r;
        ev = kernel_create_event_pair(&w, &r);
        resp->copy_handles[resp->ncopy++] = r;
        break;
    }
    case 1: {
        uint32_t h;
        shm = kernel_create_shared_memory(0x1000, shm_map, &h);
        resp->copy_handles[resp->ncopy++] = h;
        OUT(uint32_t, 0) = IN(uint32_t, 0);
        resp_size(resp, 4);
        break;
    }
    case 2: ipc_return_object(resp, service_new("child", tst_handler, NULL)); break;
    default: {
        IpcBuf *b = out_buf(req, 0), *a = in_buf(req, 0);
        if (a && b) memcpy((void *)(uintptr_t)b->addr, (const void *)(uintptr_t)a->addr, a->size < b->size ? a->size : b->size);
        nxrt_event_signal(ev);
    }
    }
}
HLE_FUNC("_ZN2nn2os9SleepThreadENS_8TimeSpanE", hle_sleep) { (void)c; kernel_block_begin(); kernel_gate_reenter(); }
RT_ON_RESET(port_reset) { ev = NULL; shm = NULL; }
// two reset hooks on one line (as two headers with a hook on the same line in one TU): each its own entry
static int resets_a, resets_b;
RT_ON_RESET(port_reset_a) { resets_a++; } RT_ON_RESET(port_reset_b) { resets_b++; }

int compat_use(void);
int compat_use(void) {
    Module *m = loader_module("main");
    int n = g_nmodules;
    uint64_t sz = m ? m->bytes : 0;
    const GameLibTables *g = gamelib_tables();
    const char *e = ENV("X");
    NxrtConfig cfg = {0};
    cfg.cpu = nxrt_guestlifter_cpu_ops();
    cfg.preempt_word = NXRT_GUESTLIFTER_PREEMPT_WORD;
    NxrtHost h = {0};
    h.hle_alloc = nxrt_guestlifter_hle_alloc;
    (void)h, (void)cfg;
    return n + (int)sz + (g != NULL) + (e != NULL) + (int)kernel_current_thread_handle() + (int)kernel_heap_size() + (g_rt_unwind ? 1 : 0)
           + (int)(GUEST_HI - GUEST_LO > 0) + (int)(STACK_BASE != 0) + (int)(HLE_HEAP != 0);
}
