// gfx-host: the translator in the library. A prep_add shader's translate job (prep.c),
// after every plugin's on_shader, calls gfxhost__xlat_build: the Maxwell code goes through the library's copy of
// src/nvn/maxwell/ (xlat_shim.h) to Vulkan GLSL, the GLSL through shaderc to SPIR-V, and the SPIR-V into the shared
// store's content-addressed entries (spirv_store.c) under a 128-bit key over everything that changes the output
// the code's hash, the stage, the variant, the draw-time state key, the translator options after
// device policy, a hash of each plugin's non-empty edit, GFXHOST_GLSL_ABI and the translator id. An entry already in
// the store is not compiled again (the code is still translated: the interface and the features come from it).
// The translator keeps process-wide state (its option caches, scratch buffers), so translations take one lock and
// its options are fixed for the process at the first one (D36).
// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "xlat_shim.h"
#undef fprintf   // (only the translator's own fprintf is diverted)
#include <shaderc/shaderc.h>
#include <stdlib.h>

#include "api.h"
#include "xlat_opts.h"
#include "../nvn/maxwell/shader.h"
#include "../nvn/vulkan/spv_post.h"
#define XXH_INLINE_ALL
#include "xxhash.h"

#ifndef SHADER_TRANSLATOR_ID
#define SHADER_TRANSLATOR_ID "dev"
#endif
const char gfxhost__translator_id[] = SHADER_TRANSLATOR_ID;

static pthread_mutex_t g_mx_mu = PTHREAD_MUTEX_INITIALIZER;   // the translator's globals and the process options

// ---- the features the translator reports per shader (CONTRACTS §3 usage `xlat` rows; names are this table's)
static const char *const g_feat_names[GFXHOST__XF_COUNT] = {
    [GFXHOST__XF_GMEM_LOAD] = "gmem_load",       [GFXHOST__XF_GMEM_STORE] = "gmem_store",
    [GFXHOST__XF_TEXTURE] = "texture",           [GFXHOST__XF_IMAGE] = "image",
    [GFXHOST__XF_BINDLESS] = "bindless_texture", [GFXHOST__XF_CBUF_INDEXED] = "cbuf_indexed",
    [GFXHOST__XF_DISCARD] = "discard",           [GFXHOST__XF_DEPTH_OUT] = "depth_out",
    [GFXHOST__XF_POINT_SIZE] = "point_size",     [GFXHOST__XF_LOCAL_MEM] = "local_memory",
    [GFXHOST__XF_PUSH] = "push_constants",       [GFXHOST__XF_RSCALE] = "render_scale_table",
};
const char *gfxhost__xlat_feature_name(uint32_t i) { return i < GFXHOST__XF_COUNT ? g_feat_names[i] : NULL; }

static uint32_t features_of(const ShaderInfo *si) {
    uint32_t f = 0;
    if (si->uses_gmem && !si->uses_gmem_store) f |= 1u << GFXHOST__XF_GMEM_LOAD;
    if (si->uses_gmem_store) f |= 1u << GFXHOST__XF_GMEM_STORE;
    for (int i = 0; i < si->ntex && i < 64; i++) {
        f |= 1u << (si->tex[i].is_image ? GFXHOST__XF_IMAGE : GFXHOST__XF_TEXTURE);
        if (si->tex[i].bindless) f |= 1u << GFXHOST__XF_BINDLESS;
    }
    if (si->cbuf_dynamic) f |= 1u << GFXHOST__XF_CBUF_INDEXED;
    if (si->uses_discard) f |= 1u << GFXHOST__XF_DISCARD;
    if (si->writes_depth) f |= 1u << GFXHOST__XF_DEPTH_OUT;
    if (si->writes_point_size) f |= 1u << GFXHOST__XF_POINT_SIZE;
    if (si->local_mem) f |= 1u << GFXHOST__XF_LOCAL_MEM;
    if (si->npush) f |= 1u << GFXHOST__XF_PUSH;
    if (si->uses_rscale) f |= 1u << GFXHOST__XF_RSCALE;
    return f;
}

// ---- the options after device policy: this instance's, and the process's (the translator's own)
static int knob_on(GfxhostInstance *inst, const char *key) {
    uint32_t src;
    const char *v = gfxhost__setting_lookup(inst, key, &src);
    return v && atoi(v) != 0;
}
static GfxhostXlatOpts opts_of(GfxhostInstance *inst) {
    GfxhostXlatOpts o = { .set = true };
    o.structured = knob_on(inst, "GFXHOST_SHADER_STRUCTURE");
    o.push = knob_on(inst, "GFXHOST_SHADER_PUSH");
    o.cb_vec4 = knob_on(inst, "NXGLUE_DEBUG_FEATURE:cb_vec4");
    {   // NXGLUE_DEBUG_FEATURE=cb_rows: the env / ini value, else 2 on Turnip (device fact cb_rows_default), else 0; logged once
        uint32_t cs; const char *cr = gfxhost__setting_lookup(inst, "NXGLUE_DEBUG_FEATURE:cb_rows", &cs);
        int v = cr ? atoi(cr) : inst->dev.cb_rows_default ? 2 : 0;
        o.cb_rows = (unsigned char)(v < 0 ? 0 : v > 2 ? 2 : v);
        static int logged;
        if (!logged) { logged = 1; gfxhost__log(inst, GFXHOST_LOG_INFO, "constant-buffer rows: mode %d (%s)", o.cb_rows, cr ? "NXGLUE_DEBUG_FEATURE=cb_rows set" : inst->dev.cb_rows_default ? "default on Turnip" : "default off"); }
    }
    o.opt_fs = knob_on(inst, "GFXHOST_SHADER_OPT_FS");
    o.quad_deriv = knob_on(inst, "NXGLUE_DEBUG_FEATURE:quad_deriv");
    // gathers + half a subtexel at the device's subTexelPrecisionBits (8 when it reports none)
    uint32_t stb = inst->vk_props.limits.subTexelPrecisionBits;
    o.gather_bits = knob_on(inst, "NXGLUE_DEBUG_FEATURE:gather_nudge") ? (unsigned char)(stb && stb < 24 ? stb : 8) : 0;
    o.stack_vars = inst->dev.stack_vars_default;   // (LA: variables on Intel only, #462 / #526)
    o.gmem_base = inst->gm_layout == GFXHOST__GL_SPARSE;   // (D53: the instance's guest layout, fixed at create)
    return o;
}
// the process's options (with g_mx_mu held): the first instance's; another instance's that differ are logged once
static GfxhostXlatOpts opts_process(GfxhostInstance *inst) {
    GfxhostXlatOpts mine = opts_of(inst);
    if (!gfxhost__xlat_opts.set) {
        gfxhost__xlat_opts = mine;
        gfxhost__mx_glsl_structured = mine.structured;
        gfxhost__mx_glsl_push = mine.push;
        gfxhost__mx_glsl_stack_vars = mine.stack_vars;
        gfxhost__mx_glsl_quad_deriv = mine.quad_deriv;
        gfxhost__mx_glsl_gather_nudge_bits = mine.gather_bits;
        gfxhost__log(inst, GFXHOST_LOG_INFO, "translator %s: structured %d, push %d, cb_vec4 %d, cb_rows %d, stack variables %d, "
                   "optimised fs/cs %d, quad shuffles through derivatives %d, gather bias bits %d, global memory %s",
                   gfxhost__translator_id, mine.structured, mine.push, mine.cb_vec4, mine.cb_rows, mine.stack_vars, mine.opt_fs,
                   mine.quad_deriv, mine.gather_bits,
                   mine.gmem_base ? "by window base address" : "as the translator's buffer");
    } else if (memcmp(&mine, &gfxhost__xlat_opts, sizeof mine) != 0 && !inst->xlat_opts_warned) {
        inst->xlat_opts_warned = 1;
        gfxhost__log(inst, GFXHOST_LOG_WARN, "translator options differ from the process's (fixed at its first "
                   "translation): this instance uses those");
    }
    return gfxhost__xlat_opts;
}

// ---- the edit hash (M7): no plugin name or version, only what the edit asks for (snippets by their text)
static uint64_t snip(const GfxhostPlug *g, uint32_t id, uint32_t kind, int *bad) {
    if (!id) return 0;
    if (id > g->snip_count || (kind && g->snip_kind[id - 1] != kind)) { *bad = 1; return 0; }
    return g->snip_hash[id - 1];
}
int gfxhost__xlat_edit_hash(GfxhostInstance *inst, uint32_t plugin_id, const GfxhostShaderEdit *e, uint64_t *out) {
    const GfxhostPlug *g = &inst->plugs[plugin_id - 1];
    *out = 0;
    int empty = !e->set && !e->out_transform && !e->insert_count && !e->build_policy && !e->patch_snippet &&
                !e->patch_search;
    for (int i = 0; i < 8; i++) empty &= !e->variant_snippet[i];
    if (empty) return 0;
    int bad = 0;
    XXH3_state_t st;
    XXH3_64bits_reset(&st);
    uint64_t w[16];
    uint32_t n = 0;
    w[n++] = 0x4e48454431ull;   // "NHED1"
    w[n++] = e->set;
    for (int i = 0; i < 8; i++) w[n++] = snip(g, e->variant_snippet[i], 0, &bad);
    w[n++] = snip(g, e->out_transform, GFXHOST_SNIP_OUT_TRANSFORM, &bad);
    w[n++] = (uint64_t)e->build_policy << 32 | e->insert_count;
    w[n++] = snip(g, e->patch_snippet, GFXHOST_SNIP_PATCH, &bad);
    XXH3_64bits_update(&st, w, n * sizeof w[0]);
    if (e->insert_count && !e->inserts) bad = 1;
    for (uint32_t i = 0; !bad && i < e->insert_count; i++) {
        const GfxhostShaderInsert *s = &e->inserts[i];
        uint64_t v[3] = { s->pc, s->where, snip(g, s->snippet, GFXHOST_SNIP_INSERT, &bad) };
        XXH3_64bits_update(&st, v, sizeof v);
    }
    if (e->patch_search) XXH3_64bits_update(&st, e->patch_search, strlen(e->patch_search) + 1);
    if (bad) return -1;
    *out = XXH3_64bits_digest(&st);
    if (!*out) *out = 1;
    return 0;
}

// ---- the key: XXH3-128 over a fixed little-endian record
static void put64(uint8_t *b, uint32_t *n, uint64_t v) {
    for (int i = 0; i < 8; i++) b[(*n)++] = (uint8_t)(v >> (8 * i));
}
// The record's version names what of the key's inputs reach the code: it must change when edits, replacements or
// variant defines start to be applied (M1b), so no entry built without them is found under their key (D36, D39).
static void key_of(const GfxhostShader *s, uint32_t stage, uint64_t variant, const ShaderKey *k, const GfxhostXlatOpts *o,
                   const uint64_t *edits, uint32_t nedit, uint32_t xflags, uint32_t spirv, uint8_t key[16]) {
    uint8_t b[256 + 8 * GFXHOST__XLAT_MAX_PARTS];
    uint32_t n = 0;
    put64(b, &n, 0x314b58484eull);   // "NHXK1": the record's own version
    put64(b, &n, s->hash);
    put64(b, &n, (uint64_t)GFXHOST_HASH_V1 << 32 | stage);
    put64(b, &n, variant);
    memcpy(b + n, k->attr_kind, 32), n += 32;
    memcpy(b + n, k->rt_kind, 8), n += 8;
    b[n++] = k->depth_minus_one, b[n++] = k->flip_y, b[n++] = k->flip_x, b[n++] = k->alpha_func;  // (0 when unset: as before)
    put64(b, &n, k->vs_out_mask);
    b[n++] = o->structured, b[n++] = o->push, b[n++] = (uint8_t)(o->cb_vec4 | o->cb_rows << 1), b[n++] = o->stack_vars;  // (cb_rows in bit 1: the keys before it when off)
    // the guest memory form (D53): 0 the translator's own (one buffer until M1b sets the chunk table up), 1 by window
    // base address (the sparse layout)
    b[n++] = o->opt_fs && stage != GFXHOST_STAGE_VS, b[n++] = o->gmem_base ? 1 : 0;
    b[n++] = (uint8_t)xflags, b[n++] = o->gather_bits;   // (0 with the gather bias off: the keys before it)
    put64(b, &n, GFXHOST_GLSL_ABI);
    for (uint32_t i = 0; i < nedit; i++) put64(b, &n, edits[i]);
    put64(b, &n, nedit);
    // (r24) "VSPV12": SPIR-V 1.5 (absent: 1.6, the keys before it); r48: "VSPV11" SPIR-V 1.3, "VSPV14" 1.4
    if (spirv == 15) put64(b, &n, 0x3231535056ull);
    else if (spirv == 14) put64(b, &n, 0x3431535056ull);
    else if (spirv && spirv < 14) put64(b, &n, 0x3131535056ull);
    size_t tl = strlen(gfxhost__translator_id);
    XXH3_state_t st;
    XXH3_128bits_reset(&st);
    XXH3_128bits_update(&st, b, n);
    XXH3_128bits_update(&st, gfxhost__translator_id, tl);
    XXH128_canonical_t c;
    XXH128_canonicalFromHash(&c, XXH3_128bits_digest(&st));
    memcpy(key, c.digest, 16);
}

// ---- (D53) the base-address form of global memory, for the sparse layout. The translator (the stage-A
// core's, unchanged until M1b) emits its one-buffer form: a storage buffer GMem at (set, GMEM_BUFFER_INDEX) indexed by
// the 32-bit word index from the region's start, through the GMR / GMW / GMAND / GMOR macros. This replaces that block
// with a uniform GBase at the same set and binding, gbase[k].xy = window k's device address, gbase[0].z = log2 of a
// window's words (gfxhost__gmem_sparse_bases), and the macros with buffer references: per word, its window's base
// plus its offset, so an access over a window's end still reads both. M1b moves this into the translator.
static const char g_gbase_read[] =
    "layout(buffer_reference, std430, buffer_reference_align = 4) %sbuffer GWord { uint w; };\n"
    "GWord gword(uint i) { uint z = gbase[0].z; uvec4 b = gbase[min(i >> z, %uu)]; "
    "return GWord(((uint64_t(b.y) << 32) | uint64_t(b.x)) + uint64_t(i & ((1u << z) - 1u)) * 4ul); }\n"
    "#define GMR(i) gword(i).w\n";
static const char g_gbase_write[] =
    "void gmw_(uint i, uint v) { GWord p = gword(i); p.w = v; }\n"
    "uint gmand_(uint i, uint m) { GWord p = gword(i); return atomicAnd(p.w, m); }\n"
    "uint gmor_(uint i, uint m) { GWord p = gword(i); return atomicOr(p.w, m); }\n"
    "#define GMW(i, v) gmw_(i, v)\n#define GMAND(i, m) gmand_(i, m)\n#define GMOR(i, m) gmor_(i, m)\n";
static char *gmem_base_form(char *glsl, char *err, size_t errn) {
    static const char decl[] = "buffer GMem { uint w[]; } gmem_;\n", gmr[] = "#define GMR(i) gmem_.w[i]\n",
                      gmw[] = "#define GMW(i, v) gmem_.w[i] = (v)\n#define GMAND(i, m) atomicAnd(gmem_.w[i], m)\n"
                              "#define GMOR(i, m) atomicOr(gmem_.w[i], m)\n",
                      ver[] = "#version 460\n", ext[] = "#extension GL_EXT_buffer_reference : require\n";
    char *d = strstr(glsl, decl), *line = d;
    while (line && line > glsl && line[-1] != '\n') line--;
    int set = -1, binding = -1;
    if (!d || sscanf(line, "layout(std430, set = %d, binding = %d)", &set, &binding) != 2 || strncmp(glsl, ver, sizeof ver - 1) ||
        strncmp(d + sizeof decl - 1, gmr, sizeof gmr - 1)) {
        snprintf(err, errn, "base-address guest memory: the translator's one-buffer block isn't in the GLSL");
        free(glsl);
        return NULL;
    }
    int ro = d - line >= 9 && !strncmp(d - 9, "readonly ", 9);
    char *rest = d + sizeof decl - 1 + sizeof gmr - 1;
    int store = !strncmp(rest, gmw, sizeof gmw - 1);
    if (store) rest += sizeof gmw - 1;
    size_t cap = strlen(glsl) + sizeof ext + sizeof g_gbase_read + sizeof g_gbase_write + 256;
    char *o = malloc(cap);
    if (!o) {
        snprintf(err, errn, "no memory for the GLSL");
        free(glsl);
        return NULL;
    }
    int n = snprintf(o, cap, "%s%s%.*s", ver, ext, (int)(line - glsl - (sizeof ver - 1)), glsl + sizeof ver - 1);
    n += snprintf(o + n, cap - (size_t)n, "layout(std140, set = %d, binding = %d) uniform GBase { uvec4 gbase[%u]; };\n",
                  set, binding, GFXHOST__SPARSE_WINDOWS);
    n += snprintf(o + n, cap - (size_t)n, g_gbase_read, ro ? "readonly " : "", GFXHOST__SPARSE_WINDOWS - 1);
    if (store) n += snprintf(o + n, cap - (size_t)n, "%s", g_gbase_write);
    snprintf(o + n, cap - (size_t)n, "%s", rest);
    free(glsl);
    return o;
}

// ---- GLSL -> SPIR-V (the stage-A core's settings: Vulkan 1.3, -O0 except fragment / compute where opt_fs; vertex
// shaders get NoContraction on every float operation, src/nvn/vulkan/spv_post.c)
static uint32_t *compile(const char *glsl, uint32_t stage, int opt, int precise, uint32_t spirv, uint64_t hash, size_t *nwords,
                         char *err, size_t errn) {
    shaderc_compiler_t comp = shaderc_compiler_initialize();
    if (!comp) { snprintf(err, errn, "shaderc_compiler_initialize failed"); return NULL; }
    shaderc_compile_options_t o = shaderc_compile_options_initialize();
    // (r48) the device's SPIR-V target (1.3 .. 1.6; inst->vk.spirv)
    shaderc_compile_options_set_target_env(o, shaderc_target_env_vulkan, (shaderc_env_version)gfxhost__shaderc_env(spirv));
    shaderc_compile_options_set_target_spirv(o, (shaderc_spirv_version)gfxhost__shaderc_spirv(spirv));
    // (optimised: level zero, then spirv-opt's performance passes through the C API, spv_post.h: the core's default
    // NXGLUE_DEBUG_TEST=vk_opt_path=api; the library reads no environment, §5)
    shaderc_compile_options_set_optimization_level(o, shaderc_optimization_level_zero);
    shaderc_shader_kind kind = stage == GFXHOST_STAGE_VS ? shaderc_vertex_shader
                               : stage == GFXHOST_STAGE_FS ? shaderc_fragment_shader : shaderc_compute_shader;
    char name[32];
    snprintf(name, sizeof name, "%016llx", (unsigned long long)hash);
    shaderc_compilation_result_t r = shaderc_compile_into_spv(comp, glsl, strlen(glsl), kind, name, "main", o);
    shaderc_compile_options_release(o);
    uint32_t *out = NULL;
    if (shaderc_result_get_compilation_status(r) != shaderc_compilation_status_success) {
        const char *m = shaderc_result_get_error_message(r);
        snprintf(err, errn, "GLSL compile failed: %.*s", (int)strcspn(m ? m : "", "\n"), m ? m : "");
    } else {
        size_t n = shaderc_result_get_length(r);
        if (opt && n >= 20 && n % 4 == 0)
            out = gfxhost__spv_optimize((const uint32_t *)shaderc_result_get_bytes(r), n / 4, spirv, nwords);  // (NULL: kept -O0)
        if (!out && (out = n >= 20 && n % 4 == 0 ? malloc(n) : NULL)) {
            memcpy(out, shaderc_result_get_bytes(r), n);
            *nwords = n / 4;
        }
        if (out) {
            if (stage == GFXHOST_STAGE_VS || precise) out = gfxhost__spv_no_contraction(out, nwords);
        } else {
            snprintf(err, errn, "no memory for %zu bytes of SPIR-V", n);
        }
    }
    shaderc_result_release(r);
    shaderc_compiler_release(comp);
    return out;
}

int gfxhost__xlat_build(GfxhostInstance *inst, const GfxhostShader *s, uint32_t stage, uint64_t variant,
                        const uint64_t *edits, uint32_t nedit, const GfxhostXlatRep *reps, uint32_t nrep,
                        uint32_t xflags, GfxhostXlatOut *out) {
    memset(out, 0, sizeof *out);
    int mxstage = stage == GFXHOST_STAGE_VS ? STAGE_VERTEX : stage == GFXHOST_STAGE_FS ? STAGE_FRAGMENT
                  : stage == GFXHOST_STAGE_CS ? STAGE_COMPUTE : -1;
    if (mxstage < 0) {
        snprintf(out->error, sizeof out->error, "stage %s is not translated", gfxhost__stage_name(stage));
        return -1;
    }
    if (mxstage != STAGE_COMPUTE && s->const_offset < 0x80 + 8) {
        snprintf(out->error, sizeof out->error, "const_offset %llu: no room for the NVN header, the SPH and code",
                 (unsigned long long)s->const_offset);
        return -1;
    }
    ShaderKey k;
    memset(&k, 0, sizeof k);   // the draw-time state before any draw: float attributes and targets, no flips (D36)
    k.glsl = 1;
    pthread_mutex_lock(&g_mx_mu);
    GfxhostXlatOpts o = opts_process(inst);
    gfxhost__mx_const_data = s->code + s->const_offset;
    gfxhost__mx_const_size = (uint32_t)(s->len - s->const_offset);
    ShaderInfo *si = gfxhost__mx_translate(s->code, (size_t)s->const_offset, mxstage, &k);
    gfxhost__mx_const_data = NULL, gfxhost__mx_const_size = 0;
    char *glsl = NULL;
    if (si && si->msl) {
        glsl = strdup(si->msl);
        out->attr_mask = si->attr_mask, out->out_mask = si->out_mask;
        out->features = features_of(si);
        out->insts = si->num_insts;
    } else {
        snprintf(out->error, sizeof out->error, "%s", si && si->error[0] ? si->error : "translation failed");
    }
    if (si) gfxhost__mx_free(si);
    pthread_mutex_unlock(&g_mx_mu);
    if (!glsl) {
        if (!out->error[0]) snprintf(out->error, sizeof out->error, "no memory for the GLSL");
        return -1;
    }
    const uint32_t gm = (1u << GFXHOST__XF_GMEM_LOAD) | (1u << GFXHOST__XF_GMEM_STORE);
    if (o.gmem_base && (out->features & gm) && !(glsl = gmem_base_form(glsl, out->error, sizeof out->error))) return -1;
    // (D39) the replacements: each must write every output the original writes and read only what it reads
    // a fragment shader's outputs are its colour targets (4 bits a target in out_mask)
    uint64_t parts[GFXHOST__XLAT_MAX_PARTS];
    uint32_t np = 0;
    for (uint32_t i = 0; i < nedit && np < GFXHOST__XLAT_MAX_PARTS; i++) parts[np++] = edits[i];
    uint32_t orig_out = out->out_mask;
    if (stage == GFXHOST_STAGE_FS) {
        orig_out = 0;
        for (int rt = 0; rt < 8; rt++)
            if ((out->out_mask >> (4 * rt)) & 0xFu) orig_out |= 1u << rt;
    }
    for (uint32_t i = 0; i < nrep && i < 32; i++) {
        if ((orig_out & ~reps[i].out) || (reps[i].in & ~out->attr_mask)) out->mismatch |= 1u << i;
        else if (np < GFXHOST__XLAT_MAX_PARTS) parts[np++] = reps[i].text_hash;
    }
    const uint32_t spirv = inst->vk.dev && inst->vk.spirv ? inst->vk.spirv : 16;   // (no device yet: 1.6, as before)
    key_of(s, stage, variant, &k, &o, parts, np, xflags, spirv, out->key);
    void *have = NULL;
    uint64_t have_len = 0;
    if (gfxhost__spirv_get(inst, out->key, &have, &have_len) == 0) {
        gfxhost__free(have);
        free(glsl);
        out->cached = 1;
        return 0;
    }
    size_t nw = 0;
    int opt = o.opt_fs && stage != GFXHOST_STAGE_VS && !(xflags & GFXHOST__XB_NO_OPT);
    uint32_t *spv = compile(glsl, stage, opt, (xflags & GFXHOST__XB_PRECISE) != 0, spirv, s->hash, &nw, out->error,
                            sizeof out->error);
    free(glsl);
    if (!spv) return -1;
    gfxhost__spirv_put(inst, out->key, spv, (uint64_t)nw * 4);   // (a failed write is logged and counted; the shader is built)
    free(spv);
    return 0;
}

// ---- (pica-shader G2) GLSL text from another front end (src/pica/sh_glsl.c): compiled as above, stored by its text
int gfxhost__xlat_glsl(GfxhostInstance *inst, const char *glsl, uint32_t stage, uint32_t xflags, GfxhostXlatOut *out) {
    memset(out, 0, sizeof *out);
    if (!glsl || (stage != GFXHOST_STAGE_VS && stage != GFXHOST_STAGE_FS && stage != GFXHOST_STAGE_CS)) {
        snprintf(out->error, sizeof out->error, "no GLSL text, or stage %s is not compiled", gfxhost__stage_name(stage));
        return -1;
    }
    const uint32_t spirv = inst->vk.dev && inst->vk.spirv ? inst->vk.spirv : 16;
    const size_t len = strlen(glsl);
    const uint64_t th = XXH3_64bits(glsl, len);
    uint8_t b[64];
    uint32_t n = 0;
    put64(b, &n, 0x314758484eull);   // "NHXG1": this record's own version (not a Maxwell key: "NHXK1")
    put64(b, &n, (uint64_t)GFXHOST_HASH_V1 << 32 | stage);
    put64(b, &n, th);
    put64(b, &n, (uint64_t)len);
    put64(b, &n, GFXHOST_GLSL_ABI);
    put64(b, &n, (uint64_t)spirv << 8 | (xflags & 0xFFu));
    XXH3_state_t st;
    XXH3_128bits_reset(&st);
    XXH3_128bits_update(&st, b, n);
    XXH3_128bits_update(&st, gfxhost__translator_id, strlen(gfxhost__translator_id));
    XXH128_canonical_t c;
    XXH128_canonicalFromHash(&c, XXH3_128bits_digest(&st));
    memcpy(out->key, c.digest, 16);
    void *have = NULL;
    uint64_t have_len = 0;
    if (gfxhost__spirv_get(inst, out->key, &have, &have_len) == 0) {
        gfxhost__free(have);
        out->cached = 1;
        return 0;
    }
    size_t nw = 0;
    // NoContraction on every stage: a guest GPU's multiply and add stay separate (a fused MAD is 1-2 ULP off)
    uint32_t *spv = compile(glsl, stage, 0, 1, spirv, th, &nw, out->error,
                            sizeof out->error);
    if (!spv) return -1;
    gfxhost__spirv_put(inst, out->key, spv, (uint64_t)nw * 4);
    free(spv);
    return 0;
}
