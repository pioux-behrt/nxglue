// SPIR-V post-processing shared by the stage-A core (src/nvn/vulkan/shaders.c) and the B2 library's translator
// (src/api/xlat.c): pure functions on SPIR-V words, no Vulkan or core state, so the release B2
// archive links the code the core runs. Moved from shaders.c unchanged.
// SPDX-License-Identifier: MIT
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "spv_post.h"

// Vertex shaders: every float add/sub/mul/div/fma gets NoContraction, so no compiler fuses or splits them. Depth
// pre-pass and colour pass are different shaders computing the same position, and the colour pass tests EQUAL:
// any difference in fusing leaves holes (foliage flickered black). GLSL's `precise gl_Position` only covers what
// glslang traces back from the position, which the translated register code defeats.
static bool float_arith(const uint32_t *w, uint32_t wc, uint32_t op) {
    switch (op) {
    case 127: case 129: case 131: case 133: case 136:  // FNegate FAdd FSub FMul FDiv
    case 142: case 143: case 144: case 145: case 146: case 148:  // vector/matrix products, Dot
        return true;
    case 12: return wc >= 5 && w[4] == 50;  // ExtInst GLSL.std.450 Fma
    default: return false;
    }
}

uint32_t *gfxhost__spv_no_contraction(uint32_t *spv, size_t *nwords) {
    enum { OP_DECORATE = 71, DEC_NO_CONTRACTION = 42 };
    size_t n = *nwords, insert = 0, count = 0;
    uint32_t bound = spv[3];
    uint8_t *done = calloc(bound, 1);  // already decorated (glslang does it for what it traces from precise)
    for (size_t i = 5; i < n;) {
        uint32_t wc = spv[i] >> 16, op = spv[i] & 0xFFFF;
        if (!wc) break;
        if (!insert && op >= 19 && op <= 39) insert = i;  // first type declaration: end of the annotations
        if (op == OP_DECORATE && wc >= 3 && spv[i + 2] == DEC_NO_CONTRACTION && spv[i + 1] < bound) done[spv[i + 1]] = 1;
        i += wc;
    }
    for (size_t i = 5; i < n;) {
        uint32_t wc = spv[i] >> 16, op = spv[i] & 0xFFFF;
        if (!wc) break;
        if (float_arith(spv + i, wc, op) && spv[i + 2] < bound && !done[spv[i + 2]]) count++;
        i += wc;
    }
    if (!insert || !count) { free(done); return spv; }
    uint32_t *out = malloc((n + count * 3) * 4);
    memcpy(out, spv, insert * 4);
    size_t o = insert;
    for (size_t i = 5; i < n;) {
        uint32_t wc = spv[i] >> 16, op = spv[i] & 0xFFFF;
        if (!wc) break;
        if (float_arith(spv + i, wc, op) && spv[i + 2] < bound && !done[spv[i + 2]]) {
            done[spv[i + 2]] = 1;
            out[o++] = 3u << 16 | OP_DECORATE;
            out[o++] = spv[i + 2];  // result id
            out[o++] = DEC_NO_CONTRACTION;
        }
        i += wc;
    }
    memcpy(out + o, spv + insert, (n - insert) * 4);
    *nwords = o + (n - insert);
    free(done);
    free(spv);
    return out;
}

// ---- spirv-opt through SPIRV-Tools' C API (spirv-tools/libspirv.h; the deps ship shaderc's headers only, and
// libshaderc_shared exports these functions)
typedef struct spv_optimizer_t spv_optimizer_t;
typedef struct spv_optimizer_options_t *spv_optimizer_options;
typedef struct { uint32_t *code; size_t wordCount; } gfxhost__spv_binary_t;
spv_optimizer_t *spvOptimizerCreate(int env);
void spvOptimizerDestroy(spv_optimizer_t *o);
bool spvOptimizerRegisterPassFromFlag(spv_optimizer_t *o, const char *flag);
void spvOptimizerRegisterPerformancePasses(spv_optimizer_t *o);
spv_optimizer_options spvOptimizerOptionsCreate(void);
void spvOptimizerOptionsDestroy(spv_optimizer_options o);
void spvOptimizerOptionsSetRunValidator(spv_optimizer_options o, bool on);
void spvOptimizerOptionsSetMaxIdBound(spv_optimizer_options o, uint32_t bound);
int spvOptimizerRun(spv_optimizer_t *o, const uint32_t *w, size_t n, gfxhost__spv_binary_t **out,
                    spv_optimizer_options oo);
void spvBinaryDestroy(gfxhost__spv_binary_t *b);
// (spv_target_env SPV_ENV_VULKAN_1_1 / _1_1_SPIRV_1_4 / _1_2 / _1_3)
enum { GFXHOST__SPV_ENV_VULKAN_1_1 = 18, GFXHOST__SPV_ENV_VULKAN_1_1_SPIRV_1_4 = 21, GFXHOST__SPV_ENV_VULKAN_1_2 = 23,
       GFXHOST__SPV_ENV_VULKAN_1_3 = 25 };

int gfxhost__spv_opt_path(const char *v) {
    return v && !strcmp(v, "shaderc") ? GFXHOST_SPV_OPT_SHADERC : GFXHOST_SPV_OPT_API;
}

// What shaderc's performance level runs (libshaderc_util compiler.cc: kStripDebugInfo, then kPerformance), without
// the spirv-val it forces on first: glslang's output is valid, and the validator is 6-8% of the time of a big
// program's optimisation. Same id bound as shaderc's default.
uint32_t *gfxhost__spv_optimize(const uint32_t *spv, size_t n, uint32_t spirv, size_t *nout) {
    spv_optimizer_t *o = spvOptimizerCreate(spirv >= 16 ? GFXHOST__SPV_ENV_VULKAN_1_3 : spirv == 15 ? GFXHOST__SPV_ENV_VULKAN_1_2
                                            : spirv == 14 ? GFXHOST__SPV_ENV_VULKAN_1_1_SPIRV_1_4 : GFXHOST__SPV_ENV_VULKAN_1_1);
    spv_optimizer_options oo = spvOptimizerOptionsCreate();
    uint32_t *out = NULL;
    gfxhost__spv_binary_t *b = NULL;
    if (o && oo && spvOptimizerRegisterPassFromFlag(o, "--strip-debug")) {
        spvOptimizerRegisterPerformancePasses(o);
        spvOptimizerOptionsSetRunValidator(oo, false);
        spvOptimizerOptionsSetMaxIdBound(oo, 0x3FFFFF);
        if (spvOptimizerRun(o, spv, n, &b, oo) == 0 && b && b->wordCount >= 5 && (out = malloc(b->wordCount * 4))) {
            memcpy(out, b->code, b->wordCount * 4);
            *nout = b->wordCount;
        }
    }
    if (b) spvBinaryDestroy(b);
    if (oo) spvOptimizerOptionsDestroy(oo);
    if (o) spvOptimizerDestroy(o);
    return out;
}
