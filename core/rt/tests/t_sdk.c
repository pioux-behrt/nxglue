// The SDK rows (CONTRACTS 9): register, find by name hash, bind a plan (ok, missing row, other tier / sig, an old
// plan format), SDKBIND_SKIP per family. SPDX-License-Identifier: MIT
#include "tk.h"

static int32_t add(const void *env, uint64_t a, uint64_t b) { (void)env; return (int32_t)(a + b); }
static void nop(const void *env, uint64_t a) { (void)env; (void)a; }
static const int env_a = 1, env_b = 2;
static NxrtSdkRow rows_a[2], rows_b[2];
static void tables(void) {
    rows_a[0] = (NxrtSdkRow){nxrt_sdk_hash("_ZN2nn4util3addEii"), "_ZN2nn4util3addEii", "util", 0, 0, "ii>i", (NxrtSdkFn)add};
    rows_a[1] = (NxrtSdkRow){nxrt_sdk_hash("_ZN2nn4util3nopEPKv"), "_ZN2nn4util3nopEPKv", "util", 0, 0, "p", (NxrtSdkFn)nop};
    rows_b[0] = (NxrtSdkRow){nxrt_sdk_hash("_ZN2nn2fs4openEPv"), "_ZN2nn2fs4openEPv", "fs", 1, 0, "p", (NxrtSdkFn)nop};
    rows_b[1] = rows_a[1];   // (a second table naming a row already registered: the first one is kept)
    nxrt_sdk_clear();
    CHECK_EQ(nxrt_sdk_register(rows_a, 2, &env_a), NXRT_OK);
    CHECK_EQ(nxrt_sdk_register(rows_b, 2, &env_b), NXRT_OK);
}
static NxrtSdkPlanEntry pe(const char *name, const char *sig, uint32_t tier, const char *family) {
    return (NxrtSdkPlanEntry){nxrt_sdk_hash(name), nxrt_sdk_hash(sig), tier, 0, family};
}

static void t_sdk_hash_and_find(void) {
    CHECK_EQ(nxrt_sdk_hash(""), 0xcbf29ce484222325ull);
    CHECK_EQ(nxrt_sdk_hash("a"), 0xaf63dc4c8601ec8cull);   // (FNV-1a 64 reference value)
    tables();
    const void *env = NULL;
    const NxrtSdkRow *r = nxrt_sdk_find(nxrt_sdk_hash("_ZN2nn4util3addEii"), &env);
    CHECK(r && r->fn == (NxrtSdkFn)add && env == &env_a);
    r = nxrt_sdk_find(nxrt_sdk_hash("_ZN2nn4util3nopEPKv"), &env);
    CHECK(r == &rows_a[1] && env == &env_a);
    r = nxrt_sdk_find(nxrt_sdk_hash("_ZN2nn2fs4openEPv"), &env);
    CHECK(r == &rows_b[0] && env == &env_b);
    CHECK(nxrt_sdk_find(nxrt_sdk_hash("_ZN2nn4util4noneEv"), &env) == NULL && env == NULL);
    CHECK_EQ(nxrt_sdk_register(NULL, 1, NULL), NXRT_E_ARG);
    nxrt_sdk_clear();
    CHECK(nxrt_sdk_find(nxrt_sdk_hash("_ZN2nn4util3addEii"), NULL) == NULL);
}

static void t_sdk_bind_plan(void) {
    tk_world(0);
    tk_init();
    tables();
    NxrtSdkPlanEntry e[3] = {pe("_ZN2nn4util3addEii", "ii>i", 0, "util"), pe("_ZN2nn2fs4openEPv", "p", 1, "fs"),
                             pe("_ZN2nn4util3nopEPKv", "p", 0, "util")};
    NxrtSdkSlot s[3];
    memset(s, 0, sizeof s);
    NxrtSdkPlan plan = {NXRT_SDK_PLAN_ABI, 3, e, s, "test"};
    char why[512] = "";
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_OK);
    CHECK(nxrt_sdk_plan() == &plan);
    CHECK(s[0].fn == (NxrtSdkFn)add && s[0].env == &env_a && !s[0].skip);
    CHECK(s[1].fn == (NxrtSdkFn)nop && s[1].env == &env_b);
    CHECK_EQ(((int32_t (*)(const void *, uint64_t, uint64_t))s[0].fn)(s[0].env, 40, 2), 42);
    CHECK_EQ(nxrt_sdk_bind(NULL, why, sizeof why), NXRT_OK);   // (no plan: nothing to do)
    nxrt_shutdown();
}

static void t_sdk_bind_refuses(void) {
    tk_world(0);
    tk_init();
    tables();
    NxrtSdkSlot s[2];
    char why[512];
    NxrtSdkPlanEntry miss[2] = {pe("_ZN2nn4util3addEii", "ii>i", 0, "util"), pe("_ZN2nn4util5otherEv", "", 0, "util")};
    NxrtSdkPlan plan = {NXRT_SDK_PLAN_ABI, 2, miss, s, "test"};
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_E_NOT_FOUND);
    CHECK(strstr(why, "not in the linked libraries") && strstr(why, "regen"));
    CHECK(s[0].fn == NULL);   // (nothing stays half bound)
    NxrtSdkPlanEntry sig[1] = {pe("_ZN2nn4util3addEii", "ll>l", 0, "util")};
    plan.entries = sig, plan.n = 1;
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_E_NOT_FOUND);
    CHECK(strstr(why, "signature"));
    NxrtSdkPlanEntry tier[1] = {pe("_ZN2nn4util3addEii", "ii>i", 2, "util")};
    plan.entries = tier;
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_E_NOT_FOUND);
    CHECK(strstr(why, "tier"));
    plan.abi = 99;
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_E_FORMAT);
    CHECK(nxrt_sdk_plan() == NULL);
    nxrt_shutdown();
}

static void t_sdk_skip_knob(void) {
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkbind_skip", "fs,os.mutex");
    tk_init();
    tables();
    NxrtSdkPlanEntry e[2] = {pe("_ZN2nn4util3addEii", "ii>i", 0, "util"), pe("_ZN2nn2fs4openEPv", "p", 1, "fs")};
    NxrtSdkSlot s[2];
    memset(s, 0, sizeof s);
    s[0].twin = s[1].twin = 1;   // (a dual build's plan)
    NxrtSdkPlan plan = {NXRT_SDK_PLAN_ABI, 2, e, s, "test"};
    char why[256];
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_OK);
    CHECK(!s[0].skip && s[1].skip && s[1].fn);
    nxrt_shutdown();
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkbind_skip", "all");
    tk_init();
    memset(s, 0, sizeof s);
    s[0].twin = s[1].twin = 1;
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_OK);
    CHECK(s[0].skip && s[1].skip);
    nxrt_shutdown();
    // a player build (no twin): the knob cannot skip, the rows stay bound
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkbind_skip", "all");
    tk_init();
    tables();
    memset(s, 0, sizeof s);
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_OK);
    CHECK(!s[0].skip && !s[1].skip && s[0].fn && s[1].fn);
    nxrt_shutdown();
}

// SDKDIFF (mode F): twin slots of the listed families get NXRT_SDK_DIFF | fuzz << 16 | every; SKIP wins; no twin, no diff
static void t_sdk_diff_knob(void) {
    NxrtSdkPlanEntry e[2] = {pe("_ZN2nn4util3addEii", "ii>i", 0, "util"), pe("_ZN2nn2fs4openEPv", "p", 1, "fs")};
    NxrtSdkSlot s[2];
    NxrtSdkPlan plan = {NXRT_SDK_PLAN_ABI, 2, e, s, "test"};
    char why[256];
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkdiff", "all");
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkdiff_every", "3");
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkdiff_fuzz", "200");
    tk_init();
    tables();
    memset(s, 0, sizeof s);
    s[0].twin = s[1].twin = 1;
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_OK);
    CHECK_EQ(s[0].skip, (int32_t)(NXRT_SDK_DIFF | 200u << 16 | 3u));
    CHECK_EQ(s[1].skip, s[0].skip);
    nxrt_shutdown();
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkdiff", "all");
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkbind_skip", "fs");
    tk_init();
    tables();
    memset(s, 0, sizeof s);
    s[0].twin = s[1].twin = 1;
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_OK);
    CHECK(s[1].skip == 1 && (s[0].skip & NXRT_SDK_DIFF));
    nxrt_shutdown();
    tk_world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:sdkdiff", "all");
    tk_init();
    tables();
    memset(s, 0, sizeof s);
    CHECK_EQ(nxrt_sdk_bind(&plan, why, sizeof why), NXRT_OK);
    CHECK(!s[0].skip && !s[1].skip);
    nxrt_shutdown();
}

static const th_case cases[] = {
    TH_CASE(t_sdk_hash_and_find, "CONTRACTS 9 SDK rows"),
    TH_CASE(t_sdk_bind_plan, "CONTRACTS 9 bind plan"),
    TH_CASE(t_sdk_bind_refuses, "CONTRACTS 9 bind plan refusals"),
    TH_CASE(t_sdk_skip_knob, "CONTRACTS 9 SDKBIND_SKIP"),
    TH_CASE(t_sdk_diff_knob, "CONTRACTS 9 SDKDIFF"),
};
TH_MAIN(cases)
