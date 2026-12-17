// SPDX-License-Identifier: MIT
// tests/core/pica_sh_gpu.c: the PICA200 shader translation (src/pica/sh_glsl.c) on a Vulkan device against the C
// reference interpreter (sh_ref.c). Seeded random programs (every arithmetic family but the four transcendental ones,
// flow of every kind: calls, ifs, loops with aL, jumps, breaks, programs that run to the budget) in the compute form,
// compiled as the library compiles (shaderc, Vulkan env, no optimisation, NoContraction on every float operation),
// 64 vertices each with random inputs, uniforms, ints and bools: every output component must equal the interpreter's
// (NaN = NaN, -0 = 0). Then RCP RSQ
// EX2 LG2 alone on a range of inputs within the documented tolerance (Vulkan's precision for 1/x, 1/sqrt, exp2,
// log2 plus 1 ULP for the C reference's own rounding: relative 2^-20 for RCP / RSQ, (4 + 2|x|) ULP for EX2, absolute
// 2^-21 on [0.5, 2] else 4 ULP for LG2).
// usage: pica_sh_gpu [programs] [seed]   (make test-pica-sh-gpu; VK_ICD_FILENAMES picks the driver, default lavapipe)
// No device: prints SKIP and exits 0 (the gate's G0 box has lavapipe, so it runs there). Synthetic programs only.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shaderc/shaderc.h>
#include <vulkan/vulkan.h>

#include "pica_sh_asm.h"
#include "../../src/nvn/vulkan/spv_post.h"

#define VKC(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { fprintf(stderr, "pica_sh_gpu: %s: %d\n", #x, r_); exit(2); } } while (0)
enum { NV = 64, IN_BYTES = NV * 16 * 16, UBO_BYTES = (PICA_SH_UBO_SIZE + 255) & ~255 };

static VkInstance inst;
static VkPhysicalDevice phys;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static VkDescriptorSetLayout dsl;
static VkPipelineLayout pl;
static VkDescriptorPool dpool;
static VkDescriptorSet dset;
static VkCommandPool cpool;
static VkCommandBuffer cmd;
static VkFence fence;
static VkBuffer buf[3];
static VkDeviceMemory mem[3];
static void *map[3];
static shaderc_compiler_t sc;

static int setup(void)
{
    VkApplicationInfo ai = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &ai};
    if (vkCreateInstance(&ici, NULL, &inst) != VK_SUCCESS)
        return -1;
    uint32_t n = 0;
    vkEnumeratePhysicalDevices(inst, &n, NULL);
    if (!n)
        return -1;
    VkPhysicalDevice pd[8];
    n = n > 8 ? 8 : n;
    vkEnumeratePhysicalDevices(inst, &n, pd);
    phys = pd[0];
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys, &props);
    printf("pica_sh_gpu: device %s\n", props.deviceName);
    uint32_t nq = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, NULL);
    VkQueueFamilyProperties qp[16];
    nq = nq > 16 ? 16 : nq;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &nq, qp);
    for (qfam = 0; qfam < nq && !(qp[qfam].queueFlags & VK_QUEUE_COMPUTE_BIT); qfam++) {}
    if (qfam == nq)
        return -1;
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam,
                                   .queueCount = 1, .pQueuePriorities = &prio};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci};
    VKC(vkCreateDevice(phys, &dci, NULL, &dev));
    vkGetDeviceQueue(dev, qfam, 0, &queue);

    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    const VkDeviceSize sizes[3] = {UBO_BYTES, IN_BYTES, IN_BYTES};
    const VkBufferUsageFlags use[3] = {VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    for (int i = 0; i < 3; i++) {
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = sizes[i], .usage = use[i]};
        VKC(vkCreateBuffer(dev, &bci, NULL, &buf[i]));
        VkMemoryRequirements mr;
        vkGetBufferMemoryRequirements(dev, buf[i], &mr);
        uint32_t want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, t;
        for (t = 0; t < mp.memoryTypeCount; t++)
            if ((mr.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & want) == want)
                break;
        if (t == mp.memoryTypeCount)
            return -1;
        VkMemoryAllocateInfo mai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = mr.size,
                                    .memoryTypeIndex = t};
        VKC(vkAllocateMemory(dev, &mai, NULL, &mem[i]));
        VKC(vkBindBufferMemory(dev, buf[i], mem[i], 0));
        VKC(vkMapMemory(dev, mem[i], 0, VK_WHOLE_SIZE, 0, &map[i]));
    }
    VkDescriptorSetLayoutBinding b[3] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
        {2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    VkDescriptorSetLayoutCreateInfo dlci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                            .bindingCount = 3, .pBindings = b};
    VKC(vkCreateDescriptorSetLayout(dev, &dlci, NULL, &dsl));
    VkPipelineLayoutCreateInfo plci = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1,
                                       .pSetLayouts = &dsl};
    VKC(vkCreatePipelineLayout(dev, &plci, NULL, &pl));
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2}};
    VkDescriptorPoolCreateInfo dpci = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1,
                                       .poolSizeCount = 2, .pPoolSizes = ps};
    VKC(vkCreateDescriptorPool(dev, &dpci, NULL, &dpool));
    VkDescriptorSetAllocateInfo dai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                       .descriptorPool = dpool, .descriptorSetCount = 1, .pSetLayouts = &dsl};
    VKC(vkAllocateDescriptorSets(dev, &dai, &dset));
    VkDescriptorBufferInfo bi[3];
    VkWriteDescriptorSet wr[3];
    for (int i = 0; i < 3; i++) {
        bi[i] = (VkDescriptorBufferInfo){buf[i], 0, VK_WHOLE_SIZE};
        wr[i] = (VkWriteDescriptorSet){.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = dset,
                                       .dstBinding = (uint32_t)i, .descriptorCount = 1,
                                       .descriptorType = i ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                                                           : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                       .pBufferInfo = &bi[i]};
    }
    vkUpdateDescriptorSets(dev, 3, wr, 0, NULL);
    VkCommandPoolCreateInfo cpci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                    .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    VKC(vkCreateCommandPool(dev, &cpci, NULL, &cpool));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = cpool,
                                       .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    VKC(vkAllocateCommandBuffers(dev, &cai, &cmd));
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VKC(vkCreateFence(dev, &fci, NULL, &fence));
    sc = shaderc_compiler_initialize();
    return sc ? 0 : -1;
}

// compiles the GLSL as src/api/xlat.c gfxhost__xlat_glsl does (shaderc, Vulkan env, optimisation level zero, then
// NoContraction on every float operation: spv_post.c; without it a driver may fuse a MAD into an FMA, 1-2 ULP off the
// PICA's separate multiply and add) and runs it on NV vertices
static int dispatch(const char *glsl)
{
    shaderc_compile_options_t o = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(o, shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_1);
    shaderc_compile_options_set_optimization_level(o, shaderc_optimization_level_zero);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(sc, glsl, strlen(glsl), shaderc_compute_shader, "pica",
                                                              "main", o);
    shaderc_compile_options_release(o);
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
        fprintf(stderr, "pica_sh_gpu: GLSL compile failed: %s\n%s\n", shaderc_result_get_error_message(r), glsl);
        shaderc_result_release(r);
        return -1;
    }
    size_t nw = shaderc_result_get_length(r) / 4;
    uint32_t *spv = malloc(nw * 4);
    if (!spv) exit(2);
    memcpy(spv, shaderc_result_get_bytes(r), nw * 4);
    shaderc_result_release(r);
    spv = gfxhost__spv_no_contraction(spv, &nw);
    VkShaderModuleCreateInfo smci = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = nw * 4,
                                     .pCode = spv};
    VkShaderModule sm;
    VKC(vkCreateShaderModule(dev, &smci, NULL, &sm));
    free(spv);
    VkComputePipelineCreateInfo cpi = {.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
                                       .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                 .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = sm, .pName = "main"},
                                       .layout = pl};
    VkPipeline pipe;
    VKC(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &cpi, NULL, &pipe));
    VkCommandBufferBeginInfo cbi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                    .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    VKC(vkResetCommandBuffer(cmd, 0));
    VKC(vkBeginCommandBuffer(cmd, &cbi));
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &dset, 0, NULL);
    vkCmdDispatch(cmd, (NV + 63) / 64, 1, 1);
    VkMemoryBarrier mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                          .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0,
                         NULL);
    VKC(vkEndCommandBuffer(cmd));
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    VKC(vkResetFences(dev, 1, &fence));
    VKC(vkQueueSubmit(queue, 1, &si, fence));
    VKC(vkWaitForFences(dev, 1, &fence, VK_TRUE, 60ull * 1000000000ull));
    vkDestroyPipeline(dev, pipe, NULL);
    vkDestroyShaderModule(dev, sm, NULL);
    return 0;
}

static int same(float a, float b) { return a == b || (isnan(a) && isnan(b)); }

static float ulp(float x)
{
    x = fabsf(x);
    if (!isfinite(x)) return INFINITY;
    return nextafterf(x, INFINITY) - x;
}

int main(int argc, char **argv)
{
    int count = argc > 1 ? atoi(argv[1]) : 200;
    uint64_t seed = argc > 2 ? strtoull(argv[2], NULL, 0) : 0x9A1C;
    if (setup()) {
        printf("pica_sh_gpu: SKIP: no Vulkan device or shaderc (set VK_ICD_FILENAMES)\n");
        return 0;
    }
    static pica_unit u;
    pica_sh_prog *p = malloc(sizeof *p);
    static pica_sh_state st;
    sh_rng r = {seed};
    pica_sh_glsl_cfg cfg = {.mode = PICA_SH_GLSL_CS, .set = 0, .binding = 0};
    int bad = 0, runaway = 0, flowing = 0, too_long = 0;
    long compared = 0;
    float (*in)[16][4] = map[1], (*out)[16][4] = map[2];

    // ---- 1. random programs, bit for bit
    for (int n = 0; n < count && bad < 10; n++) {
        int flow = n % 5 != 0;
        sh_rand_program(&r, 8 + sh_below(&r, 88), flow, u.code, u.desc);
        sh_rand_uniforms(&r, &u);
        u.entry = sh_below(&r, 4);
        pica_sh_decode(u.code, u.desc, p);
        char *glsl = NULL, err[200];
        uint32_t insts = 0;
        if (pica_sh_glsl(p, u.entry, &cfg, &glsl, &insts, err, sizeof err)) {
            too_long++;   // (the CPU path's: counted, not compared)
            continue;
        }
        flowing += strstr(glsl, "switch (pc)") != NULL;
        for (int v = 0; v < NV; v++)
            for (int k = 0; k < 16; k++)
                for (int c = 0; c < 4; c++)
                    in[v][k][c] = sh_value(&r);
        pica_sh_ubo(&u, NV, map[0]);
        memset(out, 0xFF, IN_BYTES);
        if (dispatch(glsl)) {
            bad++;
            free(glsl);
            continue;
        }
        int shown = 0;
        for (int v = 0; v < NV; v++) {
            memcpy(st.in, in[v], sizeof st.in);
            pica_sh_run(&u, p, &st);
            runaway += v == 0 && st.steps >= PICA_SH_BUDGET;
            for (int k = 0; k < 16; k++)
                for (int c = 0; c < 4; c++, compared++)
                    if (!same(st.out[k][c], out[v][k][c])) {
                        if (!shown++)
                            fprintf(stderr, "MISMATCH program %d vertex %d o%d.%c: ref %.9g gpu %.9g (steps %u)\n", n, v,
                                    k, "xyzw"[c], st.out[k][c], out[v][k][c], st.steps);
                    }
        }
        if (shown) {
            bad++;
            if (bad == 1) {
                fprintf(stderr, "--- program %d (entry %u), its GLSL:\n%s\n", n, u.entry, glsl);
                for (int i = 0; i < 96; i++) fprintf(stderr, "%08x%c", u.code[i], i % 8 == 7 ? '\n' : ' ');
            }
        }
        free(glsl);
    }
    printf("pica_sh_gpu: %d random programs (%d with flow on the dispatcher, %d to the budget, %d too long), %ld "
           "components: %s\n", count, flowing, runaway, too_long, compared, bad ? "FAIL" : "exact");

    // ---- 2. the transcendental operations alone, within tolerance
    static const uint8_t ops[4] = {PICA_SH_RCP, PICA_SH_RSQ, PICA_SH_EX2, PICA_SH_LG2};
    static const char *const names[4] = {"rcp", "rsq", "ex2", "lg2"};
    memset(&u, 0, sizeof u);
    u.desc[0] = sh_desc(0xF, SW_XYZW, 0, SW_XYZW, 0, SW_XYZW, 0);
    int tbad = 0;
    for (int o = 0; o < 4; o++) {
        for (int i = 0; i < PICA_PROGRAM_WORDS; i++) u.code[i] = SH_END;
        u.code[0] = sh_op(ops[o], 0, 0, 0, 0, 0);
        pica_sh_decode(u.code, u.desc, p);
        char *glsl = NULL, err[200];
        if (pica_sh_glsl(p, 0, &cfg, &glsl, NULL, err, sizeof err) || !glsl) { tbad++; continue; }
        double worst = 0;
        for (int rep = 0; rep < 16; rep++) {
            for (int v = 0; v < NV; v++) {
                float x;
                switch (ops[o]) {
                case PICA_SH_EX2: x = sh_unit(&r) * 40.0f - 20.0f; break;
                case PICA_SH_LG2: x = rep < 4 ? 0.5f + sh_unit(&r) * 1.5f : ldexpf(1.0f + sh_unit(&r), (int)sh_below(&r, 40) - 20); break;
                default: x = ldexpf(1.0f + sh_unit(&r), (int)sh_below(&r, 40) - 20); break;
                }
                for (int k = 0; k < 16; k++) for (int c = 0; c < 4; c++) in[v][k][c] = x;
            }
            pica_sh_ubo(&u, NV, map[0]);
            if (dispatch(glsl)) { tbad++; break; }
            for (int v = 0; v < NV; v++) {
                float x = in[v][0][0];
                memcpy(st.in, in[v], sizeof st.in);
                pica_sh_run(&u, p, &st);
                float a = st.out[0][0], g = out[v][0][0];
                double d = fabs((double)a - (double)g), lim;
                switch (ops[o]) {
                case PICA_SH_EX2: lim = (4.0 + 2.0 * fabs(x)) * ulp(a); break;
                case PICA_SH_LG2: lim = x >= 0.5f && x <= 2.0f ? ldexp(1.0, -21) : 4.0 * ulp(a); break;
                default: lim = ldexp(fabs(a), -20); break;
                }
                double rel = lim > 0 ? d / lim : (d > 0 ? INFINITY : 0);
                if (rel > worst) worst = rel;
                if (d > lim) {
                    if (tbad < 5)
                        fprintf(stderr, "TOLERANCE %s(%.9g): ref %.9g gpu %.9g\n", names[o], x, a, g);
                    tbad++;
                }
            }
        }
        printf("pica_sh_gpu: %s on %d inputs: worst %.3f of the tolerance\n", names[o], 16 * NV, worst);
        free(glsl);
    }
    shaderc_compiler_release(sc);
    vkDestroyDevice(dev, NULL);
    vkDestroyInstance(inst, NULL);
    free(p);
    if (bad || tbad) {
        printf("pica_sh_gpu: FAIL (%d programs differ, %d out of tolerance)\n", bad, tbad);
        return 1;
    }
    printf("pica_sh_gpu: PASS\n");
    return 0;
}
