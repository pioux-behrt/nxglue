// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/vulkan/textures.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
#define _GNU_SOURCE  // (dladdr: NXGLUE_DEBUG_LOG=log_unwritten)
// Vulkan textures: NVN formats, images, change-detected uploads from guest memory, views and samplers
// (counterpart of the texture half of metal.m and the view helpers of renderer.m).
#include <float.h>
#include <math.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#ifdef __linux__
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

#include "../rqueue.h"
#include "vk.h"
#include "memtrace.h"
#include "record.h"
#include "storage_side.h"
#include "../texdec.h"
#include "../texdec_pool.h"
#include "../tex_hash.h"
#include "../regions.h"
#include "../be.h"
#include "../output_scale.h"
#include "../game_size.h"
#include "../split_rule.h"
#include "../limit_stats.h"
#include "../stereo_pack.h"   // (GFXHOST_STEREO_BUILD: the UI window note, x86 builds)

// ================================================================== formats
typedef struct { VkFormat vf; uint8_t expand_rgb, alpha_one; } VkFmt;

// DEPTH24_STENCIL8 as itself where the GPU has it for everything the game does with depth (NVIDIA, Intel): half the
// bytes of D32_SFLOAT_S8_UINT (4 instead of 8 per pixel) for every depth test, clear and copy - the game copies its
// full-size depth twice a frame. AMD has no D24S8 attachments: D32S8 there (and on Metal). NXGLUE_DEBUG_FEATURE=d24=0: D32S8.
static VkFormat depth24_stencil8(void) {
    static VkFormat f;
    if (!f) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:d24");
        VkFormatProperties p;
        vkGetPhysicalDeviceFormatProperties(g_vk.phys, VK_FORMAT_D24_UNORM_S8_UINT, &p);
        VkFormatFeatureFlags want = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT |
                                    VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
        bool ok = (p.optimalTilingFeatures & want) == want && !(e && !atoi(e));
        f = ok ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D32_SFLOAT_S8_UINT;
        LOG("[vk] depth24 stencil8: %s\n", ok ? "D24_UNORM_S8_UINT" : "D32_SFLOAT_S8_UINT");
    }
    return f;
}

static VkFmt fmt_of(uint32_t f) {
    switch (f) {
    case 0x01: return (VkFmt){VK_FORMAT_R8_UNORM};
    case 0x02: return (VkFmt){VK_FORMAT_R8_SNORM};
    case 0x03: return (VkFmt){VK_FORMAT_R8_UINT};
    case 0x04: return (VkFmt){VK_FORMAT_R8_SINT};
    case 0x05: return (VkFmt){VK_FORMAT_R16_SFLOAT};
    case 0x06: return (VkFmt){VK_FORMAT_R16_UNORM};
    case 0x07: return (VkFmt){VK_FORMAT_R16_SNORM};
    case 0x08: return (VkFmt){VK_FORMAT_R16_UINT};
    case 0x09: return (VkFmt){VK_FORMAT_R16_SINT};
    case 0x0A: return (VkFmt){VK_FORMAT_R32_SFLOAT};
    case 0x0B: return (VkFmt){VK_FORMAT_R32_UINT};
    case 0x0C: return (VkFmt){VK_FORMAT_R32_SINT};
    case 0x0D: return (VkFmt){VK_FORMAT_R8G8_UNORM};
    case 0x0E: return (VkFmt){VK_FORMAT_R8G8_SNORM};
    case 0x0F: return (VkFmt){VK_FORMAT_R8G8_UINT};
    case 0x10: return (VkFmt){VK_FORMAT_R8G8_SINT};
    case 0x11: return (VkFmt){VK_FORMAT_R16G16_SFLOAT};
    case 0x12: return (VkFmt){VK_FORMAT_R16G16_UNORM};
    case 0x13: return (VkFmt){VK_FORMAT_R16G16_SNORM};
    case 0x14: return (VkFmt){VK_FORMAT_R16G16_UINT};
    case 0x15: return (VkFmt){VK_FORMAT_R16G16_SINT};
    case 0x16: return (VkFmt){VK_FORMAT_R32G32_SFLOAT};
    case 0x17: return (VkFmt){VK_FORMAT_R32G32_UINT};
    case 0x18: return (VkFmt){VK_FORMAT_R32G32_SINT};
    case 0x19: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 1, 1};  // RGB8: expanded on upload
    case 0x25: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    case 0x26: return (VkFmt){VK_FORMAT_R8G8B8A8_SNORM};
    case 0x27: return (VkFmt){VK_FORMAT_R8G8B8A8_UINT};
    case 0x28: return (VkFmt){VK_FORMAT_R8G8B8A8_SINT};
    case 0x29: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT};
    case 0x2A: return (VkFmt){VK_FORMAT_R16G16B16A16_UNORM};
    case 0x2B: return (VkFmt){VK_FORMAT_R16G16B16A16_SNORM};
    case 0x2C: return (VkFmt){VK_FORMAT_R16G16B16A16_UINT};
    case 0x2D: return (VkFmt){VK_FORMAT_R16G16B16A16_SINT};
    case 0x2E: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT};
    case 0x2F: return (VkFmt){VK_FORMAT_R32G32B32A32_UINT};
    case 0x30: return (VkFmt){VK_FORMAT_R32G32B32A32_SINT};
    case 0x31: return (VkFmt){VK_FORMAT_S8_UINT};
    case 0x32: return (VkFmt){VK_FORMAT_D16_UNORM};
    case 0x33: return (VkFmt){VK_FORMAT_D32_SFLOAT};  // DEPTH24 (as on Metal: no 24-bit depth there)
    case 0x34: return (VkFmt){VK_FORMAT_D32_SFLOAT};
    case 0x35: return (VkFmt){depth24_stencil8()};
    case 0x36: return (VkFmt){VK_FORMAT_D32_SFLOAT_S8_UINT};
    case 0x37: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB, 0, 1};
    case 0x38: return (VkFmt){VK_FORMAT_R8G8B8A8_SRGB};
    case 0x39: return (VkFmt){VK_FORMAT_R4G4B4A4_UNORM_PACK16};   // Metal ABGR4Unorm
    case 0x3A: return (VkFmt){VK_FORMAT_R5G6B5_UNORM_PACK16};     // Metal B5G6R5Unorm
    case 0x3B: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};   // Metal A1BGR5Unorm
    case 0x3C: return (VkFmt){VK_FORMAT_B5G6R5_UNORM_PACK16};     // NVN RGB565: red in the low bits (Ryujinx B5G6R5 view swaps R/B); Vulkan names are high to low
    case 0x3D: return (VkFmt){VK_FORMAT_A2B10G10R10_UNORM_PACK32};
    case 0x3E: return (VkFmt){VK_FORMAT_A2B10G10R10_UINT_PACK32};
    case 0x3F: return (VkFmt){VK_FORMAT_B10G11R11_UFLOAT_PACK32};
    case 0x40: return (VkFmt){VK_FORMAT_E5B9G9R9_UFLOAT_PACK32};
    case 0x41: case 0x42: return (VkFmt){VK_FORMAT_BC1_RGBA_UNORM_BLOCK};
    case 0x43: return (VkFmt){VK_FORMAT_BC2_UNORM_BLOCK};
    case 0x44: return (VkFmt){VK_FORMAT_BC3_UNORM_BLOCK};
    case 0x45: case 0x46: return (VkFmt){VK_FORMAT_BC1_RGBA_SRGB_BLOCK};
    case 0x47: return (VkFmt){VK_FORMAT_BC2_SRGB_BLOCK};
    case 0x48: return (VkFmt){VK_FORMAT_BC3_SRGB_BLOCK};
    case 0x49: return (VkFmt){VK_FORMAT_BC4_UNORM_BLOCK};
    case 0x4A: return (VkFmt){VK_FORMAT_BC4_SNORM_BLOCK};
    case 0x4B: return (VkFmt){VK_FORMAT_BC5_UNORM_BLOCK};
    // 0x4C = signed RGTC2; NXGLUE_DEBUG_TEST=bc5_unorm=1 decodes it unsigned (see metal.m / notes/PLAN.md)
    case 0x4C: {
        static int unorm = -1;  // (per texture lookup: a settings lookup each time would be slow)
        if (unorm < 0) unorm = gfxhost__env_on("NXGLUE_DEBUG_TEST:bc5_unorm", 0);
        return (VkFmt){unorm ? VK_FORMAT_BC5_UNORM_BLOCK : VK_FORMAT_BC5_SNORM_BLOCK};
    }
    case 0x4D: return (VkFmt){VK_FORMAT_BC7_UNORM_BLOCK};
    case 0x4E: return (VkFmt){VK_FORMAT_BC7_SRGB_BLOCK};
    case 0x4F: return (VkFmt){VK_FORMAT_BC6H_SFLOAT_BLOCK};
    case 0x50: return (VkFmt){VK_FORMAT_BC6H_UFLOAT_BLOCK};
    case 0x6D: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM, 0, 1};
    case 0x71: return (VkFmt){VK_FORMAT_R16G16B16A16_SFLOAT, 0, 1};
    case 0x76: return (VkFmt){VK_FORMAT_R32G32B32A32_SFLOAT, 0, 1};
    case 0x79: return (VkFmt){VK_FORMAT_ASTC_4x4_UNORM_BLOCK};
    case 0x7A: return (VkFmt){VK_FORMAT_ASTC_5x4_UNORM_BLOCK};
    case 0x7B: return (VkFmt){VK_FORMAT_ASTC_5x5_UNORM_BLOCK};
    case 0x7C: return (VkFmt){VK_FORMAT_ASTC_6x5_UNORM_BLOCK};
    case 0x7D: return (VkFmt){VK_FORMAT_ASTC_6x6_UNORM_BLOCK};
    case 0x7E: return (VkFmt){VK_FORMAT_ASTC_8x5_UNORM_BLOCK};
    case 0x7F: return (VkFmt){VK_FORMAT_ASTC_8x6_UNORM_BLOCK};
    case 0x80: return (VkFmt){VK_FORMAT_ASTC_8x8_UNORM_BLOCK};
    case 0x81: return (VkFmt){VK_FORMAT_ASTC_10x5_UNORM_BLOCK};
    case 0x82: return (VkFmt){VK_FORMAT_ASTC_10x6_UNORM_BLOCK};
    case 0x83: return (VkFmt){VK_FORMAT_ASTC_10x8_UNORM_BLOCK};
    case 0x84: return (VkFmt){VK_FORMAT_ASTC_10x10_UNORM_BLOCK};
    case 0x85: return (VkFmt){VK_FORMAT_ASTC_12x10_UNORM_BLOCK};
    case 0x86: return (VkFmt){VK_FORMAT_ASTC_12x12_UNORM_BLOCK};
    case 0x87: return (VkFmt){VK_FORMAT_ASTC_4x4_SRGB_BLOCK};
    case 0x88: return (VkFmt){VK_FORMAT_ASTC_5x4_SRGB_BLOCK};
    case 0x89: return (VkFmt){VK_FORMAT_ASTC_5x5_SRGB_BLOCK};
    case 0x8A: return (VkFmt){VK_FORMAT_ASTC_6x5_SRGB_BLOCK};
    case 0x8B: return (VkFmt){VK_FORMAT_ASTC_6x6_SRGB_BLOCK};
    case 0x8C: return (VkFmt){VK_FORMAT_ASTC_8x5_SRGB_BLOCK};
    case 0x8D: return (VkFmt){VK_FORMAT_ASTC_8x6_SRGB_BLOCK};
    case 0x8E: return (VkFmt){VK_FORMAT_ASTC_8x8_SRGB_BLOCK};
    case 0x8F: return (VkFmt){VK_FORMAT_ASTC_10x5_SRGB_BLOCK};
    case 0x90: return (VkFmt){VK_FORMAT_ASTC_10x6_SRGB_BLOCK};
    case 0x91: return (VkFmt){VK_FORMAT_ASTC_10x8_SRGB_BLOCK};
    case 0x92: return (VkFmt){VK_FORMAT_ASTC_10x10_SRGB_BLOCK};
    case 0x93: return (VkFmt){VK_FORMAT_ASTC_12x10_SRGB_BLOCK};
    case 0x94: return (VkFmt){VK_FORMAT_ASTC_12x12_SRGB_BLOCK};
    case 0x95: case 0x96: case 0x97: return (VkFmt){VK_FORMAT_R5G5B5A1_UNORM_PACK16};
    case 0x98: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM, 0, 1};
    case 0x99: return (VkFmt){VK_FORMAT_B8G8R8A8_UNORM};
    case 0x9A: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB, 0, 1};
    case 0x9B: return (VkFmt){VK_FORMAT_B8G8R8A8_SRGB};
    default: return (VkFmt){VK_FORMAT_R8G8B8A8_UNORM};
    }
}

bool renderer_format_is_depth(uint32_t f) { return f >= 0x31 && f <= 0x36; }
bool renderer_format_has_stencil(uint32_t f) { return f == 0x31 || f == 0x35 || f == 0x36; }
VkFormat vk_format(uint32_t f) { return fmt_of(f).vf; }
bool vk_format_alpha_one(uint32_t f) { return fmt_of(f).alpha_one; }
bool renderer_format_alpha_one(uint32_t f) { return fmt_of(f).alpha_one; }

static VkImageAspectFlags aspect_of(uint32_t f) {
    if (f == 0x31) return VK_IMAGE_ASPECT_STENCIL_BIT;
    if (f == 0x35 || f == 0x36) return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    if (renderer_format_is_depth(f)) return VK_IMAGE_ASPECT_DEPTH_BIT;
    return VK_IMAGE_ASPECT_COLOR_BIT;
}

static bool format_supports(VkFormat f, VkFormatFeatureFlags want) {
    VkFormatProperties p;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &p);
    return (p.optimalTilingFeatures & want) == want;
}

// ASTC 5x5 decoded on the CPU although the device offers the format (device fact astc_5x5_decode, policy.c: Intel
// Gen9 / 9.5 with Mesa ANV, whose sampler hangs with ASTC 5x5 next to a texture with an aux surface;
// NXGLUE_DEBUG_FEATURE=astc_5x5_decode=0 / =1 overrides). Read once.
static bool astc_5x5_decoded(VkFormat f) {
    if (f != VK_FORMAT_ASTC_5x5_UNORM_BLOCK && f != VK_FORMAT_ASTC_5x5_SRGB_BLOCK) return false;
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:astc_5x5_decode");
        on = e && *e ? atoi(e) != 0 : g_vk.dq.astc_5x5_decode;
        if (on) LOG("[vk] ASTC 5x5 textures decoded on the CPU (%s)\n", e && *e ? "NXGLUE_DEBUG_FEATURE:astc_5x5_decode" : "Intel Gen9 + Mesa ANV device fact: the sampler hangs with ASTC 5x5 next to aux surfaces");
    }
    return on != 0;
}

// Formats a float-typed storage image (the translator's SUST.B images: no format qualifier, vec4 data) can be: not
// the integer ones (a float store into an integer image is undefined).
static bool format_int_class(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R8G8_UINT: case VK_FORMAT_R8G8_SINT:
    case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT: case VK_FORMAT_A2B10G10R10_UINT_PACK32:
    case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT:
    case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT: case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT:
    case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT:
        return true;
    default:
        return false;
    }
}

// STORAGE usage (SUST.B): for textures the game made with NVN_TEXTURE_FLAGS_IMAGE (0x4) and, as a safety net, for
// those a shader stored to without it (storage_wanted: tex_backend makes the image again); single-sample colour
// images whose own format the device can store to (not sRGB, not compressed).
static bool storage_usage_ok(const NvnTexture *t, VkFormat vf, bool depthfmt, uint32_t samples) {
    return ((t->flags & 4) || t->storage_wanted) && !depthfmt && samples == 1 && format_supports(vf, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
}

// (shader preparation) the format and aspects an image of this NVN format gets as a render target
// (create_backend_image: a format the device can't sample becomes RGBA8; compressed formats are never targets)
VkFormat vk_image_format(uint32_t nvn, VkImageAspectFlags *aspect) {
    VkFormat vf = vk_format(nvn);
    if (!format_supports(vf, VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) vf = VK_FORMAT_R8G8B8A8_UNORM;
    if (aspect) *aspect = renderer_format_is_depth(nvn) ? aspect_of(nvn) : VK_IMAGE_ASPECT_COLOR_BIT;
    return vf;
}

// ================================================================== output resolution / per-frame clears
// Same rules as metal.m (see the comments there).
static float g_rs_x = 1, g_rs_y = 1;   // the render scale: what the frame is drawn at
static float g_al_x = 1, g_al_y = 1;   // the allocation scale: the size of scalable textures (Dynamic: the frame uses a part)
void renderer_get_scale(float *sx, float *sy) { *sx = g_rs_x; *sy = g_rs_y; }
void renderer_set_scale(float sx, float sy) { g_rs_x = sx; g_rs_y = sy; }
void renderer_set_alloc_scale(float ax, float ay) { g_al_x = ax; g_al_y = ay; }
// (M1b) a render target's class from the plugins' target rules and its allocation scale, for their on_draw
void renderer_target_info(NvnTexture *t, uint32_t *cls, float *scale) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    *cls = b ? b->tclass : 0;
    *scale = b ? b->sx : 1;
}
// The part of a scalable texture its contents occupy (Dynamic: the render scale over the allocation scale; 1 otherwise).
void renderer_texture_fraction(NvnTexture *t, float *fx, float *fy) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    *fx = *fy = 1;
    if (b && b->scalable && b->ax > 0 && b->ay > 0) { *fx = b->sx / b->ax; *fy = b->sy / b->ay; }
    if (b && b->gw && t->target == 1 && (t->width != b->gw || t->height != b->gh) &&
        !(b->cw >= b->gw && b->ch >= b->gh)) {   // (a smaller view: its part of that, unless last written whole)
        *fx *= (float)t->width / (float)b->gw;
        *fy *= (float)t->height / (float)b->gh;
    }
}
// (NXGLUE_DEBUG_FEATURE=tex_size_alias) the part of its image a texture's guest size covers: 1 x 1 but for a smaller view of a larger
// texture's memory (tex_backend), whose contents are the image's top-left t.w/gw x t.h/gh
void renderer_texture_user_part(NvnTexture *t, float *fx, float *fy) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    *fx = *fy = 1;
    if (b && b->gw && t->target == 1 && (t->width != b->gw || t->height != b->gh))
        *fx = (float)t->width / (float)b->gw, *fy = (float)t->height / (float)b->gh;
}
// (exec_pass.c begin_pass) t is rendered to: its backend's last-written size (renderer_texture_fraction); a change on an
// image shared by views of other sizes rewrites the pool rows of its users
void vk_pool_tex_rows_dirty(NvnTexture *const *ts, uint32_t n);
void vk_tex_note_write(const NvnTexture *t, TexBackend *b) {
    if (!b->gw || b->nusers < 2 || t->target != 1) return;
    uint32_t w = t->width >= b->gw ? b->gw : t->width, h = t->height >= b->gh ? b->gh : t->height;
    if (w == b->cw && h == b->ch) return;
    bool was_full = b->cw >= b->gw && b->ch >= b->gh, full = w >= b->gw && h >= b->gh;
    b->cw = w, b->ch = h;
    if (was_full != full) {
        vk_pool_tex_rows_dirty(b->users, b->nusers);
        static int dl = -1;
        if (dl < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_size_alias"); dl = e ? atoi(e) : 0; }
        if (dl > 0) { dl--; LOG("[sizealias] write %p %ux%u -> image %ux%u %s\n", (void *)t, t->width, t->height, b->gw, b->gh,
                                full ? "whole (smaller views read all of it)" : "part (smaller views read their part)"); }
    }
}
// (exec_pass.c begin_pass) a smaller view's render area: its part of the image at level lv, so a load-op clear or a
// ClearTexture through it leaves the rest of the larger texture alone
void vk_tex_user_extent(const NvnTexture *t, const TexBackend *b, uint32_t lv, uint32_t *ew, uint32_t *eh) {
    if (!b->gw || t->target != 1 || (t->width == b->gw && t->height == b->gh)) return;
    uint32_t w = (uint32_t)lroundf((float)t->width * (float)b->width / (float)b->gw) >> lv;
    uint32_t h = (uint32_t)lroundf((float)t->height * (float)b->height / (float)b->gh) >> lv;
    if (!w) w = 1;
    if (!h) h = 1;
    if (w < *ew) *ew = w;
    if (h < *eh) *eh = h;
}
uint64_t renderer_present_count(void);

// A scalable target's scale group: the shadow maps' (NXGLUE_SHADOW_SCALE), else none (the frame's scale).
static bool tex_shadow_target(const NvnTexture *t);
static bool tex_shadow_promoted(const NvnTexture *t);
#define TEX_GROUP_SHADOW 0xFFFFFFFFu   // (the shadow-map scale group: NXGLUE_SHADOW_SCALE)
#define TEX_GROUP_UI 0xFFFFFFFEu       // (the UI image group: GFXHOST_UI_TARGETS, the window's size)
static bool tex_ui_target(const NvnTexture *t);
static uint32_t tex_group(const NvnTexture *t, uint32_t *cls) {
    *cls = 0;
    if (tex_ui_target(t)) return TEX_GROUP_UI;
    return tex_shadow_target(t) || tex_shadow_promoted(t) ? TEX_GROUP_SHADOW : 0;
}

// UI images at the window's size (scene / UI split S3, research/scene-ui-split-20261129.md; a port profile value, unset by
// default: nothing changes). GFXHOST_UI_TARGETS = WxH[,WxH...]: the game's final chain (the image its UI draws into and the
// one it presents), named by guest size. Colour targets of those sizes (2D or 2D array, one sample; the render-target
// flag is not needed: a presented copy target has none) form a scale group whose scale puts them at the window's size:
// the window's lines over the first listed height (the width ratio when that is smaller: the image fits the window),
// taken once when the first one is made (no window yet: GFXHOST_UI_LINES over it). The game's UI passes then draw at the
// window's size (begin_pass scales their viewports like any scaled target), and the scene reaches them through the pass
// rule action "up" (exec_copy.c pass_skip_up) in one step from the scene's size. Scene targets keep the frame's scale.
// "+depth" in the value (e.g. 1920x1080+depth): depth targets of those sizes join the group too, for a game whose UI
// pass is depth-tested against its own UI-size depth (else that depth stays at the frame's scale and the pass's colour
// and depth sizes differ whenever the UI scale is not the frame's).
// Qualifiers after a size, for a game whose scene targets have its chain's guest size (a fixed game size, or the console
// entry of the ladder): "@<fmt>[/<fmt>...]" (NVN format numbers, e.g. 1600x900@0x3d/0x25): only colour targets of those
// formats join; "-rt": targets made with NVN's render-target flag (8) do not (a chain the game copies into or presents
// has none, its scene targets have it). When the first size carries a qualifier the group stays on at that game size
// too: the qualifier, not the size, tells the chain from the scene, and the scene keeps the frame's scale (one upscale
// from it to the window, the UI at the window's size). Without a qualifier nothing changes (off at that size, below).
// "auto" (NF2 of research/no-fixed-frames-20261202.md): no size list. The split's detection (exec_split.c) runs and,
// once a shape A answer (the UI base holds no scene draws) held its frames, the final chain it found (the presented
// target and the targets copied or composited into it) joins the group by identity: guest memory, format and size
// (renderer_ui_auto_add), the window-fit scale taken over the presented target's guest size. Images made before that
// are made again at the group's scale (textures.c tex_backend, ui_pending: the contents go, as on a window change),
// objects made later over the same memory join from the start. Identity, not size, tells the chain from scene targets
// of the same size and format (a fixed game size; the Wonder engine's chain with the render-target flag), so the group
// stays on at every game size. Shape B (scene and UI share one target) and no answer: nothing joins.
// [ui-group begin]
static struct { uint32_t w, h, fmt[4]; int nfmt; bool no_rt; } g_ui_sizes[8];
static int g_nui_sizes;
static bool g_ui_depth;
static float g_ui_scale;
static bool g_ui_auto;   // GFXHOST_UI_TARGETS=auto: the chain found by the split's detection, by identity
#define UI_AUTO_MAX 16
static struct { uint64_t addr; uint32_t fmt, w, h; } g_ui_auto_t[UI_AUTO_MAX];
static _Atomic int g_nui_auto;
bool renderer_ui_auto_has(uint64_t addr, uint32_t fmt, uint32_t w, uint32_t h);
#if GFXHOST_STEREO_BUILD
static uint32_t g_ui_win_w, g_ui_win_h;   // the window (swapchain) size the scale was taken at (x86 builds: renderer_ui_note_window)
#endif
static void ui_init(void) {
    const char *l = gfxhost__getenv("GFXHOST_UI_TARGETS");
    if (l && !strncmp(l, "auto", 4) && (!l[4] || l[4] == ' ' || l[4] == ',')) {
        g_ui_auto = true;
        LOG("[split] UI images (GFXHOST_UI_TARGETS=auto): the final chain is found by the split's detection\n");
        return;
    }
    for (const char *p = l; p && *p && g_nui_sizes < 8;) {
        char *q;
        unsigned long w = strtoul(p, &q, 10);
        if (*q != 'x' && *q != 'X') break;
        unsigned long h = strtoul(q + 1, &q, 10);
        uint32_t fmt[4];
        int nfmt = 0;
        bool no_rt = false;
        for (;;) {   // (+depth, @fmt[/fmt...], -rt, in any order)
            if (!strncmp(q, "+depth", 6)) q += 6;   // (the flag below)
            else if (!strncmp(q, "-rt", 3)) q += 3, no_rt = true;
            else if (*q == '@' || (*q == '/' && nfmt)) {
                char *r;
                unsigned long f = strtoul(q + 1, &r, 0);
                if (r == q + 1) break;
                if (nfmt < 4) fmt[nfmt++] = (uint32_t)f;
                q = r;
            } else break;
        }
        if (w >= 32 && h >= 16) {
            g_ui_sizes[g_nui_sizes].w = (uint32_t)w, g_ui_sizes[g_nui_sizes].h = (uint32_t)h;
            memcpy(g_ui_sizes[g_nui_sizes].fmt, fmt, sizeof fmt);
            g_ui_sizes[g_nui_sizes].nfmt = nfmt, g_ui_sizes[g_nui_sizes++].no_rt = no_rt;
        }
        p = q;
        while (*p == ',' || *p == ' ') p++;
    }
    g_ui_depth = l && strstr(l, "+depth");
}
static float ui_group_scale(void) {
    if (g_ui_scale > 0) return g_ui_scale;
    float s = 1;
    if (g_nui_sizes) {
        float w0 = (float)g_ui_sizes[0].w, h0 = (float)g_ui_sizes[0].h;
#if GFXHOST_STEREO_BUILD
        g_ui_win_w = g_vk.sc_extent.width, g_ui_win_h = g_vk.sc_extent.height;
#endif
        if (g_vk.sc_extent.width && g_vk.sc_extent.height) s = fminf(g_vk.sc_extent.width / w0, g_vk.sc_extent.height / h0);
        else {
            const char *e = gfxhost__getenv("GFXHOST_UI_LINES");
            if (e && atoi(e) > 0) s = (float)atoi(e) / h0;
        }
        if (s < 0.25f) s = 0.25f;
        if (s > 4) s = 4;
        LOG("[split] UI images (GFXHOST_UI_TARGETS) at %gx: %ux%u -> %ldx%ld (window %ux%u)\n", s, g_ui_sizes[0].w, g_ui_sizes[0].h,
            lroundf(w0 * s), lroundf(h0 * s), g_vk.sc_extent.width, g_vk.sc_extent.height);
    }
    return g_ui_scale = s;
}
// (device.c, the present, with the frame's allocation scale) the window's size now: the UI scale is taken again when it
// changed, so the UI images are made again at the window's size like the frame's scalable targets (tex_backend: ax no
// longer the group's). Taken once only, a window that changed after the first UI image (a Wayland compositor acks a
// fullscreen mode some frames after the window open: G3c rock5 labwc 720p60) kept UI images for the old size and the
// present showed the top-left part of them (each 3D eye cut to its top-left two thirds, the rest black).
// x86 builds only (GFXHOST_STEREO_BUILD): on Arm the window is not moved by the 3D output request and the scale stays taken once.
#if GFXHOST_STEREO_BUILD
void renderer_ui_note_window(uint32_t w, uint32_t h) {
    if (!w || !h || !(g_ui_scale > 0) || !g_nui_sizes || (w == g_ui_win_w && h == g_ui_win_h)) return;
    LOG("[split] UI images (GFXHOST_UI_TARGETS): window %ux%u -> %ux%u: scale taken again\n", g_ui_win_w, g_ui_win_h, w, h);
    g_ui_scale = 0;   // (ui_group_scale takes it again from the swapchain's extent)
}
#endif
// The group is on only while the game size in effect (GFXHOST_GAME_SIZES) is not the first UI size: at that size the
// game's scene targets have the UI images' size too, so a size cannot tell them apart, and the scene and its UI share
// one size anyway (nothing to split). Then nothing joins the group and the "up" rule is not applied (exec_draw.c): the
// game draws its own pass and the frame is upscaled at the present, as without GFXHOST_UI_TARGETS. A qualified first
// size (@fmt, -rt) keeps it on.
static pthread_once_t g_ui_once = PTHREAD_ONCE_INIT;   // (one for every caller: ui_init appends to the size list)
bool renderer_ui_group_on(void) {
    pthread_once(&g_ui_once, ui_init);
    if (g_ui_auto) return atomic_load_explicit(&g_nui_auto, memory_order_acquire) > 0;   // (auto: on once a chain joined)
    if (!g_nui_sizes) return false;
    uint32_t gw = 0, gh = 0;
    bool qual = g_ui_sizes[0].nfmt || g_ui_sizes[0].no_rt;
    bool off = !qual && gfxhost__gs_game_wh(&gw, &gh) && gw == g_ui_sizes[0].w && gh == g_ui_sizes[0].h;
    static _Atomic int logged = -1;
    if (atomic_exchange(&logged, off) != off)
        LOG("[split] UI images (GFXHOST_UI_TARGETS) %s: game size %ux%u\n", off ? "off (the game size is the UI size)" : "on", gw, gh);
    return !off;
}
static bool tex_ui_target(const NvnTexture *t) {
    pthread_once(&g_ui_once, ui_init);
    if (g_ui_auto)   // (auto: by identity, colour only)
        return atomic_load_explicit(&g_nui_auto, memory_order_relaxed) && !renderer_format_is_depth(t->format) &&
               (t->target == 1 || t->target == 4) && t->samples <= 1 && renderer_ui_auto_has(t->addr, t->format, t->width, t->height);
    if (!g_nui_sizes || (!g_ui_depth && renderer_format_is_depth(t->format)) || (t->target != 1 && t->target != 4) || t->samples > 1)
        return false;
    for (int i = 0; i < g_nui_sizes; i++) {
        if (g_ui_sizes[i].w != t->width || g_ui_sizes[i].h != t->height) continue;
        if (g_ui_sizes[i].no_rt && (t->flags & 8)) continue;
        bool fmt_ok = !g_ui_sizes[i].nfmt || renderer_format_is_depth(t->format);   // (+depth: depth by size)
        for (int k = 0; k < g_ui_sizes[i].nfmt; k++) fmt_ok |= g_ui_sizes[i].fmt[k] == t->format;
        if (fmt_ok) return renderer_ui_group_on();
    }
    return false;
}
// (exec_split.c) GFXHOST_UI_TARGETS=auto: the split's detection runs for it
bool renderer_ui_auto(void) {
    pthread_once(&g_ui_once, ui_init);
    return g_ui_auto;
}
// (exec_split.c, auto) a target with this identity (guest memory, format, size) is in the group
bool renderer_ui_auto_has(uint64_t addr, uint32_t fmt, uint32_t w, uint32_t h) {
    int n = atomic_load_explicit(&g_nui_auto, memory_order_acquire);
    for (int i = 0; i < n; i++)
        if (g_ui_auto_t[i].addr == addr && g_ui_auto_t[i].fmt == fmt && g_ui_auto_t[i].w == w && g_ui_auto_t[i].h == h) return true;
    return false;
}
// (exec_split.c, at the present, auto) a member of the final chain found (guest memory, format, size, texture type,
// samples), the presented target's guest size pw x ph: it joins the group (true when it was not in it). The window-fit
// scale is taken over the presented size: a new presented size takes it again (the group's images are then made again:
// tex_backend, ax). Colour 2D / 2D array single-sample targets only; UI_AUTO_MAX at most (further ones stay out, logged).
bool renderer_ui_auto_add(uint64_t addr, uint32_t fmt, uint32_t w, uint32_t h, uint32_t target, uint32_t samples, uint32_t pw,
                          uint32_t ph) {
    pthread_once(&g_ui_once, ui_init);
    if (!g_ui_auto || renderer_format_is_depth(fmt) || (target != 1 && target != 4) || samples > 1 || w < 32 || h < 16 || pw < 32 ||
        ph < 16)
        return false;
    int n = atomic_load_explicit(&g_nui_auto, memory_order_relaxed);
    if (renderer_ui_auto_has(addr, fmt, w, h)) return false;
    if (n >= UI_AUTO_MAX) {
        static int nlog;
        if (nlog++ < 4)
            LOG("[split] UI images (auto): %ux%u fmt %#x at %#llx not joined: %d chain targets already\n", w, h, fmt,
                (unsigned long long)addr, UI_AUTO_MAX);
        return false;
    }
    if (!g_nui_sizes || g_ui_sizes[0].w != pw || g_ui_sizes[0].h != ph) {   // (the scale's reference: the presented size)
        if (g_nui_sizes)
            LOG("[split] UI images (auto): presented size %ux%u -> %ux%u: scale taken again\n", g_ui_sizes[0].w, g_ui_sizes[0].h, pw, ph);
        memset(&g_ui_sizes[0], 0, sizeof g_ui_sizes[0]);
        g_ui_sizes[0].w = pw, g_ui_sizes[0].h = ph, g_nui_sizes = 1;
        g_ui_scale = 0;
    }
    g_ui_auto_t[n].addr = addr, g_ui_auto_t[n].fmt = fmt, g_ui_auto_t[n].w = w, g_ui_auto_t[n].h = h;
    atomic_store_explicit(&g_nui_auto, n + 1, memory_order_release);
    float s = ui_group_scale();
    LOG("[split] UI images (auto): %ux%u fmt %#x at %#llx joined (%d in the group) at %gx -> %ldx%ld\n", w, h, fmt,
        (unsigned long long)addr, n + 1, s, lroundf(w * s), lroundf(h * s));
    return true;
}
// [ui-group end]
// (the frame audit, frame_audit.h: in the UI image group; outside the [ui-group] block, whose test has no TexBackend)
bool vk_tex_ui_group(const TexBackend *b) { return b && b->group == TEX_GROUP_UI; }

// Shadow-map size (the Display page's "Shadow map size" row; restart): NXGLUE_SHADOW_SCALE = 1 (default: the game's
// sizes) | 0.5 | 2 (any of 0.25 .. 4 from the environment). Depth targets the game makes at power-of-two sizes of
// 1024 or more on both axes (2D or 2D array, one sample, NVN's render-target flag) are allocated that many times
// larger or smaller and drawn at that scale: they become scalable targets in a scale group of their own
// (TEX_GROUP_SHADOW), so the passes that render into them scale their viewport and scissor (begin_pass takes the
// pass scale from the depth target when there is no colour one), and the shaders that sample them get the scale with
// the texture like any scaled target. A colour target of the same size drawn in one pass with such a depth target is
// promoted into the group (vk_tex_promote_target). NXGLUE_DEBUG_TEST=shadow_targets = WxH[,WxH...] (a port profile): only
// those guest sizes (any depth target size, power of two or not) instead of the size rule; "none": no target. The
// game's own texel-size constants then refer to the guest size: a PCF kernel keeps its footprint in UV (softness
// as the game drew it, more samples of a finer map behind it); for
// what the tests showed. Scale 1 (unset): no target is in the group, nothing changes.
// [shadow-scale begin] (tests/core/test_quality_knobs.py)
static float g_shadow_scale = -1;
static struct { uint32_t w, h; } g_shadow_sizes[16];
static int g_nshadow_sizes = -1;   // -1: the size rule
static void shadow_init(void) {
    const char *e = gfxhost__getenv("NXGLUE_SHADOW_SCALE");
    float s = e && *e && strcmp(e, "game") ? (float)atof(e) : 1;
    if (s < 0.25f || s > 4) { LOG("[vk] NXGLUE_SHADOW_SCALE=%s: outside 0.25 .. 4 - 1\n", e); s = 1; }
    const char *l = gfxhost__getenv("NXGLUE_DEBUG_TEST:shadow_targets");
    int n = -1;
    if (l && *l) {
        n = 0;
        for (const char *p = l; *p && n < 16;) {
            char *q;
            unsigned long w = strtoul(p, &q, 10);
            if (*q != 'x' && *q != 'X') break;
            unsigned long h = strtoul(q + 1, &q, 10);
            if (w && h) g_shadow_sizes[n].w = (uint32_t)w, g_shadow_sizes[n++].h = (uint32_t)h;
            p = q;
            while (*p == ',' || *p == ' ') p++;
        }
    }
    g_nshadow_sizes = n;
    if (s != 1)
        LOG("[vk] shadow maps: depth targets %s drawn at %gx (NXGLUE_SHADOW_SCALE)\n",
            n < 0 ? "of power-of-two sizes >= 1024" : n ? "of the listed sizes (NXGLUE_DEBUG_TEST=shadow_targets)" : "(none listed)", s);
    g_shadow_scale = s;
}
static bool tex_shadow_target(const NvnTexture *t) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, shadow_init);
    if (g_shadow_scale == 1) return false;
    if (!renderer_format_is_depth(t->format) || (t->target != 1 && t->target != 4) || t->samples > 1 || !(t->flags & 8))
        return false;
    uint32_t w = t->width, h = t->height, lim = g_vk.props.limits.maxImageDimension2D;
    if ((float)w * g_shadow_scale > (float)lim || (float)h * g_shadow_scale > (float)lim) return false;
    if (g_nshadow_sizes >= 0) {
        for (int i = 0; i < g_nshadow_sizes; i++) if (g_shadow_sizes[i].w == w && g_shadow_sizes[i].h == h) return true;
        return false;
    }
    return w >= 1024 && h >= 1024 && !(w & (w - 1)) && !(h & (h - 1));
}
static float shadow_group_scale(void) { return g_shadow_scale > 0 ? g_shadow_scale : 1; }
// [shadow-scale end]

// The game's own dynamic resolution shrinks its screen targets one axis at a time: One game goes 1920x1080 ->
// 1776x1080 -> 1584x1080 -> 1584x896 (and the half-size chain 792x540 ...) under GPU load. Those in-between sizes are
// not 16:9, so they used to stay at their guest size while the 16:9 steps were scaled: at render scale 0.667 the scene
// went 1584x1080 -> 1056x597 host pixels (2.7x fewer) between two neighbouring steps, and the game's controller,
// which expects ~17%, hunted between them - textures and normal maps visibly blocky every other moment (Dragon Q6A
// playtest 11-10). A target is such a step when it is a 16:9 class size (1920x1080 halved 0-4 times) shrunk by no
// more than half on each axis, with a landscape shape (1.3-2.4: square and power-of-two maps stay out - 1024x1024 fits
// the size bounds of 1920x1080). Opt-in, GFXHOST_SCALE_DRS_TARGETS=1 (2026-11-10): a port whose game scales
// its own targets sets it as a port default (its profile: [nvn] scale_drs_targets = 1); the core default 0 keeps the 16:9 rule only,
// so a game with a fixed landscape target in those bounds (1280x800, say) is not scaled behind its back.
static bool tex_drs_size(uint32_t w, uint32_t h) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("GFXHOST_SCALE_DRS_TARGETS");
        on = e && *e ? atoi(e) != 0 : 0;
        LOG("[vk] game dynamic-resolution steps (16:9 sizes shrunk per axis): %s (%s)\n",
            on ? "scaled like 16:9 targets" : "kept at guest size", e && *e ? "GFXHOST_SCALE_DRS_TARGETS" : "default");
    }
    if (!on) return false;
    float a = (float)w / (float)h;
    if (a < 1.3f || a > 2.4f) return false;
    for (uint32_t k = 0; k < 5; k++) {
        uint32_t H = 1080u >> k, W = 1920u >> k;
        if (w <= W && h <= H && 2 * w >= W && 2 * h >= H) return true;
    }
    return false;
}

// Textures the game renders into without NVN's render-target flag (vk_tex_promote_target): their memory and shape, so
// that every texture object made over the same memory later is scaled from the start (the game makes its objects
// again each frame; heirs and twins compare tex_scalable)
// role: promoted by its role (drawn with a scaled target of its size), whatever its shape or flags - scale-role 12-06.
// (Was 64 entries: a game that moves its targets per level filled it, and a full table promoted the same targets again
// every frame, their images made again each time.)
enum { PROMOTED_MAX = 512 };
static struct { uint64_t addr; uint32_t format, w, h; bool shadow, role; } g_promoted[PROMOTED_MAX];
static int g_npromoted;
static bool tex_promoted_as(const NvnTexture *t, bool shadow) {
    for (int i = 0; i < g_npromoted; i++)
        if (g_promoted[i].addr == t->addr && g_promoted[i].format == t->format && g_promoted[i].w == t->width &&
            g_promoted[i].h == t->height && g_promoted[i].shadow == shadow && !g_promoted[i].role) return true;
    return false;
}
static bool tex_promoted(const NvnTexture *t) { return tex_promoted_as(t, false); }
// (scale-role) promoted by role: memory, format and the image's guest size (a smaller view's image: the size it was made at)
static bool tex_role_promoted(const NvnTexture *t) {
    for (int i = 0; i < g_npromoted; i++)
        if (g_promoted[i].role && g_promoted[i].addr == t->addr && g_promoted[i].format == t->format && g_promoted[i].w == t->width &&
            g_promoted[i].h == t->height) return true;
    return false;
}
// (NXGLUE_SHADOW_SCALE) a target drawn in one pass with a shadow-group depth target, remembered like the others
static bool tex_shadow_promoted(const NvnTexture *t) { return g_npromoted && tex_promoted_as(t, true); }
// The shape rules of a scalable texture, all but the render-target flag
static bool tex_scalable_shape(const NvnTexture *t) {
    static int off = -1;  // (per texture lookup: cached)
    if (off < 0) off = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:scale", 1);
    if (off) return false;
    // (2D and 2D array targets: One game draws its scene into a layer of a 16:9 array with a 2D depth buffer; a
    // pass whose colour stayed at full size while its depth was scaled drew into the top-left part only)
    if ((t->target != 1 && t->target != 4) || t->samples > 1 || t->width < 32 || t->height < 16) return false;
    float a = (float)t->width / (float)t->height;
    if (a > 1.74f && a < 1.81f) return true;  // 16:9 (1920x1080 and its fractions, 704x396, 60x33...)
    return tex_drs_size(t->width, t->height);
}
// Frame-shaped: the shape rules of a scalable texture without the owner switch (NXGLUE_DEBUG_FEATURE=-scale) - the frame and its
// fractions, the targets a scene draws into every frame (exec.c draw_bakes: they are not waited for as new targets)
bool renderer_texture_frame_shaped(const NvnTexture *t) {
    if ((t->target != 1 && t->target != 4) || t->samples > 1 || t->width < 32 || t->height < 16) return false;
    float a = (float)t->width / (float)t->height;
    return (a > 1.74f && a < 1.81f) || tex_drs_size(t->width, t->height);
}
// (exec_split.c, NXGLUE_DEBUG_LOG=split_log) why a colour target is not scalable at the frame's scale: split_rule.h SPLIT_WHY_*
int renderer_texture_split_why(const NvnTexture *t) {
    const TexBackend *b = t ? (const TexBackend *)t->backend : NULL;
    if (b && b->scalable) return b->group ? SPLIT_WHY_GROUP : SPLIT_WHY_SCALABLE;
    if (!t) return SPLIT_WHY_TYPE;
    if (tex_scalable_shape(t)) return SPLIT_WHY_FLAG;
    if (!gfxhost__env_on("NXGLUE_DEBUG_FEATURE:scale", 1)) return SPLIT_WHY_OFF;
    if (t->target != 1 && t->target != 4) return SPLIT_WHY_TYPE;
    if (t->samples > 1) return SPLIT_WHY_MSAA;
    if (t->width < 32 || t->height < 16) return SPLIT_WHY_SMALL;
    return SPLIT_WHY_SHAPE;
}
static bool tex_scalable(const NvnTexture *t) {
    if (g_shadow_scale != 1 && (tex_shadow_target(t) || tex_shadow_promoted(t))) return true;  // (NXGLUE_SHADOW_SCALE)
    if (tex_ui_target(t)) return true;   // (GFXHOST_UI_TARGETS)
    // (scale-role: drawn with a scaled target of its size once, any shape: scaled from allocation from then on)
    static int noscale = -1;
    if (noscale < 0) noscale = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:scale", 1);
    if (g_npromoted && !noscale && (t->target == 1 || t->target == 4) && t->samples <= 1 && tex_role_promoted(t)) return true;
    return tex_scalable_shape(t) && ((t->flags & 8) || (g_npromoted && tex_promoted(t)));
}
// (NXGLUE_DEBUG_FEATURE=tex_size_alias) the image of a backend whose guest size gw x gh is larger than t's own (a smaller view made
// first, larger objects over the same memory): scalable and grouped by the image's size, not by the view that made it.
// One game makes a 400x300 view of its scene depth before the 1920x1080 depth: the image was kept at guest size by the
// 4:3 view's shape while the scene's colour targets were scaled, so the scene drew its depth into the top-left part
// and the lights read it whole (a light pool at 2/3 of its place, cut at x = 2/3 of the frame; seen 11-30).
static NvnTexture *tex_as_image(const NvnTexture *t, uint32_t gw, uint32_t gh, NvnTexture *tmp) {
    if (!gw || !gh || (gw == t->width && gh == t->height)) return (NvnTexture *)t;
    *tmp = *t;
    tmp->width = gw, tmp->height = gh;
    return tmp;
}
static bool tex_scalable_as(const NvnTexture *t, uint32_t gw, uint32_t gh) {
    NvnTexture tmp;
    return tex_scalable(tex_as_image(t, gw, gh, &tmp));
}
// The scale a scalable texture is allocated and drawn at: its scale group's (the shadow maps'), else the frame's
static float tex_group_scale(uint32_t g) { return g == TEX_GROUP_SHADOW ? shadow_group_scale() : g == TEX_GROUP_UI ? ui_group_scale() : 0; }
static float tex_alloc_x(const TexBackend *b) { return b->group ? tex_group_scale(b->group) : g_al_x; }
static float tex_alloc_y(const TexBackend *b) { return b->group ? tex_group_scale(b->group) : g_al_y; }

bool renderer_texture_first_write(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    extern uint64_t renderer_exec_frame(void);
    uint64_t total_frames = renderer_exec_frame();  // (the frame being translated)
    if (!b || !b->presented || (b->sx == b->sy) || b->touched_frame == total_frames + 1) return false;
    b->touched_frame = total_frames + 1;
    return true;
}

static const uint32_t g_level_gen = 1;   // (one level: the library does not know the game's scenes)

bool renderer_texture_frame_fresh(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    extern uint64_t renderer_exec_frame(void);
    uint64_t total_frames = renderer_exec_frame();  // (the frame being translated)
    if (!b || !b->scalable || b->group == TEX_GROUP_SHADOW || b->frame_cleared == total_frames + 1) return false;  // (shadow group: kept as the game's)
    // NXGLUE_DEBUG_FEATURE=-frame_clear skips the clear only while the contents cover the whole target: below 1x a frame draws
    // into part of it, and the rest would show what an earlier frame left there (issue #205: the upper part flickered)
    // (Dynamic: the contents cover the whole target only at the factor 1 - its render scale is the allocation's)
    if (g_vk.no_frame_clear && b->sx >= 1.0f && b->sy >= 1.0f && b->sx >= b->ax && b->sy >= b->ay) return false;
    b->frame_cleared = total_frames + 1;
    return true;
}

bool renderer_texture_level_fresh(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    static int keep = -1;
    if (keep < 0) keep = gfxhost__env_on("NXGLUE_DEBUG_TEST:keep_targets", 0);
    if (!b || keep || b->level_gen == g_level_gen) return false;
    if (!b->scalable || b->group == TEX_GROUP_SHADOW) { b->level_gen = g_level_gen; return false; }
    bool fresh = b->level_gen != 0;
    b->level_gen = g_level_gen;
    return fresh;
}

void renderer_texture_mark_presented(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (b) b->presented = true;
}

bool renderer_texture_presented(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    return b && b->presented;
}

void renderer_texture_scale(NvnTexture *t, float *sx, float *sy) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    if (b && b->scalable) { *sx = b->sx; *sy = b->sy; }
    else { *sx = 1; *sy = 1; }
}

// ================================================================== images
void vk_image_init_layout(VkCommandBuffer cb, VkImage img, VkImageAspectFlags aspect) {
    VkImageMemoryBarrier2 b = VKI(ImageMemoryBarrier2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_NONE, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL, .image = img,
                               .subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS},
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED);
    VkDependencyInfo di = VKI(DependencyInfo, .imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &b);
    rec_CmdPipelineBarrier2(cb, &di);
}

// Images destroyed by the guest are kept until the submissions that may use them have completed.
// Also (decoded video as DMA-BUFs, vid_*) a callback fn(arg) to run then (a frame's release, an import's teardown)
// and a binary semaphore to destroy (a frame's sync_file wait).
typedef struct { VkImage img; VmaAllocation mem; VkImageView view; VkBuffer buf; VkDeviceMemory bmem; uint64_t seq;
                 void (*fn)(void *arg); void *arg; VkSemaphore sem; } Dead;
static Dead *dead;
static int ndead, cap_dead;
static void views_forget(TexBackend *b);
static void pending_free(void *px, bool vid);  // (a texture's pending host frame; vid: a VidFrame, released)
static pthread_mutex_t pending_lock;  // (defined below: the pending host frames)
static void vid_upload(TexBackend *b, void *frame);  // (render thread: a pending VidFrame drawn into b, or released)
static void vid_pending_set(NvnTexture *t, void *frame);  // (a VidFrame becomes the texture's pending frame)

void vk_collect_dead(void) {
    VkDone d = vk_done_begin();
    int k = 0, ncb = 0;
    Dead cbs[16];  // (callbacks run after the list is compacted: one may defer again)
    for (int i = 0; i < ndead; i++) {
        if ((dead[i].fn && ncb == 16) || !vk_done(&d, dead[i].seq)) { dead[k++] = dead[i]; continue; }
        if (dead[i].fn) cbs[ncb++] = dead[i];
        else if (dead[i].sem) vkDestroySemaphore(g_vk.dev, dead[i].sem, NULL);
        else if (dead[i].view) vkDestroyImageView(g_vk.dev, dead[i].view, NULL);
        else if (dead[i].buf) { vkDestroyBuffer(g_vk.dev, dead[i].buf, NULL); vkFreeMemory(g_vk.dev, dead[i].bmem, NULL); }
        else vmaDestroyImage(g_vk.vma, dead[i].img, dead[i].mem);
    }
    ndead = k;
    for (int i = 0; i < ncb; i++) cbs[i].fn(cbs[i].arg);
}

// The sRGB / UNORM counterpart of a colour format (VK_FORMAT_UNDEFINED: none). (g_vk.lean_usage format lists)
static VkFormat srgb_twin(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_SRGB;
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_UNORM: return VK_FORMAT_B8G8R8A8_SRGB;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_BC1_RGBA_UNORM_BLOCK: return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
    case VK_FORMAT_BC1_RGBA_SRGB_BLOCK: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
    case VK_FORMAT_BC2_UNORM_BLOCK: return VK_FORMAT_BC2_SRGB_BLOCK;
    case VK_FORMAT_BC2_SRGB_BLOCK: return VK_FORMAT_BC2_UNORM_BLOCK;
    case VK_FORMAT_BC3_UNORM_BLOCK: return VK_FORMAT_BC3_SRGB_BLOCK;
    case VK_FORMAT_BC3_SRGB_BLOCK: return VK_FORMAT_BC3_UNORM_BLOCK;
    case VK_FORMAT_BC7_UNORM_BLOCK: return VK_FORMAT_BC7_SRGB_BLOCK;
    case VK_FORMAT_BC7_SRGB_BLOCK: return VK_FORMAT_BC7_UNORM_BLOCK;
    default:
        if (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)  // (UNORM, SRGB alternate)
            return (f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) & 1 ? f - 1 : f + 1;
        return VK_FORMAT_UNDEFINED;
    }
}

VkFormat vk_view_format(TexBackend *b, VkFormat want) {
    if (!b || !b->nview_fmt || want == b->format) return want;
    for (int i = 0; i < b->nview_fmt; i++) if (b->view_fmt[i] == want) return want;
    if (b->twin_dropped && want == srgb_twin(b->format)) {   // (g_vk.srgb_twin_lazy) tex_backend remakes it with the twin
        b->twin_wanted = true;
        static int nlog_twin;
        if (nlog_twin++ < 16) LOG("[vk] sRGB twin wanted: an image of format %d %ux%u, made again with it at its next use\n", b->format, b->width, b->height);
        return b->format;
    }
    static int nlog;
    if (nlog++ < 10) LOG("[vk] lean usage: view format %d of an image of format %d refused (its own instead)\n", want, b->format);
    return b->format;
}

// NXGLUE_BC_DECODE: BC1-BC7 textures held decoded (RGBA8 / R8 / RG8 / RGBA16F), the guest's blocks decoded on the
// CPU on every upload (texdec.c, bcdec). auto (default): only where the device can't sample the BC format (no
// textureCompressionBC, or the format lacks sampling / transfer-destination support); force: every BC texture (tests
// on BC GPUs); off: never (an unsupported BC format gets an empty RGBA8 image, as before).
static bool bc_feature;
static int bc_decode_mode(void) {
    static int m = -1;
    if (m < 0) {
        const char *e = gfxhost__getenv("NXGLUE_BC_DECODE");
        m = !e || !*e || !strcmp(e, "auto") ? 1 : !strcmp(e, "force") ? 2 : !strcmp(e, "off") ? 0 : -2;
        if (m == -2) { LOG("[vk] NXGLUE_BC_DECODE=%s: not auto, force or off - auto\n", e); m = 1; }
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(g_vk.phys, &f);
        bc_feature = f.textureCompressionBC != VK_FALSE;
        LOG("[vk] BC decode: %s (device textureCompressionBC %d)\n", m == 2 ? "force" : m ? "auto" : "off", bc_feature);
    }
    return m;
}

// NXGLUE_DEBUG_TUNE=tex_direct: BC1 / BC3 textures held decoded (above) get ASTC 4x4 blocks transcoded block by block (texdec.c)
// instead of RGBA8 texels, a quarter of the memory, where the device samples ASTC 4x4 (textureCompressionASTC_LDR and the
// format's sampling / transfer-destination support). auto (default): only on a device without textureCompressionBC
// (the decode is there because BC is missing); force: on every decoded BC1 / BC3 texture (tests: NXGLUE_BC_DECODE=force
// on a GPU with both); off: RGBA8 as before. Read once, with the device's ASTC fact.
static int tex_direct_mode(void) {
    static int m = -1;
    if (m < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:tex_direct");
        int v = !e || !*e || !strcmp(e, "auto") ? 1 : !strcmp(e, "force") ? 2 : !strcmp(e, "off") ? 0 : -2;
        if (v == -2) { LOG("[vk] NXGLUE_DEBUG_TUNE=tex_direct=%s: not auto, force or off - auto\n", e); v = 1; }
        VkPhysicalDeviceFeatures f;
        vkGetPhysicalDeviceFeatures(g_vk.phys, &f);
        VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        bool astc = f.textureCompressionASTC_LDR && format_supports(VK_FORMAT_ASTC_4x4_UNORM_BLOCK, need) &&
                    format_supports(VK_FORMAT_ASTC_4x4_SRGB_BLOCK, need);
        int on = !astc ? 0 : v == 2 ? 2 : v == 1 && !f.textureCompressionBC ? 1 : 0;
        LOG("[vk] BC1 / BC3 -> ASTC 4x4: %s (NXGLUE_DEBUG_TUNE=tex_direct=%s, device ASTC 4x4 %d, textureCompressionBC %d)\n",
            on ? "on" : "off", v == 2 ? "force" : v ? "auto" : "off", astc, f.textureCompressionBC != VK_FALSE);
        m = on;
    }
    return m;
}

// the image format of a decoded block texture
static VkFormat texdec_vk(const TexDec *d) {
    if (d->astc4) return d->srgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    switch (d->kind) {
    case TEXDEC_BC4: return d->sgn ? VK_FORMAT_R8_SNORM : VK_FORMAT_R8_UNORM;
    case TEXDEC_BC5: return d->sgn ? VK_FORMAT_R8G8_SNORM : VK_FORMAT_R8G8_UNORM;
    case TEXDEC_BC6H: return VK_FORMAT_R16G16B16A16_SFLOAT;
    default: return d->srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    }
}

static void td_stats_line(void);
VkDecCounts vk_dec_counts;

// (renderer_stats) the CPU decodes so far: uploads, Mtexel and milliseconds per format, when they changed; then what
// the decoded textures could not serve (vk_dec_counts), when any
void vk_texdec_stats(void) {
    td_stats_line();
    static uint64_t last;
    static VkDecCounts lastc;
    uint64_t up = 0;
    for (int k = 1; k <= TEXDEC_BC7; k++) up += texdec_stats[k].uploads;
    const VkDecCounts *c = &vk_dec_counts;
    if (memcmp(c, &lastc, sizeof lastc)) {
        lastc = *c;
        LOG("[texdec] decoded textures: readbacks from guest blocks %llu, readbacks skipped %llu, copies skipped %llu, "
            "views in own format %llu, fallback images %llu, short buffer rows %llu\n", (unsigned long long)c->readback_guest,
            (unsigned long long)c->readback_skip, (unsigned long long)c->copy_skip, (unsigned long long)c->view_own,
            (unsigned long long)c->img_fallback, (unsigned long long)c->buf_short);
    }
    if (up == last) return;
    last = up;
    char line[512];
    int n = 0;
    for (int k = 1; k <= TEXDEC_BC7 && n < (int)sizeof line - 64; k++) {
        const TexDecStat *s = &texdec_stats[k];
        if (!s->uploads) continue;
        TexDec d = {.kind = (uint8_t)k};
        n += snprintf(line + n, sizeof line - n, " %s %llu up %.2f Mt %.1f ms;", texdec_name(&d), (unsigned long long)s->uploads,
                      s->texels / 1e6, s->ns / 1e6);
    }
    LOG("[texdec] CPU decodes since start:%s\n", line);
    const uint64_t *tp = texdec_astc4_paths;
    if (tp[0] + tp[1] + tp[2] + tp[3] + tp[4])
        LOG("[texdec] ASTC 4x4 blocks from BC1: 4-colour %llu, 3-colour %llu, punch-through %llu; from BC3: alpha constant "
            "%llu, alpha varies %llu\n", (unsigned long long)tp[0], (unsigned long long)tp[1], (unsigned long long)tp[2],
            (unsigned long long)tp[3], (unsigned long long)tp[4]);
}

// (new images, in the upload buffer) a clear made visible to everything after it. Not vk_full_barrier: that one
// follows NXGLUE_DEBUG_FEATURE=split_barrier, these do not.
static void upload_clear_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
    rec_CmdPipelineBarrier2(cb, &di);
}
// (upload buffer) colour image img zeroed, all levels and layers (GENERAL layout), then upload_clear_barrier
static void upload_clear_zero(VkImage img) {
    VkCommandBuffer cb = vk_upload_cmd();
    VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkClearColorValue zero = {{0}};
    rec_CmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
    upload_clear_barrier(cb);
}

static void create_image(NvnTexture *t, TexBackend *b) {
    VkFmt mf = fmt_of(t->format);
    b->ax = b->scalable ? tex_alloc_x(b) : 1;
    b->ay = b->scalable ? tex_alloc_y(b) : 1;
    b->sx = b->scalable ? (b->group ? b->ax : g_rs_x) : 1;
    b->sy = b->scalable ? (b->group ? b->ay : g_rs_y) : 1;
    if (!b->gw) b->gw = t->width ? t->width : 1, b->gh = t->height ? t->height : 1;   // (made again: its first size)
    uint32_t tw = b->gw, th = b->gh;
    if (b->scalable) {
        tw = (uint32_t)lroundf(tw * b->ax); th = (uint32_t)lroundf(th * b->ay);
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
    }
    VkImageType type = VK_IMAGE_TYPE_2D;
    uint32_t layers = 1, depth = 1;
    switch (t->target) {
    case 0: type = VK_IMAGE_TYPE_1D; th = 1; break;
    case 2: type = VK_IMAGE_TYPE_3D; depth = t->depth ? t->depth : 1; break;
    case 3: type = VK_IMAGE_TYPE_1D; layers = t->height ? t->height : 1; th = 1; break;
    case 4: case 6: layers = t->depth ? t->depth : 1; break;
    case 8: layers = 6; break;
    case 9: layers = t->depth ? t->depth : 6; break;
    default: break;
    }
    uint32_t levels = t->levels ? t->levels : 1;
    {   // never more levels than the size allows (scaled targets, odd guest values)
        uint32_t m = 1, sz = tw > th ? tw : th;
        if (depth > sz) sz = depth;
        while (sz > 1) { sz >>= 1; m++; }
        if (levels > m) levels = m;
    }
    uint32_t samples = t->samples > 1 ? t->samples : 1;
    if (samples > 1) levels = 1;
    VkFormat vf = mf.vf;
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    b->dec = (TexDec){0};
    b->td_landed = b->td_cleared = false;  // (NXGLUE_DEBUG_TUNE=texdec_async: a new image holds no decoded data yet)
    b->defined = false;  // (tex_define)
    const FormatInfo *fi = t->layout.fmt;
    TexDec bd;
    bool bc = texdec_bc_for(t->format, vf == VK_FORMAT_BC5_UNORM_BLOCK, &bd) && fi && fi->bw == 4 && fi->bh == 4 && fi->bpb == bd.bpb;
    int bcm = bc ? bc_decode_mode() : 0;
    if (bc && (bcm == 2 || (bcm == 1 && (!bc_feature || !format_supports(vf, need))))) {  // (NXGLUE_BC_DECODE)
        if (texdec_can_astc4(&bd) && tex_direct_mode()) texdec_set_astc4(&bd);  // (NXGLUE_DEBUG_TUNE=tex_direct)
        b->dec = bd;
        vf = texdec_vk(&bd);
        static int nlog;
        if (nlog++ < 8) LOG("[vk] BC texture %ux%u nvn %#x: %s decoded on upload into vk format %d\n", t->width, t->height, t->format,
                            texdec_name(&bd), vf);
    } else if (!format_supports(vf, need) || astc_5x5_decoded(vf)) {
        bool astc = vf >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && vf <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK;
        if (astc && fi && fi->bpb == 16) {  // desktop GPUs: decoded on the CPU into an RGBA8 image of the same colour space
            b->dec = texdec_astc(fi->bw, fi->bh, t->format >= 0x87);
            vf = b->dec.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        } else {
            static int nlog;
            if (nlog++ < 20) LOG("[vk] format %d (nvn %#x) not supported: RGBA8 instead\n", vf, t->format);
            vf = VK_FORMAT_R8G8B8A8_UNORM;
        }
    }
    bool depthfmt = renderer_format_is_depth(t->format);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // Decoded block textures (b->dec) are sampled and copied only, as the native block image they stand for, which
    // has neither usage (a block format can't be a render target or a storage image): no COLOR_ATTACHMENT (so no 3D
    // slice views either) and no STORAGE (an RGBA8 image a driver may keep uncompressed for it)
    if (depthfmt) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    else if (!b->dec.kind && format_supports(vf, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!b->dec.kind && storage_usage_ok(t, vf, depthfmt, samples)) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    VkImageCreateFlags flags = 0;
    if (!depthfmt) flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;  // format views (NVN texture views, raw sRGB views)
    if (type == VK_IMAGE_TYPE_2D && layers >= 6 && tw == th && samples == 1) flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    // 3D colour images: their slices can be render targets (NVN: a texture view's layer of a 3D texture). One game's
    // colour correction (agl::pfx::ColorCorrection::drawMap) draws its 8x8x8 lookup table that way: eight colour targets,
    // one view per slice, one draw. Vulkan renders into a slice through a 2D view of a 2D_ARRAY_COMPATIBLE image.
    if (type == VK_IMAGE_TYPE_3D && (usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) flags |= VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    // g_vk.lean_usage (integrated GPUs): colour images may only be viewed as their own format and its sRGB / UNORM
    // twin, listed in a VkImageFormatListCreateInfo (no twin: not mutable at all). Mesa's AMD / Intel drivers keep
    // DCC / CCS compression for such images; with MUTABLE_FORMAT and no list they turn it off. Views in any other
    // format fall back to the image's own (vk_view_format, logged).
    VkImageFormatListCreateInfo fl = VKI(ImageFormatListCreateInfo);
    b->nview_fmt = 0;
    if (!depthfmt && g_vk.lean_usage) {
        VkFormat twin = srgb_twin(vf);
        // (g_vk.srgb_twin_lazy, Intel Gen9) UNORM RGBA8 / BGRA8: not mutable, so ANV keeps CCS_E; the first sRGB view
        // request marks it (vk_view_format) and tex_backend makes it again with the twin
        b->twin_dropped = false;
        if (g_vk.srgb_twin_lazy && !b->twin_kept && (vf == VK_FORMAT_R8G8B8A8_UNORM || vf == VK_FORMAT_B8G8R8A8_UNORM))
            twin = VK_FORMAT_UNDEFINED, b->twin_dropped = true;
        b->view_fmt[0] = vf;
        b->view_fmt[1] = twin;
        b->nview_fmt = twin != VK_FORMAT_UNDEFINED ? 2 : 1;
        if (b->nview_fmt == 1) flags &= ~VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        else fl.viewFormatCount = 2, fl.pViewFormats = b->view_fmt;
    }
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .pNext = fl.viewFormatCount ? &fl : NULL,
                            .flags = flags, .imageType = type, .format = vf,
                            .extent = {tw, th, depth}, .mipLevels = levels, .arrayLayers = layers,
                            .samples = (VkSampleCountFlagBits)samples, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VkResult r = vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL);
    if (r == VK_SUCCESS) {
        VmaAllocationInfo mi;
        vmaGetAllocationInfo(g_vk.vma, b->mem, &mi);
        gfxhost__memtrace_note(b->dec.kind ? "image tex (decoded)" : "image tex", mi.size, -2);
        if (b->scalable && !b->group) {   // (the render-scale model's inputs: the largest target, the scalable bytes)
            b->sbytes = (int64_t)mi.size;
            double a = (double)b->ax * (double)b->ay;   // (made at its own allocation scale, not the frame's E: scale-log-bytes)
            b->sunit = a > 0 ? (int64_t)llround((double)mi.size / a) : b->sbytes;
            gfxhost__gs_note_target(t->width, t->height, b->sbytes, b->sunit);
        }
        // NXGLUE_DEBUG_LOG=log_tex_new=<n>: the first n host images of 1 MB or more, with the guest texture they stand for
        static long logn = -1;
        static _Atomic long logged;
        if (logn < 0) logn = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tex_new") ? atol(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tex_new")) : 0;
        if (mi.size >= (1u << 20) && logged < logn) {
            logged++;
            LOG("[tex-new] f%llu %llu KB: guest %ux%ux%u lv %u target %u fmt %#x flags %#x samples %u at %llx (pool %llx +%llx) -> vk %ux%ux%u lv %u layers %u vf %d scal %d\n",
                (unsigned long long)vk_frame_counter(), (unsigned long long)(mi.size >> 10), t->width, t->height, t->depth, t->levels, t->target, t->format, t->flags,
                t->samples, (unsigned long long)t->addr, t->pool ? (unsigned long long)t->pool->storage : 0ull,
                (unsigned long long)t->pool_offset, ci.extent.width, ci.extent.height, ci.extent.depth, ci.mipLevels,
                ci.arrayLayers, ci.format, b->scalable);
        }
    }
    if (r != VK_SUCCESS) {
        // (the Vulkan side too: a driver can refuse a format / usage / tiling combination with "out of device memory",
        // issue #45 - a GTX 1060 failing a 1920x1080 image with plenty of memory free)
        LOG("[vk] image creation failed (%d): nvn fmt %#x %ux%ux%u target %u - vk format %d, usage %#x, flags %#x, "
            "%u levels, %u layers, %u samples\n", r, t->format, t->width, t->height, t->depth, t->target, ci.format,
            ci.usage, ci.flags, ci.mipLevels, ci.arrayLayers, (unsigned)ci.samples);
        vk_log_memory("image creation failed");
        // A decoded block texture keeps its decode only when the fallback's texels are what it writes (4 bytes: BC1-3,
        // BC7, ASTC; sRGB kept). BC4 / BC5 / BC6H write 1 / 2 / 8 bytes a texel: the RGBA8 fallback stays empty, as
        // any unsupported format (copying them in would read past each level's staging and store garbage).
        b->dec.astc4 = false;  // (a transcoded BC1 / BC3 texture falls back to its RGBA8 decode)
        bool keep_dec = b->dec.kind && b->dec.out_bpp == 4;
        if (b->dec.kind) {
            vk_dec_counts.img_fallback++;
            LOG("[vk] decoded %s texture %ux%u: RGBA8 fallback image, %s\n", texdec_name(&b->dec), t->width, t->height,
                keep_dec ? "still decoded into it" : "left empty (its decoded texels are not 4 bytes)");
            if (!keep_dec) b->dec = (TexDec){0};
        }
        ci.format = vf = keep_dec && b->dec.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
        ci.pNext = NULL;  // (g_vk.lean_usage: the fallback image is mutable as before, no format list)
        ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
        b->nview_fmt = 0;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                   (keep_dec ? 0 : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        ci.flags &= ~VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
        VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL));
        depthfmt = false;
    }
    b->format = vf;
    b->slice_views = (ci.flags & VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT) != 0;
    b->usage = ci.usage;
    b->width = tw; b->height = th; b->depth = depth; b->layers = layers; b->levels = levels; b->samples = samples;
    b->aspect = depthfmt ? aspect_of(t->format) : VK_IMAGE_ASPECT_COLOR_BIT;
    b->base_type = type == VK_IMAGE_TYPE_1D ? (layers > 1 ? VK_IMAGE_VIEW_TYPE_1D_ARRAY : VK_IMAGE_VIEW_TYPE_1D)
                 : type == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D
                 : t->target == 8 ? VK_IMAGE_VIEW_TYPE_CUBE : t->target == 9 ? VK_IMAGE_VIEW_TYPE_CUBE_ARRAY
                 : layers > 1 || t->target == 4 || t->target == 6 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vk_image_init_layout(vk_upload_cmd(), b->image, b->aspect);
    // New depth / stencil images start zeroed. The game builds its depth pyramid with depth-only copies, so the stencil
    // of those images was never written: whatever the memory held, different per image and per run, then failed or
    // passed the depth-of-field passes' stencil test in patches (flicker that came and went between runs, every other
    // frame, below 1x internal resolution).
    // Scalable colour targets too (as Metal's, metal.m clear_new_target): Dynamic resolution draws into their top-left
    // part only, and the game's blurs sample a few texels past it, where a new image holds whatever its memory held -
    // NaN / infinity in a float target among it, which the bloom chain spreads and keeps (a pure green band down the
    // right edge, issue #205; every window resize reallocates these images). Copies into them write only the contents'
    // part, and with NXGLUE_DEBUG_FEATURE=-frame_clear the per-frame clear is skipped. NXGLUE_DEBUG_TEST=new_target_fill=<r>,<g>,<b>,<a>
    // (test): that colour instead of zeros, and in every other new colour image that can be a target too (those hold
    // whatever their memory held until tex_define zeroes them at their first use: with NXGLUE_DEBUG_FEATURE=new_target_init=0 the
    // fill shows what was never written, the same in every run).
    static int fill = -1;
    static VkClearColorValue fc;
    if (fill < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:new_target_fill");
        float *c = fc.float32;
        fill = e && sscanf(e, "%f,%f,%f,%f", &c[0], &c[1], &c[2], &c[3]) == 4;
    }
    bool clear_color = !depthfmt && (b->scalable || fill) && (ci.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    b->defined = depthfmt || (clear_color && b->scalable);
    if (depthfmt || clear_color) {
        VkCommandBuffer cb = vk_upload_cmd();
        VkImageSubresourceRange rg = {b->aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
        if (depthfmt) {
            VkClearDepthStencilValue zero = {0.0f, 0};
            rec_CmdClearDepthStencilImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &rg);
        } else {
            VkClearColorValue zero = {{0}};
            rec_CmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, fill ? &fc : &zero, 1, &rg);
        }
        upload_clear_barrier(cb);
    }
}

static void defer(Dead d) {
    if (ndead == cap_dead) { cap_dead = cap_dead ? cap_dead * 2 : 256; dead = realloc(dead, cap_dead * sizeof *dead); }
    d.seq = vk_pending_seq();
    dead[ndead++] = d;
    if (d.view) vk_pool_view_dead(d.view);  // (pool lookups: the pool sets that hold it, pool.c)
}

void vk_defer_image(VkImage img, VmaAllocation mem) { defer((Dead){.img = img, .mem = mem}); }
void vk_defer_view(VkImageView v) { defer((Dead){.view = v}); }
void vk_defer_buffer(VkBuffer b, VkDeviceMemory m) { defer((Dead){.buf = b, .bmem = m}); }  // (raw memory, not VMA)

void vk_dl_note_upload(void *img, uint32_t w, uint32_t h, uint32_t lv);  // (exec.c: NXGLUE_DEBUG_TRACE=devlost_trace)

static uint32_t level_w(const TexBackend *b, uint32_t lv) { uint32_t v = b->width >> lv; return v ? v : 1; }
static uint32_t level_h(const TexBackend *b, uint32_t lv) { uint32_t v = b->height >> lv; return v ? v : 1; }

static void td_forget(TexBackend *b);
static void dtwin_drop(TexBackend *b);
static void tb_free(TexBackend *b);
static void side_drop(TexBackend *b);
static void destroy_image(TexBackend *b) {
    dtwin_drop(b);  // (its depth twin, if a shadow sampler read it)
    td_forget(b);  // (NXGLUE_DEBUG_TUNE=texdec_async: decodes still queued for it are dropped)
    views_forget(b);
    if (b->side) side_drop(b);  // (its game-size storage side image: storage_side.h)
    if (b->sbytes) gfxhost__gs_note_target(0, 0, -b->sbytes, -b->sunit), b->sbytes = 0, b->sunit = 0;
    if (b->image || b->mem) defer((Dead){.img = b->image, .mem = b->mem});  // (never the same allocation twice)
    b->image = VK_NULL_HANDLE;
    b->mem = VK_NULL_HANDLE;
}

// (R0) backends come from a free list: none allocated per texture after warm-up. Address sanitizer builds calloc and free
// each one (a reused one would hide a use after free).
#define TB_FREELIST_MAX 2048
static pthread_mutex_t tb_fl_mu = PTHREAD_MUTEX_INITIALIZER;
static TexBackend *tb_fl[TB_FREELIST_MAX];
static int n_tb_fl;
#if defined(__SANITIZE_ADDRESS__)
#define TB_FREELIST_ON 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TB_FREELIST_ON 0
#endif
#endif
#ifndef TB_FREELIST_ON
#define TB_FREELIST_ON 1
#endif
static TexBackend *tb_alloc(void) {
    TexBackend *b = NULL;
    if (TB_FREELIST_ON) {
        pthread_mutex_lock(&tb_fl_mu);
        if (n_tb_fl) b = tb_fl[--n_tb_fl];
        pthread_mutex_unlock(&tb_fl_mu);
    }
    if (b) memset(b, 0, sizeof *b);
    else b = calloc(1, sizeof *b);
    b->view_self = b;   // (its views are listed on it from the start: views_forget needs no scan)
    return b;
}
static void tb_free(TexBackend *b) {
    if (TB_FREELIST_ON) {
        pthread_mutex_lock(&tb_fl_mu);
        bool kept_it = n_tb_fl < TB_FREELIST_MAX;
        if (kept_it) tb_fl[n_tb_fl++] = b;
        pthread_mutex_unlock(&tb_fl_mu);
        if (kept_it) return;
    }
    free(b);
}

// Live game textures: an in-place reboot (vk_textures_reset) destroys them all.
static NvnTexture **g_live;
static int g_nlive, g_cap_live;
static void live_add(NvnTexture *t, TexBackend *b) {
    if (g_nlive == g_cap_live) { g_cap_live = g_cap_live ? g_cap_live * 2 : 1024; g_live = realloc(g_live, g_cap_live * sizeof *g_live); }
    g_live[g_nlive++] = t;
    b->reg = g_nlive;
}
static void live_remove(TexBackend *b) {
    if (!b->reg) return;
    NvnTexture *last = g_live[--g_nlive];
    g_live[b->reg - 1] = last;
    if (last->backend) ((TexBackend *)last->backend)->reg = b->reg;
    b->reg = 0;
}

// GPU-only memory (pools with no CPU storage) holds what was last rendered into it, whatever texture object names it:
// a game that makes a render target again in the same memory (same pool offset, format and size) and samples it
// before drawing into it reads the old contents on the console (one game re-makes its post-processing chain every
// ~410 frames and samples it at once). So a GPU-written texture of such memory that ends parks its image for a few
// frames, and a texture made again exactly there adopts it. Anything else made over that memory drops the parked one
// (its contents would be overwritten). NXGLUE_DEBUG_FEATURE=tex_heir=0: off.
// One game re-makes ~45 such textures every frame (its whole screen-target chain, at the same offsets: some formats
// alias the same memory, a 1600x900 and an 800x450 target at one offset). With room for 32 parked images, 12 a frame
// were evicted and made new, and each alias dropped the other's image: ~6 new host images of 1 MB or more a frame.
// Now TEX_HEIRS 256, and a texture made over a parked image that is not the same one leaves that image parked (it
// still ages out after TEX_HEIR_FRAMES): what a later adopter then sees is the image's last own contents, not the
// alias's bytes - the console would show the alias's bytes reinterpreted, undefined to the game either way.
// NXGLUE_DEBUG_FEATURE=tex_heir_overlap_drop=1: drop it as before.
typedef struct { NvnPool *pool; uint64_t addr, size, frame; uint32_t format, target, w, h, d, levels, samples; TexBackend *b; } TexHeir;
#define TEX_HEIRS 256
#define TEX_HEIR_FRAMES 8
static TexHeir heirs[TEX_HEIRS];
static int n_heirs;
static uint64_t stat_heir_parked, stat_heir_adopted, stat_heir_cap, stat_heir_age, stat_heir_overlap, stat_heir_refused;
static bool reaping;  // (backend_texture_reaped)
static bool gpu_only_mem(const NvnTexture *t) { return t->addr && !gfxhost__in_guest(t->addr); }
static bool heir_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_heir"); on = e ? atoi(e) != 0 : 1; }
    return on;
}
static void heir_free(int i) {
    TexBackend *b = heirs[i].b;
    destroy_image(b);
    pending_free(b->pending_rgba, b->pending_dmabuf);
    tb_free(b);
    heirs[i] = heirs[--n_heirs];
}
static bool heir_park(NvnTexture *t, TexBackend *b) {
    if (!heir_on() || !gpu_only_mem(t) || !b->gpu_owned || !b->image) { stat_heir_refused++; return false; }
    if (n_heirs == TEX_HEIRS) { heir_free(0); stat_heir_cap++; gfxhost__lim_count(GFXHOST_LIM_HEIRS); }  // (stat_heir_cap: per window)
    heirs[n_heirs++] = (TexHeir){.pool = t->pool, .addr = t->addr, .size = tegra_total_size(&t->layout), .frame = vk_frame_counter(),
                                  .format = t->format, .target = t->target, .w = t->width, .h = t->height, .d = t->depth,
                                  .levels = t->levels, .samples = t->samples, .b = b};
    stat_heir_parked++;
    return true;
}
static bool overlap_drop(void) {
    static int on = -1;
    if (on < 0) {   // the setting, else the device-policy row (core default 0; LIBMALI 1: the bloom washout, 11-12)
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_heir_overlap_drop"), *from = "NXGLUE_DEBUG_FEATURE:tex_heir_overlap_drop";
        const char *v = e && *e ? e : vk_device_policy("NXGLUE_DEBUG_FEATURE:tex_heir_overlap_drop", &from);
        on = v ? atoi(v) != 0 : 0;
        LOG("[vk] parked images dropped when another texture is made over them: %s (%s)\n", on ? "on" : "off", from ? from : "default");
    }
    return on;
}
// (before a new backend for t) the parked image t inherits, or NULL; drops stale and overwritten ones
static TexBackend *heir_adopt(NvnTexture *t) {
    if (!n_heirs) return NULL;
    uint64_t now = vk_frame_counter(), size = gpu_only_mem(t) ? tegra_total_size(&t->layout) : 0;
    TexBackend *got = NULL;
    for (int i = n_heirs - 1; i >= 0; i--) {
        TexHeir *h = &heirs[i];
        if (now - h->frame > TEX_HEIR_FRAMES) { heir_free(i); stat_heir_age++; continue; }
        if (!size || h->pool != t->pool || h->addr >= t->addr + size || t->addr >= h->addr + h->size) continue;
        TexBackend *b = h->b;
        bool same = !got && h->addr == t->addr && h->format == t->format && h->target == t->target && h->w == t->width &&
                    h->h == t->height && h->d == t->depth && h->levels == t->levels && h->samples == t->samples &&
                    b->scalable == tex_scalable_as(t, b->gw, b->gh) && (!b->scalable || (b->ax == tex_alloc_x(b) && b->ay == tex_alloc_y(b)));
        if (same) {
            got = b; heirs[i] = heirs[--n_heirs];
            if (stat_heir_adopted++ < 4 || !(stat_heir_adopted & 4095))
                LOG("[vk] texture %ux%u fmt %#x made again in GPU-only memory at %#llx: keeps the old image (%llu so far)\n",
                    t->width, t->height, t->format, (unsigned long long)t->addr, (unsigned long long)stat_heir_adopted);
        }
        else if (overlap_drop()) { heir_free(i); stat_heir_overlap++; }
        else stat_heir_overlap++;
    }
    static uint64_t last_log;
    if (now >= last_log + 600) {
        last_log = now;
        LOG("[vk] heirs at frame %llu: parked %llu adopted %llu, dropped: cap %llu age %llu; overlapped %llu; refused %llu\n",
            (unsigned long long)now, (unsigned long long)stat_heir_parked, (unsigned long long)stat_heir_adopted,
            (unsigned long long)stat_heir_cap, (unsigned long long)stat_heir_age, (unsigned long long)stat_heir_overlap,
            (unsigned long long)stat_heir_refused);
    }
    return got;
}
void vk_tex_heir_stats(uint64_t *parked, uint64_t *adopted) { *parked = stat_heir_parked, *adopted = stat_heir_adopted; }

static uint64_t stat_twins, stat_size_alias;
static bool size_alias_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_size_alias"); on = e ? atoi(e) != 0 : 1; }
    return on;
}
// (tex_backend) the size aliases of t: the largest backend whose image covers t (its guest size at least t's on both
// axes, a free user slot), and the largest size of all of them, drawn or not
typedef struct { const NvnTexture *t; TexBackend *best; uint32_t mw, mh; } SizeCover;
static void size_cover_visit(NvnTexture *o, void *u) {
    SizeCover *c = u;
    TexBackend *ob = o->backend;
    if (o->width > c->mw) c->mw = o->width;
    if (o->height > c->mh) c->mh = o->height;
    if (!ob || ob->gw < c->t->width || ob->gh < c->t->height || ob->nusers >= (uint8_t)(sizeof ob->users / sizeof ob->users[0]))
        return;
    if (!c->best || (uint64_t)ob->gw * ob->gh > (uint64_t)c->best->gw * c->best->gh) c->best = ob;
}
static bool twins_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:tex_twins"); on = e ? atoi(e) != 0 : 1; }
    return on;
}
// (backend_texture_destroyed) t stops using a backend other live objects share: false when t was its last user
static bool twin_leave(NvnTexture *t, TexBackend *b) {
    if (b->nusers <= 1) return false;
    int k = 0;
    while (k < b->nusers && b->users[k] != t) k++;
    if (k == b->nusers) return false;   // (not a user: should not happen; the old path)
    bool owner = k == 0;
    for (; k + 1 < b->nusers; k++) b->users[k] = b->users[k + 1];
    b->nusers--;
    if (owner && b->reg) g_live[b->reg - 1] = b->users[0];   // (the live list now holds the next user)
    return true;
}
static TexBackend *tex_backend(NvnTexture *t) {
    TexBackend *b = t->backend;
    if (b) {
        if (__builtin_expect(b->ui_pending, 0) && tex_ui_target(t)) {   // (GFXHOST_UI_TARGETS=auto: a chain member found, vk_tex_ui_mark)
            b->ui_pending = false;
            static int nlog;
            if (nlog++ < 16)
                LOG("[split] UI images (auto): %ux%u fmt %#x at %#llx (flags %#x, %s) made again at the UI scale\n", t->width,
                    t->height, t->format, (unsigned long long)t->addr, t->flags,
                    b->scalable ? (b->group ? "another scale group" : "the frame's scale") : "not scalable");
            destroy_image(b);
            b->scalable = true;
            b->group = tex_group(t, &b->tclass);
            create_image(t, b);   // (as on a window change: the contents go, the game draws them again)
        }
        if (b->scalable && (b->ax != tex_alloc_x(b) || b->ay != tex_alloc_y(b))) {  // output resolution changed: reallocate
            destroy_image(b);
            create_image(t, b);
        }
        // the storage safety net: a shader stores to a texture made without NVN_TEXTURE_FLAGS_IMAGE - its image is
        // made again with STORAGE usage (once; the CPU contents are uploaded again, GPU-written ones are lost)
        // the sRGB twin (g_vk.srgb_twin_lazy): a view asked for the twin of an image made without it - made again with it
        // (once; uploaded contents come back, GPU-written ones are lost: one frame)
        if (b->twin_wanted && !b->twin_kept) {
            b->twin_kept = true;
            static int nlog;
            if (nlog++ < 16) LOG("[vk] sRGB twin: fmt %#x %ux%u made again with its sRGB view format%s\n", t->format, t->width, t->height,
                                 b->gpu_owned ? " (GPU-written contents lost)" : "");
            destroy_image(b);
            create_image(t, b);
            b->uploaded = false;
            b->gpu_owned = false;
            b->data_hash = b->sample_hash = 0;
        }
        if (t->storage_wanted && !b->storage_checked) {
            b->storage_checked = true;
            if (!(b->usage & VK_IMAGE_USAGE_STORAGE_BIT) && storage_usage_ok(t, b->format, b->aspect != VK_IMAGE_ASPECT_COLOR_BIT, b->samples)) {
                static int nlog;
                if (nlog++ < 16)
                    LOG("[vk] storage image without NVN_TEXTURE_FLAGS_IMAGE: fmt %#x %ux%u flags %#x, made again with "
                        "storage usage%s%s\n", t->format, t->width, t->height, t->flags, b->gpu_owned ? " (GPU-written contents lost)" : "",
                        nlog == 16 ? " (further ones not logged)" : "");
                destroy_image(b);
                create_image(t, b);
                b->uploaded = false;
                b->gpu_owned = false;
                b->data_hash = b->sample_hash = 0;
            }
        }
        return b;
    }
    vk_collect_dead();
    // (an ended texture a late list uses - objects.c nvn_texture_destroy - gets an image of its own, as before)
    if (!t->ended && (b = heir_adopt(t))) {   // (the parked image of the same texture in the same GPU-only memory: its contents)
        t->backend = b;
        b->users[0] = t, b->nusers = 1;
        live_add(t, b);
        return b;
    }
    if (!t->ended && twins_on()) {   // (a live texture over the same memory and shape: its image - objects.c nvn_tex_live_twin)
        extern NvnTexture *nvn_tex_live_twin(const NvnTexture *t);
        NvnTexture *o = nvn_tex_live_twin(t);
        TexBackend *ob = o ? (TexBackend *)o->backend : NULL;
        if (ob && ob->nusers < (uint8_t)(sizeof ob->users / sizeof ob->users[0]) &&
            ob->scalable == tex_scalable_as(t, ob->gw, ob->gh)) {
            ob->users[ob->nusers++] = t;
            t->backend = ob;
            if (stat_twins++ < 4 || !(stat_twins & 4095))
                LOG("[vk] texture %ux%u fmt %#x at %#llx: another live object over the same memory, one image (%llu so far)\n",
                    t->width, t->height, t->format, (unsigned long long)t->addr, (unsigned long long)stat_twins);
            return ob;
        }
    }
    uint32_t gw = 0, gh = 0;   // (NXGLUE_DEBUG_FEATURE=tex_size_alias) the image's guest size when larger objects over this memory have none yet
    if (!t->ended && twins_on() && size_alias_on()) {   // (a smaller view of a live texture's memory: its image - objects.c nvn_tex_size_aliases)
        extern void nvn_tex_size_aliases(const NvnTexture *t, void (*fn)(NvnTexture *o, void *u), void *u);
        SizeCover sc = {.t = t};
        nvn_tex_size_aliases(t, size_cover_visit, &sc);
        TexBackend *ob = sc.best;
        if (ob) {
            ob->users[ob->nusers++] = t;
            t->backend = ob;
            if (stat_size_alias++ < 8 || !(stat_size_alias & 1023))
                LOG("[vk] texture %ux%u fmt %#x at %#llx: a smaller view of the %ux%u texture there, its image's top-left "
                    "part (%llu so far)\n", t->width, t->height, t->format, (unsigned long long)t->addr, ob->gw, ob->gh,
                    (unsigned long long)stat_size_alias);
            return ob;
        }
        if (sc.mw > t->width || sc.mh > t->height) {   // (larger objects there, none drawn yet: the image fits them all)
            gw = sc.mw > t->width ? sc.mw : t->width, gh = sc.mh > t->height ? sc.mh : t->height;
            if (stat_size_alias++ < 8 || !(stat_size_alias & 1023))
                LOG("[vk] texture %ux%u fmt %#x at %#llx: larger objects over the same memory, one %ux%u image, its "
                    "contents the top-left part (%llu so far)\n", t->width, t->height, t->format, (unsigned long long)t->addr,
                    gw, gh, (unsigned long long)stat_size_alias);
        }
    }
    { extern void nvn_tex_log_overlaps(const NvnTexture *t); if (!t->ended) nvn_tex_log_overlaps(t); }
    b = tb_alloc();
    b->gw = gw, b->gh = gh;   // (0: t's own size - create_image)
    {   // (a smaller view made first: scalable and grouped by the image's size, tex_scalable_as)
        NvnTexture tmp;
        const NvnTexture *ti = tex_as_image(t, gw, gh, &tmp);
        b->scalable = tex_scalable(ti);
        if (b->scalable) b->group = tex_group(ti, &b->tclass);
    }
    create_image(t, b);
    if (b->group == TEX_GROUP_UI) {
        static uint64_t n;
        if (n++ < 16)
            LOG("[split] UI image %ux%u fmt %#x flags %#x at %#llx -> %ux%u\n", t->width, t->height, t->format, t->flags,
                (unsigned long long)t->addr, b->width, b->height);
    }
    if (b->group == TEX_GROUP_SHADOW) {
        static uint64_t n;
        if (n++ < 8 || !(n & (n - 1)))
            LOG("[vk] shadow map %ux%u fmt %#x at %#llx -> %ux%u (NXGLUE_SHADOW_SCALE; %llu so far)\n", t->width, t->height,
                t->format, (unsigned long long)t->addr, b->width, b->height, (unsigned long long)n);
    }
    t->backend = b;
    b->users[0] = t, b->nusers = 1;
    live_add(t, b);
    return b;
}

// (begin_pass) A colour or depth target that is not scalable, drawn in one pass with a scalable target of the same
// size. NVN needs no render-target flag to render into a texture (it only enables compression), and one game makes one
// of its four G-buffer targets without it (one game's town level, 1600x900, the fog layer's third output): it stayed at the
// guest size while the pass took its viewport from colour target 0, scaled. Below render scale 1 the pass drew into
// its top-left part only, and the passes that read it sampled all of it - at 0.667 the right and bottom thirds held
// whatever was there. Tilers store only the render area, so there it showed as blocky white tiles and a hard edge at
// 2/3 of the width (Turnip) or a white blob (Arm's driver); an immediate GPU (RADV) kept older contents and hid it.
// The texture is made scalable for good (an image it has is made again at the allocation scale: the contents go, as
// on a resolution change; one it has not made yet is made scaled) and remembered by memory and shape, so the objects
// the game makes over it later are scaled from the start. NXGLUE_DEBUG_FEATURE=-target_promote: off (the old behaviour). True
// when t was promoted.
// (exec_split.c, at the present, GFXHOST_UI_TARGETS=auto) a chain member's image that is not in the UI group yet is made
// again at the group's scale where it is next used (tex_backend), not here: the present still reads this frame's one.
bool vk_tex_ui_mark(TexBackend *b) {
    if (!b || (b->scalable && b->group == TEX_GROUP_UI)) return false;
    return b->ui_pending = true;
}
bool vk_tex_promote_target(NvnTexture *t, const NvnTexture *like) {
    static int off = -1;
    if (off < 0) off = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:target_promote", 1);
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    const TexBackend *lb = like ? (const TexBackend *)like->backend : NULL;
    // (NXGLUE_SHADOW_SCALE) a target of the same size drawn with a shadow-group target joins the group, with or
    // without the render-target flag (a colour or moment map the shadow pass writes beside its depth)
    bool shadow = !off && t && lb && lb->scalable && lb->group == TEX_GROUP_SHADOW && (!b || !b->scalable) &&
                  t->width == like->width && t->height == like->height && (t->target == 1 || t->target == 4) && t->samples <= 1;
    // (scale-role 12-06) by role: a target drawn with a scaled target of its own guest size is scaled whatever its shape
    // or flags (one game's 400x300 portrait colour target drawn with a 400x300 view of its scaled scene depth stayed at
    // guest size: the pass drew into the depth's top-left 400x300 texels, a quarter of the guest area the view stands
    // for; another's 64x36 luma target is a view of a 256x256 image). The old rule (16:9, no render-target flag) is the
    // shape case of it. GFXHOST_SCALE_ROLE=0: the shape rule only (the old behaviour).
    static int role_on = -1;
    if (role_on < 0) role_on = gfxhost__env_on("GFXHOST_SCALE_ROLE", 1);
    bool shape = !shadow && !off && t && !(b && b->scalable) && !(t->flags & 8) && lb && lb->scalable && !lb->group &&
                 t->width == like->width && t->height == like->height && tex_scalable_shape(t);
    bool role = !shadow && !shape && role_on && !off && t && !(b && b->scalable) && lb && lb->scalable && !lb->group &&
                t->width == like->width && t->height == like->height && (t->target == 1 || t->target == 4) && t->samples <= 1 &&
                (b || !tex_scalable(t));   // (no image yet and scalable anyway: its view makes it scaled, nothing to remember)
    if (!shadow && !shape && !role) return false;
    // (role: remembered by the image's guest size - a smaller view's image is made at the size of the larger object)
    uint32_t kw = role && b && b->gw ? b->gw : t->width, kh = role && b && b->gh ? b->gh : t->height;
    bool known;
    if (role) { NvnTexture tmp = *t; tmp.width = kw, tmp.height = kh; known = tex_role_promoted(&tmp); }
    else known = tex_promoted_as(t, shadow);
    if (known && !b) return false;  // (remembered: vk_tex makes its image scaled)
    if (!known && g_npromoted < PROMOTED_MAX)
        g_promoted[g_npromoted++].addr = t->addr, g_promoted[g_npromoted - 1].format = t->format,
        g_promoted[g_npromoted - 1].w = kw, g_promoted[g_npromoted - 1].h = kh,
        g_promoted[g_npromoted - 1].shadow = shadow, g_promoted[g_npromoted - 1].role = role;
    static uint64_t n, nlate;
    if (b) nlate++;
    if (n++ < 32 || (b && nlate < 64))
        LOG("[vk] render target %ux%u fmt %#x at %#llx (flags %#x%s) drawn with scaled targets: scaled "
            "from now on (%d remembered; %s)\n", t->width, t->height, t->format, (unsigned long long)t->addr, t->flags,
            shadow ? ", with a shadow-map target" : role ? ", by role" : ", no render-target flag", g_npromoted,
            b ? "late: its image made again, contents dropped" : "no image yet: made scaled");
    if (!b) return true;  // (no image yet: vk_tex makes it scaled - tex_scalable)
    destroy_image(b);
    b->scalable = true;
    b->group = tex_group(t, &b->tclass);
    create_image(t, b);
    return true;
}

void backend_texture_destroyed(NvnTexture *t) {
    TexBackend *b = t->backend;
    extern void vk_ctd_texture_destroyed(NvnTexture *t);  // (exec.c: a texture clear held for the next pass is dropped)
    vk_ctd_texture_destroyed(t);
    if (b && twin_leave(t, b)) {   // (other live objects still use its image)
        extern void vk_alias_texture_destroyed(NvnTexture *t);
        vk_alias_texture_destroyed(t);
        t->backend = NULL;
        return;
    }
    if (b) {
        extern void vk_alias_texture_destroyed(NvnTexture *t);  // (exec.c copy aliases: a source's contents handed over)
        vk_alias_texture_destroyed(t);
        live_remove(b);
        if (b->pending_dmabuf) {  // (a decoded video frame not drawn: released now, also when the image is parked)
            pthread_mutex_lock(&pending_lock);
            void *f = b->pending_rgba;
            b->pending_rgba = NULL, b->pending_dmabuf = false;
            pthread_mutex_unlock(&pending_lock);
            pending_free(f, true);
        }
        if (reaping || !heir_park(t, b)) {
            destroy_image(b);
            pending_free(b->pending_rgba, b->pending_dmabuf);  // (a decoded video frame not drawn: released)
            tb_free(b);
        }
    }
    t->backend = NULL;
}

// (objects.c grave_reap) an ended texture's object is freed: what a list submitted after its end left with it goes
// too, as at its end (backend_texture_destroyed), except that its image is destroyed at once, not parked for a texture
// made again there (what those late lists drew stays where it went before)
void backend_texture_reaped(NvnTexture *t) {
    if (!t->backend) {   // (no late image: only a clear a late list may have deferred for it)
        extern void vk_ctd_texture_destroyed(NvnTexture *t);
        vk_ctd_texture_destroyed(t);
        return;
    }
    reaping = true;
    backend_texture_destroyed(t);
    reaping = false;
}

// Reboot (device.c backend_reset; GPU idle): every game texture and its views go.
void vk_textures_reset(void) {
    int n = g_nlive;
    extern void vk_alias_reset(void);
    vk_alias_reset();
    while (g_nlive > 0) backend_texture_destroyed(g_live[g_nlive - 1]);
    while (n_heirs) heir_free(n_heirs - 1);
    vk_collect_dead();
    LOG("[vk] reboot: %d textures released\n", n);
}

// ================================================================== uploads (same change detection as metal.m)
static uint64_t full_hash_budget, full_hash_budget_frame;

// Four independent lanes (one serial multiply chain ran at ~1.5 bytes/cycle; dynamic textures are hashed every
// frame). Values are only compared within a run.
static uint64_t hash_full(const uint8_t *p, uint64_t n) {
    uint64_t h0 = 0x9E3779B97F4A7C15ull ^ n, h1 = 0xC2B2AE3D27D4EB4Full, h2 = 0x165667B19E3779F9ull, h3 = 0x27D4EB2F165667C5ull;
    uint64_t i = 0;
    for (; i + 32 <= n; i += 32) {
        uint64_t v[4];
        memcpy(v, p + i, 32);
        h0 = (h0 ^ v[0]) * 0x100000001B3ull; h0 ^= h0 >> 29;
        h1 = (h1 ^ v[1]) * 0x100000001B3ull; h1 ^= h1 >> 29;
        h2 = (h2 ^ v[2]) * 0x100000001B3ull; h2 ^= h2 >> 29;
        h3 = (h3 ^ v[3]) * 0x100000001B3ull; h3 ^= h3 >> 29;
    }
    uint64_t h = h0 ^ (h1 * 0x9E3779B97F4A7C15ull) ^ (h2 * 0xC2B2AE3D27D4EB4Full) ^ (h3 * 0x165667B19E3779F9ull);
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h ^ (h >> 31);
}

static uint64_t fnv_sample(const uint8_t *p, uint64_t n) {
    uint64_t h = 1469598103934665603ull;
    uint64_t step = n > 4096 ? n / 4096 : 1;
    for (uint64_t i = 0; i < n; i += step) { h ^= p[i]; h *= 1099511628211ull; }
    return h ^ n;
}

static pthread_mutex_t pending_lock = PTHREAD_MUTEX_INITIALIZER;

static void upload_pending(TexBackend *b) {
    pthread_mutex_lock(&pending_lock);
    void *px = b->pending_rgba;
    uint32_t w = b->pending_w, h = b->pending_h, stride = b->pending_stride, uv_off = b->pending_uv_off;
    bool nv12 = b->pending_nv12, vid = b->pending_dmabuf;
    uint32_t colour = b->pending_colour;
    b->pending_rgba = NULL;
    b->pending_dmabuf = false;
    pthread_mutex_unlock(&pending_lock);
    if (!px) return;
    if (vid) { vid_upload(b, px); return; }  // (decoded video as DMA-BUFs: imported, the NV12 pass)
    if (nv12) { vk_convert_nv12(b, px, w, h, stride, uv_off, colour); free(px); return; }
    if (vk_upload_rgba_scaled(b, px, w, h, stride)) { free(px); return; }  // (a scalable texture at a scale other than 1)
    if (w > b->width) w = b->width;
    if (h > b->height) h = b->height;
    VkSpan s = vk_transient_copy(px, (uint64_t)stride * h, 16);
    free(px);
    VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = stride / 4,
                            .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w, h, 1}};
    VkCommandBuffer cb = vk_upload_cmd();
    vk_dl_note_upload((void *)b->image, rg.imageExtent.width, rg.imageExtent.height, rg.imageSubresource.mipLevel);
                rec_CmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
}

uint64_t prof_tex_checks, prof_tex_samples, prof_tex_full, prof_tex_full_bytes, prof_tex_dyn, prof_tex_watch_skips;
// Why a texture check was not skipped by the page write tracking (NXGLUE_DEBUG_LOG=prof=1: the "tex why" part of the [vk] line,
// per window): the answer of vk_pages_changed (exec_mirror.c vk_pages_why) per check. unwritten: skipped, or hashed
// anyway as never uploaded / the periodic full hash; unknown: no tracking or outside the heap, a dma-buf pool, the
// port's query failed, a page the GPU writes; written: a page wholly inside the texture, only a partial first / last
// page (memory beside it), a page no query looked at before. nobudget: written, sampled (the frame's full-hash budget
// was spent). watch off: NXGLUE_DEBUG_FEATURE=tex_watch=0 or NXGLUE_DEBUG_LOG=tex_fullhash.
enum { TW_SKIP, TW_NEW, TW_PERIODIC, TW_U_NOTRACK, TW_U_DMAP, TW_U_QUERY, TW_U_GPU, TW_W_PAGE, TW_W_EDGE, TW_W_FIRST,
       TW_NOBUDGET, TW_OFF, TW_N };
static uint64_t prof_tex_why[TW_N];
// (diag, NXGLUE_DEBUG_LOG=prof=1: the "tex unk1" line) the checks answered unknown for reason 1 (outside the guest heap / no
// tracking), by where the texture sits against the guest heap and by the memory pool it was made in: the top pools
// of the window by checks, with the pool's flags and region backing (wt-untracked: which memory needs write tracking)
enum { TU_NOTRACK, TU_BELOW, TU_ABOVE, TU_STRADDLE, TU_NOPOOL, TU_OTHERPOOL, TU_N };
static uint64_t prof_tex_unk[TU_N];
#define TU_POOLS 24
static struct { uint64_t storage, size, n, tex_lo, tex_hi; uint32_t flags; bool virt; } tu_pool[TU_POOLS];
static void tex_unk_note(const NvnTexture *t, uint64_t total) {
    uint64_t a = t->addr, hb = HEAP_BASE, he = HEAP_BASE + HEAP_MAX;
    prof_tex_unk[a >= hb && a + total <= he ? TU_NOTRACK : a + total <= hb ? TU_BELOW : a >= he ? TU_ABOVE : TU_STRADDLE]++;
    if (!t->pool) { prof_tex_unk[TU_NOPOOL]++; return; }
    int i, f = -1;
    for (i = 0; i < TU_POOLS; i++) {
        if (tu_pool[i].n && tu_pool[i].storage == t->pool->storage) break;
        if (!tu_pool[i].n && f < 0) f = i;
    }
    if (i == TU_POOLS) {
        if (f < 0) { prof_tex_unk[TU_OTHERPOOL]++; return; }
        i = f;
        tu_pool[i].storage = t->pool->storage, tu_pool[i].size = t->pool->size, tu_pool[i].flags = t->pool->flags;
        tu_pool[i].virt = t->pool->virt, tu_pool[i].tex_lo = a, tu_pool[i].tex_hi = a + total;
    }
    tu_pool[i].n++;
    if (a < tu_pool[i].tex_lo) tu_pool[i].tex_lo = a;
    if (a + total > tu_pool[i].tex_hi) tu_pool[i].tex_hi = a + total;
}
static void tex_unk_log(void) {
    if (!(prof_tex_unk[TU_NOTRACK] | prof_tex_unk[TU_BELOW] | prof_tex_unk[TU_ABOVE] | prof_tex_unk[TU_STRADDLE])) return;
    LOG("[vk] tex unk1: heap %llx+%llx | in-heap-notrack %llu below %llu above %llu straddle %llu nopool %llu otherpool %llu\n",
        (unsigned long long)HEAP_BASE, (unsigned long long)HEAP_MAX, (unsigned long long)prof_tex_unk[TU_NOTRACK],
        (unsigned long long)prof_tex_unk[TU_BELOW], (unsigned long long)prof_tex_unk[TU_ABOVE],
        (unsigned long long)prof_tex_unk[TU_STRADDLE], (unsigned long long)prof_tex_unk[TU_NOPOOL],
        (unsigned long long)prof_tex_unk[TU_OTHERPOOL]);
    for (int i = 0; i < TU_POOLS; i++) {
        if (!tu_pool[i].n) continue;
        LOG("[vk] tex unk1 pool %llx+%llx flags %x (%s%s): %llu checks, textures %llx..%llx\n",
            (unsigned long long)tu_pool[i].storage, (unsigned long long)tu_pool[i].size, tu_pool[i].flags,
            gfxhost__region_backing_name(gfxhost__region_backing(tu_pool[i].flags)), tu_pool[i].virt ? ", virtual" : "",
            (unsigned long long)tu_pool[i].n, (unsigned long long)tu_pool[i].tex_lo, (unsigned long long)tu_pool[i].tex_hi);
    }
    memset(prof_tex_unk, 0, sizeof prof_tex_unk);
    memset(tu_pool, 0, sizeof tu_pool);
}
void vk_tex_why_log(void) {  // (exec.c renderer stats, each window) one line of the counts, then cleared
    static const char *const nm[TW_N] = {"skip", "new", "periodic", "unk-notrack", "unk-dmabuf", "unk-query", "unk-gpu",
                                          "wr-page", "wr-edge", "wr-first", "nobudget", "off"};
    char s[512];
    size_t k = 0;
    s[0] = 0;
    for (int i = 0; i < TW_N; i++) {
        snprintf(s + k, sizeof s - k, " %s %llu", nm[i], (unsigned long long)prof_tex_why[i]);
        k = strlen(s);
        prof_tex_why[i] = 0;
    }
    LOG("[vk] tex why:%s\n", s);
    tex_unk_log();
    {   // (GFXHOST_TRACK_OUTSIDE=2) the verify counts of the window, then cleared
        extern int out_trk;
        extern uint64_t out_trk_misses, out_trk_verified;
        static uint64_t m0;
        if (out_trk == 2) LOG("[vk] track-outside verify: %llu skips checked, %llu misses (%llu since start)\n",
                              (unsigned long long)out_trk_verified, (unsigned long long)(out_trk_misses - m0), (unsigned long long)out_trk_misses);
        out_trk_verified = 0, m0 = out_trk_misses;
    }
}

// NXGLUE_DEBUG_LOG=log_tex3d=<n> (debugging): the first n uploads / copies / texel writes into 3D textures: layout and data
void vk_tex3d_log(const NvnTexture *t, const char *what, const void *data, uint64_t bytes) {
    static long n = -1;
    if (n < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_tex3d"); n = e ? atol(e) : 0; }
    if (n <= 0 || t->target != 2) return;
    n--;
    if (!data) {
        LOG("[tex3d] frame %llu %s: %p %ux%ux%u fmt %#x levels %u at %#llx\n", (unsigned long long)vk_frame_counter(), what,
            (void *)t, t->width, t->height, t->depth, t->format, t->levels, (unsigned long long)t->addr);
        return;
    }
    uint64_t nz = 0;
    const uint8_t *d = data;
    for (uint64_t i = 0; i < bytes; i++) nz += d[i] != 0;
    const uint16_t *h = data;
    bool ok = bytes >= 16;
    LOG("[tex3d] frame %llu %s: %p %ux%ux%u fmt %#x levels %u flags %#x at %#llx (pool %p +%#llx) bh %u bd %u stride %u "
        "size %llu | %llu of %llu bytes nonzero, first %04x %04x %04x %04x %04x %04x %04x %04x\n",
        (unsigned long long)vk_frame_counter(), what, (void *)t, t->width, t->height, t->depth, t->format, t->levels, t->flags,
        (unsigned long long)t->addr, (void *)t->pool, (unsigned long long)t->pool_offset, t->layout.block_height_log2,
        t->layout.block_depth_log2, t->stride, (unsigned long long)tegra_total_size(&t->layout), (unsigned long long)nz,
        (unsigned long long)bytes, ok ? h[0] : 0, ok ? h[1] : 0, ok ? h[2] : 0, ok ? h[3] : 0, ok ? h[4] : 0, ok ? h[5] : 0,
        ok ? h[6] : 0, ok ? h[7] : 0);
}

// ---- NXGLUE_DEBUG_TUNE=texdec_async: the CPU block decodes (ASTC on GPUs without ASTC, BC where BC can't be sampled) on worker
// threads (texdec_pool.h) instead of the render thread. upload_texture deswizzles the guest's blocks as before (they
// are read now, as the inline path reads them) and queues one job per level and layer; the pool decodes them in strips
// with the same code (bit-identical texels). The copies into the image are recorded at the next submission
// (vk_texdec_submit_point, exec.c vk_submit_extra), in its upload buffer, which runs before anything in that
// submission's main buffer.
//   0 / off (default): decode inline, as before.
//   1 / join: every queued decode lands in the submission it was queued in: the submission waits (the render thread
//      decodes queued strips itself while it waits). What draws see is unchanged; the decode runs on all workers and
//      overlaps the render thread's work between the upload and the submission.
//   2 / late: a submission waits at most NXGLUE_DEBUG_TUNE=texdec_wait_ms (default 2) for the decodes queued before it; the rest
//      land at a later submission. Until its first data lands, a new image is cleared to zero (transparent black),
//      never left with stale memory; a re-upload keeps showing the previous contents until the new ones land. At most
//      NXGLUE_DEBUG_TUNE=texdec_async_mb (default 512) of blocks + texels are queued: past that a submission waits for the oldest.
// Anything else that reads or writes the image's texels (texture copies, buffer -> texture copies: exec.c) settles the
// texture's queued decodes first (vk_texdec_settle). NXGLUE_DEBUG_TUNE=texdec_threads: workers (default half the CPUs, at most 6).
// Device fact: nothing is started on a device that samples every format natively (no decode ever queued).
// NXGLUE_DEBUG_LOG=texdec_log=1: one line per decoded upload (format, size, hash, render-thread and decode ms).
typedef struct TdUp { TdpJob *j; TexBackend *b; uint32_t gen; uint64_t sub; VkBufferImageCopy rg; struct TdUp *next; size_t cap; } TdUp;
static TdUp *td_head, *td_tail;
static uint32_t td_n;
static uint64_t td_bytes, td_peak, td_sub;  // (td_sub: submissions seen, for the "landed late" count)
static int td_mode_v = -1, td_nthreads, td_log;
static uint64_t td_wait_ns, td_cap;
// render-thread accounting (all modes): per frame and since start (td_stats_line)
static struct {
    uint64_t t0, last_frame_t, frames, rt_ns, wait_ns, frame_rt, frame_wait, max_frame_stall, max_frame_ns, max_dec_ns, max_rt_ns;
    uint64_t ups, landed, late, dropped, spikes, spikes_td, settles;
    uint32_t st16, st50, hdec[6], hrt[6];
} tds;
__attribute__((constructor)) static void td_t0(void) { tds.t0 = texdec_now_ns(); }

static int td_mode(void) {
    if (td_mode_v >= 0) return td_mode_v;
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:texdec_async");
    td_mode_v = !e || !*e ? 1 : !strcmp(e, "0") || !strcmp(e, "off") ? 0 : !strcmp(e, "1") || !strcmp(e, "join") ? 1
              : !strcmp(e, "2") || !strcmp(e, "late") ? 2 : -2;
    if (td_mode_v == -2) { LOG("[vk] NXGLUE_DEBUG_TUNE=texdec_async=%s: not 0/off, 1/join or 2/late - off\n", e); td_mode_v = 0; }
    e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:texdec_wait_ms");
    td_wait_ns = (uint64_t)((e ? atof(e) : 2.0) * 1e6);
    e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:texdec_async_mb");
    td_cap = (uint64_t)(e ? atoi(e) : 512) << 20;
    e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:texdec_threads");
    td_nthreads = e ? atoi(e) : 0;
    if (td_nthreads <= 0) {
        long c = sysconf(_SC_NPROCESSORS_ONLN);
        td_nthreads = c > 2 ? (int)(c / 2) : 1;
        if (td_nthreads > 6) td_nthreads = 6;
    }
    e = gfxhost__getenv("NXGLUE_DEBUG_LOG:texdec_log");
    td_log = e && atoi(e) > 0;
    return td_mode_v;
}

// The queue is the render thread's (no lock): decodes are queued, landed and settled only on the thread that queued
// the first one; an upload or submission on any other thread (none known) decodes inline / leaves the queue alone.
static pthread_t td_owner;
static bool td_owner_set;
static bool td_own(void) {
    if (!td_owner_set) return true;
    if (pthread_equal(td_owner, pthread_self())) return true;
    static int nlog;
    if (nlog++ < 4) LOG("[vk] NXGLUE_DEBUG_TUNE=texdec_async: texture upload / submission on another thread: decoded inline there\n");
    return false;
}

static int td_bucket(uint64_t ns) {
    double ms = ns / 1e6;
    return ms < 1 ? 0 : ms < 4 ? 1 : ms < 16 ? 2 : ms < 50 ? 3 : ms < 200 ? 4 : 5;
}

static void td_unlink(TdUp **pp) {
    TdUp *u = *pp;
    *pp = u->next;
    if (td_tail == u) {  // (the new tail: the element before u, found from the head; lists are short)
        td_tail = NULL;
        for (TdUp *v = td_head; v; v = v->next) td_tail = v;
    }
    td_n--;
}

// u is done: its texels go into the image (if it is still the texture's newest upload), u is freed
static void td_land(TdUp *u) {
    TexBackend *b = u->b;
    if (b && u->gen == b->td_gen && b->image) {
        VkSpan s = vk_transient_copy(u->j->out, u->j->slice * u->j->nd, 16);
        u->rg.bufferOffset = s.off;
        VkCommandBuffer cb = vk_upload_cmd();
        vk_dl_note_upload((void *)b->image, u->rg.imageExtent.width, u->rg.imageExtent.height, u->rg.imageSubresource.mipLevel);
        rec_CmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &u->rg);
        b->td_landed = true;
        tds.landed++;
        if (u->sub != td_sub) tds.late++;
    } else tds.dropped++;
    if (b && b->td_pending) b->td_pending--;
    td_bytes -= u->j->bslice * u->j->nd + u->j->slice * u->j->nd;
    tdp_job_free(u->j);
    tdp_buf_put(u, u->cap);
}

static void td_forget(TexBackend *b) {
    if (!b->td_pending || !td_own()) return;
    for (TdUp *u = td_head; u; u = u->next)
        if (u->b == b) u->b = NULL;
    b->td_pending = 0;
    b->uploaded = false;  // (if the backend lives on with a new image, its next check uploads again)
}

// (upload_texture, once per decoded upload) older queued decodes of b are dropped; a new image gets its placeholder
static void td_begin_upload(TexBackend *b) {
    b->td_gen++;
    // (ASTC 4x4 images from BC1 / BC3 can't be cleared; their transcodes always land in the submission that queued them)
    if (td_mode() == 2 && !b->td_landed && !b->td_cleared && b->image && !b->dec.astc4) {
        upload_clear_zero(b->image);
        b->td_cleared = true;
    }
}

// queue one level / layer: blocks (malloc'd, nd slices of bslice bytes) is the job's now
static void td_queue(TexBackend *b, const TexDec *dc, uint8_t *blocks, size_t blocks_cap, uint32_t w, uint32_t h, uint32_t nd, uint64_t bslice,
                     const VkBufferImageCopy *rg) {
    if (!td_owner_set) td_owner = pthread_self(), td_owner_set = true;
    if (!tdp_threads()) {
        int n = tdp_start(td_nthreads);
        LOG("[vk] texture decodes on %d worker thread%s (NXGLUE_DEBUG_TUNE=texdec_async=%s, wait %.1f ms, cap %llu MB)\n", n, n == 1 ? "" : "s",
            td_mode_v == 1 ? "join" : "late", td_wait_ns / 1e6, (unsigned long long)(td_cap >> 20));
    }
    size_t ucap;
    TdUp *u = tdp_buf_get(sizeof *u, &ucap);   // (R0: reused, as the job and its buffers)
    memset(u, 0, sizeof *u);
    u->cap = ucap;
    u->j = tdp_job_new(dc, blocks, w, h, nd, bslice);
    u->j->blocks_cap = blocks_cap;
    u->b = b, u->gen = b->td_gen, u->sub = td_sub, u->rg = *rg;
    tdp_submit(u->j);
    if (td_tail) td_tail->next = u; else td_head = u;
    td_tail = u;
    td_n++;
    b->td_pending++;
    td_bytes += bslice * u->j->nd + u->j->slice * u->j->nd;
    if (td_bytes > td_peak) td_peak = td_bytes;
}

// exec.c vk_submit_extra, before the submission's upload buffer ends: queued decodes land in it (mode 1: all, waiting;
// mode 2: what is done within the wait budget, then whatever the memory cap asks for)
void vk_texdec_submit_point(void) {
    if (!td_head || !td_own()) { td_sub++; return; }
    uint64_t t0 = texdec_now_ns(), deadline = t0 + td_wait_ns;
    for (TdUp **pp = &td_head; *pp;) {
        TdUp *u = *pp;
        if (td_mode_v == 1 || u->j->dc.astc4) tdp_wait(u->j);
        else if (!tdp_done(u->j) && (u->sub != td_sub || !tdp_wait_until(u->j, deadline))) { pp = &u->next; continue; }
        td_unlink(pp);
        td_land(u);
    }
    while (td_head && td_bytes > td_cap) {  // (late: too much queued, the oldest first)
        TdUp *u = td_head;
        tdp_wait(u->j);
        td_unlink(&td_head);
        td_land(u);
    }
    uint64_t dt = texdec_now_ns() - t0;
    tds.wait_ns += dt, tds.frame_wait += dt;
    td_sub++;
}

// exec.c, before a copy reads or writes b's texels: its queued decodes land now
void vk_texdec_settle(TexBackend *b) {
    if (!b || !b->td_pending || !td_own()) return;
    uint64_t t0 = texdec_now_ns();
    for (TdUp **pp = &td_head; *pp;) {
        TdUp *u = *pp;
        if (u->b != b) { pp = &u->next; continue; }
        tdp_wait(u->j);
        td_unlink(pp);
        td_land(u);
    }
    tds.settles++;
    uint64_t dt = texdec_now_ns() - t0;
    tds.wait_ns += dt, tds.frame_wait += dt;
}

// (device.c vk_frame_end) frame accounting: render-thread decode / wait time per frame, frame-time spikes
void vk_texdec_frame(void) {
    uint64_t now = texdec_now_ns();
    uint64_t stall = tds.frame_rt + tds.frame_wait;
    if (tds.last_frame_t) {
        uint64_t ft = now - tds.last_frame_t;
        if (ft > tds.max_frame_ns) tds.max_frame_ns = ft;
        if (ft > 50000000ull) { tds.spikes++; if (stall * 4 > ft) tds.spikes_td++; }
    }
    tds.last_frame_t = now;
    tds.frames++;
    if (stall > tds.max_frame_stall) tds.max_frame_stall = stall;
    if (stall > 16000000ull) tds.st16++;
    if (stall > 50000000ull) tds.st50++;
    tds.frame_rt = tds.frame_wait = 0;
}

// (vk_texdec_stats, each stats interval) totals since start, once any upload was decoded
static void td_stats_line(void) {
    static uint64_t last_frames;
    if (!tds.ups || tds.frames == last_frames) return;
    last_frames = tds.frames;
    TdpStats ps = tdp_stats();
    LOG("[texdec-rt] t=%.1f s frames %llu mode %d | render thread %.1f ms (upload %.1f wait %.1f), worst frame %.1f ms, frames "
        ">16ms %u >50ms %u | frame spikes >50ms %llu (%llu with texdec >25%%), worst %.0f ms | uploads %llu, decode ms "
        "<1 %u <4 %u <16 %u <50 %u <200 %u >=200 %u max %.1f | rt ms <1 %u <4 %u <16 %u <50 %u <200 %u >=200 %u max %.1f | "
        "jobs %llu strips %llu helped %llu landed %llu late %llu dropped %llu settles %llu queued %u peak %.0f MB\n",
        (texdec_now_ns() - tds.t0) / 1e9, (unsigned long long)tds.frames, td_mode(), (tds.rt_ns + tds.wait_ns) / 1e6,
        tds.rt_ns / 1e6, tds.wait_ns / 1e6, tds.max_frame_stall / 1e6, tds.st16, tds.st50, (unsigned long long)tds.spikes,
        (unsigned long long)tds.spikes_td, tds.max_frame_ns / 1e6, (unsigned long long)tds.ups, tds.hdec[0], tds.hdec[1],
        tds.hdec[2], tds.hdec[3], tds.hdec[4], tds.hdec[5], tds.max_dec_ns / 1e6, tds.hrt[0], tds.hrt[1], tds.hrt[2], tds.hrt[3],
        tds.hrt[4], tds.hrt[5], tds.max_rt_ns / 1e6, (unsigned long long)ps.jobs, (unsigned long long)ps.parts,
        (unsigned long long)ps.helped, (unsigned long long)tds.landed, (unsigned long long)tds.late,
        (unsigned long long)tds.dropped, (unsigned long long)tds.settles, td_n, td_peak / 1048576.0);
}

// (upload_texture) one decoded upload done on the render thread: rt_ns there; dec_ns its decode time (inline mode only)
static void td_note_upload(const NvnTexture *t, const TexBackend *b, uint64_t h, uint64_t total, uint64_t rt_ns, uint64_t dec_ns) {
    tds.ups++;
    tds.rt_ns += rt_ns, tds.frame_rt += rt_ns;
    tds.hrt[td_bucket(rt_ns)]++;
    if (rt_ns > tds.max_rt_ns) tds.max_rt_ns = rt_ns;
    if (dec_ns) {
        tds.hdec[td_bucket(dec_ns)]++;
        if (dec_ns > tds.max_dec_ns) tds.max_dec_ns = dec_ns;
    }
    if (td_log)
        LOG("[texdec-up] frame %llu nvn %#x %s %ux%ux%u levels %u layers %u bytes %llu h64 %016llx rt %.3f ms decode %.3f ms\n",
            (unsigned long long)vk_frame_counter(), t->format, texdec_name(&b->dec), t->width, t->height, b->depth,
            t->layout.levels, t->layout.layers ? t->layout.layers : 1, (unsigned long long)total, (unsigned long long)h,
            rt_ns / 1e6, dec_ns / 1e6);
}

static void upload_texture(NvnTexture *t, TexBackend *b) {
    if (!t->addr || t->target == 10) return;
    if (!gfxhost__in_guest(t->addr)) {  // (outside the guest window: a stale pool)
        static int nlog;
        if (nlog++ < 8)
            LOG("[vk] texture %p %ux%u fmt %#x at %#llx (pool %p offset %#llx): outside guest memory, not uploaded\n",
                (void *)t, t->width, t->height, t->format, (unsigned long long)t->addr, (void *)t->pool,
                (unsigned long long)t->pool_offset);
        return;
    }
    uint64_t frame = vk_frame_counter();
    if (b->uploaded && b->checked_frame == frame) return;
    if (b->uploaded && !b->dynamic && ((frame + ((uintptr_t)b >> 6)) & 7)) return;
    const FormatInfo *fi = t->layout.fmt;
    if (!fi || !fi->bpb) return;
    VkFmt mf = fmt_of(t->format);
    uint64_t total = tegra_total_size(&t->layout);
    b->checked_frame = frame;
    prof_tex_checks++;
    if (t->flags & 0x10) b->dynamic = true;
    if (full_hash_budget_frame != frame) { full_hash_budget_frame = frame; full_hash_budget = 4 << 20; }
    const uint8_t *mem = (const uint8_t *)(uintptr_t)t->addr;
    static int always_full = -1;
    if (always_full < 0) always_full = gfxhost__env_on("NXGLUE_DEBUG_LOG:tex_fullhash", 0);
    bool full = b->dynamic || !b->uploaded || always_full;
    bool periodic = frame - b->full_frame >= 120 && full_hash_budget >= total;  // (safety net: a full hash now and then)
    if (!full && periodic) { full = true; full_hash_budget -= total; }
    // The OS's page write tracking (exec.c vk_pages_changed, shared with the vertex cache): texture memory the CPU
    // hasn't written since the last check is not hashed at all (dynamic textures were fully hashed every frame,
    // ~2.4 MB a frame in the overworld). The periodic full hash stays as a safety net. NXGLUE_DEBUG_FEATURE=tex_watch=0: off.
    static int watch = -1;
    // (unset: while another consumer has the tracking on, and dynamic textures start it themselves where
    //  GFXHOST_TRACK_OUTSIDE is on and the kernel tracks; =1: these checks may start it - exec_mirror.c tex_watch_mode,
    //  pt_init)
    if (watch < 0) { extern int tex_watch_mode(void); watch = tex_watch_mode(); }
    if (!watch || always_full) prof_tex_why[TW_OFF]++;
    // (3, the default where the texture checks may start it: dynamic textures only - they are hashed in full at every
    //  check; one that never changed keeps the sampled hash, cheaper than a query, unless another user started it)
    int qw = watch;
    if (watch == 3) {
        extern bool tex_track_borrowed(void);
        qw = b->dynamic ? 2 : tex_track_borrowed() ? 1 : 0;
        if (!qw && !always_full) prof_tex_why[TW_U_NOTRACK]++, tex_unk_note(t, total);  // (not asked: as with no tracking)
    }
    if (qw && !always_full) {
        extern int vk_pages_changed(uint64_t addr, uint64_t size, uint32_t since, uint32_t *now, bool start);
        extern int vk_pages_why;
        uint32_t now = 0;
        uint32_t w0 = b->wgen;
        int ch = vk_pages_changed(t->addr, total, b->wgen, &now, qw == 2);
        {   // (reason counters, see TW_*)
            int why = vk_pages_why;
            prof_tex_why[ch < 0 ? (why >= 1 && why <= 4 ? TW_U_NOTRACK + why - 1 : TW_U_NOTRACK)
                         : ch ? (why >= 5 && why <= 7 ? TW_W_PAGE + why - 5 : TW_W_PAGE)
                         : !b->uploaded ? TW_NEW : periodic ? TW_PERIODIC : TW_SKIP]++;
            if (ch < 0 && why == 1) tex_unk_note(t, total);
        }
        if (ch >= 0) {
            b->wgen = now;
            if (!ch && b->uploaded) {
                if (!periodic) {
                    // (GFXHOST_TRACK_OUTSIDE=2: a skip outside the heap is checked against a full hash; a mismatch is a
                    //  missed write - or a change the sampled hash missed before - counted, and the texture hashed in full)
                    extern int out_trk;
                    extern uint64_t out_trk_misses, out_trk_verified;
                    bool miss = false;
                    if (out_trk == 2 && (t->addr < HEAP_BASE || t->addr - HEAP_BASE >= HEAP_MAX)) {
                        uint64_t vh = tex_fast_hash() ? tex_hash_full(mem, total) : hash_full(mem, total);
                        out_trk_verified++;
                        if (vh != b->data_hash) {
                            miss = true;
                            if (out_trk_misses++ < 20)
                                LOG("[vk] track-outside verify: MISS texture %llx + %llu (format %u, %ux%u): changed with no write seen\n",
                                    (unsigned long long)t->addr, (unsigned long long)total, t->format, t->width, t->height);
                        }
                    }
                    if (!miss) { prof_tex_watch_skips++; return; }
                    full = true;
                }
                if (b->dynamic) full_hash_budget -= total;  // (the others took theirs above)
            }
            // (tests/capture/overlap.sh --tex) Written since the last check: the sampled hash below looks at 8 bytes in
            // every n/4096 and missed a change made between its places; the tracking had moved on, so the texture kept
            // its old contents until the periodic full hash (120 frames; never for one over the frame's 4 MB budget).
            // A written texture is hashed in full instead, from the frame's budget (a larger one only while the budget
            // is whole); with no budget left it stays written for the next check.
            if (ch == 1 && b->uploaded && !full) {
                if (full_hash_budget >= total || full_hash_budget == (4u << 20)) {
                    full = true;
                    full_hash_budget = full_hash_budget > total ? full_hash_budget - total : 0;
                } else b->wgen = w0, prof_tex_why[TW_NOBUDGET]++;
            }
        }
    }
    bool fast = tex_fast_hash();  // (runtime/nvn/tex_hash.h; NXGLUE_DEBUG_FEATURE=tex_fasthash=0: the previous hashes)
    if (!full) {
        prof_tex_samples++;
        uint64_t sh = fast ? tex_hash_sample(mem, total) : fnv_sample(mem, total);
        if (sh == b->sample_hash) return;
    }
    prof_tex_full++; prof_tex_full_bytes += total; if (b->dynamic) prof_tex_dyn++;
    extern void slow_note_full_hash(void), slow_note_upload(uint64_t bytes);  // (slowframe.h)
    slow_note_full_hash();
    uint64_t h = fast ? tex_hash_full(mem, total) : hash_full(mem, total);
    b->full_frame = frame;
    // (the sample is only compared while the texture isn't dynamic, and a dynamic one stays so: none for those)
    if (!fast) b->sample_hash = fnv_sample(mem, total);
    else if (!b->dynamic && !(b->uploaded && h != b->data_hash)) b->sample_hash = tex_hash_sample(mem, total);
    if (b->uploaded && h == b->data_hash) return;
    if (b->uploaded && h != b->data_hash) b->dynamic = true;
    b->data_hash = h;
    b->uploaded = true;
    vk_tex3d_log(t, "upload (guest memory)", mem, total);
    if (b->format != mf.vf && !b->dec.kind) return;  // unsupported format: nothing sensible to copy
    slow_note_upload(total);
    VkCommandBuffer cb = vk_upload_cmd();
    uint32_t layers = t->layout.layers ? t->layout.layers : 1;
    if (layers > b->layers && b->depth == 1) layers = b->layers;
    uint64_t layer_size = tegra_layer_size(&t->layout);
    bool linear = nvn_flags_linear(t->flags);
    uint32_t levels = t->layout.levels < b->levels ? t->layout.levels : b->levels;
    int tdm = b->dec.kind && td_mode() && td_own() ? td_mode_v : 0;
    uint64_t td_t0 = b->dec.kind ? texdec_now_ns() : 0, td_dec0 = 0;
    if (b->dec.kind) {
        for (int k = 1; k <= TEXDEC_BC7; k++) td_dec0 += texdec_stats[k].ns;
        if (tdm) td_begin_upload(b);
    }
    for (uint32_t layer = 0; layer < layers; layer++) {
        for (uint32_t lv = 0; lv < levels; lv++) {
            LevelLayout l = tegra_level(&t->layout, lv);
            if (b->dec.kind) {  // blocks -> linear block rows -> decoded texels (texdec.c: ASTC, BC), each 3D slice
                const TexDec *dc = &b->dec;
                const uint8_t *src = (const uint8_t *)(uintptr_t)t->addr + layer * layer_size + l.offset;
                uint32_t nd = b->depth > 1 && !linear ? l.d : 1;
                uint64_t brow = (uint64_t)l.wb * dc->bpb, bslice = brow * l.hb, slice = texdec_out_size(dc, l.w, l.h);
                size_t bcap;
                uint8_t *blocks = tdp_buf_get(bslice * nd, &bcap);   // (R0: a reused buffer, not a malloc per upload)
                if (linear) for (uint32_t y = 0; y < l.hb; y++) memcpy(blocks + y * brow, src + (uint64_t)y * t->stride, brow);
                else tegra_deswizzle(src, blocks, l.wb, l.hb, nd, dc->bpb, l.block_height_log2, l.block_depth_log2);
                VkBufferImageCopy rg = {.bufferRowLength = texdec_row_len(dc, l.w), .bufferImageHeight = texdec_img_h(dc, l.h),
                                        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, b->depth > 1 ? 0 : layer, 1},
                                        .imageExtent = {l.w < level_w(b, lv) ? l.w : level_w(b, lv), l.h < level_h(b, lv) ? l.h : level_h(b, lv), nd}};
                if (tdm) { td_queue(b, dc, blocks, bcap, l.w, l.h, nd, bslice, &rg); continue; }  // (NXGLUE_DEBUG_TUNE=texdec_async)
                VkSpan s = vk_transient(slice * nd, 16);
                vk_ring_note_decoded(slice * nd);
                for (uint32_t z = 0; z < nd; z++) texdec_decode(dc, blocks + z * bslice, l.w, l.h, (uint8_t *)s.ptr + z * slice);
                tdp_buf_put(blocks, bcap);
                rg.bufferOffset = s.off;
                vk_dl_note_upload((void *)b->image, rg.imageExtent.width, rg.imageExtent.height, rg.imageSubresource.mipLevel);
                rec_CmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
                continue;
            }
            uint32_t row = l.wb * fi->bpb;
            uint64_t sz = (uint64_t)row * l.hb * l.d;
            bool expand = mf.expand_rgb && fi->bpb == 3;
            uint32_t out_row = expand ? l.wb * 4 : row;
            VkSpan s = vk_transient((uint64_t)out_row * l.hb * l.d, 16);
            size_t lcap = 0;
            uint8_t *lin = expand ? tdp_buf_get(sz, &lcap) : s.ptr;
            const uint8_t *src = (const uint8_t *)(uintptr_t)t->addr + layer * layer_size + l.offset;
            if (linear) {
                for (uint32_t y = 0; y < l.hb; y++) memcpy(lin + (uint64_t)y * row, src + (uint64_t)y * t->stride, row);
            } else {
                tegra_deswizzle(src, lin, l.wb, l.hb, l.d, fi->bpb, l.block_height_log2, l.block_depth_log2);
            }
            if (expand) {  // RGB8 -> RGBA8
                uint8_t *o = s.ptr;
                uint64_t n = (uint64_t)l.wb * l.hb * l.d;
                for (uint64_t i = 0; i < n; i++) { o[i * 4] = lin[i * 3]; o[i * 4 + 1] = lin[i * 3 + 1]; o[i * 4 + 2] = lin[i * 3 + 2]; o[i * 4 + 3] = 255; }
                tdp_buf_put(lin, lcap);
            }
            uint32_t w = l.w, hh = l.h, d = l.d;
            // the copy stays inside the image's level: a texture allocated at the internal resolution (16:9, render
            // target sized) can still be filled from the CPU - the save slots' screenshots on the title screen. Its
            // full-size data overran the scaled image (only the width was clamped): GPU writes past the allocation,
            // a device loss below 1x after a seed switch.
            if (w > level_w(b, lv)) w = level_w(b, lv);
            if (hh > level_h(b, lv)) hh = level_h(b, lv);
            VkBufferImageCopy rg = {.bufferOffset = s.off, .bufferRowLength = l.wb * fi->bw, .bufferImageHeight = l.hb * fi->bh,
                                    .imageSubresource = {b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect, lv,
                                                         b->depth > 1 ? 0 : layer, 1},
                                    .imageExtent = {w, b->base_type == VK_IMAGE_VIEW_TYPE_1D || b->base_type == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? 1 : hh,
                                                    b->depth > 1 ? d : 1}};
            if (b->aspect == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) continue;  // packed D/S: no CPU layout
            vk_dl_note_upload((void *)b->image, rg.imageExtent.width, rg.imageExtent.height, rg.imageSubresource.mipLevel);
                rec_CmdCopyBufferToImage(cb, s.buf, b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &rg);
        }
    }
    if (b->dec.kind) {
        uint64_t dec1 = 0;
        for (int k = 1; k <= TEXDEC_BC7; k++) dec1 += texdec_stats[k].ns;
        td_note_upload(t, b, h, total, texdec_now_ns() - td_t0, tdm ? 0 : dec1 - td_dec0);
    }
}

// ---- Linear render targets the CPU reads (NVN texture flags 0x10 PITCH, 0x40 PITCH_RT)
// On the console the GPU draws into the texture's own memory, and games read such targets on the CPU: one game's
// paint masks (the poison check reads the texels around the player), fog heights and 1x1 occlusion targets. Here the GPU
// draws into a Vulkan image, so guest memory keeps whatever it held before: poison where none is drawn, none where it
// is. A submission that drew into a linear target (begin_pass -> vk_lrt_note) copies its image into a host-cached
// buffer at its end (vk_lrt_record, vk_submit_extra); once that submission is done, the rows go into guest memory
// (vk_lrt_writeback, where gmir_writeback runs: the game reads after its SyncWait or Finish, as on the console a
// submission later). A CPU flush of that memory (backend_pool_written) makes the target's next use upload it again.
// Only targets in CPU-visible guest memory at 1x scale with the guest's texel format, layer 0 level 0, at most
// NXGLUE_DEBUG_TUNE=lrt_max (default 256) per submission. The same fix in OdysseyRecomp (rwwo8/OdysseyRecomp, MIT,
// runtime/nvn/vulkan/textures.c "Linear render targets"), re-implemented here from its description; Super Odyssey PC
// Recomp (MIT) documents the same bug class (its fog height and poison readback notes) and fixes it per caller instead.
// NXGLUE_DEBUG_FEATURE=lrt_sync=0: off. NXGLUE_DEBUG_LOG=lrt_stats=1: per stats interval, how many guest bytes differed from what the GPU
// drew (with NXGLUE_DEBUG_FEATURE=lrt_sync=0 the copies are made and compared but guest memory is left alone: the old behaviour).
typedef struct { TexBackend *b; VkImage image; uint64_t addr, stride; uint32_t w, h, bpb; } LrtNote;
typedef struct { uint64_t seq, off, addr, stride; uint32_t row, h; } LrtPend;
#define LRT_PEND 1024
#define LRT_RANGES 256
static LrtNote lrt_cur[1024];
static int lrt_ncur;
static LrtPend lrt_pend[LRT_PEND];
static int lrt_head, lrt_npend;
static VkBuffer lrt_buf;
static VmaAllocation lrt_mem;
static uint8_t *lrt_ptr;
static uint64_t lrt_cap, lrt_top;
static pthread_mutex_t lrt_lock = PTHREAD_MUTEX_INITIALIZER;
// (backend_pool_written, any thread) the linear targets' memory, and whether the CPU flushed it since
static struct { uint64_t lo, hi; _Atomic int dirty; } lrt_rng[LRT_RANGES];
static int lrt_nrng, lrt_rng_next;
static _Atomic int lrt_dirty_any;
static uint64_t lrt_st_copies, lrt_st_bytes, lrt_st_written, lrt_st_drop, lrt_st_skip, lrt_st_diff, lrt_st_reup;

static int lrt_mode(void) {  // 0 off, 1 sync, 2 compare only
    static int m = -1;
    if (m < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:lrt_sync");
        m = !e || atoi(e) != 0 ? 1 : 0;
        if (!m && gfxhost__getenv("NXGLUE_DEBUG_LOG:lrt_stats") && atoi(gfxhost__getenv("NXGLUE_DEBUG_LOG:lrt_stats"))) m = 2;
    }
    return m;
}
static bool lrt_stats_on(void) {
    static int s = -1;
    if (s < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_LOG:lrt_stats"); s = e && atoi(e) != 0; }
    return s;
}
static int lrt_max(void) {
    static int m = -1;
    if (m < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_TUNE:lrt_max"); m = e ? atoi(e) : 256; if (m < 0) m = 0; if (m > 1024) m = 1024; }
    return m;
}

static void lrt_range_add(uint64_t lo, uint64_t hi) {  // (render thread; read under lrt_lock by backend_pool_written)
    pthread_mutex_lock(&lrt_lock);
    for (int i = 0; i < lrt_nrng; i++)
        if (lrt_rng[i].lo == lo && lrt_rng[i].hi == hi) { pthread_mutex_unlock(&lrt_lock); return; }
    if (lrt_nrng == LRT_RANGES) gfxhost__lim_hit(GFXHOST_LIM_LRT_RANGES, "linear render target ranges (LRT_RANGES 256): an older range dropped");
    int k = lrt_nrng < LRT_RANGES ? lrt_nrng++ : (lrt_rng_next++ % LRT_RANGES);
    lrt_rng[k].lo = lo; lrt_rng[k].hi = hi; lrt_rng[k].dirty = 0;
    pthread_mutex_unlock(&lrt_lock);
}

// begin_pass: colour target t (linear) drawn in the pending submission
void vk_lrt_note(NvnTexture *t, TexBackend *b) {
    if (!lrt_mode()) return;
    for (int i = 0; i < lrt_ncur; i++) if (lrt_cur[i].b == b) return;
    const FormatInfo *fi = t->layout.fmt;
    uint32_t bpb = fi ? fi->bpb : 0;
    if (!t->addr || !gfxhost__in_guest(t->addr) || !b->image || !bpb || (bpb & (bpb - 1)) || b->samples > 1 ||
        b->layers > 1 || b->depth > 1 || b->width != t->width || b->height != t->height || b->dec.kind ||
        b->format != fmt_of(t->format).vf || t->stride < (uint64_t)t->width * bpb ||
        !gfxhost__in_guest(t->addr + t->stride * t->height - 1)) {
        static int nlog;
        if (nlog++ < 16)
            LOG("[vk] linear render target %ux%u fmt %#x flags %#x at %#llx: not written back (scaled %ux%u, format or memory)\n",
                t->width, t->height, t->format, t->flags, (unsigned long long)t->addr, b->width, b->height);
        lrt_st_skip++;
        return;
    }
    if (lrt_ncur >= lrt_max()) { lrt_st_drop++; gfxhost__lim_hit(GFXHOST_LIM_LRT, "linear render targets (NXGLUE_DEBUG_TUNE=lrt_max): one not copied back, guest memory stale"); return; }
    lrt_cur[lrt_ncur++] = (LrtNote){b, b->image, t->addr, t->stride, t->width, t->height, bpb};
    static int nlog;
    if (nlog++ < 32)
        LOG("[vk] linear render target %ux%u fmt %#x flags %#x stride %llu at %#llx: GPU contents go to guest memory\n",
            t->width, t->height, t->format, t->flags, (unsigned long long)t->stride, (unsigned long long)t->addr);
    lrt_range_add(t->addr, t->addr + t->stride * t->height);
}

// vk_submit_extra, before the main buffer ends: the copies of this submission's linear targets
void vk_lrt_record(VkCommandBuffer cb) {
    if (!lrt_ncur) return;
    pthread_mutex_lock(&lrt_lock);
    uint64_t need = 0;
    for (int i = 0; i < lrt_ncur; i++) need += ((uint64_t)lrt_cur[i].w * lrt_cur[i].h * lrt_cur[i].bpb + 63) & ~63ull;
    if (!lrt_npend) lrt_top = 0;
    if (lrt_top + need > lrt_cap && !lrt_npend) {  // (nothing in flight reads the old buffer)
        if (lrt_buf) vmaDestroyBuffer(g_vk.vma, lrt_buf, lrt_mem);
        lrt_buf = VK_NULL_HANDLE; lrt_ptr = NULL;
        lrt_cap = (need + (8 << 20) - 1) & ~((8ull << 20) - 1);
        if (lrt_cap < (8 << 20)) lrt_cap = 8 << 20;
        VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = lrt_cap, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &lrt_buf, &lrt_mem, &info) != VK_SUCCESS) { lrt_buf = VK_NULL_HANDLE; lrt_cap = 0; }
        else lrt_ptr = info.pMappedData;
    }
    if (!lrt_buf || lrt_top + need > lrt_cap || lrt_npend + lrt_ncur > LRT_PEND) {
        lrt_st_drop += (uint64_t)lrt_ncur;
        if (lrt_ncur) gfxhost__lim_hit(GFXHOST_LIM_LRT, "linear render targets (LRT_PEND 1024 / copy buffer): a submission's copies dropped, guest memory stale");
        lrt_ncur = 0;
        pthread_mutex_unlock(&lrt_lock);
        return;
    }
    BAR_FULL(cb, B_D4E);  // (the passes' colour writes, before the transfer reads them)
    uint64_t seq = vk_pending_seq();
    for (int i = 0; i < lrt_ncur; i++) {
        LrtNote *n = &lrt_cur[i];
        VkBufferImageCopy c = {.bufferOffset = lrt_top, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                               .imageExtent = {n->w, n->h, 1}};
        rec_CmdCopyImageToBuffer(cb, n->image, VK_IMAGE_LAYOUT_GENERAL, lrt_buf, 1, &c);
        lrt_pend[(lrt_head + lrt_npend++) % LRT_PEND] = (LrtPend){seq, lrt_top, n->addr, n->stride, n->w * n->bpb, n->h};
        uint64_t sz = (uint64_t)n->w * n->h * n->bpb;
        lrt_top += (sz + 63) & ~63ull;
        lrt_st_copies++; lrt_st_bytes += sz;
    }
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
                           .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
                           .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
    stat_bar[B_D4E]++; rec_CmdPipelineBarrier2(cb, &di);
    lrt_ncur = 0;
    pthread_mutex_unlock(&lrt_lock);
}

// Next to gmir_writeback (any thread): the copies of the submissions done so far, into guest memory
void vk_lrt_writeback(void) {
    if (!__atomic_load_n(&lrt_npend, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&lrt_lock);
    if (!lrt_npend) { pthread_mutex_unlock(&lrt_lock); return; }
    VkDone d = vk_done_begin();
    bool inval = false, cmp = lrt_stats_on(), write = lrt_mode() == 1;
    while (lrt_npend && vk_done(&d, lrt_pend[lrt_head].seq)) {
        LrtPend *p = &lrt_pend[lrt_head];
        if (!inval) { vmaInvalidateAllocation(g_vk.vma, lrt_mem, 0, VK_WHOLE_SIZE); inval = true; }
        const uint8_t *src = lrt_ptr + p->off;
        uint8_t *dst = (uint8_t *)(uintptr_t)p->addr;
        for (uint32_t y = 0; y < p->h; y++, src += p->row, dst += p->stride) {
            if (cmp) for (uint32_t x = 0; x < p->row; x++) lrt_st_diff += src[x] != dst[x];
            if (write) memcpy(dst, src, p->row);
        }
        if (write) lrt_st_written++;
        lrt_head = (lrt_head + 1) % LRT_PEND;
        lrt_npend--;
    }
    pthread_mutex_unlock(&lrt_lock);
}

// nvnMemoryPoolFlushMappedRange / nvnBufferFlushMappedRange (the game thread): the CPU wrote [addr, addr + size)
void backend_pool_written(uint64_t addr, uint64_t size) {
    vk_chg_mark(addr, size);  // (the change oracle: these pages are dirty for every cache of guest memory)
    if (lrt_mode() != 1 || !__atomic_load_n(&lrt_nrng, __ATOMIC_RELAXED)) return;
    pthread_mutex_lock(&lrt_lock);
    for (int i = 0; i < lrt_nrng; i++)
        if (addr < lrt_rng[i].hi && addr + size > lrt_rng[i].lo) { lrt_rng[i].dirty = 1; lrt_dirty_any = 1; }
    pthread_mutex_unlock(&lrt_lock);
}
// vk_tex: a flushed linear target is uploaded again before its next use (true: it was flushed)
static bool lrt_take_dirty(NvnTexture *t) {
    if (!lrt_dirty_any) return false;
    bool hit = false, more = false;
    pthread_mutex_lock(&lrt_lock);
    for (int i = 0; i < lrt_nrng; i++) {
        if (!lrt_rng[i].dirty) continue;
        if (lrt_rng[i].lo == t->addr) { lrt_rng[i].dirty = 0; hit = true; }
        else more = true;
    }
    lrt_dirty_any = more;
    pthread_mutex_unlock(&lrt_lock);
    return hit;
}

void vk_lrt_stats(void) {
    if (!lrt_st_copies && !lrt_st_drop && !lrt_st_skip && !lrt_st_reup) return;
    LOG("[vk] linear render targets: %llu copies (%.1f KB), %llu written to guest memory, %llu over the cap, %llu not "
        "copyable, %llu CPU re-uploads%s",
        (unsigned long long)lrt_st_copies, (double)lrt_st_bytes / 1024.0, (unsigned long long)lrt_st_written,
        (unsigned long long)lrt_st_drop, (unsigned long long)lrt_st_skip, (unsigned long long)lrt_st_reup,
        lrt_stats_on() ? "" : "\n");
    if (lrt_stats_on()) LOG(", %llu guest bytes differed from the GPU's\n", (unsigned long long)lrt_st_diff);
    lrt_st_copies = lrt_st_bytes = lrt_st_written = lrt_st_drop = lrt_st_skip = lrt_st_reup = lrt_st_diff = 0;
}

// vk_exec_reset (GPU idle)
void vk_lrt_reset(void) {
    pthread_mutex_lock(&lrt_lock);
    lrt_ncur = lrt_npend = lrt_head = 0;
    lrt_top = 0;
    if (lrt_buf) vmaDestroyBuffer(g_vk.vma, lrt_buf, lrt_mem);
    lrt_buf = VK_NULL_HANDLE; lrt_ptr = NULL; lrt_cap = 0;
    lrt_nrng = 0; lrt_dirty_any = 0;
    pthread_mutex_unlock(&lrt_lock);
}

// NXGLUE_DEBUG_LOG=log_unwritten=<n>: textures with no CPU storage (outside the guest window: GPU-only pools) read before any
// GPU write (render target, copy destination), and their first GPU write; the caller as an offset in its object file
static long unwritten_log_n(void) {
    static long n = -1;
    if (n < 0) n = gfxhost__getenv("NXGLUE_DEBUG_LOG:log_unwritten") ? atol(gfxhost__getenv("NXGLUE_DEBUG_LOG:log_unwritten")) : 0;
    return n;
}
static bool tex_no_storage(NvnTexture *t) { return t->addr && !gfxhost__in_guest(t->addr); }
// (reads are logged up to n; a first GPU write only for a texture whose read was logged: the read-then-write pairs)
static NvnTexture *unw_read[256];
static _Atomic int n_unw_read;
static void unwritten_note(NvnTexture *t, TexBackend *b, const char *what, void *ra) {
    static _Atomic long nlog;
    if (b->gpu_owned || !tex_no_storage(t)) return;
    bool read = what[0] != 'f';
    if (read) {
        if (nlog >= unwritten_log_n()) return;
        nlog++;
        int k = n_unw_read;
        if (k < 256) { unw_read[k] = t; n_unw_read = k + 1; }
    } else {
        bool seen = false;
        for (int i = 0; i < n_unw_read && i < 256; i++) if (unw_read[i] == t) { seen = true; unw_read[i] = NULL; }
        if (!seen) return;
    }
    Dl_info di = {0};
    dladdr(ra, &di);
    LOG("[unwritten] frame %llu: texture %p %ux%u fmt %#x at %#llx: %s (from %s+%#llx)\n", (unsigned long long)vk_frame_counter(),
        (void *)t, t->width, t->height, t->format, (unsigned long long)t->addr, what, di.dli_fname ? di.dli_fname : "?",
        (unsigned long long)((uintptr_t)ra - (uintptr_t)di.dli_fbase));
}
// A colour image nothing has defined yet (not zeroed when made, no upload from guest memory, no GPU write) is about
// to be written by the GPU (a render target, a copy or clear destination: `what` 0) or sampled with nothing to upload
// (its memory is outside the guest window: `what` 1): it is zeroed first. A new VkImage holds whatever its memory held
// before: on RADV mostly zeros in fresh memory, and the texels of freed textures and targets in reused memory, a
// different picture in every run. A game that draws only part of a target and reads the rest sees what the console's
// memory gives it there, zeros in memory nothing wrote. (Here We Go Again draws its animated tiles into cells of a
// 2048x512 atlas and shows cells it never draws behind the flowers of 1-1: dark boxes with pieces of menu textures in
// some runs, white, noise or nothing in others.) Depth / stencil images and scalable colour targets were already
// zeroed when made (create_image). NXGLUE_DEBUG_FEATURE=new_target_init=0: off (the contents stay as the memory was).
static uint64_t stat_define[2];
static void tex_define(NvnTexture *t, TexBackend *b, int what) {
    if (b->defined) return;
    b->defined = true;
    if (!b->image || b->aspect != VK_IMAGE_ASPECT_COLOR_BIT || !(b->usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) return;
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:new_target_init"); on = e ? atoi(e) != 0 : 1; }
    if (stat_define[what]++ < 8) {
        // (how much of the texture's guest memory is not zero: what the console would show there instead)
        uint64_t total = t->layout.fmt ? tegra_total_size(&t->layout) : 0, nz = 0;
        bool guest = t->addr && total && gfxhost__in_guest(t->addr) && gfxhost__in_guest(t->addr + total - 1);
        if (guest) for (const uint8_t *m = (const uint8_t *)(uintptr_t)t->addr, *e = m + total; m < e; m++) nz += *m != 0;
        LOG("[vk] new colour image %ux%u fmt %#x at %#llx %s before anything defined it: %s (NXGLUE_DEBUG_FEATURE=new_target_init; guest memory: %s, %llu of %llu bytes not zero)\n",
            t->width, t->height, t->format, (unsigned long long)t->addr, what ? "sampled" : "written by the GPU",
            on ? "zeroed first" : "left as its memory was", guest ? "visible" : "none", (unsigned long long)nz, (unsigned long long)total);
    }
    if (!on) return;
    upload_clear_zero(b->image);
}
TexBackend *vk_tex(NvnTexture *t, bool for_render) {
    extern bool nvn_tex_end_check(void);
    if (nvn_tex_end_check() && !memcmp(t->label + sizeof t->label - 8, "#ENDED#", 8)) {
        static int nlog;
        if (nlog++ < 40)
            LOG("[tex-end] frame %llu: %s use of an ended texture %p %ux%u fmt %#x at %llx (serial %llu), from %p\n",
                (unsigned long long)renderer_present_count(), for_render ? "render" : "sampled", (void *)t, t->width,
                t->height, t->format, (unsigned long long)t->addr, (unsigned long long)t->debug_id, __builtin_return_address(0));
    }
    TexBackend *b = tex_backend(t);
    if (unwritten_log_n()) unwritten_note(t, b, for_render ? "first GPU write (attachment)" : "READ before any GPU write", __builtin_return_address(0));
    if (b->pending_rgba) upload_pending(b);
    if (b->gpu_owned && nvn_flags_linear(t->flags) && lrt_take_dirty(t)) {  // (a linear target the CPU wrote and flushed)
        b->gpu_owned = false;
        b->uploaded = false;
        lrt_st_reup++;
        upload_texture(t, b);
        b->gpu_owned = true;
    }
    if (for_render) {
        if (!b->gpu_owned && !b->uploaded) tex_define(t, b, 0);
        b->gpu_owned = true;
    } else if (!b->gpu_owned) {
        extern uint64_t prof_up_ns;
        uint64_t t0 = prof_up_ns != ~0ull ? gfxhost__now_ns() : 0;
        upload_texture(t, b);
        if (prof_up_ns != ~0ull) prof_up_ns += gfxhost__now_ns() - t0;
        if (!b->uploaded && !b->pending_rgba && !b->td_pending) tex_define(t, b, 1);
    }
    return b;
}

// A GPU write (render target, copy destination): the contents are at the current render scale from here on.
void renderer_mark_gpu_owned(NvnTexture *t) {
    TexBackend *b = tex_backend(t);
    if (unwritten_log_n()) unwritten_note(t, b, "first GPU write (copy / clear)", __builtin_return_address(0));
    if (!b->gpu_owned && !b->uploaded) tex_define(t, b, 0);
    b->gpu_owned = true;
    if (b->scalable && !b->group) { b->sx = g_rs_x; b->sy = g_rs_y; }
}
bool renderer_is_gpu_owned(NvnTexture *t) { return tex_backend(t)->gpu_owned; }

// A copy from a decoded block texture to a buffer (exec.c copy_texture_to_buffer): on the console it reads the
// texture's memory, the guest's own blocks. While no GPU copy has written the texture since its upload (not GPU-owned)
// and its storage is guest memory, those blocks are exactly what the image was decoded from: the region's block rows
// are taken from there (deswizzled as the upload does, no re-encode), bit-exact by construction. rg: the region in
// texels (x, y, z: the layer of an array or the slice of a 3D texture; w, h, d); row / img: the destination's row and
// slice strides. False (nothing written): not decoded, GPU-owned, no guest storage, or a region off the level.
bool vk_tex_guest_blocks(NvnTexture *t, int level, const int32_t rg[6], uint64_t row, uint64_t img, uint8_t *dst) {
    TexBackend *b = t->backend;
    if (!b || !b->dec.kind || b->gpu_owned || !t->addr || !gfxhost__in_guest(t->addr)) return false;
    const TexDec *dc = &b->dec;
    uint32_t levels = t->layout.levels ? t->layout.levels : 1, layers = t->layout.layers ? t->layout.layers : 1;
    if (level < 0 || (uint32_t)level >= levels || rg[0] < 0 || rg[1] < 0 || rg[2] < 0 || rg[3] <= 0 || rg[4] <= 0 || rg[5] <= 0) return false;
    if ((uint32_t)rg[0] % dc->bw || (uint32_t)rg[1] % dc->bh) return false;  // (not block-aligned: no block rows to give)
    LevelLayout l = tegra_level(&t->layout, (uint32_t)level);
    bool linear = nvn_flags_linear(t->flags), is3d = b->depth > 1;
    uint32_t bx = (uint32_t)rg[0] / dc->bw, by = (uint32_t)rg[1] / dc->bh;
    uint32_t wb = ((uint32_t)rg[3] + dc->bw - 1) / dc->bw, hb = ((uint32_t)rg[4] + dc->bh - 1) / dc->bh, nz = (uint32_t)rg[5];
    if (bx >= l.wb || by >= l.hb) return false;
    if (wb > l.wb - bx) wb = l.wb - bx;
    if (hb > l.hb - by) hb = l.hb - by;
    uint32_t nd = is3d && !linear ? l.d : 1;
    if (is3d ? (uint32_t)rg[2] + nz > nd : (uint32_t)rg[2] + nz > layers) return false;
    uint64_t brow = (uint64_t)l.wb * dc->bpb, bslice = brow * l.hb, out_row = (uint64_t)wb * dc->bpb;
    if (out_row > row || (nz > 1 && (uint64_t)hb * row > img)) return false;
    uint64_t layer_size = tegra_layer_size(&t->layout);
    size_t bcap;
    uint8_t *blocks = tdp_buf_get(bslice * nd, &bcap);
    if (!blocks) return false;
    for (uint32_t z = 0; z < nz; z++) {
        uint32_t layer = is3d ? 0 : (uint32_t)rg[2] + z, slice = is3d ? (uint32_t)rg[2] + z : 0;
        if (z == 0 || !is3d) {  // (3D: the level's slices deswizzled once)
            const uint8_t *src = (const uint8_t *)(uintptr_t)t->addr + layer * layer_size + l.offset;
            if (linear) for (uint32_t y = 0; y < l.hb; y++) memcpy(blocks + y * brow, src + (uint64_t)y * t->stride, brow);
            else tegra_deswizzle(src, blocks, l.wb, l.hb, nd, dc->bpb, l.block_height_log2, l.block_depth_log2);
        }
        for (uint32_t y = 0; y < hb; y++)
            memcpy(dst + (uint64_t)z * img + (uint64_t)y * row, blocks + slice * bslice + (uint64_t)(by + y) * brow + (uint64_t)bx * dc->bpb, out_row);
    }
    tdp_buf_put(blocks, bcap);
    return true;
}

// Host-produced texel data (decoded video, any thread): applied on the render thread at the texture's next use.
static void upload_rgba_now(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    TexBackend *b = t->backend;
    if (!b) return;  // the game binds the texture before decoding into it; first frames may arrive earlier
    void *copy = malloc((size_t)stride * h);
    memcpy(copy, rgba, (size_t)stride * h);
    pthread_mutex_lock(&pending_lock);
    void *old = b->pending_rgba;
    bool old_vid = b->pending_dmabuf;
    b->pending_rgba = copy;
    b->pending_w = w; b->pending_h = h; b->pending_stride = stride;
    b->pending_nv12 = b->pending_dmabuf = false;
    b->gpu_owned = true;
    pthread_mutex_unlock(&pending_lock);
    pending_free(old, old_vid);  // (a newer frame replaces one not drawn yet)
}

// Decoded video as NV12 (runtime/hle/movie.c): the planes (half the bytes of RGBA) go to the GPU, which converts them
// into the texture (exec.c vk_convert_nv12) - swscale plus the RGBA upload cost mid-range CPUs most of a frame at the
// movies' 60 fps. false: a texture format this doesn't handle (the caller converts on the CPU).
static bool nv12_format_ok(VkFormat f) {
    return f == VK_FORMAT_R8G8B8A8_UNORM || f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_UNORM || f == VK_FORMAT_B8G8R8A8_SRGB;
}
static bool upload_nv12_now(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                            uint32_t colour);
// Movie frames (runtime/hle/movie.c, the game thread): with the render thread on they are queued behind the lists
// already submitted (rqueue.c), as a copy.
void renderer_upload_rgba(NvnTexture *t, const void *rgba, uint32_t w, uint32_t h, uint32_t stride) {
    if (!rq_on()) { upload_rgba_now(t, rgba, w, h, stride); return; }
    if (!t->backend) return;
    size_t n = (size_t)stride * h;
    void *copy = malloc(n);
    memcpy(copy, rgba, n);
    rq_upload(t, RQ_UPLOAD_RGBA, copy, w, h, stride, 0);
}
// colour: the movie's colour word (sys-host movie version 3, its upload_nv12_cs): bits 0-7 the YUV matrix as an ITU-T
// H.273 MatrixCoefficients value, bit 8 full range; 0 = limited range BT.601 (renderer_upload_nv12). nv12_rows.
bool renderer_upload_nv12_cs(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                             uint32_t colour) {
    colour &= 0x1ff;
    if (!rq_on()) return upload_nv12_now(t, nv12, w, h, stride, uv_off, colour);
    if (!t->backend) return true;
    if (!nv12_format_ok(vk_format(t->format))) return false;
    size_t n = (size_t)uv_off + (size_t)stride * (h / 2);
    void *copy = malloc(n);
    memcpy(copy, nv12, n);
    rq_upload(t, RQ_UPLOAD_NV12 | (int)(colour << 8), copy, w, h, stride, uv_off);  // (the word rides in the kind's upper bits)
    return true;
}
bool renderer_upload_nv12(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off) {
    return renderer_upload_nv12_cs(t, nv12, w, h, stride, uv_off, 0);
}
void backend_upload_now(NvnTexture *t, int kind, void *data, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off) {
    if ((kind & 0xff) == RQ_UPLOAD_DMABUF) { vid_pending_set(t, data); return; }  // (takes the VidFrame)
    if ((kind & 0xff) == RQ_UPLOAD_RGBA) upload_rgba_now(t, data, w, h, stride);
    else upload_nv12_now(t, data, w, h, stride, uv_off, (uint32_t)kind >> 8);
    free(data);
}
static bool upload_nv12_now(NvnTexture *t, const void *nv12, uint32_t w, uint32_t h, uint32_t stride, uint32_t uv_off,
                            uint32_t colour) {
    TexBackend *b = t->backend;
    if (!b) return true;  // (as renderer_upload_rgba: a frame before the texture is first bound is dropped)
    if (!nv12_format_ok(b->format)) return false;
    size_t n = (size_t)uv_off + (size_t)stride * (h / 2);
    void *copy = malloc(n);
    memcpy(copy, nv12, n);
    pthread_mutex_lock(&pending_lock);
    void *old = b->pending_rgba;
    bool old_vid = b->pending_dmabuf;
    b->pending_rgba = copy;
    b->pending_w = w; b->pending_h = h; b->pending_stride = stride;
    b->pending_nv12 = true;
    b->pending_dmabuf = false;
    b->pending_uv_off = uv_off;
    b->pending_colour = colour;
    b->gpu_owned = true;
    pthread_mutex_unlock(&pending_lock);
    pending_free(old, old_vid);
    return true;
}

// ================================================================== decoded video as DMA-BUFs (movie zero-copy)
// renderer_upload_dmabuf (sys-host movie, the game's thread; CONTRACTS §1.35): an NV12 frame a hardware decoder exported
// as DMA-BUFs (VA-API / DRM PRIME) - plane 0 Y (R8, w x h), plane 1 UV (R8G8, w/2 x h/2) - is imported as two images and
// drawn by the NV12 pass (exec.c vk_convert_dmabuf), no CPU copy. Like renderer_upload_nv12 the frame is applied on the
// render thread at the texture's next use; its release runs once the submission that read it has completed (the Dead
// list), or at once when it is dropped. Imports are cached by the decoder surface (key, the dma-buf inode, size, layout).
// NXGLUE_DEBUG_FEATURE=video_import=0: never taken (A/B against the download path).
#ifdef __linux__
typedef struct VidFrame {
    int fd[2], sync_fd;
    uint32_t w, h, offset[2], pitch[2];
    uint64_t modifier[2], key, ino[2];
    void (*release)(void *arg);
    void *arg;
} VidFrame;
static void vid_frame_free(void *p) {
    VidFrame *f = p;
    if (!f) return;
    for (int i = 0; i < 2; i++) if (f->fd[i] >= 0) close(f->fd[i]);
    if (f->sync_fd >= 0) close(f->sync_fd);
    void (*rel)(void *) = f->release;
    void *arg = f->arg;
    free(f);
    if (rel) rel(arg);
}
static void pending_free(void *px, bool vid) {
    if (vid) vid_frame_free(px);
    else free(px);
}

static atomic_bool vid_dead;  // an import or pass failed on the render thread: every later frame is declined (-1)
static atomic_int vid_logged;  // the reasons logged once (bits)
#define VID_LOG_ONCE(bit, ...) do { if (!(atomic_fetch_or(&vid_logged, 1 << (bit)) & (1 << (bit)))) LOG(__VA_ARGS__); } while (0)
static void vid_fail(const char *what, int r) {
    if (!atomic_exchange(&vid_dead, true)) LOG("[movie] DMA-BUF video import off for this run: %s failed (%d); frames go the download path\n", what, r);
}
static bool vid_env_on(void) {
    const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:video_import");
    return !e || atoi(e) != 0;
}

// Capability check (the calling thread): the modifier is listed for the plane format with one memory plane and
// sampling, and a DMA-BUF image of it is importable at least w x h. Cached per (format, modifier).
typedef struct { VkFormat f; uint64_t mod; bool ok; VkExtent3D max; } VidMod;
static VidMod vid_mods[16];
static int n_vid_mods;
static pthread_mutex_t vid_lock = PTHREAD_MUTEX_INITIALIZER;
static bool vid_mod_query(VkFormat f, uint64_t mod, VkExtent3D *max) {
    VkDrmFormatModifierPropertiesListEXT ml = VKI(DrmFormatModifierPropertiesListEXT);
    VkFormatProperties2 fp = VKI(FormatProperties2, .pNext = &ml);
    vkGetPhysicalDeviceFormatProperties2(g_vk.phys, f, &fp);
    if (!ml.drmFormatModifierCount) return false;
    VkDrmFormatModifierPropertiesEXT *mp = calloc(ml.drmFormatModifierCount, sizeof *mp);
    if (!mp) return false;
    ml.pDrmFormatModifierProperties = mp;
    vkGetPhysicalDeviceFormatProperties2(g_vk.phys, f, &fp);
    bool listed = false;
    for (uint32_t i = 0; i < ml.drmFormatModifierCount; i++)
        if (mp[i].drmFormatModifier == mod && mp[i].drmFormatModifierPlaneCount == 1 &&
            (mp[i].drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)) listed = true;
    free(mp);
    if (!listed) return false;
    VkPhysicalDeviceImageDrmFormatModifierInfoEXT mi = VKI(PhysicalDeviceImageDrmFormatModifierInfoEXT,
                                                        .drmFormatModifier = mod, .sharingMode = VK_SHARING_MODE_EXCLUSIVE);
    VkPhysicalDeviceExternalImageFormatInfo ei = VKI(PhysicalDeviceExternalImageFormatInfo, .pNext = &mi,
                                                  .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);
    VkPhysicalDeviceImageFormatInfo2 ii = VKI(PhysicalDeviceImageFormatInfo2, .pNext = &ei, .format = f,
                                           .type = VK_IMAGE_TYPE_2D, .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
                                           .usage = VK_IMAGE_USAGE_SAMPLED_BIT);
    VkExternalImageFormatProperties ep = VKI(ExternalImageFormatProperties);
    VkImageFormatProperties2 ip = VKI(ImageFormatProperties2, .pNext = &ep);
    if (vkGetPhysicalDeviceImageFormatProperties2(g_vk.phys, &ii, &ip) != VK_SUCCESS) return false;
    if (!(ep.externalMemoryProperties.externalMemoryFeatures & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT)) return false;
    *max = ip.imageFormatProperties.maxExtent;
    return true;
}
static bool vid_mod_ok(VkFormat f, uint64_t mod, uint32_t w, uint32_t h) {
    pthread_mutex_lock(&vid_lock);
    VidMod *m = NULL;
    for (int i = 0; i < n_vid_mods; i++) if (vid_mods[i].f == f && vid_mods[i].mod == mod) m = &vid_mods[i];
    VidMod tmp = {.f = f, .mod = mod};
    if (!m) {
        tmp.ok = vid_mod_query(f, mod, &tmp.max);
        m = n_vid_mods < 16 ? &vid_mods[n_vid_mods++] : &tmp;
        *m = tmp;
        LOG("[movie] DMA-BUF video: modifier %#llx for %s %s\n", (unsigned long long)mod, f == VK_FORMAT_R8_UNORM ? "Y (R8)" : "UV (R8G8)",
            m->ok ? "importable and sampleable" : "not importable / sampleable: frames go the download path");
    }
    bool ok = m->ok && w <= m->max.width && h <= m->max.height;
    pthread_mutex_unlock(&vid_lock);
    return ok;
}

static void vid_pending_set(NvnTexture *t, void *frame) {
    VidFrame *f = frame;
    TexBackend *b = t->backend;
    if (!b) { vid_frame_free(f); return; }  // (destroyed or unbound since the call: dropped)
    pthread_mutex_lock(&pending_lock);
    void *old = b->pending_rgba;
    bool old_vid = b->pending_dmabuf;
    b->pending_rgba = f;
    b->pending_w = f->w, b->pending_h = f->h, b->pending_stride = 0, b->pending_uv_off = 0;
    b->pending_nv12 = false;
    b->pending_dmabuf = true;
    b->gpu_owned = true;
    pthread_mutex_unlock(&pending_lock);
    pending_free(old, old_vid);  // (a newer frame replaces one not drawn yet: released)
}

// ---- the render thread: imports (cached), the frame's sync, the pass
#define VID_CACHE 16
typedef struct {
    bool used;
    uint64_t key, ino[2], mod[2], stamp;
    uint32_t w, h, off[2], pitch[2];
    VkImage img[2];
    VkDeviceMemory mem[2];
    VkImageView view[2];
} VidImport;
static VidImport vid_cache[VID_CACHE];
static uint64_t vid_stamp, vid_frames, vid_imports;
static void vid_import_destroy(void *p) {
    VidImport *im = p;
    for (int i = 0; i < 2; i++) {
        if (im->view[i]) vkDestroyImageView(g_vk.dev, im->view[i], NULL);
        if (im->img[i]) vkDestroyImage(g_vk.dev, im->img[i], NULL);
        if (im->mem[i]) vkFreeMemory(g_vk.dev, im->mem[i], NULL);
    }
    free(im);
}
// One plane: a single-plane image of the modifier at (off, pitch) in the dma-buf fd (not taken: dup'd for the import).
// NULL, or the step that failed (*r its result).
static const char *vid_plane(int fd, VkFormat f, uint32_t w, uint32_t h, uint32_t off, uint32_t pitch, uint64_t mod, VkImage *img,
                             VkDeviceMemory *mem, VkImageView *view, int *r) {
    static PFN_vkGetMemoryFdPropertiesKHR get_fd_props;
    if (!get_fd_props) get_fd_props = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(g_vk.dev, "vkGetMemoryFdPropertiesKHR");
    if (!get_fd_props) return *r = 0, "vkGetMemoryFdPropertiesKHR (no entry point)";
    VkSubresourceLayout pl = {.offset = off, .rowPitch = pitch};
    VkImageDrmFormatModifierExplicitCreateInfoEXT mci = VKI(ImageDrmFormatModifierExplicitCreateInfoEXT,
                                                         .drmFormatModifier = mod, .drmFormatModifierPlaneCount = 1, .pPlaneLayouts = &pl);
    VkExternalMemoryImageCreateInfo emi = VKI(ExternalMemoryImageCreateInfo, .pNext = &mci,
                                           .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT);
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .pNext = &emi, .imageType = VK_IMAGE_TYPE_2D, .format = f,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT, .usage = VK_IMAGE_USAGE_SAMPLED_BIT,
                            .sharingMode = VK_SHARING_MODE_EXCLUSIVE, .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    if ((*r = vkCreateImage(g_vk.dev, &ci, NULL, img)) != VK_SUCCESS) return *img = VK_NULL_HANDLE, "vkCreateImage";
    VkMemoryFdPropertiesKHR fdp = VKI(MemoryFdPropertiesKHR);
    if ((*r = get_fd_props(g_vk.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fdp)) != VK_SUCCESS) return "vkGetMemoryFdPropertiesKHR";
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(g_vk.dev, *img, &mr);
    uint32_t bits = mr.memoryTypeBits & fdp.memoryTypeBits;
    if (!bits) return *r = 0, "a memory type for the dma-buf";
    int nfd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (nfd < 0) return *r = errno, "dup";
    VkImportMemoryFdInfoKHR imp = VKI(ImportMemoryFdInfoKHR, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = nfd);
    VkMemoryDedicatedAllocateInfo ded = VKI(MemoryDedicatedAllocateInfo, .pNext = &imp, .image = *img);
    VkMemoryAllocateInfo mai = VKI(MemoryAllocateInfo, .pNext = &ded, .allocationSize = mr.size,
                                .memoryTypeIndex = (uint32_t)__builtin_ctz(bits));
    if ((*r = vkAllocateMemory(g_vk.dev, &mai, NULL, mem)) != VK_SUCCESS) { close(nfd); *mem = VK_NULL_HANDLE; return "vkAllocateMemory (import)"; }
    if ((*r = vkBindImageMemory(g_vk.dev, *img, *mem, 0)) != VK_SUCCESS) return "vkBindImageMemory";
    VkImageViewCreateInfo vi = VKI(ImageViewCreateInfo, .image = *img, .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = f, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1});
    if ((*r = vkCreateImageView(g_vk.dev, &vi, NULL, view)) != VK_SUCCESS) return *view = VK_NULL_HANDLE, "vkCreateImageView";
    return NULL;
}
static VidImport *vid_import(const VidFrame *f) {
    VidImport *lru = &vid_cache[0];
    for (int i = 0; i < VID_CACHE; i++) {
        VidImport *im = &vid_cache[i];
        if (im->used && im->key == f->key && im->ino[0] == f->ino[0] && im->ino[1] == f->ino[1] && im->w == f->w && im->h == f->h &&
            im->mod[0] == f->modifier[0] && im->mod[1] == f->modifier[1] && im->off[0] == f->offset[0] && im->off[1] == f->offset[1] &&
            im->pitch[0] == f->pitch[0] && im->pitch[1] == f->pitch[1]) { im->stamp = ++vid_stamp; return im; }
        if (!im->used || (lru->used && im->stamp < lru->stamp)) lru = im;
    }
    if (lru->used) {  // (evicted: destroyed once the submissions that may read it are done)
        VidImport *old = malloc(sizeof *old);
        if (old) { *old = *lru; defer((Dead){.fn = vid_import_destroy, .arg = old}); }
        else { vk_wait_seq(vk_pending_seq() - 1); VidImport *cp = malloc(sizeof *cp); if (cp) { *cp = *lru; vid_import_destroy(cp); } }
    }
    VidImport n = {.used = true, .key = f->key, .ino = {f->ino[0], f->ino[1]}, .mod = {f->modifier[0], f->modifier[1]}, .w = f->w, .h = f->h,
                   .off = {f->offset[0], f->offset[1]}, .pitch = {f->pitch[0], f->pitch[1]}};
    int r = 0;
    const char *err = vid_plane(f->fd[0], VK_FORMAT_R8_UNORM, f->w, f->h, f->offset[0], f->pitch[0], f->modifier[0], &n.img[0], &n.mem[0], &n.view[0], &r);
    if (!err) err = vid_plane(f->fd[1], VK_FORMAT_R8G8_UNORM, f->w / 2, f->h / 2, f->offset[1], f->pitch[1], f->modifier[1], &n.img[1], &n.mem[1], &n.view[1], &r);
    if (err) {
        VidImport *cp = malloc(sizeof *cp);  // (nothing submitted reads these yet)
        if (cp) { *cp = n; vid_import_destroy(cp); }
        *lru = (VidImport){0};
        vid_fail(err, r);
        return NULL;
    }
    n.stamp = ++vid_stamp;
    *lru = n;
    vid_imports++;
    return lru;
}
// The frame's decode is complete before the pass reads it: its sync_file imported (temporary) into a binary semaphore
// the next submission waits on, else (no VK_KHR_external_semaphore_fd, not importable, the waits full) a CPU wait.
static void vid_sync(VidFrame *f) {
    if (f->sync_fd < 0) return;
    static int sem_ok = -1;
    static PFN_vkImportSemaphoreFdKHR import_fd;
    if (sem_ok < 0) {
        sem_ok = 0;
        if (g_vk.vid_sem_fd) {
            VkPhysicalDeviceExternalSemaphoreInfo si = VKI(PhysicalDeviceExternalSemaphoreInfo,
                                                        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);
            VkExternalSemaphoreProperties sp = VKI(ExternalSemaphoreProperties);
            vkGetPhysicalDeviceExternalSemaphoreProperties(g_vk.phys, &si, &sp);
            import_fd = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(g_vk.dev, "vkImportSemaphoreFdKHR");
            sem_ok = import_fd && (sp.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT);
        }
        LOG("[movie] DMA-BUF video: decode fences %s\n", sem_ok ? "waited on the GPU (sync_file semaphores)" : "waited on the CPU (poll, at most 100 ms)");
    }
    if (sem_ok) {
        VkSemaphore s;
        VkSemaphoreCreateInfo sci = VKI(SemaphoreCreateInfo);
        if (vkCreateSemaphore(g_vk.dev, &sci, NULL, &s) == VK_SUCCESS) {
            int nfd = fcntl(f->sync_fd, F_DUPFD_CLOEXEC, 0);
            VkImportSemaphoreFdInfoKHR ii = VKI(ImportSemaphoreFdInfoKHR, .semaphore = s,
                                             .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
                                             .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, .fd = nfd);
            VkResult r = nfd >= 0 ? import_fd(g_vk.dev, &ii) : VK_ERROR_TOO_MANY_OBJECTS;
            if (r != VK_SUCCESS && nfd >= 0) close(nfd);
            if (r == VK_SUCCESS && vk_submit_add_wait(s)) { defer((Dead){.sem = s}); return; }
            if (r != VK_SUCCESS) VID_LOG_ONCE(0, "[movie] DMA-BUF video: sync_file import failed (%d): a CPU wait\n", (int)r);
            else VID_LOG_ONCE(1, "[movie] DMA-BUF video: more decode fences than one submission waits on: a CPU wait\n");
            defer((Dead){.sem = s});  // (an unwaited temporary payload: destroyed with the rest)
        }
    }
    struct pollfd p = {.fd = f->sync_fd, .events = POLLIN};
    if (poll(&p, 1, 100) == 0) VID_LOG_ONCE(2, "[movie] DMA-BUF video: a decode fence still pending after 100 ms (frame drawn anyway)\n");
}
static void vid_upload(TexBackend *b, void *frame) {
    VidFrame *f = frame;
    if (atomic_load(&vid_dead) || !nv12_format_ok(b->format)) { vid_frame_free(f); return; }
    VidImport *im = vid_import(f);
    if (!im) { vid_frame_free(f); return; }
    vid_sync(f);
    uint32_t qf = g_vk.vid_foreign ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_EXTERNAL;
    if (!vk_convert_dmabuf(b, im->img, im->view, f->w, f->h, qf)) { vid_fail("the NV12 pass", 0); vid_frame_free(f); return; }
    if (!vid_frames++) LOG("[movie] DMA-BUF video: first frame imported (%ux%u, modifier %#llx, %s)\n", f->w, f->h,
                           (unsigned long long)f->modifier[0], g_vk.vid_foreign ? "foreign queue" : "external queue");
    defer((Dead){.fn = vid_frame_free, .arg = f});  // (released once this submission is done)
}

int renderer_upload_dmabuf(NvnTexture *t, uint32_t w, uint32_t h, const int fd[2], const uint32_t offset[2], const uint32_t pitch[2],
                           const uint64_t modifier[2], uint64_t key, int sync_fd, void (*release)(void *arg), void *arg) {
    if (!vid_env_on()) { VID_LOG_ONCE(3, "[movie] DMA-BUF video import off (NXGLUE_DEBUG_FEATURE=video_import=0)\n"); return -1; }
    if (!g_vk.dev) return 1;  // (no backend yet)
    if (!g_vk.dmabuf || !g_vk.vid_modifier) {
        VID_LOG_ONCE(4, "[movie] DMA-BUF video import unavailable: the device lacks %s\n",
                     !g_vk.dmabuf ? "VK_KHR_external_memory_fd / VK_EXT_external_memory_dma_buf" : "VK_EXT_image_drm_format_modifier");
        return -1;
    }
    if (atomic_load(&vid_dead)) return -1;
    if (!t || !fd || !offset || !pitch || !modifier || !release || w < 2 || h < 2 || fd[0] < 0 || fd[1] < 0) {
        VID_LOG_ONCE(5, "[movie] DMA-BUF video: a frame with invalid arguments declined\n");
        return -1;
    }
    if (!t->backend) return 1;
    if (!nv12_format_ok(vk_format(t->format))) return 1;
    if (!vid_mod_ok(VK_FORMAT_R8_UNORM, modifier[0], w, h) || !vid_mod_ok(VK_FORMAT_R8G8_UNORM, modifier[1], w / 2, h / 2)) return -1;
    VidFrame *f = calloc(1, sizeof *f);
    if (!f) return 1;
    f->fd[0] = f->fd[1] = f->sync_fd = -1;
    for (int i = 0; i < 2; i++) {
        struct stat st;
        f->fd[i] = fcntl(fd[i], F_DUPFD_CLOEXEC, 0);
        if (f->fd[i] < 0 || fstat(f->fd[i], &st) != 0) {
            for (int k = 0; k <= i; k++) if (f->fd[k] >= 0) close(f->fd[k]);
            free(f);
            return 1;
        }
        f->ino[i] = (uint64_t)st.st_ino;
        f->offset[i] = offset[i], f->pitch[i] = pitch[i], f->modifier[i] = modifier[i];
    }
    if (sync_fd >= 0 && (f->sync_fd = fcntl(sync_fd, F_DUPFD_CLOEXEC, 0)) < 0) {  // (no fd left: waited for here)
        struct pollfd p = {.fd = sync_fd, .events = POLLIN};
        poll(&p, 1, 100);
    }
    f->w = w, f->h = h, f->key = key, f->release = release, f->arg = arg;
    if (!rq_on()) vid_pending_set(t, f);
    else rq_upload(t, RQ_UPLOAD_DMABUF, f, w, h, 0, 0);
    return 0;
}

// The Vulkan device's DRM render node (VK_EXT_physical_device_drm), checked against the device file's numbers.
int renderer_render_node(char *out, size_t n) {
    if (!out || !n || !g_vk.vid_render) return -1;
    char p[64];
    snprintf(p, sizeof p, "/dev/dri/renderD%lld", (long long)g_vk.vid_render_minor);
    struct stat st;
    if (stat(p, &st) != 0 || !S_ISCHR(st.st_mode) || (int64_t)major(st.st_rdev) != g_vk.vid_render_major ||
        (int64_t)minor(st.st_rdev) != g_vk.vid_render_minor) return -1;
    if (strlen(p) + 1 > n) return -1;
    memcpy(out, p, strlen(p) + 1);
    return 0;
}
#else
static void pending_free(void *px, bool vid) { (void)vid; free(px); }
static void vid_upload(TexBackend *b, void *frame) { (void)b; free(frame); }
static void vid_pending_set(NvnTexture *t, void *f) { (void)t; free(f); }
int renderer_upload_dmabuf(NvnTexture *t, uint32_t w, uint32_t h, const int fd[2], const uint32_t offset[2], const uint32_t pitch[2],
                           const uint64_t modifier[2], uint64_t key, int sync_fd, void (*release)(void *arg), void *arg) {
    (void)t, (void)w, (void)h, (void)fd, (void)offset, (void)pitch, (void)modifier, (void)key, (void)sync_fd, (void)release, (void)arg;
    return -1;
}
int renderer_render_node(char *out, size_t n) { (void)out, (void)n; return -1; }
#endif

// ================================================================== views
#define VIEW_TAB 16384
typedef struct { TexBackend *b; uint64_t k1, k2; VkImageView view; } ViewEnt;
_Static_assert(VIEW_TAB <= 65536, "TexBackend.view_slot is 16-bit");
static ViewEnt view_tab[VIEW_TAB];

// Views may still be referenced by submitted or pending work: destroyed once that has completed.
void vk_views_forget(TexBackend *b) { views_forget(b); }
// (exec: a size change) the image is given up: its views and the image + memory deferred, the backend left empty
void vk_image_drop(TexBackend *b) {
    views_forget(b);
    defer((Dead){.img = b->image, .mem = b->mem});
    b->image = VK_NULL_HANDLE;
    b->mem = VK_NULL_HANDLE;
}
uint32_t vk_view_gen;  // bumped whenever a cached view may be destroyed (exec.c's per-frame texture memo)
static uint64_t stat_view_scans, stat_view_forgets;
static void view_drop(int i) { defer((Dead){.view = view_tab[i].view}); view_tab[i].b = NULL; view_tab[i].view = VK_NULL_HANDLE; }
// (R0) b's views from its own slot list (TexBackend.view_slot); the whole table (16384 entries, ~22 us on the Dragon)
// only when the list is not complete
static void views_forget(TexBackend *b) {
    vk_view_gen++;
    stat_view_forgets++;
    if (b->view_self == b && !b->view_over) {
        for (int k = 0; k < b->nview_slot; k++)
            if (view_tab[b->view_slot[k]].b == b) view_drop(b->view_slot[k]);
    } else {
        stat_view_scans++;
        for (int i = 0; i < VIEW_TAB; i++)
            if (view_tab[i].b == b) view_drop(i);
    }
    b->view_self = b, b->nview_slot = 0, b->view_over = false;
}
// slot now holds a view of b: listed on b (a slot listed on its old owner stays there; views_forget checks it)
static void view_note(TexBackend *b, uint32_t slot) {
    if (b->view_self != b) b->view_self = b, b->nview_slot = 0, b->view_over = true;   // (zeroed or copied: views may be unlisted)
    if (b->view_over) return;
    for (int k = 0; k < b->nview_slot; k++) if (b->view_slot[k] == slot) return;
    if (b->nview_slot < TEX_VIEW_SLOTS) b->view_slot[b->nview_slot++] = (uint16_t)slot;
    else b->view_over = true;
}

VkImageView vk_image_view(TexBackend *b, VkImageViewType type, VkFormat fmt, uint32_t lv0, uint32_t nlv, uint32_t ly0,
                          uint32_t nly, VkComponentMapping sw, VkImageAspectFlags aspect) {
    fmt = vk_view_format(b, fmt);  // (g_vk.lean_usage: only the listed formats)
    uint64_t k1 = (uint64_t)type | (uint64_t)fmt << 8 | (uint64_t)lv0 << 40 | (uint64_t)nlv << 48 | (uint64_t)aspect << 56;
    uint64_t k2 = (uint64_t)ly0 | (uint64_t)nly << 16 | (uint64_t)sw.r << 32 | (uint64_t)sw.g << 40 | (uint64_t)sw.b << 48 | (uint64_t)sw.a << 56;
    uint64_t h = ((uint64_t)(uintptr_t)b * 0x9E3779B97F4A7C15ull) ^ (k1 * 0xC2B2AE3D27D4EB4Full) ^ (k2 * 0x165667B19E3779F9ull);
    uint32_t slot = (uint32_t)(h ^ (h >> 32)) & (VIEW_TAB - 1);
    for (int probe = 0; probe < 16; probe++, slot = (slot + 1) & (VIEW_TAB - 1)) {
        ViewEnt *e = &view_tab[slot];
        if (e->b == b && e->k1 == k1 && e->k2 == k2) return e->view;
        if (!e->b) break;
    }
    extern uint64_t prof_views_created, prof_stencil_views;
    prof_views_created++;
    if (aspect == VK_IMAGE_ASPECT_STENCIL_BIT && (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && prof_stencil_views++ < 4)
        LOG("[vk] stencil view of a depth / stencil image: fmt %d, type %d, levels %u+%u layers %u+%u\n", fmt, type, lv0, nlv, ly0, nly);
    VkImageViewCreateInfo vi = VKI(ImageViewCreateInfo, .image = b->image, .viewType = type,
                                .format = fmt, .components = sw, .subresourceRange = {aspect, lv0, nlv, ly0, nly});
    // a storage image's views in a format that can't be stored to (its sRGB twin): without STORAGE usage
    VkImageViewUsageCreateInfo vu = VKI(ImageViewUsageCreateInfo, .usage = b->usage & ~VK_IMAGE_USAGE_STORAGE_BIT);
    if ((b->usage & VK_IMAGE_USAGE_STORAGE_BIT) && fmt != b->format && !format_supports(fmt, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) vi.pNext = &vu;
    VkImageView v;
    if (vkCreateImageView(g_vk.dev, &vi, NULL, &v) != VK_SUCCESS) {
        static int nfail;
        if (nfail++ < 20) LOG("[vk] view failed: type %d fmt %d (image fmt %d) levels %u+%u layers %u+%u\n", type, fmt, b->format, lv0, nlv, ly0, nly);
        return VK_NULL_HANDLE;
    }
    ViewEnt *e = &view_tab[slot];
    if (e->b) { defer((Dead){.view = e->view}); vk_view_gen++; gfxhost__lim_count(GFXHOST_LIM_VIEW_EVICT); }  // evict (16 probes taken)
    *e = (ViewEnt){b, k1, k2, v};
    view_note(b, slot);
    return v;
}

static VkImageViewType view_type_for(int textype) {
    switch (textype) {
    case TEXTYPE_1D: return VK_IMAGE_VIEW_TYPE_1D;
    case TEXTYPE_3D: return VK_IMAGE_VIEW_TYPE_3D;
    case TEXTYPE_CUBE: return VK_IMAGE_VIEW_TYPE_CUBE;
    case TEXTYPE_2D_ARRAY: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case TEXTYPE_CUBE_ARRAY: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case TEXTYPE_1D_ARRAY: return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    default: return VK_IMAGE_VIEW_TYPE_2D;
    }
}

static const VkComponentMapping IDENTITY = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                                            VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY};

// Format views of a VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT image must stay in the image format's compatibility class:
// ordinary colour formats of the same texel size, a compressed format only with its own class (BCn / ASTC block size:
// unorm, snorm and sRGB twins). Anything else is invalid usage (the Metal side aborted on it: a texture pool slot whose
// texture was finalized and the address reused by another format, runtime/nvn/objects.c).
static int vk_color_bytes(VkFormat f) {  // texel size of an ordinary colour format, 0 = not one
    switch (f) {
    case VK_FORMAT_R8_UNORM: case VK_FORMAT_R8_SNORM: case VK_FORMAT_R8_UINT: case VK_FORMAT_R8_SINT: case VK_FORMAT_R8_SRGB:
        return 1;
    case VK_FORMAT_R16_UNORM: case VK_FORMAT_R16_SNORM: case VK_FORMAT_R16_UINT: case VK_FORMAT_R16_SINT:
    case VK_FORMAT_R16_SFLOAT: case VK_FORMAT_R8G8_UNORM: case VK_FORMAT_R8G8_SNORM: case VK_FORMAT_R8G8_UINT:
    case VK_FORMAT_R8G8_SINT: case VK_FORMAT_R8G8_SRGB: case VK_FORMAT_R4G4B4A4_UNORM_PACK16: case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
    case VK_FORMAT_R5G6B5_UNORM_PACK16: case VK_FORMAT_B5G6R5_UNORM_PACK16: case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
    case VK_FORMAT_B5G5R5A1_UNORM_PACK16: case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
        return 2;
    case VK_FORMAT_R32_UINT: case VK_FORMAT_R32_SINT: case VK_FORMAT_R32_SFLOAT: case VK_FORMAT_R16G16_UNORM:
    case VK_FORMAT_R16G16_SNORM: case VK_FORMAT_R16G16_UINT: case VK_FORMAT_R16G16_SINT: case VK_FORMAT_R16G16_SFLOAT:
    case VK_FORMAT_R8G8B8A8_UNORM: case VK_FORMAT_R8G8B8A8_SNORM: case VK_FORMAT_R8G8B8A8_UINT: case VK_FORMAT_R8G8B8A8_SINT:
    case VK_FORMAT_R8G8B8A8_SRGB: case VK_FORMAT_B8G8R8A8_UNORM: case VK_FORMAT_B8G8R8A8_SRGB:
    case VK_FORMAT_A8B8G8R8_UNORM_PACK32: case VK_FORMAT_A8B8G8R8_SRGB_PACK32: case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    case VK_FORMAT_A2B10G10R10_UINT_PACK32: case VK_FORMAT_A2R10G10B10_UNORM_PACK32: case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
    case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
        return 4;
    case VK_FORMAT_R32G32_UINT: case VK_FORMAT_R32G32_SINT: case VK_FORMAT_R32G32_SFLOAT: case VK_FORMAT_R16G16B16A16_UNORM:
    case VK_FORMAT_R16G16B16A16_SNORM: case VK_FORMAT_R16G16B16A16_UINT: case VK_FORMAT_R16G16B16A16_SINT:
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return 8;
    case VK_FORMAT_R32G32B32A32_UINT: case VK_FORMAT_R32G32B32A32_SINT: case VK_FORMAT_R32G32B32A32_SFLOAT:
        return 16;
    default:
        return 0;
    }
}
static int vk_block_class(VkFormat f) {  // compressed formats: one id per compatibility class, 0 = not compressed
    if (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK) return 1 + (f - VK_FORMAT_BC1_RGB_UNORM_BLOCK) / 2;
    if (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK) return 100 + (f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) / 2;
    return 0;
}
static bool vk_view_compatible(VkFormat image, VkFormat view) {
    if (image == view) return true;
    int ib = vk_color_bytes(image), vb = vk_color_bytes(view);
    if (ib || vb) return ib == vb;
    int ic = vk_block_class(image);
    return ic && ic == vk_block_class(view);
}

// The levels and layers a view names on image b (v NULL: the whole image), clamped to the image: the subresource
// range vk_view's sampled views get (before the type conversions). exec.c's feedback snapshots copy these.
void vk_view_range(const TexBackend *b, const NvnTextureView *v, uint32_t *lv0_, uint32_t *nlv_, uint32_t *ly0_, uint32_t *nly_) {
    uint32_t lv0 = v && (v->setmask & 1) ? v->base_level : 0;
    uint32_t nlv = v && (v->setmask & 1) && v->num_levels ? v->num_levels : b->levels - (lv0 < b->levels ? lv0 : 0);
    uint32_t ly0 = v && (v->setmask & 2) ? v->min_layer : 0;
    uint32_t nly = v && (v->setmask & 2) && v->num_layers ? v->num_layers : b->layers - (ly0 < b->layers ? ly0 : 0);
    if (lv0 >= b->levels) lv0 = b->levels - 1;
    if (lv0 + nlv > b->levels) nlv = b->levels - lv0;
    if (ly0 >= b->layers) ly0 = b->layers - 1;
    if (ly0 + nly > b->layers) nly = b->layers - ly0;
    *lv0_ = lv0; *nlv_ = nlv; *ly0_ = ly0; *nly_ = nly;
}

// bytes per texel of a render-target format (statistics: exec.c's feedback snapshot bytes); 4 when not known
uint32_t vk_texel_bytes(VkFormat f) {
    int n = vk_color_bytes(f);
    if (n) return (uint32_t)n;
    switch (f) {
    case VK_FORMAT_D16_UNORM: return 2;
    case VK_FORMAT_D16_UNORM_S8_UINT: return 3;
    case VK_FORMAT_D32_SFLOAT_S8_UINT: return 5;
    default: return 4;
    }
}

// imageCubeArray (vk_setup.c enables it where the device has it): a samplerCubeArray slot can take a cube array view
static bool cube_array_ok(void) {
    static int ok = -1;
    if (ok < 0) { VkPhysicalDeviceFeatures f; vkGetPhysicalDeviceFeatures(g_vk.phys, &f); ok = f.imageCubeArray != 0; }
    return ok;
}

// render: attachment view (one level, one layer). Otherwise a sampled view of type want_textype (TEXTYPE_*),
// with the NVN component swizzle, converting between compatible types the way renderer.m does. A sampled view of a
// depth / stencil image reads its depth aspect, or with stencil (a translator stencil slot, ShaderTexture.stencil:
// a usampler) its stencil aspect - the image's own format with only that aspect (no swizzle).
VkImageView vk_view(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype) {
    return vk_view_aspect(t, v, has_view, render, want_textype, false);
}
VkImageView vk_view_aspect(NvnTexture *t, const NvnTextureView *v, bool has_view, bool render, int want_textype, bool stencil) {
    if (unwritten_log_n() && !render) unwritten_note(t, tex_backend(t), "sampled view before any GPU write", __builtin_return_address(0));
    TexBackend *b = vk_tex(t, render);
    if (!has_view) v = NULL;
    VkFormat fmt = b->format;
    if (v && (v->setmask & 4) && !(b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))) {
        VkFormat vf = fmt_of(v->format).vf, own = vk_format(t->format);
        if (b->dec.kind && b->dec.kind != TEXDEC_ASTC) {
            // A decoded BC image: a view in the same BC kind and signedness takes that format's decoded twin (the
            // sRGB view of BC1, BC1 RGB of BC1 RGBA). Any other view reinterprets blocks the GPU doesn't have - a
            // non-BC format over them (RG32UI), another BC kind of the same block size (BC3 over BC7) or the other
            // signedness (BC4 / BC5 UNORM over SNORM: R8 bytes read as the other sign are garbage, BC6H UF over SF):
            // the image's own decoded format instead, counted and logged
            TexDec vd;
            bool bcv = texdec_bc_for(v->format, vf == VK_FORMAT_BC5_UNORM_BLOCK, &vd);
            vd.astc4 = bcv && b->dec.astc4;  // (a transcoded image: its views are ASTC 4x4 too)
            if (bcv && vd.kind == b->dec.kind && vd.sgn == b->dec.sgn) vf = texdec_vk(&vd);
            else if (v->format != t->format) {
                vf = b->format;
                vk_dec_counts.view_own++;
                static int nlog;
                if (nlog++ < 8)
                    LOG("[vk] decoded %s%s texture %ux%u nvn %#x viewed as nvn %#x (%s): its own decoded format (vk %d) "
                        "instead%s\n", texdec_name(&b->dec), b->dec.sgn ? " signed" : "", t->width, t->height, t->format,
                        v->format, !bcv ? "not a BC format" : vd.kind != b->dec.kind ? "another BC kind" : "the other signedness",
                        b->format, nlog == 8 ? " (further ones not logged)" : "");
            } else vf = b->format;
            own = b->format;
        }
        if (own == b->format && vf != fmt) {  // (fallback images keep their own format)
            if (vk_view_compatible(fmt, vf)) fmt = vf;
            else {
                static int nlog;
                if (!nlog++)
                    LOG("[vk] texture %ux%u fmt %#x (vk %d) can't be viewed as nvn %#x (vk %d): its own format instead "
                        "(logged once)\n", t->width, t->height, t->format, b->format, v->format, vf);
            }
        }
    }
    uint32_t lv0, nlv, ly0, nly;
    vk_view_range(b, v, &lv0, &nlv, &ly0, &nly);
    if (render) {
        if (b->base_type == VK_IMAGE_VIEW_TYPE_3D) {  // one slice: the view's first layer (the slice index for 3D)
            uint32_t d = b->depth >> lv0, z = v && (v->setmask & 2) ? v->min_layer : 0;
            if (!d) d = 1;
            if (z >= d) z = d - 1;
            if (!b->slice_views) {
                static int nlog;
                if (!nlog++) LOG("[vk] 3D texture %ux%ux%u fmt %#x as a render target: its image takes no slice views (logged once)\n",
                                 t->width, t->height, t->depth, t->format);
                return VK_NULL_HANDLE;
            }
            return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, fmt, lv0, 1, z, 1, IDENTITY, b->aspect);
        }
        return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, fmt, lv0, 1, ly0, 1, IDENTITY, b->aspect);
    }
    VkImageAspectFlags aspect = b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : b->aspect;
    if (stencil) {
        if (b->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) aspect = VK_IMAGE_ASPECT_STENCIL_BIT;
        else {
            static int nlog;
            if (!nlog++)
                LOG("[vk] stencil slot on a %ux%u nvn fmt %#x texture whose image (vk fmt %d, aspect %#x) has no stencil: its "
                    "own view instead (logged once)\n", t->width, t->height, t->format, b->format, b->aspect);
        }
    }
    VkComponentMapping sw = IDENTITY;
    if (!(b->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) && b->samples == 1) {
        const uint8_t *s = v && (v->setmask & 8) ? v->swizzle : t->swizzle;
        uint8_t c[4];
        for (int i = 0; i < 4; i++) c[i] = s[i] <= 5 ? s[i] : (uint8_t)(2 + i);
        if (c[0] || c[1] || c[2] || c[3]) {  // never set: identity
            if (fmt_of(t->format).alpha_one)
                for (int i = 0; i < 4; i++) if (c[i] == 5) c[i] = 1;
            // NVN swizzle 0 zero, 1 one, 2..5 r,g,b,a == VkComponentSwizzle - 1
            sw = (VkComponentMapping){(VkComponentSwizzle)(c[0] + 1), (VkComponentSwizzle)(c[1] + 1), (VkComponentSwizzle)(c[2] + 1),
                                      (VkComponentSwizzle)(c[3] + 1)};
        } else if (fmt_of(t->format).alpha_one) {
            sw.a = VK_COMPONENT_SWIZZLE_ONE;
        }
    }
    VkImageViewType want = view_type_for(want_textype);
    VkImageViewType have = b->base_type;
    // a multisample slot (sampler2DMS: TLDS info 6) reads a multisample image's own samples, one level and layer; any
    // other image there gets the multisample dummy (a sampler2DMS needs a multisample view)
    if (want_textype == TEXTYPE_2D_MS)
        return b->samples > 1 && have != VK_IMAGE_VIEW_TYPE_3D ? vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, fmt, 0, 1, ly0, 1, sw, aspect)
                                                                : vk_dummy_view(TEXTYPE_2D_MS);
    if (b->samples > 1) return vk_dummy_view(want_textype);  // multisampled images can't be sampled as 2D
    if (want == have) {
        if (have == VK_IMAGE_VIEW_TYPE_CUBE) nly = 6;
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, nly, sw, aspect);
    }
    if (want == VK_IMAGE_VIEW_TYPE_2D && (have == VK_IMAGE_VIEW_TYPE_2D_ARRAY || have == VK_IMAGE_VIEW_TYPE_CUBE))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, 1, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_2D_ARRAY && (have == VK_IMAGE_VIEW_TYPE_2D || have == VK_IMAGE_VIEW_TYPE_CUBE))
        return vk_image_view(b, want, fmt, lv0, nlv, ly0, have == VK_IMAGE_VIEW_TYPE_CUBE ? nly : 1, sw, aspect);
    if (want == VK_IMAGE_VIEW_TYPE_CUBE && have == VK_IMAGE_VIEW_TYPE_2D_ARRAY && b->layers >= 6 && b->width == b->height)
        return vk_image_view(b, want, fmt, lv0, nlv, ly0 + 6 <= b->layers ? ly0 : 0, 6, sw, aspect);
    // a samplerCubeArray slot on a cube map (or a square 2D array of whole cubes): a cube array view of its faces, one
    // cube for a cube map. Needs imageCubeArray (the dummy otherwise, as before).
    if (want == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY && (have == VK_IMAGE_VIEW_TYPE_CUBE || have == VK_IMAGE_VIEW_TYPE_2D_ARRAY) &&
        b->layers >= 6 && b->width == b->height && cube_array_ok()) {
        uint32_t l0 = ly0 + 6 <= b->layers ? ly0 : 0;
        uint32_t n = have == VK_IMAGE_VIEW_TYPE_CUBE ? 6 : (nly < 6 || l0 + nly > b->layers ? (b->layers - l0) : nly) / 6 * 6;
        return vk_image_view(b, want, fmt, lv0, nlv, l0, n, sw, aspect);
    }
    if (want == VK_IMAGE_VIEW_TYPE_1D_ARRAY && have == VK_IMAGE_VIEW_TYPE_1D)
        return vk_image_view(b, want, fmt, lv0, nlv, 0, 1, sw, aspect);
    static int nlog;
    if (nlog++ < 30) LOG("[tex] type mismatch: want %d have %d (%ux%ux%u target %u fmt %#x layers %u)\n", want, have, t->width,
                         t->height, t->depth, t->target, t->format, b->layers);
    return vk_dummy_view(want_textype);
}

// SUST.B: a storage view of one level of t (exec.c image_info). The view's format as vk_view gives it (an NVN texture
// view's, when compatible); its type textype (TEXTYPE_1D / _1D_ARRAY / _2D / _2D_ARRAY / _3D), from the image's as
// vk_view converts; identity swizzle (storage views have no other). Not for depth / stencil, multisampled,
// integer-format (the shader stores float) images, nor formats the device can't store to (sRGB): VK_NULL_HANDLE, *why
// says which. A resolution-scaled texture (the store's coordinates are the game's texels): at exactly 1x its own image;
// otherwise, in a compute dispatch, its game-size side image (storage_side.h: blitted in now, back at
// vk_storage_sides_finish); in a graphics stage none. The texture is GPU-owned from here.
// ---- storage side images (storage_side.h)
#define SSIDE_MAX 16
static struct { TexBackend *b, *s; uint32_t level, ly0, nly; SsideRect r; bool linear; } sside_q[SSIDE_MAX];
static int sside_n;
static uint64_t stat_side_made, stat_side_binds;
static void side_drop(TexBackend *b) {
    for (int i = 0; i < sside_n; i++)
        if (sside_q[i].b == b) sside_q[i--] = sside_q[--sside_n];   // (its blit back: dropped with the image)
    TexBackend *s = b->side;
    b->side = NULL;
    destroy_image(s);
    tb_free(s);
}
static bool fmt_blits(VkFormat f, bool *linear) {
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(g_vk.phys, f, &fp);
    VkFormatFeatureFlags ft = fp.optimalTilingFeatures;
    *linear = (ft & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    return (ft & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (ft & VK_FORMAT_FEATURE_BLIT_DST_BIT);
}
// b's side image: game size (b->gw x b->gh, the guest size it was made for), its format (any compatible view), layers
// and levels (as many as the game size has)
static TexBackend *side_get(NvnTexture *t, TexBackend *b, const char **why) {
    if (b->side) return b->side;
    bool linear;
    if (b->base_type != VK_IMAGE_VIEW_TYPE_2D && b->base_type != VK_IMAGE_VIEW_TYPE_2D_ARRAY) { *why = "resolution-scaled texture that isn't 2D"; return NULL; }
    if (!fmt_blits(b->format, &linear)) { *why = "resolution-scaled texture whose format can't be blitted"; return NULL; }
    if (!format_supports(b->format, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) { *why = "resolution-scaled texture whose format can't be stored to"; return NULL; }
    uint32_t gw = b->gw ? b->gw : t->width, gh = b->gh ? b->gh : t->height, nl = 1;
    if (!gw || !gh) { *why = "resolution-scaled texture of no size"; return NULL; }
    while (nl < b->levels && ((gw >> nl) || (gh >> nl))) nl++;
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, .imageType = VK_IMAGE_TYPE_2D,
                            .format = b->format, .extent = {gw, gh, 1}, .mipLevels = nl, .arrayLayers = b->layers,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    TexBackend *s = tb_alloc();
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &s->image, &s->mem, NULL) != VK_SUCCESS) {
        tb_free(s);
        *why = "resolution-scaled texture: side image creation failed";
        return NULL;
    }
    vk_image_init_layout(vk_upload_cmd(), s->image, VK_IMAGE_ASPECT_COLOR_BIT);
    s->format = b->format, s->base_type = b->base_type, s->aspect = VK_IMAGE_ASPECT_COLOR_BIT, s->usage = ci.usage;
    s->width = gw, s->height = gh, s->depth = 1, s->layers = b->layers, s->levels = nl, s->samples = 1;
    s->gpu_owned = s->defined = true;
    s->sx = s->sy = s->ax = s->ay = 1;
    b->side = s;
    if (stat_side_made++ < 8)
        LOG("[vk] storage image: resolution-scaled texture fmt %#x %ux%u (image %ux%u, contents scale %.3fx%.3f): compute stores "
            "go through a %ux%u side image\n", t->format, gw, gh, b->width, b->height, b->sx, b->sy, gw, gh);
    return s;
}
// a side image bound for this dispatch: the contents blitted in (a store may write part of it; a load reads it), the
// blit back queued for vk_storage_sides_finish. false: no room (16 a dispatch).
static bool side_bind(TexBackend *b, TexBackend *s, uint32_t lv, uint32_t ly0, uint32_t nly) {
    for (int i = 0; i < sside_n; i++)
        if (sside_q[i].b == b && sside_q[i].level == lv && sside_q[i].ly0 == ly0 && sside_q[i].nly == nly) return true;
    if (sside_n == SSIDE_MAX) return false;
    float sx = b->sx > 0 ? b->sx : b->ax, sy = b->sy > 0 ? b->sy : b->ay;
    SsideRect r = sside_rect(s->width, s->height, b->width, b->height, lv, sx, sy);
    bool linear;
    fmt_blits(b->format, &linear);
    VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, ly0, nly}, .srcOffsets = {{0, 0, 0}, {r.img_w, r.img_h, 1}},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, lv, ly0, nly}, .dstOffsets = {{0, 0, 0}, {r.side_w, r.side_h, 1}}};
    rec_CmdBlitImage(vk_cmd(), b->image, VK_IMAGE_LAYOUT_GENERAL, s->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl,
                     linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    sside_q[sside_n++] = (typeof(sside_q[0])){b, s, lv, ly0, nly, r, linear};
    stat_side_binds++;
    return true;
}
int vk_storage_sides_pending(void) { return sside_n; }
void vk_storage_sides_finish(VkCommandBuffer cb) {
    if (!sside_n) return;
    BAR_FULL(cb, B_D4D);   // (the dispatch's stores, before the blits read them)
    for (int i = 0; i < sside_n; i++) {
        const SsideRect *r = &sside_q[i].r;
        VkImageBlit bl = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, sside_q[i].level, sside_q[i].ly0, sside_q[i].nly},
                          .srcOffsets = {{0, 0, 0}, {r->side_w, r->side_h, 1}},
                          .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, sside_q[i].level, sside_q[i].ly0, sside_q[i].nly},
                          .dstOffsets = {{0, 0, 0}, {r->img_w, r->img_h, 1}}};
        rec_CmdBlitImage(cb, sside_q[i].s->image, VK_IMAGE_LAYOUT_GENERAL, sside_q[i].b->image, VK_IMAGE_LAYOUT_GENERAL, 1, &bl,
                         sside_q[i].linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
    }
    BAR_FULL(cb, B_D4D);   // (what follows reads the scaled contents)
    sside_n = 0;
}

// row (vk.h): a shader whose stores address the scaled image itself (ShaderImage.scaled, translate.c sust_classify)
static uint64_t stat_scaled_direct;
VkImageView vk_storage_view(NvnTexture *t, const NvnTextureView *v, bool has_view, int textype, bool compute, const char **why,
                            float row[4]) {
    t->storage_wanted = true;  // (tex_backend: the safety net, for a texture made without NVN_TEXTURE_FLAGS_IMAGE)
    TexBackend *b = vk_tex(t, false);  // (contents uploaded first: a store can write part of them)
    if (!has_view) v = NULL;
    *why = NULL;
    if (b->aspect != VK_IMAGE_ASPECT_COLOR_BIT) { *why = "depth / stencil texture"; return VK_NULL_HANDLE; }
    if (b->samples > 1) { *why = "multisampled texture"; return VK_NULL_HANDLE; }
    if (row) row[0] = row[1] = 1, row[2] = (float)t->width, row[3] = (float)t->height;
    int path = sside_path(b->scalable, b->sx, b->sy, b->ax, b->ay, compute);
    { extern bool g_debug_frame; if (g_debug_frame)   // (prop/gfx-host/scale-diag: diagnostic only)
        LOG("[scale] storage %s tex guest %ux%u img %ux%u fmt %#x scalable %d s %.3f %.3f path %d\n", compute ? "compute" : "gfx",
            t->width, t->height, b->width, b->height, t->format, b->scalable, b->sx, b->sy, path); }
    // (scale-role 12-06, debug check) a screen-sized storage image (frame-shaped, >= 40 % of the game size) left unscaled
    // while the frame is scaled: a compute pass writing the scene at guest size. Logged as [scale-check] FAIL (every one in
    // a debug frame, the first 8 otherwise); work/scale-census/analyze.py --check fails on it.
    if (!b->scalable && (g_al_x != 1 || g_al_y != 1) && renderer_texture_frame_shaped(t)) {
        extern bool g_debug_frame;
        static uint64_t nfail;
        uint32_t gw = 0, gh = 0;
        if (gfxhost__gs_game_wh(&gw, &gh) && (uint64_t)t->width * t->height * 5 >= (uint64_t)gw * gh * 2 && (g_debug_frame || nfail < 8)) {
            nfail++;
            LOG("[scale-check] FAIL storage %s tex guest %ux%u (game %ux%u) img %ux%u fmt %#x unscaled at scale %.3f %.3f\n",
                compute ? "compute" : "gfx", t->width, t->height, gw, gh, b->width, b->height, t->format, g_al_x, g_al_y);
        }
    }
    // (a classified shader in a compute dispatch: its own scaled image, no side image and no blits)
    bool scaled_direct = path == SSIDE_SIDE && row && (b->usage & VK_IMAGE_USAGE_STORAGE_BIT) &&
                         (b->base_type == VK_IMAGE_VIEW_TYPE_2D || b->base_type == VK_IMAGE_VIEW_TYPE_2D_ARRAY);
    if (scaled_direct) path = SSIDE_DIRECT;
    if (path == SSIDE_NONE) { *why = "resolution-scaled texture (a graphics stage's store)"; return VK_NULL_HANDLE; }
    if (path == SSIDE_DIRECT && !(b->usage & VK_IMAGE_USAGE_STORAGE_BIT)) { *why = "image without storage usage (its format can't be stored to)"; return VK_NULL_HANDLE; }
    VkFormat fmt = b->format;
    if (v && (v->setmask & 4)) {
        VkFormat vf = fmt_of(v->format).vf;
        if (vk_format(t->format) == b->format && vf != fmt && vk_view_compatible(fmt, vf)) fmt = vf;
    }
    fmt = vk_view_format(b, fmt);
    if (format_int_class(fmt)) { *why = "integer format (the shader stores float)"; return VK_NULL_HANDLE; }
    if (!format_supports(fmt, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) { *why = "view format the device can't store to (sRGB?)"; return VK_NULL_HANDLE; }
    TexBackend *vb = b;   // (the image the view is of: b, or its side image)
    if (path == SSIDE_SIDE && !(vb = side_get(t, b, why))) return VK_NULL_HANDLE;
    uint32_t lv0 = v && (v->setmask & 1) ? v->base_level : 0;
    uint32_t ly0 = v && (v->setmask & 2) ? v->min_layer : 0;
    uint32_t nly = v && (v->setmask & 2) && v->num_layers ? v->num_layers : b->layers - (ly0 < b->layers ? ly0 : 0);
    if (lv0 >= vb->levels) lv0 = vb->levels - 1;
    if (ly0 >= b->layers) ly0 = b->layers - 1;
    if (ly0 + nly > b->layers) nly = b->layers - ly0;
    if (scaled_direct) {
        uint32_t gw = (b->gw ? b->gw : t->width) >> lv0, gh = (b->gh ? b->gh : t->height) >> lv0;
        row[0] = b->sx > 0 ? b->sx : b->ax, row[1] = b->sy > 0 ? b->sy : b->ay, row[2] = (float)(gw ? gw : 1), row[3] = (float)(gh ? gh : 1);
        if (stat_scaled_direct++ < 8)
            LOG("[vk] storage image: resolution-scaled texture fmt %#x %ux%u (image %ux%u, contents scale %.3fx%.3f): the shader "
                "stores into the scaled image directly (no side image)\n", t->format, t->width, t->height, b->width, b->height, row[0], row[1]);
    }
    VkImageViewType want = view_type_for(textype), have = b->base_type;
    bool layered = have == VK_IMAGE_VIEW_TYPE_2D_ARRAY || have == VK_IMAGE_VIEW_TYPE_CUBE || have == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    VkImageView r = VK_NULL_HANDLE;
    if (want == have && want != VK_IMAGE_VIEW_TYPE_CUBE && want != VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)
        r = vk_image_view(vb, want, fmt, lv0, 1, want == VK_IMAGE_VIEW_TYPE_3D ? 0 : ly0, want == VK_IMAGE_VIEW_TYPE_3D ? 1 : nly, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    else if (want == VK_IMAGE_VIEW_TYPE_2D && layered)
        r = vk_image_view(vb, want, fmt, lv0, 1, ly0, 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    else if (want == VK_IMAGE_VIEW_TYPE_2D_ARRAY && (have == VK_IMAGE_VIEW_TYPE_2D || layered))
        r = vk_image_view(vb, want, fmt, lv0, 1, ly0, have == VK_IMAGE_VIEW_TYPE_2D ? 1 : nly, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    else if ((want == VK_IMAGE_VIEW_TYPE_1D_ARRAY && have == VK_IMAGE_VIEW_TYPE_1D) || (want == VK_IMAGE_VIEW_TYPE_1D && have == VK_IMAGE_VIEW_TYPE_1D_ARRAY))
        r = vk_image_view(vb, want, fmt, lv0, 1, ly0, want == VK_IMAGE_VIEW_TYPE_1D ? 1 : nly, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    else { *why = "image type the shader's doesn't match"; return VK_NULL_HANDLE; }
    if (!r) { *why = "view creation failed"; return VK_NULL_HANDLE; }
    if (vb != b && !side_bind(b, vb, lv0, want == VK_IMAGE_VIEW_TYPE_3D ? 0 : ly0, want == VK_IMAGE_VIEW_TYPE_2D && layered ? 1 : nly)) {
        *why = "resolution-scaled texture: too many side images in one dispatch";
        return VK_NULL_HANDLE;
    }
    renderer_mark_gpu_owned(t);
    return r;
}

// 1x1 RGBA8 storage images for storage slots with nothing usable bound, per type (the store's bounds check: only
// texel 0 is written, and nothing reads it)
VkImageView vk_dummy_storage_view(int textype) {
    static TexBackend dummies[10];
    static VkImageView views[10];
    if (textype != TEXTYPE_1D && textype != TEXTYPE_1D_ARRAY && textype != TEXTYPE_3D && textype != TEXTYPE_2D_ARRAY) textype = TEXTYPE_2D;
    if (views[textype]) return views[textype];
    TexBackend *b = &dummies[textype];
    VkImageViewType vt = view_type_for(textype);
    VkImageCreateInfo ci = VKI(ImageCreateInfo,
                            .imageType = vt == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D
                                       : vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = 1,
                            .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_STORAGE_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL));
    vk_image_init_layout(vk_upload_cmd(), b->image, VK_IMAGE_ASPECT_COLOR_BIT);
    b->format = VK_FORMAT_R8G8B8A8_UNORM;
    b->usage = ci.usage;
    b->levels = b->layers = b->samples = 1;
    views[textype] = vk_image_view(b, vt, b->format, 0, 1, 0, 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    return views[textype];
}

// 1x1 black textures for unbound slots, per type (TEXTYPE_2D_MS: 4 samples, a count every device supports for sampled
// RGBA8 images: sampledImageColorSampleCounts includes 1 and 4)
VkImageView vk_dummy_view(int textype) {
    static TexBackend dummies[10];
    static VkImageView views[10];
    if (textype < 0 || textype >= 10) textype = TEXTYPE_2D;
    if (views[textype]) return views[textype];
    TexBackend *b = &dummies[textype];
    VkImageViewType vt = view_type_for(textype);
    bool cube = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                            .imageType = vt == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D
                                       : vt == VK_IMAGE_VIEW_TYPE_1D || vt == VK_IMAGE_VIEW_TYPE_1D_ARRAY ? VK_IMAGE_TYPE_1D : VK_IMAGE_TYPE_2D,
                            .format = VK_FORMAT_R8G8B8A8_UNORM, .extent = {1, 1, 1}, .mipLevels = 1, .arrayLayers = cube ? 6 : 1,
                            .samples = textype == TEXTYPE_2D_MS ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    VK_CHECK(vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL));
    b->samples = textype == TEXTYPE_2D_MS ? 4 : 1;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, VK_IMAGE_ASPECT_COLOR_BIT);
    VkClearColorValue zero = {{0, 0, 0, 0}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, cube ? 6 : 1};
    rec_CmdClearColorImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    b->format = VK_FORMAT_R8G8B8A8_UNORM;
    b->levels = 1;
    b->layers = cube ? 6 : 1;
    views[textype] = vk_image_view(b, vt, b->format, 0, 1, 0, cube ? 6 : 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
    return views[textype];
}

// Depth compare (sampler*Shadow) needs a view whose format has SAMPLED_IMAGE_DEPTH_COMPARISON: the RGBA8 dummy above
// has not (VUID-vkCmdDrawIndexed-None-06479). Shadow slots with nothing usable bound get a 1x1 depth image instead,
// cleared to 1.0: the farthest depth, so a less / less-equal compare reads it as lit (no shadow), as an empty shadow
// map would. D32_SFLOAT where it can be compared, else D16_UNORM. 3D (no shadow form) and 1D (depth 1D images are not
// required) types keep the colour dummy.
bool vk_format_depth_compare(VkFormat f) {
    static VkFormat fs[16];
    static int8_t ok[16];
    static int n;
    for (int i = 0; i < n; i++) if (fs[i] == f) return ok[i];
    VkFormatProperties3 p3 = VKI(FormatProperties3);
    VkFormatProperties2 p2 = VKI(FormatProperties2, .pNext = g_vk.format_props3 ? &p3 : NULL);
    vkGetPhysicalDeviceFormatProperties2(g_vk.phys, f, &p2);
    // (r24) without VK_KHR_format_feature_flags2 (a 1.2 device): a depth format that can be sampled can be compared,
    // as the bit's definition says for the drivers before it
    bool r = g_vk.format_props3 ? (p3.optimalTilingFeatures & VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_DEPTH_COMPARISON_BIT) != 0
                                : (p2.formatProperties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
    if (n < 16) { fs[n] = f; ok[n++] = r; }
    return r;
}

// t's sampled image can be read with a depth compare (a depth image of a comparable format)
bool vk_tex_depth_compare(NvnTexture *t) {
    TexBackend *b = t ? (TexBackend *)t->backend : NULL;
    return b && (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) && vk_format_depth_compare(b->format);
}

// ---- Depth twins (NXGLUE_DEBUG_FEATURE=depth_twin=0: off). A depth-compare (shadow) sampler may read a colour texture: the console
// compares its red channel like a depth value (BotW's volumetric sun-light mask reads the sun cascades' 448x448x3
// R16 copy that way). Vulkan compares depth formats only (VUID-vkCmdDraw-None-06479), and the slot used to get a 1x1
// depth dummy at 1.0: every sample lit, the full sun in-scatter indoors. Such an image now gets a depth twin with the
// same bits (R16_UNORM -> D16_UNORM, R32_SFLOAT -> D32_SFLOAT; every level and layer), filled through a buffer copy
// outside any render pass: in the upload command buffer when a shadow slot first reads it (the contents as the
// submission begins: at most one frame old), then after every pass that draws into it (vk_depth_twin_pass_end). Other
// writes (copies, storage stores, clears outside a pass) reach the twin at its next pass; none are known to happen.
typedef struct DepthTwin {
    VkImage img;
    VmaAllocation mem;
    VkImageView view[2];  // (2D, 2D array)
    VkFormat fmt;
    uint32_t bpp;
} DepthTwin;
static bool dtwin_on(void) {
    static int on = -1;
    if (on < 0) on = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:depth_twin", 1);
    return on;
}
static VkFormat dtwin_format(const TexBackend *b) {
    if (!b->image || (b->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || b->samples > 1 || b->depth > 1) return VK_FORMAT_UNDEFINED;
    VkFormat df = b->format == VK_FORMAT_R16_UNORM ? VK_FORMAT_D16_UNORM
                : b->format == VK_FORMAT_R32_SFLOAT ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;
    return df && !vk_format_depth_compare(b->format) && vk_format_depth_compare(df) ? df : VK_FORMAT_UNDEFINED;
}
// (destroy_image) the twin goes with the image (a resized scalable image gets a new one at its next shadow read)
static void dtwin_drop(TexBackend *b) {
    DepthTwin *t = b->dtwin;
    if (!t) return;
    b->dtwin = NULL;
    for (int k = 0; k < 2; k++)
        if (t->view[k]) defer((Dead){.view = t->view[k]});
    defer((Dead){.img = t->img, .mem = t->mem});
    free(t);
}
// the staging buffer every twin copy goes through: grow-only; one it replaces is destroyed once the submissions that may
// use it are done
typedef struct { VkBuffer buf; VmaAllocation mem; } DtwinBuf;
static void dtwin_buf_free(void *arg) {
    DtwinBuf *o = arg;
    vmaDestroyBuffer(g_vk.vma, o->buf, o->mem);
    free(o);
}
static VkBuffer dtwin_staging(uint64_t bytes) {
    static DtwinBuf cur;
    static uint64_t cap;
    if (bytes <= cap) return cur.buf;
    uint64_t want = cap ? cap : 1u << 16;
    while (want < bytes) want *= 2;
    VkBufferCreateInfo bi = VKI(BufferCreateInfo, .size = want,
                                .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    DtwinBuf nb;
    if (vmaCreateBuffer(g_vk.vma, &bi, &ai, &nb.buf, &nb.mem, NULL) != VK_SUCCESS) return VK_NULL_HANDLE;
    if (cur.buf) {
        DtwinBuf *o = malloc(sizeof *o);
        if (o) *o = cur, defer((Dead){.fn = dtwin_buf_free, .arg = o});
    }
    cur = nb, cap = want;
    return cur.buf;
}
// b's contents into its twin; cb is outside any render pass
static void dtwin_copy(VkCommandBuffer cb, TexBackend *b) {
    DepthTwin *t = b->dtwin;
    uint32_t layers = b->layers ? b->layers : 1, levels = b->levels ? b->levels : 1;
    VkBufferImageCopy r[16];
    uint64_t off = 0;
    if (levels > 16) levels = 16;
    for (uint32_t l = 0; l < levels; l++) {
        uint32_t w = b->width >> l ? b->width >> l : 1, h = b->height >> l ? b->height >> l : 1;
        r[l] = (VkBufferImageCopy){.bufferOffset = off, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, layers},
                                   .imageExtent = {w, h, 1}};
        off += ((uint64_t)w * h * layers * t->bpp + 3) & ~3ull;   // (depth copies: 4-byte aligned offsets)
    }
    VkBuffer buf = dtwin_staging(off);
    if (!buf) return;
    BAR_FULLM(cb, B_D4C, "lib: depth twin copy %ux%u", b->width, b->height);   // (the image's writes, and the twin's earlier readers)
    rec_CmdCopyImageToBuffer(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, buf, levels, r);
    BAR_FULL(cb, B_D4C);
    for (uint32_t l = 0; l < levels; l++) r[l].imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    rec_CmdCopyBufferToImage(cb, buf, t->img, VK_IMAGE_LAYOUT_GENERAL, levels, r);
    BAR_FULL(cb, B_D4C);   // (the twin for its readers; the buffer and the image for later writes)
}
// A shadow slot of type textype reads colour image b: its depth twin's view (made and filled the first time), or
// VK_NULL_HANDLE (no twin for this format or type: the caller's 1x1 depth dummy)
VkImageView vk_depth_twin_view(TexBackend *b, int textype) {
    if (!b || !dtwin_on() || (textype != TEXTYPE_2D && textype != TEXTYPE_2D_ARRAY)) return VK_NULL_HANDLE;
    if (!b->dtwin) {
        VkFormat df = dtwin_format(b);
        if (!df) return VK_NULL_HANDLE;
        DepthTwin *t = calloc(1, sizeof *t);
        if (!t) return VK_NULL_HANDLE;
        uint32_t layers = b->layers ? b->layers : 1, levels = b->levels ? b->levels : 1;
        if (levels > 16) levels = 16;
        t->fmt = df, t->bpp = df == VK_FORMAT_D32_SFLOAT ? 4 : 2;
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D, .format = df, .extent = {b->width, b->height, 1},
                                   .mipLevels = levels, .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT,
                                   .tiling = VK_IMAGE_TILING_OPTIMAL,
                                   .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &t->img, &t->mem, NULL) != VK_SUCCESS) { free(t); return VK_NULL_HANDLE; }
        for (int k = 0; k < 2; k++) {
            VkImageViewCreateInfo vi = VKI(ImageViewCreateInfo, .image = t->img,
                                           .viewType = k ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, .format = df,
                                           .components = IDENTITY,
                                           .subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, levels, 0, k ? layers : 1});
            if (vkCreateImageView(g_vk.dev, &vi, NULL, &t->view[k]) != VK_SUCCESS) t->view[k] = VK_NULL_HANDLE;
        }
        b->dtwin = t;
        VkCommandBuffer cb = vk_upload_cmd();
        vk_image_init_layout(cb, t->img, VK_IMAGE_ASPECT_DEPTH_BIT);
        dtwin_copy(cb, b);
        static int nlog;
        if (nlog++ < 8)
            LOG("[vk] depth twin: a %ux%ux%u %s image read by a shadow sampler, compared through a %s copy\n", b->width,
                b->height, layers, t->bpp == 4 ? "R32_SFLOAT" : "R16_UNORM", t->bpp == 4 ? "D32_SFLOAT" : "D16_UNORM");
    }
    return b->dtwin->view[textype == TEXTYPE_2D_ARRAY];
}
// (exec_pass.c vk_end_pass_at, after the rendering ended) a pass drew into b: its twin follows
void vk_depth_twin_pass_end(VkCommandBuffer cb, TexBackend *b) {
    if (b && b->dtwin && b->image) dtwin_copy(cb, b);
}

VkImageView vk_dummy_depth_view(int textype) {
    static TexBackend dummies[10];
    static VkImageView views[10];
    if (textype < 0 || textype >= 10) textype = TEXTYPE_2D;
    if (views[textype]) return views[textype];
    VkImageViewType vt = view_type_for(textype);
    if (vt != VK_IMAGE_VIEW_TYPE_2D && vt != VK_IMAGE_VIEW_TYPE_2D_ARRAY && vt != VK_IMAGE_VIEW_TYPE_CUBE &&
        vt != VK_IMAGE_VIEW_TYPE_CUBE_ARRAY)
        return vk_dummy_view(textype);
    static VkFormat df;
    if (!df) {
        df = vk_format_depth_compare(VK_FORMAT_D32_SFLOAT) ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_D16_UNORM;
        LOG("[vk] shadow slot dummy: 1x1 %s cleared to 1.0\n", df == VK_FORMAT_D32_SFLOAT ? "D32_SFLOAT" : "D16_UNORM");
    }
    bool cube = vt == VK_IMAGE_VIEW_TYPE_CUBE || vt == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    uint32_t layers = cube ? 6 : 1;
    TexBackend *b = &dummies[textype];
    VkImageCreateInfo ci = VKI(ImageCreateInfo, .flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0,
                            .imageType = VK_IMAGE_TYPE_2D, .format = df, .extent = {1, 1, 1}, .mipLevels = 1,
                            .arrayLayers = layers, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
                            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(g_vk.vma, &ci, &ai, &b->image, &b->mem, NULL) != VK_SUCCESS) {
        LOG("[vk] shadow slot dummy: depth image creation failed, the colour dummy instead\n");
        return views[textype] = vk_dummy_view(textype);
    }
    VkCommandBuffer cb = vk_upload_cmd();
    vk_image_init_layout(cb, b->image, VK_IMAGE_ASPECT_DEPTH_BIT);
    VkClearDepthStencilValue one = {1.0f, 0};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, layers};
    rec_CmdClearDepthStencilImage(cb, b->image, VK_IMAGE_LAYOUT_GENERAL, &one, 1, &all);
    VkMemoryBarrier2 mb = VKI(MemoryBarrier2, .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT, .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT);
    VkDependencyInfo di = VKI(DependencyInfo, .memoryBarrierCount = 1, .pMemoryBarriers = &mb);
    rec_CmdPipelineBarrier2(cb, &di);
    b->format = df;
    b->levels = 1;
    b->layers = layers;
    b->aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
    views[textype] = vk_image_view(b, vt, df, 0, 1, 0, layers, IDENTITY, VK_IMAGE_ASPECT_DEPTH_BIT);
    if (!views[textype]) views[textype] = vk_dummy_view(textype);
    return views[textype];
}

// Throwaway color attachment for passes that have none (exec.c begin_pass, Intel only): R8, at least w x h (the pass's
// render area: the attachments' level extent, which Dynamic resolution's sub-rect lies inside), never sampled; its
// contents are don't-care. One image per sample count, grown to the largest render area seen (the outgrown one is
// destroyed once the submissions that may use it are done), so changing render scales don't pile up images. Only the
// image is kept: its view comes from the view table on each use, like a game target's (a cached handle could be
// evicted from that table and destroyed under us). Called by the translating thread only (the render thread, or the
// game's GPU thread with NXGLUE_DEBUG_FEATURE=render_thread=0), as vk_dummy_view and the view table are.
VkImageView vk_dummy_color_view(uint32_t w, uint32_t h, uint32_t samples) {
    static TexBackend imgs[5];  // samples 1, 2, 4, 8, 16
    int k = 0;
    while (k < 4 && (1u << k) < samples) k++;
    TexBackend *b = &imgs[k];
    if (!b->image || b->width < w || b->height < h || b->samples != samples) {
        if (b->width > w) w = b->width;
        if (b->height > h) h = b->height;
        VkImageCreateInfo ci = VKI(ImageCreateInfo, .imageType = VK_IMAGE_TYPE_2D,
                                .format = VK_FORMAT_R8_UNORM, .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1,
                                .samples = (VkSampleCountFlagBits)samples, .tiling = VK_IMAGE_TILING_OPTIMAL,
                                .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
        VkImage img;
        VmaAllocation mem;
        if (vmaCreateImage(g_vk.vma, &ci, &ai, &img, &mem, NULL) != VK_SUCCESS) return VK_NULL_HANDLE;
        if (b->image) { views_forget(b); defer((Dead){.img = b->image, .mem = b->mem}); }
        vk_image_init_layout(vk_upload_cmd(), img, VK_IMAGE_ASPECT_COLOR_BIT);
        *b = (TexBackend){.image = img, .mem = mem, .format = VK_FORMAT_R8_UNORM, .base_type = VK_IMAGE_VIEW_TYPE_2D,
                          .width = w, .height = h, .depth = 1, .layers = 1, .levels = 1, .samples = samples,
                          .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .gpu_owned = true};
        LOG("[vk] placeholder color attachment %ux%u (samples %u) for passes without one\n", w, h, samples);
    }
    return vk_image_view(b, VK_IMAGE_VIEW_TYPE_2D, b->format, 0, 1, 0, 1, IDENTITY, VK_IMAGE_ASPECT_COLOR_BIT);
}

// ================================================================== samplers
// Quality knobs for samplers (the Display page's "Anisotropic filtering" and "Texture LOD bias" rows; restart):
// NXGLUE_ANISO = game (default: the game's own value) | off | 2x | 4x | 8x | 16x, clamped to the device's
// maxSamplerAnisotropy (nothing changes without the samplerAnisotropy feature); NXGLUE_LOD_BIAS = 0 (default) |
// sharper (-1) | sharp (-0.5) | soft (+0.5) | softer (+1) | a number, added to the game's bias and clamped to maxSamplerLodBias. Only samplers that filter
// linearly (min and mag) through mip levels and do not compare are changed: depth-compare (shadow) samplers and
// nearest-filtered data (look-up tables, ids, shadow maps read as data) keep the game's values, as do samplers
// without mips (anisotropy and bias do nothing there). Applied where a VkSampler is made from a sampler descriptor
// (once per descriptor: vk_sampler caches it in d->backend, and vk_sampler_shadow / pool.c's compare variants call
// it with compare on, so they are left alone): never per draw. Both unset (the defaults): vk_sampler is unchanged.
// [sampler-quality begin] (tests/core/test_quality_knobs.py compiles this block with stubs)
typedef struct { int aniso; float bias; bool on; float max_aniso, max_bias; } SamplerQuality;
static SamplerQuality g_sq;
static _Atomic uint64_t sq_made, sq_changed;
static void sq_init(void) {
    const char *a = gfxhost__getenv("NXGLUE_ANISO"), *b = gfxhost__getenv("NXGLUE_LOD_BIAS");
    g_sq.aniso = 0;  // 0 game, 1 off, else the level
    if (a && *a && strcmp(a, "game")) {
        int v = !strcmp(a, "off") ? 1 : atoi(a);   // ("2x" .. "16x" and "2" .. "16")
        if (v == 1 || v == 2 || v == 4 || v == 8 || v == 16) g_sq.aniso = v;
        else LOG("[vk] NXGLUE_ANISO=%s: not game, off, 2x, 4x, 8x or 16x - the game's\n", a);
    }
    g_sq.bias = !b || !*b || !strcmp(b, "game") ? 0 : !strcmp(b, "sharper") ? -1 : !strcmp(b, "sharp") ? -0.5f :
                !strcmp(b, "soft") ? 0.5f : !strcmp(b, "softer") ? 1 : (float)atof(b);   // (the menu's texts, or a number)
    if (g_sq.bias < -4 || g_sq.bias > 4) { LOG("[vk] NXGLUE_LOD_BIAS=%s: outside -4..4 - 0\n", b); g_sq.bias = 0; }
    g_sq.on = g_sq.aniso || g_sq.bias != 0;
    if (!g_sq.on) return;
    VkPhysicalDeviceFeatures f;
    vkGetPhysicalDeviceFeatures(g_vk.phys, &f);   // (vk_setup.c enables samplerAnisotropy where the device has it)
    g_sq.max_aniso = f.samplerAnisotropy ? g_vk.props.limits.maxSamplerAnisotropy : 1;
    g_sq.max_bias = g_vk.props.limits.maxSamplerLodBias;
    if (g_sq.aniso > 1 && g_sq.max_aniso < 2) {
        LOG("[vk] NXGLUE_ANISO=%s: the device has no anisotropic filtering - the game's\n", a);
        g_sq.aniso = 0;
    }
    char an[16];
    if (g_sq.aniso > 1) snprintf(an, sizeof an, "%gx", fminf((float)g_sq.aniso, g_sq.max_aniso));
    else snprintf(an, sizeof an, "%s", g_sq.aniso ? "off" : "game");
    LOG("[vk] sampler quality: anisotropic %s, LOD bias %+g (device max aniso %g, max bias %g); linear mipmapped "
        "samplers without compare only\n", an, g_sq.bias, g_sq.max_aniso, g_sq.max_bias);
    g_sq.on = g_sq.aniso || g_sq.bias != 0;
}
// (vk_sampler, a new VkSampler) the knobs on si; true when it changed anything
static bool sq_apply(const NvnSamplerDesc *d, uint32_t mf, VkSamplerCreateInfo *si) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, sq_init);
    if (!g_sq.on) return false;
    sq_made++;
    if (d->compare_mode || d->mag_filter != 1 || (mf != 3 && mf != 5)) return false;  // (linear, mipmapped, no compare)
    VkBool32 en = si->anisotropyEnable;
    float ma = si->maxAnisotropy, lb = si->mipLodBias;
    if (g_sq.aniso == 1) si->anisotropyEnable = VK_FALSE, si->maxAnisotropy = 0;
    else if (g_sq.aniso > 1) si->anisotropyEnable = VK_TRUE, si->maxAnisotropy = fminf((float)g_sq.aniso, g_sq.max_aniso);
    if (g_sq.bias != 0) si->mipLodBias = fmaxf(-g_sq.max_bias, fminf(g_sq.max_bias, si->mipLodBias + g_sq.bias));
    bool changed = en != si->anisotropyEnable || ma != si->maxAnisotropy || lb != si->mipLodBias;
    if (changed) {
        uint64_t n = ++sq_changed;
        if (n <= 4 || !(n & (n - 1)))
            LOG("[vk] sampler quality: %llu of %llu new samplers changed (this one: aniso %g -> %g, bias %g -> %g)\n",
                (unsigned long long)n, (unsigned long long)sq_made, en ? ma : 1, si->anisotropyEnable ? si->maxAnisotropy : 1,
                lb, si->mipLodBias);
    }
    return changed;
}
// [sampler-quality end]

VkSampler vk_sampler(NvnSamplerDesc *d) {
    if (d->backend) return (VkSampler)d->backend;
    VkSamplerCreateInfo si = VKI(SamplerCreateInfo);
    si.magFilter = d->mag_filter == 1 ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    uint32_t mf = d->min_filter;
    si.minFilter = (mf == 1 || mf == 3 || mf == 5) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.mipmapMode = mf == 4 || mf == 5 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    VkSamplerAddressMode modes[3];
    bool border = false;
    for (int i = 0; i < 3; i++) {
        switch (d->wrap[i]) {
        case 0: case 7: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; break;
        case 1: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT; break;
        case 2: case 3: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE; break;
        case 4: case 5: modes[i] = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; border = true; break;
        case 6: modes[i] = VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; break;
        default: modes[i] = VK_SAMPLER_ADDRESS_MODE_REPEAT;
        }
    }
    si.addressModeU = modes[0]; si.addressModeV = modes[1]; si.addressModeW = modes[2];
    si.minLod = d->lod_min;
    si.maxLod = d->lod_max > 1000 ? VK_LOD_CLAMP_NONE : d->lod_max;
    if (mf <= 1) si.maxLod = si.minLod + 0.25f;  // not mipmapped: stay on the base level
    if (si.maxLod < si.minLod) si.maxLod = si.minLod;
    si.mipLodBias = d->lod_bias;
    if (d->max_aniso > 1) { si.anisotropyEnable = VK_TRUE; si.maxAnisotropy = fminf(d->max_aniso, 16); }
    static float lodmin = -1;
    if (lodmin < 0) lodmin = gfxhost__getenv("NXGLUE_DEBUG_TEST:lod_min") ? (float)atof(gfxhost__getenv("NXGLUE_DEBUG_TEST:lod_min")) : 0;
    if (lodmin > 0 && mf > 1) si.minLod = fmaxf(si.minLod, lodmin);
    static int stest = -1;
    if (stest < 0) stest = gfxhost__env_on("NXGLUE_DEBUG_TEST:sampler_test", 0);
    if (stest && mf > 1) { si.minLod = 0; si.maxLod = VK_LOD_CLAMP_NONE; si.anisotropyEnable = VK_TRUE; si.maxAnisotropy = 16; }
    sq_apply(d, mf, &si);  // (NXGLUE_ANISO / NXGLUE_LOD_BIAS)
    if (d->compare_mode) {
        si.compareEnable = VK_TRUE;
        si.compareOp = gfxhost__env_on("NXGLUE_DEBUG_TEST:no_shadow", 0) ? VK_COMPARE_OP_ALWAYS : vk_compare_op(d->compare_func);
    }
    VkSamplerCustomBorderColorCreateInfoEXT cb = VKI(SamplerCustomBorderColorCreateInfoEXT);
    if (border) {
        const float *c = d->border;
        if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 0) si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        else if (c[0] == 0 && c[1] == 0 && c[2] == 0 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK;
        else if (c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1) si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
        else if (g_vk.custom_border) {
            memcpy(cb.customBorderColor.float32, c, 16);
            si.borderColor = VK_BORDER_COLOR_FLOAT_CUSTOM_EXT;
            si.pNext = &cb;
        } else si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    }
    VkSampler s;
    VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s));
    d->backend = (void *)s;
    return s;
}

// A depth-compare (shadow) texture instruction sampling through a sampler whose compare mode is off. One game
// binds its 1024x1024 D16 sun shadow map with its generic linear clamp sampler (compare mode NONE, func NEVER) and
// samples it with four compare taps. The console still compares there: the game's sun lights the scene and casts
// shadows (libmali, which compares too, shows exactly that). Vulkan leaves it undefined; RADV and PanVK return 0, so
// the sun pass added nothing (dark blue scene). Such taps get the same sampler with compare on, LESS_OR_EQUAL (the
// NVN builder default) - the sampler's own func is ignored, as it is with compare off. Cached by the
// sampler's contents (a pool slot re-registered with other contents gets its own).
// NXGLUE_DEBUG_FEATURE=shadow_cmp_default=0 turns it off.
VkSampler vk_sampler_shadow(const NvnSamplerDesc *d) {
    static int on = -1;
    if (on < 0) { const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:shadow_cmp_default"); on = !e || atoi(e) != 0; }
    if (!on || d->compare_mode) return vk_sampler((NvnSamplerDesc *)d);
    enum { NCMP = 64 };
    static struct { NvnSamplerDesc key; VkSampler s; } cache[NCMP];
    static int n, next;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    NvnSamplerDesc k = *d;
    k.backend = NULL;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < n; i++)
        if (!memcmp(&cache[i].key, &k, sizeof k)) { VkSampler s = cache[i].s; pthread_mutex_unlock(&lock); return s; }
    NvnSamplerDesc c = k;
    c.compare_mode = 1;
    c.compare_func = 4;  // LEQUAL
    VkSampler s = vk_sampler(&c);
    static int logged;
    if (logged++ < 4) LOG("[vk] shadow tap through a compare-off sampler (func %u): compare LESS_OR_EQUAL\n", d->compare_func);
    int slot = n < NCMP ? n++ : next++ % NCMP;  // (full: the oldest goes; samplers live as long as the device)
    cache[slot].key = k;
    cache[slot].s = s;
    pthread_mutex_unlock(&lock);
    return s;
}

// A stencil slot (ShaderTexture.stencil: a usampler on a stencil view) through the game's sampler: integer texels
// can't be filtered (VUID-vkCmdDraw-magFilter-04553 / -mipmapMode-04770) or compared, and a float border colour
// doesn't fit them. The same sampler with nearest filters and mip selection, no compare or anisotropy, and clamp to
// edge for border modes. Cached by the sampler's contents, as vk_sampler_shadow.
VkSampler vk_sampler_stencil(const NvnSamplerDesc *d) {
    enum { NST = 32 };
    static struct { NvnSamplerDesc key; VkSampler s; } cache[NST];
    static int n, next;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    NvnSamplerDesc k = d ? *d : (NvnSamplerDesc){.lod_max = 1000};
    k.backend = NULL;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < n; i++)
        if (!memcmp(&cache[i].key, &k, sizeof k)) { VkSampler s = cache[i].s; pthread_mutex_unlock(&lock); return s; }
    NvnSamplerDesc c = k;
    c.mag_filter = 0;
    c.min_filter = c.min_filter >= 2 ? 2 : 0;  // (mipmapped: nearest level; else the base level)
    c.compare_mode = 0;
    c.max_aniso = 1;
    c.reduction = 0;
    for (int i = 0; i < 3; i++) if (c.wrap[i] == 4 || c.wrap[i] == 5) c.wrap[i] = 0;
    memset(c.border, 0, sizeof c.border);
    VkSampler s = vk_sampler(&c);
    static int logged;
    if (logged++ < 4) LOG("[vk] stencil slot sampler: filters %u/%u -> nearest\n", d ? d->min_filter : 0, d ? d->mag_filter : 0);
    int slot = n < NST ? n++ : next++ % NST;  // (full: the oldest goes; samplers live as long as the device)
    cache[slot].key = k;
    cache[slot].s = s;
    pthread_mutex_unlock(&lock);
    return s;
}

VkSampler vk_default_sampler(bool linear) {
    static VkSampler s[2];
    if (!s[linear]) {
        VkSamplerCreateInfo si = VKI(SamplerCreateInfo,
                                  .magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
                                  .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                  .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, .maxLod = 0.25f);
        VK_CHECK(vkCreateSampler(g_vk.dev, &si, NULL, &s[linear]));
    }
    return s[linear];
}

void backend_texture_view_format(NvnTexture *t, uint32_t format) { (void)t; (void)format; }  // (images are made mutable-format)
