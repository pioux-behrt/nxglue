// tests/core/t_core_upscaler.c: the temporal upscaler's state (src/nvn/temporal.c; CONTRACTS §1.38, HOST_ABI 31): the
// port hook (gfxhost_temporal_enable) and the debug force, the [video] row upscaler_temporal (default off: nothing on),
// the device's answer, the context decisions across resizes (allocations only on create / recreate), the GPU class
// where it is unavailable (asr-menu-gate: Mali, Adreno, non-x86 integrated; a saved ON falls back to off). No GPU.
// SPDX-License-Identifier: MIT
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "host.h"
#include "temporal.h"
#include "temporal_math.h"
#include "gfxhost_entry.h"
#include "gfxhost_settings.h"
#include "menu.h"
#include "../../src/device/device.h"

int gfxhost__sv_upscaler_temporal(void);   // (settings_video.c: the row value in effect)
const char *gfxhost__sv_upscaler_temporal_from(void);   // (settings_video.c: where it came from)
void gfxhost__sv_test_reset(void);   // (settings_video.c)

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static const char *row, *force;
static const char *f_setting(void *ctx, const char *k) {
    (void)ctx;
    if (!strcmp(k, "NXGLUE_UPSCALER_TEMPORAL")) return row;
    if (!strcmp(k, "NXGLUE_DEBUG_TEST:upscaler_temporal_force")) return force;
    return NULL;
}

static void t_hook(void) {
    gfxhost__temporal_test_reset();
    // no port call, no force: not offered, not wanted, off whatever the device says
    CHECK(!gfxhost__temporal_offered() && !gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == 0);
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    CHECK(gfxhost__temporal_enable(&t) == 0);   // (after the device: refused)
    gfxhost__temporal_test_reset();
    CHECK(gfxhost__temporal_enable(NULL) == 0);
    GfxhostTemporal small = {.size = 8, .flags = GFXHOST_TEMPORAL_OPT_IN};
    CHECK(gfxhost__temporal_enable(&small) == 0 && !gfxhost__temporal_offered());
    GfxhostTemporal nopt = {.size = sizeof nopt};
    CHECK(gfxhost__temporal_enable(&nopt) == 1 && !gfxhost__temporal_offered());   // (declared, not opted in)
    CHECK(gfxhost__temporal_enable(&t) == 1 && gfxhost__temporal_offered());
    GfxhostTemporal p;
    gfxhost__temporal_params(&p);
    CHECK(p.camera_near == 0.1f && p.camera_far == 1000.0f && p.fov_y == 1.0f && p.reactive_max == 0.9f);
}

static void t_row(void) {
    // opted in, the row off (the default): wanted false, on 0 (the present path's one int)
    gfxhost__temporal_test_reset();
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN | GFXHOST_TEMPORAL_DEPTH_INVERTED, .camera_near = 0.5f,
                         .camera_far = 200.0f, .reactive_max = 0.5f};
    CHECK(gfxhost__temporal_enable(&t) == 1);
    CHECK(gfxhost__temporal_offered() && !gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == 0 && gfxhost__temporal_offered());   // (offered: the row shows)
    GfxhostTemporal p;
    gfxhost__temporal_params(&p);
    CHECK(p.camera_near == 0.5f && p.camera_far == 200.0f && p.reactive_max == 0.5f && (p.flags & GFXHOST_TEMPORAL_DEPTH_INVERTED));
}

static void t_device_no(void) {
    // a device that cannot run it: not offered (the row hides), off
    gfxhost__temporal_test_reset();
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    gfxhost__temporal_enable(&t);
    gfxhost__temporal_device(false, "subgroup quad operations in compute");
    CHECK(gfxhost__temporal_on == 0 && !gfxhost__temporal_offered());
}

static void t_force(void) {
    gfxhost__temporal_test_reset();
    force = "1";
    CHECK(gfxhost__temporal_offered());
    force = "0";
    CHECK(!gfxhost__temporal_offered());
    force = NULL;
}

static void t_gpu_class(void) {
    // the fact: by vendor id or driver id; other integrated GPUs only off x86; discrete and x86 integrated offered
    CHECK(gfxhost__dev_temporal_class(0x13B5, VK_DRIVER_ID_ARM_PROPRIETARY, true, false) == GFXHOST__TCLASS_MALI);   // (libmali)
    CHECK(gfxhost__dev_temporal_class(0x13B5, VK_DRIVER_ID_MESA_PANVK, true, false) == GFXHOST__TCLASS_MALI);        // (PanVK)
    CHECK(gfxhost__dev_temporal_class(0, VK_DRIVER_ID_MESA_PANVK, false, true) == GFXHOST__TCLASS_MALI);              // (by driver id alone)
    CHECK(gfxhost__dev_temporal_class(0x5143, VK_DRIVER_ID_MESA_TURNIP, true, false) == GFXHOST__TCLASS_ADRENO);     // (Turnip)
    CHECK(gfxhost__dev_temporal_class(0x5143, VK_DRIVER_ID_QUALCOMM_PROPRIETARY, true, false) == GFXHOST__TCLASS_ADRENO);
    CHECK(gfxhost__dev_temporal_class(0x1010, VK_DRIVER_ID_IMAGINATION_PROPRIETARY, true, false) == GFXHOST__TCLASS_OTHER);   // (other arm iGPU)
    CHECK(gfxhost__dev_temporal_class(0x106B, 26, true, false) == GFXHOST__TCLASS_OTHER);                              // (Apple, Honeykrisp)
    CHECK(gfxhost__dev_temporal_class(0x10005, VK_DRIVER_ID_MESA_LLVMPIPE, false, true) == GFXHOST__TCLASS_OTHER);     // (lavapipe on x86)
    CHECK(gfxhost__dev_temporal_class(0x1002, VK_DRIVER_ID_MESA_RADV, true, true) == GFXHOST__TCLASS_DESKTOP);        // (780M, Vega 8)
    CHECK(gfxhost__dev_temporal_class(0x1002, VK_DRIVER_ID_MESA_RADV, false, true) == GFXHOST__TCLASS_DESKTOP);       // (RX 6400)
    CHECK(gfxhost__dev_temporal_class(0x1002, VK_DRIVER_ID_MESA_RADV, false, false) == GFXHOST__TCLASS_DESKTOP);      // (a dGPU on an arm64 host)
    CHECK(gfxhost__dev_temporal_class(0x8086, VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, true, true) == GFXHOST__TCLASS_DESKTOP);
    CHECK(gfxhost__dev_temporal_class(0x10DE, VK_DRIVER_ID_NVIDIA_PROPRIETARY, false, true) == GFXHOST__TCLASS_DESKTOP);

    // opted in, the row set to off (the default auto would pick SGSR2 Quality here: t_auto), a slow GPU: the row shows
    // (offered) as unavailable; nothing on
    gfxhost__temporal_test_reset();
    row = "off", force = NULL;
    gfxhost__sv_test_reset();
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    CHECK(gfxhost__temporal_enable(&t) == 1);
    CHECK(gfxhost__temporal_unavailable() == NULL);   // (no GPU picked yet)
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    CHECK(gfxhost__temporal_offered() && gfxhost__temporal_unavailable() != NULL && !gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == 0 && gfxhost__temporal_offered() && gfxhost__temporal_unavailable() != NULL);

    // a saved ON (ASR Quality) on that GPU falls back to off: not wanted (no device features), not on
    gfxhost__temporal_test_reset();
    row = "quality";
    gfxhost__sv_test_reset();
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_ADRENO);
    CHECK(!gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == 0);

    // SGSR2 is not gated: a saved SGSR2 value on the slow GPU is wanted and on; Arm ASR values are not offered, SGSR2 and off are
    gfxhost__temporal_test_reset();
    row = "sgsr2_quality";
    gfxhost__sv_test_reset();
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    CHECK(gfxhost__temporal_unavailable() != NULL && gfxhost__temporal_wanted());
    CHECK(gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_OFF) && !gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_ASR_QUALITY) &&
          !gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_ASR_ULTRA) && gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_SGSR2_QUALITY) &&
          gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_SGSR2_ULTRA));
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == GFXHOST__TEMPORAL_SGSR2_QUALITY);
    row = "quality";   // (the blocks below saved ASR Quality)
    gfxhost__sv_test_reset();

    // the debug force still turns it on there (tests)
    gfxhost__temporal_test_reset();
    force = "1";
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_ADRENO);
    CHECK(gfxhost__temporal_unavailable() == NULL && gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == GFXHOST__TEMPORAL_ASR_QUALITY);
    force = NULL;

    // a desktop GPU (no class): the saved ON is used
    gfxhost__temporal_test_reset();
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_DESKTOP);
    CHECK(gfxhost__temporal_unavailable() == NULL && gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == GFXHOST__TEMPORAL_ASR_QUALITY);

    // not opted in on a slow GPU: hidden as before (not offered, not "unavailable")
    gfxhost__temporal_test_reset();
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    CHECK(!gfxhost__temporal_offered() && gfxhost__temporal_unavailable() == NULL);
    row = NULL;
    gfxhost__sv_test_reset();
}

static void t_decide(void) {
    GfxhostTemporalShape w = {.render_w = 1280, .render_h = 720, .out_w = 1920, .out_h = 1080, .preset = 2};
    CHECK(gfxhost__temporal_decide(NULL, &w) == GFXHOST__UP_CREATE);
    GfxhostTemporalShape have = w;
    CHECK(gfxhost__temporal_decide(&have, &w) == GFXHOST__UP_KEEP);   // (every frame after: no allocation)
    GfxhostTemporalShape r = w;
    r.out_w = 2560, r.out_h = 1440;   // (a window resize)
    CHECK(gfxhost__temporal_decide(&have, &r) == GFXHOST__UP_RECREATE);
    have = r;
    CHECK(gfxhost__temporal_decide(&have, &r) == GFXHOST__UP_KEEP);
    r.render_w = 1600, r.render_h = 900;   // (a new render size)
    CHECK(gfxhost__temporal_decide(&have, &r) == GFXHOST__UP_RECREATE);
    have = r;
    r.flags = GFXHOST_TEMPORAL_DEPTH_INVERTED;
    CHECK(gfxhost__temporal_decide(&have, &r) == GFXHOST__UP_RECREATE);
    have = r;
    r.preset = 4;
    CHECK(gfxhost__temporal_decide(&have, &r) == GFXHOST__UP_RECREATE);
    // not an upscale, a zero size, no preset: the plain path (the context is kept for later)
    GfxhostTemporalShape n = {.render_w = 1920, .render_h = 1080, .out_w = 1920, .out_h = 1080, .preset = 1};
    CHECK(gfxhost__temporal_decide(&have, &n) == GFXHOST__UP_SKIP);
    n.out_w = 0;
    CHECK(gfxhost__temporal_decide(&have, &n) == GFXHOST__UP_SKIP);
    GfxhostTemporalShape z = w;
    z.preset = 0;
    CHECK(gfxhost__temporal_decide(NULL, &z) == GFXHOST__UP_SKIP);
    CHECK(gfxhost__temporal_decide(NULL, NULL) == GFXHOST__UP_SKIP);
    GfxhostTemporalShape one = {.render_w = 1280, .render_h = 1080, .out_w = 1920, .out_h = 1080, .preset = 1};
    CHECK(gfxhost__temporal_decide(NULL, &one) == GFXHOST__UP_CREATE);   // (one axis larger is an upscale)
}

// the render ratio (§1.38): the preset table, and none while the upscaler is off (the default: the Resolution row decides)
static void t_ratio(void) {
    CHECK(gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_ASR_QUALITY) == 1.5);
    CHECK(gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_ASR_BALANCED) == 1.7);
    CHECK(gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_ASR_PERFORMANCE) == 2.0);
    CHECK(gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_ASR_ULTRA) == 3.0);
    CHECK(gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_OFF) == 0 && gfxhost__temporal_preset_ratio(13) == 0);
    CHECK(gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_SGSR2_QUALITY) == 1.5 && gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_SGSR2_BALANCED) == 1.7);
    CHECK(gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_SGSR2_PERFORMANCE) == 2.0 && gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_SGSR2_ULTRA) == 3.0);
    gfxhost__temporal_test_reset();
    CHECK(gfxhost__temporal_ratio() == 0);   // (off: native, the host scale as the Resolution row sets it)
}

// the SGSR2 backend (row values 5..8): backend and preset of each value, a backend change recreates the context, the
// push constants (temporal_math.h gfxhost__sgsr2_push)
static void t_sgsr2(void) {
    for (int v = 1; v <= 4; v++)
        CHECK(gfxhost__temporal_backend(v) == GFXHOST__TEMPORAL_BACKEND_ASR && gfxhost__temporal_preset(v) == v);
    for (int v = 5; v <= 8; v++)
        CHECK(gfxhost__temporal_backend(v) == GFXHOST__TEMPORAL_BACKEND_SGSR2 && gfxhost__temporal_preset(v) == v - 4);
    CHECK(gfxhost__temporal_backend(0) == 0 && gfxhost__temporal_backend(13) == 0 && gfxhost__temporal_backend(-1) == 0);
    CHECK(gfxhost__temporal_preset(0) == 0 && gfxhost__temporal_preset(13) == 0);
    CHECK(!strcmp(gfxhost__temporal_backend_name(1), "Arm ASR") && !strcmp(gfxhost__temporal_backend_name(7), "SGSR2") &&
          !strcmp(gfxhost__temporal_backend_name(0), "off"));
    GfxhostTemporalShape a = {.render_w = 1280, .render_h = 720, .out_w = 1920, .out_h = 1080, .preset = GFXHOST__TEMPORAL_ASR_QUALITY};
    GfxhostTemporalShape s = a;
    s.preset = GFXHOST__TEMPORAL_SGSR2_QUALITY;
    CHECK(gfxhost__temporal_decide(NULL, &s) == GFXHOST__UP_CREATE);
    CHECK(gfxhost__temporal_decide(&s, &s) == GFXHOST__UP_KEEP);
    CHECK(gfxhost__temporal_decide(&a, &s) == GFXHOST__UP_RECREATE);   // (ASR -> SGSR2: the other backend's context)
    s.preset = 13;
    CHECK(gfxhost__temporal_decide(NULL, &s) == GFXHOST__UP_SKIP);
    float pc[8];
    gfxhost__sgsr2_push(1280, 720, 1920, 1080, 0.25f, -0.125f, 1.0f, false, true, pc);
    CHECK(pc[0] == 0.25f && pc[1] == -0.125f && pc[2] == 1.5f);
    CHECK(fabsf(pc[3] - 11.390625f) < 1e-4f);   // ((1.5 x 1.5)^3)
    CHECK(fabsf(pc[4] - tanf(0.5f) * 1280.0f / 720.0f) < 1e-5f && pc[5] == 0 && pc[6] == 0 && pc[7] == 1);
    gfxhost__sgsr2_push(960, 540, 1920, 1080, 0, 0, 1.0f, true, false, pc);
    CHECK(pc[2] == 2.0f && pc[3] == 20.0f && pc[6] == 1 && pc[7] == 0);   // (4^3 = 64, capped at 20)
    gfxhost__sgsr2_push(0, 0, 1920, 1080, 0, 0, 1.0f, false, false, pc);   // (a zero size: finite)
    CHECK(pc[2] == pc[2] && pc[3] == 20.0f);
}

// asr-ini-apply: an ini line (no environment) or a port default is the value in effect at this start; after the start
// (the device choice, gfxhost__sv_device_facts) a menu change waits for the restart
static void t_ini(void) {
    gfxhost__temporal_test_reset();
    row = NULL, force = NULL;
    gfxhost__sv_test_reset();
    const SetdescList *video[1];
    uint32_t nl = 0, tid = 0;
    CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
    for (uint32_t k = 0; nl && k < video[0]->count; k++) {
        const SetdescItem *it = (const SetdescItem *)((const char *)video[0]->items + k * video[0]->item_stride);
        if (!strcmp(it->key, "upscaler_temporal")) tid = it->id;
    }
    CHECK(tid != 0);
    if (!tid) return;
    SetdescState st = {.size = sizeof st};
    CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_AUTO);   // (the default: the device class picks, t_auto)
    CHECK(video[0]->set_text(video[0]->ctx, tid, "quality", SETDESC_ORIGIN_INI) == SETDESC_PENDING);   // (the ini line)
    CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_ASR_QUALITY);
    CHECK(video[0]->state(video[0]->ctx, tid, &st) == SETDESC_OK && !st.pending && !st.locked);
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__sv_device_facts(true);   // the start
    CHECK(gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == GFXHOST__TEMPORAL_ASR_QUALITY);
    // after the start: a menu change is stored and waits; the run keeps the start's value
    CHECK(video[0]->set(video[0]->ctx, tid, GFXHOST__TEMPORAL_ASR_PERFORMANCE, SETDESC_ORIGIN_MENU) == SETDESC_PENDING);
    CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_ASR_QUALITY);
    CHECK(video[0]->state(video[0]->ctx, tid, &st) == SETDESC_OK && st.pending);
    CHECK(video[0]->set(video[0]->ctx, tid, GFXHOST__TEMPORAL_ASR_QUALITY, SETDESC_ORIGIN_MENU) == SETDESC_PENDING);   // (back)
    CHECK(video[0]->state(video[0]->ctx, tid, &st) == SETDESC_OK && !st.pending);
    // a port default (no ini line) is used the same way
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    CHECK(video[0]->set(video[0]->ctx, tid, GFXHOST__TEMPORAL_ASR_BALANCED, SETDESC_ORIGIN_PORT) == SETDESC_PENDING);
    gfxhost__sv_device_facts(false);
    CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_ASR_BALANCED);
    // the environment still wins over the ini, and is the value in effect
    gfxhost__temporal_test_reset();
    row = "performance";
    gfxhost__sv_test_reset();
    CHECK(video[0]->set_text(video[0]->ctx, tid, "quality", SETDESC_ORIGIN_INI) == SETDESC_E_LOCKED);
    gfxhost__sv_device_facts(true);
    CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_ASR_PERFORMANCE);
    row = NULL;
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
}

// FSR 3.1 (owner 11-29 fsr31-1129): the row values 9..12 and the device fact fsr3_desktop
static GfxhostFsr3Dev rdna2(void) {   // (an RX 6400 on RADV, as vulkaninfo reads it 11-29)
    GfxhostFsr3Dev d = {.desktop_vendor = true, .api12 = true, .mesh_shader = true, .f16 = true, .i16 = true, .i64 = true, .ext_formats = true,
                        .read_no_format = true, .write_no_format = true, .sg_compute = true, .sg_ops = 0xff, .sg_ext_types = true,
                        .storage16 = true, .ubo16 = true, .push16 = false};
    return d;
}
static void t_fsr3(void) {
    for (int v = 9; v <= 12; v++)
        CHECK(gfxhost__temporal_backend(v) == GFXHOST__TEMPORAL_BACKEND_FSR3 && gfxhost__temporal_preset(v) == v - 8);
    CHECK(!strcmp(gfxhost__temporal_backend_name(10), "FSR 3.1") && gfxhost__temporal_preset_ratio(11) == 2.0);
    // the fact: the generated blobs' capabilities (ffxperm_caps.h 11-29: Shader, Float16, Int16, StorageImageExtendedFormats,
    // ImageQuery, StorageImageWriteWithoutFormat, GroupNonUniform, GroupNonUniformQuad)
    static const uint32_t caps[] = {1, 9, 22, 49, 50, 56, 61, 68};
    const int nc = (int)(sizeof caps / sizeof *caps);
    GfxhostFsr3Dev d = rdna2();
    CHECK(gfxhost__fsr3_why(&d, caps, nc) == NULL);
    d.desktop_vendor = true;   // (NVIDIA Turing+: mesh shaders, the same fact)
    CHECK(gfxhost__fsr3_why(&d, caps, nc) == NULL);
    d = rdna2(), d.mesh_shader = false;   // (AMD Vega / RDNA1: no mesh shaders)
    CHECK(gfxhost__fsr3_why(&d, caps, nc) && strstr(gfxhost__fsr3_why(&d, caps, nc), "older GPU architecture"));
    d = rdna2(), d.desktop_vendor = false;   // (Arm Mali)
    CHECK(gfxhost__fsr3_why(&d, caps, nc) && strstr(gfxhost__fsr3_why(&d, caps, nc), "desktop-class"));
    d = rdna2(), d.desktop_vendor = false, d.api12 = true;   // (Mesa llvmpipe lists VK_EXT_mesh_shader too: its vendor is not desktop-class)
    CHECK(gfxhost__fsr3_why(&d, caps, nc) != NULL);
    d = rdna2(), d.write_no_format = false;
    CHECK(gfxhost__fsr3_why(&d, caps, nc) && !strcmp(gfxhost__fsr3_why(&d, caps, nc), "shaderStorageImageWriteWithoutFormat"));
    d = rdna2(), d.sg_ops = GFXHOST__SG_BASIC;
    CHECK(gfxhost__fsr3_why(&d, caps, nc) && strstr(gfxhost__fsr3_why(&d, caps, nc), "quad"));
    d = rdna2(), d.sg_ext_types = false;
    CHECK(gfxhost__fsr3_why(&d, caps, nc) && strstr(gfxhost__fsr3_why(&d, caps, nc), "shaderSubgroupExtendedTypes"));
    d = rdna2(), d.api12 = false;
    CHECK(gfxhost__fsr3_why(&d, caps, nc) != NULL);
    static const uint32_t odd[] = {1, 5000};   // (a capability the probe has no feature for: unavailable)
    d = rdna2();
    CHECK(gfxhost__fsr3_why(&d, odd, 2) != NULL && gfxhost__fsr3_why(NULL, caps, nc) != NULL);
    // the gate: without the fact a saved FSR 3.1 value is not wanted (no features asked for: the run is off); ASR and
    // SGSR2 values are untouched; with the fact it is wanted. (The row itself is read once per process: wanted_value.)
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    gfxhost__temporal_test_reset();
    gfxhost__temporal_enable(&t);
    gfxhost__temporal_fsr3("an older GPU architecture");
    CHECK(!gfxhost__temporal_value_offered(9) && !gfxhost__temporal_value_offered(12) && gfxhost__temporal_value_offered(1) &&
          gfxhost__temporal_value_offered(5) && gfxhost__temporal_value_offered(0));
    CHECK(!gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_FSR3_QUALITY) && gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_ASR_QUALITY) &&
          gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_SGSR2_ULTRA) && !gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_OFF));
    CHECK(gfxhost__temporal_fsr3_unavailable() != NULL);
    gfxhost__temporal_fsr3(NULL);
    CHECK(gfxhost__temporal_value_offered(9) && gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_FSR3_PERFORMANCE) && !gfxhost__temporal_fsr3_unavailable());
    gfxhost__temporal_test_reset();
    CHECK(!gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_FSR3_PERFORMANCE));   // (no opt-in)
    GfxhostTemporalShape a = {.render_w = 960, .render_h = 540, .out_w = 1920, .out_h = 1080, .preset = GFXHOST__TEMPORAL_ASR_PERFORMANCE};
    GfxhostTemporalShape f = a;
    f.preset = GFXHOST__TEMPORAL_FSR3_PERFORMANCE;
    CHECK(gfxhost__temporal_decide(&a, &f) == GFXHOST__UP_RECREATE && gfxhost__temporal_decide(&f, &f) == GFXHOST__UP_KEEP);
}

// F3 (owner 11-30 asr-opt-1129): the availability table, backend x preset x device class, pure
static void t_table(void) {
    static const int cls[] = {GFXHOST__TCLASS_UNKNOWN, GFXHOST__TCLASS_DESKTOP, GFXHOST__TCLASS_MALI, GFXHOST__TCLASS_ADRENO, GFXHOST__TCLASS_OTHER};
    const int O = GFXHOST__AVAIL_OFFERED, H = GFXHOST__AVAIL_HIDDEN, U = GFXHOST__AVAIL_UNAVAILABLE;
    // rows: values 0..12; columns: the classes above (FSR 3.1's fact holds here; the fact's own column below)
    static const int want[13][5] = {
        {0, 0, 0, 0, 0},                                         // off
        {0, 0, 2, 2, 2}, {0, 0, 2, 2, 2},                        // ASR Quality, Balanced: unavailable off desktop
        {0, 0, 1, 1, 2}, {0, 0, 1, 1, 2},                        // ASR Performance, Ultra: hidden (ini only) on boards
        {0, 0, 0, 0, 0}, {0, 0, 0, 0, 0}, {0, 0, 0, 0, 0}, {0, 0, 0, 0, 0},   // SGSR2 everywhere
        {0, 0, 0, 0, 0}, {0, 0, 0, 0, 0}, {0, 0, 0, 0, 0}, {0, 0, 0, 0, 0},   // FSR 3.1 with fsr3_desktop
    };
    (void)O, (void)H, (void)U;
    for (int v = 0; v <= 12; v++)
        for (int c = 0; c < 5; c++) {
            const char *why = "x";
            int got = gfxhost__temporal_cell(v, cls[c], NULL, false, &why);
            if (got != want[v][c]) printf("FAIL table v=%d class=%d: %d, want %d\n", v, cls[c], got, want[v][c]), fails++;
            CHECK((got == O) == (why == NULL));   // (a reason exactly when not offered)
            // the force lifts every Arm ASR cell; nothing else
            int f = gfxhost__temporal_cell(v, cls[c], NULL, true, NULL);
            CHECK(f == (gfxhost__temporal_backend(v) == GFXHOST__TEMPORAL_BACKEND_ASR ? O : want[v][c]));
            // without fsr3_desktop: FSR 3.1 unavailable in every class, with that reason; the other rows unchanged
            int n = gfxhost__temporal_cell(v, cls[c], "an older GPU architecture", false, &why);
            if (gfxhost__temporal_backend(v) == GFXHOST__TEMPORAL_BACKEND_FSR3) CHECK(n == U && why && !strcmp(why, "an older GPU architecture"));
            else CHECK(n == want[v][c]);
        }
    CHECK(gfxhost__temporal_cell(14, GFXHOST__TCLASS_DESKTOP, NULL, false, NULL) == U && gfxhost__temporal_cell(-1, GFXHOST__TCLASS_MALI, NULL, true, NULL) == U);
    const char *why = NULL;
    CHECK(gfxhost__temporal_cell(GFXHOST__TEMPORAL_ASR_ULTRA, GFXHOST__TCLASS_ADRENO, NULL, false, &why) == H && why && strstr(why, "Adreno"));

    // the state: a Mali GPU, opted in. Hidden values are not offered (the menu skips them) but usable (the run uses them)
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    gfxhost__temporal_test_reset();
    row = NULL, force = NULL;
    gfxhost__sv_test_reset();
    CHECK(gfxhost__temporal_class() == GFXHOST__TCLASS_UNKNOWN && gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_ASR_QUALITY));   // (no GPU yet)
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    CHECK(gfxhost__temporal_class() == GFXHOST__TCLASS_MALI);
    CHECK(!gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_ASR_PERFORMANCE) && gfxhost__temporal_value_usable(GFXHOST__TEMPORAL_ASR_PERFORMANCE));
    CHECK(!gfxhost__temporal_value_offered(GFXHOST__TEMPORAL_ASR_QUALITY) && !gfxhost__temporal_value_usable(GFXHOST__TEMPORAL_ASR_QUALITY));
    CHECK(gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_ASR_ULTRA) && !gfxhost__temporal_wanted_value(GFXHOST__TEMPORAL_ASR_BALANCED));
    gfxhost__temporal_gpu(99);   // (out of range: unknown)
    CHECK(gfxhost__temporal_class() == GFXHOST__TCLASS_UNKNOWN);

    // an ini ASR Performance on Mali: the value in effect, on (the ini-only path); the [upscaler] line names the ini
    const SetdescList *video[1];
    uint32_t nl = 0, tid = 0;
    CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
    for (uint32_t k = 0; nl && k < video[0]->count; k++) {
        const SetdescItem *it = (const SetdescItem *)((const char *)video[0]->items + k * video[0]->item_stride);
        if (!strcmp(it->key, "upscaler_temporal")) tid = it->id;
    }
    CHECK(tid != 0);
    if (!tid) return;
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    CHECK(gfxhost__sv_upscaler_temporal_from() && !strcmp(gfxhost__sv_upscaler_temporal_from(), "the ini"));
    CHECK(video[0]->set_text(video[0]->ctx, tid, "performance", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    gfxhost__sv_device_facts(false);
    CHECK(gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == GFXHOST__TEMPORAL_ASR_PERFORMANCE);
    // the same for a port default (origin named), and the ini Quality there falls back to off
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    CHECK(video[0]->set(video[0]->ctx, tid, GFXHOST__TEMPORAL_ASR_ULTRA, SETDESC_ORIGIN_PORT) == SETDESC_PENDING);
    CHECK(!strcmp(gfxhost__sv_upscaler_temporal_from(), "the port's default"));
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    CHECK(video[0]->set_text(video[0]->ctx, tid, "quality", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_ADRENO);
    gfxhost__sv_device_facts(false);
    CHECK(!gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == 0);
    // the environment's value is named as such
    gfxhost__temporal_test_reset();
    row = "ultra";
    gfxhost__sv_test_reset();
    CHECK(!strcmp(gfxhost__sv_upscaler_temporal_from(), "the environment"));
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    gfxhost__sv_device_facts(false);
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == GFXHOST__TEMPORAL_ASR_ULTRA);
    // an OTHER GPU: every Arm ASR value is unavailable, even the ini's Ultra
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    CHECK(gfxhost__temporal_enable(&t) == 1);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_OTHER);
    gfxhost__sv_device_facts(false);
    CHECK(!gfxhost__temporal_wanted());
    row = NULL;
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
}

// the default auto (owner 11-30 sgsr2-1129-fu1): SGSR2 Quality at the preset ratio on Mali / Adreno, off (and the
// Resolution row) on every other class; a value set anywhere (ini, environment, port default) wins
static void t_auto(void) {
    static const int cls[] = {GFXHOST__TCLASS_UNKNOWN, GFXHOST__TCLASS_DESKTOP, GFXHOST__TCLASS_MALI, GFXHOST__TCLASS_ADRENO, GFXHOST__TCLASS_OTHER};
    for (int c = 0; c < 5; c++) {
        bool m = cls[c] == GFXHOST__TCLASS_MALI || cls[c] == GFXHOST__TCLASS_ADRENO;
        CHECK(gfxhost__temporal_class_mobile(cls[c]) == m);
        CHECK(gfxhost__temporal_resolve_cls(GFXHOST__TEMPORAL_AUTO, cls[c]) == (m ? GFXHOST__TEMPORAL_SGSR2_QUALITY : GFXHOST__TEMPORAL_OFF));
        CHECK(gfxhost__temporal_ratio_resolve_cls(GFXHOST__TEMPORAL_RATIO_AUTO, cls[c]) == (m ? GFXHOST__TEMPORAL_RATIO_PRESET : GFXHOST__TEMPORAL_RATIO_RESOLUTION));
        for (int v = 0; v <= 12; v++) CHECK(gfxhost__temporal_resolve_cls(v, cls[c]) == v);   // (set values are themselves)
        CHECK(gfxhost__temporal_ratio_resolve_cls(GFXHOST__TEMPORAL_RATIO_RESOLUTION, cls[c]) == GFXHOST__TEMPORAL_RATIO_RESOLUTION);
        CHECK(gfxhost__temporal_ratio_resolve_cls(GFXHOST__TEMPORAL_RATIO_PRESET, cls[c]) == GFXHOST__TEMPORAL_RATIO_PRESET);
        CHECK(gfxhost__temporal_cell(GFXHOST__TEMPORAL_AUTO, cls[c], "x", false, NULL) == GFXHOST__AVAIL_OFFERED);
    }
    CHECK(gfxhost__temporal_backend(GFXHOST__TEMPORAL_AUTO) == 0 && gfxhost__temporal_preset_ratio(GFXHOST__TEMPORAL_AUTO) == 0);
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    // nothing set, opted in: Mali and Adreno run SGSR2 Quality at 1.5; desktop and other stay off
    for (int c = 0; c < 5; c++) {
        bool m = cls[c] == GFXHOST__TCLASS_MALI || cls[c] == GFXHOST__TCLASS_ADRENO;
        gfxhost__temporal_test_reset();
        row = NULL, force = NULL;
        gfxhost__sv_test_reset();
        CHECK(gfxhost__temporal_enable(&t) == 1);
        gfxhost__temporal_gpu(cls[c]);
        gfxhost__sv_device_facts(false);
        CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_AUTO);
        CHECK(gfxhost__temporal_wanted() == m);
        gfxhost__temporal_device(true, NULL);
        CHECK(gfxhost__temporal_on == (m ? GFXHOST__TEMPORAL_SGSR2_QUALITY : 0));
        CHECK(gfxhost__temporal_ratio() == (m ? 1.5 : 0));
    }
    // not opted in (no FORCE): the default changes nothing on any class
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    gfxhost__sv_device_facts(false);
    CHECK(!gfxhost__temporal_wanted());
    gfxhost__temporal_device(true, NULL);
    CHECK(gfxhost__temporal_on == 0);
    // a set value wins: the environment's off, an ini off, a port default on a Mali GPU
    const SetdescList *video[1];
    uint32_t nl = 0, tid = 0;
    CHECK(gfxhost_settings_lists(NULL, video, 1, &nl) == 0 && nl == 1);
    for (uint32_t k = 0; nl && k < video[0]->count; k++) {
        const SetdescItem *it = (const SetdescItem *)((const char *)video[0]->items + k * video[0]->item_stride);
        if (!strcmp(it->key, "upscaler_temporal")) tid = it->id;
    }
    CHECK(tid != 0);
    if (!tid) return;
    uint32_t mid = 0;   // (an ini off saved after the one-time migration: its marker is set, t_migrate)
    for (uint32_t k = 0; nl && k < video[0]->count; k++) {
        const SetdescItem *it = (const SetdescItem *)((const char *)video[0]->items + k * video[0]->item_stride);
        if (!strcmp(it->key, "upscaler_temporal_migrated")) mid = it->id;
    }
    CHECK(mid != 0);
    for (int k = 0; k < 3; k++) {
        gfxhost__temporal_test_reset();
        row = k == 0 ? "off" : NULL;
        gfxhost__sv_test_reset();
        if (k == 1) CHECK(video[0]->set_text(video[0]->ctx, mid, "1", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        if (k == 1) CHECK(video[0]->set_text(video[0]->ctx, tid, "off", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        if (k == 2) CHECK(video[0]->set_text(video[0]->ctx, tid, "sgsr2_balanced", SETDESC_ORIGIN_PORT) == SETDESC_PENDING);
        CHECK(gfxhost__temporal_enable(&t) == 1);
        gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
        gfxhost__sv_device_facts(false);
        gfxhost__temporal_device(true, NULL);
        CHECK(gfxhost__temporal_on == (k == 2 ? GFXHOST__TEMPORAL_SGSR2_BALANCED : 0));
    }
    // the ini's "auto" is the default's own text
    gfxhost__temporal_test_reset();
    row = NULL;
    gfxhost__sv_test_reset();
    CHECK(video[0]->set_text(video[0]->ctx, tid, "auto", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
    CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_AUTO);
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
}

// The one-time ini migration (owner 11-30 sgsr2-default-1130-fu1): an ini saved before the auto default (off, ratio
// resolution, no marker) becomes auto on Mali / Adreno, once; the "ini out" is what the ini writer saves (get_text of each
// key); a second start with that ini, or with an Off the player picked after it, changes nothing. Desktop / other /
// unknown, the environment and a port default are untouched.
static uint32_t key_id(const SetdescList *l, const char *key) {
    for (uint32_t k = 0; k < l->count; k++) {
        const SetdescItem *it = (const SetdescItem *)((const char *)l->items + k * l->item_stride);
        if (!strcmp(it->key, key)) return it->id;
    }
    return 0;
}
static int text_is(const SetdescList *l, uint32_t id, const char *want) {
    char b[64] = "";
    l->get_text(l->ctx, id, b, sizeof b);
    if (strcmp(b, want)) printf("  (get_text id %u: %s, want %s)\n", (unsigned)id, b, want);
    return !strcmp(b, want);
}
static void t_migrate(void) {
    const SetdescList *v[1];
    uint32_t nl = 0;
    CHECK(gfxhost_settings_lists(NULL, v, 1, &nl) == 0 && nl == 1);
    if (!nl) return;
    uint32_t tid = key_id(v[0], "upscaler_temporal"), rid = key_id(v[0], "upscaler_temporal_ratio"),
             mid = key_id(v[0], "upscaler_temporal_migrated");
    CHECK(tid && rid && mid);
    if (!tid || !rid || !mid) return;
    SetdescState st = {.size = sizeof st};
    CHECK(v[0]->state(v[0]->ctx, mid, &st) == SETDESC_OK && !st.available);   // (never in the menu)
    GfxhostTemporal t = {.size = sizeof t, .flags = GFXHOST_TEMPORAL_OPT_IN};
    static const int cls[] = {GFXHOST__TCLASS_MALI, GFXHOST__TCLASS_ADRENO, GFXHOST__TCLASS_DESKTOP, GFXHOST__TCLASS_OTHER, GFXHOST__TCLASS_UNKNOWN};
    for (int c = 0; c < 5; c++) {
        bool m = c < 2;
        // the old ini in: off, ratio resolution, no marker
        gfxhost__temporal_test_reset();
        row = NULL, force = NULL;
        gfxhost__sv_test_reset();
        CHECK(text_is(v[0], mid, "0"));   // (the default: not checked yet)
        CHECK(v[0]->set_text(v[0]->ctx, tid, "off", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        CHECK(v[0]->set_text(v[0]->ctx, rid, "resolution", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        CHECK(gfxhost__temporal_enable(&t) == 1);
        gfxhost__temporal_gpu(cls[c]);
        gfxhost__sv_device_facts(false);
        // the ini out
        CHECK(text_is(v[0], tid, m ? "auto" : "off") && text_is(v[0], rid, m ? "auto" : "resolution") && text_is(v[0], mid, m ? "1" : "0"));
        CHECK(gfxhost__sv_upscaler_temporal() == (m ? GFXHOST__TEMPORAL_AUTO : GFXHOST__TEMPORAL_OFF));
        gfxhost__temporal_device(true, NULL);
        CHECK(gfxhost__temporal_on == (m ? GFXHOST__TEMPORAL_SGSR2_QUALITY : 0));
        CHECK(gfxhost__temporal_ratio() == (m ? 1.5 : 0));
        if (!m) continue;
        // the second start with that ini: a no-op
        gfxhost__temporal_test_reset();
        gfxhost__sv_test_reset();
        CHECK(v[0]->set_text(v[0]->ctx, tid, "auto", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        CHECK(v[0]->set_text(v[0]->ctx, rid, "auto", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        CHECK(v[0]->set_text(v[0]->ctx, mid, "1", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        uint32_t g = v[0]->generation(v[0]->ctx);
        gfxhost__temporal_gpu(cls[c]);
        CHECK(v[0]->generation(v[0]->ctx) == g);   // (nothing changed)
        CHECK(text_is(v[0], tid, "auto") && text_is(v[0], rid, "auto") && text_is(v[0], mid, "1"));
        // Off picked after the migration (ini off + marker): it stays
        gfxhost__temporal_test_reset();
        gfxhost__sv_test_reset();
        CHECK(v[0]->set_text(v[0]->ctx, tid, "off", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        CHECK(v[0]->set_text(v[0]->ctx, rid, "resolution", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        CHECK(v[0]->set_text(v[0]->ctx, mid, "1", SETDESC_ORIGIN_INI) == SETDESC_PENDING);
        CHECK(gfxhost__temporal_enable(&t) == 1);
        gfxhost__temporal_gpu(cls[c]);
        CHECK(text_is(v[0], tid, "off") && text_is(v[0], rid, "resolution"));
        gfxhost__temporal_device(true, NULL);
        CHECK(gfxhost__temporal_on == 0);
    }
    // a fresh ini on Mali: nothing to move, the marker is set (saved with the ini's first save)
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    CHECK(text_is(v[0], tid, "auto") && text_is(v[0], mid, "1"));
    // a port default off and the environment's off are not ini values: kept
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
    CHECK(v[0]->set_text(v[0]->ctx, tid, "off", SETDESC_ORIGIN_PORT) == SETDESC_PENDING);
    gfxhost__temporal_gpu(GFXHOST__TCLASS_ADRENO);
    CHECK(text_is(v[0], tid, "off"));
    gfxhost__temporal_test_reset();
    row = "off";
    gfxhost__sv_test_reset();
    gfxhost__temporal_gpu(GFXHOST__TCLASS_MALI);
    CHECK(gfxhost__sv_upscaler_temporal() == GFXHOST__TEMPORAL_OFF);
    row = NULL;
    gfxhost__temporal_test_reset();
    gfxhost__sv_test_reset();
}

int main(void) {
    gfxhost__host.setting = f_setting;
    t_hook();
    t_row();
    t_device_no();
    t_force();
    t_gpu_class();
    t_decide();
    t_ratio();
    t_sgsr2();
    t_ini();
    t_fsr3();
    t_table();
    t_auto();
    t_migrate();
    if (fails) { printf("FAIL t_core_upscaler: %d\n", fails); return 1; }
    printf("PASS t_core_upscaler (hook, row off, device, force, decisions across resizes, render ratios, GPU class + saved-ON fallback (Arm ASR only), SGSR2 values and push constants, ini value in effect, FSR 3.1 values and its device fact, F3 availability table: backend x preset x device class, hidden ini-only values, auto default: SGSR2 Quality on Mali / Adreno, one-time ini migration off -> auto on Mali / Adreno)\n");
    return 0;
}
