// B2: the Vulkan header (include/gfxhost_vulkan.h) as the backend-specific side of a backend-neutral core (Option C).
// The config side (GfxhostConfig.vk) is in t_create; the instance-extension list and gfxhost_vk_instance
// in t_convention; the C1 rows of every gfxhost_vk_* call in t_results. Here: the present target's Vulkan view,
// which is how present_record hands out raw handles. No present_record runs before B3, so these tests build the
// target themselves; only the refusals are reachable (an accepted target needs the library's own `native`, see
// tests/b2lib/t_lib_present.c).
// CONTRACTS §0 C1, C5, §1.13;.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"

static void t_vk_present_target_refusals(void) {   // §1.13 gfxhost_vk_present_target E_INVALID; §0 C5
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostPresentTarget t = { .size = sizeof t, .backend = GFXHOST_BACKEND_VULKAN, .width = 64, .height = 64 };
    GfxhostVkPresentTarget v = { .size = sizeof v };
    EXPECT_RES(gfxhost_vk_present_target(NULL, &t, &v), GFXHOST_E_INVALID);   // C1: inst NULL
    EXPECT_RES(gfxhost_vk_present_target(inst, NULL, &v), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_vk_present_target(inst, &t, NULL), GFXHOST_E_INVALID);
    EXPECT_RES(gfxhost_vk_present_target(inst, &t, &v), GFXHOST_E_INVALID);    // native NULL
    EXPECT(b2_err_len(NULL) > 0);
    EXPECT(strncmp(b2_err_text(NULL), "gfxhost_vk_present_target: GFXHOST_E_INVALID", 40) == 0);
    GfxhostVkPresentTarget small = { .size = 4 };
    EXPECT_RES(gfxhost_vk_present_target(inst, &t, &small), GFXHOST_E_INVALID);
    GfxhostPresentTarget other = t;
    other.backend = 0;
    EXPECT_RES(gfxhost_vk_present_target(inst, &other, &v), GFXHOST_E_INVALID);
    other.backend = GFXHOST_BACKEND_VULKAN + 1;   // a backend this library doesn't have
    EXPECT_RES(gfxhost_vk_present_target(inst, &other, &v), GFXHOST_E_INVALID);
    other = t;
    other.size = 4;
    EXPECT_RES(gfxhost_vk_present_target(inst, &other, &v), GFXHOST_E_INVALID);
    // nothing was written on failure (C5)
    EXPECT_EQ(v.size, (uint32_t)sizeof v);
    EXPECT(v.cb == VK_NULL_HANDLE && v.image == VK_NULL_HANDLE && v.view == VK_NULL_HANDLE && v.format == 0);
    b2_destroy(&e);
}

// §1.4 r10 surface release point: when vk_surface_set(NULL) or a set to another surface returns, the library has
// destroyed every swapchain on the old surface and never touches it again, so the port may destroy it at once
// (Android surfaceDestroyed). VK_EXT_headless_surface (lavapipe has it) stands in for a window.
static VkSurfaceKHR headless_surface(VkInstance vki) {
    PFN_vkCreateHeadlessSurfaceEXT mk = (PFN_vkCreateHeadlessSurfaceEXT)vkGetInstanceProcAddr(vki, "vkCreateHeadlessSurfaceEXT");
    CHECK(mk != NULL);
    VkHeadlessSurfaceCreateInfoEXT ci = { .sType = VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT };
    VkSurfaceKHR s = VK_NULL_HANDLE;
    CHECK_EQ(mk(vki, &ci, NULL, &s), VK_SUCCESS);
    return s;
}
// (the frames come from the scripted guest, so run_frames has work to run)
static const char *const g_sexts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME };
static GfxhostVkConfig g_svk = { .size = sizeof g_svk, .instance_extension_count = 2, .instance_extensions = g_sexts };
typedef struct SSeen { int calls; uint32_t w, h, gen, format; } SSeen;
static SSeen g_ss;
static GfxhostInstance *g_sinst;
static void surface_target(void *ctx, const GfxhostPresentTarget *t) {
    (void)ctx;
    g_ss.calls++;
    g_ss.w = t->width, g_ss.h = t->height, g_ss.gen = t->format_generation;
    GfxhostVkPresentTarget v;
    memset(&v, 0, sizeof v);
    v.size = (uint32_t)sizeof v;
    if (gfxhost_vk_present_target(g_sinst, t, &v) == GFXHOST_OK) g_ss.format = v.format;
}
static void t_surface_release_point(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.cfg.vk = &g_svk;
    NvsScript *s = nvs_frames_start(&e);
    GfxhostInstance *inst = e.inst;
    VkInstance vki = gfxhost_vk_instance(inst);
    VkSurfaceKHR a = headless_surface(vki), b = headless_surface(vki);
    CHECK_RES(gfxhost_vk_surface_set(inst, a, 64, 64), GFXHOST_OK);
    nvs_present(s, 3);
    EXPECT_EQ(gfxhost_test_run_frames(inst, 3), 3);                    // frames in flight on a's swapchain
    CHECK_RES(gfxhost_vk_surface_set(inst, b, 64, 64), GFXHOST_OK);      // returns after a is released
    vkDestroySurfaceKHR(vki, a, NULL);                               // allowed at once
    nvs_present(s, 3);
    EXPECT_EQ(gfxhost_test_run_frames(inst, 3), 3);
    CHECK_RES(gfxhost_vk_surface_set(inst, VK_NULL_HANDLE, 0, 0), GFXHOST_OK);   // detach: b released on return
    vkDestroySurfaceKHR(vki, b, NULL);
    nvs_present(s, 2);
    EXPECT_EQ(gfxhost_test_run_frames(inst, 2), 2);                    // frames still execute with no surface
    EXPECT_EQ(gfxhost_device_state(inst), GFXHOST_DEVICE_OK);
    nvs_close(s);
    b2_destroy(&e);
}

// §1.4 vk_surface_set, §1.13: attached, the target is the output (the swapchain's size and format), and the format
// change bumps format_generation; E_INVALID for a surface with a zero size; a NULL surface is always OK
static void t_surface_target_is_output(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.cfg.vk = &g_svk;
    e.host.present_record = surface_target;
    memset(&g_ss, 0, sizeof g_ss);
    NvsScript *s = nvs_frames_start(&e);
    g_sinst = e.inst;
    VkInstance vki = gfxhost_vk_instance(e.inst);
    VkSurfaceKHR a = headless_surface(vki);
    EXPECT_RES(gfxhost_vk_surface_set(e.inst, a, 0, 48), GFXHOST_E_INVALID);
    CHECK_RES(gfxhost_vk_surface_set(e.inst, VK_NULL_HANDLE, 0, 0), GFXHOST_OK);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    EXPECT_EQ(g_ss.w, 64);                                             // no surface: the presented texture's size
    uint32_t gen0 = g_ss.gen, fmt0 = g_ss.format;
    EXPECT_EQ(gen0, 1);
    CHECK_RES(gfxhost_vk_surface_set(e.inst, a, 96, 48), GFXHOST_OK);
    nvs_present(s, 2);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 2), 2);
    EXPECT_EQ(g_ss.calls, 3);
    EXPECT_EQ(g_ss.w, 96);                                             // the surface's (headless: the size given)
    EXPECT_EQ(g_ss.h, 48);
    EXPECT(g_ss.format != 0);
    EXPECT_EQ(g_ss.gen, g_ss.format == fmt0 ? gen0 : gen0 + 1);
    CHECK_RES(gfxhost_vk_surface_set(e.inst, VK_NULL_HANDLE, 0, 0), GFXHOST_OK);
    vkDestroySurfaceKHR(vki, a, NULL);
    nvs_close(s);
    b2_destroy(&e);
}

// §2.6 "ATTACHED (create with vk->surface)", gfxhost_vulkan.h: the port's VkInstance is the library's
// (gfxhost_vk_instance), create's surface is attached from the start, and with a surface that leaves the extent open
// (headless) and no size given, the swapchain takes the presented texture's size. The first
// vk_surface_set releases it; the port destroys it then. A surface without its instance is C1
static void t_surface_at_create(void) {
    VkApplicationInfo ai = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai,
                                .enabledExtensionCount = 2, .ppEnabledExtensionNames = g_sexts };
    VkInstance vki = VK_NULL_HANDLE;
    CHECK_EQ(vkCreateInstance(&ci, NULL, &vki), VK_SUCCESS);
    VkSurfaceKHR a = headless_surface(vki);
    GfxhostVkConfig vk = { .size = sizeof vk, .surface = a };
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.cfg.vk = &vk;
    GfxhostInstance *bad = NULL;
    EXPECT_RES(gfxhost_create(&e.cfg, &bad), GFXHOST_E_INVALID);       // vk->surface without vk->instance
    vk.instance = vki;
    e.host.present_record = surface_target;
    memset(&g_ss, 0, sizeof g_ss);
    NvsScript *s = nvs_frames_start(&e);
    g_sinst = e.inst;
    EXPECT(gfxhost_vk_instance(e.inst) == vki);                        // the port's instance, used as given
    GfxhostVkHandles vh = { .size = sizeof vh };
    CHECK_RES(gfxhost_vk_handles(e.inst, &vh), GFXHOST_OK);
    EXPECT_EQ(vh.present_format, VK_FORMAT_UNDEFINED);                 // no size yet: no swapchain before a present
    nvs_present(s, 2);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 2), 2);
    EXPECT_EQ(g_ss.calls, 2);
    EXPECT_EQ(g_ss.w, 64);                                             // the swapchain at the presented texture's size
    EXPECT_EQ(g_ss.h, 64);
    CHECK_RES(gfxhost_vk_handles(e.inst, &vh), GFXHOST_OK);
    EXPECT(vh.present_format != VK_FORMAT_UNDEFINED);                  // attached: the swapchain's format
    EXPECT_EQ((uint32_t)vh.present_format, g_ss.format);               // which is the target's (§1.13)
    CHECK_RES(gfxhost_vk_surface_set(e.inst, VK_NULL_HANDLE, 0, 0), GFXHOST_OK);   // create's surface released
    vkDestroySurfaceKHR(vki, a, NULL);
    CHECK_RES(gfxhost_vk_handles(e.inst, &vh), GFXHOST_OK);
    EXPECT_EQ(vh.present_format, VK_FORMAT_UNDEFINED);
    nvs_present(s, 1);
    EXPECT_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    nvs_close(s);
    b2_destroy(&e);
    // (vki stays: the C0 bridge's core keeps its VkDevice on it past destroy, D12; the process ends the test)
}

static void t_caps_driver_name(void) {   // §1.4 r11: caps.driver_name is the driver's driverName, driver_id its id
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostCaps caps;
    memset(&caps, 0x5A, sizeof caps);
    caps.size = (uint32_t)sizeof caps;
    CHECK_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    GfxhostVkHandles vh = { .size = sizeof vh };
    CHECK_RES(gfxhost_vk_handles(inst, &vh), GFXHOST_OK);
    VkPhysicalDeviceDriverProperties drv = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 pr = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drv };
    PFN_vkGetInstanceProcAddr gipa;                // from the loader at run time: the stub build links no loader
    void *p = b2__next("vkGetInstanceProcAddr");
    memcpy(&gipa, &p, sizeof gipa);
    PFN_vkGetPhysicalDeviceProperties2 props2 =
        (PFN_vkGetPhysicalDeviceProperties2)gipa(vh.instance, "vkGetPhysicalDeviceProperties2");
    CHECK(props2 != NULL);
    props2(vh.phys, &pr);
    CHECK(memchr(caps.driver_name, 0, sizeof caps.driver_name) != NULL);   // NUL-terminated inside the array
    char want[sizeof caps.driver_name];
    size_t n = 0;                                                           // cut to 63 bytes
    while (n < sizeof want - 1 && drv.driverName[n]) n++;
    memcpy(want, drv.driverName, n);
    want[n] = 0;
    EXPECT_STR(caps.driver_name, want);
    EXPECT(caps.driver_name[0] != 0);                                       // lavapipe names itself (llvmpipe)
    EXPECT_EQ(caps.driver_id, (uint32_t)drv.driverID);                      // the id stays the backend's number
    b2_destroy(&e);
}

// §1.15 r24 (HOST_ABI 8): the version-1 GfxhostVkHandles (up to present_format, a HOST_ABI 7 port's) is accepted
// and only that part written; the full struct gets the path: 1.3 by default on the CI driver
static void t_vk_handles_path_fields(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    const uint32_t v1 = (uint32_t)(offsetof(GfxhostVkHandles, present_format) + sizeof(uint32_t));
    struct { GfxhostVkHandles v; uint8_t tail[16]; } vh;
    memset(&vh, 0x5A, sizeof vh);
    vh.v.size = v1;
    CHECK_RES(gfxhost_vk_handles(inst, &vh.v), GFXHOST_OK);
    EXPECT_EQ(vh.v.size, v1);
    EXPECT(vh.v.device != VK_NULL_HANDLE);
    const uint8_t *b = (const uint8_t *)&vh;
    for (size_t i = v1; i < sizeof vh; i++) CHECKF(b[i] == 0x5A, "vk_handles wrote byte %zu past a version-1 size", i);
    EXPECT(!GFXHOST_HAS(&vh.v, GfxhostVkHandles, vk_flags));
    vh.v.size = (uint32_t)sizeof vh.v;
    CHECK_RES(gfxhost_vk_handles(inst, &vh.v), GFXHOST_OK);
    EXPECT(GFXHOST_HAS(&vh.v, GfxhostVkHandles, vk_flags));
    EXPECT_EQ(vh.v.effective_api_version, (uint32_t)VK_API_VERSION_1_3);
    EXPECT_EQ(vh.v.vk_flags & GFXHOST_VK_KHR_ENTRY_POINTS, 0u);
    EXPECT(vh.v.api_version >= vh.v.effective_api_version);
    b2_destroy(&e);
}

// §1.15 r24: NXGLUE_DEBUG_TEST=force_vk12=1 (user only, test) takes the 1.2 + extensions path on a 1.3 driver: handles say
// 1.2 and KHR entry points (t_script_present_rotated_vk12 runs a frame on it)
static void t_vk_force12_path(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting set[1] = { { .size = sizeof set[0], .key = "NXGLUE_DEBUG_TEST:force_vk12", .value = "1" } };
    e.cfg.settings = set;
    e.cfg.setting_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    GfxhostVkHandles vh = { .size = sizeof vh };
    CHECK_RES(gfxhost_vk_handles(inst, &vh), GFXHOST_OK);
    EXPECT_EQ(vh.effective_api_version, (uint32_t)VK_API_VERSION_1_2);
    EXPECT_EQ(vh.vk_flags & GFXHOST_VK_KHR_ENTRY_POINTS, GFXHOST_VK_KHR_ENTRY_POINTS);
    EXPECT(vh.api_version >= (uint32_t)VK_API_VERSION_1_3);   // (the driver's own version is unchanged)
    b2_destroy(&e);
}

// §1.15 r48: no version floor. NXGLUE_DEBUG_TEST=force_vk12=11 uses the device at 1.1 (the 1.2 commands by their KHR names);
// SPIR-V by the rules (1.6 by default, 1.4 or 1.3 at 1.1, NXGLUE_DEBUG_TEST=spirv_max lowers it); a hidden required feature
// refuses the device by name, hidden optional ones leave it usable without them
static void t_vk_caps_table(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostVkHandles vh = { .size = sizeof vh };
    CHECK_RES(gfxhost_vk_handles(inst, &vh), GFXHOST_OK);
    EXPECT(GFXHOST_HAS(&vh, GfxhostVkHandles, vk_features));
    EXPECT_EQ(vh.spirv_version, vh.effective_api_version >= (uint32_t)VK_API_VERSION_1_3 ? 0x00010600u : 0x00010500u);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s11[2] = { { .size = sizeof s11[0], .key = "NXGLUE_DEBUG_TEST:force_vk12", .value = "11" },
                              { .size = sizeof s11[0], .key = "NXGLUE_DEBUG_FACT:vk_hide", .value = "maintenance4,shaderTerminateInvocation" } };
    e.cfg.settings = s11, e.cfg.setting_count = 2;
    inst = b2_create(&e);
    vh = (GfxhostVkHandles){ .size = sizeof vh };
    CHECK_RES(gfxhost_vk_handles(inst, &vh), GFXHOST_OK);
    EXPECT_EQ(vh.effective_api_version, (uint32_t)VK_API_VERSION_1_1);
    EXPECT_EQ(vh.vk_flags, GFXHOST_VK_KHR_ENTRY_POINTS | GFXHOST_VK_KHR12_ENTRY_POINTS);
    EXPECT(vh.spirv_version == 0x00010300u || vh.spirv_version == 0x00010400u);   // (1.4 with VK_KHR_spirv_1_4)
    EXPECT_EQ(vh.vk_features & (GFXHOST_VK_FEAT_MAINTENANCE4 | GFXHOST_VK_FEAT_TERMINATE), 0u);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s13[1] = { { .size = sizeof s13[0], .key = "NXGLUE_DEBUG_TEST:spirv_max", .value = "13" } };
    e.cfg.settings = s13, e.cfg.setting_count = 1;
    inst = b2_create(&e);
    vh = (GfxhostVkHandles){ .size = sizeof vh };
    CHECK_RES(gfxhost_vk_handles(inst, &vh), GFXHOST_OK);
    EXPECT_EQ(vh.spirv_version, 0x00010300u);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting sdr[1] = { { .size = sizeof sdr[0], .key = "NXGLUE_DEBUG_FACT:vk_hide", .value = "dynamicRendering" } };
    e.cfg.settings = sdr, e.cfg.setting_count = 1;
    b2_create_fails(&e, GFXHOST_E_DEVICE);
}

static const th_case cases[] = {
    TH_CASE(t_vk_caps_table, "CONTRACTS §1.15 r48 feature table: FORCE_VK12=11, SPIRV_MAX, VK_HIDE"),
    TH_CASE(t_vk_handles_path_fields, "CONTRACTS §1.15 r24 vk_handles path fields, version-1 size; HOST_ABI 8"),
    TH_CASE(t_vk_force12_path, "CONTRACTS §1.15 r24 NXGLUE_DEBUG_TEST=force_vk12"),
    TH_CASE(t_vk_present_target_refusals, "CONTRACTS §1.13, §0 C1 / C5; N3.6"),
    TH_CASE(t_surface_release_point, "CONTRACTS §1.4 r10, §2.6 r10 (B3)"),
    TH_CASE(t_surface_target_is_output, "CONTRACTS §1.4 vk_surface_set, §1.13 (B3 C3)"),
    TH_CASE(t_surface_at_create, "CONTRACTS §2.6 ATTACHED at create, §1.4 release point, gfxhost_vulkan.h (B3 C3)"),
    TH_CASE(t_caps_driver_name, "CONTRACTS §1.4 r11 caps; HOST_ABI 4"),
};
TH_MAIN(cases)
