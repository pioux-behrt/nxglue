// tests/unit/t_sdk_table.c: the SDK table (CONTRACTS 4.9): row sanity, the sig grammar, the pilot rows' behaviour,
// syshost_set_sync. The c++filt lint is tests/sdk_lint.sh (make sdk-lint). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "../th.h"
#include "../fake/fake.h"
#include "internal.h"
#include "syshost_sdk.h"

// sig grammar (nx_sdk_row.h): [B] [t] {p i l f d L}* [> {i l p f d}]
static int sig_ok(const char *s) {
    if (!s || strlen(s) > NX_SDK_SIG_MAX) return 0;
    if (*s == 'B') s++;
    if (*s == 't') s++;
    for (; *s && *s != '>'; s++) if (!strchr("pilfdL", *s)) return 0;
    if (*s == '>') { s++; if (!*s || !strchr("ilpfd", *s) || s[1]) return 0; }
    return 1;
}

// a C row's name (CONTRACTS 4.9 r13): a plain C identifier
static int c_ident(const char *s) {
    if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_')) return 0;
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || (*s >= '0' && *s <= '9') || *s == '_')) return 0;
    return 1;
}
static void t_rows_sane(void) {
    uint32_t n = 0, nf = 0;
    const NxSdkRow *r = syshost_sdk_table(&n);
    const NxSdkFamily *f = syshost_sdk_families(&nf);
    CHECK(n >= 1 && r && f && nf >= 1);
    CHECK(syshost_sdk_table(NULL) == r);
    for (uint32_t i = 0; i < n; i++) {
        CHECKF(r[i].mangled && (!strncmp(r[i].mangled, "_Z", 2) || c_ident(r[i].mangled)), "row %u: not a mangled name or a C identifier", i);
        CHECKF(sig_ok(r[i].sig), "row %s: bad sig '%s'", r[i].mangled, r[i].sig ? r[i].sig : "(null)");
        CHECKF(r[i].fn != NULL, "row %s: no function", r[i].mangled);
        CHECKF(r[i].tier <= NX_SDK_L2, "row %s: tier %u", r[i].mangled, r[i].tier);
        CHECKF(r[i].tier != NX_SDK_L2 || r[i].variants, "row %s: L2 without layout variants", r[i].mangled);
        for (uint32_t j = 0; j < i; j++) CHECKF(strcmp(r[i].mangled, r[j].mangled), "duplicate row %s", r[i].mangled);
        uint32_t k = 0;
        while (k < nf && strcmp(f[k].family, r[i].family)) k++;
        CHECKF(k < nf, "row %s: family %s is not in syshost_sdk_families", r[i].mangled, r[i].family);
        CHECKF(f[k].tier == r[i].tier, "row %s: tier %u, family %s is %u", r[i].mangled, r[i].tier, f[k].family, f[k].tier);
    }
    for (uint32_t k = 0; k < nf; k++) CHECKF((f[k].tier == NX_SDK_L0) == (f[k].type == NULL), "family %s: L0 iff no type", f[k].family);
}

static void t_sig_grammar(void) {
    CHECK(sig_ok("") && sig_ok("p") && sig_ok("pp>i") && sig_ok("tpl>l") && sig_ok("Bp>i") && sig_ok("LL>d"));
    CHECK(!sig_ok("x") && !sig_ok("p>") && !sig_ok("p>ii") && !sig_ok("pt") && !sig_ok(">L") && !sig_ok("pB"));
}

static const NxSdkRow *row(const char *name) {
    uint32_t n;
    const NxSdkRow *r = syshost_sdk_table(&n);
    for (uint32_t i = 0; i < n; i++) if (!strcmp(r[i].mangled, name)) return &r[i];
    return NULL;
}
static void *env_g2h(void *ctx, uint64_t a, uint64_t n, int w) { FakeHost *f = ctx; (void)w;
    return (a >= f->arena_base && a + n <= f->arena_base + f->arena_size) ? (uint8_t *)f->arena + (a - f->arena_base) : NULL; }

static void t_util_utf8_to_utf32(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 16);
    NxSdkEnv env = { sizeof env, &f, env_g2h, NULL, NULL };
    const NxSdkRow *r = row("_ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc");
    CHECK(r && !strcmp(r->sig, "pp>i"));
    int32_t (*fn)(const NxSdkEnv *, uint64_t, uint64_t) = (int32_t (*)(const NxSdkEnv *, uint64_t, uint64_t))r->fn;
    uint64_t out = f.arena_base + 0x100, in = f.arena_base + 0x200;
    uint32_t *o = env_g2h(&f, out, 4, 1);
    char *s = env_g2h(&f, in, 8, 1);
    static const struct { const char *in; int32_t res; uint32_t cp; } cases[] = {
        { "A", 0, 0x41 }, { "\xC3\xA9", 0, 0xE9 }, { "\xE3\x81\x82", 0, 0x3042 }, { "\xF0\x9F\x98\x80", 0, 0x1F600 },
        { "\xC3", 2, 0 }, { "\xE3\x81", 2, 0 }, { "", 0, 0 }, { "\x80", 2, 0 }, { "\xC3\x41", 2, 0 }, { "\xFF", 2, 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        memset(s, 0, 8);
        memcpy(s, cases[i].in, strlen(cases[i].in));
        *o = 0xDEADBEEF;
        EXPECT_EQ(fn(&env, out, in), cases[i].res);
        if (!cases[i].res) EXPECT_EQ(*o, cases[i].cp);
    }
    fake_host_free(&f);
}

static void t_set_sync(void) {
    FakeHost f;
    fake_host_init(&f, SYSHOST_GUEST_LP64, 1u << 16);
    SyshostInstance *inst = fake_instance(&f, NULL);
    SyshostSync s;
    memset(&s, 0, sizeof s);
    s.size = sizeof s, s.ctx = &f;
    CHECK_EQ(syshost_set_sync(NULL, &s), SYSHOST_OK);   // (the process default: rows whose env has no instance)
    CHECK_EQ(syshost_set_sync(NULL, NULL), SYSHOST_OK);
    s.size = 2;
    CHECK(syshost_set_sync(inst, &s) == SYSHOST_E_INVALID);
    s.size = sizeof s;
    CHECK_EQ(syshost_set_sync(inst, &s), SYSHOST_OK);
    CHECK(inst->sync.ctx == &f);
    CHECK_EQ(syshost_set_sync(inst, NULL), SYSHOST_OK);
    CHECK(inst->sync.ctx == NULL);
    syshost_destroy(inst);
    fake_host_free(&f);
}

static const th_case cases[] = {
    TH_CASE(t_rows_sane, "CONTRACTS 4.9"),
    TH_CASE(t_sig_grammar, "CONTRACTS 4.9"),
    TH_CASE(t_util_utf8_to_utf32, "CONTRACTS 4.9"),
    TH_CASE(t_set_sync, "CONTRACTS 4.9"),
};
TH_MAIN(cases)
