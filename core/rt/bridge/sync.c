// The guest thread services of sys-host's nn::os rows (SyshostSync, sys-host CONTRACTS 4.9) on the kernel: every
// entry goes through nxrt_svc, the SVC entry lifted code uses, so the kernel's SVC bodies, unwind points (a reboot
// unwinds a row's wait like a lifted one), core gates, preemption and the SVC trace are unchanged. No kernel logic
// here. The pc given to nxrt_svc is 0: in a trace, an SVC with pc 0 came from a host row (lifted SVCs carry theirs).
// SPDX-License-Identifier: MIT
#include <string.h>

#include "nxglue_rt_bridge.h"
#include "syshost_sdk.h"

static uint64_t svc(uint32_t imm, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3) {
    uint64_t x[8] = {a0, a1, a2, a3, 0, 0, 0, 0};
    nxrt_svc(x, imm, 0);
    return x[0];
}
static uint32_t s_cur_handle(void *ctx) { (void)ctx; NxrtThread *t = nxrt_thread_current(); return t ? nxrt_thread_handle(t) : 0; }
static uint64_t s_cur_tls(void *ctx) { (void)ctx; NxrtThread *t = nxrt_thread_current(); return t ? nxrt_thread_tls(t) : 0; }
static int s_arb_lock(void *ctx, uint64_t addr, uint32_t owner, uint32_t self) { (void)ctx; return (int)svc(0x1A, owner, addr, self, 0); }
static int s_arb_unlock(void *ctx, uint64_t addr) { (void)ctx; return (int)svc(0x1B, addr, 0, 0, 0); }
static int s_wait_key(void *ctx, uint64_t addr, uint64_t key, uint32_t self, int64_t timeout_ns) {
    (void)ctx;
    return (int)svc(0x1C, addr, key, self, (uint64_t)timeout_ns);
}
static int s_signal_key(void *ctx, uint64_t key, int32_t count) { (void)ctx; return (int)svc(0x1D, key, (uint64_t)(int64_t)count, 0, 0); }
static int s_wait_addr(void *ctx, uint64_t addr, uint32_t type, int32_t value, int64_t timeout_ns) {
    (void)ctx;
    return (int)svc(0x34, addr, type, (uint64_t)(int64_t)value, (uint64_t)timeout_ns);
}
static int s_signal_addr(void *ctx, uint64_t addr, uint32_t type, int32_t value, int32_t count) {
    (void)ctx;
    return (int)svc(0x35, addr, type, (uint64_t)(int64_t)value, (uint64_t)(int64_t)count);
}
static int s_wait_sync(void *ctx, const uint32_t *handles, int32_t n, int64_t timeout_ns, int32_t *index) {
    (void)ctx;
    uint64_t x[8] = {0, (uint64_t)(uintptr_t)handles, (uint64_t)(int64_t)n, (uint64_t)timeout_ns, 0, 0, 0, 0};
    nxrt_svc(x, 0x18, 0);   // (handles: a guest address; core/rt's guest addresses are host addresses)
    if (index) *index = (int32_t)x[1];
    return (int)x[0];
}
static void s_sleep(void *ctx, int64_t ns) { (void)ctx; svc(0x0B, (uint64_t)ns, 0, 0, 0); }
static uint64_t s_ticks(void *ctx) { (void)ctx; return nxrt_ticks(); }

void nxrt_bridge_sync(struct SyshostSync *out) {
    if (!out) return;
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->cur_thread_handle = s_cur_handle, out->cur_tls = s_cur_tls;
    out->arb_lock = s_arb_lock, out->arb_unlock = s_arb_unlock, out->wait_key = s_wait_key, out->signal_key = s_signal_key;
    out->wait_addr = s_wait_addr, out->signal_addr = s_signal_addr, out->wait_sync = s_wait_sync;
    out->sleep = s_sleep, out->ticks = s_ticks;
}
