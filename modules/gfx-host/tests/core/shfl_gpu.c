// tests/core/shfl_gpu.c: the translator's SHFL (translate.c shfl_segment) on a Vulkan device against the reference
// model of Maxwell SHFL (shfl_ref.h). The translator translates a compute program per mode (b and c from registers),
// and BFLY programs with immediates (the subgroup-xor form, and one through the helpers); its helpers and the SHFL
// lines of its output are put into a compute shader that runs every (b, c) case of
// a list in 128-invocation workgroups, each invocation's value naming its subgroup and lane, at every subgroup size the
// device can be asked for (VK_EXT_subgroup_size_control, full subgroups; else its default). Each result and predicate
// is checked against the model with the subgroup size and lane the invocation reports. Needs glslangValidator.
// usage: shfl_gpu [device name substring]    (make test-shfl-gpu; VK_ICD_FILENAMES picks the driver)
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include "shader.h"
#include "../util/mx.h"
#include "shfl_ref.h"

#define VKC(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "%s: %d\n", #x, r_); exit(2); } } while (0)
enum { WG = 128 };

static char *xstrdup_line(const char *p) {
    const char *e = strchr(p, '\n');
    size_t n = e ? (size_t)(e - p) : strlen(p);
    char *s = malloc(n + 2);
    memcpy(s, p, n);
    s[n] = '\n';
    s[n + 1] = 0;
    return s;
}

// the translator's GLSL for SHFL.mode p0, r0 = r1, b = r2, c = r3 (or the immediates b, c >= 0): the helpers and
// the SHFL's lines (a block with nvx_shfl, or the one line of the BFLY subgroup-xor form)
static void translated(int mode, int b_imm, int c_imm, char **helper, char *block, size_t cap) {
    static uint8_t blob[4096];
    const uint64_t code[] = { mx_shfl(0, 1, mode, b_imm >= 0 ? b_imm : -2, c_imm >= 0 ? c_imm : -3, 0), mx_mov32i(4, 0x100),
                              mx_mov32i(5, 0), mx_stg32(0, 4, 0), mx_exit() };
    uint32_t sz = mx_compute_blob(blob, code, 5);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = true;
    ShaderInfo *si = maxwell_translate(blob, sz, STAGE_COMPUTE, &k);
    if (!si || !si->msl) { fprintf(stderr, "translation failed\n"); exit(2); }
    const char *h = strstr(si->msl, "uint nvx_shfl_j(");
    const char *b = strstr(si->msl, "    {\n    uint shp = nvx_shfl_ok(");
    const char *e = b ? strstr(b + 1, "\n    }\n") : NULL;
    if (h && b && e) {
        if (!*helper) *helper = xstrdup_line(h);
        snprintf(block, cap, "%.*s", (int)(e + 7 - b), b);
    } else if ((b = strstr(si->msl, "    r0 = ")) && strstr(b, "Xor(r1") && (e = strstr(b, "p0 = true;\n"))) {
        snprintf(block, cap, "{\n%.*s}\n", (int)(e + 11 - b), b);  // (the subgroup-xor form)
    } else { fprintf(stderr, "no SHFL lines in the translation:\n%s\n", si->msl); exit(2); }
    maxwell_free(si);
}

static uint32_t *spirv(const char *src, size_t *words) {
    char dir[] = "/tmp/shfl_gpu.XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); exit(2); }
    char f[96], o[96], cmd[320];
    snprintf(f, sizeof f, "%s/h.comp", dir);
    snprintf(o, sizeof o, "%s/h.spv", dir);
    FILE *fp = fopen(f, "w");
    fputs(src, fp);
    fclose(fp);
    snprintf(cmd, sizeof cmd, "glslangValidator -V --target-env vulkan1.3 -o %s %s > %s/log 2>&1 || { cat %s/log; exit 1; }", o, f, dir, dir);
    if (system(cmd) != 0) { fprintf(stderr, "glslang failed on:\n%s\n", src); exit(2); }
    snprintf(cmd, sizeof cmd, "spirv-val --target-env vulkan1.3 %s", o);
    if (system(cmd) != 0) { fprintf(stderr, "spirv-val failed\n"); exit(2); }
    fp = fopen(o, "rb");
    fseek(fp, 0, SEEK_END);
    long n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint32_t *w = malloc(n);
    if (fread(w, 1, n, fp) != (size_t)n) exit(2);
    fclose(fp);
    unlink(f); unlink(o); snprintf(f, sizeof f, "%s/log", dir); unlink(f); rmdir(dir);
    *words = n / 4;
    return w;
}

static uint32_t find_mem(VkPhysicalDevice pd, uint32_t bits, VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    fprintf(stderr, "no host-visible memory\n");
    exit(2);
}

int main(int argc, char **argv) {
    // the cases: b 0-31 and one with high bits; c: segment masks x clamps (and one with high bits)
    static const uint32_t segs[] = {0x00, 0x10, 0x18, 0x1c, 0x1e, 0x1f, 0x0c, 0x15};
    static const uint32_t clamps[] = {0, 3, 7, 15, 31, 0x13};
    uint32_t ncase = 0, (*cs)[2] = malloc(sizeof(uint32_t[2]) * 33 * 49);
    for (uint32_t b = 0; b <= 32; b++) {
        for (size_t i = 0; i < sizeof segs / sizeof *segs; i++)
            for (size_t j = 0; j < sizeof clamps / sizeof *clamps; j++) {
                cs[ncase][0] = b == 32 ? 0xffffffe5u : b;
                cs[ncase][1] = segs[i] << 8 | clamps[j];
                ncase++;
            }
        cs[ncase][0] = b == 32 ? 0xffffffe5u : b;
        cs[ncase][1] = 0xffffe000u | 0x181f;
        ncase++;
    }

    // modes 0-3 with b, c from the case; then BFLY programs with immediates (the case ignored), the subgroup-xor form
    // and one that leaves the quad (the helpers)
    enum { NPROG = 8 };
    static const int imm[NPROG][3] = {{0, -1, -1}, {1, -1, -1}, {2, -1, -1}, {3, -1, -1},
                                      {3, 1, 0x1c03}, {3, 2, 0x1c03}, {3, 16, 0x1f}, {3, 4, 0x1c03}};
    char *helper = NULL, blocks[NPROG][1024];
    for (int m = 0; m < NPROG; m++) translated(imm[m][0], imm[m][1], imm[m][2], &helper, blocks[m], sizeof blocks[m]);
    static char src[16384];
    int n = snprintf(src, sizeof src,
        "#version 460\n#extension GL_KHR_shader_subgroup_basic : require\n#extension GL_KHR_shader_subgroup_shuffle : require\n"
        "layout(local_size_x = %d) in;\n"
        "layout(std430, set = 0, binding = 0) readonly buffer In { uvec2 bc[]; };\n"
        "layout(std430, set = 0, binding = 1) writeonly buffer Out { uvec4 o[]; };\n"
        "%s"
        "void main() {\n"
        "  uint r1 = (gl_SubgroupID << 8) | gl_SubgroupInvocationID;\n"
        "  uint r2 = bc[gl_WorkGroupID.x].x, r3 = bc[gl_WorkGroupID.x].y, r0 = 0xdeadu; bool p0 = false;\n"
        "  uint mode = gl_WorkGroupID.y;\n", WG, helper);
    for (int m = 0; m < NPROG; m++) n += snprintf(src + n, sizeof src - n, "  %sif (mode == %du) %s", m ? "else " : "", m, blocks[m]);
    snprintf(src + n, sizeof src - n,
        "  o[(gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x) * %du + gl_LocalInvocationIndex] =\n"
        "      uvec4(r0, p0 ? 1u : 0u, gl_SubgroupInvocationID | (gl_SubgroupSize << 8), gl_SubgroupID);\n}\n", WG);
    if (getenv("SHFL_GPU_SHOW")) puts(src);
    if (getenv("SHFL_GPU_SRC")) {  // (experiments: another shader with the same interface)
        FILE *fp = fopen(getenv("SHFL_GPU_SRC"), "r");
        if (!fp) { perror("SHFL_GPU_SRC"); return 2; }
        size_t k = fread(src, 1, sizeof src - 1, fp);
        src[k] = 0;
        fclose(fp);
    }
    size_t nw;
    uint32_t *code = spirv(src, &nw);

    VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    VkInstance inst;
    VKC(vkCreateInstance(&ici, NULL, &inst));
    uint32_t npd = 0;
    vkEnumeratePhysicalDevices(inst, &npd, NULL);
    VkPhysicalDevice pds[16];
    if (npd > 16) npd = 16;
    vkEnumeratePhysicalDevices(inst, &npd, pds);
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    VkPhysicalDeviceVulkan13Properties p13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    VkPhysicalDeviceSubgroupProperties sgp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, .pNext = &p13};
    VkPhysicalDeviceProperties2 pp = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &sgp};
    for (uint32_t i = 0; i < npd && !pd; i++) {
        vkGetPhysicalDeviceProperties2(pds[i], &pp);
        if (argc < 2 || strstr(pp.properties.deviceName, argv[1])) pd = pds[i];
    }
    if (!pd) { fprintf(stderr, "no device\n"); return 2; }
    if (!(sgp.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) || !(sgp.supportedOperations & VK_SUBGROUP_FEATURE_SHUFFLE_BIT)) {
        printf("SKIP %s: no compute subgroup shuffles\n", pp.properties.deviceName);
        return 0;
    }
    VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceFeatures2 ff = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13};
    vkGetPhysicalDeviceFeatures2(pd, &ff);
    bool sizectl = f13.subgroupSizeControl && f13.computeFullSubgroups &&
                   (p13.requiredSubgroupSizeStages & VK_SHADER_STAGE_COMPUTE_BIT);
    printf("%s: subgroup size %u (%u-%u, size control %s)\n", pp.properties.deviceName, sgp.subgroupSize,
           p13.minSubgroupSize, p13.maxSubgroupSize, sizectl ? "yes" : "no");

    VkPhysicalDeviceVulkan13Features e13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                            .subgroupSizeControl = sizectl, .computeFullSubgroups = sizectl};
    float prio = 1.0f;
    uint32_t qf = 0, nqf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nqf, NULL);
    VkQueueFamilyProperties qfp[16];
    if (nqf > 16) nqf = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nqf, qfp);
    while (qf < nqf && !(qfp[qf].queueFlags & VK_QUEUE_COMPUTE_BIT)) qf++;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qf,
                                   .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &e13, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci};
    VkDevice dev;
    VKC(vkCreateDevice(pd, &dci, NULL, &dev));
    VkQueue q;
    vkGetDeviceQueue(dev, qf, 0, &q);

    VkDeviceSize in_size = sizeof(uint32_t[2]) * ncase, out_size = sizeof(uint32_t[4]) * WG * ncase * NPROG;
    VkBuffer buf[2];
    VkDeviceMemory mem[2];
    void *map[2];
    VkDeviceSize sizes[2] = {in_size, out_size};
    for (int i = 0; i < 2; i++) {
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sizes[i],
                                  .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
        VKC(vkCreateBuffer(dev, &bci, NULL, &buf[i]));
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(dev, buf[i], &mr);
        VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
            .memoryTypeIndex = find_mem(pd, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
        VKC(vkAllocateMemory(dev, &mai, NULL, &mem[i]));
        VKC(vkBindBufferMemory(dev, buf[i], mem[i], 0));
        VKC(vkMapMemory(dev, mem[i], 0, sizes[i], 0, &map[i]));
    }
    memcpy(map[0], cs, in_size);

    VkDescriptorSetLayoutBinding lb[2] = {
        {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}};
    VkDescriptorSetLayoutCreateInfo dlci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 2, .pBindings = lb};
    VkDescriptorSetLayout dsl;
    VKC(vkCreateDescriptorSetLayout(dev, &dlci, NULL, &dsl));
    VkPipelineLayoutCreateInfo plci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &dsl};
    VkPipelineLayout pl;
    VKC(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo dpci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps};
    VkDescriptorPool dp;
    VKC(vkCreateDescriptorPool(dev, &dpci, NULL, &dp));
    VkDescriptorSetAllocateInfo dsai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, .descriptorPool = dp,
                                        .descriptorSetCount = 1, .pSetLayouts = &dsl};
    VkDescriptorSet ds;
    VKC(vkAllocateDescriptorSets(dev, &dsai, &ds));
    VkDescriptorBufferInfo dbi[2] = {{buf[0], 0, VK_WHOLE_SIZE}, {buf[1], 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet wds[2];
    for (int i = 0; i < 2; i++)
        wds[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = ds, .dstBinding = i,
                                        .descriptorCount = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &dbi[i]};
    vkUpdateDescriptorSets(dev, 2, wds, 0, NULL);
    VkShaderModuleCreateInfo smci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4, .pCode = code};
    VkShaderModule sm;
    VKC(vkCreateShaderModule(dev, &smci, NULL, &sm));
    VkCommandPoolCreateInfo cpci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = qf};
    VkCommandPool cp;
    VKC(vkCreateCommandPool(dev, &cpci, NULL, &cp));

    // the sizes to run: each power of two the device can be asked for (WG a multiple of it), else its default
    uint32_t run[8], nrun = 0;
    if (sizectl) {
        for (uint32_t s = p13.minSubgroupSize; s <= p13.maxSubgroupSize && nrun < 8; s *= 2)
            if (WG % s == 0) run[nrun++] = s;
    } else run[nrun++] = 0;
    uint64_t total_fail = 0;
    for (uint32_t ri = 0; ri < nrun; ri++) {
        VkPipelineShaderStageRequiredSubgroupSizeCreateInfo rs = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, .requiredSubgroupSize = run[ri]};
        VkComputePipelineCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, .layout = pl,
            .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .pNext = run[ri] ? &rs : NULL,
                      .flags = run[ri] ? VK_PIPELINE_SHADER_STAGE_CREATE_REQUIRE_FULL_SUBGROUPS_BIT : 0,
                      .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"}};
        VkPipeline pipe;
        VKC(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &pipe));
        VkCommandBufferAllocateInfo cbai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cp,
                                            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        VkCommandBuffer cb;
        VKC(vkAllocateCommandBuffers(dev, &cbai, &cb));
        VkCommandBufferBeginInfo cbbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        VKC(vkBeginCommandBuffer(cb, &cbbi));
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
        vkCmdDispatch(cb, ncase, NPROG, 1);
        VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                              .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        VKC(vkEndCommandBuffer(cb));
        memset(map[1], 0xff, out_size);
        VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
        VKC(vkQueueSubmit(q, 1, &si, VK_NULL_HANDLE));
        VKC(vkQueueWaitIdle(q));
        const uint32_t (*o)[4] = map[1];
        if (getenv("SHFL_GPU_DUMP"))  // (experiments: the first workgroup's results)
            for (uint32_t i = 0; i < WG; i++) printf("  %3u: r0 %#x p %u lane %u size %u subgroup %u\n", i, o[i][0], o[i][1],
                                                     o[i][2] & 0xff, o[i][2] >> 8, o[i][3]);
        uint64_t checked = 0, fails = 0, in = 0, past = 0, fail_by[NPROG][2] = {{0}};
        uint32_t seen_size = 0;
        for (uint32_t m = 0; m < NPROG; m++)
            for (uint32_t k = 0; k < ncase; k++)
                for (uint32_t i = 0; i < WG; i++) {
                    const uint32_t *r = o[(m * ncase + k) * WG + i];
                    uint32_t h = r[2] & 0xff, sgs = r[2] >> 8, sgid = r[3], src;
                    uint32_t mb = imm[m][1] >= 0 ? (uint32_t)imm[m][1] : cs[k][0], mc = imm[m][2] >= 0 ? (uint32_t)imm[m][2] : cs[k][1];
                    seen_size = sgs;
                    bool p = shfl_ref_host(imm[m][0], h, mb, mc, sgs, &src);
                    uint32_t want = sgid << 8 | src;
                    checked++;
                    in += p;
                    uint32_t j;
                    shfl_ref_lane(imm[m][0], h, mb, mc, &j);
                    past += p && (h - h % 32 + j) >= sgs;
                    if (r[0] != want || r[1] != (uint32_t)p) {
                        fail_by[m][h >= 32]++;
                        if (fails++ < 10)
                            printf("  FAIL size %u program %u b %#x c %#x lane %u: got %#x p %u, want %#x p %d\n", sgs, m,
                                   mb, mc, h, r[0], r[1], want, p);
                    }
                }
        printf("%s size %u%s: %llu invocations, %llu in bounds, %llu in bounds past the subgroup, %llu failed\n",
               fails ? "FAIL" : "PASS", seen_size, run[ri] ? "" : " (default)", (unsigned long long)checked,
               (unsigned long long)in, (unsigned long long)past, (unsigned long long)fails);
        if (fails)
            for (int m = 0; m < NPROG; m++) printf("  program %d: %llu failed in lanes 0-31, %llu in lanes 32+\n", m,
                                               (unsigned long long)fail_by[m][0], (unsigned long long)fail_by[m][1]);
        total_fail += fails;
        vkDestroyPipeline(dev, pipe, NULL);
    }
    vkDestroyCommandPool(dev, cp, NULL);
    vkDestroyShaderModule(dev, sm, NULL);
    vkDestroyDescriptorPool(dev, dp, NULL);
    vkDestroyPipelineLayout(dev, pl, NULL);
    vkDestroyDescriptorSetLayout(dev, dsl, NULL);
    for (int i = 0; i < 2; i++) { vkDestroyBuffer(dev, buf[i], NULL); vkFreeMemory(dev, mem[i], NULL); }
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    return total_fail ? 1 : 0;
}
