// G0: the struct checks (CONTRACTS core/port 1), the rtld order (4, D7), the setup facts from the profile (5, D5),
// the mods paragraph (D8) and the work buffer knob (D9). SPDX-License-Identifier: MIT
#include "tp.h"

static char why[300];
static int check(const NxgluePort *p) { NxgluePortLink l = tp_link(); why[0] = 0; return nxglue_port_check(p, &l, why, sizeof why); }

static void t_check_ok(void) { NxgluePort p = tp_port(); CHECKF(check(&p) == 0, "%s", why); }
static void t_check_abi(void) {
    NxgluePort p = tp_port();
    p.abi = NXGLUE_ABI + 1;
    CHECK(check(&p) && strstr(why, "NXGLUE_ABI"));
    p.abi = 0;
    CHECK(check(&p));
}
static void t_check_short(void) {
    NxgluePort p = tp_port();
    p.size = (uint32_t)offsetof(NxgluePort, hooks);
    CHECK(check(&p) && strstr(why, "shorter"));
    CHECK(nxglue_port_check(NULL, NULL, why, sizeof why));
}
static void t_check_link(void) {
    NxgluePort p = tp_port();
    NxgluePortLink l = tp_link();
    l.abi = 99;
    CHECK(nxglue_port_check(&p, &l, why, sizeof why) && strstr(why, "instantiation header"));
    l = tp_link();
    l.entry_args = NULL;
    CHECK(nxglue_port_check(&p, &l, why, sizeof why));
}
static void t_check_required(void) {
    NxgluePort p = tp_port();
    p.names.log_name = NULL;
    CHECK(check(&p) && strstr(why, "names"));
    p = tp_port();
    NxgluePortLink nl = tp_link();
    nl.gfxhost_default = NULL;   // r2: needs the header's default host table
    CHECK(nxglue_port_check(&p, &nl, why, sizeof why) && strstr(why, "default host table"));
    p = tp_port();
    p.rt.abi = NXGLUE_ABI + 1;
    CHECK(check(&p) && strstr(why, "profile"));
}

// ---- rtld (proposal section 1b: the 14 ports' orders of 11-22)
static void plan(const NxgluePort *p, uint32_t nargs, char *out, size_t n) {
    NxgluePortRtldPlan r;
    nxglue_port_rtld_plan(p, nargs, &r);
    size_t at = 0;
    at += (size_t)snprintf(out + at, n - at, "x2:");
    for (uint32_t i = 0; i < r.n2; i++) at += (size_t)snprintf(out + at, n - at, "%s%s", i ? "," : "", r.x2[i]);
    at += (size_t)snprintf(out + at, n - at, " x3:");
    for (uint32_t i = 0; i < r.n3; i++) at += (size_t)snprintf(out + at, n - at, "%s%s", i ? "," : "", r.x3[i]);
    snprintf(out + at, n - at, " x4:%s", r.fini ? "fini" : "-");
}
static void t_rtld_auto_4(void) {   // an older-SDK port: main + sdk, 4 args
    NxgluePort p = tp_port();
    p.rt.entry_nargs = 4;
    char s[200];
    plan(&p, 4, s, sizeof s);
    CHECK_STR(s, "x2:sdk x3:main x4:-");
}
static void t_rtld_auto_4_subsdk(void) {   // a module_alias port: main, subsdk0 (optional), sdk (a module_alias: its init is skipped)
    static const NxrtModuleSpec m[] = {{"main", 1, 0, 0}, {"subsdk0", 2, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", 3, 0, 0}};
    NxgluePort p = tp_port();
    p.rt.modules = m, p.rt.nmodules = 3, p.rt.entry_nargs = 4;
    char s[200];
    plan(&p, 4, s, sizeof s);
    CHECK_STR(s, "x2:sdk x3:subsdk0,main x4:-");
}
static void t_rtld_auto_5_a64(void) {   // typical A64 ports: x2 nothing, x3 sdk then main, x4 fini
    NxgluePort p = tp_port();
    char s[200];
    plan(&p, 5, s, sizeof s);
    CHECK_STR(s, "x2: x3:sdk,main x4:fini");
}
static void t_rtld_auto_5_a32(void) {   // an A32 port: main, subsdk0, subsdk1, sdk; x2 sdk, x3 subsdk0, subsdk1, main, x4 fini
    static const NxrtModuleSpec m[] = {{"main", 1, 0, 0}, {"subsdk0", 2, 0, 0}, {"subsdk1", 3, 0, 0}, {"sdk", 4, 0, 0}};
    NxgluePort p = tp_port();
    p.rt.modules = m, p.rt.nmodules = 4, p.rt.guest_bits = 32;
    char s[200];
    plan(&p, 5, s, sizeof s);
    CHECK_STR(s, "x2:sdk x3:subsdk0,subsdk1,main x4:fini");
}
static void t_rtld_no_sdk(void) {
    static const NxrtModuleSpec m[] = {{"main", 1, 0, 0}};
    NxgluePort p = tp_port();
    p.rt.modules = m, p.rt.nmodules = 1;
    char s[200];
    plan(&p, 4, s, sizeof s);
    CHECK_STR(s, "x2: x3:main x4:-");
}

// ---- the setup's facts (D5): no second copy of title id, build ids or versions in the port
static void t_facts(void) {
    static const NxrtModuleSpec m[] = {{"main", 1, 0, 0}, {"subsdk0", 2, NXRT_MODSPEC_OPTIONAL, 0},
                                       {"subsdk1", 3, NXRT_MODSPEC_ONLY_IF_LIFTED, 0}, {"sdk", 4, 0, 0}};
    NxgluePort p = tp_port();
    p.rt.modules = m, p.rt.nmodules = 4;
    NxgluePortSetupFacts f;
    nxglue_port_setup_facts(&p, false, &f);
    CHECK_STR(f.title_id, "0100ABCD00005000");
    CHECK_EQ(f.n_builds, 1);   // (the NXRT_BUILD_DEV row only with DEV_VERSIONS)
    CHECK(!memcmp(f.build_ids[0], tp_builds[0].id, 8));
    CHECK_STR(f.versions[0], "1.1.0");
    CHECK_STR(f.parts[0], "sdk");
    CHECK(f.parts[1] == NULL);
    nxglue_port_setup_facts(&p, true, &f);
    CHECK_EQ(f.n_builds, 2);
    CHECK_STR(f.versions[1], "1.2.0");
    CHECK(!memcmp(f.build_ids[1], tp_builds[1].id, 8));
}
static void t_mods_note(void) {
    NxgluePort p = tp_port();
    CHECK_STR(nxglue_port_mods_note(&p), nxglue_port_mods_note_default);
    CHECK(!strstr(nxglue_port_mods_note_default, "1.3.0"));
    p.mods_note = "own";
    CHECK_STR(nxglue_port_mods_note(&p), "own");
}
static void t_work_buffer(void) {
    NxgluePort p = tp_port();
    CHECK_EQ(nxglue_port_work_buffer(&p, NULL), 0x200000);
    CHECK_EQ(nxglue_port_work_buffer(&p, ""), 0x200000);
    CHECK_EQ(nxglue_port_work_buffer(&p, "0x10000"), 0x10000);
    CHECK_EQ(nxglue_port_work_buffer(&p, "65536"), 65536);
    CHECK_EQ(nxglue_port_work_buffer(&p, "abc"), 0x200000);
    CHECK_EQ(nxglue_port_work_buffer(&p, "0"), 0x200000);
    p.audren_work_buffer = 0;
    CHECK_EQ(nxglue_port_work_buffer(&p, NULL), 0);   // (0: audio-host's default)
}

// the kernel personality (CONTRACTS core/port 6.8): checked here, handed to nxrt_personality_set at start
static void sv_fn(uint64_t *x, uint32_t imm, uint64_t pc) { (void)x; (void)imm; (void)pc; }
static void t_check_kernel(void) {
    static const NxrtSvcFn fns[2] = {sv_fn, sv_fn};
    NxrtPersonality k = {.size = sizeof k, .abi = NXGLUE_ABI, .name = "t", .fns = fns, .nfns = 2, .gate_cores = 2};
    NxgluePort p = tp_port();
    p.kernel = &k;
    CHECKF(check(&p) == 0, "%s", why);
    k.abi = 0;
    CHECK(check(&p) && strstr(why, "kernel"));
    k.abi = NXGLUE_ABI; k.nfns = 300;
    CHECK(check(&p) && strstr(why, "kernel"));
    k.nfns = 2; k.fns = NULL;
    CHECK(check(&p) && strstr(why, "kernel"));
    k.fns = fns; k.gate_cores = 9;
    CHECK(check(&p) && strstr(why, "kernel"));
    p.kernel = NULL;
    CHECKF(check(&p) == 0, "%s", why);
}

static const th_case cases[] = {
    TH_CASE(t_check_ok, "CONTRACTS core/port 1"), TH_CASE(t_check_abi, "CONTRACTS core/port 1"),
    TH_CASE(t_check_short, "CONTRACTS core/port 1"), TH_CASE(t_check_link, "CONTRACTS core/port 1"),
    TH_CASE(t_check_required, "CONTRACTS core/port 2"),
    TH_CASE(t_rtld_auto_4, "CONTRACTS core/port 4 (D7)"), TH_CASE(t_rtld_auto_4_subsdk, "CONTRACTS core/port 4 (D7)"),
    TH_CASE(t_rtld_auto_5_a64, "CONTRACTS core/port 4 (D7)"), TH_CASE(t_rtld_auto_5_a32, "CONTRACTS core/port 4 (D7)"),
    TH_CASE(t_rtld_no_sdk, "CONTRACTS core/port 4"),
    TH_CASE(t_facts, "CONTRACTS core/port 5 (D5)"), TH_CASE(t_mods_note, "CONTRACTS core/port 6 (D8)"),
    TH_CASE(t_work_buffer, "CONTRACTS core/port 6 (D9)"),
    TH_CASE(t_check_kernel, "CONTRACTS core/port 6.8"),
};
TH_MAIN(cases)
