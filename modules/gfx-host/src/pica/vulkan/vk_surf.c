// SPDX-License-Identifier: MIT
// gfx-host PICA200 Vulkan raster (pica-vk): surfaces and textures over guest memory.
// A surface is a colour or depth buffer at (address, format, width, height), held as an image at the render scale:
// RGBA8 for every colour format, D16 / D24S8 (or D32F_S8 where D24S8 is missing) for depth. Image row r is memory
// row r (the PICA's window rows run up from the bottom of the buffer, so window row y is memory row height-1-y; the
// draw flips its viewport). Uploads happen on first use and after the CPU wrote the memory; downloads only when the
// CPU, a fill or a transfer reads memory a draw changed. Textures are uploaded by content (a hash of their bytes);
// a texture at a cached colour surface's address and layout samples the surface's image.
// Widescreen (pica_vk_set_wide): a top-screen surface's image has side margins (extra rows above and below memory's
// rows, pvk_surf.mrg) that no memory backs: uploads and downloads move the centre rows only, a fill clears it all, a
// new one starts cleared; a texture over it reads memory (sampling it would take the margins too).
// Design after UprisingRecompiled zakuro-gpu raster/hardware.rs (MIT, (c) 2026 fearkov), re-implemented in C.
#include <stdlib.h>
#include <string.h>

#include "vk_int.h"

static uint32_t depth_bpp(uint32_t f) { return f == 0 ? 2 : f == 3 ? 4 : 3; }

static VkFormat surf_vk_format(pica_vk *v, uint32_t fmt)
{
    if (!(fmt & PVK_DEPTH))
        return VK_FORMAT_R8G8B8A8_UNORM;
    return (fmt & 3) == 0 ? VK_FORMAT_D16_UNORM : v->d24;
}

static int has_stencil(VkFormat f) { return f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT; }

static int overlaps(const pvk_surf *s, uint32_t addr, uint32_t len)
{
    return s->used && addr < s->addr + s->bytes && s->addr < addr + len;
}

static void mem_read(pica_vk *v, uint32_t paddr, uint8_t *dst, uint32_t len)
{
    const gfxhost_pica_mem *m = &v->p->mem;
    uint8_t *span = m->span ? m->span(m->user, paddr, len) : NULL;
    if (span)
        memcpy(dst, span, len);
    else
        m->read(m->user, paddr, dst, len);
}

static void mem_write(pica_vk *v, uint32_t paddr, const uint8_t *src, uint32_t len)
{
    const gfxhost_pica_mem *m = &v->p->mem;
    uint8_t *span = m->span ? m->span(m->user, paddr, len) : NULL;
    if (span)
        memcpy(span, src, len);
    else
        m->write(m->user, paddr, src, len);
}

// the byte offset of pixel (x, y): 8x8 tiles, or (G4) linear rows for a display transfer's output
static uint32_t surf_offset(const pvk_surf *s, uint32_t x, uint32_t y)
{
    return s->linear ? (y * s->width + x) * s->bpp : pica_tiled_offset(x, y, s->width, s->bpp);
}

static float d24_float(uint32_t d) { return (float)d / 16777215.0f; }
static uint32_t float_d24(float f)
{
    double d = (double)f * 16777215.0 + 0.5;
    if (!(d > 0))
        return 0;
    return d >= 16777215.0 ? 16777215u : (uint32_t)d;
}

// ---- upload / download ------------------------------------------------------------------------------------------
static int surf_clear_all(pica_vk *v, pvk_surf *s);

// memory -> image (scaled by repeating each pixel scale x scale)
static int surf_upload(pica_vk *v, pvk_surf *s)
{
    // (widescreen) an LCD buffer the CPU wrote has no sides: black margins, not the last transfer's
    if (s->mrg && s->linear && s->used && s->im.img && surf_clear_all(v, s))
        return -1;
    uint32_t sc = v->scale, W = s->width * sc, H = s->height * sc;
    uint8_t *bytes = pvk_scratch(v, s->bytes);
    if (!bytes)
        return -1;
    mem_read(v, s->addr, bytes, s->bytes);
    VkFormat f = s->im.format;
    uint32_t texel = f == VK_FORMAT_D16_UNORM ? 2 : 4;
    VkDeviceSize at, sat = 0, len = (VkDeviceSize)W * H * texel, slen = has_stencil(f) ? (VkDeviceSize)W * H : 0;
    pvk_end_rendering(v);
    if (pvk_ring(v, len + slen + 16, 16, &at))
        return -1;
    sat = (at + len + 3) & ~(VkDeviceSize)3;
    uint8_t *dst = v->ring.map + at, *sdst = v->ring.map + sat;
    for (uint32_t y = 0; y < s->height; y++)
        for (uint32_t x = 0; x < s->width; x++) {
            const uint8_t *px = bytes + surf_offset(s, x, y);
            uint8_t val[4] = {0}, st = 0;
            if (!(s->fmt & PVK_DEPTH)) {
                pica_cf_decode(s->fmt, px, val);
            } else if (f == VK_FORMAT_D16_UNORM) {
                memcpy(val, px, 2);
            } else {
                uint32_t d = px[0] | px[1] << 8 | px[2] << 16;
                st = s->bpp == 4 ? px[3] : 0;
                if (f == VK_FORMAT_D32_SFLOAT_S8_UINT) {
                    float fl = d24_float(d);
                    memcpy(val, &fl, 4);
                } else {
                    memcpy(val, &d, 4);
                }
            }
            for (uint32_t j = 0; j < sc; j++)
                for (uint32_t i = 0; i < sc; i++) {
                    size_t o = (size_t)(y * sc + j) * W + x * sc + i;
                    memcpy(dst + o * texel, val, texel);
                    if (slen)
                        sdst[o] = st;
                }
        }
    VkOffset3D at0 = {0, (int32_t)(s->mrg * sc), 0};   // (widescreen: memory's rows are the image's centre)
    VkBufferImageCopy r[2] = {{.bufferOffset = at, .imageOffset = at0, .imageExtent = {W, H, 1}},
                              {.bufferOffset = sat, .imageOffset = at0, .imageExtent = {W, H, 1}}};
    r[0].imageSubresource = (VkImageSubresourceLayers){
        (s->fmt & PVK_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r[1].imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
    vkCmdCopyBufferToImage(v->cmd, v->ring.buf, s->im.img, VK_IMAGE_LAYOUT_GENERAL, slen ? 2 : 1, r);
    pvk_barrier(v);
    s->valid = 1;
    s->gpu_dirty = 0;
    v->stats.uploads++;
    return 0;
}

// image -> memory (each scale x scale block's first pixel)
static int surf_download(pica_vk *v, pvk_surf *s)
{
    uint32_t sc = v->scale, W = s->width * sc, H = s->height * sc;
    VkFormat f = s->im.format;
    uint32_t texel = f == VK_FORMAT_D16_UNORM ? 2 : 4;
    VkDeviceSize at, len = (VkDeviceSize)W * H * texel, slen = has_stencil(f) && s->bpp == 4 ? (VkDeviceSize)W * H : 0;
    pvk_end_rendering(v);
    if (pvk_ring(v, len + slen + 16, 16, &at))
        return -1;
    VkDeviceSize sat = (at + len + 3) & ~(VkDeviceSize)3;
    VkOffset3D at0 = {0, (int32_t)(s->mrg * sc), 0};   // (widescreen: the margins stay on the GPU)
    VkBufferImageCopy r[2] = {{.bufferOffset = at, .imageOffset = at0, .imageExtent = {W, H, 1}},
                              {.bufferOffset = sat, .imageOffset = at0, .imageExtent = {W, H, 1}}};
    r[0].imageSubresource = (VkImageSubresourceLayers){
        (s->fmt & PVK_DEPTH) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r[1].imageSubresource = (VkImageSubresourceLayers){VK_IMAGE_ASPECT_STENCIL_BIT, 0, 0, 1};
    vkCmdCopyImageToBuffer(v->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, v->ring.buf, slen ? 2 : 1, r);
    if (pica_vk_flush(v))
        return -1;
    // the ring is free again after the flush, but nothing reuses it before the copy out below
    const uint8_t *src = v->ring.map + at, *ssrc = v->ring.map + sat;
    uint8_t *bytes = pvk_scratch(v, s->bytes);
    if (!bytes)
        return -1;
    // keep bytes the format does not cover (D24 without stencil has none; colour formats cover all)
    mem_read(v, s->addr, bytes, s->bytes);
    for (uint32_t y = 0; y < s->height; y++)
        for (uint32_t x = 0; x < s->width; x++) {
            size_t o = (size_t)(y * sc) * W + x * sc;
            uint8_t *px = bytes + surf_offset(s, x, y);
            const uint8_t *val = src + o * texel;
            if (!(s->fmt & PVK_DEPTH)) {
                pica_cf_encode(s->fmt, val, px);
            } else if (f == VK_FORMAT_D16_UNORM) {
                memcpy(px, val, 2);
            } else {
                uint32_t d;
                if (f == VK_FORMAT_D32_SFLOAT_S8_UINT) {
                    float fl;
                    memcpy(&fl, val, 4);
                    d = float_d24(fl);
                } else {
                    memcpy(&d, val, 4);
                    d &= 0xFFFFFF;
                }
                px[0] = (uint8_t)d, px[1] = (uint8_t)(d >> 8), px[2] = (uint8_t)(d >> 16);
                if (s->bpp == 4)
                    px[3] = slen ? ssrc[o] : 0;
            }
        }
    mem_write(v, s->addr, bytes, s->bytes);
    s->gpu_dirty = 0;
    v->stats.downloads++;
    return 0;
}

static void surf_drop(pica_vk *v, pvk_surf *s)
{
    if (s->gpu_dirty)
        surf_download(v, s);
    // the image may still be in the batch: finish it first
    pica_vk_flush(v);
    pvk_image_free(v, &s->im);
    memset(s, 0, sizeof *s);
}

int pvk_surface(pica_vk *v, uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h)
{
    return pvk_surface_ex(v, addr, fmt, w, h, 0);
}

uint32_t pvk_wide_margin(const pica_vk *v, uint32_t w, uint32_t h)
{
    for (uint32_t k = 1; v->wide && k <= 2; k++)
        if (w == 240u * k && h == 400u * k)
            return k * ((v->wide - 400u) / 2u);
    return 0;
}

int pvk_surf_find(const pica_vk *v, uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h, int linear)
{
    for (int i = 0; i < PVK_SURFACES; i++) {
        const pvk_surf *s = &v->surf[i];
        if (s->used && s->addr == addr && s->fmt == fmt && s->width == w && s->height == h && s->linear == linear)
            return i;
    }
    return -1;
}

// (widescreen) a new surface with margins starts cleared (zero: black, depth 0, stencil 0): the margins are defined
static int surf_clear_all(pica_vk *v, pvk_surf *s)
{
    pvk_end_rendering(v);
    if (pvk_begin(v))
        return -1;
    if (!(s->fmt & PVK_DEPTH)) {
        VkClearColorValue c = {.float32 = {0, 0, 0, 0}};
        VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(v->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &rr);
    } else {
        VkClearDepthStencilValue c = {0.0f, 0};
        VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_DEPTH_BIT |
                                          (has_stencil(s->im.format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0), 0, 1, 0, 1};
        vkCmdClearDepthStencilImage(v->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &rr);
    }
    pvk_barrier(v);
    return 0;
}

int pvk_surface_ex(pica_vk *v, uint32_t addr, uint32_t fmt, uint32_t w, uint32_t h, uint32_t flags)
{
    uint32_t bpp = (fmt & PVK_DEPTH) ? depth_bpp(fmt & 3) : pica_cf_bpp(fmt);
    uint32_t bytes = w * h * bpp;
    int linear = (flags & PVK_SURF_LINEAR) != 0;
    if (!addr || !w || !h || w > 1024 || h > 1024 || (w & 7) || (h & 7) || (linear && (fmt & PVK_DEPTH)))
        return -1;
    // (widescreen) tiled top-screen targets by their size; a linear one when the caller asks (a transfer out of one)
    uint32_t mrg = !linear || (flags & PVK_SURF_WIDE) ? pvk_wide_margin(v, w, h) : 0;
    int hit = -1, free_slot = -1;
    for (int i = 0; i < PVK_SURFACES; i++) {
        pvk_surf *s = &v->surf[i];
        if (!s->used) {
            if (free_slot < 0)
                free_slot = i;
            continue;
        }
        if (s->addr == addr && s->fmt == fmt && s->width == w && s->height == h && s->linear == linear &&
            s->mrg == mrg)
            hit = i;
    }
    // a different surface over the same bytes gives way (memory gets what it drew first)
    for (int i = 0; i < PVK_SURFACES; i++) {
        pvk_surf *s = &v->surf[i];
        if (i != hit && overlaps(s, addr, bytes)) {
            surf_drop(v, s);
            if (free_slot < 0)
                free_slot = i;
        }
    }
    if (hit < 0) {
        if (free_slot < 0) {   // the least recently used goes
            uint64_t oldest = UINT64_MAX;
            for (int i = 0; i < PVK_SURFACES; i++)
                if (v->surf[i].last_use < oldest && (int)i != v->r_color && (int)i != v->r_depth)
                    oldest = v->surf[i].last_use, free_slot = i;
            surf_drop(v, &v->surf[free_slot]);
        }
        pvk_surf *s = &v->surf[free_slot];
        VkFormat vf = surf_vk_format(v, fmt);
        int depth = (fmt & PVK_DEPTH) != 0;
        VkImageUsageFlags use = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                                (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                       : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        if (pvk_image_make(v, &s->im, vf, w * v->scale, (h + 2 * mrg) * v->scale, use,
                           depth ? (has_stencil(vf) ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                                                    : VK_IMAGE_ASPECT_DEPTH_BIT)
                                 : VK_IMAGE_ASPECT_COLOR_BIT))
            return -1;
        s->used = 1, s->addr = addr, s->fmt = fmt, s->width = w, s->height = h, s->bpp = bpp, s->bytes = bytes;
        s->linear = linear, s->mrg = mrg;
        hit = free_slot;
        if (mrg && surf_clear_all(v, s))
            return -1;
    }
    pvk_surf *s = &v->surf[hit];
    s->last_use = ++v->tick;
    if (flags & PVK_SURF_DISCARD)   // the caller writes all of it next
        s->valid = 1;
    if (!s->valid && surf_upload(v, s))
        return -1;
    return hit;
}

void pvk_surf_drop_all(pica_vk *v)
{
    pvk_end_rendering(v);
    for (int i = 0; i < PVK_SURFACES; i++)
        if (v->surf[i].used && v->surf[i].gpu_dirty)
            surf_download(v, &v->surf[i]);
    pica_vk_flush(v);
    for (int i = 0; i < PVK_SURFACES; i++)
        if (v->surf[i].used) {
            pvk_image_free(v, &v->surf[i].im);
            memset(&v->surf[i], 0, sizeof v->surf[i]);
        }
}

void pvk_surf_sync(pica_vk *v, uint32_t paddr, uint32_t len, int write)
{
    for (int i = 0; i < PVK_SURFACES; i++) {
        pvk_surf *s = &v->surf[i];
        if (!overlaps(s, paddr, len))
            continue;
        if (s->gpu_dirty)
            surf_download(v, s);
        if (write)
            s->valid = 0;
    }
}

void pvk_surf_wrote(pica_vk *v, uint32_t paddr, uint32_t len)
{
    for (int i = 0; i < PVK_SURFACES; i++)
        if (overlaps(&v->surf[i], paddr, len)) {
            if (v->surf[i].gpu_dirty)   // drawn bytes the write did not cover would be lost: keep them
                surf_download(v, &v->surf[i]);
            v->surf[i].valid = 0;
        }
}

int pvk_surf_fill(pica_vk *v, uint32_t start, uint32_t end, uint32_t value, uint32_t width)
{
    if (width != 2 && width != 3)
        width = 4;
    for (int i = 0; i < PVK_SURFACES; i++) {
        pvk_surf *s = &v->surf[i];
        if (!s->used || s->addr != start || s->addr + s->bytes != end || s->bpp != width)
            continue;
        uint8_t px[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
        pvk_end_rendering(v);
        if (pvk_begin(v))
            return 0;
        if (!(s->fmt & PVK_DEPTH)) {
            uint8_t rgba[4];
            pica_cf_decode(s->fmt, px, rgba);
            VkClearColorValue c = {.float32 = {rgba[0] / 255.0f, rgba[1] / 255.0f, rgba[2] / 255.0f, rgba[3] / 255.0f}};
            VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdClearColorImage(v->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &rr);
        } else {
            uint32_t d = (s->fmt & 3) == 0 ? (value & 0xFFFF) : (value & 0xFFFFFF);
            VkClearDepthStencilValue c = {(s->fmt & 3) == 0 ? (float)d / 65535.0f : d24_float(d),
                                          s->bpp == 4 ? value >> 24 : 0};
            VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_DEPTH_BIT |
                                              (has_stencil(s->im.format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0), 0, 1, 0, 1};
            vkCmdClearDepthStencilImage(v->cmd, s->im.img, VK_IMAGE_LAYOUT_GENERAL, &c, 1, &rr);
        }
        pvk_barrier(v);
        s->valid = 1;
        s->gpu_dirty = 1;
        v->stats.clears++;
        return 1;
    }
    return 0;
}

void pvk_surf_free_all(pica_vk *v)
{
    for (int i = 0; i < PVK_SURFACES; i++)
        if (v->surf[i].used)
            pvk_image_free(v, &v->surf[i].im);
    for (int i = 0; i < PVK_TEXTURES; i++)
        if (v->tex[i].used)
            pvk_image_free(v, &v->tex[i].im);
    memset(v->surf, 0, sizeof v->surf);
    memset(v->tex, 0, sizeof v->tex);
}

// ---- textures ------------------------------------------------------------------------------------------------------
static uint64_t hash_bytes(const uint8_t *p, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t w;
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x100000001b3ull;
        h ^= h >> 29;
    }
    for (; i < n; i++)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

// the colour buffer format a texture format reads as, or -1
static int tex_as_surface(uint32_t tf)
{
    switch (tf) {
    case PICA_TF_RGBA8: return PICA_CF_RGBA8;
    case PICA_TF_RGB8: return PICA_CF_RGB8;
    case PICA_TF_RGBA5551: return PICA_CF_RGB5A1;
    case PICA_TF_RGB565: return PICA_CF_RGB565;
    case PICA_TF_RGBA4: return PICA_CF_RGBA4;
    default: return -1;
    }
}

VkImageView pvk_texture(pica_vk *v, const pica_tex_unit *t, int target)
{
    if (!t->addr || !t->width || !t->height || t->width > 1024 || t->height > 1024 || (t->width & 7) ||
        (t->height & 7) || t->format >= PICA_TF_COUNT)
        return VK_NULL_HANDLE;
    // a colour surface over the same bytes: sample its image (render to texture)
    int cf = tex_as_surface(t->format);
    for (int i = 0; cf >= 0 && i < PVK_SURFACES; i++) {
        pvk_surf *s = &v->surf[i];
        if (s->used && s->valid && !s->linear && !s->mrg && s->addr == t->addr && s->fmt == (uint32_t)cf && s->width == t->width &&
            s->height == t->height && i != target) {
            s->last_use = ++v->tick;
            return s->im.view;
        }
    }
    uint32_t len = pica_tf_size(t->format, t->width, t->height);
    if (!len)
        return VK_NULL_HANDLE;
    // memory a draw changed and the CPU has not read yet goes there first
    pvk_surf_sync(v, t->addr, len, 0);
    uint8_t *bytes = pvk_scratch(v, len);
    if (!bytes)
        return VK_NULL_HANDLE;
    mem_read(v, t->addr, bytes, len);
    uint64_t h = hash_bytes(bytes, len);
    int free_slot = -1, hit = -1;
    for (int i = 0; i < PVK_TEXTURES; i++) {
        pvk_tex *x = &v->tex[i];
        if (!x->used) {
            if (free_slot < 0)
                free_slot = i;
        } else if (x->addr == t->addr && x->width == t->width && x->height == t->height && x->fmt == t->format) {
            hit = i;
        }
    }
    if (hit >= 0 && v->tex[hit].hash == h) {
        v->tex[hit].last_use = ++v->tick;
        return v->tex[hit].im.view;
    }
    int slot = hit >= 0 ? hit : free_slot;
    if (slot < 0) {
        uint64_t oldest = UINT64_MAX;
        for (int i = 0; i < PVK_TEXTURES; i++)
            if (v->tex[i].last_use < oldest)
                oldest = v->tex[i].last_use, slot = i;
    }
    pvk_tex *x = &v->tex[slot];
    if (x->used) {
        // the old image may be read by recorded draws: finish them first
        pvk_end_rendering(v);
        pica_vk_flush(v);
        pvk_image_free(v, &x->im);
        bytes = pvk_scratch(v, len);
        mem_read(v, t->addr, bytes, len);
    }
    memset(x, 0, sizeof *x);
    if (pvk_image_make(v, &x->im, VK_FORMAT_R8G8B8A8_UNORM, t->width, t->height,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
        return VK_NULL_HANDLE;
    x->used = 1, x->addr = t->addr, x->width = t->width, x->height = t->height, x->fmt = t->format, x->hash = h;
    x->last_use = ++v->tick;
    VkDeviceSize at, n = (VkDeviceSize)t->width * t->height * 4;
    pvk_end_rendering(v);
    if (pvk_ring(v, n, 16, &at))
        return VK_NULL_HANDLE;
    // the ring flush above (when full) may have happened after the read: bytes are still in scratch
    if (pica_tf_decode(t->format, bytes, len, t->width, t->height, v->ring.map + at))
        return VK_NULL_HANDLE;
    VkBufferImageCopy r = {.bufferOffset = at, .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                           .imageExtent = {t->width, t->height, 1}};
    vkCmdCopyBufferToImage(v->cmd, v->ring.buf, x->im.img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    pvk_barrier(v);
    v->stats.tex_uploads++;
    return x->im.view;
}
