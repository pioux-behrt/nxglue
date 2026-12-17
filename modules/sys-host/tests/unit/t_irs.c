// tests/unit/t_irs.c: the IR camera seam (include/syshost_irs.h, CONTRACTS 4.10). A fake provider only; no game data.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#include "syshost_irs.h"
#include "../../src/front/nxglue_debug.h"

#define RC(d) (205u | ((uint32_t)(d) << 9))

// ---- a fake provider: records the mode calls, answers states made of a counter pattern
typedef struct Prov {
    int modes, states;
    uint32_t last_kind, status;
    int last_npad;
    uint8_t cfg[64];
    uint32_t cfg_size;
    uint32_t state_bytes;          // 0 = has no state
} Prov;
static uint32_t p_status(void *ctx, int npad) { (void)npad; return ((Prov *)ctx)->status; }
static void p_mode(void *ctx, int npad, uint32_t kind, const void *cfg, uint32_t n) {
    Prov *p = (Prov *)ctx;
    p->modes++, p->last_kind = kind, p->last_npad = npad, p->cfg_size = n;
    if (n) memcpy(p->cfg, cfg, n < sizeof p->cfg ? n : sizeof p->cfg);
    // a provider may call back into the library from its callbacks (no sys-host lock is held)
    (void)syshost_irs_mode(NULL, npad);
}
static uint32_t p_state(void *ctx, int npad, uint32_t kind, void *out, uint32_t cap, uint64_t sn) {
    Prov *p = (Prov *)ctx;
    p->states++;
    if (!p->state_bytes || p->state_bytes > cap) return 0;
    uint8_t *o = (uint8_t *)out;
    for (uint32_t i = 0; i < p->state_bytes; i++) o[i] = (uint8_t)(sn * 16 + kind + (uint32_t)npad + i);
    return p->state_bytes;
}
static SyshostIrProvider prov(Prov *p) {
    SyshostIrProvider h = { sizeof h, p, p_status, p_mode, p_state };
    return h;
}

typedef struct R { SyshostReq q; SyshostResp r; uint8_t data[64]; } R;
static uint32_t ipc(SyshostInstance *inst, uint32_t obj, uint32_t cmd, const void *data, uint32_t n, R *x) {
    memset(x, 0, sizeof *x);
    x->q.size = sizeof x->q, x->r.size = sizeof x->r, x->q.cmd = cmd;
    if (n) memcpy(x->data, data, n);
    x->q.data = x->data, x->q.data_size = n;
    CHECK_EQ(syshost_object_request(inst, obj, &x->q, &x->r), SYSHOST_OK);
    return x->r.result;
}
// handle u32 at 0, aruid u64 at 8, config from 16
static uint32_t ipc_run(SyshostInstance *inst, uint32_t obj, uint32_t cmd, uint32_t handle, const uint8_t *cfg, uint32_t n, R *x) {
    uint8_t d[64] = { 0 };
    memcpy(d, &handle, 4);
    uint64_t aruid = 0x1234;
    memcpy(d + 8, &aruid, 8);
    if (n) memcpy(d + 16, cfg, n);
    return ipc(inst, obj, cmd, d, 16 + n, x);
}
static SyshostInstance *mk(FakeHost *f, int enable) {
    fake_host_init(f, SYSHOST_GUEST_LP64, 1 << 20);
    SyshostInstance *inst = fake_instance(f, "TST");
    if (enable >= 0) {
        SyshostIrsConfig c = { sizeof c, (uint32_t)enable };
        CHECK_EQ(syshost_irs_setup(inst, &c), SYSHOST_OK);
    }
    return inst;
}

static void t_default_no_camera(void) {
    FakeHost f;
    SyshostInstance *inst = mk(&f, -1);
    CHECK_EQ(syshost_service_open(inst, "irs"), 0);            // no setup: the object is off (the port keeps its answers)
    for (int n = 0; n < SYSHOST_IRS_NPADS; n++) {
        CHECK_EQ(syshost_irs_status(inst, n), SYSHOST_IRS_UNSUPPORTED);   // no provider: no IR camera
        CHECK_EQ(syshost_irs_mode(inst, n), SYSHOST_IRS_NONE);
    }
    CHECK_EQ(syshost_irs_status(inst, SYSHOST_IRS_NPADS), SYSHOST_IRS_UNSUPPORTED);
    uint8_t b[16];
    uint32_t w = 7;
    uint64_t sn = 7;
    CHECK_EQ(syshost_irs_poll(inst, 0, b, sizeof b, &w, &sn), SYSHOST_OK);
    CHECK_EQ(w, 0); CHECK_EQ(sn, 0);   // no provider: no data
    CHECK_EQ(syshost_irs_notify_mode(inst, 0, SYSHOST_IRS_HAND, NULL, 0), SYSHOST_OK);   // (the port hook, no provider)
    CHECK_EQ(syshost_irs_mode(inst, 0), SYSHOST_IRS_HAND);
    CHECK_EQ(syshost_irs_poll(inst, 0, b, sizeof b, &w, &sn), SYSHOST_OK);
    CHECK_EQ(w, 0);
    uint32_t cnt = 9;
    CHECK_EQ(syshost_irs_states(inst, 0, b, sizeof b, 1, 0, NULL, &cnt), SYSHOST_OK);
    CHECK_EQ(cnt, 0);
    // argument checks
    CHECK_EQ(syshost_irs_notify_mode(inst, 9, SYSHOST_IRS_HAND, NULL, 0), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_irs_notify_mode(inst, 0, SYSHOST_IRS_KINDS, NULL, 0), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_irs_notify_mode(inst, 0, SYSHOST_IRS_HAND, NULL, 4), SYSHOST_E_INVALID);
    CHECK_EQ(syshost_irs_set_provider(inst, -2, NULL), SYSHOST_E_INVALID);
    SyshostIrProvider small = { 4, NULL, NULL, NULL, NULL };
    CHECK_EQ(syshost_irs_set_provider(inst, 0, &small), SYSHOST_E_INVALID);
    SyshostIrsConfig bad = { sizeof bad, 2 };
    CHECK_EQ(syshost_irs_setup(inst, &bad), SYSHOST_E_INVALID);
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_env_wins(void) {
    FakeHost f;
    SyshostInstance *inst = mk(&f, 0);
    CHECK_EQ(syshost_service_open(inst, "irs"), 0);            // profile value 0: off
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:irs", "1");
    CHECK(syshost_service_open(inst, "irs") != 0);             // the environment wins
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:irs", "0");
    SyshostIrsConfig c = { sizeof c, 1 };
    CHECK_EQ(syshost_irs_setup(inst, &c), SYSHOST_OK);
    CHECK_EQ(syshost_service_open(inst, "irs"), 0);            // ... both ways
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:irs", NULL);
    CHECK(syshost_service_open(inst, "irs") != 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_ipc_no_provider(void) {
    FakeHost f;
    SyshostInstance *inst = mk(&f, 1);
    uint32_t o = syshost_service_open(inst, "irs");
    CHECK(o != 0);
    R x;
    uint64_t aruid = 1;
    CHECK_EQ(ipc(inst, o, 302, &aruid, 8, &x), 0);             // ActivateIrsensor
    uint32_t id = 0;                                           // GetNpadIrCameraHandle: No1 -> player 0
    CHECK_EQ(ipc(inst, o, 311, &id, 4, &x), 0);
    CHECK_EQ(x.r.data_size, 4);
    uint32_t h;
    memcpy(&h, x.r.data, 4);
    CHECK_EQ(h, 0);
    id = 0x20;                                                 // handheld -> player 8
    CHECK_EQ(ipc(inst, o, 311, &id, 4, &x), 0);
    memcpy(&h, x.r.data, 4);
    CHECK_EQ(h, 8);
    id = 0x10;
    CHECK_EQ(ipc(inst, o, 311, &id, 4, &x), RC(709));          // out of range
    CHECK_EQ(ipc(inst, o, 304, &aruid, 8, &x), 0);             // shared memory: one copy handle, the same each time
    CHECK_EQ(x.r.ncopy, 1);
    uint32_t sh = x.r.copy_handles[0];
    CHECK(sh != 0);
    CHECK_EQ(ipc(inst, o, 304, &aruid, 8, &x), 0);
    CHECK_EQ(x.r.copy_handles[0], sh);
    uint8_t cfg[0x20] = { 1, 2, 3 };
    CHECK_EQ(ipc_run(inst, o, 306, 0, cfg, sizeof cfg, &x), 0);   // RunMomentProcessor
    CHECK_EQ(syshost_irs_mode(inst, 0), SYSHOST_IRS_MOMENT);
    CHECK_EQ(ipc_run(inst, o, 306, 0x100, cfg, sizeof cfg, &x), RC(204));   // device type 1: not a camera handle
    CHECK_EQ(ipc_run(inst, o, 305, 0, NULL, 0, &x), 0);        // StopImageProcessor
    CHECK_EQ(syshost_irs_mode(inst, 0), SYSHOST_IRS_NONE);
    CHECK_EQ(ipc(inst, o, 314, cfg, 16, &x), 0);               // CheckFirmwareVersion
    CHECK_EQ(ipc(inst, o, 9999, NULL, 0, &x), 0);              // unknown: success, one warning
    CHECK(fake_host_log_has(&f, "[irs] cmd 9999: unknown"));
    CHECK_EQ(f.fatal_calls, 0);
    syshost_object_release(inst, o);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_provider_mode_and_ring(void) {
    FakeHost f;
    SyshostInstance *inst = mk(&f, -1);                        // the port-hook seam works with the object off
    Prov p = { 0 };
    p.status = SYSHOST_IRS_AVAILABLE, p.state_bytes = 32;
    SyshostIrProvider hp = prov(&p);
    CHECK_EQ(syshost_irs_set_provider(inst, 1, &hp), SYSHOST_OK);
    CHECK_EQ(syshost_irs_status(inst, 1), SYSHOST_IRS_AVAILABLE);
    CHECK_EQ(syshost_irs_status(inst, 0), SYSHOST_IRS_UNSUPPORTED);   // other npads keep the default
    uint8_t cfg[4] = { 1, 0, 0, 0 };
    CHECK_EQ(syshost_irs_notify_mode(inst, 1, SYSHOST_IRS_HAND, cfg, 4), SYSHOST_OK);
    CHECK_EQ(p.modes, 1); CHECK_EQ(p.last_kind, SYSHOST_IRS_HAND); CHECK_EQ(p.last_npad, 1); CHECK_EQ(p.cfg_size, 4);
    CHECK_EQ(p.cfg[0], 1);
    CHECK_EQ(syshost_irs_notify_mode(inst, 1, SYSHOST_IRS_HAND, cfg, 4), SYSHOST_OK);
    CHECK_EQ(p.modes, 1);                                      // the same mode and config: no second call
    uint8_t b[64];
    uint32_t w;
    uint64_t sn;
    for (uint64_t k = 1; k <= 7; k++) {                        // sampling numbers 1, 2, ...
        CHECK_EQ(syshost_irs_poll(inst, 1, b, sizeof b, &w, &sn), SYSHOST_OK);
        CHECK_EQ(w, 32); CHECK_EQ(sn, k);
        CHECK_EQ(b[0], (uint8_t)(k * 16 + SYSHOST_IRS_HAND + 1));
    }
    uint8_t ring[8][40];
    uint64_t sns[8];
    uint32_t cnt;
    CHECK_EQ(syshost_irs_states(inst, 1, ring, sizeof ring[0], 8, 0, sns, &cnt), SYSHOST_OK);
    CHECK_EQ(cnt, SYSHOST_IRS_RING);                           // the ring keeps 5, newest first
    CHECK_EQ(sns[0], 7); CHECK_EQ(sns[4], 3);
    CHECK_EQ(ring[0][0], (uint8_t)(7 * 16 + SYSHOST_IRS_HAND + 1));
    CHECK_EQ(ring[0][39], 0);                                  // (past the state: zero)
    CHECK_EQ(syshost_irs_states(inst, 1, ring, sizeof ring[0], 8, 5, sns, &cnt), SYSHOST_OK);
    CHECK_EQ(cnt, 2);                                          // newer than 5: 7 and 6
    CHECK_EQ(syshost_irs_states(inst, 1, ring, 8, 1, 0, sns, &cnt), SYSHOST_OK);
    CHECK_EQ(cnt, 1);                                          // cut to the stride
    p.state_bytes = 0;
    CHECK_EQ(syshost_irs_poll(inst, 1, b, sizeof b, &w, &sn), SYSHOST_OK);
    CHECK_EQ(w, 0);                                            // the provider had none: nothing kept
    p.state_bytes = 32;
    CHECK_EQ(syshost_irs_notify_mode(inst, 1, SYSHOST_IRS_NONE, NULL, 0), SYSHOST_OK);   // stop
    CHECK_EQ(p.modes, 2); CHECK_EQ(p.last_kind, SYSHOST_IRS_NONE);
    CHECK_EQ(syshost_irs_states(inst, 1, ring, sizeof ring[0], 8, 0, sns, &cnt), SYSHOST_OK);
    CHECK_EQ(cnt, 0);                                          // a new kind clears the ring
    int before = p.states;
    CHECK_EQ(syshost_irs_poll(inst, 1, b, sizeof b, &w, &sn), SYSHOST_OK);
    CHECK_EQ(w, 0); CHECK_EQ(p.states, before);   // stopped: the provider is not asked
    CHECK_EQ(syshost_irs_set_provider(inst, 1, NULL), SYSHOST_OK);
    CHECK_EQ(syshost_irs_status(inst, 1), SYSHOST_IRS_UNSUPPORTED);   // back to no camera
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_ipc_seam_provider(void) {
    FakeHost f;
    SyshostInstance *inst = mk(&f, 1);
    Prov p = { 0 };
    p.state_bytes = 24;
    SyshostIrProvider hp = prov(&p);
    CHECK_EQ(syshost_irs_set_provider(inst, -1, &hp), SYSHOST_OK);
    uint32_t o = syshost_service_open(inst, "irs");
    CHECK(o != 0);
    R x;
    uint8_t tera[8] = { 0x11, 0x22, 0x33, 0x44, 5, 0, 0, 0 };
    CHECK_EQ(ipc_run(inst, o, 310, 8, tera, sizeof tera, &x), 0);   // RunTeraPluginProcessor on the handheld npad
    CHECK_EQ(p.modes, 1); CHECK_EQ(p.last_kind, SYSHOST_IRS_PLUGIN); CHECK_EQ(p.last_npad, 8);
    CHECK_EQ(p.cfg_size, 8); CHECK_EQ(p.cfg[0], 0x11); CHECK_EQ(p.cfg[4], 5);
    uint8_t img[0x18] = { 0 };
    CHECK_EQ(ipc_run(inst, o, 308, 2, img, sizeof img, &x), 0);     // RunImageTransferProcessor, npad 2
    CHECK_EQ(syshost_irs_mode(inst, 2), SYSHOST_IRS_IMAGE);
    uint64_t ga;
    uint8_t *buf = (uint8_t *)fake_guest_alloc(&f, 64, &ga);
    CHECK(buf != NULL);
    uint8_t d[16] = { 2 };                                     // GetImageTransferProcessorState(handle 2) -> B buffer
    memset(&x, 0, sizeof x);
    x.q.size = sizeof x.q, x.r.size = sizeof x.r, x.q.cmd = 309;
    memcpy(x.data, d, sizeof d);
    x.q.data = x.data, x.q.data_size = sizeof d;
    x.q.b[0].addr = ga, x.q.b[0].size = 64, x.q.nb = 1;
    CHECK_EQ(syshost_object_request(inst, o, &x.q, &x.r), SYSHOST_OK);
    CHECK_EQ(x.r.result, 0);
    CHECK_EQ(x.r.data_size, 16);
    uint64_t sn;
    memcpy(&sn, x.r.data, 8);
    CHECK_EQ(sn, 1);
    CHECK_EQ(buf[0], (uint8_t)(16 + SYSHOST_IRS_IMAGE + 2));
    x.q.nb = 0;
    CHECK_EQ(syshost_object_request(inst, o, &x.q, &x.r), SYSHOST_OK);
    CHECK_EQ(x.r.result, RC(207));                             // no buffer
    // reset: every npad stops and the provider hears it
    int m = p.modes;
    CHECK_EQ(syshost_reset(inst), SYSHOST_OK);
    CHECK_EQ(syshost_irs_mode(inst, 8), SYSHOST_IRS_NONE); CHECK_EQ(syshost_irs_mode(inst, 2), SYSHOST_IRS_NONE);
    CHECK_EQ(p.modes, m + 2);
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static void t_strict_unknown_is_fatal(void) {
    FakeHost f;
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", "1");
    SyshostInstance *inst = mk(&f, 1);
    uint32_t o = syshost_service_open(inst, "irs");
    CHECK(o != 0);
    jmp_buf j;
    f.fatal_jmp = &j;
    R x;
    if (!setjmp(j)) {
        ipc(inst, o, 9999, NULL, 0, &x);
        CHECK(0);
    }
    f.fatal_jmp = NULL;
    CHECK_EQ(f.fatal_calls, 1);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", NULL);
}

static const th_case cases[] = {
    TH_CASE(t_default_no_camera, "CONTRACTS 4.10"),
    TH_CASE(t_env_wins, "CONTRACTS 4.10, 6"),
    TH_CASE(t_ipc_no_provider, "CONTRACTS 4.10"),
    TH_CASE(t_provider_mode_and_ring, "CONTRACTS 4.10 (port-hook seam)"),
    TH_CASE(t_ipc_seam_provider, "CONTRACTS 4.10, 2.3"),
    TH_CASE(t_strict_unknown_is_fatal, "CONTRACTS 3.2"),
};
TH_MAIN(cases)
