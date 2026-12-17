// gfx-host internal: the temporal upscaler's port opt-in and on / off state (CONTRACTS §1.38, HOST_ABI 31; mv-hook S3).
// No Vulkan here (menu, settings and the entry see it): the device side is src/nvn/vulkan/upscaler.h.
//
// What turns it on, all of:
// - the port opted in (gfxhost_temporal_enable with GFXHOST_TEMPORAL_OPT_IN, include/gfxhost_entry.h), before the
//   device is made; or the debug setting NXGLUE_DEBUG_TEST=upscaler_temporal_force=1 (any port, for tests);
// - the [video] row upscaler_temporal is not off at start (apply: restart; the generated motion vectors of S2 and the
//   device features are set when the device is made);
// - the device can run it (gfxhost__temporal_device: 16-bit shader types, storage-image extended formats, subgroup quad
//   operations in compute, SPIR-V 1.4, the motion-vector limits; not Intel ANV);
// - the row value's cell in the availability table below (F3: backend x preset x device class) is offered or hidden:
//   Arm ASR is offered on desktop-class GPUs; on Mali / Adreno its Performance / Ultra presets are hidden (ini only) and
//   Quality / Balanced unavailable; SGSR2 everywhere; FSR 3.1 where fsr3_desktop holds. An unavailable saved value shows
//   "Unavailable on this GPU" and falls back to off (one log line). NXGLUE_DEBUG_TEST=upscaler_temporal_force=1 still forces Arm
//   ASR on (tests).
// Off (any of them missing): nothing here or in the backends runs per frame; the present path tests one int.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "gfxhost_entry.h"
#include "temporal_class.h"

// the [video] row's values (settings.tsv NXGLUE_UPSCALER_TEMPORAL): 0 off; 1..4 Arm ASR at a shader quality preset;
// 5..8 SGSR2 (Snapdragon Game Super Resolution 2, upscaler_sgsr2.c) at the same four presets (one shader: the preset
// only names the render ratio of the ratio row). One row, one path (exec_present.c up_prepare / up_run): the backend
// is the only difference.
#define GFXHOST__TEMPORAL_OFF 0
#define GFXHOST__TEMPORAL_ASR_QUALITY 1
#define GFXHOST__TEMPORAL_ASR_BALANCED 2
#define GFXHOST__TEMPORAL_ASR_PERFORMANCE 3
#define GFXHOST__TEMPORAL_ASR_ULTRA 4
#define GFXHOST__TEMPORAL_SGSR2_QUALITY 5
#define GFXHOST__TEMPORAL_SGSR2_BALANCED 6
#define GFXHOST__TEMPORAL_SGSR2_PERFORMANCE 7
#define GFXHOST__TEMPORAL_SGSR2_ULTRA 8
// 9..12 AMD FSR 3.1.4 (upscaler_fsr3.cpp; FidelityFX SDK v1.1.4, MIT) at the four presets: offered only where the
// device fact fsr3_desktop holds (gfxhost__fsr3_why below; owner 11-29 fsr31-1129)
#define GFXHOST__TEMPORAL_FSR3_QUALITY 9
#define GFXHOST__TEMPORAL_FSR3_BALANCED 10
#define GFXHOST__TEMPORAL_FSR3_PERFORMANCE 11
#define GFXHOST__TEMPORAL_FSR3_ULTRA 12
// 13 auto (the default; owner 11-30 sgsr2-1129-fu1): the device class picks the value at the start, once the GPU is
// picked (gfxhost__temporal_resolve): SGSR2 Quality on the mobile classes (Arm Mali, Qualcomm Adreno), off on every other
// class (desktop, other, unknown: unchanged). An ini / environment / port default / saved menu value is not auto and wins.
#define GFXHOST__TEMPORAL_AUTO 13
// the backend of a row value: 0 none (off or out of range), 1 Arm ASR, 2 SGSR2, 3 FSR 3.1
#define GFXHOST__TEMPORAL_BACKEND_ASR 1
#define GFXHOST__TEMPORAL_BACKEND_SGSR2 2
#define GFXHOST__TEMPORAL_BACKEND_FSR3 3
int gfxhost__temporal_backend(int value);
// the preset of a row value (1 quality .. 4 ultra performance, for either backend), 0 for off or out of range
int gfxhost__temporal_preset(int value);
// "Arm ASR" / "SGSR2" / "FSR 3.1" / "off" (logs)
const char *gfxhost__temporal_backend_name(int value);
// the mobile default (owner 11-30 sgsr2-1129-fu1, research/sgsr2-gameplay-20261130.md: frame ms -41% rock5 Mali,
// -25% Dragon Adreno): a device class (temporal_class.h) whose auto value is SGSR2 Quality at the preset ratio
bool gfxhost__temporal_class_mobile(int cls);
// (pure) the row value auto stands for on a GPU of class cls; any other value is itself
int gfxhost__temporal_resolve_cls(int v, int cls);
// the row value v on this GPU (the class set by gfxhost__temporal_gpu; before the GPU is picked: unknown, auto = off)
int gfxhost__temporal_resolve(int v);

// (entry/names.c, gfxhost_temporal_enable) 1: taken (copied); 0: refused (NULL, size too small, or the device exists)
int gfxhost__temporal_enable(const GfxhostTemporal *t);
// the port's declaration with the defaults filled in (camera near 0.1, far 1000, fov_y 1.0 rad, reactive_max 0.9),
// valid when gfxhost__temporal_offered(); else zeroed
void gfxhost__temporal_params(GfxhostTemporal *out);
// the port opted in (or NXGLUE_DEBUG_TEST=upscaler_temporal_force=1) and the device, once made, can run it: the row shows
bool gfxhost__temporal_offered(void);
// (device.c, before the device is made) offered, available on this GPU and the row's value at start is not off:
// enable the features
bool gfxhost__temporal_wanted(void);
// ---- the availability table (F3; owner 11-29 mvs3-asr-menu-fu1, 11-30 asr-opt-1129 "as recommended"): each row value
// (backend x preset) per device class (temporal_class.h) is one of
//   OFFERED      the menu shows it and the run uses it;
//   HIDDEN       the menu skips it, but a value set outside the menu (ini, environment, port default) is used, with one
//                "[upscaler] ... set from the ini" line;
//   UNAVAILABLE  the menu shows "Unavailable on this GPU" with the reason while it is saved and skips it; the run is off.
//                class:    DESKTOP / unknown    MALI, ADRENO               OTHER
//   off                  offered              offered                    offered
//   Arm ASR Q / B        offered              unavailable (> a frame)    unavailable
//   Arm ASR P / U        offered              hidden (ini only)          unavailable
//   SGSR2 (all)          offered              offered                    offered
//   FSR 3.1 (all)        offered where the device fact fsr3_desktop holds, else unavailable (its reason), any class
// NXGLUE_DEBUG_TEST=upscaler_temporal_force=1 makes every Arm ASR cell offered (tests); it does not lift FSR 3.1's fact. The spatial
// upscaler row (FSR1, upscaler) is not in this table: unchanged. auto (the row default) resolves before the table is read
// (gfxhost__temporal_resolve): SGSR2 Quality on Mali / Adreno (offered there), off elsewhere; auto itself is offered everywhere.
#define GFXHOST__AVAIL_OFFERED 0
#define GFXHOST__AVAIL_HIDDEN 1
#define GFXHOST__AVAIL_UNAVAILABLE 2
// (pure) the cell of row value v on a GPU of class cls; fsr3_why: FSR 3.1's device fact (NULL holds); forced: the debug force.
// why (may be NULL): the reason for HIDDEN / UNAVAILABLE (a static string), NULL when offered
int gfxhost__temporal_cell(int v, int cls, const char *fsr3_why, bool forced, const char **why);
// the cell of v on this GPU (the class and fact set below; before the GPU is picked: desktop)
int gfxhost__temporal_value_avail(int v, const char **why);
// the menu shows v and its cycling stops on it (OFFERED)
bool gfxhost__temporal_value_offered(int v);
// the run may use v (OFFERED or HIDDEN): gfxhost__temporal_wanted_value
bool gfxhost__temporal_value_usable(int v);
// (device.c device_chosen, once the GPU is picked and before the device is made) the device class (GfxhostDevInfo.temporal_class).
// On Mali / Adreno it also runs the one-time ini migration (owner 11-30 sgsr2-default-1130-fu1, settings_video.c): an ini
// upscaler_temporal = off / upscaler_temporal_ratio = resolution saved before the auto default becomes auto, once per ini
// (the marker key upscaler_temporal_migrated); desktop / other / unknown classes leave the ini alone.
void gfxhost__temporal_gpu(int cls);
// the device class set above (GFXHOST__TCLASS_UNKNOWN: not yet)
int gfxhost__temporal_class(void);
// offered but Arm ASR gated on this GPU (any cell not offered: Mali, Adreno, other): the GPU kind ("an Arm Mali GPU");
// NULL: available, or NXGLUE_DEBUG_TEST=upscaler_temporal_force=1 (forced on for tests). SGSR2 is not gated.
const char *gfxhost__temporal_unavailable(void);
// (tests) gfxhost__temporal_wanted for a row value v
bool gfxhost__temporal_wanted_value(int v);
// (device.c, after the device is made) whether it can run it; why: the missing part (logged once). Sets the state below.
void gfxhost__temporal_device(bool usable, const char *why);
// on for this run: wanted and usable (the row value in effect, 1..12), else 0. Read on every present: a plain int.
extern int gfxhost__temporal_on;

// ---- FSR 3.1's device fact `fsr3_desktop` (owner 11-29 fsr31-1129: a device fact, not "dedicated GPU"). Both of:
// - the GPU class: a PCI vendor of a desktop-class architecture (AMD, NVIDIA, Intel: GfxhostDevInfo amd / nvidia / intel, src/device/) whose GPU has
//   VK_EXT_mesh_shader meshShader, the architecture marker: AMD RDNA2 and later (gfx10.3+, the 680M / 780M iGPUs
//   included), NVIDIA Turing and later, Intel Xe-HPG / Xe2. GCN / Vega / RDNA1, Pascal and older, Intel Gen9 .. Xe-LP,
//   every tiler (Mali, Adreno, PowerVR) and CPU drivers fail it. Read from the live device, never from a list of names.
// - the feature probe: Vulkan 1.2, every SPIR-V capability the generated FSR 3.1 blobs declare (tools/ffxperm,
//   ffxperm_caps.h) is a feature the device has, and the 16-bit subgroup types (quad operations on fp16 values).
// Without it the row's FSR 3.1 values are not offered: the menu skips them, a saved one shows "Unavailable on this GPU"
// and falls back to off for the run (one log line). NXGLUE_DEBUG_TEST=upscaler_temporal_force=1 does not lift it.
#define GFXHOST__SG_BASIC 0x1u      // (VkSubgroupFeatureFlagBits values; no Vulkan header here)
#define GFXHOST__SG_VOTE 0x2u
#define GFXHOST__SG_ARITH 0x4u
#define GFXHOST__SG_BALLOT 0x8u
#define GFXHOST__SG_SHUFFLE 0x10u
#define GFXHOST__SG_SHUFFLE_REL 0x20u
#define GFXHOST__SG_CLUSTERED 0x40u
#define GFXHOST__SG_QUAD 0x80u
typedef struct {
    bool desktop_vendor;        // AMD, NVIDIA or Intel (g_vk.dq: no vendor ids outside src/device/, N3.2)
    bool api12;                 // apiVersion >= 1.2
    bool mesh_shader;           // VK_EXT_mesh_shader listed and meshShader (the class marker)
    bool f16, i16, i64;         // shaderFloat16, shaderInt16, shaderInt64
    bool ext_formats;           // shaderStorageImageExtendedFormats
    bool read_no_format, write_no_format;   // shaderStorageImage{Read,Write}WithoutFormat
    bool sg_compute;            // subgroup operations in the compute stage
    uint32_t sg_ops;            // GFXHOST__SG_* supported
    bool sg_ext_types;          // shaderSubgroupExtendedTypes
    bool storage16, ubo16, push16;   // storageBuffer16BitAccess, uniformAndStorageBuffer16BitAccess, storagePushConstant16
} GfxhostFsr3Dev;
// NULL: the fact holds; else why not (a static string). caps: the SPIR-V capabilities the blobs declare.
const char *gfxhost__fsr3_why(const GfxhostFsr3Dev *d, const uint32_t *caps, int ncaps);
// (exec_present.c vk_fsr3_gpu, before the device is made) the fact for the chosen GPU: NULL holds, else why not
void gfxhost__temporal_fsr3(const char *why);
// why the FSR 3.1 values are unavailable on this GPU (NULL: offered, or the probe has not run)
const char *gfxhost__temporal_fsr3_unavailable(void);
// (menu.c) gfxhost__temporal_value_offered above: the FSR 3.1 values only where the fact holds (the table's FSR 3.1 row)

// ---- the decision the upscaler makes each frame (pure; tests/core/t_core_upscaler.c)
typedef struct {
    uint32_t render_w, render_h;  // the colour input's texture size (the context's largest render size)
    uint32_t out_w, out_h;        // the output size (the game image's place in the window)
    int preset;                   // the row value (GFXHOST__TEMPORAL_ASR_* / _SGSR2_*: a backend change recreates)
    uint32_t flags;               // GFXHOST_TEMPORAL_DEPTH_* (the context's depth mode)
} GfxhostTemporalShape;
enum { GFXHOST__UP_SKIP = 0, GFXHOST__UP_KEEP, GFXHOST__UP_CREATE, GFXHOST__UP_RECREATE };
// have: the context's shape (NULL: no context). Returns SKIP when the frame is not an upscale (output not larger than
// the input in either axis, or a zero size: then the plain path draws it), KEEP when the context fits, CREATE /
// RECREATE (allocations happen only there: a resize, a preset or depth-mode change).
int gfxhost__temporal_decide(const GfxhostTemporalShape *have, const GfxhostTemporalShape *want);

// The render ratio (the [video] row upscaler_temporal_ratio, CONTRACTS §1.38): resolution (0, default) = the Resolution
// row sets the render size as without the upscaler; preset (1) = the preset's own ratio of the window's lines to the
// scene's: Quality 1.5, Balanced 1.7, Performance 2.0, Ultra performance 3.0 (res_model.c: the host scale moves, the game
// size stays). Native (the upscaler off) is unchanged.
#define GFXHOST__TEMPORAL_RATIO_RESOLUTION 0
#define GFXHOST__TEMPORAL_RATIO_PRESET 1
// auto (2, the default; owner 11-30 sgsr2-1129-fu1): preset on the mobile classes (Mali, Adreno: the approved SGSR2
// Quality default renders at 1/1.5 of the window's lines), resolution on every other class (unchanged)
#define GFXHOST__TEMPORAL_RATIO_AUTO 2
// (pure) the ratio row value r on a GPU of class cls (auto resolved); any other value is itself
int gfxhost__temporal_ratio_resolve_cls(int r, int cls);
// the ratio of a row value's preset (either backend: Quality 1.5 .. Ultra 3.0), 0 for off or any other value
double gfxhost__temporal_preset_ratio(int preset);
// the ratio in effect: > 1 when the upscaler is on and the ratio row says preset, else 0 (res_model ResIn.ratio)
double gfxhost__temporal_ratio(void);

// tests: back to the start state (no opt-in, no device)
void gfxhost__temporal_test_reset(void);
