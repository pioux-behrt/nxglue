// tests/unit/tu.h: a T0 test fixture: one instance on a virtual clock with the fake back end, its log captured,
// and a check that no callback ever runs with a library lock held (CONTRACTS 3 #10).
// SPDX-License-Identifier: MIT
#pragma once
#include "../th.h"
#include "inputhost_test.h"
#include "switch_layout.h"
#include <pthread.h>

int inputhost__locks_held(void);

typedef struct TU {
    InputhostInstance *ih;
    InputhostFake *fk;
    InputhostHost host;
    uint64_t now;
    char log[32768];
    size_t logn;
    uint32_t notified;
    int dirty, locked_cb;
    int rumbles, last_lo, last_hi, last_ms, last_pad;
} TU;
static TU tu;

static void tu_log(void *ctx, int level, const char *msg) {
    (void)ctx, (void)level;
    if (inputhost__locks_held()) tu.locked_cb++;
    size_t n = strlen(msg);
    if (tu.logn + n < sizeof tu.log) memcpy(tu.log + tu.logn, msg, n + 1), tu.logn += n;
}
static uint64_t tu_now(void *ctx) { (void)ctx; return tu.now; }
static void tu_notify(void *ctx, uint32_t m) { (void)ctx; if (inputhost__locks_held()) tu.locked_cb++; tu.notified |= m; }
static void tu_dirty(void *ctx) { (void)ctx; if (inputhost__locks_held()) tu.locked_cb++; tu.dirty++; }
static void tu_on_rumble(void *ctx, uint32_t pad, uint16_t lo, uint16_t hi, uint32_t ms) {
    (void)ctx;
    tu.rumbles++, tu.last_lo = lo, tu.last_hi = hi, tu.last_ms = (int)ms, tu.last_pad = (int)pad;
}

// layout NULL: the position layout; sw = 1: the Switch layout
static InputhostInstance *tu_open_cfg(int sw, uint32_t flags, uint32_t players, const char *prefix) {
    memset(&tu, 0, sizeof tu);
    tu.now = 1000000000ull;
    tu.host = (InputhostHost){sizeof tu.host, NXGLUE_ABI, NULL, tu_log, tu_now, tu_notify, NULL, tu_dirty};
    InputhostConfig c = {sizeof c, NXGLUE_ABI, &tu.host, sw ? &inputhost_switch_layout : NULL, players, prefix, 0, flags,
                         INPUTHOST_BTN_RTRIGGER, INPUTHOST_BTN_RSTICK};
    CHECK_EQ(inputhost_create(&c, &tu.ih), INPUTHOST_OK);
    InputhostFakeHooks hk = {NULL, tu_on_rumble, NULL};
    tu.fk = inputhost_fake_create(tu.ih, &hk);
    CHECK(tu.fk);
    return tu.ih;
}
static InputhostInstance *tu_open(int sw) { return tu_open_cfg(sw, 0, 1, "P_"); }
static void tu_close(void) {
    inputhost_fake_destroy(tu.fk);
    inputhost_destroy(tu.ih);
    CHECKF(tu.locked_cb == 0, "%d callback(s) ran with a library lock held", tu.locked_cb);
}
static uint32_t tu_pad(uint32_t id, uint32_t family, const char *serial) {
    InputhostFakePad p = {sizeof p, family, INPUTHOST_CAP_RUMBLE, 0, (uint16_t)(0x1000 + family), 0x0001, "Fake pad", serial, NULL};
    uint32_t dev = inputhost_fake_pad_add(tu.fk, id, &p);
    CHECK(dev);
    return dev;
}
static InputhostPlayerState tu_st(void) {
    InputhostPlayerState s = {sizeof s};
    CHECK_EQ(inputhost_player_state(tu.ih, 0, &s), INPUTHOST_OK);
    return s;
}
static void tu_frame(int n) {
    static uint64_t f;
    for (int i = 0; i < n; i++) { tu.now += 16666667ull; inputhost_frame(tu.ih, ++f); }
}
static int tu_logged(const char *needle) { return strstr(tu.log, needle) != NULL; }
static void tu_rumble(float lo, float hi) {
    InputhostRumble r = {sizeof r, lo, hi, 160, 320};
    CHECK_EQ(inputhost_rumble(tu.ih, 0, 0, &r), INPUTHOST_OK);
}
