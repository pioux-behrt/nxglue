// tests/unit/t_prepo.c: prepo, play reports accepted and dropped (CONTRACTS 4.13). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"

static uint32_t call(SyshostInstance *inst, uint32_t svc, uint32_t cmd, SyshostResp *r) {
    SyshostReq q;
    memset(&q, 0, sizeof q);
    memset(r, 0xCC, sizeof *r);
    q.size = sizeof q, q.type = 4, q.cmd = cmd;
    r->size = sizeof *r, r->data_size = 0;
    CHECK_EQ(syshost_object_request(inst, svc, &q, r), SYSHOST_OK);
    return r->result;
}

static void t_reports_dropped(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 20);
    SyshostInstance *inst = fake_instance(&f, NULL);
    static const char *names[] = { "prepo:u", "prepo:a", "prepo:a2" };
    for (int i = 0; i < 3; i++) {
        uint32_t svc = syshost_service_open(inst, names[i]);
        CHECKF(svc != 0, "%s is not in sys-host", names[i]);
        SyshostResp r;
        static const uint32_t saves[] = { 10100, 10101, 10102, 10103, 10104, 10105, 10200, 20100, 20101 };
        for (size_t k = 0; k < sizeof saves / sizeof saves[0]; k++) {
            CHECK_EQ(call(inst, svc, saves[k], &r), 0);
            CHECK_EQ(r.data_size, 0);
        }
        syshost_object_release(inst, svc);
    }
    syshost_destroy(inst);
    fake_host_free(&f);
}
static void t_queries_idle(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 20);
    SyshostInstance *inst = fake_instance(&f, NULL);
    uint32_t svc = syshost_service_open(inst, "prepo:u");
    CHECK(svc != 0);
    SyshostResp r;
    CHECK_EQ(call(inst, svc, 10300, &r), 0);
    CHECK_EQ(r.data_size, 4);
    CHECK_EQ(r.data[0] | r.data[1] | r.data[2] | r.data[3], 0);
    CHECK_EQ(call(inst, svc, 10400, &r), 0);
    CHECK_EQ(r.data_size, 8);
    for (int i = 0; i < 8; i++) CHECK_EQ(r.data[i], 0);
    CHECK_EQ(call(inst, svc, 40100, &r), 0);
    CHECK_EQ(r.data_size, 1);
    CHECK_EQ(r.data[0], 0);
    syshost_object_release(inst, svc);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_reports_dropped, "CONTRACTS 4.13"),
    TH_CASE(t_queries_idle, "CONTRACTS 4.13"),
};
TH_MAIN(cases)
