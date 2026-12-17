// SPIR-V post-processing shared by the core and the B2 library (spv_post.c)
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Vertex shaders: NoContraction on every float add / sub / mul / div / fma not decorated yet. Takes spv (malloc'd)
// and returns the result (malloc'd; spv freed when a new array was made), *nwords updated.
uint32_t *gfxhost__spv_no_contraction(uint32_t *spv, size_t *nwords);

// Fragment / compute optimisation (spirv-opt -O), two paths to the same passes:
//  - GFXHOST_SPV_OPT_SHADERC: shaderc's performance level (--strip-debug + SPIRV-Tools' performance passes, with
//    spirv-val forced on before them);
//  - GFXHOST_SPV_OPT_API (the default): a level-zero compile, then gfxhost__spv_optimize: the same passes through
//    SPIRV-Tools' optimizer C API (exported by libshaderc_shared), validator off.
// The SPIR-V is the same word for word (LAS Recomp corpus, 2026-11-09), so neither changes a cache key.
enum { GFXHOST_SPV_OPT_API = 0, GFXHOST_SPV_OPT_SHADERC = 1 };
// The path named by v ("api" / "shaderc", e.g. NXGLUE_DEBUG_TEST=vk_opt_path's value); NULL or anything else: the default
int gfxhost__spv_opt_path(const char *v);
// spv (n words) optimised: a new malloc'd array and *nout, or NULL when the optimizer fails (the caller keeps spv).
// spirv: the device's SPIR-V target, 13 .. 16 (r48; the spv_target_env of that version: Vulkan 1.1, Vulkan 1.1 with
// SPIR-V 1.4, Vulkan 1.2, Vulkan 1.3)
uint32_t *gfxhost__spv_optimize(const uint32_t *spv, size_t n, uint32_t spirv, size_t *nout);
// (r48) the shaderc target for a SPIR-V target t (13 .. 16): the Vulkan environment version (shaderc_env_version_*)
// and the SPIR-V version (shaderc_spirv_version_*); Vulkan 1.1 with SPIR-V 1.4 for 14 (VK_KHR_spirv_1_4)
static inline unsigned gfxhost__shaderc_env(uint32_t t) {
    return t >= 16 ? ((1u << 22) | (3u << 12)) : t == 15 ? ((1u << 22) | (2u << 12)) : ((1u << 22) | (1u << 12));
}
static inline unsigned gfxhost__shaderc_spirv(uint32_t t) { return 0x010000u | ((t % 10u) << 8); }
// the cache salt per target: 0 for 1.6 and the r24 1.2-path value for 1.5, so the caches before r48 stay valid
static inline uint64_t gfxhost__spirv_salt(uint32_t t) {
    return t >= 16 ? 0 : t == 15 ? 0x5bd1e9955bd1e995ull : t == 14 ? 0x2545f4914f6cdd1dull : 0x9e6c63d0676a9a99ull;
}
