// gfx-host: the temporal upscaler's port opt-in and on / off state (temporal.h; CONTRACTS §1.38, HOST_ABI 31).
// SPDX-License-Identifier: MIT
#include "host.h"
#include "temporal.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

int gfxhost__sv_upscaler_temporal(void);   // (settings_video.c: the row's value in effect, read at start)
int gfxhost__sv_upscaler_temporal_ratio(void);   // (settings_video.c: the ratio row's value in effect, read at start)
const char *gfxhost__sv_upscaler_temporal_from(void);   // (settings_video.c: where the row's start value came from)
void gfxhost__sv_temporal_migrate(bool mobile, const char *kind);   // (settings_video.c: the one-time ini migration)

static GfxhostTemporal g_port;      // the port's declaration (size 0: none)
static atomic_int g_device = -1;    // -1 no device yet, 0 made and not usable, 1 made and usable
static atomic_int g_class;          // the device class (gfxhost__temporal_gpu, GFXHOST__TCLASS_*), 0: no GPU picked yet
static const char *_Atomic g_fsr3_why;   // FSR 3.1 unavailable on the chosen GPU: why (gfxhost__temporal_fsr3), NULL: offered or not probed
int gfxhost__temporal_on;

int gfxhost__temporal_enable(const GfxhostTemporal *t) {
    size_t need = offsetof(GfxhostTemporal, jitter_phases) + sizeof t->jitter_phases;
    if (!t || t->size < need) {
        LOG("[temporal] gfxhost_temporal_enable: %s: ignored\n", t ? "size too small" : "NULL");
        return 0;
    }
    if (atomic_load(&g_device) >= 0) {
        LOG("[temporal] gfxhost_temporal_enable after the device was made: ignored (call it before gfxhost_window_open)\n");
        return 0;
    }
    memset(&g_port, 0, sizeof g_port);
    memcpy(&g_port, t, t->size < sizeof g_port ? t->size : sizeof g_port);
    g_port.size = sizeof g_port;
    LOG("[temporal] port %s (flags %#x, near %g far %g fov_y %g, reactive_max %g, jitter phases %u)\n",
        (t->flags & GFXHOST_TEMPORAL_OPT_IN) ? "opted in" : "declared, not opted in", t->flags, t->camera_near,
        t->camera_far, t->fov_y, t->reactive_max, t->jitter_phases);
    return 1;
}

// the row value's name in logs ("quality", .. "fsr3_ultra": its ini name)
static const char *gfxhost__temporal_value_name(int v) {
    static const char *const n[] = {"off", "quality", "balanced", "performance", "ultra", "sgsr2_quality", "sgsr2_balanced", "sgsr2_performance",
                                    "sgsr2_ultra", "fsr3_quality", "fsr3_balanced", "fsr3_performance", "fsr3_ultra", "auto"};
    return v >= 0 && v < (int)(sizeof n / sizeof *n) ? n[v] : "?";
}

static bool forced(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:upscaler_temporal_force");
    return e && atoi(e) == 1;
}

void gfxhost__temporal_params(GfxhostTemporal *out) {
    memset(out, 0, sizeof *out);
    if (!gfxhost__temporal_offered()) return;
    *out = g_port;
    out->size = sizeof *out;
    if (!(out->camera_near > 0)) out->camera_near = 0.1f;
    if (!(out->camera_far > out->camera_near)) out->camera_far = 1000.0f;
    if (!(out->fov_y > 0)) out->fov_y = 1.0f;
    if (!(out->reactive_max > 0) || out->reactive_max > 1) out->reactive_max = 0.9f;
}

bool gfxhost__temporal_offered(void) {
    bool port = (g_port.size && (g_port.flags & GFXHOST_TEMPORAL_OPT_IN)) || forced();
    return port && atomic_load(&g_device) != 0;
}

// the mobile default (temporal.h; owner 11-30 sgsr2-1129-fu1): a device fact (the class), never a port name
bool gfxhost__temporal_class_mobile(int cls) { return cls == GFXHOST__TCLASS_MALI || cls == GFXHOST__TCLASS_ADRENO; }
int gfxhost__temporal_resolve_cls(int v, int cls) {
    if (v != GFXHOST__TEMPORAL_AUTO) return v;
    return gfxhost__temporal_class_mobile(cls) ? GFXHOST__TEMPORAL_SGSR2_QUALITY : GFXHOST__TEMPORAL_OFF;
}
int gfxhost__temporal_resolve(int v) { return gfxhost__temporal_resolve_cls(v, atomic_load(&g_class)); }
int gfxhost__temporal_ratio_resolve_cls(int r, int cls) {
    if (r != GFXHOST__TEMPORAL_RATIO_AUTO) return r;
    return gfxhost__temporal_class_mobile(cls) ? GFXHOST__TEMPORAL_RATIO_PRESET : GFXHOST__TEMPORAL_RATIO_RESOLUTION;
}

static const char *class_kind(int cls);
void gfxhost__temporal_gpu(int cls) {
    atomic_store(&g_class, cls > 0 && cls < GFXHOST__TCLASS_N ? cls : GFXHOST__TCLASS_UNKNOWN);
    int c = atomic_load(&g_class);
    gfxhost__sv_temporal_migrate(gfxhost__temporal_class_mobile(c), class_kind(c));   // (once per ini, Mali / Adreno only)
}
int gfxhost__temporal_class(void) { return atomic_load(&g_class); }

// the GPU kind of a class where Arm ASR's pass costs more than a frame (logs, the menu's reason), NULL: desktop / unknown
static const char *class_kind(int cls) {
    return cls == GFXHOST__TCLASS_MALI     ? "an Arm Mali GPU"
           : cls == GFXHOST__TCLASS_ADRENO ? "a Qualcomm Adreno GPU"
           : cls == GFXHOST__TCLASS_OTHER  ? "a GPU that is not desktop-class (a non-x86 integrated GPU or a CPU driver)"
                                           : NULL;
}

const char *gfxhost__temporal_unavailable(void) {
    const char *k = class_kind(atomic_load(&g_class));
    return k && gfxhost__temporal_offered() && !forced() ? k : NULL;
}

// the availability table (temporal.h; F3, owner 11-30 asr-opt-1129): Arm ASR is offered on desktop-class GPUs only (its pass
// costs ~2 ms there, flat); the boards (Mali, Adreno) keep its Performance / Ultra presets reachable from the ini only, and
// Quality / Balanced unavailable (the pass alone is more than a frame); SGSR2 everywhere; FSR 3.1 where fsr3_desktop holds
int gfxhost__temporal_cell(int v, int cls, const char *fsr3_why, bool force, const char **why) {
    const char *w = NULL;
    int r = GFXHOST__AVAIL_OFFERED, b = gfxhost__temporal_backend(v);
    if (v == GFXHOST__TEMPORAL_AUTO) {}   // (auto: offered in every class; what it resolves to is offered there too)
    else if (v != GFXHOST__TEMPORAL_OFF && !b) r = GFXHOST__AVAIL_UNAVAILABLE, w = "not a value of the row";
    else if (b == GFXHOST__TEMPORAL_BACKEND_ASR && !force && class_kind(cls)) {
        int p = gfxhost__temporal_preset(v);
        bool board = cls == GFXHOST__TCLASS_MALI || cls == GFXHOST__TCLASS_ADRENO;
        w = class_kind(cls);
        r = board && (p == GFXHOST__TEMPORAL_ASR_PERFORMANCE || p == GFXHOST__TEMPORAL_ASR_ULTRA) ? GFXHOST__AVAIL_HIDDEN : GFXHOST__AVAIL_UNAVAILABLE;
    } else if (b == GFXHOST__TEMPORAL_BACKEND_FSR3 && fsr3_why) r = GFXHOST__AVAIL_UNAVAILABLE, w = fsr3_why;
    if (why) *why = w;
    return r;
}

int gfxhost__temporal_value_avail(int v, const char **why) {
    return gfxhost__temporal_cell(v, atomic_load(&g_class), atomic_load(&g_fsr3_why), forced(), why);
}
bool gfxhost__temporal_value_offered(int v) { return gfxhost__temporal_value_avail(v, NULL) == GFXHOST__AVAIL_OFFERED; }
bool gfxhost__temporal_value_usable(int v) { return gfxhost__temporal_value_avail(v, NULL) != GFXHOST__AVAIL_UNAVAILABLE; }

bool gfxhost__temporal_wanted_value(int v) {
    v = gfxhost__temporal_resolve(v);
    return gfxhost__temporal_offered() && v != GFXHOST__TEMPORAL_OFF && gfxhost__temporal_value_usable(v);
}

bool gfxhost__temporal_wanted(void) { return gfxhost__temporal_wanted_value(gfxhost__sv_upscaler_temporal()); }

static const char *preset_name(int p) {
    return p == 1 ? "quality" : p == 2 ? "balanced" : p == 3 ? "performance" : "ultra performance";
}

void gfxhost__temporal_device(bool usable, const char *why) {
    bool wanted = gfxhost__temporal_wanted();
    atomic_store(&g_device, usable ? 1 : 0);
    int raw = gfxhost__sv_upscaler_temporal(), p = gfxhost__temporal_resolve(raw);
    if (raw == GFXHOST__TEMPORAL_AUTO && gfxhost__temporal_offered())   // (one line: what auto stands for on this GPU)
        LOG("[upscaler] upscaler_temporal=auto: %s on this GPU (%s), render size: %s\n",
            p ? "SGSR2 quality (the mobile default, owner 11-30 sgsr2-1129-fu1)" : "off",
            class_kind(atomic_load(&g_class)) ? class_kind(atomic_load(&g_class)) : "a desktop-class GPU",
            gfxhost__temporal_ratio_resolve_cls(gfxhost__sv_upscaler_temporal_ratio(), atomic_load(&g_class)) == GFXHOST__TEMPORAL_RATIO_PRESET
                ? "the preset ratio" : "the Resolution row");
    gfxhost__temporal_on = wanted && usable ? p : 0;
    const char *cw = NULL;
    int cell = gfxhost__temporal_value_avail(p, &cw);
    bool gated = usable && gfxhost__temporal_offered() && cell != GFXHOST__AVAIL_OFFERED;
    if (gated && cell == GFXHOST__AVAIL_UNAVAILABLE && gfxhost__temporal_backend(p) == GFXHOST__TEMPORAL_BACKEND_ASR) {
        // (the row shows "Unavailable on this GPU"; the saved Arm ASR value falls back to off, the ini keeps it)
        LOG("[temporal] Arm ASR unavailable on this GPU (%s: its pass costs more than a frame): the saved setting %s falls "
            "back to off (NXGLUE_DEBUG_TEST=upscaler_temporal_force=1 forces it; SGSR2 is offered here)\n", cw, preset_name(gfxhost__temporal_preset(p)));
        return;
    }
    if (gated && cell == GFXHOST__AVAIL_UNAVAILABLE && gfxhost__temporal_backend(p) == GFXHOST__TEMPORAL_BACKEND_FSR3) {
        // (one line: a saved FSR 3.1 value on a GPU without the fsr3_desktop fact; the ini keeps it, the run is off)
        LOG("[temporal] FSR 3.1 unavailable on this GPU (%s): the saved setting %s falls back to off\n", cw, gfxhost__temporal_value_name(p));
        return;
    }
    if (gated && cell == GFXHOST__AVAIL_HIDDEN)   // (F3: a value the menu does not show on this GPU, used as set)
        LOG("[upscaler] upscaler_temporal=%s set from %s: %s %s is hidden in the menu on this GPU (%s), the value is used\n",
            gfxhost__temporal_value_name(p), gfxhost__sv_upscaler_temporal_from(), gfxhost__temporal_backend_name(p),
            preset_name(gfxhost__temporal_preset(p)), cw);
    if (wanted || (g_port.flags & GFXHOST_TEMPORAL_OPT_IN))
    {
        char rr[64] = "";
        double r = gfxhost__temporal_ratio();
        if (gfxhost__temporal_on) snprintf(rr, sizeof rr, r > 1 ? ", render ratio %.1f (window lines / %.1f)" : ", render size from the Resolution row", r, r);
        int q = gfxhost__temporal_preset(p);
        LOG("[temporal] %s %s%s%s%s\n", gfxhost__temporal_on ? gfxhost__temporal_backend_name(p) : "Arm ASR / SGSR2 / FSR 3.1",
            !usable ? "not usable on this device: " : gfxhost__temporal_on ? "on, preset " : "usable, off (upscaler_temporal)",
            !usable ? (why ? why : "?") : gfxhost__temporal_on ? preset_name(q) : "",
            gfxhost__temporal_on && class_kind(atomic_load(&g_class)) && forced() && gfxhost__temporal_backend(p) == GFXHOST__TEMPORAL_BACKEND_ASR
                ? " (forced on this GPU by NXGLUE_DEBUG_TEST=upscaler_temporal_force=1)" : "", rr);
    }
}

int gfxhost__temporal_backend(int v) {
    return v >= GFXHOST__TEMPORAL_ASR_QUALITY && v <= GFXHOST__TEMPORAL_ASR_ULTRA       ? GFXHOST__TEMPORAL_BACKEND_ASR
           : v >= GFXHOST__TEMPORAL_SGSR2_QUALITY && v <= GFXHOST__TEMPORAL_SGSR2_ULTRA ? GFXHOST__TEMPORAL_BACKEND_SGSR2
           : v >= GFXHOST__TEMPORAL_FSR3_QUALITY && v <= GFXHOST__TEMPORAL_FSR3_ULTRA   ? GFXHOST__TEMPORAL_BACKEND_FSR3
                                                                                          : 0;
}

int gfxhost__temporal_preset(int v) {
    int b = gfxhost__temporal_backend(v);
    return b == GFXHOST__TEMPORAL_BACKEND_ASR     ? v
           : b == GFXHOST__TEMPORAL_BACKEND_SGSR2 ? v - GFXHOST__TEMPORAL_SGSR2_QUALITY + 1
           : b == GFXHOST__TEMPORAL_BACKEND_FSR3  ? v - GFXHOST__TEMPORAL_FSR3_QUALITY + 1
                                                  : 0;
}

const char *gfxhost__temporal_backend_name(int v) {
    int b = gfxhost__temporal_backend(v);
    return b == GFXHOST__TEMPORAL_BACKEND_ASR     ? "Arm ASR"
           : b == GFXHOST__TEMPORAL_BACKEND_SGSR2 ? "SGSR2"
           : b == GFXHOST__TEMPORAL_BACKEND_FSR3  ? "FSR 3.1"
                                                  : "off";
}

// ---- FSR 3.1 device fact fsr3_desktop (temporal.h)
// a SPIR-V capability (OpCapability operand) the device can run; NULL yes, else the missing feature
static const char *fsr3_cap_missing(const GfxhostFsr3Dev *d, uint32_t c) {
    switch (c) {
    case 0: case 1: case 43: case 44: case 46: case 47: case 50: return NULL;   // (Matrix, Shader, Sampled1D, Image1D, SampledBuffer, ImageBuffer, ImageQuery: every Vulkan device)
    case 9: return d->f16 ? NULL : "shaderFloat16";
    case 22: return d->i16 ? NULL : "shaderInt16";
    case 11: return d->i64 ? NULL : "shaderInt64";
    case 49: return d->ext_formats ? NULL : "shaderStorageImageExtendedFormats";
    case 55: return d->read_no_format ? NULL : "shaderStorageImageReadWithoutFormat";
    case 56: return d->write_no_format ? NULL : "shaderStorageImageWriteWithoutFormat";
    case 61: return d->sg_compute && (d->sg_ops & GFXHOST__SG_BASIC) ? NULL : "subgroup operations in compute";
    case 62: return d->sg_compute && (d->sg_ops & GFXHOST__SG_VOTE) ? NULL : "subgroup vote operations in compute";
    case 63: return d->sg_compute && (d->sg_ops & GFXHOST__SG_ARITH) ? NULL : "subgroup arithmetic operations in compute";
    case 64: return d->sg_compute && (d->sg_ops & GFXHOST__SG_BALLOT) ? NULL : "subgroup ballot operations in compute";
    case 65: return d->sg_compute && (d->sg_ops & GFXHOST__SG_SHUFFLE) ? NULL : "subgroup shuffle operations in compute";
    case 66: return d->sg_compute && (d->sg_ops & GFXHOST__SG_SHUFFLE_REL) ? NULL : "subgroup relative shuffle operations in compute";
    case 67: return d->sg_compute && (d->sg_ops & GFXHOST__SG_CLUSTERED) ? NULL : "subgroup clustered operations in compute";
    case 68: return d->sg_compute && (d->sg_ops & GFXHOST__SG_QUAD) ? NULL : "subgroup quad operations in compute";
    case 4433: return d->storage16 ? NULL : "storageBuffer16BitAccess";
    case 4434: return d->ubo16 ? NULL : "uniformAndStorageBuffer16BitAccess";
    case 4435: return d->push16 ? NULL : "storagePushConstant16";
    default: return "a SPIR-V capability this probe does not know";   // (a new blob capability: unavailable until it is mapped here)
    }
}

const char *gfxhost__fsr3_why(const GfxhostFsr3Dev *d, const uint32_t *caps, int ncaps) {
    if (!d) return "no device";
    if (!d->desktop_vendor)
        return "not a desktop-class GPU (FSR 3.1 is offered on AMD RDNA2+, NVIDIA Turing+, Intel Xe-HPG+)";
    if (!d->mesh_shader) return "an older GPU architecture (no mesh shaders: before AMD RDNA2, NVIDIA Turing, Intel Xe-HPG)";
    if (!d->api12) return "Vulkan 1.2";
    bool f16_sg = false, has16 = false;
    for (int i = 0; i < ncaps; i++) {
        const char *m = fsr3_cap_missing(d, caps[i]);
        if (m) return m;
        if (caps[i] == 9 || caps[i] == 22) has16 = true;
        if (caps[i] >= 61 && caps[i] <= 68) f16_sg = true;
    }
    if (has16 && f16_sg && !d->sg_ext_types) return "shaderSubgroupExtendedTypes (subgroup operations on 16-bit values)";
    return NULL;
}

void gfxhost__temporal_fsr3(const char *why) { atomic_store(&g_fsr3_why, why); }

const char *gfxhost__temporal_fsr3_unavailable(void) { return atomic_load(&g_fsr3_why); }

int gfxhost__temporal_decide(const GfxhostTemporalShape *have, const GfxhostTemporalShape *want) {
    if (!want || !want->render_w || !want->render_h || !want->out_w || !want->out_h) return GFXHOST__UP_SKIP;
    if (want->out_w <= want->render_w && want->out_h <= want->render_h) return GFXHOST__UP_SKIP;   // (not an upscale)
    if (!gfxhost__temporal_backend(want->preset)) return GFXHOST__UP_SKIP;
    if (!have) return GFXHOST__UP_CREATE;
    if (have->render_w != want->render_w || have->render_h != want->render_h || have->out_w != want->out_w ||
        have->out_h != want->out_h || have->preset != want->preset || have->flags != want->flags)
        return GFXHOST__UP_RECREATE;
    return GFXHOST__UP_KEEP;
}

double gfxhost__temporal_preset_ratio(int preset) {
    switch (gfxhost__temporal_preset(preset)) {
    case GFXHOST__TEMPORAL_ASR_QUALITY: return 1.5;
    case GFXHOST__TEMPORAL_ASR_BALANCED: return 1.7;
    case GFXHOST__TEMPORAL_ASR_PERFORMANCE: return 2.0;
    case GFXHOST__TEMPORAL_ASR_ULTRA: return 3.0;
    default: return 0;
    }
}

double gfxhost__temporal_ratio(void) {
    if (!gfxhost__temporal_on ||
        gfxhost__temporal_ratio_resolve_cls(gfxhost__sv_upscaler_temporal_ratio(), atomic_load(&g_class)) != GFXHOST__TEMPORAL_RATIO_PRESET)
        return 0;
    return gfxhost__temporal_preset_ratio(gfxhost__temporal_on);
}

void gfxhost__temporal_test_reset(void) {
    atomic_store(&g_fsr3_why, NULL);
    memset(&g_port, 0, sizeof g_port);
    atomic_store(&g_device, -1);
    atomic_store(&g_class, GFXHOST__TCLASS_UNKNOWN);
    gfxhost__temporal_on = 0;
}
