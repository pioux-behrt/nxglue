// gfx-host: the temporal upscaler's Arm ASR backend (upscaler.h; CONTRACTS §1.38; mv-hook S3). The only file that
// includes Arm ASR's headers (third_party/arm-asr, MIT, unmodified; its prebuilt SPIR-V). C interface, C++20 inside.
// Allocations only in gfxhost__up_create (the context, its scratch memory; ASR's images and pipelines); the per-frame
// record makes none on the heap (ASR makes its per-frame image views for the inputs: driver objects, freed by its
// own frame ring).
// SPDX-License-Identifier: MIT
#include "upscaler.h"
#include <host/ffxm_fsr2.h>
#include <host/backends/vk/ffxm_vk.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>

using namespace arm;   // (ASR's names live in namespace arm)

struct GfxhostUpCtx {
    FfxmFsr2Context fsr;
    FfxmFsr2ContextDescription desc;
    void *scratch;
    size_t scratch_size;
    GfxhostUpDesc d;
};

static void (*g_log)(const char *line);
static std::atomic<int> g_last_error{0};

static void up_message(FfxmMsgType type, const wchar_t *msg) {
    if (!g_log) return;
    static std::atomic<int> n{0};
    if (n.fetch_add(1) >= 32) return;   // (a runtime that repeats a warning each frame: the first ones only)
    char line[320];
    int k = snprintf(line, sizeof line, "[asr] %s: ", type == FFXM_MESSAGE_TYPE_ERROR ? "error" : "warning");
    for (size_t i = 0; msg && msg[i] && k < (int)sizeof line - 2; i++) line[k++] = msg[i] < 128 ? (char)msg[i] : '?';
    line[k++] = '\n';
    line[k] = 0;
    g_log(line);
}

static FfxmSurfaceFormat surface_format(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return FFXM_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return FFXM_SURFACE_FORMAT_R8G8B8A8_UNORM;   // (raw: as the other post passes read it)
    case VK_FORMAT_R16G16B16A16_SFLOAT: return FFXM_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return FFXM_SURFACE_FORMAT_R32G32B32A32_FLOAT;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return FFXM_SURFACE_FORMAT_R11G11B10_FLOAT;
    case VK_FORMAT_R32_SFLOAT: return FFXM_SURFACE_FORMAT_R32_FLOAT;
    case VK_FORMAT_R8_UNORM: return FFXM_SURFACE_FORMAT_R8_UNORM;
    default: return FFXM_SURFACE_FORMAT_UNKNOWN;
    }
}

extern "C" void gfxhost__ffxm_vk_general_layouts(int on);   // (ffxm_vk.cpp, gfx-host patch)

extern "C" GfxhostUpCtx *gfxhost__up_create(const GfxhostUpDesc *d, char *err, uint32_t errn) {
    g_log = d->log;
    gfxhost__ffxm_vk_general_layouts(d->general_layouts);   // (before the context: its render passes name the layouts)
    GfxhostUpCtx *c = (GfxhostUpCtx *)calloc(1, sizeof *c);
    if (!c) { snprintf(err, errn, "out of memory"); return nullptr; }
    c->d = *d;
    c->scratch_size = ffxmGetScratchMemorySizeVK(d->phys, FFXM_FSR2_CONTEXT_COUNT);
    c->scratch = calloc(1, c->scratch_size);
    if (!c->scratch) { free(c); snprintf(err, errn, "out of memory (scratch %zu bytes)", c->scratch_size); return nullptr; }
    VkDeviceContext dc = {d->dev, d->phys, vkGetDeviceProcAddr};
    FfxmErrorCode r = ffxmGetInterfaceVK(&c->desc.backendInterface, ffxmGetDeviceVK(&dc), c->scratch, c->scratch_size,
                                         FFXM_FSR2_CONTEXT_COUNT);
    if (r != FFXM_OK) {
        snprintf(err, errn, "ffxmGetInterfaceVK: %d", (int)r);
        free(c->scratch), free(c);
        return nullptr;
    }
    c->desc.qualityMode = (FfxmFsr2ShaderQualityMode)(d->preset < 1 ? 1 : d->preset > 4 ? 4 : d->preset);
    c->desc.flags = (d->depth_inverted ? FFXM_FSR2_ENABLE_DEPTH_INVERTED : 0) | (d->depth_infinite ? FFXM_FSR2_ENABLE_DEPTH_INFINITE : 0) |
                    FFXM_FSR2_ENABLE_AUTO_EXPOSURE;
    c->desc.maxRenderSize = {d->max_render_w, d->max_render_h};
    c->desc.displaySize = {d->out_w, d->out_h};
    c->desc.fpMessage = up_message;
    r = ffxmFsr2ContextCreate(&c->fsr, &c->desc);
    if (r != FFXM_OK) {
        snprintf(err, errn, "ffxmFsr2ContextCreate: %d", (int)r);
        free(c->scratch), free(c);
        return nullptr;
    }
    // the shader variant ASR picked (its own device probe: fp16 permutations when the device has shaderFloat16 and
    // lists VK_KHR_shader_float16_int8), logged once per context for the bench rows
    FfxmDeviceCapabilities caps = {};
    if (g_log && c->desc.backendInterface.fpGetDeviceCapabilities(&c->desc.backendInterface, &caps) == FFXM_OK) {
        char line[160];
        snprintf(line, sizeof line, "[asr] shader variant %s, wave %u-%u, shader quality %d\n", caps.fp16Supported ? "fp16" : "fp32",
                 caps.waveLaneCountMin, caps.waveLaneCountMax, (int)c->desc.qualityMode);
        g_log(line);
    }
    return c;
}

extern "C" void gfxhost__up_destroy(GfxhostUpCtx *c) {
    if (!c) return;
    ffxmFsr2ContextDestroy(&c->fsr);
    free(c->scratch);
    free(c);
}

static FfxmResource res(const GfxhostUpImage &i, FfxmResourceStates state, FfxmResourceUsage usage) {
    FfxmResourceDescription rd = {};
    rd.type = FFXM_RESOURCE_TYPE_TEXTURE2D;
    rd.format = surface_format(i.format);
    rd.width = i.w;
    rd.height = i.h;
    rd.depth = 1;
    rd.mipCount = 1;
    rd.flags = FFXM_RESOURCE_FLAGS_NONE;
    rd.usage = usage;
    return ffxmGetResourceVK((void *)i.image, rd, nullptr, state);
}

extern "C" void gfxhost__up_record(VkCommandBuffer cb, const void *frame) {
    const GfxhostUpFrame *f = (const GfxhostUpFrame *)frame;
    if (!f->ctx) return;
    FfxmFsr2DispatchDescription dd = {};
    dd.commandList = ffxmGetCommandListVK(cb);
    dd.color = res(f->color, FFXM_RESOURCE_STATE_GENERIC_READ, FFXM_RESOURCE_USAGE_READ_ONLY);
    dd.depth = res(f->depth, FFXM_RESOURCE_STATE_GENERIC_READ, FFXM_RESOURCE_USAGE_READ_ONLY);
    dd.motionVectors = res(f->mv, FFXM_RESOURCE_STATE_GENERIC_READ, FFXM_RESOURCE_USAGE_READ_ONLY);
    if (f->reactive.image) dd.reactive = res(f->reactive, FFXM_RESOURCE_STATE_GENERIC_READ, FFXM_RESOURCE_USAGE_READ_ONLY);
    dd.output = res(f->out, FFXM_RESOURCE_STATE_UNORDERED_ACCESS, (FfxmResourceUsage)(FFXM_RESOURCE_USAGE_RENDERTARGET | FFXM_RESOURCE_USAGE_UAV));
    dd.jitterOffset = {f->jitter_x, f->jitter_y};
    dd.motionVectorScale = {(float)f->render_w, (float)f->render_h};   // (UV deltas: ASR divides by the render size)
    dd.renderSize = {f->render_w, f->render_h};
    dd.enableSharpening = f->sharpness > 0;
    dd.sharpness = f->sharpness;
    dd.frameTimeDelta = f->dt_ms > 0 ? f->dt_ms : 16.7f;
    dd.preExposure = 1.0f;
    dd.reset = f->reset;
    dd.cameraNear = f->camera_near;
    dd.cameraFar = f->camera_far;
    dd.cameraFovAngleVertical = f->fov_y;
    dd.viewSpaceToMetersFactor = 1.0f;
    FfxmErrorCode r = ffxmFsr2ContextDispatch(&f->ctx->fsr, &dd);
    if (r != FFXM_OK) {
        int was = g_last_error.exchange((int)r);
        if (was != (int)r && g_log) {
            char line[96];
            snprintf(line, sizeof line, "[asr] ffxmFsr2ContextDispatch: %d\n", (int)r);
            g_log(line);
        }
    }
}

extern "C" int gfxhost__up_last_error(void) { return g_last_error.load(); }
