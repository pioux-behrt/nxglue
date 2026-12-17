// tests/core/t_core_xlat.c: translator output checks that need no GPU and no port. NaN float texture coordinates
// read as 0 (glsl_nan_zero): a sampling lookup takes each coordinate through nvnz(), whose definition is emitted only
// when used, so a shader without such a lookup is unchanged. Gathers move their 2D coordinates by half a subtexel
// with maxwell_glsl_gather_nudge_bits set (NXGLUE_DEBUG_FEATURE=gather_nudge), and only then. Hand-encoded shaders
// (tests/util/mx.h); no game data.
// SPDX-License-Identifier: MIT
#include "../util/th.h"
#include <string.h>
#include "gfxhost_next.h"
#include "gfxhost_entry.h"
#include "maxwell/shader.h"
#include "../util/mx.h"

static uint8_t blob[4096];

static ShaderInfo *translate(int type, int stage, const uint64_t *code, int n, uint32_t omap) {
    uint32_t sz = mx_stage_blob(blob, type, code, n, omap);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = 1;
    return maxwell_translate(blob, sz, stage, &k);
}

static int count(const char *s, const char *what) {
    int n = 0;
    for (const char *p = s; (p = strstr(p, what)); p += strlen(what)) n++;
    return n;
}

static void t_nan_coords_zeroed(void) {
    // r4, r5 = two interpolated attributes; TEXS 2D on them into r0..r3
    const uint64_t code[] = { mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_texs_2d(0, 2, 4, 5, 8), mx_exit() };
    ShaderInfo *si = translate(MX_FRAGMENT, STAGE_FRAGMENT, code, 4, 0xF);
    CHECK(si && si->msl);
    const char *g = si->msl;
    CHECK(count(g, "float nvnz(float v) { return isnan(v) ? 0.0f : v; }") == 1);   // the helper, once
    const char *t = strstr(g, "texture(t0, ");
    CHECK(t);
    const char *e = strchr(t, ';');
    CHECK(e);
    int in_call = 0;
    for (const char *p = t; (p = strstr(p, "nvnz(")) && p < e; p += 5) in_call++;
    CHECK(in_call == 2);   // both coordinates of the lookup
    maxwell_free(si);
}

static void t_no_lookup_no_helper(void) {
    const uint64_t code[] = { mx_mov32i(0, 0x3f800000u), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0x3f800000u), mx_exit() };
    ShaderInfo *si = translate(MX_FRAGMENT, STAGE_FRAGMENT, code, 5, 0xF);
    CHECK(si && si->msl && !strstr(si->msl, "nvnz"));
    maxwell_free(si);
}

// TLD4S (0xdf.., mask 0xff40; bit 55 .F16 clear): d0 0-7, a 8-15, b 20-27, d1 28-35, texture index 36-48, component
// 52-53, AOFFI 51, depth compare 50. Plain 2D gather of component 0 with the coordinates in a, b.
static uint64_t tld4s(int d0, int d1, int a, int b, uint32_t index) {
    return 0xdf00000000000000ull | (uint64_t)index << 36 | (uint64_t)d1 << 28 | (uint64_t)b << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d0;
}
// TLD4 (0xc8.., mask 0xfc): d 0-7, a 8-15, b 20-27, dimension 28-30 (target << 1 | array), mask 31-34, index 36-48,
// depth compare 50, result predicate 51-53 (PT), offset mode 54-55 (0), component 56-57
static uint64_t tld4(int d, int a, int b, int dim, uint32_t index) {
    return 0xc800000000000000ull | 7ull << 51 | (uint64_t)index << 36 | 0xFull << 31 | (uint64_t)dim << 28 | (uint64_t)b << 20 | MX_PT |
           (uint64_t)a << 8 | (uint64_t)d;
}
static const char kNudge[] = " + vec2(0.001953125f) / vec2(tsize0(0).xy))";

static ShaderInfo *gather_fs(int bits, uint64_t insn) {
    const uint64_t code[] = { mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_ipa(6, 0x88), insn, mx_exit() };
    maxwell_glsl_gather_nudge_bits = bits;
    ShaderInfo *si = translate(MX_FRAGMENT, STAGE_FRAGMENT, code, 5, 0xF);
    maxwell_glsl_gather_nudge_bits = 0;
    return si;
}

static void t_gather_nudge_off(void) {   // the default: gathers as before
    ShaderInfo *si = gather_fs(0, tld4s(0, 2, 4, 5, 8));
    CHECK(si && si->msl);
    CHECK(count(si->msl, "textureGather(t0, ") == 1);
    CHECK(!strstr(si->msl, "0.001953125"));
    maxwell_free(si);
}

static void t_gather_nudge_2d(void) {   // 8 subtexel bits: + 1/512 texel on both coordinates, after uvs()
    ShaderInfo *si = gather_fs(8, tld4s(0, 2, 4, 5, 8));
    CHECK(si && si->msl);
    const char *t = strstr(si->msl, "textureGather(t0, ");
    CHECK(t);
    const char *e = strchr(t, ';');
    CHECK(e);
    const char *n = strstr(t, kNudge);
    CHECK(n && n < e);
    CHECK(count(si->msl, kNudge) == 1);
    const char *u = strstr(t, "uvs(");
    CHECK(u && u < n);   // (the bias is in the host texture's texels: outside the Dynamic-resolution scale)
    maxwell_free(si);
}

static void t_gather_nudge_bits(void) {   // half a subtexel of the device's precision: 4 bits -> 1/32 texel
    ShaderInfo *si = gather_fs(4, tld4s(0, 2, 4, 5, 8));
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, " + vec2(0.03125f) / vec2(tsize0(0).xy))"));
    CHECK(!strstr(si->msl, "0.001953125"));
    maxwell_free(si);
}

static void t_gather_nudge_array(void) {   // 2D array (layer r4, coordinates r5, r6): the layer is not moved
    ShaderInfo *si = gather_fs(8, tld4(0, 4, MX_RZ, 3, 8));
    CHECK(si && si->msl);
    const char *t = strstr(si->msl, "textureGather(t0, vec3(");
    CHECK(t);
    const char *n = strstr(t, kNudge), *l = strstr(t, ", float(min(uint(");
    CHECK(n && l && n < l);   // the moved vec2 first, then the layer as it was
    CHECK(count(si->msl, "0.001953125") == 1);
    maxwell_free(si);
}

static void t_gather_nudge_cube(void) {   // cube gathers are left alone
    ShaderInfo *si = gather_fs(8, tld4(0, 4, MX_RZ, 6, 8));
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "textureGather(t0, vec3("));
    CHECK(!strstr(si->msl, "0.001953125"));
    maxwell_free(si);
}

static void t_gather_nudge_not_sampling(void) {   // a plain lookup (TEXS) is not moved
    const uint64_t code[] = { mx_ipa(4, 0x80), mx_ipa(5, 0x84), mx_texs_2d(0, 2, 4, 5, 8), mx_exit() };
    maxwell_glsl_gather_nudge_bits = 8;
    ShaderInfo *si = translate(MX_FRAGMENT, STAGE_FRAGMENT, code, 4, 0xF);
    maxwell_glsl_gather_nudge_bits = 0;
    CHECK(si && si->msl && strstr(si->msl, "texture(t0, "));
    CHECK(!strstr(si->msl, "0.001953125"));
    maxwell_free(si);
}


// AL2P (0xefa0.., mask 0xfff8): d 0-7, a 8-15, imm11 20-30 (d = a + imm). IPA.idx (bit 38): the attribute byte address
// is Ra. ALD with Ra and immediate 0 ("physical", Ryujinx InstAld.Phys): the same in a vertex shader.
static uint64_t al2p(int d, int a, uint32_t imm) { return 0xefa0000000000000ull | (uint64_t)imm << 20 | MX_PT | (uint64_t)a << 8 | (uint64_t)d; }
static uint64_t ipa_idx(int d, int a) { return (mx_ipa(d, 0x80) & ~(0xffull << 8)) | 1ull << 38 | (uint64_t)a << 8; }
static uint64_t ald_phys(int d, int a) { return (mx_ald(d, 0, 1) & ~(0xffull << 8)) | (uint64_t)a << 8; }

static ShaderInfo *translate_key(int type, int stage, const uint64_t *code, int n, uint32_t omap, uint32_t vs_out) {
    uint32_t sz = mx_stage_blob(blob, type, code, n, omap);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = 1;
    k.vs_out_mask = vs_out;
    return maxwell_translate(blob, sz, stage, &k);
}

static void t_al2p_ipa_idx(void) {   // a uniform-chosen texcoord set: x of v0..v2, from the AL2P base on
    const uint64_t code[] = { mx_mov32i(4, 0x10), al2p(8, 4, 0x80), ipa_idx(0, 8), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0), mx_exit() };
    ShaderInfo *si = translate_key(MX_FRAGMENT, STAGE_FRAGMENT, code, 7, 0xF, 0x7);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "== 0x80u ?") && strstr(si->msl, "== 0x90u ?") && strstr(si->msl, "== 0xa0u ?"));
    CHECK(!strstr(si->msl, "== 0x84u ?"));   // only the AL2P immediate's component
    CHECK(!strstr(si->msl, "== 0xb0u ?"));   // only varyings the vertex shader provides
    maxwell_free(si);
}

static void t_al2p_ipa_idx_base(void) {   // AL2P base 0xa4: vectors from v2 on, component y
    const uint64_t code[] = { mx_mov32i(4, 0), al2p(8, 4, 0xa4), ipa_idx(0, 8), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0), mx_exit() };
    ShaderInfo *si = translate_key(MX_FRAGMENT, STAGE_FRAGMENT, code, 7, 0xF, 0xF);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "== 0xa4u ?") && strstr(si->msl, "== 0xb4u ?"));
    CHECK(!strstr(si->msl, "== 0x94u ?") && !strstr(si->msl, "== 0xa0u ?"));
    maxwell_free(si);
}

static void t_ipa_idx_untracked(void) {   // an address not from an AL2P: every component of every provided varying
    const uint64_t code[] = { mx_mov32i(8, 0x84), ipa_idx(0, 8), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0), mx_exit() };
    ShaderInfo *si = translate_key(MX_FRAGMENT, STAGE_FRAGMENT, code, 6, 0xF, 0x1);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "== 0x80u ?") && strstr(si->msl, "== 0x84u ?") && strstr(si->msl, "== 0x8cu ?"));
    CHECK(!strstr(si->msl, "== 0x90u ?"));
    maxwell_free(si);
}

static void t_al2p_ald_phys(void) {   // vertex shader: attribute 1 + k, x, written to v0.x
    const uint64_t code[] = { mx_mov32i(4, 0x10), al2p(8, 4, 0x90), ald_phys(0, 8), mx_ast(0, 0x80, 1), mx_exit() };
    ShaderInfo *si = translate_key(MX_VERTEX, STAGE_VERTEX, code, 5, 0, 0);
    CHECK(si && si->msl);
    CHECK(strstr(si->msl, "== 0x90u ?") && strstr(si->msl, "== 0x170u ?"));   // attributes 1..15, x
    CHECK(!strstr(si->msl, "== 0x80u ?") && !strstr(si->msl, "== 0x94u ?") && !strstr(si->msl, "== 0x180u ?"));
    maxwell_free(si);
}

// ---- SDK 16 batch: single-instruction programs for the ops it added (BFE.BREV, LEA / LEA.HI, TXD, HSETP2 / HSET2
// constant + immediate forms, TLDS info 6, PIXLD). Each must translate (before: "unknown instruction" or a named
// failure) and emit its GLSL built-in. Their values are checked by LASRecomp's CPU op tests (tools/test_translate_ops.c,
// same encoders); here only the translation. Encoders: Ryujinx InstDecoders field layouts (MIT).
#define XO_PT (7ull << 16)
static uint64_t xo_bfe_brev(int d, int a, uint32_t imm) {   // BFE.U32.BREV Rd, Ra, imm (pos 0-7, len 8-15)
    return 0x3800000000000000ull | (uint64_t)(imm & 0x7FFFF) << 20 | XO_PT | (uint64_t)d | (uint64_t)a << 8 | 1ull << 40;
}
static uint64_t xo_lea(int d, int a, int b, int sh) {   // LEA Rd, Ra, Rb, sh (register form)
    return 0x5bd0000000000000ull | (uint64_t)b << 20 | XO_PT | (uint64_t)d | (uint64_t)a << 8 | (uint64_t)sh << 39 | 7ull << 48;
}
static uint64_t xo_leahi(int d, int a, int b, int cr, int sh) {   // LEA.HI Rd, Ra, Rb, Rc, sh
    return 0x5bd8000000000000ull | (uint64_t)b << 20 | (uint64_t)sh << 28 | XO_PT | (uint64_t)d | (uint64_t)a << 8 | (uint64_t)cr << 39 | 7ull << 48;
}
static uint64_t xo_txd(int d, int a, int b, int t) {   // TXD Rd, Ra, Rb, tex, 2D, all components, Pd = PT
    return 0xde00000000000000ull | XO_PT | (uint64_t)d | (uint64_t)a << 8 | (uint64_t)b << 20 | 2ull << 28 | 0xFull << 31 | (uint64_t)t << 36 | 7ull << 51;
}
static uint64_t xo_hset2_i(int d, int a, uint32_t h0, uint32_t h1, int cmp, bool bf) {   // HSET2 Rd, Ra, imm halves
    return 0x7c00000000000000ull | XO_PT | (uint64_t)d | (uint64_t)a << 8 | (uint64_t)((h0 >> 6) & 0x3FF) << 20 |
           (uint64_t)((h1 >> 6) & 0x1FF) << 30 | (uint64_t)((h1 >> 15) & 1) << 56 | 7ull << 39 | (uint64_t)cmp << 49 | (uint64_t)bf << 53;
}
static uint64_t xo_hsetp2_c(int pa, int pb, int a, int slot, uint32_t off, int cmp) {   // HSETP2 Pa, Pb, Ra, c[slot][off]
    return 0x7e80000000000000ull | XO_PT | (uint64_t)pb | (uint64_t)pa << 3 | (uint64_t)a << 8 | 7ull << 39 | (uint64_t)cmp << 49 |
           (uint64_t)(off / 4) << 20 | (uint64_t)slot << 34;
}
static uint64_t xo_tlds(int d0, int d1, int a, int b, int t, int info, int msel) {   // TLDS Rd, Rd2, Ra, Rb, tex
    return 0xda00000000000000ull | XO_PT | (uint64_t)d0 | (uint64_t)a << 8 | (uint64_t)b << 20 | (uint64_t)d1 << 28 |
           (uint64_t)t << 36 | (uint64_t)msel << 50 | (uint64_t)info << 53;
}
static uint64_t xo_pixld(int d, int mode) {   // PIXLD.mode Rd, [RZ + 0], PT (1 COVMASK, 5 MY_INDEX)
    return 0xefe8000000000000ull | XO_PT | (uint64_t)d | 0xFFull << 8 | (uint64_t)mode << 31 | 7ull << 45;
}
static ShaderInfo *xo_fs(const uint64_t *code, int n) { return translate(MX_FRAGMENT, STAGE_FRAGMENT, code, n, 0xF); }
#define XO_OK(si) CHECKF((si) && (si)->msl, "translate: %s", (si) ? (si)->error : "null")

static void t_xop_bfe_brev(void) {
    const uint64_t code[] = { mx_mov32i(1, 1), xo_bfe_brev(0, 1, 0x0818), mx_exit() };
    ShaderInfo *si = xo_fs(code, 3);
    XO_OK(si);
    if (si && si->msl) CHECK(strstr(si->msl, "bitfieldReverse("));
    maxwell_free(si);
}
static void t_xop_lea(void) {
    const uint64_t code[] = { mx_mov32i(1, 3), mx_mov32i(2, 5), mx_mov32i(3, 7), xo_lea(0, 1, 2, 4), xo_leahi(4, 1, 2, 3, 4), mx_exit() };
    ShaderInfo *si = xo_fs(code, 6);
    XO_OK(si);
    if (si && si->msl) CHECK(strstr(si->msl, " << 4u) + ") && strstr(si->msl, " >> 28u) | ("));
    maxwell_free(si);
}
static void t_xop_txd(void) {
    const uint64_t code[] = { mx_mov32i(0, 0), mx_mov32i(1, 0), mx_mov32i(2, 0), mx_mov32i(3, 0), mx_mov32i(4, 0), mx_mov32i(5, 0),
                              xo_txd(8, 0, 2, 0x10), mx_exit() };
    ShaderInfo *si = xo_fs(code, 8);
    XO_OK(si);
    if (si && si->msl) CHECK(strstr(si->msl, "textureGrad("));
    maxwell_free(si);
}
static void t_xop_hset2(void) {
    const uint64_t code[] = { mx_mov32i(1, 0x42003C00u), xo_hset2_i(0, 1, 0x4000, 0x4000, 1, true), xo_hsetp2_c(0, 1, 1, 3, 0x10, 4), mx_exit() };
    ShaderInfo *si = xo_fs(code, 4);
    XO_OK(si);
    maxwell_free(si);
}
static void t_xop_tlds_ms(void) {   // TLDS info 6: the 2D multisample texel fetch (texelFetch on a sampler2DMS)
    const uint64_t code[] = { mx_mov32i(0, 0), mx_mov32i(1, 0), xo_tlds(4, 0xFF, 0, 1, 0x10, 6, 4), mx_exit() };
    ShaderInfo *si = xo_fs(code, 4);
    XO_OK(si);
    if (si && si->msl) CHECK(strstr(si->msl, "sampler2DMS"));
    maxwell_free(si);
}
static void t_xop_pixld(void) {
    const uint64_t code[] = { xo_pixld(0, 5), xo_pixld(1, 1), mx_exit() };
    ShaderInfo *si = xo_fs(code, 3);
    XO_OK(si);
    if (si && si->msl) CHECK(strstr(si->msl, "gl_SampleID") && strstr(si->msl, "gl_SampleMaskIn"));
    maxwell_free(si);
    const uint64_t vs[] = { xo_pixld(0, 5), mx_exit() };   // outside a fragment shader: fails by name
    si = translate(MX_VERTEX, STAGE_VERTEX, vs, 2, 0);
    CHECK(si && !si->msl && strstr(si->error, "pixld"));
    maxwell_free(si);
}

// (GLSL compute) shared memory: STS / LDS / ATOMS on `shared uint smem[]`, sized from the control section's shared size
// (maxwell_cs_shared_bytes) or, unknown and register-indexed, the device limit (maxwell_cs_shared_max)
static ShaderInfo *translate_cs(const uint64_t *code, int n, uint32_t shared_bytes) {
    uint32_t sz = mx_compute_blob(blob, code, n);
    ShaderKey k;
    memset(&k, 0, sizeof k);
    k.glsl = 1;
    maxwell_cs_shared_bytes = shared_bytes;
    maxwell_cs_shared_max = 32768;
    ShaderInfo *si = maxwell_translate(blob, sz, STAGE_COMPUTE, &k);
    maxwell_cs_shared_bytes = 0;
    return si;
}
static const uint64_t sts_rz10_r0 = 0xef58000000000000ull | 4ull << 48 | 0x10ull << 20 | 0xffull << 8 | 0;   // STS [0x10], r0
static const uint64_t lds_r1_r0p4 = 0xef48000000000000ull | 4ull << 48 | 4ull << 20 | 0ull << 8 | 1;        // LDS r1, [r0 + 4]
static const uint64_t atoms_add = 0xec00000000000000ull | 2ull << 30 | 1ull << 20 | 0xffull << 8 | 2;       // ATOMS.ADD r2, [w2], r1
static const uint64_t atoms_smin = 0xec10000000000000ull | 1ull << 28 | 3ull << 30 | 1ull << 20 | 0xffull << 8 | 3;  // .MIN.S32 r3, [w3]
static void t_shared_mem(void) {
    const uint64_t code[] = { sts_rz10_r0, lds_r1_r0p4, atoms_add, atoms_smin, mx_exit() };
    ShaderInfo *si = translate_cs(code, 5, 0x100);
    CHECKF(si && si->msl, "translate: %s", si ? si->error : "null");
    CHECK(count(si->msl, "shared uint smem[64];") == 1);   // 0x100 bytes
    CHECK(strstr(si->msl, "smem[((sa >> 2) + 0u) & 63u] = r0;"));
    CHECK(strstr(si->msl, "r1 = smem[((sa >> 2) + 0u) & 63u];"));
    CHECK(strstr(si->msl, "atomicAdd(smem[2u], r1)"));
    CHECK(strstr(si->msl, "atomicCompSwap(smem[3u], o, uint(min(int(o), int(bv))))"));
    maxwell_free(si);
    si = translate_cs(code, 5, 0);   // no control size, r0-indexed: the limit
    CHECK(si && si->msl && count(si->msl, "shared uint smem[8192];") == 1);
    maxwell_free(si);
    const uint64_t imm_only[] = { sts_rz10_r0, mx_exit() };
    si = translate_cs(imm_only, 2, 0);   // immediate addresses only: their reach (0x14 bytes -> 8 words)
    CHECK(si && si->msl && count(si->msl, "shared uint smem[8];") == 1);
    maxwell_free(si);
    si = translate_cs(imm_only, 2, 65536);   // over the limit: refused
    CHECK(si && !si->msl);
    maxwell_free(si);
    const uint64_t none[] = { mx_mov32i(0, 1), mx_exit() };
    si = translate_cs(none, 2, 0x100);   // no access: no array
    CHECK(si && si->msl && !strstr(si->msl, "smem"));
    maxwell_free(si);
}

// VOTE (ALL / ANY / EQ, Rd = the warp's ballot): this invocation's 32-lane slice of subgroupBallot, the ballot
// extension only in a program that votes, and a stage without subgroup vote (maxwell_subgroup_vote_stages, the
// device's: libmali / PanVK have it in fragment + compute only) fails by name
static uint64_t xo_vote(int d, int vp, int ps, int mode) {   // VOTE.mode Rd, Pv, Ps
    return 0x50d8000000000000ull | XO_PT | (uint64_t)d | (uint64_t)ps << 39 | (uint64_t)vp << 45 | (uint64_t)mode << 48;
}
static void t_xop_vote(void) {
    const uint64_t code[] = { xo_vote(0, 0, 7, 0), xo_vote(1, 1, 7, 1), xo_vote(2, 2, 7, 2), mx_exit() };
    ShaderInfo *si = xo_fs(code, 4);
    XO_OK(si);
    if (si && si->msl) {
        CHECK(count(si->msl, "#extension GL_KHR_shader_subgroup_ballot : require") == 1);
        CHECK(count(si->msl, "subgroupBallot(") >= 3);
        CHECK(strstr(si->msl, "gl_SubgroupInvocationID >> 5u"));
    }
    maxwell_free(si);
    const uint64_t none[] = { mx_mov32i(0, 1), mx_exit() };   // no VOTE: no extension (other programs' GLSL unchanged)
    si = xo_fs(none, 2);
    CHECK(si && si->msl && !strstr(si->msl, "subgroup_ballot"));
    maxwell_free(si);
    uint32_t keep = maxwell_subgroup_vote_stages;
    maxwell_subgroup_vote_stages = 1u << STAGE_FRAGMENT | 1u << STAGE_COMPUTE;
    const uint64_t vs[] = { xo_vote(0, 0, 7, 0), mx_exit() };
    si = translate(MX_VERTEX, STAGE_VERTEX, vs, 2, 0);
    CHECK(si && !si->msl && strstr(si->error, "vote"));
    maxwell_free(si);
    maxwell_subgroup_vote_stages = keep;
}

static const th_case cases[] = {
    TH_CASE(t_nan_coords_zeroed, ""),
    TH_CASE(t_no_lookup_no_helper, ""),
    TH_CASE(t_gather_nudge_off, ""),
    TH_CASE(t_gather_nudge_2d, ""),
    TH_CASE(t_gather_nudge_bits, ""),
    TH_CASE(t_gather_nudge_array, ""),
    TH_CASE(t_gather_nudge_cube, ""),
    TH_CASE(t_gather_nudge_not_sampling, ""),
    TH_CASE(t_al2p_ipa_idx, ""),
    TH_CASE(t_al2p_ipa_idx_base, ""),
    TH_CASE(t_ipa_idx_untracked, ""),
    TH_CASE(t_al2p_ald_phys, ""),
    TH_CASE(t_xop_bfe_brev, ""),
    TH_CASE(t_xop_lea, ""),
    TH_CASE(t_xop_txd, ""),
    TH_CASE(t_xop_hset2, ""),
    TH_CASE(t_xop_tlds_ms, ""),
    TH_CASE(t_xop_pixld, ""),
    TH_CASE(t_shared_mem, ""),
    TH_CASE(t_xop_vote, ""),
};
TH_MAIN(cases)
