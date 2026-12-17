// tests/unit/t_csrng.c: csrng, GenerateRandomBytes (CONTRACTS 4.8). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"

static uint32_t gen(SyshostInstance *inst, uint32_t svc, uint64_t addr, uint64_t size, int use_c) {
    SyshostReq q;
    SyshostResp r;
    memset(&q, 0, sizeof q);
    memset(&r, 0, sizeof r);
    q.size = sizeof q, q.type = 4, q.cmd = 0;
    if (use_c) q.c[0].addr = addr, q.c[0].size = size, q.nc = 1;
    else q.b[0].addr = addr, q.b[0].size = size, q.nb = 1;
    r.size = sizeof r;
    CHECK_EQ(syshost_object_request(inst, svc, &q, &r), SYSHOST_OK);
    return r.result;
}
static int all_equal(const uint8_t *p, size_t n, uint8_t v) {
    for (size_t i = 0; i < n; i++) if (p[i] != v) return 0;
    return 1;
}

static void t_fills_the_buffer(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 20);
    SyshostInstance *inst = fake_instance(&f, NULL);
    uint32_t svc = syshost_service_open(inst, "csrng");
    CHECKF(svc != 0, "csrng is not in sys-host");
    uint64_t a = f.arena_base + 0x10000, n = 4099;   // (odd size: no multiple-of-4 assumption)
    uint8_t *p = (uint8_t *)inst->host.g2h(inst->host.ctx, a, n + 8, 1);
    memset(p, 0xAA, n + 8);
    CHECK_EQ(gen(inst, svc, a, n, 0), 0);
    CHECK(!all_equal(p, n, 0xAA));
    CHECK(!all_equal(p, n, 0));
    CHECK(all_equal(p + n, 8, 0xAA));     // nothing past the buffer
    size_t same = 0;                       // a second call differs
    uint8_t q[4099];
    memcpy(q, p, n);
    CHECK_EQ(gen(inst, svc, a, n, 1), 0);  // (the C buffer form)
    for (size_t i = 0; i < n; i++) same += q[i] == p[i];
    CHECK(same < n / 8);                   // (chance of a 1/256 match per byte is far below this)
    syshost_object_release(inst, svc);
    syshost_destroy(inst);
    fake_host_free(&f);
}
static void t_other_cmd_and_empty(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 20);
    SyshostInstance *inst = fake_instance(&f, NULL);
    uint32_t svc = syshost_service_open(inst, "csrng");
    CHECK(svc != 0);
    uint8_t *p = (uint8_t *)inst->host.g2h(inst->host.ctx, f.arena_base + 0x10000, 64, 1);
    memset(p, 0x55, 64);
    SyshostReq q;
    SyshostResp r;
    memset(&q, 0, sizeof q);
    memset(&r, 0, sizeof r);
    q.size = sizeof q, q.type = 4, q.cmd = 9, r.size = sizeof r;
    CHECK_EQ(syshost_object_request(inst, svc, &q, &r), SYSHOST_OK);
    CHECK_EQ(r.result, 0);
    CHECK_EQ(gen(inst, svc, f.arena_base + 0x10000, 0, 0), 0);   // size 0: nothing to fill
    CHECK(all_equal(p, 64, 0x55));
    syshost_destroy(inst);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_fills_the_buffer, "CONTRACTS 4.8"),
    TH_CASE(t_other_cmd_and_empty, "CONTRACTS 4.8"),
};
TH_MAIN(cases)
