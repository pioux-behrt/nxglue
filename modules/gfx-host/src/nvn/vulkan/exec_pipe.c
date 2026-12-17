// gfx-host Vulkan executor: vertex formats and graphics pipelines.
// Split out of exec.c (research/optimization-study-20261125.md row S1); shared state in exec_int.h.
#include "exec_int.h"

// ================================================================== vertex formats / fixed function tables

static VkFormat vertex_format(uint32_t f) {
    switch (f) {
    case 0x01: return VK_FORMAT_R8_UNORM;
    case 0x02: return VK_FORMAT_R8_SNORM;
    case 0x03: return VK_FORMAT_R8_UINT;
    case 0x04: return VK_FORMAT_R8_SINT;
    case 0x05: return VK_FORMAT_R16_SFLOAT;
    case 0x06: return VK_FORMAT_R16_UNORM;
    case 0x07: return VK_FORMAT_R16_SNORM;
    case 0x08: return VK_FORMAT_R16_UINT;
    case 0x09: return VK_FORMAT_R16_SINT;
    case 0x0A: return VK_FORMAT_R32_SFLOAT;
    case 0x0B: return VK_FORMAT_R32_UINT;
    case 0x0C: return VK_FORMAT_R32_SINT;
    case 0x0D: return VK_FORMAT_R8G8_UNORM;
    case 0x0E: return VK_FORMAT_R8G8_SNORM;
    case 0x0F: return VK_FORMAT_R8G8_UINT;
    case 0x10: return VK_FORMAT_R8G8_SINT;
    case 0x11: return VK_FORMAT_R16G16_SFLOAT;
    case 0x12: return VK_FORMAT_R16G16_UNORM;
    case 0x13: return VK_FORMAT_R16G16_SNORM;
    case 0x14: return VK_FORMAT_R16G16_UINT;
    case 0x15: return VK_FORMAT_R16G16_SINT;
    case 0x16: return VK_FORMAT_R32G32_SFLOAT;
    case 0x17: return VK_FORMAT_R32G32_UINT;
    case 0x18: return VK_FORMAT_R32G32_SINT;
    case 0x19: return VK_FORMAT_R8G8B8_UNORM;
    case 0x1A: return VK_FORMAT_R8G8B8_SNORM;
    case 0x1B: return VK_FORMAT_R8G8B8_UINT;
    case 0x1C: return VK_FORMAT_R8G8B8_SINT;
    case 0x1D: return VK_FORMAT_R16G16B16_SFLOAT;
    case 0x1E: return VK_FORMAT_R16G16B16_UNORM;
    case 0x1F: return VK_FORMAT_R16G16B16_SNORM;
    case 0x20: return VK_FORMAT_R16G16B16_UINT;
    case 0x21: return VK_FORMAT_R16G16B16_SINT;
    case 0x22: return VK_FORMAT_R32G32B32_SFLOAT;
    case 0x23: return VK_FORMAT_R32G32B32_UINT;
    case 0x24: return VK_FORMAT_R32G32B32_SINT;
    case 0x25: return VK_FORMAT_R8G8B8A8_UNORM;
    case 0x26: return VK_FORMAT_R8G8B8A8_SNORM;
    case 0x27: return VK_FORMAT_R8G8B8A8_UINT;
    case 0x28: return VK_FORMAT_R8G8B8A8_SINT;
    case 0x29: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case 0x2A: return VK_FORMAT_R16G16B16A16_UNORM;
    case 0x2B: return VK_FORMAT_R16G16B16A16_SNORM;
    case 0x2C: return VK_FORMAT_R16G16B16A16_UINT;
    case 0x2D: return VK_FORMAT_R16G16B16A16_SINT;
    case 0x2E: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case 0x2F: return VK_FORMAT_R32G32B32A32_UINT;
    case 0x30: return VK_FORMAT_R32G32B32A32_SINT;
    case 0x3D: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case 0x69: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case 0x3F: return VK_FORMAT_B10G11R11_UFLOAT_PACK32;
    case 0x40: return VK_FORMAT_E5B9G9R9_UFLOAT_PACK32;
    case 0x51: return VK_FORMAT_R8_UINT;
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

// 3-component 8/16-bit vertex formats aren't universally supported: read 4 components instead.
static VkFormat vertex_format_supported(VkFormat f) {
    static uint8_t known[256];  // 1 ok, 2 not
    uint32_t i = f < 256 ? f : 0;
    if (!known[i]) {
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
        known[i] = (p.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) ? 1 : 2;
    }
    if (known[i] == 1) return f;
    { static uint8_t told[256]; if (!told[i]++) LOG("[vk] vertex format %d unsupported: read as 4 components\n", f); }
    switch (f) {
    case VK_FORMAT_R8G8B8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_R8G8B8_SNORM: return VK_FORMAT_R8G8B8A8_SNORM;
    case VK_FORMAT_R8G8B8_UINT: return VK_FORMAT_R8G8B8A8_UINT;
    case VK_FORMAT_R8G8B8_SINT: return VK_FORMAT_R8G8B8A8_SINT;
    case VK_FORMAT_R16G16B16_SFLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case VK_FORMAT_R16G16B16_UNORM: return VK_FORMAT_R16G16B16A16_UNORM;
    case VK_FORMAT_R16G16B16_SNORM: return VK_FORMAT_R16G16B16A16_SNORM;
    case VK_FORMAT_R16G16B16_UINT: return VK_FORMAT_R16G16B16A16_UINT;
    case VK_FORMAT_R16G16B16_SINT: return VK_FORMAT_R16G16B16A16_SINT;
    default: return VK_FORMAT_R32G32B32A32_SFLOAT;
    }
}

static VkBlendFactor blend_factor(uint8_t f) {
    switch (f) {
    case 1: return VK_BLEND_FACTOR_ZERO;
    case 2: return VK_BLEND_FACTOR_ONE;
    case 3: return VK_BLEND_FACTOR_SRC_COLOR;
    case 4: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
    case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case 7: return VK_BLEND_FACTOR_DST_ALPHA;
    case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case 9: return VK_BLEND_FACTOR_DST_COLOR;
    case 10: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case 0x10: return VK_BLEND_FACTOR_SRC1_COLOR;
    case 0x11: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case 0x12: return VK_BLEND_FACTOR_SRC1_ALPHA;
    case 0x13: return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    case 0x61: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case 0x62: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case 0x63: return VK_BLEND_FACTOR_CONSTANT_ALPHA;
    case 0x64: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
    default: {
        static uint8_t warned[256];
        if (!warned[f]++) LOG("[vk] unknown blend factor %#x\n", f);
        return VK_BLEND_FACTOR_ONE;
    }
    }
}

static VkBlendOp blend_op(uint8_t e) {
    switch (e) {
    case 2: return VK_BLEND_OP_SUBTRACT;
    case 3: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case 4: return VK_BLEND_OP_MIN;
    case 5: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

VkStencilOp stencil_op(uint8_t o) {
    switch (o) {
    case 2: return VK_STENCIL_OP_ZERO;
    case 3: return VK_STENCIL_OP_REPLACE;
    case 4: return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case 5: return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case 6: return VK_STENCIL_OP_INVERT;
    case 7: return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case 8: return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default: return VK_STENCIL_OP_KEEP;
    }
}

int rt_kind(uint32_t f) {
    switch (f) {
    case 0x03: case 0x08: case 0x0B: case 0x0F: case 0x14: case 0x17: case 0x27: case 0x2C: case 0x2F: case 0x3E: return 2;
    case 0x04: case 0x09: case 0x0C: case 0x10: case 0x15: case 0x18: case 0x28: case 0x2D: case 0x30: return 1;
    default: return 0;
    }
}


// ================================================================== graphics pipelines
// Everything a pipeline bakes in, captured by value so it can be built on a worker thread.
// The constant stream unbound attributes read: binding 16, past NVN's 16 streams, when the device has 17 bindings or
// more (libmali, Turnip, RADV: 32). Vulkan's minimum maxVertexInputBindings is 16 (malisx2, PanVK): there it takes the
// highest binding the draw's real streams leave free, never one past the limit (malisx2's assertion build aborted
// two games on binding 16; its release build wrote past its 16-entry vertex buffer array).
#define ZERO_BINDING 16
static uint32_t zero_binding_for(uint32_t used) {
    uint32_t lim = g_vk.props.limits.maxVertexInputBindings;
    if (lim == 0 || lim > ZERO_BINDING) return ZERO_BINDING;
    for (int s = (int)lim - 1; s >= 0; s--) if (!(used >> s & 1)) return (uint32_t)s;
    return 32;
}

// (record.c, at the bind) the pipeline of a Pipe: NULL while it builds (wait: sleeps until it is done) or failed
VkPipeline pipe_resolve(void *obj, bool wait) {
    Pipe *pp = obj;
    int st_;
    while ((st_ = atomic_load(&pp->state)) == 0) {
        if (!wait) return VK_NULL_HANDLE;
        struct timespec ts = {0, 200000};
        nanosleep(&ts, NULL);
    }
    return st_ == 1 ? __atomic_load_n(&pp->pipe, __ATOMIC_ACQUIRE) : VK_NULL_HANDLE;  // (gpl_build swaps it once)
}



static VkPrimitiveTopology topo_class_base(uint8_t c) {
    return c == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : c == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
}


// vl (optional): the vertex layout, also when the key leaves it out (dynamic vertex input)
void pipe_key_fill(PipeKey *k, Prog *pr, const PipeIn *in, const VkFormat color[8], uint32_t ncolor, VkFormat depth,
                          VkFormat stencil, uint32_t samples, VtxLayout *vl) {
    memset(k, 0, sizeof *k);
    k->prog = pr;
    k->ncolor = ncolor;
    // (only the pass's own slots: begin_pass leaves the slots past them as the last pass with more targets set them -
    // a depth-only pass's key carried the previous pass's color formats, so prepared pipelines never matched it)
    for (uint32_t i = 0; i < ncolor && i < 8; i++) k->color[i] = color[i];
    k->depth = depth;
    k->stencil = stencil;
    k->samples = samples;
    VtxLayout l_, *l = vl ? vl : &l_;
    memset(l, 0, sizeof *l);
    uint32_t unbound = 0;
    for (int i = 0; i < 32; i++) {
        if (!(pr->vi->attr_mask & (1u << i))) continue;
        l->attr_mask |= 1u << i;
        uint32_t a = i < in->nattrib ? in->attrib[i] : 0x2E;
        uint32_t fmt = a & 0xFF, stream = (a >> 8) & 0x1F, off = a >> 13;
        if (i >= in->nattrib || fmt == 0 || stream >= 16) {  // unbound attribute: (0, 0, 0, 1) from a constant stream
            unbound |= 1u << i;
            continue;
        }
        l->attr_fmt[i] = vertex_format_supported(vertex_format(fmt));
        l->attr_off[i] = off;
        l->attr_bind[i] = stream;
        l->used_streams |= 1u << stream;
    }
    for (int s = 0; s < 16; s++) {
        if (!(l->used_streams & (1u << s))) continue;
        l->stride[s] = s < in->nstream ? in->stream[s][0] : 0;
        l->divisor[s] = s < in->nstream && l->stride[s] ? in->stream[s][1] : 0;
        if (l->divisor[s] > 1 && !g_vk.divisor) l->divisor[s] = 1;
    }
    l->zero_bind = 32;
    if (unbound) {  // (after the real streams: the constant one takes a binding they leave free)
        uint32_t zb = zero_binding_for(l->used_streams);
        if (zb < 32) {
            l->zero_bind = zb;
            l->used_streams |= 1u << zb;
            for (int i = 0; i < 32; i++)
                if (unbound >> i & 1) { l->attr_fmt[i] = VK_FORMAT_R32G32B32A32_SFLOAT; l->attr_bind[i] = zb; }
        } else {  // all 16 bindings carry streams on a 16-binding device: the unbound attributes are left out
            l->attr_mask &= ~unbound;
            static _Atomic int n_nozb;
            if (n_nozb++ < 4) LOG("[vtx] no free vertex binding for unbound attributes %#x (16 streams in use): left out\n", unbound);
        }
    }
    k->attr_mask = l->attr_mask;  // (the program's: the same with either path)
    if (!g_vk.vids) {             // the layout is part of the pipeline
        memcpy(k->attr_fmt, l->attr_fmt, sizeof k->attr_fmt);
        memcpy(k->attr_off, l->attr_off, sizeof k->attr_off);
        memcpy(k->attr_bind, l->attr_bind, sizeof k->attr_bind);
        memcpy(k->stride, l->stride, sizeof k->stride);
        memcpy(k->divisor, l->divisor, sizeof k->divisor);
        k->used_streams = l->used_streams;
    }
    if (pr->fi->mrt_bcast && k->ncolor > 1) {  // (the first few: which programs get colour 0 broadcast, translate.c)
        static _Atomic int n_bc;
        if (n_bc++ < 16) LOG("[mrt] fragment program with MRT enable clear drawn into %u colour targets: colour 0 to each\n", k->ncolor);
    }
    for (uint32_t i = 0; i < k->ncolor && i < 8; i++) {
        if (!in->rt_fmt[i] || k->color[i] == VK_FORMAT_UNDEFINED) continue;
        // Targets the fragment shader doesn't output keep their contents on Metal, but are undefined in Vulkan
        // (NVIDIA writes black): mask them. Foliage depth pre-passes left black silhouettes (user 2026-10-08).
        k->write_mask[i] = ((pr->fi->out_mask >> (i * 4)) & 0xF) ? (in->channel_mask >> (i * 4)) & 0xF : 0;
        if (((in->blend_on >> i) & 1) && !rt_kind(in->rt_fmt[i])) {
            k->blend_on |= (uint8_t)(1u << i);
            memcpy(k->blend[i], in->blend[i], 8);
        }
    }
    k->a2c = in->a2c;
    k->topo_class = in->topo_class;
    k->poly_fill = in->poly_fill;
    if (in->mv_mode && in->mv_idx < k->ncolor && in->mv_idx < 8) {   // (exec_mv.c) the motion-vector attachment
        k->mv_mode = in->mv_mode, k->mv_idx = in->mv_idx;
        k->write_mask[in->mv_idx] = in->mv_mode == 1 ? 0xBu : in->mv_mode == 2 ? 0x4u : 0;   // (R G A / B / none)
        k->blend_on &= (uint8_t)~(1u << in->mv_idx);
    }
}


// nvnCommandBufferSetDepthClamp: vk_setup.c enables depthClamp where the device has it; without it the draw is clipped
static bool depth_clamp_ok(void) {
    static int ok = -1;
    if (ok < 0) { VkPhysicalDeviceFeatures f; vkGetPhysicalDeviceFeatures(g_vk.phys, &f); ok = f.depthClamp != 0; }
    return ok;
}
void pipe_ci_fill(PipeCI *c, const PipeKey *k) {
    memset(c, 0, sizeof *c);
    c->stages[0] = VKI(PipelineShaderStageCreateInfo,
        .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = k->prog->vs, .pName = "main");
    c->stages[1] = VKI(PipelineShaderStageCreateInfo,
        .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = k->a2c && k->prog->fs_late ? k->prog->fs_late : k->prog->fs, .pName = "main");
    uint32_t na = 0, nb = 0, nd = 0;
    for (int i = 0; i < 32; i++)
        if (k->attr_mask & (1u << i)) c->va[na++] = (VkVertexInputAttributeDescription){(uint32_t)i, k->attr_bind[i], k->attr_fmt[i], k->attr_off[i]};
    for (uint32_t s = 0; s < 17; s++) {
        if (!(k->used_streams & (1u << s))) continue;
        bool inst = k->divisor[s] != 0;
        c->vb[nb++] = (VkVertexInputBindingDescription){s, k->stride[s], inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX};
        if (inst && k->divisor[s] > 1 && g_vk.divisor) c->vd[nd++] = (VkVertexInputBindingDivisorDescriptionEXT){s, k->divisor[s]};
    }
    c->dvi = VKI(PipelineVertexInputDivisorStateCreateInfoEXT,
                                                              .vertexBindingDivisorCount = nd, .pVertexBindingDivisors = c->vd);
    c->vi = VKI(PipelineVertexInputStateCreateInfo, .pNext = nd ? &c->dvi : NULL,
                                                   .vertexBindingDescriptionCount = nb, .pVertexBindingDescriptions = c->vb,
                                                   .vertexAttributeDescriptionCount = na, .pVertexAttributeDescriptions = c->va);
    c->ia = VKI(PipelineInputAssemblyStateCreateInfo,
                                                     .topology = topo_class_base(k->topo_class));
    c->vs = VKI(PipelineViewportStateCreateInfo, .viewportCount = 1, .scissorCount = 1);
    c->rs = VKI(PipelineRasterizationStateCreateInfo,
                                                     .polygonMode = (k->poly_fill & 1) ? VK_POLYGON_MODE_FILL : VK_POLYGON_MODE_LINE, .lineWidth = 1,
                                                     .depthClampEnable = (k->poly_fill & 2) && depth_clamp_ok(),
                                                     .rasterizerDiscardEnable = k->prog->xfb_discard);
    c->ms = VKI(PipelineMultisampleStateCreateInfo,
                                                   .rasterizationSamples = (VkSampleCountFlagBits)k->samples, .alphaToCoverageEnable = k->a2c);
    c->ds = VKI(PipelineDepthStencilStateCreateInfo);
    for (uint32_t i = 0; i < k->ncolor; i++) {
        c->cba[i].colorWriteMask = k->write_mask[i];
        if ((k->blend_on >> i) & 1) {
            const uint8_t *b = k->blend[i];
            c->cba[i].blendEnable = VK_TRUE;
            c->cba[i].srcColorBlendFactor = blend_factor(b[1]);
            c->cba[i].dstColorBlendFactor = blend_factor(b[2]);
            c->cba[i].srcAlphaBlendFactor = blend_factor(b[3]);
            c->cba[i].dstAlphaBlendFactor = blend_factor(b[4]);
            c->cba[i].colorBlendOp = blend_op(b[5]);
            c->cba[i].alphaBlendOp = blend_op(b[6]);
        }
    }
    if (k->mv_mode == 2 && k->mv_idx < k->ncolor) {   // (exec_mv.c) a blended draw: the reactive value, max
        VkPipelineColorBlendAttachmentState *a = &c->cba[k->mv_idx];
        a->blendEnable = VK_TRUE;
        a->srcColorBlendFactor = a->dstColorBlendFactor = a->srcAlphaBlendFactor = a->dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        a->colorBlendOp = a->alphaBlendOp = VK_BLEND_OP_MAX;
    }
    c->cb = VKI(PipelineColorBlendStateCreateInfo,
                                                  .attachmentCount = k->ncolor, .pAttachments = c->cba);
    memcpy(c->dyn, DYN, sizeof DYN);
    uint32_t ndyn = NDYN;
    if (g_vk.vids) c->dyn[ndyn++] = VK_DYNAMIC_STATE_VERTEX_INPUT_EXT;
    // A transform-feedback-only program (rasterizer discard) with dynamic vertex input also marks the binding strides
    // dynamic. Valid everywhere (vkCmdSetVertexInputEXT still sets them) and free. Needed by RADV in Mesa 26.0.x: its
    // rasterizer-discard path keeps the strides as static state and reads them from the absent vertex input state, a
    // NULL read in vkCreateGraphicsPipelines (seen on Vega 8 RENOIR, Mesa 26.0.3). Fixed upstream in 26.0.7 and 26.1.0 (radv 87be3922).
    if (g_vk.vids && k->prog->xfb_discard) c->dyn[ndyn++] = VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE;
    c->dy = VKI(PipelineDynamicStateCreateInfo,
                                               .dynamicStateCount = ndyn, .pDynamicStates = c->dyn);
    c->ri = VKI(PipelineRenderingCreateInfo, .colorAttachmentCount = k->ncolor,
                                            .pColorAttachmentFormats = k->color, .depthAttachmentFormat = k->depth,
                                            .stencilAttachmentFormat = k->stencil);
    c->pi = VKI(GraphicsPipelineCreateInfo, .pNext = &c->ri, .stageCount = 2,
                                           .pStages = c->stages, .pVertexInputState = g_vk.vids ? NULL : &c->vi,
                                           .pInputAssemblyState = &c->ia, .pViewportState = &c->vs, .pRasterizationState = &c->rs,
                                           .pMultisampleState = &c->ms, .pDepthStencilState = &c->ds, .pColorBlendState = &c->cb,
                                           .pDynamicState = &c->dy, .layout = k->prog->layout);
}

// ================================================================== graphics pipeline libraries (NXGLUE_DEBUG_FEATURE=gpl)
// Study row R7 (Arm guide 4.0 §3.1/§5.6). Default
// off; on only where the driver has VK_EXT_graphics_pipeline_library (device.c). A pipeline the cache does not hold
// (asked first with FAIL_ON_PIPELINE_COMPILE_REQUIRED, where pipelineCreationCacheControl is on) is built from four
// libraries: vertex input, pre-rasterization (the vertex shader), fragment shader, fragment output. Each library is
// kept by its inputs and reused by every later pipeline with the same ones (one vertex shader with many fragment
// shaders builds its part once), and the four are fast-linked (no link-time optimization: Arm's driver keeps unused
// vertex outputs then, guide 4.0 §5.6). The draw gets that pipeline at once; an optimized one is built behind it on
// the background lane and swapped in (pipe_resolve reads the handle atomically), the fast-linked one destroyed once
// the submissions that may hold it are done:
//   NXGLUE_DEBUG_FEATURE=gpl=1  the whole pipeline again, through vk_create_graphics_pipeline (into the cache: the next run's
//                  cache-only try finds it, and never builds libraries for it)
//   NXGLUE_DEBUG_FEATURE=gpl=3  a link-time optimized link of the same libraries (kept with RETAIN_LINK_TIME_OPTIMIZATION_INFO)
//   NXGLUE_DEBUG_FEATURE=gpl=2  fast link only (measurement: the fast-linked pipelines' GPU cost against =1 / off)
// Off as well with stored pipeline binaries (VK_KHR_pipeline_binary) and NXGLUE_DEBUG_LOG=shader_stats. [gpl] lines count the
// libraries built and reused per part (the vertex-shader reuse census) and time the links.
#ifdef VK_EXT_graphics_pipeline_library
enum { GPL_VI, GPL_PR, GPL_FS, GPL_FO, GPL_NPART };
#define GPL_SLOTS 4096  // per part (a power of two); a full table: that pipeline is built whole
#define GPL_PROBES 64
typedef struct { uint64_t h1, h2; VkPipeline lib; } GplPart;
static GplPart gpl_parts[GPL_NPART][GPL_SLOTS];
static pthread_mutex_t gpl_lock = PTHREAD_MUTEX_INITIALIZER;
typedef struct { VkPipeline p; uint64_t seq; } GplDead;
#define GPL_DEAD_MAX 512
static GplDead gpl_dead[GPL_DEAD_MAX];
static int gpl_ndead;
static _Atomic uint64_t gpl_built[GPL_NPART], gpl_reused[GPL_NPART], gpl_lib_ns, gpl_fast_n, gpl_fast_ns, gpl_cached,
    gpl_opt_n, gpl_opt_ns, gpl_opt_fail, gpl_fallback, gpl_leaked;
static const char *const gpl_part_name[GPL_NPART] = {"vertex input", "pre-rasterization", "fragment shader", "fragment output"};

static bool gpl_on(void) {
    static int on = -1;
    if (on < 0) {
        extern bool g_shader_stats;
        on = g_vk.gpl && !vk_pipeline_binary_on() && !g_shader_stats;
        if (g_vk.gpl)
            LOG("[gpl] NXGLUE_DEBUG_FEATURE=gpl=%d: %s\n", g_vk.gpl, !on ? "off (stored pipeline binaries or NXGLUE_DEBUG_LOG=shader_stats)" :
                g_vk.gpl == 1 ? "fast link from libraries, then the whole pipeline built behind it" :
                g_vk.gpl == 3 ? "fast link from libraries, then a link-time optimized link behind it" : "fast link from libraries only");
        if (on && !g_vk.gpl_cc) LOG("[gpl] no pipelineCreationCacheControl: every new pipeline goes through the libraries\n");
    }
    return on;
}

// Key words of a part: two hashes (128 bits) of what the part is built from
typedef struct { uint64_t w[160]; int n; } GplKey;
static void gk(GplKey *k, uint64_t v) { if (k->n < 160) k->w[k->n++] = v; }
static void gk_mem(GplKey *k, const void *p, size_t n) {  // (structs memset by pipe_ci_fill: padding is zero)
    uint64_t h = hmix(0x9e3779b97f4a7c15ull, p, n);
    gk(k, h), gk(k, (uint64_t)n);
}

// The destroyed-later list: a replaced fast-linked pipeline may sit in a submission being recorded (the recorder binds
// through pipe_resolve), at most the pending one: destroyed once that one is done. Called with gpl_lock held.
static void gpl_sweep_locked(void) {
    if (!gpl_ndead) return;
    uint64_t done = vk_completed_seq();
    int j = 0;
    for (int i = 0; i < gpl_ndead; i++) {
        if (gpl_dead[i].seq <= done) vkDestroyPipeline(g_vk.dev, gpl_dead[i].p, NULL);
        else gpl_dead[j++] = gpl_dead[i];
    }
    gpl_ndead = j;
}

static void gpl_retire(VkPipeline p) {
    pthread_mutex_lock(&gpl_lock);
    gpl_sweep_locked();
    if (gpl_ndead < GPL_DEAD_MAX) gpl_dead[gpl_ndead++] = (GplDead){p, vk_pending_seq() + 1};
    else atomic_fetch_add(&gpl_leaked, 1);  // (kept: never destroyed while it may still run)
    pthread_mutex_unlock(&gpl_lock);
}

// A part: from the table, or built (two workers may build the same one: the first in keeps it)
static VkPipeline gpl_part(int part, const GplKey *key, const VkGraphicsPipelineCreateInfo *pi) {
    uint64_t h1 = hmix(1469598103934665603ull, key->w, (size_t)key->n * 8), h2 = hmix(0x84222325cbf29ce4ull, key->w, (size_t)key->n * 8);
    if (!h1) h1 = 1;
    GplPart *t = gpl_parts[part];
    pthread_mutex_lock(&gpl_lock);
    for (int i = 0; i < GPL_PROBES; i++) {
        GplPart *e = &t[(h1 + (uint64_t)i) & (GPL_SLOTS - 1)];
        if (!e->h1) break;
        if (e->h1 == h1 && e->h2 == h2) {
            VkPipeline l = e->lib;
            pthread_mutex_unlock(&gpl_lock);
            atomic_fetch_add(&gpl_reused[part], 1);
            return l;
        }
    }
    pthread_mutex_unlock(&gpl_lock);
    VkPipeline lib = VK_NULL_HANDLE;
    uint64_t t0 = gfxhost__now_ns();
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, pi, NULL, &lib);
    atomic_fetch_add(&gpl_lib_ns, gfxhost__now_ns() - t0);
    if (r != VK_SUCCESS) {
        static int n;
        if (n++ < 10) LOG("[gpl] %s library failed: %d\n", gpl_part_name[part], r);
        return VK_NULL_HANDLE;
    }
    pthread_mutex_lock(&gpl_lock);
    for (int i = 0; i < GPL_PROBES; i++) {
        GplPart *e = &t[(h1 + (uint64_t)i) & (GPL_SLOTS - 1)];
        if (e->h1 == h1 && e->h2 == h2) {  // (another worker's, in first)
            VkPipeline l = e->lib;
            pthread_mutex_unlock(&gpl_lock);
            vkDestroyPipeline(g_vk.dev, lib, NULL);
            atomic_fetch_add(&gpl_reused[part], 1);
            return l;
        }
        if (!e->h1) {
            e->h1 = h1, e->h2 = h2, e->lib = lib;
            pthread_mutex_unlock(&gpl_lock);
            atomic_fetch_add(&gpl_built[part], 1);
            return lib;
        }
    }
    pthread_mutex_unlock(&gpl_lock);
    vkDestroyPipeline(g_vk.dev, lib, NULL);  // (table full here: the caller builds the pipeline whole)
    return VK_NULL_HANDLE;
}

// The four parts of c (pipe_ci_fill's), as the probe in exec.c splits them
static bool gpl_parts_of(const PipeCI *c, VkPipeline lib[4]) {
    VkPipelineCreateFlags fl = VK_PIPELINE_CREATE_LIBRARY_BIT_KHR |
                               (g_vk.gpl == 3 ? VK_PIPELINE_CREATE_RETAIN_LINK_TIME_OPTIMIZATION_INFO_BIT_EXT : 0);
    static const VkGraphicsPipelineLibraryFlagsEXT part[4] = {
        VK_GRAPHICS_PIPELINE_LIBRARY_VERTEX_INPUT_INTERFACE_BIT_EXT, VK_GRAPHICS_PIPELINE_LIBRARY_PRE_RASTERIZATION_SHADERS_BIT_EXT,
        VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_SHADER_BIT_EXT, VK_GRAPHICS_PIPELINE_LIBRARY_FRAGMENT_OUTPUT_INTERFACE_BIT_EXT};
    for (int i = 0; i < 4; i++) {
        GplKey key = {.n = 0};
        gk(&key, (uint64_t)i), gk(&key, fl), gk(&key, (uint64_t)(uintptr_t)c->pi.layout);
        gk_mem(&key, c->dyn, c->dy.dynamicStateCount * sizeof c->dyn[0]);
        gk(&key, c->ri.viewMask);
        VkGraphicsPipelineLibraryCreateInfoEXT li = VKI(GraphicsPipelineLibraryCreateInfoEXT, .pNext = (void *)&c->ri, .flags = part[i]);
        VkGraphicsPipelineCreateInfo pi = VKI(GraphicsPipelineCreateInfo, .pNext = &li, .flags = fl,
                                              .pDynamicState = &c->dy, .layout = c->pi.layout);
        switch (i) {
        case GPL_VI:
            pi.pVertexInputState = c->pi.pVertexInputState, pi.pInputAssemblyState = &c->ia;
            gk(&key, c->ia.topology), gk(&key, c->ia.primitiveRestartEnable), gk(&key, c->pi.pVertexInputState != NULL);
            if (c->pi.pVertexInputState) {
                gk_mem(&key, c->va, c->vi.vertexAttributeDescriptionCount * sizeof c->va[0]);
                gk_mem(&key, c->vb, c->vi.vertexBindingDescriptionCount * sizeof c->vb[0]);
                gk_mem(&key, c->vd, c->dvi.vertexBindingDivisorCount * sizeof c->vd[0]);
                gk(&key, c->vi.pNext != NULL);
            }
            break;
        case GPL_PR:
            pi.stageCount = 1, pi.pStages = &c->stages[0], pi.pViewportState = &c->vs, pi.pRasterizationState = &c->rs;
            gk(&key, (uint64_t)(uintptr_t)c->stages[0].module), gk(&key, c->stages[0].pSpecializationInfo != NULL);
            gk(&key, c->vs.viewportCount), gk(&key, c->vs.scissorCount);
            gk(&key, c->rs.depthClampEnable), gk(&key, c->rs.rasterizerDiscardEnable), gk(&key, c->rs.polygonMode);
            gk(&key, c->rs.cullMode), gk(&key, c->rs.frontFace), gk(&key, c->rs.depthBiasEnable), gk(&key, c->rs.pNext != NULL);
            gk_mem(&key, &c->rs.depthBiasConstantFactor, 4 * sizeof(float));
            break;
        case GPL_FS:
            pi.stageCount = 1, pi.pStages = &c->stages[1], pi.pDepthStencilState = &c->ds, pi.pMultisampleState = &c->ms;
            gk(&key, (uint64_t)(uintptr_t)c->stages[1].module), gk(&key, c->stages[1].pSpecializationInfo != NULL);
            gk_mem(&key, &c->ds.flags, sizeof c->ds - offsetof(VkPipelineDepthStencilStateCreateInfo, flags));
            // (on to the multisample and format words: a fragment shader library reads both)
            __attribute__((fallthrough));
        case GPL_FO:
            if (i == GPL_FO) pi.pColorBlendState = &c->cb, pi.pMultisampleState = &c->ms;
            gk(&key, c->ms.rasterizationSamples), gk(&key, c->ms.sampleShadingEnable), gk(&key, c->ms.alphaToCoverageEnable);
            gk(&key, c->ms.alphaToOneEnable), gk(&key, c->ms.pSampleMask != NULL);
            gk(&key, c->ri.colorAttachmentCount), gk(&key, c->ri.depthAttachmentFormat), gk(&key, c->ri.stencilAttachmentFormat);
            gk_mem(&key, c->ri.pColorAttachmentFormats, c->ri.colorAttachmentCount * sizeof(VkFormat));
            if (i == GPL_FO) {
                gk(&key, c->cb.logicOpEnable), gk(&key, c->cb.attachmentCount);
                gk_mem(&key, c->cba, c->cb.attachmentCount * sizeof c->cba[0]);
                gk_mem(&key, c->cb.blendConstants, sizeof c->cb.blendConstants);
            }
            break;
        }
        if (!(lib[i] = gpl_part(i, &key, &pi))) return false;
    }
    return true;
}

typedef struct { Pipe *pp; VkPipeline lib[4]; } GplOpt;

// (background lane) the optimized pipeline behind a fast-linked one, swapped in
static void gpl_optimize(void *arg) {
    GplOpt *a = arg;
    Pipe *pp = a->pp;
    VkPipeline opt = VK_NULL_HANDLE;
    uint64_t t0 = gfxhost__now_ns();
    VkResult r;
    if (g_vk.gpl == 3) {
        VkPipelineLibraryCreateInfoKHR li = VKI(PipelineLibraryCreateInfoKHR, .libraryCount = 4, .pLibraries = a->lib);
        VkGraphicsPipelineCreateInfo pi = VKI(GraphicsPipelineCreateInfo, .pNext = &li,
            .flags = VK_PIPELINE_CREATE_LINK_TIME_OPTIMIZATION_BIT_EXT, .layout = pp->k.prog->layout);
        r = vkCreateGraphicsPipelines(g_vk.dev, g_vk.pcache, 1, &pi, NULL, &opt);
    } else {
        PipeCI c;
        pipe_ci_fill(&c, &pp->k);
        r = vk_create_graphics_pipeline(&c.pi, &opt);
    }
    free(a);
    if (r != VK_SUCCESS) {
        atomic_fetch_add(&gpl_opt_fail, 1);
        static int n;
        if (n++ < 10) LOG("[gpl] optimized pipeline failed: %d (the fast-linked one stays)\n", r);
        return;
    }
    atomic_fetch_add(&gpl_opt_ns, gfxhost__now_ns() - t0);
    atomic_fetch_add(&gpl_opt_n, 1);
    VkPipeline old = __atomic_exchange_n(&pp->pipe, opt, __ATOMIC_ACQ_REL);
    gpl_retire(old);
}

static void gpl_log(void) {
    uint64_t n = atomic_load(&gpl_fast_n), on = atomic_load(&gpl_opt_n);
    uint64_t lib_n = 0;
    for (int i = 0; i < GPL_NPART; i++) lib_n += atomic_load(&gpl_built[i]);
    LOG("[gpl] %llu fast links (avg %.2f ms), %llu found in the cache, %llu built whole; libraries built / reused: "
        "vertex input %llu / %llu, pre-rasterization %llu / %llu, fragment shader %llu / %llu, fragment output %llu / %llu "
        "(avg %.1f ms each); optimized %llu (avg %.1f ms), %llu failed; %llu kept past the destroy list\n",
        (unsigned long long)n, n ? (double)atomic_load(&gpl_fast_ns) / 1e6 / (double)n : 0.0,
        (unsigned long long)atomic_load(&gpl_cached), (unsigned long long)atomic_load(&gpl_fallback),
        (unsigned long long)gpl_built[0], (unsigned long long)gpl_reused[0], (unsigned long long)gpl_built[1],
        (unsigned long long)gpl_reused[1], (unsigned long long)gpl_built[2], (unsigned long long)gpl_reused[2],
        (unsigned long long)gpl_built[3], (unsigned long long)gpl_reused[3],
        lib_n ? (double)atomic_load(&gpl_lib_ns) / 1e6 / (double)lib_n : 0.0, (unsigned long long)on,
        on ? (double)atomic_load(&gpl_opt_ns) / 1e6 / (double)on : 0.0, (unsigned long long)atomic_load(&gpl_opt_fail),
        (unsigned long long)atomic_load(&gpl_leaked));
}

// true: pp is done (state set): from the cache alone, or fast-linked (an optimized build queued behind it).
// false: build it whole as before (a library or the link failed, or a part table is full).
static bool gpl_build(Pipe *pp, PipeCI *c) {
    if (g_vk.gpl_cc) {
        VkGraphicsPipelineCreateInfo pi = c->pi;
        pi.flags |= VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
        VkPipeline p = VK_NULL_HANDLE;
        VkResult r = vk_create_graphics_pipeline(&pi, &p);
        if (r == VK_SUCCESS) {
            pp->pipe = p;
            atomic_fetch_add(&gpl_cached, 1);
            return true;
        }
        if (p) vkDestroyPipeline(g_vk.dev, p, NULL);
        if (r != VK_PIPELINE_COMPILE_REQUIRED) return false;
    }
    GplOpt *a = calloc(1, sizeof *a);
    a->pp = pp;
    if (!gpl_parts_of(c, a->lib)) { free(a); atomic_fetch_add(&gpl_fallback, 1); return false; }
    VkPipelineLibraryCreateInfoKHR li = VKI(PipelineLibraryCreateInfoKHR, .libraryCount = 4, .pLibraries = a->lib);
    VkGraphicsPipelineCreateInfo pi = VKI(GraphicsPipelineCreateInfo, .pNext = &li, .layout = c->pi.layout);
    VkPipeline fast = VK_NULL_HANDLE;
    uint64_t t0 = gfxhost__now_ns();
    VkResult r = vkCreateGraphicsPipelines(g_vk.dev, VK_NULL_HANDLE, 1, &pi, NULL, &fast);
    if (r != VK_SUCCESS) {
        free(a);
        atomic_fetch_add(&gpl_fallback, 1);
        static int n;
        if (n++ < 10) LOG("[gpl] fast link failed: %d (built whole)\n", r);
        return false;
    }
    atomic_fetch_add(&gpl_fast_ns, gfxhost__now_ns() - t0);
    uint64_t n = atomic_fetch_add(&gpl_fast_n, 1) + 1;
    pp->pipe = fast;
    if (g_vk.gpl == 2) free(a);
    else run_job_lane(gpl_optimize, a, pp, LANE_BG);  // (queued before the state: the swap may come any time after)
    if (n == 1 || n == 16 || n % 128 == 0) gpl_log();
    return true;
}
#else
static bool gpl_on(void) { return false; }
static bool gpl_build(Pipe *pp, PipeCI *c) { (void)pp, (void)c; return false; }
#endif

void build_pipeline(void *arg) {
    Pipe *pp = arg;
    PipeKey *k = &pp->k;
    PipeCI c;
    pipe_ci_fill(&c, k);
    if (gpl_on()) {
        uint64_t tg = gfxhost__now_ns();
        int bs = build_begin("pipeline vs/fs (libraries)", k->prog->code[0] ? k->prog->code[0] : k->prog->prep_vh,
                             k->prog->code[1] ? k->prog->code[1] : k->prog->prep_fh);
        bool done = gpl_build(pp, &c);
        build_end(bs);
        if (done) {
            stat_compile_note();
            atomic_store(&pp->state, 1);
            slow_build(tg, "pipeline vs/fs (libraries)", k->prog->code[0], k->prog->code[1]);
            return;
        }
        pipe_ci_fill(&c, k);
    }
    uint64_t t0 = gfxhost__now_ns();
    int bs = build_begin("pipeline vs/fs", k->prog->code[0] ? k->prog->code[0] : k->prog->prep_vh,
                         k->prog->code[1] ? k->prog->code[1] : k->prog->prep_fh);
    SLOW_FEEDBACK(c.pi);
    extern bool g_shader_stats;
    extern __thread char g_stats_label[128];
    if (g_shader_stats) {  // (NXGLUE_DEBUG_LOG=shader_stats: the shaders by code address and the fs hash the GPU profile shows)
        uint64_t fa = k->prog->code[1];
        uint64_t fh = k->prog->fs_rt_hash ? k->prog->fs_rt_hash : fa ? hmix(1469598103934665603ull, (const void *)(uintptr_t)(fa + 0x30), 0x200) : 0;
        snprintf(g_stats_label, sizeof g_stats_label, "vs %llx fs %llx fsh %016llx", (unsigned long long)k->prog->code[0],
                 (unsigned long long)fa, (unsigned long long)fh);
    }
    uint64_t tc = gfxhost__now_ns();
    VkResult r = vk_create_graphics_pipeline(&c.pi, &pp->pipe);
    SLOW_FEEDBACK_HIT(gfxhost__now_ns() - tc);
    build_end(bs);
    if (r != VK_SUCCESS) {
        static int n;
        if (n++ < 10) LOG("[vk] pipeline creation failed: %d\n", r);
    }
    stat_compile_note();
    atomic_store(&pp->state, r == VK_SUCCESS ? 1 : 2);
    slow_build(t0, "pipeline vs/fs", k->prog->code[0], k->prog->code[1]);
}

// Dynamic vertex input (g_vk.vids): the draw's layout, as build_pipeline would bake it in
void set_vertex_input(VkCommandBuffer cb, const VtxLayout *l) {
    VkVertexInputAttributeDescription2EXT va[32];
    VkVertexInputBindingDescription2EXT vb[17];
    uint32_t na = 0, nb = 0;
    for (int i = 0; i < 32; i++)
        if (l->attr_mask & (1u << i))
            va[na++] = VKI(VertexInputAttributeDescription2EXT,
                .location = (uint32_t)i, .binding = l->attr_bind[i], .format = l->attr_fmt[i], .offset = l->attr_off[i]);
    for (uint32_t s = 0; s < 17; s++) {
        if (!(l->used_streams & (1u << s))) continue;
        bool inst = l->divisor[s] != 0;
        vb[nb++] = VKI(VertexInputBindingDescription2EXT,
            .binding = s, .stride = l->stride[s], .inputRate = inst ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX,
            .divisor = inst ? l->divisor[s] : 1);
    }
    rec_CmdSetVertexInputEXT(cb, nb, vb, na, va);
}

