// tests/unit/t_sdk_hid.c: the guest input layer's rows (CONTRACTS 7) through a fake env whose guest addresses are host
// addresses. SPDX-License-Identifier: MIT
#include <string.h>
#include "../th.h"
#include "guest/inputhost_sdk.h"

static void *id_g2h(void *ctx, uint64_t a, uint64_t n, int w) { (void)ctx; (void)n; (void)w; return (void *)(uintptr_t)a; }
static uint64_t g_written;
static void count_write(void *ctx, uint64_t a, uint64_t n) { (void)ctx; (void)a; g_written += n; }
static const NxSdkEnv ENV = { sizeof(NxSdkEnv), NULL, id_g2h, count_write, NULL };
#define A(p) ((uint64_t)(uintptr_t)(p))
typedef void (*FnP)(const NxSdkEnv *, uint64_t);
typedef void (*FnV)(const NxSdkEnv *);

#define M_TOUCH1 "_ZN2nn3hid19GetTouchScreenStateILm1EEEvPNS0_16TouchScreenStateIXT_EEE"
#define M_TOUCH16 "_ZN2nn3hid19GetTouchScreenStateILm16EEEvPNS0_16TouchScreenStateIXT_EEE"
#define M_MOUSE "_ZN2nn3hid13GetMouseStateEPNS0_10MouseStateE"
#define M_KEYB "_ZN2nn3hid16GetKeyboardStateEPNS0_13KeyboardStateE"

// the state is n bytes of zero after a u64 sampling number, the guard bytes after it untouched, the next call counts on
static void state_row(const char *mangled, size_t n) {
    FnP f = (FnP)inputhost_sdk_row(mangled);
    CHECKF(f != NULL, "no row %s", mangled);
    if (!f) return;
    uint8_t b[0x300];
    memset(b, 0xAB, sizeof b);
    g_written = 0;
    f(&ENV, A(b));
    uint64_t s1, s2;
    memcpy(&s1, b, 8);
    CHECK(s1 >= 1);
    for (size_t i = 8; i < n; i++) CHECKF(b[i] == 0, "%s byte %zu", mangled, i);
    for (size_t i = n; i < sizeof b; i++) CHECKF(b[i] == 0xAB, "%s guard byte %zu", mangled, i);
    CHECK_EQ(g_written, n);
    f(&ENV, A(b));
    memcpy(&s2, b, 8);
    CHECK_EQ(s2, s1 + 1);
    f(&ENV, 0);   // (an unmapped address: nothing written, no crash)
}
static void t_touch_states(void) { state_row(M_TOUCH1, 0x38); state_row(M_TOUCH16, 0x10 + 16 * 0x28); }
static void t_mouse_keyboard_states(void) { state_row(M_MOUSE, 0x28); state_row(M_KEYB, 0x30); }
static void t_init_rows(void) {
    const char *m[] = {"_ZN2nn3hid21InitializeTouchScreenEv", "_ZN2nn3hid15InitializeMouseEv", "_ZN2nn3hid18InitializeKeyboardEv"};
    for (int i = 0; i < 3; i++) {
        FnV f = (FnV)inputhost_sdk_row(m[i]);
        CHECK(f != NULL);
        if (f) f(&ENV);
    }
}
// every row: a mangled nn:: name, a sig of the grammar, a known family whose tier it has, an L2 row has variants;
// no name twice; the lookup finds each row and nothing else
static void t_rows_sane(void) {
    uint32_t n = 0, nf = 0;
    const NxSdkRow *r = inputhost_sdk_table(&n);
    const NxSdkFamily *f = inputhost_sdk_families(&nf);
    CHECK(n == 47 && nf == 11);
    for (uint32_t i = 0; i < n; i++) {
        CHECK(!strncmp(r[i].mangled, "_ZN2nn3hid", 10));
        CHECK(r[i].fn != NULL && r[i].sig != NULL && strlen(r[i].sig) < NX_SDK_SIG_MAX);
        CHECK(strspn(r[i].sig, "plifdLtB>") == strlen(r[i].sig));
        int fam = -1;
        for (uint32_t k = 0; k < nf; k++) if (!strcmp(f[k].family, r[i].family)) fam = (int)k;
        CHECKF(fam >= 0, "row %s: no family %s", r[i].mangled, r[i].family);
        if (fam >= 0) CHECK_EQ(f[fam].tier, r[i].tier);
        CHECK((r[i].tier == NX_SDK_L2) == (r[i].variants != NULL));
        if (fam >= 0 && f[fam].type) CHECKF(strstr(r[i].mangled, f[fam].type) != NULL, "%s not a member of %s", r[i].mangled, f[fam].family);
        for (uint32_t j = 0; j < i; j++) CHECK(strcmp(r[i].mangled, r[j].mangled) != 0);
        CHECK(inputhost_sdk_row(r[i].mangled) == r[i].fn);
    }
    CHECK(inputhost_sdk_row("_ZN2nn3hid15GetNpadStatesEv") == NULL && inputhost_sdk_row(NULL) == NULL);
}

static const th_case cases[] = {
    TH_CASE(t_rows_sane, "CONTRACTS 7"),
    TH_CASE(t_init_rows, "CONTRACTS 7"),
    TH_CASE(t_touch_states, "CONTRACTS 7"),
    TH_CASE(t_mouse_keyboard_states, "CONTRACTS 7"),
};
TH_MAIN(cases)
