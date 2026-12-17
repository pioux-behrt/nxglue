// reves: Link's Awakening 1.0.0's game-unique fixes and options (hand-written addresses of main ae16f71e002af8cb):
//  - Text speed: runtime/values.tsv's text_speed row, read by the two patches (tools/game_patches.tsv). Same behaviour
//    as LAS Recomp's Text speed (Peiikai, MIT: PR #695 for issue #681), re-implemented on this port's patch table.
//    A message pane plays a layout animation whose frame says how much text shows; each window opening stores the
//    pane's step (2.0f at pane+0x284) and the update advances by it until the page end. Fast stores 3x the step;
//    Instant takes the "already at the end" branch at once. Every page still waits for the button.
//  - LAS issue #19 (from LAS Recomp, Peiikai, MIT, re-implemented): two forwarders of a recycled frame-job object
//    call through [this+0x10] unchecked; a job whose delegate is still NULL waits up to 1 s (live job) or is skipped.
//    The kick-off sites wait for the last run's finish before rebuilding the job (REVES_FRAMEJOB_NO_WAIT=1: off).
// SPDX-License-Identifier: MIT
#include <stdio.h>

#include "hle.h"
#include "hooks.h"
#include "reves.h"

// ---- LAS issue #19: NULL delegate forwarders and the frame-job kick-off
#define JOB_VTABLE_LIVE 0x7001c51308ull  // the derived frame-job vtable

static uint64_t rd64(uint64_t a) { return __atomic_load_n((uint64_t *)(uintptr_t)a, __ATOMIC_ACQUIRE); }
static uint32_t rd32(uint64_t a) { return __atomic_load_n((uint32_t *)(uintptr_t)a, __ATOMIC_ACQUIRE); }

// 1: skip the forward (x0 = 0, as slot +0x38 returns without a delegate); 0: forward like the original
int rt_delegate_null(Cpu *c, int slot) {
    uint64_t obj = c->x[0];
    if (obj && rd64(obj + 0x10)) return 0;  // the usual case
    if (!obj) return 1;
    uint64_t vt = rd64(obj), owner = rd64(obj + 0x28);
    bool in_owner = owner && owner + 0xc8 == obj;
    uint64_t t0 = plat_now_ns(), waited = 0;
    bool forwarded = false;
    if (vt == JOB_VTABLE_LIVE && in_owner) {
        while ((waited = plat_now_ns() - t0) < 1000000000ull) {
            if (rd64(obj + 0x10) && !rd32(owner + 0x1f8)) { forwarded = true; break; }
            if (rd64(obj) != JOB_VTABLE_LIVE) break;  // (torn down meanwhile: it ran)
            plat_sleep_until_ns(plat_now_ns() + 50000);
        }
    }
    static int logged;
    if (logged++ < 16)
        LOG("[delegate] %#llx slot +0x%x: no delegate (vtable %#llx, lr %#llx, owner %#llx done %d lock %#x) - %s after "
            "%llu us (LAS issue #19)\n", (unsigned long long)obj, slot, (unsigned long long)vt,
            (unsigned long long)c->x[30], (unsigned long long)owner,
            in_owner ? *(uint8_t *)(uintptr_t)(owner + 0x1d8) : -1, in_owner ? rd32(owner + 0x1f8) : 0,
            forwarded ? "forwarded" : "skipped", (unsigned long long)(waited / 1000));
    if (forwarded) return 0;
    c->x[0] = 0;
    return 1;
}

// Kick-off of owner X's frame job J = X+0xc8 (before it takes X's lock): wait for the last run's finish.
void rt_frame_job_kickoff(uint64_t owner) {
    static int off = -1;
    if (off < 0) {
        const char *e = ct_env("FRAMEJOB_NO_WAIT");
        off = e && *e && *e != '0';
    }
    uint64_t job = owner + 0xc8;
    if (off || !owner || !(__atomic_load_n((uint8_t *)(uintptr_t)(owner + 0x1d8), __ATOMIC_ACQUIRE) & 1) ||
        rd64(job) != JOB_VTABLE_LIVE || rd64(job + 0x28) != owner)
        return;  // (the usual case: no run of J is still finishing)
    uint64_t t0 = plat_now_ns(), waited = 0;
    bool finished;
    // the finish is two stores (base vtable, then [J+0x10] = 0): wait for both
    while (!(finished = rd64(job) != JOB_VTABLE_LIVE && !rd64(job + 0x10)) &&
           (waited = plat_now_ns() - t0) < 1000000000ull)
        plat_sleep_until_ns(plat_now_ns() + 20000);
    static int logged;
    if (logged++ < 16)
        LOG("[delegate] frame job %#llx: rebuild waited %llu us for its last run's finish%s (LAS issue #19)\n",
            (unsigned long long)job, (unsigned long long)(waited / 1000), finished ? "" : " - gave up");
}
