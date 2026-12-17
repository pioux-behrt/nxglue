// SPDX-License-Identifier: MIT
// test-core: the Vulkan device choice (src/device/gpu_select.c) on fake device lists.
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../../src/device/gpu_select.h"

static int pick(const GfxhostGpuCand *c, int n, int want, const char *sel, char *why) {
    return gfxhost__gpu_choose(c, n, want, sel, why, 160);
}
int main(void) {
    char why[160];
    // a desktop with an iGPU listed first (UHD 770 + RTX 2060)
    GfxhostGpuCand two_gpu[] = {{"Intel(R) UHD Graphics 770", GFXHOST__GPU_INTEGRATED, 1},
                               {"NVIDIA GeForce RTX 2060", GFXHOST__GPU_DISCRETE, 1}};
    assert(pick(two_gpu, 2, -1, NULL, why) == 1 && strstr(why, "default"));
    assert(pick(two_gpu, 2, -1, "", why) == 1);
    assert(pick(two_gpu, 2, -1, "0", why) == 0 && strstr(why, "index"));
    assert(pick(two_gpu, 2, -1, "1", why) == 1);
    assert(pick(two_gpu, 2, -1, "intel", why) == 0 && strstr(why, "name"));
    assert(pick(two_gpu, 2, -1, "INTEL", why) == 0);
    assert(pick(two_gpu, 2, -1, "2060", why) == 1 && strstr(why, "(name)"));  // (digits past the device count: a name)
    assert(pick(two_gpu, 2, -1, "integrated", why) == 0 && strstr(why, "type"));
    assert(pick(two_gpu, 2, -1, "Discrete", why) == 1);
    // no match / out of range: the default, said so
    assert(pick(two_gpu, 2, -1, "radeon", why) == 1 && strstr(why, "matches no usable device"));
    assert(pick(two_gpu, 2, -1, "7", why) == 0 && strstr(why, "(name)"));   // (past the count: a name, "770")
    assert(pick(two_gpu, 2, -1, "9", why) == 1 && strstr(why, "matches no usable device") && strstr(why, "(name)"));
    // a caller's index wins over the selector, when usable
    assert(pick(two_gpu, 2, 0, "2060", why) == 0 && strstr(why, "caller"));
    // an unusable device is never chosen, by default, index or name
    GfxhostGpuCand weak[] = {{"llvmpipe (LLVM 19.1, 256 bits)", GFXHOST__GPU_CPU, 1},
                             {"Old Discrete", GFXHOST__GPU_DISCRETE, 0},
                             {"AMD Radeon 780M", GFXHOST__GPU_INTEGRATED, 1}};
    assert(pick(weak, 3, -1, NULL, why) == 2);
    assert(pick(weak, 3, -1, "1", why) == 2 && strstr(why, "matches no usable device"));
    assert(pick(weak, 3, -1, "old", why) == 2);
    assert(pick(weak, 3, -1, "discrete", why) == 2);
    assert(pick(weak, 3, -1, "llvmpipe", why) == 0);
    assert(pick(weak, 3, 1, NULL, why) == 2 && strstr(why, "not usable"));
    // two discrete GPUs: the lowest index
    GfxhostGpuCand two[] = {{"A", GFXHOST__GPU_INTEGRATED, 1}, {"B", GFXHOST__GPU_DISCRETE, 1}, {"C", GFXHOST__GPU_DISCRETE, 1}};
    assert(pick(two, 3, -1, NULL, why) == 1);
    // none usable
    GfxhostGpuCand none[] = {{"X", GFXHOST__GPU_DISCRETE, 0}};
    assert(pick(none, 1, -1, NULL, why) == -1);
    assert(pick(none, 0, -1, "0", why) == -1);
    puts("PASS t_core_gpusel: default discrete first, index / name / type selectors, fallback");
    return 0;
}
