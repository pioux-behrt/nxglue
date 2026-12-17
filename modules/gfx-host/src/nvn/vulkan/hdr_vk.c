// HDR output, stage 1: the swapchain pick and the metadata fill (hdr_vk.h).
// SPDX-License-Identifier: MIT
#include <string.h>
#include "hdr_vk.h"

static bool is_sdr_default(const VkSurfaceFormatKHR *s) {
    return s->format == VK_FORMAT_B8G8R8A8_UNORM && s->colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
}
static int find(const VkSurfaceFormatKHR *f, uint32_t n, VkFormat fmt, VkColorSpaceKHR cs) {
    for (uint32_t i = 0; i < n; i++) if (f[i].format == fmt && f[i].colorSpace == cs) return (int)i;
    return -1;
}
static int find_hdr10(const VkSurfaceFormatKHR *f, uint32_t n) {
    int i = find(f, n, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT);
    return i >= 0 ? i : find(f, n, VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT);
}
static int find_scrgb(const VkSurfaceFormatKHR *f, uint32_t n) {
    return find(f, n, VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
}

bool gfxhost__sc_lists_hdr(const VkSurfaceFormatKHR *f, uint32_t n) {
    return f && (find_hdr10(f, n) >= 0 || find_scrgb(f, n) >= 0);
}

GfxhostScPick gfxhost__sc_pick(const VkSurfaceFormatKHR *f, uint32_t n, int hdr_mode, int pref, int os_hdr, bool trust_surface) {
    GfxhostScPick p = {.kind = GFXHOST_HDR_OUT_SDR};
    // today's pick, unchanged (device.c create_swapchain before HDR): the first BGRA8 UNORM + sRGB nonlinear, else the first
    if (f && n) {
        p.fmt = f[0];
        for (uint32_t i = 0; i < n; i++) if (is_sdr_default(&f[i])) { p.fmt = f[i]; break; }
    }
    if (hdr_mode != GFXHOST_HDR_AUTO && hdr_mode != GFXHOST_HDR_ON) return p.reason = "off", p;
    if (!f || !gfxhost__sc_lists_hdr(f, n)) return p.reason = "not offered", p;
    if (hdr_mode == GFXHOST_HDR_AUTO && os_hdr != 1 && !trust_surface)
        return p.reason = os_hdr == 0 ? "auto: OS output is SDR" : "auto: OS HDR state unknown", p;
    int h = find_hdr10(f, n), s = find_scrgb(f, n);
    int use = pref == GFXHOST_HDR_PREF_SCRGB ? (s >= 0 ? s : h) : (h >= 0 ? h : s);
    p.fmt = f[use];
    p.kind = use == h ? GFXHOST_HDR_OUT_HDR10 : GFXHOST_HDR_OUT_SCRGB;
    p.reason = hdr_mode == GFXHOST_HDR_ON ? "on" : os_hdr == 1 ? "auto: OS output is HDR" : "auto: surface list";
    return p;
}

void gfxhost__hdr_metadata(const GfxhostHdrValues *v, bool tonemap, VkHdrMetadataEXT *out) {
    memset(out, 0, sizeof *out);
    out->sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
    out->displayPrimaryRed = (VkXYColorEXT){0.708f, 0.292f};     // BT.2020
    out->displayPrimaryGreen = (VkXYColorEXT){0.170f, 0.797f};
    out->displayPrimaryBlue = (VkXYColorEXT){0.131f, 0.046f};
    out->whitePoint = (VkXYColorEXT){0.3127f, 0.3290f};          // D65
    out->maxLuminance = v->peak;
    out->minLuminance = v->black;
    float cll = tonemap ? v->peak : v->paper < v->peak ? v->paper : v->peak;
    out->maxContentLightLevel = cll;
    out->maxFrameAverageLightLevel = cll;   // (an average never exceeds the maximum; the design's min(peak, 2 x paper) is above it)
}
