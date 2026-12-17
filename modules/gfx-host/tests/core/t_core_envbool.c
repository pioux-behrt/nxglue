// The boolean setting rule (shared/envbool, gfxhost__env_on): 0/1/on/off/true/false/yes/no, empty or unset = the
// caller's default, so NXGLUE_DEBUG_LOG=prof=0 is OFF (it ran the profiler while the test was "set"). One table-driven pass
// over the helper, then the real settings through gfxhost__env_on with a host setting table: PROF=0 off, PROF=1 on,
// a NO_ flag, and a default-on flag. No GPU.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "host.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static const char *tab_k[8], *tab_v[8];
static int tab_n;
static void put(const char *k, const char *v) { tab_n = 0; tab_k[tab_n] = k, tab_v[tab_n++] = v; }
static const char *f_setting(void *ctx, const char *k) {
    (void)ctx;
    for (int i = 0; i < tab_n; i++) if (!strcmp(tab_k[i], k)) return tab_v[i];
    return NULL;
}

int main(void) {
    static const char *off[] = {"0", "00", "off", "OFF", "Off", "false", "False", "no", "NO", " 0 ", "0\n"};
    static const char *on[] = {"1", "2", "-1", "on", "ON", "true", "True", "yes", "YES", " yes ", "anything-else"};
    for (unsigned i = 0; i < sizeof off / sizeof *off; i++) CHECK(nxglue_env_bool(off[i], 1) == 0 && nxglue_env_bool(off[i], 0) == 0);
    for (unsigned i = 0; i < sizeof on / sizeof *on; i++) CHECK(nxglue_env_bool(on[i], 0) == 1 && nxglue_env_bool(on[i], 1) == 1);
    CHECK(nxglue_env_bool(NULL, 0) == 0 && nxglue_env_bool(NULL, 1) == 1);          // unset: the default
    CHECK(nxglue_env_bool("", 0) == 0 && nxglue_env_bool("", 1) == 1);              // set empty = unset
    CHECK(nxglue_env_bool("  ", 1) == 1 && nxglue_env_bool("  ", 0) == 0);

    gfxhost__host.setting = f_setting;
    tab_n = 0;
    CHECK(!gfxhost__env_on("NXGLUE_DEBUG_LOG:prof", 0));                                     // unset: off
    put("NXGLUE_DEBUG_LOG:prof", "0");
    CHECK(!gfxhost__env_on("NXGLUE_DEBUG_LOG:prof", 0));                                     // the bug: =0 used to be on
    put("NXGLUE_DEBUG_LOG:prof", "1");
    CHECK(gfxhost__env_on("NXGLUE_DEBUG_LOG:prof", 0));
    put("NXGLUE_DEBUG_LOG:prof", "off");
    CHECK(!gfxhost__env_on("NXGLUE_DEBUG_LOG:prof", 0));
    put("NXGLUE_DEBUG_LOG:prof", "on");
    CHECK(gfxhost__env_on("NXGLUE_DEBUG_LOG:prof", 0));
    // a default-on feature id (was a NO_ flag): +id ("1") keeps it, -id ("0") turns it off (exec.c set_reuse = env_on(.., 1))
    put("NXGLUE_DEBUG_FEATURE:set_reuse", "1");
    CHECK(gfxhost__env_on("NXGLUE_DEBUG_FEATURE:set_reuse", 1));          // +set_reuse: the feature stays
    put("NXGLUE_DEBUG_FEATURE:set_reuse", "0");
    CHECK(!gfxhost__env_on("NXGLUE_DEBUG_FEATURE:set_reuse", 1));           // -set_reuse: off
    // a default-on feature: only an explicit off turns it off
    tab_n = 0;
    CHECK(gfxhost__env_on("NXGLUE_DEBUG_FEATURE:structure_brx", 1));
    put("NXGLUE_DEBUG_FEATURE:structure_brx", "no");
    CHECK(!gfxhost__env_on("NXGLUE_DEBUG_FEATURE:structure_brx", 1));
    put("NXGLUE_DEBUG_FEATURE:structure_brx", "");
    CHECK(gfxhost__env_on("NXGLUE_DEBUG_FEATURE:structure_brx", 1));
    if (!fails) printf("PASS: envbool - 0/off/false/no off, 1/on/true/yes on, empty = default, NXGLUE_DEBUG_LOG=prof=0 off / =1 on\n");
    return fails != 0;
}
