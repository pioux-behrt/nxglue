// SPDX-License-Identifier: MIT
// test-core: the driver quirk registry (src/device/quirks.tsv -> quirks_table.inc, src/device/vulkan/quirks.c) without a GPU:
// the table, the per-vendor driverVersion decode, version / api / pci / name ranges, the NXGLUE_DEBUG_FACT=quirks override, the
// startup line, and the migration check: on every captured kind of device the rows give exactly the values the
// hand-written vendor / driver checks gave before the registry (old_facts below is that code, kept as the oracle).
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <vulkan/vulkan.h>

#include "../../src/device/quirks.h"

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static GfxhostQuirkKey key(uint32_t vendor, uint32_t device, uint32_t drv, uint32_t ver, uint32_t api, const char *name,
                           const char *info, int type, uint8_t os) {
    GfxhostQuirkKey k = {.vendor = vendor, .device = device, .driver_id = drv, .driver_version = ver, .api_version = api,
                         .name = name, .driver_info = info, .integrated = type == 1, .discrete = type == 2, .os = os};
    // (policy.c gfxhost__dev_is_mesa, as the device pick fills it)
    k.mesa = (info && strncmp(info, "Mesa ", 5) == 0) || drv == VK_DRIVER_ID_MESA_RADV || drv == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA ||
             drv == VK_DRIVER_ID_MESA_LLVMPIPE || drv == VK_DRIVER_ID_MESA_TURNIP || drv == VK_DRIVER_ID_MESA_V3DV ||
             drv == VK_DRIVER_ID_MESA_PANVK || drv == VK_DRIVER_ID_MESA_VENUS || drv == VK_DRIVER_ID_MESA_DOZEN ||
             drv == VK_DRIVER_ID_MESA_NVK || drv == VK_DRIVER_ID_IMAGINATION_OPEN_SOURCE_MESA;
    return k;
}
static uint8_t val(const GfxhostQuirkKey *k, const char *ov, int field) {
    GfxhostQuirkResult r;
    gfxhost__quirks_resolve(k, ov, &r);
    return r.v[field];
}

// ---- the checks as they were written before the registry (policy.c gfxhost__dev_info and the call sites)
typedef struct { uint8_t v[GFXHOST__QF_COUNT]; } Old;
static Old old_facts(const GfxhostQuirkKey *k) {
    Old o;
    memset(&o, 0, sizeof o);
    bool arm = k->vendor == 0x13B5u, qcom = k->vendor == 0x5143u, intel = k->vendor == 0x8086u, amd = k->vendor == 0x1002u,
         nvidia = k->vendor == 0x10DEu, radv = strstr(k->name, "RADV") != NULL;
    uint32_t d = k->driver_id, v = k->driver_version;
    bool win = k->os == GFXHOST__QUIRK_OS_WINDOWS;
    o.v[GFXHOST__QF_heap_dmabuf_default] = radv || d == VK_DRIVER_ID_MESA_PANVK;
    o.v[GFXHOST__QF_cb_rows_default] = d == VK_DRIVER_ID_MESA_TURNIP;
    o.v[GFXHOST__QF_fast_minmax_default] = d == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;
    o.v[GFXHOST__QF_i2f_rne_default] = d == VK_DRIVER_ID_MESA_TURNIP;
    o.v[GFXHOST__QF_overlap_default] = d == VK_DRIVER_ID_MESA_TURNIP || d == VK_DRIVER_ID_MESA_PANVK || d == VK_DRIVER_ID_ARM_PROPRIETARY;
    o.v[GFXHOST__QF_overlap_safety_default] = d == VK_DRIVER_ID_ARM_PROPRIETARY ? 7 : 0;
    o.v[GFXHOST__QF_overlap_group_default] = d != VK_DRIVER_ID_ARM_PROPRIETARY || (k->driver_info && strstr(k->driver_info, "malisx2") != NULL);   // (overlap_group_malisx2: MaliSX2 reports the Arm id)
    o.v[GFXHOST__QF_cb_release_default] = d == VK_DRIVER_ID_ARM_PROPRIETARY;
    o.v[GFXHOST__QF_radv_vb_mask_bug] = d == VK_DRIVER_ID_MESA_RADV &&
                                        (VK_VERSION_MAJOR(v) < 26 || (VK_VERSION_MAJOR(v) == 26 && VK_VERSION_MINOR(v) < 1));
    uint32_t hi = k->device >> 8;
    bool gen9 = hi == 0x19 || hi == 0x59 || hi == 0x3e || hi == 0x9b || hi == 0x87 || hi == 0x31 ||
                ((hi == 0x0a || hi == 0x1a || hi == 0x5a) && (k->device & 0xf0) == 0x80);
    o.v[GFXHOST__QF_intel_srgb_no_ccs_e] = intel && gen9;
    o.v[GFXHOST__QF_lean_usage_off_default] = intel && gen9 && d == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;   // (Gen9 train, main 59cf91d5)
    o.v[GFXHOST__QF_astc_5x5_decode] = intel && gen9 && d == VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA;          // (Gen9 train, main 06fb1133)
    o.v[GFXHOST__QF_heap_import_faults] = win && amd && k->integrated;                                       // (amd_win_igpu)
    o.v[GFXHOST__QF_dyn_vertex_off] = win && intel && k->api_version <= VK_MAKE_API_VERSION(0, 1, 3, 215);    // (intel_win_legacy)
    o.v[GFXHOST__QF_split_barrier_default] = arm;        // exec.c split_barrier
    o.v[GFXHOST__QF_opt_fs_default] = arm;               // shaders.c opt_stage
    o.v[GFXHOST__QF_soft_write_tracking_default] = arm;  // exec.c gmem_userptr
    o.v[GFXHOST__QF_region_import_host_copy] = !arm;     // exec.c region import
    o.v[GFXHOST__QF_structured_default] = arm || qcom;   // exec.c maxwell_glsl_structured
    o.v[GFXHOST__QF_push_cb_default] = arm || qcom;      // exec.c maxwell_glsl_push
    o.v[GFXHOST__QF_stack_vars_default] = intel;         // exec.c + api/xlat.c stack vars
    o.v[GFXHOST__QF_placeholder_color_default] = intel;  // exec.c placeholder colour
    o.v[GFXHOST__QF_heap_whole_userptr] = amd;           // exec.c heap_whole_userptr
    o.v[GFXHOST__QF_host_import_heap_off] = nvidia;      // exec.c host import
    o.v[GFXHOST__QF_heap_lazy_chunks] = radv;            // vulkan/device.c lazy_heap_predicted
    o.v[GFXHOST__QF_pipeline_binary_default] = d == VK_DRIVER_ID_AMD_PROPRIETARY || d == VK_DRIVER_ID_AMD_OPEN_SOURCE;
    o.v[GFXHOST__QF_asr_left_out] = intel && k->mesa;                // exec_present.c vk_temporal_device (Intel ANV)
    o.v[GFXHOST__QF_fsr3_desktop_vendor] = amd || nvidia || intel;   // exec_present.c vk_fsr3_gpu
    o.v[GFXHOST__QF_easu_fp16_default] = d == VK_DRIVER_ID_ARM_PROPRIETARY || d == VK_DRIVER_ID_MESA_TURNIP;   // easu_fp16: A/B 12-04 (libmali, Turnip win; RADV no row)
    o.v[GFXHOST__QF_region_window_mb_default] = radv ? 4 : 0;        // exec_mirror.c region_window (RADV 4 MB window)
    return o;
}

static const char *const FIELD_NAMES[] = {
#define FN(f) #f,
    GFXHOST__QUIRK_FIELDS(FN)
#undef FN
};

static void t_table(void) {
    uint32_t n = gfxhost__quirk_count();
    CHECK(n > 0 && n <= 64);
    for (uint32_t i = 0; i < n; i++) {
        const GfxhostQuirkRow *r = gfxhost__quirk_at(i);
        CHECK(r && r->id && *r->id);
        CHECK(r->field < GFXHOST__QF_COUNT);
        CHECK(r->evidence && *r->evidence && r->retest && r->probe);
        CHECK(gfxhost__quirk_find(r->id) == (int)i);   // (ids unique)
        CHECK(r->n_driver <= 4);
    }
    CHECK(gfxhost__quirk_at(n) == NULL);
    CHECK(gfxhost__quirk_find("no_such_row") == -1);
    int i = gfxhost__quirk_find("radv_vb_mask");
    CHECK(i >= 0);
    if (i >= 0) {
        const GfxhostQuirkRow *r = gfxhost__quirk_at((uint32_t)i);
        CHECK(r->n_driver == 1 && r->driver[0] == VK_DRIVER_ID_MESA_RADV && r->ver_kind == 1 && !r->has_lo && r->has_hi);
        CHECK(r->hi[0] == 26 && r->hi[1] == 1 && r->hi[2] == 0);
    }
    CHECK(sizeof FIELD_NAMES / sizeof FIELD_NAMES[0] == GFXHOST__QF_COUNT);
}

static void t_decode(void) {
    uint16_t v[4];
    // the dumps in nvn-vk/*.vulkaninfo.json: Turnip 26.1.3 (Dragon), libmali g29p1 (rock5), PanVK 26.2.4 (rock5)
    gfxhost__drv_version_decode(0x5143, VK_DRIVER_ID_MESA_TURNIP, 109056003u, v);
    CHECK(v[0] == 26 && v[1] == 1 && v[2] == 3 && v[3] == 0);
    gfxhost__drv_version_decode(0x13B5, VK_DRIVER_ID_ARM_PROPRIETARY, 121638912u, v);
    CHECK(v[0] == 29 && v[1] == 1 && v[2] == 0);
    gfxhost__drv_version_decode(0x13B5, VK_DRIVER_ID_MESA_PANVK, 109060100u, v);
    CHECK(v[0] == 26 && v[1] == 2 && v[2] == 4);
    // NVIDIA 535.104.5: 10 / 8 / 8 / 6 bits
    uint32_t nv = (535u << 22) | (104u << 14) | (5u << 6);
    gfxhost__drv_version_decode(0x10DE, VK_DRIVER_ID_NVIDIA_PROPRIETARY, nv, v);
    CHECK(v[0] == 535 && v[1] == 104 && v[2] == 5 && v[3] == 0);
    // NVK is Mesa: VK_MAKE_VERSION even on NVIDIA's vendor id
    gfxhost__drv_version_decode(0x10DE, VK_DRIVER_ID_MESA_NVK, VK_MAKE_VERSION(26, 0, 4), v);
    CHECK(v[0] == 26 && v[1] == 0 && v[2] == 4);
    // Intel's Windows driver 101.4644: 18 / 14 bits
    gfxhost__drv_version_decode(0x8086, VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, (101u << 14) | 4644u, v);
    CHECK(v[0] == 101 && v[1] == 4644 && v[2] == 0);
}

static void t_ranges(void) {
    const uint8_t L = GFXHOST__QUIRK_OS_LINUX, W = GFXHOST__QUIRK_OS_WINDOWS;
    const uint32_t api = VK_MAKE_API_VERSION(0, 1, 4, 305);
    // RADV before 26.1 (hi exclusive)
    struct { uint32_t ver; uint8_t want; } radv[] = {{VK_MAKE_VERSION(25, 2, 8), 1}, {VK_MAKE_VERSION(26, 0, 3), 1}, {VK_MAKE_VERSION(26, 0, 4), 1},
                                                     {VK_MAKE_VERSION(26, 1, 0), 0}, {VK_MAKE_VERSION(26, 2, 4), 0}, {VK_MAKE_VERSION(27, 0, 0), 0},
                                                     {VK_MAKE_VERSION(24, 3, 0), 1}};
    for (size_t i = 0; i < sizeof radv / sizeof radv[0]; i++) {
        GfxhostQuirkKey k = key(0x1002, 0x15bf, VK_DRIVER_ID_MESA_RADV, radv[i].ver, api, "AMD Radeon 780M (RADV PHOENIX)", "Mesa", 1, L);
        CHECK(val(&k, NULL, GFXHOST__QF_radv_vb_mask_bug) == radv[i].want);
    }
    {   // the same version on another driver: no
        GfxhostQuirkKey k = key(0x1002, 0x15bf, VK_DRIVER_ID_AMD_OPEN_SOURCE, VK_MAKE_VERSION(25, 2, 8), api, "AMD Radeon 780M", "", 1, L);
        CHECK(val(&k, NULL, GFXHOST__QF_radv_vb_mask_bug) == 0);
    }
    // apiVersion range + os: Intel's frozen Windows driver (<= 1.3.215)
    struct { uint32_t api; uint8_t os; uint8_t want; } iw[] = {{VK_MAKE_API_VERSION(0, 1, 3, 215), W, 1}, {VK_MAKE_API_VERSION(0, 1, 2, 182), W, 1},
                                                              {VK_MAKE_API_VERSION(0, 1, 3, 216), W, 0}, {VK_MAKE_API_VERSION(0, 1, 4, 0), W, 0},
                                                              {VK_MAKE_API_VERSION(0, 1, 3, 215), L, 0}};
    for (size_t i = 0; i < sizeof iw / sizeof iw[0]; i++) {
        GfxhostQuirkKey k = key(0x8086, 0x3e92, VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, (101u << 14) | 4644u, iw[i].api,
                                "Intel(R) UHD Graphics 630", "", 1, iw[i].os);
        CHECK(val(&k, NULL, GFXHOST__QF_dyn_vertex_off) == iw[i].want);
    }
    // pci patterns: Gen9 / 9.5 Intel
    struct { uint32_t vendor, dev; uint8_t want; } pc[] = {{0x8086, 0x3e92, 1}, {0x8086, 0x9bc5, 1}, {0x8086, 0x5917, 1}, {0x8086, 0x1912, 1},
                                                          {0x8086, 0x87c0, 1}, {0x8086, 0x3184, 1}, {0x8086, 0x0a84, 1}, {0x8086, 0x1a85, 1},
                                                          {0x8086, 0x5a85, 1}, {0x8086, 0x0a94, 0}, {0x8086, 0x4680, 0}, {0x8086, 0x8a52, 0},
                                                          {0x8086, 0x13e92, 0}, {0x1002, 0x3e92, 0}};
    for (size_t i = 0; i < sizeof pc / sizeof pc[0]; i++) {
        GfxhostQuirkKey k = key(pc[i].vendor, pc[i].dev, VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, VK_MAKE_VERSION(26, 0, 0), api, "Intel(R) Graphics", "Mesa", 1, L);
        CHECK(val(&k, NULL, GFXHOST__QF_intel_srgb_no_ccs_e) == pc[i].want);
    }
    {   // device terms: integrated + os (the Windows AMD iGPU)
        GfxhostQuirkKey k = key(0x1002, 0x15bf, VK_DRIVER_ID_AMD_PROPRIETARY, 0, api, "AMD Radeon 780M Graphics", "", 1, W);
        CHECK(val(&k, NULL, GFXHOST__QF_heap_import_faults) == 1);
        k.integrated = false, k.discrete = true;
        CHECK(val(&k, NULL, GFXHOST__QF_heap_import_faults) == 0);
        k.integrated = true, k.discrete = false, k.os = L;
        CHECK(val(&k, NULL, GFXHOST__QF_heap_import_faults) == 0);
    }
    {   // later rows override earlier ones: overlap_group_all then overlap_group_libmali
        GfxhostQuirkKey lm = key(0x13B5, 0xa8670000u, VK_DRIVER_ID_ARM_PROPRIETARY, 121638912u, api, "Mali-G610 MC4", "v1.g29p1", 1, L);
        GfxhostQuirkKey pv = key(0x13B5, 0xa8670000u, VK_DRIVER_ID_MESA_PANVK, 109060100u, api, "Mali-G610 MC4", "Mesa 26.2.4", 1, L);
        CHECK(val(&lm, NULL, GFXHOST__QF_overlap_group_default) == 0);
        CHECK(val(&pv, NULL, GFXHOST__QF_overlap_group_default) == 1);
        CHECK(val(&lm, NULL, GFXHOST__QF_overlap_safety_default) == 7);
    }
}

static void t_override(void) {
    const uint32_t api = VK_MAKE_API_VERSION(0, 1, 4, 305);
    GfxhostQuirkKey radv = key(0x1002, 0x15bf, VK_DRIVER_ID_MESA_RADV, VK_MAKE_VERSION(26, 0, 4), api, "AMD Radeon 780M (RADV PHOENIX)", "Mesa 26.0.4", 1,
                               GFXHOST__QUIRK_OS_LINUX);
    GfxhostQuirkKey lm = key(0x13B5, 0xa8670000u, VK_DRIVER_ID_ARM_PROPRIETARY, 121638912u, api, "Mali-G610 MC4", "v1.g29p1", 1, GFXHOST__QUIRK_OS_LINUX);
    CHECK(val(&radv, NULL, GFXHOST__QF_cb_rows_default) == 0);
    CHECK(val(&radv, "+cb_rows_turnip", GFXHOST__QF_cb_rows_default) == 1);   // forced on: applied on any device
    CHECK(val(&radv, "cb_rows_turnip", GFXHOST__QF_cb_rows_default) == 1);    // (no sign: on)
    CHECK(val(&radv, "-radv_vb_mask", GFXHOST__QF_radv_vb_mask_bug) == 0);     // forced off: skipped
    CHECK(val(&radv, " -radv_vb_mask , +radv_vb_mask", GFXHOST__QF_radv_vb_mask_bug) == 1);   // (the last word wins)
    CHECK(val(&lm, "-overlap_group_libmali", GFXHOST__QF_overlap_group_default) == 1);       // the earlier * row shows through
    CHECK(val(&lm, "-overlap_group_all,-overlap_group_libmali", GFXHOST__QF_overlap_group_default) == 0);
    GfxhostQuirkResult r;
    gfxhost__quirks_resolve(&radv, "+cb_rows_turnip,-heap_lazy_radv,bogus,-also_bogus", &r);
    CHECK(!strcmp(r.unknown, "bogus,also_bogus"));
    int ic = gfxhost__quirk_find("cb_rows_turnip"), il = gfxhost__quirk_find("heap_lazy_radv"), iv = gfxhost__quirk_find("radv_vb_mask");
    CHECK(ic >= 0 && il >= 0 && iv >= 0);
    CHECK((r.forced_on >> ic) & 1);
    CHECK((r.forced_off >> il) & 1);
    CHECK((r.applied >> iv) & 1);
    CHECK(!((r.applied >> il) & 1));
    CHECK(r.v[GFXHOST__QF_heap_lazy_chunks] == 0 && r.v[GFXHOST__QF_heap_dmabuf_default] == 1);
    char line[1600];
    gfxhost__quirk_line(&r, radv.driver_id, line, sizeof line);
    CHECK(strstr(line, "version 26.0.4") && strstr(line, "radv_vb_mask") && strstr(line, "heap_dmabuf_radv"));
    CHECK(strstr(line, "forced on cb_rows_turnip") && strstr(line, "forced off heap_lazy_radv") && strstr(line, "unknown ids bogus,also_bogus"));
    char sum[16];
    snprintf(sum, sizeof sum, "table %08x", gfxhost__quirk_table_sum());
    CHECK(strstr(line, sum) == line);
    gfxhost__quirks_resolve(&radv, NULL, &r);
    gfxhost__quirk_line(&r, radv.driver_id, line, sizeof line);
    CHECK(!strstr(line, "forced") && !strstr(line, "unknown"));
    GfxhostQuirkKey sw = key(0x10005, 0, VK_DRIVER_ID_MESA_LLVMPIPE, VK_MAKE_VERSION(25, 2, 8), api, "llvmpipe (LLVM 19.1.7, 256 bits)", "Mesa 25.2.8", 0,
                             GFXHOST__QUIRK_OS_LINUX);
    gfxhost__quirks_resolve(&sw, "", &r);
    gfxhost__quirk_line(&r, sw.driver_id, line, sizeof line);
    CHECK(strstr(line, "rows overlap_group_all region_host_copy_import_all") != NULL);
    gfxhost__quirk_line(&r, sw.driver_id, line, 8);   // (a short buffer is cut, not overrun)
    CHECK(strlen(line) == 7);
}

// every captured kind of device, on Linux and on Windows: the rows == the old hand-written checks, field by field
static void t_migration(void) {
    const uint32_t a14 = VK_MAKE_API_VERSION(0, 1, 4, 305), a13 = VK_MAKE_API_VERSION(0, 1, 3, 215), a13n = VK_MAKE_API_VERSION(0, 1, 3, 280);
    struct { uint32_t vendor, dev, drv, ver, api; const char *name, *info; int type; } d[] = {
        {0x13B5, 0xa8670000u, VK_DRIVER_ID_ARM_PROPRIETARY, 121638912u, a14, "Mali-G610 MC4", "v1.g29p1-11eac1", 1},
        {0x13B5, 0xa8670000u, VK_DRIVER_ID_MESA_PANVK, 109060100u, a14, "Mali-G610 MC4", "Mesa 26.2.4", 1},
        {0x13B5, 0xa8670000u, VK_DRIVER_ID_MESA_PANVK, VK_MAKE_VERSION(25, 3, 6), a14, "Mali-G610 MC4", "Mesa 25.3.6", 1},
        {0x13B5, 0x74021000u, VK_DRIVER_ID_ARM_PROPRIETARY, VK_MAKE_VERSION(24, 0, 0), a13n, "Mali-G57", "malisx2 r1", 1},
        {0x5143, 0x43050a01u, VK_DRIVER_ID_MESA_TURNIP, 109056003u, a14, "Turnip Adreno (TM) 643", "Mesa 26.1.3", 1},
        {0x5143, 0x43050a01u, VK_DRIVER_ID_QUALCOMM_PROPRIETARY, 0x80000000u | (512u << 22) | (615u << 12), a13n, "Adreno (TM) 643", "", 1},
        {0x1002, 0x15bf, VK_DRIVER_ID_MESA_RADV, VK_MAKE_VERSION(26, 0, 4), a14, "AMD Radeon 780M (RADV PHOENIX)", "Mesa 26.0.4", 1},
        {0x1002, 0x15bf, VK_DRIVER_ID_MESA_RADV, VK_MAKE_VERSION(25, 2, 8), a14, "AMD Radeon 780M (RADV PHOENIX)", "Mesa 25.2.8", 1},
        {0x1002, 0x743f, VK_DRIVER_ID_MESA_RADV, VK_MAKE_VERSION(26, 1, 0), a14, "AMD Radeon RX 6400 (RADV NAVI24)", "Mesa 26.1.0", 2},
        {0x1002, 0x1638, VK_DRIVER_ID_MESA_RADV, VK_MAKE_VERSION(26, 0, 4), a14, "AMD Radeon Graphics (RADV RENOIR)", "Mesa 26.0.4", 1},
        {0x1002, 0x15bf, VK_DRIVER_ID_AMD_PROPRIETARY, VK_MAKE_VERSION(2, 0, 300), a13n, "AMD Radeon 780M Graphics", "24.10.1", 1},
        {0x1002, 0x743f, VK_DRIVER_ID_AMD_OPEN_SOURCE, VK_MAKE_VERSION(2, 0, 300), a13n, "AMD Radeon RX 6400", "AMDVLK", 2},
        {0x8086, 0x3e92, VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, VK_MAKE_VERSION(23, 2, 1), a13n, "Intel(R) UHD Graphics 630 (CFL GT2)", "Mesa 23.2.1", 1},
        {0x8086, 0x4680, VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, VK_MAKE_VERSION(27, 0, 0), a14, "Intel(R) UHD Graphics 770 (ADL-S GT1)", "Mesa 27.0.0-devel", 1},
        {0x8086, 0x3e92, VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, (100u << 14) | 9466u, a13, "Intel(R) UHD Graphics 630", "", 1},
        {0x8086, 0x4680, VK_DRIVER_ID_INTEL_PROPRIETARY_WINDOWS, (101u << 14) | 6083u, a13n, "Intel(R) UHD Graphics 770", "", 1},
        {0x8086, 0x5a85, VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, VK_MAKE_VERSION(26, 0, 0), a13n, "Intel(R) HD Graphics 500 (APL 2)", "Mesa 26.0.0", 1},
        {0x10DE, 0x1f08, VK_DRIVER_ID_NVIDIA_PROPRIETARY, (580u << 22) | (95u << 14) | (5u << 6), a14, "NVIDIA GeForce RTX 2060", "580.95.05", 2},
        {0x10DE, 0x1f08, VK_DRIVER_ID_MESA_NVK, VK_MAKE_VERSION(26, 0, 4), a14, "NVIDIA GeForce RTX 2060 (NVK TU106)", "Mesa 26.0.4", 2},
        {0x10005, 0, VK_DRIVER_ID_MESA_LLVMPIPE, VK_MAKE_VERSION(25, 2, 8), a14, "llvmpipe (LLVM 19.1.7, 256 bits)", "Mesa 25.2.8", 0},
        {0x106B, 0x1a020208u, VK_DRIVER_ID_MOLTENVK, 10203u, VK_MAKE_API_VERSION(0, 1, 2, 296), "Apple M1", "1.2.10", 1},
    };
    int n_dev = 0;
    for (size_t i = 0; i < sizeof d / sizeof d[0]; i++)
        for (uint8_t os = GFXHOST__QUIRK_OS_LINUX; os <= GFXHOST__QUIRK_OS_WINDOWS; os++) {
            GfxhostQuirkKey k = key(d[i].vendor, d[i].dev, d[i].drv, d[i].ver, d[i].api, d[i].name, d[i].info, d[i].type, os);
            GfxhostQuirkResult r;
            gfxhost__quirks_resolve(&k, NULL, &r);
            Old o = old_facts(&k);
            for (int f = 0; f < GFXHOST__QF_COUNT; f++)
                if (r.v[f] != o.v[f]) {
                    fprintf(stderr, "FAIL migration: %s (%s) os %u: %s = %u, the old check gave %u\n", d[i].name, d[i].info, os,
                            FIELD_NAMES[f], r.v[f], o.v[f]);
                    fails++;
                }
            n_dev++;
        }
    printf("  migration: %d device / OS cases x %d fields equal the old checks\n", n_dev, (int)GFXHOST__QF_COUNT);
}

int main(void) {
    t_table();
    t_decode();
    t_ranges();
    t_override();
    t_migration();
    if (fails) { fprintf(stderr, "t_core_quirks: %d FAIL\n", fails); return 1; }
    printf("PASS t_core_quirks (%u rows, %d fields)\n", gfxhost__quirk_count(), (int)GFXHOST__QF_COUNT);
    return 0;
}
