// tests/unit/t_create.c: config-then-create, ABI range, sizes, settings prefix (CONTRACTS 1.2, 2, 6). SPDX-License-Identifier: MIT
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#include "../../src/front/nxglue_debug.h"

static SyshostConfig cfg_for(FakeHost *f) {
    SyshostConfig c;
    memset(&c, 0, sizeof c);
    c.size = sizeof c, c.abi = NXGLUE_ABI, c.host = &f->host, c.guest_abi = f->guest_abi;
    return c;
}
static void t_create_destroy(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostConfig c = cfg_for(&f);
    SyshostInstance *inst = (SyshostInstance *)1;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_OK);
    CHECK(inst != NULL);
    CHECK(fake_host_log_has(&f, syshost_version_string()));   // (the create-time version line, CONTRACTS 1.1)
    CHECK_EQ(syshost_reset(inst), SYSHOST_OK);
    syshost_destroy(inst);
    syshost_destroy(NULL);
    fake_host_free(&f);
}
static void t_two_instances(void) {
    FakeHost f, g;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    fake_host_init(&g, SYSHOST_GUEST_ILP32, 0);
    SyshostInstance *a = fake_instance(&f, NULL), *b = fake_instance(&g, NULL);
    CHECK(a != b);
    CHECK(fake_host_log_has(&g, "ILP32") && !fake_host_log_has(&f, "ILP32"));
    syshost_destroy(a), syshost_destroy(b);
    fake_host_free(&f), fake_host_free(&g);
}
static void t_invalid_args(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostConfig c = cfg_for(&f);
    SyshostInstance *inst = (SyshostInstance *)1;
    CHECK_EQ(syshost_create(NULL, &inst), SYSHOST_E_INVALID);
    CHECK(inst == NULL);
    CHECK_EQ(syshost_create(&c, NULL), SYSHOST_E_INVALID);
    c.size = 8;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_INVALID);
    c = cfg_for(&f), c.host = NULL;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_INVALID);
    c = cfg_for(&f), c.guest_abi = 7;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_INVALID);
    c = cfg_for(&f), c.flags = 1;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_INVALID);
    c = cfg_for(&f), c.settings_prefix = "A_PREFIX_LONGER_THAN_THIRTY_ONE_CHARS";
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_INVALID);
    SyshostHost h = f.host;
    h.fatal = NULL;
    c = cfg_for(&f), c.host = &h;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_INVALID);
    h = f.host, h.size = 16;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_INVALID);
    CHECK(inst == NULL);
    fake_host_free(&f);
}
static void t_abi_range(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostConfig c = cfg_for(&f);
    SyshostInstance *inst = NULL;
    c.abi = 0;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_ABI);
    c.abi = 12;   // a former SYSHOST_ABI number: one library version, NXGLUE_ABI (S2L F2)
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_ABI);
    c.abi = NXGLUE_ABI + 1;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_ABI);
    SyshostHost h = f.host;
    h.abi = NXGLUE_ABI + 1;
    c = cfg_for(&f), c.host = &h;
    CHECK_EQ(syshost_create(&c, &inst), SYSHOST_E_ABI);
    CHECK(inst == NULL);
    fake_host_free(&f);
}
static void t_larger_structs_accepted(void) {   // a port built against a newer header (CONTRACTS 1.2)
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    struct { SyshostConfig c; uint64_t future[4]; } big;
    memset(&big, 0, sizeof big);
    big.c = cfg_for(&f);
    big.c.size = sizeof big;
    struct { SyshostHost h; void *future[4]; } bh;
    memset(&bh, 0, sizeof bh);
    bh.h = f.host, bh.h.size = sizeof bh;
    big.c.host = &bh.h;
    SyshostInstance *inst = NULL;
    CHECK_EQ(syshost_create(&big.c, &inst), SYSHOST_OK);
    syshost_destroy(inst);
    fake_host_free(&f);
}
static void t_settings_prefix(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", "1");
    SyshostInstance *a = fake_instance(&f, "TPORT");
    CHECK(a->strict == 1);                        // the list item
    CHECK_STR(syshost__setting(a, "NXGLUE_DEBUG_TEST:strict"), "1");
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", "0");
    SyshostInstance *b = fake_instance(&f, "TPORT");
    CHECK(b->strict == 0);                        // -strict / strict=0
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", NULL);
    SyshostInstance *d = fake_instance(&f, "TPORT");
    CHECK(d->strict == 0);                        // absent: the default
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", "1");
    SyshostInstance *c = fake_instance(&f, NULL);
    CHECK(c->strict == 1);                        // the port prefix plays no part
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:strict", NULL);
    syshost_destroy(a), syshost_destroy(b), syshost_destroy(c), syshost_destroy(d);
    fake_host_free(&f);
}
static void t_unknown_service_is_zero(void) {   // M0: no service in the library; the port keeps its own (CONTRACTS 3.1)
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 0);
    SyshostInstance *inst = fake_instance(&f, NULL);
    CHECK_EQ(syshost_service_open(inst, "no-such-service"), 0);
    CHECK_EQ(syshost_service_open(NULL, "x"), 0);
    SyshostReq q;
    SyshostResp r;
    memset(&q, 0, sizeof q), memset(&r, 0, sizeof r);
    q.size = sizeof q, r.size = sizeof r;
    CHECK_EQ(syshost_object_request(inst, 1, &q, &r), SYSHOST_E_NOT_FOUND);
    q.size = 4;
    CHECK_EQ(syshost_object_request(inst, 1, &q, &r), SYSHOST_E_INVALID);
    syshost_object_release(inst, 1);
    CHECK_EQ(f.fatal_calls, 0);
    syshost_destroy(inst);
    fake_host_free(&f);
}
static const th_case cases[] = {
    TH_CASE(t_create_destroy, "CONTRACTS 2.1"),
    TH_CASE(t_two_instances, "CONTRACTS 2.1"),
    TH_CASE(t_invalid_args, "CONTRACTS 1.2"),
    TH_CASE(t_abi_range, "CONTRACTS 1.1"),
    TH_CASE(t_larger_structs_accepted, "CONTRACTS 1.2"),
    TH_CASE(t_settings_prefix, "CONTRACTS 6"),
    TH_CASE(t_unknown_service_is_zero, "CONTRACTS 3.1"),
};
TH_MAIN(cases)
