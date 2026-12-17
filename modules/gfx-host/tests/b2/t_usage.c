// B2: the usage manifest (CONTRACTS §3 r12 "Usage manifest"): GfxhostConfig.usage_manifest names a
// file that gfxhost_destroy writes with what the run reached, names and counts only.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include <unistd.h>

static char *slurp(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;
    static char buf[16384];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}
// the line "<key>\t<rest>" of a manifest, or NULL
static const char *kv(const char *text, const char *line) {
    size_t l = strlen(line);
    for (const char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL)
        if (strncmp(p, line, l) == 0 && (p[l] == '\n' || p[l] == 0)) return p;
    return NULL;
}
#define EXPECT_LINE(text, line) do { if (!kv(text, line)) { th__report(__FILE__, __LINE__, "no line \"%s\" in the manifest:\n%s", line, text); th__soft_failures++; } } while (0)

static void t_usage_written_at_destroy(void) {   // §3 r12: names and counts, written at destroy
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.test.force_device_class = GFXHOST_DEVCLASS_PANVK;
    char path[300];
    snprintf(path, sizeof path, "%s/b2.usage.tsv", e.root);
    e.cfg.usage_manifest = path;
    GfxhostSetting s[2];
    memset(s, 0, sizeof s);
    s[0].size = s[1].size = (uint32_t)sizeof s[0];
    s[0].key = "GFXHOST_B2_USAGE_SECRET", s[0].value = "b2-value-never-written";
    s[1].key = "GFXHOST_B2_USAGE_PORT", s[1].value = "b2-port-value", s[1].origin = GFXHOST_SETTING_ORIGIN_PORT;
    e.cfg.settings = s;
    e.cfg.setting_count = 2;
    GfxhostPlugin p;
    b2_plugin(&p, "b2-usage");
    GfxhostShaderRule r[3];
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(70), GFXHOST_Q_SKIP);
    b2_rule(&r[1], GFXHOST_STAGE_VS, b2_hash(71), GFXHOST_Q_SKIP | GFXHOST_Q_PRECISE);
    b2_rule(&r[2], GFXHOST_STAGE_VS, b2_hash(72), GFXHOST_Q_NO_OPT);
    p.rules = r;
    p.rule_count = 3;
    const GfxhostPlugin *pl[1] = { &p };
    e.cfg.plugins = pl;
    e.cfg.plugin_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostPacing pc;
    memset(&pc, 0, sizeof pc);
    pc.size = (uint32_t)sizeof pc;
    pc.policy = GFXHOST_PACE_FIXED;
    pc.display_ticks = 2;
    CHECK_RES(gfxhost_pacing_set(inst, &pc), GFXHOST_OK);
    CHECK_RES(gfxhost_pacing_set(inst, &pc), GFXHOST_OK);
    pc.policy = GFXHOST_PACE_SKIP;
    EXPECT_RES(gfxhost_pacing_set(inst, &pc), GFXHOST_E_UNSUPPORTED);   // a refused call counts nothing
    CHECK_RES(gfxhost_rule_enable(inst, gfxhost_plugin_rule_id(inst, 1, 0), 0), GFXHOST_OK);
    EXPECT(access(path, F_OK) != 0);                                     // nothing before destroy
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    const char *m = slurp(path);
    CHECKF(m != NULL, "no manifest at %s", path);
    EXPECT_LINE(m, "format\tGFXHOST_USAGE 1");
    EXPECT_EQ(GFXHOST_USAGE_FORMAT, 1);
    char line[64];
    snprintf(line, sizeof line, "host_abi\t%u", (unsigned)NXGLUE_ABI);
    EXPECT_LINE(m, line);
    snprintf(line, sizeof line, "plugin_abi\t%u", GFXHOST_PLUGIN_ABI);
    EXPECT_LINE(m, line);
    EXPECT_LINE(m, "device_class\tpanvk");
    EXPECT_LINE(m, "content_id\tnone");
    EXPECT_LINE(m, "subsystems\tdevice,present,shader");
    EXPECT_LINE(m, "plugins\t1");
    EXPECT_LINE(m, "rules\t3");
    EXPECT_LINE(m, "mech\tpacing.fixed\t2");
    EXPECT_LINE(m, "mech\tpacing.display_ticks\t2");
    EXPECT_LINE(m, "mech\trules.enable\t1");
    EXPECT(strstr(m, "pacing.truthful") == NULL);                        // only what was reached
    EXPECT_LINE(m, "quirk\tGFXHOST_Q_SKIP\t2");
    EXPECT_LINE(m, "quirk\tGFXHOST_Q_PRECISE\t1");
    EXPECT_LINE(m, "quirk\tGFXHOST_Q_NO_OPT\t1");
    EXPECT(strstr(m, "GFXHOST_Q_HOOK") == NULL);
    EXPECT_LINE(m, "policy\tGFXHOST_GEOMETRY\temulate\tpolicy");         // the PanVK row
    EXPECT_LINE(m, "setting\tGFXHOST_B2_USAGE_SECRET\tuser");
    EXPECT_LINE(m, "setting\tGFXHOST_B2_USAGE_PORT\tport");
    EXPECT(strstr(m, "b2-value-never-written") == NULL);                 // keys and origins, never setting values
    EXPECT(strstr(m, "b2-port-value") == NULL);
    char hex[17];
    snprintf(hex, sizeof hex, "%016llx", (unsigned long long)b2_hash(70));
    EXPECT(strstr(m, hex) == NULL);                                      // no shader hashes
    EXPECT(strstr(m, "b2-usage") == NULL);                               // no plugin names
    char tmp[320];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    EXPECT(access(tmp, F_OK) != 0);                                      // the temp file was renamed
    b2_destroy(&e);
}

static void t_usage_config_id(void) {   // §3 r12: content_id says which kind of id, never the id
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char path[300];
    snprintf(path, sizeof path, "%s/u.tsv", e.root);
    e.cfg.usage_manifest = path;
    e.cfg.game_id_len = 4;
    memcpy(e.cfg.game_id, "\xb2\x0c\xaf\xe1", 4);
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_destroy(inst, GFXHOST_DESTROY_NO_SAVE, 0), GFXHOST_OK);   // written whatever the flags
    e.inst = NULL;
    const char *m = slurp(path);
    CHECK(m != NULL);
    EXPECT_LINE(m, "content_id\tconfig");
    EXPECT_LINE(m, "subsystems\tdevice");
    EXPECT(strstr(m, "b20cafe1") == NULL);
    EXPECT(strstr(m, "\nmech\t") == NULL);
    b2_destroy(&e);
}

static void t_usage_whole_heap(void) {   // CONTRACTS §1.14 r15: the whole-heap debug path is in the manifest
    for (int on = 0; on < 2; on++) {
        B2Env e;
        b2_env_init(&e, B2_SYNC);
        char path[300];
        snprintf(path, sizeof path, "%s/u.tsv", e.root);
        e.cfg.usage_manifest = path;
        GfxhostSetting s = { .size = sizeof s, .key = "NXGLUE_DEBUG_TEST:whole_heap", .value = on ? "1" : "0",
                             .origin = GFXHOST_SETTING_ORIGIN_USER };
        e.cfg.settings = &s, e.cfg.setting_count = 1;
        GfxhostInstance *inst = b2_create(&e);
        CHECK_RES(gfxhost_destroy(inst, GFXHOST_DESTROY_NO_SAVE, 0), GFXHOST_OK);
        e.inst = NULL;
        const char *m = slurp(path);
        CHECK(m != NULL);
        if (on) EXPECT_LINE(m, "whole_heap\ton (debug only, unsupported)");
        else EXPECT(strstr(m, "whole_heap\ton") == NULL);
        b2_destroy(&e);
    }
}

static void t_usage_replaces_old_file(void) {   // §3 r12: the previous file is replaced whole
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char path[300];
    snprintf(path, sizeof path, "%s/u.tsv", e.root);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL);
    fputs("stale\tline\n", f);
    fclose(f);
    e.cfg.usage_manifest = path;
    GfxhostInstance *inst = b2_create(&e);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e.inst = NULL;
    const char *m = slurp(path);
    CHECK(m != NULL);
    EXPECT(strstr(m, "stale") == NULL);
    EXPECT(strncmp(m, "# gfx-host usage manifest", 25) == 0);
    b2_destroy(&e);
}

static void t_usage_io_error(void) {   // §1.2 r12 destroy E_IO: the manifest can't be written; destroyed all the same
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char path[300];
    snprintf(path, sizeof path, "%s/no-such-folder/u.tsv", e.root);
    e.cfg.usage_manifest = path;
    GfxhostInstance *inst = b2_create(&e);
    EXPECT_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_E_IO);
    e.inst = NULL;
    EXPECT(strstr(b2_err_text(NULL), "usage manifest") != NULL);
    e.cfg.usage_manifest = NULL;
    inst = b2_create(&e);                                                // the one instance slot is free again
    b2_destroy(&e);
}

static void t_usage_path_limit(void) {   // §1.2 r12 E_LIMIT: usage_manifest of GFXHOST_CACHE_PATH_MAX bytes or more
    static char longp[GFXHOST_CACHE_PATH_MAX + 1];
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    memset(longp, 'u', GFXHOST_CACHE_PATH_MAX);
    longp[0] = '/';
    e.cfg.usage_manifest = longp;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    EXPECT(strstr(b2_err_text(NULL), "usage_manifest") != NULL);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_usage_written_at_destroy, "CONTRACTS §3 r12 usage manifest; "),
    TH_CASE(t_usage_config_id, "CONTRACTS §3 r12 usage manifest content_id"),
    TH_CASE(t_usage_whole_heap, "CONTRACTS §1.14 r15 whole heap in the manifest"),
    TH_CASE(t_usage_replaces_old_file, "CONTRACTS §3 r12 usage manifest"),
    TH_CASE(t_usage_io_error, "CONTRACTS §1.2 r12 destroy E_IO"),
    TH_CASE(t_usage_path_limit, "CONTRACTS §1.2 r12, §6 GFXHOST_CACHE_PATH_MAX"),
};
TH_MAIN(cases)
