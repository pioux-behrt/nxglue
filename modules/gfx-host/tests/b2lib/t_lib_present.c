// White-box test of gfxhost_vk_present_target (include/gfxhost_vulkan.h): the accepted path needs the library's own
// GfxhostPresentTarget.native (struct GfxhostPresentNative, src/api/api.h), which only present_record hands out (B3),
// so this test builds one. The refusals are contract tests (tests/b2/t_vulkan.c).
// CONTRACTS §1.13;. Built only against the library (make test-b2-lib).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

static void t_present_target_vulkan_view(void) {   // §1.13: OK, every field from native, out->size = sizeof
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    struct GfxhostPresentNative n = { .backend = GFXHOST_BACKEND_VULKAN, .format = VK_FORMAT_B8G8R8A8_UNORM,
                                    .cb = (VkCommandBuffer)(uintptr_t)0x1000,
                                    .image = (VkImage)(uintptr_t)0x2000, .view = (VkImageView)(uintptr_t)0x3000 };
    GfxhostPresentTarget t = { .size = sizeof t, .backend = GFXHOST_BACKEND_VULKAN, .width = 1280, .height = 720,
                             .frame_slots = 2, .native = &n };
    struct { GfxhostVkPresentTarget v; uint8_t tail[16]; } big;
    memset(&big, 0x5A, sizeof big);
    big.v.size = (uint32_t)sizeof big;   // a larger caller struct: the library writes what it knows (§0 C1)
    CHECK_RES(gfxhost_vk_present_target(inst, &t, &big.v), GFXHOST_OK);
    EXPECT_EQ(big.v.size, (uint32_t)sizeof big.v);
    EXPECT_EQ(big.v.format, VK_FORMAT_B8G8R8A8_UNORM);
    EXPECT(big.v.cb == n.cb && big.v.image == n.image && big.v.view == n.view);
    for (size_t i = 0; i < sizeof big.tail; i++) CHECKF(big.tail[i] == 0x5A, "wrote tail byte %zu", i);
    EXPECT_EQ(b2_err_len(NULL), 0);
    // a native block that isn't a Vulkan one (a stale or foreign pointer) is refused, not read as Vulkan
    n.backend = 0;
    GfxhostVkPresentTarget v = { .size = sizeof v };
    EXPECT_RES(gfxhost_vk_present_target(inst, &t, &v), GFXHOST_E_INVALID);
    EXPECT(v.cb == VK_NULL_HANDLE);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_present_target_vulkan_view, "CONTRACTS §1.13; N3.6"),
};
TH_MAIN(cases)
