// tests/b2/t_script.c: the scripted guest itself (CONTRACTS §8) on lavapipe, through the C0 core
// bridge of a testing library: NVN entry points by name, objects and buffers in an identity-mapped
// heap region, the worked example. Every test is its own process (the bridge's core is a process singleton).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "nvnscript.h"

// the core's knobs for a deterministic run on the calling thread (as tests/capture/run.sh): no render thread, shader
// builds and submits inline
static const GfxhostSetting g_knobs[] = {
    { .size = sizeof(GfxhostSetting), .origin = GFXHOST_SETTING_ORIGIN_USER, .key = "NXGLUE_DEBUG_FEATURE:render_thread", .value = "0" },
    { .size = sizeof(GfxhostSetting), .origin = GFXHOST_SETTING_ORIGIN_USER, .key = "NXGLUE_DEBUG_FEATURE:sync_shaders", .value = "1" },
    { .size = sizeof(GfxhostSetting), .origin = GFXHOST_SETTING_ORIGIN_USER, .key = "NXGLUE_DEBUG_TEST:sync_submit", .value = "1" },
};
static GfxhostGuestRegion g_heap;

static NvsScript *script_env(B2Env *e) {
    b2_env_init(e, B2_SYNC);
    nvs_heap_region(&g_heap, 1, 64ull << 20);
    e->cfg.regions = &g_heap;
    e->cfg.region_count = 1;
    e->cfg.settings = g_knobs;
    e->cfg.setting_count = (uint32_t)(sizeof g_knobs / sizeof g_knobs[0]);
    GfxhostInstance *inst = b2_create(e);
    if (gfxhost_proc(inst, "nvnDeviceInitialize") == NULL)
        M1B_TEST("no NVN entry points: the stage-A core links LASRecomp until M1b (a library without the C0 bridge)");
    return nvs_open(inst, 1);
}
static GfxhostResult run(NvsScript *s, const char *text) { return nvs_run(s, text, strlen(text)); }

static void t_script_table_and_objects(void) {   // §8: object sizes from the table; calls checked against it
    EXPECT(nvs_obj_size("NVNdevice") >= NVS_OBJ_MIN);
    EXPECT(nvs_obj_size("NVNtextureBuilder") >= 64);
    EXPECT_EQ(nvs_obj_size("NVNnoSuchType"), 0);
    EXPECT_EQ(nvs_obj_size("device"), 0);
    EXPECT(nvs__row("nvnDeviceInitialize") != NULL);
    EXPECT(nvs__row("nvnB2NoSuchEntryPoint") == NULL);
}

static void t_script_errors(void) {   // §8: a bad or failing line is E_INVALID, and nvs_error names the line
    B2Env e;
    NvsScript *s = script_env(&e);
    static const char *const bad[] = {
        "frobnicate 1",                        // unknown statement
        "$a = alloc",                          // missing size
        "$a = alloc 64 align 3",               // not a power of two
        "$o = obj NVNnoSuchType",              // no call names it
        "call nvnB2NoSuchEntryPoint 1",        // not in the table
        "write $nope+0 u32 1",                 // unknown variable
        "$a = alloc 16\nwrite $a+0 u16 1",     // unknown width
        "$a = alloc 16\nupload $a+0 bogus:1 4",// bad generator spec
        "$a = alloc 16\nshader $a no-such-id", // unknown shader id
        "expect 1 == 2",                       // a failing expect
        "expect == 2",                         // no left side
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        EXPECT_RES(run(s, bad[i]), GFXHOST_E_INVALID);
        EXPECT(strncmp(nvs_error(s), "line ", 5) == 0);
    }
    EXPECT_RES(run(s, "$a = alloc 16\nexpect line2 == 2"), GFXHOST_E_INVALID);
    EXPECT(strncmp(nvs_error(s), "line 2:", 7) == 0);
    // the good forms
    EXPECT_RES(run(s, "# a comment\n\n$c = alloc 32 align 16   # trailing comment\n"), GFXHOST_OK);
    EXPECT_RES(run(s, "$a = alloc 32 align 16\nwrite $a+4 u32 0x1234\nexpect u32 $a+4 == 0x1234\n"
                      "write $a+8 f32 1.5\nexpect u32 $a+8 == 0x3fc00000\nwrite $a+16 u64 $a\nexpect u64 $a+16 == $a\n"
                      "upload $a+24 seq:1:3 4\nexpect u32 $a+24 == 0x06050403"), GFXHOST_OK);
    EXPECT_EQ(nvs_var(s, "$a") % 16, 0);
    nvs_close(s);
    b2_destroy(&e);
}

// The worked example (CONTRACTS §8) as far as C1 goes: device, queue, pool, a 64x64 RGBA8 texture with an upload,
// a command buffer that clears it and copies it into pool memory, a submit, QueueFinish, and the copy read back from
// guest memory. The draw (shaders through `shader`), the window present and `frames` / `stats` are C2.
static const char g_example[] =
    "$devb = obj NVNdeviceBuilder\n"
    "call nvnDeviceBuilderSetDefaults $devb\n"
    "call nvnDeviceBuilderSetFlags $devb 0\n"
    "$dev = obj NVNdevice\n"
    "expect call nvnDeviceInitialize $dev $devb == 1\n"
    "$qb = obj NVNqueueBuilder\n"
    "call nvnQueueBuilderSetDevice $qb $dev\n"
    "call nvnQueueBuilderSetDefaults $qb\n"
    "$q = obj NVNqueue\n"
    "expect call nvnQueueInitialize $q $qb == 1\n"
    "$poolmem = alloc 0x200000 align 0x1000\n"
    "$pb = obj NVNmemoryPoolBuilder\n"
    "call nvnMemoryPoolBuilderSetDevice $pb $dev\n"
    "call nvnMemoryPoolBuilderSetDefaults $pb\n"
    "call nvnMemoryPoolBuilderSetStorage $pb $poolmem 0x200000\n"
    "$pool = obj NVNmemoryPool\n"
    "expect call nvnMemoryPoolInitialize $pool $pb == 1\n"
    "$tb = obj NVNtextureBuilder\n"
    "call nvnTextureBuilderSetDevice $tb $dev\n"
    "call nvnTextureBuilderSetDefaults $tb\n"
    "call nvnTextureBuilderSetSize2D $tb 64 64\n"
    "call nvnTextureBuilderSetFormat $tb 0x25                     # RGBA8 (formats.c)\n"
    "call nvnTextureBuilderSetStorage $tb $pool 0\n"
    "$tex = obj NVNtexture\n"
    "expect call nvnTextureInitialize $tex $tb == 1\n"
    "upload $poolmem+0 seq:1:0 16384                              # level 0, as the guest would write it\n"
    "$cb = obj NVNcommandBuffer\n"
    "expect call nvnCommandBufferInitialize $cb $dev == 1\n"
    "call nvnCommandBufferAddCommandMemory $cb $pool 0x100000 0x40000   # pool, offset, size\n"
    "call nvnCommandBufferBeginRecording $cb\n"
    "$rt = alloc 8\n"
    "write $rt+0 u64 $tex\n"
    "call nvnCommandBufferSetRenderTargets $cb 1 $rt 0 0 0\n"
    "call nvnCommandBufferSetViewport $cb 0 0 64 64\n"
    "call nvnCommandBufferSetScissor $cb 0 0 64 64\n"
    "$color = alloc 16 align 16\n"
    "write $color+0 f32 1.0\n"
    "write $color+4 f32 0.0\n"
    "write $color+8 f32 1.0\n"
    "write $color+12 f32 1.0\n"
    "call nvnCommandBufferClearColor $cb 0 $color 0xF\n"
    "$region = alloc 24\n"
    "write $region+12 u32 64\n"
    "write $region+16 u32 64\n"
    "write $region+20 u32 1\n"
    "$va = call nvnMemoryPoolGetBufferAddress $pool\n"
    "call nvnCommandBufferCopyTextureToBuffer $cb $tex 0 $region $va+0x180000 0\n"
    "$handle = call nvnCommandBufferEndRecording $cb\n"
    "$handles = alloc 8\n"
    "write $handles+0 u64 $handle\n"
    "call nvnQueueSubmitCommands $q 1 $handles                    # queue, count, pointer to the handles\n"
    "call nvnQueueFinish $q\n"
    "expect u32 $poolmem+0x180000 == 0xffff00ff                   # (255, 0, 255, 255): the clear, copied out\n"
    "expect u32 $poolmem+0x183ffc == 0xffff00ff                   # the last texel\n";

static void t_script_worked_example(void) {   // F6.23 acceptance (the C1 part)
    B2Env e;
    NvsScript *s = script_env(&e);
    GfxhostResult r = run(s, g_example);
    if (r != GFXHOST_OK) th__report(__FILE__, __LINE__, "the worked example: %s", nvs_error(s)), th__soft_failures++;
    nvs_close(s);
    b2_destroy(&e);
}

// The rest of the worked example (C2): the window, the present, frames, stats. The draw waits for the program and
// texture binding lines (comments in §8 until M1b; emit-vs-fullscreen is in mx.h), so the frame has none (draws 0)
static void t_script_example_present(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostFrameRecord fr;
    memset(&fr, 0, sizeof fr);
    fr.size = (uint32_t)sizeof fr;
    nvs_present(s, 1);
    EXPECT_RES(gfxhost_stats(e.inst, 0, &fr), GFXHOST_E_NOT_FOUND);   // recorded, not run (MANUAL_RENDER)
    CHECK_RES(run(s, "$n = frames 1\nexpect $n == 1\nexpect stats.serial == 1\nexpect stats.draws == 0\n$m = frames 1\nexpect $m == 0"),
              GFXHOST_OK);
    CHECK_RES(gfxhost_stats(e.inst, 1, &fr), GFXHOST_OK);
    EXPECT_EQ(fr.frame, 1);
    EXPECT_EQ(fr.serial, 1);
    EXPECT(fr.presented_ns != 0);
    nvs_close(s);
    b2_destroy(&e);
}

// The present target: the guest clears its window texture to magenta and presents it; inside
// present_record the port copies the target out (as a port reading back its menu would), so the target holds the
// presented texture, at its size, in COLOR_ATTACHMENT_OPTIMAL (§1.13)
static const char g_clear_tex[] =
    "$cb = obj NVNcommandBuffer\nexpect call nvnCommandBufferInitialize $cb $dev == 1\n"
    "call nvnCommandBufferAddCommandMemory $cb $pool 0x20000 0x10000\ncall nvnCommandBufferBeginRecording $cb\n"
    "$rt = alloc 8\nwrite $rt+0 u64 $tex\ncall nvnCommandBufferSetRenderTargets $cb 1 $rt 0 0 0\n"
    "call nvnCommandBufferSetViewport $cb 0 0 64 64\ncall nvnCommandBufferSetScissor $cb 0 0 64 64\n"
    "$color = alloc 16 align 16\nwrite $color+0 f32 1.0\nwrite $color+4 f32 0.0\nwrite $color+8 f32 1.0\n"
    "write $color+12 f32 1.0\ncall nvnCommandBufferClearColor $cb 0 $color 0xF\n"
    "$handle = call nvnCommandBufferEndRecording $cb\n$handles = alloc 8\nwrite $handles+0 u64 $handle\n"
    "call nvnQueueSubmitCommands $q 1 $handles\n";
typedef struct PtCopy {
    GfxhostInstance *inst;
    VkBuffer buf;
    int calls;
    GfxhostResult r;
    uint32_t w, h;
} PtCopy;
static PtCopy g_pt;
static void pt_copy_out(void *ctx, const GfxhostPresentTarget *t) {
    (void)ctx;
    g_pt.calls++;
    GfxhostVkPresentTarget v;
    memset(&v, 0, sizeof v);
    v.size = (uint32_t)sizeof v;
    g_pt.r = gfxhost_vk_present_target(g_pt.inst, t, &v);
    if (g_pt.r != GFXHOST_OK) return;
    g_pt.w = t->width, g_pt.h = t->height;
    VkImageMemoryBarrier b = { .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = v.image, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(v.cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL,
                         0, NULL, 1, &b);
    VkBufferImageCopy c = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                            .imageExtent = { t->width, t->height, 1 } };
    vkCmdCopyImageToBuffer(v.cb, v.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_pt.buf, 1, &c);
    b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT, b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    vkCmdPipelineBarrier(v.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL,
                         0, NULL, 1, &b);
}
static void t_script_present_target(void) {   // header present_record; CONTRACTS §1.13 gfxhost_vk_present_target
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.host.present_record = pt_copy_out;
    memset(&g_pt, 0, sizeof g_pt);
    NvsScript *s = nvs_frames_start(&e);
    g_pt.inst = e.inst;
    GfxhostVkHandles h;
    memset(&h, 0, sizeof h);
    h.size = (uint32_t)sizeof h;
    CHECK_RES(gfxhost_vk_handles(e.inst, &h), GFXHOST_OK);
    // a host-visible buffer for the 64x64 RGBA8 copy (the port's own memory)
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64 * 64 * 4,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    CHECK(vkCreateBuffer(h.device, &bi, NULL, &g_pt.buf) == VK_SUCCESS);
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(h.device, g_pt.buf, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(h.phys, &mp);
    uint32_t ti = UINT32_MAX;
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp.memoryTypeCount && ti == UINT32_MAX; i++)
        if ((mr.memoryTypeBits >> i & 1u) && (mp.memoryTypes[i].propertyFlags & want) == want) ti = i;
    CHECK(ti != UINT32_MAX);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = ti };
    VkDeviceMemory mem;
    CHECK(vkAllocateMemory(h.device, &ai, NULL, &mem) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(h.device, g_pt.buf, mem, 0) == VK_SUCCESS);
    void *map = NULL;
    CHECK(vkMapMemory(h.device, mem, 0, VK_WHOLE_SIZE, 0, &map) == VK_SUCCESS);
    memset(map, 0, 64 * 64 * 4);
    CHECK_RES(run(s, g_clear_tex), GFXHOST_OK);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    CHECKF(g_pt.calls == 1, "present_record ran %d times for one frame", g_pt.calls);
    CHECK_RES(g_pt.r, GFXHOST_OK);
    EXPECT_EQ(g_pt.w, 64);
    EXPECT_EQ(g_pt.h, 64);
    vkDeviceWaitIdle(h.device);   // (no other thread uses the queue here: the frames run on this one)
    const uint32_t *px = map;
    EXPECT_EQ(px[0], 0xffff00ffu);           // (255, 0, 255, 255): the guest's clear, copied in by the library
    EXPECT_EQ(px[64 * 64 - 1], 0xffff00ffu);
    vkUnmapMemory(h.device, mem);
    vkDestroyBuffer(h.device, g_pt.buf, NULL);
    vkFreeMemory(h.device, mem, NULL);
    nvs_close(s);
    b2_destroy(&e);
}

// CONTRACTS §1.6 present_set rotation: the content's quarter turn clockwise. The left half
// of the 64 x 64 clear (crop 0, 0, 0.5, 1: 32 x 64) turned once is 64 x 32, fitted into the 64 x 64 target: rows
// 16 .. 47 hold the guest's magenta, the rows above and below are the bars (bars_rgba, here opaque green)
// (r24) vk12: the same frame with NXGLUE_DEBUG_TEST=force_vk12=1: the core's clear and present and the library's rotation pass
// on the 1.2 + extensions path (KHR / EXT entry points, SPIR-V 1.5), the same pixels
static void present_rotated(int vk12) {
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    // (r48) vk12 = 11: the device used at 1.1, SPIR-V 1.3, maintenance4 and terminate hidden (malisx2-shaped)
    GfxhostSetting set[3] = { { .size = sizeof set[0], .key = "NXGLUE_DEBUG_TEST:force_vk12", .value = vk12 == 11 ? "11" : "1" },
                              { .size = sizeof set[0], .key = "NXGLUE_DEBUG_TEST:spirv_max", .value = "13" },
                              { .size = sizeof set[0], .key = "NXGLUE_DEBUG_FACT:vk_hide", .value = "maintenance4,shaderTerminateInvocation" } };
    if (vk12) e.cfg.settings = set, e.cfg.setting_count = vk12 == 11 ? 3 : 1;
    e.host.present_record = pt_copy_out;
    memset(&g_pt, 0, sizeof g_pt);
    NvsScript *s = nvs_frames_start(&e);
    g_pt.inst = e.inst;
    GfxhostVkHandles h = { .size = sizeof h };
    CHECK_RES(gfxhost_vk_handles(e.inst, &h), GFXHOST_OK);
    EXPECT_EQ(h.vk_flags & GFXHOST_VK_KHR_ENTRY_POINTS, vk12 ? GFXHOST_VK_KHR_ENTRY_POINTS : 0u);
    EXPECT_EQ(h.effective_api_version, vk12 == 11 ? (uint32_t)VK_API_VERSION_1_1 : vk12 ? (uint32_t)VK_API_VERSION_1_2
                                                                                  : (uint32_t)VK_API_VERSION_1_3);
    EXPECT_EQ(h.vk_flags & GFXHOST_VK_KHR12_ENTRY_POINTS, vk12 == 11 ? GFXHOST_VK_KHR12_ENTRY_POINTS : 0u);
    if (vk12 == 11) EXPECT_EQ(h.spirv_version, 0x00010300u);
    if (vk12 == 11) EXPECT_EQ(h.vk_features & (GFXHOST_VK_FEAT_MAINTENANCE4 | GFXHOST_VK_FEAT_TERMINATE), 0u);
    VkBufferCreateInfo bi = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 64 * 64 * 4,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    CHECK(vkCreateBuffer(h.device, &bi, NULL, &g_pt.buf) == VK_SUCCESS);
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(h.device, g_pt.buf, &mr);
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(h.phys, &mp);
    uint32_t ti = UINT32_MAX;
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < mp.memoryTypeCount && ti == UINT32_MAX; i++)
        if ((mr.memoryTypeBits >> i & 1u) && (mp.memoryTypes[i].propertyFlags & want) == want) ti = i;
    CHECK(ti != UINT32_MAX);
    VkMemoryAllocateInfo ai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size, .memoryTypeIndex = ti };
    VkDeviceMemory mem;
    CHECK(vkAllocateMemory(h.device, &ai, NULL, &mem) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(h.device, g_pt.buf, mem, 0) == VK_SUCCESS);
    void *map = NULL;
    CHECK(vkMapMemory(h.device, mem, 0, VK_WHOLE_SIZE, 0, &map) == VK_SUCCESS);
    memset(map, 0, 64 * 64 * 4);
    GfxhostPresentState ps;
    memset(&ps, 0, sizeof ps);
    ps.size = (uint32_t)sizeof ps;
    ps.set = GFXHOST_PRESENT_ROTATION | GFXHOST_PRESENT_CROP | GFXHOST_PRESENT_BARS | GFXHOST_PRESENT_FILTER;
    ps.rotation = GFXHOST_ROTATE_90;
    ps.crop[0] = 0.0f, ps.crop[1] = 0.0f, ps.crop[2] = 0.5f, ps.crop[3] = 1.0f;
    ps.bars_rgba = 0x00FF00FFu;
    ps.filter = GFXHOST_FILTER_NEAREST;
    CHECK_RES(gfxhost_present_set(e.inst, &ps), GFXHOST_OK);
    CHECK_RES(run(s, g_clear_tex), GFXHOST_OK);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    CHECK_RES(g_pt.r, GFXHOST_OK);
    EXPECT_EQ(g_pt.w, 64);                   // (a square texture turned: still 64 x 64)
    EXPECT_EQ(g_pt.h, 64);
    vkDeviceWaitIdle(h.device);
    const uint32_t *px = map;
    EXPECT_EQ(px[0], 0xff00ff00u);           // row 0: the bars (0, 255, 0, 255)
    EXPECT_EQ(px[15 * 64 + 63], 0xff00ff00u);
    EXPECT_EQ(px[16 * 64 + 0], 0xffff00ffu); // rows 16 .. 47: the turned crop, all of the width
    EXPECT_EQ(px[47 * 64 + 63], 0xffff00ffu);
    EXPECT_EQ(px[48 * 64 + 0], 0xff00ff00u);
    vkUnmapMemory(h.device, mem);
    vkDestroyBuffer(h.device, g_pt.buf, NULL);
    vkFreeMemory(h.device, mem, NULL);
    nvs_close(s);
    b2_destroy(&e);
}
static void t_script_present_rotated(void) { present_rotated(0); }
static void t_script_present_rotated_vk12(void) { present_rotated(1); }
static void t_script_present_rotated_vk11(void) { present_rotated(11); }

// CONTRACTS §1.6 set_render_scale: "next recorded present; targets are re-created lazily".
// The presented texture is a 64 x 36 render target (16:9: the stage-A core scales such targets); a scale in present
// P's state sizes the targets of the frames after P, so frame P still has the old size and P + 1 the new one
static const char g_rt169[] =
    "$tb2 = obj NVNtextureBuilder\ncall nvnTextureBuilderSetDevice $tb2 $dev\ncall nvnTextureBuilderSetDefaults $tb2\n"
    "call nvnTextureBuilderSetSize2D $tb2 64 36\ncall nvnTextureBuilderSetFormat $tb2 0x25\n"
    "call nvnTextureBuilderSetFlags $tb2 8\ncall nvnTextureBuilderSetStorage $tb2 $pool 0x10000\n"
    "$tex2 = obj NVNtexture\nexpect call nvnTextureInitialize $tex2 $tb2 == 1\n"
    "$texs2 = alloc 8\nwrite $texs2+0 u64 $tex2\n"
    "$wb2 = obj NVNwindowBuilder\ncall nvnWindowBuilderSetDevice $wb2 $dev\ncall nvnWindowBuilderSetDefaults $wb2\n"
    "call nvnWindowBuilderSetTextures $wb2 1 $texs2\n$win2 = obj NVNwindow\nexpect call nvnWindowInitialize $win2 $wb2 == 1\n";
static const char g_present2[] = "call nvnWindowAcquireTexture $win2 0 $idx\ncall nvnQueuePresentTexture $q $win2 0\n";
static uint32_t g_sw, g_sh;
static void scale_seen(void *ctx, const GfxhostPresentTarget *t) { (void)ctx; g_sw = t->width, g_sh = t->height; }
static void present2(NvsScript *s, GfxhostInstance *inst) {
    CHECK_RES(run(s, g_present2), GFXHOST_OK);
    CHECK_EQ(gfxhost_test_run_frames(inst, 1), 1);
}
static void t_script_render_scale(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.host.present_record = scale_seen;
    NvsScript *s = nvs_frames_start(&e);
    CHECK_RES(run(s, g_rt169), GFXHOST_OK);
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 64);                                              // MATCH without a surface: the game's size
    EXPECT_EQ(g_sh, 36);
    GfxhostRenderScale rs = { .size = sizeof rs, .mode = GFXHOST_SCALE_FACTOR, .factor = 2.0f };
    CHECK_RES(gfxhost_set_render_scale(e.inst, &rs), GFXHOST_OK);
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 64);                                              // P: drawn before the scale was in a present
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 128);                                             // P + 1: the target re-created at 2x
    EXPECT_EQ(g_sh, 72);
    rs = (GfxhostRenderScale){ .size = sizeof rs, .mode = GFXHOST_SCALE_FIXED, .width = 96, .height = 54 };
    CHECK_RES(gfxhost_set_render_scale(e.inst, &rs), GFXHOST_OK);
    present2(s, e.inst);
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 96);                                              // FIXED: the presented texture at width x height
    EXPECT_EQ(g_sh, 54);
    rs = (GfxhostRenderScale){ .size = sizeof rs, .mode = GFXHOST_SCALE_MATCH };
    CHECK_RES(gfxhost_set_render_scale(e.inst, &rs), GFXHOST_OK);
    present2(s, e.inst);
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 64);
    EXPECT_EQ(g_sh, 36);
    EXPECT_EQ(gfxhost_device_state(e.inst), GFXHOST_DEVICE_OK);
    nvs_close(s);
    b2_destroy(&e);
}

// CONTRACTS §1.6 markers: a marker goes into the guest's command buffer, found by its address
// or as the one this thread records (CURRENT), and acts when the executor reaches it, in the frame that runs it; a
// resubmitted buffer replays it. The presented texture is 64 x 36, so a quarter turn shows as a 36 x 64 target.
static const char g_mk_begin[] =
    "$cb = obj NVNcommandBuffer\nexpect call nvnCommandBufferInitialize $cb $dev == 1\n"
    "call nvnCommandBufferAddCommandMemory $cb $pool 0x20000 0x10000\ncall nvnCommandBufferBeginRecording $cb\n";
static const char g_mk_end[] =
    "$handle = call nvnCommandBufferEndRecording $cb\n$handles = alloc 8\nwrite $handles+0 u64 $handle\n"
    "call nvnQueueSubmitCommands $q 1 $handles\n";
static GfxhostRuleState mk_rule(GfxhostInstance *inst, uint32_t id) {
    GfxhostRuleState st;
    memset(&st, 0, sizeof st);
    st.size = (uint32_t)sizeof st;
    CHECK_RES(gfxhost_rule_state(inst, id, &st), GFXHOST_OK);
    return st;
}
static void t_marker_success_paths(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    static GfxhostPlugin pl;
    static GfxhostShaderRule r[2];
    static const GfxhostPlugin *pls[1];
    nvs_frames_init(&e, &heap);
    b2_plugin(&pl, "b2-markers");
    b2_rule(&r[0], GFXHOST_STAGE_FS, b2_hash(7), GFXHOST_Q_SKIP);     // draw-time
    b2_rule(&r[1], GFXHOST_STAGE_FS, b2_hash(8), GFXHOST_Q_NO_OPT);   // translation
    pl.rules = r;
    pl.rule_count = 2;
    pls[0] = &pl;
    e.cfg.plugins = pls;
    e.cfg.plugin_count = 1;
    e.host.present_record = scale_seen;
    NvsScript *s = nvs_frames_start(&e);
    uint32_t dt = gfxhost_plugin_rule_id(e.inst, 1, 0), tr = gfxhost_plugin_rule_id(e.inst, 1, 1);
    CHECK(dt != 0 && tr != 0);
    CHECK_RES(run(s, g_rt169), GFXHOST_OK);
    CHECK_RES(run(s, g_mk_begin), GFXHOST_OK);
    const uint64_t cb = nvs_var(s, "cb");
    GfxhostPresentState ps;
    memset(&ps, 0, sizeof ps);
    ps.size = (uint32_t)sizeof ps;
    ps.set = GFXHOST_PRESENT_ROTATION;
    ps.rotation = GFXHOST_ROTATE_90;
    CHECK_RES(gfxhost_present_set_at(e.inst, GFXHOST_CMDBUF_CURRENT, &ps), GFXHOST_OK);   // (this thread records $cb)
    const GfxhostRuleState st0 = mk_rule(e.inst, dt);
    CHECK_RES(gfxhost_rule_enable_at(e.inst, cb, dt, 0), GFXHOST_OK);
    GfxhostRuleState st = mk_rule(e.inst, dt);
    EXPECT_EQ(st.enabled, 0);
    EXPECT_EQ(st.generation, st0.generation + 1);                     // §2.4: PENDING, gen+1, until the marker runs
    EXPECT_EQ(st.applied_generation, st0.applied_generation);
    EXPECT_RES(gfxhost_rule_enable_at(e.inst, cb, tr, 0), GFXHOST_E_UNSUPPORTED);
    EXPECT_RES(gfxhost_rule_enable_at(e.inst, cb, 0xFFFFFFF0u, 0), GFXHOST_E_NOT_FOUND);
    EXPECT_RES(gfxhost_cmd_marker(e.inst, cb, 1, 42), GFXHOST_OK);
    EXPECT_RES(gfxhost_signal(e.inst, GFXHOST_CMDBUF_CURRENT, 0xFFFFu, 1), GFXHOST_OK);   // unknown sig: ignored
    GfxhostScene sc;
    memset(&sc, 0, sizeof sc);
    sc.size = (uint32_t)sizeof sc;
    EXPECT_RES(gfxhost_scene_set(e.inst, cb, &sc), GFXHOST_OK);
    CHECK_RES(run(s, g_mk_end), GFXHOST_OK);
    EXPECT_RES(gfxhost_present_set_at(e.inst, cb, &ps), GFXHOST_E_NOT_RECORDING);          // ended
    EXPECT_RES(gfxhost_present_set_at(e.inst, GFXHOST_CMDBUF_CURRENT, &ps), GFXHOST_E_NOT_RECORDING);
    EXPECT_RES(gfxhost_present_set_at(e.inst, 0xDEAD0000ull, &ps), GFXHOST_E_NOT_FOUND);
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 36);                                              // the marker's quarter turn, in its frame
    EXPECT_EQ(g_sh, 64);
    st = mk_rule(e.inst, dt);
    EXPECT_EQ(st.applied_generation, st.generation);                  // APPLIED at the marker
    EXPECT_EQ(st.applied_serial, 1);                                  // the present that carried it
    ps.rotation = GFXHOST_ROTATE_0;                                   // a plain setter undoes the turn ...
    CHECK_RES(gfxhost_present_set(e.inst, &ps), GFXHOST_OK);
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 64);
    EXPECT_EQ(g_sh, 36);
    CHECK_RES(run(s, "call nvnQueueSubmitCommands $q 1 $handles\n"), GFXHOST_OK);   // ... and the buffer replays it
    present2(s, e.inst);
    EXPECT_EQ(g_sw, 36);
    EXPECT_EQ(g_sh, 64);
    // §2.4: a draw-time rule's plain enable is APPLIED at the next recorded present
    CHECK_RES(gfxhost_rule_enable(e.inst, dt, 1), GFXHOST_OK);
    st = mk_rule(e.inst, dt);
    EXPECT(st.applied_generation != st.generation);
    present2(s, e.inst);
    st = mk_rule(e.inst, dt);
    EXPECT_EQ(st.applied_generation, st.generation);
    EXPECT_EQ(st.applied_serial, 4);
    // §1.6: more than GFXHOST_MAX_MARKERS_PER_DRAW since the plugin's last draw is E_LIMIT, the marker not recorded.
    // $cb has no draw yet, so the marker above still counts: a new recording doesn't start the count again (D27)
    CHECK_RES(run(s, "call nvnCommandBufferBeginRecording $cb\n"), GFXHOST_OK);
    for (uint32_t i = 1; i < GFXHOST_MAX_MARKERS_PER_DRAW; i++)
        CHECK_RES(gfxhost_cmd_marker(e.inst, GFXHOST_CMDBUF_CURRENT, 1, i), GFXHOST_OK);
    EXPECT_RES(gfxhost_cmd_marker(e.inst, cb, 1, 99), GFXHOST_E_LIMIT);
    EXPECT_RES(gfxhost_cmd_marker(e.inst, cb, 2, 99), GFXHOST_E_NOT_FOUND);   // (an unknown plugin first)
    CHECK_RES(run(s, "$h2 = call nvnCommandBufferEndRecording $cb\n"), GFXHOST_OK);
    EXPECT_EQ(gfxhost_device_state(e.inst), GFXHOST_DEVICE_OK);
    nvs_close(s);
    b2_destroy(&e);
}

static void t_script_guest_clock(void) {   // F5.12, F1.6: the core's timestamp reads the instance's guest clock
    B2Env e;
    NvsScript *s = script_env(&e);
    CHECK_RES(run(s, "$t0 = call nvnDeviceGetCurrentTimestampInNanoseconds 0"), GFXHOST_OK);
    uint64_t t0 = nvs_var(s, "t0");
    CHECK_RES(gfxhost_set_guest_clock(e.inst, 1, 1, 3600ull * 1000000000ull), GFXHOST_OK);   // one hour ahead
    CHECK_RES(run(s, "$t1 = call nvnDeviceGetCurrentTimestampInNanoseconds 0"), GFXHOST_OK);
    uint64_t t1 = nvs_var(s, "t1");
    EXPECT(t1 >= t0 + 3600ull * 1000000000ull);
    CHECK_RES(gfxhost_set_guest_clock(e.inst, 1, 2, 3600ull * 1000000000ull), GFXHOST_OK);   // half speed
    CHECK_RES(run(s, "$t2 = call nvnDeviceGetCurrentTimestampInNanoseconds 0"), GFXHOST_OK);
    EXPECT(nvs_var(s, "t2") >= t1);   // never back
    nvs_close(s);
    b2_destroy(&e);
}

static void t_script_usage_nvn_rows(void) {   // CONTRACTS §3 usage manifest: nvn rows and their subsystems (B3)
    B2Env e;
    char path[300];
    snprintf(path, sizeof path, "%s/usage.txt", th_tmpdir());
    b2_env_init(&e, B2_SYNC);
    nvs_heap_region(&g_heap, 1, 64ull << 20);
    e.cfg.regions = &g_heap;
    e.cfg.region_count = 1;
    e.cfg.settings = g_knobs;
    e.cfg.setting_count = (uint32_t)(sizeof g_knobs / sizeof g_knobs[0]);
    e.cfg.usage_manifest = path;
    GfxhostInstance *inst = b2_create(&e);
    if (gfxhost_proc(inst, "nvnDeviceInitialize") == NULL)   // (a lookup: not a call, so not counted)
        M1B_TEST("no NVN entry points: the stage-A core links LASRecomp until M1b (a library without the C0 bridge)");
    NvsScript *s = nvs_open(inst, 1);
    CHECK_RES(run(s, "$devb = obj NVNdeviceBuilder\ncall nvnDeviceBuilderSetDefaults $devb\ncall nvnDeviceBuilderSetDefaults $devb\n"
                     "call nvnDeviceBuilderSetFlags $devb 0\n$dev = obj NVNdevice\nexpect call nvnDeviceInitialize $dev $devb == 1\n"
                     "$qb = obj NVNqueueBuilder\ncall nvnQueueBuilderSetDevice $qb $dev\n"), GFXHOST_OK);
    nvs_close(s);
    b2_destroy(&e);
    FILE *f = fopen(path, "r");
    CHECKF(f != NULL, "no usage manifest at %s", path);
    char line[512], prev[128] = "";
    int rows = 0, sorted = 1, defaults = 0, init = 0, queueb = 0, subs_ok = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, "subsystems\t", 11)) subs_ok = strstr(line, "device") && strstr(line, "queue");
        if (strncmp(line, "nvn\t", 4)) continue;
        rows++;
        char name[128];
        unsigned long long n = 0;
        CHECK(sscanf(line + 4, "%127s %llu", name, &n) == 2);
        if (strcmp(prev, name) >= 0) sorted = 0;
        snprintf(prev, sizeof prev, "%s", name);
        if (!strcmp(name, "nvnDeviceBuilderSetDefaults")) defaults = (int)n;
        if (!strcmp(name, "nvnDeviceInitialize")) init = (int)n;
        if (!strcmp(name, "nvnQueueBuilderSetDevice")) queueb = (int)n;
    }
    fclose(f);
    EXPECT_EQ(rows, 4);   // the four entry points called, each once a row
    EXPECT(sorted);
    EXPECT_EQ(defaults, 2);
    EXPECT_EQ(init, 1);
    EXPECT_EQ(queueb, 1);
    EXPECT(subs_ok);
}

// Readback of the presented image (CONTRACTS §1.7): requested before the frame, WAITING
// until the next executed frame's copy is done, then DONE with EV_TICKET (a = the ticket, b = user); take sizes,
// copies the guest's clear as RGBA8 and retires the ticket (UNKNOWN, then E_STALE)
static uint32_t wait_done(GfxhostInstance *inst, GfxhostTicket t) {
    uint32_t st = 0;
    for (int i = 0; i < 500; i++) {
        CHECK_RES(gfxhost_ticket_state(inst, t, &st, NULL), GFXHOST_OK);
        if (st != GFXHOST_TICKET_WAITING) break;
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    return st;
}
static void t_script_readback_presented(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(e.inst, GFXHOST_EV_TICKET, 8, 0, &q), GFXHOST_OK);
    GfxhostReadbackDesc d = { .size = sizeof d, .what = 1 };
    GfxhostTicket t = GFXHOST_TICKET_NONE;
    EXPECT_RES(gfxhost_readback_request(e.inst, &d, 42, &t), GFXHOST_PENDING);
    CHECK(t != GFXHOST_TICKET_NONE);
    uint32_t st = 0;
    uint64_t user = 0;
    CHECK_RES(gfxhost_ticket_state(e.inst, t, &st, &user), GFXHOST_OK);
    EXPECT_EQ(st, GFXHOST_TICKET_WAITING);
    EXPECT_EQ(user, 42);
    static uint32_t px[64 * 64];
    GfxhostReadbackInfo info = { .size = sizeof info };
    EXPECT_RES(gfxhost_readback_take(e.inst, t, px, sizeof px, &info), GFXHOST_PENDING);   // no frame yet
    CHECK_RES(run(s, g_clear_tex), GFXHOST_OK);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(e.inst, 1), 1);
    CHECK_EQ(wait_done(e.inst, t), GFXHOST_TICKET_DONE);
    GfxhostEvent ev[8];
    CHECK_EQ(gfxhost_events_poll(q, ev, 8), 1);
    EXPECT_EQ(ev[0].kind, 2u);   // (the bit index of GFXHOST_EV_TICKET)
    EXPECT_EQ(ev[0].a, t);
    EXPECT_EQ(ev[0].b, 42);
    EXPECT_RES(gfxhost_readback_take(e.inst, t, px, 64, &info), GFXHOST_E_INVALID);   // too small: info filled
    EXPECT_EQ(info.width, 64);
    EXPECT_EQ(info.height, 64);
    EXPECT_EQ(info.row_pitch, 256);
    EXPECT_EQ(info.nvn_format, 0x25);   // RGBA8
    CHECK_RES(gfxhost_ticket_state(e.inst, t, &st, NULL), GFXHOST_OK);
    EXPECT_EQ(st, GFXHOST_TICKET_DONE);   // (still DONE)
    memset(px, 0, sizeof px);
    CHECK_RES(gfxhost_readback_take(e.inst, t, px, sizeof px, &info), GFXHOST_OK);
    EXPECT_EQ(px[0], 0xffff00ffu);   // (255, 0, 255, 255): the guest's clear
    EXPECT_EQ(px[64 * 64 - 1], 0xffff00ffu);
    CHECK_RES(gfxhost_ticket_state(e.inst, t, &st, &user), GFXHOST_OK);
    EXPECT_EQ(st, GFXHOST_TICKET_UNKNOWN);   // retired
    EXPECT_EQ(user, 0);
    EXPECT_RES(gfxhost_readback_take(e.inst, t, px, sizeof px, &info), GFXHOST_E_STALE);
    // what: only 1 (the presented image) and 2 (a target id; none has one until M1b's targets)
    GfxhostReadbackDesc bad = d;
    bad.what = 3;
    EXPECT_RES(gfxhost_readback_request(e.inst, &bad, 0, &t), GFXHOST_E_INVALID);
    bad.what = 2, bad.target_id = 1;
    EXPECT_RES(gfxhost_readback_request(e.inst, &bad, 0, &t), GFXHOST_E_INVALID);
    bad.size = 0, bad.what = 1;
    EXPECT_RES(gfxhost_readback_request(e.inst, &bad, 0, &t), GFXHOST_E_INVALID);
    gfxhost_events_close(q);
    nvs_close(s);
    b2_destroy(&e);
}

// A presented BGRA8 texture (NVN 0x99) is converted by a blit: the pixels come back as RGBA8 (a red clear reads
// 0xff0000ff, not the swizzled 0xffff0000)
static void t_script_readback_converted(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    GfxhostInstance *inst = b2_create(&e);
    if (gfxhost_proc(inst, "nvnDeviceInitialize") == NULL) M1B_TEST("no NVN entry points (no C0 bridge)");
    NvsScript *s = nvs_open(inst, 1);
    static char setup[sizeof nvs_present_setup];
    memcpy(setup, nvs_present_setup, sizeof setup);
    char *f = strstr(setup, "SetFormat $tb 0x25");
    CHECK(f != NULL);
    memcpy(f + strlen("SetFormat $tb "), "0x99", 4);
    CHECK_RES(nvs_run(s, setup, sizeof setup - 1), GFXHOST_OK);
    static char red[sizeof g_clear_tex];
    memcpy(red, g_clear_tex, sizeof red);
    char *b = strstr(red, "write $color+8 f32 1.0");
    CHECK(b != NULL);
    memcpy(b + strlen("write $color+8 f32 "), "0.0", 3);
    GfxhostReadbackDesc d = { .size = sizeof d, .what = 1 };
    GfxhostTicket t = GFXHOST_TICKET_NONE;
    CHECK_RES(gfxhost_readback_request(inst, &d, 0, &t), GFXHOST_PENDING);
    CHECK_RES(run(s, red), GFXHOST_OK);
    nvs_present(s, 1);
    CHECK_EQ(gfxhost_test_run_frames(inst, 1), 1);
    CHECK_EQ(wait_done(inst, t), GFXHOST_TICKET_DONE);
    static uint32_t px[64 * 64];
    GfxhostReadbackInfo info = { .size = sizeof info };
    CHECK_RES(gfxhost_readback_take(inst, t, px, sizeof px, &info), GFXHOST_OK);
    EXPECT_EQ(info.nvn_format, 0x25);
    EXPECT_EQ(px[0], 0xff0000ffu);
    EXPECT_EQ(px[64 * 64 - 1], 0xff0000ffu);
    nvs_close(s);
    b2_destroy(&e);
}

// GFXHOST_MAX_READBACKS not taken is E_LIMIT; reset cancels the WAITING ones (EV_TICKET each); a cancelled ticket's
// take is E_STALE and frees its slot; a new slot's ticket is not an old value; destroy cancels what is left
static void t_script_readback_limit_reset(void) {
    B2Env e;
    static GfxhostGuestRegion heap;
    NvsScript *s = nvs_frames_env(&e, &heap);
    GfxhostEventQueue *q = NULL;
    CHECK_RES(gfxhost_events_open(e.inst, GFXHOST_EV_TICKET, 16, 0, &q), GFXHOST_OK);
    GfxhostReadbackDesc d = { .size = sizeof d, .what = 1 };
    GfxhostTicket t[GFXHOST_MAX_READBACKS + 1];
    for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS; i++)
        CHECK_RES(gfxhost_readback_request(e.inst, &d, 100 + i, &t[i]), GFXHOST_PENDING);
    EXPECT_RES(gfxhost_readback_request(e.inst, &d, 0, &t[GFXHOST_MAX_READBACKS]), GFXHOST_E_LIMIT);
    gfxhost_reset(e.inst);
    GfxhostEvent ev[16];
    EXPECT_EQ(gfxhost_events_poll(q, ev, 16), GFXHOST_MAX_READBACKS);
    uint32_t st = 0;
    static uint32_t px[64 * 64];
    for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS; i++) {
        CHECK_RES(gfxhost_ticket_state(e.inst, t[i], &st, NULL), GFXHOST_OK);
        EXPECT_EQ(st, GFXHOST_TICKET_CANCELLED);
        EXPECT_RES(gfxhost_readback_take(e.inst, t[i], px, sizeof px, NULL), GFXHOST_E_STALE);
        CHECK_RES(gfxhost_ticket_state(e.inst, t[i], &st, NULL), GFXHOST_OK);
        EXPECT_EQ(st, GFXHOST_TICKET_UNKNOWN);
    }
    GfxhostTicket n = GFXHOST_TICKET_NONE;
    CHECK_RES(gfxhost_readback_request(e.inst, &d, 7, &n), GFXHOST_PENDING);   // a slot again
    for (uint32_t i = 0; i < GFXHOST_MAX_READBACKS; i++) EXPECT(n != t[i]);
    gfxhost_events_close(q);
    nvs_close(s);
    b2_destroy(&e);   // (cancels n, frees the table: the end check)
}

static const th_case cases[] = {
    TH_CASE(t_script_readback_presented, "CONTRACTS §1.7 readback_request / take / ticket_state; §2.2 (C5, D29)"),
    TH_CASE(t_script_readback_converted, "CONTRACTS §1.7 readback_take info.nvn_format (C5, D29)"),
    TH_CASE(t_script_readback_limit_reset, "CONTRACTS §1.7 E_LIMIT; §1.2 reset cancels; §2.2 (C5, D29)"),
    TH_CASE(t_script_table_and_objects, "CONTRACTS §8; F6.23"),
    TH_CASE(t_script_errors, "CONTRACTS §8 script format; F6.23"),
    TH_CASE(t_script_worked_example, "CONTRACTS §8 worked example; F6.23"),
    TH_CASE(t_script_example_present, "CONTRACTS §8 worked example; F6.23 (C2)"),
    TH_CASE(t_script_present_target, "header present_record; CONTRACTS §1.13 (C2b)"),
    TH_CASE(t_script_present_rotated, "CONTRACTS §1.6 present_set rotation, crop, bars (B3 C3, D25)"),
    TH_CASE(t_script_present_rotated_vk12, "CONTRACTS §1.15 r24 NXGLUE_DEBUG_TEST=force_vk12: the same frame on the 1.2 path"),
    TH_CASE(t_script_present_rotated_vk11, "CONTRACTS §1.15 r48 NXGLUE_DEBUG_TEST=force_vk12=11, SPIR-V 1.3, two optional features hidden"),
    TH_CASE(t_script_render_scale, "CONTRACTS §1.6 set_render_scale applied (B3 C3, D26)"),
    TH_CASE(t_marker_success_paths, "CONTRACTS §1.6 markers recorded and replayed; §2.4 (B3, D27)"),
    TH_CASE(t_script_guest_clock, "CONTRACTS §1.6 set_guest_clock; F5.12, F1.6"),
    TH_CASE(t_script_usage_nvn_rows, "CONTRACTS §3 usage manifest (nvn rows); N7.6"),
};
TH_MAIN(cases)
