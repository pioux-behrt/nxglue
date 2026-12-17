// tests/abi: the core headers are backend-neutral (Option C). They must compile with
// no Vulkan header: not included here, not pulled in by them. `make abi-check` builds this file as C11 and C++17
// with every compiler, twice: once for the target API (gfxhost_next.h, gfxhost_util.h, gfxhost_testing.h) and once, with
// GFXHOST_NO_VK_STAGE_A, for the stage-A header gfxhost.h (the two define the same names, so not in one unit). Vulkan
// may only come in through include/gfxhost_vulkan.h. Nothing is linked or run.
#ifdef GFXHOST_NO_VK_STAGE_A
#  include "gfxhost.h"
#else
#  include "gfxhost_next.h"
#  include "gfxhost_util.h"
#  define GFXHOST_TESTING 1
#  include "gfxhost_testing.h"
#endif

// vulkan_core.h's include guard and its first version macro: either one means a core header included Vulkan
#if defined(VULKAN_CORE_H_) || defined(VULKAN_H_) || defined(VK_VERSION_1_0)
#  error "a core gfx-host header includes <vulkan/vulkan.h>; Vulkan types belong in include/gfxhost_vulkan.h"
#endif

#ifdef GFXHOST_NO_VK_STAGE_A
// the structs a port fills, usable without Vulkan
void gfxhost_novk_fill(GfxhostHost *h, GfxhostDeviceCaps *c);
void gfxhost_novk_fill(GfxhostHost *h, GfxhostDeviceCaps *c) { h->size = sizeof *h; c->driver = 0; }
#else
// the port's whole configuration and the present target are usable without Vulkan
void gfxhost_novk_fill(GfxhostConfig *c, GfxhostHost *h, GfxhostPresentTarget *t);
void gfxhost_novk_fill(GfxhostConfig *c, GfxhostHost *h, GfxhostPresentTarget *t) {
    h->size = sizeof *h;
    c->size = sizeof *c;
    c->host_abi = NXGLUE_ABI;
    c->host = h;
    c->vk = NULL;                        // an incomplete type here: only gfxhost_vulkan.h defines GfxhostVkConfig
    t->size = sizeof *t;
    t->backend = GFXHOST_BACKEND_VULKAN;
    t->native = NULL;
}
#endif
