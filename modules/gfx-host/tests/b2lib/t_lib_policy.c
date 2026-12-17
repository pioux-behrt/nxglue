// White-box tests of the device-policy table (src/device/policy.c, CONTRACTS §1.2 r12):
// the feature floor of each row, which the contract tests can't reach on lavapipe (it has every row's feature but
// one). Built only against the library (make test-b2-lib).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"
#include "../../src/nvn/nxglue_debug.h"

static GfxhostDevFeat all_features(void) {
    GfxhostDevFeat f;
    memset(&f, 0, sizeof f);
    f.cond_render = f.calibrated_ts = f.geometry_shader = f.dual_src_blend = f.bc = f.vs_ballot = f.mesa = f.fs_shuffle = true;
    return f;
}
static void drop(GfxhostDevFeat *f, int feat) {
    switch (feat) {
    case GFXHOST__FEAT_COND_RENDER: f->cond_render = false; break;
    case GFXHOST__FEAT_CALIBRATED_TS: f->calibrated_ts = false; break;
    case GFXHOST__FEAT_GEOMETRY_SHADER: f->geometry_shader = false; break;
    case GFXHOST__FEAT_DUAL_SRC_BLEND: f->dual_src_blend = false; break;
    case GFXHOST__FEAT_BC: f->bc = false; break;
    case GFXHOST__FEAT_VS_BALLOT: f->vs_ballot = false; break;
    case GFXHOST__FEAT_MESA: f->mesa = false; break;
    case GFXHOST__FEAT_FS_SHUFFLE: f->fs_shuffle = false; break;
    default: break;
    }
}

static void t_lib_policy_table_shape(void) {   // one table: unique GFXHOST_* keys, known values
    uint32_t n = gfxhost__dev_knob_count();
    CHECK(n >= 7);
    CHECK(gfxhost__dev_knob_at(n) == NULL);
    for (uint32_t i = 0; i < n; i++) {
        const GfxhostDevKnob *k = gfxhost__dev_knob_at(i);
        CHECK(k && k->key && k->def);
        EXPECT(strncmp(k->key, "GFXHOST_", 8) == 0 || nxglue_debug_is_key(k->key));
        EXPECT(gfxhost__dev_knob_find(k->key) == k);
        EXPECT((k->fallback == NULL) == (k->need < 0));
        for (uint32_t j = 0; j < i; j++) EXPECT(strcmp(gfxhost__dev_knob_at(j)->key, k->key) != 0);
        EXPECT(k->by_class[0] == NULL);                      // index 0 is no class
    }
    EXPECT(gfxhost__dev_knob_find("GFXHOST_CACHE_RESET") == NULL);   // not a device-policy knob
    EXPECT(gfxhost__dev_knob_find("GFXHOST_NO_SUCH") == NULL);
}

static void t_lib_policy_feature_floor(void) {   // a value other than the fallback needs the row's feature
    for (uint32_t i = 0; i < gfxhost__dev_knob_count(); i++) {
        const GfxhostDevKnob *k = gfxhost__dev_knob_at(i);
        for (uint32_t c = 1; c < GFXHOST__DEV_CLASSES; c++) {
            GfxhostDevFeat f = all_features();
            const char *full = gfxhost__dev_policy(k, c, &f);
            EXPECT(full == k->by_class[c]);                  // with every feature: the class row (or none)
            EXPECT(gfxhost__dev_policy(k, c, NULL) == k->by_class[c]);
            if (k->need < 0) continue;
            drop(&f, k->need);
            const char *low = gfxhost__dev_policy(k, c, &f);
            const char *eff = low ? low : k->def;
            CHECKF(strcmp(eff, k->fallback) == 0, "%s class %u without its feature: \"%s\", want \"%s\"", k->key, c, eff,
                   k->fallback);
            // dropping another row's feature changes nothing
            GfxhostDevFeat g = all_features();
            drop(&g, (k->need + 1) % GFXHOST__FEAT_COUNT);
            EXPECT(gfxhost__dev_policy(k, c, &g) == k->by_class[c]);
        }
        EXPECT(gfxhost__dev_policy(k, 0, NULL) == NULL);     // no class: no row
        EXPECT(gfxhost__dev_policy(k, GFXHOST__DEV_CLASSES, NULL) == NULL);
    }
}

static void t_lib_policy_known_rows(void) {   // a few rows by name (CONTRACTS §1.2 r12 table)
    GfxhostDevFeat f = all_features();
    const GfxhostDevKnob *k = gfxhost__dev_knob_find("GFXHOST_COMPRESSED_ALIAS");
    CHECK(k != NULL);
    EXPECT(gfxhost__dev_policy(k, GFXHOST__DEV_LIBMALI, &f) == NULL);   // G610 with BC: the default "view"
    f.bc = false;                                                       // G57 / G615 / RK3576: no BC
    EXPECT_STR(gfxhost__dev_policy(k, GFXHOST__DEV_LIBMALI, &f), "decode");
    f = all_features();
    k = gfxhost__dev_knob_find("GFXHOST_DUAL_SRC_BLEND");
    CHECK(k != NULL);
    f.dual_src_blend = false;
    EXPECT_STR(gfxhost__dev_policy(k, GFXHOST__DEV_LIBMALI, &f), "emulate");
    f = all_features();
    k = gfxhost__dev_knob_find("NXGLUE_DEBUG_FEATURE:cb_vec4");
    CHECK(k != NULL);
    memset(&f, 0, sizeof f);                                            // no feature at all: CB_VEC4 has no floor
    EXPECT_STR(gfxhost__dev_policy(k, GFXHOST__DEV_LIBMALI, &f), "1");
    EXPECT(gfxhost__dev_policy(k, GFXHOST__DEV_PANVK, &f) == NULL);
}

static void t_lib_policy_precedence(void) {   // user value > device policy > device fact > core default
    GfxhostDevFeat f = all_features();
    const GfxhostDevKnob *k = gfxhost__dev_knob_find("NXGLUE_DEBUG_FEATURE:fast_minmax");
    CHECK(k != NULL);
    int src = -1;
    const uint32_t D = GFXHOST__DEV_DESKTOP, T = GFXHOST__DEV_TURNIP;
    // the Intel ANV case: desktop class (no row), the fact asks for 1; it wins over the core default "0"
    EXPECT_STR(gfxhost__dev_resolve(k, NULL, D, &f, "1", &src), "1");
    EXPECT(src == GFXHOST__DEV_SRC_FACT);
    EXPECT_STR(gfxhost__dev_resolve(k, "", D, &f, "1", &src), "1");     // an empty value is unset
    EXPECT(src == GFXHOST__DEV_SRC_FACT);
    // an explicit user value wins over the fact, both ways
    EXPECT_STR(gfxhost__dev_resolve(k, "0", D, &f, "1", &src), "0");
    EXPECT(src == GFXHOST__DEV_SRC_USER);
    EXPECT_STR(gfxhost__dev_resolve(k, "1", D, &f, NULL, &src), "1");
    EXPECT(src == GFXHOST__DEV_SRC_USER);
    // no fact, no row (RADV, NVIDIA, other desktop): the core default
    EXPECT_STR(gfxhost__dev_resolve(k, NULL, D, &f, NULL, &src), "0");
    EXPECT(src == GFXHOST__DEV_SRC_DEFAULT);
    // a class row (Turnip 1) wins over a fact and the default, the user still over the row
    EXPECT_STR(gfxhost__dev_resolve(k, NULL, T, &f, NULL, &src), "1");
    EXPECT(src == GFXHOST__DEV_SRC_POLICY);
    EXPECT_STR(gfxhost__dev_resolve(k, NULL, T, &f, "0", &src), "1");
    EXPECT(src == GFXHOST__DEV_SRC_POLICY);
    EXPECT_STR(gfxhost__dev_resolve(k, "0", T, &f, NULL, &src), "0");
    EXPECT(src == GFXHOST__DEV_SRC_USER);
    // no class known (features unreadable): fact, then default
    EXPECT_STR(gfxhost__dev_resolve(k, NULL, GFXHOST__DEV_CLASSES, NULL, "1", &src), "1");
    EXPECT(src == GFXHOST__DEV_SRC_FACT);
    EXPECT_STR(gfxhost__dev_resolve(k, NULL, GFXHOST__DEV_CLASSES, NULL, NULL, NULL), "0");
}

static void t_lib_policy_probe_lavapipe(void) {   // the probe on the CI device (CONTRACTS §4: lavapipe-host.json)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    const GfxhostDevFeat *f = &inst->feat;
    EXPECT(f->cond_render);
    EXPECT(f->geometry_shader);
    EXPECT(f->dual_src_blend);
    EXPECT(f->bc);
    EXPECT(!f->vs_ballot);
    EXPECT(f->fs_shuffle);   // (lavapipe: subgroup shuffles in fragment shaders)
    EXPECT(f->mesa);   // (llvmpipe: driverInfo "Mesa ...", VK_DRIVER_ID_MESA_LLVMPIPE)
    EXPECT(inst->dev.mesa);
    printf("    lavapipe: cond_render %d calibrated_ts %d geometry %d dual_src %d bc %d vs_ballot %d mesa %d\n", f->cond_render,
           f->calibrated_ts, f->geometry_shader, f->dual_src_blend, f->bc, f->vs_ballot, f->mesa);
    b2_destroy(&e);
}

static void t_lib_policy_be_caps(void) {   // backend split stage 3: BeCaps from what device creation enabled (white-box)
    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof props);
    props.limits.maxClipDistances = 8;
    GfxhostVkDev d;
    memset(&d, 0, sizeof d);
    d.props = &props;
    BeCaps c;
    memset(&c, 0xff, sizeof c);
    gfxhost__be_caps_vk(&d, &c);   // nothing optional enabled
    const uint32_t base_dyn = (BE_DYN_PRIMITIVE_RESTART << 1) - 1;   // the 16 fields of vulkan/exec_int.h DYN
    EXPECT(c.filled);
    EXPECT(c.mem_kinds == BE_MEM_SHADOW);
    for (int s = 0; s < BE_STAGES; s++) EXPECT(c.shader_gmem[s] == (BE_GMEM_ONE | BE_GMEM_WINDOWS));
    EXPECT(c.shader_gmem_write == (1u << BE_STAGE_CS));
    EXPECT(c.dyn_mask == base_dyn);
    EXPECT(!c.xfb && c.xfb_buffers == 0 && !c.bindless && !c.bindless_update_after_bind);
    EXPECT(c.fb_origin_upper_left && !c.depth_minus_one_native && c.clip_distances == 0);
    d.host_import = d.dmabuf = d.map_placed = d.sparse = d.bda = d.vtx_stores = d.frag_stores = d.vids = true;
    d.xfb = d.pool_on = d.pool_uab = d.clip_distance = true;
    d.xfb_buffers = 4;
    gfxhost__be_caps_vk(&d, &c);   // everything enabled
    EXPECT(c.mem_kinds == (BE_MEM_SHADOW | BE_MEM_IMPORT_HOST | BE_MEM_IMPORT_FD | BE_MEM_PLACED | BE_MEM_SPARSE));
    for (int s = 0; s < BE_STAGES; s++) EXPECT(c.shader_gmem[s] == (BE_GMEM_ONE | BE_GMEM_WINDOWS | BE_GMEM_POINTER));
    EXPECT(c.shader_gmem_write == (1u << BE_STAGES) - 1);
    EXPECT(c.dyn_mask == (base_dyn | BE_DYN_VERTEX_INPUT));
    EXPECT(c.xfb && c.xfb_buffers == 4 && c.bindless && c.bindless_update_after_bind && c.clip_distances == 8);
    d.xfb = d.pool_on = false;   // (counts and update-after-bind only with the feature)
    gfxhost__be_caps_vk(&d, &c);
    EXPECT(c.xfb_buffers == 0 && !c.bindless_update_after_bind);
    // the CI device (lavapipe): a real creation
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    gfxhost__be_caps_vk(&inst->vk, &c);
    EXPECT(c.filled && (c.mem_kinds & BE_MEM_SHADOW) && (c.dyn_mask & base_dyn) == base_dyn);
    EXPECT(c.shader_gmem[BE_STAGE_FS] & BE_GMEM_ONE);
    printf("    lavapipe: mem_kinds %#x gmem %#x write %#x dyn %#x xfb %d/%u bindless %d clip %u\n", c.mem_kinds,
           c.shader_gmem[BE_STAGE_FS], c.shader_gmem_write, c.dyn_mask, c.xfb, c.xfb_buffers, c.bindless, c.clip_distances);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_lib_policy_table_shape, " one knob table; CONTRACTS §1.2 r12 (white-box)"),
    TH_CASE(t_lib_policy_feature_floor, "CONTRACTS §1.2 r12 feature floor (white-box)"),
    TH_CASE(t_lib_policy_known_rows, "CONTRACTS §1.2 r12 rows; (white-box)"),
    TH_CASE(t_lib_policy_precedence, "user > device policy > device fact > core default (white-box)"),
    TH_CASE(t_lib_policy_probe_lavapipe, "CONTRACTS §4 CI device (white-box)"),
    TH_CASE(t_lib_policy_be_caps, "backend split stage 3: BeCaps (white-box)"),
};
TH_MAIN(cases)
