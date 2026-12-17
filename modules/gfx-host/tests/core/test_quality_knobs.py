"""(gfx-host) Quality knobs: sampler overrides, shadow-map scale rule, pass-skip file, UI image group. No GPU is needed.

Extracts four marked blocks and compiles them with stubs (Vulkan structs from the Vulkan headers, the device limits
and features faked), then runs each case in its own process (the knobs are read once):
- [sampler-quality] textures.c: NXGLUE_ANISO / NXGLUE_LOD_BIAS. Unset: no sampler create info changes at all (the
  byte-identical default). Set: only linear, mipmapped, non-compare samplers change; anisotropy is clamped to the
  device's maxSamplerAnisotropy and needs the samplerAnisotropy feature; the bias adds and clamps to maxSamplerLodBias.
- [shadow-scale] textures.c: NXGLUE_SHADOW_SCALE / NXGLUE_DEBUG_TEST=shadow_targets: which guest textures are shadow-map
  targets (default none; the power-of-two >= 1024 depth render-target rule; the explicit size list; the device's
  maxImageDimension2D).
- [pass-skip] exec.c: NXGLUE_DEBUG_TEST=pass_skip_file parsing (drop / copy / up / up:noaa, comments, bad lines, unset = nothing).
- [ui-group] textures.c: GFXHOST_UI_TARGETS (scene / UI split S3): which guest targets join the UI image group (colour
  of the listed sizes; depth only with +depth; @fmt / -rt qualifiers), off at the game size = the first UI size
  unless that size is qualified, the window-fit scale.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
tx = (root / "src/nvn/vulkan/textures.c").read_text()
ex = ''.join(p.read_text() for p in sorted((root / 'src/nvn/vulkan').glob('exec*.c')))  # (exec.c and its split files)
nh = (root / "src/nvn/nvn.h").read_text()


def block(src, name):
    return src[src.index("// [%s begin]" % name):src.index("// [%s end]" % name)]


t0 = nh.index("typedef struct {\n    uint32_t min_filter, mag_filter")
desc = nh[t0:nh.index("} NvnSamplerDesc;", t0) + len("} NvnSamplerDesc;")]

harness = r"""
#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#include "nxglue_debug.h"
static const char *gfxhost__getenv(const char *k) { return nxglue_getenv(k); }
static struct { VkPhysicalDevice phys; VkPhysicalDeviceProperties props; VkExtent2D sc_extent; } g_vk;
static uint32_t gs_w, gs_h;   // (game_size.c gfxhost__gs_game_wh: the game size in effect; 0: none)
static bool gfxhost__gs_game_wh(uint32_t *w, uint32_t *h) { *w = gs_w, *h = gs_h; return gs_w != 0; }
static VkBool32 feat_aniso = VK_TRUE;
static void stub_features(VkPhysicalDevice p, VkPhysicalDeviceFeatures *f) { (void)p; memset(f, 0, sizeof *f); f->samplerAnisotropy = feat_aniso; }
#define vkGetPhysicalDeviceFeatures stub_features
typedef struct { uint32_t format, target, samples, flags, width, height; uint64_t addr; } NvnTexture;
static bool renderer_format_is_depth(uint32_t f) { return f >= 0x31 && f <= 0x36; }
""" + desc + "\n" + block(tx, "sampler-quality") + block(tx, "shadow-scale") + block(ex, "pass-skip") + block(tx, "ui-group") + r"""
static VkSamplerCreateInfo base(const NvnSamplerDesc *d) {   // (what vk_sampler sets before the knobs; the fields used)
    VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.mipLodBias = d->lod_bias;
    if (d->max_aniso > 1) { si.anisotropyEnable = VK_TRUE; si.maxAnisotropy = fminf(d->max_aniso, 16); }
    if (d->compare_mode) si.compareEnable = VK_TRUE;
    return si;
}
static NvnSamplerDesc mk(uint32_t minf, uint32_t magf, uint32_t cmp, float bias, float aniso) {
    NvnSamplerDesc d = {0};
    d.min_filter = minf, d.mag_filter = magf, d.compare_mode = cmp, d.lod_bias = bias, d.max_aniso = aniso, d.lod_max = 1000;
    return d;
}
static int run(NvnSamplerDesc d, VkSamplerCreateInfo *out) { VkSamplerCreateInfo si = base(&d); int c = sq_apply(&d, d.min_filter, &si); *out = si; return c; }
static int tex(uint32_t fmt, uint32_t target, uint32_t samples, uint32_t flags, uint32_t w, uint32_t h) {
    NvnTexture t = {fmt, target, samples, flags, w, h};
    return tex_shadow_target(&t);
}
static int ui(uint32_t fmt, uint32_t target, uint32_t samples, uint32_t w, uint32_t h) {
    NvnTexture t = {fmt, target, samples, 0, w, h};
    return tex_ui_target(&t);
}
static int uif(uint32_t fmt, uint32_t flags, uint32_t w, uint32_t h) {
    NvnTexture t = {fmt, 1, 1, flags, w, h};
    return tex_ui_target(&t);
}
int main(int argc, char **argv) {
    g_vk.props.limits.maxSamplerAnisotropy = 8, g_vk.props.limits.maxSamplerLodBias = 2, g_vk.props.limits.maxImageDimension2D = 16384;
    const char *m = argc > 1 ? argv[1] : "";
    VkSamplerCreateInfo si;
    if (!strcmp(m, "noaniso")) feat_aniso = VK_FALSE;
    if (!strcmp(m, "default")) {   // nothing set: every sampler's create info is left exactly as vk_sampler made it
        uint32_t f[] = {0, 1, 2, 3, 4, 5};
        for (int a = 0; a < 6; a++) for (int g = 0; g < 2; g++) for (int c = 0; c < 2; c++) {
            NvnSamplerDesc d = mk(f[a], g, c, a * 0.5f - 1, g ? 4 : 1);
            VkSamplerCreateInfo b = base(&d);
            assert(!run(d, &si) && !memcmp(&si, &b, sizeof si));
        }
        assert(tex(0x35, 1, 1, 8, 1024, 1024) == 0 && tex(0x31, 4, 1, 8, 2048, 2048) == 0);  // no shadow target
        assert(ps_action(0x1234) == 0 && ps_n == 0);
        gs_w = 960, gs_h = 540;
        assert(!ui(0x3f, 1, 1, 1920, 1080) && !renderer_ui_group_on());   // no UI image group
        puts("PASS quality knobs default: samplers byte-identical, no shadow target, no pass skip, no UI group");
        return 0;
    }
    if (!strcmp(m, "aniso16")) {   // 16x on a device with max 8
        assert(run(mk(5, 1, 0, 0, 1), &si) && si.anisotropyEnable && si.maxAnisotropy == 8);
        assert(run(mk(3, 1, 0, 0, 2), &si) && si.anisotropyEnable && si.maxAnisotropy == 8);   // linear, mip nearest
        assert(!run(mk(5, 1, 1, 0, 1), &si) && !si.anisotropyEnable);     // compare (shadow)
        assert(!run(mk(5, 0, 0, 0, 1), &si) && !si.anisotropyEnable);     // nearest magnification (LUT, ids)
        assert(!run(mk(4, 1, 0, 0, 1), &si) && !si.anisotropyEnable);     // nearest minification
        assert(!run(mk(1, 1, 0, 0, 1), &si) && !si.anisotropyEnable);     // no mips
        assert(!run(mk(5, 1, 0, 0, 8), &si) && si.maxAnisotropy == 8);    // already at it: no change
        assert(sq_changed == 2);
        puts("PASS quality knobs aniso 16x: linear mipmapped non-compare only, clamped to the device's 8");
        return 0;
    }
    if (!strcmp(m, "uigroup")) {   // GFXHOST_UI_TARGETS=1920x1080, scene 960x540, window 1280x720
        gs_w = 960, gs_h = 540, g_vk.sc_extent.width = 1280, g_vk.sc_extent.height = 720;
        assert(ui(0x3f, 1, 1, 1920, 1080) && ui(0x38, 4, 1, 1920, 1080));   // colour, 2D and 2D array
        assert(!ui(0x35, 1, 1, 1920, 1080));                                 // depth: not without +depth
        assert(!ui(0x3f, 1, 1, 960, 540) && !ui(0x3f, 1, 4, 1920, 1080) && !ui(0x3f, 8, 1, 1920, 1080));   // size, MSAA, cube
        assert(fabsf(ui_group_scale() - 1280.0f / 1920) < 1e-5f);
        gs_w = 1920, gs_h = 1080;                                            // the game size is the UI size: off
        assert(!renderer_ui_group_on() && !ui(0x3f, 1, 1, 1920, 1080));
        puts("PASS quality knobs UI group: colour targets of the listed size, window-fit scale, off at the UI size");
        return 0;
    }
    if (!strcmp(m, "uidepth")) {   // GFXHOST_UI_TARGETS=1920x1080+depth,1600x900
        gs_w = 1280, gs_h = 720;
        assert(ui(0x35, 1, 1, 1920, 1080) && ui(0x3f, 1, 1, 1920, 1080) && ui(0x3f, 1, 1, 1600, 900));
        assert(ui(0x36, 1, 1, 1600, 900) && !ui(0x35, 1, 4, 1920, 1080) && !ui(0x35, 1, 1, 1280, 720));
        assert(ui_group_scale() == 1);   // (no window, no GFXHOST_UI_LINES)
        puts("PASS quality knobs UI group +depth: depth targets of the listed sizes join, the size list goes on after it");
        return 0;
    }
    if (!strcmp(m, "uiqual")) {   // GFXHOST_UI_TARGETS=1600x900@0x3d/0x25-rt,1920x1080-rt+depth; game size = the first UI size
        gs_w = 1600, gs_h = 900, g_vk.sc_extent.width = 1920, g_vk.sc_extent.height = 1080;
        assert(renderer_ui_group_on());                                      // qualified: on at the UI game size
        assert(uif(0x3d, 0, 1600, 900) && uif(0x25, 1, 1600, 900));          // the chain: listed formats, no RT flag
        assert(!uif(0x3d, 8, 1600, 900) && !uif(0x25, 9, 1600, 900));        // scene targets of a listed format: RT flag
        assert(!uif(0x3f, 0, 1600, 900) && !uif(0x5, 0, 1600, 900));         // other formats
        assert(uif(0x3d, 0, 1920, 1080) && !uif(0x3d, 8, 1920, 1080));       // -rt alone: any format without the flag
        assert(uif(0x35, 0, 1920, 1080) && !uif(0x35, 0xc, 1920, 1080));     // +depth with -rt
        assert(fabsf(ui_group_scale() - 1.2f) < 1e-5f);
        puts("PASS quality knobs UI group qualifiers: @fmt and -rt pick the chain, on at the UI game size");
        return 0;
    }
    if (!strcmp(m, "uiqual0")) {   // GFXHOST_UI_TARGETS=1600x900,1920x1080@0x3d: unqualified first size keeps the old rule
        gs_w = 1600, gs_h = 900;
        assert(!renderer_ui_group_on() && !uif(0x3d, 0, 1920, 1080));
        gs_w = 1280, gs_h = 720;
        assert(renderer_ui_group_on() && uif(0x3d, 8, 1600, 900) && uif(0x3d, 0, 1920, 1080) && !uif(0x3f, 0, 1920, 1080));
        puts("PASS quality knobs UI group: unqualified first size off at its game size as before");
        return 0;
    }
    if (!strcmp(m, "uiauto")) {   // GFXHOST_UI_TARGETS=auto: the chain the split found joins by identity, at every game size
        NvnTexture chain = {0x3d, 1, 1, 0, 1920, 1080, 0x80000000}, pres = {0x25, 1, 1, 1, 1920, 1080, 0x81000000};
        NvnTexture scene = {0x3d, 1, 1, 8, 1920, 1080, 0x82000000};   // (same size and format as the chain, other memory)
        gs_w = 1920, gs_h = 1080, g_vk.sc_extent.width = 1280, g_vk.sc_extent.height = 800;
        assert(renderer_ui_auto() && !renderer_ui_group_on() && !tex_ui_target(&chain));   // nothing found yet: off
        assert(renderer_ui_auto_add(pres.addr, pres.format, 1920, 1080, 1, 1, 1920, 1080));
        assert(renderer_ui_auto_add(chain.addr, chain.format, 1920, 1080, 1, 1, 1920, 1080));
        assert(!renderer_ui_auto_add(chain.addr, chain.format, 1920, 1080, 1, 1, 1920, 1080));   // once
        assert(!renderer_ui_auto_add(0x83000000, 0x35, 1920, 1080, 1, 1, 1920, 1080));   // depth
        assert(!renderer_ui_auto_add(0x84000000, 0x3d, 1920, 1080, 1, 4, 1920, 1080));   // MSAA
        assert(renderer_ui_group_on() && tex_ui_target(&chain) && tex_ui_target(&pres) && !tex_ui_target(&scene));
        NvnTexture moved = chain; moved.format = 0x3f;
        assert(!tex_ui_target(&moved));                                              // identity: memory, format and size
        assert(fabsf(ui_group_scale() - 1280.0f / 1920) < 1e-5f);                     // the 16:9 fit in a 1280x800 window
        gs_w = 1280, gs_h = 720;
        assert(renderer_ui_group_on() && tex_ui_target(&chain));                     // any game size
        assert(renderer_ui_auto_add(0x85000000, 0x25, 1600, 900, 1, 1, 1600, 900));   // a new presented size: the scale again
        assert(fabsf(ui_group_scale() - 0.8f) < 1e-5f);
        for (int i = 0; i < 20; i++) renderer_ui_auto_add(0x90000000 + i * 0x1000000ull, 0x25, 1600, 900, 1, 1, 1600, 900);
        assert(!renderer_ui_auto_add(0xF0000000, 0x25, 1600, 900, 1, 1, 1600, 900));   // the table is full: stays out
        puts("PASS quality knobs UI group auto: the found chain joins by identity, on at every game size, presented-size scale");
        return 0;
    }
    if (!strcmp(m, "anisooff")) {
        assert(run(mk(5, 1, 0, 0, 4), &si) && !si.anisotropyEnable);
        assert(!run(mk(5, 1, 1, 0, 4), &si) && si.anisotropyEnable);      // a compare sampler keeps the game's
        puts("PASS quality knobs aniso off");
        return 0;
    }
    if (!strcmp(m, "noaniso")) {   // 16x without the samplerAnisotropy feature: no change
        assert(!run(mk(5, 1, 0, 0, 1), &si) && !si.anisotropyEnable && !g_sq.on);
        puts("PASS quality knobs aniso without the device feature: unchanged");
        return 0;
    }
    if (!strcmp(m, "bias")) {   // sharper (-1), max bias 2
        assert(run(mk(5, 1, 0, 0, 1), &si) && si.mipLodBias == -1 && !si.anisotropyEnable);
        assert(run(mk(5, 1, 0, -1.5f, 1), &si) && si.mipLodBias == -2);   // clamped
        assert(!run(mk(5, 1, 1, 0, 1), &si) && si.mipLodBias == 0);        // compare
        assert(!run(mk(1, 1, 0, 0, 1), &si) && si.mipLodBias == 0);        // no mips
        puts("PASS quality knobs LOD bias: added, clamped to the device's limit, compare / unmipped untouched");
        return 0;
    }
    if (!strcmp(m, "shadow")) {   // NXGLUE_SHADOW_SCALE=2, the size rule
        assert(tex(0x35, 1, 1, 8, 1024, 1024) && tex(0x31, 4, 1, 8, 2048, 2048) && tex(0x36, 1, 1, 8, 4096, 1024));
        assert(!tex(0x35, 1, 1, 8, 512, 512));      // below 1024
        assert(!tex(0x35, 1, 1, 8, 1920, 1080));    // the frame's depth
        assert(!tex(0x25, 1, 1, 8, 1024, 1024));    // a colour target
        assert(!tex(0x35, 1, 1, 0, 1024, 1024));    // no render-target flag
        assert(!tex(0x35, 1, 4, 8, 1024, 1024));    // multisampled
        assert(!tex(0x35, 8, 1, 8, 1024, 1024));    // a cube map
        assert(tex(0x35, 1, 1, 8, 8192, 8192) && !tex(0x35, 1, 1, 8, 16384, 16384));   // past maxImageDimension2D x 2
        assert(shadow_group_scale() == 2);
        puts("PASS quality knobs shadow rule: power-of-two depth render targets >= 1024, inside the device limit");
        return 0;
    }
    if (!strcmp(m, "shadowlist")) {   // NXGLUE_DEBUG_TEST=shadow_targets=2048x1536,1024x1024 with scale 0.5
        assert(tex(0x35, 1, 1, 8, 2048, 1536) && tex(0x35, 1, 1, 8, 1024, 1024) && !tex(0x35, 1, 1, 8, 2048, 2048));
        assert(shadow_group_scale() == 0.5f);
        puts("PASS quality knobs shadow list: only the listed sizes");
        return 0;
    }
    if (!strcmp(m, "shadownone")) {
        assert(!tex(0x35, 1, 1, 8, 2048, 2048));
        puts("PASS quality knobs shadow list none");
        return 0;
    }
    if (!strcmp(m, "passskip")) {
        assert(ps_action(0x00000000deadbeefull) == PS_DROP && ps_action(0x0123456789abcdefull) == PS_COPY);
        assert(ps_action(0xc1) == PS_UP && ps_action(0xc2) == PS_UP_NOAA);
        assert(ps_action(0x1111) == 0 && ps_n == 4);
        puts("PASS quality knobs pass-skip file: drop / copy lines, comments and bad lines ignored");
        return 0;
    }
    return 2;
}
"""

cc = shlex.split(os.environ.get("CC", "cc"))
with tempfile.TemporaryDirectory() as d:
    src = Path(d) / "t.c"; exe = Path(d) / "t"
    src.write_text(harness)
    lst = Path(d) / "skip.txt"
    lst.write_text("# local list\n00000000deadbeef drop\n  0123456789abcdef copy   # blur\nnot-a-hash copy\n2222 frobnicate\n"
                   "c1 up\nc2 up:noaa\n\n")
    flags = ["-O1", "-g", "-Wall", "-Werror", "-Wno-unused-function", "-std=gnu11", "-I", str(root / "src/nvn")]
    r = subprocess.run(cc + flags + [str(src), "-o", str(exe), "-lpthread", "-lm"], text=True, capture_output=True)
    if r.returncode:
        print(r.stderr); raise SystemExit(1)
    clean = {k: v for k, v in os.environ.items() if not k.startswith("GFXHOST_")}
    cases = [("default", {}), ("aniso16", {"NXGLUE_ANISO": "16x"}), ("anisooff", {"NXGLUE_ANISO": "off"}),
             ("noaniso", {"NXGLUE_ANISO": "16x"}), ("bias", {"NXGLUE_LOD_BIAS": "sharper"}),
             ("shadow", {"NXGLUE_SHADOW_SCALE": "2"}),
             ("shadowlist", {"NXGLUE_SHADOW_SCALE": "0.5", "NXGLUE_DEBUG_TEST": "shadow_targets=[2048x1536,1024x1024]"}),
             ("shadownone", {"NXGLUE_SHADOW_SCALE": "2", "NXGLUE_DEBUG_TEST": "shadow_targets=none"}),
             ("passskip", {"NXGLUE_DEBUG_TEST": "pass_skip_file=" + str(lst)}),
             ("uigroup", {"GFXHOST_UI_TARGETS": "1920x1080"}),
             ("uidepth", {"GFXHOST_UI_TARGETS": "1920x1080+depth,1600x900"}),
             ("uiqual", {"GFXHOST_UI_TARGETS": "1600x900@0x3d/0x25-rt,1920x1080-rt+depth"}),
             ("uiqual0", {"GFXHOST_UI_TARGETS": "1600x900,1920x1080@0x3d"}),
             ("uiauto", {"GFXHOST_UI_TARGETS": "auto"})]
    for name, env in cases:
        r = subprocess.run([str(exe), name], text=True, capture_output=True, env=dict(clean, **env))
        print(r.stdout, end="")
        if r.returncode:
            print(r.stderr); print("FAIL", name); raise SystemExit(1)
