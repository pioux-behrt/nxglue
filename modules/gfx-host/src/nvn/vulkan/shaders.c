// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/vulkan/shaders.c (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Holds GLSL ports of AMD FidelityFX Super Resolution 1 (EASU, RCAS; MIT, Copyright (c) 2021 Advanced Micro Devices,
// Inc.); see THIRD_PARTY.md.
// GLSL -> SPIR-V (shaderc), descriptor layouts from the SPIR-V itself, translated NVN programs, built-in shaders.
#include <pthread.h>
#include <shaderc/shaderc.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "shaders.h"
#include "spv_post.h"
#include "../screen_filter.h"
#include "../host.h"  // (last: gfx-host host services)

void vk_shaders_init(void) {  // (compilers are per thread: check shaderc works at all)
    shaderc_compiler_t c = shaderc_compiler_initialize();
    if (!c) FATAL("shaderc_compiler_initialize failed\n");
    shaderc_compiler_release(c);
}

static shaderc_shader_kind kind_of(int stage) {
    return stage == STAGE_VERTEX ? shaderc_vertex_shader : stage == STAGE_FRAGMENT ? shaderc_fragment_shader : shaderc_compute_shader;
}

// SPIR-V disk cache: cache/spirv/<hash of stage + source>.spv, so a known shader costs a file read instead of a
// GLSL compile (the driver's pipeline cache only covers the step after this one).
static uint64_t src_hash(const char *src, int stage) {
    uint64_t h = (0xcbf29ce484222325ull ^ (uint64_t)stage) + 3;  // + version of the post-processing (no_contraction)
    for (const char *p = src; *p; p++) { h ^= (uint8_t)*p; h *= 0x100000001B3ull; }
    return h;
}

static uint32_t *cache_load(uint64_t h, size_t *nwords) {
    char path[64];
    snprintf(path, sizeof path, "cache/spirv/%016llx.spv", (unsigned long long)h);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint32_t *d = n > 20 && n % 4 == 0 ? malloc((size_t)n) : NULL;
    if (d && fread(d, 1, (size_t)n, f) != (size_t)n) { free(d); d = NULL; }
    fclose(f);
    if (d && d[0] != 0x07230203) { free(d); d = NULL; }
    if (d) *nwords = (size_t)n / 4;
    return d;
}

static void cache_store(uint64_t h, const uint32_t *spv, size_t nwords) {
    static int made;
    if (!made) { made = 1; mkdir("cache", 0755); mkdir("cache/spirv", 0755); }
    char path[64], tmp[80];
    snprintf(path, sizeof path, "cache/spirv/%016llx.spv", (unsigned long long)h);
    snprintf(tmp, sizeof tmp, "%s.%llx", path, (unsigned long long)(uintptr_t)&made ^ (unsigned long long)(uintptr_t)spv);
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    bool ok = fwrite(spv, 4, nwords, f) == nwords;
    fclose(f);
    if (!ok || rename(tmp, path) != 0) remove(tmp);  // (another thread may have stored it first)
}

// SPIR-V words of src, or NULL (error logged with the source). *nwords set on success. Thread-safe: one shaderc
// compiler per thread (a shared one behind a lock serialised all the pipeline workers).
// No spirv-opt by default: it rewrote the depth pre-pass and colour-pass vertex shaders differently enough that
// their depths stopped matching (EQUAL test: black holes in foliage), and it was most of the compile time; the
// driver optimises anyway. NXGLUE_DEBUG_TEST=opt=1 turns it back on (experiments).
// Mali (ARM's driver): fragment and compute shaders are run through spirv-opt (performance). The translated pc-loop
// shaders (a switch on a guest pc inside a loop, every guest register a function-scope variable, the SSY / PBK
// stacks as dynamically indexed arrays) compiled at -O0 are pathological for Mali's compiler: the light-list loop
// of the interiors' main pass (Marin & Tarin's house: one 1280x720 pass, 48 draws) took ~400-800 ms of GPU a frame
// on a Mali-G610 (1.5 fps), 30 fps with it optimised. Vertex shaders stay -O0 (the depth pre-pass / EQUAL reason
// above). NXGLUE_DEBUG_FEATURE=opt_fs=0/1 forces it off / on for any GPU; the optimised SPIR-V has its own cache entries.
static bool opt_stage(int stage) {
    static int on = -1;
    if (on < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_FEATURE:opt_fs");
        on = e ? atoi(e) != 0 : g_vk.dq.opt_fs_default;  // (quirk opt_fs_mali)
        if (on) LOG("[vk] fragment / compute shaders optimised (spirv-opt)%s\n", e ? " (NXGLUE_DEBUG_FEATURE=opt_fs)" : ": Mali");
    }
    return gfxhost__env_on("NXGLUE_DEBUG_TEST:opt", 0) || (on && stage != STAGE_VERTEX);
}

// How an optimised stage is optimised (spv_post.h): NXGLUE_DEBUG_TEST=vk_opt_path=api (default: a level-zero compile, then the
// performance passes through SPIRV-Tools' C API with the validator off) or shaderc (shaderc's performance level, as
// before). Same SPIR-V either way (LAS Recomp corpus, 2026-11-09), so the cache key doesn't depend on it.
static int opt_path(void) {
    static int path = -1;
    if (path < 0) {
        const char *e = gfxhost__getenv("NXGLUE_DEBUG_TEST:vk_opt_path");
        path = gfxhost__spv_opt_path(e);
        if (e) LOG("[vk] spirv-opt path: %s (NXGLUE_DEBUG_TEST=vk_opt_path)\n", path == GFXHOST_SPV_OPT_SHADERC ? "shaderc" : "api");
    }
    return path;
}

uint32_t *vk_glsl_to_spirv(const char *src, int stage, const char *name, size_t *nwords) {
    bool opt = opt_stage(stage);
    // (r48) compiled for the device's SPIR-V target (1.3 .. 1.6, g_vk.spirv): its own cache entries (salt 0 for 1.6
    // and the r24 value for 1.5, so the older caches stay valid)
    const uint32_t spirv = g_vk.spirv ? g_vk.spirv : 16;
    uint64_t h = src_hash(src, stage) ^ (opt ? 0x9e3779b97f4a7c15ull : 0) ^ gfxhost__spirv_salt(spirv);
    static int nocache = -1;
    if (nocache < 0) nocache = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:spirv_cache", 1);
    uint32_t *out = nocache ? NULL : cache_load(h, nwords);
    if (out) return out;
    static __thread shaderc_compiler_t comp;
    if (!comp) comp = shaderc_compiler_initialize();
    shaderc_compile_options_t o = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(o, shaderc_target_env_vulkan, (shaderc_env_version)gfxhost__shaderc_env(spirv));
    shaderc_compile_options_set_target_spirv(o, (shaderc_spirv_version)gfxhost__shaderc_spirv(spirv));
    bool api = opt && opt_path() == GFXHOST_SPV_OPT_API;
    shaderc_compile_options_set_optimization_level(o, opt && !api ? shaderc_optimization_level_performance
                                                                  : shaderc_optimization_level_zero);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(comp, src, strlen(src), kind_of(stage), name, "main", o);
    shaderc_compile_options_release(o);
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
        static int nlog;
        if (nlog++ < 20) LOG("[shader] %s: GLSL compile failed:\n%s\n%s\n", name, shaderc_result_get_error_message(r), src);
    } else {
        size_t n = shaderc_result_get_length(r);
        if (api && !(out = gfxhost__spv_optimize((const uint32_t *)shaderc_result_get_bytes(r), n / 4, spirv, nwords))) {
            static int nlog;
            if (nlog++ < 20) LOG("[shader] %s: spirv-opt failed: kept unoptimised\n", name);
        }
        if (!out) {
            out = malloc(n);
            memcpy(out, shaderc_result_get_bytes(r), n);
            *nwords = n / 4;
        }
        if (stage == STAGE_VERTEX) out = gfxhost__spv_no_contraction(out, nwords);
        if (!nocache) cache_store(h, out, *nwords);
    }
    shaderc_result_release(r);
    return out;
}

// (pica-vk G4, glsl_precise.h) a guest GPU front end's GLSL: no spirv-opt and NoContraction on every stage, so a
// guest's separate multiply and add never fuse (the rule of gfxhost__xlat_glsl in the B2 library); its own entries
// in the same SPIR-V disk cache (the salt).
uint32_t *vk_glsl_to_spirv_precise(const char *src, int stage, const char *name, size_t *nwords) {
    const uint32_t spirv = g_vk.spirv ? g_vk.spirv : 16;
    uint64_t h = src_hash(src, stage) ^ 0x5052454349534531ull ^ gfxhost__spirv_salt(spirv);   // "PRECISE1"
    static int nocache = -1;
    if (nocache < 0) nocache = !gfxhost__env_on("NXGLUE_DEBUG_FEATURE:spirv_cache", 1);
    uint32_t *out = nocache ? NULL : cache_load(h, nwords);
    if (out) return out;
    static __thread shaderc_compiler_t comp;
    if (!comp) comp = shaderc_compiler_initialize();
    shaderc_compile_options_t o = shaderc_compile_options_initialize();
    shaderc_compile_options_set_target_env(o, shaderc_target_env_vulkan, (shaderc_env_version)gfxhost__shaderc_env(spirv));
    shaderc_compile_options_set_target_spirv(o, (shaderc_spirv_version)gfxhost__shaderc_spirv(spirv));
    shaderc_compile_options_set_optimization_level(o, shaderc_optimization_level_zero);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(comp, src, strlen(src), kind_of(stage), name, "main", o);
    shaderc_compile_options_release(o);
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
        static int nlog;
        if (nlog++ < 20) LOG("[shader] %s: GLSL compile failed:\n%s\n%s\n", name, shaderc_result_get_error_message(r), src);
    } else {
        size_t n = shaderc_result_get_length(r);
        out = malloc(n);
        if (out) {
            memcpy(out, shaderc_result_get_bytes(r), n);
            *nwords = n / 4;
            out = gfxhost__spv_no_contraction(out, nwords);
            if (out && !nocache) cache_store(h, out, *nwords);
        }
    }
    shaderc_result_release(r);
    return out;
}

VkShaderModule vk_module(const uint32_t *spv, size_t nwords) {
    VkShaderModuleCreateInfo ci = VKI(ShaderModuleCreateInfo, .codeSize = nwords * 4, .pCode = spv);
    VkShaderModule m;
    return vkCreateShaderModule(g_vk.dev, &ci, NULL, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

VkShaderModule vk_compile_glsl(const char *src, int stage, const char *name) {
    size_t n;
    uint32_t *spv = vk_glsl_to_spirv(src, stage, name, &n);
    if (!spv) return VK_NULL_HANDLE;
    VkShaderModule m = vk_module(spv, n);
    free(spv);
    return m;
}

// ================================================================== reflection
// Just enough SPIR-V parsing to list the descriptor bindings a module declares (set, binding, type).
enum { OP_TYPE_IMAGE = 25, OP_TYPE_SAMPLER = 26, OP_TYPE_SAMPLED_IMAGE = 27, OP_TYPE_ARRAY = 28, OP_TYPE_RUNTIME_ARRAY = 29,
       OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_VARIABLE = 59, OP_DECORATE = 71 };
enum { DEC_BLOCK = 2, DEC_BUFFER_BLOCK = 3, DEC_BINDING = 33, DEC_SET = 34 };
enum { SC_UNIFORM_CONSTANT = 0, SC_UNIFORM = 2, SC_STORAGE_BUFFER = 12 };

int vk_reflect(const uint32_t *spv, size_t n, VkBindingInfo *out, int max) {
    if (n < 5 || spv[0] != 0x07230203) return 0;
    uint32_t bound = spv[3];
    int32_t *binding = malloc(bound * sizeof *binding), *set = malloc(bound * sizeof *set);
    uint8_t *flags = calloc(bound, 1);    // 1 Block, 2 BufferBlock, 4 storage image
    uint32_t *op = calloc(bound, sizeof *op), *ref = calloc(bound, sizeof *ref), *sc = calloc(bound, sizeof *sc);
    for (uint32_t i = 0; i < bound; i++) binding[i] = set[i] = -1;
    for (size_t i = 5; i < n;) {
        uint32_t wc = spv[i] >> 16, o = spv[i] & 0xFFFF;
        if (!wc) break;
        const uint32_t *w = spv + i;
        if (o == OP_DECORATE && wc >= 3 && w[1] < bound) {
            if (w[2] == DEC_BINDING && wc >= 4) binding[w[1]] = (int32_t)w[3];
            else if (w[2] == DEC_SET && wc >= 4) set[w[1]] = (int32_t)w[3];
            else if (w[2] == DEC_BLOCK) flags[w[1]] |= 1;
            else if (w[2] == DEC_BUFFER_BLOCK) flags[w[1]] |= 2;
        } else if ((o == OP_TYPE_IMAGE || o == OP_TYPE_SAMPLER || o == OP_TYPE_SAMPLED_IMAGE || o == OP_TYPE_STRUCT) && wc >= 2 && w[1] < bound) {
            op[w[1]] = o;
            if (o == OP_TYPE_IMAGE && wc >= 8 && w[7] == 2) flags[w[1]] |= 4;  // Sampled 2: a storage image
        } else if ((o == OP_TYPE_ARRAY || o == OP_TYPE_RUNTIME_ARRAY) && wc >= 3 && w[1] < bound) {
            op[w[1]] = o;
            ref[w[1]] = w[2];
        } else if (o == OP_TYPE_POINTER && wc >= 4 && w[1] < bound) {
            op[w[1]] = o;
            sc[w[1]] = w[2];
            ref[w[1]] = w[3];
        } else if (o == OP_VARIABLE && wc >= 4 && w[2] < bound && w[1] < bound) {
            op[w[2]] = o;
            ref[w[2]] = w[1];  // pointer type
            sc[w[2]] = w[3];
        }
        i += wc;
    }
    int cnt = 0;
    for (uint32_t id = 0; id < bound && cnt < max; id++) {
        if (op[id] != OP_VARIABLE || binding[id] < 0) continue;
        uint32_t t = ref[ref[id]];  // pointee
        while (t < bound && (op[t] == OP_TYPE_ARRAY || op[t] == OP_TYPE_RUNTIME_ARRAY)) t = ref[t];
        VkDescriptorType dt;
        if (t >= bound) continue;
        if (op[t] == OP_TYPE_SAMPLED_IMAGE) dt = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        else if (op[t] == OP_TYPE_IMAGE) dt = (flags[t] & 4) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        else if (op[t] == OP_TYPE_SAMPLER) dt = VK_DESCRIPTOR_TYPE_SAMPLER;
        else if (op[t] == OP_TYPE_STRUCT && (sc[id] == SC_STORAGE_BUFFER || (flags[t] & 2))) dt = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        else if (op[t] == OP_TYPE_STRUCT && sc[id] == SC_UNIFORM) dt = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        else continue;
        out[cnt++] = (VkBindingInfo){(uint32_t)(set[id] < 0 ? 0 : set[id]), (uint32_t)binding[id], dt};
    }
    free(binding); free(set); free(flags); free(op); free(ref); free(sc);
    return cnt;
}

VkDescriptorSetLayout vk_set_layout(const VkBindingInfo *b, int n, uint32_t set, VkShaderStageFlags stages) {
    VkDescriptorSetLayoutBinding lb[96];
    uint32_t k = 0;
    for (int i = 0; i < n && k < 96; i++)
        if (b[i].set == set) lb[k++] = (VkDescriptorSetLayoutBinding){b[i].binding, b[i].type, 1, stages, NULL};
    VkDescriptorSetLayoutCreateInfo ci = VKI(DescriptorSetLayoutCreateInfo, .bindingCount = k, .pBindings = lb);
    VkDescriptorSetLayout l;
    VK_CHECK(vkCreateDescriptorSetLayout(g_vk.dev, &ci, NULL, &l));
    return l;
}

// ================================================================== built-in shaders
// (shared GLSL text, spliced into the sources below; the text is unchanged, so the SPIR-V cache keys stay the same)
// FSR 1 EASU / RCAS passes: input t (texel taps clamped to the size pc.b.xy), constants a, b; output o; luma
#define FSR_PASS_HEAD_SRC \
    "layout(set = 0, binding = 0) uniform mediump sampler2D t;\n" \
    "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n" \
    "layout(location = 0) out vec4 o;\n" \
    "mediump vec3 tap(ivec2 p) { return texelFetch(t, clamp(p, ivec2(0), ivec2(pc.b.xy) - 1), 0).rgb; }\n" \
    "mediump float lum(mediump vec3 c) { return c.g + 0.5 * (c.r + c.b); }\n"
// FSR 1 RCAS (present_rcas.frag, rcas.frag): the cross taps b d e f h around ip, the noise damping nz and the
// per-channel lobe limit lobeRGB; each caller then scales the lobe by its sharpness
#define RCAS_LOBE_SRC \
    "  mediump vec3 b = tap(ip + ivec2(0, -1)), d = tap(ip + ivec2(-1, 0)), e = tap(ip), f = tap(ip + ivec2(1, 0)), h = tap(ip + ivec2(0, 1));\n" \
    "  mediump float bL = lum(b), dL = lum(d), eL = lum(e), fL = lum(f), hL = lum(h);\n" \
    "  float nz = 0.25 * (bL + dL + fL + hL) - eL;\n" \
    "  float rng = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);\n" \
    "  nz = 1.0 - 0.5 * clamp(abs(nz) / max(rng, 1.0 / 65536.0), 0.0, 1.0);\n" \
    "  vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));\n" \
    "  vec3 hitMin = min(mn4, e) / max(4.0 * mx4, vec3(1.0 / 65536.0));\n" \
    "  vec3 hitMax = (1.0 - max(mx4, e)) / min(4.0 * mn4 - 4.0, vec3(-1.0 / 65536.0));\n" \
    "  vec3 lobeRGB = max(-hitMin, hitMax);\n"
// The input upscale's texel read (upin_aa.frag, upin_easu.frag): the input texel p (clamped to its contents b.xy) in the
// upscale's space, upin_in.frag's math: negatives and NaN to 0, at most 65504, and b.z = 1 (an HDR input) the
// reversible tonemap c / (1 + max(rgb)), computed in full precision; the result is in [0, 1) (mediump holds it as
// the RGBA16F image did)
#define UPIN_TAP_SRC \
    "layout(set = 0, binding = 0) uniform sampler2D t;\n" \
    "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n" \
    "layout(location = 0) out vec4 o;\n" \
    "mediump vec3 tap(ivec2 p) {\n" \
    "  vec3 c = texelFetch(t, clamp(p, ivec2(0), ivec2(pc.b.xy) - 1), 0).rgb;\n" \
    "  vec3 v = min(max(mix(c, vec3(0.0), isnan(c)), vec3(0.0)), vec3(65504.0));\n" \
    "  if (pc.b.z > 0.5) v /= 1.0 + max(v.r, max(v.g, v.b));\n" \
    "  return v;\n" \
    "}\n"
// FSR 1 EASU in packed half precision (NXGLUE_DEBUG_FEATURE=easu_fp16; AMD FidelityFX FSR 1 ffx_fsr1.h FsrEasuH / FsrEasuSetH /
// FsrEasuTapH, MIT, third_party/fidelityfx-fsr3): the 12 taps' lumas, the direction / length analysis and the 12 weights in
// float16, two taps per f16vec2 op. As FsrEasuH, the output position and its fraction are computed in fp32 (the fraction
// then goes to fp16); here the direction's normalisation, the stretch and the lobe (a handful of scalar ops) stay fp32 too:
// in fp16 the zero-direction test (1 / 32768) is a subnormal that drivers may flush. The texel read is the caller's tap()
// (mediump; upin_easu's applies the tonemap in full precision first), its values in [0, 1) (an RGBA16F image or the
// tonemapped input), so fp16 holds them as the image did. The guards are fp16 normals (1 / 16384).
#define EASU_H_BODY_SRC \
    "f16vec3 th(ivec2 p) { return f16vec3(tap(p)); }\n" \
    "float16_t lh(f16vec3 c) { return c.b * 0.5hf + (c.r * 0.5hf + c.g); }\n" \
    "void seth(inout f16vec2 dx2, inout f16vec2 dy2, inout f16vec2 ln2, f16vec2 w, f16vec2 lA, f16vec2 lB, f16vec2 lC, f16vec2 lD,\n" \
    "          f16vec2 lE) {\n" \
    "  f16vec2 dx = lD - lB, dy = lE - lA;\n" \
    "  f16vec2 lx = clamp(abs(dx) / max(max(abs(lD - lC), abs(lC - lB)), f16vec2(1.0hf / 16384.0hf)), f16vec2(0.0hf), f16vec2(1.0hf));\n" \
    "  f16vec2 ly = clamp(abs(dy) / max(max(abs(lE - lC), abs(lC - lA)), f16vec2(1.0hf / 16384.0hf)), f16vec2(0.0hf), f16vec2(1.0hf));\n" \
    "  dx2 += dx * w; dy2 += dy * w;\n" \
    "  ln2 += (lx * lx + ly * ly) * w;\n" \
    "}\n" \
    "void taph(inout f16vec2 aR, inout f16vec2 aG, inout f16vec2 aB, inout f16vec2 aW, f16vec2 ox, f16vec2 oy, f16vec2 dir,\n" \
    "          f16vec2 len2, float16_t lob, float16_t clp, f16vec3 c0, f16vec3 c1) {\n" \
    "  f16vec2 vx = (ox * dir.x + oy * dir.y) * len2.x;\n" \
    "  f16vec2 vy = (ox * -dir.y + oy * dir.x) * len2.y;\n" \
    "  f16vec2 d2 = min(vx * vx + vy * vy, f16vec2(clp));\n" \
    "  f16vec2 wb = 0.4hf * d2 - 1.0hf, wa = lob * d2 - 1.0hf;\n" \
    "  wb *= wb; wa *= wa;\n" \
    "  f16vec2 w = (1.5625hf * wb - 0.5625hf) * wa;\n" \
    "  aR += f16vec2(c0.r, c1.r) * w; aG += f16vec2(c0.g, c1.g) * w; aB += f16vec2(c0.b, c1.b) * w;\n" \
    "  aW += w;\n" \
    "}\n" \
    "void main() {\n" \
    "  vec2 pp = floor(gl_FragCoord.xy) * pc.a.xy + pc.a.zw;\n" \
    "  vec2 fpf = floor(pp); pp -= fpf;\n" \
    "  ivec2 fp = ivec2(fpf);\n" \
    "  f16vec2 q = f16vec2(pp);\n" \
    "  f16vec3 bC = th(fp + ivec2(0, -1)), cC = th(fp + ivec2(1, -1));\n" \
    "  f16vec3 eC = th(fp + ivec2(-1, 0)), fC = th(fp), gC = th(fp + ivec2(1, 0)), hC = th(fp + ivec2(2, 0));\n" \
    "  f16vec3 iC = th(fp + ivec2(-1, 1)), jC = th(fp + ivec2(0, 1)), kC = th(fp + ivec2(1, 1)), lC = th(fp + ivec2(2, 1));\n" \
    "  f16vec3 nC = th(fp + ivec2(0, 2)), oC = th(fp + ivec2(1, 2));\n" \
    "  float16_t bL = lh(bC), cL = lh(cC), eL = lh(eC), fL = lh(fC), gL = lh(gC), hL = lh(hC);\n" \
    "  float16_t iL = lh(iC), jL = lh(jC), kL = lh(kC), lL = lh(lC), nL = lh(nC), oL = lh(oC);\n" \
    "  f16vec2 dx2 = f16vec2(0.0hf), dy2 = f16vec2(0.0hf), ln2 = f16vec2(0.0hf);\n" \
    "  f16vec2 wx = f16vec2(1.0hf - q.x, q.x);\n" \
    "  seth(dx2, dy2, ln2, wx * (1.0hf - q.y), f16vec2(bL, cL), f16vec2(eL, fL), f16vec2(fL, gL), f16vec2(gL, hL), f16vec2(jL, kL));\n" \
    "  seth(dx2, dy2, ln2, wx * q.y, f16vec2(fL, gL), f16vec2(iL, jL), f16vec2(jL, kL), f16vec2(kL, lL), f16vec2(nL, oL));\n" \
    "  vec2 dir = vec2(float(dx2.x + dx2.y), float(dy2.x + dy2.y));\n" \
    "  float len = float(ln2.x + ln2.y);\n" \
    "  float dr = dot(dir, dir);\n" \
    "  dir = dr < 1.0 / 32768.0 ? vec2(1.0, 0.0) : dir * inversesqrt(dr);\n" \
    "  len = len * 0.5; len *= len;\n" \
    "  float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));\n" \
    "  f16vec2 len2 = f16vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n" \
    "  float lobf = 0.5 - 0.29 * len;\n" \
    "  float16_t lob = float16_t(lobf), clp = float16_t(1.0 / lobf);\n" \
    "  f16vec2 dh = f16vec2(dir);\n" \
    "  f16vec3 mn = min(min(fC, gC), min(jC, kC)), mx = max(max(fC, gC), max(jC, kC));\n" \
    "  f16vec2 aR = f16vec2(0.0hf), aG = f16vec2(0.0hf), aB = f16vec2(0.0hf), aW = f16vec2(0.0hf);\n" \
    "  taph(aR, aG, aB, aW, f16vec2(0.0hf, 1.0hf) - q.xx, f16vec2(-1.0hf, -1.0hf) - q.yy, dh, len2, lob, clp, bC, cC);\n" \
    "  taph(aR, aG, aB, aW, f16vec2(-1.0hf, 0.0hf) - q.xx, f16vec2(1.0hf, 1.0hf) - q.yy, dh, len2, lob, clp, iC, jC);\n" \
    "  taph(aR, aG, aB, aW, f16vec2(0.0hf, -1.0hf) - q.xx, f16vec2(0.0hf, 0.0hf) - q.yy, dh, len2, lob, clp, fC, eC);\n" \
    "  taph(aR, aG, aB, aW, f16vec2(1.0hf, 2.0hf) - q.xx, f16vec2(1.0hf, 1.0hf) - q.yy, dh, len2, lob, clp, kC, lC);\n" \
    "  taph(aR, aG, aB, aW, f16vec2(2.0hf, 1.0hf) - q.xx, f16vec2(0.0hf, 0.0hf) - q.yy, dh, len2, lob, clp, hC, gC);\n" \
    "  taph(aR, aG, aB, aW, f16vec2(1.0hf, 0.0hf) - q.xx, f16vec2(2.0hf, 2.0hf) - q.yy, dh, len2, lob, clp, oC, nC);\n" \
    "  f16vec3 ac = f16vec3(aR.x + aR.y, aG.x + aG.y, aB.x + aB.y);\n" \
    "  o = vec4(vec3(min(mx, max(mn, ac / (aW.x + aW.y)))), 1.0);\n" \
    "}\n"
// The input upscale's GSR 1 on the raw input (upin_gsr1.frag, no AA; gsr1.frag's text with its two reads replaced): its
// green gathers (the edge analysis) take g / (1 + g) of the clean green (the reversible tonemap needs max(rgb), which a
// one-channel gather cannot see), its colour tap the full per-texel tonemap c / (1 + max(rgb)) of the four texels around
// the position, bilinear by hand (utap: UPIN_TAP_SRC's math, the contents' size from b.zw x a.zw). The luma delta from the green analysis is added to that tonemapped
// colour, as gsr1.frag adds it to the sampled colour.
#define UPIN_GSR1_HELPERS_SRC \
    "mediump vec4 ugth(highp vec2 c, int m) {\n" \
    "  highp vec4 g = textureGather(ps0, c, 1);\n" \
    "  g = min(max(mix(g, vec4(0.0), isnan(g)), vec4(0.0)), vec4(65504.0));\n" \
    "  return g / (1.0 + g);\n" \
    "}\n" \
    "highp vec3 utap(ivec2 p) {\n" \
    "  highp vec3 c = texelFetch(ps0, clamp(p, ivec2(0), ivec2(pc.b.zw * pc.a.zw + 0.5) - 1), 0).rgb;\n" \
    "  highp vec3 v = min(max(mix(c, vec3(0.0), isnan(c)), vec3(0.0)), vec3(65504.0));\n" \
    "  return v / (1.0 + max(v.r, max(v.g, v.b)));\n" \
    "}\n" \
    "mediump vec3 ucol(highp vec2 uv) {\n" \
    "  highp vec2 q = uv * pc.a.zw - 0.5;\n" \
    "  highp vec2 f = floor(q);\n" \
    "  highp vec2 w = q - f;\n" \
    "  ivec2 p = ivec2(f);\n" \
    "  return mix(mix(utap(p), utap(p + ivec2(1, 0)), w.x), mix(utap(p + ivec2(0, 1)), utap(p + ivec2(1, 1)), w.x), w.y);\n" \
    "}\n"
// GSR 1 (third_party/gsr1/gfxhost/gsr1.frag, BSD-3-Clause; the Makefile's C string include)
static const char k_gsr1_src[] =
#include "gsr1_frag.inc"
    ;
// s with each `from` replaced by `to` (malloc'd; NULL when from is missing: the vendored text changed)
static char *str_subst(const char *s, const char *from, const char *to) {
    size_t nf = strlen(from), nt = strlen(to), n = 0;
    for (const char *p = strstr(s, from); p; p = strstr(p + nf, from)) n++;
    if (!n) return NULL;
    char *r = malloc(strlen(s) + n * nt + 1), *w = r;
    for (const char *p = s, *h; ; p = h + nf) {
        h = strstr(p, from);
        if (!h) { strcpy(w, p); break; }
        memcpy(w, p, h - p), w += h - p;
        memcpy(w, to, nt), w += nt;
    }
    return r;
}
// ---- the present pass with a scaling filter (the [video] scale_filter row, SCALE_FILTER_* in screen_filter.h;
// exec_present.c vk_present_draw picks present_f<N>.frag when the row is not bilinear and no upscaler drew the image
// 1:1). The library's own kernels, written from the textbook formulas: Catmull-Rom (a = -0.5), a Gaussian (sigma 0.5
// texel), Lanczos-3 (sinc(x) sinc(x/3)) and the box (area: each texel weighed by its overlap with the window pixel's
// footprint). Taps are separable weights over a (2R+1)^2 window of texelFetch reads around the sample; the Gaussian,
// Lanczos and area kernels widen by the downscale ratio r (texels per window pixel, from the crop and pf.yz = the
// window rectangle in pixels), R at most 16. Reads stay inside the shown crop (Dynamic resolution: the rest of the
// texture holds older frames).
// SCALE_KERNEL_SRC(N): the kernel and scale_tap(uv, crop, win): the filtered colour at uv (texture coordinates) of the
// image part crop (xy origin, zw extent, of the texture) drawn into win pixels. Used by present_f<N>.frag (the present
// scales the image itself) and upf<N>.frag (exec_present.c post_process: the Sharpness row's upscale pass, in place of
// upbil.frag, so the RCAS after it reads the filtered image).
#define SCALE_KERNEL_SRC(N)                                                                                            \
    "#define FILT " N "\n"                                                                                             \
    "const float PI = 3.14159265358979;\n"                                                                             \
    "float kw(float d, float s) {\n"   /* d: tap minus sample, in texels; s: the widening (>= 1, area: the footprint) */ \
    "#if FILT == 2\n"                                                                                                  \
    "  float x = abs(d);\n"                                                                                            \
    "  return x < 1.0 ? (1.5 * x - 2.5) * x * x + 1.0 : x < 2.0 ? ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0 : 0.0;\n"     \
    "#elif FILT == 3\n"                                                                                                \
    "  float x = d / (0.5 * s);\n"                                                                                     \
    "  return abs(d) <= 1.5 * s ? exp(-0.5 * x * x) : 0.0;\n"                                                          \
    "#elif FILT == 4\n"                                                                                                \
    "  float x = abs(d / s);\n"                                                                                        \
    "  if (x < 1e-5) return 1.0;\n"                                                                                    \
    "  return x < 3.0 ? 3.0 * sin(PI * x) * sin(PI * x / 3.0) / (PI * PI * x * x) : 0.0;\n"                            \
    "#else\n"                                                                                                          \
    "  return max(0.0, min(d + 0.5, 0.5 * s) - max(d - 0.5, -0.5 * s));\n"                                             \
    "#endif\n"                                                                                                         \
    "}\n"                                                                                                              \
    "vec3 scale_tap(vec2 uv, vec4 crop, vec2 win) {\n"                                                                 \
    "  vec2 sz = vec2(textureSize(t, 0));\n"                                                                           \
    "  vec2 c0 = min(crop.xy, crop.xy + crop.zw) * sz, c1 = max(crop.xy, crop.xy + crop.zw) * sz;\n"                   \
    "  ivec2 lo = ivec2(floor(c0 + 0.001)), hi = max(ivec2(ceil(c1 - 0.001)) - 1, lo);\n"                               \
    "  vec2 p = uv * sz - 0.5;\n"   /* (texel centres at integers) */                                                  \
    "#if FILT == 1\n"                                                                                                  \
    "  return texelFetch(t, clamp(ivec2(floor(p + 0.5)), lo, hi), 0).rgb;\n"                                           \
    "#else\n"                                                                                                          \
    "  vec2 rr = (c1 - c0) / max(win, vec2(1.0));\n"   /* (texels per window pixel) */                                 \
    "#if FILT == 5\n"                                                                                                  \
    "  vec2 s = max(rr, vec2(1.0 / 64.0));\n"                                                                          \
    "  vec2 sup = 0.5 * s + 0.5;\n"                                                                                    \
    "#elif FILT == 2\n"                                                                                                \
    "  vec2 s = vec2(1.0), sup = vec2(2.0);\n"                                                                         \
    "#elif FILT == 3\n"                                                                                                \
    "  vec2 s = max(rr, vec2(1.0)), sup = 1.5 * s;\n"                                                                  \
    "#else\n"                                                                                                          \
    "  vec2 s = max(rr, vec2(1.0)), sup = 3.0 * s;\n"                                                                  \
    "#endif\n"                                                                                                         \
    "  ivec2 R = clamp(ivec2(ceil(sup)), ivec2(1), ivec2(16));\n"                                                      \
    "  vec2 f = floor(p);\n"                                                                                           \
    "  float wx[33], wy[33];\n"                                                                                        \
    "  float sx = 0.0, sy = 0.0;\n"                                                                                    \
    "  for (int i = -R.x; i <= R.x; i++) { float w = kw(f.x + float(i) - p.x, s.x); wx[i + 16] = w; sx += w; }\n"     \
    "  for (int j = -R.y; j <= R.y; j++) { float w = kw(f.y + float(j) - p.y, s.y); wy[j + 16] = w; sy += w; }\n"     \
    "  vec3 c = vec3(0.0);\n"                                                                                          \
    "  for (int j = -R.y; j <= R.y; j++) {\n"                                                                          \
    "    if (wy[j + 16] == 0.0) continue;\n"                                                                           \
    "    vec3 row = vec3(0.0);\n"                                                                                      \
    "    int ty = clamp(int(f.y) + j, lo.y, hi.y);\n"                                                                  \
    "    for (int i = -R.x; i <= R.x; i++)\n"                                                                          \
    "      if (wx[i + 16] != 0.0) row += wx[i + 16] * texelFetch(t, ivec2(clamp(int(f.x) + i, lo.x, hi.x), ty), 0).rgb;\n" \
    "    c += wy[j + 16] * row;\n"                                                                                     \
    "  }\n"                                                                                                            \
    "  return clamp(c / max(sx * sy, 1e-6), 0.0, 1.0);\n"   /* (Catmull-Rom and Lanczos ring: no values out of range) */ \
    "#endif\n"                                                                                                         \
    "}\n"
#define PRESENT_SCALE_SRC(N)                                                                                           \
    "#version 450\n"                                                                                                   \
    "layout(set = 0, binding = 0) uniform sampler2D t;\n"                                                              \
    "layout(push_constant) uniform P { vec4 a; vec4 crop; vec4 pf; };\n"  /* (pf.x the screen filter, yz the rect) */ \
    "layout(location = 0) in vec2 uv;\n"                                                                               \
    "layout(location = 0) out vec4 o;\n"                                                                               \
    SCALE_KERNEL_SRC(N)                                                                                                \
    "void main() {\n"                                                                                                  \
    "  vec3 c = scale_tap(uv, crop, pf.yz);\n"                                                                         \
    SCREEN_FILTER_SRC("vec3")                                                                                          \
    "  o = vec4(c, 1.0);\n"                                                                                            \
    "}\n"
// The Sharpness row's upscale pass with the scale_filter kernel (upbil.frag's frame: uv = pixel x a.xy; b.xy the
// contents' share of the input, b.zw the output size); the screen filter stays in the present after it.
#define UPSCALE_FILT_SRC(N)                                                                                            \
    "#version 450\n"                                                                                                   \
    "layout(set = 0, binding = 0) uniform sampler2D t;\n"                                                              \
    "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"                                                        \
    "layout(location = 0) out vec4 o;\n"                                                                               \
    SCALE_KERNEL_SRC(N)                                                                                                \
    "void main() { o = vec4(scale_tap(gl_FragCoord.xy * pc.a.xy, vec4(0.0, 0.0, pc.b.xy), pc.b.zw), 1.0); }\n"
// The present (present.frag) and the present with RCAS folded in (present_rcas.frag): DECL / DITH are spliced in for
// the dithered variants (empty: the text is unchanged, so the SPIR-V cache keys stay the same)
#define PRESENT_FRAG_SRC(DECL, DITH) \
    "#version 450\n" \
    "layout(set = 0, binding = 0) uniform sampler2D t;\n" \
    DECL \
    "layout(push_constant) uniform F { layout(offset = 32) vec4 pf; };\n" /* (the screen filter) */ \
    "layout(location = 0) in vec2 uv;\n" \
    "layout(location = 0) out vec4 o;\n" \
    "void main() {\n" \
    "  vec3 c = texture(t, uv).rgb;\n" \
    SCREEN_FILTER_SRC("vec3") \
    DITH \
    "  o = vec4(c, 1.0);\n" \
    "}\n"
#define PRESENT_RCAS_FRAG_SRC(DECL, DITH) \
    "#version 450\n" \
    "layout(set = 0, binding = 0) uniform mediump sampler2D t;\n" \
    DECL \
    "layout(push_constant) uniform F { layout(offset = 32) vec4 pf; };\n" /* (the screen filter) */ \
    "layout(location = 0) in vec2 uv;\n" \
    "layout(location = 0) out vec4 o;\n" \
    "ivec2 sz;\n" \
    "mediump vec3 tap(ivec2 p) { return texelFetch(t, clamp(p, ivec2(0), sz - 1), 0).rgb; }\n" \
    "mediump float lum(mediump vec3 c) { return c.g + 0.5 * (c.r + c.b); }\n" \
    "void main() {\n" \
    "  sz = textureSize(t, 0);\n" \
    "  ivec2 ip = ivec2(floor(uv * vec2(sz)));\n" \
    RCAS_LOBE_SRC \
    "  float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * exp2(-0.2) * nz;\n" \
    "  vec3 c = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);\n" \
    SCREEN_FILTER_SRC("vec3") \
    DITH \
    "  o = vec4(c, 1.0);\n" \
    "}\n"
// NXGLUE_DITHER: the 64 x 64 blue noise (bluenoise64.inc, CC0; R8, binding 1 of the present's set) at the window
// pixel, centred ((v + 0.5) / 256 - 0.5), one step of the window image's format (STEP = 255.0 or 1023.0)
#define DITHER_DECL_SRC "layout(set = 0, binding = 1) uniform sampler2D bn;\n"
#define DITHER_SRC(STEP) "  c += ((texelFetch(bn, ivec2(gl_FragCoord.xy) & 63, 0).r * 255.0 + 0.5) / 256.0 - 0.5) / " STEP ";\n"
// The deband (third_party/deband/gfxhost/deband.frag, MIT): GLSL text from the Makefile; its function deband() only,
// spliced into the present (present_variant_src) after the present's own #version line
static const char k_deband_src[] =
#include "deband_frag.inc"
    ;
static const char *deband_fn(void) {
    const char *r = strchr(k_deband_src, '\n');
    return r ? r + 1 : k_deband_src;
}
// NXGLUE_DITHER grain (3): triangular-PDF blue noise (two fetches of the noise at offset texels, -1..1), LSB steps
// of the window image's format at black, less in the lights (x (1 - 0.6 luma)); LSB 3 (deband-opt 12-04)
#define GRAIN_SRC(LSB, STEP) \
    "  { ivec2 gq = ivec2(gl_FragCoord.xy);\n" \
    "    float gn = (texelFetch(bn, gq & 63, 0).r + texelFetch(bn, (gq + ivec2(32, 32)) & 63, 0).r) * (255.0 / 256.0) + 1.0 / 256.0 - 1.0;\n" \
    "    float gl = clamp(dot(c, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);\n" \
    "    c += gn * (" LSB " * (1.0 - 0.6 * gl)) / " STEP "; }\n"
// The present with the deband folded in and / or the grain (deband-opt 12-04): "present[_rcas][_db][_d8|_d10|_g8|_g10]
// .frag". _db: deband() of third_party/deband (MIT) on the image the present samples, its taps inside the uv crop (the
// contents' part); with _rcas the analyses read the unsharpened texel and the sharpened colour is kept where no banding
// is found. _g8 / _g10: the grain in place of the one-step dither. The noise (binding 1) is declared in every one.
static const char *present_variant_src(const char *name) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static struct { char name[40]; char *src; } made[24];
    const char *p = name + 7;   // (after "present")
    bool rcas = !strncmp(p, "_rcas", 5);
    if (rcas) p += 5;
    bool db = !strncmp(p, "_db", 3);
    if (db) p += 3;
    const char *noise = "";
    if (!strcmp(p, "_d8.frag")) noise = DITHER_SRC("255.0");
    else if (!strcmp(p, "_d10.frag")) noise = DITHER_SRC("1023.0");
    else if (!strcmp(p, "_g8.frag")) noise = GRAIN_SRC("3.0", "255.0");
    else if (!strcmp(p, "_g10.frag")) noise = GRAIN_SRC("3.0", "1023.0");
    else if (strcmp(p, ".frag")) return NULL;
    if (!db && !*noise) return NULL;
    pthread_mutex_lock(&mu);
    const char *out = NULL;
    for (int i = 0; i < 24 && made[i].src; i++) if (!strcmp(made[i].name, name)) out = made[i].src;
    if (!out) {
        const char *fn = db ? deband_fn() : "";
        size_t n = strlen(fn) + strlen(noise) + 4096;
        char *s = malloc(n);
        if (s) {
            snprintf(s, n,
                     "#version 450\n"
                     "%s"   // (db: deband() of deband.frag)
                     "layout(set = 0, binding = 0) uniform %ssampler2D t;\n"
                     DITHER_DECL_SRC
                     "layout(push_constant) uniform F { vec4 pa; vec4 crop; vec4 pf; };\n"   // (vertex: flip, crop; the screen filter)
                     "layout(location = 0) in vec2 uv;\n"
                     "layout(location = 0) out vec4 o;\n"
                     "%s"
                     "void main() {\n"
                     "%s"
                     "%s"
                     SCREEN_FILTER_SRC("vec3")
                     "%s"
                     "  o = vec4(c, 1.0);\n"
                     "}\n",
                     fn, rcas ? "mediump " : "",
                     rcas ? "ivec2 sz;\n"
                            "mediump vec3 tap(ivec2 p) { return texelFetch(t, clamp(p, ivec2(0), sz - 1), 0).rgb; }\n"
                            "mediump float lum(mediump vec3 c) { return c.g + 0.5 * (c.r + c.b); }\n" : "",
                     rcas ? "  sz = textureSize(t, 0);\n"
                            "  ivec2 ip = ivec2(floor(uv * vec2(sz)));\n"
                            RCAS_LOBE_SRC
                            "  float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * exp2(-0.2) * nz;\n"
                            "  vec3 c = (lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0);\n"
                          : "  vec3 c = texture(t, uv).rgb;\n",
                     db ? (rcas ? "  { vec2 px = 1.0 / vec2(sz);\n"
                                  "    vec2 lo = min(crop.xy, crop.xy + crop.zw), hi = max(crop.xy, crop.xy + crop.zw) - 0.5 * px;\n"
                                  "    c = deband(t, bn, (vec2(ip) + 0.5) * px, px, lo, hi, e, c); }\n"
                                : "  { vec2 px = 1.0 / vec2(textureSize(t, 0));\n"
                                  "    vec2 lo = min(crop.xy, crop.xy + crop.zw), hi = max(crop.xy, crop.xy + crop.zw) - 0.5 * px;\n"
                                  "    c = deband(t, bn, uv, px, lo, hi, c, c); }\n")
                        : "",
                     noise);
            for (int i = 0; i < 24; i++) if (!made[i].src) { snprintf(made[i].name, sizeof made[i].name, "%s", name); made[i].src = s; break; }
        }
        out = s;
    }
    pthread_mutex_unlock(&mu);
    return out;
}
static const char *builtin_src(const char *name, int *stage) {
    if (!strcmp(name, "present.vert")) {
        *stage = STAGE_VERTEX;
        // pv[0].x: flip (lower-left origin), pv[1]: uv crop (origin, size). Fullscreen triangle; Vulkan NDC y points down.
        return "#version 450\n"
               "layout(push_constant) uniform P { vec4 a; vec4 crop; } pc;\n"
               "layout(location = 0) out vec2 uv;\n"
               "void main() {\n"
               "  vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
               "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
               "  vec2 u = vec2(p.x, pc.a.x > 0.5 ? 1.0 - p.y : p.y);\n"
               "  uv = pc.crop.xy + u * pc.crop.zw;\n"
               "}\n";
    }
    // present.frag with FSR 1's RCAS sharpen folded in: when the present draws EASU's output 1:1 (the whole image, its
    // size in the window), the sharpen reads EASU's image here instead of a pass of its own - one full-window image less
    // written and read back. Same math as rcas.frag (sharpness 0.2 stops).
    if (!strcmp(name, "present_rcas.frag")) {
        *stage = STAGE_FRAGMENT;
        return PRESENT_RCAS_FRAG_SRC("", "");
    }
    // the present with the blue-noise dither (NXGLUE_DITHER, exec_present.c present_pipeline_ex): _d8 into an 8-bit
    // UNORM window image, _d10 into a 10-bit one (one step of amplitude)
    if (!strcmp(name, "present_d8.frag")) { *stage = STAGE_FRAGMENT; return PRESENT_FRAG_SRC(DITHER_DECL_SRC, DITHER_SRC("255.0")); }
    if (!strcmp(name, "present_d10.frag")) { *stage = STAGE_FRAGMENT; return PRESENT_FRAG_SRC(DITHER_DECL_SRC, DITHER_SRC("1023.0")); }
    if (!strcmp(name, "present_rcas_d8.frag")) { *stage = STAGE_FRAGMENT; return PRESENT_RCAS_FRAG_SRC(DITHER_DECL_SRC, DITHER_SRC("255.0")); }
    if (!strcmp(name, "present_rcas_d10.frag")) { *stage = STAGE_FRAGMENT; return PRESENT_RCAS_FRAG_SRC(DITHER_DECL_SRC, DITHER_SRC("1023.0")); }
    if (!strncmp(name, "present_", 8) && (strstr(name, "_db") || strstr(name, "_g8") || strstr(name, "_g10"))) {
        *stage = STAGE_FRAGMENT;
        return present_variant_src(name);
    }
    if (!strncmp(name, "present_f", 9) && name[9] >= '1' && name[9] <= '5' && !strcmp(name + 10, ".frag")) {
        *stage = STAGE_FRAGMENT;
        static const char *const src[5] = {PRESENT_SCALE_SRC("1"), PRESENT_SCALE_SRC("2"), PRESENT_SCALE_SRC("3"),
                                           PRESENT_SCALE_SRC("4"), PRESENT_SCALE_SRC("5")};
        return src[name[9] - '1'];
    }
    if (!strncmp(name, "upf", 3) && name[3] >= '1' && name[3] <= '5' && !strcmp(name + 4, ".frag")) {
        *stage = STAGE_FRAGMENT;
        static const char *const src[5] = {UPSCALE_FILT_SRC("1"), UPSCALE_FILT_SRC("2"), UPSCALE_FILT_SRC("3"),
                                           UPSCALE_FILT_SRC("4"), UPSCALE_FILT_SRC("5")};
        return src[name[3] - '1'];
    }
    if (!strcmp(name, "present.frag")) {
        *stage = STAGE_FRAGMENT;
        return PRESENT_FRAG_SRC("", "");
    }
    // an outside renderer's screens (vulkan/ext_present.c gfxhost__ext_screens_draw): a fullscreen triangle in the screen's
    // viewport, pc.a.x quarter turns clockwise of the image, pc.a.y its opacity (blended)
    if (!strcmp(name, "screen.vert")) {
        *stage = STAGE_VERTEX;
        return "#version 450\n"
               "layout(push_constant) uniform P { vec4 a; } pc;\n"
               "layout(location = 0) out vec2 uv;\n"
               "void main() {\n"
               "  vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
               "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
               "  int r = int(pc.a.x + 0.5);\n"
               "  uv = r == 1 ? vec2(p.y, 1.0 - p.x) : r == 2 ? vec2(1.0 - p.x, 1.0 - p.y) : r == 3 ? vec2(1.0 - p.y, p.x) : p;\n"
               "}\n";
    }
    if (!strcmp(name, "screen.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(push_constant) uniform P { vec4 a; } pc;\n"
               "layout(location = 0) in vec2 uv;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() { o = vec4(texture(t, uv).rgb, pc.a.y); }\n";
    }
    // ---- (HOST_ABI 47, ext_present.c) an outside renderer's HUD widgets: a crop of a sub screen in a widget's rect
    // (turned with the layout), its opacity faded by the activity buffer's unchanged-frame count; and the activity pass
    // (8 x 8 cell hashes of a crop, the count reset on a change)
    if (!strcmp(name, "hud_widget.vert")) {
        *stage = STAGE_VERTEX;
        return "#version 450\n"
               "layout(push_constant) uniform P { vec4 a; vec4 uv; vec4 cl; vec4 f; } pc;\n"
               "layout(location = 0) out vec2 uv;\n"
               "void main() {\n"
               "  vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
               "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
               "  int r = int(pc.a.x + 0.5);\n"
               "  vec2 q = r == 1 ? vec2(p.y, 1.0 - p.x) : r == 2 ? vec2(1.0 - p.x, 1.0 - p.y) : r == 3 ? vec2(1.0 - p.y, p.x) : p;\n"
               "  uv = mix(pc.uv.xy, pc.uv.zw, q);\n"
               "}\n";
    }
    if (!strcmp(name, "hud_widget.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(std430, set = 0, binding = 1) readonly buffer A { uint w[]; } act;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 uv; vec4 cl; vec4 f; } pc;\n"
               "layout(location = 0) in vec2 uv;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() {\n"
               "  float op = pc.a.y;\n"
               "  if (pc.a.w > 0.5) {\n"
               "    float still = float(act.w[uint(pc.f.x + 0.5) + 64u]);\n"
               "    op = mix(pc.a.y, pc.a.z, clamp((still - pc.f.y) / max(pc.f.z, 1.0), 0.0, 1.0));\n"
               "  }\n"
               "  o = vec4(texture(t, clamp(uv, pc.cl.xy, pc.cl.zw)).rgb, op);\n"
               "}\n";
    }
    if (!strcmp(name, "hud_act.comp")) {
        *stage = STAGE_COMPUTE;
        return "#version 450\n"
               "layout(local_size_x = 64) in;\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(std430, set = 0, binding = 1) buffer A { uint w[]; } act;\n"
               "layout(push_constant) uniform P { ivec4 crop; ivec4 row; } pc;\n"
               "shared uint changed;\n"
               "void main() {\n"
               "  uint i = gl_LocalInvocationIndex;\n"
               "  if (i == 0u) changed = 0u;\n"
               "  barrier();\n"
               "  int cx = int(i % 8u), cy = int(i / 8u);\n"
               "  int x0 = pc.crop.x + pc.crop.z * cx / 8, x1 = pc.crop.x + pc.crop.z * (cx + 1) / 8;\n"
               "  int y0 = pc.crop.y + pc.crop.w * cy / 8, y1 = pc.crop.y + pc.crop.w * (cy + 1) / 8;\n"
               "  uint h = 2166136261u;\n"
               "  for (int y = y0; y < y1; y++)\n"
               "    for (int x = x0; x < x1; x++) h = (h ^ packUnorm4x8(texelFetch(t, ivec2(x, y), 0))) * 16777619u;\n"
               "  uint b = uint(pc.row.x);\n"
               "  if (act.w[b + i] != h) atomicOr(changed, 1u);\n"
               "  act.w[b + i] = h;\n"
               "  barrier();\n"
               "  if (i == 0u) act.w[b + 64u] = changed != 0u ? 0u : min(act.w[b + 64u] + 1u, 1000000u);\n"
               "}\n";
    }
    // (HOST_ABI 48) an outside frame's UI layer (ext_present.c ui_draw): premultiplied RGBA x the opacity, blended
    // ONE / ONE_MINUS_SRC_ALPHA
    if (!strcmp(name, "screen_pm.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(push_constant) uniform P { vec4 a; } pc;\n"
               "layout(location = 0) in vec2 uv;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() { o = texture(t, uv) * pc.a.y; }\n";
    }
    // ---- decoded video, NV12 -> RGBA (exec.c vk_convert_nv12): the stream's matrix and range as three rows of an
    // affine map on (Y, Cb, Cr, 1) (push constants, exec_present.c nv12_rows; colour word 0 = limited range BT.601, the
    // only conversion before the colour word). Fullscreen triangle; Vulkan NDC y points down, so uv = p.
    if (!strcmp(name, "nv12.vert")) {
        *stage = STAGE_VERTEX;
        return "#version 450\n"
               "layout(location = 0) out vec2 uv;\n"
               "void main() {\n"
               "  vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
               "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
               "  uv = p;\n"
               "}\n";
    }
    if (!strcmp(name, "nv12.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D ty;\n"
               "layout(set = 0, binding = 1) uniform sampler2D tuv;\n"
               "layout(push_constant) uniform K { vec4 r, g, b; } k;\n"
               "layout(location = 0) in vec2 uv;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() {\n"
               "  vec4 s = vec4(texture(ty, uv).r, texture(tuv, uv).rg, 1.0);\n"
               "  o = vec4(clamp(vec3(dot(k.r, s), dot(k.g, s), dot(k.b, s)), 0.0, 1.0), 1.0);\n"
               "}\n";
    }
    // ---- post passes before the present (Video tab "Anti-aliasing" / "Upscaler"): exec.c vk_present_draw.
    // Each draws a fullscreen triangle into an image the size of its output; push constants: two vec4.
    // Depth copy that upsamples (exec.c depth_upsample_draw): bilinear depth from the source region. a.xy = the
    // destination rectangle's origin, a.zw = source texels per destination pixel; b.xy / b.zw = the source region's
    // first / last texel. Texel fetches: depth formats need no linear-filter support this way.
    if (!strcmp(name, "depthup.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } p;\n"
               "void main() {\n"
               "  vec2 s = p.b.xy + (gl_FragCoord.xy - p.a.xy) * p.a.zw - 0.5;\n"
               "  vec2 fl = floor(s);\n"
               "  vec2 f = s - fl;\n"
               "  ivec2 lo = ivec2(p.b.xy), hi = ivec2(p.b.zw);\n"
               "  ivec2 i0 = clamp(ivec2(fl), lo, hi), i1 = clamp(ivec2(fl) + ivec2(1), lo, hi);\n"
               "  float d00 = texelFetch(t, i0, 0).r;\n"
               "  float d10 = texelFetch(t, ivec2(i1.x, i0.y), 0).r;\n"
               "  float d01 = texelFetch(t, ivec2(i0.x, i1.y), 0).r;\n"
               "  float d11 = texelFetch(t, i1, 0).r;\n"
               "  gl_FragDepth = mix(mix(d00, d10, f.x), mix(d01, d11, f.x), f.y);\n"
               "}\n";
    }
    // The temporal upscaler's input pass (exec_present.c up_run, CONTRACTS §1.38): the scene depth to R32F (output 0)
    // and the motion-vector target's B (blended draws' alpha) x a.x (reactive_max) to R8 (output 1). Texel fetches.
    if (!strcmp(name, "asr_prep.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D d;\n"
               "layout(set = 0, binding = 1) uniform sampler2D mv;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } p;\n"
               "layout(location = 0) out float od;\n"
               "layout(location = 1) out float orx;\n"
               "void main() {\n"
               "  ivec2 c = ivec2(gl_FragCoord.xy);\n"
               "  od = texelFetch(d, c, 0).r;\n"
               "  orx = clamp(texelFetch(mv, c, 0).b, 0.0, 1.0) * p.a.x;\n"
               "}\n";
    }
    // (HOST_ABI 48) the input pass of an outside frame (exec_present.c up_run): its depth to R32F (output 0), no
    // reactive mask (output 1: 0), its vectors' R, G x a.xy (their scale) to the RGBA16F UV deltas (output 2)
    if (!strcmp(name, "ext_prep.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D d;\n"
               "layout(set = 0, binding = 1) uniform sampler2D mv;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } p;\n"
               "layout(location = 0) out float od;\n"
               "layout(location = 1) out float orx;\n"
               "layout(location = 2) out vec4 omv;\n"
               "void main() {\n"
               "  ivec2 c = ivec2(gl_FragCoord.xy);\n"
               "  od = texelFetch(d, c, 0).r;\n"
               "  orx = 0.0;\n"
               "  omv = vec4(texelFetch(mv, c, 0).rg * p.a.xy, 0.0, 0.0);\n"
               "}\n";
    }
    if (!strcmp(name, "post.vert")) {
        *stage = STAGE_VERTEX;
        return "#version 450\n"
               "void main() {\n"
               "  vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
               "  gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);\n"
               "}\n";
    }
    // SMAA 1x (third_party/smaa, runtime/nvn/smaa_data.c): the reference SMAA.hlsl in its GLSL mode, High preset,
    // with an entry point per pass. a = SMAA_RT_METRICS (1 / size, size). The vertex-stage offset helpers run per
    // pixel here. Luma edges (t0 = colour) -> blending weights (t0 = edges, t1 = area, t2 = search) -> neighbourhood
    // blending (t0 = colour, t1 = weights). Vulkan's texture origin is top-left, as SMAA expects (no flips).
    if (!strncmp(name, "smaa_", 5)) {
        *stage = STAGE_FRAGMENT;
        static char *src[3];
        int k = !strcmp(name, "smaa_edge.frag") ? 0 : !strcmp(name, "smaa_weight.frag") ? 1 : !strcmp(name, "smaa_blend.frag") ? 2 : -1;
        if (k < 0) return NULL;
        if (!src[k]) {
            extern const char smaa_hlsl_src[];
            static const char *head =
                "#version 450\n"
                "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
                "#define SMAA_RT_METRICS pc.a\n"
                "#define SMAA_GLSL_4\n"
                "#define SMAA_PRESET_HIGH\n";
            static const char *mains[3] = {
                "layout(set = 0, binding = 0) uniform sampler2D t0;\n"
                "layout(location = 0) out vec4 o;\n"
                "void main() {\n"
                "  vec2 uv = gl_FragCoord.xy * SMAA_RT_METRICS.xy;\n"
                "  vec4 off[3];\n"
                "  SMAAEdgeDetectionVS(uv, off);\n"
                "  o = vec4(SMAALumaEdgeDetectionPS(uv, off, t0), 0.0, 0.0);\n"
                "}\n",
                "layout(set = 0, binding = 0) uniform sampler2D t0;\n"
                "layout(set = 0, binding = 1) uniform sampler2D t1;\n"
                "layout(set = 0, binding = 2) uniform sampler2D t2;\n"
                "layout(location = 0) out vec4 o;\n"
                "void main() {\n"
                "  vec2 uv = gl_FragCoord.xy * SMAA_RT_METRICS.xy, pix;\n"
                "  vec4 off[3];\n"
                "  SMAABlendingWeightCalculationVS(uv, pix, off);\n"
                "  o = SMAABlendingWeightCalculationPS(uv, pix, off, t0, t1, t2, vec4(0.0));\n"
                "}\n",
                "layout(set = 0, binding = 0) uniform sampler2D t0;\n"
                "layout(set = 0, binding = 1) uniform sampler2D t1;\n"
                "layout(location = 0) out vec4 o;\n"
                "void main() {\n"
                "  vec2 uv = gl_FragCoord.xy * SMAA_RT_METRICS.xy;\n"
                "  vec4 off;\n"
                "  SMAANeighborhoodBlendingVS(uv, off);\n"
                "  o = vec4(SMAANeighborhoodBlendingPS(uv, off, t0, t1).rgb, 1.0);\n"
                "}\n"};
            size_t n = strlen(head) + strlen(smaa_hlsl_src) + strlen(mains[k]) + 1;
            src[k] = malloc(n);
            snprintf(src[k], n, "%s%s%s", head, smaa_hlsl_src, mains[k]);
        }
        return src[k];
    }
    // AMD FidelityFX Super Resolution 1 (MIT), EASU: edge-adaptive upscale. a = (in / out scale xy, offset zw),
    // b.xy = input size. 12 taps around the source pixel, direction / edge length from luma, Lanczos-2-like
    // weights stretched along the edge, clamped to the nearest 4 (no ringing).
    if (!strcmp(name, "easu.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               FSR_PASS_HEAD_SRC
               "void setf(inout vec2 dir, inout float len, float w, float lA, float lB, float lC, float lD, float lE) {\n"
               "  float dx = lD - lB, dy = lE - lA;\n"
               "  float lx = clamp(abs(dx) / max(max(abs(lD - lC), abs(lC - lB)), 1.0 / 65536.0), 0.0, 1.0);\n"
               "  float ly = clamp(abs(dy) / max(max(abs(lE - lC), abs(lC - lA)), 1.0 / 65536.0), 0.0, 1.0);\n"
               "  dir += vec2(dx, dy) * w;\n"
               "  len += (lx * lx + ly * ly) * w;\n"
               "}\n"
               "void tapf(inout mediump vec3 ac, inout mediump float aw, mediump vec2 off, mediump vec2 dir, mediump vec2 len2,\n"
               "          mediump float lob, mediump float clp, mediump vec3 c) {\n"
               "  mediump vec2 v = vec2(dot(off, dir), dot(off, vec2(-dir.y, dir.x))) * len2;\n"
               "  mediump float d2 = min(dot(v, v), clp);\n"
               "  mediump float wb = 0.4 * d2 - 1.0, wa = lob * d2 - 1.0;\n"
               "  wb *= wb; wa *= wa;\n"
               "  mediump float w = (1.5625 * wb - 0.5625) * wa;\n"
               "  ac += c * w; aw += w;\n"
               "}\n"
               "void main() {\n"
               "  vec2 pp = floor(gl_FragCoord.xy) * pc.a.xy + pc.a.zw;\n"
               "  vec2 fpf = floor(pp); pp -= fpf;\n"
               "  ivec2 fp = ivec2(fpf);\n"
               "  //    b c\n"
               "  //  e f g h\n"
               "  //  i j k l\n"
               "  //    n o\n"
               "  mediump vec3 bC = tap(fp + ivec2(0, -1)), cC = tap(fp + ivec2(1, -1));\n"
               "  mediump vec3 eC = tap(fp + ivec2(-1, 0)), fC = tap(fp), gC = tap(fp + ivec2(1, 0)), hC = tap(fp + ivec2(2, 0));\n"
               "  mediump vec3 iC = tap(fp + ivec2(-1, 1)), jC = tap(fp + ivec2(0, 1)), kC = tap(fp + ivec2(1, 1)), lC = tap(fp + ivec2(2, 1));\n"
               "  mediump vec3 nC = tap(fp + ivec2(0, 2)), oC = tap(fp + ivec2(1, 2));\n"
               "  mediump float bL = lum(bC), cL = lum(cC), eL = lum(eC), fL = lum(fC), gL = lum(gC), hL = lum(hC);\n"
               "  mediump float iL = lum(iC), jL = lum(jC), kL = lum(kC), lL = lum(lC), nL = lum(nC), oL = lum(oC);\n"
               "  vec2 dir = vec2(0.0);\n"
               "  float len = 0.0;\n"
               "  setf(dir, len, (1.0 - pp.x) * (1.0 - pp.y), bL, eL, fL, gL, jL);\n"
               "  setf(dir, len, pp.x * (1.0 - pp.y), cL, fL, gL, hL, kL);\n"
               "  setf(dir, len, (1.0 - pp.x) * pp.y, fL, iL, jL, kL, nL);\n"
               "  setf(dir, len, pp.x * pp.y, gL, jL, kL, lL, oL);\n"
               "  float dr = dot(dir, dir);\n"
               "  bool zro = dr < 1.0 / 32768.0;\n"
               "  dir = zro ? vec2(1.0, 0.0) : dir * inversesqrt(dr);\n"
               "  len = len * 0.5; len *= len;\n"
               "  float stretch = dot(dir, dir) / max(abs(dir.x), abs(dir.y));\n"
               "  vec2 len2 = vec2(1.0 + (stretch - 1.0) * len, 1.0 - 0.5 * len);\n"
               "  float lob = 0.5 - 0.29 * len, clp = 1.0 / lob;\n"
               "  mediump vec3 mn = min(min(fC, gC), min(jC, kC)), mx = max(max(fC, gC), max(jC, kC));\n"
               "  mediump vec3 ac = vec3(0.0);\n"
               "  mediump float aw = 0.0;\n"
               "  tapf(ac, aw, vec2(0.0, -1.0) - pp, dir, len2, lob, clp, bC);\n"
               "  tapf(ac, aw, vec2(1.0, -1.0) - pp, dir, len2, lob, clp, cC);\n"
               "  tapf(ac, aw, vec2(-1.0, 1.0) - pp, dir, len2, lob, clp, iC);\n"
               "  tapf(ac, aw, vec2(0.0, 1.0) - pp, dir, len2, lob, clp, jC);\n"
               "  tapf(ac, aw, vec2(0.0, 0.0) - pp, dir, len2, lob, clp, fC);\n"
               "  tapf(ac, aw, vec2(-1.0, 0.0) - pp, dir, len2, lob, clp, eC);\n"
               "  tapf(ac, aw, vec2(1.0, 1.0) - pp, dir, len2, lob, clp, kC);\n"
               "  tapf(ac, aw, vec2(2.0, 1.0) - pp, dir, len2, lob, clp, lC);\n"
               "  tapf(ac, aw, vec2(2.0, 0.0) - pp, dir, len2, lob, clp, hC);\n"
               "  tapf(ac, aw, vec2(1.0, 0.0) - pp, dir, len2, lob, clp, gC);\n"
               "  tapf(ac, aw, vec2(1.0, 2.0) - pp, dir, len2, lob, clp, oC);\n"
               "  tapf(ac, aw, vec2(0.0, 2.0) - pp, dir, len2, lob, clp, nC);\n"
               "  o = vec4(min(mx, max(mn, ac / aw)), 1.0);\n"
               "}\n";
    }
    // The input upscale (exec_present.c vk_inframe_upin; scene / UI split L3). upin_in: the input's contents (b.xy) as
    // is, negatives and NaN to 0; a.x = 1 (an HDR input): the reversible tonemap c / (1 + max(rgb)) into [0, 1).
    if (!strcmp(name, "upin_in.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() {\n"
               "  vec4 c = texelFetch(t, clamp(ivec2(gl_FragCoord.xy), ivec2(0), ivec2(pc.b.xy) - 1), 0);\n"
               "  vec3 v = max(mix(c.rgb, vec3(0.0), bvec3(isnan(c.r), isnan(c.g), isnan(c.b))), vec3(0.0));\n"
               "  v = min(v, vec3(65504.0));\n"
               "  if (pc.a.x > 0.5) v /= 1.0 + max(v.r, max(v.g, v.b));\n"
               "  o = vec4(v, 1.0);\n"
               "}\n";
    }
    // The fused input upscale (NXGLUE_DEBUG_FEATURE=upin_fuse, default): upin_in's math per texel (UPIN_TAP_SRC: b.z = 1 an HDR input)
    // inside the pass that reads the input, and upin_out's inside the sharpen, so the chain is 3 passes with AA and 2
    // without, and the input-size copy and the RCAS image are never written.
    // upin_aa: fxaa.frag on the input itself. The corner lumas are the 2x2 texel means the half-pixel bilinear taps
    // gave (9 texel reads for the 5 taps); the taps along an edge are bilinear by hand, of texels in the upscale's
    // space, as the sampler filtered upin_in's image (b.xy = the input's contents size; texel positions clamp to it).
    if (!strcmp(name, "upin_aa.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               UPIN_TAP_SRC
               "mediump float lum(mediump vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
               "mediump vec3 bl(vec2 q) {\n"
               "  q -= 0.5;\n"
               "  vec2 f = floor(q);\n"
               "  mediump vec2 w = q - f;\n"
               "  ivec2 p = ivec2(f);\n"
               "  return mix(mix(tap(p), tap(p + ivec2(1, 0)), w.x), mix(tap(p + ivec2(0, 1)), tap(p + ivec2(1, 1)), w.x), w.y);\n"
               "}\n"
               "void main() {\n"
               "  ivec2 ip = ivec2(gl_FragCoord.xy);\n"
               "  mediump vec3 cM = tap(ip);\n"
               "  mediump float lM = lum(cM);\n"
               "  mediump float l00 = lum(tap(ip + ivec2(-1, -1))), l10 = lum(tap(ip + ivec2(0, -1))), l20 = lum(tap(ip + ivec2(1, -1)));\n"
               "  mediump float l01 = lum(tap(ip + ivec2(-1, 0))), l21 = lum(tap(ip + ivec2(1, 0)));\n"
               "  mediump float l02 = lum(tap(ip + ivec2(-1, 1))), l12 = lum(tap(ip + ivec2(0, 1))), l22 = lum(tap(ip + ivec2(1, 1)));\n"
               "  mediump float lNW = 0.25 * (l00 + l10 + l01 + lM), lNE = 0.25 * (l10 + l20 + lM + l21);\n"
               "  mediump float lSW = 0.25 * (l01 + lM + l02 + l12), lSE = 0.25 * (lM + l21 + l12 + l22);\n"
               "  mediump float lmin = min(lM, min(min(lNW, lNE), min(lSW, lSE))), lmax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));\n"
               "  if (lmax - lmin < max(0.0625, lmax * 0.125)) { o = vec4(cM, 1.0); return; }\n"
               "  vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));\n"
               "  float red = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);\n"
               "  dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + red), vec2(-8.0), vec2(8.0));\n"
               "  vec2 q = gl_FragCoord.xy;\n"
               "  mediump vec3 a = 0.5 * (bl(q - dir / 6.0) + bl(q + dir / 6.0));\n"
               "  mediump vec3 b = 0.5 * a + 0.25 * (bl(q - dir * 0.5) + bl(q + dir * 0.5));\n"
               "  mediump float lb = lum(b);\n"
               "  o = vec4(lb < lmin || lb > lmax ? a : b, 1.0);\n"
               "}\n";
    }
    // upin_easu (no AA): easu.frag's body with its taps read from the input through UPIN_TAP_SRC.
    if (!strcmp(name, "upin_easu.frag")) {
        static char buf[8192];
        static const char head[] = "#version 450\n" FSR_PASS_HEAD_SRC;
        const char *e = builtin_src("easu.frag", stage);
        snprintf(buf, sizeof buf, "#version 450\n" UPIN_TAP_SRC "mediump float lum(mediump vec3 c) { return c.g + 0.5 * (c.r + c.b); }\n%s",
                 e + sizeof head - 1);
        return buf;
    }
    // upin_rcas: rcas.frag on EASU's image (t), then upin_out's math on the result: a.x = sharpness, a.y = 1 (HDR): the
    // tonemap's inverse, a.zw = the input's alpha position per target pixel (t1, bilinear), b.xy = the target's size.
    if (!strcmp(name, "upin_rcas.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform mediump sampler2D t;\n"
               "layout(set = 0, binding = 1) uniform sampler2D t1;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
               "layout(location = 0) out vec4 o;\n"
               "mediump vec3 tap(ivec2 p) { return texelFetch(t, clamp(p, ivec2(0), ivec2(pc.b.xy) - 1), 0).rgb; }\n"
               "mediump float lum(mediump vec3 c) { return c.g + 0.5 * (c.r + c.b); }\n"
               "void main() {\n"
               "  ivec2 ip = ivec2(gl_FragCoord.xy);\n"
               RCAS_LOBE_SRC
               "  float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * pc.a.x * nz;\n"
               "  vec3 v = max((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), vec3(0.0));\n"
               "  if (pc.a.y > 0.5) v /= max(1.0 - max(v.r, max(v.g, v.b)), 1.0 / 4096.0);\n"
               "  o = vec4(v, texture(t1, gl_FragCoord.xy * pc.a.zw).a);\n"
               "}\n";
    }
    // The half-precision forms (NXGLUE_DEBUG_FEATURE=easu_fp16, exec_present.c upin_fp16): easu_h (with AA: the AA image) and
    // upin_easu_h (no AA: the input, tonemapped per texel in full precision) are EASU_H_BODY_SRC on easu.frag's / upin_easu's
    // texel read; upin_rcas_h is upin_rcas with the RCAS analysis (lumas, noise damping, lobe limits) in fp16 and, as
    // before, the blend of the five taps and the tonemap's inverse in fp32 (c / (1 - max) near max -> 1 needs it).
#define F16_HEAD "#version 450\n#extension GL_EXT_shader_explicit_arithmetic_types_float16 : require\n"
    if (!strcmp(name, "easu_h.frag")) {
        *stage = STAGE_FRAGMENT;
        return F16_HEAD FSR_PASS_HEAD_SRC EASU_H_BODY_SRC;
    }
    if (!strcmp(name, "upin_easu_h.frag")) {
        *stage = STAGE_FRAGMENT;
        return F16_HEAD UPIN_TAP_SRC EASU_H_BODY_SRC;
    }
    if (!strcmp(name, "upin_rcas_h.frag")) {
        *stage = STAGE_FRAGMENT;
        return F16_HEAD
               "layout(set = 0, binding = 0) uniform mediump sampler2D t;\n"
               "layout(set = 0, binding = 1) uniform sampler2D t1;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
               "layout(location = 0) out vec4 o;\n"
               "f16vec3 tap(ivec2 p) { return f16vec3(texelFetch(t, clamp(p, ivec2(0), ivec2(pc.b.xy) - 1), 0).rgb); }\n"
               "float16_t lum(f16vec3 c) { return c.g + 0.5hf * (c.r + c.b); }\n"
               "void main() {\n"
               "  ivec2 ip = ivec2(gl_FragCoord.xy);\n"
               "  f16vec3 b = tap(ip + ivec2(0, -1)), d = tap(ip + ivec2(-1, 0)), e = tap(ip), f = tap(ip + ivec2(1, 0)), h = tap(ip + ivec2(0, 1));\n"
               "  float16_t bL = lum(b), dL = lum(d), eL = lum(e), fL = lum(f), hL = lum(h);\n"
               "  float16_t nz = 0.25hf * (bL + dL + fL + hL) - eL;\n"
               "  float16_t rng = max(max(max(bL, dL), max(eL, fL)), hL) - min(min(min(bL, dL), min(eL, fL)), hL);\n"
               "  nz = 1.0hf - 0.5hf * clamp(abs(nz) / max(rng, 1.0hf / 16384.0hf), 0.0hf, 1.0hf);\n"
               "  f16vec3 mn4 = min(min(b, d), min(f, h)), mx4 = max(max(b, d), max(f, h));\n"
               "  f16vec3 hitMin = min(mn4, e) / max(4.0hf * mx4, f16vec3(1.0hf / 16384.0hf));\n"
               "  f16vec3 hitMax = (1.0hf - max(mx4, e)) / min(4.0hf * mn4 - 4.0hf, f16vec3(-1.0hf / 16384.0hf));\n"
               "  f16vec3 lobeRGB = max(-hitMin, hitMax);\n"
               "  float lobe = max(-(0.25 - 1.0 / 16.0), min(float(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b))), 0.0)) * pc.a.x * float(nz);\n"
               "  vec3 v = max((lobe * (vec3(b) + vec3(d) + vec3(f) + vec3(h)) + vec3(e)) / (4.0 * lobe + 1.0), vec3(0.0));\n"
               "  if (pc.a.y > 0.5) v /= max(1.0 - max(v.r, max(v.g, v.b)), 1.0 / 4096.0);\n"
               "  o = vec4(v, texture(t1, gl_FragCoord.xy * pc.a.zw).a);\n"
               "}\n";
    }
#undef F16_HEAD
    // GSR 1 (NXGLUE_DEBUG_TEST=upin_upscaler=gsr1): gsr1.frag as vendored (an image in [0, 1): the AA image, or an LDR input);
    // upin_gsr1 its text on an HDR input without AA (UPIN_GSR1_HELPERS_SRC: the reads replaced, the sampler highp)
    if (!strcmp(name, "gsr1.frag")) { *stage = STAGE_FRAGMENT; return k_gsr1_src; }
    if (!strcmp(name, "upin_gsr1.frag")) {
        static char *src;
        *stage = STAGE_FRAGMENT;
        if (!src) {
            char *a = str_subst(k_gsr1_src, "uniform mediump sampler2D ps0", "uniform highp sampler2D ps0");
            char *b = a ? str_subst(a, "textureGather(ps0,", "ugth(") : NULL;
            char *c = b ? str_subst(b, "textureLod(ps0,in_TEXCOORD0.xy,0.0).xyz;", "ucol(in_TEXCOORD0.xy);") : NULL;
            src = c ? str_subst(c, "float fastLanczos2(float x)", UPIN_GSR1_HELPERS_SRC "float fastLanczos2(float x)") : NULL;
            free(a), free(b), free(c);
            if (!src) FATAL("upin_gsr1.frag: third_party/gsr1/gfxhost/gsr1.frag no longer has the text it replaces\n");
        }
        return src;
    }
    // upin_out: t0 the upscaled image (same size as the target), t1 the input (its alpha, bilinear at a.zw of its
    // image: the contents' part); a.xy = 1 / target size; b.x = 1 (HDR): the tonemap's inverse c / (1 - max(rgb)).
    if (!strcmp(name, "upin_out.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t0;\n"
               "layout(set = 0, binding = 1) uniform sampler2D t1;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() {\n"
               "  vec3 v = max(texelFetch(t0, ivec2(gl_FragCoord.xy), 0).rgb, vec3(0.0));\n"
               "  if (pc.b.x > 0.5) v /= max(1.0 - max(v.r, max(v.g, v.b)), 1.0 / 4096.0);\n"
               "  o = vec4(v, texture(t1, gl_FragCoord.xy * pc.a.xy * pc.a.zw).a);\n"
               "}\n";
    }
    // AA at the scene's size before the one upscale (exec_copy.c pass_skip_up, spatial path; owner 11-29: AA before the
    // upscale, never on the upscaled image). Our own edge-directed blend: where the 2x2 luma corners show an edge, two
    // and four bilinear taps along it; the four-tap result unless it leaves the neighbourhood's luma range. a.xy = 1 / size.
    if (!strcmp(name, "fxaa.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
               "layout(location = 0) out vec4 o;\n"
               "float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
               "void main() {\n"
               "  vec2 px = pc.a.xy, uv = gl_FragCoord.xy * px;\n"
               "  vec3 cM = texture(t, uv).rgb;\n"
               "  float lM = lum(cM);\n"
               "  float lNW = lum(texture(t, uv + vec2(-0.5, -0.5) * px).rgb), lNE = lum(texture(t, uv + vec2(0.5, -0.5) * px).rgb);\n"
               "  float lSW = lum(texture(t, uv + vec2(-0.5, 0.5) * px).rgb), lSE = lum(texture(t, uv + vec2(0.5, 0.5) * px).rgb);\n"
               "  float lmin = min(lM, min(min(lNW, lNE), min(lSW, lSE))), lmax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));\n"
               "  if (lmax - lmin < max(0.0625, lmax * 0.125)) { o = vec4(cM, 1.0); return; }\n"
               "  vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));\n"
               "  float red = max((lNW + lNE + lSW + lSE) * 0.03125, 1.0 / 128.0);\n"
               "  dir = clamp(dir / (min(abs(dir.x), abs(dir.y)) + red), vec2(-8.0), vec2(8.0)) * px;\n"
               "  vec3 a = 0.5 * (texture(t, uv - dir / 6.0).rgb + texture(t, uv + dir / 6.0).rgb);\n"
               "  vec3 b = 0.5 * a + 0.25 * (texture(t, uv - dir * 0.5).rgb + texture(t, uv + dir * 0.5).rgb);\n"
               "  float lb = lum(b);\n"
               "  o = vec4(lb < lmin || lb > lmax ? a : b, 1.0);\n"
               "}\n";
    }
    // A plain bilinear upscale as a pass (the Sharpness row on the bilinear path, exec_present.c: the RCAS pass then reads
    // the upscaled image, as after EASU): uv = pixel x a.xy (the contents' share of the input over the output's size).
    if (!strcmp(name, "upbil.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() { o = vec4(texture(t, gl_FragCoord.xy * pc.a.xy).rgb, 1.0); }\n";
    }
    // FSR 1 RCAS: contrast-adaptive sharpening of the EASU output (same size). a.x = sharpness (exp2(-stops)),
    // b.xy = image size. The lobe is limited so the result stays inside the neighbours' range; noise is damped.
    if (!strcmp(name, "rcas.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               FSR_PASS_HEAD_SRC
               "void main() {\n"
               "  ivec2 ip = ivec2(gl_FragCoord.xy);\n"
               "  //    b\n"
               "  //  d e f\n"
               "  //    h\n"
               RCAS_LOBE_SRC
               "  float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * pc.a.x * nz;\n"
               "  o = vec4((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), 1.0);\n"
               "}\n";
    }
    // (ext-hdr-post-float, exec_present.c post_process) an outside HDR frame above paper white, in float post images. RCAS
    // and GSR 1 assume 0..1: rcas_w is rcas.frag on UPIN_TAP_SRC's reads (b.z = 1: the reversible tonemap c / (1 + max(rgb))
    // into [0, 1)) with the inverse c / (1 - max(rgb)) on its result, as upin_rcas; gsr1_w is upin_gsr1 with its reads
    // tonemapped per channel and the inverse per channel on its output. hdr_tm: a.x = 0 the tonemap, 1 its inverse, of the texel at the
    // pixel (b.xy = the source's size), negatives and NaN to 0: the temporal upscalers' input and output for such a frame.
    if (!strcmp(name, "rcas_w.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               UPIN_TAP_SRC
               "mediump float lum(mediump vec3 c) { return c.g + 0.5 * (c.r + c.b); }\n"
               "void main() {\n"
               "  ivec2 ip = ivec2(gl_FragCoord.xy);\n"
               RCAS_LOBE_SRC
               "  float lobe = max(-(0.25 - 1.0 / 16.0), min(max(lobeRGB.r, max(lobeRGB.g, lobeRGB.b)), 0.0)) * pc.a.x * nz;\n"
               "  vec3 v = max((lobe * (b + d + f + h) + e) / (4.0 * lobe + 1.0), vec3(0.0));\n"
               "  v /= max(1.0 - max(v.r, max(v.g, v.b)), 1.0 / 4096.0);\n"
               "  o = vec4(v, 1.0);\n"
               "}\n";
    }
    if (!strcmp(name, "gsr1_w.frag")) {
        static char *src;
        *stage = STAGE_FRAGMENT;
        if (!src) {
            // (per channel, c / (1 + c) and c / (1 - c): its edge test compares the gathered green, one channel, with
            // the centre's; a max(rgb) tonemap of the centre only would read a flat field as an edge)
            int st;
            const char *u = builtin_src("upin_gsr1.frag", &st);
            char *a = u ? str_subst(u, "return v / (1.0 + max(v.r, max(v.g, v.b)));", "return v / (1.0 + v);") : NULL;
            src = a ? str_subst(a, "out_Target0.xyzw = color;",
                                "out_Target0 = vec4(color.xyz / max(1.0 - color.xyz, vec3(1.0 / 4096.0)), 1.0);") : NULL;
            free(a);
            if (!src) FATAL("gsr1_w.frag: third_party/gsr1/gfxhost/gsr1.frag no longer has the text it replaces\n");
        }
        return src;
    }
    if (!strcmp(name, "hdr_tm.frag")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\n"
               "layout(set = 0, binding = 0) uniform sampler2D t;\n"
               "layout(push_constant) uniform P { vec4 a; vec4 b; } pc;\n"
               "layout(location = 0) out vec4 o;\n"
               "void main() {\n"
               "  vec3 c = texelFetch(t, clamp(ivec2(gl_FragCoord.xy), ivec2(0), ivec2(pc.b.xy) - 1), 0).rgb;\n"
               "  vec3 v = min(max(mix(c, vec3(0.0), isnan(c)), vec3(0.0)), vec3(65504.0));\n"
               "  float m = max(v.r, max(v.g, v.b));\n"
               "  o = vec4(pc.a.x > 0.5 ? v / max(1.0 - m, 1.0 / 4096.0) : v / (1.0 + m), 1.0);\n"
               "}\n";
    }
    if (!strcmp(name, "clear.vert")) {
        *stage = STAGE_VERTEX;
        return "#version 450\n"
               "layout(push_constant) uniform P { vec4 c; vec4 d; } pc;\n"
               "void main() {\n"
               "  vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);\n"
               "  gl_Position = vec4(p * 2.0 - 1.0, pc.d.x, 1.0);\n"
               "}\n";
    }
    // clear.frag.<f|i|u><index>: writes the push-constant colour to colour target <index>
    if (!strncmp(name, "clear.frag.", 11)) {
        *stage = STAGE_FRAGMENT;
        static __thread char buf[512];
        char k = name[11];
        int idx = atoi(name + 12);
        const char *ty = k == 'i' ? "ivec4" : k == 'u' ? "uvec4" : "vec4";
        const char *cv = k == 'i' ? "floatBitsToInt(pc.c)" : k == 'u' ? "floatBitsToUint(pc.c)" : "pc.c";
        snprintf(buf, sizeof buf,
                 "#version 450\n"
                 "layout(push_constant) uniform P { vec4 c; vec4 d; } pc;\n"
                 "layout(location = %d) out %s o;\n"
                 "void main() { o = %s; }\n", idx, ty, cv);
        return buf;
    }
    if (!strcmp(name, "clear.frag.none")) {
        *stage = STAGE_FRAGMENT;
        return "#version 450\nvoid main() {}\n";
    }
    return NULL;
}

VkShaderModule vk_builtin_shader(const char *name) {
    static struct { char name[32]; VkShaderModule m; } cache[64];
    static int n;
    for (int i = 0; i < n; i++) if (!strcmp(cache[i].name, name)) return cache[i].m;
    int stage = 0;
    const char *src = builtin_src(name, &stage);
    if (!src) FATAL("no built-in shader %s\n", name);
    VkShaderModule m = vk_compile_glsl(src, stage, name);
    if (!m) FATAL("built-in shader %s failed to compile\n", name);
    if (n < 64) { snprintf(cache[n].name, sizeof cache[n].name, "%s", name); cache[n++].m = m; }
    return m;
}
