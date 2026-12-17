// tests/unit/t_sdk_zlib.c: the zlib rows (src/sdk/zlib.c) on hand-made streams (made with stock zlib, level 9):
// results, the bytes written and the bytes left alone, the work-buffer bound, checksums. The lifted SDK code is the
// reference (mode F, tools/sdkbind SDKDIFF); these cases pin the observed behaviour. SPDX-License-Identifier: MIT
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
static void setup(void) { fake_host_init(&F, SYSHOST_GUEST_LP64, 1u << 17); E = (NxSdkEnv){ sizeof E, &F, g2h, NULL, NULL }; memset(F.arena, 0xA5, 1u << 17); }

typedef int32_t (*Fdec)(const NxSdkEnv *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
typedef uint64_t (*Fpl)(const NxSdkEnv *, uint64_t, uint64_t);
typedef uint64_t (*Fsum)(const NxSdkEnv *, uint64_t, uint64_t, int32_t);
typedef uint64_t (*Fsumz)(const NxSdkEnv *, uint64_t, uint64_t, uint64_t);

// 560 bytes: "hello hello hello zlib row; " x 20
static const uint8_t ZL[] = "\x78\xda\xcb\x48\xcd\xc9\xc9\x57\xc8\x40\x22\xab\x72\x32\x93\x14\x8a\xf2\xcb\xad\x51\x44\x47\xe5\x46\xe5\x40\x72\x00\x58\xd2\xca\x81";
static const uint8_t GZ[] = "\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03\xcb\x48\xcd\xc9\xc9\x57\xc8\x40\x22\xab\x72\x32\x93\x14\x8a\xf2\xcb\xad\x51\x44\x47\xe5\x46\xe5\x40\x72\x00\x5b\x85\xc1\x5e\x30\x02\x00\x00";
static const uint8_t RAW[] = "\xcb\x48\xcd\xc9\xc9\x57\xc8\x40\x22\xab\x72\x32\x93\x14\x8a\xf2\xcb\xad\x51\x44\x47\xe5\x46\xe5\x40\x72\x00";
static const uint8_t DICT[] = "\x78\xf9\x06\x2c\x02\x15\xcb\x00\x11\x0a\xc8\x64";   // (FDICT set: a preset dictionary)
#define PLAIN_N 560u
static int plain_ok(uint64_t off) {
    for (uint32_t i = 0; i < PLAIN_N; i += 28) if (memcmp(M(off + i), "hello hello hello zlib row; ", 28)) return 0;
    return 1;
}
enum { SRC = 0x100, DST = 0x1000, WORK = 0x8000, WORKN = 0x10000 };
static int32_t dec(Fdec f, const uint8_t *s, size_t sn, uint64_t dn, uint64_t wn) {
    memset(M(DST - 16), 0xA5, PLAIN_N + 64);
    memcpy(M(SRC), s, sn);
    return f(&E, G(DST), dn, G(SRC), sn, G(WORK), wn);
}

static void t_one_shot(void) {
    setup();
    Fdec z = (Fdec)fn("_ZN2nn4util14DecompressZlibEPvmPKvmS1_m", "plplpl>i");
    Fdec g = (Fdec)fn("_ZN2nn4util14DecompressGzipEPvmPKvmS1_m", "plplpl>i");
    Fdec d = (Fdec)fn("_ZN2nn4util17DecompressDeflateEPvmPKvmS1_m", "plplpl>i");
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 1, PLAIN_N, WORKN), 1); CHECK(plain_ok(DST)); EXPECT_EQ(*M(DST + PLAIN_N), 0xA5); EXPECT_EQ(*M(DST - 1), 0xA5);
    EXPECT_EQ(dec(g, GZ, sizeof GZ - 1, PLAIN_N, WORKN), 1); CHECK(plain_ok(DST));
    EXPECT_EQ(dec(d, RAW, sizeof RAW - 1, PLAIN_N, WORKN), 1); CHECK(plain_ok(DST));
    // more room than needed, input after the end: still true; the room past the output is untouched
    EXPECT_EQ(dec(z, ZL, sizeof ZL, PLAIN_N + 40, WORKN), 1); CHECK(plain_ok(DST)); EXPECT_EQ(*M(DST + PLAIN_N), 0xA5);
    // the wrong wrapper, a short output, a cut stream, a preset dictionary: false
    EXPECT_EQ(dec(z, GZ, sizeof GZ - 1, PLAIN_N, WORKN), 0);
    EXPECT_EQ(dec(g, ZL, sizeof ZL - 1, PLAIN_N, WORKN), 0);
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 1, 100, WORKN), 0); EXPECT_EQ(memcmp(M(DST), "hello hello", 11), 0); EXPECT_EQ(*M(DST + 100), 0xA5);
    EXPECT_EQ(dec(z, ZL, 20, PLAIN_N, WORKN), 0);
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 2, PLAIN_N, WORKN), 0);   // (adler32 trailer cut)
    EXPECT_EQ(dec(z, DICT, sizeof DICT - 1, PLAIN_N, WORKN), 0);
    EXPECT_EQ(dec(z, ZL, 0, PLAIN_N, WORKN), 0);
    // a damaged adler32: the data is all written, the result false
    uint8_t bad[sizeof ZL];
    memcpy(bad, ZL, sizeof ZL); bad[sizeof ZL - 2] ^= 1;
    EXPECT_EQ(dec(z, bad, sizeof ZL - 1, PLAIN_N, WORKN), 0); CHECK(plain_ok(DST));
    // the work buffer: the guest's inflate state (0x1BF8 bytes) must fit; the sums wrap at 64 bits
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 1, PLAIN_N, 0x1BF7), 0);
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 1, PLAIN_N, 0x1BF8), 1);
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 1, PLAIN_N, 0), 0);
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 1, PLAIN_N, ~(uint64_t)0), 0);
    // sizes are cut to 32 bits (avail_in / avail_out)
    EXPECT_EQ(dec(z, ZL, sizeof ZL - 1, PLAIN_N | (1ull << 32), WORKN), 1);
    EXPECT_EQ(z(&E, 0, PLAIN_N, G(SRC), sizeof ZL - 1, G(WORK), WORKN), 0);   // (no output buffer)
    fake_host_free(&F);
}

static void t_gzip_size(void) {
    setup();
    Fpl f = (Fpl)fn("_ZN2nn4util23GetGzipDecompressedSizeEPKvm", "pl>l");
    memcpy(M(SRC), GZ, sizeof GZ - 1);
    EXPECT_EQ(f(&E, G(SRC), sizeof GZ - 1), PLAIN_N);
    memcpy(M(SRC), "\xff\xff\xff\xff", 4);
    EXPECT_EQ(f(&E, G(SRC), 4), 0xFFFFFFFFu);
    EXPECT_EQ(f(&E, G(SRC + 4), 0), 0xFFFFFFFFu);   // (size < 4: reads before src)
    fake_host_free(&F);
}

static void t_checksums(void) {
    setup();
    Fsum c = (Fsum)fn("nnutilZlib_crc32", "lpi>l"), a = (Fsum)fn("nnutilZlib_adler32", "lpi>l");
    Fsumz cz = (Fsumz)fn("nnutilZlib_crc32_z", "lpl>l"), az = (Fsumz)fn("nnutilZlib_adler32_z", "lpl>l");
    memcpy(M(SRC), "123456789", 9); memcpy(M(SRC + 16), "Wikipedia", 9); memcpy(M(SRC + 32), "abc", 3);
    EXPECT_EQ(c(&E, 0, G(SRC), 9), 0xCBF43926u);
    EXPECT_EQ(cz(&E, 0, G(SRC), 9), 0xCBF43926u);
    EXPECT_EQ(a(&E, 1, G(SRC + 16), 9), 0x11E60398u);
    EXPECT_EQ(az(&E, 1, G(SRC + 16), 9), 0x11E60398u);
    EXPECT_EQ(c(&E, 0x12345678, G(SRC + 32), 3), 0xA293765Fu);
    EXPECT_EQ(c(&E, 0xFFFFFFFF00000000ull | 0x12345678, G(SRC + 32), 3), 0xA293765Fu);   // (upper bits ignored)
    EXPECT_EQ(a(&E, 0x12345678, G(SRC + 32), 3), 0x17F5579Eu);
    EXPECT_EQ(c(&E, 0x12345678, 0, 3), 0); EXPECT_EQ(a(&E, 0x12345678, 0, 3), 1);   // (NULL: the start value)
    EXPECT_EQ(c(&E, 0x12345678, G(SRC), 0), 0x12345678u); EXPECT_EQ(az(&E, 0x12345678, G(SRC), 0), 0x12345678u);
    // a length with bit 31 set stays unsigned (uInt), not sign-extended
    EXPECT_EQ(c(&E, 0, G(SRC), (int32_t)0x80000000u), 0);   // (not mapped that far: the start value, no fault)
    fake_host_free(&F);
}

static const th_case cases[] = {
    TH_CASE(t_one_shot, "CONTRACTS 4.9 zlib.inflate"),
    TH_CASE(t_gzip_size, "CONTRACTS 4.9 zlib.inflate"),
    TH_CASE(t_checksums, "CONTRACTS 4.9 zlib.check"),
};
TH_MAIN(cases)
