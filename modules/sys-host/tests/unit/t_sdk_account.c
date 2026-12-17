// tests/unit/t_sdk_account.c: the nn::account query rows (src/sdk/account.c): results and the bytes written / left
// alone, as observed on the retail functions over the one-user service front. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#include "syshost_sdk.h"
#include "syshost_account.h"

static FakeHost F;
static void *g2h(void *ctx, uint64_t a, uint64_t n, int w) { FakeHost *f = ctx; (void)w;
    return (a >= f->arena_base && a + n <= f->arena_base + f->arena_size) ? (uint8_t *)f->arena + (a - f->arena_base) : NULL; }
static NxSdkEnv E;
static uint8_t *M(uint64_t off) { return (uint8_t *)F.arena + off; }
static uint64_t G(uint64_t off) { return F.arena_base + off; }
static NxSdkFn fn(const char *name, const char *sig) {
    uint32_t n;
    const NxSdkRow *r = syshost_sdk_table(&n);
    for (uint32_t i = 0; i < n; i++) if (!strcmp(r[i].mangled, name)) {
        CHECK(!strcmp(r[i].sig, sig)); CHECK(!strcmp(r[i].family, "account.query")); return r[i].fn; }
    CHECKF(0, "no row %s", name);
    return NULL;
}
static void setup(void) { fake_host_init(&F, SYSHOST_GUEST_LP64, 1u << 16); E = (NxSdkEnv){ sizeof E, &F, g2h, NULL, NULL }; memset(F.arena, 0xA5, 0x4000); }
static int all(const uint8_t *p, uint8_t v, size_t n) { for (size_t i = 0; i < n; i++) if (p[i] != v) return 0; return 1; }

typedef int32_t (*Fp)(const NxSdkEnv *, uint64_t);
typedef int32_t (*Fpp)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*Fppi)(const NxSdkEnv *, uint64_t, uint64_t, int32_t);

static void t_count_last(void) {
    setup();
    uint8_t uid[16];
    syshost_account_local_user(uid);
    Fp c = (Fp)fn("_ZN2nn7account12GetUserCountEPi", "p>i"), l = (Fp)fn("_ZN2nn7account17GetLastOpenedUserEPNS0_3UidE", "p>i");
    int32_t v = 0;
    EXPECT_EQ(c(&E, G(0x100)), 0); memcpy(&v, M(0x100), 4); EXPECT_EQ(v, 1); CHECK(all(M(0x104), 0xA5, 12));
    EXPECT_EQ(l(&E, G(0x200)), 0); CHECK(!memcmp(M(0x200), uid, 16)); CHECK(all(M(0x210), 0xA5, 16)); CHECK(all(M(0x1F0), 0xA5, 16));
    fake_host_free(&F);
}

static void t_lists(void) {
    uint8_t uid[16];
    syshost_account_local_user(uid);
    static const char *names[] = { "_ZN2nn7account12ListAllUsersEPiPNS0_3UidEi", "_ZN2nn7account18ListQualifiedUsersEPiPNS0_3UidEi" };
    for (int k = 0; k < 2; k++) {
        Fppi f = (Fppi)fn(names[k], "ppi>i");
        static const int32_t ns[] = { 8, 1, 3, 12, 0, -1 };
        for (size_t j = 0; j < sizeof ns / sizeof ns[0]; j++) {
            setup();
            int32_t n = ns[j], v = 0;
            EXPECT_EQ(f(&E, G(0x80), G(0x400), n), 0);
            memcpy(&v, M(0x80), 4); EXPECT_EQ(v, 1);   // (the user count, never cut to n)
            if (n >= 1) {
                CHECK(!memcmp(M(0x400), uid, 16));
                CHECK(all(M(0x410), 0, (size_t)(n - 1) * 16));   // every entry past the users: a zero uid
                CHECK(all(M(0x400 + (uint64_t)n * 16), 0xA5, 16));
            } else {
                CHECK(all(M(0x400), 0xA5, 32));   // n < 1: out untouched
            }
            fake_host_free(&F);
        }
    }
}

static void t_existence_nickname(void) {
    setup();
    uint8_t uid[16];
    syshost_account_local_user(uid);
    Fpp e = (Fpp)fn("_ZN2nn7account16GetUserExistenceEPbRKNS0_3UidE", "pp>i");
    Fpp nk = (Fpp)fn("_ZN2nn7account11GetNicknameEPNS0_8NicknameERKNS0_3UidE", "pp>i");
    memcpy(M(0x300), uid, 16);
    EXPECT_EQ(e(&E, G(0x100), G(0x300)), 0); EXPECT_EQ(M(0x100)[0], 1); CHECK(all(M(0x101), 0xA5, 7));
    M(0x30F)[0] ^= 1;
    EXPECT_EQ(e(&E, G(0x100), G(0x300)), 0); EXPECT_EQ(M(0x100)[0], 0);
    memset(M(0x300), 0, 16);
    EXPECT_EQ(e(&E, G(0x100), G(0x300)), 0); EXPECT_EQ(M(0x100)[0], 0);   // (the invalid uid)
    memcpy(M(0x300), uid, 16);
    EXPECT_EQ(nk(&E, G(0x500), G(0x300)), 0);
    CHECK(!strcmp((const char *)M(0x500), "Link")); CHECK(all(M(0x504), 0, 29)); CHECK(all(M(0x521), 0xA5, 15));
    memset(M(0x500), 0xA5, 64); memset(M(0x300), 0x33, 16);
    EXPECT_EQ(nk(&E, G(0x500), G(0x300)), 0);   // (any uid: the one profile, as the service front answers)
    CHECK(!strcmp((const char *)M(0x500), "Link"));
    fake_host_free(&F);
}

static const th_case cases[] = {
    TH_CASE(t_count_last, "CONTRACTS 4.9 account.query"),
    TH_CASE(t_lists, "CONTRACTS 4.9 account.query"),
    TH_CASE(t_existence_nickname, "CONTRACTS 4.9 account.query"),
};
TH_MAIN(cases)
