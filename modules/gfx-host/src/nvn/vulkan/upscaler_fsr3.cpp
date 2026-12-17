// gfx-host: the temporal upscaler's FSR 3.1 backend (upscaler.h; CONTRACTS §1.38; owner 11-29 fsr31-1129). The only file
// that includes the FidelityFX SDK's headers (third_party/fidelityfx-fsr3, AMD FidelityFX SDK v1.1.4 = FSR 3.1.4, MIT;
// its upscaler component and Vulkan backend). Its shaders are the permutation headers tools/ffxperm generated offline
// (third_party/fidelityfx-fsr3/gfxhost/permutations, committed; only the keys this file asks for). C interface, C++20
// inside. Allocations only in gfxhost__fsr3_create (the context, its scratch memory; the SDK's images and pipelines);
// the per-frame record makes none on the heap (the SDK makes its per-frame image views: driver objects, freed by its own
// frame ring), as the ASR backend.
// SPDX-License-Identifier: MIT
#include "upscaler.h"
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <FidelityFX/host/backends/vk/ffx_vk.h>
#include <ffx_shader_blobs.h>
#include "ffxperm_caps.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>

struct GfxhostFsr3 {
    FfxFsr3UpscalerContext fsr;
    FfxFsr3UpscalerContextDescription desc;
    // FSR 3.1 upscaler-only use: the dispatch needs three shared resources (dilated depth, dilated motion vectors,
    // reconstructed previous nearest depth) that the SDK leaves to its caller (ffx_fsr3.cpp makes them for FSR 3 + FG).
    // Unset, they resolve to the backend's null slot and the first clear is a vkCmdFillBuffer on VK_NULL_HANDLE (11-29
    // fsr31-s1d smoke, SIGSEGV in RADV). Made once per context in their own effect context of the same backend.
    FfxResourceInternal shared[3];   // (reconstructedPrevNearestDepth, dilatedDepth, dilatedMotionVectors)
    FfxUInt32 shared_id;
    bool shared_made;
    void *scratch;
    size_t scratch_size;
    GfxhostUpDesc d;
};

// The SDK reads every device function through this. Its backend asks for one extension alias,
// vkGetBufferMemoryRequirements2KHR (breadcrumbs setup, always run), and calls it unchecked; on a device that has the
// core 1.1 function but did not enable VK_KHR_get_memory_requirements2 the alias is NULL (a jump to 0 on RADV, 11-29
// fsr31-s1c smoke). A NULL ...KHR name falls back to the core name, which is the same function.
static PFN_vkVoidFunction VKAPI_CALL fsr3_device_proc(VkDevice dev, const char *name) {
    PFN_vkVoidFunction f = vkGetDeviceProcAddr(dev, name);
    size_t n = strlen(name);
    if (!f && n > 3 && n < 128 && !strcmp(name + n - 3, "KHR")) {
        char core[128];
        memcpy(core, name, n - 3), core[n - 3] = 0;
        f = vkGetDeviceProcAddr(dev, core);
    }
    return f;
}

static void (*g_log)(const char *line);
static std::atomic<int> g_last_error{0};
static FfxCreatePipelineFunc g_create_pipeline;   // the SDK backend's own (wrapped by create_pipeline)

static void logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf(const char *fmt, ...) {
    if (!g_log) return;
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    g_log(line);
}

static void up_message(FfxMsgType type, const wchar_t *msg) {
    static std::atomic<int> n{0};
    if (!g_log || n.fetch_add(1) >= 32) return;   // (a runtime that repeats a warning each frame: the first ones only)
    char line[320];
    int k = snprintf(line, sizeof line, "[fsr3] %s: ", type == FFX_MESSAGE_TYPE_ERROR ? "error" : "warning");
    for (size_t i = 0; msg && msg[i] && k < (int)sizeof line - 2; i++) line[k++] = msg[i] < 128 ? (char)msg[i] : '?';
    line[k++] = '\n';
    line[k] = 0;
    g_log(line);
}

// The SDK asks for a pipeline per pass at context creation. A key tools/ffxperm did not generate (a context flag or a
// device this backend does not plan for) has an empty blob: refused here with its pass and options, never handed to
// vkCreateShaderModule with no code.
static FfxErrorCode create_pipeline(FfxInterface *bi, FfxEffect effect, FfxPass pass, uint32_t options, const FfxPipelineDescription *pd,
                                    FfxUInt32 ctx_id, FfxPipelineState *out) {
    FfxShaderBlob blob = {};
    if (ffxGetPermutationBlobByIndex(effect, pass, FFX_BIND_COMPUTE_SHADER_STAGE, options, &blob) != FFX_OK || !blob.data || !blob.size) {
        logf("[fsr3] no generated permutation for pass %d options %#x (tools/ffxperm/fsr3upscaler.spec)\n", (int)pass, options);
        return FFX_ERROR_INVALID_ARGUMENT;
    }
    return g_create_pipeline(bi, effect, pass, options, pd, ctx_id, out);
}

static FfxSurfaceFormat surface_format(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return FFX_SURFACE_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8A8_SRGB: return FFX_SURFACE_FORMAT_R8G8B8A8_UNORM;   // (raw: as the other post passes read it)
    case VK_FORMAT_R16G16B16A16_SFLOAT: return FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT;
    case VK_FORMAT_R32G32B32A32_SFLOAT: return FFX_SURFACE_FORMAT_R32G32B32A32_FLOAT;
    case VK_FORMAT_B10G11R11_UFLOAT_PACK32: return FFX_SURFACE_FORMAT_R11G11B10_FLOAT;
    case VK_FORMAT_R32_SFLOAT: return FFX_SURFACE_FORMAT_R32_FLOAT;
    case VK_FORMAT_R8_UNORM: return FFX_SURFACE_FORMAT_R8_UNORM;
    default: return FFX_SURFACE_FORMAT_UNKNOWN;
    }
}

// The SDK's VK backend (ffx_vk.cpp) points fpSwapChainConfigureFrameGeneration at this function, which lives in the
// SDK's frame-interpolation swapchain. That swapchain is not vendored (FG = S2), so the upscaler-only build defines it
// here; without it every static link of the library (examples, capture tools, test-b2-lib) fails, and the .so would
// carry an unresolved symbol. The upscaler never calls it.
extern "C" FfxErrorCode ffxSetFrameGenerationConfigToSwapchainVK(FfxFrameGenerationConfig const *) {
    return FFX_ERROR_INCOMPLETE_INTERFACE;
}

extern "C" int gfxhost__fsr3_caps(const uint32_t **caps) {
    static const uint32_t c[] = GFXHOST_FFXPERM_CAPS;
    *caps = c;
    return (int)(sizeof c / sizeof *c);
}

// the three shared resources (GfxhostFsr3.shared), as the SDK describes them for this context
static bool shared_make(GfxhostFsr3 *c, char *err, uint32_t errn) {
    FfxInterface *bi = &c->desc.backendInterface;
    FfxFsr3UpscalerSharedResourceDescriptions sd = {};
    FfxErrorCode r = ffxFsr3UpscalerGetSharedResourceDescriptions(&c->fsr, &sd);
    if (r != FFX_OK) { snprintf(err, errn, "ffxFsr3UpscalerGetSharedResourceDescriptions: %d", (int)r); return false; }
    r = bi->fpCreateBackendContext(bi, FFX_EFFECT_SHAREDRESOURCES, nullptr, &c->shared_id);
    if (r != FFX_OK) { snprintf(err, errn, "shared resources backend context: %d", (int)r); return false; }
    c->shared_made = true;
    const FfxCreateResourceDescription *rd[3] = {&sd.reconstructedPrevNearestDepth, &sd.dilatedDepth, &sd.dilatedMotionVectors};
    for (int i = 0; i < 3; i++) {
        r = bi->fpCreateResource(bi, rd[i], c->shared_id, &c->shared[i]);
        if (r != FFX_OK) { snprintf(err, errn, "shared resource %d: %d", i, (int)r); return false; }
    }
    return true;
}

static void shared_free(GfxhostFsr3 *c) {
    FfxInterface *bi = &c->desc.backendInterface;
    for (FfxResourceInternal &s : c->shared)
        if (s.internalIndex) bi->fpDestroyResource(bi, s, c->shared_id), s = {};
    if (c->shared_made) bi->fpDestroyBackendContext(bi, c->shared_id), c->shared_made = false;
}

extern "C" GfxhostFsr3 *gfxhost__fsr3_create(const GfxhostUpDesc *d, char *err, uint32_t errn) {
    g_log = d->log;
    GfxhostFsr3 *c = (GfxhostFsr3 *)calloc(1, sizeof *c);
    if (!c) { snprintf(err, errn, "out of memory"); return nullptr; }
    c->d = *d;
    c->scratch_size = ffxGetScratchMemorySizeVK(d->phys, FFX_FSR3UPSCALER_CONTEXT_COUNT + 1);
    c->scratch = calloc(1, c->scratch_size);
    if (!c->scratch) { free(c); snprintf(err, errn, "out of memory (scratch %zu bytes)", c->scratch_size); return nullptr; }
    VkDeviceContext dc = {d->dev, d->phys, fsr3_device_proc};
    FfxErrorCode r = ffxGetInterfaceVK(&c->desc.backendInterface, ffxGetDeviceVK(&dc), c->scratch, c->scratch_size, FFX_FSR3UPSCALER_CONTEXT_COUNT + 1);
    if (r != FFX_OK) {
        snprintf(err, errn, "ffxGetInterfaceVK: %d", (int)r);
        free(c->scratch), free(c);
        return nullptr;
    }
    g_create_pipeline = c->desc.backendInterface.fpCreatePipeline;
    c->desc.backendInterface.fpCreatePipeline = create_pipeline;
    // low-res (render-size) vectors, not jittered (the mv hook's vectors carry no jitter), LDR colour; the port's depth
    // mode. Every key these flags make is in tools/ffxperm/fsr3upscaler.spec.
    c->desc.flags = (d->depth_inverted ? FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED : 0) | (d->depth_infinite ? FFX_FSR3UPSCALER_ENABLE_DEPTH_INFINITE : 0) |
                    FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE;
    c->desc.maxRenderSize = {d->max_render_w, d->max_render_h};
    c->desc.maxUpscaleSize = {d->out_w, d->out_h};
    c->desc.fpMessage = up_message;
    r = ffxFsr3UpscalerContextCreate(&c->fsr, &c->desc);
    if (r != FFX_OK) {
        snprintf(err, errn, "ffxFsr3UpscalerContextCreate: %d", (int)r);
        free(c->scratch), free(c);
        return nullptr;
    }
    if (!shared_make(c, err, errn)) {
        shared_free(c);
        ffxFsr3UpscalerContextDestroy(&c->fsr);
        free(c->scratch), free(c);
        return nullptr;
    }
    return c;
}

extern "C" void gfxhost__fsr3_destroy(GfxhostFsr3 *c) {
    if (!c) return;
    shared_free(c);   // (before the upscaler context: its destroy drops the backend's last reference)
    ffxFsr3UpscalerContextDestroy(&c->fsr);
    free(c->scratch);
    free(c);
}

static FfxResource res(const GfxhostUpImage &i, FfxResourceStates state, FfxResourceUsage usage) {
    FfxResourceDescription rd = {};
    rd.type = FFX_RESOURCE_TYPE_TEXTURE2D;
    rd.format = surface_format(i.format);
    rd.width = i.w;
    rd.height = i.h;
    rd.depth = 1;
    rd.mipCount = 1;
    rd.flags = FFX_RESOURCE_FLAGS_NONE;
    rd.usage = usage;
    return ffxGetResourceVK((void *)i.image, rd, nullptr, state);
}

extern "C" void gfxhost__fsr3_record(VkCommandBuffer cb, const void *frame) {
    const GfxhostUpFrame *f = (const GfxhostUpFrame *)frame;
    if (!f->fsr3) return;
    FfxFsr3UpscalerDispatchDescription dd = {};
    dd.commandList = ffxGetCommandListVK(cb);
    // (GENERIC_READ: the SDK keeps these in the GENERAL layout, as the other passes expect; COMPUTE_READ would move them)
    dd.color = res(f->color, FFX_RESOURCE_STATE_GENERIC_READ, FFX_RESOURCE_USAGE_READ_ONLY);
    dd.depth = res(f->depth, FFX_RESOURCE_STATE_GENERIC_READ, FFX_RESOURCE_USAGE_READ_ONLY);
    dd.motionVectors = res(f->mv, FFX_RESOURCE_STATE_GENERIC_READ, FFX_RESOURCE_USAGE_READ_ONLY);
    if (f->reactive.image) dd.reactive = res(f->reactive, FFX_RESOURCE_STATE_GENERIC_READ, FFX_RESOURCE_USAGE_READ_ONLY);
    dd.output = res(f->out, FFX_RESOURCE_STATE_UNORDERED_ACCESS, (FfxResourceUsage)(FFX_RESOURCE_USAGE_RENDERTARGET | FFX_RESOURCE_USAGE_UAV));
    FfxInterface *bi = &f->fsr3->desc.backendInterface;
    dd.reconstructedPrevNearestDepth = bi->fpGetResource(bi, f->fsr3->shared[0]);
    dd.dilatedDepth = bi->fpGetResource(bi, f->fsr3->shared[1]);
    dd.dilatedMotionVectors = bi->fpGetResource(bi, f->fsr3->shared[2]);
    dd.jitterOffset = {f->jitter_x, f->jitter_y};
    dd.motionVectorScale = {(float)f->render_w, (float)f->render_h};   // (UV deltas: the SDK divides by the render size)
    dd.renderSize = {f->render_w, f->render_h};
    dd.upscaleSize = {f->out.w, f->out.h};
    dd.enableSharpening = f->sharpness > 0;
    dd.sharpness = f->sharpness;
    dd.frameTimeDelta = f->dt_ms > 0 ? f->dt_ms : 16.7f;
    dd.preExposure = 1.0f;
    dd.reset = f->reset;
    dd.cameraNear = f->camera_near;
    dd.cameraFar = f->camera_far;
    dd.cameraFovAngleVertical = f->fov_y;
    dd.viewSpaceToMetersFactor = 1.0f;
    FfxErrorCode r = ffxFsr3UpscalerContextDispatch(&f->fsr3->fsr, &dd);
    if (r != FFX_OK) {
        int was = g_last_error.exchange((int)r);
        if (was != (int)r) logf("[fsr3] ffxFsr3UpscalerContextDispatch: %d\n", (int)r);
    }
}
