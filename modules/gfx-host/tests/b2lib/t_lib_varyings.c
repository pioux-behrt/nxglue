// White-box tests of the varying renumbering: the device-policy row NXGLUE_DEBUG_FEATURE=varying_compact
// (src/device/policy.c: on for every Mesa driver, the Mesa fact as its floor), the Mesa test on real driverInfo
// strings, the create log line with its reason, the value the C0 bridge hands the core, the usage manifest's policy
// row, and the pass (src/nvn/vulkan/spirv_varyings.c) on a pair the library's translator made from mx.h blobs:
// varyings at Locations 3, 24, 27 and 30, renumbered as one map, both modules through spirv-val. The
// synthetic pairs and every stage chain are tools/test_spirv_varyings*.py (make test-varyings).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"
#include "mx.h"

#include "../../src/nvn/vulkan/spirv_varyings.h"
#include "../../src/api/xlat_shim.h"   // (the library's translator names)
#include "../../src/nvn/maxwell/shader.h"

#include <shaderc/shaderc.h>

extern int gfxhost__core_varying_compact;   // (src/nvn/host.h: what the bridge handed the core)

// ---- the row
static void t_lib_varyings_policy_row(void) {
    const GfxhostDevKnob *k = gfxhost__dev_knob_find("NXGLUE_DEBUG_FEATURE:varying_compact");
    CHECK(k != NULL);
    EXPECT_STR(k->def, "0");
    EXPECT_STR(k->fallback, "0");
    EXPECT_EQ(k->need, GFXHOST__FEAT_MESA);
    GfxhostDevFeat mesa, other;
    memset(&mesa, 0, sizeof mesa);
    memset(&other, 0, sizeof other);
    mesa.mesa = true;
    // Mesa: the classes that can be Mesa turn it on; libmali, Qualcomm's driver and MoltenVK never are
    const uint32_t on[] = { GFXHOST__DEV_DESKTOP, GFXHOST__DEV_PANVK, GFXHOST__DEV_TURNIP, GFXHOST__DEV_SOFTWARE };
    for (size_t i = 0; i < sizeof on / sizeof on[0]; i++) {
        EXPECT_STR(gfxhost__dev_policy(k, on[i], &mesa), "1");
        const char *v = gfxhost__dev_policy(k, on[i], &other);   // (NVIDIA's, AMD's, ... in the desktop class)
        EXPECT_STR(v ? v : k->def, "0");
    }
    const uint32_t off[] = { GFXHOST__DEV_LIBMALI, GFXHOST__DEV_QCOM, GFXHOST__DEV_APPLE };
    for (size_t i = 0; i < sizeof off / sizeof off[0]; i++) {
        EXPECT(gfxhost__dev_policy(k, off[i], &mesa) == NULL);   // the core default "0"
        EXPECT(gfxhost__dev_policy(k, off[i], &other) == NULL);
    }
}

static void t_lib_varyings_mesa_strings(void) {   //  rule 4: real driverInfo strings
    static const struct { uint32_t id; const char *info; bool mesa; } c[] = {
        { VK_DRIVER_ID_MESA_PANVK, "Mesa 25.3.6", true },
        { VK_DRIVER_ID_MESA_PANVK, "Mesa 26.0.3", true },
        { VK_DRIVER_ID_MESA_PANVK, "Mesa 26.2.4", true },
        { VK_DRIVER_ID_MESA_PANVK, "Mesa 27.0.0-devel (git-1a2b3c4d5e)", true },
        { VK_DRIVER_ID_MESA_TURNIP, "Mesa 26.1.3", true },
        { VK_DRIVER_ID_MESA_RADV, "Mesa 25.2.8-0ubuntu0.24.04.4", true },
        { VK_DRIVER_ID_MESA_LLVMPIPE, "Mesa 25.2.8-0ubuntu0.24.04.4 (LLVM 20.1.2)", true },
        { VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, "Mesa 25.3.1", true },
        { VK_DRIVER_ID_MESA_NVK, "Mesa 26.0.0", true },
        { VK_DRIVER_ID_MESA_PANVK, "", true },                    // (a Mesa id, whatever driverInfo says)
        { 0, "Mesa 26.2.4", true },                               // (a Mesa driver this list has no id for)
        { VK_DRIVER_ID_ARM_PROPRIETARY, "v1.r49p1-03bet0.4b0a6c6a2f57d6ad5ea1f9c1b2bbd99a", false },
        { VK_DRIVER_ID_NVIDIA_PROPRIETARY, "580.95.05", false },
        { VK_DRIVER_ID_QUALCOMM_PROPRIETARY, "Driver Build: 7c3e1cf, I56b9ee5b33, 1712648536", false },
        { VK_DRIVER_ID_AMD_PROPRIETARY, "25.10.1", false },
        { VK_DRIVER_ID_MOLTENVK, "1.4.0", false },
        { VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, "101.6130", false },
        { VK_DRIVER_ID_ARM_PROPRIETARY, "Mesa-like", false },       // ("Mesa " with the space)
    };
    for (size_t i = 0; i < sizeof c / sizeof c[0]; i++)
        CHECKF(gfxhost__dev_is_mesa(c[i].id, c[i].info) == c[i].mesa, "driver %u \"%s\": want mesa %d", c[i].id,
               c[i].info, c[i].mesa);
    EXPECT(!gfxhost__dev_is_mesa(VK_DRIVER_ID_ARM_PROPRIETARY, NULL));
}

// ---- the create line (logged at create, on or off with the reason)
static char g_line[512];
static void grab(void *ctx, uint32_t level, const char *msg) {
    b2_host_log(ctx, level, msg);
    if (msg && strstr(msg, "NXGLUE_DEBUG_FEATURE=varying_compact") && level == GFXHOST_LOG_INFO) snprintf(g_line, sizeof g_line, "%s", msg);
}
static void create_line(uint32_t cls, const char *value, const char *want, const char *want_value, uint32_t want_src) {
    static GfxhostSetting s;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    e.host.log = grab;
    e.test.force_device_class = cls;
    if (value) {
        memset(&s, 0, sizeof s);
        s.size = (uint32_t)sizeof s, s.key = "NXGLUE_DEBUG_FEATURE:varying_compact", s.value = value;
        e.cfg.settings = &s, e.cfg.setting_count = 1;
    }
    g_line[0] = 0;
    GfxhostInstance *inst = b2_create(&e);
    CHECKF(strstr(g_line, want) != NULL, "class %u, setting %s: \"%s\", want \"%s\"", cls, value ? value : "(none)",
           g_line, want);
    char buf[8];
    uint32_t src = 0;
    CHECK_RES(gfxhost_setting_get(inst, "NXGLUE_DEBUG_FEATURE:varying_compact", buf, sizeof buf, &src), GFXHOST_OK);
    EXPECT_STR(buf, want_value);
    EXPECT_EQ(src, want_src);
    b2_destroy(&e);
}
static void t_lib_varyings_create_log(void) {   // lavapipe is a Mesa driver
    create_line(0, NULL, ": on, a Mesa driver (llvmpipe", "1", GFXHOST_SETTING_FROM_POLICY);
    create_line(GFXHOST_DEVCLASS_PANVK, NULL, ": on, a Mesa driver", "1", GFXHOST_SETTING_FROM_POLICY);
    create_line(GFXHOST_DEVCLASS_LIBMALI, NULL, ": off, the device class sets none", "0", GFXHOST_SETTING_FROM_DEFAULT);
    create_line(0, "0", ": off (the setting)", "0", GFXHOST_SETTING_FROM_SNAPSHOT);
    create_line(GFXHOST_DEVCLASS_LIBMALI, "1", ": on (the setting)", "1", GFXHOST_SETTING_FROM_SNAPSHOT);
}

// ---- the bridge hands the core the instance's value (each test is its own process: one attach each)
static void bridge_value(const char *value, int want) {
    static GfxhostSetting s;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    if (value) {
        memset(&s, 0, sizeof s);
        s.size = (uint32_t)sizeof s, s.key = "NXGLUE_DEBUG_FEATURE:varying_compact", s.value = value;
        e.cfg.settings = &s, e.cfg.setting_count = 1;
    }
    GfxhostInstance *inst = b2_create(&e);
    CHECK(gfxhost_proc(inst, "nvnDeviceInitialize") != NULL);
    CHECK(inst->core_attached);
    EXPECT_EQ(gfxhost__core_varying_compact, want);
    uint64_t done = 9, kept = 9;
    EXPECT_EQ(gfxhost__bridge_varying_counts(inst, &done, &kept), 1);
    EXPECT_EQ(done, 0);   // (no program built yet)
    EXPECT_EQ(kept, 0);
    b2_destroy(&e);
}
static void t_lib_varyings_bridge_policy(void) { bridge_value(NULL, 1); }
static void t_lib_varyings_bridge_setting(void) { bridge_value("0", 0); }

// ---- the usage manifest lists the row like every library knob (CONTRACTS §3)
static void t_lib_varyings_usage_row(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    char path[300];
    snprintf(path, sizeof path, "%s/usage.txt", e.root);
    e.cfg.usage_manifest = path;
    b2_create(&e);
    b2_destroy(&e);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    char line[512];
    int found = 0;
    while (fgets(line, sizeof line, f)) found |= strcmp(line, "policy\tNXGLUE_DEBUG_FEATURE:varying_compact\t1\tpolicy\n") == 0;
    fclose(f);
    EXPECT(found);
    b2_rmrf(e.root);
}

// ---- the pass on a pair the library's translator made (its copy of src/nvn/maxwell, xlat_shim.h): the vertex
// shader's key as before any draw, the fragment shader's with the vertex outputs as vs_out_mask, as the core
// translates a program (exec.c translate_program_now), and GLSL -> SPIR-V through shaderc as both translators do
static uint32_t *spirv_of(const char *glsl, int frag, size_t *n) {
    shaderc_compiler_t c = shaderc_compiler_initialize();
    shaderc_compile_options_t o = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(o, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(c, glsl, strlen(glsl), frag ? shaderc_fragment_shader
                                                                : shaderc_vertex_shader, frag ? "fs" : "vs", "main", o);
    uint32_t *w = NULL;
    if (shaderc_result_get_compilation_status(r) == shaderc_compilation_status_success) {
        *n = shaderc_result_get_length(r) / 4;
        w = malloc(*n * 4);
        if (w) memcpy(w, shaderc_result_get_bytes(r), *n * 4);
    } else {
        printf("    shaderc: %s\n%s\n", shaderc_result_get_error_message(r), glsl);
    }
    shaderc_result_release(r);
    shaderc_compile_options_release(o);
    shaderc_compiler_release(c);
    return w;
}
// Location of each Input / Output variable that has one (built-ins have none), in declaration order
static int locations(const uint32_t *w, size_t n, uint32_t sc, uint32_t *out, int max) {
    uint32_t bound = w[3];
    uint32_t *loc = calloc(bound, sizeof *loc);
    int k = 0;
    if (!loc) return -1;
    for (size_t i = 5; i < n && (w[i] >> 16);) {   // (decorations come before the variables)
        uint32_t wc = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 71 && wc >= 4 && w[i + 2] == 30 && w[i + 1] < bound) loc[w[i + 1]] = w[i + 3] + 1;
        if (op == 59 && wc >= 4 && w[i + 3] == sc && w[i + 2] < bound && loc[w[i + 2]] && k < max) out[k++] = loc[w[i + 2]] - 1;
        i += wc;
    }
    free(loc);
    return k;
}
static int has(const uint32_t *l, int n, uint32_t v) {
    for (int i = 0; i < n; i++)
        if (l[i] == v) return 1;
    return 0;
}
// spirv-val on the words: 1 valid, 0 refused (printed), -1 no spirv-val here
static int spirv_val(const char *dir, const char *name, const uint32_t *w, size_t n) {
    if (system("command -v spirv-val > /dev/null 2>&1") != 0) return -1;
    char path[400], cmd[600];
    snprintf(path, sizeof path, "%s/%s.spv", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(w, 4, n, f) != n) {
        if (f) fclose(f);
        return 0;
    }
    fclose(f);
    snprintf(cmd, sizeof cmd, "spirv-val --target-env vulkan1.3 '%s'", path);
    return system(cmd) == 0;
}
static void t_lib_varyings_translated_pair(void) {
    static uint8_t vs[0x1000], fs[0x1000];
    // VS: position = a0, generic 3 (0xb0) = a1, generic 24 (0x200) = a1, generic 27.x (0x230) = a1.x, generic 30 (0x260,
    // nothing reads it). FS: colour = (24.x, 3.y, 27.x, 24.w)
    uint64_t v[] = { mx_ald(0, 0x80, 4), mx_ald(4, 0x90, 4), mx_ast(0, 0x70, 4), mx_ast(4, 0xb0, 4), mx_ast(4, 0x200, 4),
                     mx_ast(4, 0x230, 1), mx_ast(4, 0x260, 4), mx_exit() };
    uint32_t voff = mx_stage_blob(vs, MX_VERTEX, v, 8, 0);
    uint64_t f[] = { mx_ipa(0, 0x200), mx_ipa(1, 0xb4), mx_ipa(2, 0x230), mx_ipa(3, 0x20c), mx_exit() };
    uint32_t foff = mx_stage_blob(fs, MX_FRAGMENT, f, 5, 0xF);
    ShaderKey kv, kf;
    memset(&kv, 0, sizeof kv);
    kv.glsl = 1;
    ShaderInfo *vi = gfxhost__mx_translate(vs, voff, STAGE_VERTEX, &kv);
    CHECKF(vi && vi->msl, "VS: %s", vi ? vi->error : "no memory");
    kf = kv;
    kf.vs_out_mask = vi->out_mask;
    EXPECT_EQ(vi->out_mask, (1u << 3) | (1u << 24) | (1u << 27) | (1u << 30));
    ShaderInfo *fi = gfxhost__mx_translate(fs, foff, STAGE_FRAGMENT, &kf);
    CHECKF(fi && fi->msl, "FS: %s", fi ? fi->error : "no memory");
    uint32_t *w[2];
    size_t n[2];
    w[0] = spirv_of(vi->msl, 0, &n[0]);
    w[1] = spirv_of(fi->msl, 1, &n[1]);
    gfxhost__mx_free(vi);
    gfxhost__mx_free(fi);
    CHECK(w[0] && w[1]);
    uint32_t *orig[2];
    for (int i = 0; i < 2; i++) {
        orig[i] = malloc(n[i] * 4);
        CHECK(orig[i] != NULL);
        memcpy(orig[i], w[i], n[i] * 4);
    }
    uint32_t lv[32], lf[32];
    int nv = locations(w[0], n[0], 3, lv, 32), nf = locations(w[1], n[1], 1, lf, 32);
    CHECKF(nv == 4 && has(lv, nv, 3) && has(lv, nv, 24) && has(lv, nv, 27) && has(lv, nv, 30),
           "the vertex outputs: %d, want 3, 24, 27, 30", nv);
    CHECKF(nf == 3 && has(lf, nf, 3) && has(lf, nf, 24) && has(lf, nf, 27), "the fragment inputs: %d, want 3, 24, 27", nf);
    char info[256];
    EXPECT_EQ(gfxhost__spv_compact_varyings(w[0], n[0], w[1], n[1], GFXHOST__VARYING_LIMIT, info, sizeof info), 1);
    printf("    %s\n", info);
    uint32_t mv[32], mf[32];
    int kvn = locations(w[0], n[0], 3, mv, 32), kfn = locations(w[1], n[1], 1, mf, 32);
    CHECK(kvn == nv && kfn == nf);
    // fragment inputs first, in their old order (3, 24, 27 -> 0, 1, 2), then the output nothing reads (30 -> 3)
    for (int i = 0; i < nf; i++) EXPECT_EQ(mf[i], lf[i] == 3 ? 0u : lf[i] == 24 ? 1u : 2u);
    for (int j = 0; j < nv; j++) EXPECT_EQ(mv[j], lv[j] == 3 ? 0u : lv[j] == 24 ? 1u : lv[j] == 27 ? 2u : 3u);
    // nothing but those Location literals changed
    for (int i = 0; i < 2; i++) {
        size_t diff = 0;
        for (size_t j = 0; j < n[i]; j++) diff += w[i][j] != orig[i][j];
        EXPECT(diff <= (size_t)(i ? nf : nv));
    }
    char dir[] = "/tmp/gfxhost-varyings-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    int vv = spirv_val(dir, "vs", w[0], n[0]), vf = spirv_val(dir, "fs", w[1], n[1]);
    if (vv < 0) printf("    note: no spirv-val here: the renumbered pair is not validated\n");
    else EXPECT(vv == 1 && vf == 1);
    b2_rmrf(dir);
    // the renumbered pair fits now: a second pass leaves it exactly as it is
    for (int i = 0; i < 2; i++) memcpy(orig[i], w[i], n[i] * 4);
    EXPECT_EQ(gfxhost__spv_compact_varyings(w[0], n[0], w[1], n[1], GFXHOST__VARYING_LIMIT, info, sizeof info), 0);
    for (int i = 0; i < 2; i++) EXPECT(memcmp(orig[i], w[i], n[i] * 4) == 0);
    // a vertex shader as the consumer: refused, both untouched
    EXPECT_EQ(gfxhost__spv_compact_varyings(w[0], n[0], w[0], n[0], GFXHOST__VARYING_LIMIT, info, sizeof info), -1);
    EXPECT(memcmp(orig[0], w[0], n[0] * 4) == 0);
    for (int i = 0; i < 2; i++) {
        free(w[i]);
        free(orig[i]);
    }
}

static const th_case cases[] = {
    TH_CASE(t_lib_varyings_policy_row, " table; CONTRACTS §1.2 device-policy rows (white-box)"),
    TH_CASE(t_lib_varyings_mesa_strings, " rule 4 Mesa drivers (white-box)"),
    TH_CASE(t_lib_varyings_create_log, " logged at create with the reason (white-box)"),
    TH_CASE(t_lib_varyings_bridge_policy, "; 24.4a C0 bridge: the core gets the policy value (white-box)"),
    TH_CASE(t_lib_varyings_bridge_setting, "; 24.4a C0 bridge: the core gets the setting (white-box)"),
    TH_CASE(t_lib_varyings_usage_row, "CONTRACTS §3 usage manifest policy rows (white-box)"),
    TH_CASE(t_lib_varyings_translated_pair, " translated pairs (white-box)"),
};
TH_MAIN(cases)
