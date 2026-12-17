// B2: the settings snapshot. Validation and limits at create, no getenv for settings, the lookup order
// (snapshot -> device policy -> default) through gfxhost_setting_get, and the port-side helpers
// gfxhost_util_settings_from_env and gfxhost_util_default_cache_root.
// (B2: no getenv), N3.5, F5.9; CONTRACTS §1.2 (E_INVALID, E_LIMIT, setting_get, the B2 policy
// knob NXGLUE_DEBUG_FEATURE=cb_vec4), §6 (settings);
// (driver-env key, GFXHOST_CACHE_RESET) (gfxhost_util); include/gfxhost_util.h.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "gfxhost_util.h"
#include "../../src/nvn/nxglue_debug.h"

#include <sys/mman.h>
extern char **environ;

// ---- getenv interposition: this executable's getenv replaces libc's for the statically linked library (and
// for shared libraries that import it). It records GFXHOST_* lookups and every lookup made between create's return
// and destroy's call, counting only calls from this executable (the library is linked into it), so the Vulkan
// loader's own lookups (HOME, XDG_*: layer and ICD search) don't count. It answers from environ itself.
#include <dlfcn.h>
static const int g_anchor = 1;   // a data object of this executable (the library is linked in statically: b2.mk)
static int from_this_object(const void *ret) {
    Dl_info a, b;
    if (!dladdr(ret, &a) || !dladdr(&g_anchor, &b)) return 1;   // unknown: count it
    return a.dli_fbase == b.dli_fbase;
}
static int g_phase;               // 0 not recording, 1 inside create, 2 between create and destroy, 3 in destroy
static unsigned g_gfxhost_lookups;  // getenv("GFXHOST_...") in any recording phase
static unsigned g_between_lookups;
static char g_first_name[128];
static unsigned g_cache_env;      // getenv("XDG_CACHE_HOME" / "HOME") in any recording phase
char *getenv(const char *name) {
    int ours = g_phase && from_this_object(__builtin_return_address(0));
    if (ours && (strcmp(name, "XDG_CACHE_HOME") == 0 || strcmp(name, "HOME") == 0)) g_cache_env++;
    if (ours) {
        if (strncmp(name, "GFXHOST_", 8) == 0) {
            if (!g_gfxhost_lookups) snprintf(g_first_name, sizeof g_first_name, "%s", name);
            g_gfxhost_lookups++;
        }
        if (g_phase == 2) {
            if (!g_between_lookups && !g_gfxhost_lookups) snprintf(g_first_name, sizeof g_first_name, "%s", name);
            g_between_lookups++;
        }
    }
    size_t l = strlen(name);
    for (char **e = environ; e && *e; e++)
        if (strncmp(*e, name, l) == 0 && (*e)[l] == '=') return *e + l + 1;
    return NULL;
}

static GfxhostSetting setting(const char *k, const char *v) {
    GfxhostSetting s;
    memset(&s, 0, sizeof s);
    s.size = (uint32_t)sizeof s;
    s.key = k;
    s.value = v;
    return s;
}

static void t_setting_key_must_be_gfxhost(void) {   // CONTRACTS §1.2 E_INVALID: a setting key that isn't GFXHOST_*
    const char *bad[] = { "OLDPORT_VK_CB_VEC4", "gfxhost_lower", "B2_OTHER", "", "NVNHOSX_CB_VEC4" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostSetting s[2] = { setting("GFXHOST_B2_FINE", "1"), setting(bad[i], "1") };
        e.cfg.settings = s;
        e.cfg.setting_count = 2;
        b2_create_fails(&e, GFXHOST_E_INVALID);
        CHECK_EQ(b2_tree_count(e.root), 0);
        b2_destroy(&e);
    }
}

static void t_setting_unknown_gfxhost_key_accepted(void) {   // §1.2 rejects only non-GFXHOST_* keys; §0 unknown ignored
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[1] = { setting("GFXHOST_B2_NO_SUCH_KNOB", "whatever") };
    e.cfg.settings = s;
    e.cfg.setting_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_setting_element_size(void) {   // C1: an array element whose size differs from sizeof
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[2] = { setting("GFXHOST_B2_A", "1"), setting("GFXHOST_B2_B", "2") };
    s[1].size = (uint32_t)sizeof s[1] + 8;
    e.cfg.settings = s;
    e.cfg.setting_count = 2;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    s[1].size = (uint32_t)sizeof s[1] - 8;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

static void t_setting_count_limit(void) {   // CONTRACTS §6 settings 1,024 (GFXHOST_MAX_SETTINGS), E_LIMIT at create
    static GfxhostSetting s[GFXHOST_MAX_SETTINGS + 1];
    static char keys[GFXHOST_MAX_SETTINGS + 1][32];
    for (uint32_t i = 0; i <= GFXHOST_MAX_SETTINGS; i++) {
        snprintf(keys[i], sizeof keys[i], "GFXHOST_B2_K%05u", i);
        s[i] = setting(keys[i], "1");
    }
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.settings = s;
    e.cfg.setting_count = GFXHOST_MAX_SETTINGS + 1;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    e.cfg.setting_count = GFXHOST_MAX_SETTINGS;
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_setting_key_value_length_limits(void) {   // §6: key <= 64 bytes, value <= 4,096 bytes
    static char key_ok[GFXHOST_MAX_SETTING_KEY + 1], key_long[GFXHOST_MAX_SETTING_KEY + 2];
    static char val_ok[GFXHOST_MAX_SETTING_VALUE + 1], val_long[GFXHOST_MAX_SETTING_VALUE + 2];
    memset(key_ok, 'K', GFXHOST_MAX_SETTING_KEY);
    memcpy(key_ok, "GFXHOST_", 8);
    memset(key_long, 'K', GFXHOST_MAX_SETTING_KEY + 1);
    memcpy(key_long, "GFXHOST_", 8);
    memset(val_ok, 'v', GFXHOST_MAX_SETTING_VALUE);
    memset(val_long, 'v', GFXHOST_MAX_SETTING_VALUE + 1);
    CHECK_EQ(strlen(key_ok), GFXHOST_MAX_SETTING_KEY);
    {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostSetting s[1] = { setting(key_long, "1") };
        e.cfg.settings = s;
        e.cfg.setting_count = 1;
        b2_create_fails(&e, GFXHOST_E_LIMIT);
        s[0] = setting("GFXHOST_B2_V", val_long);
        b2_create_fails(&e, GFXHOST_E_LIMIT);
        s[0] = setting(key_ok, val_ok);       // both exactly at their limit
        GfxhostInstance *inst = b2_create(&e);
        CHECK(inst != NULL);
        b2_destroy(&e);
    }
}

static void t_setting_duplicate_keys(void) {   // §1.2 r5 E_INVALID: a key given twice (last_error names it)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[3] = { setting("GFXHOST_B2_DUP", "1"), setting("GFXHOST_B2_OTHER", "2"), setting("GFXHOST_B2_DUP", "1") };
    e.cfg.settings = s;
    e.cfg.setting_count = 3;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    CHECKF(strstr(b2_err_text(NULL), "GFXHOST_B2_DUP") != NULL, "last_error \"%s\" doesn't name the key",
           b2_err_text(NULL));
    EXPECT_EQ(b2_tree_count(e.root), 0);
    b2_destroy(&e);
}

static void *g_env_guard;
static size_t g_env_guard_len;
static void env_guard_hit(int sig, siginfo_t *si, void *uc) {
    (void)uc;
    static const char msg[] = "    environ was read after create returned (F5.4: settings come only from the config)\n";
    const char *at = si->si_addr, *g = g_env_guard;
    if (at >= g && at < g + g_env_guard_len) {
        if (write(1, msg, sizeof msg - 1) < 0) {}
        _exit(TH_EXIT_FAIL);
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

// F5.4: the library reads no setting with getenv. With GFXHOST_* variables in the environment, no GFXHOST_* name is
// looked up at all (the one exception, the GFXHOST_DRIVER_ENV_V1 names, are driver variables: lists
// PAN_*, TU_DEBUG, MESA_*, *_DEBUG, RADV_PERFTEST), and nothing is looked up after create returns.
static void t_no_getenv_for_settings(void) {   // F5.4; CONTRACTS §1.2 Post (driver env read once, in create)
    setenv("GFXHOST_CACHE_RESET", "1", 1);
    setenv("GFXHOST_VALIDATE", "1", 1);
    setenv("GFXHOST_B2_FROM_ENV", "1", 1);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = NULL;
    g_phase = 1;
    GfxhostResult r = gfxhost_create(&e.cfg, &inst);
    g_phase = 2;
    CHECKF(r == GFXHOST_OK && inst, "create returned %s", b2_code_name(r));
    e.inst = inst;
    // A walk of environ is invisible to the getenv count. Between create and destroy environ points to an
    // unreadable page, so a library call that walks it faults here (driver_env.c walks it inside create only).
    char **saved_env = environ;
    size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    g_env_guard_len = pg;
    g_env_guard = mmap(NULL, pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(g_env_guard != MAP_FAILED);
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = env_guard_hit;
    sa.sa_flags = SA_SIGINFO;
    sigaction(SIGSEGV, &sa, &old);
    environ = (char **)g_env_guard;
    GfxhostCacheState cs = { .size = sizeof cs };
    (void)gfxhost_cache_state(inst, &cs);
    GfxhostPacing pc = { .size = sizeof pc, .policy = GFXHOST_PACE_TRUTHFUL };
    (void)gfxhost_pacing_set(inst, &pc);
    (void)gfxhost_device_state(inst);
    char v[GFXHOST_MAX_SETTING_VALUE + 1];
    (void)gfxhost_setting_get(inst, "GFXHOST_B2_FROM_ENV", v, sizeof v, NULL);
    (void)gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", v, sizeof v, NULL);
    (void)gfxhost_prep_add(inst, NULL, 0, GFXHOST_PREP_LAST);   // the B2 prep_add (§1.12)
    (void)gfxhost_run_jobs(inst, 0);
    environ = saved_env;
    sigaction(SIGSEGV, &old, NULL);
    munmap(g_env_guard, pg);
    unsigned between = g_between_lookups;
    g_phase = 3;
    b2_destroy(&e);
    g_phase = 0;
    CHECKF(g_gfxhost_lookups == 0, "getenv(\"%s\") and %u more GFXHOST_* lookups (F5.4)", g_first_name,
           g_gfxhost_lookups - 1);
    CHECKF(between == 0, "%u getenv calls after create returned (first: %s); the driver env is read once, in create",
           between, g_first_name);
}

// GFXHOST_CACHE_RESET=1 (CONTRACTS §2.5 r6): clears this game's caches only (its per-game folder, its pipeline file,
// the SPIR-V entries its seen list names), at create for a config id; other games and pipelines-_noid.bin are
// untouched. Its effect is B3 (§1.12 r6: in B2 it is only stored, visible through gfxhost_setting_get). The seen list
// is written by hand in the §2.5 r7 format ("a test may write a seen list by hand to name SPIR-V entries").
#define RESET_KEY_OWN    "b2000000000000000000000000000001"   // listed by this game only
#define RESET_KEY_OTHER  "c3000000000000000000000000000002"   // listed by the other game only
#define RESET_KEY_LOOSE  "d4000000000000000000000000000003"   // listed by no one
typedef struct ResetFiles {
    char own_dir[GFXHOST_CACHE_PATH_MAX], own_pso[GFXHOST_CACHE_PATH_MAX], other[GFXHOST_CACHE_PATH_MAX + 64];
    char noid[GFXHOST_CACHE_PATH_MAX + 64], spv_own[GFXHOST_CACHE_PATH_MAX + 64], spv_other[GFXHOST_CACHE_PATH_MAX + 64];
    char spv_loose[GFXHOST_CACHE_PATH_MAX + 64];
} ResetFiles;
static void spv_path(char *out, size_t n, const char *root, const char *key) {
    snprintf(out, n, "%s/v%u/spirv/%.2s/%s.spv", root, GFXHOST_CACHE_FORMAT, key, key);
}
static void place_game_files(B2Env *e, ResetFiles *f) {
    e->cfg.game_id_len = 1;
    e->cfg.game_id[0] = 0xB2;
    // a first create without the reset gives this game's folder and pipeline-file paths (§3 cache_state)
    GfxhostInstance *inst = b2_create(e);
    GfxhostCacheState cs;
    memset(&cs, 0, sizeof cs);
    cs.size = sizeof cs;
    CHECK_RES(gfxhost_cache_state(inst, &cs), GFXHOST_OK);
    snprintf(f->own_dir, sizeof f->own_dir, "%s", cs.game_dir);
    snprintf(f->own_pso, sizeof f->own_pso, "%s", cs.pipeline_file);
    b2_destroy(e);
    char p[GFXHOST_CACHE_PATH_MAX + 16];
    snprintf(p, sizeof p, "%s/seen.txt", f->own_dir);
    char text[512];
    snprintf(text, sizeof text, "gfxhost-seen %u\nfs 3f2a9c0011d4e5b6 0x5 %s\n", GFXHOST_CACHE_FORMAT, RESET_KEY_OWN);
    b2_write_file(p, text);
    b2_write_file(f->own_pso, "pso");
    snprintf(f->other, sizeof f->other, "%s/v%u/games/id-c3/seen.txt", e->root, GFXHOST_CACHE_FORMAT);
    snprintf(text, sizeof text, "gfxhost-seen %u\nvs 00000000000000c3 0x0 %s\n", GFXHOST_CACHE_FORMAT, RESET_KEY_OTHER);
    b2_write_file(f->other, text);
    snprintf(f->noid, sizeof f->noid, "%s/v%u/driver/b2-driver/pipelines-_noid.bin", e->root, GFXHOST_CACHE_FORMAT);
    b2_write_file(f->noid, "noid");
    spv_path(f->spv_own, sizeof f->spv_own, e->root, RESET_KEY_OWN);
    spv_path(f->spv_other, sizeof f->spv_other, e->root, RESET_KEY_OTHER);
    spv_path(f->spv_loose, sizeof f->spv_loose, e->root, RESET_KEY_LOOSE);
    b2_write_file(f->spv_own, "spv");
    b2_write_file(f->spv_other, "spv");
    b2_write_file(f->spv_loose, "spv");
}
static void t_setting_from_snapshot_applies(void) {   // §2.5 r6/r7 GFXHOST_CACHE_RESET from the snapshot; F5.4
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    ResetFiles f;
    place_game_files(&e, &f);
    GfxhostSetting s[1] = { setting("GFXHOST_CACHE_RESET", "1") };
    e.cfg.settings = s;
    e.cfg.setting_count = 1;
    b2_create(&e);
    char p[GFXHOST_CACHE_PATH_MAX + 16];
    snprintf(p, sizeof p, "%s/seen.txt", f.own_dir);
    CHECKF(!b2_exists(p), "GFXHOST_CACHE_RESET=1 left this game's %s", p);
    EXPECT(!b2_exists(f.own_pso));                        // this game's pipeline file
    EXPECT(!b2_exists(f.spv_own));                        // the SPIR-V entry its seen list names
    EXPECT(b2_exists(f.spv_other));                       // another game's entry
    EXPECT(b2_exists(f.spv_loose));                       // an entry no seen list names
    EXPECT(b2_exists(f.other));                           // other games untouched
    EXPECT(b2_exists(f.noid));                            // _noid never touched
    b2_destroy(&e);
    b2_rmrf(e.root);
}
static void t_setting_from_environment_ignored(void) {   // F5.4: no setting from environ
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    ResetFiles f;
    place_game_files(&e, &f);
    setenv("GFXHOST_CACHE_RESET", "1", 1);
    b2_create(&e);
    CHECKF(b2_exists(f.own_pso) && b2_exists(f.spv_own),
           "GFXHOST_CACHE_RESET=1 in the environment (not the snapshot) cleared the game's caches");
    b2_destroy(&e);
    b2_rmrf(e.root);
}
static void t_cache_reset_stored(void) {   // §1.12 r6: GFXHOST_CACHE_RESET is stored, visible through setting_get
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[1] = { setting("GFXHOST_CACHE_RESET", "1") };
    e.cfg.settings = s;
    e.cfg.setting_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    char buf[8];
    uint32_t src = 0;
    CHECK_RES(gfxhost_setting_get(inst, "GFXHOST_CACHE_RESET", buf, sizeof buf, &src), GFXHOST_OK);
    EXPECT_STR(buf, "1");
    EXPECT_EQ(src, GFXHOST_SETTING_FROM_SNAPSHOT);
    b2_destroy(&e);
}

// ---- gfxhost_setting_get (CONTRACTS §1.2 r5) and the B2 policy knob NXGLUE_DEBUG_FEATURE=cb_vec4: "1" on LIBMALI (POLICY),
// "0" core default elsewhere (DEFAULT); a snapshot entry wins on either (SNAPSHOT)
static GfxhostInstance *knob_inst(B2Env *e, uint32_t devclass, const char *snapshot_value) {
    static GfxhostSetting s[1];
    b2_env_init(e, B2_SYNC);
    e->test.force_device_class = devclass;
    if (snapshot_value) {
        s[0] = setting("NXGLUE_DEBUG_FEATURE:cb_vec4", snapshot_value);
        e->cfg.settings = s;
        e->cfg.setting_count = 1;
    }
    return b2_create(e);
}
static void expect_knob(GfxhostInstance *inst, const char *key, const char *want, uint32_t want_source) {
    char buf[GFXHOST_MAX_SETTING_VALUE + 1];
    memset(buf, 'z', sizeof buf);
    uint32_t src = 0xB2;
    b2_leave_error();
    CHECK_RES(gfxhost_setting_get(inst, key, buf, sizeof buf, &src), GFXHOST_OK);
    EXPECT_EQ(b2_err_len(inst), 0);                        // §0: success clears the last error
    EXPECT_STR(buf, want);
    EXPECT_EQ(src, want_source);
}
static void t_setting_lookup_device_policy_default(void) {   // §1.2 B2 policy knob; F5.4, N3.5
    B2Env e;
    GfxhostInstance *inst = knob_inst(&e, GFXHOST_DEVCLASS_LIBMALI, NULL);
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "1", GFXHOST_SETTING_FROM_POLICY);
    b2_destroy(&e);
    inst = knob_inst(&e, GFXHOST_DEVCLASS_SOFTWARE, NULL);
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_DEFAULT);
    b2_destroy(&e);
    inst = knob_inst(&e, 0, NULL);                         // detect: lavapipe is SOFTWARE (§4)
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_DEFAULT);
    b2_destroy(&e);
}
static void t_setting_get_other_classes(void) {   // §1.2: "no other class sets it"
    const uint32_t cls[] = { GFXHOST_DEVCLASS_PANVK, GFXHOST_DEVCLASS_TURNIP, GFXHOST_DEVCLASS_QCOM, GFXHOST_DEVCLASS_DESKTOP };
    for (int i = 0; i < 4; i++) {
        B2Env e;
        GfxhostInstance *inst = knob_inst(&e, cls[i], NULL);
        expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_DEFAULT);
        b2_destroy(&e);
    }
}
// ---- the device-policy rows of r12 (CONTRACTS §1.2 "Device-policy rows"): per forced class, the
// class row's value from POLICY, or the core default from DEFAULT; the feature floor follows the real device, which
// in CI is lavapipe: it has every row's feature except subgroup operations in the vertex stage (§4)
enum { DC_N = 8 };
typedef struct PolicyRow {
    const char *key, *def, *fallback;
    const char *row[DC_N];             // by GFXHOST_DEVCLASS_*; NULL: the class sets none
    int lavapipe_has;                  // the CI device has the row's feature
} PolicyRow;
static const PolicyRow g_rows[] = {
    { "GFXHOST_COND_RENDER", "gpu", "cpu", { [GFXHOST_DEVCLASS_LIBMALI] = "cpu", [GFXHOST_DEVCLASS_APPLE] = "cpu" }, 1 },
    { "GFXHOST_TIMESTAMP_SOURCE", "gpu", "host", { [GFXHOST_DEVCLASS_TURNIP] = "host" }, 1 },
    { "GFXHOST_GEOMETRY", "native", "emulate", { [GFXHOST_DEVCLASS_PANVK] = "emulate", [GFXHOST_DEVCLASS_APPLE] = "emulate" }, 1 },
    { "GFXHOST_DUAL_SRC_BLEND", "native", "emulate", { 0 }, 1 },
    { "GFXHOST_COMPRESSED_ALIAS", "view", "decode", { 0 }, 1 },
    { "GFXHOST_VS_BALLOT", "native", "emulate",
      { [GFXHOST_DEVCLASS_LIBMALI] = "emulate", [GFXHOST_DEVCLASS_PANVK] = "emulate", [GFXHOST_DEVCLASS_QCOM] = "emulate",
        [GFXHOST_DEVCLASS_SOFTWARE] = "emulate" }, 0 },
    // the floor is a Mesa driver, which lavapipe is
    { "NXGLUE_DEBUG_FEATURE:varying_compact", "0", "0",
      { [GFXHOST_DEVCLASS_DESKTOP] = "1", [GFXHOST_DEVCLASS_PANVK] = "1", [GFXHOST_DEVCLASS_TURNIP] = "1",
        [GFXHOST_DEVCLASS_SOFTWARE] = "1" }, 1 },
    // (B3 sparse) opt-in: no class row; lavapipe has sparse binding and device addresses
    { "GFXHOST_GUEST_LAYOUT", "chunks", "chunks", { 0 }, 1 },
    { "GFXHOST_GUEST_CHUNK_MB", "4", "4", { 0 }, 1 },
    // (stage-A core rows) lavapipe has subgroup shuffles in fragment shaders, so QUAD_DERIV keeps its default
    { "NXGLUE_DEBUG_FEATURE:quad_deriv", "0", "1", { 0 }, 1 },
    { "NXGLUE_DEBUG_TUNE:chunk_passes", "8", NULL, { [GFXHOST_DEVCLASS_TURNIP] = "0", [GFXHOST_DEVCLASS_QCOM] = "0" }, 1 },
    { "NXGLUE_DEBUG_FEATURE:cs_fold", "0", NULL,
      { [GFXHOST_DEVCLASS_LIBMALI] = "1", [GFXHOST_DEVCLASS_PANVK] = "1", [GFXHOST_DEVCLASS_TURNIP] = "1",
        [GFXHOST_DEVCLASS_QCOM] = "1" }, 1 },
    { "NXGLUE_DEBUG_FEATURE:feedback_blit", "0", NULL, { [GFXHOST_DEVCLASS_LIBMALI] = "1" }, 1 },
    { "NXGLUE_DEBUG_FEATURE:feedback_skip", "0", NULL, { [GFXHOST_DEVCLASS_LIBMALI] = "1", [GFXHOST_DEVCLASS_TURNIP] = "1" }, 1 },
    // gathers + half a subtexel: Turnip only (the boundary test); no feature floor
    { "NXGLUE_DEBUG_FEATURE:fast_minmax", "0", NULL, { [GFXHOST_DEVCLASS_TURNIP] = "1" }, 1 },
    { "NXGLUE_DEBUG_FEATURE:gather_nudge", "0", NULL, { [GFXHOST_DEVCLASS_TURNIP] = "1" }, 1 },
    { "NXGLUE_DEBUG_FEATURE:region_import", "1", NULL, { [GFXHOST_DEVCLASS_PANVK] = "0" }, 1 },
    // dma-heap pools: the census (3) on Arm's driver (v0.2.3)
    { "GFXHOST_POOL_DMAHEAP", "0", NULL, { [GFXHOST_DEVCLASS_LIBMALI] = "3" }, 1 },
};
static void t_setting_policy_rows_per_class(void) {   // §1.2 r12 device-policy rows; §4 forced device class
    for (uint32_t c = GFXHOST_DEVCLASS_DESKTOP; c <= GFXHOST_DEVCLASS_QCOM; c++) {
        B2Env e;
        GfxhostInstance *inst = knob_inst(&e, c, NULL);
        for (size_t i = 0; i < sizeof g_rows / sizeof g_rows[0]; i++) {
            const PolicyRow *r = &g_rows[i];
            const char *want = r->row[c];
            uint32_t src = want ? GFXHOST_SETTING_FROM_POLICY : GFXHOST_SETTING_FROM_DEFAULT;
            if (!r->lavapipe_has && strcmp(want ? want : r->def, r->fallback) != 0)
                want = r->fallback, src = GFXHOST_SETTING_FROM_POLICY;   // the feature floor
            if (!want) want = r->def;
            char buf[32];
            uint32_t got = 0;
            CHECK_RES(gfxhost_setting_get(inst, r->key, buf, sizeof buf, &got), GFXHOST_OK);
            CHECKF(strcmp(buf, want) == 0 && got == src, "class %u %s: \"%s\" from %u, want \"%s\" from %u", c, r->key, buf,
                   got, want, src);
        }
        b2_destroy(&e);
    }
}
static void t_setting_policy_rows_snapshot_wins(void) {   // §1.2: the snapshot wins over a policy row
    static GfxhostSetting s[2];
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.test.force_device_class = GFXHOST_DEVCLASS_LIBMALI;
    s[0] = setting("GFXHOST_COND_RENDER", "gpu");
    s[1] = setting("GFXHOST_VS_BALLOT", "native");
    e.cfg.settings = s;
    e.cfg.setting_count = 2;
    GfxhostInstance *inst = b2_create(&e);
    expect_knob(inst, "GFXHOST_COND_RENDER", "gpu", GFXHOST_SETTING_FROM_SNAPSHOT);
    expect_knob(inst, "GFXHOST_VS_BALLOT", "native", GFXHOST_SETTING_FROM_SNAPSHOT);   // the floor doesn't apply
    expect_knob(inst, "GFXHOST_GEOMETRY", "native", GFXHOST_SETTING_FROM_DEFAULT);
    b2_destroy(&e);
}
static void t_setting_get_snapshot_over_policy(void) {   // §1.2: a snapshot NXGLUE_DEBUG_FEATURE=cb_vec4=0 gives "0" from SNAPSHOT
    B2Env e;
    GfxhostInstance *inst = knob_inst(&e, GFXHOST_DEVCLASS_LIBMALI, "0");
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_SNAPSHOT);
    b2_destroy(&e);
    inst = knob_inst(&e, GFXHOST_DEVCLASS_SOFTWARE, "0");
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_SNAPSHOT);
    b2_destroy(&e);
}
static void t_setting_get_environment_ignored(void) {   // F5.4: the environment is not a lookup step
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:cb_vec4", "1");
    setenv("GFXHOST_B2_ENV_ONLY", "1", 1);
    // nor through an old name: the port maps those into the snapshot (F5.4 "the port maps old names"), the core
    // never looks them up (an environ walk would see them without a getenv call)
    setenv("OLDPORT_VK_CB_VEC4", "1", 1);
    setenv("OLDPORT_CB_VEC4", "1", 1);
    setenv("OLDPORT_VK_B2_ENV_ONLY", "1", 1);
    B2Env e;
    GfxhostInstance *inst = knob_inst(&e, GFXHOST_DEVCLASS_SOFTWARE, NULL);
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_DEFAULT);
    char buf[64];
    EXPECT_RES(gfxhost_setting_get(inst, "GFXHOST_B2_ENV_ONLY", buf, sizeof buf, NULL), GFXHOST_E_NOT_FOUND);
    b2_destroy(&e);
}
static void t_setting_get_unknown_snapshot_key(void) {   // §1.2: a snapshot key the library doesn't know: as given
    static char big[GFXHOST_MAX_SETTING_VALUE + 1];
    memset(big, 'v', GFXHOST_MAX_SETTING_VALUE);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[2] = { setting("GFXHOST_B2_NO_SUCH_KNOB", "Hello, B2"), setting("GFXHOST_B2_BIG", big) };
    e.cfg.settings = s;
    e.cfg.setting_count = 2;
    GfxhostInstance *inst = b2_create(&e);
    s[0].value = "changed";                                // the snapshot is fixed at create
    expect_knob(inst, "GFXHOST_B2_NO_SUCH_KNOB", "Hello, B2", GFXHOST_SETTING_FROM_SNAPSHOT);
    expect_knob(inst, "GFXHOST_B2_BIG", big, GFXHOST_SETTING_FROM_SNAPSHOT);   // MAX_SETTING_VALUE + 1 always fits
    b2_destroy(&e);
}
static void t_setting_get_not_found(void) {   // §1.2 E_NOT_FOUND: neither a knob nor a snapshot key
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    char buf[32];
    memset(buf, 'z', sizeof buf);
    uint32_t src = 0xB2;
    EXPECT_RES(gfxhost_setting_get(inst, "GFXHOST_B2_NOWHERE", buf, sizeof buf, &src), GFXHOST_E_NOT_FOUND);
    EXPECT(b2_err_len(inst) > 0);
    EXPECT_RES(gfxhost_setting_get(inst, "PATH", buf, sizeof buf, &src), GFXHOST_E_NOT_FOUND);
    b2_destroy(&e);
}
static void t_setting_get_limit(void) {   // §1.2 E_LIMIT: n < length + 1, buf gets ""
    B2Env e;
    GfxhostInstance *inst = knob_inst(&e, GFXHOST_DEVCLASS_LIBMALI, NULL);   // value "1": length 1
    char buf[8];
    memset(buf, 'z', sizeof buf);
    EXPECT_RES(gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", buf, 1, NULL), GFXHOST_E_LIMIT);
    EXPECT_EQ(buf[0], 0);
    EXPECT(b2_err_len(inst) > 0);
    memset(buf, 'z', sizeof buf);
    EXPECT_RES(gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", buf, 2, NULL), GFXHOST_OK);   // exactly fits
    EXPECT_STR(buf, "1");
    b2_destroy(&e);
}
static void t_setting_get_null_source(void) {   // §1.2: source may be NULL
    B2Env e;
    GfxhostInstance *inst = knob_inst(&e, GFXHOST_DEVCLASS_SOFTWARE, NULL);
    char buf[8];
    EXPECT_RES(gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", buf, sizeof buf, NULL), GFXHOST_OK);
    EXPECT_STR(buf, "0");
    b2_destroy(&e);
}
static void t_setting_get_invalid(void) {   // §1.2 C1: key and buf non-NULL; inst NULL
    char buf[8];
    EXPECT_RES(gfxhost_setting_get(NULL, "NXGLUE_DEBUG_FEATURE:cb_vec4", buf, sizeof buf, NULL), GFXHOST_E_INVALID);
    B2Env e;
    GfxhostInstance *inst = knob_inst(&e, GFXHOST_DEVCLASS_SOFTWARE, NULL);
    EXPECT_RES(gfxhost_setting_get(inst, NULL, buf, sizeof buf, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", NULL, 8, NULL), GFXHOST_E_INVALID);
    b2_destroy(&e);
}
static void t_setting_get_wrong_lane(void) {   // §1.2 lanes P, R: E_WRONG_LANE from I / W
    B3_TEST("lane callbacks run only from B3; the worker-lane call is in t_lanes t_worker_lane_result_calls");
}

static void t_device_policy_row(void) {   // CONTRACTS §4 (forced device class / tier), §1.4 caps;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCaps caps = { .size = sizeof caps };
    CHECK_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    EXPECT_EQ(caps.device_class, GFXHOST_DEVCLASS_SOFTWARE);     // lavapipe is the CI device (§4)
    EXPECT(caps.perf_tier >= GFXHOST_TIER_LOW && caps.perf_tier <= GFXHOST_TIER_HIGH);
    b2_destroy(&e);
    B2Env f;
    b2_env_init(&f, B2_SYNC);
    f.test.force_device_class = GFXHOST_DEVCLASS_LIBMALI;
    f.test.force_perf_tier = GFXHOST_TIER_HIGH;
    inst = b2_create(&f);
    GfxhostCaps c2 = { .size = sizeof c2 };
    CHECK_RES(gfxhost_caps(inst, &c2), GFXHOST_OK);
    EXPECT_EQ(c2.device_class, GFXHOST_DEVCLASS_LIBMALI);
    EXPECT_EQ(c2.perf_tier, GFXHOST_TIER_HIGH);
    b2_destroy(&f);
}

// ---- setting origins (CONTRACTS §1.2 r12)
static GfxhostSetting setting_o(const char *k, const char *v, uint32_t origin) {
    GfxhostSetting s = setting(k, v);
    s.origin = origin;
    return s;
}
static void t_setting_origin_port_knob_refused(void) {   // §1.2 r12 E_INVALID: a port default for a library knob
    const char *knobs[] = { "NXGLUE_DEBUG_FEATURE:cb_vec4", "GFXHOST_COND_RENDER", "GFXHOST_VS_BALLOT", "GFXHOST_CACHE_RESET" };
    for (size_t i = 0; i < sizeof knobs / sizeof knobs[0]; i++) {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        GfxhostSetting s[2] = { setting("GFXHOST_B2_FINE", "1"), setting_o(knobs[i], "1", GFXHOST_SETTING_ORIGIN_PORT) };
        e.cfg.settings = s;
        e.cfg.setting_count = 2;
        b2_create_fails(&e, GFXHOST_E_INVALID);
        EXPECT(strstr(b2_err_text(NULL), knobs[i]) != NULL);   // last_error names the key
        CHECK_EQ(b2_tree_count(e.root), 0);
        b2_destroy(&e);
    }
}
static void t_setting_origin_unknown_refused(void) {   // §0 unknown values are refused; §1.2 r12
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[1] = { setting_o("GFXHOST_B2_FINE", "1", 2) };
    e.cfg.settings = s;
    e.cfg.setting_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}
static void t_setting_origin_reported(void) {   // §1.2 r12: FROM_PORT for a port-origin entry, FROM_SNAPSHOT for a user one
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.test.force_device_class = GFXHOST_DEVCLASS_LIBMALI;
    GfxhostSetting s[3] = { setting_o("GFXHOST_B2_PORT_OWN", "30", GFXHOST_SETTING_ORIGIN_PORT),
                            setting_o("GFXHOST_B2_USER_OWN", "60", GFXHOST_SETTING_ORIGIN_USER),
                            setting_o("NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_ORIGIN_USER) };
    e.cfg.settings = s;
    e.cfg.setting_count = 3;
    GfxhostInstance *inst = b2_create(&e);
    expect_knob(inst, "GFXHOST_B2_PORT_OWN", "30", GFXHOST_SETTING_FROM_PORT);
    expect_knob(inst, "GFXHOST_B2_USER_OWN", "60", GFXHOST_SETTING_FROM_SNAPSHOT);
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_SNAPSHOT);   // a user value for a knob is fine
    b2_destroy(&e);
}

// ---- gfxhost_util_settings_merge (gfxhost_util.h r12)
static void t_util_settings_merge(void) {   // user entries first (USER), then the port defaults they don't cover (PORT)
    GfxhostSetting user[2] = { setting_o("GFXHOST_B2_A", "user-a", GFXHOST_SETTING_ORIGIN_PORT),   // origin given: ignored
                               setting("NXGLUE_DEBUG_FEATURE:cb_vec4", "1") };
    GfxhostSetting port[3] = { setting("GFXHOST_B2_A", "port-a"), setting("GFXHOST_B2_B", "port-b"),
                               setting_o("GFXHOST_B2_C", "port-c", GFXHOST_SETTING_ORIGIN_USER) };
    GfxhostSetting *out = NULL;
    uint32_t n = 0;
    CHECK_RES(gfxhost_util_settings_merge(user, 2, port, 3, &out, &n), GFXHOST_OK);
    CHECK_EQ(n, 4);
    const char *keys[] = { "GFXHOST_B2_A", "NXGLUE_DEBUG_FEATURE:cb_vec4", "GFXHOST_B2_B", "GFXHOST_B2_C" };
    const char *vals[] = { "user-a", "1", "port-b", "port-c" };
    const uint32_t org[] = { GFXHOST_SETTING_ORIGIN_USER, GFXHOST_SETTING_ORIGIN_USER, GFXHOST_SETTING_ORIGIN_PORT,
                             GFXHOST_SETTING_ORIGIN_PORT };
    for (uint32_t i = 0; i < 4; i++) {
        EXPECT_STR(out[i].key, keys[i]);
        EXPECT_STR(out[i].value, vals[i]);
        EXPECT_EQ(out[i].origin, org[i]);
        EXPECT_EQ(out[i].size, (uint32_t)sizeof out[i]);
        EXPECT(out[i].key != user[0].key && out[i].key != port[1].key);   // copied
    }
    gfxhost_util_settings_free(out, n);
    CHECK_RES(gfxhost_util_settings_merge(NULL, 0, NULL, 0, &out, &n), GFXHOST_OK);   // nothing to merge
    EXPECT_EQ(n, 0);
    gfxhost_util_settings_free(out, n);
}
static void t_util_settings_merge_invalid(void) {   // gfxhost_util.h r12 E_INVALID
    GfxhostSetting ok[1] = { setting("GFXHOST_B2_A", "1") };
    GfxhostSetting dup[2] = { setting("GFXHOST_B2_A", "1"), setting("GFXHOST_B2_A", "2") };
    GfxhostSetting nul[1] = { setting("GFXHOST_B2_A", NULL) };
    GfxhostSetting bad[1] = { setting("GFXHOST_B2_A", "1") };
    bad[0].size = 8;
    GfxhostSetting *out = NULL;
    uint32_t n = 0;
    EXPECT_RES(gfxhost_util_settings_merge(ok, 1, ok, 1, NULL, &n), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_merge(ok, 1, ok, 1, &out, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_merge(NULL, 1, ok, 1, &out, &n), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_merge(ok, 1, NULL, 1, &out, &n), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_merge(dup, 2, ok, 1, &out, &n), GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "GFXHOST_B2_A") != NULL);
    EXPECT_RES(gfxhost_util_settings_merge(ok, 1, dup, 2, &out, &n), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_merge(nul, 1, ok, 1, &out, &n), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_merge(ok, 1, bad, 1, &out, &n), GFXHOST_E_INVALID);
}
static void t_util_settings_merge_into_create(void) {   // the merge result is a valid snapshot; a port knob default is refused
    GfxhostSetting port[2] = { setting("GFXHOST_B2_FRAMES", "30"), setting("NXGLUE_DEBUG_FEATURE:cb_vec4", "1") };
    GfxhostSetting user[1] = { setting("NXGLUE_DEBUG_FEATURE:cb_vec4", "0") };
    GfxhostSetting *out = NULL;
    uint32_t n = 0;
    // the user covers the knob: the port's knob default is dropped, create accepts the result
    CHECK_RES(gfxhost_util_settings_merge(user, 1, port, 2, &out, &n), GFXHOST_OK);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.settings = out;
    e.cfg.setting_count = n;
    GfxhostInstance *inst = b2_create(&e);
    expect_knob(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4", "0", GFXHOST_SETTING_FROM_SNAPSHOT);
    expect_knob(inst, "GFXHOST_B2_FRAMES", "30", GFXHOST_SETTING_FROM_PORT);
    b2_destroy(&e);
    gfxhost_util_settings_free(out, n);
    // without the user's value the port default for the knob reaches create, which refuses it
    CHECK_RES(gfxhost_util_settings_merge(NULL, 0, port, 2, &out, &n), GFXHOST_OK);
    B2Env f;
    b2_env_init(&f, B2_SYNC);
    f.cfg.settings = out;
    f.cfg.setting_count = n;
    b2_create_fails(&f, GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "NXGLUE_DEBUG_FEATURE:cb_vec4") != NULL);
    b2_destroy(&f);
    gfxhost_util_settings_free(out, n);
}
static void t_util_settings_from_env_origin(void) {   // gfxhost_util.h r12: the environment is the user's
    setenv("GFXHOST_B2_ENV_ORIGIN", "1", 1);
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    CHECK_RES(gfxhost_util_settings_from_env(NULL, 0, &s, &n), GFXHOST_OK);
    const GfxhostSetting *f = NULL;
    for (uint32_t i = 0; i < n; i++)
        if (strcmp(s[i].key, "GFXHOST_B2_ENV_ORIGIN") == 0) f = &s[i];
    CHECK(f != NULL);
    EXPECT_EQ(f->origin, GFXHOST_SETTING_ORIGIN_USER);
    gfxhost_util_settings_free(s, n);
    unsetenv("GFXHOST_B2_ENV_ORIGIN");
}

// ---- gfxhost_util_settings_from_env (port side; include/gfxhost_util.h)

static const GfxhostSetting *find(const GfxhostSetting *s, uint32_t n, const char *key) {
    for (uint32_t i = 0; i < n; i++)
        if (s[i].key && strcmp(s[i].key, key) == 0) return &s[i];
    return NULL;
}

static void t_util_settings_from_env(void) {   // gfxhost_util.h: only GFXHOST_* names, plus the aliases given; F5.4
    setenv("GFXHOST_B2_UTIL_A", "alpha", 1);
    setenv("B2_NOT_OURS", "x", 1);
    setenv("OLDPORT_VK_B2_OLD", "7", 1);
    GfxhostUtilAlias al = { .size = sizeof al, .old_name = "OLDPORT_VK_B2_OLD", .new_name = "GFXHOST_B2_NEW" };
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    CHECK_RES(gfxhost_util_settings_from_env(&al, 1, &s, &n), GFXHOST_OK);
    CHECK(s != NULL && n >= 2);
    for (uint32_t i = 0; i < n; i++) {
        EXPECT_EQ(s[i].size, sizeof s[i]);
        CHECK(s[i].key != NULL && s[i].value != NULL);
        EXPECT(strncmp(s[i].key, "GFXHOST_", 8) == 0 || nxglue_debug_is_key(s[i].key));
    }
    const GfxhostSetting *a = find(s, n, "GFXHOST_B2_UTIL_A");
    CHECK(a != NULL);
    EXPECT_STR(a->value, "alpha");
    const GfxhostSetting *b = find(s, n, "GFXHOST_B2_NEW");
    CHECK(b != NULL);
    EXPECT_STR(b->value, "7");
    EXPECT(find(s, n, "OLDPORT_VK_B2_OLD") == NULL);
    EXPECT(find(s, n, "B2_NOT_OURS") == NULL);
    EXPECT(find(s, n, "PATH") == NULL);
    gfxhost_util_settings_free(s, n);
}

static void t_util_settings_os_locale(void) {   // UI i18n M1 step 7: NXGLUE_DEBUG_FACT=os_locale from LC_ALL > LC_MESSAGES > LANG
    static const struct { const char *all, *msg, *lang, *own, *want; } c[] = {
        {NULL, NULL, "de_DE.UTF-8", NULL, "de_DE.UTF-8"}, {"fr_FR", "es_ES", "de_DE", NULL, "fr_FR"},
        {"", "es_ES", "de_DE", NULL, "es_ES"}, {NULL, "", "pl_PL", NULL, "pl_PL"}, {NULL, NULL, NULL, NULL, NULL},
        {"", "", "", NULL, NULL}, {"it_IT", NULL, NULL, "nl_NL", "nl_NL"},   // (the name itself set: it wins)
    };
    const char *keep[3] = {getenv("LC_ALL"), getenv("LC_MESSAGES"), getenv("LANG")};
    char *kc[3];
    for (int j = 0; j < 3; j++) kc[j] = keep[j] ? strdup(keep[j]) : NULL;
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++) {
        const char *v[4] = {c[i].all, c[i].msg, c[i].lang, c[i].own};
        static const char *const nm[4] = {"LC_ALL", "LC_MESSAGES", "LANG", "NXGLUE_DEBUG_FACT:os_locale"};
        for (int j = 0; j < 4; j++) { if (j == 3) nxglue_debug_setenv(nm[j], v[j]); else if (v[j]) setenv(nm[j], v[j], 1); else unsetenv(nm[j]); }
        for (int spec = 0; spec < 2; spec++) {
            GfxhostSetting *s = NULL;
            uint32_t n = 0;
            GfxhostUtilEnvSpec sp = { .size = sizeof sp, .flags = GFXHOST_UTIL_ENV_NO_WARN };
            CHECK_RES(spec ? gfxhost_util_settings_from_env_spec(&sp, &s, &n) : gfxhost_util_settings_from_env(NULL, 0, &s, &n), GFXHOST_OK);
            const GfxhostSetting *f = find(s, n, "NXGLUE_DEBUG_FACT:os_locale");
            if (c[i].want) { CHECK(f != NULL); if (f) { EXPECT_STR(f->value, c[i].want); EXPECT_EQ(f->origin, GFXHOST_SETTING_ORIGIN_USER); } }
            else EXPECT(f == NULL);
            gfxhost_util_settings_free(s, n);
        }
    }
    nxglue_debug_setenv("NXGLUE_DEBUG_FACT:os_locale", NULL);
    static const char *const nm3[3] = {"LC_ALL", "LC_MESSAGES", "LANG"};
    for (int j = 0; j < 3; j++) { if (kc[j]) setenv(nm3[j], kc[j], 1); else unsetenv(nm3[j]); free(kc[j]); }
}

static void t_util_settings_bench_uncap(void) {   // CONTRACTS §1.22: NXGLUE_BENCH reaches the snapshot as set
    GfxhostUtilEnvSpec sp = { .size = sizeof sp };
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    setenv("NXGLUE_BENCH", "uncap:500", 1);
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    const GfxhostSetting *a = find(s, n, "NXGLUE_BENCH");
    CHECK(a != NULL);
    EXPECT_STR(a->value, "uncap:500");
    gfxhost_util_settings_free(s, n);
    unsetenv("NXGLUE_BENCH");
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    EXPECT(find(s, n, "NXGLUE_BENCH") == NULL);
    gfxhost_util_settings_free(s, n);
}

static void t_util_settings_usable_in_config(void) {   //: the util result is the config's snapshot
    setenv("GFXHOST_B2_UTIL_B", "1", 1);
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    CHECK_RES(gfxhost_util_settings_from_env(NULL, 0, &s, &n), GFXHOST_OK);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.cfg.settings = s;
    e.cfg.setting_count = n;
    GfxhostInstance *inst = b2_create(&e);
    gfxhost_util_settings_free(s, n);      // copied by create (N4.5): freeing it now is allowed
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    b2_destroy(&e);
}

static void t_util_settings_invalid(void) {   // C1 for the helper: NULL outputs, a bad alias size
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    EXPECT_RES(gfxhost_util_settings_from_env(NULL, 0, NULL, &n), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_from_env(NULL, 0, &s, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_settings_from_env(NULL, 1, &s, &n), GFXHOST_E_INVALID);        // count over its array
    GfxhostUtilAlias al = { .size = 4, .old_name = "A_B2", .new_name = "GFXHOST_B2" };
    EXPECT_RES(gfxhost_util_settings_from_env(&al, 1, &s, &n), GFXHOST_E_INVALID);
    gfxhost_util_settings_free(NULL, 0);   // void: ignored
}

// ---- r15 (CONTRACTS §1.14): the core settings table, port prefixes, user-only settings

static void t_setting_user_only_port_default_refused(void) {   // §1.14 r15: NXGLUE_DEBUG_TEST=whole_heap is user only
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[1] = { setting_o("NXGLUE_DEBUG_TEST:whole_heap", "1", GFXHOST_SETTING_ORIGIN_PORT) };
    e.cfg.settings = s;
    e.cfg.setting_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "NXGLUE_DEBUG_TEST:whole_heap") != NULL);   // last_error names the knob
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);                                          // the user (or a bench) may set it
    GfxhostSetting u[1] = { setting_o("NXGLUE_DEBUG_TEST:whole_heap", "1", GFXHOST_SETTING_ORIGIN_USER) };
    e.cfg.settings = u;
    e.cfg.setting_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    b2_destroy(&e);
}

static void t_util_setting_info(void) {   // gfxhost_util.h r15: the table, in name order, findable
    uint32_t n = 0;
    const GfxhostSettingInfo *t = gfxhost_util_setting_info(&n);
    CHECK(t != NULL && n > 100);
    for (uint32_t i = 0; i < n; i++) {
        EXPECT_EQ(t[i].size, sizeof t[i]);
        EXPECT(strncmp(t[i].name, "GFXHOST_", 8) == 0 || strncmp(t[i].name, "NXGLUE_", 7) == 0);
        CHECK(t[i].type != NULL && t[i].description != NULL);
        if (i) EXPECT(strcmp(t[i - 1].name, t[i].name) < 0);
        EXPECT(gfxhost_util_setting_find(t[i].name) == &t[i]);
    }
    const GfxhostSettingInfo *w = gfxhost_util_setting_find("NXGLUE_DEBUG_TEST:whole_heap");
    CHECK(w != NULL);
    EXPECT_EQ(w->flags & GFXHOST_SETTING_INFO_PORT, 0);
    const GfxhostSettingInfo *m = gfxhost_util_setting_find("NXGLUE_DEBUG_TUNE:mem_cap_mb");
    CHECK(m != NULL);
    EXPECT_EQ(m->flags, 0);                                   // a developer list entry: no port default, no P_VK_ form
    EXPECT(gfxhost_util_setting_find("GFXHOST_NO_SUCH_B2") == NULL);
    EXPECT(gfxhost_util_setting_find(NULL) == NULL);
}

static char g_warn[128][256];
static int g_nwarn;
static void warn_cb(void *ctx, const char *msg) {
    (void)ctx;
    if (g_nwarn < 128) snprintf(g_warn[g_nwarn++], sizeof g_warn[0], "%s", msg);
}
static int warned(const char *what) {
    for (int i = 0; i < g_nwarn; i++)
        if (strstr(g_warn[i], what)) return 1;
    return 0;
}

static void t_util_env_prefix(void) {   // gfxhost_util.h r15: P_VK_<X> / P_<X> by the VK bit; precedence; warnings
    setenv("B2P_VK_I2F_RNE", "77", 1);         // VK entry, VK form: read
    setenv("B2P_EXT_CACHE_MAX_MB", "0", 1);             // plain entry: read, and it wins over GFXHOST_EXT_CACHE_MAX_MB below
    setenv("GFXHOST_EXT_CACHE_MAX_MB", "1", 1);
    setenv("B2P_PRESCAN_CHECK", "1", 1);             // user only, but this is the user's environment: read
    setenv("B2P_SCENE_LINES", "1", 1);              // plain entry
    setenv("B2P_VK_SCENE_LINES", "1", 1);           // the wrong form of it: warned, not read twice
    setenv("B2P_TYPO_KNOB", "1", 1);              // unknown: warned
    setenv("B2P_PORT_OWN", "1", 1);               // the port's own name: not warned
    unsetenv("GFXHOST_I2F_RNE"), unsetenv("GFXHOST_SCENE_LINES"), unsetenv("GFXHOST_PRESCAN_CHECK");
    const char *own[] = { "B2P_PORT_OWN" };
    GfxhostSetting defs[2] = { setting_o("GFXHOST_I2F_RNE", "6144", GFXHOST_SETTING_ORIGIN_PORT),
                               setting_o("GFXHOST_QUAD_SWAP", "2", GFXHOST_SETTING_ORIGIN_PORT) };
    GfxhostUtilEnvSpec sp = { .size = sizeof sp, .prefix = "B2P", .port_names = own, .port_name_count = 1,
                              .port_defaults = defs, .port_default_count = 2, .warn = warn_cb };
    g_nwarn = 0;
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    const GfxhostSetting *a = find(s, n, "GFXHOST_I2F_RNE");
    CHECK(a != NULL);
    EXPECT_STR(a->value, "77");                                       // the environment over the port default
    EXPECT_EQ(a->origin, GFXHOST_SETTING_ORIGIN_USER);
    const GfxhostSetting *b = find(s, n, "GFXHOST_EXT_CACHE_MAX_MB");
    CHECK(b != NULL);
    EXPECT_STR(b->value, "0");                                        // the prefixed name wins over GFXHOST_
    const GfxhostSetting *c = find(s, n, "GFXHOST_PRESCAN_CHECK");
    CHECK(c != NULL);
    EXPECT_EQ(c->origin, GFXHOST_SETTING_ORIGIN_USER);
    const GfxhostSetting *d = find(s, n, "GFXHOST_QUAD_SWAP");
    CHECK(d != NULL);
    EXPECT_STR(d->value, "2");                                        // a port default where nothing is set
    EXPECT_EQ(d->origin, GFXHOST_SETTING_ORIGIN_PORT);
    EXPECT(find(s, n, "B2P_TYPO_KNOB") == NULL);
    EXPECT(warned("B2P_TYPO_KNOB"));
    EXPECT(warned("B2P_VK_SCENE_LINES") && warned("B2P_SCENE_LINES"));    // names the right form
    EXPECT(!warned("B2P_PORT_OWN"));
    EXPECT(!warned("B2P_VK_I2F_RNE"));
    gfxhost_util_settings_free(s, n);
    const char *vars[] = { "B2P_VK_I2F_RNE", "B2P_EXT_CACHE_MAX_MB", "GFXHOST_EXT_CACHE_MAX_MB", "B2P_PRESCAN_CHECK", "B2P_SCENE_LINES",
                           "B2P_VK_SCENE_LINES", "B2P_TYPO_KNOB", "B2P_PORT_OWN" };
    for (size_t i = 0; i < sizeof vars / sizeof vars[0]; i++) unsetenv(vars[i]);
}

// The port profile (framework CONTRACTS 5): [nvn] values are port defaults that win over the compiled
// ones, the environment wins over them, user-only and unknown keys are skipped with a warning, and [port] prefix is
// the prefix when the spec gives none.
void gfxhost__util_profile_test_reload(void);
static int prof_warns;
static void prof_warn(void *ctx, const char *msg) { (void)ctx; (void)msg; prof_warns++; }
static void t_util_env_profile(void) {
    char path[400];
    snprintf(path, sizeof path, "%s/nxglue.profile", th_tmpdir());
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("[port]\nprefix = PROFN\n[nvn]\nScene_Lines = 1234\nprescan_check = 1\nno_such_b2 = 1\naspect_fill = wide\n"
          "[hos]\nmem_cap_mb = 7\n", f);
    fclose(f);
    setenv("NXGLUE_PROFILE", path, 1);
    gfxhost__util_profile_test_reload();
    const GfxhostSettingInfo *hd = gfxhost_util_setting_find("GFXHOST_ASPECT_FILL");
    CHECK(hd != NULL);
    char alias[96];
    snprintf(alias, sizeof alias, "PROFN_%s%s", (hd->flags & GFXHOST_SETTING_INFO_VK) ? "VK_" : "", hd->name + 8);
    setenv(alias, "narrow", 1);   // the profile's prefix is the alias: a user value over the profile's
    GfxhostSetting def = setting_o("GFXHOST_SCENE_LINES", "6144", GFXHOST_SETTING_ORIGIN_PORT);
    GfxhostUtilEnvSpec sp = { .size = sizeof sp, .port_defaults = &def, .port_default_count = 1, .warn = prof_warn };
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    prof_warns = 0;
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    const GfxhostSetting *m = find(s, n, "GFXHOST_SCENE_LINES");
    CHECK(m != NULL);
    EXPECT_STR(m->value, "1234");                         // the profile wins over the compiled port default
    EXPECT_EQ(m->origin, GFXHOST_SETTING_ORIGIN_PORT);
    EXPECT(find(s, n, "GFXHOST_PRESCAN_CHECK") == NULL);     // user only: skipped
    const GfxhostSetting *h = find(s, n, "GFXHOST_ASPECT_FILL");
    CHECK(h != NULL);
    EXPECT_STR(h->value, "narrow");
    EXPECT_EQ(h->origin, GFXHOST_SETTING_ORIGIN_USER);
    EXPECT_EQ(prof_warns, 2);                             // prescan_check, no_such_b2
    gfxhost_util_settings_free(s, n);
    setenv("GFXHOST_SCENE_LINES", "99", 1);                   // the environment wins over the profile
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    m = find(s, n, "GFXHOST_SCENE_LINES");
    CHECK(m != NULL);
    EXPECT_STR(m->value, "99");
    gfxhost_util_settings_free(s, n);
    sp.prefix = "B2P";                                    // a prefix in code wins (the profile's is warned about)
    prof_warns = 0;
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    h = find(s, n, "GFXHOST_ASPECT_FILL");
    CHECK(h != NULL);
    EXPECT_STR(h->value, "wide");                        // (PROFN_ is no longer read: the profile value stands)
    EXPECT(prof_warns >= 3);
    gfxhost_util_settings_free(s, n);
    unsetenv("GFXHOST_SCENE_LINES");
    unsetenv(alias);
    unsetenv("NXGLUE_PROFILE");
    gfxhost__util_profile_test_reload();
}

// Port values (CONTRACTS §1.14, GFXHOST_SETTING_INFO_PORT_ONLY; owner 12-06 no setenv to configure a library): every
// such row comes from the port profile or the port's compiled defaults alone; GFXHOST_<X>, P_<X> and P_VK_<X> in the
// environment are warned about and never read, in both util builders; a rename to one and a user-origin one at
// create are refused.
static void t_util_port_values(void) {
    uint32_t ni = 0, npo = 0;
    const GfxhostSettingInfo *info = gfxhost_util_setting_info(&ni);
    char nm[160];
    for (uint32_t i = 0; i < ni; i++) {
        const GfxhostSettingInfo *e = (const GfxhostSettingInfo *)((const char *)info + (size_t)i * info[0].size);
        if (!(e->flags & GFXHOST_SETTING_INFO_PORT_ONLY)) continue;
        npo++;
        EXPECT((e->flags & GFXHOST_SETTING_INFO_PORT) && !(e->flags & GFXHOST_SETTING_INFO_VK) && e->audience == 0);
        setenv(e->name, "1", 1);
        snprintf(nm, sizeof nm, "B2P_%s", e->name + 8), setenv(nm, "1", 1);
        snprintf(nm, sizeof nm, "B2P_VK_%s", e->name + 8), setenv(nm, "1", 1);
    }
    EXPECT(npo >= 26);                                    // (the port-field rows of the 12-06 audit + ADAPTIVE_LEVERS)
    GfxhostSetting def = setting_o("GFXHOST_POOL_TEXTURES", "1", GFXHOST_SETTING_ORIGIN_PORT);
    GfxhostUtilEnvSpec sp = { .size = sizeof sp, .prefix = "B2P", .port_defaults = &def, .port_default_count = 1, .warn = warn_cb };
    g_nwarn = 0;
    GfxhostSetting *s = NULL, *l = NULL;
    uint32_t n = 0, ln = 0;
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    CHECK_RES(gfxhost_util_settings_from_env(NULL, 0, &l, &ln), GFXHOST_OK);
    for (uint32_t i = 0; i < ni; i++) {
        const GfxhostSettingInfo *e = (const GfxhostSettingInfo *)((const char *)info + (size_t)i * info[0].size);
        if (!(e->flags & GFXHOST_SETTING_INFO_PORT_ONLY)) continue;
        const GfxhostSetting *v = find(s, n, e->name);
        if (!strcmp(e->name, "GFXHOST_POOL_TEXTURES")) {   // the compiled port default alone
            CHECK(v != NULL);
            EXPECT_EQ(v->origin, GFXHOST_SETTING_ORIGIN_PORT);
        } else {
            EXPECT(v == NULL);
        }
        EXPECT(find(l, ln, e->name) == NULL);
        EXPECT(warned(e->name));
        snprintf(nm, sizeof nm, "B2P_%s", e->name + 8);
        EXPECT(warned(nm));
        unsetenv(e->name), unsetenv(nm);
        snprintf(nm, sizeof nm, "B2P_VK_%s", e->name + 8), unsetenv(nm);
    }
    gfxhost_util_settings_free(s, n);
    gfxhost_util_settings_free(l, ln);
    GfxhostUtilAlias al = { .size = sizeof al, .old_name = "OLD_API_MINOR", .new_name = "GFXHOST_API_MINOR" };   // a rename to a port value
    GfxhostUtilEnvSpec rs = { .size = sizeof rs, .renames = &al, .rename_count = 1 };
    EXPECT_RES(gfxhost_util_settings_from_env_spec(&rs, &s, &n), GFXHOST_E_INVALID);
    B2Env e;                                              // create: a user-origin port value is refused
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting u[1] = { setting_o("GFXHOST_API_MINOR", "312", GFXHOST_SETTING_ORIGIN_USER) };
    e.cfg.settings = u;
    e.cfg.setting_count = 1;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "GFXHOST_API_MINOR") != NULL);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);                             // ... and the port's own is taken
    GfxhostSetting pv[1] = { setting_o("GFXHOST_API_MINOR", "312", GFXHOST_SETTING_ORIGIN_PORT) };
    e.cfg.settings = pv;
    e.cfg.setting_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    b2_destroy(&e);
}

static void t_util_env_prefix_refusals(void) {   // gfxhost_util.h r15: user-only port defaults, two names, bad prefix
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    GfxhostSetting wh = setting_o("GFXHOST_PRESCAN_CHECK", "1", GFXHOST_SETTING_ORIGIN_PORT);
    GfxhostUtilEnvSpec sp = { .size = sizeof sp, .prefix = "B2P", .port_defaults = &wh, .port_default_count = 1 };
    EXPECT_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_E_INVALID);
    EXPECT(strstr(b2_err_text(NULL), "GFXHOST_PRESCAN_CHECK") != NULL);
    GfxhostSetting unk = setting_o("GFXHOST_NO_SUCH_B2", "1", GFXHOST_SETTING_ORIGIN_PORT);
    sp.port_defaults = &unk;
    EXPECT_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_E_INVALID);
    sp.port_defaults = NULL, sp.port_default_count = 0;
    GfxhostUtilAlias two = { .size = sizeof two, .old_name = "B2P_OTHER_CAP", .new_name = "GFXHOST_I2F_RNE" };
    sp.renames = &two, sp.rename_count = 1;   // B2P_VK_I2F_RNE already names it: two names for one knob
    EXPECT_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_E_INVALID);
    GfxhostUtilAlias off = { .size = sizeof off, .old_name = "B2P_X", .new_name = "GFXHOST_NO_SUCH_B2" };
    sp.renames = &off;
    EXPECT_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_E_INVALID);
    sp.renames = NULL, sp.rename_count = 0;
    const char *bad[] = { "", "GFXHOST", "b2p", "B2-P" };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        sp.prefix = bad[i];
        EXPECT_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_E_INVALID);
    }
    sp.prefix = NULL;                                         // no prefix: GFXHOST_ names only
    setenv("GFXHOST_B2_ONLY", "1", 1);
    CHECK_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_OK);
    EXPECT(find(s, n, "GFXHOST_B2_ONLY") != NULL);
    gfxhost_util_settings_free(s, n);
    unsetenv("GFXHOST_B2_ONLY");
    EXPECT_RES(gfxhost_util_settings_from_env_spec(NULL, &s, &n), GFXHOST_E_INVALID);
    sp.size = 8;
    EXPECT_RES(gfxhost_util_settings_from_env_spec(&sp, &s, &n), GFXHOST_E_INVALID);
}

static void t_util_alias_and_new_name_both_set(void) {   // gfxhost_util.h r5: each key once; the new name wins
    setenv("OLDPORT_VK_B2_OLD2", "old", 1);
    setenv("GFXHOST_B2_NEW2", "new", 1);
    setenv("B2_OLDER_A", "a", 1);                         // two old names for one new name: the first alias set wins
    setenv("B2_OLDER_B", "b", 1);
    unsetenv("GFXHOST_B2_NEW3");
    GfxhostUtilAlias al[3] = {
        { .size = sizeof al[0], .old_name = "OLDPORT_VK_B2_OLD2", .new_name = "GFXHOST_B2_NEW2" },
        { .size = sizeof al[1], .old_name = "B2_OLDER_B", .new_name = "GFXHOST_B2_NEW3" },
        { .size = sizeof al[2], .old_name = "B2_OLDER_A", .new_name = "GFXHOST_B2_NEW3" },
    };
    GfxhostSetting *s = NULL;
    uint32_t n = 0;
    CHECK_RES(gfxhost_util_settings_from_env(al, 3, &s, &n), GFXHOST_OK);
    unsigned c2 = 0, c3 = 0;
    for (uint32_t i = 0; i < n; i++) {
        c2 += strcmp(s[i].key, "GFXHOST_B2_NEW2") == 0;
        c3 += strcmp(s[i].key, "GFXHOST_B2_NEW3") == 0;
        for (uint32_t j = 0; j < i; j++) EXPECT(strcmp(s[i].key, s[j].key) != 0);   // each key once
    }
    EXPECT_EQ(c2, 1);
    EXPECT_EQ(c3, 1);
    EXPECT_STR(find(s, n, "GFXHOST_B2_NEW2")->value, "new");
    EXPECT_STR(find(s, n, "GFXHOST_B2_NEW3")->value, "b");   // al[1] comes first in the array
    gfxhost_util_settings_free(s, n);
}

// ---- gfxhost_util_default_cache_root (gfxhost_util.h r5)
static void t_util_default_cache_root(void) {   // $XDG_CACHE_HOME/gfx-host, else $HOME/.cache/gfx-host (Linux)
    char buf[256];
    setenv("XDG_CACHE_HOME", "/b2/xdg", 1);
    setenv("HOME", "/b2/home", 1);
    CHECK_RES(gfxhost_util_default_cache_root(buf, sizeof buf), GFXHOST_OK);
    EXPECT_STR(buf, "/b2/xdg/gfx-host");
    unsetenv("XDG_CACHE_HOME");
    CHECK_RES(gfxhost_util_default_cache_root(buf, sizeof buf), GFXHOST_OK);
    EXPECT_STR(buf, "/b2/home/.cache/gfx-host");
    unsetenv("HOME");
    memset(buf, 'z', sizeof buf);
    EXPECT_RES(gfxhost_util_default_cache_root(buf, sizeof buf), GFXHOST_E_NOT_FOUND);
    EXPECT_EQ(buf[0], 0);
}
static void t_util_default_cache_root_errors(void) {   // E_INVALID buf NULL or n 0; E_LIMIT n too small (buf "")
    char buf[32];
    setenv("XDG_CACHE_HOME", "/b2/xdg", 1);                 // "/b2/xdg/gfx-host": 16 bytes + NUL
    EXPECT_RES(gfxhost_util_default_cache_root(NULL, 32), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_util_default_cache_root(buf, 0), GFXHOST_E_INVALID);
    memset(buf, 'z', sizeof buf);
    EXPECT_RES(gfxhost_util_default_cache_root(buf, 16), GFXHOST_E_LIMIT);
    EXPECT_EQ(buf[0], 0);
    EXPECT_RES(gfxhost_util_default_cache_root(buf, 17), GFXHOST_OK);
    EXPECT_STR(buf, "/b2/xdg/gfx-host");
}
static void t_core_reads_no_cache_env(void) {   // F5.4 r5: the core reads no XDG_CACHE_HOME / HOME
    setenv("XDG_CACHE_HOME", "/nonexistent/b2-xdg", 1);
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    g_cache_env = 0;
    g_phase = 1;
    GfxhostInstance *inst = NULL;
    GfxhostResult r = gfxhost_create(&e.cfg, &inst);
    e.inst = inst;
    g_phase = 3;
    CHECK_RES(r, GFXHOST_OK);
    b2_destroy(&e);
    g_phase = 0;
    CHECKF(g_cache_env == 0, "the library looked up XDG_CACHE_HOME / HOME %u times", g_cache_env);
}

static const th_case cases[] = {
    TH_CASE(t_setting_key_must_be_gfxhost, "CONTRACTS §1.2 E_INVALID; F5.4, F5.9"),
    TH_CASE(t_setting_unknown_gfxhost_key_accepted, "CONTRACTS §1.2, §0; F5.4"),
    TH_CASE(t_setting_element_size, "CONTRACTS §0 C1; "),
    TH_CASE(t_setting_count_limit, "CONTRACTS §6 settings; F5.9"),
    TH_CASE(t_setting_key_value_length_limits, "CONTRACTS §6 settings key / value"),
    TH_CASE(t_setting_duplicate_keys, "CONTRACTS §1.2 r5; F5.4"),
    TH_CASE(t_no_getenv_for_settings, "F5.4; CONTRACTS §1.2 Post"),
    TH_CASE(t_setting_from_snapshot_applies, "CONTRACTS §2.5 r6 GFXHOST_CACHE_RESET; F5.4 (B3)"),
    TH_CASE(t_setting_from_environment_ignored, "F5.4; (B3)"),
    TH_CASE(t_cache_reset_stored, "CONTRACTS §1.12 r6, §1.2 setting_get"),
    TH_CASE(t_setting_lookup_device_policy_default, "CONTRACTS §1.2 r5 B2 policy knob; F5.4, N3.5"),
    TH_CASE(t_setting_get_other_classes, "CONTRACTS §1.2 r5 B2 policy knob; N3.5"),
    TH_CASE(t_setting_get_snapshot_over_policy, "CONTRACTS §1.2 r5; F5.4"),
    TH_CASE(t_setting_policy_rows_per_class, "CONTRACTS §1.2 r12 device-policy rows"),
    TH_CASE(t_setting_policy_rows_snapshot_wins, "CONTRACTS §1.2 r12; "),
    TH_CASE(t_setting_get_environment_ignored, "CONTRACTS §1.2 r5; F5.4"),
    TH_CASE(t_setting_get_unknown_snapshot_key, "CONTRACTS §1.2 r5 setting_get"),
    TH_CASE(t_setting_get_not_found, "CONTRACTS §1.2 r5 E_NOT_FOUND"),
    TH_CASE(t_setting_get_limit, "CONTRACTS §1.2 r5 E_LIMIT"),
    TH_CASE(t_setting_get_null_source, "CONTRACTS §1.2 r5"),
    TH_CASE(t_setting_get_invalid, "CONTRACTS §1.2 r5, §0 C1"),
    TH_CASE(t_setting_get_wrong_lane, "CONTRACTS §1.2 r5 lanes, §0 C2 (B3)"),
    TH_CASE(t_device_policy_row, "CONTRACTS §4, §1.4; N3.5"),
    TH_CASE(t_setting_origin_port_knob_refused, "CONTRACTS §1.2 r12 origin"),
    TH_CASE(t_setting_origin_unknown_refused, "CONTRACTS §1.2 r12, §0 unknown values"),
    TH_CASE(t_setting_origin_reported, "CONTRACTS §1.2 r12 setting_get FROM_PORT"),
    TH_CASE(t_util_settings_merge, "gfxhost_util.h r12 settings_merge; "),
    TH_CASE(t_util_settings_merge_invalid, "gfxhost_util.h r12; CONTRACTS §0 C1"),
    TH_CASE(t_util_settings_merge_into_create, "gfxhost_util.h r12; CONTRACTS §1.2 r12; "),
    TH_CASE(t_util_settings_from_env_origin, "gfxhost_util.h r12 origin"),
    TH_CASE(t_util_settings_from_env, "gfxhost_util.h; F5.4"),
    TH_CASE(t_util_settings_bench_uncap, "CONTRACTS §1.22 (NXGLUE_BENCH)"),
    TH_CASE(t_util_settings_usable_in_config, "; N4.5"),
    TH_CASE(t_util_settings_os_locale, "; UI i18n M1 step 7, F5.4"),
    TH_CASE(t_util_settings_invalid, "CONTRACTS §0 C1; gfxhost_util.h"),
    TH_CASE(t_util_alias_and_new_name_both_set, "gfxhost_util.h r5; "),
    TH_CASE(t_setting_user_only_port_default_refused, "CONTRACTS §1.14 r15"),
    TH_CASE(t_util_port_values, "CONTRACTS §1.14 port values"),
    TH_CASE(t_util_setting_info, "gfxhost_util.h r15; CONTRACTS §1.14"),
    TH_CASE(t_util_env_prefix, "gfxhost_util.h r15; CONTRACTS §1.14"),
    TH_CASE(t_util_env_prefix_refusals, "gfxhost_util.h r15; CONTRACTS §1.14, §0 C1"),
    TH_CASE(t_util_env_profile, "framework CONTRACTS 5: the port profile [nvn] + [port] prefix"),
    TH_CASE(t_util_default_cache_root, "gfxhost_util.h r5; F5.4"),
    TH_CASE(t_util_default_cache_root_errors, "gfxhost_util.h r5"),
    TH_CASE(t_core_reads_no_cache_env, "F5.4 r5; CONTRACTS §1.2 cache_root"),
};
TH_MAIN(cases)
