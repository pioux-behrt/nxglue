// tests/unit/t_sdk_util.c: the nn::util rows (src/sdk/util.c) on hand-made inputs: results, the bytes written and
// the bytes left alone. The lifted SDK code is the reference for every case here (mode F, tools/sdkbind SDKDIFF);
// these cases pin the observed behaviour, quirks included. SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#include "syshost_sdk.h"

static FakeHost F;
static void *g2h(void *ctx, uint64_t a, uint64_t n, int w) { FakeHost *f = ctx; (void)w;
    return (a >= f->arena_base && a + n <= f->arena_base + f->arena_size) ? (uint8_t *)f->arena + (a - f->arena_base) : NULL; }
static NxSdkEnv E;
static uint8_t *M(uint64_t off) { return (uint8_t *)F.arena + off; }
static uint64_t G(uint64_t off) { return F.arena_base + off; }
static NxSdkFn fn(const char *name, const char *sig) {
    uint32_t n;
    const NxSdkRow *r = syshost_sdk_table(&n);
    for (uint32_t i = 0; i < n; i++) if (!strcmp(r[i].mangled, name)) { CHECK(!strcmp(r[i].sig, sig)); return r[i].fn; }
    CHECKF(0, "no row %s", name);
    return NULL;
}
static void setup(void) { fake_host_init(&F, SYSHOST_GUEST_LP64, 1u << 16); E = (NxSdkEnv){ sizeof E, &F, g2h, NULL, NULL }; memset(F.arena, 0xA5, 0x4000); }

typedef int32_t (*Fpp)(const NxSdkEnv *, uint64_t, uint64_t);
typedef int32_t (*Fpipi)(const NxSdkEnv *, uint64_t, int32_t, uint64_t, int32_t);

static void t_pick_out(void) {
    setup();
    Fpp f = (Fpp)fn("_ZN2nn4util30PickOutCharacterFromUtf8StringEPcPPKc", "pp>i");
    static const struct { const char *in; int32_t res; uint32_t adv; } c[] = {
        { "A", 0, 1 }, { "", 0, 1 }, { "\xC3\xA9", 0, 2 }, { "\xE3\x81\x82", 0, 3 }, { "\xF0\x9F\x98\x80", 0, 4 },
        { "\xC3", 2, 0 }, { "\xC0\x80", 2, 0 }, { "\xE0\x80\x80", 2, 0 }, { "\xED\xA0\x80", 2, 0 }, { "\xF4\x90\x80\x80", 2, 0 }, { "\x80", 2, 0 },
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        memset(M(0x100), 0, 8); memcpy(M(0x100), c[i].in, strlen(c[i].in));
        uint64_t p = G(0x100); memcpy(M(0x80), &p, 8);
        memset(M(0x40), 0x77, 8);
        EXPECT_EQ(f(&E, G(0x40), G(0x80)), c[i].res);
        uint64_t q; memcpy(&q, M(0x80), 8);
        EXPECT_EQ(q - p, (uint64_t)c[i].adv);
        uint8_t want[8] = {0, 0, 0, 0, 0x77, 0x77, 0x77, 0x77};
        if (!c[i].res) memcpy(want, c[i].in, strlen(c[i].in));
        CHECKF(!memcmp(M(0x40), want, 8), "case %zu: out bytes", i);
    }
    fake_host_free(&F);
}

static void t_utf8_to_utf16(void) {
    setup();
    Fpipi f = (Fpipi)fn("_ZN2nn4util30ConvertStringUtf8ToUtf16NativeEPtiPKci", "pipi>i");
    memcpy(M(0x200), "a\0\xC3\xA9\xF0\x9F\x98\x80", 8);
    EXPECT_EQ(f(&E, G(0x40), 8, G(0x200), 8), 0);   // NUL converted, no terminator
    uint16_t want[6] = {'a', 0, 0xE9, 0xD83D, 0xDE00, 0xA5A5};
    CHECK(!memcmp(M(0x40), want, 12));
    memset(M(0x40), 0xA5, 16);
    EXPECT_EQ(f(&E, G(0x40), 4, G(0x200), 8), 1);    // surrogate pair needs 2 units, 1 left
    EXPECT_EQ(f(&E, G(0x40), 8, G(0x200), 3), 2);    // C3 cut by src_len
    EXPECT_EQ(f(&E, G(0x40), 0, G(0x200), 0), 0);
    EXPECT_EQ(f(&E, G(0x40), 0, G(0x200), 1), 1);    // no room
    memcpy(M(0x200), "\x80", 1);
    EXPECT_EQ(f(&E, G(0x40), 0, G(0x200), 1), 1);    // room is checked before the lead byte
    fake_host_free(&F);
}

static void t_utf16_to_utf8(void) {
    setup();
    Fpipi f = (Fpipi)fn("_ZN2nn4util30ConvertStringUtf16NativeToUtf8EPciPKti", "pipi>i");
    uint16_t s[5] = {'a', 0xE9, 0x3042, 0xD83D, 0xDE00};
    memcpy(M(0x200), s, 10);
    EXPECT_EQ(f(&E, G(0x40), 16, G(0x200), 5), 0);
    CHECK(!memcmp(M(0x40), "a\xC3\xA9\xE3\x81\x82\xF0\x9F\x98\x80\xA5", 11));
    memset(M(0x40), 0xA5, 16);
    EXPECT_EQ(f(&E, G(0x40), 5, G(0x200), 5), 1);
    CHECK(!memcmp(M(0x40), "a\xC3\xA9\xA5", 4));     // (no partial 3-byte sequence)
    memset(M(0x40), 0xA5, 16);
    EXPECT_EQ(f(&E, G(0x40), 16, G(0x200), 4), 2);   // a high surrogate last: one lead byte written, then invalid
    CHECK(M(0x40)[6] == (uint8_t)(0xF0 | ((((uint32_t)0xD83D << 10) + 0x210000u) >> 18)) && M(0x40)[7] == 0xA5);
    uint16_t lo[1] = {0xDC00};
    memcpy(M(0x300), lo, 2);
    memset(M(0x40), 0xA5, 16);
    EXPECT_EQ(f(&E, G(0x40), 16, G(0x300), 1), 2);   // a low surrogate first: nothing written
    CHECK(M(0x40)[0] == 0xA5);
    fake_host_free(&F);
}

static void t_binary_file(void) {
    setup();
    void (*setr)(const NxSdkEnv *, uint64_t, int32_t) = (void (*)(const NxSdkEnv *, uint64_t, int32_t))fn("_ZN2nn4util16BinaryFileHeader12SetRelocatedEb", "ti");
    uint64_t (*first)(const NxSdkEnv *, uint64_t) = (uint64_t (*)(const NxSdkEnv *, uint64_t))fn("_ZN2nn4util16BinaryFileHeader13GetFirstBlockEv", "t>p");
    uint64_t (*rlt)(const NxSdkEnv *, uint64_t) = (uint64_t (*)(const NxSdkEnv *, uint64_t))fn("_ZN2nn4util16BinaryFileHeader18GetRelocationTableEv", "t>p");
    void (*rel)(const NxSdkEnv *, uint64_t) = (void (*)(const NxSdkEnv *, uint64_t))fn("_ZN2nn4util15RelocationTable8RelocateEv", "t");
    void (*unrel)(const NxSdkEnv *, uint64_t) = (void (*)(const NxSdkEnv *, uint64_t))fn("_ZN2nn4util15RelocationTable10UnrelocateEv", "t");
    uint8_t *h = M(0x1000);
    memset(h, 0, 0x800);
    uint16_t fb = 0x40, fl = 0x8;
    uint32_t to = 0x400;
    memcpy(h + 0x14, &fl, 2), memcpy(h + 0x16, &fb, 2), memcpy(h + 0x18, &to, 4);
    EXPECT_EQ(first(&E, G(0x1000)), G(0x1040));
    EXPECT_EQ(rlt(&E, G(0x1000)), G(0x1400));
    setr(&E, G(0x1000), 3);
    EXPECT_EQ(h[0x14], 9);
    setr(&E, G(0x1000), 0);
    EXPECT_EQ(h[0x14], 8);
    // the table: 2 sections (one with a base pointer), 2 entries: 2 structs of 2 offsets + 1 padding word; 1 x 1
    uint8_t *t = h + 0x400;
    int32_t n = 2, e0 = 0, e1 = 1, one = 1;
    uint64_t base = 0x7000000000ull;
    uint32_t sp = 0x100, p0 = 0x40, p1 = 0x80;
    memcpy(t + 4, &to, 4), memcpy(t + 8, &n, 4);
    memcpy(t + 0x10 + 0x10, &e0, 4), memcpy(t + 0x10 + 0x14, &one, 4);
    memcpy(t + 0x28, &base, 8), memcpy(t + 0x28 + 8, &sp, 4), memcpy(t + 0x28 + 0x10, &e1, 4), memcpy(t + 0x28 + 0x14, &one, 4);
    uint8_t *en = t + 0x10 + 2 * 0x18;
    uint16_t s2 = 2, s1 = 1;
    memcpy(en, &p0, 4), memcpy(en + 4, &s2, 2), en[6] = 2, en[7] = 1;
    memcpy(en + 8, &p1, 4), memcpy(en + 12, &s1, 2), en[14] = 1, en[15] = 0;
    uint64_t w[6] = {0x10, 0, 0x77, 0x20, 0x30, 0x77}, w1 = 0x150;
    memcpy(h + 0x40, w, sizeof w), memcpy(h + 0x80, &w1, 8);
    rel(&E, G(0x1400));
    uint64_t r[6], r1;
    memcpy(r, h + 0x40, sizeof r), memcpy(&r1, h + 0x80, 8);
    EXPECT_EQ(r[0], G(0x1000) + 0x10); EXPECT_EQ(r[1], 0); EXPECT_EQ(r[2], 0x77);   // (padding word untouched)
    EXPECT_EQ(r[3], G(0x1000) + 0x20); EXPECT_EQ(r[4], G(0x1000) + 0x30); EXPECT_EQ(r[5], 0x77);
    EXPECT_EQ(r1, base - sp + 0x150);
    EXPECT_EQ(h[0x14] & 1, 1);
    unrel(&E, G(0x1400));
    memcpy(r, h + 0x40, sizeof r), memcpy(&r1, h + 0x80, 8);
    CHECK(!memcmp(r, w, sizeof w));
    EXPECT_EQ(r1, 0x150);
    uint64_t z; memcpy(&z, t + 0x28, 8);
    EXPECT_EQ(z, 0);   // (Unrelocate clears each section's base pointer)
    EXPECT_EQ(h[0x14] & 1, 0);
    fake_host_free(&F);
}

static const th_case cases[] = {
    TH_CASE(t_pick_out, "CONTRACTS 4.9 util"),
    TH_CASE(t_utf8_to_utf16, "CONTRACTS 4.9 util"),
    TH_CASE(t_utf16_to_utf8, "CONTRACTS 4.9 util"),
    TH_CASE(t_binary_file, "CONTRACTS 4.9 util"),
};
TH_MAIN(cases)
